// Document semantics: what a document's content means, as a semantic tree whose keys are the document's nodes.
//
// Roles follow WAI-ARIA 1.2 and HTML-AAM's element role mappings, names follow accname 1.2, and the structure types are
// ISO 32000-2's (14.8.4), which each node names where its element says more than its role.

#include "pr/html_semantics.h"

#include "pr/ascii.h"
#include "pr/css_presentation.h"
#include "pr/css_view.h"
#include "pr/dom.h"
#include "pr/float.h"
#include "pr/float_convert.h"
#include "pr/html.h"
#include "pr/html_forms.h"
#include "pr/layout_query.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/search.h"
#include "pr/sort.h"
#include "pr/string_ops.h"
#include "pr/time.h"
#include "pr/url.h"
#include "pr/utf8.h"

#include "css/src/css_presentation.h"
#include "css/src/css_presentation_page.h"
#include "dom/src/dom_element_state.h"
#include "dom/src/dom_node.h"
#include "html/src/html_focus.h"
#include "html/src/html_forms.h"
#include "html/src/html_page.h"
#include "html/src/html_pdf.h"

namespace pr_impl {

namespace {

// What an element adds to the structure.
enum {
    StructureKind_Contents,     // no node: its content joins its parent's
    StructureKind_Node,         // a node of its type, which holds its content
    StructureKind_Leaf,         // a node of its type whose content is the element itself, as a replaced element's
    StructureKind_Skipped,      // nothing, and nothing of its content
};
typedef uint8_t StructureKind;

// What an element adds: the kind of its part, its role and level, and its structure type.
struct StructureRole {
    StructureKind kind;
    PrSemanticStructure type;
    PrSemanticRole role = PrSemanticRole_Generic;
    uint8_t level = 0;
    bool presentational = false;    // role none or presentation, which adds no node
};

// An element of aria-owns, which the walk moves to its owner.
struct Owned {
    const PrDomElement* owner;
    const PrDomElement* element;
};

// A cell whose headers attribute names its header cells (html/#attr-tdth-headers), which the pass finds once every cell
// has its node.
struct HeadedCell {
    PrSemanticNode node;
    const PrDomElement* element;
};

struct StructurePass {
    PrSemanticTree* structure;
    PrCssPresentation* presentation;
    PrDomDocument* document;
    PrHtmlWindow* window;
    PrHtmlSemanticsFlags flags;
    const PrDomElement* PR_NULLABLE focused;
    PrRawString documentUrl;            // without its fragment
    RawArray<Owned> owned;
    RawArray<const PrDomElement*> walked;   // the owned elements already walked, each walked once
    RawArray<HeadedCell> headed;
};

// Returns the key of a node: its serial (DomNode::serial), which its boxes' marks carry (cssPresentation's present). No
// later node takes it, so an act on a key that a node that is gone had finds no node.
uint64_t keyOf(const PrDomNode* node) {
    return node->serial;
}

PrDomNode* asNode(const PrDomElement* element) {
    return prDomElementAsNode(const_cast<PrDomElement*>(element));
}

PrDomElement* PR_NULLABLE asElement(PrDomNode* node) {
    return prDomElementQuery(prDomNodeAsEventTarget(node));
}

bool isHtml(const PrDomElement* element) {
    return prDomElementNamespace(element) == PrDomNamespace_Html;
}

// Returns the text with each run of ASCII white space as one space, and none at either end.
void collapse(PrStringView text, RawArray<char>& out) {
    out.clear();
    bool space = false;
    for (size_t i = 0; i < text.size; ++i) {
        char c = text.data[i];
        if (prAsciiIsSpace(c)) {
            space = out.count != 0;
            continue;
        }
        if (space)
            out.push(' ');
        space = false;
        out.push(c);
    }
}

bool isBlank(PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        if (!prAsciiIsSpace(text.data[i]))
            return false;
    }
    return true;
}

// Returns true if the structure leaves out the element's whole subtree. An element is left out if aria-hidden hides it
// from a reader, or if its subtree renders nothing where it is. A subtree renders nothing if its element has no box and
// is not an element whose children render without one, as an element of display contents is. A running element renders
// only as copies in page-margin boxes, whose content is an artifact (css-gcpm-3/#running-elements), so it is left out
// too.
bool isHidden(const StructurePass& pass, const PrDomElement* element) {
    PrStringView hidden = prDomElementGetAttribute(element, "aria-hidden");
    if (hidden.data != nullptr && prAsciiEqualsFold(hidden, "true"))
        return true;
    // An image map's areas have no boxes of their own, and are exposed with the image (html-aam-1.0/#el-area).
    if (pass.presentation == nullptr || (prDomElementTag(element) == PrDomTag_Area && isHtml(element)))
        return false;
    const CssComputedStyle* style = cssPresentationStyle(pass.presentation, element);
    CssValueRun position = style != nullptr ? cssComputedValue(style, PrCssProperty_Position) : CssValueRun{};
    if (position.count != 0 && cssValueIsFunction(position.values, PrCssKeyword_Running))
        return true;
    if (prCssPresentationLayoutNode(pass.presentation, asNode(element)) != kPrLayoutNodeNone)
        return false;
    return !cssPresentationIsInteractive(pass.presentation, element);
}

// Returns the role that an explicit role token names, or Count if the token names none that maps to a type.
StructureRole explicitRole(PrStringView token, const PrDomElement* element) {
    struct Entry {
        PrStringView name;
        StructureKind kind;
        PrSemanticStructure type;
    };
    static const Entry kRoles[] = {
        {"article", StructureKind_Node, PrSemanticStructure_Sect},
        {"banner", StructureKind_Node, PrSemanticStructure_Sect},
        {"blockquote", StructureKind_Node, PrSemanticStructure_BlockQuote},
        {"caption", StructureKind_Node, PrSemanticStructure_Caption},
        {"cell", StructureKind_Node, PrSemanticStructure_TD},
        {"code", StructureKind_Node, PrSemanticStructure_Code},
        {"columnheader", StructureKind_Node, PrSemanticStructure_TH},
        {"complementary", StructureKind_Node, PrSemanticStructure_Aside},
        {"contentinfo", StructureKind_Node, PrSemanticStructure_Sect},
        {"definition", StructureKind_Node, PrSemanticStructure_LBody},
        {"document", StructureKind_Node, PrSemanticStructure_Part},
        {"emphasis", StructureKind_Node, PrSemanticStructure_Em},
        {"figure", StructureKind_Node, PrSemanticStructure_Figure},
        {"form", StructureKind_Node, PrSemanticStructure_Sect},
        {"generic", StructureKind_Contents, PrSemanticStructure_Div},
        {"grid", StructureKind_Node, PrSemanticStructure_Table},
        {"gridcell", StructureKind_Node, PrSemanticStructure_TD},
        {"group", StructureKind_Node, PrSemanticStructure_Div},
        {"image", StructureKind_Leaf, PrSemanticStructure_Figure},
        {"img", StructureKind_Leaf, PrSemanticStructure_Figure},
        {"link", StructureKind_Node, PrSemanticStructure_Link},
        {"list", StructureKind_Node, PrSemanticStructure_L},
        {"listitem", StructureKind_Node, PrSemanticStructure_LI},
        {"main", StructureKind_Node, PrSemanticStructure_Sect},
        {"math", StructureKind_Leaf, PrSemanticStructure_Formula},
        {"navigation", StructureKind_Node, PrSemanticStructure_Sect},
        {"none", StructureKind_Contents, PrSemanticStructure_Div},
        {"note", StructureKind_Node, PrSemanticStructure_Note},
        {"paragraph", StructureKind_Node, PrSemanticStructure_P},
        {"presentation", StructureKind_Contents, PrSemanticStructure_Div},
        {"region", StructureKind_Node, PrSemanticStructure_Sect},
        {"row", StructureKind_Node, PrSemanticStructure_TR},
        {"rowgroup", StructureKind_Node, PrSemanticStructure_TBody},
        {"rowheader", StructureKind_Node, PrSemanticStructure_TH},
        {"search", StructureKind_Node, PrSemanticStructure_Sect},
        {"separator", StructureKind_Skipped, PrSemanticStructure_Artifact},
        {"strong", StructureKind_Node, PrSemanticStructure_Strong},
        {"table", StructureKind_Node, PrSemanticStructure_Table},
        {"term", StructureKind_Node, PrSemanticStructure_Lbl},
    };
    if (token == "heading") {
        // A heading's level is its aria-level, an integer from 1, or the rank of an h1 to h6, or 2
        // (wai-aria-1.2/#heading).
        uint32_t level = 2;
        PrDomTag tag = prDomElementTag(element);
        if (tag >= PrDomTag_H1 && tag <= PrDomTag_H6)
            level = uint32_t(tag - PrDomTag_H1) + 1;
        PrStringView value = prDomElementGetAttribute(element, "aria-level");
        uint32_t given = 0;
        size_t digits = 0;
        for (; value.data != nullptr && digits < value.size && prAsciiIsDigit(value.data[digits]); ++digits) {
            given = given * 10 + uint32_t(value.data[digits] - '0');
            given = given > kPrSemanticMaxLevel ? kPrSemanticMaxLevel : given;
        }
        if (digits != 0 && digits == value.size && given != 0)
            level = given;
        return StructureRole{StructureKind_Node, PrSemanticStructure_Hn, PrSemanticRole_Heading, uint8_t(level)};
    }
    for (const Entry& entry : kRoles) {
        if (entry.name != token)
            continue;
        // None and presentation add no node.
        PrSemanticRole role = prSemanticRoleFromName(token);
        bool presentational = token == "none" || token == "presentation";
        if (role == PrSemanticRole_Count)
            role = PrSemanticRole_Generic;
        return StructureRole{entry.kind, entry.type, role, 0, presentational};
    }
    // Any other role of WAI-ARIA's is a node of its role's structure type.
    PrSemanticRole role = prSemanticRoleFromName(token);
    if (role != PrSemanticRole_Count)
        return StructureRole{StructureKind_Node, PrSemanticStructure_None, role};
    return StructureRole{StructureKind_Contents, PrSemanticStructure_Count};
}

// Returns the number of the attribute, or `fallback` if it is absent or does not read as one.
double numberAttribute(const PrDomElement* element, PrStringView name, double fallback) {
    PrStringView text = prDomElementGetAttribute(element, name);
    double number = 0;
    return text.data != nullptr && text.size != 0 && prF64ParsePrefix(text, &number) == text.size ? number : fallback;
}

// Returns what an input element adds, by its type, as HTML-AAM maps it: a leaf, as its value is its own content.
StructureRole inputRole(const PrDomElement* element) {
    PrDomEventTarget* target = prDomElementAsEventTarget(const_cast<PrDomElement*>(element));
    PrHtmlInputElement* input = prHtmlInputElementQuery(target);
    PrSemanticRole role = PrSemanticRole_Textbox;
    switch (input != nullptr ? prHtmlInputElementType(input) : PrDomInputType(PrDomInputType_Text)) {
        case PrDomInputType_Hidden: return StructureRole{StructureKind_Skipped, PrSemanticStructure_Artifact};
        case PrDomInputType_Search: role = PrSemanticRole_Searchbox; break;
        case PrDomInputType_Number: role = PrSemanticRole_SpinButton; break;
        case PrDomInputType_Range: role = PrSemanticRole_Slider; break;
        case PrDomInputType_Checkbox: role = PrSemanticRole_Checkbox; break;
        case PrDomInputType_Radio: role = PrSemanticRole_Radio; break;
        case PrDomInputType_Color:
        case PrDomInputType_File:
        case PrDomInputType_Submit:
        case PrDomInputType_Image:
        case PrDomInputType_Reset:
        case PrDomInputType_Button:
            role = PrSemanticRole_Button;
            break;
        default: break;
    }
    return StructureRole{StructureKind_Leaf, PrSemanticStructure_Form, role};
}

// Returns true if a table element holds the element, so that a cell, a row or a group of rows of it is a part of a
// table, as HTML-AAM maps them, and not of no corresponding role (html-aam-1.0/#el-td).
bool inTable(const PrDomElement* element) {
    for (PrDomNode* up = prDomNodeParentNode(asNode(element)); up != nullptr; up = prDomNodeParentNode(up)) {
        PrDomElement* ancestor = asElement(up);
        if (ancestor != nullptr && isHtml(ancestor) && prDomElementTag(ancestor) == PrDomTag_Table)
            return true;
    }
    return false;
}

// Returns the role of an HTML element that states none, as HTML-AAM maps it.
StructureRole implicitRole(const PrDomElement* element) {
    auto node = [](PrSemanticStructure type, PrSemanticRole role) { return StructureRole{StructureKind_Node, type, role}; };
    auto generic =
            [](PrSemanticStructure type) { return StructureRole{StructureKind_Node, type, PrSemanticRole_Generic}; };
    PrDomTag tag = prDomElementTag(element);
    switch (tag) {
        case PrDomTag_A: {
            PrStringView href = prDomElementGetAttribute(element, "href");
            if (href.data == nullptr)
                return StructureRole{StructureKind_Contents, PrSemanticStructure_Span};
            return node(PrSemanticStructure_Link, PrSemanticRole_Link);
        }
        case PrDomTag_Abbr: return generic(PrSemanticStructure_Span);
        case PrDomTag_Address: return node(PrSemanticStructure_Div, PrSemanticRole_Group);
        case PrDomTag_Area: {
            if (prDomElementGetAttribute(element, "href").data == nullptr)
                return StructureRole{StructureKind_Contents, PrSemanticStructure_Span};
            return node(PrSemanticStructure_Link, PrSemanticRole_Link);
        }
        case PrDomTag_Article: return node(PrSemanticStructure_Sect, PrSemanticRole_Article);
        case PrDomTag_Footer: return node(PrSemanticStructure_Sect, PrSemanticRole_ContentInfo);
        case PrDomTag_Form: return node(PrSemanticStructure_Sect, PrSemanticRole_Form);
        case PrDomTag_Header: return node(PrSemanticStructure_Sect, PrSemanticRole_Banner);
        case PrDomTag_Main: return node(PrSemanticStructure_Sect, PrSemanticRole_Main);
        case PrDomTag_Nav: return node(PrSemanticStructure_Sect, PrSemanticRole_Navigation);
        case PrDomTag_Search: return node(PrSemanticStructure_Sect, PrSemanticRole_Search);
        case PrDomTag_Section: return node(PrSemanticStructure_Sect, PrSemanticRole_Region);
        case PrDomTag_Aside: return node(PrSemanticStructure_Aside, PrSemanticRole_Complementary);
        case PrDomTag_Blockquote: return node(PrSemanticStructure_BlockQuote, PrSemanticRole_Blockquote);
        case PrDomTag_Caption:
        case PrDomTag_Figcaption:
            return node(PrSemanticStructure_Caption, PrSemanticRole_Caption);
        case PrDomTag_Code: return node(PrSemanticStructure_Code, PrSemanticRole_Code);
        case PrDomTag_Dir:
        case PrDomTag_Dl:
        case PrDomTag_Menu:
        case PrDomTag_Ol:
        case PrDomTag_Ul:
            return node(PrSemanticStructure_L, PrSemanticRole_List);
        case PrDomTag_Dd: return node(PrSemanticStructure_LI, PrSemanticRole_Definition);
        case PrDomTag_Dt: return node(PrSemanticStructure_LI, PrSemanticRole_Term);
        case PrDomTag_Li: return node(PrSemanticStructure_LI, PrSemanticRole_ListItem);
        case PrDomTag_Em: return node(PrSemanticStructure_Em, PrSemanticRole_Emphasis);
        case PrDomTag_Figure: return node(PrSemanticStructure_Figure, PrSemanticRole_Figure);
        case PrDomTag_H1:
        case PrDomTag_H2:
        case PrDomTag_H3:
        case PrDomTag_H4:
        case PrDomTag_H5:
        case PrDomTag_H6: {
            uint8_t level = uint8_t(tag - PrDomTag_H1 + 1);
            return StructureRole{StructureKind_Node, PrSemanticStructure_Hn, PrSemanticRole_Heading, level};
        }
        case PrDomTag_Img:
        case PrDomTag_Svg:
        case PrDomTag_Canvas:
            return StructureRole{StructureKind_Leaf, PrSemanticStructure_Figure, PrSemanticRole_Image};
        case PrDomTag_Math: return StructureRole{StructureKind_Leaf, PrSemanticStructure_Formula, PrSemanticRole_Math};
        case PrDomTag_P: return node(PrSemanticStructure_P, PrSemanticRole_Paragraph);
        case PrDomTag_Pre: return generic(PrSemanticStructure_P);
        case PrDomTag_Q: return generic(PrSemanticStructure_Quote);
        case PrDomTag_Rb: return generic(PrSemanticStructure_RB);
        case PrDomTag_Rp: return generic(PrSemanticStructure_RP);
        case PrDomTag_Rt: return generic(PrSemanticStructure_RT);
        case PrDomTag_Ruby: return generic(PrSemanticStructure_Ruby);
        case PrDomTag_Strong: return node(PrSemanticStructure_Strong, PrSemanticRole_Strong);
        case PrDomTag_Table: return node(PrSemanticStructure_Table, PrSemanticRole_Table);
        // The parts of a table outside one have no corresponding role, and their content is their parent's.
        case PrDomTag_Tbody:
        case PrDomTag_Td:
        case PrDomTag_Tfoot:
        case PrDomTag_Th:
        case PrDomTag_Thead:
        case PrDomTag_Tr: {
            if (!inTable(element))
                return StructureRole{StructureKind_Contents, PrSemanticStructure_Span};
            switch (tag) {
                case PrDomTag_Tbody: return node(PrSemanticStructure_TBody, PrSemanticRole_RowGroup);
                case PrDomTag_Td: return node(PrSemanticStructure_TD, PrSemanticRole_Cell);
                case PrDomTag_Tfoot: return node(PrSemanticStructure_TFoot, PrSemanticRole_RowGroup);
                case PrDomTag_Th: return node(PrSemanticStructure_TH, PrSemanticRole_ColumnHeader);
                case PrDomTag_Thead: return node(PrSemanticStructure_THead, PrSemanticRole_RowGroup);
                default: return node(PrSemanticStructure_TR, PrSemanticRole_Row);
            }
        }
        // Form controls, which are PDF's form fields: a control whose content is its label holds it, and one that shows
        // a value of its own is a leaf.
        case PrDomTag_Button: return node(PrSemanticStructure_Form, PrSemanticRole_Button);
        case PrDomTag_Summary: return node(PrSemanticStructure_Form, PrSemanticRole_Button);
        case PrDomTag_Input: return inputRole(element);
        case PrDomTag_Textarea: return StructureRole{
            StructureKind_Leaf, PrSemanticStructure_Form,
            PrSemanticRole_Textbox,
        };
        case PrDomTag_Select: {
            bool list = prDomElementHasAttribute(element, "multiple") || numberAttribute(element, "size", 0) > 1;
            return node(PrSemanticStructure_Form, list ? PrSemanticRole_Listbox : PrSemanticRole_Combobox);
        }
        case PrDomTag_Option: return node(PrSemanticStructure_Form, PrSemanticRole_Option);
        case PrDomTag_Optgroup: return node(PrSemanticStructure_Div, PrSemanticRole_Group);
        case PrDomTag_Progress:
            return StructureRole{StructureKind_Leaf, PrSemanticStructure_Form, PrSemanticRole_ProgressBar};
        case PrDomTag_Meter: return StructureRole{StructureKind_Leaf, PrSemanticStructure_Form, PrSemanticRole_Meter};
        case PrDomTag_Output: return node(PrSemanticStructure_Span, PrSemanticRole_Status);
        case PrDomTag_Details:
        case PrDomTag_Fieldset:
            return node(PrSemanticStructure_Div, PrSemanticRole_Group);
        case PrDomTag_Dialog: return node(PrSemanticStructure_Div, PrSemanticRole_Dialog);
        case PrDomTag_Datalist: return StructureRole{StructureKind_Skipped, PrSemanticStructure_Artifact};
        // Elements whose content a reader never reads, and separators, which are decoration.
        case PrDomTag_Head:
        case PrDomTag_Hr:
        case PrDomTag_Noscript:
        case PrDomTag_Script:
        case PrDomTag_Style:
        case PrDomTag_Template:
        case PrDomTag_Title:
            return StructureRole{StructureKind_Skipped, PrSemanticStructure_Artifact};
        default: return StructureRole{StructureKind_Contents, PrSemanticStructure_Div};
    }
}

StructureRole roleOf(const PrDomElement* element) {
    PrStringView roles = prDomElementGetAttribute(element, "role");
    for (size_t at = 0; roles.data != nullptr && at < roles.size;) {
        while (at < roles.size && prAsciiIsSpace(roles.data[at]))
            ++at;
        size_t start = at;
        while (at < roles.size && !prAsciiIsSpace(roles.data[at]))
            ++at;
        if (at == start)
            break;
        // Role tokens compare without regard to ASCII case.
        char lowered[32];
        size_t size = at - start;
        if (size > sizeof(lowered))
            continue;
        for (size_t i = 0; i < size; ++i)
            lowered[i] = prAsciiLower(roles.data[start + i]);
        StructureRole role = explicitRole(PrStringView{lowered, size}, element);
        if (role.type != PrSemanticStructure_Count)
            return role;
    }
    if (!isHtml(element)) {
        // The outermost svg element of HTML content is an image, and so is a math element.
        PrDomTag tag = prDomElementTag(element);
        if (tag == PrDomTag_Svg || tag == PrDomTag_Math)
            return implicitRole(element);
        return StructureRole{StructureKind_Contents, PrSemanticStructure_Div};
    }
    return implicitRole(element);
}

// Returns true if the element's box is a block in its parent's flow, by the display that HTML's rendering gives it.
bool isBlockLevel(const PrDomElement* element) {
    switch (prDomElementTag(element)) {
        case PrDomTag_Address:
        case PrDomTag_Article:
        case PrDomTag_Aside:
        case PrDomTag_Blockquote:
        case PrDomTag_Center:
        case PrDomTag_Dd:
        case PrDomTag_Details:
        case PrDomTag_Dialog:
        case PrDomTag_Div:
        case PrDomTag_Dl:
        case PrDomTag_Dt:
        case PrDomTag_Fieldset:
        case PrDomTag_Figcaption:
        case PrDomTag_Figure:
        case PrDomTag_Footer:
        case PrDomTag_Form:
        case PrDomTag_H1:
        case PrDomTag_H2:
        case PrDomTag_H3:
        case PrDomTag_H4:
        case PrDomTag_H5:
        case PrDomTag_H6:
        case PrDomTag_Header:
        case PrDomTag_Hgroup:
        case PrDomTag_Hr:
        case PrDomTag_Legend:
        case PrDomTag_Li:
        case PrDomTag_Main:
        case PrDomTag_Menu:
        case PrDomTag_Nav:
        case PrDomTag_Ol:
        case PrDomTag_P:
        case PrDomTag_Pre:
        case PrDomTag_Search:
        case PrDomTag_Section:
        case PrDomTag_Summary:
        case PrDomTag_Table:
        case PrDomTag_Ul:
            return isHtml(element);
        default:
            return false;
    }
}

// Returns true if the element is block-level, or holds a block-level element through elements that are not: content
// that a paragraph cannot hold, which splits the paragraph around it, as a block splits the inline box that holds it
// (CSS2/visuren.html#anonymous-block-level).
bool breaksParagraph(const PrDomElement* element) {
    if (isBlockLevel(element))
        return true;
    for (PrDomNode* child = prDomNodeFirstChild(asNode(element)); child != nullptr; child = prDomNodeNextSibling(child)) {
        const PrDomElement* inner = asElement(child);
        if (inner != nullptr && breaksParagraph(inner))
            return true;
    }
    return false;
}

// Returns true if content of the type holds paragraphs, so that text directly in it takes a paragraph of its own.
bool isGrouping(PrSemanticStructure type) {
    switch (type) {
        case PrSemanticStructure_Document:
        case PrSemanticStructure_DocumentFragment:
        case PrSemanticStructure_Part:
        case PrSemanticStructure_Sect:
        case PrSemanticStructure_Div:
        case PrSemanticStructure_Aside:
        case PrSemanticStructure_BlockQuote:
        case PrSemanticStructure_Note:
            return true;
        default:
            return false;
    }
}

// Writes the element's accessible name to `out`: from aria-labelledby, aria-label, the alternative text of an image, or
// its title, in that order (accname-1.2/#computation-steps). Content is the name of no element here, since the content
// of a node that holds content is in the structure. Returns true if the attribute is present and is `token`, ASCII
// case-insensitively, as ARIA's true and mixed are.
bool attributeIs(const PrDomElement* element, PrStringView name, PrStringView token) {
    PrStringView value = prDomElementGetAttribute(element, name);
    return value.data != nullptr && prAsciiEqualsFold(value, token);
}

// The state of one computation of a text alternative (accname-1.2/#computation-steps): the element whose name it is,
// and the elements that it has consulted, each consulted once.
struct NameComputation {
    const StructurePass* pass;
    const PrDomElement* root;
    RawArray<const PrDomElement*> visited;
};

// How the computation reached the current node: within an aria-labelledby traversal, within name from content or a
// native label's content, and whether the node that the traversal or the label started from was hidden, which lets
// hidden nodes below it count.
struct NameStep {
    bool labelledBy = false;
    bool content = false;
    bool hiddenRoot = false;
};

void textAlternative(NameComputation& c, const PrDomElement* element, NameStep step, RawArray<char>& out);

// Appends `text` to `out`, which joins the parts of a name, as they are: the whitespace is collapsed at the end.
void appendText(RawArray<char>& out, PrStringView text) {
    if (text.size != 0)
        out.append(text.data, uint32_t(text.size));
}

// Returns true if the element's box is inline-level as it is styled, so that its text runs on with its siblings', or,
// without a presentation, as HTML's rendering styles it. Name from content separates the text of block-level boxes with
// spaces, so that the words of separate blocks stay apart (w3c/accname#225).
bool inlineLevel(const StructurePass& pass, const PrDomElement* element) {
    const CssComputedStyle* style = pass.presentation != nullptr ? cssPresentationStyle(pass.presentation, element) : nullptr;
    if (style == nullptr)
        return !isBlockLevel(element);
    CssValueRun display = cssComputedValue(style, PrCssProperty_Display);
    for (uint32_t i = 0; i < display.count; ++i) {
        static const PrCssKeyword kInline[] = {
            PrCssKeyword_Inline, PrCssKeyword_InlineBlock, PrCssKeyword_InlineFlex, PrCssKeyword_InlineGrid,
            PrCssKeyword_InlineTable, PrCssKeyword_Contents, PrCssKeyword_Ruby, PrCssKeyword_RubyBase,
            PrCssKeyword_RubyText,
        };
        for (PrCssKeyword keyword : kInline) {
            if (cssValueIsKeyword(&display.values[i], keyword))
                return true;
        }
    }
    return false;
}

// Returns true if the input's type takes text that the user types, whose value is its name as an embedded control.
bool typedInput(PrDomInputType type) {
    switch (type) {
        case PrDomInputType_Text:
        case PrDomInputType_Search:
        case PrDomInputType_Tel:
        case PrDomInputType_Url:
        case PrDomInputType_Email:
        case PrDomInputType_Password:
            return true;
        default:
            return false;
    }
}

// Appends the text alternatives of the element's children, each block-level one set apart by spaces (Name From Content,
// accname-1.2/#comp_name_from_content).
void contentText(NameComputation& c, const PrDomElement* element, NameStep step, RawArray<char>& out) {
    NameStep inner = step;
    inner.content = true;
    for (PrDomNode* child = prDomNodeFirstChild(asNode(element)); child != nullptr; child = prDomNodeNextSibling(child)) {
        // A text node is hidden with its parent element, whose computation never reaches it then.
        if (prDomNodeType(child) == PrDomNodeType_Text) {
            if (PrDomCharacterData* text = prDomCharacterDataQuery(prDomNodeAsEventTarget(child)))
                appendText(out, prDomCharacterDataData(text));
            continue;
        }
        PrDomElement* sub = asElement(child);
        if (sub == nullptr)
            continue;
        bool block = !inlineLevel(*c.pass, sub);
        if (block)
            out.push(' ');
        textAlternative(c, sub, inner, out);
        if (block)
            out.push(' ');
    }
}

// Appends the text alternative of the element that `id` names, as aria-labelledby reaches it, and returns true if it
// named one.
void labelledByText(NameComputation& c, PrStringView ids, RawArray<char>& out) {
    for (size_t at = 0; at < ids.size;) {
        while (at < ids.size && prAsciiIsSpace(ids.data[at]))
            ++at;
        size_t start = at;
        while (at < ids.size && !prAsciiIsSpace(ids.data[at]))
            ++at;
        if (at == start)
            break;
        PrDomElement* labelling = prDomNodeGetElementById(prDomDocumentAsNode(c.pass->document),
            PrStringView{ids.data + start, at - start});
        if (labelling == nullptr)
            continue;
        NameStep step{.labelledBy = true, .hiddenRoot = isHidden(*c.pass, labelling)};
        RawArray<char> part;
        textAlternative(c, labelling, step, part);
        out.push(' ');
        out.append(part.data, part.count);
        part.reset();
    }
}

// Returns true if aria-labelledby names at least one element.
bool labelledByAny(const NameComputation& c, PrStringView ids) {
    for (size_t at = 0; at < ids.size;) {
        while (at < ids.size && prAsciiIsSpace(ids.data[at]))
            ++at;
        size_t start = at;
        while (at < ids.size && !prAsciiIsSpace(ids.data[at]))
            ++at;
        if (at != start &&
                prDomNodeGetElementById(prDomDocumentAsNode(c.pass->document), PrStringView{ids.data + start, at - start}))
            return true;
    }
    return false;
}

// Appends the text of every label of the element (html/#the-label-element), in tree order, each computed as a native
// label's content.
void labelsText(NameComputation& c, const PrDomElement* element, NameStep step, RawArray<char>& out) {
    PrDomNode* root = domNodeRoot(asNode(element));
    for (PrDomNode* node = root; node != nullptr; node = domNodeNext(root, node)) {
        PrDomElement* label = asElement(node);
        // A label that is hidden names nothing: a reader of the page does not perceive it.
        if (label == nullptr || prDomElementTag(label) != PrDomTag_Label || !isHtml(label) ||
                domLabeledControl(label) != element || isHidden(*c.pass, label))
            continue;
        NameStep inner = step;
        inner.content = true;
        out.push(' ');
        RawArray<char> part;
        // The label's own aria-label and labelledby do not apply: its content does (html-aam-1.0/#input-type-text).
        contentText(c, label, inner, part);
        out.append(part.data, part.count);
        out.push(' ');
        part.reset();
    }
}

// Appends the text alternative of the first child element of `element` that is `tag`, as a legend, a caption or a
// figcaption names its parent (html-aam-1.0/#accessible-name-computations-by-html-element).
bool childText(NameComputation& c, const PrDomElement* element, PrDomTag tag, NameStep step, RawArray<char>& out) {
    for (PrDomNode* child = prDomNodeFirstChild(asNode(element)); child != nullptr; child = prDomNodeNextSibling(child)) {
        PrDomElement* sub = asElement(child);
        if (sub == nullptr || prDomElementTag(sub) != tag || !isHtml(sub))
            continue;
        NameStep inner = step;
        inner.content = true;
        uint32_t before = out.count;
        textAlternative(c, sub, inner, out);
        return out.count != before;
    }
    return false;
}

// Returns true if `out` holds more than whitespace from `from` on.
bool named(const RawArray<char>& out, uint32_t from) {
    return !isBlank(PrStringView{out.data + from, out.count - from});
}

// Appends the text alternative that HTML gives the element (Host Language Label, accname-1.2/#comp_host_language_label,
// as html-aam-1.0/#accessible-name-computations-by-html-element maps it), and returns true if it gave one.
bool hostLanguageText(NameComputation& c, const PrDomElement* element, NameStep step, RawArray<char>& out) {
    if (!isHtml(element))
        return false;
    uint32_t from = out.count;
    PrDomTag tag = prDomElementTag(element);
    PrDomEventTarget* target = prDomElementAsEventTarget(const_cast<PrDomElement*>(element));
    switch (tag) {
        case PrDomTag_Input: {
            PrHtmlInputElement* input = prHtmlInputElementQuery(target);
            PrDomInputType type =
                input != nullptr ? prHtmlInputElementType(input) : PrDomInputType(PrDomInputType_Text);
            if (type != PrDomInputType_Hidden)
                labelsText(c, element, step, out);
            if (named(out, from))
                return true;
            if (type == PrDomInputType_Image) {
                PrStringView alt = prDomElementGetAttribute(element, "alt");
                if (alt.data != nullptr) {
                    appendText(out, alt);
                    return true;
                }
            }
            if (type == PrDomInputType_Submit || type == PrDomInputType_Reset || type == PrDomInputType_Button ||
                    type == PrDomInputType_Image) {
                PrStringView value = prDomElementGetAttribute(element, "value");
                if (value.data != nullptr && type != PrDomInputType_Image) {
                    appendText(out, value);
                    return true;
                }
                // A submit button and a reset button are named by the labels that they show without a value
                // (html/#the-input-element).
                PrStringView title = prDomElementGetAttribute(element, "title");
                if ((title.data == nullptr || isBlank(title)) && type != PrDomInputType_Button) {
                    appendText(out, type == PrDomInputType_Reset ? "Reset" : "Submit");
                    return true;
                }
            }
            return false;
        }
        case PrDomTag_Button:
        case PrDomTag_Select:
        case PrDomTag_Textarea:
        case PrDomTag_Meter:
        case PrDomTag_Output:
        case PrDomTag_Progress:
            labelsText(c, element, step, out);
            return named(out, from);
        case PrDomTag_Img:
        case PrDomTag_Area: {
            PrStringView alt = prDomElementGetAttribute(element, "alt");
            if (alt.data == nullptr)
                return false;
            appendText(out, alt);
            return true;
        }
        case PrDomTag_Fieldset: return childText(c, element, PrDomTag_Legend, step, out);
        case PrDomTag_Table: return childText(c, element, PrDomTag_Caption, step, out);
        case PrDomTag_Figure: return childText(c, element, PrDomTag_Figcaption, step, out);
        case PrDomTag_Optgroup: {
            PrStringView label = prDomElementGetAttribute(element, "label");
            if (label.data == nullptr)
                return false;
            appendText(out, label);
            return named(out, from);
        }
        default: return false;
    }
}

// Appends the value of an embedded control, as the label of another widget holds it (Embedded Control,
// accname-1.2/#comp_embedded_control), and returns true if the element is one.
bool embeddedControlText(NameComputation& c, const PrDomElement* element, PrSemanticRole role, RawArray<char>& out) {
    PrDomEventTarget* target = prDomElementAsEventTarget(const_cast<PrDomElement*>(element));
    PrHtmlInputElement* input = prHtmlInputElementQuery(target);
    PrDomInputType type = input != nullptr ? prHtmlInputElementType(input) : PrDomInputType_Count;
    if (role == PrSemanticRole_Textbox || role == PrSemanticRole_Searchbox) {
        PrRawString value = prRawStringNull();
        if (input != nullptr && typedInput(type))
            value = prHtmlInputElementValue(input);
        else if (PrHtmlTextAreaElement* area = prHtmlTextAreaElementQuery(target))
            value = prHtmlTextAreaElementValue(area);
        else
            value = prDomNodeTextContent(asNode(element));
        appendText(out, prRawStringView(&value));
        prRawStringReset(&value);
        return true;
    }
    if (role == PrSemanticRole_Combobox || role == PrSemanticRole_Listbox) {
        // The chosen option: a select's first selected option, or an option that aria-selected selects.
        PrDomNode* subtree = asNode(element);
        for (PrDomNode* node = domNodeNext(subtree, subtree); node != nullptr; node = domNodeNext(subtree, node)) {
            PrDomElement* option = asElement(node);
            if (option == nullptr)
                continue;
            PrHtmlOptionElement* html = prHtmlOptionElementQuery(prDomElementAsEventTarget(option));
            bool chosen = html != nullptr ? prHtmlOptionElementSelected(html) : attributeIs(option, "aria-selected", "true");
            if (!chosen)
                continue;
            NameStep step{.content = true};
            textAlternative(c, option, step, out);
            return true;
        }
        if (input != nullptr) {
            PrRawString value = prHtmlInputElementValue(input);
            appendText(out, prRawStringView(&value));
            prRawStringReset(&value);
        }
        return true;
    }
    if (role == PrSemanticRole_Slider || role == PrSemanticRole_SpinButton || role == PrSemanticRole_ProgressBar ||
            role == PrSemanticRole_Scrollbar || role == PrSemanticRole_Meter) {
        PrStringView text = prDomElementGetAttribute(element, "aria-valuetext");
        if (text.data == nullptr)
            text = prDomElementGetAttribute(element, "aria-valuenow");
        if (text.data != nullptr) {
            appendText(out, text);
        } else if (input != nullptr) {
            PrRawString value = prHtmlInputElementValue(input);
            appendText(out, prRawStringView(&value));
            prRawStringReset(&value);
        }
        return true;
    }
    return false;
}

// Appends the text alternative of the element (accname-1.2/#computation-steps).
void textAlternative(NameComputation& c, const PrDomElement* element, NameStep step, RawArray<char>& out) {
    // Each element is consulted once, except that aria-labelledby may name the element whose name is computed, or one
    // that the computation passed through.
    if (!step.labelledBy || step.content) {
        if (c.visited.contains(element))
            return;
    }
    c.visited.push(element);
    const StructurePass& pass = *c.pass;

    // Hidden Not Referenced, below the element whose name is computed, which has its name even while it is hidden.
    if (element != c.root && !step.hiddenRoot && isHidden(pass, element))
        return;

    // LabelledBy.
    PrStringView ids = prDomElementGetAttribute(element, "aria-labelledby");
    if (!step.labelledBy && ids.data != nullptr && labelledByAny(c, ids)) {
        uint32_t from = out.count;
        labelledByText(c, ids, out);
        if (named(out, from))
            return;
        out.count = from;
    }

    StructureRole role = roleOf(element);

    // Embedded Control.
    bool embedded = element != c.root && (step.content || step.labelledBy);
    if (embedded) {
        uint32_t from = out.count;
        if (embeddedControlText(c, element, role.role, out))
            return;
        out.count = from;
    }

    // AriaLabel.
    PrStringView label = prDomElementGetAttribute(element, "aria-label");
    if (label.data != nullptr && !isBlank(label)) {
        appendText(out, label);
        return;
    }

    // Host Language Label, unless the element is presentational.
    if (!role.presentational) {
        uint32_t from = out.count;
        // An empty alt is an image's whole name: it is decoration.
        if (hostLanguageText(c, element, step, out))
            return;
        out.count = from;
    }

    // Name From Content.
    if (prSemanticRoleNamedFromContent(role.role) || step.labelledBy || step.content) {
        uint32_t from = out.count;
        contentText(c, element, step, out);
        if (named(out, from))
            return;
        out.count = from;
    }

    // Tooltip Attribute, and then a text control's placeholder (html-aam-1.0/#input-type-text).
    PrStringView title = prDomElementGetAttribute(element, "title");
    if (title.data != nullptr && !isBlank(title)) {
        appendText(out, title);
        return;
    }
    if (element == c.root) {
        PrDomTag tag = prDomElementTag(element);
        if (isHtml(element) && (tag == PrDomTag_Input || tag == PrDomTag_Textarea)) {
            PrStringView placeholder = prDomElementGetAttribute(element, "placeholder");
            if (placeholder.data != nullptr && !isBlank(placeholder)) {
                appendText(out, placeholder);
                return;
            }
        }
        PrStringView placeholder = prDomElementGetAttribute(element, "aria-placeholder");
        if (placeholder.data != nullptr)
            appendText(out, placeholder);
    }
}

// Writes the element's accessible name to `out`, its whitespace collapsed (accname-1.2/#mapping_additional_nd_te).
void nameOf(const StructurePass& pass, const PrDomElement* element, RawArray<char>& out) {
    out.clear();
    NameComputation c{.pass = &pass, .root = element};
    RawArray<char> text;
    textAlternative(c, element, NameStep{}, text);
    collapse(PrStringView{text.data, text.count}, out);
    text.reset();
    c.visited.reset();
}

// Returns the key of the first text in the element's subtree, in tree order, that renders, or zero.
uint64_t firstTextKey(const StructurePass& pass, PrDomNode* node) {
    for (PrDomNode* child = prDomNodeFirstChild(node); child != nullptr; child = prDomNodeNextSibling(child)) {
        if (prDomNodeType(child) == PrDomNodeType_Text) {
            PrDomCharacterData* text = prDomCharacterDataQuery(prDomNodeAsEventTarget(child));
            if (text != nullptr && !isBlank(prDomCharacterDataData(text)) && (pass.presentation == nullptr ||
                    prCssPresentationLayoutNode(pass.presentation, child) != kPrLayoutNodeNone))
                return keyOf(child);
            continue;
        }
        if (uint64_t key = firstTextKey(pass, child))
            return key;
    }
    return 0;
}

// Returns the key of the first element that `ids`, a list of ids that whitespace separates, names, or zero if it names
// none, as aria-controls and aria-activedescendant name the elements that an element relates to.
uint64_t referencedKey(const StructurePass& pass, PrStringView ids) {
    for (size_t at = 0; at < ids.size;) {
        while (at < ids.size && prAsciiIsSpace(ids.data[at]))
            ++at;
        size_t start = at;
        while (at < ids.size && !prAsciiIsSpace(ids.data[at]))
            ++at;
        if (at == start)
            break;
        PrDomElement* target =
            prDomNodeGetElementById(prDomDocumentAsNode(pass.document), PrStringView{ids.data + start, at - start});
        if (target != nullptr)
            return keyOf(asNode(target));
    }
    return 0;
}

// Fills in what a node of the element's type carries beyond its content.
void describe(StructurePass& pass, const PrDomElement* element, PrSemanticNodeDesc& desc, RawArray<char>& name,
        RawArray<char>& title, PrRawString& uri) {
    PrSemanticStructure type = prSemanticNodeStructure(&desc);
    if (type == PrSemanticStructure_Link && isHtml(element)) {
        uri = prHtmlHyperlinkComponent(element, PrUrlComponent_Href);
        PrStringView href = prRawStringView(&uri);
        // A link to a fragment of the document leads to the first text of the element that the fragment indicates.
        size_t hash = 0;
        while (hash < href.size && href.data[hash] != '#')
            ++hash;
        PrStringView base = prRawStringView(&pass.documentUrl);
        desc.uri = href;
        if (hash < href.size && hash == base.size && prMemEquals(href.data, base.data, hash)) {
            PrStringView fragment{href.data + hash + 1, href.size - hash - 1};
            PrDomElement* target = prDomNodeGetElementById(prDomDocumentAsNode(pass.document), fragment);
            if (target != nullptr)
                desc.destination.key = firstTextKey(pass, asNode(target));
            if (desc.destination.key != 0) {
                desc.destination.name = fragment;
                desc.uri = PrStringView{};
            }
        }
    }
    desc.controls = referencedKey(pass, prDomElementGetAttribute(element, "aria-controls"));
    // aria-activedescendant names one element, which its value is the id of.
    PrStringView active = prDomElementGetAttribute(element, "aria-activedescendant");
    if (active.size != 0) {
        PrDomElement* target = prDomNodeGetElementById(prDomDocumentAsNode(pass.document), active);
        desc.activeDescendant = target != nullptr ? keyOf(asNode(target)) : 0;
    }
    nameOf(pass, element, name);
    if (name.count != 0)
        desc.name = PrStringView{name.data, name.count};
    if (prDomElementTag(element) == PrDomTag_Abbr && isHtml(element)) {
        PrStringView expansion = prDomElementGetAttribute(element, "title");
        if (expansion.data != nullptr)
            desc.expansion = expansion;
    }
    if (type == PrSemanticStructure_Hn || type == PrSemanticStructure_H) {
        PrRawString text = prDomNodeTextContent(asNode(element));
        collapse(prRawStringView(&text), title);
        prRawStringReset(&text);
        desc.title = PrStringView{title.data, title.count};
    }
    if (type == PrSemanticStructure_TH || type == PrSemanticStructure_TD) {
        auto number = [&](PrStringView attribute) {
            PrStringView value = prDomElementGetAttribute(element, attribute);
            uint32_t n = 0;
            for (size_t i = 0; value.data != nullptr && i < value.size && prAsciiIsDigit(value.data[i]) && n < 10000; ++i)
                n = n * 10 + uint32_t(value.data[i] - '0');
            return n;
        };
        desc.columnSpan = number("colspan");
        desc.rowSpan = number("rowspan");
        PrStringView scope = prDomElementGetAttribute(element, "scope");
        if (scope.data != nullptr) {
            if (prAsciiEqualsFold(scope, "row") || prAsciiEqualsFold(scope, "rowgroup"))
                desc.headerScope = PrSemanticScope_Row;
            else if (prAsciiEqualsFold(scope, "col") || prAsciiEqualsFold(scope, "colgroup"))
                desc.headerScope = PrSemanticScope_Column;
        }
    }
}

// Returns `box`, in CSS px of the viewport as painted, clipped to the viewport, or empty if none of it is there.
PrRect inViewport(const StructurePass& pass, PrDomRect box) {
    double width = prHtmlWindowInnerWidth(pass.window);
    double height = prHtmlWindowInnerHeight(pass.window);
    double left = box.x > 0 ? box.x : 0;
    double top = box.y > 0 ? box.y : 0;
    double right = box.x + box.width < width ? box.x + box.width : width;
    double bottom = box.y + box.height < height ? box.y + box.height : height;
    if (right <= left || bottom <= top)
        return PrRect{};
    return PrRect{float(left), float(top), float(right), float(bottom)};
}

// Returns the element's bounds in the viewport, clipped to it, or empty if it shows none of itself there.
PrRect viewportBounds(const StructurePass& pass, const PrDomElement* element) {
    return inViewport(pass, prCssElementGetBoundingClientRect(const_cast<PrDomElement*>(element)));
}

// Returns the bounds of a text's own boxes, its parts on lines, in the viewport, clipped to it, or empty if it shows
// none of itself there. A paged view's boxes are where its pages show them.
PrRect textBounds(const StructurePass& pass, PrDomNode* text) {
    PrLayoutNode node = prCssPresentationLayoutNode(pass.presentation, text);
    if (node == kPrLayoutNodeNone)
        return PrRect{};
    PrRect box = prLayoutRectToPx(
        prLayoutNodeBounds(prCssPresentationTree(pass.presentation), node, PrLayoutCoordinates_Viewport));
    PrDomRect rect{double(box.left), double(box.top), double(prRectWidth(box)), double(prRectHeight(box))};
    return inViewport(pass, rect);
}

// Gives each node that the pass appended from `first` on without an element of its own, as a paragraph that gathers
// inline content or a list item's body, the bounds of what it holds: its keys' and its descendants', so that it shows
// where its content does.
void boundContainers(PrSemanticTree* tree, PrSemanticNode first) {
    uint32_t count = prSemanticTreeNodeCount(tree);
    if (first >= count)
        return;
    RawArray<PrRect> held;
    held.resizeZeroed(count - first);
    // A node comes after its parent, so each node's content is gathered before its parent takes it.
    for (PrSemanticNode node = count; node-- > first;) {
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(tree, node);
        PrRect shown = prRectUnion(desc.bounds, held.data[node - first]);
        for (uint32_t i = 0, items = prSemanticTreeItemCount(tree, node); i < items; ++i) {
            PrSemanticItem item = prSemanticTreeItem(tree, node, i);
            if (item.node == kPrSemanticNodeNone)
                shown = prRectUnion(shown, item.bounds);
        }
        if (desc.key == 0 && prRectIsEmpty(desc.bounds) && !prRectIsEmpty(shown)) {
            desc.bounds = shown;
            prSemanticTreeNodeSetDesc(tree, node, &desc);
        }
        PrSemanticNode parent = prSemanticTreeNodeParent(tree, node);
        if (parent != kPrSemanticNodeNone && parent >= first)
            held.data[parent - first] = prRectUnion(held.data[parent - first], shown);
    }
    held.reset();
}

// Gives the node of `element` what a user finds of it beside its structure: its key, the states that the element and
// its ARIA attributes give it, the value of a form control, which `value` holds, a ranged value, the actions that its
// role answers, and its bounds if the pass shows them.
void describeState(const StructurePass& pass, const PrDomElement* element, PrSemanticNodeDesc& desc, PrRawString& value) {
    desc.key = keyOf(asNode(element));
    PrDomEventTarget* target = prDomElementAsEventTarget(const_cast<PrDomElement*>(element));
    PrSemanticStateFlags states = 0;
    if (htmlFocusable(element))
        states |= PrSemanticStateFlag_Focusable;
    if (element == pass.focused)
        states |= PrSemanticStateFlag_Focused;
    if (domElementDisabled(element) || attributeIs(element, "aria-disabled", "true"))
        states |= PrSemanticStateFlag_Disabled;
    if (domElementRequirement(element) == DomRequirement_Required || attributeIs(element, "aria-required", "true"))
        states |= PrSemanticStateFlag_Required;
    PrStringView invalid = prDomElementGetAttribute(element, "aria-invalid");
    if (invalid.data != nullptr && invalid.size != 0 && !prAsciiEqualsFold(invalid, "false"))
        states |= PrSemanticStateFlag_Invalid;
    // An option's checkedness is its selectedness, which ARIA states as selected.
    PrHtmlOptionElement* option = prHtmlOptionElementQuery(target);
    DomCheckedFlags checked = option != nullptr ? DomCheckedFlags(0) : domElementCheckedness(element);
    if (checked != 0 || prDomElementHasAttribute(element, "aria-checked")) {
        states |= PrSemanticStateFlag_Checkable;
        if ((checked & DomCheckedFlag_Checked) != 0 || attributeIs(element, "aria-checked", "true"))
            states |= PrSemanticStateFlag_Checked;
        if ((checked & DomCheckedFlag_Indeterminate) != 0 || attributeIs(element, "aria-checked", "mixed"))
            states |= PrSemanticStateFlag_Mixed;
    }
    if (prDomElementHasAttribute(element, "aria-pressed")) {
        states |= PrSemanticStateFlag_Pressable;
        if (attributeIs(element, "aria-pressed", "true"))
            states |= PrSemanticStateFlag_Pressed;
    }
    // A details element's summary expands and collapses it.
    bool summary = htmlSummaryActivates(element);
    if (summary || prDomElementHasAttribute(element, "aria-expanded")) {
        PrDomElement* details = summary ? asElement(prDomNodeParentNode(asNode(element))) : nullptr;
        bool open = attributeIs(element, "aria-expanded", "true");
        if (details != nullptr)
            open = prDomElementHasAttribute(details, "open");
        states |= PrSemanticStateFlag_Expandable | (open ? PrSemanticStateFlag_Expanded : 0);
    }
    if (option != nullptr || prDomElementHasAttribute(element, "aria-selected")) {
        bool selected = option != nullptr ? prHtmlOptionElementSelected(option) : attributeIs(element, "aria-selected", "true");
        states |= PrSemanticStateFlag_Selectable | (selected ? PrSemanticStateFlag_Selected : 0);
    }
    if (attributeIs(element, "aria-modal", "true"))
        states |= PrSemanticStateFlag_Modal;
    if (attributeIs(element, "aria-orientation", "vertical"))
        states |= PrSemanticStateFlag_Vertical;
    if (attributeIs(element, "aria-busy", "true"))
        states |= PrSemanticStateFlag_Busy;

    // A form control's value, and a ranged value.
    PrHtmlInputElement* input = prHtmlInputElementQuery(target);
    PrHtmlTextAreaElement* area = prHtmlTextAreaElementQuery(target);
    PrHtmlSelectElement* select = prHtmlSelectElementQuery(target);
    PrHtmlProgressElement* progress = prHtmlProgressElementQuery(target);
    PrHtmlMeterElement* meter = prHtmlMeterElementQuery(target);
    PrDomInputType type = input != nullptr ? prHtmlInputElementType(input) : PrDomInputType_Count;
    bool ranged = type == PrDomInputType_Range || type == PrDomInputType_Number;
    if (ranged) {
        states |= PrSemanticStateFlag_Ranged;
        bool range = type == PrDomInputType_Range;
        desc.range = PrSemanticRange{
            .now = prHtmlInputElementValueAsNumber(input),
            .min = numberAttribute(element, "min", range ? 0 : kPrF64Nan),
            .max = numberAttribute(element, "max", range ? 100 : kPrF64Nan),
        };
    } else if (progress != nullptr) {
        if (prHtmlProgressElementPosition(progress) < 0) {
            states |= PrSemanticStateFlag_Busy;
        } else {
            states |= PrSemanticStateFlag_Ranged;
            desc.range = PrSemanticRange{
                .now = prHtmlProgressElementValue(progress),
                .min = 0,
                .max = prHtmlProgressElementMax(progress),
            };
        }
    } else if (meter != nullptr) {
        PrHtmlMeterValues values = prHtmlMeterElementValues(meter);
        states |= PrSemanticStateFlag_Ranged;
        desc.range = PrSemanticRange{.now = values.value, .min = values.min, .max = values.max};
    } else if (prDomElementHasAttribute(element, "aria-valuenow")) {
        states |= PrSemanticStateFlag_Ranged;
        desc.range = PrSemanticRange{
            .now = numberAttribute(element, "aria-valuenow", kPrF64Nan),
            .min = numberAttribute(element, "aria-valuemin", kPrF64Nan),
            .max = numberAttribute(element, "aria-valuemax", kPrF64Nan),
        };
    }
    // A password's value is not shown, nor that of a control that is a button or a check.
    bool textual = input != nullptr && type != PrDomInputType_Password && type != PrDomInputType_Hidden &&
        type != PrDomInputType_Checkbox && type != PrDomInputType_Radio && type != PrDomInputType_File &&
        type != PrDomInputType_Submit && type != PrDomInputType_Image && type != PrDomInputType_Reset &&
        type != PrDomInputType_Button && !ranged;
    if (textual)
        value = prHtmlInputElementValue(input);
    else if (area != nullptr)
        value = prHtmlTextAreaElementValue(area);
    else if (select != nullptr)
        value = prHtmlSelectElementValue(select);
    if (!prRawStringIsNull(&value))
        desc.value = prRawStringView(&value);
    // A text control's placeholder, or else aria-placeholder (html-aam-1.0/#att-placeholder).
    bool hinted = area != nullptr || (input != nullptr && (typedInput(type) || type == PrDomInputType_Number));
    PrStringView placeholder = hinted ? prDomElementGetAttribute(element, "placeholder") : PrStringView{};
    if (placeholder.data == nullptr)
        placeholder = prDomElementGetAttribute(element, "aria-placeholder");
    desc.placeholder = placeholder;
    if (input != nullptr || area != nullptr) {
        if (!ranged && (textual || area != nullptr) && !domElementReadWrite(element))
            states |= PrSemanticStateFlag_ReadOnly;
    }
    desc.states = states;

    // aria-sort's token is the order of a header cell's column or row. Another value, or none, leaves it unsorted.
    if (desc.role == PrSemanticRole_ColumnHeader || desc.role == PrSemanticRole_RowHeader) {
        PrStringView sort = prDomElementGetAttribute(element, "aria-sort");
        for (uint8_t order = PrSemanticSort_Ascending; sort.size != 0 && order < PrSemanticSort_Count; ++order) {
            if (prAsciiEqualsFold(sort, prSemanticSortName(order)))
                desc.sort = order;
        }
    }

    // aria-haspopup's token is the kind of popup that the element opens, true says a menu, and false says none. Any
    // other value leaves the role's own: a combobox opens a listbox, and any other role none.
    if (desc.role == PrSemanticRole_Combobox)
        desc.popup = PrSemanticPopup_Listbox;
    PrStringView popup = prDomElementGetAttribute(element, "aria-haspopup");
    if (prAsciiEqualsFold(popup, "false"))
        desc.popup = PrSemanticPopup_None;
    if (prAsciiEqualsFold(popup, "true"))
        desc.popup = PrSemanticPopup_Menu;
    for (uint8_t kind = PrSemanticPopup_Menu; popup.size != 0 && kind < PrSemanticPopup_Count; ++kind) {
        if (prAsciiEqualsFold(popup, prSemanticPopupName(kind)))
            desc.popup = kind;
    }

    // aria-current's token is the kind of item that the element is the current one of. False and the empty value say
    // that it is not, and any value that is no token says that it is, of no kind more specific.
    PrStringView current = prDomElementGetAttribute(element, "aria-current");
    if (current.size != 0 && !prAsciiEqualsFold(current, "false")) {
        desc.current = PrSemanticCurrent_True;
        for (uint8_t kind = PrSemanticCurrent_Page; kind < PrSemanticCurrent_Count; ++kind) {
            if (prAsciiEqualsFold(current, prSemanticCurrentName(kind)))
                desc.current = kind;
        }
    }

    // The actions of the node's role.
    PrSemanticActionFlags actions = 0;
    switch (desc.role) {
        case PrSemanticRole_Button:
        case PrSemanticRole_Link:
        case PrSemanticRole_Checkbox:
        case PrSemanticRole_Radio:
        case PrSemanticRole_Switch:
        case PrSemanticRole_Tab:
        case PrSemanticRole_MenuItem:
        case PrSemanticRole_MenuItemCheckbox:
        case PrSemanticRole_MenuItemRadio:
        case PrSemanticRole_Combobox:
        case PrSemanticRole_Listbox:
            actions |= PrSemanticActionFlag_Press;
            break;
        case PrSemanticRole_Option:
        case PrSemanticRole_TreeItem:
        case PrSemanticRole_Row:
        case PrSemanticRole_GridCell:
            actions |= PrSemanticActionFlag_Select;
            break;
        case PrSemanticRole_Slider:
        case PrSemanticRole_SpinButton:
            actions |= PrSemanticActionFlag_Increment | PrSemanticActionFlag_Decrement;
            break;
        default:
            break;
    }
    if (summary)
        actions |= PrSemanticActionFlag_Press;
    if ((states & PrSemanticStateFlag_Expandable) != 0)
        actions |= PrSemanticActionFlag_Expand | PrSemanticActionFlag_Collapse;
    if ((textual && type != PrDomInputType_Color) || area != nullptr || ranged)
        actions |= PrSemanticActionFlag_SetValue;
    if ((states & PrSemanticStateFlag_Focusable) != 0)
        actions |= PrSemanticActionFlag_Focus;
    desc.actions = (states & PrSemanticStateFlag_Disabled) != 0 ? PrSemanticActionFlags(0) : actions;

    if ((pass.flags & PrHtmlSemanticsFlag_Bounds) != 0)
        desc.bounds = viewportBounds(pass, element);
}

// Returns the element of the subtree of `node` that `key` names, or null.
PrDomElement* PR_NULLABLE elementOfKey(PrDomNode* node, uint64_t key) {
    for (PrDomNode* child = prDomNodeFirstChild(node); child != nullptr; child = prDomNodeNextSibling(child)) {
        if (keyOf(child) == key)
            return asElement(child);
        if (PrDomElement* found = elementOfKey(child, key))
            return found;
    }
    return nullptr;
}

// Dispatches an event that the act made to the view, as the system delivers its input, at `time`.
void dispatch(PrHtmlView* view, PrAppEvent event, PrClockTime time) {
    event.time = time;
    prHtmlViewEvent(view, &event);
}

// Dispatches the press and release of `key` with `modifiers`.
void dispatchKey(PrHtmlView* view, PrAppKey key, PrAppModifierFlags modifiers, PrClockTime time) {
    PrAppEvent down{.kind = PrAppEventKind_KeyDown, .modifiers = modifiers};
    down.keyboard = PrAppKeyboardEvent{.key = key};
    dispatch(view, down, time);
    PrAppEvent up{.kind = PrAppEventKind_KeyUp, .modifiers = modifiers};
    up.keyboard = PrAppKeyboardEvent{.key = key};
    dispatch(view, up, time);
}

// Types `text` a character at a time, each as a key that goes down, types it and comes up, as a keyboard does.
void dispatchText(PrHtmlView* view, PrStringView text, PrClockTime time) {
    for (size_t at = 0; at < text.size;) {
        uint32_t codePoint = 0;
        uint32_t length = prWtf8Decode(text, at, &codePoint);
        PrStringView character{text.data + at, length};
        PrAppEvent down{.kind = PrAppEventKind_KeyDown};
        down.keyboard = PrAppKeyboardEvent{.text = character};
        dispatch(view, down, time);
        PrAppEvent typed{.kind = PrAppEventKind_Text};
        typed.input = PrAppInputEvent{.text = character};
        dispatch(view, typed, time);
        PrAppEvent up{.kind = PrAppEventKind_KeyUp};
        up.keyboard = PrAppKeyboardEvent{.text = character};
        dispatch(view, up, time);
        at += length;
    }
}

// Dispatches a primary press and release at `position`, after a move there.
void dispatchPress(PrHtmlView* view, PrVec2 position, PrClockTime time) {
    auto pointer = [&](PrAppEventKind kind, uint32_t clicks) {
        PrAppEvent event{.kind = kind};
        event.pointer = PrAppPointerEvent{
            .position = position,
            .type = PrAppPointerType_Mouse,
            .primary = true,
            .clicks = clicks,
            .id = 1,
            .pressure = kind == PrAppEventKind_PointerDown ? 0.5f : 0,
        };
        dispatch(view, event, time);
    };
    pointer(PrAppEventKind_PointerMove, 0);
    pointer(PrAppEventKind_PointerDown, 1);
    pointer(PrAppEventKind_PointerUp, 1);
}

// Returns a node of `role` whose structure type is `type`.
PrSemanticNodeDesc describedAs(PrSemanticRole role, PrSemanticStructure type) {
    PrSemanticNodeDesc desc = prSemanticNodeDescDefault(role);
    desc.structure = type;
    return desc;
}

bool isOwned(const StructurePass& pass, const PrDomElement* element) {
    for (uint32_t i = 0; i < pass.owned.count; ++i) {
        if (pass.owned.data[i].element == element)
            return true;
    }
    return false;
}

void walkElement(StructurePass& pass, const PrDomElement* element, PrSemanticNode parent, PrStringView language,
    PrSemanticNode* PR_NULLABLE paragraph);

// Returns the paragraph that `slot` holds under `parent`, which it starts if there is none.
PrSemanticNode paragraphOf(StructurePass& pass, PrSemanticNode parent, PrSemanticNode* slot) {
    if (*slot == kPrSemanticNodeNone) {
        PrSemanticNodeDesc desc = describedAs(PrSemanticRole_Paragraph, PrSemanticStructure_P);
        *slot = prSemanticTreeAppendNode(pass.structure, parent, &desc);
    }
    return *slot;
}

// Appends a text node to `target` as a key whose text is its data, unless it shows nothing.
void appendText(StructurePass& pass, PrDomNode* child, PrSemanticNode target) {
    PrDomCharacterData* text = prDomCharacterDataQuery(prDomNodeAsEventTarget(child));
    if (text == nullptr)
        return;
    if (pass.presentation != nullptr && prCssPresentationLayoutNode(pass.presentation, child) == kPrLayoutNodeNone)
        return;
    // Text shows where its own boxes do.
    PrRect bounds{};
    if ((pass.flags & PrHtmlSemanticsFlag_Bounds) != 0 && pass.presentation != nullptr)
        bounds = textBounds(pass, child);
    prSemanticTreeAppendKey(pass.structure, target, keyOf(child), prDomCharacterDataData(text), kPrSemanticPageNone, bounds);
}

// Appends the content of `node`'s children, then of the elements that it owns, to `parent`. Text and inline content
// directly in a node that holds paragraphs is gathered into a paragraph, which starts when its first content does. The
// paragraph is in `shared` for the content of an element that adds no node of its own, so that it continues past the
// element's ends.
void walkChildren(StructurePass& pass, PrDomNode* node, PrSemanticNode parent, PrStringView language,
        PrSemanticNode* PR_NULLABLE shared = nullptr) {
    PrSemanticNodeDesc parentDesc = prSemanticTreeNodeDesc(pass.structure, parent);
    bool grouping = isGrouping(prSemanticNodeStructure(&parentDesc));
    PrSemanticNode own = kPrSemanticNodeNone;
    PrSemanticNode& paragraph = shared != nullptr ? *shared : own;
    auto target = [&]() { return grouping ? paragraphOf(pass, parent, &paragraph) : parent; };
    auto walkOne = [&](PrDomNode* child) {
        PrDomNodeType type = prDomNodeType(child);
        if (type == PrDomNodeType_Text) {
            // White space between words belongs to their paragraph, and white space alone starts none.
            PrDomCharacterData* text = prDomCharacterDataQuery(prDomNodeAsEventTarget(child));
            bool blank = text != nullptr && isBlank(prDomCharacterDataData(text));
            if (blank && grouping && paragraph == kPrSemanticNodeNone)
                return;
            appendText(pass, child, target());
            return;
        }
        PrDomElement* element = asElement(child);
        if (element == nullptr || isOwned(pass, element))
            return;
        if (breaksParagraph(element)) {
            paragraph = kPrSemanticNodeNone;
            walkElement(pass, element, parent, language, nullptr);
            paragraph = kPrSemanticNodeNone;
            return;
        }
        // Inline content in a node that holds paragraphs goes into the paragraph, which an inline element may start.
        if (grouping) {
            walkElement(pass, element, parent, language, &paragraph);
            return;
        }
        walkElement(pass, element, parent, language, nullptr);
    };
    for (PrDomNode* child = prDomNodeFirstChild(node); child != nullptr; child = prDomNodeNextSibling(child))
        walkOne(child);
    PrDomElement* owner = asElement(node);
    for (uint32_t i = 0; owner != nullptr && i < pass.owned.count; ++i) {
        if (pass.owned.data[i].owner != owner || pass.walked.contains(pass.owned.data[i].element))
            continue;
        pass.walked.push(pass.owned.data[i].element);
        PrDomElement* owned = const_cast<PrDomElement*>(pass.owned.data[i].element);
        if (breaksParagraph(owned))
            paragraph = kPrSemanticNodeNone;
        walkElement(pass, owned, parent, language, breaksParagraph(owned) || !grouping ? nullptr : &paragraph);
    }
}

// Appends the content of a ruby element to `ruby`, which `parent` holds, as PDF's ruby structure holds it (ISO 32000-2,
// 14.8.4.7.4, and ISO 14289-2, 8.2.5.23): each base text and its annotation in a ruby of their own, the base in an RB,
// as an rb element is, and the annotation in its RT, between the RP of its parentheses if it has them. A ruby element
// of HTML pairs each run of its base with the rt element that follows it (html/#the-ruby-element), so a run that
// follows an annotation starts the next Ruby, beside `ruby` in `parent`. A base's further annotations, which HTML shows
// as further levels of it, join its RT, since a Ruby has one. White space alone is no base.
void walkRuby(StructurePass& pass, const PrDomElement* element, PrSemanticNode parent, PrSemanticNode ruby,
        PrStringView language) {
    PrSemanticNodeDesc rubyDesc = prSemanticTreeNodeDesc(pass.structure, ruby);
    rubyDesc.language = {};
    PrSemanticNode base = kPrSemanticNodeNone;
    PrSemanticNode annotation = kPrSemanticNodeNone;
    bool annotated = false;
    for (PrDomNode* child = prDomNodeFirstChild(asNode(element)); child != nullptr; child = prDomNodeNextSibling(child)) {
        PrDomElement* childElement = asElement(child);
        PrDomTag tag = childElement != nullptr && isHtml(childElement) ? prDomElementTag(childElement) : PrDomTag_Count;
        if (tag == PrDomTag_Rt && annotated && !isHidden(pass, childElement)) {
            walkChildren(pass, child, annotation, language);
            continue;
        }
        if (tag == PrDomTag_Rt || tag == PrDomTag_Rp) {
            uint32_t before = prSemanticTreeItemCount(pass.structure, ruby);
            walkElement(pass, childElement, ruby, language, nullptr);
            if (tag == PrDomTag_Rt && prSemanticTreeItemCount(pass.structure, ruby) != before) {
                annotation = prSemanticTreeItem(pass.structure, ruby, before).node;
                annotated = annotation != kPrSemanticNodeNone;
            }
            continue;
        }
        PrDomCharacterData* text = prDomCharacterDataQuery(prDomNodeAsEventTarget(child));
        if (text != nullptr && isBlank(prDomCharacterDataData(text)))
            continue;
        if (text == nullptr && (childElement == nullptr || isOwned(pass, childElement) || isHidden(pass, childElement)))
            continue;
        if (annotated) {
            ruby = prSemanticTreeAppendNode(pass.structure, parent, &rubyDesc);
            base = kPrSemanticNodeNone;
            annotated = false;
        }
        if (tag == PrDomTag_Rb) {
            walkElement(pass, childElement, ruby, language, nullptr);
            continue;
        }
        if (base == kPrSemanticNodeNone) {
            PrSemanticNodeDesc desc = describedAs(PrSemanticRole_Generic, PrSemanticStructure_RB);
            base = prSemanticTreeAppendNode(pass.structure, ruby, &desc);
        }
        if (text != nullptr)
            appendText(pass, child, base);
        else
            walkElement(pass, childElement, base, language, nullptr);
    }
}

// Appends the element and its content to `parent`. An inline element in a node that holds paragraphs appends to the
// paragraph that `paragraph` names, which it starts if there is none.
void walkElement(StructurePass& pass, const PrDomElement* element, PrSemanticNode parent, PrStringView language,
        PrSemanticNode* paragraph) {
    if (isHidden(pass, element))
        return;
    StructureRole role = roleOf(element);
    if (role.kind == StructureKind_Skipped)
        return;
    PrStringView lang = prDomElementGetAttribute(element, "lang");
    bool newLanguage = lang.data != nullptr && !(lang == language);
    PrStringView inherited = lang.data != nullptr ? lang : language;
    if (role.kind == StructureKind_Contents) {
        // Its content continues the paragraph that holds it, if it is inline content in one.
        walkChildren(pass, asNode(element), parent, inherited, paragraph);
        return;
    }
    if (paragraph != nullptr && role.kind == StructureKind_Node && !isGrouping(role.type))
        parent = paragraphOf(pass, parent, paragraph);
    PrSemanticNodeDesc desc = describedAs(role.role, role.type);
    desc.level = role.level;
    RawArray<char> name;
    RawArray<char> title;
    PrRawString uri = prRawStringNull();
    PrRawString value = prRawStringNull();
    describe(pass, element, desc, name, title, uri);
    describeState(pass, element, desc, value);
    if (newLanguage)
        desc.language = lang;
    if (role.kind == StructureKind_Leaf) {
        // An image without a name is decoration (html/#alt), and its content an artifact.
        PrStringView alt = prDomElementGetAttribute(element, "alt");
        bool decorative = name.count == 0 && alt.data != nullptr && alt.size == 0;
        if (!decorative) {
            if (paragraph != nullptr)
                parent = paragraphOf(pass, parent, paragraph);
            PrSemanticNode leaf = prSemanticTreeAppendNode(pass.structure, parent, &desc);
            prSemanticTreeAppendKey(pass.structure, leaf, keyOf(asNode(element)), {}, kPrSemanticPageNone, desc.bounds);
        }
        name.reset();
        title.reset();
        prRawStringReset(&uri);
        prRawStringReset(&value);
        return;
    }
    PrSemanticNode node = prSemanticTreeAppendNode(pass.structure, parent, &desc);
    name.reset();
    title.reset();
    prRawStringReset(&uri);
    prRawStringReset(&value);
    PrDomTag tag = prDomElementTag(element);
    bool cell = role.type == PrSemanticStructure_TD || role.type == PrSemanticStructure_TH;
    if (cell && isHtml(element) && prDomElementGetAttribute(element, "headers").data != nullptr)
        pass.headed.push(HeadedCell{node, element});
    // A list item's content is its body, beside the marker, which is generated content and an artifact.
    if (role.type == PrSemanticStructure_LI) {
        bool term = tag == PrDomTag_Dt && isHtml(element);
        PrSemanticNodeDesc body =
            describedAs(PrSemanticRole_Generic, term ? PrSemanticStructure_Lbl : PrSemanticStructure_LBody);
        node = prSemanticTreeAppendNode(pass.structure, node, &body);
    }
    if (role.type == PrSemanticStructure_Ruby && isHtml(element)) {
        walkRuby(pass, element, parent, node, inherited);
        return;
    }
    walkChildren(pass, asNode(element), node, inherited);
}

// Gives each cell that names its header cells by its headers attribute those of them that the pass appended from
// `first` on as header cells, in the attribute's order (html/#attr-tdth-headers). An ID that names no header cell, or
// one that is not in the tree, names none.
void assignHeaders(StructurePass& pass, PrSemanticNode first) {
    if (pass.headed.count == 0)
        return;
    struct Keyed {
        uint64_t key;
        PrSemanticNode node;
    };
    RawArray<Keyed> headerCells;
    for (PrSemanticNode node = first; node < prSemanticTreeNodeCount(pass.structure); ++node) {
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(pass.structure, node);
        if (desc.key != 0 && desc.structure == PrSemanticStructure_TH)
            headerCells.push(Keyed{desc.key, node});
    }
    sortItems(headerCells.span(), [](const Keyed& a, const Keyed& b) { return a.key < b.key; });
    RawArray<PrSemanticNode> headers;
    for (const HeadedCell& cell : pass.headed) {
        headers.clear();
        PrStringView ids = prDomElementGetAttribute(cell.element, "headers");
        for (size_t at = 0; at < ids.size;) {
            while (at < ids.size && prAsciiIsSpace(ids.data[at]))
                ++at;
            size_t start = at;
            while (at < ids.size && !prAsciiIsSpace(ids.data[at]))
                ++at;
            if (at == start)
                break;
            PrDomElement* named = prDomNodeGetElementById(prDomDocumentAsNode(pass.document),
                PrStringView{ids.data + start, at - start});
            uint64_t key = named != nullptr ? keyOf(asNode(named)) : 0;
            uint32_t found = partitionPoint(0, headerCells.count, [&](uint32_t i) { return headerCells.data[i].key < key; });
            if (key != 0 && found < headerCells.count && headerCells.data[found].key == key &&
                    headerCells.data[found].node != cell.node)
                headers.push(headerCells.data[found].node);
        }
        prSemanticTreeNodeSetHeaders(pass.structure, cell.node, headers.data, headers.count);
    }
    headers.reset();
    headerCells.reset();
}

// Collects the elements that aria-owns attributes name, each owned by the first element that names it.
void collectOwned(StructurePass& pass, PrDomNode* node) {
    for (PrDomNode* child = prDomNodeFirstChild(node); child != nullptr; child = prDomNodeNextSibling(child)) {
        PrDomElement* element = asElement(child);
        if (element == nullptr)
            continue;
        PrStringView ids = prDomElementGetAttribute(element, "aria-owns");
        for (size_t at = 0; ids.data != nullptr && at < ids.size;) {
            while (at < ids.size && prAsciiIsSpace(ids.data[at]))
                ++at;
            size_t start = at;
            while (at < ids.size && !prAsciiIsSpace(ids.data[at]))
                ++at;
            if (at == start)
                break;
            PrDomElement* owned = prDomNodeGetElementById(prDomDocumentAsNode(pass.document),
                PrStringView{ids.data + start, at - start});
            // An element cannot own itself or one of its ancestors.
            bool ancestor = false;
            for (PrDomNode* up = child; up != nullptr && owned != nullptr && !ancestor; up = prDomNodeParentNode(up))
                ancestor = up == asNode(owned);
            if (owned != nullptr && !ancestor && !isOwned(pass, owned))
                pass.owned.push(Owned{element, owned});
        }
        collectOwned(pass, child);
    }
}

// Appends a link for each copy of a link in the page-margin boxes, which a running element's copies hold
// (css-gcpm-3/#running-elements), after the document's content. The rest of the margin boxes is an artifact
// (css-page-3/#margin-boxes), which no node names.
void appendMarginLinks(StructurePass& pass, PrSemanticNode parent) {
    if (pass.presentation == nullptr)
        return;
    CssPageMarginLinks links = cssPresentationPageMarginLinks(pass.presentation);
    RawArray<char> name;
    RawArray<char> title;
    PrRawString uri{};
    PrSemanticNode node = parent;
    for (uint32_t i = 0; i < links.count; ++i) {
        const CssPageMarginLink& link = links.links[i];
        bool joins = i != 0 && links.links[i - 1].link == link.link && links.links[i - 1].copy == link.copy;
        if (!joins) {
            PrSemanticNodeDesc desc = describedAs(PrSemanticRole_Link, PrSemanticStructure_Link);
            prRawStringReset(&uri);
            describe(pass, link.link, desc, name, title, uri);
            node = prSemanticTreeAppendNode(pass.structure, parent, &desc);
        }
        prSemanticTreeAppendKey(pass.structure, node, link.key, {}, kPrSemanticPageNone, PrRect{});
    }
    prRawStringReset(&uri);
    name.reset();
    title.reset();
}

// Appends the semantics of a PDF viewer document, whose tree is `pdf`, to `parent`: a document whose key is the body's,
// which is the scope of the PDF's keys, and below it the PDF's tree, each page placed where its embed shows it. The
// pages that show in the viewport are read, and the others keep what was read of them.
void appendPdf(StructurePass& pass, PrSemanticNode parent, PrSemanticTree* pdf) {
    PrDomElement* body = prDomDocumentBody(pass.document);
    PrSemanticNodeDesc root = prSemanticTreeNodeDesc(pdf, kPrSemanticRoot);
    PrSemanticNodeDesc desc = prSemanticNodeDescDefault(PrSemanticRole_Document);
    desc.name = root.name;
    desc.language = root.language;
    desc.key = body != nullptr ? keyOf(asNode(body)) : 0;
    bool bounded = (pass.flags & PrHtmlSemanticsFlag_Bounds) != 0;
    if (bounded && body != nullptr)
        desc.bounds = viewportBounds(pass, body);
    PrSemanticNode node = prSemanticTreeAppendNode(pass.structure, parent, &desc);
    uint32_t pages = prSemanticTreePageCount(pdf);
    RawArray<PrSemanticPlacement> placements;
    for (uint32_t i = 0; i < pages; ++i) {
        PrVec2 extent{};
        PrDomElement* embed = htmlPdfPageElement(pass.window, i, &extent);
        PrSemanticPlacement placement{.offset = {}, .scale = 1, .clip = PrRect{}};
        if (embed != nullptr && extent.x > 0) {
            PrDomRect box = prCssElementGetBoundingClientRect(embed);
            PrRect shown = inViewport(pass, box);
            if (!prRectIsEmpty(shown))
                prSemanticTreeReadPage(pdf, i + 1);
            placement.offset = PrVec2{float(box.x), float(box.y)};
            placement.scale = float(box.width / double(extent.x));
            placement.clip = bounded ? shown : PrRect{};
        }
        placements.push(placement);
    }
    if (pages == 0)
        placements.push(PrSemanticPlacement{.offset = {}, .scale = 1, .clip = PrRect{}});
    prSemanticTreeAppendTree(pass.structure, node, pdf, placements.data, placements.count);
    placements.reset();
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prHtmlSemanticsAppend(PrHtmlPage* page, PrSemanticTree* tree, PrSemanticNode parent, PrHtmlSemanticsFlags flags) {
    StructurePass pass{};
    pass.structure = tree;
    pass.presentation = prHtmlPagePresentation(page);
    pass.window = prHtmlPageWindow(page);
    pass.document = prHtmlWindowDocument(pass.window);
    pass.flags = flags;
    pass.focused = prHtmlActiveElement(prDomDocumentAsNode(pass.document));
    PrRawString url = prDomDocumentUrl(pass.document);
    PrStringView view = prRawStringView(&url);
    size_t hash = 0;
    while (hash < view.size && view.data[hash] != '#')
        ++hash;
    pass.documentUrl = prRawStringCopy(PrStringView{view.data, hash});
    prRawStringReset(&url);
    PrDomElement* root = prDomDocumentElement(pass.document);
    PrSemanticTree* pdf = htmlPdfSemantics(pass.window);
    if (pdf != nullptr) {
        appendPdf(pass, parent, pdf);
    } else if (root != nullptr) {
        collectOwned(pass, prDomDocumentAsNode(pass.document));
        // The document's language is its root's (html/#language): the one that the root declares, or else the
        // document's default, which a content-language pragma or the Content-Language header gives.
        PrStringView language = domElementLanguage(root);
        if (language.size != 0) {
            PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(tree, parent);
            desc.language = language;
            prSemanticTreeNodeSetDesc(tree, parent, &desc);
        }
        PrStringView inherited = language.data != nullptr ? language : PrStringView{};
        PrSemanticNode first = prSemanticTreeNodeCount(tree);
        walkChildren(pass, asNode(root), parent, inherited);
        appendMarginLinks(pass, parent);
        assignHeaders(pass, first);
        if ((flags & PrHtmlSemanticsFlag_Bounds) != 0)
            boundContainers(tree, first);
    }
    prRawStringReset(&pass.documentUrl);
    pass.owned.reset();
    pass.walked.reset();
    pass.headed.reset();
}

bool prHtmlSemanticsAct(PrHtmlPage* page, PrHtmlView* view, uint64_t key, PrSemanticActionFlags action, PrStringView value,
        PrClockTime time) {
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page));
    PrDomElement* element = key != 0 ? elementOfKey(prDomDocumentAsNode(document), key) : nullptr;
    if (element == nullptr || domElementDisabled(element))
        return false;
    PrHtmlFocusOptions shown = prHtmlFocusOptionsDefault();
    shown.focusVisible = true;
    shown.hasFocusVisible = true;
    switch (action) {
        case PrSemanticActionFlag_ScrollIntoView: {
            PrCssScrollIntoViewOptions options = prCssScrollIntoViewOptionsDefault();
            prCssElementScrollIntoView(element, &options);
            return true;
        }
        case PrSemanticActionFlag_Focus:
            prHtmlFocus(element, &shown);
            return true;
        case PrSemanticActionFlag_SetValue: {
            prHtmlFocus(element, &shown);
            dispatchKey(view, PrAppKey('A'), kPrAppPrimaryModifier, time);
            // An empty value deletes what the select all selected.
            if (value.size == 0)
                dispatchKey(view, PrAppKey_Backspace, 0, time);
            dispatchText(view, value, time);
            return true;
        }
        case PrSemanticActionFlag_Increment:
        case PrSemanticActionFlag_Decrement:
            prHtmlFocus(element, &shown);
            dispatchKey(view, action == PrSemanticActionFlag_Increment ? PrAppKey_Up : PrAppKey_Down, 0, time);
            return true;
        default: {
            StructurePass pass{};
            pass.window = prHtmlPageWindow(page);
            PrRect bounds = viewportBounds(pass, element);
            if (!(bounds.right > bounds.left && bounds.bottom > bounds.top))
                return false;
            dispatchPress(view, PrVec2{(bounds.left + bounds.right) / 2, (bounds.top + bounds.bottom) / 2}, time);
            return true;
        }
    }
}

bool prHtmlSemanticsRole(const PrDomElement* element, PrSemanticRole* role) {
    StructureRole structure = roleOf(element);
    *role = structure.role;
    return !structure.presentational;
}

PrRawString prHtmlSemanticsName(const PrDomElement* element) {
    StructurePass pass{};
    pass.document = prDomNodeOwnerDocument(asNode(element));
    PrHtmlPage* page = htmlDocumentPage(pass.document);
    pass.presentation = page != nullptr ? prHtmlPagePresentation(page) : nullptr;
    pass.window = page != nullptr ? prHtmlPageWindow(page) : nullptr;
    RawArray<char> name;
    nameOf(pass, element, name);
    PrRawString out = prRawStringCopy(PrStringView{name.data, name.count});
    name.reset();
    return out;
}

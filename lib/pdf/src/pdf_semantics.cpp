// The semantics of a PDF (pr/pdf_semantics.h).
//
// The tree is built from the structure tree that the text read (pdf/src/pdf_structure.h), element by element in the
// order of a depth-first walk, which is reading order. Each element's type is resolved through role maps to a standard
// type, which decides its role; its attributes, its annotations and its place among its ancestors decide the rest. Its
// marked content becomes keys on its pages, which the tree fills with the text's runs of each sequence as it reads each
// page. An untagged document's tree is built from the text's lines as each page is read.

#include "pr/pdf_semantics.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/geom.h"
#include "pr/min_max.h"
#include "pr/pdf_annotation.h"
#include "pr/pdf_document.h"
#include "pr/pdf_file.h"
#include "pr/pdf_outline.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/search.h"
#include "pr/sort.h"
#include "pr/string_ops.h"
#include "pr/xml.h"

#include "pdf/src/pdf_document.h"
#include "pdf/src/pdf_structure.h"
#include "pdf/src/pdf_text.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A key of the tree whose content a page's read fills in: the sequence, its page, and where the tree holds it.
struct PdfSemanticKey {
    uint64_t key;
    uint32_t page;
    PrSemanticNode node;
    uint32_t index;
};

// A section that its first heading names, once the page of the heading's first content is read.
struct PdfSemanticSection {
    PrSemanticNode section;
    PrSemanticNode heading;
    uint32_t page;
    bool named;
};

struct PdfSemantics {
    PdfText* text;
    PrPdfFile* file;
    PrSemanticTree* tree;
    bool tagged;
    RawArray<PdfSemanticKey> keys;              // by key
    RawArray<PdfSemanticSection> sections;
    RawArray<PrSemanticNode> pageNodes;         // of an untagged document: each page's region
};

namespace {

// The namespaces of the standard structure types (ISO 32000-2, 14.8.6) and of MathML (14.8.7).
constexpr PrStringView kNamespace1 = "http://iso.org/pdf/ssn";
constexpr PrStringView kNamespace2 = "http://iso.org/pdf2/ssn";
constexpr PrStringView kNamespaceMath = "http://www.w3.org/1998/Math/MathML";

// The most steps that a type's resolution through role maps takes, which a cycle of maps runs out of.
constexpr uint32_t kMaxRoleMapSteps = 32;

// Returns the page of the tree that the document's page `index` is, numbered from 1, or no page for kPrPdfPageNone.
uint32_t treePage(uint32_t index) {
    return index != kPrPdfPageNone ? index + 1 : kPrSemanticPageNone;
}

// Returns the index of the document's page that the tree's page `page` is, or kPrPdfPageNone for no page.
uint32_t documentPage(uint32_t page) {
    return page != kPrSemanticPageNone ? page - 1 : kPrPdfPageNone;
}

// ---------------------------------------------------------------------------------------------------------------------
// Values

// Returns the text string `value` decoded as UTF-8 into `out`, or empty if it is no string.
PrStringView textOf(const PrPdfValue& value, PrRawString& out) {
    if (value.kind != PrPdfKind_String)
        return PrStringView{};
    return prPdfTextDecode(prPdfValueString(&value), &out);
}

// Returns the transform of the page at `index` from its default user space to its space.
PrAffine2 pageTransform(const PrPdfDocument* document, uint32_t index) {
    PrPdfPage page = prPdfDocumentPage(document, index);
    return prAffine2FromDAffine2(prPdfPageTransform(&page));
}

// Returns the rectangle `r` of the default user space of the page at `index` in the page's space.
PrRect pageRect(const PrPdfDocument* document, uint32_t index, PrRect r) {
    PrAffine2 t = pageTransform(document, index);
    PrVec2 corners[4] = {
        prAffine2MapPoint(t, PrVec2{r.left, r.top}),
        prAffine2MapPoint(t, PrVec2{r.right, r.top}),
        prAffine2MapPoint(t, PrVec2{r.left, r.bottom}),
        prAffine2MapPoint(t, PrVec2{r.right, r.bottom}),
    };
    PrRect out{corners[0].x, corners[0].y, corners[0].x, corners[0].y};
    for (PrVec2 c : corners)
        out = PrRect{prF32Min(out.left, c.x), prF32Min(out.top, c.y), prF32Max(out.right, c.x), prF32Max(out.bottom, c.y)};
    return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// Destinations

// Writes where `action` leads to `desc` (12.6.4.2, 12.6.4.8): its URI, or its destination within the document, as the
// page and the point that the destination shows at the top left, or the page's top left for one that fits the page.
// Returns false if it leads nowhere that the tree says.
bool linkTarget(const PdfSemantics& s, const PrPdfAction& action, PrSemanticNodeDesc& desc) {
    if (action.type == PrPdfActionType_URI) {
        desc.uri = action.uri;
        return action.uri.size != 0;
    }
    const PrPdfDestination& d = action.destination;
    if (action.type != PrPdfActionType_GoTo || d.page == kPrPdfPageNone)
        return false;
    PrVec2 point = prPdfDestinationPoint(s.text->document, &d);
    // A destination other than XYZ that keeps both coordinates shows the page whole.
    if (d.fit != PrPdfFit_XYZ && prF32IsNan(point.x) && prF32IsNan(point.y))
        point = PrVec2{0, 0};
    desc.destination.page = treePage(d.page);
    desc.destination.point = point;
    desc.destination.name = d.name;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Types

// A structure type resolved to a standard type: its type and level, and the element's own name of its type where it is
// not the standard one, or where no standard type stands for it.
struct ResolvedType {
    PrSemanticStructure type;
    uint32_t level;
    PrStringView ownName;
    bool math;
};

// Returns the namespace URI of the namespace dictionary `ns`, or empty for none.
PrStringView namespaceUri(const PdfSemantics& s, const PrPdfValue& ns) {
    PrPdfValue uri = pdfDocumentGet(s.file, ns, "NS");
    if (uri.kind != PrPdfKind_String)
        return PrStringView{};
    PrByteView bytes = prPdfValueString(&uri);
    return PrStringView{reinterpret_cast<const char*>(bytes.data), bytes.size};
}

// Resolves the structure type of the element `element` (ISO 32000-2, 14.7.4.4): its S, in the namespace that its NS
// names, or in PDF 1.7's, is a standard type, or maps through the role map of its namespace, its RoleMapNS, or for PDF
// 1.7's, the structure tree root's RoleMap, to another type and namespace, until it reaches a standard type or MathML.
// A type that reaches neither has no standard type.
ResolvedType resolveType(const PdfSemantics& s, const PdfStructure& structure, const PrPdfValue& element) {
    ResolvedType out{.type = PrSemanticStructure_None, .level = 0, .ownName = {}, .math = false};
    PrPdfValue type = pdfDocumentGet(s.file, element, "S");
    if (type.kind != PrPdfKind_Name)
        return out;
    PrStringView own = prPdfValueName(&type);
    PrStringView name = own;
    PrPdfValue ns = pdfDocumentGet(s.file, element, "NS");
    PrPdfValue roleMap = pdfDocumentGet(s.file, structure.root, "RoleMap");
    for (uint32_t step = 0; step < kMaxRoleMapSteps; ++step) {
        PrStringView uri = ns.kind == PrPdfKind_Dictionary ? namespaceUri(s, ns) : kNamespace1;
        if (uri == kNamespaceMath) {
            out.math = true;
            out.ownName = own;
            return out;
        }
        bool standard = uri == kNamespace1 || uri == kNamespace2;
        if (standard) {
            uint32_t level = 0;
            PrSemanticStructure found = prSemanticStructureFromName(name, &level);
            if (found != PrSemanticStructure_None) {
                out.type = found;
                out.level = level;
                if (!(name == own))
                    out.ownName = own;
                return out;
            }
        }
        // PDF 1.7's namespace maps by the root's RoleMap, to a type of the same namespace; another by its RoleMapNS, to
        // a type of PDF 1.7's namespace or of the namespace that it names.
        PrPdfValue mapped = prPdfValueNull();
        if (ns.kind != PrPdfKind_Dictionary)
            mapped = pdfDocumentGet(s.file, roleMap, name);
        else
            mapped = pdfDocumentGet(s.file, pdfDocumentGet(s.file, ns, "RoleMapNS"), name);
        if (mapped.kind == PrPdfKind_Name) {
            name = prPdfValueName(&mapped);
            ns = prPdfValueNull();
        } else if (mapped.kind == PrPdfKind_Array && mapped.count == 2) {
            PrPdfValue to = pdfDocumentItem(s.file, mapped, 0);
            if (to.kind != PrPdfKind_Name)
                break;
            name = prPdfValueName(&to);
            ns = pdfDocumentItem(s.file, mapped, 1);
        } else {
            break;
        }
    }
    out.ownName = own;
    return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// Attributes

// Calls `fn` with each attribute object of the element (ISO 32000-2, 14.7.6): those of its A, then those of the classes
// that its C names through the structure tree root's ClassMap, each with its owner. `fn` returns true to stop.
template <typename Fn>
void eachAttributeObject(const PdfSemantics& s, const PdfStructure& structure, const PrPdfValue& element, Fn fn) {
    auto visit = [&](const PrPdfValue& value) {
        PrPdfValue object = prPdfFileResolve(s.file, &value);
        if (object.kind == PrPdfKind_Stream)
            object = object.stream->dictionary;
        if (object.kind != PrPdfKind_Dictionary)
            return false;
        PrPdfValue owner = pdfDocumentGet(s.file, object, "O");
        return owner.kind == PrPdfKind_Name && fn(prPdfValueName(&owner), object);
    };
    auto visitAll = [&](const PrPdfValue& value) {
        PrPdfValue resolved = prPdfFileResolve(s.file, &value);
        if (resolved.kind != PrPdfKind_Array)
            return visit(resolved);
        // Revision numbers stand between the objects of an array.
        for (uint32_t i = 0; i < resolved.count; ++i) {
            if (visit(resolved.items[i]))
                return true;
        }
        return false;
    };
    const PrPdfValue* a = prPdfDictionaryFind(&element, "A");
    if (a != nullptr && visitAll(*a))
        return;
    PrPdfValue classes = pdfDocumentGet(s.file, element, "C");
    PrPdfValue classMap = pdfDocumentGet(s.file, structure.root, "ClassMap");
    auto visitClass = [&](const PrPdfValue& value) {
        PrPdfValue name = prPdfFileResolve(s.file, &value);
        if (name.kind != PrPdfKind_Name)
            return false;
        if (classMap.kind != PrPdfKind_Dictionary)
            return false;
        const PrPdfValue* found = prPdfDictionaryFind(&classMap, prPdfValueName(&name));
        return found != nullptr && visitAll(*found);
    };
    if (classes.kind == PrPdfKind_Array) {
        for (uint32_t i = 0; i < classes.count; ++i) {
            if (visitClass(classes.items[i]))
                return;
        }
    } else {
        visitClass(classes);
    }
}

// Returns the attribute `key` of `owner` of the element, resolved, or null.
PrPdfValue attribute(const PdfSemantics& s, const PdfStructure& structure, const PrPdfValue& element, PrStringView owner,
        PrStringView key) {
    PrPdfValue found = prPdfValueNull();
    eachAttributeObject(s, structure, element, [&](PrStringView o, const PrPdfValue& object) {
        if (!(o == owner))
            return false;
        found = pdfDocumentGet(s.file, object, key);
        return found.kind != PrPdfKind_Null;
    });
    return found;
}

// ---------------------------------------------------------------------------------------------------------------------
// Form fields

// Describes the form field of the widget `widget` in `desc` (pdf-aam's mapping of a field's type and flags): its role,
// its name, its value, and its states. Returns false for a widget of no field of a known type.
bool describeWidget(const PrPdfAnnotation& widget, PrSemanticNodeDesc& desc) {
    const PrPdfField& field = widget.field;
    PrPdfFieldFlags flags = field.flags;
    if (field.type == PrPdfFieldType_Button) {
        if ((flags & PrPdfFieldFlag_Pushbutton) != 0) {
            desc.role = PrSemanticRole_Button;
        } else {
            desc.role = (flags & PrPdfFieldFlag_Radio) != 0 ? PrSemanticRole_Radio : PrSemanticRole_Checkbox;
            desc.states |= PrSemanticStateFlag_Checkable;
            if (field.on)
                desc.states |= PrSemanticStateFlag_Checked;
        }
    } else if (field.type == PrPdfFieldType_Text) {
        desc.role = PrSemanticRole_Textbox;
        if ((flags & PrPdfFieldFlag_Password) == 0)
            desc.value = field.value;
    } else if (field.type == PrPdfFieldType_Choice) {
        desc.role = (flags & PrPdfFieldFlag_Combo) != 0 ? PrSemanticRole_Combobox : PrSemanticRole_Listbox;
        desc.value = field.value;
        if (desc.role == PrSemanticRole_Listbox && (flags & PrPdfFieldFlag_MultiSelect) != 0)
            desc.states |= PrSemanticStateFlag_Multiselectable;
    } else {
        return false;
    }
    if ((flags & PrPdfFieldFlag_ReadOnly) != 0)
        desc.states |= PrSemanticStateFlag_ReadOnly;
    if ((flags & PrPdfFieldFlag_Required) != 0)
        desc.states |= PrSemanticStateFlag_Required;
    // The field's alternate name speaks for it, else its partial name, the last of its fully qualified name.
    PrStringView spoken = field.alternateName;
    if (spoken.size == 0) {
        spoken = field.name;
        for (size_t i = spoken.size; i-- > 0;) {
            if (spoken.data[i] == '.') {
                spoken = PrStringView{spoken.data + i + 1, spoken.size - i - 1};
                break;
            }
        }
    }
    desc.name = spoken;
    return true;
}

// Returns the annotation of the page at `index` that is object `object`, or null if the page has none such.
const PrPdfAnnotation* PR_NULLABLE annotationOf(const PdfSemantics& s, uint32_t index, uint32_t object) {
    if (index == kPrPdfPageNone)
        return nullptr;
    uint32_t count = 0;
    const PrPdfAnnotation* annotations = prPdfPageAnnotations(s.text->document, index, &count);
    for (uint32_t i = 0; i < count; ++i) {
        if (annotations[i].object.number == object)
            return &annotations[i];
    }
    return nullptr;
}

// Returns the role of a field that the PrintField attribute's Role gives (14.8.5.6), or Generic.
PrSemanticRole printFieldRole(const PrPdfValue& role) {
    if (prPdfValueIsName(&role, "rb"))
        return PrSemanticRole_Radio;
    if (prPdfValueIsName(&role, "cb"))
        return PrSemanticRole_Checkbox;
    if (prPdfValueIsName(&role, "pb"))
        return PrSemanticRole_Button;
    if (prPdfValueIsName(&role, "tv"))
        return PrSemanticRole_Textbox;
    if (prPdfValueIsName(&role, "lb"))
        return PrSemanticRole_Listbox;
    return PrSemanticRole_Generic;
}

// ---------------------------------------------------------------------------------------------------------------------
// Building the tree of a tagged document

// Where an element stands, which its role and its attributes depend on: the node that it appends to, the language that
// it inherits, and what its ancestors make of it.
struct Context {
    PrSemanticNode parent;
    PrStringView language;
    uint32_t sections;                  // the sections that hold it within its document or fragment
    uint32_t section;                   // the index of the nearest section of the build's sections, or kPdfStructNone
    bool flatten;                       // below a Private element or MathML, whose content its node holds
    bool description;                   // in a description list's item
    bool tableHead;                     // in a table's head
    uint32_t* PR_NULLABLE rows;         // the rows of the nearest table so far
    uint32_t row;                       // the row's index within its table
    uint32_t* PR_NULLABLE cells;        // the cells of the row so far
};

// A cell whose Headers name its header cells by their IDs, which the build resolves once every element has its node.
struct HeadedCell {
    PrSemanticNode node;
    PrPdfValue headers;
};

struct IdentifiedNode {
    PrByteView id;
    PrSemanticNode node;
};

struct Build {
    PdfSemantics& s;
    const PdfStructure& structure;
    RawArray<HeadedCell> headed;
    RawArray<IdentifiedNode> identified;
};

// Appends the content of the element `index` and its descendants to `parent` as keys, as the content of a Private
// element, or of MathML, which its node holds without the structure below it.
void appendFlat(Build& b, uint32_t index, PrSemanticNode parent, uint32_t depth) {
    const PdfStructElement& element = b.structure.elements.data[index];
    if (depth >= kPdfDocumentMaxDepth)
        return;
    for (uint32_t i = 0; i < element.kidCount; ++i) {
        const PdfStructKid& kid = b.structure.kids.data[element.firstKid + i];
        if (kid.kind == PdfStructKidKind_Element) {
            appendFlat(b, kid.element, parent, depth + 1);
        } else if (kid.kind == PdfStructKidKind_Content && kid.page != kPrPdfPageNone) {
            uint32_t at = prSemanticTreeItemCount(b.s.tree, parent);
            prSemanticTreeAppendKey(b.s.tree, parent, kid.key, {}, treePage(kid.page), PrRect{});
            b.s.keys.push(PdfSemanticKey{.key = kid.key, .page = kid.page, .node = parent, .index = at});
        }
    }
}

// Returns true if the element `index` holds an element that is not an artifact.
bool holdsElements(const Build& b, uint32_t index) {
    const PdfStructElement& element = b.structure.elements.data[index];
    for (uint32_t i = 0; i < element.kidCount; ++i) {
        const PdfStructKid& kid = b.structure.kids.data[element.firstKid + i];
        if (kid.kind != PdfStructKidKind_Element)
            continue;
        ResolvedType type = resolveType(b.s, b.structure, b.structure.elements.data[kid.element].dictionary);
        if (type.type != PrSemanticStructure_Artifact)
            return true;
    }
    return false;
}

void appendElement(Build& b, uint32_t index, const Context& context, uint32_t depth);

// The role of a standard type (pdf-aam's structure type mappings).
PrSemanticRole roleOf(PrSemanticStructure type, const Context& context) {
    switch (type) {
        case PrSemanticStructure_Part:
        case PrSemanticStructure_Art: return PrSemanticRole_Article;
        case PrSemanticStructure_Aside: return PrSemanticRole_Complementary;
        case PrSemanticStructure_P: return PrSemanticRole_Paragraph;
        case PrSemanticStructure_H:
        case PrSemanticStructure_Hn:
        case PrSemanticStructure_Title: return PrSemanticRole_Heading;
        case PrSemanticStructure_FENote:
        case PrSemanticStructure_Note: return PrSemanticRole_Note;
        case PrSemanticStructure_Em: return PrSemanticRole_Emphasis;
        case PrSemanticStructure_Strong: return PrSemanticRole_Strong;
        case PrSemanticStructure_Lbl: return context.description ? PrSemanticRole_Term : PrSemanticRole_Generic;
        case PrSemanticStructure_LBody: return context.description ? PrSemanticRole_Definition : PrSemanticRole_Generic;
        case PrSemanticStructure_L:
        case PrSemanticStructure_TOC: return PrSemanticRole_List;
        case PrSemanticStructure_LI:
        case PrSemanticStructure_TOCI: return PrSemanticRole_ListItem;
        case PrSemanticStructure_Table: return PrSemanticRole_Table;
        case PrSemanticStructure_TR: return PrSemanticRole_Row;
        case PrSemanticStructure_TH: return PrSemanticRole_ColumnHeader;
        case PrSemanticStructure_TD: return PrSemanticRole_Cell;
        case PrSemanticStructure_THead:
        case PrSemanticStructure_TBody:
        case PrSemanticStructure_TFoot: return PrSemanticRole_RowGroup;
        case PrSemanticStructure_Caption: return PrSemanticRole_Caption;
        case PrSemanticStructure_Figure: return PrSemanticRole_Image;
        case PrSemanticStructure_Formula: return PrSemanticRole_Math;
        case PrSemanticStructure_BlockQuote: return PrSemanticRole_Blockquote;
        case PrSemanticStructure_Code: return PrSemanticRole_Code;
        case PrSemanticStructure_Link: return PrSemanticRole_Link;
        default: return PrSemanticRole_Generic;
    }
}

// Describes the element from its own entries and its attributes (ISO 32000-2, 14.9 and 14.8.5): its name, replacement
// text, expansion, title, language and table attributes. The strings are held by `strings`.
struct ElementStrings {
    PrRawString name;
    PrRawString actualText;
    PrRawString expansion;
    PrRawString title;
    PrRawString language;
    PrRawString description;

    void reset() {
        PrRawString* all[] = {&name, &actualText, &expansion, &title, &language, &description};
        for (PrRawString* s : all)
            prRawStringReset(s);
    }
};

// Returns the scope of a header cell that Scope gives, or None.
PrSemanticScope scopeOf(const PrPdfValue& scope) {
    if (prPdfValueIsName(&scope, "Row"))
        return PrSemanticScope_Row;
    if (prPdfValueIsName(&scope, "Column"))
        return PrSemanticScope_Column;
    if (prPdfValueIsName(&scope, "Both"))
        return PrSemanticScope_Both;
    return PrSemanticScope_None;
}

void appendElement(Build& b, uint32_t index, const Context& context, uint32_t depth) {
    if (depth >= kPdfDocumentMaxDepth)
        return;
    PdfSemantics& s = b.s;
    const PdfStructure& structure = b.structure;
    const PdfStructElement& element = structure.elements.data[index];
    const PrPdfValue& dictionary = element.dictionary;
    ResolvedType resolved = resolveType(s, structure, dictionary);
    // Artifacts are not content (14.8.2.2).
    if (resolved.type == PrSemanticStructure_Artifact)
        return;
    if (context.flatten) {
        appendFlat(b, index, context.parent, depth);
        return;
    }
    PrSemanticStructure type =
        resolved.type != PrSemanticStructure_None ? resolved.type : PrSemanticStructure_NonStruct;
    Context inner = context;
    PrSemanticNodeDesc desc = prSemanticNodeDescDefault(roleOf(type, context));
    desc.structure = type;
    desc.typeName = resolved.ownName;
    desc.level = uint8_t(resolved.level);
    ElementStrings strings{};

    // The entries that any element may have.
    PrStringView alt = textOf(pdfDocumentGet(s.file, dictionary, "Alt"), strings.name);
    desc.name = alt;
    desc.actualText = textOf(pdfDocumentGet(s.file, dictionary, "ActualText"), strings.actualText);
    desc.expansion = textOf(pdfDocumentGet(s.file, dictionary, "E"), strings.expansion);
    desc.title = textOf(pdfDocumentGet(s.file, dictionary, "T"), strings.title);
    PrStringView language = textOf(pdfDocumentGet(s.file, dictionary, "Lang"), strings.language);
    if (language.size != 0 && !(language == context.language)) {
        desc.language = language;
        inner.language = language;
    }
    // The bounding box of its layout attributes is where it shows, on its page.
    PrRect box{};
    if (element.page != kPrPdfPageNone && pdfDocumentRect(s.file, attribute(s, structure, dictionary, "Layout", "BBox"), &box)) {
        desc.page = treePage(element.page);
        desc.bounds = pageRect(s.text->document, element.page, box);
    }

    // What its type and its place make of it.
    if (resolved.math) {
        desc.role = PrSemanticRole_Math;
        desc.structure = PrSemanticStructure_Formula;
        inner.flatten = true;
    }
    switch (type) {
        case PrSemanticStructure_Document:
        case PrSemanticStructure_DocumentFragment:
            inner.sections = 0;
            inner.section = kPdfStructNone;
            break;
        case PrSemanticStructure_Sect:
            inner.sections = context.sections + 1;
            inner.section = b.s.sections.count;
            break;
        case PrSemanticStructure_Div: {
            // A division with attributes groups what it holds (pdf-aam).
            bool attributed = prPdfDictionaryFind(&dictionary, "A") != nullptr ||
                prPdfDictionaryFind(&dictionary, "C") != nullptr;
            desc.role = attributed ? PrSemanticRole_Group : PrSemanticRole_Generic;
            break;
        }
        case PrSemanticStructure_H:
            // The heading's level is its nesting in sections within its document (Table 366).
            desc.level = uint8_t(clamp(context.sections, 1u, uint32_t(kPrSemanticMaxLevel)));
            break;
        case PrSemanticStructure_Title: desc.level = 1; break;
        case PrSemanticStructure_Private: inner.flatten = true; break;
        case PrSemanticStructure_Figure:
            if (holdsElements(b, index))
                desc.role = PrSemanticRole_Figure;
            break;
        case PrSemanticStructure_L: {
            PrPdfValue numbering = attribute(s, structure, dictionary, "List", "ListNumbering");
            inner.description = prPdfValueIsName(&numbering, "Description");
            break;
        }
        case PrSemanticStructure_LI: break;
        case PrSemanticStructure_Table: {
            PrPdfValue summary = attribute(s, structure, dictionary, "Table", "Summary");
            desc.description = textOf(summary, strings.description);
            inner.tableHead = false;
            inner.rows = nullptr;
            break;
        }
        case PrSemanticStructure_THead: inner.tableHead = true; break;
        case PrSemanticStructure_TBody:
        case PrSemanticStructure_TFoot: inner.tableHead = false; break;
        case PrSemanticStructure_TR:
            inner.row = context.rows != nullptr ? (*context.rows)++ : 0;
            inner.cells = nullptr;
            break;
        case PrSemanticStructure_TH:
        case PrSemanticStructure_TD: {
            uint32_t cell = context.cells != nullptr ? (*context.cells)++ : 0;
            PrPdfValue rowSpan = attribute(s, structure, dictionary, "Table", "RowSpan");
            PrPdfValue columnSpan = attribute(s, structure, dictionary, "Table", "ColSpan");
            if (rowSpan.kind == PrPdfKind_Integer && rowSpan.integer > 1 && rowSpan.integer <= int64_t(UINT32_MAX))
                desc.rowSpan = uint32_t(rowSpan.integer);
            if (columnSpan.kind == PrPdfKind_Integer && columnSpan.integer > 1 &&
                    columnSpan.integer <= int64_t(UINT32_MAX))
                desc.columnSpan = uint32_t(columnSpan.integer);
            if (type == PrSemanticStructure_TH) {
                // A header cell without a scope heads its column in the table's head or first row, and its row as the
                // first cell of a later row (14.8.5.7).
                PrSemanticScope scope = scopeOf(attribute(s, structure, dictionary, "Table", "Scope"));
                if (scope == PrSemanticScope_None && (context.tableHead || context.row == 0))
                    scope = PrSemanticScope_Column;
                else if (scope == PrSemanticScope_None)
                    scope = cell == 0 ? PrSemanticScope_Row : PrSemanticScope_Column;
                desc.headerScope = scope;
                desc.role = scope == PrSemanticScope_Row ? PrSemanticRole_RowHeader : PrSemanticRole_ColumnHeader;
            }
            break;
        }
        case PrSemanticStructure_Form: {
            PrPdfValue role = attribute(s, structure, dictionary, "PrintField", "Role");
            desc.role = printFieldRole(role);
            // PDF 2.0 spells the attribute Checked, and PDF 1.7 checked.
            PrPdfValue checked = attribute(s, structure, dictionary, "PrintField", "Checked");
            if (checked.kind == PrPdfKind_Null)
                checked = attribute(s, structure, dictionary, "PrintField", "checked");
            if (desc.role == PrSemanticRole_Checkbox || desc.role == PrSemanticRole_Radio) {
                desc.states |= PrSemanticStateFlag_Checkable;
                if (prPdfValueIsName(&checked, "on"))
                    desc.states |= PrSemanticStateFlag_Checked;
                else if (prPdfValueIsName(&checked, "neutral"))
                    desc.states |= PrSemanticStateFlag_Mixed;
            }
            break;
        }
        default: break;
    }

    // Its annotations: where a link leads, and what a form field is.
    bool leads = false;
    for (uint32_t i = 0; i < element.kidCount; ++i) {
        const PdfStructKid& kid = structure.kids.data[element.firstKid + i];
        if (kid.kind != PdfStructKidKind_Object)
            continue;
        const PrPdfAnnotation* annotation = annotationOf(s, kid.page, kid.object.number);
        if (annotation == nullptr)
            continue;
        if (type == PrSemanticStructure_Link && !leads && annotation->type == PrPdfAnnotationType_Link)
            leads = linkTarget(s, annotation->action, desc);
        // The element's Alt names a field before the field's own names do.
        if (type == PrSemanticStructure_Form && annotation->type == PrPdfAnnotationType_Widget &&
                describeWidget(*annotation, desc) && alt.size != 0)
            desc.name = alt;
    }
    // A link that leads nowhere is no link (pdf-aam).
    if (type == PrSemanticStructure_Link && !leads)
        desc.role = PrSemanticRole_Generic;

    // The structure tree's one Document element, which PDF/UA-2 requires, is the document itself, whose node the tree's
    // root is: pdf-aam maps it as HTML's body, which a platform's document subsumes. Its language is the document's.
    PrSemanticNode node = kPrSemanticRoot;
    if (type == PrSemanticStructure_Document && depth == 0 && structure.rootKids.count == 1) {
        PrSemanticNodeDesc root = prSemanticTreeNodeDesc(s.tree, kPrSemanticRoot);
        root.structure = type;
        if (desc.language.size != 0)
            root.language = desc.language;
        prSemanticTreeNodeSetDesc(s.tree, kPrSemanticRoot, &root);
    } else {
        node = prSemanticTreeAppendNode(s.tree, context.parent, &desc);
    }
    strings.reset();
    inner.parent = node;
    if (type == PrSemanticStructure_Sect)
        b.s.sections.push(PdfSemanticSection{.section = node, .heading = kPrSemanticNodeNone, .page = 0, .named = false});
    // A section's first heading, outside the sections within it, names it, once its content is read.
    bool heading = type == PrSemanticStructure_H || type == PrSemanticStructure_Hn;
    if (heading && context.section != kPdfStructNone &&
            b.s.sections.data[context.section].heading == kPrSemanticNodeNone)
        b.s.sections.data[context.section].heading = node;
    // Its ID, which a cell's Headers name it by, and the Headers of a cell.
    PrPdfValue id = pdfDocumentGet(s.file, dictionary, "ID");
    if (id.kind == PrPdfKind_String)
        b.identified.push(IdentifiedNode{prPdfValueString(&id), node});
    if (type == PrSemanticStructure_TH || type == PrSemanticStructure_TD) {
        PrPdfValue headers = attribute(s, structure, dictionary, "Table", "Headers");
        if (headers.kind == PrPdfKind_Array && headers.count != 0)
            b.headed.push(HeadedCell{node, headers});
    }

    // Its kids, in order.
    uint32_t rows = 0;
    uint32_t cells = 0;
    if (type == PrSemanticStructure_Table)
        inner.rows = &rows;
    if (type == PrSemanticStructure_TR)
        inner.cells = &cells;
    if (type == PrSemanticStructure_LI)
        inner.description = context.description;
    else if (type != PrSemanticStructure_L && type != PrSemanticStructure_Lbl && type != PrSemanticStructure_LBody)
        inner.description = false;
    for (uint32_t i = 0; i < element.kidCount; ++i) {
        const PdfStructKid& kid = structure.kids.data[element.firstKid + i];
        if (kid.kind == PdfStructKidKind_Element) {
            if (inner.flatten)
                appendFlat(b, kid.element, node, depth + 1);
            else
                appendElement(b, kid.element, inner, depth + 1);
        } else if (kid.kind == PdfStructKidKind_Content && kid.page != kPrPdfPageNone) {
            uint32_t at = prSemanticTreeItemCount(s.tree, node);
            prSemanticTreeAppendKey(s.tree, node, kid.key, {}, treePage(kid.page), PrRect{});
            s.keys.push(PdfSemanticKey{.key = kid.key, .page = kid.page, .node = node, .index = at});
        } else if (kid.kind == PdfStructKidKind_Object) {
            // An annotation shows within its rectangle, on its page.
            PrPdfValue annotation = prPdfFileObject(s.file, kid.object);
            uint32_t page = kid.page;
            const PrPdfValue* p = prPdfDictionaryFind(&annotation, "P");
            if (page == kPrPdfPageNone && p != nullptr && p->kind == PrPdfKind_Reference)
                page = pdfDocumentPageOf(*s.text->document, p->reference.number);
            PrRect rect{};
            if (page == kPrPdfPageNone || !pdfDocumentRect(s.file, pdfDocumentGet(s.file, annotation, "Rect"), &rect))
                continue;
            prSemanticTreeAppendKey(s.tree, node, prPdfAnnotationKey(kid.object.number), {}, treePage(page),
                pageRect(s.text->document, page, rect));
        }
    }
}

// Gives each cell the header cells that its Headers name by their IDs, in order. An ID that names no element of the
// tree names none.
void assignHeaders(Build& b) {
    stableSortItems(b.identified.span(), [](const IdentifiedNode& x, const IdentifiedNode& y) {
        return prStringCompare(PrStringView{reinterpret_cast<const char*>(x.id.data), x.id.size},
            PrStringView{reinterpret_cast<const char*>(y.id.data), y.id.size}) < 0;
    });
    RawArray<PrSemanticNode> headers;
    for (const HeadedCell& cell : b.headed) {
        headers.clear();
        for (uint32_t i = 0; i < cell.headers.count; ++i) {
            PrPdfValue id = pdfDocumentItem(b.s.file, cell.headers, i);
            if (id.kind != PrPdfKind_String)
                continue;
            PrByteView bytes = prPdfValueString(&id);
            PrStringView key{reinterpret_cast<const char*>(bytes.data), bytes.size};
            uint32_t at = partitionPoint(0, b.identified.count, [&](uint32_t j) {
                const IdentifiedNode& n = b.identified.data[j];
                return prStringCompare(PrStringView{reinterpret_cast<const char*>(n.id.data), n.id.size}, key) < 0;
            });
            if (at == b.identified.count)
                continue;
            const IdentifiedNode& found = b.identified.data[at];
            if (PrStringView{reinterpret_cast<const char*>(found.id.data), found.id.size} == key && found.node != cell.node)
                headers.push(found.node);
        }
        if (headers.count != 0)
            prSemanticTreeNodeSetHeaders(b.s.tree, cell.node, headers.data, headers.count);
    }
    headers.reset();
}

// Returns the index of the document's page of the first key of `node` and its descendants, or kPrPdfPageNone if it has
// none.
uint32_t firstKeyPage(const PrSemanticTree* tree, PrSemanticNode node) {
    uint32_t count = prSemanticTreeItemCount(tree, node);
    for (uint32_t i = 0; i < count; ++i) {
        PrSemanticItem item = prSemanticTreeItem(tree, node, i);
        uint32_t page = item.node != kPrSemanticNodeNone ? firstKeyPage(tree, item.node) : documentPage(item.page);
        if (page != kPrPdfPageNone)
            return page;
    }
    return kPrPdfPageNone;
}

// Builds the tree of a tagged document from its structure tree.
void buildTagged(PdfSemantics& s, const PdfStructure& structure) {
    Build b{.s = s, .structure = structure, .headed = {}, .identified = {}};
    Context context{
        .parent = kPrSemanticRoot,
        .language = prSemanticTreeNodeDesc(s.tree, kPrSemanticRoot).language,
        .sections = 0,
        .section = kPdfStructNone,
        .flatten = false,
        .description = false,
        .tableHead = false,
        .rows = nullptr,
        .row = 0,
        .cells = nullptr,
    };
    for (uint32_t element : structure.rootKids)
        appendElement(b, element, context, 0);
    assignHeaders(b);
    b.headed.reset();
    b.identified.reset();
    // A section that a heading names is a region (pdf-aam).
    uint32_t kept = 0;
    for (const PdfSemanticSection& section : s.sections) {
        if (section.heading == kPrSemanticNodeNone)
            continue;
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(s.tree, section.section);
        desc.role = PrSemanticRole_Region;
        prSemanticTreeNodeSetDesc(s.tree, section.section, &desc);
        PdfSemanticSection named = section;
        named.page = firstKeyPage(s.tree, section.heading);
        // A section whose own name names it already keeps it.
        named.named = desc.name.size != 0 || named.page == kPrPdfPageNone;
        s.sections.data[kept++] = named;
    }
    s.sections.count = kept;
    stableSortItems(s.keys.span(), [](const PdfSemanticKey& x, const PdfSemanticKey& y) { return x.key < y.key; });
}

// ---------------------------------------------------------------------------------------------------------------------
// The outline

// Appends the outline's items from `first` to `end`, which are siblings and their subtrees, to `list`: each a list item
// holding a link to its destination, and the list of its own items.
void appendOutlineItems(PdfSemantics& s, const PrPdfOutlineItem* items, uint32_t first, uint32_t end, PrSemanticNode list) {
    for (uint32_t i = first; i < end; i = items[i].end) {
        const PrPdfOutlineItem& outlineItem = items[i];
        PrSemanticNodeDesc itemDesc = prSemanticNodeDescDefault(PrSemanticRole_ListItem);
        PrSemanticNode item = prSemanticTreeAppendNode(s.tree, list, &itemDesc);
        PrSemanticNodeDesc link = prSemanticNodeDescDefault(PrSemanticRole_Link);
        link.name = outlineItem.title;
        if (!linkTarget(s, outlineItem.action, link))
            link.role = PrSemanticRole_Generic;
        prSemanticTreeAppendNode(s.tree, item, &link);
        if (outlineItem.end > i + 1) {
            PrSemanticNodeDesc nested = prSemanticNodeDescDefault(PrSemanticRole_List);
            PrSemanticNode sublist = prSemanticTreeAppendNode(s.tree, item, &nested);
            appendOutlineItems(s, items, i + 1, outlineItem.end, sublist);
        }
    }
}

// Appends the document's outline (pr/pdf_outline.h), if it has one, to the root, after the content: a navigation of the
// outline's items.
void appendOutline(PdfSemantics& s) {
    uint32_t count = 0;
    const PrPdfOutlineItem* items = prPdfDocumentOutline(s.text->document, &count);
    if (count == 0)
        return;
    PrSemanticNodeDesc navigation = prSemanticNodeDescDefault(PrSemanticRole_Navigation);
    navigation.name = "Outline";
    PrSemanticNode node = prSemanticTreeAppendNode(s.tree, kPrSemanticRoot, &navigation);
    PrSemanticNodeDesc listDesc = prSemanticNodeDescDefault(PrSemanticRole_List);
    PrSemanticNode list = prSemanticTreeAppendNode(s.tree, node, &listDesc);
    appendOutlineItems(s, items, 0, count, list);
}

// ---------------------------------------------------------------------------------------------------------------------
// Reading pages

// Appends the text of `node` and its descendants' keys to `out`, separated by spaces.
void appendSubtreeText(const PrSemanticTree* tree, PrSemanticNode node, PrRawString& out) {
    uint32_t count = prSemanticTreeItemCount(tree, node);
    for (uint32_t i = 0; i < count; ++i) {
        PrSemanticItem item = prSemanticTreeItem(tree, node, i);
        if (item.node != kPrSemanticNodeNone) {
            appendSubtreeText(tree, item.node, out);
            continue;
        }
        prRawStringAppend(&out, item.text);
    }
}

// Fills in the keys of a tagged document's page from the runs of the page's text: each sequence's text, its runs joined
// in reading order, and the union of where they show. A line's end shows as a space, between the runs of a sequence and
// after a sequence that ends a line, so that text joined across sequences keeps its words apart.
void readTaggedPage(PdfSemantics& s, uint32_t index) {
    const PdfTextPage& page = pdfTextReadPage(*s.text, index);
    RawArray<uint32_t> byKey;
    for (uint32_t i = 0; i < page.runs.count; ++i)
        byKey.push(i);
    stableSortItems(byKey.span(), [&](uint32_t a, uint32_t b) { return page.runs.data[a].key < page.runs.data[b].key; });
    PrRawString text = prRawStringEmpty();
    PrStringView all = prRawStringView(&page.text);
    for (uint32_t i = 0; i < byKey.count;) {
        uint64_t key = page.runs.data[byKey.data[i]].key;
        uint32_t end = i;
        prRawStringReplace(&text, "");
        PrRect bounds = page.runs.data[byKey.data[i]].bounds;
        for (; end < byKey.count && page.runs.data[byKey.data[end]].key == key; ++end) {
            const PdfTextRun& run = page.runs.data[byKey.data[end]];
            PrStringView own{all.data + run.textStart, run.textSize};
            PrStringView have = prRawStringView(&text);
            bool newLine = end > i && page.runs.data[byKey.data[end - 1]].line != run.line;
            if (newLine && have.size != 0 && have.data[have.size - 1] != ' ' && own.size != 0 && own.data[0] != ' ')
                prRawStringAppend(&text, " ");
            prRawStringAppend(&text, own);
            bounds = PrRect{
                prF32Min(bounds.left, run.bounds.left), prF32Min(bounds.top, run.bounds.top),
                prF32Max(bounds.right, run.bounds.right), prF32Max(bounds.bottom, run.bounds.bottom),
            };
        }
        // The runs are in the order of the page's lines, so the run after a sequence's last is on its line unless the
        // sequence ends the line.
        uint32_t last = byKey.data[end - 1];
        bool endsLine = last + 1 == page.runs.count || page.runs.data[last + 1].line != page.runs.data[last].line;
        PrStringView have = prRawStringView(&text);
        if (endsLine && have.size != 0 && have.data[have.size - 1] != ' ')
            prRawStringAppend(&text, " ");
        i = end;
        uint32_t at = partitionPoint(0, s.keys.count, [&](uint32_t k) { return s.keys.data[k].key < key; });
        if (at == s.keys.count || s.keys.data[at].key != key || s.keys.data[at].page != index)
            continue;
        const PdfSemanticKey& found = s.keys.data[at];
        PrRect shown{
            bounds.left - page.origin.x, bounds.top - page.origin.y, bounds.right - page.origin.x,
            bounds.bottom - page.origin.y,
        };
        prSemanticTreeSetKeyContent(s.tree, found.node, found.index, prRawStringView(&text), shown);
    }
    // The sections that the headings on the page name.
    for (PdfSemanticSection& section : s.sections) {
        if (section.named || section.page != index)
            continue;
        section.named = true;
        prRawStringReplace(&text, "");
        appendSubtreeText(s.tree, section.heading, text);
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(s.tree, section.section);
        desc.name = prStringTrim(prRawStringView(&text));
        prSemanticTreeNodeSetDesc(s.tree, section.section, &desc);
    }
    prRawStringReset(&text);
    byKey.reset();
}

// Appends what an untagged document's page holds to its region: a paragraph for each block of its text, whose keys are
// its lines, and a link for each of its link annotations.
void readUntaggedPage(PdfSemantics& s, uint32_t index) {
    const PdfTextPage& page = pdfTextReadPage(*s.text, index);
    PrSemanticNode region = s.pageNodes.data[index];
    PrSemanticNode paragraph = kPrSemanticNodeNone;
    PrStringView all = prRawStringView(&page.text);
    for (uint32_t i = 0; i < page.lines.count; ++i) {
        const PdfTextLine& line = page.lines.data[i];
        if (paragraph == kPrSemanticNodeNone || line.before == PrTextSeparation_Paragraph) {
            PrSemanticNodeDesc desc = prSemanticNodeDescDefault(PrSemanticRole_Paragraph);
            paragraph = prSemanticTreeAppendNode(s.tree, region, &desc);
        }
        PrRect shown{
            line.bounds.left - page.origin.x, line.bounds.top - page.origin.y,
            line.bounds.right - page.origin.x, line.bounds.bottom - page.origin.y,
        };
        prSemanticTreeAppendKey(s.tree, paragraph, pdfTextLineNode(index, i),
            PrStringView{all.data + line.textStart, line.textSize}, treePage(index), shown);
    }
    // Its links, and its form fields' widgets, each in the area of its rectangle.
    uint32_t count = 0;
    const PrPdfAnnotation* annotations = prPdfPageAnnotations(s.text->document, index, &count);
    for (uint32_t i = 0; i < count; ++i) {
        const PrPdfAnnotation& annotation = annotations[i];
        if (annotation.object.number == kPrPdfObjectNone || prRectIsEmpty(annotation.rect))
            continue;
        PrSemanticNodeDesc desc = prSemanticNodeDescDefault(PrSemanticRole_Link);
        desc.name = annotation.contents;
        bool shown = false;
        if (annotation.type == PrPdfAnnotationType_Link)
            shown = linkTarget(s, annotation.action, desc);
        else if (annotation.type == PrPdfAnnotationType_Widget)
            shown = describeWidget(annotation, desc);
        if (!shown)
            continue;
        PrSemanticNode node = prSemanticTreeAppendNode(s.tree, region, &desc);
        prSemanticTreeAppendKey(s.tree, node, prPdfAnnotationKey(annotation.object.number), {}, treePage(index),
            pageRect(s.text->document, index, annotation.rect));
    }
}

void readPage(void* PR_NULLABLE context, PrSemanticTree* tree, uint32_t page) {
    PdfSemantics& s = *static_cast<PdfSemantics*>(context);
    PR_ASSERT(tree == s.tree);
    uint32_t index = documentPage(page);
    if (s.tagged)
        readTaggedPage(s, index);
    else
        readUntaggedPage(s, index);
}

// What the parse of a document's XMP metadata finds of its title: dc:title, a language alternative (rdf:Alt) whose
// items (rdf:li) are the title in a language each, by xml:lang, or the text of dc:title itself.
struct XmpTitle {
    uint32_t titleDepth = 0;            // the depth of the open dc:title, or zero outside one
    uint32_t depth = 0;
    bool inItem = false;
    bool itemDefault = false;
    PrRawString text = prRawStringEmpty();          // the open item's text, or dc:title's own
    PrRawString chosen = prRawStringNull();         // the x-default item's text, or else the first item's
    bool chosenDefault = false;
};

constexpr PrStringView kDcSpace = "http://purl.org/dc/elements/1.1/";
constexpr PrStringView kRdfSpace = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";
constexpr PrStringView kXmlSpace = "http://www.w3.org/XML/1998/namespace";

PrStatus xmpStart(void* PR_NULLABLE context, PrXmlParser*, const PrXmlName* name,
        const PrXmlAttribute* PR_NULLABLE attributes, uint32_t attributeCount) {
    XmpTitle& t = *static_cast<XmpTitle*>(context);
    ++t.depth;
    if (t.titleDepth == 0 && name->space == kDcSpace && name->local == "title" && prRawStringIsNull(&t.chosen)) {
        t.titleDepth = t.depth;
        prRawStringClear(&t.text);
    } else if (t.titleDepth != 0 && name->space == kRdfSpace && name->local == "li") {
        t.inItem = true;
        t.itemDefault = false;
        prRawStringClear(&t.text);
        for (uint32_t i = 0; i < attributeCount; ++i) {
            const PrXmlAttribute& a = attributes[i];
            if (a.name.space == kXmlSpace && a.name.local == "lang" && a.value == "x-default")
                t.itemDefault = true;
        }
    }
    return PrStatus_Ok;
}

PrStatus xmpEnd(void* PR_NULLABLE context, PrXmlParser*, const PrXmlName* name) {
    XmpTitle& t = *static_cast<XmpTitle*>(context);
    if (t.inItem && name->space == kRdfSpace && name->local == "li") {
        t.inItem = false;
        if (prRawStringIsNull(&t.chosen) || (t.itemDefault && !t.chosenDefault)) {
            prRawStringReset(&t.chosen);
            t.chosen = prRawStringClone(&t.text);
            t.chosenDefault = t.itemDefault;
        }
        prRawStringClear(&t.text);
    } else if (t.depth == t.titleDepth) {
        // A title without items is its own text.
        if (prRawStringIsNull(&t.chosen) && !prRawStringIsEmpty(&t.text))
            t.chosen = prRawStringClone(&t.text);
        t.titleDepth = 0;
    }
    --t.depth;
    return PrStatus_Ok;
}

PrStatus xmpText(void* PR_NULLABLE context, PrXmlParser*, PrStringView data) {
    XmpTitle& t = *static_cast<XmpTitle*>(context);
    if (t.titleDepth != 0)
        prRawStringAppend(&t.text, data);
    return PrStatus_Ok;
}

// Writes the title that the document's metadata stream (ISO 32000-2, 14.3.2) gives in its XMP to `out`, and returns it,
// or returns the null view if the stream gives none. The XMP is read as UTF-8, its encoding in PDF.
PrStringView metadataTitle(PrPdfFile* file, const PrPdfValue& catalog, PrRawString& out) {
    PrPdfValue metadata = pdfDocumentGet(file, catalog, "Metadata");
    if (metadata.kind != PrPdfKind_Stream)
        return PrStringView{};
    PrPdfStreamData data{};
    if (prPdfStreamDecode(file, &metadata, &data) != PrStatus_Ok || data.filter != PrPdfFilter_None) {
        prBlobRelease(data.data);
        return PrStringView{};
    }
    PrByteView bytes = prBlobBytes(data.data);
    XmpTitle title;
    PrXmlHandler handler{.context = &title, .startElement = xmpStart, .endElement = xmpEnd, .text = xmpText};
    // What the parse found before any error is kept: a packet's trailing padding may be damaged.
    prXmlParse(PrStringView{reinterpret_cast<const char*>(bytes.data), bytes.size}, &handler, nullptr);
    prBlobRelease(data.data);
    prRawStringReset(&title.text);
    if (prRawStringIsNull(&title.chosen))
        return PrStringView{};
    prRawStringReset(&out);
    out = title.chosen;
    return prRawStringView(&out);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrPdfSemantics : PdfSemantics {};

PrPdfSemantics* prPdfSemanticsCreate(PrPdfText* text) {
    PrPdfSemantics* s = allocZeroed<PrPdfSemantics>();
    s->text = text;
    const PrPdfDocument* document = text->document;
    s->file = prPdfDocumentFile(document);
    // The document: its title, from its metadata's dc:title, as PDF 2.0 and PDF/UA name a document, or else its
    // information dictionary's Title, which PDF 2.0 deprecates; and its language.
    PrRawString title = prRawStringEmpty();
    PrRawString language = prRawStringEmpty();
    PrSemanticNodeDesc root = prSemanticNodeDescDefault(PrSemanticRole_Document);
    PrPdfValue catalog = prPdfDocumentCatalog(document);
    root.name = metadataTitle(s->file, catalog, title);
    if (root.name.size == 0) {
        PrPdfValue info = pdfDocumentGet(s->file, prPdfFileTrailer(s->file), "Info");
        root.name = textOf(pdfDocumentGet(s->file, info, "Title"), title);
    }
    root.language = textOf(pdfDocumentGet(s->file, catalog, "Lang"), language);
    s->tree = prSemanticTreeCreate(&root);
    prRawStringReset(&title);
    prRawStringReset(&language);
    uint32_t pageCount = prPdfDocumentPageCount(document);
    PrSemanticPageReader reader{.context = s, .read = readPage};
    prSemanticTreeSetPages(s->tree, pageCount, &reader);
    const PdfStructure& structure = pdfTextStructure(*text);
    s->tagged = structure.root.kind == PrPdfKind_Dictionary;
    if (s->tagged) {
        buildTagged(*s, structure);
    } else {
        // Each page is a region, named by its number, which its read fills.
        for (uint32_t i = 0; i < pageCount; ++i) {
            char digits[16];
            uint32_t size = 0;
            for (uint32_t n = i + 1; n != 0; n /= 10)
                digits[size++] = char('0' + n % 10);
            char name[24] = {'P', 'a', 'g', 'e', ' '};
            for (uint32_t k = 0; k < size; ++k)
                name[5 + k] = digits[size - 1 - k];
            PrSemanticNodeDesc region = prSemanticNodeDescDefault(PrSemanticRole_Region);
            region.name = PrStringView{name, 5 + size};
            s->pageNodes.push(prSemanticTreeAppendNode(s->tree, kPrSemanticRoot, &region));
        }
    }
    appendOutline(*s);
    return s;
}

void prPdfSemanticsDestroy(PrPdfSemantics* PR_NULLABLE semantics) {
    if (semantics == nullptr)
        return;
    prSemanticTreeDestroy(semantics->tree);
    semantics->keys.reset();
    semantics->sections.reset();
    semantics->pageNodes.reset();
    prMemoryFree(semantics);
}

PrSemanticTree* prPdfSemanticsTree(PrPdfSemantics* semantics) {
    return semantics->tree;
}

bool prPdfSemanticsTagged(const PrPdfSemantics* semantics) {
    return semantics->tagged;
}

PR_ASSUME_NONNULL_END

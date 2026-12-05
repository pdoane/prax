#include "html/src/html_serialize.h"

#include "pr/raw_array.h"
#include "pr/string_ops.h"

#include "dom/src/dom_node.h"

namespace pr_impl {
namespace {

// A serialization in progress, which stops once it would grow past what a buffer holds.
struct HtmlWriter {
    PrTextBuffer* text;
    bool full;
};

void put(HtmlWriter* out, PrStringView text) {
    if (out->full || text.size > UINT32_MAX - out->text->size) {
        out->full = true;
        return;
    }
    prTextBufferAppend(out->text, text);
}

// Returns true if serialization skips the element's children. These are the void elements (html/#void-elements), and
// the legacy elements whose children serialization also skips.
bool skipsChildren(const PrDomElement* element) {
    if (element->space != PrDomNamespace_Html)
        return false;
    switch (element->tag) {
        case PrDomTag_Area:
        case PrDomTag_Base:
        case PrDomTag_Basefont:
        case PrDomTag_Bgsound:
        case PrDomTag_Br:
        case PrDomTag_Col:
        case PrDomTag_Embed:
        case PrDomTag_Frame:
        case PrDomTag_Hr:
        case PrDomTag_Img:
        case PrDomTag_Input:
        case PrDomTag_Keygen:
        case PrDomTag_Link:
        case PrDomTag_Meta:
        case PrDomTag_Param:
        case PrDomTag_Source: case PrDomTag_Track: case PrDomTag_Wbr:
            return true;
        default:
            return false;
    }
}

// Returns true if text in `parent` is written unescaped. This holds for the raw text elements, and for the legacy
// elements that the parser reads as raw text. noscript is among them if scripting is enabled, which no serialization
// here assumes.
bool isRawText(const PrDomNode* PR_NULLABLE parent) {
    if (parent == nullptr || parent->type != PrDomNodeType_Element || parent->space != PrDomNamespace_Html)
        return false;
    switch (static_cast<const PrDomElement*>(parent)->tag) {
        case PrDomTag_Style:
        case PrDomTag_Script:
        case PrDomTag_Xmp:
        case PrDomTag_Iframe:
        case PrDomTag_Noembed:
        case PrDomTag_Noframes: case PrDomTag_Plaintext:
            return true;
        default:
            return false;
    }
}

// Appends `text` escaped by html/#escapingString, in attribute mode if `attribute` is set.
void appendEscaped(HtmlWriter* out, PrStringView text, bool attribute) {
    size_t run = 0;
    for (size_t i = 0; i < text.size; ++i) {
        PrStringView replacement = {};
        size_t width = 1;
        char c = text.data[i];
        if (c == '&')
            replacement = "&amp;";
        else if (c == '<')
            replacement = "&lt;";
        else if (c == '>')
            replacement = "&gt;";
        else if (c == '"' && attribute)
            replacement = "&quot;";
        else if (c == '\xc2' && i + 1 < text.size && text.data[i + 1] == '\xa0') {
            replacement = "&nbsp;";
            width = 2;
        }
        if (replacement.size == 0)
            continue;
        put(out, PrStringView{text.data + run, uint32_t(i - run)});
        put(out, replacement);
        i += width - 1;
        run = i + 1;
    }
    put(out, PrStringView{text.data + run, uint32_t(text.size - run)});
}

// Appends an attribute's serialized name, as html/#html-fragment-serialisation-algorithm writes it.
void appendAttributeName(HtmlWriter* out, const PrDomAttr* attribute) {
    PrStringView name = prRawStringView(&attribute->name);
    switch (attribute->space) {
        case PrDomNamespace_Xml:
            put(out, "xml:");
            break;
        case PrDomNamespace_XmlNs:
            if (name != "xmlns")
                put(out, "xmlns:");
            break;
        case PrDomNamespace_XLink:
            put(out, "xlink:");
            break;
        default:
            // An attribute in no namespace has no prefix, and one in any other is written by its qualified name.
            if (PrStringView prefix = domAttributePrefix(attribute); prefix.data != nullptr) {
                put(out, prefix);
                put(out, ":");
            }
            break;
    }
    put(out, name);
}

// Appends an element's serialized tag name, as html/#html-fragment-serialisation-algorithm writes it: its local name in
// the HTML, SVG and MathML namespaces, and its qualified name in any other.
void appendElementName(HtmlWriter* out, const PrDomElement* element) {
    bool known = element->space == PrDomNamespace_Html || element->space == PrDomNamespace_Svg ||
        element->space == PrDomNamespace_MathMl;
    if (!known && element->state != nullptr && !prRawStringIsNull(&element->state->prefix)) {
        put(out, prRawStringView(&element->state->prefix));
        put(out, ":");
    }
    put(out, domElementName(element));
}

// The first child that serializes in `node`: a template's are its contents' (html/#the-template-element).
const PrDomNode* PR_NULLABLE firstChild(const PrDomNode* node) {
    if (domIsHtml(domElementFromNode(node), PrDomTag_Template)) {
        const PrDomNode* contents = domElementContents(static_cast<const PrDomElement*>(node));
        return contents != nullptr ? contents->first : nullptr;
    }
    return node->first;
}

// A node whose children are being serialized, and the element, if it is one, whose end tag follows them.
struct OpenNode {
    const PrDomNode* PR_NULLABLE next;
    const PrDomElement* PR_NULLABLE element;
};

// Appends `node` itself, or opens it if its children follow.
void serializeOne(HtmlWriter* out, const PrDomNode* node, RawArray<OpenNode>* open) {
    switch (node->type) {
        case PrDomNodeType_Element: {
            const PrDomElement* element = static_cast<const PrDomElement*>(node);
            put(out, "<");
            appendElementName(out, element);
            for (const PrDomAttr* attribute = element->firstAttribute; attribute != nullptr;
                    attribute = static_cast<const PrDomAttr*>(attribute->next)) {
                put(out, " ");
                appendAttributeName(out, attribute);
                put(out, "=\"");
                appendEscaped(out, prRawStringView(&attribute->value), true);
                put(out, "\"");
            }
            put(out, ">");
            if (!skipsChildren(element))
                open->push({.next = firstChild(element), .element = element});
            return;
        }
        case PrDomNodeType_Text:
        case PrDomNodeType_CdataSection: {
            PrStringView data = prRawStringView(&static_cast<const PrDomCharacterData*>(node)->data);
            if (isRawText(node->parent))
                put(out, data);
            else
                appendEscaped(out, data, false);
            return;
        }
        case PrDomNodeType_Comment:
            put(out, "<!--");
            put(out, prRawStringView(&static_cast<const PrDomCharacterData*>(node)->data));
            put(out, "-->");
            return;
        case PrDomNodeType_ProcessingInstruction: {
            const PrDomProcessingInstruction* instruction = static_cast<const PrDomProcessingInstruction*>(node);
            put(out, "<?");
            put(out, prRawStringView(&instruction->target));
            put(out, " ");
            put(out, prRawStringView(&instruction->data));
            put(out, ">");
            return;
        }
        case PrDomNodeType_DocumentType:
            put(out, "<!DOCTYPE ");
            put(out, prRawStringView(&static_cast<const PrDomDocumentType*>(node)->name));
            put(out, ">");
            return;
        default:
            open->push({.next = node->first, .element = nullptr});
            return;
    }
}

// Appends what the open nodes hold, and their end tags, in constant native stack whatever the depth of the tree.
void serializeOpen(HtmlWriter* out, RawArray<OpenNode>* open) {
    while (open->count != 0 && !out->full) {
        OpenNode& parent = open->last();
        const PrDomNode* child = parent.next;
        if (child == nullptr) {
            if (parent.element != nullptr) {
                put(out, "</");
                appendElementName(out, parent.element);
                put(out, ">");
            }
            open->pop();
            continue;
        }
        parent.next = child->next;
        serializeOne(out, child, open);
    }
    open->reset();
}

} // namespace

PrStatus htmlSerializeNode(PrTextBuffer* text, const PrDomNode* node) {
    HtmlWriter out = {.text = text, .full = false};
    RawArray<OpenNode> open{};
    serializeOne(&out, node, &open);
    serializeOpen(&out, &open);
    return out.full ? PrStatus_Limit : PrStatus_Ok;
}

PrStatus htmlSerializeChildren(PrTextBuffer* text, const PrDomNode* node) {
    HtmlWriter out = {.text = text, .full = false};
    RawArray<OpenNode> open{};
    open.push({.next = firstChild(node), .element = nullptr});
    serializeOpen(&out, &open);
    return out.full ? PrStatus_Limit : PrStatus_Ok;
}

} // namespace pr_impl

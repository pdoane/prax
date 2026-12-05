// The XML serialization of nodes (prDomXmlSerialize), as DOM-Parsing/#dfn-xml-serialization describes it: an element's
// namespace and its attributes' namespaces are declared where the declarations in scope do not already name them, by
// the prefixes that the nodes give or by prefixes that the serialization makes up.
//
// DOM-Parsing - https://w3c.github.io/DOM-Parsing/#xml-serialization

#include "pr/dom_xml_serialize.h"

#include "pr/arena.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/xml.h"

#include "dom/src/dom_node.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

namespace {

constexpr PrStringView kXmlNamespace = "http://www.w3.org/XML/1998/namespace";
constexpr PrStringView kXmlnsNamespace = "http://www.w3.org/2000/xmlns/";
constexpr PrStringView kHtmlNamespace = "http://www.w3.org/1999/xhtml";

// An entry of a namespace prefix map (DOM-Parsing/#dfn-namespace-prefix-map): a prefix that names `space`, the null
// view for the null namespace. The entries of a namespace are its prefixes in the order that they were added.
struct PrefixEntry {
    PrStringView space;
    PrStringView prefix;
};

// A node whose children are being serialized: a document, a fragment, or an element whose start tag is written.
struct OpenNode {
    const PrDomNode* PR_NULLABLE next;  // the child to serialize next, or null once they are done
    PrStringView inherited;             // the namespace that the children inherit
    PrRawString qualified;              // an element's qualified name, for its end tag, or null for a node without
    uint32_t scope;                     // the count of the prefix map's entries before the element's own
};

// A serialization in progress. The prefix map is a stack: an element's copy of its parent's map is the entries that
// were there when it began and the entries that it adds, which go when it ends. The open nodes are a stack too, so that
// a tree of any depth serializes in constant native stack.
struct XmlSerializer {
    PrTextBuffer out;
    RawArray<OpenNode> open;
    RawArray<PrefixEntry> prefixes;
    Arena generated;                    // the text of the prefixes that the serialization made up, which stays put
    uint32_t prefixIndex;
    bool requireWellFormed;
    bool failed;                        // a node was not well-formed, which the serialization requires, or `full`
    bool full;                          // the serialization grew past what a buffer holds
};

// Appends `text`, unless it would grow the serialization past what a buffer holds, which fails it.
void put(XmlSerializer* s, PrStringView text) {
    if (s->failed)
        return;
    if (text.size > UINT32_MAX - s->out.size) {
        s->failed = true;
        s->full = true;
        return;
    }
    prTextBufferAppend(&s->out, text);
}

bool hasByte(PrStringView text, char byte) {
    return prStringFindByte(text, byte) != text.size;
}

bool contains(PrStringView text, PrStringView needle) {
    return prStringFind(text, needle) != text.size;
}

bool sameNamespace(PrStringView a, PrStringView b) {
    return (a.data == nullptr) == (b.data == nullptr) && (a.data == nullptr || a == b);
}

// Fails the serialization if it requires well-formed nodes and `bad` holds.
bool illFormed(XmlSerializer* s, bool bad) {
    if (bad && s->requireWellFormed)
        s->failed = true;
    return s->failed;
}

// Returns true if `text`, which is WTF-8, matches XML's Char production in every code point: no control character but
// tab, line feed and carriage return, no surrogate, and neither U+FFFE nor U+FFFF.
bool isXmlChars(PrStringView text) {
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(text.data);
    for (size_t i = 0; i < text.size;) {
        uint8_t lead = bytes[i];
        uint32_t c = lead;
        size_t length = 1;
        if (lead >= 0xF0) {
            length = 4;
            c = lead & 0x07;
        } else if (lead >= 0xE0) {
            length = 3;
            c = lead & 0x0F;
        } else if (lead >= 0xC0) {
            length = 2;
            c = lead & 0x1F;
        }
        for (size_t k = 1; k < length && i + k < text.size; ++k)
            c = c << 6 | (bytes[i + k] & 0x3F);
        i += length;
        bool valid = c == 0x9 || c == 0xA || c == 0xD || (c >= 0x20 && c <= 0xD7FF) || (c >= 0xE000 && c <= 0xFFFD) ||
            (c >= 0x10000 && c <= 0x10FFFF);
        if (!valid)
            return false;
    }
    return true;
}

// Returns true if `text` matches XML's PubidChar production in every character.
bool isPubidChars(PrStringView text) {
    for (char c : text) {
        bool valid = c == ' ' || c == '\r' || c == '\n' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || hasByte("-'()+,./:=?;!*#@$_%", c);
        if (!valid)
            return false;
    }
    return true;
}

// Appends `text` with &, < and >, and in an attribute's value " and white space but the space, escaped.
void appendEscaped(XmlSerializer* s, PrStringView text, bool attribute) {
    size_t run = 0;
    for (size_t i = 0; i < text.size; ++i) {
        PrStringView replacement = {};
        char c = text.data[i];
        if (c == '&')
            replacement = "&amp;";
        else if (c == '<')
            replacement = "&lt;";
        else if (c == '>')
            replacement = "&gt;";
        else if (c == '"' && attribute)
            replacement = "&quot;";
        // White space other than a space would read back as a space, so a value that is to round-trip writes it as a
        // reference.
        else if (c == '\t' && attribute)
            replacement = "&#x9;";
        else if (c == '\n' && attribute)
            replacement = "&#xA;";
        else if (c == '\r' && attribute)
            replacement = "&#xD;";
        if (replacement.size == 0)
            continue;
        put(s, PrStringView{text.data + run, i - run});
        put(s, replacement);
        run = i + 1;
    }
    put(s, PrStringView{text.data + run, text.size - run});
}

// DOM-Parsing/#dfn-serializing-an-attribute-value
void appendAttributeValue(XmlSerializer* s, PrStringView value) {
    if (illFormed(s, !isXmlChars(value)))
        return;
    appendEscaped(s, value, true);
}

// DOM-Parsing/#dfn-retrieving-a-preferred-prefix-string: the prefix of `space` that is `preferred`, or else the last
// that the map holds, or the null view if it holds none.
PrStringView preferredPrefix(const XmlSerializer* s, PrStringView preferred, PrStringView space) {
    PrStringView found = {};
    for (const PrefixEntry& entry : s->prefixes) {
        if (!sameNamespace(entry.space, space))
            continue;
        found = entry.prefix;
        if (preferred.data != nullptr && entry.prefix == preferred)
            return entry.prefix;
    }
    return found;
}

// Returns true if the map holds `prefix` for `space` (DOM-Parsing/#dfn-found).
bool prefixFound(const XmlSerializer* s, PrStringView prefix, PrStringView space) {
    for (const PrefixEntry& entry : s->prefixes) {
        if (sameNamespace(entry.space, space) && entry.prefix == prefix)
            return true;
    }
    return false;
}

// DOM-Parsing/#dfn-generating-a-prefix: ns1, ns2 and so on, which the map then holds for `space`.
PrStringView generatePrefix(XmlSerializer* s, PrStringView space) {
    char digits[10];
    uint32_t count = 0;
    for (uint32_t index = ++s->prefixIndex; index != 0 || count == 0; index /= 10)
        digits[count++] = char('0' + index % 10);
    char* text = s->generated.alloc<char>(2 + count);
    PrStringView prefix = {text, 2 + count};
    *text++ = 'n';
    *text++ = 's';
    while (count != 0)
        *text++ = digits[--count];
    s->prefixes.push({.space = space, .prefix = prefix});
    return prefix;
}

// The local prefixes of an element: the prefixes that its own attributes declare, and the namespaces that they name.
struct LocalPrefix {
    PrStringView prefix;
    PrStringView space;
};

// DOM-Parsing/#dfn-recording-the-namespace-information: adds the element's own prefix declarations to the map, and
// returns the value of its default namespace declaration, or the null view if it has none.
PrStringView recordNamespaces(XmlSerializer* s, const PrDomElement* element, RawArray<LocalPrefix>* local) {
    PrStringView defaultNamespace = {};
    for (const PrDomAttr* attribute = element->firstAttribute; attribute != nullptr;
            attribute = static_cast<const PrDomAttr*>(attribute->next)) {
        if (prDomAttrNamespaceUri(attribute) != kXmlnsNamespace)
            continue;
        PrStringView prefix = prDomAttrPrefix(attribute);
        if (prefix.data == nullptr) {
            defaultNamespace = prDomAttrValue(attribute);
            continue;
        }
        PrStringView name = prDomAttrLocalName(attribute);
        PrStringView space = prDomAttrValue(attribute);
        if (space == kXmlNamespace)
            continue;
        if (space.size == 0)
            space = {};
        if (prefixFound(s, name, space))
            continue;
        s->prefixes.push({.space = space, .prefix = name});
        local->push({.prefix = name, .space = space});
    }
    return defaultNamespace;
}

const PrStringView* PR_NULLABLE localPrefix(const RawArray<LocalPrefix>& local, PrStringView prefix) {
    for (const LocalPrefix& entry : local) {
        if (entry.prefix == prefix)
            return &entry.space;
    }
    return nullptr;
}

// DOM-Parsing/#dfn-xml-serialization-of-the-attributes. The localname set that the algorithm keeps finds no attribute
// twice: an element's attributes are of distinct namespaces and local names, as setting one replaces another of the
// same (dom/#concept-element-attributes-set).
void appendAttributes(XmlSerializer* s, const PrDomElement* element, const RawArray<LocalPrefix>& local,
        bool ignoreNamespaceDefinition) {
    for (const PrDomAttr* attribute = element->firstAttribute; attribute != nullptr && !s->failed;
            attribute = static_cast<const PrDomAttr*>(attribute->next)) {
        PrStringView space = prDomAttrNamespaceUri(attribute);
        PrStringView name = prDomAttrLocalName(attribute);
        PrStringView value = prDomAttrValue(attribute);
        // An attribute named xmlns in no namespace would read back as a declaration, and so it goes.
        if (space.data == nullptr && name == "xmlns") {
            if (illFormed(s, true))
                return;
            continue;
        }
        PrStringView prefix = {};
        if (space.data != nullptr) {
            prefix = preferredPrefix(s, prDomAttrPrefix(attribute), space);
            if (space == kXmlnsNamespace) {
                PrStringView own = prDomAttrPrefix(attribute);
                const PrStringView* declared = own.data != nullptr ? localPrefix(local, name) : nullptr;
                PrStringView declaring = value.size != 0 ? value : PrStringView{};
                bool skip = value == kXmlNamespace || (own.data == nullptr && ignoreNamespaceDefinition) ||
                    (own.data != nullptr && (declared == nullptr || !sameNamespace(*declared, declaring)));
                if (skip)
                    continue;
                if (illFormed(s, value == kXmlnsNamespace) || illFormed(s, own.data != nullptr && value.size == 0))
                    return;
                if (own == "xmlns")
                    prefix = "xmlns";
            } else if (prefix.data == nullptr) {
                prefix = generatePrefix(s, space);
                put(s, " xmlns:");
                put(s, prefix);
                put(s, "=\"");
                appendAttributeValue(s, space);
                put(s, "\"");
            }
        }
        if (illFormed(s, hasByte(name, ':') || !prXmlIsName(name) || (name == "xmlns" && space.data == nullptr)))
            return;
        put(s, " ");
        if (prefix.data != nullptr) {
            put(s, prefix);
            put(s, ":");
        }
        put(s, name);
        put(s, "=\"");
        appendAttributeValue(s, value);
        put(s, "\"");
    }
}

// Opens a node whose children serialize next, which `qualified`, if it is not null, closes as an element.
void openNode(XmlSerializer* s, const PrDomNode* parent, PrStringView inherited, PrRawString qualified, uint32_t scope) {
    s->open.push({.next = parent->first, .inherited = inherited, .qualified = qualified, .scope = scope});
}

// Closes the innermost open node: an element's end tag, and the prefixes that it added go.
void closeNode(XmlSerializer* s) {
    OpenNode& node = s->open.last();
    if (!prRawStringIsNull(&node.qualified)) {
        put(s, "</");
        put(s, prRawStringView(&node.qualified));
        put(s, ">");
    }
    prRawStringReset(&node.qualified);
    s->prefixes.count = node.scope;
    s->open.pop();
}

// Returns true if an HTML element's local name names a void element (html/#void-elements).
bool isVoidElement(PrStringView name) {
    constexpr PrStringView kVoid[] = {
        "area", "base", "basefont", "bgsound", "br", "col", "embed", "frame", "hr", "img",
        "input", "keygen", "link", "meta", "param", "source", "track", "wbr",
    };
    for (PrStringView entry : kVoid) {
        if (entry == name)
            return true;
    }
    return false;
}

// DOM-Parsing/#xml-serializing-an-element-node
void serializeElement(XmlSerializer* s, const PrDomElement* element, PrStringView contextNamespace) {
    PrStringView localName = prDomElementLocalName(element);
    if (illFormed(s, hasByte(localName, ':') || !prXmlIsName(localName)))
        return;
    uint32_t scope = s->prefixes.count;
    RawArray<LocalPrefix> local{};
    PrStringView localDefault = recordNamespaces(s, element, &local);
    PrStringView inherited = contextNamespace;
    PrStringView space = prDomElementNamespaceUri(element);
    PrRawString qualified = prRawStringNull();
    bool ignoreNamespaceDefinition = false;
    auto inheritLocalDefault = [&] {
        if (localDefault.data != nullptr)
            inherited = localDefault.size != 0 ? localDefault : PrStringView{};
    };
    put(s, "<");
    if (sameNamespace(inherited, space)) {
        // The element's own default namespace declaration goes, as what is in scope already gives its namespace.
        ignoreNamespaceDefinition = localDefault.data != nullptr;
        PrTextBuffer name = {};
        if (space == kXmlNamespace)
            prTextBufferAppend(&name, "xml:");
        prTextBufferAppend(&name, localName);
        qualified = prTextBufferTake(&name);
        put(s, prRawStringView(&qualified));
    } else {
        PrStringView prefix = prDomElementPrefix(element);
        PrStringView candidate = preferredPrefix(s, prefix, space);
        if (prefix == "xmlns") {
            if (illFormed(s, true)) {
                local.reset();
                s->prefixes.count = scope;
                return;
            }
            candidate = prefix;
        }
        PrTextBuffer name = {};
        if (candidate.data != nullptr) {
            prTextBufferAppend(&name, candidate);
            prTextBufferAppend(&name, ":");
            prTextBufferAppend(&name, localName);
            qualified = prTextBufferTake(&name);
            put(s, prRawStringView(&qualified));
            if (localDefault.data != nullptr && localDefault != kXmlNamespace)
                inheritLocalDefault();
        } else if (prefix.data != nullptr) {
            // A prefix that the element's own declarations give another namespace is made up anew.
            if (localPrefix(local, prefix) != nullptr)
                prefix = generatePrefix(s, space);
            else
                s->prefixes.push({.space = space, .prefix = prefix});
            prTextBufferAppend(&name, prefix);
            prTextBufferAppend(&name, ":");
            prTextBufferAppend(&name, localName);
            qualified = prTextBufferTake(&name);
            put(s, prRawStringView(&qualified));
            put(s, " xmlns:");
            put(s, prefix);
            put(s, "=\"");
            appendAttributeValue(s, space);
            put(s, "\"");
            inheritLocalDefault();
        } else if (localDefault.data == nullptr || !sameNamespace(localDefault, space)) {
            ignoreNamespaceDefinition = true;
            qualified = prRawStringCopy(localName);
            inherited = space;
            put(s, localName);
            put(s, " xmlns=\"");
            appendAttributeValue(s, space);
            put(s, "\"");
        } else {
            qualified = prRawStringCopy(localName);
            inherited = space;
            put(s, localName);
        }
        prTextBufferReset(&name);
    }
    appendAttributes(s, element, local, ignoreNamespaceDefinition);
    const PrDomNode* children = element;
    bool html = space == kHtmlNamespace;
    if (html && prDomElementTag(element) == PrDomTag_Template && domElementContents(element) != nullptr)
        children = domElementContents(element);
    bool empty = children->first == nullptr;
    bool skipEndTag = false;
    if (html && empty && isVoidElement(localName)) {
        put(s, " /");
        skipEndTag = true;
    } else if (!html && empty) {
        put(s, "/");
        skipEndTag = true;
    }
    put(s, ">");
    local.reset();
    if (!skipEndTag && !s->failed) {
        openNode(s, children, inherited, qualified, scope);
        return;
    }
    prRawStringReset(&qualified);
    s->prefixes.count = scope;
}

// Serializes a node whose children, if it has any, are opened to serialize next.
void serializeNode(XmlSerializer* s, const PrDomNode* node, PrStringView contextNamespace) {
    switch (node->type) {
        case PrDomNodeType_Element:
            serializeElement(s, static_cast<const PrDomElement*>(node), contextNamespace);
            return;
        case PrDomNodeType_Document: {
            // A document without a document element is not well-formed.
            bool hasElement = false;
            for (const PrDomNode* child = node->first; child != nullptr; child = child->next)
                hasElement = hasElement || child->type == PrDomNodeType_Element;
            if (!illFormed(s, !hasElement))
                openNode(s, node, contextNamespace, prRawStringNull(), s->prefixes.count);
            return;
        }
        case PrDomNodeType_DocumentFragment:
            openNode(s, node, contextNamespace, prRawStringNull(), s->prefixes.count);
            return;
        case PrDomNodeType_Comment: {
            PrStringView data = prDomCharacterDataData(static_cast<const PrDomCharacterData*>(node));
            bool bad = !isXmlChars(data) || contains(data, "--") || (data.size != 0 && data.data[data.size - 1] == '-');
            if (illFormed(s, bad))
                return;
            put(s, "<!--");
            put(s, data);
            put(s, "-->");
            return;
        }
        case PrDomNodeType_Text: {
            PrStringView data = prDomCharacterDataData(static_cast<const PrDomCharacterData*>(node));
            if (!illFormed(s, !isXmlChars(data)))
                appendEscaped(s, data, false);
            return;
        }
        case PrDomNodeType_CdataSection: {
            PrStringView data = prDomCharacterDataData(static_cast<const PrDomCharacterData*>(node));
            if (illFormed(s, !isXmlChars(data) || contains(data, "]]>")))
                return;
            put(s, "<![CDATA[");
            put(s, data);
            put(s, "]]>");
            return;
        }
        case PrDomNodeType_DocumentType: {
            const PrDomDocumentType* doctype = static_cast<const PrDomDocumentType*>(node);
            PrStringView publicId = prDomDocumentTypePublicId(doctype);
            PrStringView systemId = prDomDocumentTypeSystemId(doctype);
            bool bad = !isPubidChars(publicId) || !isXmlChars(systemId) || (hasByte(systemId, '"') && hasByte(systemId, '\''));
            if (illFormed(s, bad))
                return;
            put(s, "<!DOCTYPE ");
            put(s, prDomDocumentTypeName(doctype));
            if (publicId.size != 0) {
                put(s, " PUBLIC \"");
                put(s, publicId);
                put(s, "\"");
            } else if (systemId.size != 0) {
                put(s, " SYSTEM");
            }
            if (systemId.size != 0) {
                put(s, " \"");
                put(s, systemId);
                put(s, "\"");
            }
            put(s, ">");
            return;
        }
        case PrDomNodeType_ProcessingInstruction: {
            const PrDomProcessingInstruction* instruction = static_cast<const PrDomProcessingInstruction*>(node);
            PrStringView target = prDomProcessingInstructionTarget(instruction);
            PrStringView data = prDomCharacterDataData(static_cast<const PrDomCharacterData*>(node));
            bool bad = hasByte(target, ':') || prAsciiEqualsFold(target, "xml") || !isXmlChars(data) || contains(data, "?>");
            if (illFormed(s, bad))
                return;
            put(s, "<?");
            put(s, target);
            put(s, " ");
            put(s, data);
            put(s, "?>");
            return;
        }
        default:
            // An attribute serializes to nothing of its own.
            return;
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrStatus prDomXmlSerialize(const PrDomNode* node, bool requireWellFormed, PrRawString* out) {
    XmlSerializer s = {
        .out = {},
        .open = {},
        .prefixes = {},
        .generated = {},
        .prefixIndex = 0,
        .requireWellFormed = requireWellFormed,
        .failed = false,
        .full = false,
    };
    // The map starts with the xml prefix, which names the XML namespace.
    s.prefixes.push({.space = kXmlNamespace, .prefix = "xml"});
    serializeNode(&s, node, {});
    while (s.open.count != 0) {
        OpenNode& parent = s.open.last();
        const PrDomNode* child = parent.next;
        if (child == nullptr || s.failed) {
            closeNode(&s);
            continue;
        }
        parent.next = child->next;
        serializeNode(&s, child, parent.inherited);
    }
    s.open.reset();
    *out = s.failed ? prRawStringNull() : prTextBufferTake(&s.out);
    prTextBufferReset(&s.out);
    s.generated.reset();
    s.prefixes.reset();
    if (s.failed)
        return s.full ? PrStatus_Limit : PrStatus_InvalidState;
    return PrStatus_Ok;
}

PR_ASSUME_NONNULL_END

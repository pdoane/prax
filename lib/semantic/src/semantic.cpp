// Semantics (pr/semantic.h): a tree of nodes whose strings live in one text, and whose children are nodes and keys.

#include "pr/semantic.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/raw_array.h"

namespace pr_impl {

namespace {

constexpr PrStringView kRoleNames[PrSemanticRole_Count] = {
    "generic", "alert", "alertdialog", "application", "article", "banner", "blockquote", "button", "caption", "cell",
    "checkbox", "code", "columnheader", "combobox", "complementary", "contentinfo", "definition", "deletion", "dialog",
    "document", "emphasis", "feed", "figure", "form", "grid", "gridcell", "group", "heading", "image", "insertion", "link",
    "list", "listbox", "listitem", "log", "main", "marquee", "math", "menu", "menubar", "menuitem", "menuitemcheckbox",
    "menuitemradio", "meter", "navigation", "note", "option", "paragraph", "progressbar", "radio", "radiogroup", "region",
    "row", "rowgroup", "rowheader", "scrollbar", "search", "searchbox", "separator", "slider", "spinbutton", "status",
    "strong", "subscript", "superscript", "switch", "tab", "table", "tablist", "tabpanel", "term", "textbox", "time",
    "timer", "toolbar", "tooltip", "tree", "treegrid", "treeitem",
};

constexpr PrStringView kStructureNames[PrSemanticStructure_Count] = {
    "", "Document", "DocumentFragment", "Part", "Sect", "Div", "Aside", "NonStruct", "P", "H1", "H2", "H3", "H4", "H5",
    "H6", "Title", "FENote", "Sub", "Lbl", "Span", "Em", "Strong", "Link", "Annot", "Form", "Ruby", "RB", "RT", "RP",
    "L", "LI", "LBody", "Table", "TR", "TH", "TD", "THead", "TBody", "TFoot", "Caption", "Figure", "Formula", "Artifact",
    "BlockQuote", "Quote", "Code", "Note", "Reference", "BibEntry", "Index", "TOC", "TOCI",
};

// The structure type of each role, a heading's by its level instead.
constexpr PrSemanticStructure kRoleStructures[PrSemanticRole_Count] = {
    PrSemanticStructure_Div,        // generic
    PrSemanticStructure_Div,        // alert
    PrSemanticStructure_Div,        // alertdialog
    PrSemanticStructure_Div,        // application
    PrSemanticStructure_Sect,       // article
    PrSemanticStructure_Sect,       // banner
    PrSemanticStructure_BlockQuote, // blockquote
    PrSemanticStructure_Form,       // button
    PrSemanticStructure_Caption,    // caption
    PrSemanticStructure_TD,         // cell
    PrSemanticStructure_Form,       // checkbox
    PrSemanticStructure_Code,       // code
    PrSemanticStructure_TH,         // columnheader
    PrSemanticStructure_Form,       // combobox
    PrSemanticStructure_Aside,      // complementary
    PrSemanticStructure_Sect,       // contentinfo
    PrSemanticStructure_LBody,      // definition
    PrSemanticStructure_Span,       // deletion
    PrSemanticStructure_Div,        // dialog
    PrSemanticStructure_Document,   // document
    PrSemanticStructure_Em,         // emphasis
    PrSemanticStructure_Div,        // feed
    PrSemanticStructure_Figure,     // figure
    PrSemanticStructure_Sect,       // form
    PrSemanticStructure_Table,      // grid
    PrSemanticStructure_TD,         // gridcell
    PrSemanticStructure_Div,        // group
    PrSemanticStructure_H2,         // heading
    PrSemanticStructure_Figure,     // img
    PrSemanticStructure_Span,       // insertion
    PrSemanticStructure_Link,       // link
    PrSemanticStructure_L,          // list
    PrSemanticStructure_Form,       // listbox
    PrSemanticStructure_LI,         // listitem
    PrSemanticStructure_Div,        // log
    PrSemanticStructure_Sect,       // main
    PrSemanticStructure_Div,        // marquee
    PrSemanticStructure_Formula,    // math
    PrSemanticStructure_Div,        // menu
    PrSemanticStructure_Div,        // menubar
    PrSemanticStructure_Form,       // menuitem
    PrSemanticStructure_Form,       // menuitemcheckbox
    PrSemanticStructure_Form,       // menuitemradio
    PrSemanticStructure_Form,       // meter
    PrSemanticStructure_Sect,       // navigation
    PrSemanticStructure_Note,       // note
    PrSemanticStructure_Form,       // option
    PrSemanticStructure_P,          // paragraph
    PrSemanticStructure_Form,       // progressbar
    PrSemanticStructure_Form,       // radio
    PrSemanticStructure_Div,        // radiogroup
    PrSemanticStructure_Sect,       // region
    PrSemanticStructure_TR,         // row
    PrSemanticStructure_TBody,      // rowgroup
    PrSemanticStructure_TH,         // rowheader
    PrSemanticStructure_Artifact,   // scrollbar
    PrSemanticStructure_Sect,       // search
    PrSemanticStructure_Form,       // searchbox
    PrSemanticStructure_Artifact,   // separator
    PrSemanticStructure_Form,       // slider
    PrSemanticStructure_Form,       // spinbutton
    PrSemanticStructure_Div,        // status
    PrSemanticStructure_Strong,     // strong
    PrSemanticStructure_Span,       // subscript
    PrSemanticStructure_Span,       // superscript
    PrSemanticStructure_Form,       // switch
    PrSemanticStructure_Form,       // tab
    PrSemanticStructure_Table,      // table
    PrSemanticStructure_Div,        // tablist
    PrSemanticStructure_Div,        // tabpanel
    PrSemanticStructure_Lbl,        // term
    PrSemanticStructure_Form,       // textbox
    PrSemanticStructure_Span,       // time
    PrSemanticStructure_Div,        // timer
    PrSemanticStructure_Div,        // toolbar
    PrSemanticStructure_Div,        // tooltip
    PrSemanticStructure_L,          // tree
    PrSemanticStructure_Table,      // treegrid
    PrSemanticStructure_LI,         // treeitem
};

// The strings of a node, in the order that each node's ranges hold them.
enum {
    Text_Name,
    Text_Description,
    Text_Value,
    Text_ActualText,
    Text_Expansion,
    Text_Language,
    Text_Title,
    Text_Uri,
    Text_Count,
};
typedef uint8_t Text;

// A string of a node or an item, as an offset and a size in the tree's text.
struct TextRange {
    uint32_t start;
    uint32_t size;
};

// A child of a node, whose text is in the tree's text.
struct Item {
    PrSemanticNode node;
    uint64_t key;
    TextRange text;
    PrRect bounds;
};

// A node, with its strings in the tree's text and its children in the tree's items.
struct Node {
    PrSemanticNodeDesc desc;        // its strings are in the tree's text
    PrSemanticNode parent;
    RawArray<Item> items;
};

struct Tree {
    RawArray<Node> nodes;
    RawArray<char> text;                // every string of every node
    RawArray<TextRange> ranges;         // by node, Text_Count for each
};

// Stores `text` in `scratch`, at the offset that it takes once `scratch` follows the tree's text.
TextRange store(const Tree& t, RawArray<char>& scratch, PrStringView text) {
    TextRange range{t.text.count + scratch.count, uint32_t(text.size)};
    if (text.size != 0)
        scratch.append(text.data, uint32_t(text.size));
    return range;
}

PrStringView viewOf(const Tree& t, TextRange range) {
    if (range.size == 0)
        return PrStringView{};
    return PrStringView{t.text.data + range.start, range.size};
}

// Stores the description's strings for `node`, whose ranges exist, and keeps the rest of it.
void setDesc(Tree& t, PrSemanticNode node, const PrSemanticNodeDesc& desc) {
    PR_ASSERT(desc.role < PrSemanticRole_Count && desc.structure < PrSemanticStructure_Count);
    Node& n = t.nodes.data[node];
    n.desc = desc;
    n.desc.name = n.desc.description = n.desc.value = n.desc.actualText = n.desc.expansion = n.desc.language =
        n.desc.title = n.desc.uri = PrStringView{};
    // The strings may be the tree's own, as a description that the tree returned is, so they are gathered apart first.
    RawArray<char> scratch;
    TextRange* ranges = t.ranges.data + node * Text_Count;
    ranges[Text_Name] = store(t, scratch, desc.name);
    ranges[Text_Description] = store(t, scratch, desc.description);
    ranges[Text_Value] = store(t, scratch, desc.value);
    ranges[Text_ActualText] = store(t, scratch, desc.actualText);
    ranges[Text_Expansion] = store(t, scratch, desc.expansion);
    ranges[Text_Language] = store(t, scratch, desc.language);
    ranges[Text_Title] = store(t, scratch, desc.title);
    ranges[Text_Uri] = store(t, scratch, desc.uri);
    if (scratch.count != 0)
        t.text.append(scratch.data, scratch.count);
    scratch.reset();
}

PrSemanticNode append(Tree& t, PrSemanticNode parent, const PrSemanticNodeDesc& desc) {
    PrSemanticNode node = t.nodes.count;
    Node& made = t.nodes.emplace();
    made = Node{};
    made.parent = parent;
    t.ranges.resize(t.ranges.count + Text_Count);
    setDesc(t, node, desc);
    if (parent != kPrSemanticNodeNone)
        t.nodes.data[parent].items.push(Item{.node = node});
    return node;
}

// Appends a key with its text to the children of `parent`. The text may be the tree's own.
void appendKey(Tree& t, PrSemanticNode parent, uint64_t key, PrStringView text, PrRect bounds) {
    RawArray<char> scratch;
    TextRange range = store(t, scratch, text);
    if (scratch.count != 0)
        t.text.append(scratch.data, scratch.count);
    scratch.reset();
    t.nodes.data[parent].items.push(Item{.node = kPrSemanticNodeNone, .key = key, .text = range, .bounds = bounds});
}

PrSemanticNodeDesc descOf(const Tree& t, PrSemanticNode node) {
    PR_ASSERT(node < t.nodes.count);
    PrSemanticNodeDesc desc = t.nodes.data[node].desc;
    const TextRange* ranges = t.ranges.data + node * Text_Count;
    desc.name = viewOf(t, ranges[Text_Name]);
    desc.description = viewOf(t, ranges[Text_Description]);
    desc.value = viewOf(t, ranges[Text_Value]);
    desc.actualText = viewOf(t, ranges[Text_ActualText]);
    desc.expansion = viewOf(t, ranges[Text_Expansion]);
    desc.language = viewOf(t, ranges[Text_Language]);
    desc.title = viewOf(t, ranges[Text_Title]);
    desc.uri = viewOf(t, ranges[Text_Uri]);
    return desc;
}

// Returns `bounds` scaled by `scale` and moved by `offset`, or empty bounds as they are.
PrRect placed(PrRect bounds, PrVec2 offset, float scale) {
    if (!(bounds.right > bounds.left && bounds.bottom > bounds.top))
        return bounds;
    return PrRect{
        offset.x + bounds.left * scale,
        offset.y + bounds.top * scale,
        offset.x + bounds.right * scale,
        offset.y + bounds.bottom * scale,
    };
}

// Copies the children of `from` in `other` to the children of `to` in `t`, their bounds scaled by `scale` and moved by
// `offset`.
void copyChildren(Tree& t, PrSemanticNode to, const Tree& other, PrSemanticNode from, PrVec2 offset, float scale) {
    const RawArray<Item>& items = other.nodes.data[from].items;
    for (uint32_t i = 0; i < items.count; ++i) {
        if (items.data[i].node == kPrSemanticNodeNone) {
            appendKey(t, to, items.data[i].key, viewOf(other, items.data[i].text), placed(items.data[i].bounds, offset, scale));
            continue;
        }
        PrSemanticNodeDesc desc = descOf(other, items.data[i].node);
        desc.bounds = placed(desc.bounds, offset, scale);
        PrSemanticNode copied = append(t, to, desc);
        copyChildren(t, copied, other, items.data[i].node, offset, scale);
    }
}

void dumpString(PrRawString* out, PrStringView name, PrStringView value) {
    if (value.size == 0)
        return;
    prRawStringAppend(out, " ");
    prRawStringAppend(out, name);
    prRawStringAppend(out, "=\"");
    prRawStringAppend(out, value);
    prRawStringAppend(out, "\"");
}

void dumpNumber(PrRawString* out, PrStringView name, uint64_t value) {
    prRawStringAppend(out, " ");
    prRawStringAppend(out, name);
    prRawStringAppend(out, "=");
    prRawStringAppendU64(out, value, 10);
}

void indent(PrRawString* out, uint32_t depth) {
    for (uint32_t i = 0; i < depth; ++i)
        prRawStringAppend(out, "  ");
}

constexpr PrStringView kStateNames[] = {
    "focusable", "focused", "disabled", "readOnly", "required", "invalid", "checkable", "checked", "mixed", "pressable",
    "pressed", "expandable", "expanded", "selectable", "selected", "multiselectable", "modal", "busy", "ranged",
};
constexpr PrStringView kActionNames[] = {
    "press", "focus", "setValue", "increment", "decrement", "expand", "collapse", "select", "scrollIntoView",
};

// Returns the name of the flag `flag` of a table of `names`, by its bit, or the empty view if it is not one flag of it.
PrStringView flagName(uint32_t flag, const PrStringView* names, uint32_t count) {
    for (uint32_t bit = 0; bit < count; ++bit) {
        if (flag == 1u << bit)
            return names[bit];
    }
    return {};
}

// Appends the names of the flags of `flags` to `out`, after `label`, joined by commas.
void dumpFlags(PrRawString* out, PrStringView label, uint32_t flags, const PrStringView* names, uint32_t count) {
    if (flags == 0)
        return;
    prRawStringAppend(out, " ");
    prRawStringAppend(out, label);
    prRawStringAppend(out, "=");
    bool first = true;
    for (uint32_t bit = 0; bit < count; ++bit) {
        if ((flags & (1u << bit)) == 0)
            continue;
        if (!first)
            prRawStringAppend(out, ",");
        prRawStringAppend(out, names[bit]);
        first = false;
    }
}

void writeFlags(PrJsonWriter* writer, PrStringView key, uint32_t flags, const PrStringView* names, uint32_t count) {
    if (flags == 0)
        return;
    prJsonWriterKey(writer, key);
    prJsonWriterBeginArray(writer);
    for (uint32_t bit = 0; bit < count; ++bit) {
        if ((flags & (1u << bit)) != 0)
            prJsonWriterString(writer, names[bit]);
    }
    prJsonWriterEndArray(writer);
}

void writeString(PrJsonWriter* writer, PrStringView key, PrStringView value) {
    if (value.size == 0)
        return;
    prJsonWriterKey(writer, key);
    prJsonWriterString(writer, value);
}

PrSemanticAddress addressOf(const Tree& t, PrSemanticNode node) {
    PrSemanticAddress address{};
    address.key = t.nodes.data[node].desc.key;
    if (address.key == 0)
        return address;
    // The scopes are gathered innermost first, then reversed.
    for (PrSemanticNode n = t.nodes.data[node].parent; n != kPrSemanticNodeNone; n = t.nodes.data[n].parent) {
        const PrSemanticNodeDesc& desc = t.nodes.data[n].desc;
        if (!desc.scope)
            continue;
        if (address.scopeCount == kPrSemanticAddressMaxScopes || desc.key == 0)
            return PrSemanticAddress{};
        address.scopes[address.scopeCount++] = desc.key;
    }
    for (uint32_t i = 0; i < address.scopeCount / 2; ++i) {
        uint64_t outer = address.scopes[address.scopeCount - 1 - i];
        address.scopes[address.scopeCount - 1 - i] = address.scopes[i];
        address.scopes[i] = outer;
    }
    return address;
}

// Appends `text` to `out` with each run of whitespace as one space.
void appendCollapsed(RawArray<char>& out, PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        char c = text.data[i];
        bool space = c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
        if (!space)
            out.push(c);
        else if (out.count != 0 && out.data[out.count - 1] != ' ')
            out.push(' ');
    }
}

// Returns the text without the spaces at its ends.
PrStringView trimmed(const RawArray<char>& text) {
    uint32_t start = 0;
    uint32_t end = text.count;
    while (start < end && text.data[start] == ' ')
        ++start;
    while (end > start && text.data[end - 1] == ' ')
        --end;
    return PrStringView{text.data + start, end - start};
}

// What a writer does with each node and each run of text that it writes, at its level below the root.
struct Writing {
    const Tree& tree;
    PrSemanticWriteDesc desc;
    void (*node)(Writing& w, PrSemanticNode node, uint32_t level);
    void (*text)(Writing& w, PrStringView text, uint32_t level);
    void (*open)(Writing& w);       // before the first child of the node being written
    void (*close)(Writing& w);      // after its last
    void* PR_NULLABLE context;
};

// Returns true if the writing leaves out the node and everything below it.
bool omitted(const Writing& w, const PrSemanticNodeDesc& desc) {
    bool empty = !(desc.bounds.right > desc.bounds.left && desc.bounds.bottom > desc.bounds.top);
    return (w.desc.flags & PrSemanticWriteFlag_Shown) != 0 && desc.key != 0 && empty;
}

// Writes the children of `node` at `level`: each node that the writing keeps, the children of each that it passes over,
// and the text that runs between them. `opened` says whether the writer opened the list of the children yet.
void writeChildren(Writing& w, PrSemanticNode node, uint32_t level, bool skipText, RawArray<char>& text, bool& opened) {
    auto open = [&]() {
        if (!opened && w.open != nullptr)
            w.open(w);
        opened = true;
    };
    auto flush = [&]() {
        PrStringView run = trimmed(text);
        if (run.size != 0) {
            open();
            w.text(w, run, level);
        }
        text.clear();
    };
    bool actionable = (w.desc.flags & PrSemanticWriteFlag_Actionable) != 0;
    const RawArray<Item>& items = w.tree.nodes.data[node].items;
    for (const Item& item : items) {
        if (item.node == kPrSemanticNodeNone) {
            bool shows = item.bounds.right > item.bounds.left && item.bounds.bottom > item.bounds.top;
            bool hidden = (w.desc.flags & PrSemanticWriteFlag_Shown) != 0 && !shows;
            if (!skipText && !actionable && !hidden) {
                if (text.count != 0)
                    text.push(' ');
                appendCollapsed(text, viewOf(w.tree, item.text));
            }
            continue;
        }
        PrSemanticNodeDesc desc = descOf(w.tree, item.node);
        if (omitted(w, desc))
            continue;
        if (actionable && desc.actions == 0) {
            writeChildren(w, item.node, level, skipText, text, opened);
            continue;
        }
        if (w.desc.depth != 0 && level > w.desc.depth)
            continue;
        flush();
        open();
        w.node(w, item.node, level);
    }
    flush();
}

// Writes `node` at `level`, then its children at the level below.
void writeTree(Writing& w, PrSemanticNode node, uint32_t level) {
    w.node(w, node, level);
}

// Writes the children of a node that a writer wrote, one level below it, and closes their list if it opened one.
void writeBelow(Writing& w, PrSemanticNode node, uint32_t level) {
    PrSemanticNodeDesc desc = descOf(w.tree, node);
    bool skipText = prSemanticRoleNamedFromContent(desc.role) && desc.name.size != 0;
    RawArray<char> text;
    bool opened = false;
    writeChildren(w, node, level + 1, skipText, text, opened);
    text.reset();
    if (opened && w.close != nullptr)
        w.close(w);
}

void jsonNode(Writing& w, PrSemanticNode node, uint32_t level) {
    PrJsonWriter* writer = static_cast<PrJsonWriter*>(w.context);
    const Tree& t = w.tree;
    PrSemanticNodeDesc desc = descOf(t, node);
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "role");
    prJsonWriterString(writer, kRoleNames[desc.role]);
    if (desc.level != 0) {
        prJsonWriterKey(writer, "level");
        prJsonWriterNumber(writer, desc.level);
    }
    writeString(writer, "name", desc.name);
    writeString(writer, "description", desc.description);
    writeString(writer, "value", desc.value);
    if ((desc.states & PrSemanticStateFlag_Ranged) != 0) {
        // A side without a bound is null.
        prJsonWriterKey(writer, "range");
        prJsonWriterBeginArray(writer);
        const double numbers[] = {desc.range.now, desc.range.min, desc.range.max};
        for (double number : numbers) {
            if (!prF64IsNan(number))
                prJsonWriterNumber(writer, number);
            else
                prJsonWriterNull(writer);
        }
        prJsonWriterEndArray(writer);
    }
    // Ranged shows as the range itself.
    PrSemanticStateFlags states = desc.states;
    states &= ~uint32_t(PrSemanticStateFlag_Ranged);
    writeFlags(writer, "states", states, kStateNames, countOf(kStateNames));
    writeFlags(writer, "actions", desc.actions, kActionNames, countOf(kActionNames));
    if (desc.bounds.right > desc.bounds.left && desc.bounds.bottom > desc.bounds.top) {
        prJsonWriterKey(writer, "bounds");
        prJsonWriterBeginArray(writer);
        prJsonWriterNumber(writer, double(prF32Round(desc.bounds.left)));
        prJsonWriterNumber(writer, double(prF32Round(desc.bounds.top)));
        prJsonWriterNumber(writer, double(prF32Round(desc.bounds.right - desc.bounds.left)));
        prJsonWriterNumber(writer, double(prF32Round(desc.bounds.bottom - desc.bounds.top)));
        prJsonWriterEndArray(writer);
    }
    PrSemanticAddress address = addressOf(t, node);
    if (address.key != 0) {
        PrRawString text{};
        prSemanticAddressFormat(&address, &text);
        prJsonWriterKey(writer, "address");
        prJsonWriterString(writer, prRawStringView(&text));
        prRawStringReset(&text);
    }
    writeBelow(w, node, level);
    prJsonWriterEndObject(writer);
}

void jsonText(Writing& w, PrStringView text, uint32_t) {
    prJsonWriterString(static_cast<PrJsonWriter*>(w.context), text);
}

void jsonOpen(Writing& w) {
    PrJsonWriter* writer = static_cast<PrJsonWriter*>(w.context);
    prJsonWriterKey(writer, "children");
    prJsonWriterBeginArray(writer);
}

void jsonClose(Writing& w) {
    prJsonWriterEndArray(static_cast<PrJsonWriter*>(w.context));
}

// Appends `text` in double quotes, with a quote or a backslash in it escaped, and each line break as a space.
void quoted(PrRawString* out, PrStringView text) {
    prRawStringAppend(out, "\"");
    for (size_t i = 0; i < text.size; ++i) {
        char c = text.data[i];
        if (c == '"' || c == '\\')
            prRawStringAppend(out, "\\");
        if (c == '\n' || c == '\r')
            c = ' ';
        prRawStringAppend(out, PrStringView{&c, 1});
    }
    prRawStringAppend(out, "\"");
}

// Appends a number of an outline: an integer as one, and anything else with up to three decimals, or ? for NaN.
void outlineNumber(PrRawString* out, double value) {
    if (prF64IsNan(value)) {
        prRawStringAppend(out, "?");
        return;
    }
    if (value < 0) {
        prRawStringAppend(out, "-");
        value = -value;
    }
    double whole = prF64Round(value * 1000) / 1000;
    uint64_t integer = uint64_t(whole);
    prRawStringAppendU64(out, integer, 10);
    uint64_t fraction = uint64_t(prF64Round((whole - double(integer)) * 1000));
    if (fraction == 0)
        return;
    char digits[4] = {char('0' + fraction / 100), char('0' + fraction / 10 % 10), char('0' + fraction % 10), 0};
    uint32_t count = 3;
    while (count > 0 && digits[count - 1] == '0')
        --count;
    prRawStringAppend(out, ".");
    prRawStringAppend(out, PrStringView{digits, count});
}

// Appends the names of the flags of `flags`, joined by commas, between `open` and `close`.
void outlineFlags(PrRawString* out, uint32_t flags, const PrStringView* names, uint32_t count, const char* open,
        const char* close) {
    if (flags == 0)
        return;
    prRawStringAppend(out, " ");
    prRawStringAppend(out, open);
    bool first = true;
    for (uint32_t bit = 0; bit < count; ++bit) {
        if ((flags & (1u << bit)) == 0)
            continue;
        if (!first)
            prRawStringAppend(out, ",");
        prRawStringAppend(out, names[bit]);
        first = false;
    }
    prRawStringAppend(out, close);
}

void outlineNode(Writing& w, PrSemanticNode node, uint32_t level) {
    PrRawString* out = static_cast<PrRawString*>(w.context);
    PrSemanticNodeDesc desc = descOf(w.tree, node);
    indent(out, level);
    prRawStringAppend(out, kRoleNames[desc.role]);
    if (desc.level != 0) {
        prRawStringAppend(out, " ");
        prRawStringAppendU64(out, desc.level, 10);
    }
    if (desc.name.size != 0) {
        prRawStringAppend(out, " ");
        quoted(out, desc.name);
    }
    if (desc.value.size != 0) {
        prRawStringAppend(out, " = ");
        quoted(out, desc.value);
    }
    if ((desc.states & PrSemanticStateFlag_Ranged) != 0) {
        prRawStringAppend(out, " range=");
        outlineNumber(out, desc.range.now);
        prRawStringAppend(out, "/");
        outlineNumber(out, desc.range.min);
        prRawStringAppend(out, "..");
        outlineNumber(out, desc.range.max);
    }
    PrSemanticStateFlags states = desc.states;
    states &= ~uint32_t(PrSemanticStateFlag_Ranged);
    outlineFlags(out, states, kStateNames, countOf(kStateNames), "{", "}");
    outlineFlags(out, desc.actions, kActionNames, countOf(kActionNames), "[", "]");
    PrSemanticAddress address = addressOf(w.tree, node);
    if (address.key != 0) {
        prRawStringAppend(out, " @");
        prSemanticAddressFormat(&address, out);
    }
    if (desc.bounds.right > desc.bounds.left && desc.bounds.bottom > desc.bounds.top) {
        prRawStringAppend(out, " ");
        outlineNumber(out, double(prF32Round(desc.bounds.left)));
        prRawStringAppend(out, ",");
        outlineNumber(out, double(prF32Round(desc.bounds.top)));
        prRawStringAppend(out, " ");
        outlineNumber(out, double(prF32Round(desc.bounds.right - desc.bounds.left)));
        prRawStringAppend(out, "x");
        outlineNumber(out, double(prF32Round(desc.bounds.bottom - desc.bounds.top)));
    }
    prRawStringAppend(out, "\n");
    writeBelow(w, node, level);
}

void outlineText(Writing& w, PrStringView text, uint32_t level) {
    PrRawString* out = static_cast<PrRawString*>(w.context);
    indent(out, level);
    quoted(out, text);
    prRawStringAppend(out, "\n");
}

void dumpNode(const Tree& t, PrSemanticNode node, uint32_t depth, PrRawString* out) {
    indent(out, depth);
    PrSemanticNodeDesc desc = descOf(t, node);
    prRawStringAppend(out, kRoleNames[desc.role]);
    if (desc.structure != PrSemanticStructure_None) {
        prRawStringAppend(out, "/");
        prRawStringAppend(out, kStructureNames[desc.structure]);
    }
    if (desc.level != 0)
        dumpNumber(out, "level", desc.level);
    dumpString(out, "name", desc.name);
    dumpString(out, "description", desc.description);
    dumpString(out, "value", desc.value);
    dumpString(out, "actual", desc.actualText);
    dumpString(out, "expansion", desc.expansion);
    dumpString(out, "lang", desc.language);
    dumpString(out, "title", desc.title);
    dumpString(out, "uri", desc.uri);
    if (desc.destination != 0)
        dumpNumber(out, "destination", desc.destination);
    dumpFlags(out, "states", desc.states, kStateNames, countOf(kStateNames));
    dumpFlags(out, "actions", desc.actions, kActionNames, countOf(kActionNames));
    if (desc.bounds.right > desc.bounds.left && desc.bounds.bottom > desc.bounds.top) {
        prRawStringAppend(out, " bounds=");
        const float edges[] = {desc.bounds.left, desc.bounds.top, desc.bounds.right, desc.bounds.bottom};
        for (uint32_t i = 0; i < 4; ++i) {
            if (i != 0)
                prRawStringAppend(out, ",");
            if (edges[i] < 0)
                prRawStringAppend(out, "-");
            prRawStringAppendU64(out, uint64_t(edges[i] < 0 ? -edges[i] : edges[i]), 10);
        }
    }
    if (desc.key != 0)
        dumpNumber(out, "key", desc.key);
    if (desc.scope)
        prRawStringAppend(out, " scope");
    prRawStringAppend(out, "\n");
    const RawArray<Item>& items = t.nodes.data[node].items;
    for (uint32_t i = 0; i < items.count; ++i) {
        if (items.data[i].node != kPrSemanticNodeNone) {
            dumpNode(t, items.data[i].node, depth + 1, out);
            continue;
        }
        indent(out, depth + 1);
        prRawStringAppend(out, "key ");
        prRawStringAppendU64(out, items.data[i].key, 10);
        if (items.data[i].text.size != 0) {
            prRawStringAppend(out, " ");
            quoted(out, viewOf(t, items.data[i].text));
        }
        prRawStringAppend(out, "\n");
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrSemanticTree : Tree {};

PrStringView prSemanticRoleName(PrSemanticRole role) {
    return role < PrSemanticRole_Count ? kRoleNames[role] : PrStringView{};
}

PrSemanticRole prSemanticRoleFromName(PrStringView name) {
    // WAI-ARIA 1.2's img is 1.3's image.
    if (name == "img")
        return PrSemanticRole_Image;
    for (uint32_t role = 0; role < PrSemanticRole_Count; ++role) {
        if (kRoleNames[role] == name)
            return PrSemanticRole(role);
    }
    return PrSemanticRole_Count;
}

bool prSemanticRoleNamedFromContent(PrSemanticRole role) {
    switch (role) {
        case PrSemanticRole_Button:
        case PrSemanticRole_Cell:
        case PrSemanticRole_Checkbox:
        case PrSemanticRole_ColumnHeader:
        case PrSemanticRole_GridCell:
        case PrSemanticRole_Heading:
        case PrSemanticRole_Link:
        case PrSemanticRole_MenuItem:
        case PrSemanticRole_MenuItemCheckbox:
        case PrSemanticRole_MenuItemRadio:
        case PrSemanticRole_Option:
        case PrSemanticRole_Radio:
        case PrSemanticRole_Row:
        case PrSemanticRole_RowHeader:
        case PrSemanticRole_Switch:
        case PrSemanticRole_Tab:
        case PrSemanticRole_Tooltip:
        case PrSemanticRole_TreeItem:
            return true;
        default:
            return false;
    }
}

PrStringView prSemanticStructureName(PrSemanticStructure structure) {
    return structure < PrSemanticStructure_Count ? kStructureNames[structure] : PrStringView{};
}

bool prSemanticStructureIsLegacy(PrSemanticStructure structure) {
    return structure >= PrSemanticStructure_BlockQuote && structure < PrSemanticStructure_Count;
}

uint32_t prSemanticStructureHeadingLevel(PrSemanticStructure structure) {
    if (structure >= PrSemanticStructure_H1 && structure <= PrSemanticStructure_H6)
        return uint32_t(structure - PrSemanticStructure_H1) + 1;
    return 0;
}

PrStringView prSemanticStateName(PrSemanticStateFlags state) {
    return flagName(state, kStateNames, countOf(kStateNames));
}

PrStringView prSemanticActionName(PrSemanticActionFlags action) {
    return flagName(action, kActionNames, countOf(kActionNames));
}

PrSemanticActionFlags prSemanticActionFromName(PrStringView name) {
    for (uint32_t bit = 0; bit < countOf(kActionNames); ++bit) {
        if (kActionNames[bit] == name)
            return PrSemanticActionFlags(1u << bit);
    }
    return 0;
}

PrSemanticNodeDesc prSemanticNodeDescDefault(PrSemanticRole role) {
    PrSemanticNodeDesc desc{};
    desc.role = role;
    return desc;
}

PrSemanticStructure prSemanticNodeStructure(const PrSemanticNodeDesc* desc) {
    if (desc->structure != PrSemanticStructure_None)
        return desc->structure;
    if (desc->role == PrSemanticRole_Heading) {
        // A heading without a level is of level 2 (wai-aria-1.2/#heading), and one past 6 is an H6.
        uint32_t level = desc->level == 0 ? 2 : desc->level > 6 ? 6 : desc->level;
        return PrSemanticStructure(PrSemanticStructure_H1 + level - 1);
    }
    return desc->role < PrSemanticRole_Count ? kRoleStructures[desc->role] : PrSemanticStructure_Div;
}

PrSemanticTree* prSemanticTreeCreate(const PrSemanticNodeDesc* PR_NULLABLE root) {
    PrSemanticTree* tree = allocZeroed<PrSemanticTree>();
    PrSemanticNodeDesc desc = root != nullptr ? *root : prSemanticNodeDescDefault(PrSemanticRole_Document);
    append(*tree, kPrSemanticNodeNone, desc);
    return tree;
}

void prSemanticTreeDestroy(PrSemanticTree* PR_NULLABLE tree) {
    if (tree == nullptr)
        return;
    for (uint32_t i = 0; i < tree->nodes.count; ++i)
        tree->nodes.data[i].items.reset();
    tree->nodes.reset();
    tree->text.reset();
    tree->ranges.reset();
    prMemoryFree(tree);
}

PrSemanticNode prSemanticTreeAppendNode(PrSemanticTree* tree, PrSemanticNode parent, const PrSemanticNodeDesc* desc) {
    PR_ASSERT(parent < tree->nodes.count);
    return append(*tree, parent, *desc);
}

void prSemanticTreeAppendKey(PrSemanticTree* tree, PrSemanticNode parent, uint64_t key, PrStringView text, PrRect bounds) {
    PR_ASSERT(parent < tree->nodes.count && key != 0);
    appendKey(*tree, parent, key, text, bounds);
}

void prSemanticTreeAppendTree(PrSemanticTree* tree, PrSemanticNode parent, const PrSemanticTree* other, PrVec2 offset,
        float scale) {
    PR_ASSERT(parent < tree->nodes.count && tree != other);
    tree->nodes.data[parent].desc.scope = true;
    copyChildren(*tree, parent, *other, kPrSemanticRoot, offset, scale);
}

uint32_t prSemanticTreeNodeCount(const PrSemanticTree* tree) {
    return tree->nodes.count;
}

PrSemanticNodeDesc prSemanticTreeNodeDesc(const PrSemanticTree* tree, PrSemanticNode node) {
    return descOf(*tree, node);
}

void prSemanticTreeNodeSetDesc(PrSemanticTree* tree, PrSemanticNode node, const PrSemanticNodeDesc* desc) {
    PR_ASSERT(node < tree->nodes.count);
    setDesc(*tree, node, *desc);
}

PrSemanticNode prSemanticTreeNodeParent(const PrSemanticTree* tree, PrSemanticNode node) {
    PR_ASSERT(node < tree->nodes.count);
    return tree->nodes.data[node].parent;
}

uint32_t prSemanticTreeItemCount(const PrSemanticTree* tree, PrSemanticNode node) {
    PR_ASSERT(node < tree->nodes.count);
    return tree->nodes.data[node].items.count;
}

PrSemanticItem prSemanticTreeItem(const PrSemanticTree* tree, PrSemanticNode node, uint32_t index) {
    PR_ASSERT(node < tree->nodes.count && index < tree->nodes.data[node].items.count);
    const Item& item = tree->nodes.data[node].items.data[index];
    return PrSemanticItem{.node = item.node, .key = item.key, .text = viewOf(*tree, item.text), .bounds = item.bounds};
}

PrRawString prSemanticTreeDump(const PrSemanticTree* tree) {
    PrRawString out = prRawStringEmpty();
    dumpNode(*tree, kPrSemanticRoot, 0, &out);
    return out;
}

void prSemanticTreeWriteJson(const PrSemanticTree* tree, const PrSemanticWriteDesc* desc, PrJsonWriter* writer) {
    PR_ASSERT(desc->root < tree->nodes.count);
    Writing w{*tree, *desc, jsonNode, jsonText, jsonOpen, jsonClose, writer};
    writeTree(w, desc->root, 0);
}

void prSemanticTreeWriteOutline(const PrSemanticTree* tree, const PrSemanticWriteDesc* desc, PrRawString* out) {
    PR_ASSERT(desc->root < tree->nodes.count);
    Writing w{*tree, *desc, outlineNode, outlineText, nullptr, nullptr, out};
    writeTree(w, desc->root, 0);
}

PrSemanticAddress prSemanticTreeNodeAddress(const PrSemanticTree* tree, PrSemanticNode node) {
    return addressOf(*tree, node);
}

PrSemanticNode prSemanticTreeFindAddress(const PrSemanticTree* tree, const PrSemanticAddress* address) {
    for (PrSemanticNode node = 0; node < tree->nodes.count; ++node) {
        if (tree->nodes.data[node].desc.key != address->key)
            continue;
        PrSemanticAddress found = addressOf(*tree, node);
        if (found.scopeCount != address->scopeCount)
            continue;
        bool same = true;
        for (uint32_t i = 0; i < found.scopeCount; ++i)
            same = same && found.scopes[i] == address->scopes[i];
        if (same)
            return node;
    }
    return kPrSemanticNodeNone;
}

uint32_t prSemanticTreeFind(const PrSemanticTree* tree, PrSemanticNode root, const PrSemanticQuery* query,
        PrSemanticNode* first) {
    *first = kPrSemanticNodeNone;
    uint32_t count = 0;
    // A node's descendants follow it, as a tree appends each node after its parent.
    for (PrSemanticNode node = root; node < tree->nodes.count; ++node) {
        PrSemanticNode above = node;
        while (above != kPrSemanticNodeNone && above != root)
            above = tree->nodes.data[above].parent;
        if (above != root)
            continue;
        PrSemanticNodeDesc desc = descOf(*tree, node);
        if (query->role != PrSemanticRole_Count && desc.role != query->role)
            continue;
        if (query->name.data != nullptr && !(desc.name == query->name))
            continue;
        if (count++ == 0)
            *first = node;
    }
    return count;
}

void prSemanticAddressFormat(const PrSemanticAddress* address, PrRawString* out) {
    for (uint32_t i = 0; i < address->scopeCount; ++i) {
        prRawStringAppendU64(out, address->scopes[i], 10);
        prRawStringAppend(out, "/");
    }
    prRawStringAppendU64(out, address->key, 10);
}

bool prSemanticAddressParse(PrStringView text, PrSemanticAddress* address) {
    *address = PrSemanticAddress{};
    uint64_t keys[kPrSemanticAddressMaxScopes + 1];
    uint32_t count = 0;
    size_t at = 0;
    while (true) {
        size_t start = at;
        uint64_t key = 0;
        while (at < text.size && text.data[at] >= '0' && text.data[at] <= '9') {
            uint64_t digit = uint64_t(text.data[at] - '0');
            if (key > (UINT64_MAX - digit) / 10)
                return false;
            key = key * 10 + digit;
            ++at;
        }
        if (at == start || key == 0 || count == countOf(keys))
            return false;
        keys[count++] = key;
        if (at == text.size)
            break;
        if (text.data[at] != '/')
            return false;
        ++at;
    }
    address->scopeCount = count - 1;
    for (uint32_t i = 0; i + 1 < count; ++i)
        address->scopes[i] = keys[i];
    address->key = keys[count - 1];
    return true;
}

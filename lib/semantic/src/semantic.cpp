// Semantics (pr/semantic.h): a tree of nodes whose strings live in one text, and whose children are nodes and keys.

#include "pr/semantic.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/raw_array.h"
#include "pr/span.h"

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

constexpr PrStringView kSortNames[PrSemanticSort_Count] = {"", "ascending", "descending", "other"};

constexpr PrStringView kPopupNames[PrSemanticPopup_Count] = {"", "menu", "listbox", "tree", "grid", "dialog"};

constexpr PrStringView kCurrentNames[PrSemanticCurrent_Count] = {
    "", "true", "page", "step", "location", "date", "time",
};

constexpr PrStringView kStructureNames[PrSemanticStructure_Count] = {
    "", "Document", "DocumentFragment", "Part", "Sect", "Div", "Aside", "NonStruct", "P", "H", "Hn", "Title", "FENote",
    "Sub", "Lbl", "Span", "Em", "Strong", "Link", "Annot", "Form", "Ruby", "RB", "RT", "RP", "Warichu", "WT", "WP", "L",
    "LI", "LBody", "Table", "TR", "TH", "TD", "THead", "TBody", "TFoot", "Caption", "Figure", "Formula", "Artifact", "Art",
    "BlockQuote", "Quote", "Code", "Note", "Reference", "BibEntry", "Index", "TOC", "TOCI", "Private",
};

// The names of the headings of each level, H1 through H255, which Hn's nodes are named by.
struct HeadingNames {
    char names[kPrSemanticMaxLevel + 1][4];
    uint8_t sizes[kPrSemanticMaxLevel + 1];

    constexpr HeadingNames() : names{}, sizes{} {
        for (uint32_t level = 1; level <= kPrSemanticMaxLevel; ++level) {
            char* name = names[level];
            uint8_t size = 0;
            name[size++] = 'H';
            if (level >= 100)
                name[size++] = char('0' + level / 100);
            if (level >= 10)
                name[size++] = char('0' + level / 10 % 10);
            name[size++] = char('0' + level % 10);
            sizes[level] = size;
        }
    }
};
constexpr HeadingNames kHeadingNames;

// The structure type of each role, a heading's being Hn.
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
    PrSemanticStructure_Hn,         // heading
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
    Text_Placeholder,
    Text_TypeName,
    Text_ActualText,
    Text_Expansion,
    Text_Language,
    Text_Title,
    Text_Uri,
    Text_Destination,
    Text_Count,
};
typedef uint8_t Text;

// A string of a node or a key, as an offset and a size in the tree's text.
struct TextRange {
    uint32_t start;
    uint32_t size;
};

// A key among the children of a node, with the text that its marks show and where they show.
struct Key {
    uint64_t key;
    PrRect bounds;
    TextRange text;
    uint32_t page;
};

// A child of a node as the node's run of children holds it: a node, or with kKeyChild a key of the tree's keys.
typedef uint32_t Child;
constexpr Child kKeyChild = 0x80000000u;

// A child of a node, whose text is in the tree's text.
struct Item {
    PrSemanticNode node;
    uint32_t page;
    uint64_t key;
    TextRange text;
    PrRect bounds;
};

// A run of an array of the tree that one node owns: `count` of `capacity` elements from `start`.
struct Run {
    uint32_t start;
    uint32_t count;
    uint32_t capacity;
};

// What few nodes describe: a ranged value, a destination, and a cell's scope and spans.
struct Extra {
    PrSemanticRange range;
    uint64_t destinationKey;
    PrVec2 destinationPoint;
    uint32_t destinationPage;
    uint64_t controls;
    uint64_t activeDescendant;
    uint32_t rowSpan;
    uint32_t columnSpan;
    PrSemanticScope headerScope;
    PrSemanticSort sort;
};

// A node. Its strings are runs of the tree's strings, one for each bit of `stringMask` in the order of the Text_ kinds;
// its children are a run of the tree's children; what few nodes describe is an extra of the tree's, if it has one; and
// its header cells are a run of the tree's headers.
struct Node {
    PrRect bounds;
    uint64_t key;
    PrSemanticNode parent;
    uint32_t page;
    PrSemanticStateFlags states;
    uint32_t strings;
    uint32_t extra;                 // or kNoExtra
    uint32_t headersStart;
    uint32_t headersCount;
    Run items;
    PrSemanticActionFlags actions;
    uint16_t stringMask;
    PrSemanticRole role;
    uint8_t level;
    PrSemanticStructure structure;
    PrSemanticCurrent current;
    PrSemanticPopup popup;
    bool scope;
};

constexpr uint32_t kNoExtra = 0xffffffffu;

// By node, where its subtree shows on one page: the union of its bounds, its keys' bounds and its children's extents
// there, as the tree was at `revision`.
struct Extents {
    RawArray<PrRect> rects;
    uint32_t page;
    uint64_t revision;
    uint64_t used;                  // when a query last read them, which the least recent gives way by
};

// The pages whose extents a tree keeps, as those that a viewer shows at once, which its queries move between.
constexpr uint32_t kExtentsPages = 4;

struct Tree {
    RawArray<Node> nodes;
    RawArray<char> text;                // every string of every node and key
    RawArray<TextRange> strings;        // the strings of every node, each node's in a run of its own
    RawArray<Child> children;           // the children of every node, each node's in a run of its own
    RawArray<Key> keys;
    RawArray<Extra> extras;
    RawArray<PrSemanticNode> headers;   // the header cells of every node, each node's in a run of its own
    uint64_t revision;

    // The pages of a paged tree, whether each is read, and what reads them.
    uint32_t pageCount;
    RawArray<bool> pagesRead;
    PrSemanticPageReader reader;

    // The extents of the pages that point queries asked for last (prSemanticTreeNodeAt). A change to the tree makes
    // them stale, and the next query of a page computes its extents again.
    Extents extents[kExtentsPages];
    uint64_t extentsUses;

    // The selection, if `selected`, whose text is its own copy.
    PrSemanticTextPoint anchor;
    PrSemanticTextPoint focus;
    RawArray<char> selectionText;
    bool selected;
};

// Returns the children of `node`.
Span<const Child> childrenOf(const Tree& t, PrSemanticNode node) {
    const Run& run = t.nodes.data[node].items;
    return Span<const Child>(t.children.data + run.start, run.count);
}

// Returns the child `child` of a node as an item.
Item itemOf(const Tree& t, Child child) {
    if ((child & kKeyChild) == 0)
        return Item{.node = child};
    const Key& key = t.keys.data[child & ~kKeyChild];
    return Item{.node = kPrSemanticNodeNone, .page = key.page, .key = key.key, .text = key.text, .bounds = key.bounds};
}

// Appends `child` to the children of `node`. A run that is full moves to the end of the children with twice its
// capacity, unless it is at the end already, where it grows in place.
void appendChild(Tree& t, PrSemanticNode node, Child child) {
    Run& run = t.nodes.data[node].items;
    if (run.count == run.capacity) {
        uint32_t capacity = run.capacity != 0 ? run.capacity * 2 : 1;
        if (run.capacity != 0 && run.start + run.capacity == t.children.count) {
            t.children.resize(run.start + capacity);
        } else {
            uint32_t start = t.children.count;
            t.children.resize(start + capacity);
            for (uint32_t i = 0; i < run.count; ++i)
                t.children.data[start + i] = t.children.data[run.start + i];
            run.start = start;
        }
        run.capacity = capacity;
    }
    t.children.data[run.start + run.count++] = child;
}

// Records a change to the tree.
void changed(Tree& t) {
    t.revision += 1;
}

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

// Returns true if the description says what few nodes do, which an extra holds.
bool needsExtra(const PrSemanticNodeDesc& desc) {
    return desc.range.now != 0 || desc.range.min != 0 || desc.range.max != 0 || desc.destination.key != 0 ||
        desc.destination.page != kPrSemanticPageNone || desc.rowSpan != 0 || desc.columnSpan != 0 ||
        desc.headerScope != PrSemanticScope_None || desc.sort != PrSemanticSort_None || desc.controls != 0 ||
        desc.activeDescendant != 0;
}

// Stores the description of `node`: its strings in the tree's text, in a run of strings of their own.
void setDesc(Tree& t, PrSemanticNode node, const PrSemanticNodeDesc& desc) {
    PR_ASSERT(desc.role < PrSemanticRole_Count && desc.structure < PrSemanticStructure_Count &&
        desc.current < PrSemanticCurrent_Count && desc.sort < PrSemanticSort_Count &&
        desc.popup < PrSemanticPopup_Count);
    changed(t);
    Node& n = t.nodes.data[node];
    n.bounds = desc.bounds;
    n.key = desc.key;
    n.page = desc.page;
    n.states = desc.states;
    n.actions = desc.actions;
    n.role = desc.role;
    n.level = desc.level;
    n.structure = desc.structure;
    n.current = desc.current;
    n.popup = desc.popup;
    n.scope = desc.scope;
    if (needsExtra(desc)) {
        if (n.extra == kNoExtra) {
            n.extra = t.extras.count;
            t.extras.emplace();
        }
        t.extras.data[n.extra] = Extra{
            .range = desc.range,
            .destinationKey = desc.destination.key,
            .destinationPoint = desc.destination.point,
            .destinationPage = desc.destination.page,
            .controls = desc.controls,
            .activeDescendant = desc.activeDescendant,
            .rowSpan = desc.rowSpan,
            .columnSpan = desc.columnSpan,
            .headerScope = desc.headerScope,
            .sort = desc.sort,
        };
    } else if (n.extra != kNoExtra) {
        // The extra stays the node's, describing nothing, for a description that needs one again.
        t.extras.data[n.extra] = Extra{};
    }
    // The strings may be the tree's own, as a description that the tree returned is, so they are gathered apart first.
    const PrStringView views[Text_Count] = {
        desc.name, desc.description, desc.value, desc.placeholder, desc.typeName,
        desc.actualText, desc.expansion, desc.language, desc.title, desc.uri, desc.destination.name,
    };
    RawArray<char> scratch;
    TextRange ranges[Text_Count];
    uint16_t mask = 0;
    uint32_t count = 0;
    for (uint32_t i = 0; i < Text_Count; ++i) {
        if (views[i].size == 0)
            continue;
        mask = uint16_t(mask | (1u << i));
        ranges[count++] = store(t, scratch, views[i]);
    }
    if (scratch.count != 0)
        t.text.append(scratch.data, scratch.count);
    scratch.reset();
    // New strings that do not fit in the node's run take a run of their own, after every other.
    uint32_t had = 0;
    for (uint32_t i = 0; i < Text_Count; ++i)
        had += (n.stringMask >> i) & 1u;
    if (count > had) {
        n.strings = t.strings.count;
        t.strings.resize(t.strings.count + count);
    }
    for (uint32_t i = 0; i < count; ++i)
        t.strings.data[n.strings + i] = ranges[i];
    n.stringMask = mask;
}

PrSemanticNode append(Tree& t, PrSemanticNode parent, const PrSemanticNodeDesc& desc) {
    PrSemanticNode node = t.nodes.count;
    PR_ASSERT(node < kKeyChild);
    Node& made = t.nodes.emplace();
    made = Node{.parent = parent, .extra = kNoExtra};
    setDesc(t, node, desc);
    if (parent != kPrSemanticNodeNone)
        appendChild(t, parent, node);
    return node;
}

// Stores `text` in the tree's text, which it may be part of already.
TextRange storeText(Tree& t, PrStringView text) {
    RawArray<char> scratch;
    TextRange range = store(t, scratch, text);
    if (scratch.count != 0)
        t.text.append(scratch.data, scratch.count);
    scratch.reset();
    return range;
}

// Appends a key with its text to the children of `parent`. The text may be the tree's own.
void appendKey(Tree& t, PrSemanticNode parent, uint64_t key, PrStringView text, uint32_t page, PrRect bounds) {
    TextRange range = storeText(t, text);
    PR_ASSERT(t.keys.count < kKeyChild);
    appendChild(t, parent, kKeyChild | t.keys.count);
    t.keys.push(Key{.key = key, .bounds = bounds, .text = range, .page = page});
    changed(t);
}

// Returns true if content of `page` shows on the page `on`: always in a tree that is not paged.
bool onPage(const Tree& t, uint32_t page, uint32_t on) {
    return t.pageCount == 0 || page == on;
}

// Returns true if the content of `page` is not known yet, as the page is not read.
bool unread(const Tree& t, uint32_t page) {
    return t.pageCount != 0 && page != kPrSemanticPageNone && page <= t.pageCount && !t.pagesRead.data[page - 1];
}

// Returns true if the node's own bounds, or those of one of its keys, on `page`, hold `point`.
bool showsAt(const Tree& t, PrSemanticNode node, uint32_t page, PrVec2 point) {
    const Node& n = t.nodes.data[node];
    if (onPage(t, n.page, page) && prRectContains(n.bounds, point))
        return true;
    for (Child child : childrenOf(t, node)) {
        if ((child & kKeyChild) == 0)
            continue;
        const Key& key = t.keys.data[child & ~kKeyChild];
        if (onPage(t, key.page, page) && prRectContains(key.bounds, point))
            return true;
    }
    return false;
}

// Computes each node's extent on `page` into `extents`. A node's descendants come after it, so that a pass from the
// last node to the first has every child's extent before its parent takes it in.
void computeExtents(const Tree& t, uint32_t page, Extents& extents) {
    RawArray<PrRect>& rects = extents.rects;
    rects.resize(t.nodes.count);
    for (uint32_t node = 0; node < t.nodes.count; ++node) {
        const Node& n = t.nodes.data[node];
        PrRect extent = onPage(t, n.page, page) ? n.bounds : PrRect{};
        for (Child child : childrenOf(t, node)) {
            if ((child & kKeyChild) == 0)
                continue;
            const Key& key = t.keys.data[child & ~kKeyChild];
            if (onPage(t, key.page, page))
                extent = prRectUnion(extent, key.bounds);
        }
        rects.data[node] = extent;
    }
    for (uint32_t node = t.nodes.count; node-- > 1;) {
        PrSemanticNode parent = t.nodes.data[node].parent;
        rects.data[parent] = prRectUnion(rects.data[parent], rects.data[node]);
    }
    extents.page = page;
    extents.revision = t.revision;
}

// Returns the extents of `page`: those kept for it, or else computed in place of the page's whose query is least
// recent. The extents are a cache of what the tree holds, which a query of a tree that its owner reads may compute.
const RawArray<PrRect>& extentsOn(const Tree& tree, uint32_t page) {
    Tree& t = const_cast<Tree&>(tree);
    if (t.pageCount == 0)
        page = kPrSemanticPageNone;
    Extents* chosen = &t.extents[0];
    for (Extents& extents : t.extents) {
        if (extents.page == page && extents.revision == t.revision && extents.rects.count == t.nodes.count) {
            chosen = &extents;
            break;
        }
        if (extents.used < chosen->used)
            chosen = &extents;
    }
    if (chosen->page != page || chosen->revision != t.revision || chosen->rects.count != t.nodes.count)
        computeExtents(t, page, *chosen);
    chosen->used = ++t.extentsUses;
    return chosen->rects;
}

// Returns the deepest node of the subtree of `node`, whose extent on `page` in `extents` holds `point`, that shows at
// the point on `page`, or kPrSemanticNodeNone.
PrSemanticNode nodeAt(const Tree& t, const RawArray<PrRect>& extents, PrSemanticNode node, uint32_t page, PrVec2 point) {
    Span<const Child> children = childrenOf(t, node);
    for (uint32_t i = children.count(); i-- > 0;) {
        PrSemanticNode child = children[i];
        if ((child & kKeyChild) != 0 || !prRectContains(extents.data[child], point))
            continue;
        PrSemanticNode found = nodeAt(t, extents, child, page, point);
        if (found != kPrSemanticNodeNone)
            return found;
    }
    return showsAt(t, node, page, point) ? node : kPrSemanticNodeNone;
}

PrSemanticNodeDesc descOf(const Tree& t, PrSemanticNode node) {
    PR_ASSERT(node < t.nodes.count);
    const Node& n = t.nodes.data[node];
    PrSemanticNodeDesc desc = prSemanticNodeDescDefault(n.role);
    desc.level = n.level;
    desc.structure = n.structure;
    desc.current = n.current;
    desc.popup = n.popup;
    desc.states = n.states;
    desc.actions = n.actions;
    desc.page = n.page;
    desc.bounds = n.bounds;
    desc.key = n.key;
    desc.scope = n.scope;
    if (n.extra != kNoExtra) {
        const Extra& extra = t.extras.data[n.extra];
        desc.range = extra.range;
        desc.destination.key = extra.destinationKey;
        desc.destination.page = extra.destinationPage;
        desc.destination.point = extra.destinationPoint;
        desc.controls = extra.controls;
        desc.activeDescendant = extra.activeDescendant;
        desc.rowSpan = extra.rowSpan;
        desc.columnSpan = extra.columnSpan;
        desc.headerScope = extra.headerScope;
        desc.sort = extra.sort;
    }
    PrStringView views[Text_Count] = {};
    uint32_t at = n.strings;
    for (uint32_t i = 0; i < Text_Count; ++i) {
        if ((n.stringMask & (1u << i)) != 0)
            views[i] = viewOf(t, t.strings.data[at++]);
    }
    desc.name = views[Text_Name];
    desc.description = views[Text_Description];
    desc.value = views[Text_Value];
    desc.placeholder = views[Text_Placeholder];
    desc.typeName = views[Text_TypeName];
    desc.actualText = views[Text_ActualText];
    desc.expansion = views[Text_Expansion];
    desc.language = views[Text_Language];
    desc.title = views[Text_Title];
    desc.uri = views[Text_Uri];
    desc.destination.name = views[Text_Destination];
    return desc;
}

// What places the content of an embedded tree in the tree that embeds it: a placement for each page of a paged tree, or
// one for the whole of a tree that is not paged.
struct Placing {
    const PrSemanticPlacement* placements;
    uint32_t count;
    bool paged;                     // the embedded tree is paged

    // Returns the placement of what shows on `page` of the embedded tree, or null for what shows on no page of a paged
    // tree, which shows nowhere.
    const PrSemanticPlacement* PR_NULLABLE of(uint32_t page) const {
        if (!paged)
            return &placements[0];
        return page != kPrSemanticPageNone && page <= count ? &placements[page - 1] : nullptr;
    }

    // Returns the page in the tree that embeds of what shows on `page` of the embedded tree.
    uint32_t page(uint32_t page) const {
        const PrSemanticPlacement* p = of(page);
        return p != nullptr ? p->page : kPrSemanticPageNone;
    }

    // Returns `bounds` on `page` as they show in the tree, or empty if they show nowhere.
    PrRect bounds(uint32_t page, PrRect bounds) const {
        const PrSemanticPlacement* p = of(page);
        if (p == nullptr || prRectIsEmpty(bounds))
            return PrRect{};
        PrRect placed{
            p->offset.x + bounds.left * p->scale,
            p->offset.y + bounds.top * p->scale,
            p->offset.x + bounds.right * p->scale,
            p->offset.y + bounds.bottom * p->scale,
        };
        placed = prRectIntersect(placed, p->clip);
        return prRectIsEmpty(placed) ? PrRect{} : placed;
    }

    // Returns `destination`, a position of the embedded tree, as it is in the tree, which is paged if `into` is: placed
    // as its page is, NaN coordinates kept, on the page of the tree that its page shows on, or on the one page of a
    // tree that is not paged.
    PrSemanticDestination destination(PrSemanticDestination destination, bool into) const {
        const PrSemanticPlacement* p = of(destination.page);
        if (p == nullptr) {
            destination.page = kPrSemanticPageNone;
            return destination;
        }
        destination.point = PrVec2{
            prF32IsNan(destination.point.x) ? destination.point.x : p->offset.x + destination.point.x * p->scale,
            prF32IsNan(destination.point.y) ? destination.point.y : p->offset.y + destination.point.y * p->scale,
        };
        destination.page = into ? p->page : 1;
        return destination;
    }
};

// Copies the children of `from` in `other` to the children of `to` in `t`, placed by `placing`, and records the copy of
// each node of `other` in `copies`.
void copyChildren(Tree& t, PrSemanticNode to, const Tree& other, PrSemanticNode from, const Placing& placing,
        RawArray<PrSemanticNode>& copies) {
    bool paged = t.pageCount != 0;
    for (Child child : childrenOf(other, from)) {
        Item item = itemOf(other, child);
        if (item.node == kPrSemanticNodeNone) {
            uint32_t page = paged ? placing.page(item.page) : kPrSemanticPageNone;
            appendKey(t, to, item.key, viewOf(other, item.text), page, placing.bounds(item.page, item.bounds));
            continue;
        }
        PrSemanticNodeDesc desc = descOf(other, item.node);
        desc.bounds = placing.bounds(desc.page, desc.bounds);
        if (desc.destination.page != kPrSemanticPageNone)
            desc.destination = placing.destination(desc.destination, paged);
        desc.page = paged ? placing.page(desc.page) : kPrSemanticPageNone;
        PrSemanticNode copied = append(t, to, desc);
        copies.data[item.node] = copied;
        copyChildren(t, copied, other, item.node, placing, copies);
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
    "vertical",
};
constexpr PrStringView kActionNames[] = {
    "press", "focus", "setValue", "increment", "decrement", "expand", "collapse", "select", "scrollIntoView", "showMenu",
};
static_assert(countOf(kActionNames) == kPrSemanticActionCount, "each action has a name");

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

// Writes `address` as text under `key`, unless it is empty.
void writeAddress(PrJsonWriter* writer, PrStringView key, PrSemanticAddress address) {
    if (address.key == 0)
        return;
    PrRawString text{};
    prSemanticAddressFormat(&address, &text);
    prJsonWriterKey(writer, key);
    prJsonWriterString(writer, prRawStringView(&text));
    prRawStringReset(&text);
}

// Returns the address of the node keyed `key` in the scope of `node`, as a node's relations name one, or an empty
// address if `key` is zero.
PrSemanticAddress scopedAddress(const Tree& t, PrSemanticNode node, uint64_t key) {
    PrSemanticAddress address{};
    address.key = key;
    if (address.key == 0)
        return address;
    // The scopes are gathered innermost first, then reversed.
    for (PrSemanticNode n = t.nodes.data[node].parent; n != kPrSemanticNodeNone; n = t.nodes.data[n].parent) {
        const Node& above = t.nodes.data[n];
        if (!above.scope)
            continue;
        if (address.scopeCount == kPrSemanticAddressMaxScopes || above.key == 0)
            return PrSemanticAddress{};
        address.scopes[address.scopeCount++] = above.key;
    }
    for (uint32_t i = 0; i < address.scopeCount / 2; ++i) {
        uint64_t outer = address.scopes[address.scopeCount - 1 - i];
        address.scopes[address.scopeCount - 1 - i] = address.scopes[i];
        address.scopes[i] = outer;
    }
    return address;
}

// Returns the address of `node`, or an empty address if it has no key.
PrSemanticAddress addressOf(const Tree& t, PrSemanticNode node) {
    return scopedAddress(t, node, t.nodes.data[node].key);
}

// Returns the address of the key or the node that holds `point`. A key's scope is that of its node's children, which
// the node opens if it is a scope.
PrSemanticAddress pointAddress(const Tree& t, PrSemanticTextPoint point) {
    if (point.key == 0)
        return addressOf(t, point.node);
    const Node& node = t.nodes.data[point.node];
    if (!node.scope)
        return scopedAddress(t, point.node, point.key);
    PrSemanticAddress address = scopedAddress(t, point.node, node.key);
    if (address.key == 0 || address.scopeCount == kPrSemanticAddressMaxScopes)
        return PrSemanticAddress{};
    address.scopes[address.scopeCount++] = node.key;
    address.key = point.key;
    return address;
}

// Appends `point` as its address and its byte, or nothing if it has no address.
void appendPoint(const Tree& t, PrSemanticTextPoint point, PrRawString* out) {
    PrSemanticAddress address = pointAddress(t, point);
    if (address.key == 0)
        return;
    prSemanticAddressFormat(&address, out);
    prRawStringAppend(out, "+");
    prRawStringAppendU64(out, point.offset, 10);
}

// Writes the tree's selection as the member `selection` of the open object, if the tree has one.
void writeSelection(const Tree& t, PrJsonWriter* writer) {
    if (!t.selected)
        return;
    prJsonWriterKey(writer, "selection");
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "text");
    prJsonWriterString(writer, PrStringView{t.selectionText.data, t.selectionText.count});
    PrRawString point = prRawStringNull();
    const PrSemanticTextPoint* points[] = {&t.anchor, &t.focus};
    const PrStringView names[] = {"anchor", "focus"};
    for (uint32_t i = 0; i < 2; ++i) {
        prRawStringClear(&point);
        appendPoint(t, *points[i], &point);
        if (prRawStringView(&point).size == 0)
            continue;
        prJsonWriterKey(writer, names[i]);
        prJsonWriterString(writer, prRawStringView(&point));
    }
    prRawStringReset(&point);
    prJsonWriterEndObject(writer);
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
    return (w.desc.flags & PrSemanticWriteFlag_Shown) != 0 && desc.key != 0 && prRectIsEmpty(desc.bounds) &&
        !unread(w.tree, desc.page);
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
    for (Child child : childrenOf(w.tree, node)) {
        Item item = itemOf(w.tree, child);
        if (item.node == kPrSemanticNodeNone) {
            bool hidden = (w.desc.flags & PrSemanticWriteFlag_Shown) != 0 && prRectIsEmpty(item.bounds) &&
                !unread(w.tree, item.page);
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
    writeString(writer, "placeholder", desc.placeholder);
    if (desc.current != PrSemanticCurrent_None) {
        prJsonWriterKey(writer, "current");
        prJsonWriterString(writer, kCurrentNames[desc.current]);
    }
    if (desc.sort != PrSemanticSort_None) {
        prJsonWriterKey(writer, "sort");
        prJsonWriterString(writer, kSortNames[desc.sort]);
    }
    if (desc.popup != PrSemanticPopup_None) {
        prJsonWriterKey(writer, "popup");
        prJsonWriterString(writer, kPopupNames[desc.popup]);
    }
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
    if (!prRectIsEmpty(desc.bounds)) {
        if (t.pageCount != 0) {
            prJsonWriterKey(writer, "page");
            prJsonWriterNumber(writer, double(desc.page));
        }
        prJsonWriterKey(writer, "bounds");
        prJsonWriterBeginArray(writer);
        prJsonWriterNumber(writer, double(prF32Round(desc.bounds.left)));
        prJsonWriterNumber(writer, double(prF32Round(desc.bounds.top)));
        prJsonWriterNumber(writer, double(prF32Round(desc.bounds.right - desc.bounds.left)));
        prJsonWriterNumber(writer, double(prF32Round(desc.bounds.bottom - desc.bounds.top)));
        prJsonWriterEndArray(writer);
    }
    writeAddress(writer, "address", addressOf(t, node));
    writeAddress(writer, "controls", scopedAddress(t, node, desc.controls));
    writeAddress(writer, "activeDescendant", scopedAddress(t, node, desc.activeDescendant));
    if (node == w.desc.root)
        writeSelection(t, writer);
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

// Appends `prefix` and `address`, unless the address is empty.
void outlineAddress(PrRawString* out, PrStringView prefix, PrSemanticAddress address) {
    if (address.key == 0)
        return;
    prRawStringAppend(out, prefix);
    prSemanticAddressFormat(&address, out);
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
    if (desc.placeholder.size != 0) {
        prRawStringAppend(out, " placeholder=");
        quoted(out, desc.placeholder);
    }
    if (desc.current != PrSemanticCurrent_None) {
        prRawStringAppend(out, " current=");
        prRawStringAppend(out, kCurrentNames[desc.current]);
    }
    if (desc.sort != PrSemanticSort_None) {
        prRawStringAppend(out, " sort=");
        prRawStringAppend(out, kSortNames[desc.sort]);
    }
    if (desc.popup != PrSemanticPopup_None) {
        prRawStringAppend(out, " popup=");
        prRawStringAppend(out, kPopupNames[desc.popup]);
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
    outlineAddress(out, " @", addressOf(w.tree, node));
    outlineAddress(out, " controls=@", scopedAddress(w.tree, node, desc.controls));
    outlineAddress(out, " active=@", scopedAddress(w.tree, node, desc.activeDescendant));
    if (!prRectIsEmpty(desc.bounds)) {
        prRawStringAppend(out, " ");
        if (w.tree.pageCount != 0) {
            prRawStringAppend(out, "p");
            prRawStringAppendU64(out, desc.page, 10);
            prRawStringAppend(out, ":");
        }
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

// Appends the page of content in a paged tree, as p and its number.
void dumpPage(const Tree& t, uint32_t page, PrRawString* out) {
    if (t.pageCount == 0)
        return;
    prRawStringAppend(out, "p");
    prRawStringAppendU64(out, page, 10);
}

void dumpNode(const Tree& t, PrSemanticNode node, uint32_t depth, PrRawString* out) {
    indent(out, depth);
    PrSemanticNodeDesc desc = descOf(t, node);
    prRawStringAppend(out, kRoleNames[desc.role]);
    if (desc.structure != PrSemanticStructure_None) {
        prRawStringAppend(out, "/");
        prRawStringAppend(out, prSemanticNodeStructureName(&desc));
    }
    if (desc.level != 0)
        dumpNumber(out, "level", desc.level);
    dumpString(out, "type", desc.typeName);
    dumpString(out, "name", desc.name);
    dumpString(out, "description", desc.description);
    dumpString(out, "value", desc.value);
    dumpString(out, "placeholder", desc.placeholder);
    if (desc.current != PrSemanticCurrent_None) {
        prRawStringAppend(out, " current=");
        prRawStringAppend(out, kCurrentNames[desc.current]);
    }
    if (desc.sort != PrSemanticSort_None) {
        prRawStringAppend(out, " sort=");
        prRawStringAppend(out, kSortNames[desc.sort]);
    }
    if (desc.popup != PrSemanticPopup_None) {
        prRawStringAppend(out, " popup=");
        prRawStringAppend(out, kPopupNames[desc.popup]);
    }
    dumpString(out, "actual", desc.actualText);
    dumpString(out, "expansion", desc.expansion);
    dumpString(out, "lang", desc.language);
    dumpString(out, "title", desc.title);
    dumpString(out, "uri", desc.uri);
    if (desc.destination.key != 0)
        dumpNumber(out, "destination", desc.destination.key);
    if (desc.destination.page != kPrSemanticPageNone) {
        prRawStringAppend(out, " to=");
        dumpPage(t, desc.destination.page, out);
        prRawStringAppend(out, t.pageCount != 0 ? ":" : "");
        outlineNumber(out, double(desc.destination.point.x));
        prRawStringAppend(out, ",");
        outlineNumber(out, double(desc.destination.point.y));
    }
    dumpString(out, "named", desc.destination.name);
    if (desc.controls != 0)
        dumpNumber(out, "controls", desc.controls);
    if (desc.activeDescendant != 0)
        dumpNumber(out, "active", desc.activeDescendant);
    if (desc.headerScope != PrSemanticScope_None) {
        constexpr PrStringView kScopes[] = {"", "row", "column", "both"};
        prRawStringAppend(out, " scope=");
        prRawStringAppend(out, kScopes[desc.headerScope]);
    }
    const Node& n = t.nodes.data[node];
    for (uint32_t i = 0; i < n.headersCount; ++i) {
        prRawStringAppend(out, i == 0 ? " headers=" : ",");
        prRawStringAppendU64(out, t.headers.data[n.headersStart + i], 10);
    }
    dumpFlags(out, "states", desc.states, kStateNames, countOf(kStateNames));
    dumpFlags(out, "actions", desc.actions, kActionNames, countOf(kActionNames));
    if (!prRectIsEmpty(desc.bounds)) {
        prRawStringAppend(out, " bounds=");
        dumpPage(t, desc.page, out);
        prRawStringAppend(out, t.pageCount != 0 ? ":" : "");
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
    for (Child child : childrenOf(t, node)) {
        Item item = itemOf(t, child);
        if (item.node != kPrSemanticNodeNone) {
            dumpNode(t, item.node, depth + 1, out);
            continue;
        }
        indent(out, depth + 1);
        prRawStringAppend(out, "key ");
        prRawStringAppendU64(out, item.key, 10);
        if (t.pageCount != 0) {
            prRawStringAppend(out, " ");
            dumpPage(t, item.page, out);
        }
        if (item.text.size != 0) {
            prRawStringAppend(out, " ");
            quoted(out, viewOf(t, item.text));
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

bool prSemanticRoleChildrenPresentational(PrSemanticRole role) {
    switch (role) {
        case PrSemanticRole_Button:
        case PrSemanticRole_Checkbox:
        case PrSemanticRole_Image:
        case PrSemanticRole_Math:
        case PrSemanticRole_MenuItemCheckbox:
        case PrSemanticRole_MenuItemRadio:
        case PrSemanticRole_Meter:
        case PrSemanticRole_Option:
        case PrSemanticRole_ProgressBar:
        case PrSemanticRole_Radio:
        case PrSemanticRole_Scrollbar:
        case PrSemanticRole_Separator:
        case PrSemanticRole_Slider:
        case PrSemanticRole_Switch:
        case PrSemanticRole_Tab:
            return true;
        default:
            return false;
    }
}

PrStringView prSemanticStructureName(PrSemanticStructure structure) {
    return structure < PrSemanticStructure_Count ? kStructureNames[structure] : PrStringView{};
}

PrSemanticStructure prSemanticStructureFromName(PrStringView name, uint32_t* level) {
    *level = 0;
    // H and its digits, the first of which is not 0, is a heading of that level, which a level past the most saturates.
    if (name.size >= 2 && name.data[0] == 'H' && name.data[1] >= '1' && name.data[1] <= '9') {
        uint32_t value = 0;
        size_t at = 1;
        for (; at < name.size && name.data[at] >= '0' && name.data[at] <= '9'; ++at) {
            value = value * 10 + uint32_t(name.data[at] - '0');
            if (value > kPrSemanticMaxLevel)
                value = kPrSemanticMaxLevel;
        }
        if (at != name.size)
            return PrSemanticStructure_None;
        *level = value;
        return PrSemanticStructure_Hn;
    }
    for (uint32_t structure = 1; structure < PrSemanticStructure_Count; ++structure) {
        if (structure != PrSemanticStructure_Hn && kStructureNames[structure] == name)
            return PrSemanticStructure(structure);
    }
    return PrSemanticStructure_None;
}

bool prSemanticStructureIsLegacy(PrSemanticStructure structure) {
    return structure >= PrSemanticStructure_Art && structure < PrSemanticStructure_Count;
}

PrStringView prSemanticSortName(PrSemanticSort sort) {
    return sort < PrSemanticSort_Count ? kSortNames[sort] : PrStringView{};
}

PrStringView prSemanticPopupName(PrSemanticPopup popup) {
    return popup < PrSemanticPopup_Count ? kPopupNames[popup] : PrStringView{};
}

PrStringView prSemanticCurrentName(PrSemanticCurrent current) {
    return current < PrSemanticCurrent_Count ? kCurrentNames[current] : PrStringView{};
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
    return PrSemanticNodeDesc{.role = role};
}

PrSemanticStructure prSemanticNodeStructure(const PrSemanticNodeDesc* desc) {
    if (desc->structure != PrSemanticStructure_None)
        return desc->structure;
    return desc->role < PrSemanticRole_Count ? kRoleStructures[desc->role] : PrSemanticStructure_Div;
}

PrStringView prSemanticNodeStructureName(const PrSemanticNodeDesc* desc) {
    PrSemanticStructure structure = prSemanticNodeStructure(desc);
    if (structure != PrSemanticStructure_Hn)
        return kStructureNames[structure];
    // A heading without a level is of level 2 (wai-aria-1.2/#heading).
    uint32_t level = desc->level != 0 ? desc->level : 2;
    return PrStringView{kHeadingNames.names[level], kHeadingNames.sizes[level]};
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
    tree->nodes.reset();
    tree->text.reset();
    tree->strings.reset();
    tree->children.reset();
    tree->keys.reset();
    tree->extras.reset();
    tree->headers.reset();
    tree->pagesRead.reset();
    tree->selectionText.reset();
    for (Extents& extents : tree->extents)
        extents.rects.reset();
    prMemoryFree(tree);
}

PrSemanticNode prSemanticTreeAppendNode(PrSemanticTree* tree, PrSemanticNode parent, const PrSemanticNodeDesc* desc) {
    PR_ASSERT(parent < tree->nodes.count);
    return append(*tree, parent, *desc);
}

void prSemanticTreeAppendKey(PrSemanticTree* tree, PrSemanticNode parent, uint64_t key, PrStringView text, uint32_t page,
        PrRect bounds) {
    PR_ASSERT(parent < tree->nodes.count && key != 0);
    PR_ASSERT(tree->pageCount == 0 ? page == kPrSemanticPageNone : page <= tree->pageCount);
    appendKey(*tree, parent, key, text, page, bounds);
}

void prSemanticTreeSetKeyContent(PrSemanticTree* tree, PrSemanticNode node, uint32_t index, PrStringView text, PrRect bounds) {
    PR_ASSERT(node < tree->nodes.count && index < tree->nodes.data[node].items.count);
    Child child = childrenOf(*tree, node)[index];
    PR_ASSERT((child & kKeyChild) != 0);
    TextRange range = storeText(*tree, text);
    Key& key = tree->keys.data[child & ~kKeyChild];
    key.text = range;
    key.bounds = bounds;
    changed(*tree);
}

void prSemanticTreeAppendTree(PrSemanticTree* tree, PrSemanticNode parent, const PrSemanticTree* other,
        const PrSemanticPlacement* placements, uint32_t placementCount) {
    PR_ASSERT(parent < tree->nodes.count && tree != other);
    PR_ASSERT(placementCount == (other->pageCount != 0 ? other->pageCount : 1));
    tree->nodes.data[parent].scope = true;
    changed(*tree);
    RawArray<PrSemanticNode> copies;
    copies.resize(other->nodes.count);
    for (uint32_t i = 0; i < copies.count; ++i)
        copies.data[i] = kPrSemanticNodeNone;
    copyChildren(*tree, parent, *other, kPrSemanticRoot, Placing{placements, placementCount, other->pageCount != 0}, copies);
    // The header cells, once every node has its copy.
    RawArray<PrSemanticNode> headers;
    for (uint32_t node = 0; node < other->nodes.count; ++node) {
        const Node& n = other->nodes.data[node];
        if (n.headersCount == 0 || copies.data[node] == kPrSemanticNodeNone)
            continue;
        headers.clear();
        for (uint32_t i = 0; i < n.headersCount; ++i) {
            PrSemanticNode copied = copies.data[other->headers.data[n.headersStart + i]];
            if (copied != kPrSemanticNodeNone)
                headers.push(copied);
        }
        prSemanticTreeNodeSetHeaders(tree, copies.data[node], headers.data, headers.count);
    }
    headers.reset();
    // The embedded tree's selection is the tree's, unless the tree has its own. A key below the embedded root is below
    // `parent`, which holds the root's children, but the root's value is not copied.
    if (other->selected && !tree->selected) {
        copies.data[kPrSemanticRoot] = parent;
        auto copied = [&](PrSemanticTextPoint point) {
            bool rootValue = point.node == kPrSemanticRoot && point.key == 0;
            point.node = rootValue ? kPrSemanticNodeNone : copies.data[point.node];
            return point;
        };
        PrSemanticTextPoint anchor = copied(other->anchor);
        PrSemanticTextPoint focus = copied(other->focus);
        if (anchor.node != kPrSemanticNodeNone && focus.node != kPrSemanticNodeNone) {
            PrSemanticSelection selection{
                .anchor = anchor,
                .focus = focus,
                .text = PrStringView{other->selectionText.data, other->selectionText.count},
            };
            prSemanticTreeSetSelection(tree, &selection);
        }
    }
    copies.reset();
}

uint32_t prSemanticTreeNodeCount(const PrSemanticTree* tree) {
    return tree->nodes.count;
}

void prSemanticTreeSetSelection(PrSemanticTree* tree, const PrSemanticSelection* PR_NULLABLE selection) {
    changed(*tree);
    tree->selectionText.clear();
    tree->selected = selection != nullptr;
    if (selection == nullptr)
        return;
    PR_ASSERT(selection->anchor.node < tree->nodes.count && selection->focus.node < tree->nodes.count);
    tree->anchor = selection->anchor;
    tree->focus = selection->focus;
    if (selection->text.size != 0)
        tree->selectionText.append(selection->text.data, uint32_t(selection->text.size));
}

bool prSemanticTreeSelection(const PrSemanticTree* tree, PrSemanticSelection* out) {
    if (!tree->selected)
        return false;
    *out = PrSemanticSelection{
        .anchor = tree->anchor,
        .focus = tree->focus,
        .text = PrStringView{tree->selectionText.data, tree->selectionText.count},
    };
    return true;
}

void prSemanticTextPointFormat(const PrSemanticTree* tree, PrSemanticTextPoint point, PrRawString* out) {
    PR_ASSERT(point.node < tree->nodes.count);
    appendPoint(*tree, point, out);
}

uint64_t prSemanticTreeRevision(const PrSemanticTree* tree) {
    return tree->revision;
}

void prSemanticTreeSetPages(PrSemanticTree* tree, uint32_t count, const PrSemanticPageReader* PR_NULLABLE reader) {
    tree->pageCount = count;
    tree->reader = reader != nullptr ? *reader : PrSemanticPageReader{};
    tree->pagesRead.resize(count);
    for (uint32_t i = 0; i < count; ++i)
        tree->pagesRead.data[i] = reader == nullptr;
    changed(*tree);
}

uint32_t prSemanticTreePageCount(const PrSemanticTree* tree) {
    return tree->pageCount;
}

bool prSemanticTreePageIsRead(const PrSemanticTree* tree, uint32_t page) {
    PR_ASSERT(page != kPrSemanticPageNone && page <= tree->pageCount);
    return tree->pagesRead.data[page - 1];
}

void prSemanticTreeReadPage(PrSemanticTree* tree, uint32_t page) {
    PR_ASSERT(page != kPrSemanticPageNone && page <= tree->pageCount);
    if (tree->pagesRead.data[page - 1])
        return;
    // The page counts as read before its reader runs, so that a reader that asks for it again is not called again.
    tree->pagesRead.data[page - 1] = true;
    changed(*tree);
    if (tree->reader.read != nullptr)
        tree->reader.read(tree->reader.context, tree, page);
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
    Item item = itemOf(*tree, childrenOf(*tree, node)[index]);
    return PrSemanticItem{
        .node = item.node,
        .key = item.key,
        .text = viewOf(*tree, item.text),
        .page = item.page,
        .bounds = item.bounds,
    };
}

void prSemanticTreeNodeSetHeaders(PrSemanticTree* tree, PrSemanticNode node, const PrSemanticNode* PR_NULLABLE headers,
        uint32_t count) {
    PR_ASSERT(node < tree->nodes.count);
    Node& n = tree->nodes.data[node];
    // New headers that do not fit in the node's run take a run of their own, after every other.
    if (count > n.headersCount) {
        n.headersStart = tree->headers.count;
        tree->headers.resize(tree->headers.count + count);
    }
    for (uint32_t i = 0; i < count; ++i) {
        PR_ASSERT(headers[i] < tree->nodes.count);
        tree->headers.data[n.headersStart + i] = headers[i];
    }
    n.headersCount = count;
    changed(*tree);
}

const PrSemanticNode* PR_NULLABLE prSemanticTreeNodeHeaders(const PrSemanticTree* tree, PrSemanticNode node, uint32_t* count) {
    PR_ASSERT(node < tree->nodes.count);
    const Node& n = tree->nodes.data[node];
    *count = n.headersCount;
    return n.headersCount != 0 ? tree->headers.data + n.headersStart : nullptr;
}

PrSemanticNode prSemanticTreeNodeAt(const PrSemanticTree* tree, uint32_t page, PrVec2 point) {
    const RawArray<PrRect>& extents = extentsOn(*tree, page);
    if (unread(*tree, page) || !prRectContains(extents.data[kPrSemanticRoot], point))
        return kPrSemanticNodeNone;
    return nodeAt(*tree, extents, kPrSemanticRoot, tree->pageCount != 0 ? page : kPrSemanticPageNone, point);
}

PrRect prSemanticTreeNodeExtent(const PrSemanticTree* tree, PrSemanticNode node, uint32_t page) {
    PR_ASSERT(node < tree->nodes.count);
    return extentsOn(*tree, page).data[node];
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
    if (!tree->selected)
        return;
    prRawStringAppend(out, "selection ");
    quoted(out, PrStringView{tree->selectionText.data, tree->selectionText.count});
    prRawStringAppend(out, " @");
    appendPoint(*tree, tree->anchor, out);
    prRawStringAppend(out, "..@");
    appendPoint(*tree, tree->focus, out);
    prRawStringAppend(out, "\n");
}

PrSemanticAddress prSemanticTreeNodeAddress(const PrSemanticTree* tree, PrSemanticNode node) {
    return addressOf(*tree, node);
}

PrSemanticNode prSemanticTreeFindAddress(const PrSemanticTree* tree, const PrSemanticAddress* address) {
    for (PrSemanticNode node = 0; node < tree->nodes.count; ++node) {
        if (tree->nodes.data[node].key != address->key)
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

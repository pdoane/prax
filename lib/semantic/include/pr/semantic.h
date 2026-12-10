// Semantics: what drawn content means, as a tree in reading order whose leaves are the producer's keys that the marks
// of draw lists carry (prDrawListPushMark). A node has a role and a name, and the value, states and actions of a
// control, so that accessibility, automation and a format that tags its content, as PDF does, read one tree alike.
//
// A tree knows nothing of where its content came from: a document and a user interface each produce one. A producer
// that lays its content out gives each node its bounds, where the node shows, which accessibility and automation read.
// Keys join the tree to what was drawn: a writer joins each key to the marks of its pages. A node that embeds another
// producer's tree opens a scope of keys, below which the keys are the embedded producer's, as a page is the content of
// a browser's chrome.
//
// The roles are WAI-ARIA 1.2's (wai-aria-1.2/#role_definitions), which HTML maps its elements to (html-aam-1.0) and
// which the platforms' accessibility interfaces map from (core-aam-1.2). The structure types are ISO 32000's, which a
// node takes from its role unless its producer names one that says more.

#pragma once

#include "pr/base.h"
#include "pr/geom.h"
#include "pr/json.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A tree of nodes, each with a description and children in reading order. A child is a node, or a key that stands for
// every mark of that key, in the order that the marks were drawn. The tree has one owner.
typedef struct PrSemanticTree PrSemanticTree;

// A node of a tree, by its index. The root is node zero.
typedef uint32_t PrSemanticNode;
enum { kPrSemanticRoot = 0 };

// The absent node. An item whose node is absent is a key.
PR_CONSTANT PrSemanticNode kPrSemanticNodeNone = 0xffffffffu;

// The roles of WAI-ARIA 1.2 that a node can have: every role but the abstract ones, and none and presentation, which
// add no node. Generic is a node that only groups.
enum {
    PrSemanticRole_Generic,
    PrSemanticRole_Alert,
    PrSemanticRole_AlertDialog,
    PrSemanticRole_Application,
    PrSemanticRole_Article,
    PrSemanticRole_Banner,
    PrSemanticRole_Blockquote,
    PrSemanticRole_Button,
    PrSemanticRole_Caption,
    PrSemanticRole_Cell,
    PrSemanticRole_Checkbox,
    PrSemanticRole_Code,
    PrSemanticRole_ColumnHeader,
    PrSemanticRole_Combobox,
    PrSemanticRole_Complementary,
    PrSemanticRole_ContentInfo,
    PrSemanticRole_Definition,
    PrSemanticRole_Deletion,
    PrSemanticRole_Dialog,
    PrSemanticRole_Document,
    PrSemanticRole_Emphasis,
    PrSemanticRole_Feed,
    PrSemanticRole_Figure,
    PrSemanticRole_Form,
    PrSemanticRole_Grid,
    PrSemanticRole_GridCell,
    PrSemanticRole_Group,
    PrSemanticRole_Heading,
    PrSemanticRole_Image,
    PrSemanticRole_Insertion,
    PrSemanticRole_Link,
    PrSemanticRole_List,
    PrSemanticRole_Listbox,
    PrSemanticRole_ListItem,
    PrSemanticRole_Log,
    PrSemanticRole_Main,
    PrSemanticRole_Marquee,
    PrSemanticRole_Math,
    PrSemanticRole_Menu,
    PrSemanticRole_Menubar,
    PrSemanticRole_MenuItem,
    PrSemanticRole_MenuItemCheckbox,
    PrSemanticRole_MenuItemRadio,
    PrSemanticRole_Meter,
    PrSemanticRole_Navigation,
    PrSemanticRole_Note,
    PrSemanticRole_Option,
    PrSemanticRole_Paragraph,
    PrSemanticRole_ProgressBar,
    PrSemanticRole_Radio,
    PrSemanticRole_RadioGroup,
    PrSemanticRole_Region,
    PrSemanticRole_Row,
    PrSemanticRole_RowGroup,
    PrSemanticRole_RowHeader,
    PrSemanticRole_Scrollbar,
    PrSemanticRole_Search,
    PrSemanticRole_Searchbox,
    PrSemanticRole_Separator,
    PrSemanticRole_Slider,
    PrSemanticRole_SpinButton,
    PrSemanticRole_Status,
    PrSemanticRole_Strong,
    PrSemanticRole_Subscript,
    PrSemanticRole_Superscript,
    PrSemanticRole_Switch,
    PrSemanticRole_Tab,
    PrSemanticRole_Table,
    PrSemanticRole_TabList,
    PrSemanticRole_TabPanel,
    PrSemanticRole_Term,
    PrSemanticRole_Textbox,
    PrSemanticRole_Time,
    PrSemanticRole_Timer,
    PrSemanticRole_Toolbar,
    PrSemanticRole_Tooltip,
    PrSemanticRole_Tree,
    PrSemanticRole_TreeGrid,
    PrSemanticRole_TreeItem,

    PrSemanticRole_Count,
};
typedef uint8_t PrSemanticRole;

// Returns the role's name as WAI-ARIA spells it, such as "button" or "columnheader".
PrStringView prSemanticRoleName(PrSemanticRole role);

// Returns the role that WAI-ARIA's name names, or Count if it names none.
PrSemanticRole prSemanticRoleFromName(PrStringView name);

// Returns true if the role takes its name from its content (wai-aria-1.2/#namefromcontent), as a button, a link or a
// heading does.
bool prSemanticRoleNamedFromContent(PrSemanticRole role);

// The standard structure types: ISO 32000-2's (14.8.4), which a reader of any format recognizes, then those of ISO
// 32000-1 (14.8.4) that ISO 32000-2 dropped and that documents still use. None takes the type of the node's role.
enum {
    PrSemanticStructure_None,

    // Grouping
    PrSemanticStructure_Document,
    PrSemanticStructure_DocumentFragment,
    PrSemanticStructure_Part,
    PrSemanticStructure_Sect,
    PrSemanticStructure_Div,
    PrSemanticStructure_Aside,
    PrSemanticStructure_NonStruct,

    // Blocks
    PrSemanticStructure_P,
    PrSemanticStructure_H1,
    PrSemanticStructure_H2,
    PrSemanticStructure_H3,
    PrSemanticStructure_H4,
    PrSemanticStructure_H5,
    PrSemanticStructure_H6,
    PrSemanticStructure_Title,
    PrSemanticStructure_FENote,
    PrSemanticStructure_Sub,

    // Inline content
    PrSemanticStructure_Lbl,
    PrSemanticStructure_Span,
    PrSemanticStructure_Em,
    PrSemanticStructure_Strong,
    PrSemanticStructure_Link,
    PrSemanticStructure_Annot,
    PrSemanticStructure_Form,
    PrSemanticStructure_Ruby,
    PrSemanticStructure_RB,
    PrSemanticStructure_RT,
    PrSemanticStructure_RP,

    // Lists
    PrSemanticStructure_L,
    PrSemanticStructure_LI,
    PrSemanticStructure_LBody,

    // Tables
    PrSemanticStructure_Table,
    PrSemanticStructure_TR,
    PrSemanticStructure_TH,
    PrSemanticStructure_TD,
    PrSemanticStructure_THead,
    PrSemanticStructure_TBody,
    PrSemanticStructure_TFoot,
    PrSemanticStructure_Caption,

    // Illustrations
    PrSemanticStructure_Figure,
    PrSemanticStructure_Formula,
    PrSemanticStructure_Artifact,

    // ISO 32000-1's types
    PrSemanticStructure_BlockQuote,
    PrSemanticStructure_Quote,
    PrSemanticStructure_Code,
    PrSemanticStructure_Note,
    PrSemanticStructure_Reference,
    PrSemanticStructure_BibEntry,
    PrSemanticStructure_Index,
    PrSemanticStructure_TOC,
    PrSemanticStructure_TOCI,

    PrSemanticStructure_Count,
};
typedef uint8_t PrSemanticStructure;

// Returns the type's name as ISO 32000 spells it, such as "H1" or "LBody", or empty for None.
PrStringView prSemanticStructureName(PrSemanticStructure structure);

// Returns true if the type is one of ISO 32000-1's that ISO 32000-2 dropped.
bool prSemanticStructureIsLegacy(PrSemanticStructure structure);

// Returns the level of a heading type, from 1 through 6, or zero for any other type.
uint32_t prSemanticStructureHeadingLevel(PrSemanticStructure structure);

// The cells that a header cell heads (ISO 32000-2, 14.8.5.7).
enum {
    PrSemanticScope_None,
    PrSemanticScope_Row,
    PrSemanticScope_Column,
    PrSemanticScope_Both,
};
typedef uint8_t PrSemanticScope;

// What a node is in now, by WAI-ARIA's states and properties.
enum {
    PrSemanticStateFlag_Focusable = 1u << 0,
    PrSemanticStateFlag_Focused = 1u << 1,
    PrSemanticStateFlag_Disabled = 1u << 2,
    PrSemanticStateFlag_ReadOnly = 1u << 3,
    PrSemanticStateFlag_Required = 1u << 4,
    PrSemanticStateFlag_Invalid = 1u << 5,
    PrSemanticStateFlag_Checkable = 1u << 6,       // it has aria-checked, whose value Checked and Mixed give
    PrSemanticStateFlag_Checked = 1u << 7,
    PrSemanticStateFlag_Mixed = 1u << 8,
    PrSemanticStateFlag_Pressable = 1u << 9,       // a toggle button, whose value Pressed gives
    PrSemanticStateFlag_Pressed = 1u << 10,
    PrSemanticStateFlag_Expandable = 1u << 11,     // it has aria-expanded, whose value Expanded gives
    PrSemanticStateFlag_Expanded = 1u << 12,
    PrSemanticStateFlag_Selectable = 1u << 13,
    PrSemanticStateFlag_Selected = 1u << 14,
    PrSemanticStateFlag_Multiselectable = 1u << 15,
    PrSemanticStateFlag_Modal = 1u << 16,
    PrSemanticStateFlag_Busy = 1u << 17,
    PrSemanticStateFlag_Ranged = 1u << 18,         // its value is a number in a range (PrSemanticRange)
};
typedef uint32_t PrSemanticStateFlags;

// What a node can be asked to do, which its producer does as a user would.
enum {
    PrSemanticActionFlag_Press = 1u << 0,          // activate it, as a click or Enter does
    PrSemanticActionFlag_Focus = 1u << 1,
    PrSemanticActionFlag_SetValue = 1u << 2,       // replace its text, or the number of its range
    PrSemanticActionFlag_Increment = 1u << 3,
    PrSemanticActionFlag_Decrement = 1u << 4,
    PrSemanticActionFlag_Expand = 1u << 5,
    PrSemanticActionFlag_Collapse = 1u << 6,
    PrSemanticActionFlag_Select = 1u << 7,
    PrSemanticActionFlag_ScrollIntoView = 1u << 8,
};
typedef uint16_t PrSemanticActionFlags;

// Return the name of one state or action, as automation spells it, or the empty view for anything else.
PrStringView prSemanticStateName(PrSemanticStateFlags state);
PrStringView prSemanticActionName(PrSemanticActionFlags action);

// Returns the action that `name` names, or zero for none.
PrSemanticActionFlags prSemanticActionFromName(PrStringView name);

// The number of a ranged value: where it is, and the range that it moves in, whose bound is NaN on a side that has
// none.
typedef struct PrSemanticRange {
    double now;
    double min;
    double max;
} PrSemanticRange;

// A node: its role, and what a reader needs beyond its content. A string that is empty is absent. The tree copies the
// strings.
typedef struct PrSemanticNodeDesc {
    PrSemanticRole role;
    uint8_t level;                 // of a heading, a tree item or a nested list's item, from 1, or zero for none
    PrSemanticStructure structure; // the structure type, or None for the role's
    PrSemanticStateFlags states;
    PrSemanticActionFlags actions;

    PrStringView name;          // what names it, as a label, or the alternative text of an image
    PrStringView description;   // what describes it beyond its name
    PrStringView value;         // the text of a text field, or the value of a control as text
    PrSemanticRange range;      // the number of a ranged value

    // Where the node shows, in the producer's px, or empty if the producer did not lay it out.
    PrRect bounds;

    // The producer's key for the node, which its marks carry and its actions name, or zero for none.
    uint64_t key;

    // True if the keys below the node are those of an embedded producer.
    bool scope;

    PrStringView actualText;    // text that the content shows, which replaces the text that it draws
    PrStringView expansion;     // the expansion of an abbreviation
    PrStringView language;      // the node's language as a BCP 47 tag, if it differs from the parent's
    PrStringView title;         // a title of the node, which an outline shows for a heading

    // For a link: the URI that it leads to, or else the key whose first mark it leads to, or zero for none.
    PrStringView uri;
    uint64_t destination;

    // For a header cell, the cells that it heads. For a cell, the rows and columns that it spans, or zero for one.
    PrSemanticScope headerScope;
    uint32_t rowSpan;
    uint32_t columnSpan;
} PrSemanticNodeDesc;

// Returns a node of `role` with nothing else.
PrSemanticNodeDesc prSemanticNodeDescDefault(PrSemanticRole role);

// Returns the node's structure type: its own, or else its role's, a heading by its level.
PrSemanticStructure prSemanticNodeStructure(const PrSemanticNodeDesc* desc);

// A child of a node: a node, or a key if `node` is kPrSemanticNodeNone, with the text that the key's marks show, or
// empty for marks that show no text, as an image's, and where they show, in the producer's px, or empty if the producer
// did not lay them out or they show nowhere.
typedef struct PrSemanticItem {
    PrSemanticNode node;
    uint64_t key;
    PrStringView text;
    PrRect bounds;
} PrSemanticItem;

// Creates a tree whose root is described by `root`, or is a Document if `root` is null.
PrSemanticTree* prSemanticTreeCreate(const PrSemanticNodeDesc* PR_NULLABLE root);

// Frees the tree.
void prSemanticTreeDestroy(PrSemanticTree* PR_NULLABLE tree);

// Appends a node described by `desc` to the children of `parent`, and returns it.
PrSemanticNode prSemanticTreeAppendNode(PrSemanticTree* tree, PrSemanticNode parent, const PrSemanticNodeDesc* desc);

// Appends `key`, which is not zero, to the children of `parent`. The key stands for its marks, which show `text`, or
// nothing that reads as text if `text` is empty, within `bounds` (PrSemanticItem). The tree copies the text.
void prSemanticTreeAppendKey(PrSemanticTree* tree, PrSemanticNode parent, uint64_t key, PrStringView text, PrRect bounds);

// Appends a copy of every node and key of `other` below its root to the children of `parent`, which embeds them as
// another producer's content: `parent` is a scope, whose keys are `other`'s. The bounds of the copies go from `other`'s
// px to the tree's: each is `scale` times its own, from `offset`, as the embedded content's viewport starts at `offset`
// and shows its px at `scale`.
void prSemanticTreeAppendTree(PrSemanticTree* tree, PrSemanticNode parent, const PrSemanticTree* other, PrVec2 offset,
    float scale);

// Returns the number of nodes, the root included.
uint32_t prSemanticTreeNodeCount(const PrSemanticTree* tree);

// Returns the node's description, or replaces it. The strings that it returns stay valid while the tree lives.
PrSemanticNodeDesc prSemanticTreeNodeDesc(const PrSemanticTree* tree, PrSemanticNode node);
void prSemanticTreeNodeSetDesc(PrSemanticTree* tree, PrSemanticNode node, const PrSemanticNodeDesc* desc);

// Returns the node's parent, or kPrSemanticNodeNone for the root.
PrSemanticNode prSemanticTreeNodeParent(const PrSemanticTree* tree, PrSemanticNode node);

// Return the number of the node's children, and the child at `index`, in reading order. An item's text stays valid
// until the tree changes.
uint32_t prSemanticTreeItemCount(const PrSemanticTree* tree, PrSemanticNode node);
PrSemanticItem prSemanticTreeItem(const PrSemanticTree* tree, PrSemanticNode node, uint32_t index);

// Returns the tree as text, one node to a line, indented by depth, for tests and diagnostics.
PrRawString prSemanticTreeDump(const PrSemanticTree* tree);

// What a writer of a tree writes.
enum {
    // Only the nodes that have actions, each of whose others passes its children up to its parent, and no text.
    PrSemanticWriteFlag_Actionable = 1u << 0,
    // Not the nodes that their producer laid out and found showing nowhere, which have keys and empty bounds, nor
    // anything below them, nor the text whose bounds are empty. A node without a key, which the producer laid out as no
    // box, stays.
    PrSemanticWriteFlag_Shown = 1u << 1,
};
typedef uint32_t PrSemanticWriteFlags;

// The part of a tree that a writer writes: the node `root` and what is below it to `depth` levels of nodes, or to every
// level for zero, as `flags` choose.
typedef struct PrSemanticWriteDesc {
    PrSemanticNode root;
    uint32_t depth;
    PrSemanticWriteFlags flags;
} PrSemanticWriteDesc;

// Writes the tree to `writer` as one JSON object a node: its role, its name, description and value, its range as [now,
// min, max] if it is ranged, its states and actions by name, its bounds as [x, y, width, height], its address as text
// if it has a key, and its children in `children`, each a node or a string of the text that runs of keys show between
// nodes. The text below a node that is named by its content, which repeats its name, is left out.
void prSemanticTreeWriteJson(const PrSemanticTree* tree, const PrSemanticWriteDesc* desc, PrJsonWriter* writer);

// Appends the tree to `out` as text, one line a node, indented by depth: its role and level, its name in quotes, = and
// its value, range= and its range as now/min..max, its states in braces and its actions in brackets, @ and its address,
// and its bounds as x,y wxh; and a line of each run of text, in quotes, as prSemanticTreeWriteJson leaves it. This is
// the tree as an agent reads it.
void prSemanticTreeWriteOutline(const PrSemanticTree* tree, const PrSemanticWriteDesc* desc, PrRawString* out);

// ---------------------------------------------------------------------------------------------------------------------
// Addresses

// The most scopes that an address passes through.
enum { kPrSemanticAddressMaxScopes = 8 };

// Where a node is in a tree that embeds the trees of several producers: the keys of the scopes that hold it, outermost
// first, each the key that the scope's own node has in the producer around it, then the node's key in the producer of
// its scope. What composes the tree routes an action by the scopes to the producer that answers for the key.
typedef struct PrSemanticAddress {
    uint64_t scopes[kPrSemanticAddressMaxScopes];
    uint32_t scopeCount;
    uint64_t key;
} PrSemanticAddress;

// Returns the address of a node with a key, or one whose key is zero if the node has none or is too deep.
PrSemanticAddress prSemanticTreeNodeAddress(const PrSemanticTree* tree, PrSemanticNode node);

// Returns the node at the address, or kPrSemanticNodeNone if none is.
PrSemanticNode prSemanticTreeFindAddress(const PrSemanticTree* tree, const PrSemanticAddress* address);

// What finds a node by what it means, as a person finds it: its role, or any role for Count, and its name, or any name
// if it is null.
typedef struct PrSemanticQuery {
    PrSemanticRole role;
    PrStringView name;
} PrSemanticQuery;

// Returns the number of the nodes of the subtree of `root`, `root` among them, that the query matches, and writes the
// first in tree order to `first`, or kPrSemanticNodeNone if none does.
uint32_t prSemanticTreeFind(const PrSemanticTree* tree, PrSemanticNode root, const PrSemanticQuery* query,
    PrSemanticNode* first);

// Appends the address as text, its keys in decimal joined by slashes, as 40/7.
void prSemanticAddressFormat(const PrSemanticAddress* address, PrRawString* out);

// Reads an address that prSemanticAddressFormat wrote. Returns false if `text` is not one.
bool prSemanticAddressParse(PrStringView text, PrSemanticAddress* address);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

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
// A tree of a paged document is paged: where its content shows is a page and bounds on that page, in the page's own px,
// so that the tree does not commit to how a viewer places its pages. Its structure may exist before its pages are read,
// as a PDF's structure tree does before its pages are interpreted: a page's text and bounds then fill in when the page
// is read, which a consumer asks for page by page (prSemanticTreeReadPage). Pages are numbered from 1, as a reader
// numbers them, and zero is no page, so that a description that its producer leaves zero shows on no page and leads
// nowhere.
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

// Returns true if the role's children are presentational (wai-aria-1.2/#childrenArePresentational), as a button's or an
// image's are: what a node of the role contains is part of the node, as its name or its look, and no node of its own
// that assistive technology reaches.
bool prSemanticRoleChildrenPresentational(PrSemanticRole role);

// The standard structure types: ISO 32000-2's (14.8.4), which a reader of any format recognizes, then those of ISO
// 32000-1 (14.8.4) that ISO 32000-2 dropped and that documents still use. None takes the type of the node's role. Hn is
// the family of headings of a level, H1, H2 and so on without bound, whose level is the node's; H is a heading whose
// level its nesting gives (ISO 32000-2, Table 366), which its producer works out into the node's level.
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
    PrSemanticStructure_H,
    PrSemanticStructure_Hn,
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
    PrSemanticStructure_Warichu,
    PrSemanticStructure_WT,
    PrSemanticStructure_WP,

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
    PrSemanticStructure_Art,
    PrSemanticStructure_BlockQuote,
    PrSemanticStructure_Quote,
    PrSemanticStructure_Code,
    PrSemanticStructure_Note,
    PrSemanticStructure_Reference,
    PrSemanticStructure_BibEntry,
    PrSemanticStructure_Index,
    PrSemanticStructure_TOC,
    PrSemanticStructure_TOCI,
    PrSemanticStructure_Private,

    PrSemanticStructure_Count,
};
typedef uint8_t PrSemanticStructure;

// The most that a level can be.
enum { kPrSemanticMaxLevel = 255 };

// Returns the type's name as ISO 32000 spells it, such as "LBody", or "Hn" for the family of headings of a level, or
// empty for None.
PrStringView prSemanticStructureName(PrSemanticStructure structure);

// Returns the type that `name` names as ISO 32000 spells it, or None if it names none. A heading of a level, H and its
// digits without a leading zero (ISO 32000-2, Table 366), is Hn, and its level, at most kPrSemanticMaxLevel, is written
// to `level`, which is zero for every other type.
PrSemanticStructure prSemanticStructureFromName(PrStringView name, uint32_t* level);

// Returns true if the type is one of ISO 32000-1's that ISO 32000-2 dropped.
bool prSemanticStructureIsLegacy(PrSemanticStructure structure);

// The cells that a header cell heads (ISO 32000-2, 14.8.5.7).
enum {
    PrSemanticScope_None,
    PrSemanticScope_Row,
    PrSemanticScope_Column,
    PrSemanticScope_Both,
};
typedef uint8_t PrSemanticScope;

// The order that a header cell's column or row is sorted by, as WAI-ARIA's aria-sort: not at all, rising or falling by
// the cell's values, or Other for an order that is neither.
enum {
    PrSemanticSort_None,
    PrSemanticSort_Ascending,
    PrSemanticSort_Descending,
    PrSemanticSort_Other,
    PrSemanticSort_Count,
};
typedef uint8_t PrSemanticSort;

// Returns the order's token as aria-sort spells it, such as "ascending", or empty for None.
PrStringView prSemanticSortName(PrSemanticSort sort);

// The kind of popup that a node opens, as WAI-ARIA's aria-haspopup: none, a menu, as a menu button's or a submenu's
// item's, a listbox, as a combobox's, a tree, a grid, or a dialog. A reader announces that the node opens it.
enum {
    PrSemanticPopup_None,
    PrSemanticPopup_Menu,
    PrSemanticPopup_Listbox,
    PrSemanticPopup_Tree,
    PrSemanticPopup_Grid,
    PrSemanticPopup_Dialog,
    PrSemanticPopup_Count,
};
typedef uint8_t PrSemanticPopup;

// Returns the kind's token as aria-haspopup spells it, such as "menu", or empty for None.
PrStringView prSemanticPopupName(PrSemanticPopup popup);

// The kind of item that a node is the current one of, among a set of items that each stand for a place the user can be,
// as WAI-ARIA's aria-current: the page that a breadcrumb or a site's navigation ends at, the step of a process, the
// location in a flow chart, the date of a calendar, the time of a timetable, or True for a current item of no kind more
// specific. A reader announces it with its kind, as "current page".
enum {
    PrSemanticCurrent_None,
    PrSemanticCurrent_True,
    PrSemanticCurrent_Page,
    PrSemanticCurrent_Step,
    PrSemanticCurrent_Location,
    PrSemanticCurrent_Date,
    PrSemanticCurrent_Time,
    PrSemanticCurrent_Count,
};
typedef uint8_t PrSemanticCurrent;

// Returns the kind's token as aria-current spells it, such as "page", or empty for None.
PrStringView prSemanticCurrentName(PrSemanticCurrent current);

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
    PrSemanticStateFlag_Vertical = 1u << 19,       // it runs top to bottom, as aria-orientation says, as a separator
                                                   // between panes side by side does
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
    PrSemanticActionFlag_ShowMenu = 1u << 9,       // open its context menu, as a secondary click or the Menu key does
};
typedef uint16_t PrSemanticActionFlags;

// The number of actions, each a bit of PrSemanticActionFlags from the lowest.
PR_CONSTANT uint32_t kPrSemanticActionCount = 10;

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

// No page: of content that shows on none, or of a tree that is not paged, or of a destination without a position.
PR_CONSTANT uint32_t kPrSemanticPageNone = 0;

// Where a link leads within its document: to the first mark of a key, or to a position, or both, and the name of the
// destination if the link names one, as a fragment of a URL or a PDF's named destination does. The position is `point`
// on page `page`, in that page's px, or none if `page` is kPrSemanticPageNone; a tree that is not paged has a position
// on its one page, page 1, the whole of the tree. A coordinate that the destination leaves as it is, as a PDF's
// destination that fits the page's width leaves x, is NaN. A destination that is zero leads nowhere within the
// document.
typedef struct PrSemanticDestination {
    uint64_t key;
    uint32_t page;
    PrVec2 point;
    PrStringView name;
} PrSemanticDestination;

// A node: its role, and what a reader needs beyond its content. A string that is empty is absent. The tree copies the
// strings.
typedef struct PrSemanticNodeDesc {
    PrSemanticRole role;
    uint8_t level;                 // of a heading, a tree item or a nested list's item, from 1, or zero for none
    PrSemanticStructure structure; // the structure type, or None for the role's
    PrSemanticCurrent current;     // the kind of item that it is the current one of, or None
    PrSemanticPopup popup;         // the kind of popup that it opens, or None
    PrSemanticStateFlags states;
    PrSemanticActionFlags actions;

    PrStringView name;          // what names it, as a label, or the alternative text of an image
    PrStringView description;   // what describes it beyond its name, as a table's summary of its purpose and structure
    PrStringView value;         // the text of a text field, or the value of a control as text
    PrStringView placeholder;   // what a control shows while it has no value, as a hint of what it takes
    PrSemanticRange range;      // the number of a ranged value

    // The producer's own name of the node's type where it is not a standard one, as a PDF's custom structure type,
    // which `structure` maps to the standard type nearest it.
    PrStringView typeName;

    // Where the node shows, in the producer's px: on the page `page` of a paged tree, in that page's px, or on no page
    // (kPrSemanticPageNone) in a tree that is not paged. The bounds are empty if the producer did not lay it out.
    uint32_t page;
    PrRect bounds;

    // The producer's key for the node, which its marks carry and its actions name, or zero for none.
    uint64_t key;

    // True if the keys below the node are those of an embedded producer.
    bool scope;

    PrStringView actualText;    // text that the content shows, which replaces the text that it draws
    PrStringView expansion;     // the expansion of an abbreviation
    PrStringView language;      // the node's language as a BCP 47 tag, if it differs from the parent's
    PrStringView title;         // a title of the node, which an outline shows for a heading

    // For a link: the URI that it leads to, or else where it leads within the document. Every other node leads nowhere,
    // its destination zero.
    PrStringView uri;
    PrSemanticDestination destination;

    // The nodes that it relates to, by key in the same scope as its own, or zero for none: the node whose content it
    // controls, as the list that a combobox opens (aria-controls), and the node that is active in what it controls
    // while it keeps focus, as the option that a combobox's arrows move to while focus stays in its field
    // (aria-activedescendant).
    uint64_t controls;
    uint64_t activeDescendant;

    // For a header cell, the cells that it heads, and the order that they are sorted by. For a cell, the rows and
    // columns that it spans, or zero for one. The header cells of a cell are its headers
    // (prSemanticTreeNodeSetHeaders).
    PrSemanticScope headerScope;
    PrSemanticSort sort;
    uint32_t rowSpan;
    uint32_t columnSpan;
} PrSemanticNodeDesc;

// Returns a node of `role` with nothing else, which shows on no page and leads nowhere.
PrSemanticNodeDesc prSemanticNodeDescDefault(PrSemanticRole role);

// Returns the node's structure type: its own, or else its role's, a heading's being Hn.
PrSemanticStructure prSemanticNodeStructure(const PrSemanticNodeDesc* desc);

// Returns the name of the node's structure type (prSemanticNodeStructure) as ISO 32000 spells it: Hn's by the node's
// level, as H3, which is 2 for a heading without one (wai-aria-1.2/#heading). The view stays valid as long as the
// program does.
PrStringView prSemanticNodeStructureName(const PrSemanticNodeDesc* desc);

// A child of a node: a node, or a key if `node` is kPrSemanticNodeNone, with the text that the key's marks show, or
// empty for marks that show no text, as an image's, and where they show: on the page `page` of a paged tree, or on no
// page (kPrSemanticPageNone) in a tree that is not paged, within `bounds`, in the producer's px, or empty if the
// producer did not lay them out or they show nowhere. On a page that is not read, the text and the bounds are empty
// until it is.
typedef struct PrSemanticItem {
    PrSemanticNode node;
    uint64_t key;
    PrStringView text;
    uint32_t page;
    PrRect bounds;
} PrSemanticItem;

// Creates a tree whose root is described by `root`, or is a Document if `root` is null. The tree is not paged.
PrSemanticTree* prSemanticTreeCreate(const PrSemanticNodeDesc* PR_NULLABLE root);

// Frees the tree.
void prSemanticTreeDestroy(PrSemanticTree* PR_NULLABLE tree);

// Appends a node described by `desc` to the children of `parent`, and returns it. A node's number is greater than its
// parent's, whenever it is appended.
PrSemanticNode prSemanticTreeAppendNode(PrSemanticTree* tree, PrSemanticNode parent, const PrSemanticNodeDesc* desc);

// Appends `key`, which is not zero, to the children of `parent`. The key stands for its marks, which show `text`, or
// nothing that reads as text if `text` is empty, on `page` within `bounds` (PrSemanticItem). The tree copies the text.
void prSemanticTreeAppendKey(PrSemanticTree* tree, PrSemanticNode parent, uint64_t key, PrStringView text, uint32_t page,
    PrRect bounds);

// Replaces the text and the bounds of the key at `index` of the children of `node`, as its page is read. Its page
// stays.
void prSemanticTreeSetKeyContent(PrSemanticTree* tree, PrSemanticNode node, uint32_t index, PrStringView text, PrRect bounds);

// Where the content of a page of an embedded tree shows in the tree that embeds it (prSemanticTreeAppendTree): on
// `page` of a paged tree, or on no page in a tree that is not paged, and in its px `scale` times the embedded px, from
// `offset`, as the embedded page's top left shows at `offset` and its px at `scale`. Only what lies within `clip`, in
// the tree's px, shows: bounds are clipped to it, and are empty outside it, as for a page that is not shown, whose clip
// is empty.
typedef struct PrSemanticPlacement {
    uint32_t page;
    PrVec2 offset;
    float scale;
    PrRect clip;
} PrSemanticPlacement;

// Appends a copy of every node and key of `other` below its root to the children of `parent`, which embeds them as
// another producer's content: `parent` is a scope, whose keys are `other`'s. The copies are placed by `placements`: one
// for each page of `other` in order if it is paged, or else one, which places the whole of it (PrSemanticPlacement).
// What shows on no page of a paged `other` shows nowhere. A link's destination on a page goes where its page does. The
// copy holds what `other` has read of its pages, and its header cells.
void prSemanticTreeAppendTree(PrSemanticTree* tree, PrSemanticNode parent, const PrSemanticTree* other,
    const PrSemanticPlacement* placements, uint32_t placementCount);

// Returns the number of nodes, the root included.
uint32_t prSemanticTreeNodeCount(const PrSemanticTree* tree);

// ---------------------------------------------------------------------------------------------------------------------
// Selection
//
// What the user selected of the content's text, which a reader reads as the user does: what "this" means to a screen
// reader's user, or to an agent that acts for the user. A tree has one selection, or none. An embedded tree's selection
// is the tree's if the tree has none of its own (prSemanticTreeAppendTree).

// A place in a tree's text: before byte `offset` of the text of the key `key` among the children of `node`, or of the
// value of `node` if `key` is zero, as the caret of a text field stands in its value.
typedef struct PrSemanticTextPoint {
    PrSemanticNode node;
    uint64_t key;
    uint32_t offset;
} PrSemanticTextPoint;

// A selection of text: from `anchor`, where the user began it, to `focus`, where it ends, which comes before the anchor
// in a selection made backward; and its text as the producer renders it, with the breaks between its lines and blocks,
// which a copy of it holds. A selection whose anchor is its focus is a caret, and its text is empty.
typedef struct PrSemanticSelection {
    PrSemanticTextPoint anchor;
    PrSemanticTextPoint focus;
    PrStringView text;
} PrSemanticSelection;

// Sets the tree's selection, which the tree copies, or removes it if `selection` is null. Each point names a node of
// the tree, and a key among its children or its value.
void prSemanticTreeSetSelection(PrSemanticTree* tree, const PrSemanticSelection* PR_NULLABLE selection);

// Writes the tree's selection to `out` and returns true, or returns false if it has none. Its text stays valid until
// the tree changes.
bool prSemanticTreeSelection(const PrSemanticTree* tree, PrSemanticSelection* out);

// Appends a point as an address and a byte, as 40/7+12: the address of its key, or of its node for a point in a value.
// Appends nothing for a point whose key or node has no address.
void prSemanticTextPointFormat(const PrSemanticTree* tree, PrSemanticTextPoint point, PrRawString* out);

// Returns a number that changes whenever the tree does, as a page's content fills in, so that a consumer that keeps
// what it read of the tree knows to read it again.
uint64_t prSemanticTreeRevision(const PrSemanticTree* tree);

// ---------------------------------------------------------------------------------------------------------------------
// Pages

// What reads the content of a paged tree's pages, one at a time, as they are asked for: `read` fills in the text and
// the bounds of the keys on page `page`, from 1 (prSemanticTreeSetKeyContent), and may append nodes and keys on it.
typedef struct PrSemanticPageReader {
    void* PR_NULLABLE context;
    void (*read)(void* PR_NULLABLE context, PrSemanticTree* tree, uint32_t page);
} PrSemanticPageReader;

// Makes the tree paged, of `count` pages, numbered from 1. With a reader, each page is read the first time that a
// consumer asks for it, and until then is not read; without one, the producer gives every page's content as it appends
// it, and every page is read. The reader's context must outlive the tree, or its last read.
void prSemanticTreeSetPages(PrSemanticTree* tree, uint32_t count, const PrSemanticPageReader* PR_NULLABLE reader);

// Returns the number of pages, or zero for a tree that is not paged.
uint32_t prSemanticTreePageCount(const PrSemanticTree* tree);

// Returns true if the content of page `page`, from 1, is read.
bool prSemanticTreePageIsRead(const PrSemanticTree* tree, uint32_t page);

// Reads page `page`, from 1, through the tree's reader, once: its text and bounds fill in, and the tree's revision
// changes.
void prSemanticTreeReadPage(PrSemanticTree* tree, uint32_t page);

// ---------------------------------------------------------------------------------------------------------------------
// Nodes

// Returns the node's description, or replaces it. The strings that it returns stay valid while the tree lives.
PrSemanticNodeDesc prSemanticTreeNodeDesc(const PrSemanticTree* tree, PrSemanticNode node);
void prSemanticTreeNodeSetDesc(PrSemanticTree* tree, PrSemanticNode node, const PrSemanticNodeDesc* desc);

// Returns the node's parent, or kPrSemanticNodeNone for the root.
PrSemanticNode prSemanticTreeNodeParent(const PrSemanticTree* tree, PrSemanticNode node);

// Return the number of the node's children, and the child at `index`, in reading order. An item's text stays valid
// until the tree changes.
uint32_t prSemanticTreeItemCount(const PrSemanticTree* tree, PrSemanticNode node);
PrSemanticItem prSemanticTreeItem(const PrSemanticTree* tree, PrSemanticNode node, uint32_t index);

// Replace the header cells of a cell or a header cell (ISO 32000-2, 14.8.5.7; html/#attr-tdth-headers), or return them,
// writing their number to `count`, in the order that they were given: those of its row, then those of its column, each
// the nearest first. They may come later in reading order than the cell. The array that the getter returns stays valid
// until the tree changes.
void prSemanticTreeNodeSetHeaders(PrSemanticTree* tree, PrSemanticNode node, const PrSemanticNode* PR_NULLABLE headers,
    uint32_t count);
const PrSemanticNode* PR_NULLABLE prSemanticTreeNodeHeaders(const PrSemanticTree* tree, PrSemanticNode node, uint32_t* count);

// Returns the deepest node that shows at `point`, in the tree's px, on `page` of a paged tree, which a tree that is not
// paged ignores: whose bounds, or the bounds of one of its own keys, hold the point. Of siblings that both lead to such
// a node, the later in reading order wins, as content later in a document paints over earlier content. Returns
// kPrSemanticNodeNone if no node shows there. The first query of a page after a change indexes the tree, by the extent
// of each node's subtree on that page, in a pass over its nodes, and the tree keeps the indexes of the pages it was
// queried on most recently, so that queries across the pages that a viewport shows reuse them; a query then visits only
// the subtrees whose extents hold the point. A page that is not read shows nothing until it is.
PrSemanticNode prSemanticTreeNodeAt(const PrSemanticTree* tree, uint32_t page, PrVec2 point);

// Returns where the node's subtree shows on `page` of a paged tree, which a tree that is not paged ignores: the union
// of its bounds, its keys' bounds and those of its descendants, in the tree's px, or empty if none of it shows there.
PrRect prSemanticTreeNodeExtent(const PrSemanticTree* tree, PrSemanticNode node, uint32_t page);

// Returns the tree as text, one node to a line, indented by depth, for tests and diagnostics.
PrRawString prSemanticTreeDump(const PrSemanticTree* tree);

// What a writer of a tree writes.
enum {
    // Only the nodes that have actions, each of whose others passes its children up to its parent, and no text.
    PrSemanticWriteFlag_Actionable = 1u << 0,
    // Not the nodes that their producer laid out and found showing nowhere, which have keys and empty bounds, nor
    // anything below them, nor the text whose bounds are empty. A node without a key, which the producer laid out as no
    // box, stays, and so does content on a page that is not read, whose bounds are not known yet.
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

// Writes the tree to `writer` as one JSON object a node: its role, its name, description, value and placeholder, its
// range as [now, min, max] if it is ranged, its states and actions by name, the number of its page in a paged tree,
// from 1, and its bounds as [x, y, width, height], its address as text if it has a key, the addresses of the nodes that
// it controls and that are active in it, and its children in `children`, each a node or a string of the text that runs
// of keys show between nodes. The text below a node that is named by its content, which repeats its name, is left out.
// The object of the node written first holds the tree's selection, if it has one, in `selection`: its `text`, and its
// `anchor` and `focus` as prSemanticTextPointFormat writes them.
void prSemanticTreeWriteJson(const PrSemanticTree* tree, const PrSemanticWriteDesc* desc, PrJsonWriter* writer);

// Appends the tree to `out` as text, one line a node, indented by depth: its role and level, its name in quotes, = and
// its value, placeholder= and its placeholder in quotes, range= and its range as now/min..max, its states in braces and
// its actions in brackets, @ and its address, controls=@ and active=@ and the addresses of the nodes that it relates
// to, and its bounds as x,y wxh, after p, the number of their page from 1 and a colon in a paged tree, as p2:10,20
// 30x40; and a line of each run of text, in quotes, as prSemanticTreeWriteJson leaves it. A last line holds the tree's
// selection, if it has one: selection, its text in quotes, and its anchor and focus, as selection "word" @40+3..@40+7.
// This is the tree as an agent reads it.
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

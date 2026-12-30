// Immediate-mode interaction: input routing, focus, capture, scrolling and retained state for a layout tree that the
// application declares in full every round.

#include "pr/ui.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/app_data.h"
#include "pr/app_keymap.h"
#include "pr/app_pan.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/hash.h"
#include "pr/hash_index.h"
#include "pr/integer.h"
#include "pr/layout_query.h"
#include "pr/layout_scrollbars.h"
#include "pr/layout_scroller.h"
#include "pr/layout_style.h"
#include "pr/layout_unit.h"
#include "pr/layout_wheel.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/text_edit_command.h"
#include "pr/text_unit.h"

namespace pr_impl {

namespace {

// Marks the absence of an entry in a list of states or in the queue.
constexpr uint32_t kUiNone = 0xffffffffu;

// The pointer buttons the context tracks.
constexpr uint32_t kUiButtons = 8;

// The milliseconds of a drag's latest motion that its velocity measures, and the points of a drag that its button
// keeps, enough to span them at the rate at which a pointer reports its moves.
constexpr double kUiVelocitySpan = 100;
constexpr uint32_t kUiDragSamples = 16;

// The rounds that a frame runs at most to resolve the user's input, unless the application sets its own limit.
constexpr uint32_t kUiRoundLimit = 4;

// The rounds that a frame that drains runs at most. A build that asks for rounds without end stops here, and what it
// left waits for the next frame.
constexpr uint32_t kUiDrainRounds = 256;

// The maximum number of nodes that a hit test returns to the router, topmost first. It is enough to pass every
// transparent node over a point.
constexpr uint32_t kUiHitCapacity = 64;

// The data that the context holds for a node, in a column indexed by the node's slot (prLayoutNodeSlot). Each part is
// stamped with the round that wrote it. The entry belongs to a node only while `node` is that node's handle.
struct UiSlot {
    PrLayoutNode node;
    uint32_t flagsRound;            // the round that set `flags`

    // The flags that the current round replaced, and the round that set them, so that routing and focus steps read the
    // committed tree's flags (builtFlags) while the round flags the node again.
    uint32_t replacedRound;
    PrUiFlags replacedFlags;

    uint32_t hoverRound;            // the round whose hover chain includes the node
    uint32_t enterRound;            // the round whose hover chain last reached the node from outside it
    uint32_t focusRound;            // the round whose focus chain includes the node
    PrLayoutNode groupFocus;        // of a focus group, the item of it that last had focus
    uint32_t pressRound;            // the round whose press chain includes the node
    uint32_t cursorRound;           // the round that requested `cursor`
    uint32_t state;                 // the node's first state, or kUiNone
    PrClockTime hoverSince;         // the time the pointer last came over the node

    // For the node of a portal, the portal's owner (PrUiPortalDesc::owner), as of the round that created the portal.
    uint32_t ownerRound;
    PrLayoutNode owner;

    // Whether the node or a node it was created under is disabled, as of the round that resolved it.
    uint32_t disabledRound;
    bool disabled;

    // The signals of the round that last signaled the node, and their owner.
    uint32_t signalRound;
    uint32_t signals;
    const void* PR_NULLABLE signalOwner;

    // The node's first context, if the round that provided it is the current round.
    uint32_t contextRound;
    uint32_t context;

    // The first round whose build sees the latest change to the node's state, as a query about the node answers it
    // (stateRound); the first round whose build sees the latest event routed to the node that only its own events
    // answer, a move of the pointer or a wheel (eventsRound, prUiEvents); for a tracked node, the first round whose
    // build sees a change that a library asked for to a node that the build owns (changeRound, touchNode); the round
    // that last kept the node's subtree, whole or around the parts that changed (keptRound); and the round whose build
    // last tracked the node or kept it (trackRound).
    uint32_t stateRound;
    uint32_t eventsRound;
    uint32_t changeRound;
    uint32_t keptRound;
    uint32_t trackRound;
    mutable uint32_t readMark;      // the stamp of the last tracked build whose reads hold the node (trackNode)
    mutable uint32_t eventsMark;    // and the one whose reads hold the node's events (trackEvents)

    // What of its text the user may select, and the color of its selected text, as of the rounds that set them.
    uint32_t selectRound;
    uint32_t selectionColorRound;
    PrColor16 selectionColor;
    PrUiUserSelect select;

    PrUiFlags flags;
    PrAppCursor cursor;
    bool scrollable;                // the node is in Ui::scrollables
};

// The strings of a declaration of what a node means, which the context copies.
constexpr PrStringView PrSemanticNodeDesc::* kUiSemanticStrings[] = {
    &PrSemanticNodeDesc::name,
    &PrSemanticNodeDesc::description,
    &PrSemanticNodeDesc::value,
    &PrSemanticNodeDesc::placeholder,
    &PrSemanticNodeDesc::actualText,
    &PrSemanticNodeDesc::expansion,
    &PrSemanticNodeDesc::language,
    &PrSemanticNodeDesc::title,
    &PrSemanticNodeDesc::uri,
};

// What a node declared that it means (prUiSetSemantics), and the round that declared it, by the node's slot. The
// declaration's strings are its own copies, by kUiSemanticStrings, which a raw string may hold in place. `desc` holds
// no views of them, since the entries move as the slots grow: semanticDesc puts them back.
struct UiSemantic {
    PrLayoutNode node;
    uint32_t round;
    bool hidden;                        // the node and what it holds add nothing (prUiHideSemantics)
    PrSemanticNodeDesc desc;
    PrRawString strings[countOf(kUiSemanticStrings)];

    // What the round that `amended` names said of the node from outside its declaration, which may come before or after
    // it (prUiOpens, prUiDescribes, prUiControls, prUiActiveDescendant).
    uint32_t amended;
    PrSemanticStateFlags addedStates;
    PrSemanticActionFlags addedActions;
    PrSemanticPopup addedPopup;
    PrRawString addedDescription;
    PrLayoutNode addedControlled;
    PrLayoutNode addedActive;
};

// Returns what a node declared, with its strings and with what the round `round` added to it. A description that the
// round added follows the node's own, after a space, in `joined`, which the desc's description then names.
PrSemanticNodeDesc semanticDesc(const UiSemantic& semantic, uint32_t round, PrRawString* joined) {
    PrSemanticNodeDesc desc = semantic.desc;
    for (uint32_t i = 0; i < countOf(kUiSemanticStrings); ++i)
        desc.*kUiSemanticStrings[i] = prRawStringView(&semantic.strings[i]);
    if (semantic.amended != round)
        return desc;
    desc.states |= semantic.addedStates;
    desc.actions |= semantic.addedActions;
    if (semantic.addedPopup != PrSemanticPopup_None)
        desc.popup = semantic.addedPopup;
    if (semantic.addedControlled != kPrLayoutNodeNone)
        desc.controls = uint64_t(semantic.addedControlled);
    if (semantic.addedActive != kPrLayoutNodeNone)
        desc.activeDescendant = uint64_t(semantic.addedActive);
    PrStringView added = prRawStringView(&semantic.addedDescription);
    if (added.size != 0 && desc.description.size == 0) {
        desc.description = added;
    } else if (added.size != 0) {
        *joined = prRawStringCopy(desc.description);
        prRawStringAppend(joined, " ");
        prRawStringAppend(joined, added);
        desc.description = prRawStringView(joined);
    }
    return desc;
}

// Storage that a node provides to the nodes created under it for one round (prUiProvide).
struct UiContext {
    const void* owner;
    uint64_t key;
    void* data;
    uint32_t size;
    uint32_t next;                  // the node's next context, or kUiNone
    mutable uint32_t readMark;      // the stamp of the last tracked build whose reads hold the context
};

// A context that a tracked build read from a node outside the tracked node (prUiTrackBegin): which context, the node
// that provided it, and a hash of its bytes. `index` is the context's place in the round's contexts.
struct UiContextRead {
    const void* owner;
    uint64_t key;
    PrLayoutNode provider;
    uint64_t hash;
    uint32_t index;
};

// What a build reads of a node's extent: its box (prUiExtent), its scrollport (prUiScrollport), or how far it scrolls
// (prUiScrollRange).
enum {
    UiMeasure_Box,
    UiMeasure_Port,
    UiMeasure_Range,
};
typedef uint8_t UiMeasure;

// An extent of a node that the current round's build read from the last layout (prUiExtent).
struct UiMeasured {
    PrLayoutNode node;
    PrLayoutVec extent;
    PrUiAxisFlags axes;                  // the axes that the build depends on
    UiMeasure measure;
};

// Returns true if `extent` differs from what `m` read along the axes that it depends on.
bool extentMoved(const UiMeasured& m, PrLayoutVec extent) {
    bool x = (m.axes & PrUiAxisFlag_X) && extent.x != m.extent.x;
    bool y = (m.axes & PrUiAxisFlag_Y) && extent.y != m.extent.y;
    return x || y;
}

// A tracked build in progress: its node, the number of the round's contexts when it began, which marks those provided
// outside it, and where its own reads start in Ui::reads and Ui::nodeReads, and the tracked builds directly inside it
// in Ui::inner. Its flags say what else it read or changed that decides whether a later round may keep what it built. A
// round that keeps a node's subtree around its changed parts tracks the node as `keeping` while it builds the parts,
// which records nothing for the node.
struct UiTracking {
    PrLayoutNode node;
    uint32_t contexts;
    uint32_t reads;
    uint32_t nodes;
    uint32_t extents;
    uint32_t scrolls;
    uint32_t portals;
    uint32_t inner;
    uint32_t stamp;                 // marks the contexts and the nodes among its reads (readMark)
    const PrUiTrackType* PR_NULLABLE type;
    void* PR_NULLABLE context;
    bool pressOutside;              // it asked whether a press came outside a node of its subtree
    bool outside;                   // it changed what is outside its node: created under the overlay, or signaled
    bool disabled;                  // the node it was created under was disabled
    bool timed;                     // it read a value that changes with time while nothing else does
    bool provides;                  // it provided a context on a node that it owns
    bool keeping;
};

// A node of its subtree that a tracked build asked about: its state, or the events routed to it that change no state,
// on which a read of its events or its wheel depends too.
struct UiNodeRead {
    PrLayoutNode node;
    bool events;
};

// A scroll container of its subtree whose offset a tracked build depends on, from `low` to `high` on each axis
// (prUiScrollHolds).
struct UiScrollHold {
    PrLayoutNode node;
    PrLayoutScrollVec low;
    PrLayoutScrollVec high;
};

// A portal that a tracked build created and owns, as it created it, which a round that keeps the build creates again.
struct UiBuiltPortal {
    PrUiKey key;
    PrUiPortalDesc desc;
    PrUiFlags flags;
};

// What a tracked build of a node read from outside what it owns, kept on the node, which decides whether a later round
// can keep the node's subtree (prUiKeep): the contexts that it read from above the node, the nodes whose state it asked
// for that it does not own, and the tracked builds directly inside it, in preorder, with what their library gave.
struct UiKeepRecord {
    uint32_t round;                 // the round that built the node's own part
    uint32_t count;
    uint32_t nodeCount;
    uint32_t extentCount;
    uint32_t scrollCount;
    uint32_t portalCount;
    uint32_t innerCount;
    UiContextRead* PR_NULLABLE reads;
    UiNodeRead* PR_NULLABLE nodes;
    UiMeasured* PR_NULLABLE extents; // the extents that it read (prUiExtent), as the layout before it gave them
    UiScrollHold* PR_NULLABLE scrolls;
    UiBuiltPortal* PR_NULLABLE portals; // the portals that it owns, in the order that it created them
    PrLayoutNode* PR_NULLABLE inner;
    const PrUiTrackType* PR_NULLABLE type;
    void* PR_NULLABLE context;

    // The contexts that the builds of the whole subtree read from above the node, and the context's epoch (Ui::epoch)
    // at which the whole subtree last held, or 0, so that a round in which nothing changed but a context decides on the
    // subtree by its contexts alone.
    uint32_t subtreeCount;
    UiContextRead* PR_NULLABLE subtree;
    uint64_t held;

    bool pressOutside;
    bool outside;
    bool disabled;
    bool timed;
    bool provides;
};

// A change at a known time to a node (prUiRequestMotionAt), which the first round at or after the time sees.
struct UiMotion {
    PrLayoutNode node;
    PrClockTime time;
};

// A block of the storage of the round's contexts.
struct UiBlock {
    uint8_t* data;
    uint32_t size;
};

// Storage that a node keeps for an owner and a key (prUiState).
struct UiState {
    PrLayoutNode node;
    const void* owner;
    uint64_t key;
    uint32_t size;
    uint32_t round;                 // the round that last asked for the storage
    uint32_t next;                  // the node's next state, or kUiNone
    void* data;
    PrUiStateDestroyFn PR_NULLABLE destroy;
};

// The value of a tween (prUiTween).
struct UiTween {
    float from;
    float target;
    float value;
    PrClockTime start;              // the time the target last changed
    bool started;
};

// A composited animation that a round's build made (prUiAnimate), whose keyframes start at `first` in the keyframes of
// its round.
struct UiTrack {
    PrLayoutTrack track;
    uint32_t first;
};

// A part of a custom title bar that the current round's build declared (prUiTitleBarRegion).
struct UiTitleBarPart {
    PrLayoutNode node;
    PrAppTitleBarRegionKind kind;
};

// A queued event, whose position is in px of `viewport`. Its text starts at `textStart` in the queue's text buffer.
struct UiQueued {
    PrAppEvent event;
    PrUiViewport viewport;
    uint32_t textStart;
    PrLayoutNode target;            // the node that receives the event, or kPrLayoutNodeNone to route it by its kind
    PrApp* PR_NULLABLE retainer;    // the application that retained the event's source while it waits, or null
};

// An event whose source the context retained (prAppEventRetain), and the application that retained it.
struct UiRetained {
    PrApp* app;
    PrAppEvent event;
};

// An event routed to a node in the current round.
struct UiRouted {
    PrLayoutNode node;
    PrAppEvent event;
};

// A key a node claimed in a round (prUiKeyPressed), or captured (prUiKeyCaptured).
struct UiClaim {
    PrLayoutNode node;
    PrAppKey key;
    PrAppModifierFlags modifiers;
    bool capture;
};

// The state of one pointer button: the node that its press captured, and its drag, in px of the viewport of the press.
// A point that a drag's pointer passed, and the time of the event that moved it there.
struct UiDragSample {
    PrClockTime time;
    PrVec2 position;
};

struct UiButton {
    UiDragSample samples[kUiDragSamples];   // the latest points of the drag, from its press, as a ring
    uint32_t sampled;                       // the points that the drag has kept, which names the next slot of the ring
    PrUiViewport viewport;
    PrLayoutNode capture;
    PrLayoutNode node;              // the node that owns the drag, kept through the round that ends it
    PrLayoutNode pressed;           // the node that captured the press, kept until the next press
    PrClockTime pressTime;
    PrClockTime repeatTime;         // the time up to which repeats of the press were last counted
    PrVec2 origin;
    PrVec2 position;
    PrVec2 delta;                   // motion in the current round
    float reach;                    // the squared distance of the farthest the pointer has been from the origin
    PrAppModifierFlags modifiers;   // modifiers held at the press
    uint32_t presses;               // the presses of the sequence that the press ends, counting it
    uint32_t clicks;                // those that the system counts, wherever they were
    PrLayoutNode focus;             // the node that a finger's press focuses once it lifts, if `focuses`
    bool focuses;
    bool dragging;
    bool released;                  // true if the current round ended the drag with a release
    bool cancelled;
};

// Wheel deltas that the current round routed to a node with PrUiFlag_Wheel.
struct UiWheel {
    PrLayoutNode node;
    PrVec2 delta;
};

// The pointer on a scroll container's scrollbars (Ui::scrollbar): the container `node`, in the viewport `viewport`, and
// where on its scrollbars the pointer is, if `over`, and whether the primary button holds its thumb, if `dragging`. The
// viewport is the compositor's content that shows the container, which the compositor notes the pointer in.
struct UiScrollbarPointer {
    PrLayoutNode node;
    PrUiViewport viewport;
    PrLayoutScrollbarHit hit;
    bool over;
    bool dragging;                  // the primary button holds the thumb, whose drag the scroller runs
};

// A payload drag (prUiDragStart). A press on the source arms it, and the payload is carried once the pointer moves past
// the threshold. A drag of the system over the window carries its payload from the start.
struct UiCarry {
    PrUiPayload payload;
    float threshold;
    PrUiPayloadFlags flags;
    bool armed;
    bool carried;
    bool external;                  // true for a drag of the system, which no press of the context holds
};

// A portal (prUiPortal), kept while every round creates it. The entry holds a reference to each of its records.
struct UiPortal {
    PrUiKey key;
    PrUiPortalDesc desc;
    PrUiFlags flags;
    uint32_t round;                 // the round that last created it
    uint32_t opened;                // the round that opened it
    uint32_t order;                 // its place among the portals of that round
    PrLayoutNode root;              // the root of its own viewport, or none in the overlay
    PrLayoutNode node;
    PrVec2 extent;                  // of `node` at the last layout, in px
    PrVec2 at;                      // where `style` places `node` in its parent, in px
    PrUiDialogEdge edge;            // the edge of the overlay that `style` places `node` against, or None
    PrLayoutGroupIndex font;        // the text that `style` inherits from the owner, or 0 for the defaults
    PrLayoutGroupIndex color;
    PrLayoutStyleIndex style;       // the record of `node`, or 0 before the first round places it
    PrLayoutStyleIndex coverBase;   // the cover's record that `cover` places
    PrLayoutStyleIndex cover;       // the record of the element beneath a modal Dialog in the overlay, or 0

    // The node that had focus when the portal opened, which takes focus back when the portal closes with focus inside
    // it, or none.
    PrLayoutNode returnFocus;
};

// A drop target that a build declared, and the kind of payload it takes.
struct UiDropTarget {
    PrLayoutNode node;
    uint64_t kind;
};

// A group that the context keeps (prUiGroup), with its recipe's type, owner, hash and bytes. The entry holds a
// reference to its group and to its base.
struct UiGroupEntry {
    const void* type;
    const void* PR_NULLABLE owner;
    uint32_t hash;
    uint32_t offset;                // where the recipe's bytes start in UiGroups::bytes
    uint32_t size;
    uint32_t used;                  // the round of the last lookup that found the group
    PrLayoutGroupIndex group;
    PrLayoutGroupIndex base;
    PrLayoutGroup kind;
};

// The groups that recipes made. The context creates these groups in the tree without interning them, so this index is
// the only place where a group is found by its value.
struct UiGroups {
    HashIndex index;
    RawArray<UiGroupEntry> entries;
    RawArray<uint8_t> bytes;
};

// The number of rounds without a lookup after which a group is released.
constexpr uint32_t kUiGroupAge = 64;

// The number of lookups that the cache keeps for one slot of the preorder: the lookups that a round makes before its
// next creation.
constexpr uint32_t kUiRecordCalls = 4;

// What the record cache holds for one lookup: the part's type, owner and bytes, and its record. The entry holds a
// reference to its record and to its base.
struct UiRecordEntry {
    const void* PR_NULLABLE type;   // null if the entry holds nothing
    const void* PR_NULLABLE owner;
    uint32_t size;                  // the number of the part's bytes, which start at `offset` in UiRecordCache::bytes
    uint32_t offset;
    uint32_t capacity;              // the number of bytes reserved at `offset`
    PrLayoutStyleIndex style;
    PrLayoutStyleIndex base;
};

// The record cache: the parts that the last frame's lookups named, and the records that they returned, indexed by where
// in the round each lookup was made.
struct UiRecordCache {
    RawArray<UiRecordEntry> entries; // by slot, kUiRecordCalls to a slot, then by the lookup's place at the slot
    RawArray<uint8_t> bytes;
    uint32_t slot;                  // the slot of the round's last lookup, or kPrLayoutFrameCursorEnd
    uint32_t calls;                 // the number of lookups made at `slot` before the last
    uint32_t at;                    // the entry that prUiRecordStore fills for the last lookup, or kUiNone
};

// The function that receives the edit gestures of the controls under a node (prUiSetEditSink).
struct UiEditSink {
    PrUiEditFn PR_NULLABLE fn;
    void* PR_NULLABLE context;
};

// The owner of the storage that lib/ui itself provides on nodes (prUiProvide), and the keys of that storage.
constexpr char kUiOwner = 0;
enum : uint64_t {
    UiContextKey_EditSink = 1,
    UiStateKey_Keep = 2,
    UiStateKey_Memo = 3,
};

// The overlay's key, and the stack level that puts it above everything in flow.
constexpr uint64_t kUiOverlayKey = 0x6f7665726c6179ull;

// The values that a portal's key is mixed with to key the root of its own viewport, and the cover beneath a modal
// Dialog in the overlay.
constexpr uint64_t kUiPortalRootKey = 0x726f6f74ull;
constexpr uint64_t kUiPortalCoverKey = 0x636f766572ull;
constexpr int32_t kUiOverlayLevel = 1000;

// The greatest number of duplicate keys that a round outlines, and the width in px and the colors of an outline.
constexpr uint32_t kUiDuplicatesShown = 8;
constexpr float kUiDuplicateWidth = 2;
constexpr PrColor kUiDuplicateBorder = {1, 0.25f, 0.25f, 1};
constexpr PrColor kUiDuplicateFill = {1, 0.25f, 0.25f, 0.15f};

// A call that the build deferred until it returns (prUiDefer).
struct UiDeferred {
    PrUiDeferFn fn;
    void* PR_NULLABLE context;
};

struct Ui;

// The window that shows a portal's viewport (prUiSetRenderer). It holds the parent, kind, modality and passthrough that
// the window was opened with. A change to any of them replaces the window. It holds the portal's placement, extent and
// root as of the last frame, the swap chain and the presenter once the window has a frame to present, and the list that
// the window's frames play the viewport into. It also holds what the window last presented: the revision of the root's
// drawing (prLayoutNodeDrawingRevision), the cursor and the drop answer. The window draws again only if one of these
// changes, if the compositor scrolled, or if its last frame presented nothing. `kept` marks the windows that the
// frame's portals keep while showPortalWindows decides which to close.
struct UiPortalWindow {
    Ui* ui;
    PrUiViewport viewport;
    PrAppWindow* window;
    PrUiViewport parent;
    PrUiPortalKind kind;
    bool modal;
    bool passthrough;
    PrAppPopupPlacement placement;
    PrVec2 extent;
    PrLayoutNode root;
    PrGpuSwapChain* PR_NULLABLE swapChain;
    PrDrawPresenter* PR_NULLABLE presenter;
    PrDrawList* list;
    bool presented;
    uint64_t drawn;
    PrAppCursor cursor;
    PrAppDragOperation dropOperation;
    bool kept;
};

// A context: the data it holds for the tree's nodes, its rounds, and the input that it routes. The selection of the
// elements' text (prUiSelection), if `active`: its ends, and while a press drags it, the unit that the drag extends it
// by and the unit that the press selected, which the drag keeps whole.
struct UiSelectionState {
    PrUiViewport viewport;
    PrLayoutTextPosition anchor;
    PrLayoutTextPosition focus;
    PrLayoutTextPosition unitStart;
    PrLayoutTextPosition unitEnd;
    PrTextUnit unit;
    bool active;
    bool dragging;
};

struct Ui {
    PrLayoutTree* tree;
    PrAppWindow* PR_NULLABLE window;   // whose clipboard widgets use

    // The control that receives the clipboard's text when the pending read answers (prUiPaste). `pasteRead` is true
    // while a read is pending.
    PrLayoutNode pasteTarget;
    bool pasteRead;

    // The custom title bar's parts that the current round declared, and the regions that prUiOutput made of them.
    RawArray<UiTitleBarPart> titleBarParts;
    RawArray<PrAppTitleBarRegion> titleBarRegions;

    PrAppDisplay display;              // the display of the frame that runs, or of the last frame
    PrAppUserPreferences preferences;
    PrAppInsets safeArea;              // the window's safe area and backdrop in the frame that runs, or the last frame
    PrAppWindowBackdrop backdrop;

    // --- Nodes ---

    RawArray<UiSlot> slots;            // by slot
    RawArray<UiState> states;          // indexed by state; freed entries are listed in freeStates
    RawArray<uint32_t> freeStates;

    // The round's contexts, and the blocks of their storage, which the next round reuses.
    RawArray<UiContext> contexts;
    RawArray<UiBlock> blocks;
    uint32_t block;                 // the block that the next context's storage comes from
    uint32_t blockUsed;             // bytes used of that block

    // --- Rounds ---

    PrUiRound round;
    uint32_t roundId;               // incremented as each round begins, starting at 1
    uint32_t built;                 // the round whose tree is committed, or 0 before the first round
    bool building;
    RawArray<UiDeferred> deferred;  // the calls that the round's build deferred, in the order deferred
    bool roundDisables;             // the round has disabled a node, so its nodes resolve disabled through parents
    bool frameRequested;            // a frame is asked for (prUiRequestFrame)
    bool roundRequested;            // the round's build asked for a round in this frame (prUiRequestRound)
    bool laterRound;                // a build asked for a round in the next frame
    uint32_t roundLimit;            // prUiSetRoundLimit
    bool scrolling;                 // a smooth scroll moves with the frames' time
    bool unsettled;                 // the last frame's rounds ran out before its input and rounds were resolved
    bool tweening;
    uint32_t resetRound;            // the first round that may keep a subtree, after a change that every build reads

    // Counts the changes that a kept subtree may have read but its contexts: of a node's state, of a global value, of
    // what every build reads, of a library's values (prUiChanged), and the frames that erased nodes.
    uint64_t epoch;
    uint64_t nodesGone;             // the layout tree's count of nodes that frames erased, as of the last frame

    bool repeating;
    PrClockTime frameTime;          // when the next frame is requested for, or absent (prUiRequestFrameAt)
    PrClockTime time;
    PrClockTime timelineOrigin;     // the first frame's time, at which the timeline of the tracks is at zero

    // --- Input ---

    RawArray<UiQueued> queue;
    RawArray<char> queueText;
    uint32_t consumed;              // number of queued events routed in the running frame
    RawArray<UiRouted> routed;      // events routed in the current round, grouped by node once routing ends
    RawArray<PrAppEvent> events;    // the events of `routed`, in the same order
    bool transitioned;              // true if the current round routed a press, a release or a key press
    RawArray<UiMeasured> measured;  // the extents that the current round read, which its layout may change

    // --- Pointer ---

    bool hasPointer;
    PrUiViewport pointerViewport;   // the viewport that `pointer` is in
    PrVec2 pointer;
    PrLayoutNode hovered;           // the node under the pointer, where the hover chain starts
    PrLayoutNode lastHovered;       // the node where the previous round's hover chain started
    PrLayoutNode lastFocus;         // the focused node as of the previous round's routing
    PrLayoutNode lastDropOver;      // the drop target under the payload as of the previous round's routing
    bool lastFocusVisible;          // and whether focus was drawn
    PrAppModifierFlags modifiers;   // as the latest pointer or key event held them
    uint32_t pressRound;            // the latest round in which a button was pressed, released or cancelled

    // The function that hears the misses of what a round did not keep, and the last check of a keep that failed.
    PrUiKeepMissFn PR_NULLABLE keepMissFn;
    void* PR_NULLABLE keepMissContext;
    PrUiKeepMiss miss;
    RawArray<UiMotion> motions;
    UiButton buttons[kUiButtons];
    PrLayoutNode clicked[kUiButtons];
    bool pressedRound[kUiButtons];       // true if the button was pressed in the current round
    PrLayoutNode pressModal[kUiButtons]; // the topmost modal dialog as the button was pressed, or none
    PrRect textInput;                    // the caret of the text being edited, if hasTextInput
    bool hasTextInput;
    PrAppTextInputKind textInputKind;

    // The selection of the text that the focused node edits, and its text, as of the round that set them
    // (prUiSetTextSelection).
    uint32_t inputSelectionRound;
    PrLayoutNode inputSelectionNode;
    PrUiTextSelection inputSelection;
    RawArray<char> inputSelectionText;

    UiSelectionState selection;
    PrAppCursor cursor;
    RawArray<UiWheel> wheels;

    // What scrolls the tree's containers and gives the wheel to the nodes that take it (pr/layout_scroller.h): the
    // wheels' sequences and their latches, the keys, and the smooth scrolls. A link's node is the node that scrolls or
    // takes the wheel. `chain` holds the links of a scroll from a node outward, and `wheelEvent` the event of the wheel
    // that scrolls, which goes to each node that takes part of it.
    PrLayoutScroller* scroller;
    RawArray<PrLayoutScrollLink> chain;
    const PrAppEvent* PR_NULLABLE wheelEvent;

    // The fingers' pan (pr/app_pan.h), the links of its scrolls, from the node that the first finger touched outward,
    // and where it touched, in px of the node's viewport.
    PrAppPan* pan;
    RawArray<PrLayoutScrollLink> panChain;
    PrVec2 panPoint;

    // The compositor that each frame commits the tree to, which shows the scrollbars as their containers are active,
    // and the portals whose roots the last frame committed, by their viewports. Scratch: the scenes of a commit, their
    // offsets, where each scene's offsets and tracks (committed) start, and the portals that it no longer shows.
    PrLayoutCompositor* compositor;
    RawArray<PrUiViewport> committedPortals;
    RawArray<PrUiViewport> committingPortals;
    RawArray<PrLayoutCommitScene> commitScenes;
    RawArray<PrLayoutSceneScroll> commitScrolls;
    RawArray<uint32_t> commitScrollStarts;
    RawArray<uint32_t> commitTrackStarts;
    RawArray<uint64_t> droppedPortals;

    RawArray<PrLayoutNode> scrollables;     // the nodes that a round made scrollable, until they no longer are
    UiScrollbarPointer scrollbar;           // the scrollbar that the pointer is on, and the drag of a thumb

    UiCarry payload;
    PrLayoutNode dropOver;          // the innermost of the previous round's drop targets under the pointer
    PrLayoutNode dropped;           // the drop target in the current round, or none
    PrUiPayload droppedPayload;
    bool dropEnded;                 // the current round dropped `droppedPayload`, on a target or on none

    // The events with sources that the current round routed, which the context retained. An event's source is valid
    // only during the event, and the program reads it in the round's build, such as a drop's.
    RawArray<UiRetained> retained;
    RawArray<UiDropTarget> dropTargets;     // drop targets made by the current round's build (prUiIsDropTarget)
    RawArray<UiDropTarget> lastDropTargets; // drop targets made by the previous build; drops in this round land on them

    PrAppDragOperationFlags dragOperations; // the operations that the source of a drag of the system allows

    // A payload that may leave the window. Once the pointer that carries it leaves every viewport, the context hands it
    // to the system. It stays `exported` until the system's drag ends, so that it keeps its source if it returns to the
    // window.
    PrVec2 viewport;                // the extent of the main viewport in the latest frame, in px
    bool hasExported;
    PrUiPayload exported;

    // The exported payload whose drag ended in the current round, and what the target did with it (prUiExportEnded).
    bool exportEnded;
    PrUiPayload endedPayload;
    PrAppDragOperation endedOperation;

    // --- Composited animations ---

    RawArray<UiTrack> tracks;                   // made by the current round's build (prUiAnimate)
    RawArray<UiTrack> lastTracks;               // made by the previous round's build, or kept by its kept subtrees
    RawArray<PrLayoutKeyframe> keyframes;       // of `tracks`
    RawArray<PrLayoutKeyframe> lastKeyframes;   // of `lastTracks`
    RawArray<PrLayoutTrack> committed;          // scratch: the tracks of a commit, which point at their keyframes

    // --- Keys and focus ---

    RawArray<UiClaim> claims;          // keys claimed by the current round's build (prUiKeyPressed)
    RawArray<UiClaim> lastClaims;      // keys claimed by the previous build; key presses in this round are routed by
                                       // them
    UiClaim keyed;                     // the claim that received this round's key press; its node is none if there is
                                       // none
    bool keyedRepeat;                  // the key press of `keyed` repeats a held key
    PrLayoutNode focus;
    PrLayoutNode focusRequest;
    bool focusRequested;

    // Set if focus moved when a round ended. The next round then holds its keys back until its build has claimed the
    // keys of the node that now has focus. The keys route in the round after that.
    bool focusSettling;

    // The node that key presses start at while nothing is focused, as the current round set it, and as the previous
    // round did, which routes this round's keys. None is the root.
    PrLayoutNode keyRoot;
    PrLayoutNode lastKeyRoot;
    bool focusVisible;
    PrLayoutNode keyActivated;          // the node activated by Enter or Space
    PrLayoutNode menuRequested;         // the node asked for a context menu (prUiMenuRequested)
    PrUiMenuRequest menuRequest;
    RawArray<PrLayoutNode> activations; // nodes activated in this round, which prUiActivate marked in the previous
                                        // round
    RawArray<PrLayoutNode> nextActivations;

    // --- Records ---

    UiGroups groups;
    UiRecordCache records;

    // --- Keeping ---

    // The tracked builds in progress, innermost last, and the contexts that they read from outside themselves, each
    // once for each build. Lookups record reads, so these change under a const context.
    mutable RawArray<UiTracking> tracking;
    mutable RawArray<UiContextRead> reads;
    mutable RawArray<UiNodeRead> nodeReads;
    RawArray<UiMeasured> extentReads;
    RawArray<UiScrollHold> scrollHolds;
    RawArray<UiBuiltPortal> builtPortals;
    RawArray<UiContextRead> subtreeReads;  // scratch: gatherSubtreeReads
    RawArray<PrLayoutNode> inner;
    RawArray<PrLayoutNode> parts;   // scratch: the changed parts of the subtrees that prUiKeep keeps, as a stack
    uint32_t trackStamp;

    // --- Overlay ---

    PrLayoutStyleIndex overlayStyle; // the overlay's record, or 0 before a round first asks for the overlay
    PrLayoutNode overlay;
    uint32_t overlayRound;           // the round that created `overlay`

    // --- Portals ---

    // The portals of the committed tree and of the round being built, in the order of their last round. While `hosted`,
    // each portal shows in a viewport of its own, laid out in `portalExtent`, whose root has `portalRootStyle`. The
    // viewport shows in a window of `portalWindows`, which lists each portal's window after its parent's, and which
    // presents with `portalRenderer` and `portalDisplay`. The portals are hosted if the context's window belongs to a
    // Desktop application.
    RawArray<UiPortal> portals;
    uint32_t portalOrder;           // the number of portals that the round being built has created
    bool hosted;
    PrDrawRenderer* PR_NULLABLE portalRenderer;
    PrDrawDisplay* PR_NULLABLE portalDisplay;
    uint32_t portalScrolls;         // the compositor's count of scrolls when the portals' windows last drew

    // The extent, in px, of the work area of `workDisplay`, the display that showed the context's window at the last
    // frame that laid out the portals, or kPrAppDisplayNone if none is known. A frame enumerates the displays only when
    // the window moves to another display or the frame's display changes.
    PrAppDisplayId workDisplay;
    PrVec2 workExtent;

    RawArray<UiPortalWindow*> portalWindows;
    PrLayoutStyleIndex portalRootStyle;
    PrVec2 portalExtent;
    RawArray<PrLayoutRoot> roots;    // the portals' roots in the round's layout
    RawArray<UiSemantic> semantics;  // by slot
};

// Returns the entry for the slot of `node`. If the entry belonged to another node, it is reset for `node`.
UiSlot& slotOf(Ui* ui, PrLayoutNode node) {
    uint32_t slot = prLayoutNodeSlot(node);
    while (ui->slots.count <= slot)
        ui->slots.emplace() = UiSlot{.state = kUiNone};
    UiSlot& s = ui->slots.data[slot];
    if (s.node != node) {
        // The slot's previous node was erased. Its states stay listed until they are freed, because no round asks for
        // them.
        uint32_t state = s.state;
        s = UiSlot{.node = node, .state = state};
    }
    return s;
}

// Returns the entry for the slot of `node` if it belongs to the node, or null.
const UiSlot* PR_NULLABLE findSlot(const Ui* ui, PrLayoutNode node) {
    if (node == kPrLayoutNodeNone)
        return nullptr;
    uint32_t slot = prLayoutNodeSlot(node);
    if (slot >= ui->slots.count || ui->slots.data[slot].node != node)
        return nullptr;
    return &ui->slots.data[slot];
}

// Returns the flags set on `node` by the round that built the committed tree, during a build as after it. Routing and
// focus steps read these flags.
PrUiFlags builtFlags(const Ui* ui, PrLayoutNode node) {
    const UiSlot* s = findSlot(ui, node);
    if (s == nullptr)
        return 0;
    if (s->flagsRound == ui->built)
        return s->flags;
    return s->replacedRound == ui->built ? s->replacedFlags : PrUiFlags(0);
}

// Notes the flags of `s` as those that the current round replaces, unless the round has set them already.
void replaceFlags(Ui* ui, UiSlot& s) {
    if (s.flagsRound == ui->roundId)
        return;
    s.replacedFlags = s.flags;
    s.replacedRound = s.flagsRound;
    s.flagsRound = ui->roundId;
}

// Returns true if the node has `flag` and is not disabled, according to the flags of the committed tree.
bool takes(const Ui* ui, PrLayoutNode node, PrUiFlags flag) {
    PrUiFlags flags = builtFlags(ui, node);
    return (flags & flag) != 0 && (flags & PrUiFlag_Disabled) == 0;
}

// Returns true if `node`, which the current round created, or a node it was created under is disabled. The answer is
// kept on the node for the round, so a subtree resolves each of its nodes once.
bool disabledWithin(Ui* ui, PrLayoutNode node) {
    if (!ui->roundDisables || node == kPrLayoutNodeNone)
        return false;
    UiSlot& s = slotOf(ui, node);
    if (s.disabledRound == ui->roundId)
        return s.disabled;
    bool own = s.flagsRound == ui->roundId && (s.flags & PrUiFlag_Disabled) != 0;
    bool disabled = own || disabledWithin(ui, prLayoutTreeFrameParent(ui->tree, node));
    UiSlot& resolved = slotOf(ui, node);
    resolved.disabledRound = ui->roundId;
    resolved.disabled = disabled;
    return disabled;
}

// Returns the node that `node` takes contexts from after its own: the node it was created under, or for a portal's node
// that the round created, the portal's owner, so that the content of a menu or a dialog sees the contexts of what it
// floats from.
PrLayoutNode contextParent(const Ui* ui, PrLayoutNode node) {
    const UiSlot* s = findSlot(ui, node);
    bool owned = s != nullptr && s->ownerRound == ui->roundId && s->owner != kPrLayoutNodeNone;
    return owned ? s->owner : prLayoutTreeFrameParent(ui->tree, node);
}

// Returns `size` bytes of zeroed storage, aligned to 16, that stay in place until the round ends.
void* allocContext(Ui* ui, uint32_t size) {
    constexpr uint32_t kBlockSize = 4096;
    size = alignUp(size, 16);
    while (ui->block < ui->blocks.count && ui->blockUsed + size > ui->blocks.data[ui->block].size) {
        ++ui->block;
        ui->blockUsed = 0;
    }
    if (ui->block == ui->blocks.count) {
        uint32_t blockSize = size > kBlockSize ? size : kBlockSize;
        ui->blocks.push(UiBlock{.data = static_cast<uint8_t*>(prMemoryAlloc(blockSize)), .size = blockSize});
        ui->blockUsed = 0;
    }
    uint8_t* data = ui->blocks.data[ui->block].data + ui->blockUsed;
    ui->blockUsed += size;
    prMemZero(data, size);
    return data;
}

PrLayoutNode parentOf(const Ui* ui, PrLayoutNode node) {
    return prLayoutNodeIsValid(ui->tree, node) ? prLayoutNodeParent(ui->tree, node) : kPrLayoutNodeNone;
}

// Returns the viewport that shows `node` (prUiNodeViewport).
PrUiViewport nodeViewportOf(const Ui* ui, PrLayoutNode node) {
    PrLayoutNode top = node;
    for (PrLayoutNode at = node; at != kPrLayoutNodeNone; at = parentOf(ui, at))
        top = at;
    for (uint32_t i = 0; i < ui->portals.count; ++i) {
        const UiPortal& s = ui->portals.data[i];
        if (s.root != kPrLayoutNodeNone && s.root == top)
            return s.key;
    }
    return kPrUiViewportMain;
}

// Returns the root of the viewport's nodes, or none if the viewport has none.
PrLayoutNode viewportRoot(const Ui* ui, PrUiViewport viewport) {
    if (viewport == kPrUiViewportMain)
        return prLayoutTreeRoot(ui->tree);
    for (const UiPortal& s : ui->portals) {
        if (s.key == viewport)
            return s.root;
    }
    return kPrLayoutNodeNone;
}

// Returns the node that a press on `node` passes to next: for the node of a portal of the committed tree that has an
// owner, the owner, and otherwise its parent.
PrLayoutNode ownerOrParent(const Ui* ui, PrLayoutNode node) {
    const UiSlot* s = findSlot(ui, node);
    bool owned = s != nullptr && s->ownerRound == ui->built && s->owner != kPrLayoutNodeNone;
    return owned && prLayoutNodeIsValid(ui->tree, s->owner) ? s->owner : parentOf(ui, node);
}

// Returns true if `node` is `ancestor` or one of its descendants in the committed tree.
bool within(const Ui* ui, PrLayoutNode node, PrLayoutNode ancestor) {
    for (PrLayoutNode at = node; at != kPrLayoutNodeNone; at = parentOf(ui, at)) {
        if (at == ancestor)
            return true;
    }
    return false;
}

// Returns true if `node` is `ancestor`, or is within it through parents and the owners of portals (ownerOrParent).
bool owned(const Ui* ui, PrLayoutNode node, PrLayoutNode ancestor) {
    for (PrLayoutNode at = node; at != kPrLayoutNodeNone; at = ownerOrParent(ui, at)) {
        if (at == ancestor)
            return true;
    }
    return false;
}

// Returns true if a tracked build of the current round or of the round before it made or kept the node of `s`, so that
// the build owns the nodes under it that no tracked build inside it owns.
bool tracked(const Ui* ui, const UiSlot& s) {
    return s.trackRound != 0 && (s.trackRound == ui->roundId || s.trackRound == ui->built);
}

PrLayoutNode buildParent(const Ui* ui, PrLayoutNode node);

// Returns the node above `node` that owns it, in the open frame if `inFrame` is true, as when a build changes a node
// that it just created, or in the committed tree: its parent, or a portal's owner.
PrLayoutNode changeParent(const Ui* ui, PrLayoutNode node, bool inFrame) {
    return inFrame ? buildParent(ui, node) : ownerOrParent(ui, node);
}

// Records a change to the state of `node` that the build of `round` and later rounds see, as a query about the node
// answers it, so that no round before the change keeps what a build that asked about the node made.
void markState(Ui* ui, PrLayoutNode node, uint32_t round) {
    if (node == kPrLayoutNodeNone || !prLayoutNodeIsValid(ui->tree, node))
        return;
    UiSlot& s = slotOf(ui, node);
    if (s.stateRound < round) {
        s.stateRound = round;
        ++ui->epoch;
    }
}

// Records a change that the queries of the node and of every node above it answer, as input routed to the node does,
// which a node above it takes as its claim or its wheel, or asks whether it reached a node within
// (prUiActivatedWithin). The chain goes on from a portal to its owner.
void markChain(Ui* ui, PrLayoutNode node, uint32_t round) {
    for (PrLayoutNode at = node; at != kPrLayoutNodeNone; at = ownerOrParent(ui, at))
        markState(ui, at, round);
}

// Records a change to `node` that no query answers, which its library asked for (prUiRequestMotion and the like), on
// the node and on the innermost tracked node at or above it, whose build owns it, so that no round before the change
// keeps what that build made. The walk is in the open frame if `inFrame` is true, as when a build changes a node that
// it just created.
void touchNode(Ui* ui, PrLayoutNode node, uint32_t round, bool inFrame = false) {
    if (node == kPrLayoutNodeNone || !prLayoutNodeIsValid(ui->tree, node))
        return;
    markState(ui, node, round);
    for (PrLayoutNode at = node; at != kPrLayoutNodeNone; at = changeParent(ui, at, inFrame)) {
        UiSlot* s = const_cast<UiSlot*>(findSlot(ui, at));
        if (s != nullptr && tracked(ui, *s)) {
            if (s->changeRound < round)
                s->changeRound = round;
            return;
        }
    }
}

// Returns the innermost node, starting at `node` and walking up its ancestors, that has `flag` and is not disabled, or
// none.
PrLayoutNode innermost(const Ui* ui, PrLayoutNode node, PrUiFlags flag) {
    for (PrLayoutNode at = node; at != kPrLayoutNodeNone; at = parentOf(ui, at)) {
        if (takes(ui, at, flag))
            return at;
    }
    return kPrLayoutNodeNone;
}

// Asks for a context menu at `anchor`, in px of `viewport`, of the nearest node around `node` that offers one, if one
// does (prUiMenuRequested). Returns true if one does.
bool requestMenu(Ui* ui, PrLayoutNode node, PrUiViewport viewport, PrRect anchor) {
    PrLayoutNode offers = innermost(ui, node, PrUiFlag_ContextMenu);
    if (offers == kPrLayoutNodeNone)
        return false;
    ui->menuRequested = offers;
    ui->menuRequest = PrUiMenuRequest{.viewport = viewport, .anchor = anchor};
    return true;
}

// Returns true if `node` is that of a portal.
bool isPortal(const Ui* ui, PrLayoutNode node) {
    for (uint32_t i = 0; i < ui->portals.count; ++i) {
        if (ui->portals.data[i].node == node)
            return true;
    }
    return false;
}

// Returns the next node after `node` whose key claims a key press can reach: its parent, or a portal's owner, as a key
// that a submenu does not claim reaches the menu that it opened from, or none at a modal Dialog, which keeps key
// presses inside it from reaching the nodes beneath it.
PrLayoutNode keyParentOf(const Ui* ui, PrLayoutNode node) {
    for (uint32_t i = 0; i < ui->portals.count; ++i) {
        const UiPortal& s = ui->portals.data[i];
        if (s.node == node && s.desc.kind == PrUiPortalKind_Dialog && s.desc.modal)
            return kPrLayoutNodeNone;
    }
    return ownerOrParent(ui, node);
}

// Returns the portal whose own viewport is `viewport`, or null.
const UiPortal* PR_NULLABLE hostedPortal(const Ui* ui, PrUiViewport viewport) {
    if (viewport == kPrUiViewportMain)
        return nullptr;
    for (uint32_t i = 0; i < ui->portals.count; ++i) {
        const UiPortal& s = ui->portals.data[i];
        if (s.key == viewport && s.root != kPrLayoutNodeNone)
            return &s;
    }
    return nullptr;
}

// Returns the index in the context's portal windows of the window of `viewport`, or kArrayMissing.
uint32_t portalWindowIndex(const Ui* ui, PrUiViewport viewport) {
    for (uint32_t i = 0; i < ui->portalWindows.count; ++i) {
        if (ui->portalWindows.data[i]->viewport == viewport)
            return i;
    }
    return kArrayMissing;
}

// Returns the window that shows `viewport`, or null if none does.
PrAppWindow* PR_NULLABLE viewportWindow(const Ui* ui, PrUiViewport viewport) {
    if (viewport == kPrUiViewportMain)
        return ui->window;
    uint32_t index = portalWindowIndex(ui, viewport);
    return index != kArrayMissing ? ui->portalWindows.data[index]->window : nullptr;
}

// Writes `point`, in px of viewport `from`, to `out` in px of viewport `to`, through the display that their windows are
// on, and returns true. Returns false if a viewport has no window, or the platform does not report positions.
bool mapPoint(const Ui* ui, PrUiViewport from, PrUiViewport to, PrVec2 point, PrVec2* out) {
    if (from == to) {
        *out = point;
        return true;
    }
    PrAppWindow* source = viewportWindow(ui, from);
    PrAppWindow* target = viewportWindow(ui, to);
    PrAppDisplayPosition at{};
    return source != nullptr && target != nullptr && prAppWindowPointToDisplay(source, point, &at) &&
        prAppWindowPointFromDisplay(target, &at, out);
}

// Returns true if `point` lies inside a viewport of `extent`.
bool insideViewport(PrVec2 point, PrVec2 extent) {
    return point.x >= 0 && point.y >= 0 && point.x < extent.x && point.y < extent.y;
}

// The px that the apex of a pointer's path toward a target moves back from where the pointer left (prUiPointerAims), so
// that the point where it left lies within the path, and a pointer that wavers there stays on it.
constexpr float kAimSlack = 4;

// What the pointer's travel from a node toward a target keeps (prUiPointerAims), under the node from which it travels:
// where the pointer was last over the node and where it was in the latest round that asked, both in px of the target's
// viewport, when it last moved, and whether the travel can go on, which it can from the time the pointer leaves the
// node until it arrives, rests or strays.
struct UiAim {
    PrVec2 exit;
    PrVec2 last;
    PrClockTime movedAt;
    bool armed;
};

// The owner of the state that keeps a pointer's travel (UiAim).
constexpr char kUiAimOwner = 0;

// Returns the cross product of `b - a` and `c - a`, positive if `c` lies to one side of the line from `a` to `b`,
// negative if it lies to the other, and zero on the line.
float cross(PrVec2 a, PrVec2 b, PrVec2 c) {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

// Returns true if `point` lies within the triangle from `apex` to the edge of `rect` that faces it, with the apex moved
// back from the rectangle by kAimSlack.
bool headsFor(PrVec2 point, PrVec2 apex, PrRect rect) {
    PrVec2 a{};
    PrVec2 b{};
    if (apex.x <= rect.left) {
        a = {rect.left, rect.top};
        b = {rect.left, rect.bottom};
        apex.x -= kAimSlack;
    } else if (apex.x >= rect.right) {
        a = {rect.right, rect.top};
        b = {rect.right, rect.bottom};
        apex.x += kAimSlack;
    } else if (apex.y <= rect.top) {
        a = {rect.left, rect.top};
        b = {rect.right, rect.top};
        apex.y -= kAimSlack;
    } else {
        a = {rect.left, rect.bottom};
        b = {rect.right, rect.bottom};
        apex.y += kAimSlack;
    }
    float ab = cross(apex, a, point);
    float bc = cross(a, b, point);
    float ca = cross(b, apex, point);
    return (ab >= 0 && bc >= 0 && ca >= 0) || (ab <= 0 && bc <= 0 && ca <= 0);
}

// Finds the topmost viewport that shows `point`, in px of `from`, which a portal that lets the pointer through does
// not. Writes it to `viewport` and the point in its px to `local`, and returns true, or returns false if no viewport
// shows the point.
bool viewportAt(const Ui* ui, PrUiViewport from, PrVec2 point, PrUiViewport* viewport, PrVec2* local) {
    PrVec2 at{};
    for (uint32_t i = ui->portals.count; i-- > 0;) {
        const UiPortal& s = ui->portals.data[i];
        if (s.root == kPrLayoutNodeNone || (s.flags & (PrUiFlag_Transparent | PrUiFlag_SubtreeTransparent)) != 0)
            continue;
        if (mapPoint(ui, from, s.key, point, &at) && insideViewport(at, s.extent)) {
            *viewport = s.key;
            *local = at;
            return true;
        }
    }
    if (mapPoint(ui, from, kPrUiViewportMain, point, &at) && insideViewport(at, ui->viewport)) {
        *viewport = kPrUiViewportMain;
        *local = at;
        return true;
    }
    return false;
}

// Returns the node under `point`, in px of `viewport`, using the paint order of the committed tree. The result is the
// topmost node that lets the pointer through neither itself nor through an ancestor.
PrLayoutNode hitAt(const Ui* ui, PrUiViewport viewport, PrVec2 point) {
    if (ui->built == 0 || prLayoutTreeRoot(ui->tree) == kPrLayoutNodeNone)
        return kPrLayoutNodeNone;
    PrLayoutNode hits[kUiHitCapacity];
    uint32_t count = 0;
    if (viewport == kPrUiViewportMain) {
        count = prLayoutTreeHitTest(ui->tree, prLayoutVecFromPx(point), hits, kUiHitCapacity);
    } else if (const UiPortal* s = hostedPortal(ui, viewport)) {
        count = prLayoutNodeHitTest(ui->tree, s->root, prLayoutVecFromPx(point), hits, kUiHitCapacity);
    }
    if (count > kUiHitCapacity)
        count = kUiHitCapacity;
    for (uint32_t i = 0; i < count; ++i) {
        PrLayoutNode node = hits[i];
        if ((builtFlags(ui, node) & PrUiFlag_Transparent) != 0)
            continue;
        bool through = false;
        for (PrLayoutNode at = node; at != kPrLayoutNodeNone && !through; at = parentOf(ui, at))
            through = (builtFlags(ui, at) & PrUiFlag_SubtreeTransparent) != 0;
        if (!through)
            return node;
    }
    return kPrLayoutNodeNone;
}

// Stamps the current round on the hover chain, from the node under the pointer up to the root. A move of the pointer to
// another node changes the chain that it left and the one that it reached, as a carried payload's move to another drop
// target does. What changes with time while the pointer rests reaches its node by the query that reads the time
// (prUiHoverMilliseconds).
void stampHover(Ui* ui) {
    // The nodes that the chain reached change, and then those that it left, which the last round stamped and this one
    // does not.
    for (PrLayoutNode at = ui->hovered; at != kPrLayoutNodeNone; at = parentOf(ui, at)) {
        UiSlot& s = slotOf(ui, at);
        bool reached = s.hoverRound + 1 != ui->roundId;
        if (reached) {
            s.hoverSince = ui->time;
            s.enterRound = ui->roundId;
        }
        s.hoverRound = ui->roundId;
        if (reached)
            markState(ui, at, ui->roundId);
    }
    for (PrLayoutNode at = ui->lastHovered; at != kPrLayoutNodeNone; at = parentOf(ui, at)) {
        const UiSlot* s = findSlot(ui, at);
        if (s == nullptr || s->hoverRound == ui->roundId)
            break;
        markState(ui, at, ui->roundId);
    }
    ui->lastHovered = ui->hovered;
    if (ui->lastDropOver != ui->dropOver) {
        markState(ui, ui->lastDropOver, ui->roundId);
        markState(ui, ui->dropOver, ui->roundId);
        ui->lastDropOver = ui->dropOver;
    }
}

// Stamps the current round on the focus chain, the nodes that the focused node's key presses reach (keyParentOf). A
// change of focus changes the chain that focus left and the one that it reached. What changes while focus holds reaches
// its node by itself: the input routed to it, and a caret's blink (prUiRequestMotionAt).
void stampFocus(Ui* ui) {
    // As for hover, the nodes that the chain reached and those that it left change, and so do the node that focus left
    // and the one that it reached, which a query of focus on the node itself answers (prUiIsFocused).
    for (PrLayoutNode at = ui->focus; at != kPrLayoutNodeNone; at = keyParentOf(ui, at)) {
        UiSlot& s = slotOf(ui, at);
        bool reached = s.focusRound + 1 != ui->roundId;
        s.focusRound = ui->roundId;
        if (reached)
            markState(ui, at, ui->roundId);
    }
    for (PrLayoutNode at = ui->lastFocus; at != kPrLayoutNodeNone; at = keyParentOf(ui, at)) {
        const UiSlot* s = findSlot(ui, at);
        if (s == nullptr || s->focusRound == ui->roundId)
            break;
        markState(ui, at, ui->roundId);
    }
    if (ui->lastFocus != ui->focus) {
        markState(ui, ui->lastFocus, ui->roundId);
        markState(ui, ui->focus, ui->roundId);
    }
    ui->lastFocus = ui->focus;
}

void deliver(Ui* ui, PrLayoutNode node, const PrAppEvent& event) {
    if (node != kPrLayoutNodeNone) {
        ui->routed.push(UiRouted{node, event});
        markChain(ui, node, ui->roundId);
    }
}

// Routes an event to `node` that only the node's own events answer, and changes no state of the node or of the nodes
// above it: a move of the pointer that nothing holds, whose hover comes and goes with the hover chain (stampHover), or
// a wheel that the node took part of, whose scroll moves no build.
void deliverEvents(Ui* ui, PrLayoutNode node, const PrAppEvent& event) {
    if (node == kPrLayoutNodeNone || !prLayoutNodeIsValid(ui->tree, node))
        return;
    ui->routed.push(UiRouted{node, event});
    UiSlot& s = slotOf(ui, node);
    if (s.eventsRound < ui->roundId) {
        s.eventsRound = ui->roundId;
        ++ui->epoch;
    }
}

// Returns true if an event of `kind` goes to the focus: a key, text, or a change of a composition.
bool isKeyboard(PrAppEventKind kind) {
    return kind == PrAppEventKind_KeyDown || kind == PrAppEventKind_KeyUp || kind == PrAppEventKind_Text ||
        kind == PrAppEventKind_Paste || kind == PrAppEventKind_CompositionUpdate ||
        kind == PrAppEventKind_CompositionEnd;
}

// Returns true if an event of this kind changes the answers to a round's queries, so that a second such event in the
// same round would be lost.
bool isTransition(PrAppEventKind kind) {
    return kind == PrAppEventKind_PointerDown || kind == PrAppEventKind_PointerUp ||
        kind == PrAppEventKind_PointerCancel || kind == PrAppEventKind_KeyDown || kind == PrAppEventKind_Drop;
}

// Returns true if an event of `kind` is part of a pointer's press, or a move.
bool isPress(PrAppEventKind kind) {
    return kind == PrAppEventKind_PointerDown || kind == PrAppEventKind_PointerMove ||
        kind == PrAppEventKind_PointerUp || kind == PrAppEventKind_PointerCancel;
}

// Keeps the point that the pointer of `b`'s drag passed at `time`, unless the event that moved it there has no time.
void sampleDrag(UiButton& b, PrClockTime time, PrVec2 position) {
    if (prClockTimeIsNone(time))
        return;
    b.samples[b.sampled % kUiDragSamples] = UiDragSample{.time = time, .position = position};
    ++b.sampled;
}

// Returns the velocity of `b`'s drag, in px per millisecond, from its earliest point within kUiVelocitySpan of its
// latest to its latest, or zero if no earlier point is that recent, as a pointer that rested has none.
PrVec2 dragVelocity(const UiButton& b) {
    if (b.sampled == 0)
        return PrVec2{};
    const UiDragSample& latest = b.samples[(b.sampled - 1) % kUiDragSamples];
    const UiDragSample* earliest = &latest;
    uint32_t kept = b.sampled < kUiDragSamples ? b.sampled : kUiDragSamples;
    for (uint32_t i = 1; i < kept; ++i) {
        const UiDragSample& sample = b.samples[(b.sampled - 1 - i) % kUiDragSamples];
        if (prClockTimeSince(latest.time, sample.time) > kUiVelocitySpan)
            break;
        earliest = &sample;
    }
    double elapsed = prClockTimeSince(latest.time, earliest->time);
    if (elapsed <= 0)
        return PrVec2{};
    return (latest.position - earliest->position) * float(1 / elapsed);
}

// Moves the drag of `b` to `position`, by an event at `time`.
void moveDrag(UiButton& b, PrClockTime time, PrVec2 position) {
    sampleDrag(b, time, position);
    b.delta = b.delta + position - b.position;
    b.position = position;
    float dx = position.x - b.origin.x;
    float dy = position.y - b.origin.y;
    if (dx * dx + dy * dy > b.reach)
        b.reach = dx * dx + dy * dy;
}

// Ends the drag of `b`, by a release or a cancellation.
void endDrag(UiButton& b, bool released) {
    if (!b.dragging)
        return;
    b.dragging = false;
    b.released = released;
    b.cancelled = !released;
}

// Starts carrying an armed payload once the primary drag has gone past its threshold.
void carry(Ui* ui) {
    UiCarry& p = ui->payload;
    const UiButton& b = ui->buttons[0];
    if (!p.armed || p.carried || !b.dragging)
        return;
    if (b.reach >= p.threshold * p.threshold)
        p.carried = true;
}

// Returns the innermost node, starting at `node` and walking up its ancestors, that was a drop target for the payload's
// kind in the previous round and is not the payload's source. Returns none if there is no such node.
PrLayoutNode dropTargetOf(const Ui* ui, PrLayoutNode node) {
    for (PrLayoutNode at = node; at != kPrLayoutNodeNone; at = parentOf(ui, at)) {
        if (at == ui->payload.payload.source)
            continue;
        for (uint32_t i = 0; i < ui->lastDropTargets.count; ++i) {
            const UiDropTarget& target = ui->lastDropTargets.data[i];
            if (target.node == at && target.kind == ui->payload.payload.kind)
                return at;
        }
    }
    return kPrLayoutNodeNone;
}

// Carries the payload of a drag of the system over the window: a payload from a window of this application, or the
// system's content. A payload that returns to the window it left keeps its source.
void carryExternal(Ui* ui, const PrAppDragEvent& drag) {
    ui->dragOperations = drag.operations;
    PrUiPayload payload{.kind = kPrUiPayloadKindSystem, .source = kPrLayoutNodeNone};
    if ((drag.forms & PrAppDataFormFlag_Payload) != 0) {
        payload.kind = drag.payload.kind;
        payload.value = drag.payload.value;
        const PrUiPayload& left = ui->exported;
        if (drag.fromThisWindow && ui->hasExported && left.kind == payload.kind && left.value == payload.value)
            payload.source = left.source;
    } else {
        payload.forms = drag.forms;
        payload.drop = drag.drop;
    }
    ui->payload = UiCarry{.payload = payload, .armed = true, .carried = true, .external = true};
}

// Hands a payload that left the window to the system, which carries it from here on to the window under the pointer.
void handOff(Ui* ui) {
    const PrUiPayload& payload = ui->payload.payload;
    ui->exported = payload;
    ui->hasExported = true;
    PrAppDragDesc desc{
        .content = {.forms = PrAppDataFormFlag_Payload, .payload = {.kind = payload.kind, .value = payload.value}},
        .operations = PrAppDragOperationFlag_Move,
    };
    prAppWindowDragStart(ui->window, &desc);
    ui->payload = UiCarry{};
}

// Returns the operation that answers a drag of the system over a drop target. A payload moves, and the system's content
// is copied. If the source does not allow that operation, the answer is the first operation that the source allows.
PrAppDragOperation dropOperationOf(const Ui* ui) {
    if (!ui->payload.external || ui->dropOver == kPrLayoutNodeNone)
        return PrAppDragOperation_None;
    PrAppDragOperation wanted =
        ui->payload.payload.kind == kPrUiPayloadKindSystem ? PrAppDragOperation_Copy : PrAppDragOperation_Move;
    if ((ui->dragOperations & (1u << wanted)) != 0)
        return wanted;
    for (PrAppDragOperation operation = PrAppDragOperation_Copy; operation <= PrAppDragOperation_Link; ++operation) {
        if ((ui->dragOperations & (1u << operation)) != 0)
            return operation;
    }
    return PrAppDragOperation_None;
}

// Returns where a wheel of `phase` falls in its sequence (PrLayoutWheelPhase).
PrLayoutWheelPhase wheelPhaseOf(PrAppScrollPhase phase) {
    switch (phase) {
        case PrAppScrollPhase_Begin: return PrLayoutWheelPhase_Begin;
        case PrAppScrollPhase_None: return PrLayoutWheelPhase_Unknown;
        default: return PrLayoutWheelPhase_Continue;
    }
}

// Describes a link of the ui's scrolls (PrLayoutScrollerHost::describe): a node that takes the wheel along the axes of
// its flags, which passes the other axes on, or a scroll container.
bool describeLink(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollLinkInfo* out) {
    Ui* ui = static_cast<Ui*>(context);
    PrLayoutNode node = link.node;
    if (!prLayoutNodeIsValid(ui->tree, node))
        return false;
    bool wheelX = takes(ui, node, PrUiFlag_WheelX);
    bool wheelY = takes(ui, node, PrUiFlag_WheelY);
    if (wheelX || wheelY) {
        PrLayoutScrollFlags axes = PrLayoutScrollFlags((wheelX ? PrLayoutScrollFlag_X : 0) |
            (wheelY ? PrLayoutScrollFlag_Y : 0));
        *out = PrLayoutScrollLinkInfo{
            .kind = PrLayoutScrollLinkKind_Taker,
            .userAxes = axes,
            .chainAxes = PrLayoutScrollFlags(~axes & (PrLayoutScrollFlag_X | PrLayoutScrollFlag_Y)),
        };
        return true;
    }
    // A program scrolls any scroll container. The user's chains hold only those that the user may scroll (chainFrom).
    PrLayoutScrollInfo info{};
    if (!prLayoutNodeScrollInfo(ui->tree, node, &info) || !info.scrollContainer)
        return false;
    *out = PrLayoutScrollLinkInfo{
        .kind = PrLayoutScrollLinkKind_Container,
        .userAxes = info.userAxes,
        .chainAxes = info.chainAxes,
        .offset = info.offset,
        .range = info.range,
        .port = info.portExtent,
    };
    return true;
}

// Moves a scroll container of the ui's scrolls, and asks for the frame that shows it.
void moveLink(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollVec offset) {
    Ui* ui = static_cast<Ui*>(context);
    if (!prLayoutNodeIsValid(ui->tree, link.node))
        return;
    prLayoutNodeSetScroll(ui->tree, link.node, offset);
    ui->frameRequested = true;
}

// Gives a node that takes the wheel what it takes of a wheel, which its query reads in the round (prUiWheel). It takes
// all of it.
PrLayoutVec takeLink(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutVec delta) {
    Ui* ui = static_cast<Ui*>(context);
    PrVec2 took = prLayoutVecToPx(delta);
    for (uint32_t i = 0; i < ui->wheels.count; ++i) {
        if (ui->wheels.data[i].node == link.node) {
            ui->wheels.data[i].delta.x += took.x;
            ui->wheels.data[i].delta.y += took.y;
            return delta;
        }
    }
    ui->wheels.push(UiWheel{link.node, took});
    return delta;
}

// Gives the wheel's event to each node that took part of it, whose events and wheel alone answer it.
void tookLink(void* PR_NULLABLE context, PrLayoutScrollLink link) {
    Ui* ui = static_cast<Ui*>(context);
    if (ui->wheelEvent != nullptr)
        deliverEvents(ui, link.node, *ui->wheelEvent);
}

// Sets the ui's chain to the links of a scroll from `node` outward: the nodes that take the wheel and the scroll
// containers that the user may scroll.
void chainFrom(Ui* ui, PrLayoutNode node) {
    ui->chain.clear();
    for (PrLayoutNode at = node; at != kPrLayoutNodeNone; at = parentOf(ui, at)) {
        if (takes(ui, at, PrUiFlag_WheelX) || takes(ui, at, PrUiFlag_WheelY) || takes(ui, at, PrUiFlag_Scrollable))
            ui->chain.push(PrLayoutScrollLink{.node = at});
    }
}

// Gives the wheel deltas, in px, to the scroll containers and wheel nodes of `chain`, as the scroller does
// (prLayoutScrollerWheel). A wheel that turns by notches scrolls smoothly, from where the container is heading, so that
// notches in quick succession add up. A trackpad's, which the system smooths itself, moves at once. Returns true if any
// moved.
bool scroll(Ui* ui, const RawArray<PrLayoutScrollLink>& chain, PrVec2 delta, const PrAppEvent& event) {
    bool smooth = event.scroll.unit == PrAppScrollUnit_Line && !ui->preferences.reducedMotion;
    ui->wheelEvent = &event;
    PrLayoutScrolled scrolled = prLayoutScrollerWheel(ui->scroller, chain.data, chain.count,
        prLayoutVecFromPx(event.scroll.position), prLayoutVecFromPx(delta), wheelPhaseOf(event.scroll.phase),
        smooth ? PrLayoutScrollerFlag_Smooth : 0, event.time);
    ui->wheelEvent = nullptr;
    return scrolled.moved;
}

// Returns the node after `node` in the preorder of the committed tree, within the subtree of `scope`, wrapping to
// `scope`. If `reverse` is true, returns the previous node instead.
PrLayoutNode stepPreorder(const Ui* ui, PrLayoutNode node, PrLayoutNode scope, bool reverse) {
    PrLayoutTree* tree = ui->tree;
    if (!reverse) {
        PrLayoutNode child = prLayoutNodeFirstChild(tree, node);
        if (child != kPrLayoutNodeNone)
            return child;
        for (PrLayoutNode at = node; at != scope; at = prLayoutNodeParent(tree, at)) {
            PrLayoutNode next = prLayoutNodeNextSibling(tree, at);
            if (next != kPrLayoutNodeNone)
                return next;
        }
        return scope;
    }
    if (node == scope) {
        PrLayoutNode last = scope;
        for (PrLayoutNode child = prLayoutNodeLastChild(tree, last); child != kPrLayoutNodeNone;
                child = prLayoutNodeLastChild(tree, last))
            last = child;
        return last;
    }
    PrLayoutNode previous = prLayoutNodePreviousSibling(tree, node);
    if (previous == kPrLayoutNodeNone)
        return prLayoutNodeParent(tree, node);
    for (PrLayoutNode child = prLayoutNodeLastChild(tree, previous); child != kPrLayoutNodeNone;
            child = prLayoutNodeLastChild(tree, previous))
        previous = child;
    return previous;
}

// Returns the descendant of `scope` that `step` reaches from `from` in the order of the committed tree, among those
// that `accepts`, or none if there is no such node.
template <typename Accepts>
PrLayoutNode stepWhere(const Ui* ui, PrLayoutNode from, PrLayoutNode scope, PrUiStep step, bool wrap, Accepts&& accepts) {
    if (scope == kPrLayoutNodeNone)
        scope = prLayoutTreeRoot(ui->tree);
    if (scope == kPrLayoutNodeNone || !prLayoutNodeIsValid(ui->tree, scope))
        return kPrLayoutNodeNone;
    bool relative = (step == PrUiStep_Next || step == PrUiStep_Previous) && from != kPrLayoutNodeNone &&
        from != scope && within(ui, from, scope);
    bool reverse = step == PrUiStep_Previous || step == PrUiStep_Last;
    // The walk goes through the subtree in preorder and comes back to `scope` past either end. A walk from the scope,
    // to the first or the last node, ends there. A walk from a node in it wraps through it once, if it may.
    PrLayoutNode start = relative ? from : scope;
    PrLayoutNode at = start;
    bool wrapped = false;
    for (;;) {
        at = stepPreorder(ui, at, scope, reverse);
        if (at == scope) {
            if (!relative || !wrap || wrapped)
                return kPrLayoutNodeNone;
            wrapped = true;
            continue;
        }
        if (at == start)
            return kPrLayoutNodeNone;
        if (accepts(at))
            return at;
    }
}

// Returns the focusable descendant of `scope` that `step` reaches from `from`, in the order of the committed tree
// (prUiFind), or none if there is no such node.
PrLayoutNode focusStep(const Ui* ui, PrLayoutNode from, PrLayoutNode scope, PrUiStep step, bool wrap) {
    return stepWhere(ui, from, scope, step, wrap, [&](PrLayoutNode at) { return takes(ui, at, PrUiFlag_Focusable); });
}

// Returns the node of the topmost modal dialog that shows, or none.
PrLayoutNode topModal(const Ui* ui) {
    for (uint32_t i = ui->portals.count; i-- > 0;) {
        const UiPortal& s = ui->portals.data[i];
        if (s.desc.kind == PrUiPortalKind_Dialog && s.desc.modal && (s.flags & PrUiFlag_Disabled) == 0)
            return s.node;
    }
    return kPrLayoutNodeNone;
}

// Returns the innermost focus scope that encloses `node`: its nearest FocusScope ancestor, or else the topmost modal
// dialog, beside which everything is inert, or none if the scope is the whole tree.
PrLayoutNode focusScopeOf(const Ui* ui, PrLayoutNode node) {
    for (PrLayoutNode at = parentOf(ui, node); at != kPrLayoutNodeNone; at = parentOf(ui, at)) {
        if ((builtFlags(ui, at) & PrUiFlag_FocusScope) != 0)
            return at;
    }
    return topModal(ui);
}

// Returns the modifiers of the key press `e` that take part in routing it. Caps Lock is a lock, not a held modifier,
// and does not.
PrAppModifierFlags heldOf(const PrAppEvent& e) {
    return PrAppModifierFlags(e.modifiers & ~PrAppModifierFlag_CapsLock);
}

// Returns the innermost focus group that `node` is an item of, or none.
PrLayoutNode focusGroupOf(const Ui* ui, PrLayoutNode node) {
    for (PrLayoutNode at = parentOf(ui, node); at != kPrLayoutNodeNone; at = parentOf(ui, at)) {
        if ((builtFlags(ui, at) & PrUiFlag_FocusGroup) != 0)
            return at;
    }
    return kPrLayoutNodeNone;
}

// Returns true if `node` is a focusable item of `group`.
bool groupItem(const Ui* ui, PrLayoutNode node, PrLayoutNode group) {
    return takes(ui, node, PrUiFlag_Focusable) && focusGroupOf(ui, node) == group;
}

// Returns the item of `group` that `step` reaches from `from` among the group's items, wrapping at either end.
PrLayoutNode groupStep(const Ui* ui, PrLayoutNode group, PrLayoutNode from, PrUiStep step) {
    return stepWhere(ui, from, group, step, true, [&](PrLayoutNode at) { return groupItem(ui, at, group); });
}

// Returns the item that Tab traversal enters `group` at, from `reached`, the item that it reached first: the group's
// default item, or else the item that last had focus, or else `reached`.
PrLayoutNode groupEntry(Ui* ui, PrLayoutNode group, PrLayoutNode reached) {
    PrLayoutNode chosen = stepWhere(ui, kPrLayoutNodeNone, group, PrUiStep_First, false, [&](PrLayoutNode at) {
        return groupItem(ui, at, group) && (builtFlags(ui, at) & PrUiFlag_FocusDefault) != 0;
    });
    if (chosen != kPrLayoutNodeNone)
        return chosen;
    const UiSlot* s = findSlot(ui, group);
    if (s != nullptr && s->groupFocus != kPrLayoutNodeNone && prLayoutNodeIsValid(ui->tree, s->groupFocus) &&
            groupItem(ui, s->groupFocus, group))
        return s->groupFocus;
    return reached;
}

// Returns the node that Tab traversal reaches from `from`, which focus groups each count once for: the walk passes over
// the rest of the group that `from` is in, and enters another group at its entry item (groupEntry).
PrLayoutNode tabStep(Ui* ui, PrLayoutNode from, bool reverse) {
    PrLayoutNode left = from != kPrLayoutNodeNone ? focusGroupOf(ui, from) : kPrLayoutNodeNone;
    auto beyond = [&](PrLayoutNode at) {
        return takes(ui, at, PrUiFlag_Focusable) && (left == kPrLayoutNodeNone || focusGroupOf(ui, at) != left);
    };
    PrLayoutNode next = stepWhere(ui, from, focusScopeOf(ui, from), reverse ? PrUiStep_Previous : PrUiStep_Next, true, beyond);
    PrLayoutNode group = next != kPrLayoutNodeNone ? focusGroupOf(ui, next) : kPrLayoutNodeNone;
    return group != kPrLayoutNodeNone ? groupEntry(ui, group, next) : next;
}

// Returns true if the committed tree lays out the content of `node` right to left.
bool rightToLeft(const Ui* ui, PrLayoutNode node) {
    PrLayoutStyleIndex record = prLayoutNodeStyle(ui->tree, node);
    if (record == kPrLayoutStyleNone)
        return false;
    PrLayoutGroupIndex font = prLayoutStyleRecord(ui->tree, record).groups[PrLayoutGroup_Font];
    return prLayoutFontStyleRecord(ui->tree, font).direction == PrTextDirection_Rtl;
}

// Scrolls `node` to `offset` as `behavior` says (prUiScrollTo), which stops a coast.
void scrollTo(Ui* ui, PrLayoutNode node, PrLayoutScrollVec offset, PrUiScrollBehavior behavior) {
    prAppPanStop(ui->pan);
    bool smooth = behavior == PrUiScrollBehavior_Smooth && !ui->preferences.reducedMotion;
    prLayoutScrollerScrollTo(ui->scroller, PrLayoutScrollLink{.node = node}, offset, smooth, ui->time);
    ui->frameRequested = ui->frameRequested || smooth;
}

// Scrolls each container around `node` to bring `rect`, in the node's viewport coordinates, into view.
void revealRect(Ui* ui, PrLayoutNode node, PrLayoutRect rect, PrUiScrollBehavior behavior) {
    PrLayoutScrollVec offset{};
    while ((node = prLayoutNodeRevealStep(ui->tree, node, &rect, &offset)) != kPrLayoutNodeNone)
        scrollTo(ui, node, offset, behavior);
}

// Scrolls each container around `node` to bring its border box, outset by its scroll margin, into view.
void revealNode(Ui* ui, PrLayoutNode node, PrUiScrollBehavior behavior) {
    if (!prLayoutNodeIsValid(ui->tree, node))
        return;
    PrLayoutRect rect = prLayoutNodeBounds(ui->tree, node, PrLayoutCoordinates_Viewport);
    PrLayoutUnit margin[PrRectSide_Count] = {};
    prLayoutNodeScrollMargin(ui->tree, node, margin);
    rect.left.raw -= margin[PrRectSide_Left].raw;
    rect.top.raw -= margin[PrRectSide_Top].raw;
    rect.right.raw += margin[PrRectSide_Right].raw;
    rect.bottom.raw += margin[PrRectSide_Bottom].raw;
    revealRect(ui, node, rect, behavior);
}

// Moves focus to `node`, as a key does, and scrolls the containers around it by the least that shows it.
void focusByKey(Ui* ui, PrLayoutNode node) {
    ui->focus = node;
    revealNode(ui, node, PrUiScrollBehavior_Instant);
}

// Moves focus within the focus group of the focused node by the key press `e`, which no node that it reached claimed,
// and returns true if the key is one that the group takes. An arrow along an axis of the group steps to the item before
// or after, the arrow toward the inline end being after, and Home and End go to the first and the last item. If the
// group activates as focus moves (PrUiFlag_FocusActivates), the item that focus moves to is activated.
bool navigateGroup(Ui* ui, const PrAppEvent& e) {
    PrLayoutNode group = ui->focus != kPrLayoutNodeNone ? focusGroupOf(ui, ui->focus) : kPrLayoutNodeNone;
    if (group == kPrLayoutNodeNone || heldOf(e) != 0)
        return false;
    PrUiFlags flags = builtFlags(ui, group);
    bool across = (flags & PrUiFlag_FocusGroupX) != 0;
    bool down = (flags & PrUiFlag_FocusGroupY) != 0;
    bool rtl = across && rightToLeft(ui, group);
    PrUiStep step;
    switch (e.keyboard.key) {
        case PrAppKey_Left:
            if (!across)
                return false;
            step = rtl ? PrUiStep_Next : PrUiStep_Previous;
            break;
        case PrAppKey_Right:
            if (!across)
                return false;
            step = rtl ? PrUiStep_Previous : PrUiStep_Next;
            break;
        case PrAppKey_Up:
            if (!down)
                return false;
            step = PrUiStep_Previous;
            break;
        case PrAppKey_Down:
            if (!down)
                return false;
            step = PrUiStep_Next;
            break;
        case PrAppKey_Home: step = PrUiStep_First; break;
        case PrAppKey_End: step = PrUiStep_Last; break;
        default: return false;
    }
    PrLayoutNode next = groupStep(ui, group, ui->focus, step);
    if (next == kPrLayoutNodeNone || next == ui->focus)
        return true;
    focusByKey(ui, next);
    if ((flags & PrUiFlag_FocusActivates) != 0 && takes(ui, next, PrUiFlag_Pressable))
        ui->keyActivated = next;
    return true;
}

// Returns true if a modal dialog shows and `node` is outside the topmost one, as its cover is, and as the dialogs
// beneath it are. The portals that the dialog's nodes own, as a menu that opens from its button, are within it.
bool besideModal(const Ui* ui, PrLayoutNode node) {
    PrLayoutNode modal = topModal(ui);
    return modal != kPrLayoutNodeNone && !owned(ui, node, modal);
}

// Returns the node from which a key press looks for a claim: the focused node, or without one the key root.
PrLayoutNode keyStartOf(const Ui* ui) {
    if (ui->focus != kPrLayoutNodeNone)
        return ui->focus;
    return prLayoutNodeIsValid(ui->tree, ui->lastKeyRoot) ? ui->lastKeyRoot : prLayoutTreeRoot(ui->tree);
}

// Returns the claim of `at` for the key press `e`, as a capture or as a plain claim, or null if there is none.
const UiClaim* PR_NULLABLE claimOf(const Ui* ui, PrLayoutNode at, const PrAppEvent& e, bool capture) {
    for (uint32_t i = 0; i < ui->lastClaims.count; ++i) {
        const UiClaim& c = ui->lastClaims.data[i];
        if (c.node == at && c.key == e.keyboard.key && c.modifiers == heldOf(e) && c.capture == capture)
            return &c;
    }
    return nullptr;
}

// Returns true if a press of `key` without modifiers would reach a claim or a capture, as routeKey routes it.
bool keyIsClaimed(const Ui* ui, PrAppKey key) {
    PrAppEvent e{.kind = PrAppEventKind_KeyDown};
    e.keyboard.key = key;
    for (PrLayoutNode at = keyStartOf(ui); at != kPrLayoutNodeNone; at = keyParentOf(ui, at)) {
        if ((builtFlags(ui, at) & PrUiFlag_Disabled) != 0)
            continue;
        if (claimOf(ui, at, e, true) != nullptr || claimOf(ui, at, e, false) != nullptr)
            return true;
    }
    return false;
}

// Returns where `node` is scrolling to (prUiScrollTarget).
PrLayoutScrollVec scrollTargetOf(const Ui* ui, PrLayoutNode node) {
    PrLayoutScrollVec target = prLayoutNodeScroll(ui->tree, node);
    prLayoutScrollerTarget(ui->scroller, PrLayoutScrollLink{.node = node}, &target);
    return target;
}

// Scrolls as a key that no node claimed does, from the focused node, or else from the node under the pointer, as the
// scroller scrolls for a key (prLayoutScrollerKey), smoothly unless the user prefers reduced motion. Returns true if
// the key scrolls something.
bool scrollByKey(Ui* ui, const PrAppEvent& e) {
    PrAppModifierFlags held = heldOf(e);
    bool shift = (held & PrAppModifierFlag_Shift) != 0;
    bool command = (held & (PrAppModifierFlag_Control | PrAppModifierFlag_Super)) != 0;
    if ((held & PrAppModifierFlag_Alt) != 0)
        return false;
    bool scrolls = true;
    PrLayoutScrollKey way = PrLayoutScrollKey_Line;
    PrVec2 direction{};
    switch (e.keyboard.key) {
        case PrAppKey_Up: way = command ? PrLayoutScrollKey_End : PrLayoutScrollKey_Line; direction.y = -1; break;
        case PrAppKey_Down: way = command ? PrLayoutScrollKey_End : PrLayoutScrollKey_Line; direction.y = 1; break;
        case PrAppKey_Left: scrolls = !command; direction.x = -1; break;
        case PrAppKey_Right: scrolls = !command; direction.x = 1; break;
        case PrAppKey_PageUp: way = PrLayoutScrollKey_Page; direction.y = -1; break;
        case PrAppKey_PageDown: way = PrLayoutScrollKey_Page; direction.y = 1; break;
        case PrAppKey_Home: way = PrLayoutScrollKey_End; direction.y = -1; break;
        case PrAppKey_End: way = PrLayoutScrollKey_End; direction.y = 1; break;
        case ' ': scrolls = !command; way = PrLayoutScrollKey_Page; direction.y = shift ? -1 : 1; break;
        default: scrolls = false; break;
    }
    if (!scrolls)
        return false;
    prAppPanStop(ui->pan);
    chainFrom(ui, ui->focus != kPrLayoutNodeNone ? ui->focus : ui->hovered);
    bool smooth = !ui->preferences.reducedMotion;
    bool moved = prLayoutScrollerKey(ui->scroller, ui->chain.data, ui->chain.count, way, direction,
        prLayoutUnitFromPx(kPrAppScrollLineHeight), smooth ? PrLayoutScrollerFlag_Smooth : 0, ui->time);
    ui->frameRequested = ui->frameRequested || moved;
    return moved;
}

// Routes a key press. It goes to the outermost capture on the focused node or its ancestors, then to the nearest claim
// on them, then to focus traversal, then to activation, and a key that none of them take scrolls. The background of
// selected text whose node and ancestors set no selection color.
constexpr PrColor kUiSelectionColor{0.28f, 0.58f, 1, 0.45f};

// Returns what of the text of `node` the user may select, as the round `round` set it: the value of the node or of its
// nearest ancestor that sets one, None if none does, and All for text that a node selects whole, the outermost such
// node then going to `whole`.
PrUiUserSelect userSelectOf(const Ui* ui, PrLayoutNode node, uint32_t round, PrLayoutNode* PR_NULLABLE whole) {
    PrUiUserSelect select = PrUiUserSelect_Auto;
    PrLayoutNode all = kPrLayoutNodeNone;
    for (PrLayoutNode at = node; at != kPrLayoutNodeNone; at = parentOf(ui, at)) {
        const UiSlot* s = findSlot(ui, at);
        if (s == nullptr || s->selectRound != round || s->select == PrUiUserSelect_Auto)
            continue;
        if (select == PrUiUserSelect_Auto)
            select = s->select;
        if (s->select == PrUiUserSelect_All)
            all = at;
    }
    if (select == PrUiUserSelect_Auto || select == PrUiUserSelect_None)
        all = kPrLayoutNodeNone;
    if (whole != nullptr)
        *whole = all;
    if (all != kPrLayoutNodeNone)
        return PrUiUserSelect_All;
    return select == PrUiUserSelect_Auto ? PrUiUserSelect_None : select;
}

// Returns the color of the background of the selected text of `node`, as the round `round` set it.
PrColor16 selectionColorOf(const Ui* ui, PrLayoutNode node, uint32_t round) {
    for (PrLayoutNode at = node; at != kPrLayoutNodeNone; at = parentOf(ui, at)) {
        const UiSlot* s = findSlot(ui, at);
        if (s != nullptr && s->selectionColorRound == round)
            return s->selectionColor;
    }
    return prColor16FromColor(kUiSelectionColor);
}

// What the user may select as a round set it, which a query of text reads through a filter that skips the rest.
struct UiSelectable {
    const Ui* ui;
    uint32_t round;
    PrLayoutNodeFilter filter;

    UiSelectable(const Ui* context, uint32_t of) : ui(context), round(of) {
        filter = PrLayoutNodeFilter{.context = this, .skips = skips};
    }
    UiSelectable(const UiSelectable&) = delete;

    // Skips the text nodes whose text the user may not select. An element's text is up to its own text nodes.
    static bool skips(void* PR_NULLABLE context, PrLayoutNode node) {
        const UiSelectable* s = static_cast<const UiSelectable*>(context);
        return prLayoutNodeKind(s->ui->tree, node) == PrLayoutNodeKind_Text &&
            userSelectOf(s->ui, node, s->round, nullptr) == PrUiUserSelect_None;
    }
};

// Returns a negative number if `a` comes before `b` in the committed tree, a positive number if it comes after, and
// zero if they are the same.
int32_t compareTextPositions(const Ui* ui, PrLayoutTextPosition a, PrLayoutTextPosition b) {
    if (a.node != b.node)
        return prLayoutNodeCompareOrder(ui->tree, a.node, b.node);
    if (a.offset != b.offset)
        return a.offset < b.offset ? -1 : 1;
    return 0;
}

// Writes the bounds of the unit of selectable text around `at`, in the committed tree below `root`, to `start` and
// `end`: `at` itself for a character, a word of its text node, or a paragraph, which runs on across the text nodes that
// no block, line break or replaced element separates, to a line feed.
void unitAround(Ui* ui, PrLayoutNode root, PrLayoutTextPosition at, PrTextUnit unit, PrLayoutTextPosition* start,
        PrLayoutTextPosition* end) {
    *start = at;
    *end = at;
    if (unit == PrTextUnit_Character)
        return;
    uint32_t low = 0;
    uint32_t high = 0;
    prTextUnitAround(prLayoutNodeText(ui->tree, at.node), at.offset, unit, &low, &high);
    *start = PrLayoutTextPosition{at.node, low};
    *end = PrLayoutTextPosition{at.node, high};
    if (unit != PrTextUnit_Paragraph)
        return;
    UiSelectable selectable(ui, ui->built);
    bool contiguous = false;
    while (start->offset == 0) {
        PrLayoutNode previous = prLayoutNodeTextPrevious(ui->tree, root, start->node, &selectable.filter, &contiguous);
        PrStringView text = previous != kPrLayoutNodeNone ? prLayoutNodeText(ui->tree, previous) : PrStringView{};
        if (!contiguous || text.size == 0 || text.data[text.size - 1] == '\n')
            break;
        prTextUnitAround(text, uint32_t(text.size), PrTextUnit_Paragraph, &low, &high);
        *start = PrLayoutTextPosition{previous, low};
    }
    while (true) {
        PrStringView text = prLayoutNodeText(ui->tree, end->node);
        if (end->offset != text.size || (text.size != 0 && text.data[text.size - 1] == '\n'))
            break;
        PrLayoutNode next = prLayoutNodeTextNext(ui->tree, root, end->node, &selectable.filter, &contiguous);
        PrStringView after = next != kPrLayoutNodeNone ? prLayoutNodeText(ui->tree, next) : PrStringView{};
        if (!contiguous || after.size == 0 || after.data[0] == '\n')
            break;
        prTextUnitAround(after, 0, PrTextUnit_Paragraph, &low, &high);
        *end = PrLayoutTextPosition{next, high};
    }
}

// Returns the first and the last selectable text node below `node` in the committed tree, or none.
bool selectableText(Ui* ui, PrLayoutNode node, PrLayoutTextPosition* start, PrLayoutTextPosition* end) {
    UiSelectable selectable(ui, ui->built);
    const PrLayoutNodeFilter* filter = &selectable.filter;
    bool contiguous = false;
    PrLayoutNode first = prLayoutNodeTextNext(ui->tree, node, node, filter, &contiguous);
    if (first == kPrLayoutNodeNone)
        return false;
    PrLayoutNode last = first;
    for (PrLayoutNode at = first; at != kPrLayoutNodeNone;
            at = prLayoutNodeTextNext(ui->tree, node, at, filter, &contiguous))
        last = at;
    *start = PrLayoutTextPosition{first, 0};
    *end = PrLayoutTextPosition{last, uint32_t(prLayoutNodeText(ui->tree, last).size)};
    return true;
}

// Writes the selectable text position nearest the pointer in its viewport, below `root`, to `at`.
bool selectableAtPointer(Ui* ui, PrLayoutNode root, PrLayoutTextPosition* at) {
    UiSelectable selectable(ui, ui->built);
    return root != kPrLayoutNodeNone && prLayoutTextPositionFromPoint(ui->tree, root, prLayoutVecFromPx(ui->pointer),
        PrLayoutCoordinates_Viewport, &selectable.filter, at);
}

// Begins the selection at a primary press that presses no node, extends it to the press with Shift, or ends it at a
// press beside selectable text. A press that presses a node leaves it as it is.
void pressSelection(Ui* ui, PrLayoutNode target, const PrAppEvent& e) {
    UiSelectionState& s = ui->selection;
    s.dragging = false;
    if (target != kPrLayoutNodeNone)
        return;
    PrLayoutNode root = viewportRoot(ui, ui->pointerViewport);
    PrLayoutNode whole = kPrLayoutNodeNone;
    bool selectable =
        ui->hovered != kPrLayoutNodeNone && userSelectOf(ui, ui->hovered, ui->built, &whole) != PrUiUserSelect_None;
    PrLayoutTextPosition at{};
    if (!selectable || !selectableAtPointer(ui, root, &at)) {
        s = UiSelectionState{};
        return;
    }
    bool extend = (e.modifiers & PrAppModifierFlag_Shift) != 0 && s.active && s.viewport == ui->pointerViewport;
    s.viewport = ui->pointerViewport;
    s.active = true;
    if (whole != kPrLayoutNodeNone) {
        if (!selectableText(ui, whole, &s.anchor, &s.focus))
            s = UiSelectionState{};
        return;
    }
    s.dragging = true;
    if (extend) {
        s.unit = PrTextUnit_Character;
        s.unitStart = s.anchor;
        s.unitEnd = s.anchor;
        s.focus = at;
        return;
    }
    s.unit = PrTextUnit_Character;
    if (e.pointer.clicks == 2)
        s.unit = PrTextUnit_Word;
    else if (e.pointer.clicks > 2)
        s.unit = PrTextUnit_Paragraph;
    unitAround(ui, root, at, s.unit, &s.unitStart, &s.unitEnd);
    s.anchor = s.unitStart;
    s.focus = s.unitEnd;
}

// Moves the focus of the selection that a press drags to the pointer, keeping whole the unit that the press selected.
void dragSelection(Ui* ui) {
    UiSelectionState& s = ui->selection;
    PrLayoutTextPosition at{};
    PrLayoutNode root = viewportRoot(ui, s.viewport);
    if (ui->pointerViewport != s.viewport || !selectableAtPointer(ui, root, &at))
        return;
    PrLayoutTextPosition start{};
    PrLayoutTextPosition end{};
    unitAround(ui, root, at, s.unit, &start, &end);
    if (compareTextPositions(ui, at, s.unitStart) < 0) {
        s.anchor = s.unitEnd;
        s.focus = start;
    } else {
        s.anchor = s.unitStart;
        s.focus = compareTextPositions(ui, end, s.unitEnd) > 0 ? end : s.unitEnd;
    }
}

// Returns true if the selection selects text, and writes its ends in order to `start` and `end`. A selection whose node
// the committed tree erased ends.
bool selectedRange(Ui* ui, PrLayoutTextPosition* start, PrLayoutTextPosition* end) {
    UiSelectionState& s = ui->selection;
    if (!s.active)
        return false;
    if (!prLayoutNodeIsValid(ui->tree, s.anchor.node) || !prLayoutNodeIsValid(ui->tree, s.focus.node)) {
        s = UiSelectionState{};
        return false;
    }
    bool backward = compareTextPositions(ui, s.anchor, s.focus) > 0;
    *start = backward ? s.focus : s.anchor;
    *end = backward ? s.anchor : s.focus;
    return compareTextPositions(ui, *start, *end) != 0;
}

// Returns the text of the selection as the committed tree renders it (prUiSelectionText).
PrRawString selectionText(Ui* ui) {
    PrLayoutTextPosition start{};
    PrLayoutTextPosition end{};
    PrLayoutNode root = viewportRoot(ui, ui->selection.viewport);
    if (root == kPrLayoutNodeNone || !selectedRange(ui, &start, &end))
        return prRawStringEmpty();
    UiSelectable selectable(ui, ui->built);
    return prLayoutRangeRenderedText(ui->tree, root, start, end, &selectable.filter);
}

// Shows the selection in the open frame, in each text node between its ends that the frame created and that the user
// may select, as the round's build says, on the background of the node's selection color.
void showSelection(Ui* ui) {
    PrLayoutTextPosition start{};
    PrLayoutTextPosition end{};
    PrLayoutNode root = viewportRoot(ui, ui->selection.viewport);
    if (root == kPrLayoutNodeNone || !selectedRange(ui, &start, &end))
        return;
    UiSelectable selectable(ui, ui->roundId);
    bool contiguous = false;
    for (PrLayoutNode text = start.node; text != kPrLayoutNodeNone;
            text = prLayoutNodeTextNext(ui->tree, root, text, &selectable.filter, &contiguous)) {
        bool shown = !UiSelectable::skips(&selectable, text);
        if (shown && prLayoutTreeFrameOrder(ui->tree, text) != kPrLayoutFrameNotCreated) {
            // The frame may have changed the node's text since the layout that the ends are in.
            uint32_t size = uint32_t(prLayoutNodeText(ui->tree, text).size);
            uint32_t from = text == start.node ? start.offset : 0;
            uint32_t to = text == end.node ? end.offset : size;
            if (to > size)
                to = size;
            PrLayoutHighlight highlight{
                .start = from,
                .end = to,
                .background = selectionColorOf(ui, text, ui->roundId),
            };
            if (from < to)
                prLayoutTreeFrameSetHighlights(ui->tree, text, &highlight, 1);
        }
        if (text == end.node)
            break;
    }
}

// Takes the copy key, and the select-all key while no node has focus, for the selection: copies its text to the
// clipboard, or selects the selectable text of the viewport that the keys go to. Returns true if it took the key.
bool selectionKey(Ui* ui, const PrAppEvent& e, PrLayoutNode root) {
    bool extend = false;
    PrTextEditCommand command = prTextEditCommandFromKey(&e, &extend);
    if (command == PrTextEditCommand_Copy) {
        PrLayoutTextPosition start{};
        PrLayoutTextPosition end{};
        if (!selectedRange(ui, &start, &end))
            return false;
        PrRawString text = selectionText(ui);
        if (ui->window != nullptr)
            prAppDataWriteText(prAppWindowApp(ui->window), kPrAppDataSourceClipboard, prRawStringView(&text));
        prRawStringReset(&text);
        return true;
    }
    if (command != PrTextEditCommand_SelectAll || ui->focus != kPrLayoutNodeNone || root == kPrLayoutNodeNone)
        return false;
    UiSelectionState selected{.viewport = nodeViewportOf(ui, root), .active = true};
    if (!selectableText(ui, viewportRoot(ui, selected.viewport), &selected.anchor, &selected.focus))
        return false;
    ui->selection = selected;
    return true;
}

void routeKey(Ui* ui, const PrAppEvent& e) {
    // A modifier key alone does not show the focus.
    bool modifier =
        e.keyboard.key == PrAppKey_Shift || e.keyboard.key == PrAppKey_Control || e.keyboard.key == PrAppKey_Alt ||
        e.keyboard.key == PrAppKey_Meta || e.keyboard.key == PrAppKey_CapsLock || e.keyboard.key == PrAppKey_Fn;
    ui->focusVisible = ui->focusVisible || !modifier;
    // A key that the input method takes belongs to the composition, which the focus receives. It claims no binding and
    // moves no focus.
    if (e.keyboard.composing) {
        deliver(ui, ui->focus, e);
        return;
    }
    PrLayoutNode root = prLayoutNodeIsValid(ui->tree, ui->lastKeyRoot) ? ui->lastKeyRoot : prLayoutTreeRoot(ui->tree);
    PrLayoutNode start = keyStartOf(ui);
    const UiClaim* captured = nullptr;
    for (PrLayoutNode at = start; at != kPrLayoutNodeNone; at = keyParentOf(ui, at)) {
        if ((builtFlags(ui, at) & PrUiFlag_Disabled) == 0) {
            if (const UiClaim* c = claimOf(ui, at, e, true))
                captured = c;
        }
    }
    if (captured != nullptr) {
        ui->keyed = *captured;
        ui->keyedRepeat = e.keyboard.repeat;
        deliver(ui, captured->node, e);
        return;
    }
    for (PrLayoutNode at = start; at != kPrLayoutNodeNone; at = keyParentOf(ui, at)) {
        if ((builtFlags(ui, at) & PrUiFlag_Disabled) != 0)
            continue;
        if (const UiClaim* c = claimOf(ui, at, e, false)) {
            ui->keyed = *c;
            ui->keyedRepeat = e.keyboard.repeat;
            deliver(ui, at, e);
            return;
        }
        // The items of a portal, as a menu's, are nearer than what claims the key around the portal's owner.
        if (e.kind == PrAppEventKind_KeyDown && isPortal(ui, at) && navigateGroup(ui, e)) {
            deliver(ui, ui->focus, e);
            return;
        }
    }
    if (e.kind == PrAppEventKind_KeyDown && selectionKey(ui, e, root))
        return;
    if (e.keyboard.key == PrAppKey_Escape && ui->payload.carried && !ui->payload.external) {
        endDrag(ui->buttons[0], false);
        ui->payload = UiCarry{};
        return;
    }
    PrAppModifierFlags held = heldOf(e);
    if (e.keyboard.key == PrAppKey_Tab && (held & ~PrAppModifierFlag_Shift) == 0) {
        PrLayoutNode next = tabStep(ui, ui->focus, (held & PrAppModifierFlag_Shift) != 0);
        if (next != kPrLayoutNodeNone)
            focusByKey(ui, next);
        return;
    }
    if (e.kind == PrAppEventKind_KeyDown && navigateGroup(ui, e)) {
        deliver(ui, ui->focus, e);
        return;
    }
    // The Menu key, and Shift+F10 where the keyboard has none, ask for the focused node's context menu, which opens
    // against it.
    bool menu = (e.keyboard.key == PrAppKey_ContextMenu && held == 0) ||
        (e.keyboard.key == PrAppKey_F10 && held == PrAppModifierFlag_Shift);
    if (menu && e.kind == PrAppEventKind_KeyDown && ui->focus != kPrLayoutNodeNone) {
        PrRect bounds = prLayoutRectToPx(prLayoutNodeBounds(ui->tree, ui->focus, PrLayoutCoordinates_Viewport));
        if (requestMenu(ui, ui->focus, nodeViewportOf(ui, ui->focus), bounds)) {
            deliver(ui, ui->focus, e);
            return;
        }
    }
    bool activates = e.keyboard.key == PrAppKey_Enter || e.keyboard.key == ' ';
    if (activates && held == 0 && takes(ui, ui->focus, PrUiFlag_Pressable)) {
        ui->keyActivated = ui->focus;
        deliver(ui, ui->focus, e);
        return;
    }
    // A key that nothing claims, activates or traverses with scrolls, and still reaches the focus.
    if (e.kind == PrAppEventKind_KeyDown)
        scrollByKey(ui, e);
    deliver(ui, ui->focus, e);
}

// Returns the position of the event `e` from `viewport` in px of the viewport of `b`'s press. A point that the host
// cannot convert stays where the press's viewport last saw the pointer.
PrVec2 pressPosition(const Ui* ui, const UiButton& b, PrUiViewport viewport, PrVec2 position) {
    PrVec2 at{};
    return mapPoint(ui, viewport, b.viewport, position, &at) ? at : b.position;
}

// Returns the event `e` from `viewport` with its position in px of the viewport of `b`'s press.
PrAppEvent atPress(const Ui* ui, const UiButton& b, PrUiViewport viewport, const PrAppEvent& e) {
    PrAppEvent moved = e;
    prAppEventSetPosition(&moved, pressPosition(ui, b, viewport, e.pointer.position));
    return moved;
}

// Returns the modifier flag of a modifier key, or zero for another key.
PrAppModifierFlags modifierOf(PrAppKey key) {
    switch (key) {
        case PrAppKey_Shift: return PrAppModifierFlag_Shift;
        case PrAppKey_Control: return PrAppModifierFlag_Control;
        case PrAppKey_Alt: return PrAppModifierFlag_Alt;
        case PrAppKey_Meta: return PrAppModifierFlag_Super;
        default: return 0;
    }
}

// Takes the modifiers that a pointer or key event holds. A platform may report the press or release of a modifier key
// without the change to the modifiers, so the flag of the key follows the key.
void trackModifiers(Ui* ui, const PrAppEvent& e) {
    bool keyboard = e.kind == PrAppEventKind_KeyDown || e.kind == PrAppEventKind_KeyUp;
    PrVec2 position{};
    if (!keyboard && e.kind != PrAppEventKind_Scroll && !prAppEventPosition(&e, &position))
        return;
    PrAppModifierFlags held = PrAppModifierFlags(e.modifiers & ~PrAppModifierFlag_CapsLock);
    if (keyboard) {
        PrAppModifierFlags own = modifierOf(e.keyboard.key);
        held = e.kind == PrAppEventKind_KeyDown ? PrAppModifierFlags(held | own) : PrAppModifierFlags(held & ~own);
    }
    ui->modifiers = held;
}

// Returns true if a button's press captured the pointer for the node.
bool captures(const Ui* ui, PrLayoutNode node) {
    for (const UiButton& button : ui->buttons) {
        if (button.capture == node)
            return true;
    }
    return false;
}

// Delivers a leave, at the pointer, to the node that the pointer was over and is no longer over, unless the node
// captured the pointer, which it keeps until the release.
void leave(Ui* ui, PrLayoutNode left, PrLayoutNode now, const PrAppEvent& e) {
    if (left == kPrLayoutNodeNone || within(ui, now, left) || captures(ui, left))
        return;
    PrAppEvent leaving = e;
    leaving.kind = PrAppEventKind_PointerLeave;
    deliver(ui, left, leaving);
}

// Finds the scrollbar of a scroll container that the user may scroll, from `node` outward, at `at` in px of `viewport`,
// among those that its content shows. Returns true and writes its container and where on it the point is, or returns
// false if the point is on none.
bool scrollbarAt(Ui* ui, PrUiViewport viewport, PrLayoutNode node, PrVec2 at, PrLayoutNode* container,
        PrLayoutScrollbarHit* hit) {
    if (ui->scrollables.count == 0)
        return false;
    for (PrLayoutNode n = node; n != kPrLayoutNodeNone; n = parentOf(ui, n)) {
        if (takes(ui, n, PrUiFlag_Scrollable) && prLayoutCompositorScrollbarShows(ui->compositor, viewport, n) &&
                prLayoutNodeScrollbarHit(ui->tree, n, prLayoutVecFromPx(at), hit)) {
            *container = n;
            return true;
        }
    }
    return false;
}

// Tells the compositor where the pointer is on the scrollbars of the content of the pointer's scrollbar.
void notePointer(Ui* ui) {
    const UiScrollbarPointer& s = ui->scrollbar;
    PrLayoutScrollFlags axis = s.over || s.dragging ? s.hit.axis : PrLayoutScrollFlags(0);
    PrLayoutScrollFlags thumb = s.hit.part == PrLayoutScrollbarPart_Thumb ? axis : PrLayoutScrollFlags(0);
    prLayoutCompositorNoteScrollbarPointer(ui->compositor, s.viewport, axis != 0 ? s.node : kPrLayoutNodeNone,
        s.over ? axis : PrLayoutScrollFlags(0), s.over ? thumb : PrLayoutScrollFlags(0),
        s.dragging ? axis : PrLayoutScrollFlags(0));
}

// Finds the scrollbar under the pointer, in the viewport that shows the pointer, unless a thumb is held, and tells the
// compositor. A move to another viewport takes the pointer off the scrollbars of the one that it left.
void hoverScrollbar(Ui* ui) {
    UiScrollbarPointer& s = ui->scrollbar;
    if (!s.dragging) {
        PrUiViewport viewport = ui->hasPointer ? ui->pointerViewport : s.viewport;
        if (viewport != s.viewport) {
            prLayoutCompositorNoteScrollbarPointer(ui->compositor, s.viewport, kPrLayoutNodeNone, 0, 0, 0);
            s.viewport = viewport;
        }
        s.over = ui->hasPointer && scrollbarAt(ui, viewport, ui->hovered, ui->pointer, &s.node, &s.hit);
        if (!s.over)
            s.node = kPrLayoutNodeNone;
    }
    notePointer(ui);
}

// Presses the scrollbar under the pointer and holds its thumb for a drag, which the scroller runs. A press on the track
// first moves the thumb's center to the pointer. Returns false if the pointer is on no scrollbar.
bool pressScrollbar(Ui* ui) {
    UiScrollbarPointer& s = ui->scrollbar;
    if (!s.over)
        return false;
    if (prLayoutScrollerPressScrollbar(ui->scroller, PrLayoutScrollLink{.node = s.node}, &s.hit, ui->pointer, ui->time)) {
        s.hit.part = PrLayoutScrollbarPart_Thumb;
        s.dragging = true;
        notePointer(ui);
    }
    return true;
}

// Moves the held thumb with the pointer at `position`, in px of `viewport`, wherever it goes: the drag measures it in
// px of the viewport of the thumb's container.
void dragThumb(Ui* ui, PrUiViewport viewport, PrVec2 position) {
    PrVec2 at = position;
    if (viewport != ui->scrollbar.viewport && !mapPoint(ui, viewport, ui->scrollbar.viewport, position, &at))
        return;
    prLayoutScrollerDragScrollbar(ui->scroller, at, ui->time);
}

// Lets go of the held thumb, as the primary button's release does, or as its viewport going away does.
void releaseThumb(Ui* ui) {
    prLayoutScrollerReleaseScrollbar(ui->scroller);
    ui->scrollbar.dragging = false;
}

// Adds to the tracks of a commit the last round's tracks under `root`, or, for none, under no root of a portal that
// shows in a viewport of its own, each pointing at its keyframes.
void gatherTracks(Ui* ui, PrLayoutNode root) {
    for (const UiTrack& made : ui->lastTracks) {
        PrLayoutNode node = made.track.node;
        bool under = false;
        if (root != kPrLayoutNodeNone) {
            under = within(ui, node, root);
        } else {
            under = true;
            for (uint32_t i = 0; i < ui->portals.count && under; ++i) {
                PrLayoutNode own = ui->portals.data[i].root;
                under = own == kPrLayoutNodeNone || !within(ui, node, own);
            }
        }
        if (!under)
            continue;
        PrLayoutTrack& track = ui->committed.emplace();
        track = made.track;
        track.keyframes = ui->lastKeyframes.data + made.first;
    }
}

// Drops the scroll containers that are gone or that the user may no longer scroll, and commits the tree's scene to the
// compositor with the tree's scroll offsets and the last round's composited animations, in the target's pixels of the
// frame's display.
void commit(Ui* ui) {
    uint32_t kept = 0;
    for (uint32_t i = 0; i < ui->scrollables.count; ++i) {
        PrLayoutNode node = ui->scrollables.data[i];
        if (prLayoutNodeIsValid(ui->tree, node) && takes(ui, node, PrUiFlag_Scrollable))
            ui->scrollables.data[kept++] = node;
        else if (UiSlot* s = const_cast<UiSlot*>(findSlot(ui, node)))
            s->scrollable = false;
    }
    ui->scrollables.count = kept;
    // The main scene and the roots of the portals go in one commit, so that no frame shows one without the others. The
    // scenes are in px: the root of each portal that shows in a viewport of its own is a content of its own, for its
    // viewport, which its window plays at its own display's pixel ratio (prLayoutCompositorPlay).
    ui->commitScenes.clear();
    ui->commitScrolls.clear();
    ui->commitScrollStarts.clear();
    ui->commitTrackStarts.clear();
    ui->committed.clear();
    ui->committingPortals.clear();
    auto add = [&](uint64_t embed, const PrLayoutScene* scene, PrLayoutNode root) {
        uint32_t count = prLayoutSceneScrolls(ui->tree, scene, nullptr, 0);
        uint32_t start = ui->commitScrolls.count;
        ui->commitScrollStarts.push(start);
        ui->commitScrolls.resize(start + count);
        prLayoutSceneScrolls(ui->tree, scene, ui->commitScrolls.data + start, count);
        uint32_t tracks = ui->committed.count;
        ui->commitTrackStarts.push(tracks);
        gatherTracks(ui, root);
        ui->commitScenes.push(PrLayoutCommitScene{
            .embed = embed,
            .scene = scene,
            .transform = prAffine2Identity(),
            .trackCount = ui->committed.count - tracks,
            .timelineOrigin = ui->timelineOrigin,
            .scrollCount = count,
        });
    };
    add(0, prLayoutTreeScene(ui->tree), kPrLayoutNodeNone);
    for (uint32_t i = 0; i < ui->portals.count; ++i) {
        const UiPortal& portal = ui->portals.data[i];
        const PrLayoutScene* rooted = portal.root != kPrLayoutNodeNone ? prLayoutNodeScene(ui->tree, portal.root) : nullptr;
        if (rooted == nullptr)
            continue;
        add(portal.key, rooted, portal.root);
        ui->committingPortals.push(portal.key);
    }
    // The offsets and tracks are placed once the arrays that hold them stop growing.
    for (uint32_t i = 0; i < ui->commitScenes.count; ++i) {
        ui->commitScenes.data[i].scrolls = ui->commitScrolls.data + ui->commitScrollStarts.data[i];
        ui->commitScenes.data[i].tracks = ui->committed.data + ui->commitTrackStarts.data[i];
    }
    ui->droppedPortals.clear();
    for (uint32_t i = 0; i < ui->committedPortals.count; ++i) {
        bool shows = false;
        for (uint32_t k = 0; k < ui->committingPortals.count && !shows; ++k)
            shows = ui->committingPortals.data[k] == ui->committedPortals.data[i];
        if (!shows)
            ui->droppedPortals.push(ui->committedPortals.data[i]);
    }
    PrLayoutCommit commit{
        .scenes = ui->commitScenes.data,
        .sceneCount = ui->commitScenes.count,
        .removed = ui->droppedPortals.data,
        .removedCount = ui->droppedPortals.count,
    };
    prLayoutCompositorCommit(ui->compositor, &commit);
    for (const PrLayoutCommitScene& committed : ui->commitScenes)
        prLayoutSceneRelease(committed.scene);
    RawArray<PrUiViewport> committed = ui->committedPortals;
    ui->committedPortals = ui->committingPortals;
    ui->committingPortals = committed;
    // The pointer is on no scrollbar of a viewport that no longer shows.
    UiScrollbarPointer& s = ui->scrollbar;
    bool shows = s.viewport == kPrUiViewportMain;
    for (uint32_t i = 0; i < ui->committedPortals.count && !shows; ++i)
        shows = ui->committedPortals.data[i] == s.viewport;
    if (!shows) {
        if (s.dragging)
            releaseThumb(ui);
        s = UiScrollbarPointer{.node = kPrLayoutNodeNone, .viewport = kPrUiViewportMain};
    }
}

// Returns true if a shown portal that holds the wheel keeps a wheel over `node` from scrolling: `node` is in neither
// that portal nor one that opened after it (PrUiPortalDesc::holdsWheel).
bool wheelHeld(const Ui* ui, PrLayoutNode node) {
    bool held = false;
    for (uint32_t i = 0; i < ui->portals.count; ++i) {
        const UiPortal& s = ui->portals.data[i];
        if (!prLayoutNodeIsValid(ui->tree, s.node))
            continue;
        held = held || s.desc.holdsWheel;
        if (held && within(ui, node, s.node))
            return false;
    }
    return held;
}

// Returns the ways that a finger on `node` may pan: along each axis that a node from it outward scrolls or takes the
// wheel along, unless a node within that one drags along it (PrUiFlag_TouchDrag).
PrAppPanFlags panFlagsAt(Ui* ui, PrLayoutNode node) {
    if (wheelHeld(ui, node))
        return 0;
    PrAppPanFlags pans = 0;
    PrAppPanFlags drags = 0;
    for (PrLayoutNode at = node; at != kPrLayoutNodeNone; at = parentOf(ui, at)) {
        if (takes(ui, at, PrUiFlag_TouchDragX))
            drags |= PrAppPanFlag_X;
        if (takes(ui, at, PrUiFlag_TouchDragY))
            drags |= PrAppPanFlag_Y;
        bool x = takes(ui, at, PrUiFlag_WheelX);
        bool y = takes(ui, at, PrUiFlag_WheelY);
        PrLayoutScrollInfo info{};
        if (takes(ui, at, PrUiFlag_Scrollable) && prLayoutNodeScrollInfo(ui->tree, at, &info) && info.scrollContainer) {
            x = x || ((info.userAxes & PrLayoutScrollFlag_X) != 0 && info.range.left < info.range.right);
            y = y || ((info.userAxes & PrLayoutScrollFlag_Y) != 0 && info.range.top < info.range.bottom);
        }
        pans |= PrAppPanFlags((x ? PrAppPanFlag_X : 0) | (y ? PrAppPanFlag_Y : 0)) & PrAppPanFlags(~drags);
    }
    return pans;
}

// Scrolls by an event that the pan wrote, from the node that its first finger touched. Returns true if it moves nothing
// though it has a distance to go, as at the end of what it scrolls.
bool scrollByPan(Ui* ui, PrAppEvent event) {
    event.scroll.position = ui->panPoint;
    bool moved = scroll(ui, ui->panChain, event.scroll.delta, event);
    PrLayoutVec delta = prLayoutVecFromPx(event.scroll.delta);
    return !moved && (delta.x.raw != 0 || delta.y.raw != 0);
}

// Scrolls as far as the content coasts by the frame's time.
void coast(Ui* ui, PrClockTime time) {
    PrAppEvent event{};
    if (prAppPanCoasts(ui->pan) && prAppPanCoast(ui->pan, time, &event) && scrollByPan(ui, event))
        prAppPanStop(ui->pan);
}

// Takes the pointer from every node that holds it, without a release.
void cancelPresses(Ui* ui, const PrAppEvent& e) {
    ui->selection.dragging = false;
    for (UiButton& button : ui->buttons) {
        if (button.capture != kPrLayoutNodeNone)
            deliver(ui, button.capture, e);
        endDrag(button, false);
        button.capture = kPrLayoutNodeNone;
        button.focuses = false;
    }
    if (!ui->payload.external)
        ui->payload = UiCarry{};
}

// Gives a pointer's event to the pan: a press once the hover shows what it is on, and any other before it moves the
// hover. Returns true if the pan has it, so that nothing else does.
bool panBy(Ui* ui, const PrAppEvent& raw) {
    bool down = raw.kind == PrAppEventKind_PointerDown;
    bool coasted = prAppPanCoasts(ui->pan);
    // A finger on a scrollbar drags its thumb.
    bool pans = down && !ui->scrollbar.over && !ui->scrollbar.dragging;
    PrAppEvent scrolled{};
    PrAppPanResult result = prAppPanEvent(ui->pan, &raw, pans ? panFlagsAt(ui, ui->hovered) : 0, &scrolled);
    // A press that is not a finger's stops a coast too, and goes on to what it is on.
    if (coasted && down)
        prAppPanStop(ui->pan);
    if (down && raw.pointer.type == PrAppPointerType_Touch) {
        chainFrom(ui, ui->hovered);
        ui->panChain.clear();
        ui->panChain.append(ui->chain.data, ui->chain.count);
        ui->panPoint = ui->pointer;
    }
    if (result == PrAppPanResult_Begin) {
        PrAppEvent taken = raw;
        taken.kind = PrAppEventKind_PointerCancel;
        cancelPresses(ui, taken);
        prAppEventSetPosition(&taken, ui->pointer);
        leave(ui, ui->hovered, kPrLayoutNodeNone, taken);
    }
    if (result == PrAppPanResult_Begin || result == PrAppPanResult_Scroll)
        scrollByPan(ui, scrolled);
    if (result == PrAppPanResult_Content)
        return false;
    // A finger that scrolls hovers nothing.
    ui->hasPointer = false;
    ui->hovered = kPrLayoutNodeNone;
    return true;
}

// Gives the press of a finger after the first to the pan. Returns true if the pan has it.
bool joinPan(Ui* ui, PrUiViewport viewport, const PrAppEvent& raw) {
    PrUiViewport over = viewport;
    PrVec2 at = raw.pointer.position;
    bool shown = viewportAt(ui, viewport, raw.pointer.position, &over, &at);
    PrAppPanFlags flags = shown ? panFlagsAt(ui, hitAt(ui, over, at)) : PrAppPanFlags(0);
    PrAppEvent scrolled{};
    return prAppPanEvent(ui->pan, &raw, flags, &scrolled) != PrAppPanResult_Content;
}

// Delivers the event of a finger after the first to the node beneath it, whose events tell of it (prUiEvents). It
// presses and hovers nothing.
void routeFinger(Ui* ui, PrUiViewport viewport, const PrAppEvent& raw) {
    PrUiViewport over = viewport;
    PrVec2 at = raw.pointer.position;
    if (!viewportAt(ui, viewport, raw.pointer.position, &over, &at))
        return;
    PrAppEvent e = raw;
    prAppEventSetPosition(&e, at);
    if (e.kind == PrAppEventKind_PointerMove)
        deliverEvents(ui, hitAt(ui, over, at), e);
    else
        deliver(ui, hitAt(ui, over, at), e);
}

void route(Ui* ui, PrUiViewport viewport, const PrAppEvent& raw) {
    trackModifiers(ui, raw);
    bool finger = isPress(raw.kind) && raw.pointer.type == PrAppPointerType_Touch;
    if (isPress(raw.kind) && raw.kind != PrAppEventKind_PointerDown && panBy(ui, raw))
        return;
    if (finger && !raw.pointer.primary) {
        if (raw.kind != PrAppEventKind_PointerDown || !joinPan(ui, viewport, raw))
            routeFinger(ui, viewport, raw);
        return;
    }
    // The event that reaches the node under the pointer has its position in px of the viewport that shows the pointer.
    PrAppEvent e = raw;
    PrVec2 position{};
    bool shown = false;
    PrLayoutNode left = ui->hovered;
    if (prAppEventPosition(&raw, &position)) {
        PrUiViewport over = viewport;
        PrVec2 at = position;
        shown = viewportAt(ui, viewport, position, &over, &at);
        ui->hasPointer = true;
        ui->pointerViewport = over;
        ui->pointer = at;
        ui->hovered = shown ? hitAt(ui, over, at) : kPrLayoutNodeNone;
        // The pointer on a scrollbar, or holding its thumb, is over the scrollbar's container, and nothing beneath.
        hoverScrollbar(ui);
        if (ui->scrollbar.over || ui->scrollbar.dragging)
            ui->hovered = ui->scrollbar.node;
        prAppEventSetPosition(&e, at);
        if (e.kind != PrAppEventKind_PointerLeave)
            leave(ui, left, ui->hovered, e);
    }
    if (raw.kind == PrAppEventKind_PointerDown && panBy(ui, raw))
        return;
    switch (e.kind) {
        case PrAppEventKind_PointerMove: {
            if (ui->scrollbar.dragging) {
                dragThumb(ui, viewport, raw.pointer.position);
                notePointer(ui);
                break;
            }
            PrLayoutNode to = ui->hovered;
            PrAppEvent delivered = e;
            bool held = false;
            for (uint32_t b = 0; b < kUiButtons; ++b) {
                UiButton& button = ui->buttons[b];
                if (button.dragging)
                    moveDrag(button, raw.time, pressPosition(ui, button, viewport, raw.pointer.position));
                if (button.capture != kPrLayoutNodeNone) {
                    to = button.capture;
                    delivered = atPress(ui, button, viewport, raw);
                    held = true;
                }
            }
            if (ui->selection.dragging)
                dragSelection(ui);
            carry(ui);
            const UiCarry& p = ui->payload;
            bool leaves = p.carried && !p.external && (p.flags & PrUiPayloadFlag_AnyWindow) != 0;
            if (leaves && ui->window != nullptr && !shown)
                handOff(ui);
            if (held)
                deliver(ui, to, delivered);
            else
                deliverEvents(ui, to, delivered);
            break;
        }
        case PrAppEventKind_PointerDown: {
            if (e.pointer.button >= kUiButtons)
                break;
            // A press on a scrollbar is the scrollbar's, and reaches nothing beneath it.
            if (e.pointer.button == 0 && pressScrollbar(ui))
                break;
            ui->focusVisible = false;
            ui->pressedRound[e.pointer.button] = true;
            ui->pressModal[e.pointer.button] = topModal(ui);
            // The system holds the pointer while it carries a payload, so a press means that the drag is over, even if
            // the backend's DragEnd never came.
            if (e.pointer.button == 0)
                ui->hasExported = false;
            for (PrLayoutNode at = ui->hovered; at != kPrLayoutNodeNone; at = ownerOrParent(ui, at))
                slotOf(ui, at).pressRound = ui->roundId;
            // A secondary press asks for a context menu, and so does a primary press with the platform's modifier for
            // one, which presses nothing if a node offers one.
            PrRect point{ui->pointer.x, ui->pointer.y, ui->pointer.x, ui->pointer.y};
            if (e.pointer.button == 1)
                requestMenu(ui, ui->hovered, ui->pointerViewport, point);
            bool contextClick = e.pointer.button == 0 && prAppContextClick(heldOf(e));
            if (contextClick && requestMenu(ui, ui->hovered, ui->pointerViewport, point))
                break;
            PrLayoutNode target = innermost(ui, ui->hovered, PrUiFlag_Pressable);
            UiButton& b = ui->buttons[e.pointer.button];
            // A multi-click continues only on the node that it began on.
            bool sequence = target != kPrLayoutNodeNone && target == b.pressed && e.pointer.clicks > 1;
            uint32_t presses = sequence ? e.pointer.clicks : 1;
            b = UiButton{
                .viewport = ui->pointerViewport,
                .capture = target,
                .node = target,
                .pressed = target,
                .pressTime = ui->time,
                .repeatTime = ui->time,
                .origin = ui->pointer,
                .position = ui->pointer,
                .modifiers = e.modifiers,
                .presses = presses,
                .clicks = e.pointer.clicks,
                .dragging = target != kPrLayoutNodeNone,
            };
            sampleDrag(b, raw.time, b.origin);
            // A press beside the topmost modal dialog lands on its cover, beneath which everything is inert, so it
            // leaves focus where it is, as a press within a node that keeps focus does.
            PrLayoutNode focus =
                innermost(ui, ui->hovered, PrUiFlag_Focusable | PrUiFlag_PressFocus | PrUiFlag_KeepsFocus);
            bool keeps = focus != kPrLayoutNodeNone && (builtFlags(ui, focus) & PrUiFlag_KeepsFocus) != 0;
            bool focuses =
                e.pointer.button == 0 && !keeps && (focus != kPrLayoutNodeNone || !besideModal(ui, ui->hovered));
            // A finger may be about to scroll, so its press focuses and selects once it lifts.
            if (finger) {
                b.focus = focus;
                b.focuses = focuses;
            } else if (focuses) {
                ui->focus = focus;
            }
            if (e.pointer.button == 0 && !finger)
                pressSelection(ui, target, e);
            deliver(ui, target != kPrLayoutNodeNone ? target : ui->hovered, e);
            break;
        }
        case PrAppEventKind_PointerUp: {
            if (e.pointer.button >= kUiButtons)
                break;
            if (e.pointer.button == 0 && ui->scrollbar.dragging) {
                releaseThumb(ui);
                hoverScrollbar(ui);
                break;
            }
            UiButton& b = ui->buttons[e.pointer.button];
            if (b.dragging)
                moveDrag(b, raw.time, pressPosition(ui, b, viewport, raw.pointer.position));
            if (finger && e.pointer.button == 0) {
                if (b.focuses && (b.focus == kPrLayoutNodeNone || prLayoutNodeIsValid(ui->tree, b.focus)))
                    ui->focus = b.focus;
                b.focuses = false;
                PrAppEvent press = e;
                press.pointer.clicks = b.clicks;
                pressSelection(ui, b.capture, press);
            }
            if (e.pointer.button == 0)
                ui->selection.dragging = false;
            bool carried = e.pointer.button == 0 && ui->payload.carried && !ui->payload.external;
            if (carried) {
                ui->dropped = dropTargetOf(ui, ui->hovered);
                ui->droppedPayload = ui->payload.payload;
                ui->dropEnded = true;
            } else if (b.capture != kPrLayoutNodeNone && within(ui, ui->hovered, b.capture)) {
                ui->clicked[e.pointer.button] = b.capture;
            }
            if (e.pointer.button == 0 && !ui->payload.external)
                ui->payload = UiCarry{};
            if (b.capture != kPrLayoutNodeNone)
                deliver(ui, b.capture, atPress(ui, b, viewport, raw));
            else
                deliver(ui, ui->hovered, e);
            endDrag(b, true);
            // A node that held the pointer leaves it as the release lets go, if the pointer is outside it.
            PrLayoutNode released = b.capture;
            b.capture = kPrLayoutNodeNone;
            leave(ui, released, ui->hovered, atPress(ui, b, viewport, raw));
            break;
        }
        case PrAppEventKind_PointerCancel:
            // The system took the pointer, as it does when it carries a drag, and no release follows.
            cancelPresses(ui, e);
            break;
        case PrAppEventKind_DragEnter:
        case PrAppEventKind_DragOver:
            carryExternal(ui, e.drag);
            if (e.kind == PrAppEventKind_DragOver)
                deliverEvents(ui, ui->hovered, e);
            else
                deliver(ui, ui->hovered, e);
            break;
        case PrAppEventKind_DragLeave:
            // A viewport that the drag left after it entered another leaves the drag where it is.
            if (viewport != ui->pointerViewport)
                break;
            if (ui->payload.external)
                ui->payload = UiCarry{};
            ui->hovered = kPrLayoutNodeNone;
            break;
        case PrAppEventKind_Drop:
            carryExternal(ui, e.drag);
            ui->dropped = dropTargetOf(ui, ui->hovered);
            ui->droppedPayload = ui->payload.payload;
            ui->dropEnded = true;
            ui->payload = UiCarry{};
            deliver(ui, ui->dropped != kPrLayoutNodeNone ? ui->dropped : ui->hovered, e);
            break;
        case PrAppEventKind_DragEnd:
            if (ui->hasExported) {
                ui->exportEnded = true;
                ui->endedPayload = ui->exported;
                ui->endedOperation = e.drag.operation;
            }
            ui->hasExported = false;
            break;
        case PrAppEventKind_PointerLeave:
            // The backend sends Leave once no button is down, so no capture holds the pointer. A viewport that the
            // pointer left after it entered another leaves the pointer where it is.
            if (viewport != ui->pointerViewport)
                break;
            ui->hasPointer = false;
            leave(ui, left, kPrLayoutNodeNone, e);
            ui->hovered = kPrLayoutNodeNone;
            hoverScrollbar(ui);
            break;
        case PrAppEventKind_Scroll:
            // The user's wheel takes over from a coast.
            prAppPanStop(ui->pan);
            if (!wheelHeld(ui, ui->hovered)) {
                chainFrom(ui, ui->hovered);
                scroll(ui, ui->chain, prAppEventScrollPixels(&e, kPrAppScrollLineHeight), e);
            }
            break;
        case PrAppEventKind_KeyDown:
            routeKey(ui, e);
            break;
        case PrAppEventKind_KeyUp:
        case PrAppEventKind_Text:
        case PrAppEventKind_Paste:
        case PrAppEventKind_CompositionUpdate:
        case PrAppEventKind_CompositionEnd:
            deliver(ui, ui->focus, e);
            break;
        default:
            break;
    }
}

// Frees the states that the current round did not ask for, including those of erased nodes.
void sweepStates(Ui* ui) {
    for (uint32_t i = 0; i < ui->states.count; ++i) {
        UiState& state = ui->states.data[i];
        if (state.data == nullptr || state.round == ui->roundId)
            continue;
        // A state of a node in a subtree that the round kept is asked for as the round that built it asked.
        if (state.round == ui->built) {
            const UiSlot* s = findSlot(ui, state.node);
            if (s != nullptr && s->keptRound == ui->roundId) {
                state.round = ui->roundId;
                continue;
            }
        }
        // Unlink the state from its node's list, if the node's slot still lists it.
        uint32_t slot = prLayoutNodeSlot(state.node);
        if (slot < ui->slots.count) {
            uint32_t* link = &ui->slots.data[slot].state;
            while (*link != kUiNone && *link != i)
                link = &ui->states.data[*link].next;
            if (*link == i)
                *link = state.next;
        }
        if (state.destroy != nullptr)
            state.destroy(state.data);
        prMemoryFree(state.data);
        state = UiState{};
        ui->freeStates.push(i);
    }
}

// Returns the state of `node` for `owner` and `key`, creating zeroed storage if there is none.
UiState& stateOf(Ui* ui, PrLayoutNode node, const void* owner, uint64_t key, uint32_t size) {
    UiSlot& s = slotOf(ui, node);
    for (uint32_t at = s.state; at != kUiNone;) {
        UiState& state = ui->states.data[at];
        if (state.node == node && state.owner == owner && state.key == key) {
            PR_ASSERT(state.size == size);
            state.round = ui->roundId;
            return state;
        }
        at = state.next;
    }
    uint32_t index = ui->states.count;
    if (ui->freeStates.count != 0) {
        index = ui->freeStates.last();
        ui->freeStates.pop();
    } else {
        ui->states.emplace();
    }
    UiSlot& entry = slotOf(ui, node);
    ui->states.data[index] = UiState{
        .node = node,
        .owner = owner,
        .key = key,
        .size = size,
        .round = ui->roundId,
        .next = entry.state,
        .data = prMemoryAllocZeroed(size < 16 ? 16 : size),
    };
    entry.state = index;
    return ui->states.data[index];
}

// Returns the state of `node` for `owner` and `key` if the node has one, without asking for it.
UiState* PR_NULLABLE findState(Ui* ui, PrLayoutNode node, const void* owner, uint64_t key) {
    const UiSlot* s = findSlot(ui, node);
    if (s == nullptr)
        return nullptr;
    for (uint32_t at = s->state; at != kUiNone; at = ui->states.data[at].next) {
        UiState& state = ui->states.data[at];
        if (state.node == node && state.owner == owner && state.key == key)
            return &state;
    }
    return nullptr;
}

uint64_t contextHash(const UiContext& context) {
    return prHashBytes(context.data, context.size, 0x636f6e74657874ull);
}

// Records that the innermost tracked build read the round's context `index`, which `provider` provided, if the context
// was provided outside the tracked node. A context provided inside it is made again by any build of the node.
void trackRead(const Ui* ui, uint32_t index, PrLayoutNode provider) {
    const UiTracking& t = ui->tracking.last();
    UiContext& context = ui->contexts.data[index];
    if (t.keeping || index >= t.contexts || context.readMark == t.stamp)
        return;
    context.readMark = t.stamp;
    ui->reads.push(UiContextRead{
        .owner = context.owner,
        .key = context.key,
        .provider = provider,
        .hash = contextHash(context),
        .index = index,
    });
}

// Returns the node above `node` that owns it, as the open frame created it, or as the committed tree holds a node that
// the frame has not created yet: its parent, or a portal's owner, which holds the portal as it holds its children.
PrLayoutNode buildParent(const Ui* ui, PrLayoutNode node) {
    if (prLayoutTreeFrameOrder(ui->tree, node) == kPrLayoutFrameNotCreated)
        return ownerOrParent(ui, node);
    const UiSlot* s = findSlot(ui, node);
    if (s != nullptr && s->ownerRound == ui->roundId && s->owner != kPrLayoutNodeNone)
        return s->owner;
    return prLayoutTreeFrameParent(ui->tree, node);
}

// Returns true if `node` is `ancestor` or under it, through parents and the owners of portals, as the open frame
// created it, or as the committed tree holds a node that the frame has not created yet.
bool under(const Ui* ui, PrLayoutNode node, PrLayoutNode ancestor) {
    if (!prLayoutNodeIsValid(ui->tree, node))
        return false;
    for (PrLayoutNode at = node; at != kPrLayoutNodeNone; at = buildParent(ui, at)) {
        if (at == ancestor)
            return true;
    }
    return false;
}

// Returns true if `node` is the node of the tracked build `t` or under it.
bool inside(const Ui* ui, PrLayoutNode node, const UiTracking& t) {
    return under(ui, node, t.node);
}

// Returns the innermost tracked build, if a query of `node` records what it read: the build is not a round's keeping,
// and `node` is in its subtree. A build depends on what it asks about its own subtree alone. A value from outside it,
// as the state of another node, the time, the pointer or the focused node, is the inputs' to hold (prUiMemo).
UiTracking* PR_NULLABLE trackingOf(const Ui* ui, PrLayoutNode node) {
    if (ui->tracking.count == 0 || node == kPrLayoutNodeNone)
        return nullptr;
    UiTracking& t = ui->tracking.last();
    if (t.keeping || (node != t.node && !inside(ui, node, t)))
        return nullptr;
    return &t;
}

// Records that the innermost tracked build read a value of `node` that changes with time, such as a tween's or how long
// the pointer has rested on it, so that no later round keeps what it built.
void trackTime(const Ui* ui, PrLayoutNode node) {
    UiTracking* t = trackingOf(ui, node);
    if (t != nullptr)
        t->timed = true;
}

// Moves the tween `t` of `node` toward `target` over `duration` seconds from `delay` seconds after the target last
// changed, and returns its value at the round's time. While it waits or moves, the context has frames, and the build
// that read it is built again in each. A tween that is at its target has nothing to wait for or move, and reads no
// time.
float tweenTo(Ui* ui, PrLayoutNode node, UiTween& t, float target, double duration, double delay,
        const PrLayoutEasing* PR_NULLABLE easing) {
    if (t.target != target) {
        t.from = t.value;
        t.target = target;
        t.start = ui->time;
    }
    double progress = (ui->time - t.start - delay) / duration;
    if (progress >= 1 || t.from == target) {
        t.value = target;
        return target;
    }
    PrLayoutEasing linear = prLayoutEasingLinear();
    double eased = prLayoutEase(easing != nullptr ? easing : &linear, progress < 0 ? 0 : progress, false);
    t.value = float(double(t.from) + (double(target) - double(t.from)) * eased);
    ui->tweening = true;
    trackTime(ui, node);
    return t.value;
}

// Records that the innermost tracked build read `node`, which keeps what the build made only while the node's state has
// not changed (UiSlot::stateRound), or if `events`, while no event that changes no state was routed to it
// (UiSlot::eventsRound).
void readNode(const Ui* ui, const UiTracking& t, PrLayoutNode node, bool events = false) {
    const UiSlot* s = findSlot(ui, node);
    if (s != nullptr) {
        uint32_t& mark = events ? s->eventsMark : s->readMark;
        if (mark == t.stamp)
            return;
        mark = t.stamp;
    }
    ui->nodeReads.push(UiNodeRead{.node = node, .events = events});
}

// Records that the innermost tracked build asked for the state of `node`, if the node is in its subtree.
void trackNode(const Ui* ui, PrLayoutNode node) {
    const UiTracking* t = trackingOf(ui, node);
    if (t != nullptr)
        readNode(ui, *t, node);
}

// Records that the innermost tracked build read the events routed to `node` that change no state, if the node is in its
// subtree.
void trackEvents(const Ui* ui, PrLayoutNode node) {
    const UiTracking* t = trackingOf(ui, node);
    if (t != nullptr)
        readNode(ui, *t, node, true);
}

// Records that the innermost tracked build changed `node` for the round, which a round that keeps the build does not
// change again, so a change outside the build's node keeps nothing that it built. The build's node is its own unless
// `below`, as for a signal, which the code around the build reads.
void trackWrite(const Ui* ui, PrLayoutNode node, bool below = false) {
    if (ui->tracking.count == 0)
        return;
    UiTracking& t = ui->tracking.last();
    if ((below && node == t.node) || !inside(ui, node, t))
        t.outside = true;
}

// Copies `count` items of `size` bytes from `from` to the array at `*to`, which holds `*held` of them, growing it.
void copyRecord(void** to, uint32_t* held, const void* from, uint32_t count, uint32_t size) {
    if (count > *held || (count == 0 && *to != nullptr)) {
        prMemoryFree(*to);
        *to = count != 0 ? prMemoryAlloc(size_t(count) * size) : nullptr;
    }
    if (count != 0)
        prMemCopy(*to, from, size_t(count) * size);
    *held = count;
}

void destroyKeepRecord(void* data) {
    UiKeepRecord& record = *static_cast<UiKeepRecord*>(data);
    prMemoryFree(record.reads);
    prMemoryFree(record.nodes);
    prMemoryFree(record.extents);
    prMemoryFree(record.scrolls);
    prMemoryFree(record.portals);
    prMemoryFree(record.inner);
    prMemoryFree(record.subtree);
}

// Records the round of the latest press, which a build that asked whether a press came outside a node of it reads
// (prUiPressedOutside), and the change of whether focus is drawn, which changes the focused chain (prUiIsFocusVisible),
// from the values as the round's input left them.
void stampPress(Ui* ui) {
    if (ui->lastFocusVisible != ui->focusVisible) {
        markState(ui, ui->focus, ui->roundId);
        ui->lastFocusVisible = ui->focusVisible;
    }
    for (uint32_t b = 0; b < kUiButtons; ++b) {
        const UiButton& button = ui->buttons[b];
        if (ui->pressedRound[b] || button.released || button.cancelled) {
            ui->pressRound = ui->roundId;
            ++ui->epoch;
        }
    }
}

// Finds the context that `read` names, as the current round provides it to `node`, and writes its place in the round's
// contexts to `index`. Returns false if it is gone, if another node provides it, or if its bytes changed.
bool readHolds(Ui* ui, PrLayoutNode node, const UiContextRead& read, uint32_t* index) {
    for (PrLayoutNode at = node; at != kPrLayoutNodeNone; at = prLayoutTreeFrameParent(ui->tree, at)) {
        const UiSlot* s = findSlot(ui, at);
        if (s == nullptr || s->contextRound != ui->roundId)
            continue;
        for (uint32_t c = s->context; c != kUiNone; c = ui->contexts.data[c].next) {
            const UiContext& context = ui->contexts.data[c];
            if (context.owner == read.owner && context.key == read.key) {
                *index = c;
                return at == read.provider && contextHash(context) == read.hash;
            }
        }
    }
    return false;
}

// Continues what the context holds for each node that layout just kept under a node (prLayoutTreeFrameKept), as the
// last round built them: flags and cursors, and the mark that tells the round's end to carry their claims, drop targets
// and retained state.
void keepSlots(Ui* ui) {
    uint32_t count = 0;
    const PrLayoutNode* kept = prLayoutTreeFrameKept(ui->tree, &count);
    for (uint32_t i = 0; i < count; ++i) {
        PrLayoutNode at = kept[i];
        uint32_t slot = prLayoutNodeSlot(at);
        if (slot >= ui->slots.count || ui->slots.data[slot].node != at)
            continue;
        UiSlot& s = ui->slots.data[slot];
        if (s.flagsRound == ui->built) {
            replaceFlags(ui, s);
            s.disabledRound = ui->roundId;
            ui->roundDisables = ui->roundDisables || s.disabled;
        }
        if (s.cursorRound == ui->built)
            s.cursorRound = ui->roundId;
        if (s.selectRound == ui->built)
            s.selectRound = ui->roundId;
        if (s.selectionColorRound == ui->built)
            s.selectionColorRound = ui->roundId;
        if (slot < ui->semantics.count && ui->semantics.data[slot].node == at) {
            UiSemantic& semantic = ui->semantics.data[slot];
            if (semantic.round == ui->built)
                semantic.round = ui->roundId;
            if (semantic.amended == ui->built)
                semantic.amended = ui->roundId;
        }
        if (s.trackRound == ui->built)
            s.trackRound = ui->roundId;
        s.keptRound = ui->roundId;
    }
}

// Releases the references that a kept group holds.
void releaseGroup(Ui* ui, const UiGroupEntry& e) {
    prLayoutGroupRelease(ui->tree, e.kind, e.group);
    if (e.base != 0)
        prLayoutGroupRelease(ui->tree, e.kind, e.base);
}

// Releases the references that a record cache entry holds, and empties it.
void releaseRecordEntry(Ui* ui, UiRecordEntry& e) {
    prLayoutStyleRelease(ui->tree, e.style);
    if (e.base != 0)
        prLayoutStyleRelease(ui->tree, e.base);
    e.type = nullptr;
    e.owner = nullptr;
}

// Keeps the groups for which `keep` returns true, and releases the others. The kept entries and their bytes are
// compacted, and the index is rebuilt.
template <typename Keep>
void filterGroups(Ui* ui, Keep keep) {
    UiGroups& groups = ui->groups;
    uint32_t kept = 0;
    uint32_t bytes = 0;
    groups.index.clear();
    for (uint32_t i = 0; i < groups.entries.count; ++i) {
        UiGroupEntry e = groups.entries.data[i];
        if (!keep(e)) {
            releaseGroup(ui, e);
            continue;
        }
        prMemMove(groups.bytes.data + bytes, groups.bytes.data + e.offset, e.size);
        e.offset = bytes;
        bytes += e.size;
        groups.index.insert(e.hash, kept);
        groups.entries.data[kept++] = e;
    }
    groups.entries.count = kept;
    groups.bytes.count = bytes;
}

// Releases the groups that no lookup has found for kUiGroupAge rounds. Runs once in that many rounds.
void ageGroups(Ui* ui) {
    if (ui->roundId % kUiGroupAge != 0)
        return;
    // A group that a record still names stays, so that no recipe's group is made again under a second index while the
    // first is in use.
    filterGroups(ui, [&](const UiGroupEntry& e) {
        return ui->roundId - e.used < kUiGroupAge || prLayoutGroupReferences(ui->tree, e.kind, e.group) != 1;
    });
}

// Makes the group of `recipe` and creates it in the tree. The recipe's make writes the kind's value, which starts as
// layout's default.
PrLayoutGroupIndex makeGroup(Ui* ui, const PrUiGroupRecipe& recipe) {
    PrLayoutTree* tree = ui->tree;
    switch (recipe.kind) {
        case PrLayoutGroup_Font: {
            PrLayoutFontStyle value = prLayoutFontStyleDefault();
            recipe.make(recipe.owner, recipe.bytes, &value);
            return prLayoutFontStyleCreate(tree, &value);
        }
        case PrLayoutGroup_Color: {
            PrLayoutColorStyle value = prLayoutColorStyleDefault();
            recipe.make(recipe.owner, recipe.bytes, &value);
            return prLayoutColorStyleCreate(tree, &value);
        }
        case PrLayoutGroup_Box: {
            PrLayoutBoxStyle value = prLayoutBoxStyleDefault();
            recipe.make(recipe.owner, recipe.bytes, &value);
            return prLayoutBoxStyleCreate(tree, &value);
        }
        case PrLayoutGroup_Decoration: {
            PrLayoutDecorationStyle value = prLayoutDecorationStyleDefault();
            recipe.make(recipe.owner, recipe.bytes, &value);
            return prLayoutDecorationStyleCreate(tree, &value);
        }
        case PrLayoutGroup_Effect: {
            PrLayoutEffectStyle value = prLayoutEffectStyleDefault();
            recipe.make(recipe.owner, recipe.bytes, &value);
            return prLayoutEffectStyleCreate(tree, &value);
        }
        case PrLayoutGroup_Flex: {
            PrLayoutFlexStyle value = prLayoutFlexStyleDefault();
            recipe.make(recipe.owner, recipe.bytes, &value);
            return prLayoutFlexStyleCreate(tree, &value);
        }
        case PrLayoutGroup_Table: {
            PrLayoutTableStyle value = prLayoutTableStyleDefault();
            recipe.make(recipe.owner, recipe.bytes, &value);
            return prLayoutTableStyleCreate(tree, &value);
        }
        case PrLayoutGroup_Grid: {
            PrLayoutGridStyle value = prLayoutGridStyleDefault();
            recipe.make(recipe.owner, recipe.bytes, &value);
            return prLayoutGridStyleCreate(tree, &value);
        }
        case PrLayoutGroup_Math: {
            PrLayoutMathStyle value = prLayoutMathStyleDefault();
            recipe.make(recipe.owner, recipe.bytes, &value);
            return prLayoutMathStyleCreate(tree, &value);
        }
        case PrLayoutGroup_Scroll: {
            PrLayoutScrollStyle value = prLayoutScrollStyleDefault();
            recipe.make(recipe.owner, recipe.bytes, &value);
            return prLayoutScrollStyleCreate(tree, &value);
        }
        default:
            PR_FATAL("a group recipe of no kind");
    }
}

// Makes the overlay's record, a layer that covers the whole root above everything in flow, and returns it with a
// reference that the context holds.
PrLayoutStyleIndex makeOverlayStyle(Ui* ui) {
    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_Block;
    box.position = PrLayoutPosition_Absolute;
    for (uint32_t side = 0; side < PrRectSide_Count; ++side)
        box.inset[side] = prLayoutLengthPx(0);
    box.zIndexed = 1;
    PrLayoutEffectStyle effects = prLayoutEffectStyleDefault();
    effects.zIndex = kUiOverlayLevel;
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleCreate(ui->tree, &box);
    record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleCreate(ui->tree, &effects);
    PrLayoutStyleIndex style = prLayoutStyleIntern(ui->tree, &record);
    prLayoutStyleRetain(ui->tree, style);
    return style;
}

// Sets the input flags of a node that the current round created (prUiSetFlags).
void setFlags(Ui* ui, PrLayoutNode node, PrUiFlags flags) {
    PR_ASSERT(ui->building);
    if (ui->roundDisables && disabledWithin(ui, prLayoutTreeFrameParent(ui->tree, node)))
        flags |= PrUiFlag_Disabled;
    ui->roundDisables = ui->roundDisables || (flags & PrUiFlag_Disabled) != 0;
    UiSlot& s = slotOf(ui, node);
    replaceFlags(ui, s);
    s.flags = flags;
    if ((flags & PrUiFlag_Scrollable) != 0 && !s.scrollable) {
        s.scrollable = true;
        ui->scrollables.push(node);
    }
    s.disabledRound = ui->roundId;
    s.disabled = (flags & PrUiFlag_Disabled) != 0;
}

// Returns the round's overlay, which the first call in a round creates (prUiOverlay).
PrLayoutNode overlayOf(Ui* ui) {
    PR_ASSERT(ui->building);
    if (ui->overlayRound == ui->roundId)
        return ui->overlay;
    PrLayoutNode root = kPrLayoutNodeNone;
    prLayoutTreeFrameRoots(ui->tree, &root, 1);
    PR_ASSERT(root != kPrLayoutNodeNone);
    if (ui->overlayStyle == 0)
        ui->overlayStyle = makeOverlayStyle(ui);
    ui->overlay = prLayoutTreeFrameElement(ui->tree, root, kUiOverlayKey, ui->overlayStyle);
    setFlags(ui, ui->overlay, PrUiFlag_Transparent);
    ui->overlayRound = ui->roundId;
    return ui->overlay;
}

// Returns a record that the context holds a reference to: `base` with its box group replaced by `box`.
PrLayoutStyleIndex boxedStyle(Ui* ui, PrLayoutStyleIndex base, const PrLayoutBoxStyle& box) {
    PrLayoutStyle record = prLayoutStyleRecord(ui->tree, base);
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(ui->tree, &box);
    PrLayoutStyleIndex style = prLayoutStyleIntern(ui->tree, &record);
    prLayoutStyleRetain(ui->tree, style);
    return style;
}

// Returns a box that is absolutely positioned at `at` px from its containing block's top left, as large as its content.
PrLayoutBoxStyle placedBox(PrVec2 at) {
    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_Block;
    box.position = PrLayoutPosition_Absolute;
    box.inset[PrRectSide_Left] = prLayoutLengthPx(at.x);
    box.inset[PrRectSide_Top] = prLayoutLengthPx(at.y);
    return box;
}

// Returns the box of a Dialog against `edge` of the overlay, on the left or the right for Start and End as the text
// goes right to left or not: inset by zero from the edge and from the edges beside it, so that it is as long as the
// edge.
PrLayoutBoxStyle edgeBox(PrUiDialogEdge edge, bool rtl) {
    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_Block;
    box.position = PrLayoutPosition_Absolute;
    PrRectSide side = PrRectSide_Top;
    if (edge == PrUiDialogEdge_Bottom)
        side = PrRectSide_Bottom;
    else if (edge == PrUiDialogEdge_Start || edge == PrUiDialogEdge_End)
        side = (edge == PrUiDialogEdge_End) != rtl ? PrRectSide_Right : PrRectSide_Left;
    bool across = side == PrRectSide_Left || side == PrRectSide_Right;
    box.inset[side] = prLayoutLengthPx(0);
    box.inset[across ? PrRectSide_Top : PrRectSide_Left] = prLayoutLengthPx(0);
    box.inset[across ? PrRectSide_Bottom : PrRectSide_Right] = prLayoutLengthPx(0);
    return box;
}

// Gives the node of the portal the record that places it at `at`, with the text that it inherits from its owner, if the
// node has no such record yet. Returns true if the record changed.
bool placePortal(Ui* ui, UiPortal& s, PrVec2 at) {
    // A Dialog against an edge of the overlay is placed by its edge, and a portal in its own viewport at its origin.
    bool inOverlay = s.desc.kind == PrUiPortalKind_Dialog && s.root == kPrLayoutNodeNone;
    PrUiDialogEdge edge = inOverlay ? s.desc.dialog.edge : PrUiDialogEdge(PrUiDialogEdge_None);
    if (s.style != 0 && s.at.x == at.x && s.at.y == at.y && s.edge == edge)
        return false;
    if (s.style != 0)
        prLayoutStyleRelease(ui->tree, s.style);
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Font] = s.font;
    record.groups[PrLayoutGroup_Color] = s.color;
    bool rtl = prLayoutFontStyleRecord(ui->tree, s.font).direction == PrTextDirection_Rtl;
    PrLayoutBoxStyle box = edge != PrUiDialogEdge_None ? edgeBox(edge, rtl) : placedBox(at);
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(ui->tree, &box);
    s.style = prLayoutStyleIntern(ui->tree, &record);
    prLayoutStyleRetain(ui->tree, s.style);
    s.at = at;
    s.edge = edge;
    return true;
}

// Returns the record of the element that covers the parent of the portal, a modal Dialog in the overlay: the desc's
// cover, over the whole overlay.
PrLayoutStyleIndex coverOf(Ui* ui, UiPortal& s) {
    if (s.cover != 0 && s.coverBase == s.desc.cover)
        return s.cover;
    if (s.cover != 0)
        prLayoutStyleRelease(ui->tree, s.cover);
    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_Block;
    box.position = PrLayoutPosition_Absolute;
    for (uint32_t side = 0; side < PrRectSide_Count; ++side)
        box.inset[side] = prLayoutLengthPx(0);
    s.cover = boxedStyle(ui, s.desc.cover, box);
    s.coverBase = s.desc.cover;
    return s.cover;
}

// Returns where the portal goes in the overlay, whose bounds are `area` in px of the main viewport, from the overlay's
// top left: a Popup against its anchor, and a Dialog centered, or at its placement's distance from the top. A Dialog
// against an edge is placed by the edge, and goes nowhere apart from it.
PrVec2 portalPlace(const UiPortal& s, PrRect area) {
    PrVec2 extent = s.extent;
    if (s.desc.kind == PrUiPortalKind_Popup) {
        PrRect r = prAppPopupRect(s.desc.placement, extent, area);
        return PrVec2{r.left - area.left, r.top - area.top};
    }
    if (s.desc.dialog.edge != PrUiDialogEdge_None)
        return PrVec2{};
    float x = (area.right - area.left - extent.x) / 2;
    float y = s.desc.dialog.top > 0 ? s.desc.dialog.top : (area.bottom - area.top - extent.y) / 2;
    return PrVec2{x > 0 ? x : 0, y > 0 ? y : 0};
}

// Frees the portals that the current round did not create, and puts the others in the round's order.
void sweepPortals(Ui* ui) {
    RawArray<UiPortal>& portals = ui->portals;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < portals.count; ++i) {
        UiPortal s = portals.data[i];
        if (s.round == ui->roundId) {
            portals.data[kept++] = s;
            continue;
        }
        if (s.style != 0)
            prLayoutStyleRelease(ui->tree, s.style);
        if (s.cover != 0)
            prLayoutStyleRelease(ui->tree, s.cover);
    }
    portals.count = kept;
    for (uint32_t i = 1; i < kept; ++i) {
        UiPortal moving = portals.data[i];
        uint32_t at = i;
        while (at > 0 && portals.data[at - 1].order > moving.order) {
            portals.data[at] = portals.data[at - 1];
            --at;
        }
        portals.data[at] = moving;
    }
}

// Makes the record of a portal's own root, a block that the portal's node is placed in, and returns it with a reference
// that the context holds.
PrLayoutStyleIndex makePortalRootStyle(Ui* ui) {
    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_Block;
    return boxedStyle(ui, 0, box);
}

// Outlines `node` in the overlay, if the node is in the tree and had a box at the last layout. `origin` is the top left
// of the overlay's box at the last layout, in viewport px.
void outlineDuplicate(Ui* ui, PrLayoutNode node, PrVec2 origin) {
    if (!prLayoutNodeIsValid(ui->tree, node))
        return;
    PrRect r = prLayoutRectToPx(prLayoutNodeBounds(ui->tree, node, PrLayoutCoordinates_Viewport));
    if (r.right <= r.left && r.bottom <= r.top)
        return;
    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_Block;
    box.boxSizing = PrLayoutBoxSizing_BorderBox;
    box.position = PrLayoutPosition_Absolute;
    box.inset[PrRectSide_Left] = prLayoutLengthPx(r.left - origin.x);
    box.inset[PrRectSide_Top] = prLayoutLengthPx(r.top - origin.y);
    box.width = prLayoutLengthPx(r.right - r.left);
    box.height = prLayoutLengthPx(r.bottom - r.top);
    PrLayoutDecorationStyle decoration = prLayoutDecorationStyleDefault();
    decoration.background = prColor16FromColor(kUiDuplicateFill);
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        box.border[side] = prLayoutUnitFromPx(kUiDuplicateWidth);
        decoration.borderColor[side] = prColor16FromColor(kUiDuplicateBorder);
        decoration.borderStyle[side] = PrDrawBorderStyle_Solid;
    }
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(ui->tree, &box);
    record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(ui->tree, &decoration);
    PrLayoutStyleIndex style = prLayoutStyleIntern(ui->tree, &record);
    PrLayoutNode outline = prLayoutTreeFrameElement(ui->tree, overlayOf(ui), 0, style);
    setFlags(ui, outline, PrUiFlag_SubtreeTransparent);
}

// Outlines both nodes of each key that the last commit reports as given twice (prLayoutTreeDuplicateKeys). A key given
// twice is a caller's error, which every application sees whichever library made the nodes.
void outlineDuplicates(Ui* ui) {
    PrLayoutDuplicateKey duplicates[kUiDuplicatesShown];
    uint32_t count = prLayoutTreeDuplicateKeys(ui->tree, duplicates, kUiDuplicatesShown);
    if (count == 0)
        return;
    PrRect overlay = prLayoutRectToPx(prLayoutNodeBounds(ui->tree, overlayOf(ui), PrLayoutCoordinates_Viewport));
    PrVec2 origin{overlay.left, overlay.top};
    for (uint32_t i = 0; i < count && i < kUiDuplicatesShown; ++i) {
        outlineDuplicate(ui, duplicates[i].first, origin);
        outlineDuplicate(ui, duplicates[i].second, origin);
    }
}

// Returns the identity of `parent` that the keys of its children mix: its key if it has one, its node otherwise, and 0
// for no parent. The two kinds of identity are mixed with different values, so that a key never equals a node.
uint64_t parentIdentity(const Ui* ui, PrLayoutNode parent) {
    if (parent == kPrLayoutNodeNone)
        return 0;
    uint64_t key = prLayoutNodeKey(ui->tree, parent);
    return key != 0 ? prHashMixKeys(key, 1) : prHashMixKeys(parent, 2);
}

// Creates the node of a portal of `key` under `parent`, its own root or the overlay, with record `style` and input
// `flags`.
PrLayoutNode portalNode(Ui* ui, PrLayoutNode parent, PrUiKey key, PrLayoutStyleIndex style, PrUiFlags flags) {
    uint64_t layoutKey = prHashMixKeys(parentIdentity(ui, parent), key);
    PrLayoutNode node = prLayoutTreeFrameElement(ui->tree, parent, layoutKey, style);
    if (flags != 0)
        setFlags(ui, node, flags);
    return node;
}

// Creates the round's portal of `key` with `desc` and input `flags` (prUiPortal), and returns its node.
PrLayoutNode createPortal(Ui* ui, PrUiKey key, const PrUiPortalDesc& desc, PrUiFlags flags) {
    UiPortal* found = nullptr;
    for (uint32_t i = 0; i < ui->portals.count && found == nullptr; ++i) {
        if (ui->portals.data[i].key == key)
            found = &ui->portals.data[i];
    }
    if (found == nullptr) {
        found = &ui->portals.emplace();
        *found = UiPortal{.opened = ui->roundId, .returnFocus = ui->focus};
    }
    UiPortal& s = *found;
    PR_ASSERT(s.round != ui->roundId);
    s.key = key;
    s.desc = desc;
    s.flags = flags;
    s.round = ui->roundId;
    s.order = ui->portalOrder++;
    PrLayoutTree* tree = ui->tree;
    // The portal's node inherits the text of its owner, its font, which holds the direction of the text, and its color,
    // as if the content were created under the owner.
    PrLayoutStyle owner = prLayoutStyleDefault();
    if (desc.owner != kPrLayoutNodeNone)
        owner = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, desc.owner));
    if (owner.groups[PrLayoutGroup_Font] != s.font || owner.groups[PrLayoutGroup_Color] != s.color) {
        s.font = owner.groups[PrLayoutGroup_Font];
        s.color = owner.groups[PrLayoutGroup_Color];
        if (s.style != 0)
            prLayoutStyleRelease(tree, s.style);
        s.style = 0;
    }
    if (ui->hosted) {
        // The portal's node is at the top left of its own viewport, which is as large as the node.
        if (ui->portalRootStyle == 0)
            ui->portalRootStyle = makePortalRootStyle(ui);
        s.root = prLayoutTreeFrameElement(tree, kPrLayoutNodeNone, prHashMixKeys(key, kUiPortalRootKey),
            ui->portalRootStyle);
        setFlags(ui, s.root, PrUiFlag_Transparent);
        placePortal(ui, s, PrVec2{});
        s.node = portalNode(ui, s.root, key, s.style, flags);
    } else {
        s.root = kPrLayoutNodeNone;
        PrLayoutNode overlay = overlayOf(ui);
        if (desc.kind == PrUiPortalKind_Dialog && desc.modal) {
            PrLayoutNode cover = prLayoutTreeFrameElement(tree, overlay, prHashMixKeys(key, kUiPortalCoverKey),
                coverOf(ui, s));
            setFlags(ui, cover, 0);
        }
        // The portal goes where its last extent placed it. The layout of the round places it again by the extent that
        // it gives (layoutRound). A portal that no layout has measured goes at the origin of the overlay, where it has
        // the most room to take its extent.
        PrVec2 at = s.extent.x > 0 || s.extent.y > 0 ? s.at : PrVec2{};
        placePortal(ui, s, at);
        s.node = portalNode(ui, overlay, key, s.style, flags);
    }
    UiSlot& slot = slotOf(ui, s.node);
    slot.owner = desc.owner;
    slot.ownerRound = ui->roundId;
    return s.node;
}

// Returns the id of `node`, the `index`th child of its parent: its key, which composes the parent's identity
// (prUiLayoutKey), or else the parent's identity, with a bit flipped to keep it apart from the keys, mixed with that
// index.
uint64_t nodeIdAt(const Ui* ui, PrLayoutNode node, uint32_t index) {
    uint64_t key = prLayoutNodeKey(ui->tree, node);
    return key != 0 ? key : prHashMixKeys(parentIdentity(ui, prLayoutNodeParent(ui->tree, node)) ^ 1, index);
}

// Returns the id of `node` (nodeIdAt).
uint64_t nodeId(const Ui* ui, PrLayoutNode node) {
    uint32_t index = 0;
    if (prLayoutNodeKey(ui->tree, node) == 0) {
        for (PrLayoutNode at = prLayoutNodePreviousSibling(ui->tree, node); at != kPrLayoutNodeNone;
                at = prLayoutNodePreviousSibling(ui->tree, at))
            ++index;
    }
    return nodeIdAt(ui, node, index);
}

// Returns the node below `node`, or `node` itself, whose id is `id`, or none.
PrLayoutNode nodeWithIdBelow(const Ui* ui, PrLayoutNode node, uint32_t index, uint64_t id) {
    if (nodeIdAt(ui, node, index) == id)
        return node;
    uint32_t at = 0;
    for (PrLayoutNode child = prLayoutNodeFirstChild(ui->tree, node); child != kPrLayoutNodeNone;
            child = prLayoutNodeNextSibling(ui->tree, child), ++at) {
        PrLayoutNode found = nodeWithIdBelow(ui, child, at, id);
        if (found != kPrLayoutNodeNone)
            return found;
    }
    return kPrLayoutNodeNone;
}

// Returns the node of the committed round whose id is `id` (nodeIdAt), or none. A keyed node is found by its key; an
// unkeyed one by a walk of the viewports' nodes.
PrLayoutNode nodeWithId(const Ui* ui, uint64_t id) {
    if (id == 0)
        return kPrLayoutNodeNone;
    PrLayoutNode keyed = prLayoutNodeFromKey(ui->tree, id);
    if (keyed != kPrLayoutNodeNone)
        return keyed;
    PrLayoutNode root = prLayoutTreeRoot(ui->tree);
    PrLayoutNode found = root != kPrLayoutNodeNone ? nodeWithIdBelow(ui, root, 0, id) : kPrLayoutNodeNone;
    for (uint32_t i = 0; found == kPrLayoutNodeNone && i < ui->portals.count; ++i) {
        PrLayoutNode portal = ui->portals.data[i].root;
        if (portal != kPrLayoutNodeNone && prLayoutNodeParent(ui->tree, portal) == kPrLayoutNodeNone)
            found = nodeWithIdBelow(ui, portal, 0, id);
    }
    return found;
}

// Releases the sources of the events that the last round routed.
void releaseRetained(Ui* ui) {
    for (uint32_t i = 0; i < ui->retained.count; ++i)
        prAppEventRelease(ui->retained.data[i].app, &ui->retained.data[i].event);
    ui->retained.clear();
}

// Begins a round. Takes over what the previous round passed to the next, and finds the node under the pointer in the
// committed tree.
void beginRound(Ui* ui, uint32_t index, const PrUiFrameDesc* desc) {
    ++ui->roundId;
    ui->roundDisables = false;
    ui->round = PrUiRound{.time = desc->time, .delta = index == 0 ? desc->delta : 0, .index = index};
    ui->time = desc->time;
    if (prClockTimeIsNone(ui->timelineOrigin))
        ui->timelineOrigin = desc->time;
    ui->routed.clear();
    ui->wheels.clear();
    ui->contexts.clear();
    ui->titleBarParts.clear();
    ui->block = 0;
    ui->blockUsed = 0;
    ui->transitioned = false;
    ui->measured.clear();
    ui->keyed = UiClaim{};
    ui->keyedRepeat = false;
    ui->keyActivated = kPrLayoutNodeNone;
    ui->menuRequested = kPrLayoutNodeNone;
    ui->dropped = kPrLayoutNodeNone;
    releaseRetained(ui);
    ui->dropEnded = false;
    ui->exportEnded = false;
    ui->tweening = false;
    for (uint32_t b = 0; b < kUiButtons; ++b) {
        ui->clicked[b] = kPrLayoutNodeNone;
        ui->pressedRound[b] = false;
        UiButton& button = ui->buttons[b];
        button.delta = PrVec2{};
        button.released = false;
        button.cancelled = false;
        if (!button.dragging)
            button.node = kPrLayoutNodeNone;
    }
    RawArray<PrLayoutNode> swap = ui->activations;
    ui->activations = ui->nextActivations;
    ui->nextActivations = swap;
    ui->nextActivations.clear();
    ui->hovered = ui->hasPointer ? hitAt(ui, ui->pointerViewport, ui->pointer) : kPrLayoutNodeNone;
    ui->portalOrder = 0;
    // A change that was due by now reaches its node in this round.
    uint32_t pending = 0;
    for (uint32_t i = 0; i < ui->motions.count; ++i) {
        UiMotion m = ui->motions.data[i];
        if (m.time <= ui->time)
            touchNode(ui, m.node, ui->roundId);
        else
            ui->motions.data[pending++] = m;
    }
    ui->motions.count = pending;
    // The record cache's positions start again with the round's first lookup.
    ui->records.slot = kPrLayoutFrameCursorEnd;
    ui->records.calls = 0;
    ui->records.at = kUiNone;
    ageGroups(ui);
}

// Builds the title bar regions of the output from the parts that the last round marked, at their bounds in the latest
// layout. The controls within a Drag part become Client regions after it.
void buildTitleBarRegions(Ui* ui) {
    ui->titleBarRegions.clear();
    for (uint32_t i = 0; i < ui->titleBarParts.count; ++i) {
        const UiTitleBarPart& part = ui->titleBarParts.data[i];
        PrRect rect = prLayoutRectToPx(prLayoutNodeBounds(ui->tree, part.node, PrLayoutCoordinates_Viewport));
        ui->titleBarRegions.push(PrAppTitleBarRegion{.rect = rect, .kind = part.kind});
        if (part.kind != PrAppTitleBarRegionKind_Drag)
            continue;
        for (uint32_t s = 0; s < ui->slots.count; ++s) {
            const UiSlot& slot = ui->slots.data[s];
            bool control = slot.flagsRound == ui->roundId && (slot.flags & (PrUiFlag_Pressable | PrUiFlag_Focusable)) != 0;
            // A node with a region of its own, such as a window button, takes no Client region.
            bool declared = false;
            for (uint32_t j = 0; j < ui->titleBarParts.count && !declared; ++j)
                declared = ui->titleBarParts.data[j].node == slot.node;
            if (!control || declared)
                continue;
            PrLayoutNode at = parentOf(ui, slot.node);
            while (at != kPrLayoutNodeNone && at != part.node)
                at = parentOf(ui, at);
            if (at == part.node) {
                PrRect bounds = prLayoutRectToPx(prLayoutNodeBounds(ui->tree, slot.node, PrLayoutCoordinates_Viewport));
                ui->titleBarRegions.push(PrAppTitleBarRegion{.rect = bounds, .kind = PrAppTitleBarRegionKind_Client});
            }
        }
    }
}

// Routes queued events until the round reaches its second transition. A Drop event hands its source's reference to the
// round.
void routeQueue(Ui* ui) {
    if (ui->built == 0)
        return;
    bool settling = ui->focusSettling;
    ui->focusSettling = false;
    while (ui->consumed < ui->queue.count) {
        const UiQueued& queued = ui->queue.data[ui->consumed];
        // While focus settles, the keys and the events that follow them wait for the next round, in order.
        if (settling && isKeyboard(queued.event.kind))
            break;
        bool transition = isTransition(queued.event.kind);
        if (transition && ui->transitioned)
            break;
        ui->transitioned = ui->transitioned || transition;
        PrAppEvent event = queued.event;
        PrStringView text = prAppEventText(&event);
        if (text.size != 0)
            prAppEventSetText(&event, PrStringView{ui->queueText.data + queued.textStart, text.size});
        ++ui->consumed;
        if (queued.retainer != nullptr)
            ui->retained.push(UiRetained{.app = queued.retainer, .event = queued.event});
        if (queued.target != kPrLayoutNodeNone)
            deliver(ui, queued.target, event);
        else
            route(ui, queued.viewport, event);
    }
}

// Moves focus into each portal that the round opened and that takes focus, unless focus is in it already: to its
// FocusDefault node, or else to its first Focusable node, which scrolls into view, or else to its first node that a
// press focuses, so that the keys that the portal claims reach it. It runs on the committed tree of the round, which
// holds the portal's content, and asks for a round whose build sees the new focus.
void enterPortals(Ui* ui) {
    for (const UiPortal& portal : ui->portals) {
        if (portal.opened != ui->roundId || !portal.desc.takesFocus || within(ui, ui->focus, portal.node))
            continue;
        PrLayoutNode entry = stepWhere(ui, kPrLayoutNodeNone, portal.node, PrUiStep_First, false,
            [&](PrLayoutNode at) { return takes(ui, at, PrUiFlag_Focusable) && takes(ui, at, PrUiFlag_FocusDefault); });
        if (entry == kPrLayoutNodeNone)
            entry = focusStep(ui, kPrLayoutNodeNone, portal.node, PrUiStep_First, false);
        if (entry == kPrLayoutNodeNone && takes(ui, portal.node, PrUiFlag_PressFocus))
            entry = portal.node;
        if (entry == kPrLayoutNodeNone) {
            entry = stepWhere(ui, kPrLayoutNodeNone, portal.node, PrUiStep_First, false,
                [&](PrLayoutNode at) { return takes(ui, at, PrUiFlag_PressFocus); });
        }
        if (entry == kPrLayoutNodeNone)
            continue;
        focusByKey(ui, entry);
        ui->focusSettling = true;
        ui->roundRequested = true;
    }
}

// Ends a round's build. Resolves focus, capture and the cursor against the nodes that the build declared, and frees the
// states that it did not ask for.
void endRound(Ui* ui) {
    auto declaredTaking = [&](PrLayoutNode node, PrUiFlags flag) {
        const UiSlot* s = findSlot(ui, node);
        return s != nullptr && s->flagsRound == ui->roundId && (s->flags & flag) != 0 && (s->flags & PrUiFlag_Disabled) == 0;
    };
    PrLayoutNode focused = ui->focus;
    bool requested = ui->focusRequested;
    if (ui->focusRequested) {
        // A request focuses any node that a press focuses. Tab traversal focuses only a Focusable node.
        bool takes = declaredTaking(ui->focusRequest, PrUiFlag_Focusable | PrUiFlag_PressFocus);
        ui->focus = takes ? ui->focusRequest : kPrLayoutNodeNone;
        ui->focusRequested = false;
    }
    // A portal that the round closed or made inert with focus inside it, such as a menu or a dialog, gives focus back
    // to the node that had it when the portal opened, unless the round asked for focus elsewhere. So the keyboard
    // returns to where it was. A portal that closes with its parent, such as a submenu with its menu, gives focus to
    // the parent, which passes it on in turn.
    for (uint32_t i = ui->portals.count; !requested && i-- > 0;) {
        const UiPortal& portal = ui->portals.data[i];
        bool leaving = portal.round != ui->roundId || (portal.flags & PrUiFlag_Disabled) != 0;
        if (leaving && !declaredTaking(ui->focus, PrUiFlag_Focusable | PrUiFlag_PressFocus) &&
                within(ui, ui->focus, portal.node))
            ui->focus = portal.returnFocus;
    }
    if (!declaredTaking(ui->focus, PrUiFlag_Focusable | PrUiFlag_PressFocus))
        ui->focus = kPrLayoutNodeNone;
    // A focus group remembers its item that has focus, for Tab traversal to return to (groupEntry).
    if (ui->focus != kPrLayoutNodeNone) {
        PrLayoutNode group = focusGroupOf(ui, ui->focus);
        if (group != kPrLayoutNodeNone)
            slotOf(ui, group).groupFocus = ui->focus;
    }
    // The build of the round claimed keys for the focus that it saw, so keys wait for a build that sees the new focus.
    ui->focusSettling = ui->focus != focused;
    for (uint32_t b = 0; b < kUiButtons; ++b) {
        UiButton& button = ui->buttons[b];
        if (button.capture != kPrLayoutNodeNone && !declaredTaking(button.capture, PrUiFlag_Pressable)) {
            button.capture = kPrLayoutNodeNone;
            endDrag(button, false);
            if (b == 0 && !ui->payload.external)
                ui->payload = UiCarry{};
        }
    }
    // While a node holds the primary press, its cursor stays wherever the pointer goes, as a drag's does. Over a
    // scrollbar, or while it holds a thumb, the pointer is an arrow.
    ui->cursor = PrAppCursor_Arrow;
    bool scrollbar = ui->scrollbar.over || ui->scrollbar.dragging;
    PrLayoutNode from = ui->buttons[0].capture != kPrLayoutNodeNone ? ui->buttons[0].capture : ui->hovered;
    if (scrollbar)
        from = kPrLayoutNodeNone;
    bool asked = false;
    // Text that a press would select shows the text cursor: selectable text that no node around it presses, unless a
    // node around it asks for a cursor of its own; and so does any place while a press drags the selection.
    bool selects = from != kPrLayoutNodeNone && prLayoutNodeIsValid(ui->tree, from) &&
        prLayoutNodeKind(ui->tree, from) == PrLayoutNodeKind_Text &&
        userSelectOf(ui, from, ui->roundId, nullptr) != PrUiUserSelect_None;
    for (PrLayoutNode at = from; at != kPrLayoutNodeNone; at = parentOf(ui, at)) {
        const UiSlot* s = findSlot(ui, at);
        if (s != nullptr && s->cursorRound == ui->roundId) {
            ui->cursor = s->cursor;
            asked = true;
            break;
        }
        selects = selects && !declaredTaking(at, PrUiFlag_Pressable);
    }
    if (!scrollbar && ((!asked && selects) || ui->selection.dragging))
        ui->cursor = PrAppCursor_Text;
    sweepStates(ui);
    sweepPortals(ui);
    // A subtree that the round kept claims the keys and makes the drop targets that its build did.
    for (uint32_t i = 0; i < ui->lastClaims.count; ++i) {
        const UiSlot* s = findSlot(ui, ui->lastClaims.data[i].node);
        if (s != nullptr && s->keptRound == ui->roundId)
            ui->claims.push(ui->lastClaims.data[i]);
    }
    for (uint32_t i = 0; i < ui->lastDropTargets.count; ++i) {
        const UiSlot* s = findSlot(ui, ui->lastDropTargets.data[i].node);
        if (s != nullptr && s->keptRound == ui->roundId)
            ui->dropTargets.push(ui->lastDropTargets.data[i]);
    }
    // ...and keeps the tracks that its build made.
    for (const UiTrack& last : ui->lastTracks) {
        const UiSlot* s = findSlot(ui, last.track.node);
        if (s == nullptr || s->keptRound != ui->roundId)
            continue;
        ui->tracks.push(UiTrack{.track = last.track, .first = ui->keyframes.count});
        ui->keyframes.append(ui->lastKeyframes.data + last.first, last.track.keyframeCount);
    }
    RawArray<UiTrack> tracks = ui->lastTracks;
    ui->lastTracks = ui->tracks;
    ui->tracks = tracks;
    ui->tracks.clear();
    RawArray<PrLayoutKeyframe> keyframes = ui->lastKeyframes;
    ui->lastKeyframes = ui->keyframes;
    ui->keyframes = keyframes;
    ui->keyframes.clear();
    RawArray<UiClaim> claims = ui->lastClaims;
    ui->lastClaims = ui->claims;
    ui->claims = claims;
    ui->claims.clear();
    ui->lastKeyRoot = ui->keyRoot;
    ui->keyRoot = kPrLayoutNodeNone;
    RawArray<UiDropTarget> targets = ui->lastDropTargets;
    ui->lastDropTargets = ui->dropTargets;
    ui->dropTargets = targets;
    ui->dropTargets.clear();
    ui->dropOver = ui->payload.carried ? dropTargetOf(ui, ui->hovered) : kPrLayoutNodeNone;
    showSelection(ui);
}

// Orders the round's routed events by node, so that the events of each node form one contiguous range. Each node's
// events stay in the order they were routed.
void groupRouted(Ui* ui) {
    RawArray<UiRouted>& routed = ui->routed;
    for (uint32_t i = 1; i < routed.count; ++i) {
        UiRouted moving = routed.data[i];
        uint32_t at = i;
        // A node's first event determines where its group goes, so the groups stay in the order of their first events.
        uint32_t first = 0;
        while (first < at && routed.data[first].node != moving.node)
            ++first;
        if (first == at)
            continue;
        uint32_t end = first;
        while (end < at && routed.data[end].node == moving.node)
            ++end;
        prMemMove(&routed.data[end + 1], &routed.data[end], size_t(at - end) * sizeof(UiRouted));
        routed.data[end] = moving;
    }
    ui->events.clear();
    for (uint32_t i = 0; i < routed.count; ++i)
        ui->events.push(routed.data[i].event);
}

// Removes the events that the frame routed from the queue, and keeps the events after them.
void compactQueue(Ui* ui) {
    uint32_t kept = 0;
    uint32_t text = 0;
    for (uint32_t i = ui->consumed; i < ui->queue.count; ++i) {
        UiQueued queued = ui->queue.data[i];
        uint32_t size = uint32_t(prAppEventText(&queued.event).size);
        if (size != 0)
            prMemMove(ui->queueText.data + text, ui->queueText.data + queued.textStart, size);
        queued.textStart = text;
        text += size;
        ui->queue.data[kept++] = queued;
    }
    ui->queue.count = kept;
    ui->queueText.resize(text);
    ui->consumed = 0;
}

// Lays out the round: the first root that the build created in the main viewport, of `extent`, and the root of each
// portal's own viewport. Then takes each portal's extent, which places it in the next round.
void layoutRound(Ui* ui, PrLayoutVec extent) {
    ui->roots.clear();
    PrLayoutViewport viewport{.root = kPrLayoutNodeNone, .extent = extent};
    prLayoutTreeFrameRoots(ui->tree, &viewport.root, 1);
    PrLayoutVec portalExtent = prLayoutVecFromPx(ui->portalExtent);
    for (uint32_t i = 0; i < ui->portals.count; ++i) {
        const UiPortal& s = ui->portals.data[i];
        if (s.root != kPrLayoutNodeNone)
            ui->roots.push(PrLayoutRoot{.node = s.root, .extent = portalExtent});
    }
    prLayoutTreeLayout(ui->tree, &viewport, ui->roots.data, ui->roots.count);
    // Each portal in the overlay goes where its extent puts it, against the bounds of the main root, which the overlay
    // fills. A portal that moves is laid out again. That layout places the portal and nothing else. A Popup against a
    // node takes the node's bounds, after the portals before it, which it may be in, have moved.
    PrRect area = prLayoutRectToPx(prLayoutNodeBounds(ui->tree, viewport.root, PrLayoutCoordinates_Viewport));
    bool moved = false;
    for (uint32_t i = 0; i < ui->portals.count; ++i) {
        UiPortal& s = ui->portals.data[i];
        PrLayoutNode anchor = s.desc.anchor;
        if (anchor != kPrLayoutNodeNone && prLayoutNodeIsValid(ui->tree, anchor)) {
            if (moved)
                prLayoutTreeLayout(ui->tree, &viewport, ui->roots.data, ui->roots.count);
            moved = false;
            s.desc.placement.anchor =
                prLayoutRectToPx(prLayoutNodeBounds(ui->tree, anchor, PrLayoutCoordinates_Viewport));
        }
        PrRect bounds = prLayoutRectToPx(prLayoutNodeBounds(ui->tree, s.node, PrLayoutCoordinates_Layout));
        s.extent = PrVec2{bounds.right - bounds.left, bounds.bottom - bounds.top};
        if (s.root == kPrLayoutNodeNone && placePortal(ui, s, portalPlace(s, area))) {
            prLayoutNodeSetStyle(ui->tree, s.node, s.style);
            moved = true;
        }
    }
    if (moved)
        prLayoutTreeLayout(ui->tree, &viewport, ui->roots.data, ui->roots.count);
}

// Returns the extent of `node` in the tree's latest layout.
PrLayoutVec extentOf(const Ui* ui, PrLayoutNode node) {
    PrLayoutRect bounds = prLayoutNodeBounds(ui->tree, node, PrLayoutCoordinates_Layout);
    return PrLayoutVec{bounds.right - bounds.left, bounds.bottom - bounds.top};
}

// Returns the extent of the scrollport of `node` in the tree's latest layout, or zero if it is not a scroll container.
PrLayoutVec portOf(const Ui* ui, PrLayoutNode node) {
    PrLayoutScrollInfo info{};
    if (!prLayoutNodeScrollInfo(ui->tree, node, &info) || !info.scrollContainer)
        return PrLayoutVec{};
    return info.portExtent;
}

// Returns how far `node` scrolls along each axis in the tree's latest layout: the length of its scroll range, as far as
// a unit reaches, or zero if it is not a scroll container.
PrLayoutVec rangeOf(const Ui* ui, PrLayoutNode node) {
    PrLayoutScrollInfo info{};
    if (!prLayoutNodeScrollInfo(ui->tree, node, &info) || !info.scrollContainer)
        return PrLayoutVec{};
    const PrLayoutScrollRange& r = info.range;
    return prLayoutScrollVecToVec(PrLayoutScrollVec{r.right - r.left, r.bottom - r.top});
}

// Returns the extent that `m` reads, in the tree's latest layout.
PrLayoutVec measureOf(const Ui* ui, const UiMeasured& m) {
    switch (m.measure) {
        case UiMeasure_Port: return portOf(ui, m.node);
        case UiMeasure_Range: return rangeOf(ui, m.node);
        default: return extentOf(ui, m.node);
    }
}

// Reads what `what` measures of `node`, which the round depends on along `axes`, and returns it.
PrLayoutVec measure(Ui* ui, PrLayoutNode node, PrUiAxisFlags axes, UiMeasure what) {
    PR_ASSERT(ui->building);
    UiMeasured m{.node = node, .axes = axes, .measure = what};
    m.extent = measureOf(ui, m);
    ui->measured.push(m);
    if (trackingOf(ui, node) != nullptr)
        ui->extentReads.push(m);
    return m.extent;
}

// Returns true if the round's layout gave a node another extent than the round read (prUiExtent).
bool remeasured(const Ui* ui) {
    for (uint32_t i = 0; i < ui->measured.count; ++i) {
        const UiMeasured& m = ui->measured.data[i];
        if (extentMoved(m, measureOf(ui, m)))
            return true;
    }
    return false;
}

// Returns true if a change on `node` would be seen: the node was shown at the last layout or has not been laid out yet.
bool motionShows(const Ui* ui, PrLayoutNode node) {
    PrLayoutRect bounds = prLayoutNodeBounds(ui->tree, node, PrLayoutCoordinates_Viewport);
    bool laidOut = bounds.right.raw > bounds.left.raw || bounds.bottom.raw > bounds.top.raw;
    PrLayoutRect shown = prLayoutNodeShownBounds(ui->tree, node);
    return !laidOut || shown.right.raw > shown.left.raw;
}

// Cancels the pending read of the clipboard, if there is one.
void cancelPaste(Ui* ui) {
    if (ui->pasteRead && ui->window != nullptr)
        prAppCancel(prAppWindowApp(ui->window), ui);
    ui->pasteRead = false;
}

// Queues the clipboard's text as a Paste event for the control that asked for it, and requests the frame that routes
// it. A read that fails pastes nothing, and a clipboard without text pastes the empty string (prUiPaste).
void pasteRead(void* PR_NULLABLE context, PrStatus status, PrStringView text) {
    Ui* ui = static_cast<Ui*>(context);
    ui->pasteRead = false;
    if (status != PrStatus_Ok)
        return;
    UiQueued queued{
        .event = {.kind = PrAppEventKind_Paste, .time = ui->time, .input = {.text = PrStringView{nullptr, text.size}}},
        .textStart = ui->queueText.count,
        .target = ui->pasteTarget,
    };
    if (text.size != 0)
        ui->queueText.append(text.data, uint32_t(text.size));
    ui->queue.push(queued);
    if (ui->window != nullptr)
        prAppWindowRequestFrame(ui->window);
}

// Lists `node` among the tracked builds directly inside the innermost tracked build, unless that build is a round's
// keeping of its node, whose list holds.
void listInner(Ui* ui, PrLayoutNode node) {
    if (ui->tracking.count != 0 && !ui->tracking.last().keeping)
        ui->inner.push(node);
}

// Notes that a check of a keep failed: the condition of `kind`, in the record of the tracked build of `at`, on the node
// `read` that the build read. Returns false.
bool missed(Ui* ui, PrUiKeepMissKind kind, PrLayoutNode at, PrLayoutNode read = kPrLayoutNodeNone) {
    ui->miss = PrUiKeepMiss{.node = kPrLayoutNodeNone, .at = at, .read = read, .kind = kind};
    return false;
}

// Tells the function that hears misses that the round did not keep `node`, for the last check that failed. `pub` is the
// context that the function receives. Returns false.
bool reportMiss(Ui* ui, PrUi* pub, PrLayoutNode node) {
    if (ui->keepMissFn == nullptr)
        return false;
    PrUiKeepMiss miss = ui->miss;
    miss.node = node;
    ui->keepMissFn(ui->keepMissContext, pub, &miss);
    return false;
}

// Returns the record of the last tracked build of `node`, or null.
const UiKeepRecord* PR_NULLABLE keepRecord(Ui* ui, PrLayoutNode node) {
    UiState* state = findState(ui, node, &kUiOwner, UiStateKey_Keep);
    return state != nullptr ? static_cast<const UiKeepRecord*>(state->data) : nullptr;
}

// Returns true if the offset of the node of `hold` is within the hold's range on each axis.
bool scrollWithin(const Ui* ui, const UiScrollHold& hold) {
    PrLayoutScrollVec offset = prLayoutNodeScroll(ui->tree, hold.node);
    return offset.x >= hold.low.x && offset.x <= hold.high.x && offset.y >= hold.low.y && offset.y <= hold.high.y;
}

// Returns true if what the tracked build of `node` owns has not changed since `record` was made, as the subtree of
// `kept` is kept around it: the node's own part, what it read of other nodes and of the context's global values, and
// the contexts that it read from above it. A context that a node of the subtree of `kept` provided is as it was,
// because the build that provided it is kept too. If `node` is `kept`, the node was created in this round, under the
// parent that the round gave it.
bool ownHolds(Ui* ui, PrLayoutNode node, const UiKeepRecord& record, PrLayoutNode kept) {
    const UiSlot* s = findSlot(ui, node);
    if (record.round < ui->resetRound)
        return missed(ui, PrUiKeepMissKind_Reset, node);
    if (record.outside)
        return missed(ui, PrUiKeepMissKind_Outside, node);
    if (record.timed)
        return missed(ui, PrUiKeepMissKind_Timed, node);
    if (s == nullptr)
        return missed(ui, PrUiKeepMissKind_Unbuilt, node);
    if (s->changeRound > record.round)
        return missed(ui, PrUiKeepMissKind_Reached, node);
    if (node == kept && disabledWithin(ui, prLayoutTreeFrameParent(ui->tree, node)) != record.disabled)
        return missed(ui, PrUiKeepMissKind_Disabled, node);
    if (record.pressOutside && ui->pressRound > record.round)
        return missed(ui, PrUiKeepMissKind_Press, node);
    for (uint32_t i = 0; i < record.nodeCount; ++i) {
        UiNodeRead read = record.nodes[i];
        const UiSlot* r = findSlot(ui, read.node);
        uint32_t changed = r == nullptr ? 0 : read.events ? r->eventsRound : r->stateRound;
        if (!prLayoutNodeIsValid(ui->tree, read.node) || changed > record.round)
            return missed(ui, PrUiKeepMissKind_State, node, read.node);
    }
    for (uint32_t i = 0; i < record.extentCount; ++i) {
        const UiMeasured& read = record.extents[i];
        if (!prLayoutNodeIsValid(ui->tree, read.node) || extentMoved(read, measureOf(ui, read)))
            return missed(ui, PrUiKeepMissKind_Extent, node, read.node);
    }
    for (uint32_t i = 0; i < record.scrollCount; ++i) {
        const UiScrollHold& hold = record.scrolls[i];
        if (!prLayoutNodeIsValid(ui->tree, hold.node) || !scrollWithin(ui, hold))
            return missed(ui, PrUiKeepMissKind_Scroll, node, hold.node);
    }
    // What the kept build read, the round reads too, so that a layout that changes it runs another round.
    for (uint32_t i = 0; i < record.extentCount; ++i)
        ui->measured.push(record.extents[i]);
    for (uint32_t i = 0; i < record.count; ++i) {
        UiContextRead read = record.reads[i];
        if (node != kept && prLayoutNodeIsValid(ui->tree, read.provider) && owned(ui, read.provider, kept))
            continue;
        if (!readHolds(ui, kept, read, &read.index))
            return missed(ui, PrUiKeepMissKind_Context, node, read.provider);
    }
    return true;
}

// Returns true if each context that a build of the subtree of the record's node read from above the node holds, as the
// subtree of `kept` is kept around it. A context that a node of the subtree of `kept` provided holds, as ownHolds says.
bool subtreeReadsHold(Ui* ui, const UiKeepRecord& record, PrLayoutNode node, PrLayoutNode kept) {
    for (uint32_t i = 0; i < record.subtreeCount; ++i) {
        UiContextRead read = record.subtree[i];
        if (node != kept && prLayoutNodeIsValid(ui->tree, read.provider) && owned(ui, read.provider, kept))
            continue;
        if (!readHolds(ui, kept, read, &read.index))
            return missed(ui, PrUiKeepMissKind_Context, node, read.provider);
    }
    return true;
}

// Returns true if nothing that the tracked build of `node` made has changed, as the subtree of `kept`, which holds it,
// is kept: what it owns, what its library says it reads, and every tracked build inside it. A subtree that held at the
// context's epoch holds while its contexts do.
bool wholeHolds(Ui* ui, PrUi* pub, PrLayoutNode node, PrLayoutNode kept) {
    UiKeepRecord* record = const_cast<UiKeepRecord*>(keepRecord(ui, node));
    if (record == nullptr)
        return missed(ui, PrUiKeepMissKind_Unbuilt, node);
    if (record->held == ui->epoch)
        return subtreeReadsHold(ui, *record, node, kept);
    if (!ownHolds(ui, node, *record, kept))
        return false;
    if (record->type != nullptr && record->type->holds != nullptr && !record->type->holds(record->context, pub, node))
        return missed(ui, PrUiKeepMissKind_Library, node);
    for (uint32_t i = 0; i < record->innerCount; ++i) {
        if (!wholeHolds(ui, pub, record->inner[i], kept))
            return false;
    }
    record->held = ui->epoch;
    return true;
}

// Sets the contexts that the builds of the subtree of `node` read from above the node, from its own build's reads and
// those of the tracked builds directly inside it.
void gatherSubtreeReads(Ui* ui, PrLayoutNode node, UiKeepRecord& record) {
    RawArray<UiContextRead>& reads = ui->subtreeReads;
    reads.clear();
    reads.append(record.reads, record.count);
    for (uint32_t i = 0; i < record.innerCount; ++i) {
        const UiKeepRecord* inner = keepRecord(ui, record.inner[i]);
        for (uint32_t k = 0; inner != nullptr && k < inner->subtreeCount; ++k) {
            const UiContextRead& read = inner->subtree[k];
            if (prLayoutNodeIsValid(ui->tree, read.provider) && under(ui, read.provider, node))
                continue;
            bool known = false;
            for (uint32_t j = 0; j < reads.count && !known; ++j) {
                const UiContextRead& r = reads.data[j];
                known = r.owner == read.owner && r.key == read.key && r.provider == read.provider;
            }
            if (!known)
                reads.push(read);
        }
    }
    copyRecord(reinterpret_cast<void**>(&record.subtree), &record.subtreeCount, reads.data, reads.count,
        uint32_t(sizeof(UiContextRead)));
}

// Keeps the subtree of `root`, the node of a kept build or of a portal that it owns, which the frame just created as
// the continuation of its committed node, but for the parts among `ui->parts` from `begin` to `end` under it, which
// their libraries build again in their places.
void keepAround(Ui* ui, PrUi* pub, PrLayoutNode root, uint32_t begin, uint32_t end) {
    PrLayoutNode after = kPrLayoutNodeNone;
    for (uint32_t i = begin; i < end; ++i) {
        PrLayoutNode part = ui->parts.data[i];
        if (!within(ui, part, root))
            continue;
        uint32_t kept = prLayoutTreeFrameKeepChildren(ui->tree, root, after, part);
        PR_ASSERT(kept != kPrLayoutFrameKeepFailed);
        keepSlots(ui);
        const UiKeepRecord& built = *keepRecord(ui, part);
        built.type->rebuild(built.context, pub, part);
        after = part;
    }
    uint32_t kept = prLayoutTreeFrameKeepChildren(ui->tree, root, after, kPrLayoutNodeNone);
    PR_ASSERT(kept != kPrLayoutFrameKeepFailed);
    keepSlots(ui);
}

// Creates again each portal that the tracked build of `node` owns, as the build created it, and keeps its subtree, but
// for the parts among `ui->parts` from `begin` to `end` in it, which their libraries build again.
void keepOwnPortals(Ui* ui, PrUi* pub, PrLayoutNode node, uint32_t begin, uint32_t end) {
    // The record's array stays as it is while the parts build, and the record itself may move.
    const UiKeepRecord& record = *keepRecord(ui, node);
    const UiBuiltPortal* portals = record.portals;
    uint32_t count = record.portalCount;
    for (uint32_t i = 0; i < count; ++i) {
        const UiBuiltPortal& p = portals[i];
        keepAround(ui, pub, createPortal(ui, p.key, p.desc, p.flags), begin, end);
    }
}

// Creates again each portal that the tracked build of `node` and the tracked builds inside it own, and keeps its
// subtree, as a round keeps the build whole.
void keepPortals(Ui* ui, PrUi* pub, PrLayoutNode node) {
    keepOwnPortals(ui, pub, node, 0, 0);
    const UiKeepRecord& record = *keepRecord(ui, node);
    const PrLayoutNode* inner = record.inner;
    uint32_t count = record.innerCount;
    for (uint32_t i = 0; i < count; ++i)
        keepPortals(ui, pub, inner[i]);
}

// What a memo's last build kept on its root: its type and context, and its copy of the inputs that it built from.
struct UiMemoRecord {
    const PrUiMemoType* PR_NULLABLE type;
    void* PR_NULLABLE context;
    void* PR_NULLABLE inputs;
    uint32_t size;
};

void destroyMemoRecord(void* data) {
    UiMemoRecord& record = *static_cast<UiMemoRecord*>(data);
    if (record.inputs != nullptr && record.type->destroy != nullptr)
        record.type->destroy(record.inputs);
    prMemoryFree(record.inputs);
}

UiMemoRecord& memoRecordOf(Ui* ui, PrLayoutNode node) {
    UiState& state = stateOf(ui, node, &kUiOwner, UiStateKey_Memo, uint32_t(sizeof(UiMemoRecord)));
    state.destroy = destroyMemoRecord;
    return *static_cast<UiMemoRecord*>(state.data);
}

void memoRebuild(void* PR_NULLABLE context, PrUi* ui, PrLayoutNode node);
constexpr PrUiTrackType kMemoTrack{.holds = nullptr, .rebuild = memoRebuild};

// Builds a memo's part on `node`, its root, tracked, so that a later round keeps it or builds it again alone. `pub` is
// `ui`, as the memo's type takes it.
void buildMemo(Ui* ui, PrUi* pub, PrLayoutNode node, const PrUiMemoType& type, void* PR_NULLABLE context,
        const void* inputs, void* PR_NULLABLE result) {
    prUiTrackBegin(pub, node, &kMemoTrack, ui);
    type.build(context, pub, node, inputs, result);
    prUiTrackEnd(pub, node);
}

// Keeps a memo inside a kept subtree around the memos inside it that changed, or builds it again from the copy of its
// inputs that the context kept.
void memoRebuild(void* PR_NULLABLE context, PrUi* pub, PrLayoutNode node) {
    if (prUiKeep(pub, node))
        return;
    Ui* ui = static_cast<Ui*>(context);
    const UiMemoRecord& record = memoRecordOf(ui, node);
    PR_ASSERT(record.inputs != nullptr);
    buildMemo(ui, pub, node, *record.type, record.context, record.inputs, nullptr);
}

// Queues the event for `viewport` (prUiPushEvent).
void queueEvent(Ui* ui, PrUiViewport viewport, const PrAppEvent* event) {
    PR_ASSERT(!ui->building);
    UiQueued queued{
        .event = *event,
        .viewport = viewport,
        .textStart = ui->queueText.count,
        .target = kPrLayoutNodeNone,
    };
    // The queue holds the text, and the event holds its size alone.
    PrStringView text = prAppEventText(event);
    prAppEventSetText(&queued.event, PrStringView{nullptr, text.size});
    if (text.size != 0)
        ui->queueText.append(text.data, uint32_t(text.size));
    // An event's source is valid only during the event, so the queue keeps it until the round that routes the event.
    if (prAppEventSource(event) != kPrAppDataSourceNone && ui->window != nullptr) {
        queued.retainer = prAppWindowApp(ui->window);
        prAppEventRetain(queued.retainer, event);
    }
    ui->queue.push(queued);
}

// Returns the context's output (prUiOutput).
PrAppOutput outputOf(const Ui* ui) {
    // A caret in a portal's viewport is in that viewport's window.
    PrUiViewport focused = nodeViewportOf(ui, ui->focus);
    PrAppWindow* textInputWindow = focused != kPrUiViewportMain ? viewportWindow(ui, focused) : nullptr;
    // The compositor wants a frame as a scrollbar fades or as an animation with a frame rate ticks.
    PrClockTime frameTime = prClockTimeEarliest(ui->frameTime, prLayoutCompositorFrameTime(ui->compositor));
    return PrAppOutput{
        .cursor = ui->cursor,
        .wantsFrame = ui->frameRequested || ui->laterRound || ui->scrolling || ui->unsettled || ui->tweening ||
            ui->repeating || ui->nextActivations.count != 0 || ui->queue.count != 0 || prAppPanCoasts(ui->pan) ||
            prLayoutCompositorWantsFrame(ui->compositor),
        .settling = ui->laterRound || ui->unsettled || ui->nextActivations.count != 0 || ui->queue.count != 0,
        .hasTextInput = ui->hasTextInput,
        .textInputKind = ui->textInputKind,
        .textInput = ui->textInput,
        .textInputWindow = textInputWindow,
        .frameTime = frameTime,
        .goesBack = keyIsClaimed(ui, PrAppKey_GoBack),
        .titleBarRegions = ui->titleBarRegions.data,
        .titleBarRegionCount = ui->titleBarRegions.count,
        .dropOperation = dropOperationOf(ui),
    };
}

// ---------------------------------------------------------------------------------------------------------------------
// Portal windows

// Returns true if the pointer passes through the portal.
bool passesThrough(const UiPortal& s) {
    return (s.flags & (PrUiFlag_Transparent | PrUiFlag_SubtreeTransparent)) != 0;
}

// Returns the extent of a portal's window in whole px for the portal's extent: rounded, and at least 1 on each axis.
PrUVec2 portalWindowExtent(PrVec2 extent) {
    uint32_t x = uint32_t(extent.x + 0.5f);
    uint32_t y = uint32_t(extent.y + 0.5f);
    return PrUVec2{x > 0 ? x : 1, y > 0 ? y : 1};
}

bool samePlacement(const PrAppPopupPlacement& a, const PrAppPopupPlacement& b) {
    return prMemEquals(&a.anchor, &b.anchor, sizeof a.anchor) && a.side == b.side && a.align == b.align &&
        a.adjust == b.adjust && a.direction == b.direction && a.gap == b.gap;
}

// Returns the extent of the work area of the display that shows the context's window, in px, or zero if the platform
// does not report it. The extent is cached for the display (Ui::workDisplay).
PrVec2 workExtentOf(Ui* ui) {
    PrAppDisplayPosition at{};
    if (!prAppWindowPosition(ui->window, &at))
        return PrVec2{};
    if (at.display != kPrAppDisplayNone && at.display == ui->workDisplay)
        return ui->workExtent;
    PrAppDisplayInfo display{};
    if (!prAppDisplayInfoFromId(prAppWindowApp(ui->window), at.display, &display))
        return PrVec2{};
    ui->workDisplay = at.display;
    ui->workExtent =
        PrVec2{display.workArea.right - display.workArea.left, display.workArea.bottom - display.workArea.top};
    return ui->workExtent;
}

bool portalWindowOpen(void*, PrAppWindow* window, const PrAppFrame*) {
    prAppWindowRequestFrame(window);
    return true;
}

// Plays the portal's viewport at the frame's pixel ratio and presents it with the window's presenter, which the first
// frame that has a renderer creates. The window shows the context's cursor and answers drags as the context does. The
// rest of the output, the caret included, is in the output of the context's window.
PrAppOutput portalWindowFrame(void* context, PrAppWindow* window, const PrAppFrame* frame) {
    UiPortalWindow* p = static_cast<UiPortalWindow*>(context);
    Ui* ui = p->ui;
    PrAppOutput output = outputOf(ui);
    p->cursor = output.cursor;
    p->dropOperation = output.dropOperation;
    p->drawn = prLayoutNodeDrawingRevision(ui->tree, p->root);
    p->presented = false;
    if (ui->portalRenderer != nullptr && p->presenter == nullptr)
        p->presenter = prDrawPresenterCreate(ui->portalRenderer, ui->portalDisplay);
    PrGpuSwapChainDesc desc{.intent = PrGpuSwapChainIntent_Sdr};
    if (p->presenter != nullptr && prGpuSwapChainEnsure(prDrawRendererDevice(ui->portalRenderer),
            prAppWindowSurface(window), &desc, &p->swapChain) == PrStatus_Ok) {
        prGpuSwapChainWait(p->swapChain);
        float ratio = frame->display.pixelRatio;
        prDrawListClear(p->list);
        PrColor16 canvas = prLayoutCompositorPlay(ui->compositor, p->viewport, prAffine2Scale(PrVec2{ratio, ratio}), p->list);
        PrDrawPresentDesc present{
            .list = p->list,
            .extent = prAppFrameTargetExtent(frame),
            .clear = canvas,
            .display = frame->display.color,
        };
        p->presented = prDrawPresenterPresent(p->presenter, p->swapChain, &present) == PrStatus_Ok;
    }
    return PrAppOutput{.cursor = p->cursor, .frameTime = output.frameTime, .dropOperation = p->dropOperation};
}

// Queues the event for the portal's viewport and requests a frame of the context's window, which routes it. A request
// to close the window is ignored, because the portal closes only when its widget's state closes it.
void portalWindowEvent(void* context, PrAppWindow*, const PrAppEvent* event) {
    UiPortalWindow* p = static_cast<UiPortalWindow*>(context);
    if (event->kind == PrAppEventKind_CloseRequested)
        return;
    queueEvent(p->ui, p->viewport, event);
    prAppWindowRequestFrame(p->ui->window);
}

// Returns what the committed round declared of `node`, a meaning or that it is hidden, or null.
const UiSemantic* PR_NULLABLE builtDeclaration(const Ui* ui, PrLayoutNode node) {
    uint32_t slot = prLayoutNodeSlot(node);
    if (slot >= ui->semantics.count)
        return nullptr;
    const UiSemantic& semantic = ui->semantics.data[slot];
    return semantic.node == node && semantic.round == ui->built ? &semantic : nullptr;
}

// Returns what the committed round declared that `node` means, or null.
const UiSemantic* PR_NULLABLE builtSemantic(const Ui* ui, PrLayoutNode node) {
    const UiSemantic* semantic = builtDeclaration(ui, node);
    return semantic != nullptr && !semantic->hidden ? semantic : nullptr;
}

// Returns true if `node` declared in the committed round that it expands, by its own declaration or by what opens from
// it (prUiOpens), as a submenu's item or a section's header does.
bool expands(const Ui* ui, PrLayoutNode node) {
    const UiSemantic* semantic = builtSemantic(ui, node);
    if (semantic == nullptr)
        return false;
    PrSemanticStateFlags states = semantic->desc.states;
    if (semantic->amended == ui->built)
        states |= semantic->addedStates;
    return (states & PrSemanticStateFlag_Expandable) != 0;
}

// Returns the semantics entry of `node`'s slot, making it if the slot has none, and moves it to `node`, forgetting what
// another node in the slot declared.
UiSemantic& semanticSlot(Ui* ui, PrLayoutNode node) {
    uint32_t slot = prLayoutNodeSlot(node);
    while (ui->semantics.count <= slot) {
        UiSemantic& added = ui->semantics.emplace();
        added = UiSemantic{};
        for (PrRawString& string : added.strings)
            string = prRawStringNull();
        added.addedDescription = prRawStringNull();
    }
    UiSemantic& semantic = ui->semantics.data[slot];
    if (semantic.node != node) {
        semantic.node = node;
        semantic.round = 0;
        semantic.hidden = false;
        semantic.amended = 0;
    }
    return semantic;
}

// Returns the semantics of `node`, with what the round has said of it from outside its declaration, which the first
// such call of the round clears.
UiSemantic& amendedSemantic(Ui* ui, PrLayoutNode node) {
    PR_ASSERT(ui->building);
    UiSemantic& semantic = semanticSlot(ui, node);
    if (semantic.amended != ui->roundId) {
        semantic.amended = ui->roundId;
        semantic.addedStates = 0;
        semantic.addedActions = 0;
        semantic.addedPopup = PrSemanticPopup_None;
        prRawStringReplace(&semantic.addedDescription, PrStringView{});
        semantic.addedControlled = kPrLayoutNodeNone;
        semantic.addedActive = kPrLayoutNodeNone;
    }
    return semantic;
}

// Appends the text below `node` to `out`, a space between the texts of separate nodes.
void appendText(const Ui* ui, PrLayoutNode node, PrRawString* out) {
    for (PrLayoutNode child = prLayoutNodeFirstChild(ui->tree, node); child != kPrLayoutNodeNone;
            child = prLayoutNodeNextSibling(ui->tree, child)) {
        if (prLayoutNodeKind(ui->tree, child) != PrLayoutNodeKind_Text) {
            appendText(ui, child, out);
            continue;
        }
        PrStringView text = prLayoutNodeText(ui->tree, child);
        if (text.size == 0)
            continue;
        if (prRawStringView(out).size != 0)
            prRawStringAppend(out, " ");
        prRawStringAppend(out, text);
    }
}

// Where a semantic tree holds the ends of the elements' selection, the keys of their text nodes, and the node whose
// value holds the text that the focused node edits, as appendSemantics finds them.
struct UiSemanticSelection {
    PrLayoutTextPosition ends[2];
    PrSemanticTextPoint points[2];
    bool found[2];
    PrLayoutNode input;
    PrSemanticNode inputNode;
};

// Appends the nodes below `node` that declared what they mean to `parent`, each with what the context knows of it.

void appendSemantics(Ui* ui, PrLayoutNode node, PrSemanticTree* tree, PrSemanticNode parent,
        UiSemanticSelection& selection) {
    uint32_t index = 0;
    for (PrLayoutNode child = prLayoutNodeFirstChild(ui->tree, node); child != kPrLayoutNodeNone;
            child = prLayoutNodeNextSibling(ui->tree, child), ++index) {
        uint64_t id = nodeIdAt(ui, child, index);
        // Text is a key of its own, which shows its text, below the nearest node that declares.
        if (prLayoutNodeKind(ui->tree, child) == PrLayoutNodeKind_Text) {
            PrStringView text = prLayoutNodeText(ui->tree, child);
            if (text.size != 0) {
                PrRect bounds = prLayoutRectToPx(prLayoutNodeShownBounds(ui->tree, child));
                prSemanticTreeAppendKey(tree, parent, id, text, kPrSemanticPageNone, bounds);
            }
            for (uint32_t i = 0; i < 2; ++i) {
                if (selection.ends[i].node != child)
                    continue;
                uint32_t offset = selection.ends[i].offset;
                selection.points[i] = PrSemanticTextPoint{.node = parent, .key = id, .offset = offset};
                selection.found[i] = text.size != 0;
            }
            continue;
        }
        const UiSemantic* semantic = builtDeclaration(ui, child);
        if (semantic != nullptr && semantic->hidden)
            continue;
        if (semantic == nullptr) {
            appendSemantics(ui, child, tree, parent, selection);
            continue;
        }
        PrRawString joined = prRawStringNull();
        PrSemanticNodeDesc desc = semanticDesc(*semantic, ui->built, &joined);
        PrRawString content = prRawStringNull();
        if (desc.name.size == 0 && prSemanticRoleNamedFromContent(desc.role)) {
            content = prRawStringEmpty();
            appendText(ui, child, &content);
            desc.name = prRawStringView(&content);
        }
        PrUiFlags flags = builtFlags(ui, child);
        // A disabled node takes no focus, whatever it would take enabled.
        if ((flags & (PrUiFlag_Focusable | PrUiFlag_PressFocus)) != 0 && (flags & PrUiFlag_Disabled) == 0)
            desc.states |= PrSemanticStateFlag_Focusable;
        if (ui->focus == child)
            desc.states |= PrSemanticStateFlag_Focused;
        // A disabled node does none of its actions.
        if ((flags & PrUiFlag_Disabled) != 0) {
            desc.states |= PrSemanticStateFlag_Disabled;
            desc.actions = 0;
        } else if ((flags & PrUiFlag_ContextMenu) != 0) {
            desc.actions |= PrSemanticActionFlag_ShowMenu;
        }
        desc.bounds = prLayoutRectToPx(prLayoutNodeShownBounds(ui->tree, child));
        desc.key = id;
        desc.scope = false;
        // A relation, which the build names by the node, holds toward a node that declares in the same viewport, which
        // the tree names by its id.
        auto related = [&](uint64_t to) {
            PrLayoutNode at = PrLayoutNode(to);
            bool named = to != 0 && prLayoutNodeIsValid(ui->tree, at) && builtSemantic(ui, at) != nullptr &&
                nodeViewportOf(ui, at) == nodeViewportOf(ui, child);
            return named ? nodeId(ui, at) : 0;
        };
        desc.controls = related(desc.controls);
        desc.activeDescendant = related(desc.activeDescendant);
        PrSemanticNode made = prSemanticTreeAppendNode(tree, parent, &desc);
        prRawStringReset(&content);
        prRawStringReset(&joined);
        if (selection.input != kPrLayoutNodeNone && within(ui, selection.input, child))
            selection.inputNode = made;
        // What a node of a role whose children are presentational holds is part of the node.
        if (!prSemanticRoleChildrenPresentational(desc.role))
            appendSemantics(ui, child, tree, made, selection);
    }
}

// Appends what the committed round declared below `root`, the root of `viewport`, to the children of `parent`, and sets
// the tree's selection to the selection of the text that the focused node edits, if the focused node is in the
// viewport, or else to the elements' selection, if it is in the viewport and selects text.
void appendViewportSemantics(Ui* ui, PrUiViewport viewport, PrLayoutNode root, PrSemanticTree* tree, PrSemanticNode parent) {
    UiSemanticSelection selection{.inputNode = kPrSemanticNodeNone};
    bool editing = ui->inputSelectionRound == ui->built && prLayoutNodeIsValid(ui->tree, ui->inputSelectionNode) &&
        ui->focus == ui->inputSelectionNode;
    if (editing)
        selection.input = ui->inputSelectionNode;
    PrLayoutTextPosition start{};
    PrLayoutTextPosition end{};
    bool selecting = ui->selection.viewport == viewport && selectedRange(ui, &start, &end);
    if (selecting) {
        selection.ends[0] = ui->selection.anchor;
        selection.ends[1] = ui->selection.focus;
    }
    appendSemantics(ui, root, tree, parent, selection);
    if (selection.inputNode != kPrSemanticNodeNone) {
        PrSemanticSelection input{
            .anchor = PrSemanticTextPoint{.node = selection.inputNode, .offset = ui->inputSelection.anchor},
            .focus = PrSemanticTextPoint{.node = selection.inputNode, .offset = ui->inputSelection.caret},
            .text = PrStringView{ui->inputSelectionText.data, ui->inputSelectionText.count},
        };
        prSemanticTreeSetSelection(tree, &input);
        return;
    }
    if (!selecting || !selection.found[0] || !selection.found[1])
        return;
    PrRawString text = selectionText(ui);
    PrSemanticSelection selected{
        .anchor = selection.points[0],
        .focus = selection.points[1],
        .text = prRawStringView(&text),
    };
    prSemanticTreeSetSelection(tree, &selected);
    prRawStringReset(&text);
}

// Queues an input event for the node's viewport, at the time of the context's latest frame.
void pushInput(Ui* ui, PrUiViewport viewport, PrAppEvent event) {
    event.time = ui->time;
    queueEvent(ui, viewport, &event);
}

// Focuses `node` between rounds, as a press does, if it takes focus. The keys that follow wait for a round whose build
// sees the new focus, so that they reach what the node claims.
void focusNow(Ui* ui, PrLayoutNode node) {
    if ((builtFlags(ui, node) & (PrUiFlag_Focusable | PrUiFlag_PressFocus)) == 0)
        return;
    ui->focusRequested = false;
    if (ui->focus != node) {
        ui->focus = node;
        ui->focusSettling = true;
    }
}

// Queues the press and release of `key` with `modifiers`.
void pushKey(Ui* ui, PrUiViewport viewport, PrAppKey key, PrAppModifierFlags modifiers) {
    PrAppEvent down{.kind = PrAppEventKind_KeyDown, .modifiers = modifiers};
    down.keyboard = PrAppKeyboardEvent{.key = key};
    pushInput(ui, viewport, down);
    PrAppEvent up{.kind = PrAppEventKind_KeyUp, .modifiers = modifiers};
    up.keyboard = PrAppKeyboardEvent{.key = key};
    pushInput(ui, viewport, up);
}

// Queues a primary press and release at `position`, after a move there.
void pushPress(Ui* ui, PrUiViewport viewport, PrVec2 position) {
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
        pushInput(ui, viewport, event);
    };
    pointer(PrAppEventKind_PointerMove, 0);
    pointer(PrAppEventKind_PointerDown, 1);
    pointer(PrAppEventKind_PointerUp, 1);
}

// Has `node`, of the committed round, do `action`, as prUiSemanticAct describes.
bool semanticAct(Ui* ui, PrLayoutNode node, PrSemanticActionFlags action, PrStringView value) {
    if (node == kPrLayoutNodeNone || builtSemantic(ui, node) == nullptr || (builtFlags(ui, node) & PrUiFlag_Disabled) != 0)
        return false;
    if (action == PrSemanticActionFlag_ScrollIntoView) {
        revealRect(ui, node, prLayoutNodeBounds(ui->tree, node, PrLayoutCoordinates_Viewport),
            PrUiScrollBehavior_Instant);
    } else {
        PrRect bounds = prLayoutRectToPx(prLayoutNodeShownBounds(ui->tree, node));
        if (!(bounds.right > bounds.left && bounds.bottom > bounds.top))
            return false;
        PrUiViewport viewport = nodeViewportOf(ui, node);
        switch (action) {
            case PrSemanticActionFlag_Focus:
                focusNow(ui, node);
                break;
            case PrSemanticActionFlag_SetValue: {
                focusNow(ui, node);
                pushKey(ui, viewport, PrAppKey('A'), kPrAppPrimaryModifier);
                PrAppEvent typed{.kind = PrAppEventKind_Text};
                typed.input = PrAppInputEvent{.text = value};
                pushInput(ui, viewport, typed);
                break;
            }
            case PrSemanticActionFlag_ShowMenu:
                focusNow(ui, node);
                pushKey(ui, viewport, PrAppKey_ContextMenu, 0);
                break;
            case PrSemanticActionFlag_Expand:
            case PrSemanticActionFlag_Collapse: {
                // A combobox's field takes the keys that open and close its list, and a press there would only place
                // the caret.
                if (builtSemantic(ui, node)->desc.role != PrSemanticRole_Combobox) {
                    pushPress(ui, viewport, PrVec2{(bounds.left + bounds.right) / 2, (bounds.top + bounds.bottom) / 2});
                    break;
                }
                focusNow(ui, node);
                bool opens = action == PrSemanticActionFlag_Expand;
                pushKey(ui, viewport, opens ? PrAppKey_Down : PrAppKey_Up, PrAppModifierFlag_Alt);
                break;
            }
            case PrSemanticActionFlag_Increment:
            case PrSemanticActionFlag_Decrement: {
                // A scrollbar steps along its axis, which is horizontal, and a separator moves toward the end of its
                // panes, across them where it runs top to bottom, in the direction of its text, and down otherwise, as
                // the pane before it grows. The others step up and down, which a slider takes in either direction of
                // its text and either orientation.
                const PrSemanticNodeDesc& desc = builtSemantic(ui, node)->desc;
                bool more = action == PrSemanticActionFlag_Increment;
                PrAppKey arrow = more ? PrAppKey_Up : PrAppKey_Down;
                if (desc.role == PrSemanticRole_Scrollbar)
                    arrow = more ? PrAppKey_Right : PrAppKey_Left;
                if (desc.role == PrSemanticRole_Separator && (desc.states & PrSemanticStateFlag_Vertical) != 0)
                    arrow = more != rightToLeft(ui, node) ? PrAppKey_Right : PrAppKey_Left;
                else if (desc.role == PrSemanticRole_Separator)
                    arrow = more ? PrAppKey_Down : PrAppKey_Up;
                focusNow(ui, node);
                pushKey(ui, viewport, arrow, 0);
                break;
            }
            default:
                pushPress(ui, viewport, PrVec2{(bounds.left + bounds.right) / 2, (bounds.top + bounds.bottom) / 2});
                break;
        }
    }
    // The node's viewport may show in a portal's window, whose frame routes the input.
    if (PrAppWindow* window = viewportWindow(ui, nodeViewportOf(ui, node)))
        prAppWindowRequestFrame(window);
    return true;
}

// Describes a portal's window: a dialog or a popup, as its kind is, holding what the portal's viewport declared.
void portalWindowSemantics(void* PR_NULLABLE context, PrAppSemanticsFn done, void* PR_NULLABLE doneContext) {
    UiPortalWindow* p = static_cast<UiPortalWindow*>(context);
    PrSemanticNodeDesc root = prSemanticNodeDescDefault(PrSemanticRole_Dialog);
    if (p->kind != PrUiPortalKind_Dialog)
        root.role = PrSemanticRole_Group;
    if (p->modal)
        root.states = PrSemanticStateFlag_Modal;
    PrSemanticTree* tree = prSemanticTreeCreate(&root);
    PrLayoutNode content = viewportRoot(p->ui, p->viewport);
    if (!p->ui->building && content != kPrLayoutNodeNone)
        appendViewportSemantics(p->ui, p->viewport, content, tree, kPrSemanticRoot);
    done(doneContext, tree);
    prSemanticTreeDestroy(tree);
}

void portalWindowAct(void* PR_NULLABLE context, const PrSemanticAddress* address, PrSemanticActionFlags action,
        PrStringView value, PrAppActedFn done, void* PR_NULLABLE doneContext) {
    UiPortalWindow* p = static_cast<UiPortalWindow*>(context);
    PrLayoutNode node = address->scopeCount == 0 ? nodeWithId(p->ui, address->key) : kPrLayoutNodeNone;
    bool ours = node != kPrLayoutNodeNone && nodeViewportOf(p->ui, node) == p->viewport;
    done(doneContext, ours && semanticAct(p->ui, node, action, value));
}

// Captures the portal window's next frame through its presenter, or answers with no pixels before it has one.
void capturePortalWindow(void* PR_NULLABLE context, PrAppCapturedFn captured, void* PR_NULLABLE capturedContext) {
    UiPortalWindow* p = static_cast<UiPortalWindow*>(context);
    if (p->presenter != nullptr)
        prDrawPresenterRequestCapture(p->presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// Opens a window for the portal against `parent`, the window of the viewport that the portal floats from. Its frames
// are captured through its presenter. Returns null if the platform opens none.
UiPortalWindow* PR_NULLABLE openPortalWindow(Ui* ui, const UiPortal& s, PrAppWindow* parent) {
    UiPortalWindow* p = allocZeroed<UiPortalWindow>();
    *p = UiPortalWindow{
        .ui = ui,
        .viewport = s.key,
        .parent = s.desc.parent,
        .kind = s.desc.kind,
        .modal = s.desc.modal,
        .passthrough = passesThrough(s),
        .placement = s.desc.placement,
        .extent = s.extent,
        .root = s.root,
        .list = prDrawListCreate(),
    };
    bool dialog = s.desc.kind == PrUiPortalKind_Dialog;
    PrAppWindowDesc desc{
        .extent = portalWindowExtent(s.extent),
        .role = PrAppWindowRole(dialog ? PrAppWindowRole_Dialog : PrAppWindowRole_Popup),
        .parent = parent,
        .modal = s.desc.modal,
        .decoration = PrAppWindowDecoration_None,
        .pointerPassthrough = p->passthrough,
        .placement = PrAppWindowPlacement(dialog ? PrAppWindowPlacement_Center : PrAppWindowPlacement_Default),
        .popup = s.desc.placement,
        .handler = {.context = p, .open = portalWindowOpen, .frame = portalWindowFrame, .event = portalWindowEvent},
    };
    if (prAppWindowCreate(prAppWindowApp(ui->window), &desc, &p->window) != PrStatus_Ok) {
        prDrawListRelease(p->list);
        prMemoryFree(p);
        return nullptr;
    }
    prAppWindowSetCapture(p->window, capturePortalWindow, p);
    prAppWindowSetSemantics(p->window, portalWindowSemantics, portalWindowAct, p);
    ui->portalWindows.push(p);
    return p;
}

// Destroys the swap chain and the presenter of the portal's window, then closes the window and frees it.
void closePortalWindow(Ui* ui, uint32_t index) {
    UiPortalWindow* p = ui->portalWindows.data[index];
    prGpuSwapChainDestroy(p->swapChain);
    prDrawPresenterDestroy(p->presenter);
    prAppWindowDestroy(p->window);
    prDrawListRelease(p->list);
    prMemoryFree(p);
    ui->portalWindows.erase(index);
}

// Closes every portal's window, each before its parent's.
void closePortalWindows(Ui* ui) {
    while (ui->portalWindows.count != 0)
        closePortalWindow(ui, ui->portalWindows.count - 1);
    ui->portalWindows.reset();
}

// Sets whether the portals are hosted: whether the context's window belongs to a Desktop application, the only window
// model with separate windows for popups and dialogs.
void decideHosted(Ui* ui) {
    ui->hosted = ui->window != nullptr && prAppWindowModel(prAppWindowApp(ui->window)) == PrAppWindowModel_Desktop;
}

// Updates the portals' windows to match the frame's portals. Closes the window of each portal that is gone, that
// changed parent, kind, modality or passthrough, or whose parent's window closes. Opens a window for each new portal,
// and moves and resizes the rest. A window draws again if it is new, if the drawing of the portal's root, the cursor or
// the drop answer changed, or if the compositor scrolled since the windows last drew.
void showPortalWindows(Ui* ui) {
    if (!ui->hosted)
        return;
    for (UiPortalWindow* p : ui->portalWindows)
        p->kept = false;
    // A portal comes after its parent, so that the parent's window is decided first.
    for (uint32_t i = 0; i < ui->portals.count; ++i) {
        const UiPortal& s = ui->portals.data[i];
        uint32_t index = s.root != kPrLayoutNodeNone ? portalWindowIndex(ui, s.key) : kArrayMissing;
        if (index == kArrayMissing)
            continue;
        UiPortalWindow& p = *ui->portalWindows.data[index];
        bool parentKept = s.desc.parent == kPrUiViewportMain;
        if (!parentKept) {
            uint32_t parent = portalWindowIndex(ui, s.desc.parent);
            parentKept = parent != kArrayMissing && ui->portalWindows.data[parent]->kept;
        }
        p.kept = parentKept && p.parent == s.desc.parent && p.kind == s.desc.kind && p.modal == s.desc.modal &&
            p.passthrough == passesThrough(s);
    }
    for (uint32_t i = ui->portalWindows.count; i-- > 0;) {
        if (!ui->portalWindows.data[i]->kept)
            closePortalWindow(ui, i);
    }
    if (ui->portals.count == 0)
        return;
    PrAppOutput output = outputOf(ui);
    // Scroll offsets reach the compositor without a change to a drawing, so a scroll redraws every portal's window.
    uint32_t scrolls = prLayoutCompositorStats(ui->compositor).scrolls;
    bool scrolled = scrolls != ui->portalScrolls;
    ui->portalScrolls = scrolls;
    for (uint32_t i = 0; i < ui->portals.count; ++i) {
        const UiPortal& s = ui->portals.data[i];
        if (s.root == kPrLayoutNodeNone || s.extent.x <= 0 || s.extent.y <= 0)
            continue;
        uint32_t index = portalWindowIndex(ui, s.key);
        if (index == kArrayMissing) {
            PrAppWindow* parent = viewportWindow(ui, s.desc.parent);
            UiPortalWindow* opened = parent != nullptr ? openPortalWindow(ui, s, parent) : nullptr;
            if (opened != nullptr)
                prAppWindowRequestFrame(opened->window);
            continue;
        }
        UiPortalWindow& p = *ui->portalWindows.data[index];
        PrUVec2 extent = portalWindowExtent(s.extent);
        PrUVec2 was = portalWindowExtent(p.extent);
        if (extent.x != was.x || extent.y != was.y)
            prAppWindowSetExtent(p.window, extent);
        if (s.desc.kind == PrUiPortalKind_Popup && !samePlacement(s.desc.placement, p.placement))
            prAppWindowSetPopupPlacement(p.window, &s.desc.placement);
        p.placement = s.desc.placement;
        p.extent = s.extent;
        p.root = s.root;
        bool changed = scrolled || !p.presented || prLayoutNodeDrawingRevision(ui->tree, s.root) != p.drawn ||
            output.cursor != p.cursor || output.dropOperation != p.dropOperation;
        if (changed)
            prAppWindowRequestFrame(p.window);
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrUi : Ui {};

PrUi* prUiCreate(const PrUiDesc* desc) {
    PrUi* ui = allocZeroed<PrUi>();
    ui->tree = desc->tree;
    ui->compositor = desc->compositor;
    ui->roundLimit = desc->roundLimit != 0 ? desc->roundLimit : kUiRoundLimit;
    ui->display = prAppDisplayDefault();
    ui->cursor = PrAppCursor_Arrow;
    ui->epoch = 1;
    PrLayoutScrollerHost host{
        .context = ui,
        .describe = describeLink,
        .move = moveLink,
        .take = takeLink,
        .took = tookLink,
    };
    ui->scroller = prLayoutScrollerCreate(&host);
    PrAppPanOptions pan = prAppPanOptionsDefault();
    ui->pan = prAppPanCreate(&pan);
    ui->scrollbar.node = kPrLayoutNodeNone;
    return ui;
}

void prUiSetRoundLimit(PrUi* ui, uint32_t limit) {
    ui->roundLimit = limit != 0 ? limit : kUiRoundLimit;
}

void prUiDestroy(PrUi* PR_NULLABLE ui) {
    if (ui == nullptr)
        return;
    closePortalWindows(ui);
    cancelPaste(ui);
    releaseRetained(ui);
    ui->retained.reset();
    for (uint32_t i = ui->consumed; i < ui->queue.count; ++i) {
        const UiQueued& queued = ui->queue.data[i];
        if (queued.retainer != nullptr)
            prAppEventRelease(queued.retainer, &queued.event);
    }
    for (uint32_t i = 0; i < ui->states.count; ++i) {
        const UiState& state = ui->states.data[i];
        if (state.destroy != nullptr)
            state.destroy(state.data);
        prMemoryFree(state.data);
    }
    for (UiSemantic& semantic : ui->semantics) {
        for (PrRawString& string : semantic.strings)
            prRawStringReset(&string);
        prRawStringReset(&semantic.addedDescription);
    }
    ui->semantics.reset();
    ui->deferred.reset();
    ui->inputSelectionText.reset();
    prLayoutScrollerDestroy(ui->scroller);
    prAppPanDestroy(ui->pan);
    ui->panChain.reset();
    ui->chain.reset();
    ui->committedPortals.reset();
    ui->committingPortals.reset();
    ui->commitScenes.reset();
    ui->commitScrolls.reset();
    ui->commitScrollStarts.reset();
    ui->commitTrackStarts.reset();
    ui->droppedPortals.reset();
    ui->scrollables.reset();
    ui->slots.reset();
    ui->states.reset();
    ui->freeStates.reset();
    ui->queue.reset();
    ui->queueText.reset();
    ui->titleBarParts.reset();
    ui->measured.reset();
    ui->titleBarRegions.reset();
    ui->routed.reset();
    ui->events.reset();
    ui->wheels.reset();
    ui->dropTargets.reset();
    ui->lastDropTargets.reset();
    ui->claims.reset();
    ui->lastClaims.reset();
    ui->tracks.reset();
    ui->lastTracks.reset();
    ui->keyframes.reset();
    ui->lastKeyframes.reset();
    ui->committed.reset();
    ui->activations.reset();
    ui->nextActivations.reset();
    ui->contexts.reset();
    ui->motions.reset();
    ui->tracking.reset();
    ui->reads.reset();
    ui->nodeReads.reset();
    ui->extentReads.reset();
    ui->scrollHolds.reset();
    ui->builtPortals.reset();
    ui->subtreeReads.reset();
    ui->inner.reset();
    ui->parts.reset();
    for (uint32_t i = 0; i < ui->blocks.count; ++i)
        prMemoryFree(ui->blocks.data[i].data);
    ui->blocks.reset();
    for (uint32_t i = 0; i < ui->groups.entries.count; ++i)
        releaseGroup(ui, ui->groups.entries.data[i]);
    ui->groups.entries.reset();
    ui->groups.bytes.reset();
    ui->groups.index.reset();
    for (uint32_t i = 0; i < ui->records.entries.count; ++i) {
        if (ui->records.entries.data[i].type != nullptr)
            releaseRecordEntry(ui, ui->records.entries.data[i]);
    }
    ui->records.entries.reset();
    ui->records.bytes.reset();
    if (ui->overlayStyle != 0)
        prLayoutStyleRelease(ui->tree, ui->overlayStyle);
    for (uint32_t i = 0; i < ui->portals.count; ++i) {
        const UiPortal& s = ui->portals.data[i];
        if (s.style != 0)
            prLayoutStyleRelease(ui->tree, s.style);
        if (s.cover != 0)
            prLayoutStyleRelease(ui->tree, s.cover);
    }
    ui->portals.reset();
    ui->roots.reset();
    if (ui->portalRootStyle != 0)
        prLayoutStyleRelease(ui->tree, ui->portalRootStyle);
    prMemoryFree(ui);
}

PrLayoutCompositor* prUiCompositor(const PrUi* ui) {
    return ui->compositor;
}

PrLayoutTree* prUiTree(const PrUi* ui) {
    return ui->tree;
}

void prUiSetWindow(PrUi* ui, PrAppWindow* PR_NULLABLE window) {
    PR_ASSERT(!ui->building);
    if (window != ui->window) {
        cancelPaste(ui);
        closePortalWindows(ui);
    }
    ui->window = window;
    decideHosted(ui);
}

PrAppWindow* PR_NULLABLE prUiWindow(const PrUi* ui) {
    return ui->window;
}

void prUiPushEvent(PrUi* ui, PrUiViewport viewport, const PrAppEvent* event) {
    queueEvent(ui, viewport, event);
}

void prUiPaste(PrUi* ui, PrLayoutNode control) {
    if (ui->window == nullptr)
        return;
    ui->pasteTarget = control;
    if (ui->pasteRead)
        return;
    ui->pasteRead = true;
    prAppDataReadText(prAppWindowApp(ui->window), kPrAppDataSourceClipboard, pasteRead, ui);
}

PrUiFrameDesc prUiFrameDescFromAppFrame(const PrAppFrame* frame) {
    return PrUiFrameDesc{
        .time = frame->time,
        .delta = frame->delta,
        .extent = frame->extent,
        .drain = frame->drain,
        .display = frame->display,
        .preferences = frame->preferences,
        .safeArea = frame->safeArea,
        .backdrop = frame->backdrop,
    };
}

uint32_t prUiFrame(PrUi* ui, const PrUiFrameDesc* desc, PrUiBuildFn build, void* PR_NULLABLE context) {
    PR_ASSERT(!ui->building);
    PR_ASSERT(desc->display.pixelRatio > 0);
    // Every build reads the display and the preferences, so no round keeps a subtree built before they changed.
    if (ui->display != desc->display || ui->preferences != desc->preferences) {
        ui->resetRound = ui->roundId + 1;
        ++ui->epoch;
        ui->workDisplay = kPrAppDisplayNone;
    }
    ui->display = desc->display;
    ui->preferences = desc->preferences;
    ui->safeArea = desc->safeArea;
    ui->backdrop = desc->backdrop;
    // Scrollbars take room as the user prefers, and otherwise show over the content.
    bool room = desc->preferences.scrollbarsTakeSpace;
    prLayoutTreeSetScrollbarKind(ui->tree, room ? PrLayoutScrollbarKind_Room : PrLayoutScrollbarKind_Overlay);
    prLayoutTreeSetScrollbarsWhileActive(ui->tree,
        desc->preferences.scrollbarVisibility == PrAppScrollbarVisibility_WhileActive);
    ui->viewport = desc->extent;
    // The portals' own viewports are laid out in the work area of the display.
    PrVec2 work = ui->hosted ? workExtentOf(ui) : PrVec2{};
    ui->portalExtent = work.x > 0 && work.y > 0 ? work : desc->extent;
    if (prLayoutTreeTargetPixelRatio(ui->tree) != desc->display.pixelRatio)
        prLayoutTreeSetTargetPixelRatio(ui->tree, desc->display.pixelRatio);
    uint32_t limit = desc->drain ? kUiDrainRounds : ui->roundLimit;
    ui->frameRequested = false;
    // The rounds that the last frame left to this one run in its first round, which every frame has.
    ui->laterRound = false;
    ui->frameTime = prClockTimeNone();
    ui->repeating = false;
    ui->hasTextInput = false;
    // The smooth scrolls move to where they are at the frame's time, before the frame's rounds read the offsets, and a
    // frame follows while any runs.
    ui->scrolling = prLayoutScrollerRunning(ui->scroller) && prLayoutScrollerStep(ui->scroller, desc->time, nullptr, nullptr);
    uint32_t rounds = 0;
    bool settle = false;
    PrLayoutVec extent = prLayoutVecFromPx(desc->extent);
    do {
        ui->roundRequested = false;
        beginRound(ui, rounds, desc);
        if (rounds == 0)
            coast(ui, desc->time);
        routeQueue(ui);
        // The hover and focus chains reflect the pointer and focus as the round's input left them.
        stampHover(ui);
        stampPress(ui);
        stampFocus(ui);
        groupRouted(ui);
        prLayoutTreeBeginFrame(ui->tree);
        ui->building = true;
        build(context, ui, &ui->round);
        // The calls that the build deferred run last first, each taken off before it runs, so that those that a call
        // defers run next.
        while (ui->deferred.count != 0) {
            UiDeferred call = ui->deferred.data[ui->deferred.count - 1];
            ui->deferred.pop();
            call.fn(call.context, ui);
        }
        outlineDuplicates(ui);
        ui->building = false;
        endRound(ui);
        layoutRound(ui, extent);
        PrLayoutTreeStats stats = prLayoutTreeStats(ui->tree);
        if (stats.frameNodesGone != ui->nodesGone || stats.blocksLaidOut != 0) {
            ui->nodesGone = stats.frameNodesGone;
            ++ui->epoch;
        }
        ui->built = ui->roundId;
        enterPortals(ui);
        // A round that input or an activation reached is followed by one that shows what they produced.
        settle = ui->transitioned || ui->activations.count != 0 || remeasured(ui) || ui->roundRequested ||
            ui->nextActivations.count != 0;
        // A frame that drains runs the rounds for the next frame now.
        if (desc->drain && ui->laterRound) {
            settle = true;
            ui->laterRound = false;
        }
        ++rounds;
    } while (rounds < limit && (ui->consumed < ui->queue.count || settle));
    ui->unsettled = settle || ui->consumed < ui->queue.count;
    buildTitleBarRegions(ui);
    compactQueue(ui);
    commit(ui);
    showPortalWindows(ui);
    return rounds;
}

const PrUiRound* prUiCurrentRound(const PrUi* ui) {
    PR_ASSERT(ui->building);
    return &ui->round;
}

void prUiDefer(PrUi* ui, PrUiDeferFn fn, void* PR_NULLABLE context) {
    PR_ASSERT(ui->building);
    ui->deferred.push(UiDeferred{.fn = fn, .context = context});
}

PrAppDisplay prUiDisplay(const PrUi* ui) {
    return ui->display;
}

PrAppUserPreferences prUiUserPreferences(const PrUi* ui) {
    return ui->preferences;
}

PrAppInsets prUiSafeArea(const PrUi* ui) {
    return ui->safeArea;
}

PrAppWindowBackdrop prUiBackdrop(const PrUi* ui) {
    return ui->backdrop;
}

void prUiRequestFrame(PrUi* ui) {
    ui->frameRequested = true;
}

void prUiRequestRound(PrUi* ui, PrUiRoundTiming timing) {
    if (ui->building && timing == PrUiRoundTiming_ThisFrame)
        ui->roundRequested = true;
    else
        ui->laterRound = true;
}

void prUiRequestMotion(PrUi* ui, PrLayoutNode node) {
    if (motionShows(ui, node))
        prUiRequestFrame(ui);
    touchNode(ui, node, ui->roundId + 1, ui->building);
}

void prUiRequestFrameAt(PrUi* ui, PrClockTime time) {
    ui->frameTime = prClockTimeEarliest(ui->frameTime, time);
}

void prUiRequestMotionAt(PrUi* ui, PrLayoutNode node, PrClockTime time) {
    if (motionShows(ui, node))
        prUiRequestFrameAt(ui, time);
    ui->motions.push(UiMotion{.node = node, .time = time});
}

uint64_t prUiLayoutKey(const PrUi* ui, PrLayoutNode parent, PrUiKey key) {
    return key != 0 ? prHashMixKeys(parentIdentity(ui, parent), key) : 0;
}

void prUiSetFlags(PrUi* ui, PrLayoutNode node, PrUiFlags flags) {
    trackWrite(ui, node);
    setFlags(ui, node, flags);
}

void prUiAddFlags(PrUi* ui, PrLayoutNode node, PrUiFlags flags) {
    prUiSetFlags(ui, node, prUiFlags(ui, node) | flags);
}

PrUiFlags prUiFlags(const PrUi* ui, PrLayoutNode node) {
    const UiSlot* s = findSlot(ui, node);
    return s != nullptr && s->flagsRound == ui->roundId ? s->flags : PrUiFlags(0);
}

PrLayoutNode prUiElement(PrUi* ui, PrLayoutNode parent, PrUiKey key, PrLayoutStyleIndex style, PrUiFlags flags) {
    PrLayoutNode node = prLayoutTreeFrameElement(ui->tree, parent, prUiLayoutKey(ui, parent, key), style);
    if (flags != 0)
        prUiSetFlags(ui, node, flags);
    return node;
}

PrLayoutNode prUiMovableElement(PrUi* ui, PrLayoutNode parent, PrUiKey key, PrLayoutStyleIndex style, PrUiFlags flags) {
    PR_ASSERT(key != 0);
    PrLayoutNode node = prLayoutTreeFrameElement(ui->tree, parent, key, style);
    if (flags != 0)
        prUiSetFlags(ui, node, flags);
    return node;
}

bool prUiIsDisabled(PrUi* ui, PrLayoutNode node) {
    PR_ASSERT(ui->building);
    return disabledWithin(ui, node);
}

PrLayoutNode prUiOverlay(PrUi* ui) {
    // What a tracked build creates under the overlay is outside its node, so the node's subtree cannot be kept alone.
    if (ui->tracking.count != 0)
        ui->tracking.last().outside = true;
    return overlayOf(ui);
}

PrLayoutNode prUiPortal(PrUi* ui, PrUiKey key, const PrUiPortalDesc* desc, PrUiFlags flags) {
    PR_ASSERT(ui->building && key != 0);
    // A portal whose owner is in the subtree of the innermost tracked build is the build's, as its children are, and a
    // round that keeps the build creates it again. Any other is outside the build's node, as the overlay is.
    if (ui->tracking.count != 0 && !ui->tracking.last().keeping) {
        UiTracking& t = ui->tracking.last();
        if (desc->owner != kPrLayoutNodeNone && under(ui, desc->owner, t.node))
            ui->builtPortals.push(UiBuiltPortal{.key = key, .desc = *desc, .flags = flags});
        else
            t.outside = true;
    }
    return createPortal(ui, key, *desc, flags);
}

PrUiViewport prUiNodeViewport(const PrUi* ui, PrLayoutNode node) {
    return nodeViewportOf(ui, node);
}

void prUiSetRenderer(PrUi* ui, PrDrawRenderer* PR_NULLABLE renderer, PrDrawDisplay* PR_NULLABLE display) {
    PR_ASSERT(!ui->building);
    PR_ASSERT((renderer == nullptr) == (display == nullptr));
    if (renderer == ui->portalRenderer && display == ui->portalDisplay)
        return;
    for (UiPortalWindow* p : ui->portalWindows) {
        prGpuSwapChainDestroy(p->swapChain);
        prDrawPresenterDestroy(p->presenter);
        p->swapChain = nullptr;
        p->presenter = nullptr;
        p->presented = false;
        prAppWindowRequestFrame(p->window);
    }
    ui->portalRenderer = renderer;
    ui->portalDisplay = display;
}

void* prUiProvide(PrUi* ui, PrLayoutNode node, const void* owner, uint64_t key, uint32_t size) {
    trackWrite(ui, node);
    if (ui->tracking.count != 0)
        ui->tracking.last().provides = true;
    PR_ASSERT(ui->building);
    UiSlot& s = slotOf(ui, node);
    if (s.contextRound != ui->roundId) {
        s.contextRound = ui->roundId;
        s.context = kUiNone;
    }
    for (uint32_t at = s.context; at != kUiNone; at = ui->contexts.data[at].next)
        PR_ASSERT(ui->contexts.data[at].owner != owner || ui->contexts.data[at].key != key);
    void* data = allocContext(ui, size);
    ui->contexts.push(UiContext{.owner = owner, .key = key, .data = data, .size = size, .next = s.context});
    slotOf(ui, node).context = ui->contexts.count - 1;
    return data;
}

void* PR_NULLABLE prUiContext(const PrUi* ui, PrLayoutNode node, const void* owner, uint64_t key,
        PrLayoutNode* PR_NULLABLE provider) {
    PR_ASSERT(ui->building);
    for (PrLayoutNode at = node; at != kPrLayoutNodeNone; at = contextParent(ui, at)) {
        const UiSlot* s = findSlot(ui, at);
        if (s == nullptr || s->contextRound != ui->roundId)
            continue;
        for (uint32_t c = s->context; c != kUiNone; c = ui->contexts.data[c].next) {
            const UiContext& context = ui->contexts.data[c];
            if (context.owner == owner && context.key == key) {
                if (provider != nullptr)
                    *provider = at;
                if (ui->tracking.count != 0)
                    trackRead(ui, c, at);
                return context.data;
            }
        }
    }
    if (provider != nullptr)
        *provider = kPrLayoutNodeNone;
    return nullptr;
}

void prUiSignal(PrUi* ui, PrLayoutNode node, const void* owner, uint32_t signals) {
    trackWrite(ui, node, true);
    PR_ASSERT(ui->building);
    UiSlot& s = slotOf(ui, node);
    if (s.signalRound != ui->roundId) {
        s.signalRound = ui->roundId;
        s.signals = 0;
        s.signalOwner = owner;
    }
    PR_ASSERT(s.signalOwner == owner);
    s.signals |= signals;
}

bool prUiSignaled(const PrUi* ui, PrLayoutNode node, const void* owner, uint32_t signals) {
    trackNode(ui, node);
    const UiSlot* s = findSlot(ui, node);
    return s != nullptr && s->signalRound == ui->roundId && s->signalOwner == owner && (s->signals & signals) != 0;
}

bool prUiPointer(const PrUi* ui, PrUiViewport* PR_NULLABLE viewport, PrVec2* out) {
    if (viewport != nullptr)
        *viewport = ui->pointerViewport;
    *out = ui->pointer;
    return ui->hasPointer;
}

bool prUiExtent(PrUi* ui, PrLayoutNode node, PrUiAxisFlags axes, PrVec2* out) {
    PrLayoutVec extent = measure(ui, node, axes, UiMeasure_Box);
    *out = prLayoutVecToPx(extent);
    return extent.x.raw != 0 || extent.y.raw != 0;
}

bool prUiScrollport(PrUi* ui, PrLayoutNode node, PrUiAxisFlags axes, PrVec2* out) {
    PrLayoutVec extent = measure(ui, node, axes, UiMeasure_Port);
    *out = prLayoutVecToPx(extent);
    return extent.x.raw != 0 || extent.y.raw != 0;
}

bool prUiScrollRange(PrUi* ui, PrLayoutNode node, PrUiAxisFlags axes, PrVec2* out) {
    PrLayoutVec range = measure(ui, node, axes, UiMeasure_Range);
    *out = prLayoutVecToPx(range);
    return range.x.raw != 0 || range.y.raw != 0;
}

void prUiScrollHolds(PrUi* ui, PrLayoutNode node, PrLayoutScrollVec low, PrLayoutScrollVec high) {
    PR_ASSERT(ui->building);
    if (trackingOf(ui, node) != nullptr)
        ui->scrollHolds.push(UiScrollHold{.node = node, .low = low, .high = high});
}

bool prUiLocalPoint(const PrUi* ui, PrLayoutNode node, PrVec2 point, PrVec2* out) {
    PrLayoutVec local{};
    if (!prLayoutNodeLocalPoint(ui->tree, node, prLayoutVecFromPx(point), &local))
        return false;
    *out = prLayoutVecToPx(local);
    return true;
}

bool prUiIsHovered(const PrUi* ui, PrLayoutNode node) {
    trackNode(ui, node);
    const UiSlot* s = findSlot(ui, node);
    return s != nullptr && s->hoverRound == ui->roundId;
}

PrLayoutNode prUiNodeAt(const PrUi* ui, PrUiViewport viewport, PrVec2 point) {
    return hitAt(ui, viewport, point);
}

bool prUiIsEntered(const PrUi* ui, PrLayoutNode node) {
    trackNode(ui, node);
    const UiSlot* s = findSlot(ui, node);
    return s != nullptr && s->hoverRound == ui->roundId && s->enterRound == ui->roundId;
}

double prUiHoverMilliseconds(const PrUi* ui, PrLayoutNode node) {
    trackNode(ui, node);
    const UiSlot* s = findSlot(ui, node);
    if (s == nullptr || s->hoverRound != ui->roundId)
        return 0;
    trackTime(ui, node);
    return ui->time - s->hoverSince;
}

PrClockTime prUiHoverStart(const PrUi* ui, PrLayoutNode node) {
    trackNode(ui, node);
    const UiSlot* s = findSlot(ui, node);
    if (s == nullptr || s->hoverRound != ui->roundId)
        return prClockTimeNone();
    trackTime(ui, node);
    return s->hoverSince;
}

bool prUiIsHoveredFor(PrUi* ui, PrLayoutNode node, double milliseconds) {
    if (!prUiIsHovered(ui, node))
        return false;
    // The answer changes at a known time, which reaches the node, so the build reads no time.
    PrClockTime rested = findSlot(ui, node)->hoverSince + milliseconds;
    if (ui->time >= rested)
        return true;
    prUiRequestMotionAt(ui, node, rested);
    return false;
}

bool prUiPointerAims(PrUi* ui, PrLayoutNode from, PrLayoutNode target, double milliseconds) {
    UiAim& aim = *static_cast<UiAim*>(stateOf(ui, from, &kUiAimOwner, 0, sizeof(UiAim)).data);
    PrVec2 at{};
    if (!ui->hasPointer || !mapPoint(ui, ui->pointerViewport, nodeViewportOf(ui, target), ui->pointer, &at))
        return false;
    if (prUiIsHovered(ui, from)) {
        aim = UiAim{.exit = at, .last = at, .movedAt = ui->time, .armed = true};
        return false;
    }
    if (!aim.armed)
        return false;
    if (prUiIsHovered(ui, target)) {
        aim.armed = false;
        return false;
    }
    if (at.x != aim.last.x || at.y != aim.last.y) {
        aim.last = at;
        aim.movedAt = ui->time;
    }
    // A rest ends the travel at the very time that it asks for, so that the frame at that time sees it end.
    trackTime(ui, from);
    PrClockTime end = aim.movedAt + milliseconds;
    PrRect rect = prLayoutRectToPx(prLayoutNodeBounds(ui->tree, target, PrLayoutCoordinates_Viewport));
    aim.armed = ui->time < end && headsFor(at, aim.exit, rect);
    if (aim.armed)
        prUiRequestFrameAt(ui, end);
    return aim.armed;
}

void prUiSetCursor(PrUi* ui, PrLayoutNode node, PrAppCursor cursor) {
    trackWrite(ui, node);
    UiSlot& s = slotOf(ui, node);
    s.cursor = cursor;
    s.cursorRound = ui->roundId;
}

void prUiSetTextInput(PrUi* ui, PrRect caret, PrAppTextInputKind kind) {
    ui->hasTextInput = true;
    ui->textInput = caret;
    ui->textInputKind = kind;
}

void prUiSetTextSelection(PrUi* ui, PrLayoutNode node, PrUiTextSelection selection, PrStringView text) {
    // A node that begins to edit text with focus ends the selection of the elements' text, as the text that it edits
    // takes the selection.
    bool recent = ui->inputSelectionRound == ui->built || ui->inputSelectionRound == ui->roundId;
    if (!recent || ui->inputSelectionNode != node)
        ui->selection = UiSelectionState{};
    ui->inputSelectionRound = ui->roundId;
    ui->inputSelectionNode = node;
    ui->inputSelection = selection;
    ui->inputSelectionText.clear();
    if (text.size != 0)
        ui->inputSelectionText.append(text.data, uint32_t(text.size));
}

void prUiSetUserSelect(PrUi* ui, PrLayoutNode node, PrUiUserSelect select) {
    trackWrite(ui, node);
    UiSlot& s = slotOf(ui, node);
    s.select = select;
    s.selectRound = ui->roundId;
}

void prUiSetSelectionColor(PrUi* ui, PrLayoutNode node, PrColor color) {
    trackWrite(ui, node);
    UiSlot& s = slotOf(ui, node);
    s.selectionColor = prColor16FromColor(color);
    s.selectionColorRound = ui->roundId;
}

bool prUiSelection(const PrUi* ui, PrUiSelection* out) {
    const UiSelectionState& s = ui->selection;
    if (!s.active)
        return false;
    *out = PrUiSelection{.viewport = s.viewport, .anchor = s.anchor, .focus = s.focus};
    return true;
}

void prUiSetSelection(PrUi* ui, const PrUiSelection* PR_NULLABLE selection) {
    ui->selection = UiSelectionState{};
    if (selection != nullptr) {
        ui->selection = UiSelectionState{
            .viewport = selection->viewport,
            .anchor = selection->anchor,
            .focus = selection->focus,
            .active = true,
        };
    }
    if (!ui->building)
        ui->frameRequested = true;
}

PrRawString prUiSelectionText(PrUi* ui) {
    return selectionText(ui);
}

void prUiTitleBarRegion(PrUi* ui, PrLayoutNode node, PrAppTitleBarRegionKind kind) {
    PR_ASSERT(ui->building);
    ui->titleBarParts.push(UiTitleBarPart{.node = node, .kind = kind});
}

PrAppOutput prUiOutput(const PrUi* ui) {
    return outputOf(ui);
}

bool prUiIsPressed(const PrUi* ui, PrLayoutNode node, uint8_t button) {
    trackNode(ui, node);
    return button < kUiButtons && node != kPrLayoutNodeNone && ui->buttons[button].capture == node;
}

bool prUiIsPressWithin(const PrUi* ui, PrLayoutNode node, uint8_t button) {
    trackNode(ui, node);
    if (button >= kUiButtons || node == kPrLayoutNodeNone)
        return false;
    PrLayoutNode capture = ui->buttons[button].capture;
    return capture != kPrLayoutNodeNone && within(ui, capture, node);
}

bool prUiClicked(const PrUi* ui, PrLayoutNode node, uint8_t button) {
    trackNode(ui, node);
    return button < kUiButtons && node != kPrLayoutNodeNone && ui->clicked[button] == node;
}

PrAppModifierFlags prUiPressModifiers(const PrUi* ui, uint8_t button) {
    return button < kUiButtons ? ui->buttons[button].modifiers : PrAppModifierFlags(0);
}

PrAppModifierFlags prUiModifiers(const PrUi* ui) {
    return ui->modifiers;
}

uint32_t prUiPressCount(const PrUi* ui, uint8_t button) {
    return button < kUiButtons ? ui->buttons[button].presses : 0;
}

bool prUiPressedOutside(const PrUi* ui, PrLayoutNode node, uint8_t button) {
    UiTracking* t = trackingOf(ui, node);
    if (t != nullptr)
        t->pressOutside = true;
    if (button >= kUiButtons || !ui->pressedRound[button])
        return false;
    // What is beside the topmost modal dialog is inert, and no press reaches it, outside it or not.
    PrLayoutNode modal = ui->pressModal[button];
    if (modal != kPrLayoutNodeNone && !owned(ui, node, modal))
        return false;
    const UiSlot* s = findSlot(ui, node);
    return s == nullptr || s->pressRound != ui->roundId;
}

bool prUiDismissed(PrUi* ui, PrLayoutNode node, PrLayoutNode from) {
    bool key = false;
    const PrAppKey dismissing[] = {PrAppKey_Escape, PrAppKey_GoBack};
    for (PrAppKey dismisses : dismissing) {
        key = prUiKeyPressed(ui, node, dismisses, 0) || key;
        if (from != kPrLayoutNodeNone)
            key = prUiKeyPressed(ui, from, dismisses, 0) || key;
    }
    bool outside = false;
    for (uint8_t button = 0; button < 3 && !outside; ++button) {
        outside = prUiPressedOutside(ui, node, button) && (from == kPrLayoutNodeNone || prUiPressedOutside(ui, from, button));
    }
    return key || outside;
}

uint32_t prUiPressRepeats(PrUi* ui, PrLayoutNode node, uint8_t button, double delay, double interval) {
    if (!prUiIsPressed(ui, node, button) || interval <= 0)
        return 0;
    UiButton& b = ui->buttons[button];
    ui->repeating = true;
    trackTime(ui, node);
    auto ticks = [&](PrClockTime at) -> double {
        double since = (at - b.pressTime) - delay;
        return since < 0 ? 0 : 1 + double(uint64_t(since / interval));
    };
    double from = ticks(b.repeatTime);
    double to = ticks(ui->time);
    b.repeatTime = ui->time;
    return to > from ? uint32_t(to - from) : 0;
}

bool prUiActivated(const PrUi* ui, PrLayoutNode node) {
    trackNode(ui, node);
    if (node == kPrLayoutNodeNone || (prUiFlags(ui, node) & PrUiFlag_Disabled) != 0)
        return false;
    if (ui->clicked[0] == node || ui->keyActivated == node)
        return true;
    for (uint32_t i = 0; i < ui->activations.count; ++i) {
        if (ui->activations.data[i] == node)
            return true;
    }
    return false;
}

bool prUiActivatedWithin(const PrUi* ui, PrLayoutNode node) {
    trackNode(ui, node);
    if (node == kPrLayoutNodeNone)
        return false;
    // The nodes within were routed to by the committed round, and may not be created yet in this one.
    auto activated = [&](PrLayoutNode at) {
        bool enabled = at != kPrLayoutNodeNone && (builtFlags(ui, at) & PrUiFlag_Disabled) == 0;
        return enabled && !expands(ui, at) && owned(ui, at, node);
    };
    if (activated(ui->clicked[0]) || activated(ui->keyActivated))
        return true;
    for (uint32_t i = 0; i < ui->activations.count; ++i) {
        if (activated(ui->activations.data[i]))
            return true;
    }
    return false;
}

void prUiActivate(PrUi* ui, PrLayoutNode node) {
    // A build's activation resolves in the frame's next round, and another's in the next frame.
    ui->nextActivations.push(node);
    ui->frameRequested = ui->frameRequested || !ui->building;
    touchNode(ui, node, ui->roundId + 1, ui->building);
    // The nodes that it is within answer whether a node within them was activated.
    markChain(ui, node, ui->roundId + 1);
}

bool prUiMenuRequested(const PrUi* ui, PrLayoutNode node, PrUiMenuRequest* PR_NULLABLE request) {
    trackNode(ui, node);
    if (node == kPrLayoutNodeNone || ui->menuRequested != node)
        return false;
    if (request != nullptr)
        *request = ui->menuRequest;
    return true;
}

bool prUiDrag(const PrUi* ui, PrLayoutNode node, uint8_t button, float threshold, PrUiDrag* out) {
    trackNode(ui, node);
    *out = PrUiDrag{};
    if (button >= kUiButtons || node == kPrLayoutNodeNone || ui->buttons[button].node != node)
        return false;
    const UiButton& b = ui->buttons[button];
    if (!b.dragging && !b.released && !b.cancelled)
        return false;
    *out = PrUiDrag{
        .origin = b.origin,
        .position = b.position,
        .delta = b.delta,
        .velocity = dragVelocity(b),
        .active = b.dragging,
        .moved = b.reach > threshold * threshold,
        .released = b.released,
        .cancelled = b.cancelled,
    };
    return true;
}

void prUiCancelDrag(PrUi* ui, PrLayoutNode node) {
    PR_ASSERT(ui->building);
    for (uint32_t i = 0; i < kUiButtons; ++i) {
        UiButton& b = ui->buttons[i];
        if (node == kPrLayoutNodeNone || b.node != node || !b.dragging)
            continue;
        endDrag(b, false);
        b.capture = kPrLayoutNodeNone;
        if (i == 0 && !ui->payload.external)
            ui->payload = UiCarry{};
    }
}

bool prUiWheel(const PrUi* ui, PrLayoutNode node, PrVec2* out) {
    trackEvents(ui, node);
    for (uint32_t i = 0; i < ui->wheels.count; ++i) {
        if (ui->wheels.data[i].node == node) {
            *out = ui->wheels.data[i].delta;
            return true;
        }
    }
    *out = PrVec2{};
    return false;
}

void prUiDragStart(PrUi* ui, PrLayoutNode source, float threshold, uint64_t kind, uint64_t value, PrUiPayloadFlags flags) {
    PR_ASSERT(kind != kPrUiPayloadKindSystem);
    // The press that handed a payload to the system holds its capture until the system takes the pointer, and arms no
    // other payload while the system carries the first.
    if (!prUiIsPressed(ui, source, 0) || ui->payload.armed || ui->hasExported)
        return;
    ui->payload = UiCarry{
        .payload = {.kind = kind, .value = value, .source = source},
        .threshold = threshold,
        .flags = flags,
        .armed = true,
    };
    carry(ui);
}

void prUiDragStartContent(PrUi* ui, PrLayoutNode source, float threshold, const PrAppDragDesc* desc) {
    PR_ASSERT(ui->building);
    const UiButton& b = ui->buttons[0];
    if (ui->window == nullptr || !prUiIsPressed(ui, source, 0) || ui->payload.armed || ui->hasExported)
        return;
    if (!b.dragging || b.reach < threshold * threshold)
        return;
    ui->exported = PrUiPayload{.kind = kPrUiPayloadKindSystem, .source = source, .forms = desc->content.forms};
    ui->hasExported = true;
    prAppWindowDragStart(ui->window, desc);
}

const PrUiPayload* PR_NULLABLE prUiDragging(const PrUi* ui) {
    if (ui->payload.carried)
        return &ui->payload.payload;
    return ui->dropEnded ? &ui->droppedPayload : nullptr;
}

bool prUiIsDropTarget(PrUi* ui, PrLayoutNode node, uint64_t kind) {
    trackNode(ui, node);
    ui->dropTargets.push(UiDropTarget{.node = node, .kind = kind});
    return node != kPrLayoutNodeNone && ui->dropOver == node && ui->payload.payload.kind == kind;
}

const PrUiPayload* PR_NULLABLE prUiDropped(const PrUi* ui, PrLayoutNode node) {
    trackNode(ui, node);
    return node != kPrLayoutNodeNone && ui->dropped == node ? &ui->droppedPayload : nullptr;
}

const PrUiPayload* PR_NULLABLE prUiExportEnded(const PrUi* ui, PrAppDragOperation* operation) {
    *operation = ui->exportEnded ? ui->endedOperation : PrAppDragOperation_None;
    return ui->exportEnded ? &ui->endedPayload : nullptr;
}

bool prUiKeyPressed(PrUi* ui, PrLayoutNode node, PrAppKey key, PrAppModifierFlags modifiers) {
    trackNode(ui, node);
    PR_ASSERT(ui->building);
    PR_ASSERT((modifiers & PrAppModifierFlag_CapsLock) == 0);
    ui->claims.push(UiClaim{node, key, modifiers, false});
    return ui->keyed.node == node && node != kPrLayoutNodeNone && ui->keyed.key == key &&
        ui->keyed.modifiers == modifiers && !ui->keyed.capture;
}

bool prUiKeyCaptured(PrUi* ui, PrLayoutNode node, PrAppKey key, PrAppModifierFlags modifiers) {
    trackNode(ui, node);
    PR_ASSERT(ui->building);
    PR_ASSERT((modifiers & PrAppModifierFlag_CapsLock) == 0);
    ui->claims.push(UiClaim{node, key, modifiers, true});
    return ui->keyed.node == node && node != kPrLayoutNodeNone && ui->keyed.key == key &&
        ui->keyed.modifiers == modifiers && ui->keyed.capture;
}

bool prUiKeyRepeated(const PrUi* ui) {
    PR_ASSERT(ui->building);
    return ui->keyed.node != kPrLayoutNodeNone && ui->keyedRepeat;
}

PrUiEvents prUiEvents(const PrUi* ui, PrLayoutNode node) {
    trackNode(ui, node);
    trackEvents(ui, node);
    uint32_t first = 0;
    while (first < ui->routed.count && ui->routed.data[first].node != node)
        ++first;
    uint32_t end = first;
    while (end < ui->routed.count && ui->routed.data[end].node == node)
        ++end;
    if (first == end)
        return PrUiEvents{nullptr, 0};
    return PrUiEvents{&ui->events.data[first], end - first};
}

PrLayoutNode prUiFocus(const PrUi* ui) {
    return ui->focus;
}

void prUiSetKeyRoot(PrUi* ui, PrLayoutNode node) {
    PR_ASSERT(ui->building);
    // The key root is the round's, which a kept build would not set again.
    if (ui->tracking.count != 0)
        ui->tracking.last().outside = true;
    ui->keyRoot = node;
}

void prUiSetFocus(PrUi* ui, PrLayoutNode node) {
    if (node == kPrLayoutNodeNone) {
        ui->focus = kPrLayoutNodeNone;
        ui->focusRequested = false;
        return;
    }
    ui->focusRequest = node;
    ui->focusRequested = true;
}

bool prUiIsFocused(const PrUi* ui, PrLayoutNode node) {
    trackNode(ui, node);
    return node != kPrLayoutNodeNone && ui->focus == node;
}

bool prUiIsFocusWithin(const PrUi* ui, PrLayoutNode node) {
    trackNode(ui, node);
    const UiSlot* s = findSlot(ui, node);
    return s != nullptr && s->focusRound == ui->roundId && ui->focus != kPrLayoutNodeNone;
}

bool prUiIsFocusVisible(const PrUi* ui, PrLayoutNode node) {
    trackNode(ui, node);
    return node != kPrLayoutNodeNone && ui->focus == node && ui->focusVisible;
}

PrLayoutNode prUiFind(const PrUi* ui, PrLayoutNode from, PrLayoutNode scope, PrUiStep step, PrUiFlags flags, bool wrap) {
    return stepWhere(ui, from, scope, step, wrap, [&](PrLayoutNode at) { return takes(ui, at, flags); });
}

PrLayoutNode prUiFocusMove(PrUi* ui, PrLayoutNode scope, PrUiStep step, bool wrap) {
    PrLayoutNode next = focusStep(ui, ui->focus, scope, step, wrap);
    if (next != kPrLayoutNodeNone)
        prUiSetFocus(ui, next);
    return next;
}

void* prUiState(PrUi* ui, PrLayoutNode node, const void* owner, uint64_t key, uint32_t size) {
    return stateOf(ui, node, owner, key, size).data;
}

void* prUiStateWithDestroy(PrUi* ui, PrLayoutNode node, const void* owner, uint64_t key, uint32_t size,
        PrUiStateDestroyFn destroy) {
    UiState& state = stateOf(ui, node, owner, key, size);
    state.destroy = destroy;
    return state.data;
}

float prUiTween(PrUi* ui, PrLayoutNode node, const void* owner, uint64_t key, float target, double duration,
        double delay, const PrLayoutEasing* PR_NULLABLE easing) {
    UiTween* t = static_cast<UiTween*>(stateOf(ui, node, owner, key, sizeof(UiTween)).data);
    if (!t->started || duration <= 0) {
        *t = UiTween{.from = target, .target = target, .value = target, .start = ui->time, .started = true};
        return target;
    }
    return tweenTo(ui, node, *t, target, duration, delay, easing);
}

float prUiTweenFrom(PrUi* ui, PrLayoutNode node, const void* owner, uint64_t key, float from, float target,
        double duration, double delay, const PrLayoutEasing* PR_NULLABLE easing) {
    UiTween* t = static_cast<UiTween*>(stateOf(ui, node, owner, key, sizeof(UiTween)).data);
    if (duration <= 0) {
        *t = UiTween{.from = target, .target = target, .value = target, .start = ui->time, .started = true};
        return target;
    }
    if (!t->started)
        *t = UiTween{.from = from, .target = from, .value = from, .start = ui->time, .started = true};
    return tweenTo(ui, node, *t, target, duration, delay, easing);
}

PrUiPresence prUiPresence(PrUi* ui, PrLayoutNode node, const void* owner, uint64_t key, bool shown, double enter,
        double exit, const PrLayoutEasing* PR_NULLABLE easing) {
    UiTween* t = static_cast<UiTween*>(stateOf(ui, node, owner, key, sizeof(UiTween)).data);
    // Content starts hidden, so that it moves in the first time it shows too.
    if (!t->started)
        *t = UiTween{.start = ui->time, .started = true};
    float target = shown ? 1.0f : 0.0f;
    double duration = shown ? enter : exit;
    float progress = target;
    if (duration > 0)
        progress = tweenTo(ui, node, *t, target, duration, 0, easing);
    else
        *t = UiTween{.from = target, .target = target, .value = target, .start = ui->time, .started = true};
    return PrUiPresence{.progress = progress, .present = shown || progress > 0, .leaving = !shown && progress > 0};
}

PrClockTime prUiTimelineOrigin(const PrUi* ui) {
    return ui->timelineOrigin;
}

void prUiAnimate(PrUi* ui, PrLayoutNode node, PrLayoutTrack track) {
    PR_ASSERT(ui->building && track.keyframeCount != 0);
    // The node's slot marks whether a round keeps it, which keeps the track.
    slotOf(ui, node);
    uint32_t first = ui->keyframes.count;
    ui->keyframes.append(track.keyframes, track.keyframeCount);
    track.node = node;
    ui->tracks.push(UiTrack{.track = track, .first = first});
}

void prUiSetEditSink(PrUi* ui, PrLayoutNode node, PrUiEditFn PR_NULLABLE fn, void* PR_NULLABLE context) {
    PrLayoutNode provider = kPrLayoutNodeNone;
    void* found = prUiContext(ui, node, &kUiOwner, UiContextKey_EditSink, &provider);
    void* data;
    if (found != nullptr && provider == node)
        data = found;
    else
        data = prUiProvide(ui, node, &kUiOwner, UiContextKey_EditSink, uint32_t(sizeof(UiEditSink)));
    *static_cast<UiEditSink*>(data) = UiEditSink{.fn = fn, .context = fn != nullptr ? context : nullptr};
}

void prUiEdit(PrUi* ui, PrLayoutNode control, PrUiEditPhase phase) {
    const UiEditSink* sink = static_cast<const UiEditSink*>(prUiContext(ui, control, &kUiOwner, UiContextKey_EditSink, nullptr));
    if (sink != nullptr && sink->fn != nullptr)
        sink->fn(sink->context, control, phase);
}

PrLayoutGroupIndex prUiGroup(PrUi* ui, const PrUiGroupRecipe* recipe) {
    UiGroups& groups = ui->groups;
    uint64_t seed = prHashBytes(&recipe->owner, sizeof recipe->owner, reinterpret_cast<uintptr_t>(recipe->type));
    uint32_t hash = uint32_t(prHashBytes(recipe->bytes, recipe->size, seed));
    uint32_t at = groups.index.find(hash, [&](uint32_t i) {
        const UiGroupEntry& e = groups.entries.data[i];
        return e.type == recipe->type && e.owner == recipe->owner && e.size == recipe->size &&
            prMemEquals(groups.bytes.data + e.offset, recipe->bytes, recipe->size);
    });
    if (at != kHashMissing) {
        UiGroupEntry& e = groups.entries.data[at];
        e.used = ui->roundId;
        return e.group;
    }
    PrLayoutGroupIndex group = makeGroup(ui, *recipe);
    prLayoutGroupRetain(ui->tree, recipe->kind, group);
    if (recipe->base != 0)
        prLayoutGroupRetain(ui->tree, recipe->kind, recipe->base);
    uint32_t offset = groups.bytes.count;
    groups.bytes.append(static_cast<const uint8_t*>(recipe->bytes), recipe->size);
    groups.index.insert(hash, groups.entries.count);
    groups.entries.push(UiGroupEntry{
        .type = recipe->type,
        .owner = recipe->owner,
        .hash = hash,
        .offset = offset,
        .size = recipe->size,
        .used = ui->roundId,
        .group = group,
        .base = recipe->base,
        .kind = recipe->kind,
    });
    return group;
}

const void* PR_NULLABLE prUiRecordFind(PrUi* ui, const void* type, const void* PR_NULLABLE owner, PrLayoutStyleIndex* out) {
    PR_ASSERT(ui->building);
    UiRecordCache& cache = ui->records;
    uint32_t slot = prLayoutTreeFrameCursor(ui->tree);
    cache.calls = slot == cache.slot ? cache.calls + 1 : 0;
    cache.slot = slot;
    cache.at = kUiNone;
    if (slot == kPrLayoutFrameCursorEnd || cache.calls >= kUiRecordCalls)
        return nullptr;
    uint32_t at = slot * kUiRecordCalls + cache.calls;
    while (cache.entries.count <= at)
        cache.entries.push(UiRecordEntry{});
    cache.at = at;
    const UiRecordEntry& e = cache.entries.data[at];
    if (e.type != type || e.owner != owner)
        return nullptr;
    *out = e.style;
    return cache.bytes.data + e.offset;
}

PrLayoutStyleIndex prUiRecordStore(PrUi* ui, const PrUiPart* part, PrLayoutStyleIndex style, PrLayoutStyleIndex base) {
    UiRecordCache& cache = ui->records;
    if (cache.at == kUiNone)
        return style;
    UiRecordEntry& e = cache.entries.data[cache.at];
    cache.at = kUiNone;
    prLayoutStyleRetain(ui->tree, style);
    if (base != 0)
        prLayoutStyleRetain(ui->tree, base);
    if (e.type != nullptr)
        releaseRecordEntry(ui, e);
    if (e.capacity < part->size) {
        e.offset = cache.bytes.count;
        e.capacity = part->size;
        cache.bytes.reserve(cache.bytes.count + part->size);
        cache.bytes.count += part->size;
    }
    prMemCopy(cache.bytes.data + e.offset, part->bytes, part->size);
    e.type = part->type;
    e.owner = part->owner;
    e.size = part->size;
    e.style = style;
    e.base = base;
    return style;
}

void prUiForget(PrUi* ui, const void* owner) {
    PR_ASSERT(!ui->building);
    // The builds that read the owner's values read them again.
    ui->resetRound = ui->roundId + 1;
    ++ui->epoch;
    filterGroups(ui, [&](const UiGroupEntry& e) { return e.owner != owner; });
    for (uint32_t i = 0; i < ui->records.entries.count; ++i) {
        UiRecordEntry& e = ui->records.entries.data[i];
        if (e.type != nullptr && e.owner == owner)
            releaseRecordEntry(ui, e);
    }
}

void prUiTrackBegin(PrUi* ui, PrLayoutNode node, const PrUiTrackType* PR_NULLABLE type, void* PR_NULLABLE context) {
    PR_ASSERT(ui->building);
    slotOf(ui, node).trackRound = ui->roundId;
    ui->tracking.push(UiTracking{
        .node = node,
        .contexts = ui->contexts.count,
        .reads = ui->reads.count,
        .nodes = ui->nodeReads.count,
        .extents = ui->extentReads.count,
        .scrolls = ui->scrollHolds.count,
        .portals = ui->builtPortals.count,
        .inner = ui->inner.count,
        .stamp = ++ui->trackStamp,
        .type = type,
        .context = context,
        .disabled = disabledWithin(ui, prLayoutTreeFrameParent(ui->tree, node)),
    });
}

void prUiTrackEnd(PrUi* ui, PrLayoutNode node) {
    PR_ASSERT(ui->building && ui->tracking.count != 0 && ui->tracking.last().node == node);
    UiTracking t = ui->tracking.last();
    ui->tracking.pop();
    UiState& state = stateOf(ui, node, &kUiOwner, UiStateKey_Keep, uint32_t(sizeof(UiKeepRecord)));
    state.destroy = destroyKeepRecord;
    UiKeepRecord& record = *static_cast<UiKeepRecord*>(state.data);
    copyRecord(reinterpret_cast<void**>(&record.reads), &record.count, ui->reads.data + t.reads,
        ui->reads.count - t.reads, uint32_t(sizeof(UiContextRead)));
    copyRecord(reinterpret_cast<void**>(&record.nodes), &record.nodeCount, ui->nodeReads.data + t.nodes,
        ui->nodeReads.count - t.nodes, uint32_t(sizeof(UiNodeRead)));
    copyRecord(reinterpret_cast<void**>(&record.inner), &record.innerCount, ui->inner.data + t.inner,
        ui->inner.count - t.inner, uint32_t(sizeof(PrLayoutNode)));
    copyRecord(reinterpret_cast<void**>(&record.extents), &record.extentCount, ui->extentReads.data + t.extents,
        ui->extentReads.count - t.extents, uint32_t(sizeof(UiMeasured)));
    copyRecord(reinterpret_cast<void**>(&record.scrolls), &record.scrollCount, ui->scrollHolds.data + t.scrolls,
        ui->scrollHolds.count - t.scrolls, uint32_t(sizeof(UiScrollHold)));
    copyRecord(reinterpret_cast<void**>(&record.portals), &record.portalCount, ui->builtPortals.data + t.portals,
        ui->builtPortals.count - t.portals, uint32_t(sizeof(UiBuiltPortal)));
    ui->reads.count = t.reads;
    ui->nodeReads.count = t.nodes;
    ui->extentReads.count = t.extents;
    ui->scrollHolds.count = t.scrolls;
    ui->builtPortals.count = t.portals;
    ui->inner.count = t.inner;
    record.round = ui->roundId;
    record.type = t.type;
    record.context = t.context;
    record.pressOutside = t.pressOutside;
    record.outside = t.outside;
    record.disabled = t.disabled;
    record.timed = t.timed;
    record.provides = t.provides;
    record.held = 0;
    gatherSubtreeReads(ui, node, record);
    listInner(ui, node);
}

bool prUiKeep(PrUi* ui, PrLayoutNode node) {
    PR_ASSERT(ui->building);
    const UiKeepRecord* found = keepRecord(ui, node);
    if (found == nullptr)
        missed(ui, PrUiKeepMissKind_Unbuilt, node);
    if (found == nullptr || !ownHolds(ui, node, *found, node))
        return reportMiss(ui, ui, node);
    // The record stays on the node, which the round keeps, so it holds while the parts build.
    UiKeepRecord& record = *const_cast<UiKeepRecord*>(found);
    // The tracked builds inside it that changed are the parts that the round builds again, each by its library, if the
    // node's own part provided no context that a part would read, and each part's library can build it again. A subtree
    // that held at the epoch has no parts while its contexts hold.
    uint32_t parts = ui->parts.count;
    bool held = record.held == ui->epoch;
    if (held && !subtreeReadsHold(ui, record, node, node))
        return reportMiss(ui, ui, node);
    for (uint32_t i = 0; i < record.innerCount && !held; ++i) {
        PrLayoutNode inner = record.inner[i];
        if (wholeHolds(ui, ui, inner, node))
            continue;
        const UiKeepRecord* part = keepRecord(ui, inner);
        if (record.provides || part == nullptr || part->type == nullptr || part->type->rebuild == nullptr) {
            ui->parts.count = parts;
            return reportMiss(ui, ui, node);
        }
        ui->parts.push(inner);
    }
    bool whole = ui->parts.count == parts;
    if (whole)
        record.held = ui->epoch;
    if (whole && prLayoutTreeFrameKeepChildren(ui->tree, node, kPrLayoutNodeNone, kPrLayoutNodeNone) ==
            kPrLayoutFrameKeepFailed) {
        missed(ui, PrUiKeepMissKind_Layout, node);
        return reportMiss(ui, ui, node);
    }
    // The node keeps its own record, flags and cursor as the round that built it gave them.
    prLayoutTreeFrameSetStyle(ui->tree, node, prLayoutNodeStyle(ui->tree, node));
    UiSlot& own = slotOf(ui, node);
    if (own.flagsRound == ui->built)
        setFlags(ui, node, own.flags);
    if (own.cursorRound == ui->built)
        own.cursorRound = ui->roundId;
    own.keptRound = ui->roundId;
    own.trackRound = ui->roundId;
    if (whole) {
        keepSlots(ui);
        keepPortals(ui, ui, node);
        listInner(ui, node);
        return true;
    }
    // The round keeps the node's subtree up to each part, and the part's library builds the part's children again,
    // under the node's tracking as a keeping, which lists nothing new for the node.
    ui->tracking.push(UiTracking{
        .node = node,
        .contexts = ui->contexts.count,
        .reads = ui->reads.count,
        .nodes = ui->nodeReads.count,
        .extents = ui->extentReads.count,
        .scrolls = ui->scrollHolds.count,
        .portals = ui->builtPortals.count,
        .inner = ui->inner.count,
        .stamp = ++ui->trackStamp,
        .keeping = true,
    });
    // Each part is under the node or in a portal that the node's own build owns, whose subtree the round keeps around
    // it in turn. The tracked builds inside the node that held keep the portals that they own whole.
    uint32_t end = ui->parts.count;
    keepAround(ui, ui, node, parts, end);
    keepOwnPortals(ui, ui, node, parts, end);
    const UiKeepRecord& built = *keepRecord(ui, node);
    const PrLayoutNode* inner = built.inner;
    uint32_t innerCount = built.innerCount;
    for (uint32_t i = 0; i < innerCount; ++i) {
        bool part = false;
        for (uint32_t k = parts; k < end && !part; ++k)
            part = ui->parts.data[k] == inner[i];
        if (!part)
            keepPortals(ui, ui, inner[i]);
    }
    ui->tracking.pop();
    ui->parts.count = parts;
    // The parts read what they read in this round. The record's own part holds as it was.
    gatherSubtreeReads(ui, node, *const_cast<UiKeepRecord*>(keepRecord(ui, node)));
    listInner(ui, node);
    return true;
}

void prUiChanged(PrUi* ui) {
    ++ui->epoch;
}

void prUiRebuild(PrUi* ui, PrLayoutNode node) {
    touchNode(ui, node, ui->roundId + 1, ui->building);
}

void prUiRead(PrUi* ui, PrLayoutNode node) {
    if (ui->tracking.count != 0 && !ui->tracking.last().keeping && node != kPrLayoutNodeNone)
        readNode(ui, ui->tracking.last(), node);
}

void prUiSetKeepMissFn(PrUi* ui, PrUiKeepMissFn PR_NULLABLE fn, void* PR_NULLABLE context) {
    ui->keepMissFn = fn;
    ui->keepMissContext = context;
}

PrStringView prUiKeepMissName(PrUiKeepMissKind kind) {
    static constexpr PrStringView kNames[] = {
        "Inputs",
        "Unbuilt",
        "Reset",
        "Outside",
        "Timed",
        "Reached",
        "Disabled",
        "Press",
        "State",
        "Extent",
        "Scroll",
        "Context",
        "Library",
        "Layout",
    };
    static_assert(countOf(kNames) == PrUiKeepMissKind_Layout + 1, "a name for each kind of miss");
    PR_ASSERT(kind < countOf(kNames));
    return kNames[kind];
}

PrLayoutNode prUiMemo(PrUi* ui, PrLayoutNode parent, const PrUiMemoDesc* desc) {
    PR_ASSERT(ui->building);
    const PrUiMemoType& type = *desc->type;
    PrLayoutNode node = prUiElement(ui, parent, desc->key, 0, 0);
    const UiMemoRecord& kept = memoRecordOf(ui, node);
    bool same = kept.type == &type && kept.inputs != nullptr && kept.size == desc->size;
    if (same && type.equal != nullptr)
        same = type.equal(kept.inputs, desc->inputs, desc->size);
    else if (same)
        same = prMemEquals(kept.inputs, desc->inputs, desc->size);
    if (!same) {
        missed(ui, kept.inputs != nullptr ? PrUiKeepMissKind_Inputs : PrUiKeepMissKind_Unbuilt, node);
        reportMiss(ui, ui, node);
    }
    if (!same || !prUiKeep(ui, node)) {
        buildMemo(ui, ui, node, type, desc->context, desc->inputs, desc->result);
        // The copy is made from the inputs that the build read, and replaces the last one once it is made.
        void* copy = prMemoryAlloc(desc->size != 0 ? desc->size : 1);
        if (type.copy != nullptr)
            type.copy(copy, desc->inputs, desc->size);
        else
            prMemCopy(copy, desc->inputs, desc->size);
        UiMemoRecord& record = memoRecordOf(ui, node);
        destroyMemoRecord(&record);
        record = UiMemoRecord{.type = &type, .context = desc->context, .inputs = copy, .size = desc->size};
    }
    if (desc->result != nullptr)
        prUiRead(ui, node);
    return node;
}

void prUiScrollTo(PrUi* ui, PrLayoutNode node, PrLayoutScrollVec offset, PrUiScrollBehavior behavior) {
    scrollTo(ui, node, offset, behavior);
}

void prUiScrollTarget(const PrUi* ui, PrLayoutNode node, PrLayoutScrollVec* out) {
    *out = scrollTargetOf(ui, node);
}

void prUiReveal(PrUi* ui, PrLayoutNode node, PrUiScrollBehavior behavior) {
    revealNode(ui, node, behavior);
}

void prUiRevealRect(PrUi* ui, PrLayoutNode node, PrLayoutRect rect, PrUiScrollBehavior behavior) {
    revealRect(ui, node, rect, behavior);
}

void prUiSetSemantics(PrUi* ui, PrLayoutNode node, const PrSemanticNodeDesc* desc) {
    PR_ASSERT(ui->building && desc->role < PrSemanticRole_Count);
    UiSemantic& semantic = semanticSlot(ui, node);
    semantic.round = ui->roundId;
    semantic.hidden = false;
    semantic.desc = *desc;
    for (uint32_t i = 0; i < countOf(kUiSemanticStrings); ++i) {
        prRawStringReplace(&semantic.strings[i], desc->*kUiSemanticStrings[i]);
        semantic.desc.*kUiSemanticStrings[i] = PrStringView{};
    }
}

void prUiHideSemantics(PrUi* ui, PrLayoutNode node) {
    PR_ASSERT(ui->building);
    UiSemantic& semantic = semanticSlot(ui, node);
    semantic.round = ui->roundId;
    semantic.hidden = true;
}

void prUiOpens(PrUi* ui, PrLayoutNode node, PrSemanticPopup kind, bool open) {
    PR_ASSERT(kind < PrSemanticPopup_Count);
    UiSemantic& semantic = amendedSemantic(ui, node);
    semantic.addedStates |= PrSemanticStateFlag_Expandable | (open ? PrSemanticStateFlag_Expanded : 0);
    semantic.addedActions |= open ? PrSemanticActionFlag_Collapse : PrSemanticActionFlag_Expand;
    semantic.addedPopup = kind;
}

void prUiDescribes(PrUi* ui, PrLayoutNode node, PrStringView text) {
    UiSemantic& semantic = amendedSemantic(ui, node);
    if (text.size == 0)
        return;
    if (prRawStringView(&semantic.addedDescription).size != 0)
        prRawStringAppend(&semantic.addedDescription, " ");
    prRawStringAppend(&semantic.addedDescription, text);
}

void prUiControls(PrUi* ui, PrLayoutNode node, PrLayoutNode controlled) {
    amendedSemantic(ui, node).addedControlled = controlled;
}

void prUiActiveDescendant(PrUi* ui, PrLayoutNode node, PrLayoutNode active) {
    amendedSemantic(ui, node).addedActive = active;
}

void prUiSemanticAppend(PrUi* ui, PrUiViewport viewport, PrSemanticTree* tree, PrSemanticNode parent) {
    PR_ASSERT(!ui->building);
    PrLayoutNode root = viewportRoot(ui, viewport);
    if (root != kPrLayoutNodeNone)
        appendViewportSemantics(ui, viewport, root, tree, parent);
}

uint64_t prUiSemanticId(const PrUi* ui, PrLayoutNode node) {
    return node != kPrLayoutNodeNone && prLayoutNodeIsValid(ui->tree, node) ? nodeId(ui, node) : 0;
}

bool prUiSemanticAct(PrUi* ui, uint64_t id, PrSemanticActionFlags action, PrStringView value) {
    return semanticAct(ui, nodeWithId(ui, id), action, value);
}

void prUiWindowSemantics(void* PR_NULLABLE ui, PrAppSemanticsFn done, void* PR_NULLABLE doneContext) {
    PrUi* context = static_cast<PrUi*>(ui);
    PrSemanticNodeDesc root = prSemanticNodeDescDefault(PrSemanticRole_Application);
    if (context->window != nullptr)
        root.name = prAppWindowTitle(context->window);
    PrSemanticTree* tree = prSemanticTreeCreate(&root);
    prUiSemanticAppend(context, kPrUiViewportMain, tree, kPrSemanticRoot);
    done(doneContext, tree);
    prSemanticTreeDestroy(tree);
}

void prUiWindowAct(void* PR_NULLABLE ui, const PrSemanticAddress* address, PrSemanticActionFlags action,
        PrStringView value, PrAppActedFn done, void* PR_NULLABLE doneContext) {
    // The context embeds no other producer's tree, so its nodes' addresses have no scopes.
    done(doneContext, address->scopeCount == 0 && prUiSemanticAct(static_cast<PrUi*>(ui), address->key, action, value));
}

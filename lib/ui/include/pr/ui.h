// Immediate-mode interaction: input routing, focus, pointer capture, scrolling and retained state for a layout tree
// that the application declares in full every round (pr/layout_frame.h). It also holds what the component libraries
// over it share, so that several libraries can build one tree: keys, the overlay, edit gestures and records.
//
// A context is bound to one tree. Each round has two steps. First, the context routes queued input against the tree
// committed by the previous round, using hit testing in paint order. Then it calls the application's build function,
// which creates the tree again, sets each node's input flags, and queries the input that reached each node. A node that
// the frame matches to a committed node keeps its handle, so the handle the build holds is the same handle that input
// was routed to. During a build, queries report the input routed in the current round, and geometry queries report the
// previous round's layout.
//
// A context and its tree must be used from one thread at a time.

#pragma once

#include "pr/app.h"
#include "pr/app_display.h"
#include "pr/app_user_preferences.h"
#include "pr/base.h"
#include "pr/color.h"
#include "pr/draw_display.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/layout_animation.h"
#include "pr/layout_compositor.h"
#include "pr/layout_frame.h"
#include "pr/layout_scene.h"
#include "pr/layout_tree.h"
#include "pr/raw_string.h"
#include "pr/semantic.h"
#include "pr/string_view.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Contexts

// Input routing and retained state for one layout tree.
typedef struct PrUi PrUi;

// Parameters for creating a context.
typedef struct PrUiDesc {
    // The tree that the context routes input against, and that each frame lays out.
    PrLayoutTree* tree;

    // The compositor that presents the tree (pr/layout_compositor.h): each frame commits the tree's scene to it as the
    // scene that it presents, in the target's pixels of the frame's display. It runs on the clock that the frames'
    // times are on: for an application's window, the application's clock (prAppClock). Its frames show the scrollbars
    // as the context's input and scrolls make them active.
    PrLayoutCompositor* compositor;

    // The rounds that a frame runs at most to resolve the user's input, or 4 for 0 (prUiSetRoundLimit).
    uint32_t roundLimit;
} PrUiDesc;

// Creates a context. The tree and the compositor must outlive the context.
PrUi* prUiCreate(const PrUiDesc* desc);

// Sets the rounds that a frame runs at most to resolve the user's input, or 4 for 0. A limit keeps the application
// responsive under a burst of input: what is left waits for the next frame, a frame later. A frame that drains
// (PrUiFrameDesc::drain) runs past it.
void prUiSetRoundLimit(PrUi* ui, uint32_t limit);

// Destroys the context and any input still queued, and closes the portals' windows. The context's window, its
// application, and the renderer and display that the portals' windows present with (prUiSetRenderer) must still be
// valid.
void prUiDestroy(PrUi* PR_NULLABLE ui);

// Returns the compositor that the context commits its tree to (PrUiDesc::compositor). A widget that shows content that
// another client commits, such as a document, shows it in a slot of the tree (PrLayoutContentKind_Embed) and has the
// client commit to this compositor for the slot's embed.
PrLayoutCompositor* prUiCompositor(const PrUi* ui);

// Returns the tree that the context routes input against.
PrLayoutTree* prUiTree(const PrUi* ui);

// Sets the window that shows the context's main viewport, or none, or returns it. The window is the context's way to
// the platform: what its widgets ask of the system goes through the window and its application, and the context's
// output is the window's. Without a window, the context and its widgets work within the tree alone, and what needs the
// system does nothing. Setting another window drops what the context waits for from the previous one and closes the
// portals' windows. The next frame opens them again against the new window. Call between frames.
void prUiSetWindow(PrUi* ui, PrAppWindow* PR_NULLABLE window);
PrAppWindow* PR_NULLABLE prUiWindow(const PrUi* ui);

// A viewport that shows a root of the tree: the main viewport, which shows the round's first root, or the viewport of a
// portal that shows in a window of its own, which is the portal's key.
typedef uint64_t PrUiViewport;

// The main viewport.
enum { kPrUiViewportMain = 0 };

// Copies an event and its text into the queue for the next frame. The event's position, if it has one, is in px of
// `viewport`. Must not be called during a build. A Paste event goes to the focused control.
void prUiPushEvent(PrUi* ui, PrUiViewport viewport, const PrAppEvent* event);

// Reads the clipboard's text and delivers it to `control` as a Paste event in a later frame, whose request the read
// makes. If a read is pending, its text goes to `control` instead of starting another read. A read that fails pastes
// nothing. A clipboard without text, such as one holding an image, pastes the empty string: a control that inserts text
// ignores it, and a terminal still tells its program that the user pasted, so the program can read the clipboard
// itself. Destroying the context cancels the read.
void prUiPaste(PrUi* ui, PrLayoutNode control);

// ---------------------------------------------------------------------------------------------------------------------
// Frames and rounds

// The timing of one round. All rounds in a frame share the frame's time. Only the first round carries the frame's
// delta.
typedef struct PrUiRound {
    PrClockTime time;               // the frame's time (PrUiFrameDesc::time)
    double delta;                   // milliseconds since the previous frame in the first round, and zero in the later
    uint32_t index;                 // position of this round within the frame, starting at 0
} PrUiRound;

// Declares the whole tree for one round. The tree's frame is already open when the function is called. The function
// creates every node, the first that it creates with no parent being the root that the round lays out in the viewport,
// and may update application state in response to the round's input. It must not run a frame, and must not keep
// pointers returned by event queries after it returns.
typedef void (*PrUiBuildFn)(void* PR_NULLABLE context, PrUi* ui, const PrUiRound* round);

// Parameters for one frame (prUiFrameDescFromAppFrame).
typedef struct PrUiFrameDesc {
    PrClockTime time;               // on the clock that the compositor runs on (PrUiDesc::compositor)
    double delta;                   // milliseconds since the previous frame
    PrVec2 extent;                  // main viewport size in px, used for each round's layout

    // Whether the frame resolves everything that came before it, as a driver of the application that waits for its
    // input to take effect needs (PrAppFrame::drain): it runs rounds past the round limit until no input is queued and
    // no round is asked for, those that a later frame would run included.
    bool drain;

    // The display that the frame is shown on, whose pixel ratio the tree lays out for, and the user's preferences. A
    // build reads them through prUiDisplay and prUiUserPreferences.
    PrAppDisplay display;
    PrAppUserPreferences preferences;

    // The window's safe area, which its content keeps clear of, and its backdrop, which shows behind the content where
    // the window's root has no background. A build reads them through prUiSafeArea and prUiBackdrop.
    PrAppInsets safeArea;
    PrAppWindowBackdrop backdrop;
} PrUiFrameDesc;

// Returns the parameters of a frame of a window's frame `frame`.
PrUiFrameDesc prUiFrameDescFromAppFrame(const PrAppFrame* frame);

// Runs a frame of rounds, up to the round limit (prUiSetRoundLimit), or until it resolves everything if it drains. Each
// round routes input, calls `build`, and lays out the tree.
//
// A round routes queued events in order and stops before an event that would make a query ambiguous: a second press or
// release of the same button, or a second key press. After a round that routes a press, a release or a key press, the
// next round routes nothing, and a round that activates a node that a build marked (prUiActivate) is followed by
// another too. This ensures the final tree of the frame reflects the state that the input produced. The first round of
// a new context routes nothing, because there is no layout to hit test yet. Rounds go on while input is queued, while
// an activation or a round for this frame is asked for (prUiActivate, prUiRequestRound), and, if the frame drains,
// while a round for the next frame is asked for. Input left over when the round limit is reached stays queued for the
// next frame, and so do the rounds for the next frame.
//
// The frame ends by committing the tree's scene and scroll offsets to the context's compositor, whose frames the host
// presents. If the portals show in windows of their own, the frame then updates the portals' windows. Returns the
// number of rounds run.
uint32_t prUiFrame(PrUi* ui, const PrUiFrameDesc* desc, PrUiBuildFn build, void* PR_NULLABLE context);

// Returns the round being built. Valid only during a build.
const PrUiRound* prUiCurrentRound(const PrUi* ui);

// Called once the round's build returns, before the round ends.
typedef void (*PrUiDeferFn)(void* PR_NULLABLE context, PrUi* ui);

// Calls `fn` with `context` once the current build returns, before the context resolves the round and lays it out, once
// for each time that it is deferred. A library defers what it finishes only once the build has created more, such as
// the record of the element that a builder closes last, or the style of children whose last a widget knows only then.
// Calls run last deferred first, so a builder that defers its end before its widgets defer theirs ends after them, and
// the calls that a call defers run next. Calls may create nodes, open elements again and defer further calls. Call
// during a build.
void prUiDefer(PrUi* ui, PrUiDeferFn fn, void* PR_NULLABLE context);

// Returns the display and the user's preferences of the frame that runs, or of the last frame between frames. Before
// the first frame they are prAppDisplayDefault and the neutral preferences.
PrAppDisplay prUiDisplay(const PrUi* ui);
PrAppUserPreferences prUiUserPreferences(const PrUi* ui);

// Returns the window's safe area and its backdrop in the frame that runs, or in the last frame between frames, as the
// window's root reads them (prUiBuilderWindow).
PrAppInsets prUiSafeArea(const PrUi* ui);
PrAppWindowBackdrop prUiBackdrop(const PrUi* ui);

// Requests another frame, which prUiOutput reports until the next frame begins: for what changes with time, or for a
// change that the application made apart from a build. A build that changed what it shows asks for a round instead
// (prUiRequestRound).
void prUiRequestFrame(PrUi* ui);

// When a round that a build asks for runs.
enum {
    // In this frame, within the round limit: for what shows this frame, as a result of the layout that the round asks
    // for.
    PrUiRoundTiming_ThisFrame,
    // In the next frame, as what can lag a frame does: a menu that takes focus once it is laid out. A frame that drains
    // runs it at once.
    PrUiRoundTiming_NextFrame,
};
typedef uint8_t PrUiRoundTiming;

// Asks for another round, so that a build sees what the layout of its round made of what it declared, at `timing`.
// Outside a build, the request is for the next frame's rounds.
void prUiRequestRound(PrUi* ui, PrUiRoundTiming timing);

// Requests another frame for an animation on `node` that runs without input, such as a spinner's, if the node was shown
// at the last layout (prLayoutNodeShownBounds) or has not been laid out yet. A node that is scrolled or clipped out of
// view requests no frames until it is shown again.
void prUiRequestMotion(PrUi* ui, PrLayoutNode node);

// Requests a frame at `time`, on the clock of the frames' times, which prUiOutput reports until the next frame begins.
// The earliest request of a frame stands. Nothing runs until then, so this is the form for what changes at a known
// time.
void prUiRequestFrameAt(PrUi* ui, PrClockTime time);

// Requests a frame at `time` for a change on `node` that runs without input, such as a caret's blink, under the
// condition of prUiRequestMotion.
void prUiRequestMotionAt(PrUi* ui, PrLayoutNode node, PrClockTime time);

// ---------------------------------------------------------------------------------------------------------------------
// Node keys
//
// A node is identified by its parent and its index among its parent's unkeyed children of its kind, which suits what
// the build creates in the same place in every round. A key replaces the index: it identifies the node among its
// parent's children, so it holds while its siblings change, for rows that reorder and panels that come and go
// (pr/layout_frame.h). A node's identity is therefore its parent's and its own, and a node keeps it only while its
// parent does: what is inside a container that comes and goes among its siblings follows the container, unless the
// container has a key.
//
// A key that a frame gives two children of one parent is a caller's error. Layout makes the second node without the key
// and reports both nodes (prLayoutTreeDuplicateKeys), and each round of the next frame outlines both in the overlay.

// A node's identity among its parent's children, chosen by the caller: an id from the caller's data, a constant for a
// part of a widget, or a hash of a name (prHashString). Zero is no key.
typedef uint64_t PrUiKey;

// Returns the key that layout gives a node created under `parent` with `key` (pr/layout_frame.h), which is unique in
// the tree: `key` composed with the parent's identity, its own layout key if it has one and the parent itself
// otherwise, which stays the same while layout matches it from round to round. Returns zero if `key` is zero. lib/ui's
// own creations compose their keys with it, and a library that creates through layout's frame calls passes layout what
// it returns.
uint64_t prUiLayoutKey(const PrUi* ui, PrLayoutNode parent, PrUiKey key);

// ---------------------------------------------------------------------------------------------------------------------
// Nodes

// The input a node accepts.
//
// A disabled node keeps its identity and retained state but receives no presses, focus or keys. It still blocks the
// pointer from reaching nodes beneath it. The nodes created under a disabled node are disabled too, so a container
// disables what it holds. A transparent node lets the pointer pass through to nodes beneath it. A subtree-transparent
// node does the same for itself and all of its descendants.
//
// A press focuses the innermost node under the pointer that takes focus from a press. That is a Focusable node or a
// PressFocus node. If there is none, the press clears focus. If that node keeps focus (KeepsFocus), as a toolbar's
// button does, the press leaves focus where it is, so that a field keeps the keyboard while the user presses the
// button, and the button acts on what the field holds.
//
// A PressFocus node is a region that owns keys once the user presses in it, such as a panel whose bindings apply while
// focus is within it (tabindex=-1 in HTML). A press inside it that lands on nothing focusable focuses it. prUiSetFocus
// can focus it too. Tab traversal skips it.
//
// A focus group is a container whose Focusable descendants are its items, as the radios of a radio group, the tabs of a
// tab list or the buttons of a toolbar are, and which Tab traversal counts as one stop. Tab enters the group at its
// FocusDefault item, as a radio group's selected radio is, or else at the item that last had focus, or else at the
// first item in the direction of travel, and the next Tab leaves the group. While an item has focus, an arrow along an
// axis of the group moves focus to the item before or after it, wrapping at either end, and Home and End move it to the
// first and the last item. The group takes these keys only when no node claims them. A group in a portal, such as an
// open menu, takes them before the nodes outside the portal can claim them. Left and Right follow the direction of the
// group's text: the arrow toward the inline end moves to the item after. The move happens as the key is routed, so the
// round's build sees the new focus. If the group activates as focus moves (FocusActivates), as a radio group and a tab
// list select as they move, the item is activated in the same round (prUiActivated). The items of a group inside a
// group are that inner group's. Focus that Tab or an arrow moves is revealed: the scroll containers around it scroll by
// the least that shows it (prUiReveal).
enum {
    PrUiFlag_Pressable = 1u << 0,           // receives presses and clicks, and captures the pointer while pressed
    PrUiFlag_Focusable = 1u << 1,           // receives focus from a primary press or from Tab traversal
    PrUiFlag_Disabled = 1u << 2,
    PrUiFlag_Scrollable = 1u << 3,          // a scroll container that the wheel scrolls
    PrUiFlag_WheelX = 1u << 4,              // receives horizontal wheel deltas through prUiWheel, as a canvas to pan
    PrUiFlag_FocusScope = 1u << 5,          // Tab traversal wraps within this node's subtree
    PrUiFlag_Transparent = 1u << 6,
    PrUiFlag_SubtreeTransparent = 1u << 7,
    PrUiFlag_PressFocus = 1u << 8,          // receives focus from a press within it, and not from Tab traversal
    PrUiFlag_WheelY = 1u << 9,              // receives vertical wheel deltas through prUiWheel
    PrUiFlag_Wheel = PrUiFlag_WheelX | PrUiFlag_WheelY,
    PrUiFlag_KeepsFocus = 1u << 10,         // a press within it, short of a node that takes focus, leaves focus where
                                            // it is, as in a combobox's list; Tab traversal reaches it if Focusable
    PrUiFlag_FocusGroupX = 1u << 11,        // a focus group whose items Left and Right move between
    PrUiFlag_FocusGroupY = 1u << 12,        // a focus group whose items Up and Down move between
    PrUiFlag_FocusGroup = PrUiFlag_FocusGroupX | PrUiFlag_FocusGroupY,
    PrUiFlag_FocusActivates = 1u << 13,     // a focus group that activates the item that its keys move focus to
    PrUiFlag_FocusDefault = 1u << 14,       // the node that focus enters its focus group or its portal at
    PrUiFlag_ContextMenu = 1u << 15,        // offers a context menu, which a request within it asks of it
    PrUiFlag_TouchDragX = 1u << 16,         // a finger that moves horizontally from a press within it drags it, as a
                                            // slider, and does not scroll what is around it
    PrUiFlag_TouchDragY = 1u << 17,         // a finger that moves vertically from a press within it drags it
    PrUiFlag_TouchDrag = PrUiFlag_TouchDragX | PrUiFlag_TouchDragY,

    // Content that still shows but takes no input, such as a menu while it animates out (prUiPresence): the pointer
    // passes through it, and it takes no presses, focus or keys.
    PrUiFlag_Inert = PrUiFlag_Disabled | PrUiFlag_SubtreeTransparent,
};
typedef uint32_t PrUiFlags;

// Sets the input flags of a node created in the current round. Flags do not carry over between rounds: a node has no
// flags until the round that creates it sets them. A node created under a disabled node takes PrUiFlag_Disabled as
// well, so a container sets its flags before it creates what it holds.
void prUiSetFlags(PrUi* ui, PrLayoutNode node, PrUiFlags flags);

// Adds `flags` to those that the current round set on a node, as a widget built on another widget adds the input that
// it takes.
void prUiAddFlags(PrUi* ui, PrLayoutNode node, PrUiFlags flags);

// Returns the flags that the current round set on a node, or 0 if none were set.
PrUiFlags prUiFlags(const PrUi* ui, PrLayoutNode node);

// Creates an element with prLayoutTreeFrameElement, keyed by `key` among the parent's children (prUiLayoutKey), and
// sets its input flags.
PrLayoutNode prUiElement(PrUi* ui, PrLayoutNode parent, PrUiKey key, PrLayoutStyleIndex style, PrUiFlags flags);

// Creates an element as prUiElement does, keyed by `key` across the whole tree rather than among its parent's children,
// so that it keeps its identity, its retained state and its descendants' as it moves from one parent to another, as a
// docked panel that the user drags to another group does. `key` is unique in the tree, and not zero: the caller's own
// id mixed with a key of its library, as prHashMixKeys mixes them.
PrLayoutNode prUiMovableElement(PrUi* ui, PrLayoutNode parent, PrUiKey key, PrLayoutStyleIndex style, PrUiFlags flags);

// Returns true if a node created in the current round is disabled, by its own flags or those of a node that it was
// created under.
bool prUiIsDisabled(PrUi* ui, PrLayoutNode node);

// ---------------------------------------------------------------------------------------------------------------------
// Overlay

// Returns the round's overlay, a layer that covers the main viewport's root and paints above everything in flow. The
// pointer passes through the overlay to what is beneath it, except where a node in the overlay takes it. A library
// creates what stays in the main viewport under the overlay, such as the preview of a drop. What floats over the
// application is a portal instead.
//
// The first call in a round creates the overlay under the first root that the round created, which must already exist.
PrLayoutNode prUiOverlay(PrUi* ui);

// ---------------------------------------------------------------------------------------------------------------------
// Portals
//
// A portal floats over the context's window, such as a menu, a tooltip or a dialog. It floats in the overlay, unless
// the context's window belongs to a Desktop application. Then each portal shows in a viewport of its own: a window that
// the context's window owns, on its display and at its pixel ratio. A library creates a portal the same way in both
// cases, and the context lays it out and places it. The context's frame lays out every portal, and its output speaks
// for the windows of all of them (prUiOutput).

// How a portal is placed against its parent viewport.
enum {
    PrUiPortalKind_Popup,          // against an anchor, as a menu, a popover or a tooltip is
    PrUiPortalKind_Dialog,         // centered on the parent
};
typedef uint8_t PrUiPortalKind;

// The edge of its parent that a Dialog is against, across the whole of it, as a sheet is, or None for a Dialog that
// floats. Start and End follow the direction of the text that the portal inherits.
enum {
    PrUiDialogEdge_None,
    PrUiDialogEdge_Top,
    PrUiDialogEdge_Bottom,
    PrUiDialogEdge_Start,
    PrUiDialogEdge_End,
};
typedef uint8_t PrUiDialogEdge;

// Where a Dialog goes on its parent: against `edge`, or, for none, centered, or `top` px below the parent's top if
// `top` is above zero.
typedef struct PrUiDialogPlacement {
    PrUiDialogEdge edge;
    float top;
} PrUiDialogPlacement;

// A portal: a popup or dialog shown above its parent. A Popup is placed as `placement` says against the bounds of its
// `anchor` node, as the round's layout gives them, so that it follows the node in the frame that moves it, or without
// one, against `placement`'s anchor rect, in `parent`'s px. A Dialog in the overlay goes where its `dialog` placement
// says, and one against an edge is as long as the edge; a Dialog in its own window is centered on its parent's window.
// While a modal Dialog shows, it takes its parent's input, and keys pressed in it do not reach claims (prUiKeyPressed)
// below it. In the overlay, the context covers the parent behind the dialog with an element of record `cover`, which
// catches the pointer, or with a transparent element if `cover` is 0.
//
// A portal's `owner` is the node that it belongs to, such as the control that opens a menu or the menu item that opens
// a submenu, or none. A press inside the portal is a press within the owner and the owner's ancestors too
// (prUiPressedOutside), so that a press in a submenu does not dismiss the menus that it opened from, and a popover
// holds a select whose list floats out of it. Hover is the pointer's alone, and stays within the portal. The portal's
// content sees the contexts that the owner sees (prUiContext), and inherits the owner's text, its font, direction and
// color, as if it were created under the owner.
//
// A portal that `holdsWheel` is transient, as a menu, a select's list or a popover is: while it shows, a wheel scrolls
// only within it or the portals that opened after it, and a wheel anywhere else scrolls nothing, as with the menus of
// macOS. What it is placed against stays where it is.
//
// A portal that `takesFocus`, as a menu, a popover or a dialog does, moves focus into itself as it opens: to its
// FocusDefault node, as a dialog's first field or its safest button, or else to its first Focusable node, or else to
// its first node that a press focuses (PressFocus), so that the keys that the portal claims reach it. The move follows
// the round that opens the portal, so the next round's build sees it. A modal Dialog keeps Tab traversal within it, as
// a focus scope does.
typedef struct PrUiPortalDesc {
    PrUiPortalKind kind;
    PrUiViewport parent;
    PrAppPopupPlacement placement;
    PrLayoutNode anchor;
    PrUiDialogPlacement dialog;
    bool modal;
    bool holdsWheel;
    bool takesFocus;
    PrLayoutStyleIndex cover;
    PrLayoutNode owner;
} PrUiPortalDesc;

// Creates the round's portal of `key`, which must be unique among the context's portals, with input `flags`, and
// returns the node that holds its content. The node is as large as its content, and the context places it by the extent
// that the round's layout gives it, in the same frame. A portal whose flags are transparent lets the pointer through
// its viewport too. Call during a build. A portal lasts while every round creates it. A portal that closes, or turns
// inert as it animates out, with focus inside it gives focus back to the node that had it when the portal opened,
// unless the round asks for focus elsewhere (prUiSetFocus), so that closing a menu or a dialog leaves the keyboard
// where it was.
PrLayoutNode prUiPortal(PrUi* ui, PrUiKey key, const PrUiPortalDesc* desc, PrUiFlags flags);

// Returns the viewport that shows `node` in the committed tree, or the main viewport for a node that it does not show.
// Geometry queries on the node answer in px of that viewport.
PrUiViewport prUiNodeViewport(const PrUi* ui, PrLayoutNode node);

// Sets the renderer and the display shader that the portals' windows present with, both on one device, or neither.
// Without them, the windows present nothing, and each draws again at the first frame after they are set. Setting them
// destroys the swap chains and presenters of the previous ones, so an application that loses its device sets neither
// before it destroys them. The renderer and the display must stay valid until they are replaced or the context is
// destroyed. Call between frames.
//
// A context whose window (prUiSetWindow) belongs to a Desktop application shows each of its portals in a viewport of
// its own, laid out in the work area of the window's display. The context opens a Popup or Dialog window for the
// viewport, owned by the window of the viewport that the portal floats from, and moves, resizes and closes it as the
// portal changes. Each frame of a portal's window plays the portal's viewport from the compositor at the frame's pixel
// ratio and presents it through a presenter of the window's own (pr/draw_display.h), cleared to the scene's canvas
// color. A portal's window shows the context's cursor and drop answer. It draws again when they change, when the
// drawing of the portal's root changes, or when the compositor scrolls or animates. The window's events go to the
// context in the portal's viewport, and request a frame of the context's window, which routes them. The context
// converts points between the windows (prAppWindowPointToDisplay), so that a pointer captured in one viewport can reach
// another. Its output names the window that holds the caret of the text being edited.
void prUiSetRenderer(PrUi* ui, PrDrawRenderer* PR_NULLABLE renderer, PrDrawDisplay* PR_NULLABLE display);

// ---------------------------------------------------------------------------------------------------------------------
// Contexts and signals
//
// A container gives what is created under it a context: what a tab strip's tabs share, or the menu that a menu's items
// close. A widget tells its caller what happened to it by a signal on its node, which the caller asks of the node that
// the widget returned. Both are kept for the round, under an owner, as prUiState keeps storage: `owner` is any address
// that the calling library owns.

// Returns zeroed storage of `size` bytes, aligned to 16, that `node` provides under `owner` and `key` to the nodes
// created under it in the current round. The storage stays in place until the round ends. A node provides one context
// for each owner and key.
void* prUiProvide(PrUi* ui, PrLayoutNode node, const void* owner, uint64_t key, uint32_t size);

// Returns the context under `owner` and `key` that `node` or the nearest node it was created under provides in the
// current round, or null if none does. The search goes on from a portal's node to its owner (PrUiPortalDesc), so that
// the content of a menu or a dialog sees the contexts of what it floats from. Writes the node that provides it to
// `provider`, if `provider` is not null.
void* PR_NULLABLE prUiContext(const PrUi* ui, PrLayoutNode node, const void* owner, uint64_t key,
    PrLayoutNode* PR_NULLABLE provider);

// Marks `signals`, bits that `owner` defines, as having happened to the node in the current round. A node takes the
// signals of one owner in a round.
void prUiSignal(PrUi* ui, PrLayoutNode node, const void* owner, uint32_t signals);

// Returns true if any of `signals` happened to the node in the current round under `owner`.
bool prUiSignaled(const PrUi* ui, PrLayoutNode node, const void* owner, uint32_t signals);

// ---------------------------------------------------------------------------------------------------------------------
// Pointer

// Writes the most recently routed pointer position to `out`, in px of the viewport that it is over, or of the viewport
// that reported it if it is over none, and that viewport to `viewport`. Returns false if no pointer event has arrived
// yet.
bool prUiPointer(const PrUi* ui, PrUiViewport* PR_NULLABLE viewport, PrVec2* out);

// The axes of an extent that a build depends on.
enum {
    PrUiAxisFlag_X = 1u << 0,
    PrUiAxisFlag_Y = 1u << 1,
    PrUiAxisFlag_Both = PrUiAxisFlag_X | PrUiAxisFlag_Y,
};
typedef uint8_t PrUiAxisFlags;

// Writes the extent of `node` at the last layout to `out`, in px, and returns true, or returns false if the node has no
// extent yet, as before its first layout. A widget that fits what it shows to its box reads the box's extent this way,
// and depends on it along `axes`: if the round's layout gives the node another extent along them than the round read,
// the frame runs another round, as far as its limit allows, so that the frame shows the node at its new extent, and a
// tracked build that read it is kept only while the extent holds along them. Call during a build.
bool prUiExtent(PrUi* ui, PrLayoutNode node, PrUiAxisFlags axes, PrVec2* out);

// Writes the extent of the scrollport of `node` at the last layout to `out`, in px, and returns true, or returns false
// if the node is not a scroll container with an extent yet. The scrollport is the room inside the node's borders and
// scrollbars, which changes as scrollbars come and go. A build depends on it along `axes` as on prUiExtent's. Call
// during a build.
bool prUiScrollport(PrUi* ui, PrLayoutNode node, PrUiAxisFlags axes, PrVec2* out);

// Writes how far `node` scrolls along each axis at the last layout to `out`, in px: the length of its scroll range,
// which is how far its scrolling area reaches past its scrollport, or zero along an axis where its content fits or
// clips, and returns true if it scrolls along either. A node that is no scroll container scrolls along neither. A build
// depends on it as on prUiExtent's, so that a widget can decide by it, as a scroll area that the keyboard reaches only
// while its content overflows. Call during a build.
bool prUiScrollRange(PrUi* ui, PrLayoutNode node, PrUiAxisFlags axes, PrVec2* out);

// Notes that what the current build made of `node`, a scroll container of its subtree, holds while the node's scroll
// offset is from `low` to `high` on each axis, in raw units (PrLayoutScrollVec), as a virtual list's items cover its
// scrollport over a range of offsets. A round keeps the build only while the offset is in that range, however a scroll
// moved it: a build that shows what an offset decides depends on the offset only through this. Call during a build.
void prUiScrollHolds(PrUi* ui, PrLayoutNode node, PrLayoutScrollVec low, PrLayoutScrollVec high);

// Maps `point`, in px of the node's viewport, into the node's own coordinates as of the last layout: px from the top
// left of its first box, through every transform between them (prLayoutNodeLocalPoint). A widget measures a position
// within a box this way, such as a slider's value under the pointer, so that it holds under a rotation, a scale or a
// projection. Returns false if the node has no box, or if the point does not reach the box's plane.
bool prUiLocalPoint(const PrUi* ui, PrLayoutNode node, PrVec2 point, PrVec2* out);

// Returns true if the pointer is over the node or one of its descendants in the current round.
bool prUiIsHovered(const PrUi* ui, PrLayoutNode node);

// Returns the node that takes the pointer at `point`, in px of `viewport`, in the committed tree, as the context routes
// the pointer: the topmost node there that lets the pointer through neither itself nor through an ancestor, so that the
// overlay passes it to what is beneath it. Returns kPrLayoutNodeNone where no node takes it, as where an application
// shows content of its own under the context's nodes.
PrLayoutNode prUiNodeAt(const PrUi* ui, PrUiViewport viewport, PrVec2 point);

// Returns true in the round in which the pointer comes over the node or its descendants from outside them, as the
// node's pointerenter does (pointerevents4/#dfn-pointerenter). A node created under the pointer is entered in its first
// round.
bool prUiIsEntered(const PrUi* ui, PrLayoutNode node);

// Returns how many milliseconds the pointer has stayed over the node or its descendants, or zero if it is not over
// them.
double prUiHoverMilliseconds(const PrUi* ui, PrLayoutNode node);

// Returns the time at which the pointer came over the node or its descendants and has stayed since, on the clock of the
// frames' times, or the absent time if it is not over them. A wait for a rest of a given length compares times, which
// meets the frame that it asks for (prUiRequestFrameAt) exactly. Like prUiHoverMilliseconds, it reads the time.
PrClockTime prUiHoverStart(const PrUi* ui, PrLayoutNode node);

// Returns true once the pointer has rested over the node or its descendants for `milliseconds`, as a tooltip waits
// before it shows. While the node waits, the context requests the frame at which the wait ends, as a change to the node
// (prUiRequestMotionAt), so a build that asked is built again then, and not in the frames between.
bool prUiIsHoveredFor(PrUi* ui, PrLayoutNode node, double milliseconds);

// Returns true while the pointer travels from `from` toward `target`, as from a menu's item toward its submenu, so that
// a build can pass over what the pointer crosses on its way rather than take it as chosen. The travel starts as the
// pointer leaves `from`, and lasts while the pointer stays within the triangle between the point where it left and the
// edge of `target` that faces that point, and keeps moving, resting less than `milliseconds`. It ends as the pointer
// reaches `target`, rests, or strays from the triangle, and does not start again until the pointer comes back over
// `from`. While the travel lasts, the context requests the frame at which a rest would end it. The points of different
// viewports compare through the display that their windows are on.
bool prUiPointerAims(PrUi* ui, PrLayoutNode from, PrLayoutNode target, double milliseconds);

// Requests a cursor for while the pointer is over the node or its descendants. If several nodes request a cursor, the
// one closest to the node under the pointer wins. While a node holds the primary button's press, the cursor is the one
// closest to that node instead, wherever the pointer is.
void prUiSetCursor(PrUi* ui, PrLayoutNode node, PrAppCursor cursor);

// Sets where the caret of the text being edited stands in this frame, in px of the viewport that shows the focused
// node, and the kind of text, which chooses the on-screen keyboard and how the system treats the typed text
// (PrAppOutput::textInputKind).
void prUiSetTextInput(PrUi* ui, PrRect caret, PrAppTextInputKind kind);

// The selection of text that a node edits: the bytes between the anchor, where it started, and the caret, where it
// ends. The caret is at the anchor if nothing is selected.
typedef struct PrUiTextSelection {
    uint32_t anchor;
    uint32_t caret;
} PrUiTextSelection;

// Sets the selection of the text that the focused node `node` edits, in this round, and the text that it selects, or
// empty text for text that no one may read, as a password. The window's semantic tree holds it as its selection, in the
// value of the node that declares what `node` means: `node` or the nearest node above it that declares.
void prUiSetTextSelection(PrUi* ui, PrLayoutNode node, PrUiTextSelection selection, PrStringView text);

// ---------------------------------------------------------------------------------------------------------------------
// Selection
//
// The user's selection of the text that the elements show, outside the text that a node edits: from where the user
// began it, its anchor, to where it ends, its focus, each a position in a text node, in one viewport. A primary press
// on text that the user may select, that presses no node, begins it at the press, and a drag moves its focus; two
// presses select a word, and three a paragraph, which a drag extends by words or paragraphs; and a press with Shift
// moves its focus to the press. A press elsewhere that presses no node ends it, and so does a node that takes the text
// input. The copy key copies its text, and the select-all key that no node claims selects the text of the viewport. The
// selected text shows on the background of its node's selection color, and the window's semantic tree holds it as its
// selection.

// What of a node's text the user may select (css-ui-4/#content-selection): as its parent allows (Auto), none of it, its
// text, or all of it at once. A node's value holds for its descendants that set none, and Auto at a root selects none,
// so that the text of an application's controls is not selectable unless it asks. A press in text that a node selects
// all of selects the text of the outermost such node.
enum {
    PrUiUserSelect_Auto,
    PrUiUserSelect_None,
    PrUiUserSelect_Text,
    PrUiUserSelect_All,
};
typedef uint8_t PrUiUserSelect;

// Sets what of the node's text the user may select, for the current round.
void prUiSetUserSelect(PrUi* ui, PrLayoutNode node, PrUiUserSelect select);

// Sets the color of the background of the selected text of the node and its descendants, unless they set their own, for
// the current round. Without one, it is a translucent blue.
void prUiSetSelectionColor(PrUi* ui, PrLayoutNode node, PrColor color);

// The selection, from its anchor to its focus, which comes before the anchor in a selection made backward. A selection
// whose focus is its anchor selects no text.
typedef struct PrUiSelection {
    PrUiViewport viewport;
    PrLayoutTextPosition anchor;
    PrLayoutTextPosition focus;
} PrUiSelection;

// Writes the selection to `out` and returns true, or returns false if there is none.
bool prUiSelection(const PrUi* ui, PrUiSelection* out);

// Sets the selection, which shows from the next round, or ends it if `selection` is null. Its positions are in text
// nodes of the latest layout that the user may select, in the viewport.
void prUiSetSelection(PrUi* ui, const PrUiSelection* PR_NULLABLE selection);

// Returns the text of the selection as the latest layout renders it, with breaks between its lines and blocks, which a
// copy of it holds; or the empty string without a selection. The caller releases the string.
PrRawString prUiSelectionText(PrUi* ui);

// Marks `node` as a part of the window's custom title bar in the current round (PrAppWindowDecoration_Custom). Its
// bounds in the latest layout become a title bar region of the output. The controls within a Drag node, the nodes that
// are pressable or focusable, become Client regions after it, so that they take the user's presses. Call during a
// build.
void prUiTitleBarRegion(PrUi* ui, PrLayoutNode node, PrAppTitleBarRegionKind kind);

// Returns what the context reports to the window, which a frame handler returns or merges with its other views: the
// cursor resolved in the last round, or the arrow if no node requested one, whether it wants another frame because a
// tween or a smooth scroll is moving, a press is repeating, an activation is pending, input is still queued, a frame
// was requested, or the last frame's rounds ran out before its layout settled, whether it is settling because of any of
// the last four, which a later frame shows, the caret of the text being edited, the title bar regions at the end of the
// last frame, and the answer to a drag of the system. The output is the context's window's (prUiSetWindow). A caret in
// a portal's viewport names its window (PrAppOutput::textInputWindow). The window of a portal shows the same cursor and
// answers drags the same way. The regions are valid until the next frame. Call between frames.
PrAppOutput prUiOutput(const PrUi* ui);

// Returns true if the node has captured the pointer with a press of `button`. Button 0 is the primary button.
bool prUiIsPressed(const PrUi* ui, PrLayoutNode node, uint8_t button);

// Returns true if the node or one of its descendants has captured the pointer with a press of `button`, as an
// inspector's row knows that a drag of one of its editors runs.
bool prUiIsPressWithin(const PrUi* ui, PrLayoutNode node, uint8_t button);

// Returns true if `button` was released over the node in the current round, and the press of that button was captured
// by the same node.
bool prUiClicked(const PrUi* ui, PrLayoutNode node, uint8_t button);

// Returns the modifiers held at the most recent press of `button`. A click reports the modifiers of the press that
// started it.
PrAppModifierFlags prUiPressModifiers(const PrUi* ui, uint8_t button);

// Returns the modifiers that were held at the latest pointer or key event. Caps Lock is not included, because it is a
// lock. A press or a release of a modifier key updates the result, so a drag can react to a modifier that changes while
// the pointer rests.
PrAppModifierFlags prUiModifiers(const PrUi* ui);

// Returns the number of presses in the sequence that the most recent press of `button` ends: 1 for a single press, 2
// for the second press of a double press, and so on. A press continues the sequence if the application reports a
// multi-click (PrAppPointerEvent::clicks) and it lands on the node that captured the press before it.
uint32_t prUiPressCount(const PrUi* ui, uint8_t button);

// Returns true if `button` was pressed in the current round outside the node: outside its descendants and the portals
// that they own (PrUiPortalDesc::owner). A node beside the topmost modal Dialog is inert, and no press is outside it,
// so a press on a dialog's cover dismisses no dialog beneath it.
bool prUiPressedOutside(const PrUi* ui, PrLayoutNode node, uint8_t button);

// Returns true if the current round dismisses the popup whose content is the node, which floats from `from`: Escape or
// the system's back key, which the node and `from` both claim, or a press of any button outside both. A popup that no
// element anchors, such as a context menu at the pointer, passes kPrLayoutNodeNone, and a press outside the node
// dismisses it. The caller keeps whether the popup is open, and closes it when this returns true.
bool prUiDismissed(PrUi* ui, PrLayoutNode node, PrLayoutNode from);

// Returns how many auto-repeat ticks occurred in the current round while the node held a press of `button`. The first
// tick occurs `delay` milliseconds after the press, and each later tick `interval` milliseconds after the previous one.
// While a press is repeating, the context requests frames.
uint32_t prUiPressRepeats(PrUi* ui, PrLayoutNode node, uint8_t button, double delay, double interval);

// Returns true if the node was activated in the current round. A node is activated by a primary click, by Enter or
// Space while it has focus, or by prUiActivate. A disabled node is never activated.
bool prUiActivated(const PrUi* ui, PrLayoutNode node);

// Returns true if the node or a node within it was activated in the current round (prUiActivated), as a menu closes as
// one of its items is chosen. A node of a portal that a node within it owns is within it too (PrUiPortalDesc::owner),
// as an item of a submenu is within the menu that it opened from. A node that declares that it expands, as a submenu's
// item or a section's header does, shows or hides more as it is activated, which chooses nothing, and does not count.
bool prUiActivatedWithin(const PrUi* ui, PrLayoutNode node);

// Marks a node to be activated in the next round: in this frame, for a build's activation, or else in the next frame,
// which it requests.
void prUiActivate(PrUi* ui, PrLayoutNode node);

// Where a context menu was asked for: the viewport, and the rectangle in its px that the menu opens against, the
// pointer's point for a secondary press, or the bounds of the focused node for a key.
typedef struct PrUiMenuRequest {
    PrUiViewport viewport;
    PrRect anchor;
} PrUiMenuRequest;

// Returns true if a context menu was asked of the node in the current round, and writes where to `request`, if it is
// not null. The user asks for one by a secondary press, by the Menu key or Shift+F10 while a node has focus, or by an
// assistive technology's action (PrSemanticActionFlag_ShowMenu), and the request goes to the nearest node that offers a
// context menu (PrUiFlag_ContextMenu) around the node pressed or focused, as a contextmenu event bubbles. A disabled
// node offers none. Such a node declares that it shows a menu.
bool prUiMenuRequested(const PrUi* ui, PrLayoutNode node, PrUiMenuRequest* PR_NULLABLE request);

// The state of a pointer drag by a node that captured the pointer.
//
// `origin` and `position` are in px of the viewport of the press, wherever the pointer goes. `delta` is the motion in
// the current round. `velocity` is the pointer's, in px per millisecond, over the last 100 milliseconds of the drag up
// to its latest event, its release in the round that ends it: a pointer that rests before it lets go has none, and one
// that lets go as it moves, as a flick does, keeps its speed. `moved` becomes true once the pointer has gone past the
// drag threshold, and stays true for the rest of the drag. `released` and `cancelled` are set only in the round that
// ends the drag.
typedef struct PrUiDrag {
    PrVec2 origin;
    PrVec2 position;
    PrVec2 delta;
    PrVec2 velocity;
    bool active;
    bool moved;
    bool released;
    bool cancelled;
} PrUiDrag;

// Writes the state of the drag of `button` captured by the node to `out`. `threshold` is the distance in px from the
// origin at which `moved` becomes true. Returns true while the drag is active, and in the round that ends it.
bool prUiDrag(const PrUi* ui, PrLayoutNode node, uint8_t button, float threshold, PrUiDrag* out);

// Cancels the drag that `node` holds, as Escape cancels a value's drag back to where it began. The node lets go of the
// pointer, and prUiDrag reports the drag as cancelled in the current round. Does nothing if the node holds no drag.
// Call during a build.
void prUiCancelDrag(PrUi* ui, PrLayoutNode node);

// Writes the wheel deltas, in px, routed in the current round to a node with PrUiFlag_WheelX or PrUiFlag_WheelY.
// Returns false if none were routed to it. The node takes the deltas along its axes, and those along the others pass on
// to the scroll containers and wheel nodes around it.
bool prUiWheel(const PrUi* ui, PrLayoutNode node, PrVec2* out);

// ---------------------------------------------------------------------------------------------------------------------
// Payloads
//
// A payload is what a drag and drop carries. A payload that the context's own nodes drag stays within the context,
// unless its drag lets it leave the window. A drag of the system brings a payload from another window of the
// application, or content from the system, such as files or text from another application.

// The kind of payload that carries content from the system (PrUiPayload::forms). Every other kind is the application's
// to choose.
PR_CONSTANT uint64_t kPrUiPayloadKindSystem = UINT64_MAX;

// The data a drag-and-drop operation carries. `kind` and `value` are chosen by the application. `source` is the node
// the drag started from, or none if the drag came from outside the context.
//
// A drag of the system carries content in `forms`, and its other members are zero for every other kind. A dropped
// payload of the system names its content as `drop`, which the program reads as a source (prAppDataReadText).
typedef struct PrUiPayload {
    uint64_t kind;
    uint64_t value;
    PrLayoutNode source;
    PrAppDataFormFlags forms;
    PrAppDataSource drop;
} PrUiPayload;

// How a payload's drag behaves.
enum {
    // The payload may leave the window for another window of the application. Once the pointer leaves the window, the
    // context hands the payload to the system through its window (prUiSetWindow, prAppWindowDragStart), and the window
    // under the pointer receives it as a drag of the system. Without a window, the payload stays in the window. The
    // window where the user drops the payload receives it, and the source's context sees no drop of its own.
    PrUiPayloadFlag_AnyWindow = 1 << 0,
};
typedef uint8_t PrUiPayloadFlags;

// Starts a drag-and-drop operation from a primary press held by `source`. The payload is picked up once the pointer
// moves `threshold` px, or immediately if `threshold` is 0. Escape cancels the drag, and losing pointer capture ends it
// without a drop. The release that ends the drag does not produce a click. While the system carries a payload that left
// the window (PrUiPayloadFlag_AnyWindow), the call does nothing.
void prUiDragStart(PrUi* ui, PrLayoutNode source, float threshold, uint64_t kind, uint64_t value, PrUiPayloadFlags flags);

// Starts a drag of content from a primary press held by `source`, which other applications can take, such as text or a
// file that the drag promises. The build calls it in each round of the press. Once the pointer moves `threshold` px,
// the context hands `desc` to the system through its window (prAppWindowDragStart), which copies it, and the system
// carries the content from then on. A press starts one drag. Without a window, the call does nothing. The drag's end
// arrives as the export of a payload of the system's kind does (prUiExportEnded).
void prUiDragStartContent(PrUi* ui, PrLayoutNode source, float threshold, const PrAppDragDesc* desc);

// Returns the payload being dragged, or null if there is none. The round that drops the payload, on a target or on
// none, still returns it, so that what a build shows while a payload is dragged, such as a drop target, is there to
// take the drop. The pointer is valid until the round ends.
const PrUiPayload* PR_NULLABLE prUiDragging(const PrUi* ui);

// Makes the node a drop target for payloads of `kind` in the current round. Returns true if it was the innermost drop
// target for the dragged payload's kind under the pointer in the previous round. A payload is never offered to its own
// source. While a drag of the system is over a target for its payload, the context answers the drag. It answers a
// payload with a move and the system's content with a copy. If the source does not allow that operation, the context
// answers with the first operation that the source allows.
bool prUiIsDropTarget(PrUi* ui, PrLayoutNode node, uint64_t kind);

// Returns the payload dropped on the node in the current round, or null. A drop goes to the innermost drop target for
// its kind under the pointer at release.
const PrUiPayload* PR_NULLABLE prUiDropped(const PrUi* ui, PrLayoutNode node);

// Returns the payload that left the window (PrUiPayloadFlag_AnyWindow), or the content that a drag handed to the system
// (prUiDragStartContent) as a payload of kPrUiPayloadKindSystem, if its drag ended in the current round, or null.
// Writes what became of it to `operation`: Move if a window of the application took it, this one included, and None if
// none did, as when the user dropped it outside every window or canceled the drag. A program that moves its content out
// of the window on a drop elsewhere, as a tab torn off into a window of its own, does so on None.
const PrUiPayload* PR_NULLABLE prUiExportEnded(const PrUi* ui, PrAppDragOperation* operation);

// ---------------------------------------------------------------------------------------------------------------------
// Keys, text and focus

// Claims `key` with exactly `modifiers` for the node, and returns true if such a key press was routed to the node in
// the current round.
//
// Claims made in one round decide routing in the next. A key press goes to the nearest node, starting at the focused
// node and walking up through its ancestors, and from a portal to its owner (PrUiPortalDesc::owner), but not from a
// modal dialog, that claimed the key. If nothing is focused, the walk starts at the key root (prUiSetKeyRoot). If no
// node claimed the key, it is used for focus traversal and activation. A key press that the input method takes for a
// composition (PrAppKeyboardEvent::composing) is neither claimed nor captured. It goes to the focused node. Caps Lock
// is not a modifier for routing: a claim never names it, and a key press matches whether it is on or off.
//
// A claim of PrAppKey_GoBack that a key press would reach also tells the system that the window goes back, in the
// round's output (PrAppOutput's goesBack), so a node claims it only while it has somewhere to go back to.
bool prUiKeyPressed(PrUi* ui, PrLayoutNode node, PrAppKey key, PrAppModifierFlags modifiers);

// Captures `key` with exactly `modifiers` for the node, and returns true if such a key press was routed to the node in
// the current round. A capture routes ahead of every claim: a key press goes to the outermost node, among the focused
// node and its ancestors, that captured the key, before any node claims it. An application captures the few keys that
// it reserves for itself, which then work even inside a text field that would claim them.
bool prUiKeyCaptured(PrUi* ui, PrLayoutNode node, PrAppKey key, PrAppModifierFlags modifiers);

// Returns true if the key press that the current round routed to a claim or a capture is a repeat of a held key
// (PrAppKeyboardEvent::repeat). A repeat is routed as its press was. A binding that runs once for each press therefore
// receives the repeats and ignores them, and they reach no other node.
bool prUiKeyRepeated(const PrUi* ui);

// The input events routed to a node in the current round, in order. Pointer events go to the node that captured the
// pointer, or otherwise to the node under the pointer, with their positions in px of the viewport of the press or of
// the node. A node that the pointer leaves, for a node outside it or for outside the window, receives a PointerLeave. A
// node that captured the pointer receives it once the release lets go, if the pointer is then outside it. Key and text
// events go to the focused node. The array is valid until the build returns.
typedef struct PrUiEvents {
    const PrAppEvent* PR_NULLABLE events;
    uint32_t count;
} PrUiEvents;
PrUiEvents prUiEvents(const PrUi* ui, PrLayoutNode node);

// Returns the focused node, or kPrLayoutNodeNone.
PrLayoutNode prUiFocus(const PrUi* ui);

// Sets the node of the current round that a key press starts at while nothing is focused, or the root for
// kPrLayoutNodeNone, which every round starts with. A host that wraps the application's root in nodes of its own, such
// as a title bar's, sets it to the application's root, so that the application's claims there take the keys. Call
// during a build.
void prUiSetKeyRoot(PrUi* ui, PrLayoutNode node);

// Requests focus for a node, or clears focus if `node` is kPrLayoutNodeNone. The request takes effect at the end of the
// round. If the node is focusable and not disabled in that round, it receives focus. Otherwise focus is cleared.
void prUiSetFocus(PrUi* ui, PrLayoutNode node);

// Returns true if the node is the focused node (selectors-4/#the-focus-pseudo).
bool prUiIsFocused(const PrUi* ui, PrLayoutNode node);

// Returns true if the focused node is this node or within it: one of its descendants, or within a portal that it or a
// descendant owns (PrUiPortalDesc), as a menu's trigger holds the focus of the menu's items. Focus within a modal
// Dialog is within nothing beneath it. A node holds focus within it exactly when the focused node's key presses can
// reach it (prUiKeyPressed).
bool prUiIsFocusWithin(const PrUi* ui, PrLayoutNode node);

// Returns true if the node is the focused node and focus should be drawn with a visible ring
// (selectors-4/#the-focus-visible-pseudo). A key press other than a modifier key's turns the ring on, and a pointer
// press turns it off.
bool prUiIsFocusVisible(const PrUi* ui, PrLayoutNode node);

// A step among the descendants of a scope that take some flags, in tree order (prUiFind): to the one after a node or
// before it, or to the first or the last. From outside the scope, the next node is the first and the previous is the
// last.
enum {
    PrUiStep_Next,
    PrUiStep_Previous,
    PrUiStep_First,
    PrUiStep_Last,
};
typedef uint8_t PrUiStep;

// Returns the descendant of `scope`, or of the whole tree if `scope` is kPrLayoutNodeNone, that takes any of `flags`
// and is enabled, that `step` reaches from `from`, in the order of the last layout's tree. With `wrap`, a step past the
// last node reaches the first, and a step before the first reaches the last; without it, such a step reaches nothing.
// Returns kPrLayoutNodeNone if the step reaches nothing. A menu bar finds the title beside its open menu's title among
// the Focusable nodes this way, and a combobox the option beside its active one among the Pressable nodes.
PrLayoutNode prUiFind(const PrUi* ui, PrLayoutNode from, PrLayoutNode scope, PrUiStep step, PrUiFlags flags, bool wrap);

// Moves focus by `step` from the focused node among the Focusable nodes (prUiFind), or leaves it where it is if the
// step reaches nothing. The move takes effect at the end of the round, as with prUiSetFocus. Returns the node that will
// receive focus, or kPrLayoutNodeNone if focus does not move.
PrLayoutNode prUiFocusMove(PrUi* ui, PrLayoutNode scope, PrUiStep step, bool wrap);

// ---------------------------------------------------------------------------------------------------------------------
// Retained state

// Returns zero-initialized storage of `size` bytes, aligned to 16, attached to the node under `owner` and `key`.
//
// The storage persists as long as every round asks for it, and is freed at the end of the first round that does not.
// `owner` is any address that the calling library owns, which keeps keys from different libraries apart. `size` must be
// the same on every call. The returned pointer is stable until the end of the round.
void* prUiState(PrUi* ui, PrLayoutNode node, const void* owner, uint64_t key, uint32_t size);

// Called with retained storage just before the storage is freed.
typedef void (*PrUiStateDestroyFn)(void* state);

// Returns storage as prUiState does, for state that holds resources. `destroy` releases them when the storage is freed,
// which also happens when the context is destroyed.
void* prUiStateWithDestroy(PrUi* ui, PrLayoutNode node, const void* owner, uint64_t key, uint32_t size,
    PrUiStateDestroyFn destroy);

// Returns an animated value attached to the node under `owner` and `key`. When `target` changes, the value waits
// `delay` milliseconds where it is, then moves from there to the new target over `duration` milliseconds, using
// `easing`, or linearly if `easing` is null. On the first call, or if `duration` is zero or less, the value is the
// target. The value persists under the same rules as prUiState.
float prUiTween(PrUi* ui, PrLayoutNode node, const void* owner, uint64_t key, float target, double duration,
    double delay, const PrLayoutEasing* PR_NULLABLE easing);

// Returns an animated value as prUiTween does, whose first call moves from `from` to `target` rather than starting at
// the target, as a transition that a style gains with a new value moves from the value before it.
float prUiTweenFrom(PrUi* ui, PrLayoutNode node, const void* owner, uint64_t key, float from, float target,
    double duration, double delay, const PrLayoutEasing* PR_NULLABLE easing);

// Whether content that comes and goes shows in a round: its progress from hidden at 0 to shown at 1, eased, whether the
// build creates it, and whether it is leaving. Content that leaves is still created, inert (PrUiFlag_Inert), until its
// progress reaches 0, so that it can animate out.
typedef struct PrUiPresence {
    float progress;
    bool present;
    bool leaving;
} PrUiPresence;

// Returns the presence of content that `shown` says should show, kept on `node` under `owner` and `key` as prUiTween
// keeps a value. Content moves in over `enter` milliseconds as it comes to show, from hidden even on the first call,
// and moves out over `exit` milliseconds as it comes to hide. The context has frames while it moves.
PrUiPresence prUiPresence(PrUi* ui, PrLayoutNode node, const void* owner, uint64_t key, bool shown, double enter,
    double exit, const PrLayoutEasing* PR_NULLABLE easing);

// Returns the time at which the timeline of the context's tracks is at zero (prUiAnimate): the time of its first frame,
// on the clock of the frames' times. Absent before the first frame.
PrClockTime prUiTimelineOrigin(const PrUi* ui);

// Animates an effect of the box of `node` in the current round's build, as the compositor plays it
// (pr/layout_animation.h), so that the animation runs with no round and no layout. The context commits the tracks of
// the last round with its scene. A track has an effect only on a box that paints as a layer of its own
// (PrLayoutEffectStyle::layer). Its times are on the context's timeline (prUiTimelineOrigin). The call copies the track
// and its keyframes, and sets the track's node to `node`. A subtree that a round keeps keeps the tracks that its build
// made.
void prUiAnimate(PrUi* ui, PrLayoutNode node, PrLayoutTrack track);

// ---------------------------------------------------------------------------------------------------------------------
// Edit gestures
//
// A control bound to the application's value, such as a field, a slider or a toggle, reports the boundaries of each
// edit gesture, such as one drag or one key press. A gesture begins before its first write, reports a change after each
// write, and commits once it ends, so that the application can record one undo entry for it, whichever library made the
// control. A gesture may commit with no change.

// The phases of an edit gesture.
enum {
    PrUiEditPhase_Begin,
    PrUiEditPhase_Change,
    PrUiEditPhase_Commit,
};
typedef uint8_t PrUiEditPhase;

// Called during the build with each phase of each gesture on `control`, the node that the control's creation returned.
typedef void (*PrUiEditFn)(void* PR_NULLABLE context, PrLayoutNode control, PrUiEditPhase phase);

// Sets the function that receives the gestures of the controls created under `node` in the current round. It replaces
// any function set on a node above `node`. A null function discards the gestures. A control whose parts edit its own
// copy of a value sets a null function over its parts, and reports its own gestures.
void prUiSetEditSink(PrUi* ui, PrLayoutNode node, PrUiEditFn PR_NULLABLE fn, void* PR_NULLABLE context);

// Reports a phase of a gesture on `control` to the function set on the nearest of `control` and the nodes above it that
// has one. Nothing is reported if that function is null, or if no node set one.
void prUiEdit(PrUi* ui, PrLayoutNode control, PrUiEditPhase phase);

// ---------------------------------------------------------------------------------------------------------------------
// Palettes
//
// A palette is the colors of a component library's look by what each is for, which a library that draws its own view
// beside the component library's widgets, such as an editor or a terminal, takes so that it matches them. A component
// library gives its palette, and the application hands it on.

// The colors of a palette, by what each is for.
typedef struct PrUiPalette {
    PrColor text;                   // text and marks on any of the backgrounds
    PrColor textMuted;              // text that matters less, such as a caption or a line number
    PrColor canvas;                 // the lowest background, behind the content, as a gutter's
    PrColor background;             // the background of content
    PrColor raised;                 // a panel or a popover above the content
    PrColor border;                 // the edge of a raised panel
    PrColor selection;              // the background of selected text, which the text stays readable over
    PrColor accent;                 // what has focus, or what is current
    PrColor success;
    PrColor warning;
    PrColor danger;
} PrUiPalette;

// ---------------------------------------------------------------------------------------------------------------------
// Records
//
// A component library makes its nodes' records from group recipes of its own. A recipe is a small struct of plain data
// that writes one kind of group (pr/layout_style.h). The context keeps the groups that recipes made, and finds each by
// its recipe. It also keeps a cache of the records that the last frame's lookups returned, indexed by where in the
// round each lookup was made, so a widget unchanged since the last frame costs one comparison of bytes. Every library
// on the context shares the groups and the cache, and the context ages both by its rounds.
//
// A part is the recipes of one record. A recipe and a part are each identified by three things: their type, an address
// that the library owns for each type; their owner, the object whose values the recipes read, such as a theme, or null;
// and their bytes, which have no padding. Parts of one type may differ in their number of bytes, as when a library's
// part is a stream of the properties that a caller set, if the bytes that begin a part say how many follow.

// Writes the group of a recipe to `value`, which is the value of the recipe's kind (PrLayoutBoxStyle for a box group,
// and so on) and starts as layout's default. `owner` and `bytes` are the recipe's.
typedef void (*PrUiGroupMakeFn)(const void* PR_NULLABLE owner, const void* PR_NULLABLE bytes, void* value);

// A group recipe.
typedef struct PrUiGroupRecipe {
    const void* type;
    const void* PR_NULLABLE bytes;
    uint32_t size;
    PrLayoutGroup kind;

    // A group of `kind` that the recipe's group derives from, or 0. The context keeps it while it keeps the recipe, so
    // that the index in the bytes names one group for as long as the recipe can match.
    PrLayoutGroupIndex base;
    PrUiGroupMakeFn make;
    const void* PR_NULLABLE owner;
} PrUiGroupRecipe;

// Returns the group of `recipe`. On a miss, `make` writes a new group and the tree creates it. The context keeps a
// group until no lookup has used it for 64 rounds and no record names it. So the groups of a passing value, such as a
// fade's or a drag's, are released, and those of settled values stay.
PrLayoutGroupIndex prUiGroup(PrUi* ui, const PrUiGroupRecipe* recipe);

// A part: the bytes of the group recipes of one record, with its type and owner.
typedef struct PrUiPart {
    const void* type;
    const void* PR_NULLABLE owner;
    const void* PR_NULLABLE bytes;
    uint32_t size;
} PrUiPart;

// Looks up a part of `type` and `owner` in the record cache, at the position of the round's next lookup. The position
// is the slot of the round's next creation (prLayoutTreeFrameCursor), with the number of lookups already made at that
// slot. A round that declares the last frame's tree therefore meets the last frame's positions in order, whichever
// library made each lookup.
//
// If the last frame's lookup at this position was of a part of the same type and owner, writes its record to `out` and
// returns that part's bytes, which stay valid until the next lookup. The caller compares them with its part's, which it
// knows the size of. Otherwise, returns null. If the bytes differ, or the result is null, the caller makes the record
// and passes it to prUiRecordStore before its next lookup. Valid only during a build.
const void* PR_NULLABLE prUiRecordFind(PrUi* ui, const void* type, const void* PR_NULLABLE owner, PrLayoutStyleIndex* out);

// Stores `style` as the record of `part` at the position of the last prUiRecordFind, which did not find it, and returns
// `style`. `base` is a record whose index the part's bytes contain, as when the part restyles another record, or 0. The
// cache holds a reference to `style` and to `base`, so each index names one record for as long as the entry can match.
PrLayoutStyleIndex prUiRecordStore(PrUi* ui, const PrUiPart* part, PrLayoutStyleIndex style, PrLayoutStyleIndex base);

// Releases the groups and the memo's records that `owner`'s recipes and parts made. A library calls it when the values
// that its recipes read change, and before it destroys the owner. Call between rounds.
void prUiForget(PrUi* ui, const void* owner);

// ---------------------------------------------------------------------------------------------------------------------
// Keeping subtrees
//
// A library that knows a subtree is unchanged keeps it instead of creating it again: a round that keeps a node's
// subtree declares it as the round that last built it did, and pays a store for each of its nodes, with no build, no
// records and no layout. The library knows what its own build reads, such as the arguments of a component. The context
// knows the rest.
//
// A tracked build owns its node and the nodes under it that no tracked build inside it owns. A portal whose owner is
// one of them is under its owner as its children are (prUiPortal), so the build owns the portal's content too, and a
// round that keeps the build creates the portal again with the content as the build left it. What the build decides
// with comes from three places, and the context keeps its subtree while each holds:
//
// - Its library's inputs, which the library compares (prUiMemo, PrUiTrackType::holds). A value from outside the subtree
//   that the build reads, such as the state of another node, the focused node, the pointer, the modifiers, the carried
//   payload or the time, is the inputs' to hold. The context records no such read, since what a build does with a
//   value, as passing it to a sibling, only its inputs can say.
// - Its own subtree, the nodes that the build creates and asks about: each query of the build about one of them, as
//   whether it is hovered, focused or pressed, whether a press came outside it, or its extent, has the answer that it
//   had in the round that built it; each scroll container that it held for is in the range that it held for
//   (prUiScrollHolds); no tween, repeating press or hover time of one that the build read runs on; and no motion,
//   activation or rebuild (prUiRebuild) reached a node that the build owns. A node keeps its identity from round to
//   round, so the nodes of a kept subtree are those that its build asked about.
// - What it inherits from above: the contexts that it read from nodes above it, with the same bytes from the same
//   nodes, whether the node above it is disabled, and the display and the user's preferences, as the round that built
//   it had them, with no prUiForget since.
//
// Its build also changed nothing outside the subtree for the round: it created nothing under the overlay, no portal
// that no node of the subtree owns, and gave no signal, flags, cursor, context or state to a node outside it, or a
// signal to its own node.
//
// So a build asks the context about the state of its own nodes, and the context records what it asked.
//
// A tracked build inside a kept subtree that changed is a part of it, which the round builds again in its place while
// it keeps the rest, if the build's type has a rebuild (PrUiTrackType) and the build around it provided no context on a
// node that it owns. A part that its library keeps is kept around its own parts in turn. So a change costs the parts
// that it reached, and a store for each node of the rest.
//
// What a round keeps keeps its flags, cursors, key claims, drop targets and retained state, and the records, texts and
// highlights that layout holds for it (prLayoutTreeFrameKeepChildren).

// A type of tracked build: what a library gives the builds of one kind, each with a context of its own, so that a round
// that keeps a subtree that holds a build decides on it and builds it again alone (prUiKeep). `holds` returns true if
// what the library knows that the build read is unchanged, such as the library's own values that it showed, and
// `rebuild` builds the node's children again, as the library's build of the node did, tracked, or keeps them
// (prUiKeep). The context calls `rebuild` with the node created as the continuation of its committed node, with its
// committed record. Either may be null: a build with no `holds` read nothing that the context does not know, and one
// with no `rebuild` is built again with the build around it.
typedef struct PrUiTrackType {
    bool (*PR_NULLABLE holds)(void* PR_NULLABLE context, PrUi* ui, PrLayoutNode node);
    void (*PR_NULLABLE rebuild)(void* PR_NULLABLE context, PrUi* ui, PrLayoutNode node);
} PrUiTrackType;

// Begins and ends a tracked build of the subtree of `node`, which the current round just created: the build of what the
// round may keep in a later round. The build creates the node's children between the two calls, and records what it
// reads from outside what it owns. Tracked builds nest, and a build ends before the one around it. `type` and `context`
// are the library's for the build, and must outlive what the round may keep of it.
void prUiTrackBegin(PrUi* ui, PrLayoutNode node, const PrUiTrackType* PR_NULLABLE type, void* PR_NULLABLE context);
void prUiTrackEnd(PrUi* ui, PrLayoutNode node);

// Keeps the subtree of `node`, which the current round just created as the continuation of a committed node, as the
// last tracked build of the node made it, with the node's own record and flags, and returns true. A part of it that
// changed, its library builds again in its place. Returns false, keeping nothing, if what the node's build owns may
// have changed, or if a part may not be built alone; the caller then builds the node, tracked.
bool prUiKeep(PrUi* ui, PrLayoutNode node);

// Tells the context that a value that a library's build read changed, one that the context does not see, such as the
// library's own state that it showed, so that the next round decides again on what it may keep (PrUiTrackType::holds).
void prUiChanged(PrUi* ui);

// Builds the tracked build that owns `node` again in the next round rather than keeping it, for a change to what the
// build made that its library knows of and its inputs do not hold, as a round that styles a kept root anew, whose kept
// descendants then inherit what the root no longer has. A build calls it on a node that the round created.
void prUiRebuild(PrUi* ui, PrLayoutNode node);

// Records that the tracked build being built depends on the state of `node`, as a query of the node's state does, so
// that input or a change of state that reaches the node or a node under it builds it again. A build that reads what a
// tracked build inside it reported, such as a memo's result, depends on that build's node.
void prUiRead(PrUi* ui, PrLayoutNode node);

// The conditions that keep a subtree (Keeping subtrees), named by the one that failed when a round did not keep a node
// that a tracked build made.
enum {
    PrUiKeepMissKind_Inputs,            // a memo's inputs differ from the last round's (prUiMemo)
    PrUiKeepMissKind_Unbuilt,           // no tracked build of the node is recorded
    PrUiKeepMissKind_Reset,             // the display or the preferences changed, or prUiForget came, since the build
    PrUiKeepMissKind_Outside,           // the build changed something outside its subtree, as the overlay
    PrUiKeepMissKind_Timed,             // the build read a value of its subtree that runs on with time, as a tween's
    PrUiKeepMissKind_Reached,           // a motion, an activation or prUiRebuild reached a node that it owns
    PrUiKeepMissKind_Disabled,          // whether the node above it is disabled changed
    PrUiKeepMissKind_Press,             // the build asked whether a press came outside a node of it, and one came
    PrUiKeepMissKind_State,             // the state of a node of its subtree that the build asked about changed
    PrUiKeepMissKind_Extent,            // the extent of a node of its subtree that the build read changed (prUiExtent)
    PrUiKeepMissKind_Scroll,            // a scroll container of its subtree left the range of prUiScrollHolds
    PrUiKeepMissKind_Context,           // a context that the build read from above it changed
    PrUiKeepMissKind_Library,           // the build's library found that what it read changed (PrUiTrackType::holds)
    PrUiKeepMissKind_Layout,            // layout could not keep the subtree (prLayoutTreeFrameKeepChildren)
};
typedef uint8_t PrUiKeepMissKind;

// A round's miss of a node that it did not keep: the condition that failed, and the tracked build in whose record it
// failed, which is the node or a build inside it that changed and could not be built again alone. `read` is the node
// whose state or extent the build read, or that provided the context that it read, or none.
typedef struct PrUiKeepMiss {
    PrLayoutNode node;
    PrLayoutNode at;
    PrLayoutNode read;
    PrUiKeepMissKind kind;
} PrUiKeepMiss;

// Called for each miss of a round, as the round decides on the node, which a build may then build again.
typedef void (*PrUiKeepMissFn)(void* PR_NULLABLE context, PrUi* ui, const PrUiKeepMiss* miss);

// Sets the function that hears the context's misses, for a program that finds out why it builds what it expected to
// keep, or removes it if `fn` is null.
void prUiSetKeepMissFn(PrUi* ui, PrUiKeepMissFn PR_NULLABLE fn, void* PR_NULLABLE context);

// Returns the name of a kind of miss, such as "Timed".
PrStringView prUiKeepMissName(PrUiKeepMissKind kind);

// ---------------------------------------------------------------------------------------------------------------------
// Memos
//
// A build is code that walks the application's model in every round, over the part of it that the view shows, and
// creates what it reads. It memoizes the part of itself that is worth it: the part's inputs, and a function that builds
// the part from them on a root. A round keeps the part's subtree, unbuilt, while the inputs equal the last round's and
// the context finds that nothing the part owns has changed (Keeping subtrees), and builds it again otherwise. Memos
// nest, and each decides on its own, so input that reaches a memo inside a kept one builds that memo alone, from the
// copy of its inputs that the context keeps.
//
// The build reads nothing but its inputs and the state of its own nodes, because a kept memo's build does not run
// (Keeping subtrees). So the inputs hold all that it shows from outside its subtree, such as whether another node is
// focused, or whether a time has passed, and what decides when it builds again is what they hold. A part that changes
// by itself at a known time says so on a node that it owns instead (prUiRequestMotionAt). Inputs are bytes, which the
// context compares and copies as bytes unless the memo's type says how: a struct of plain data, and after it any text
// that it shows, which the build reads from the context's copy. A memo over a large part of the model, whose walk would
// cost too much in every round, holds what tells that part's changes, such as a generation that the model counts, and
// its kept subtree skips the walk as well.

// What a type of memo does with its inputs. `build` builds the memo's part from `inputs` under `root`, a block element
// with no record, which it gives one, and writes what happened to the part in the round, such as a click or an edit, to
// `result` if it is not null. A memo built again alone, inside a kept one, builds with no result. `equal`, `copy` and
// `destroy` compare inputs of `size` bytes, copy them to storage of that size, and release a copy; null compares and
// copies bytes, and releases nothing.
typedef struct PrUiMemoType {
    void (*build)(void* PR_NULLABLE context, PrUi* ui, PrLayoutNode root, const void* inputs, void* PR_NULLABLE result);
    bool (*PR_NULLABLE equal)(const void* a, const void* b, uint32_t size);
    void (*PR_NULLABLE copy)(void* to, const void* from, uint32_t size);
    void (*PR_NULLABLE destroy)(void* inputs);
} PrUiMemoType;

// A memo of a round: its type and the context that its build takes, which must outlive what the context keeps of it,
// its inputs of `size` bytes, the result that its build writes if it has one, and its root's key, or 0.
typedef struct PrUiMemoDesc {
    const PrUiMemoType* type;
    void* PR_NULLABLE context;
    const void* inputs;
    uint32_t size;
    void* PR_NULLABLE result;
    PrUiKey key;
} PrUiMemoDesc;

// Creates a memo's root under `parent`, and keeps its subtree as the last round built it if the inputs equal that
// round's, or builds it (PrUiMemoType). Returns the root. A kept memo had nothing happen to it, and leaves its result
// as the caller gave it, which the caller makes the result of nothing happening. The build around a memo with a result
// depends on the memo's root (prUiRead), so that input that reaches the memo builds the build around it too, which
// reads the result.
PrLayoutNode prUiMemo(PrUi* ui, PrLayoutNode parent, const PrUiMemoDesc* desc);

// ---------------------------------------------------------------------------------------------------------------------
// Scrolling

// How a scroll that the program asks for moves: at once, or smoothly over a time that grows with its distance
// (pr/layout_scroller.h). A smooth scroll moves at once for a user who prefers reduced motion. A user's own scroll of
// the container stops it where it is.
enum {
    PrUiScrollBehavior_Instant,
    PrUiScrollBehavior_Smooth,
};
typedef uint8_t PrUiScrollBehavior;

// Scrolls the scroll container `node` to `offset`, as `behavior` says. An instant scroll stops a smooth scroll of the
// container that runs. A smooth scroll ends at `offset` as layout then clamps it to the container's range.
void prUiScrollTo(PrUi* ui, PrLayoutNode node, PrLayoutScrollVec offset, PrUiScrollBehavior behavior);

// Writes the offset that the scroll container `node` is scrolling to, the target of its smooth scroll if one runs and
// its offset otherwise, to `out`.
void prUiScrollTarget(const PrUi* ui, PrLayoutNode node, PrLayoutScrollVec* out);

// Scrolls each scroll container around the node, starting with the nearest, by the smallest amount that brings the
// node's box, outset by its scroll margin, into view, or brings `rect`, in viewport coordinates as painted, into view,
// as `behavior` says: into each container's scrollport, inset by its scroll padding (PrLayoutScrollStyle). Uses the
// geometry of the last layout.
void prUiReveal(PrUi* ui, PrLayoutNode node, PrUiScrollBehavior behavior);
void prUiRevealRect(PrUi* ui, PrLayoutNode node, PrLayoutRect rect, PrUiScrollBehavior behavior);

// ---------------------------------------------------------------------------------------------------------------------
// Semantics
//
// A node declares what it means (pr/semantic.h): its role, name, description, value and range, the states that its
// component knows, and the actions that it answers. The context adds what it knows of the node itself: its key, which
// actions name it by, its bounds as the last layout shows them, in px of its viewport, and whether it is focusable,
// focused and disabled. A disabled node does none of its actions, whatever it declares. A declaration holds for the
// round that makes it, as flags do, and a kept subtree keeps the declarations of its nodes. A node that declares
// nothing adds no node, and what its descendants declare joins the nearest node above it that declares. A node of a
// role whose children are presentational (prSemanticRoleChildrenPresentational) adds nothing below it.

// Declares what a node of the current round means. The context copies the strings. The context sets the bounds, the key
// and the scope of the node itself, so those of `desc` are ignored. A node's key is the node itself, so the nodes that
// it relates to, which it controls or which are active in it, are named by their PrLayoutNode, and a relation to a node
// that declares nothing in the round, or that shows in another viewport, as the content of a popup in a window of its
// own does, is left out.
void prUiSetSemantics(PrUi* ui, PrLayoutNode node, const PrSemanticNodeDesc* desc);

// Declares that a node of the current round and what it holds add nothing to the semantic tree, as aria-hidden says,
// for what only shows what another node declares, such as the boxes that show a field's characters. In place of a
// declaration of what the node means.
void prUiHideSemantics(PrUi* ui, PrLayoutNode node);

// What a widget says of another's node, which it floats from or opens, holds for the current round, whether the node
// declares before or after it. A node that declares nothing adds no node for it.

// Declares that `node` opens a popup of `kind`, as a menu's trigger opens the menu, and whether it is open now. The
// node declares that it expands, whether it is expanded, that it can be expanded while it is not or collapsed while it
// is, and the kind, unless it is None, for a popup of no kind more specific.
void prUiOpens(PrUi* ui, PrLayoutNode node, PrSemanticPopup kind, bool open);

// Declares that `text` describes `node`, as a tooltip describes what it floats from. The text follows the node's own
// description, after a space, and so do the texts of other calls of the round, in order. The context copies the text.
void prUiDescribes(PrUi* ui, PrLayoutNode node, PrStringView text);

// Declare the nodes that `node` relates to (PrSemanticNodeDesc): `controlled`, the node that it controls, as a trigger
// controls the popup that it opens once the popup is created, and `active`, the node active in it while it keeps focus,
// as the option that the pointer rests on is in a combobox whose field keeps focus. Each takes the place of what `node`
// declares, and of an earlier call of the round.
void prUiControls(PrUi* ui, PrLayoutNode node, PrLayoutNode controlled);
void prUiActiveDescendant(PrUi* ui, PrLayoutNode node, PrLayoutNode active);

// Appends what the committed round declared in `viewport` to the children of `parent`, in tree order, with bounds in
// the viewport's px. The main viewport holds the portals of the overlay, and a portal's own viewport, which a window of
// its own shows, holds its content. A node that declares no name, and whose role takes its name from its content, as a
// button, a link or a heading does, is named by its text. The tree's selection becomes the selection in the viewport:
// that of the text that the focused node edits (prUiSetTextSelection), or else the elements' (prUiSelection).
void prUiSemanticAppend(PrUi* ui, PrUiViewport viewport, PrSemanticTree* tree, PrSemanticNode parent);

// Returns the id that the semantic tree knows `node` by (PrSemanticNodeDesc.key), and its relations name it by: the
// node's identity (Node keys), which holds while the build creates the node in the same place, or under the same key,
// whatever layout's handle for it. Returns 0 for no node.
uint64_t prUiSemanticId(const PrUi* ui, PrLayoutNode node);

// Asks the node of the committed round whose id is `id` (prUiSemanticId) to do `action`, as a user would: a press
// presses it at its center, as do a select, and an expand and a collapse of any node but a combobox, which focuses it
// and presses Alt with Down or Up, the keys that open and close its list; a focus focuses it; a new value focuses it,
// selects all of its text and types `value` over it; an increment or a decrement presses the arrow keys in it, Right or
// Left for a scrollbar, which steps along its axis, and Up or Down for the others, a slider of either orientation and
// direction among them; and a scroll into view scrolls the containers around it. The input goes through the context's
// queue to the next round, which the context asks its window for. Returns false if no node of the committed round has
// the id, the node is disabled, or the node does not show.
bool prUiSemanticAct(PrUi* ui, uint64_t id, PrSemanticActionFlags action, PrStringView value);

// Make the semantic tree of the window that a context fills, and act on it, as the window's semantics
// (prAppWindowSetSemantics) of a window that shows one context: `prAppWindowSetSemantics(window, prUiWindowSemantics,
// prUiWindowAct, ui)`. The tree's root is the window, an application, holding what the context declared in its main
// viewport, with bounds in the window's logical pixels. The windows of the context's portals describe themselves.
void prUiWindowSemantics(void* PR_NULLABLE ui, PrAppSemanticsFn done, void* PR_NULLABLE doneContext);
void prUiWindowAct(void* PR_NULLABLE ui, const PrSemanticAddress* address, PrSemanticActionFlags action,
    PrStringView value, PrAppActedFn done, void* PR_NULLABLE doneContext);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

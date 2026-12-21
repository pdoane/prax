// Studio Kit: the widgets of the Studio design system, a component library over lib/ui and lib/layout.
//
// A widget is a function of the kit, the parent that it is created under, a key, what it shows and how it looks. It
// creates its nodes in the open round of the kit's context (pr/ui.h), sets their input flags, handles its own input,
// and returns the node that the caller places, restyles or puts children under. A widget's parent is an argument rather
// than an open scope. A setting that applies to every widget in a region, such as disabling them, belongs to a
// container and holds for everything created under it.
//
// The kit is one of any number of libraries that build one tree. A kit's widget may be created under another library's
// node, and another library's widget under a kit's node. The kit needs no call to begin a round, and it owns no part of
// the tree that another library needs, the root included. Keys, the overlay, edit gestures and records belong to the
// context, which every library shares.
//
// A kit is used from its context's thread, during a build.

#pragma once

#include "pr/base.h"
#include "pr/icon.h"
#include "pr/kit_theme.h"
#include "pr/layout_frame.h"
#include "pr/layout_tree.h"
#include "pr/path.h"
#include "pr/texture_cache.h"
#include "pr/ui.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Kits

// The widgets of one theme, for one context. Callers read these fields and do not change them. prKitSetTheme changes
// the theme, because the kit derives its fonts and the looks of its widgets from it. The kit finds an icon's path as
// the icon is first drawn, in the theme's cache of paths (PrKitTheme::paths), or in a cache of its own if the theme has
// none.
typedef struct PrKit {
    PrUi* ui;                                               // the context that the kit creates in
    PrLayoutTree* tree;                                     // the context's tree
    PrTextureCache* PR_NULLABLE textures;                   // the cache for the widgets' images (prKitSetTextures)

    // The number of times that prKitSetTextures changed the cache, which names it in the keys of drawings of its
    // regions, since a cache that replaced a freed one may take its address.
    uint64_t texturesChanges;
    PrKitTheme theme;
    PrTextFont* PR_NULLABLE fonts[PrKitTextRole_Count];      // by PrKitTextRole
    PrKitLook looks[PrKitLookId_Count];                      // by PrKitLookId
    const PrPath* PR_NULLABLE icons[PrIconKind_Count];       // by PrIconKind, as the kit has found them
    PrPathCache* PR_NULLABLE paths;                          // the kit's own cache, if the theme has none
    PrDrawRecorder* PR_NULLABLE recorder;                    // records the widgets' pictures, made at its first use

    // The time on the context's clock that the phases of endless animations, such as a spinner's turn, count from: the
    // first round that drew one, or absent before it. Every such widget of the kit moves in step.
    PrClockTime phaseOrigin;
} PrKit;

// Creates a kit for `ui` with `theme`, which the kit copies. `ui` must outlive the kit.
PrKit* prKitCreate(PrUi* ui, const PrKitTheme* theme);

// Destroys the kit and the records and fonts that it made.
void prKitDestroy(PrKit* PR_NULLABLE kit);

// Sets the texture cache that the widgets' images are drawn from, or null for none. The cache must be on the device of
// the renderer that draws the context's tree. It must outlive the kit, or stay valid until the next call replaces it.
// Without a cache, images draw nothing. The tree draws its images from the same cache (prLayoutTreeSetTextures).
void prKitSetTextures(PrKit* kit, PrTextureCache* PR_NULLABLE textures);

// Returns the texture cache that the widgets' images are drawn from, or null for none. A view in the kit's window that
// samples images asks the same cache, so the view and the widgets share one texture for an image.
PrTextureCache* PR_NULLABLE prKitTextures(const PrKit* kit);

// Sets the kit's theme, which the kit copies. Call between rounds. The next round declares every widget in the new
// theme.
void prKitSetTheme(PrKit* kit, const PrKitTheme* theme);

// Replaces the palette of the kit's theme and keeps the rest of the theme, as an application does to follow the user's
// color scheme (prKitThemeVariantFromColorScheme). Setting the palette that the kit already has does nothing. Call
// between rounds.
void prKitSetPalette(PrKit* kit, const PrKitPalette* palette);

// Sets Studio's palette for `scheme` (prKitPaletteStudio), as an application does at each frame to follow the user's
// color scheme (PrAppUserPreferences::colorScheme). Call between rounds.
void prKitSetStudioPalette(PrKit* kit, PrAppColorScheme scheme);

// ---------------------------------------------------------------------------------------------------------------------
// Events

// Returns true if the widget's node was activated in the current round: a button or a selectable box by a click, or by
// Enter or Space while it has focus.
bool prKitActivated(const PrKit* kit, PrLayoutNode node);

// Returns true if the widget asked its caller to remove something in the current round: a chip by its remove control,
// or a graph or a timeline by Delete or Backspace while it had focus, for its selection. The caller removes it.
bool prKitRemoved(const PrKit* kit, PrLayoutNode node);

// ---------------------------------------------------------------------------------------------------------------------
// Sizes and placement

// How a size is given. Zero is auto: the size that the content takes.
enum {
    PrKitSizeKind_Auto,
    PrKitSizeKind_Px,
    PrKitSizeKind_Percent,          // a percentage of the parent's size along the same axis
    PrKitSizeKind_Fill,             // the room that the parent leaves, across its axis
};
typedef uint8_t PrKitSizeKind;

// One size along an axis. A widget's style is the recipe of its records, so a style has no padding, and equal styles
// are equal bytes.
PR_NO_PADDING_BEGIN
typedef struct PrKitSize {
    float value;
    PrKitSizeKind kind;
    uint8_t _pad[3];
} PrKitSize;
PR_NO_PADDING_END

// Return a size in px, a percentage of the parent's size, or the room that the parent leaves across its axis.
static inline PrKitSize prKitPx(float px) {
    PrKitSize size = {.value = px, .kind = PrKitSizeKind_Px};
    return size;
}
static inline PrKitSize prKitPercent(float percent) {
    PrKitSize size = {.value = percent, .kind = PrKitSizeKind_Percent};
    return size;
}
static inline PrKitSize prKitFill(void) {
    PrKitSize size = {.kind = PrKitSizeKind_Fill};
    return size;
}

// Lengths on each side, in px.
typedef struct PrKitEdges {
    float top;
    float right;
    float bottom;
    float left;
} PrKitEdges;

// Return equal lengths on every side, or a vertical length and a horizontal one.
static inline PrKitEdges prKitEdgesAll(float all) {
    PrKitEdges edges = {all, all, all, all};
    return edges;
}
static inline PrKitEdges prKitEdgesXY(float vertical, float horizontal) {
    PrKitEdges edges = {vertical, horizontal, vertical, horizontal};
    return edges;
}

// How a widget takes room along its parent's main axis. Zero keeps the widget's own behavior.
enum {
    PrKitFlex_Own,
    PrKitFlex_Auto,                 // its content's size, shrinking if its parent runs out of room
    PrKitFlex_Fixed,                // its content's size, never shrinking
    PrKitFlex_Fill,                 // a share of the parent's room, by weight, regardless of its content
    PrKitFlex_Grow,                 // its content's size plus a share of the room that its parent has left
};
typedef uint8_t PrKitFlex;

// Where a widget sits across its parent's main axis, or where a container puts its children across its own.
enum {
    PrKitAlign_Auto,                // the parent's choice for its children
    PrKitAlign_Stretch,
    PrKitAlign_Start,
    PrKitAlign_End,
    PrKitAlign_Center,
    PrKitAlign_Baseline,
};
typedef uint8_t PrKitAlign;

// How a widget sits in its parent. Zero is a widget's own placement: its sizes and flex, no limits, no margins, and its
// parent's alignment. A container's style holds one; another widget is placed with prKitPlace.
PR_NO_PADDING_BEGIN
typedef struct PrKitPlace {
    PrKitSize width;
    PrKitSize height;
    PrKitSize minWidth;
    PrKitSize minHeight;
    PrKitSize maxWidth;
    PrKitSize maxHeight;
    PrKitEdges margin;
    PrKitFlex flex;
    PrKitAlign align;
    uint8_t _pad[2];
    float weight;                   // Fill and Grow: the share; 0 means 1
} PrKitPlace;
PR_NO_PADDING_END

// Restyles a node that a widget created in the current round with `place`, so that the caller can place the widget. A
// widget's node that is placed the same way each round keeps its records, and costs one lookup.
void prKitPlace(PrKit* kit, PrLayoutNode node, PrKitPlace place);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

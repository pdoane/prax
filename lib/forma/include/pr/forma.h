// Forma: the widgets of a design system for applications, a component library over lib/ui's elements.
//
// A widget is a function of the builder that creates it (pr/ui_builder.h), the parent that it is created under, its
// content and its style. It creates its elements, handles its own input, and returns the node that the caller places or
// restyles with the builder's ops (prUiBuilderStyle), or puts children under. Content and style are passed by value,
// and zero is the default in every field.
//
// A widget looks as the forma that its parent or the nearest node above it provides (prFormaProvide) says: its palette,
// in the color scheme that the forma follows, and its sizes, at the forma's density. A region of the tree takes another
// look from another forma that a node in it provides, as a denser panel or a dark sidebar does.
//
// Forma is one of any number of libraries that build one tree. It needs no call to begin a round, and owns no part of
// the tree that another library needs.

#pragma once

#include "pr/app.h"
#include "pr/base.h"
#include "pr/color.h"
#include "pr/color_ramp.h"
#include "pr/intl.h"
#include "pr/layout_tree.h"
#include "pr/time_zone.h"
#include "pr/ui.h"
#include "pr/ui_builder.h"
#include "pr/ui_virtual_list.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Themes

// How much room the widgets take: the heights of controls, the padding inside them, the gaps between them, and the size
// of their text.
enum {
    PrFormaDensity_Regular,
    PrFormaDensity_Compact,
    PrFormaDensity_Spacious,
};
typedef uint8_t PrFormaDensity;

// The color scheme that a forma shows: the user's (PrAppUserPreferences::colorScheme), light or dark.
enum {
    PrFormaScheme_System,
    PrFormaScheme_Light,
    PrFormaScheme_Dark,
};
typedef uint8_t PrFormaScheme;

// A hue of the palette: its OKLCH hue in degrees, and the chroma of its tonal ramp's peak (prColorTonalRamp).
typedef struct PrFormaHue {
    float hue;
    float chroma;
} PrFormaHue;

// What a forma's look derives from: the hues of its palette, the radius of a control's corners in px at regular
// density, its density, and its color scheme.
typedef struct PrFormaTheme {
    PrFormaHue accent;              // what is primary, chosen or focused
    PrFormaHue neutral;             // surfaces, borders and text
    PrFormaHue danger;
    PrFormaHue success;
    PrFormaHue warning;
    float radius;
    PrFormaDensity density;
    PrFormaScheme scheme;
} PrFormaTheme;

// Returns Forma's own theme: an indigo accent over cool grays, with corners of 6 px, at regular density, in the user's
// color scheme.
PrFormaTheme prFormaThemeDefault(void);

// ---------------------------------------------------------------------------------------------------------------------
// Tokens
//
// A forma resolves its theme into tokens: the colors of its look by what each is for, its sizes, and the tonal ramps
// that the colors come from. An application styles its own elements with them so that they match the widgets.

// How many colors a look has for the series of a chart.
#define kPrFormaSeriesCount 8

// The colors of a look, by what each is for. A color laid over another, such as a hover, is translucent.
typedef struct PrFormaColors {
    PrColor canvas;                 // the window, behind everything
    PrColor surface;                // a card, a field or a popover on the canvas
    PrColor sunken;                 // a track or a well below the surface
    PrColor border;                 // the edge of a card, and a divider
    PrColor borderStrong;           // the edge of a control, as a field's or a checkbox's
    PrColor text;
    PrColor textMuted;              // a caption, a hint or a placeholder
    PrColor textDisabled;
    PrColor hover;                  // laid over a neutral control under the pointer
    PrColor pressed;                // laid over a neutral control while it is pressed
    PrColor accent;                 // a primary button, a checked box, what is current
    PrColor accentHover;
    PrColor accentPressed;
    PrColor onAccent;               // text and marks on the accent
    PrColor accentSoft;             // a tint of the accent behind text
    PrColor accentSoftText;         // text on that tint
    PrColor danger;
    PrColor dangerHover;
    PrColor dangerPressed;
    PrColor onDanger;
    PrColor success;
    PrColor warning;
    PrColor focusRing;                   // the ring around what has visible focus
    PrColor selection;                   // the background of selected text
    PrColor series[kPrFormaSeriesCount]; // a chart's series, in an order whose neighbors stay apart to color-blind eyes
} PrFormaColors;

// The sizes of a look in px, at its density.
typedef struct PrFormaSizes {
    float control;                  // the height of a button, a field or a segmented control
    float controlSmall;
    float controlLarge;
    float padding;                  // inside a control, before and after its text
    float gap;                      // between a control's parts, and between controls in a row
    float textSize;                 // body text, and a control's label
    float textSmall;                // a caption, and a small control's label
    float radius;                   // a control's corners
    float radiusLarge;              // a card's corners
    float check;                    // the side of a checkbox or a radio button
    float icon;                     // the side of an icon beside a control's label
} PrFormaSizes;

// The tonal ramps of a theme's hues, over the default ladder (prColorTonalLadderDefault), lightest first.
typedef struct PrFormaRamps {
    PrColor neutral[kPrColorTonalDefaultCount];
    PrColor accent[kPrColorTonalDefaultCount];
    PrColor danger[kPrColorTonalDefaultCount];
    PrColor success[kPrColorTonalDefaultCount];
    PrColor warning[kPrColorTonalDefaultCount];
} PrFormaRamps;

// What a theme resolves to in one color scheme.
typedef struct PrFormaTokens {
    PrFormaColors colors;
    PrFormaSizes sizes;
    PrFormaRamps ramps;
    bool dark;
} PrFormaTokens;

// ---------------------------------------------------------------------------------------------------------------------
// Formas

// A theme and what it resolves to, in each color scheme.
typedef struct PrForma PrForma;

// Creates a forma with `theme`, used where prFormaLocaleDefault says, or destroys one. A forma outlives the rounds that
// provide it.
PrForma* prFormaCreate(PrFormaTheme theme);
void prFormaDestroy(PrForma* PR_NULLABLE forma);

// Returns the forma's theme.
PrFormaTheme prFormaTheme(const PrForma* forma);

// Sets the forma's theme and resolves its tokens again. Call between rounds. The next round builds every widget that
// the forma styles in the new theme.
void prFormaSetTheme(PrForma* forma, PrFormaTheme theme);

// Where a forma's widgets are used: the locale that they write dates in and whose week they follow, and the time zone
// whose clock says what day it is.
typedef struct PrFormaLocale {
    PrIntlLocale locale;
    PrTimeZone timeZone;
} PrFormaLocale;

// Returns English in the United States, in UTC, where a forma is used until its caller says otherwise.
PrFormaLocale prFormaLocaleDefault(void);

// Returns where the user of `app` is: the locale of the first of their languages that has one, or the default's, and
// the system's time zone, or UTC where the platform names none. A program sets it again on each LocaleChanged and
// TimeZoneChanged event.
PrFormaLocale prFormaLocaleFromApp(const PrApp* app);

// Returns where the forma's widgets are used.
PrFormaLocale prFormaLocale(const PrForma* forma);

// Sets where the forma's widgets are used. Call between rounds. The next round builds every widget that the forma
// styles for the new locale.
void prFormaSetLocale(PrForma* forma, PrFormaLocale locale);

// Returns the tokens of the forma in a dark or a light scheme.
const PrFormaTokens* prFormaTokens(const PrForma* forma, bool dark);

// Returns the palette of the forma's look in a dark or a light scheme (PrUiPalette), which a view beside the widgets
// that draws itself takes so that it matches them.
PrUiPalette prFormaPalette(const PrForma* forma, bool dark);

// Makes `node`, an element that `builder` created in the current round, provide `forma` to the widgets created under
// it, and sets its text to the forma's body text: its size and color, which the node's descendants inherit. The forma
// must outlive the round.
void prFormaProvide(PrUiBuilder* builder, PrLayoutNode node, const PrForma* forma);

// Creates the root of a window's tree, which the round creates first (prUiBuilderWindow): it lies on the forma's canvas
// and provides `forma` to what is created under it. Returns it.
PrLayoutNode prFormaWindow(PrUiBuilder* builder, const PrForma* forma);

// Returns the tokens that the widgets created under `node` look as: those of the forma that `node` or the nearest node
// above it provides, in the color scheme that the forma follows there. Asserts that a node provides one. The tokens
// stay valid until the forma's theme changes.
const PrFormaTokens* prFormaTokensAt(PrUiBuilder* builder, PrLayoutNode node);

// ---------------------------------------------------------------------------------------------------------------------
// Controls

// The size of a control: the density's regular height, or its small or large one (PrFormaSizes).
enum {
    PrFormaSize_Regular,
    PrFormaSize_Small,
    PrFormaSize_Large,
};
typedef uint8_t PrFormaSize;

// Which way a widget runs: in a row, or in a column. A separator runs across the content that it divides, so a
// horizontal one divides a column.
enum {
    PrFormaOrientation_Horizontal,
    PrFormaOrientation_Vertical,
};
typedef uint8_t PrFormaOrientation;

// The hue that a widget takes for what it says: none, the accent, or one that says it went well, that it needs care, or
// that it went wrong.
enum {
    PrFormaTone_Neutral,
    PrFormaTone_Accent,
    PrFormaTone_Success,
    PrFormaTone_Warning,
    PrFormaTone_Danger,
};
typedef uint8_t PrFormaTone;

// ---------------------------------------------------------------------------------------------------------------------
// Floating widgets
//
// A popover, a menu, a select's list or a tooltip floats from the element that opens it, against its box at the last
// layout. It opens on a side of the element and aligns along that side, and flips to the other side or slides along it
// to stay on the display. Its content sees what the element sees, as the forma that styles it.

// A side of an element: below or above it, or at its start or its end in the direction of its text. A floating widget
// opens on one, and an input group's addon is on one.
enum {
    PrFormaSide_Bottom,
    PrFormaSide_Top,
    PrFormaSide_Start,
    PrFormaSide_End,
};
typedef uint8_t PrFormaSide;

// How a floating widget aligns along the side that it opens on: with the start of the element, its center or its end.
enum {
    PrFormaAlign_Start,
    PrFormaAlign_Center,
    PrFormaAlign_End,
};
typedef uint8_t PrFormaAlign;

// ---------------------------------------------------------------------------------------------------------------------
// Events

// Returns true if the widget's node was activated in the current round: a button or a choice by a click, or by Enter or
// Space while it has focus, and a choice that selects as focus reaches it, as a radio does, by the arrow keys that move
// focus to it.
bool prFormaActivated(PrUiBuilder* builder, PrLayoutNode node);

// ---------------------------------------------------------------------------------------------------------------------
// Virtual lists

// Returns the virtual list of `node`'s rows, for a widget that virtualizes, as it creates only the rows near what it
// shows: the body of a table, a list or a flattened tree. The caller asks the list for its window, and splices and
// reveals its rows through it (pr/ui_virtual_list.h), then creates the window's rows by their indices.
PrUiVirtualList* prFormaVirtualList(PrUiBuilder* builder, PrLayoutNode node);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

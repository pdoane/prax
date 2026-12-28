// The model of ui_features, its pages, and the elements that the pages share, built with lib/ui's elements
// (pr/ui_element.h).
//
// Each page shows one group of the element's style calls: a sample of each, on a stage, with the call beneath it that
// styles it. The pages own nothing: they read and change the model, which main.cpp creates. Each pages_*.h declares the
// builders of its pages.

#pragma once

#include "pr/clock.h"
#include "pr/string.h"
#include "pr/texture.h"
#include "pr/ui_element.h"

PR_ASSUME_NONNULL_BEGIN

namespace ui_features {

using namespace pr;

// The pages, in the order of the sidebar, whose groups are the sections of the builder's headers (pr/ui_builder.h,
// pr/ui_element.h).
enum {
    Page_Elements,
    Page_Overlays,
    Page_Lists,
    Page_Ops,
    Page_Display,
    Page_Position,
    Page_Overflow,
    Page_Flow,
    Page_Containment,
    Page_Flex,
    Page_Grid,
    Page_Alignment,
    Page_Spacing,
    Page_Sizing,
    Page_Fonts,
    Page_Numbers,
    Page_Text,
    Page_Wrapping,
    Page_WritingModes,
    Page_Backgrounds,
    Page_Gradients,
    Page_Borders,
    Page_Radii,
    Page_Outlines,
    Page_Shadows,
    Page_Blending,
    Page_Filters,
    Page_Backdrop,
    Page_Tables,
    Page_Transitions,
    Page_Animations,
    Page_Transforms,
    Page_Transforms3d,
    Page_Selection,
    Page_Cursors,
    Page_Scrolling,
    Page_Accessibility,
    Page_States,
    Page_Pointer,
    Page_Keys,
    Page_Editing,
    Page_Memos,
    Page_Time,
};
typedef uint32_t Page;

// The model: the page, the direction that the pages are laid out in, and what each page's controls hold, each choice an
// index of the page's segments.
struct Features {
    Page page = Page_Elements;

    // Whether the pages run right to left, so that the logical sides and corners show which way they resolve.
    bool rtl = false;

    // Flex: the direction and the wrapping of the container.
    uint32_t flexDirection = 0;
    uint32_t flexWrap = 1;

    // Grid: the flow of the items that are placed automatically.
    uint32_t gridFlow = 0;

    // Alignment: along the main axis, of the items across it, and of the lines.
    uint32_t justify = 0;
    uint32_t alignItems = 0;
    uint32_t alignContent = 0;

    // Sizing: the width of the containers that the samples size within.
    uint32_t container = 1;

    // Wrapping: the width of the boxes that the text wraps in.
    uint32_t textWidth = 1;

    // Filters and backdrop filters: how strongly each applies.
    uint32_t strength = 2;

    // Transitions: whether the samples are at their second state, which a press toggles.
    bool moved = false;

    // Animations: whether the sample that animates in and out is shown, and when it last changed.
    bool shown = true;
    PrClockTime toggled = prClockTimeNone();

    // Transforms: the angle of the 3D samples' rotation.
    uint32_t angle = 1;

    // Scrolling: how strictly the scroll containers snap.
    uint32_t snap = 1;

    // States: whether the samples are disabled. Ops: the number of items in the samples of places, as an index of its
    // segments.
    bool disabled = false;
    uint32_t siblings = 3;

    // The picture that images, image layers and masks draw, which main creates and releases (createPicture).
    const PrTextureSource* PR_NULLABLE picture = nullptr;

    // Elements: whether the movable element is in the second box. Overlays: whether the menu and the dialog are open,
    // and the item last chosen from the menu.
    bool across = false;
    bool menuOpen = false;
    bool dialogOpen = false;
    uint32_t chosen = 0;

    // Pointer: the clicks of the primary button and of the secondary one, the presses in the last sequence of clicks,
    // the times the pointer came over the sample, where the knob is, in px from the left of its track, and where it was
    // when its drag began, and the sum of the wheel's deltas.
    uint32_t clicks = 0;
    uint32_t secondaryClicks = 0;
    uint32_t sequence = 0;
    uint32_t entries = 0;
    float knob = 0;
    float knobFrom = 0;
    PrVec2 wheel{};

    // Keys and focus: the cell of the grid that the arrows move the marker to, the times Escape was captured, the item
    // of the focus group that was activated, and the text of the fields.
    int32_t markerX = 2;
    int32_t markerY = 1;
    uint32_t escapes = 0;
    uint32_t grouped = 0;
    String captured = "Escape clears this";
    String search = "";

    // Pointer and selection, and text editing: the text of each field.
    String caret = "A field with a red caret";
    String line = "Edit this line";
    String lines = "Several lines\nof text, which Return\nbreaks.";
    String secret = "hunter2";

    // Memos: the input of the memoized part and the number of times that its build ran, the presses that a part with a
    // result counted, and the tone that a group provides to its items.
    uint32_t memoInput = 0;
    uint32_t memoBuilds = 0;
    uint32_t tally = 0;
    uint32_t provided = 0;

    // Time: when the samples of progress started.
    PrClockTime started{};
};

// The heading of a page: its title, and a sentence about what it shows.
void heading(UiBuilder& ui, PrLayoutNode page, PrStringView title, PrStringView about);

// A panel with a caption, which holds a group of samples or controls.
UiElement section(UiBuilder& ui, PrLayoutNode parent, PrStringView title);

// A row that wraps, which holds samples side by side.
UiElement samples(UiBuilder& ui, PrLayoutNode parent);

// A sample: a stage `width` px wide and at least `height` px tall, which centers what it holds, and beneath it `code`,
// the call that styles what the stage holds. Returns the stage.
UiElement sample(UiBuilder& ui, PrLayoutNode parent, PrStringView code, float width = 200, float height = 112);

// A box filled in tone `tone` (kTones) with `label` centered on it, if it has one.
UiElement box(UiBuilder& ui, PrLayoutNode parent, uint32_t tone, PrStringView label = {});

// A box tinted in tone `tone` with `label` in the tone's dark shade, for a sample whose box holds text.
UiElement tint(UiBuilder& ui, PrLayoutNode parent, uint32_t tone, PrStringView label = {});

// A row that wraps, with its children centered across it.
UiElement row(UiBuilder& ui, PrLayoutNode parent);

// A line of code, which reads left to right in either direction and wraps anywhere. A call that the engine does not
// render as specified is marked beneath it with what is wrong (knownIssue).
UiElement code(UiBuilder& ui, PrLayoutNode parent, PrStringView text);

// How a sample's call renders: as specified, wrong, or not at all, because the engine accepts it but does not apply it
// yet.
enum {
    Rendering_Correct,
    Rendering_Wrong,
    Rendering_Pending,
};
typedef uint8_t Rendering;

// A call that the engine does not render as specified, and what a reader sees instead.
struct KnownIssue {
    PrStringView code;
    Rendering rendering;
    PrStringView seen;
};

// Returns the known issue of the call `code`, a sample's caption, or null if it renders as specified. The list is the
// one place to update as the engine catches up.
const KnownIssue* PR_NULLABLE knownIssue(PrStringView code);

// A note in a dim tone, which wraps.
void note(UiBuilder& ui, PrLayoutNode parent, PrStringView text);

// A label beside the controls of a row.
void label(UiBuilder& ui, PrLayoutNode parent, PrStringView text);

// A row of `count` segments, which sets `*selected` to the one that is pressed. Returns true if it changed.
bool segmented(UiBuilder& ui, PrLayoutNode parent, const PrStringView* labels, uint32_t count, uint32_t* selected);

// A check box, which flips `*value` when it is pressed.
void check(UiBuilder& ui, PrLayoutNode parent, PrStringView label, bool* value);

// A button, which returns true when it is pressed.
bool button(UiBuilder& ui, PrLayoutNode parent, PrStringView label);

// A card to style for a state: a padded box with a border, which takes presses and focus, unless `disabled`.
UiElement card(UiBuilder& ui, PrLayoutNode parent, PrStringView label, bool disabled);

// `count` with its noun, "1 time" or "2 times".
String times(uint32_t count);

// Text to fill a box with: a sentence, a longer one, and a paragraph of several.
constexpr PrStringView kSentence = "The quick brown fox jumps over the lazy dog.";
constexpr PrStringView kShort = "Typography is the craft of arranging type to make written language legible.";
constexpr PrStringView kParagraph = "Typography is the craft of arranging type to make written language legible, "
    "readable and appealing when displayed. The arrangement involves choosing typefaces, point sizes, line lengths, "
    "line spacing and letter spacing, and adjusting the space between pairs of letters.";

} // namespace ui_features

PR_ASSUME_NONNULL_END

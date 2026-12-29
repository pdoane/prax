// Forma's badge: a short label that marks something, as a status or a count.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How a badge fills: softly in its tone, solid in it, or with only an outline.
enum {
    PrFormaBadgeAppearance_Soft,
    PrFormaBadgeAppearance_Solid,
    PrFormaBadgeAppearance_Outline,
};
typedef uint8_t PrFormaBadgeAppearance;

// What a badge says: its key and its label.
typedef struct PrFormaBadge {
    PrUiKey key;
    PrStringView label;
} PrFormaBadge;

// How a badge looks: its tone and how it fills.
typedef struct PrFormaBadgeStyle {
    PrFormaTone tone;
    PrFormaBadgeAppearance appearance;
} PrFormaBadgeStyle;

// Creates a badge, a pill as tall as a line of small text.
PrLayoutNode prFormaBadge(PrUiBuilder* builder, PrLayoutNode parent, PrFormaBadge badge, PrFormaBadgeStyle style);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

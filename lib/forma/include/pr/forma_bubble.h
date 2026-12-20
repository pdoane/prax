// Forma's bubble: the surface of a message in a conversation, which holds its text or richer content.

#pragma once

#include "pr/forma.h"
#include "pr/icon.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The look of a bubble: the accent, as the user's own messages, a neutral fill, a fainter one, a tint of the accent, an
// outline, no frame at all, as an assistant's answer or rich content, or the danger color, as a message that failed.
enum {
    PrFormaBubbleVariant_Primary,
    PrFormaBubbleVariant_Secondary,
    PrFormaBubbleVariant_Muted,
    PrFormaBubbleVariant_Tinted,
    PrFormaBubbleVariant_Outline,
    PrFormaBubbleVariant_Ghost,
    PrFormaBubbleVariant_Danger,
};
typedef uint8_t PrFormaBubbleVariant;

// A bubble: its key, its look, whether it sits at the end of the line, as the user's own messages do, its text, or none
// for content that the caller creates in it, the reactions shown over its bottom edge, as a count, the icon before
// them, or none, and what a reader of the screen hears of them, and whether the bubble is a control that the user
// activates (prFormaActivated), as one that opens what it shows.
typedef struct PrFormaBubble {
    PrUiKey key;
    PrFormaBubbleVariant variant;
    bool end;
    PrStringView text;
    PrStringView reactions;
    PrIconKind reactionsIcon;
    PrStringView reactionsName;
    bool pressable;
} PrFormaBubble;

// Creates a bubble, as wide as its content, up to most of the width that its parent gives it, or all of it unframed,
// and returns it, where the caller creates content after its text.
PrLayoutNode prFormaBubble(PrUiBuilder* builder, PrLayoutNode parent, PrFormaBubble bubble);

// Creates a column of consecutive bubbles from one sender, closer together than the messages around them, and returns
// it.
PrLayoutNode prFormaBubbleGroup(PrUiBuilder* builder, PrLayoutNode parent, PrUiKey key);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

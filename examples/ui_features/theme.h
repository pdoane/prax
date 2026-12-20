// The theme of ui_features: a light page, the panels on it and their borders, text in three strengths, the accent of
// what is chosen, the stage that each sample shows on, and the tones that the samples paint with.

#pragma once

#include "pr/color.h"

PR_ASSUME_NONNULL_BEGIN

namespace ui_features {

// The page, the sidebar, a panel on the page and the borders of both, and text.
constexpr PrColor kPage = prColorFromHex(0xf5f5f4);
constexpr PrColor kSidebar = prColorFromHex(0xebebea);
constexpr PrColor kPanel = prColorFromHex(0xffffff);
constexpr PrColor kBorder = prColorFromHex(0xe0dfdc);
constexpr PrColor kText = prColorFromHex(0x1c1b19);
constexpr PrColor kTextDim = prColorFromHex(0x67655f);
constexpr PrColor kTextFaint = prColorFromHex(0x9f9c94);

// A control that is hovered, the accent of what is chosen and the text on it, and a soft accent.
constexpr PrColor kHover = prColorFromHexAlpha(0x0000000d);
constexpr PrColor kAccent = prColorFromHex(0x4f46e5);
constexpr PrColor kAccentText = prColorFromHex(0xffffff);
constexpr PrColor kAccentSoft = prColorFromHex(0xe0e7ff);

// The stage under a sample, the dashes that outline a box whose own edges do not show, and the code beneath it.
constexpr PrColor kStage = prColorFromHex(0xf8f8f7);
constexpr PrColor kGuide = prColorFromHex(0xc7c5bf);
constexpr PrColor kCode = prColorFromHex(0x5b21b6);

// The mark of a sample that the engine renders wrong, and of one whose call it accepts but does not apply yet: each a
// line and its text, and a tint behind the text.
constexpr PrColor kWrong = prColorFromHex(0xdc2626);
constexpr PrColor kWrongText = prColorFromHex(0x991b1b);
constexpr PrColor kWrongTint = prColorFromHex(0xfee2e2);
constexpr PrColor kPending = prColorFromHex(0xd97706);
constexpr PrColor kPendingText = prColorFromHex(0x92400e);
constexpr PrColor kPendingTint = prColorFromHex(0xfef3c7);

// The tones of the samples' boxes, each a hue from light to dark: 0 a tint behind text, 1 a fill, 2 its border or a
// darker fill, and 3 text on the tint.
constexpr PrColor kTones[][4] = {
    {prColorFromHex(0xe0e7ff), prColorFromHex(0x818cf8), prColorFromHex(0x4f46e5), prColorFromHex(0x312e81)},
    {prColorFromHex(0xfce7f3), prColorFromHex(0xf472b6), prColorFromHex(0xdb2777), prColorFromHex(0x831843)},
    {prColorFromHex(0xd1fae5), prColorFromHex(0x34d399), prColorFromHex(0x059669), prColorFromHex(0x064e3b)},
    {prColorFromHex(0xfef3c7), prColorFromHex(0xfbbf24), prColorFromHex(0xd97706), prColorFromHex(0x78350f)},
    {prColorFromHex(0xe0f2fe), prColorFromHex(0x38bdf8), prColorFromHex(0x0284c7), prColorFromHex(0x0c4a6e)},
    {prColorFromHex(0xfee2e2), prColorFromHex(0xf87171), prColorFromHex(0xdc2626), prColorFromHex(0x7f1d1d)},
};

} // namespace ui_features

PR_ASSUME_NONNULL_END

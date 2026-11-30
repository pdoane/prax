// The theme of intl_features: a light page, the panels on it and their borders, text in three strengths, the accent of
// what is chosen, fields, and the colors of a formatted value's parts.

#pragma once

#include "pr/color.h"

PR_ASSUME_NONNULL_BEGIN

namespace intl_features {

// The page, the sidebar, a panel on the page and the borders of both, and text.
constexpr PrColor kPage = prColorFromHex(0xf6f5f2);
constexpr PrColor kSidebar = prColorFromHex(0xecebe6);
constexpr PrColor kPanel = prColorFromHex(0xffffff);
constexpr PrColor kBorder = prColorFromHex(0xe2dfd8);
constexpr PrColor kText = prColorFromHex(0x1c1b19);
constexpr PrColor kTextDim = prColorFromHex(0x6b6860);
constexpr PrColor kTextFaint = prColorFromHex(0xa29e94);

// A control that is hovered, the accent of what is chosen and the text on it, and a soft accent behind a chosen chip.
constexpr PrColor kHover = prColorFromHexAlpha(0x0000000d);
constexpr PrColor kAccent = prColorFromHex(0x2f5fd0);
constexpr PrColor kAccentText = prColorFromHex(0xffffff);
constexpr PrColor kAccentSoft = prColorFromHex(0xe4ebfb);

// Text fields and their selection.
constexpr PrColor kField = prColorFromHex(0xffffff);
constexpr PrColor kFieldBorder = prColorFromHex(0xcfcbc2);
constexpr PrColor kSelection = prColorFromHexAlpha(0x2f5fd040);

// The parts of a formatted value, by what they are: digits, separators, signs, a currency or a percent sign, a unit, a
// compact name, an exponent, a mark of approximation or of a value that is no number, and literal text.
constexpr PrColor kPartDigits = prColorFromHex(0x1c1b19);
constexpr PrColor kPartSeparator = prColorFromHex(0x8d8a82);
constexpr PrColor kPartMinus = prColorFromHex(0xc0392b);
constexpr PrColor kPartPlus = prColorFromHex(0x1e8449);
constexpr PrColor kPartCurrency = prColorFromHex(0x2f5fd0);
constexpr PrColor kPartUnit = prColorFromHex(0x8e44ad);
constexpr PrColor kPartCompact = prColorFromHex(0xb9770e);
constexpr PrColor kPartExponent = prColorFromHex(0x117a65);
constexpr PrColor kPartSpecial = prColorFromHex(0xd35400);
constexpr PrColor kPartLiteral = prColorFromHex(0xa29e94);

// The parts of a formatted date, by what they are: a field of the date, of the time, the day period, and the zone.
constexpr PrColor kPartDate = prColorFromHex(0x2f5fd0);
constexpr PrColor kPartTime = prColorFromHex(0x117a65);
constexpr PrColor kPartDayPeriod = prColorFromHex(0xb9770e);
constexpr PrColor kPartZone = prColorFromHex(0x8e44ad);

// The parts of a formatted range, by the end that they belong to: the start, the end, or both.
constexpr PrColor kRangeStart = prColorFromHex(0x2f5fd0);
constexpr PrColor kRangeEnd = prColorFromHex(0x1e8449);
constexpr PrColor kRangeShared = prColorFromHex(0x6b6860);

} // namespace intl_features

PR_ASSUME_NONNULL_END

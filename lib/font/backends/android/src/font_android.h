// The Android backend's configuration under any root, for the tests, which point it at a tree of their own.

#pragma once

#include "pr/base.h"
#include "pr/font_set.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Why a configuration was refused: the status, the reason, which outlives the system, and where in fonts.xml it was
// found, from 1, or zero where the reason has no place in the file.
struct FontAndroidRefusal {
    PrStatus status;
    PrStringView message;
    uint32_t line;
    uint32_t column;
};

// Creates the system from `root`'s etc/fonts.xml, whose files are in `root`'s fonts, or from the fonts in that
// directory if there is no fonts.xml. prFontAndroidCreate passes "/system". Returns null where prFontAndroidCreate
// does, and then describes why in `*refusal` if it is not null.
PrFontSystem* PR_NULLABLE fontAndroidCreateAt(PrStringView root, FontAndroidRefusal* PR_NULLABLE refusal);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

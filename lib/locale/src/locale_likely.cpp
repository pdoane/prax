// Likely subtags (UTS #35, "Likely Subtags").

#include "locale/src/locale_likely.h"

#include "pr/locale.h"

#include "locale/src/locale_data.h"

namespace pr_impl {

PrLocale localeLikelyMatch(PrLanguage language, PrScript script, PrRegion region) {
    const PrLocale keys[] = {
        language != PrLanguage_None ? prLocaleMake(language, script, region) : 0,
        language != PrLanguage_None ? prLocaleMake(language, PrScript_Zzzz, region) : 0,
        language != PrLanguage_None ? prLocaleMake(language, script, PrRegion_None) : 0,
        language != PrLanguage_None ? prLocaleMake(language, PrScript_Zzzz, PrRegion_None) : 0,
        script != PrScript_Zzzz ? prLocaleMake(PrLanguage_Und, script, PrRegion_None) : 0,
    };
    for (PrLocale key : keys) {
        if (key == 0)
            continue;
        if (PrLocale match = localeLikelySubtags(key))
            return match;
    }
    return 0;
}

PrLocale localeMaximize(PrLanguage language, PrScript script, PrRegion region) {
    PrLocale match = localeLikelyMatch(language, script, region);
    if (match == 0)
        return prLocaleMake(language, script, region);
    return prLocaleMake(language != PrLanguage_Und ? language : prLocaleLanguage(match),
        script != PrScript_Zzzz ? script : prLocaleScript(match),
        region != PrRegion_None ? region : prLocaleRegion(match));
}

} // namespace pr_impl

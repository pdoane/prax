#include "pr/locale.h"
#include "pr/locale_id.h"
#include "pr/locale_preferences.h"

int prTestLocaleCApi(void);

// The public headers compiled as C. Parses a tag and reads its subtags back.
int prTestLocaleCApi(void) {
    PrLocale locale = prLocaleFromTag(PR_SV("en-US"));
    PrLocalePreferences preferences = prLocalePreferencesFromId(PR_SV("en-u-ca-buddhist"));
    return prLocaleLanguage(locale) != PrLanguage_En || prLocaleRegion(locale) != PrRegion_US ||
        prScriptCode(PrScript_Latn).size != 4 || !prLocaleIdIsWellFormed(PR_SV("en-u-ca-buddhist")) ||
        preferences.calendar != PrCalendar_Buddhist;
}

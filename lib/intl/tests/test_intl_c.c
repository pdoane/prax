#include "pr/intl.h"

bool prTestIntlC(void);

// The public header compiled as C. Matches a requested locale to an available one.
bool prTestIntlC(void) {
    PrStringView requested[] = {PR_SV("en-GB-u-ca-gregory")};
    PrIntlLocaleMatch match = prIntlLocaleLookup(requested, 1, prIntlDefaultLocale(PR_SV("")));
    PrStringView tag = prIntlLocaleTag(match.locale);
    return match.requested == 0 && tag.size == 5 && tag.data[3] == 'G';
}

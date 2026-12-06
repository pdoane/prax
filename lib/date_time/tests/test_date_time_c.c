#include "pr/date_time.h"
#include "pr/time.h"
#include "pr/time_zone.h"
#include "pr/time_zones.h"

int prTestDateTimeCApi(void);

// The public headers compiled as C. Reads the date of the epoch, and the offset of UTC.
int prTestDateTimeCApi(void) {
    PrDateTime epoch = prDateTimeFromDays(0);
    PrDateTime today = prDateTimeFromSystem(prTimeSystemNow(), 0);
    PrTimeZone utc = prTimeZoneFromName(PR_SV("Etc/UTC"), NULL);
    return epoch.year != 1970 || today.year < 2026 || utc != PrTimeZone_UTC || prTimeZoneOffsetSeconds(utc, 0) != 0;
}

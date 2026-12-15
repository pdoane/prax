#include "pr/font_android.h"
#include "pr/font_select.h"

int prTestFontAndroidCApi(void);

// The public headers compile as C, and the build has the backend by its name. Creating the system would read /system,
// outside the tests' directory, so the tests create it over trees of their own instead.
int prTestFontAndroidCApi(void) {
    PrFontSystem* (*create)(void) = prFontAndroidCreate;
    const PrBackendInterface* iface = prFontSystemSelectInterface();
    if (create == NULL || !prBackendIsBuilt(iface, PrFontSystemBackend_Android))
        return 1;
    return prBackendFromName(iface, prBackendName(iface, PrFontSystemBackend_Android)) != PrFontSystemBackend_Android;
}

#include "pr/font_fontconfig.h"

int prTestFontFontconfigCApi(PrFileSystem* fs);

// The public headers compile as C. A set that asks the system matches the system's sans-serif family.
int prTestFontFontconfigCApi(PrFileSystem* fs) {
    PrFontSystem* system = prFontFontconfigCreate(fs);
    if (system == NULL)
        return 1;
    PrFontSet* set = prFontSetCreate(NULL);
    prFontSetSetSystem(set, system);
    PrFontStyle style = prFontStyleDefault();
    PrFontMatch* match = prFontMatchCreate();
    prFontSetMatch(set, prFontFamilyGeneric(PrFontGeneric_SansSerif), &style, match);
    int result = prFontMatchFaceCount(match) == 0;
    prFontMatchDestroy(match);
    prFontSetDestroy(set);
    prFontSystemDestroy(system);
    return result;
}

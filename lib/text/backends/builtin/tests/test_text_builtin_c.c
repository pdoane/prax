#include "pr/text_builtin.h"

int prTestTextBuiltinCApi(void);

// The public headers compile as C. A shaper is made and freed.
int prTestTextBuiltinCApi(void) {
    PrTextShaper* shaper = prTextBuiltinCreate();
    int result = shaper == NULL;
    prTextShaperDestroy(shaper);
    return result;
}

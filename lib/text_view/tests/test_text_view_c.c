#include "pr/text_view.h"

int prTestTextViewCApi(void);

// The public header compiles as C, and a view reports its buffer's lines.
int prTestTextViewCApi(void) {
    PrTextEditBuffer* buffer = prTextEditBufferCreate(PR_SV("a\nb"));
    PrClock* clock = prClockManualCreate(0, (PrTimeSystem){0});
    PrTextView* view = prTextViewCreate(buffer, clock);
    uint32_t lines = prTextViewInfo(view).lineCount;
    prTextViewDestroy(view);
    prTextEditBufferDestroy(buffer);
    prClockDestroy(clock);
    return lines == 2 ? 0 : 1;
}

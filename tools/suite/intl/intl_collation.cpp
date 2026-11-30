// CLDR's conformance files of its root collation, which tools/suite/intl/collation.py drives.
//
// `intl_collation <part> <path>` reads the file at `path`, CollationTest_CLDR_NON_IGNORABLE or
// CollationTest_CLDR_SHIFTED as `part` names it, and compares each of its strings with the one before it at the
// identical strength, with variable characters non-ignorable or shifted as the part's name says. It writes a line of
// JSON for each string that orders before the one before it, {"case": its index, "text": its code points}, and then
// {"cases": the number of strings}.

#include "pr/intl_collator.h"
#include "pr/print.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/utf8.h"

#include "tools/harness/harness.h"

using namespace harness;
using namespace pr;

namespace {

// Appends the code points that `hex` writes, in hexadecimal separated by spaces, as WTF-8, which holds the lone
// surrogates that some cases test.
void appendCodePoints(PrStringView hex, PrTextBuffer* out) {
    uint32_t value = 0;
    bool any = false;
    for (size_t i = 0; i <= hex.size; ++i) {
        char c = i < hex.size ? hex.data[i] : ' ';
        if (c == ' ') {
            if (any) {
                char bytes[kPrUtf8MaxBytes];
                prTextBufferAppend(out, PrStringView{bytes, prWtf8Encode(value, bytes)});
            }
            value = 0;
            any = false;
            continue;
        }
        value = value * 16 + uint32_t(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
        any = true;
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        printError("usage: intl_collation <part> <path>\n");
        return 2;
    }
    PrStringView part = argv[1];
    PrIntlCollatorOptions options = prIntlCollatorOptionsDefault();
    options.strength = PrIntlCollationStrength_Identical;
    if (part == "CollationTest_CLDR_NON_IGNORABLE") {
        options.alternate = PrIntlCollationAlternate_NonIgnorable;
    } else if (part == "CollationTest_CLDR_SHIFTED") {
        options.alternate = PrIntlCollationAlternate_Shifted;
    } else {
        printError("intl_collation: no part named {}\n", part);
        return 2;
    }
    PrTextBuffer file = {};
    if (!harnessReadFile(&file, argv[2])) {
        printError("intl_collation: cannot read {}\n", argv[2]);
        return 2;
    }
    PrIntlCollator* collator = prIntlCollatorCreate(prIntlLocaleFromId("und"), &options);
    PrTextBuffer previous = {};
    PrTextBuffer current = {};
    uint64_t cases = 0;
    PrStringView rest = prTextBufferView(&file);
    while (!rest.isEmpty()) {
        PrStringView line = {};
        prStringCutByte(rest, '\n', &line, &rest);
        PrStringView points = {};
        PrStringView comment = {};
        if (line.isEmpty() || line.data[0] == '#' || !prStringCutByte(line, ';', &points, &comment))
            continue;
        prTextBufferClear(&current);
        appendCodePoints(points, &current);
        if (cases > 0 && prIntlCollatorCompare(collator, prTextBufferView(&previous), prTextBufferView(&current)) > 0) {
            PrTextBuffer out = {};
            harnessAppendFormat(&out, "{\"case\":%llu,\"text\":", static_cast<unsigned long long>(cases));
            harnessWriteString(&out, points);
            prTextBufferAppendChar(&out, '}');
            harnessWriteLine(prTextBufferView(&out));
            prTextBufferReset(&out);
        }
        ++cases;
        prTextBufferClear(&previous);
        prTextBufferAppend(&previous, prTextBufferView(&current));
    }
    PrTextBuffer out = {};
    harnessAppendFormat(&out, "{\"cases\":%llu}", static_cast<unsigned long long>(cases));
    harnessWriteLine(prTextBufferView(&out));
    prTextBufferReset(&out);
    prTextBufferReset(&previous);
    prTextBufferReset(&current);
    prTextBufferReset(&file);
    prIntlCollatorDestroy(collator);
    return 0;
}

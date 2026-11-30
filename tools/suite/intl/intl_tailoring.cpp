// The words of a collation as ICU sorts them, which tools/suite/intl/tailorings.py writes and drives.
//
// `intl_tailoring <part> <path>` reads the file at `path`: a first line of the locale and the collation's type, and
// then a line of each word, its relation to the word before it, < or =, and its code points in hexadecimal separated by
// spaces. It compares each word with the one before it in the locale's collation of that type, with Intl.Collator's
// default options, and writes a line of JSON for each word whose relation differs, {"case": its index, "text": the
// relations and its code points}, and then {"cases": the number of words after the first}.

#include "pr/intl.h"
#include "pr/intl_collator.h"
#include "pr/locale_preferences.h"
#include "pr/print.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/utf8.h"

#include "tools/harness/harness.h"

using namespace harness;
using namespace pr;

namespace {

// Appends the code points that `hex` writes, in hexadecimal separated by spaces, as UTF-8.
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
        printError("usage: intl_tailoring <part> <path>\n");
        return 2;
    }
    PrTextBuffer file = {};
    if (!harnessReadFile(&file, argv[2])) {
        printError("intl_tailoring: cannot read {}\n", argv[2]);
        return 2;
    }
    PrStringView rest = prTextBufferView(&file);
    PrStringView header = {};
    prStringCutByte(rest, '\n', &header, &rest);
    PrStringView tag = {};
    PrStringView kind = {};
    prStringCutByte(header, ' ', &tag, &kind);
    PrIntlCollatorOptions options = prIntlCollatorOptionsDefault();
    if (kind == "search")
        options.collation = PrCollation_Search;
    else if (kind != "standard")
        options.collation = prCollationFromType(kind);
    PrIntlCollator* collator = prIntlCollatorCreate(prIntlLocaleFromId(tag), &options);
    PrTextBuffer previous = {};
    PrTextBuffer current = {};
    uint64_t cases = 0;
    for (uint64_t index = 0; !rest.isEmpty(); ++index) {
        PrStringView line = {};
        prStringCutByte(rest, '\n', &line, &rest);
        PrStringView relation = {};
        PrStringView points = {};
        if (!prStringCutByte(line, ' ', &relation, &points))
            continue;
        prTextBufferClear(&current);
        appendCodePoints(points, &current);
        if (index > 0) {
            int expected = relation == "=" ? 0 : -1;
            int got = prIntlCollatorCompare(collator, prTextBufferView(&previous), prTextBufferView(&current));
            if (got != expected) {
                PrTextBuffer out = {};
                harnessAppendFormat(&out, "{\"case\":%llu,\"text\":", static_cast<unsigned long long>(index - 1));
                PrTextBuffer detail = {};
                harnessAppendFormat(&detail, "ICU %s, lib/intl %s: ", expected == 0 ? "=" : "<",
                    got == 0 ? "=" : got < 0 ? "<" : ">");
                prTextBufferAppend(&detail, points);
                harnessWriteString(&out, prTextBufferView(&detail));
                prTextBufferAppendChar(&out, '}');
                harnessWriteLine(prTextBufferView(&out));
                prTextBufferReset(&out);
                prTextBufferReset(&detail);
            }
            ++cases;
        }
        PrTextBuffer swap = previous;
        previous = current;
        current = swap;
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

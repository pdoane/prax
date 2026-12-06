// Lists formatted for a locale, from each locale's list patterns (intl_list_data.h).

#include "pr/intl_list_format.h"

#include "pr/alloc.h"
#include "pr/locale.h"
#include "pr/locale_id.h"
#include "pr/memory.h"
#include "pr/string_ops.h"
#include "pr/unicode.h"
#include "pr/utf8.h"

#include "intl/src/intl.h"
#include "intl/src/intl_entry.h"
#include "intl/src/intl_list_data.h"

// A list format: its locale, its data locale, its language, which some joining words depend on, and its options.
struct PrIntlListFormat {
    PrIntlLocale locale;
    uint16_t data;
    PrLanguage language;
    PrIntlListFormatOptions options;
};

namespace pr_impl {
namespace {

// Returns the pattern of a part of the format's type and style.
PrStringView patternOf(const PrIntlListFormat& format, IntlListPart part) {
    uint32_t key = uint32_t(format.options.type) << 8 | uint32_t(format.options.style) << 4 | part;
    PrStringView pattern = intlLocaleText(kIntlListTable, format.data, key);
    return pattern.size > 0 ? pattern : PrStringView{"{0}, {1}"};
}

bool isLetter(char c, char lower) {
    return c == lower || c == lower - ('a' - 'A');
}

// Returns whether Spanish "y" is "e" before `next`: before the sound /i/, which a word of "i" or "hi" begins, but not
// one of "hia" or "hie", where the "i" is a glide.
bool spanishE(PrStringView next) {
    if (next.size > 0 && isLetter(next.data[0], 'i'))
        return true;
    return next.size >= 2 && isLetter(next.data[0], 'h') && isLetter(next.data[1], 'i') &&
        (next.size == 2 || !(isLetter(next.data[2], 'a') || isLetter(next.data[2], 'e')));
}

// Returns whether Spanish "o" is "u" before `next`: before the sound /o/, which a word of "o" or "ho" begins, and the
// numbers 8 and 11 that are read "ocho" and "once".
bool spanishU(PrStringView next) {
    if (next.size > 0 && (isLetter(next.data[0], 'o') || next.data[0] == '8'))
        return true;
    if (next.size >= 2 && isLetter(next.data[0], 'h') && isLetter(next.data[1], 'o'))
        return true;
    return prStringStartsWith(next, "11") && (next.size == 2 || next.data[2] == ' ');
}

// Appends the text of a pattern between its items, in the form that the item after it calls for: Spanish "y" and "o"
// before the sounds that they would run into, and Hebrew "ו", which a word that is not Hebrew follows after a hyphen.
void appendJoining(const PrIntlListFormat& format, PrStringView text, PrStringView next, PrIntlFormatted* out) {
    if (format.language == PrLanguage_Es && (text == " y " || text == " o ")) {
        bool change = text == " y " ? spanishE(next) : spanishU(next);
        if (change) {
            prIntlFormattedAppend(out, PrIntlPartKind_Literal, text == " y " ? " e " : " u ");
            return;
        }
    }
    if (format.language == PrLanguage_He && prStringEndsWith(text, "ו") && next.size > 0) {
        uint32_t first = 0;
        prWtf8Decode(next, 0, &first);
        if (prUnicodeScript(first) != PrScript_Hebr) {
            prIntlFormattedAppend(out, PrIntlPartKind_Literal, text);
            prIntlFormattedAppend(out, PrIntlPartKind_Literal, "-");
            return;
        }
    }
    prIntlFormattedAppend(out, PrIntlPartKind_Literal, text);
}

// Marks a pattern appended to its end.
constexpr size_t kPatternDone = SIZE_MAX;

// Appends the pattern that joins item `first` to the rest, from `at` on (ECMA-402 #sec-createpartsfromlist): its {0} is
// the item, and its {1} the rest. The last two items are joined by the end pattern, or, in a list of two, by the
// pattern of two, whose text between them takes the form that the last item calls for. When the rest is more than one
// item, stops at its {1} and returns where the pattern resumes once the rest is appended; otherwise returns
// kPatternDone.
size_t appendPattern(const PrIntlListFormat& format, const PrStringView* items, uint32_t count, uint32_t first,
        size_t at, PrIntlFormatted* out) {
    bool last = first + 2 == count;
    IntlListPart part = IntlListPart_Middle;
    if (count == 2)
        part = IntlListPart_Two;
    else if (last)
        part = IntlListPart_End;
    else if (first == 0)
        part = IntlListPart_Start;
    PrStringView pattern = patternOf(format, part);
    while (at < pattern.size) {
        size_t open = prStringFind(prStringSlice(pattern, at, pattern.size - at), "{");
        size_t placeholder = at + open;
        bool found = placeholder + 2 < pattern.size && pattern.data[placeholder + 2] == '}' &&
            (pattern.data[placeholder + 1] == '0' || pattern.data[placeholder + 1] == '1');
        size_t end = found ? placeholder : pattern.size;
        PrStringView text = prStringSlice(pattern, at, end - at);
        if (text.size > 0) {
            // Text before the last item joins it; any other is literal.
            bool beforeLast = found && pattern.data[placeholder + 1] == '1' && last;
            if (beforeLast)
                appendJoining(format, text, items[count - 1], out);
            else
                prIntlFormattedAppend(out, PrIntlPartKind_Literal, text);
        }
        if (!found)
            break;
        if (pattern.data[placeholder + 1] == '0')
            prIntlFormattedAppend(out, PrIntlPartKind_Element, items[first]);
        else if (last)
            prIntlFormattedAppend(out, PrIntlPartKind_Element, items[first + 1]);
        else
            return placeholder + 3;
        at = placeholder + 3;
    }
    return kPatternDone;
}

// Appends a list of two or more items. Each pattern nests the rest of the list in its {1}: the patterns are appended up
// to their {1} from the first item on, then the text after it from the innermost out. A loop, not recursion, since the
// depth is the list's length.
void appendList(const PrIntlListFormat& format, const PrStringView* items, uint32_t count, PrIntlFormatted* out) {
    size_t* resume = allocZeroedArray<size_t>(count - 1);
    uint32_t depth = 0;
    while (depth < count - 1) {
        resume[depth] = appendPattern(format, items, count, depth, 0, out);
        ++depth;
        if (resume[depth - 1] == kPatternDone)
            break;
    }
    // A {1} after the first in a pattern stands for nothing.
    while (depth > 0) {
        --depth;
        if (resume[depth] != kPatternDone)
            appendPattern(format, items, count, depth, resume[depth], out);
    }
    prMemoryFree(resume);
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

PrIntlListFormat* prIntlListFormatCreate(PrIntlLocale locale, const PrIntlListFormatOptions* options) {
    PrIntlListFormat* format = allocZeroed<PrIntlListFormat>();
    format->locale = locale;
    format->data = intlDataLocale(locale);
    if (locale != kPrIntlLocaleMissing)
        format->language = prLocaleLanguage(prLocaleFromId(prIntlLocaleTag(locale)));
    format->options = *options;
    return format;
}

void prIntlListFormatDestroy(PrIntlListFormat* PR_NULLABLE format) {
    prMemoryFree(format);
}

PrIntlLocale prIntlListFormatLocale(const PrIntlListFormat* format) {
    return format->locale;
}

const PrIntlListFormatOptions* prIntlListFormatOptions(const PrIntlListFormat* format) {
    return &format->options;
}

void prIntlListFormatAppend(const PrIntlListFormat* format, const PrStringView* PR_NULLABLE items, uint32_t count,
        PrIntlFormatted* out) {
    if (count == 0 || items == nullptr)
        return;
    if (count == 1) {
        prIntlFormattedAppend(out, PrIntlPartKind_Element, items[0]);
        return;
    }
    appendList(*format, items, count, out);
}

#include "pr/text_unit.h"

#include "pr/unicode.h"
#include "pr/unicode_grapheme.h"
#include "pr/utf8.h"

namespace pr_impl {

namespace {

// Returns the script whose runs make one word: UAX #29 ends a word at each Han and Hiragana character, and a reader
// selecting Japanese or Chinese expects the run. A dictionary could divide these runs further. Returns zero for others.
PrScript runScript(PrStringView text, uint32_t at) {
    uint32_t codePoint = 0;
    prWtf8Decode(text, at, &codePoint);
    PrScript script = prUnicodeScript(codePoint);
    return script == PrScript_Hani || script == PrScript_Hira ? script : PrScript(0);
}

// Returns where the word segment that starts at the boundary `at` ends, with runs of one script taken whole.
uint32_t segmentEnd(PrStringView text, uint32_t at) {
    PrScript run = runScript(text, at);
    uint32_t end = uint32_t(prUnicodeWordNext(text, at));
    while (run != PrScript(0) && end < text.size && runScript(text, end) == run)
        end = uint32_t(prUnicodeWordNext(text, end));
    return end;
}

// Returns true if the segment that starts at `at` is a word: it holds a letter, a number or a mark rather than spaces
// or punctuation alone.
bool isWord(PrStringView text, uint32_t at) {
    uint32_t codePoint = 0;
    prWtf8Decode(text, at, &codePoint);
    switch (prUnicodeGeneralCategory(codePoint)) {
        case PrUnicodeGeneralCategory_UppercaseLetter:
        case PrUnicodeGeneralCategory_LowercaseLetter:
        case PrUnicodeGeneralCategory_TitlecaseLetter:
        case PrUnicodeGeneralCategory_ModifierLetter:
        case PrUnicodeGeneralCategory_OtherLetter:
        case PrUnicodeGeneralCategory_DecimalNumber:
        case PrUnicodeGeneralCategory_LetterNumber:
        case PrUnicodeGeneralCategory_OtherNumber:
        case PrUnicodeGeneralCategory_ConnectorPunctuation: return true;
        default: return false;
    }
}

uint32_t clamped(PrStringView text, uint32_t at) {
    return at < text.size ? at : uint32_t(text.size);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

uint32_t prTextCodePointStart(PrStringView text, uint32_t at) {
    at = clamped(text, at);
    while (at > 0 && at < text.size && (uint8_t(text.data[at]) & 0xc0) == 0x80)
        --at;
    return at;
}

uint32_t prTextParagraphStart(PrStringView text, uint32_t at) {
    at = clamped(text, at);
    while (at > 0 && text.data[at - 1] != '\n')
        --at;
    return at;
}

uint32_t prTextParagraphEnd(PrStringView text, uint32_t at) {
    at = clamped(text, at);
    while (at < text.size && text.data[at] != '\n')
        ++at;
    return at;
}

uint32_t prTextClusterAfter(PrStringView text, uint32_t at) {
    if (at >= text.size)
        return uint32_t(text.size);
    // Clusters never cross a line feed, so the clusters of a paragraph are found from its start.
    uint32_t b = prTextParagraphStart(text, at);
    while (b <= at)
        b = uint32_t(prUnicodeGraphemeNext(text, b));
    return b;
}

uint32_t prTextClusterBefore(PrStringView text, uint32_t at) {
    at = clamped(text, at);
    if (at == 0)
        return 0;
    uint32_t start = prTextParagraphStart(text, at);
    if (start == at)
        return at - 1;
    uint32_t b = start;
    for (;;) {
        uint32_t next = uint32_t(prUnicodeGraphemeNext(text, b));
        if (next >= at)
            return b;
        b = next;
    }
}

uint32_t prTextWordAfter(PrStringView text, uint32_t at) {
    at = clamped(text, at);
    uint32_t b = prTextParagraphStart(text, at);
    while (b < text.size) {
        uint32_t end = segmentEnd(text, b);
        if (end > at && isWord(text, b))
            return end;
        b = end;
    }
    return uint32_t(text.size);
}

uint32_t prTextWordBefore(PrStringView text, uint32_t at) {
    at = clamped(text, at);
    for (;;) {
        uint32_t paragraph = prTextParagraphStart(text, at);
        uint32_t found = at;
        for (uint32_t b = paragraph; b < at; b = segmentEnd(text, b)) {
            if (isWord(text, b))
                found = b;
        }
        if (found != at)
            return found;
        if (paragraph == 0)
            return 0;
        at = paragraph - 1;
    }
}

void prTextUnitAround(PrStringView text, uint32_t at, PrTextUnit unit, uint32_t* low, uint32_t* high) {
    at = clamped(text, at);
    switch (unit) {
        case PrTextUnit_Word: {
            // At the end of a paragraph, the unit is the segment before the position.
            uint32_t paragraph = prTextParagraphStart(text, at);
            uint32_t end = prTextParagraphEnd(text, at);
            uint32_t within = at == end && at > paragraph ? at - 1 : at;
            uint32_t lo = paragraph;
            uint32_t hi = paragraph;
            while (hi < end) {
                lo = hi;
                hi = segmentEnd(text, lo);
                if (hi > within)
                    break;
            }
            *low = lo;
            *high = hi < end ? hi : end;
            return;
        }
        case PrTextUnit_Line:
        case PrTextUnit_Paragraph:
            *low = prTextParagraphStart(text, at);
            *high = prTextParagraphEnd(text, at);
            return;
        case PrTextUnit_All:
            *low = 0;
            *high = uint32_t(text.size);
            return;
        default:
            *low = at;
            *high = at;
            return;
    }
}


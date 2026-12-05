// ECMAScript's regular expressions: their grammar with Annex B's outside Unicode mode, and the semantics that
// backtracking gives them, over UTF-16 text.

#include "pr/regex.h"
#include "pr/string.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace pr;

namespace {

// The text of each group of the first match from code unit 0, joined by `|`, with `-` for a group that did not take
// part, or "none" if there is no match, or the status if the pattern does not compile. The text and the pattern are
// ASCII, or WTF-8 for the pattern.
String exec(PrStringView pattern, PrStringView flags, PrStringView text, uint32_t start = 0, bool sticky = false) {
    PrRegexOptions options = {.syntax = PrRegexSyntax_EcmaScript};
    for (size_t i = 0; i < flags.size; ++i) {
        switch (flags.data[i]) {
            case 'i':
                options.flags |= PrRegexFlag_IgnoreCase;
                break;
            case 'm':
                options.flags |= PrRegexFlag_Multiline;
                break;
            case 's':
                options.flags |= PrRegexFlag_DotAll;
                break;
            case 'u':
                options.flags |= PrRegexFlag_Unicode;
                break;
            case 'v':
                options.flags |= PrRegexFlag_UnicodeSets;
                break;
            default:
                break;
        }
    }
    PrRegex* regex = nullptr;
    PrStatus status = prRegexCreate(pattern, &options, &regex);
    if (status != PrStatus_Ok)
        return String(status == PrStatus_Syntax ? "syntax" : "error");
    PrRegexGroup groups[16];
    PrRegexSearchOptions search = {.start = start, .anchored = sticky};
    PrRegexOutcome outcome = prRegexSearchFrom(regex, text, &search, groups, 16);
    String out;
    if (outcome != PrRegexOutcome_Match) {
        out = "none";
    } else {
        for (uint32_t g = 0; g < prRegexGroupCount(regex) && g < 16; ++g) {
            if (g != 0)
                out.append("|");
            if (groups[g].start == kPrRegexGroupNone)
                out.append("-");
            else
                out.append(PrStringView{text.data + groups[g].start, groups[g].end - groups[g].start});
        }
    }
    prRegexRelease(regex);
    return out;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an ECMAScript pattern prefers as backtracking does, and resets its groups on each repetition") {
    CHECK(exec("a|ab", "", "abc") == "a");
    CHECK(exec("((a)|b)+", "", "ab") == "ab|b|-");
    CHECK(exec("(z)((a+)?(b+)?(c))*", "", "zaacbbbcac") == "zaacbbbcac|z|ac|a|-|c");
    CHECK(exec("(a*)*", "", "b") == "|-");
    CHECK(exec("(a*)+", "", "b") == "|");
    CHECK(exec("(?:a?)*?b", "", "aab") == "aab");
    CHECK(exec("a{2,3}?", "", "aaaa") == "aa");
    CHECK(exec("x*y+$", "", "xxyyz") == "none");
}

TEST_CASE("backreferences, named groups and lookaround") {
    CHECK(exec("(a)\\1", "", "aa") == "aa|a");
    CHECK(exec("\\1(a)", "", "a") == "a|a");
    CHECK(exec("(?<x>b)\\k<x>", "", "abb") == "bb|b");
    CHECK(exec("(.*?)a(?!(a+)b\\2c)\\2(.*)", "", "baaabaac") == "baaabaac|ba|-|abaac");
    CHECK(exec("(?=(a+))a*b\\1", "", "baaabac") == "aba|a");
    CHECK(exec("(?<=\\$)\\d+", "", "cost $42") == "42");
    CHECK(exec("(?<!\\$)\\b\\d+", "", "$4 5") == "5");
    CHECK(exec("(?<=(\\d+)(\\d+))$", "", "1053") == "|1|053");
    CHECK(exec("(?<=\\1(a))b", "", "aab") == "b|a");
}

TEST_CASE("flags: case, lines, dot, and a sticky start") {
    CHECK(exec("ABC", "i", "xabcx") == "abc");
    CHECK(exec("[a-c]+", "i", "xABCx") == "ABC");
    CHECK(exec("^b$", "", "a\nb") == "none");
    CHECK(exec("^b$", "m", "a\nb\nc") == "b");
    CHECK(exec("a.c", "", "a\nc") == "none");
    CHECK(exec("a.c", "s", "a\nc") == "a\nc");
    CHECK(exec("b", "", "abab", 2) == "b");
    CHECK(exec("b", "", "abab", 2, true) == "none");
    CHECK(exec("\\w+", "", "  hi there") == "hi");
    CHECK(exec("\\s+", "", "a \t b") == " \t ");
}

TEST_CASE("text is UTF-16 code units outside Unicode mode, and code points in it") {
    // U+1F600 is the pair D83D DE00, and the four bytes F0 9F 98 80. Offset 2 lies between its halves.
    const char* face = "\xf0\x9f\x98\x80";
    CHECK(exec("^.$", "", face) == "none");
    CHECK(exec("^..$", "", face) == face);
    CHECK(exec("^.$", "u", face) == face);
    CHECK(exec("\\ud83d", "", face) == "\xf0\x9f");
    CHECK(exec("\\ude00$", "", face) == "\x98\x80");
    CHECK(exec("\\ude00", "", face, 2, true) == "\x98\x80");
    CHECK(exec("(?<=\\ud83d)\\ude00", "", face) == "\x98\x80");
    CHECK(exec("\\ud83d", "u", face) == "none");
    CHECK(exec("\\u{1f600}", "u", face) == face);
    CHECK(exec("(.)\\1", "", "\xc3\xa9\xc3\xa9") == "\xc3\xa9\xc3\xa9|\xc3\xa9");
    CHECK(exec("[^a]", "", "a\xed\xa0\xbd") == "\xed\xa0\xbd");
}

TEST_CASE("Annex B reads loosely outside Unicode mode, and Unicode mode is strict") {
    CHECK(exec("a{", "", "a{") == "a{");
    CHECK(exec("]", "", "]") == "]");
    CHECK(exec("\\c", "", "\\c") == "\\c");
    CHECK(exec("[\\d-z]+", "", "1-z") == "1-z");
    CHECK(exec("\\8", "", "8") == "8");
    CHECK(exec("\\101", "", "A") == "A");
    CHECK(exec("\\q", "", "q") == "q");
    CHECK(exec("a{", "u", "a{") == "syntax");
    CHECK(exec("\\q", "u", "q") == "syntax");
    CHECK(exec("\\1", "u", "") == "syntax");
    CHECK(exec("(?<a>x)(?<a>y)", "", "xy") == "syntax");
    CHECK(exec("a**", "", "a") == "syntax");
    CHECK(exec("(?<=a)+", "", "a") == "syntax");
    CHECK(exec("[]", "", "a") == "none");
    CHECK(exec("[^]", "", "a") == "a");
}

TEST_CASE("Unicode mode's property escapes name the code points of a property, a category or a script") {
    CHECK(exec("\\p{L}+", "u", "12ab\xc3\xa9\xce\xb1;") == "ab\xc3\xa9\xce\xb1");
    CHECK(exec("\\P{L}+", "u", "ab12;c") == "12;");
    CHECK(exec("[\\p{Nd}\\p{Script=Greek}]+", "u", "x1\xce\xb1" "2y") == "1\xce\xb1" "2");
    CHECK(exec("[^\\p{ASCII}]", "u", "ab\xc3\xa9") == "\xc3\xa9");
    CHECK(exec("\\p{General_Category=Lu}", "u", "abC") == "C");
    CHECK(exec("\\p{Lu}", "ui", "abc") == "a");
    CHECK(exec("\\p{scx=Grek}", "u", "a\xc2\xb7") == "\xc2\xb7");
    // A name matches exactly, a binary property takes no value, and a property cannot end a range.
    CHECK(exec("\\p{letter}", "u", "a") == "syntax");
    CHECK(exec("\\p{ASCII=Yes}", "u", "a") == "syntax");
    CHECK(exec("\\p{Script}", "u", "a") == "syntax");
    CHECK(exec("\\p{gc=}", "u", "a") == "syntax");
    CHECK(exec("\\pL", "u", "a") == "syntax");
    CHECK(exec("[a-\\p{L}]", "u", "a") == "syntax");
    // Outside Unicode mode, \p is the letter p.
    CHECK(exec("\\p{L}", "", "p{L}") == "p{L}");
}

TEST_CASE("a modifier group sets or clears i, m and s for its contents alone") {
    CHECK(exec("a(?i:b)c", "", "aBc") == "aBc");
    CHECK(exec("a(?i:b)c", "", "aBC") == "none");
    CHECK(exec("(?-i:a)b", "i", "aB") == "aB");
    CHECK(exec("(?-i:a)b", "i", "AB") == "none");
    CHECK(exec("(?s:.).", "", "\n\n") == "none");
    CHECK(exec("(?s:.)", "", "\n") == "\n");
    CHECK(exec("(?m:^b)", "", "a\nb") == "b");
    CHECK(exec("(?i-s:[a-c].)", "s", "B\n") == "none");
    CHECK(exec("(?i:\\1)(a)", "", "a") == "a|a");
    // A flag may appear once, only i, m and s may, and a lone minus names none.
    CHECK(exec("(?ii:a)", "", "a") == "syntax");
    CHECK(exec("(?i-i:a)", "", "a") == "syntax");
    CHECK(exec("(?-:a)", "", "a") == "syntax");
    CHECK(exec("(?g:a)", "", "a") == "syntax");
    CHECK(exec("(?i)a", "", "a") == "syntax");
}

TEST_CASE("alternatives may repeat a group's name, and a named backreference reads the group that took part") {
    CHECK(exec("(?<y>\\d{4})-\\d\\d|\\d\\d-(?<y>\\d{4})", "", "12-2024") == "12-2024|-|2024");
    CHECK(exec("(?:(?<a>x)|(?<a>y))\\k<a>", "", "yy") == "yy|-|y");
    CHECK(exec("(?:(?<a>x)|(?<a>y))\\k<a>", "", "yx") == "none");
    CHECK(exec("(?<a>x)(?<a>y)", "", "xy") == "syntax");
    CHECK(exec("(?<a>x)|(?:(?<a>y)|z)(?<a>w)", "", "zw") == "syntax");
    CHECK(exec("(?<a>x)|((?<a>y)|(?<a>z))", "", "z") == "z|-|z|-|z");
}

TEST_CASE("the v flag's classes nest, intersect and subtract, and hold strings, which match longest first") {
    CHECK(exec("[[a-z]--[aeiou]]+", "v", "aabcde") == "bcd");
    CHECK(exec("[\\p{L}&&\\p{ASCII}]+", "v", "\xc3\xa9" "ab\xc3\xa9") == "ab");
    CHECK(exec("[[abc][xyz]]+", "v", "-axz-") == "axz");
    CHECK(exec("[^[a-y]]", "v", "abz") == "z");
    CHECK(exec("[\\q{abc|ab|x}]", "v", "abcd") == "abc");
    CHECK(exec("[\\q{abc|ab|x}]c", "v", "abc") == "abc");
    CHECK(exec("^[\\q{}a]$", "v", "") == "");
    CHECK(exec("[\\p{RGI_Emoji_Flag_Sequence}]", "v", "x\xf0\x9f\x87\xa7\xf0\x9f\x87\xaa") ==
        "\xf0\x9f\x87\xa7\xf0\x9f\x87\xaa");
    // Without regard to case, each operand is folded before the sets combine.
    CHECK(exec("[\\p{Lu}--[a]]", "vi", "A") == "none");
    CHECK(exec("[\\p{Lu}--[a]]", "vi", "B") == "B");
    CHECK(exec("\\P{Lu}", "vi", "A") == "none");
    CHECK(exec("\\P{Lu}", "ui", "A") == "A");
    // A complement may hold no strings, operators do not mix, and punctuators that the syntax keeps must be escaped.
    CHECK(exec("[^\\q{ab}]", "v", "a") == "syntax");
    CHECK(exec("\\P{RGI_Emoji}", "v", "a") == "syntax");
    CHECK(exec("[a&&b--c]", "v", "a") == "syntax");
    CHECK(exec("[a-z&&b]", "v", "a") == "syntax");
    CHECK(exec("[(]", "v", "(") == "syntax");
    CHECK(exec("[a!!]", "v", "a") == "syntax");
    CHECK(exec("[\\!\\(]+", "v", "!(") == "!(");
    CHECK(exec("\\p{RGI_Emoji}", "u", "a") == "syntax");
}

TEST_CASE("a search passes over the positions where no match can start, and finds what the full search would") {
    CHECK(exec("\\bfo+", "", "a foo") == "foo");
    CHECK(exec("(?<=a)b", "", "bab") == "b");
    CHECK(exec("(?=b)\\w+", "", "abc") == "bc");
    CHECK(exec("(a|)b", "", "xb") == "b|");
    CHECK(exec("x{0}y", "", "ay") == "y");
    CHECK(exec("a*b", "", "cab") == "ab");
    CHECK(exec("[^a]b", "", "abb") == "bb");
    CHECK(exec("(?:\\d+|[\xc3\xa9])z", "u", "a\xc3\xa9z") == "\xc3\xa9z");
    CHECK(exec("B", "i", "ab") == "b");
    CHECK(exec("q", "", "abc") == "none");
    CHECK(exec("a?", "", "b") == "");
    CHECK(exec("c", "", "abc", 1, true) == "none");
}

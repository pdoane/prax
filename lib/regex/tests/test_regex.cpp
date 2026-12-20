// Regular expressions: their syntax, their preference among matches, their groups, and their limits.

#include "pr/array.h"
#include "pr/regex.h"
#include "pr/string.h"

#include "tools/harness/test.h"

extern "C" int prTestRegexCApi(void);

namespace pr_impl {

using namespace pr;

namespace {

// A compiled pattern, which a test expects to compile.
struct Compiled {
    PrRegex* regex = nullptr;

    explicit Compiled(PrStringView pattern, PrRegexFlags flags = 0) {
        PrRegexOptions options = {.syntax = PrRegexSyntax_Re2, .flags = flags};
        REQUIRE_MESSAGE(prRegexCreate(pattern, &options, &regex) == PrStatus_Ok, pattern);
    }
    ~Compiled() { prRegexRelease(regex); }

    bool search(PrStringView text) const { return prRegexSearch(regex, text, nullptr, 0); }
    bool match(PrStringView text) const { return prRegexMatch(regex, text, nullptr, 0); }

    // The groups of the first match of a search, or none.
    Array<PrRegexGroup> groups(PrStringView text) const {
        Array<PrRegexGroup> out(prRegexGroupCount(regex));
        if (!prRegexSearch(regex, text, out.data(), out.count()))
            out.clear();
        return out;
    }

    PrRegexGroup range(PrStringView text) const {
        Array<PrRegexGroup> found = groups(text);
        return found.isEmpty() ? PrRegexGroup{kPrRegexGroupNone, kPrRegexGroupNone} : found[0];
    }
};

PrStatus statusOf(PrStringView pattern, const PrRegexOptions* PR_NULLABLE options = nullptr) {
    PrRegex* regex = nullptr;
    PrStatus status = prRegexCreate(pattern, options, &regex);
    CHECK((status == PrStatus_Ok) == (regex != nullptr));
    prRegexRelease(regex);
    return status;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public header compiles as C") {
    CHECK(prTestRegexCApi() == 0);
}

TEST_CASE("a literal matches part of a text, and the whole of one") {
    Compiled re("abc");
    CHECK(re.search("abc"));
    CHECK(re.search("xxabcyy"));
    CHECK_FALSE(re.search("ab"));
    CHECK_FALSE(re.search("abd"));
    CHECK(re.match("abc"));
    CHECK_FALSE(re.match("abcd"));
    CHECK_FALSE(re.match("xabc"));
    Compiled empty("");
    CHECK(empty.search(""));
    CHECK(empty.search("anything"));
    CHECK(empty.match(""));
    CHECK_FALSE(empty.match("x"));
    CHECK(Compiled("ab").range("xxabxxab").start == 2);
    CHECK(Compiled("ab").range("xxabxxab").end == 4);
}

TEST_CASE("a dot matches any code point but a line feed") {
    Compiled re("a.c");
    CHECK(re.match("abc"));
    CHECK(re.match("a_c"));
    CHECK_FALSE(re.match("ac"));
    CHECK_FALSE(Compiled("a.b").search("a\nb"));
    // A code point of two bytes is one step.
    PrRegexGroup r = Compiled("a.b").range("a\xc3\xa9" "b");
    CHECK(r.start == 0);
    CHECK(r.end == 4);
}

TEST_CASE("classes take ranges, their negation, Perl classes, and a literal dash") {
    Compiled lower("[a-z]+");
    CHECK(lower.match("hello"));
    CHECK_FALSE(lower.match("Hello"));
    CHECK(lower.range("12abc34").start == 2);
    CHECK(lower.range("12abc34").end == 5);
    Compiled notDigit("[^0-9]");
    CHECK(notDigit.match("a"));
    CHECK_FALSE(notDigit.match("5"));
    CHECK(notDigit.match("\n"));
    Compiled identifier("[A-Za-z_][A-Za-z0-9_]*");
    CHECK(identifier.match("foo_bar9"));
    CHECK_FALSE(identifier.match("9foo"));
    CHECK(Compiled("[a-]").match("-"));
    CHECK(Compiled("[-a]").match("-"));
    CHECK_FALSE(Compiled("[a-]").match("b"));
    CHECK(Compiled("[\\d.]+").match("3.14"));
    CHECK_FALSE(Compiled("[\\d.]+").match("3,14"));
    CHECK(Compiled("[^\\d]").match("x"));
    CHECK_FALSE(Compiled("[^\\d]").match("7"));
    CHECK(Compiled("[]a]").match("]"));
    // A range of code points past ASCII.
    CHECK(Compiled("^[\xce\xb1-\xcf\x89]+$").match("\xce\xbb\xce\xbf\xce\xb3\xce\xbf\xcf\x82"));
}

TEST_CASE("alternatives and groups") {
    Compiled re("cat|dog|bird");
    CHECK(re.search("I have a dog"));
    CHECK(re.search("the bird flew"));
    CHECK_FALSE(re.search("a fish swims"));
    CHECK(Compiled("^(ab|a)b$").match("abb"));
    CHECK(Compiled("^(ab|a)b$").match("ab"));
    Compiled plain("(?:ab)+");
    CHECK(prRegexGroupCount(plain.regex) == 1);
    CHECK(plain.match("ababab"));
    CHECK_FALSE(plain.match("aba"));
    CHECK(Compiled("^(arguments|module|console|window|document)$").match("console"));
}

TEST_CASE("anchors match at the ends of the text") {
    CHECK(Compiled("^abc").search("abcdef"));
    CHECK_FALSE(Compiled("^abc").search("xabc"));
    CHECK(Compiled("abc$").search("xxabc"));
    CHECK_FALSE(Compiled("abc$").search("abcx"));
    CHECK_FALSE(Compiled("^abc$").search("abcd"));
}

TEST_CASE("quantifiers prefer more, or fewer when they ask") {
    CHECK(Compiled("ab*c").match("ac"));
    CHECK(Compiled("ab*c").match("abbbbc"));
    CHECK_FALSE(Compiled("ab+c").match("ac"));
    CHECK(Compiled("ab+c").match("abbc"));
    CHECK(Compiled("ab?c").match("ac"));
    CHECK_FALSE(Compiled("ab?c").match("abbc"));
    CHECK(Compiled("a.*c").range("axcyc").end == 5);
    CHECK(Compiled("a.*?c").range("axcyc").end == 3);
    PrRegexGroup run = Compiled("a+").range("baaa");
    CHECK(run.start == 1);
    CHECK(run.end == 4);
}

TEST_CASE("counted repetition, and a brace that begins no interval") {
    CHECK(Compiled("a{3}").match("aaa"));
    CHECK_FALSE(Compiled("a{3}").match("aa"));
    CHECK_FALSE(Compiled("a{3}").match("aaaa"));
    CHECK_FALSE(Compiled("a{2,}").match("a"));
    CHECK(Compiled("a{2,}").match("aaaaaa"));
    Compiled range("a{2,4}");
    CHECK_FALSE(range.match("a"));
    CHECK(range.match("aaaa"));
    CHECK_FALSE(range.match("aaaaa"));
    CHECK(range.range("aaaaa").end == 4);
    CHECK(Compiled("a{x}").match("a{x}"));
}

TEST_CASE("Perl classes and escapes") {
    CHECK(Compiled("\\d+").range("abc123def").start == 3);
    CHECK(Compiled("\\d+").range("abc123def").end == 6);
    CHECK(Compiled("\\D+").match("abc"));
    CHECK_FALSE(Compiled("\\D+").match("a1c"));
    CHECK(Compiled("\\w+").match("foo_Bar123"));
    CHECK_FALSE(Compiled("\\w+").match("foo bar"));
    CHECK(Compiled("\\W").match(" "));
    CHECK(Compiled("\\s+").match(" \t\n"));
    CHECK_FALSE(Compiled("\\S+").match("a b"));
    CHECK(Compiled("a\\.c").match("a.c"));
    CHECK_FALSE(Compiled("a\\.c").match("axc"));
    CHECK(Compiled("\\(\\)").match("()"));
    CHECK(Compiled("a\\\\b").match("a\\b"));
    CHECK(Compiled("a\\tb\\nc").match("a\tb\nc"));
}

TEST_CASE("groups record what they matched, and a group that took no part is none") {
    Array<PrRegexGroup> g = Compiled("(a)(b)(c)").groups("zzabc");
    REQUIRE(g.count() == 4);
    CHECK(g[0].start == 2);
    CHECK(g[0].end == 5);
    CHECK(g[1].start == 2);
    CHECK(g[3].start == 4);
    g = Compiled("(a)(b)?(c)").groups("ac");
    REQUIRE(g.count() == 4);
    CHECK(g[2].start == kPrRegexGroupNone);
    CHECK(g[3].start == 1);
    // A repeated group records its last repetition.
    g = Compiled("(ab)+").groups("abab");
    CHECK(g[1].start == 2);
    CHECK(g[1].end == 4);
    g = Compiled("((a+)(b+))").groups("aaabb");
    CHECK(g[2].end == 3);
    CHECK(g[3].start == 3);
}

TEST_CASE("patterns that do not parse, and patterns past the limits, fail") {
    const char* const patterns[] = {"a(b", "a)b", "[abc", "*", "a**", "a{2,1}", "\\q", "[z-a]", "a\\"};
    for (const char* pattern : patterns)
        CHECK_MESSAGE(statusOf(pattern) == PrStatus_Syntax, pattern);
    CHECK(statusOf("a{1001}") == PrStatus_Limit);
    String nested;
    nested.append(300, '(').append(300, ')');
    CHECK(statusOf(nested) == PrStatus_Limit);
    CHECK(statusOf("((a{1000}){1000}){2}") == PrStatus_Limit);
}

TEST_CASE("long patterns and texts compile and match without deep recursion") {
    String literal;
    literal.append(200000, 'a');
    Compiled long_(literal);
    CHECK(long_.match(literal));
    String alternatives = "x0";
    for (uint32_t i = 1; i < 20000; ++i)
        formatTo(alternatives, "|x{}", i);
    Compiled many(alternatives);
    CHECK(many.match("x19999"));
    CHECK_FALSE(many.match("x20000"));
    String text;
    text.append(1u << 20, 'b');
    CHECK(Compiled("b*$").search(text));
    CHECK(Compiled("(?:b?){500}b{500}").match(String().append(500, 'b')));
}

// RE2's own tests of its parser (re2/testing/parse_test.cc) follow, with the syntax that they reach.

TEST_CASE("the patterns that RE2's parser rejects do not compile") {
    // re2/testing/parse_test.cc's badtests, but those past the limits of repetition, which follow.
    const char* const syntax[] = {
        "(", ")", "(a", "(a|b|", "(a|b", "[a-z", "([a-z)", "\xff", "[\xff]", "[\\\xff]", "\\\xff",
        "(?P<name>a", "(?P<name>", "(?P<name", "(?P<x y>a)", "(?P<>a)",
        "(?<name>a", "(?<name>", "(?<name", "(?<x y>a)", "(?<>a)",
        "[a-Z]", "(?i)[a-Z]", "\\Q\\E*",
    };
    for (const char* pattern : syntax)
        CHECK_MESSAGE(statusOf(pattern) == PrStatus_Syntax, pattern);
    const char* const limit[] = {
        "x{1001}", "a{100000}", "a{100000,}", "((((((((((x{2}){2}){2}){2}){2}){2}){2}){2}){2}){2})", "(((x{7}){11}){13})",
    };
    for (const char* pattern : limit)
        CHECK_MESSAGE(statusOf(pattern) == PrStatus_Limit, pattern);
    // Its only_posix: a repetition of a repetition, which Perl's syntax does not take.
    const char* const posix[] = {"a++", "a**", "a?*", "a+*", "a{1}*"};
    for (const char* pattern : posix)
        CHECK_MESSAGE(statusOf(pattern) == PrStatus_Syntax, pattern);
    // Its only_perl, which RE2's syntax takes.
    const char* const perl[] = {
        "[a-b-c]", "\\Qabc\\E", "\\Q*+?{[\\E", "\\Q\\\\E", "\\Q\\\\\\E", "\\Q\\\\\\\\E",
        "\\Q\\\\\\\\\\E", "(?:a)", "(?P<name>a)", "(?<name>a)",
    };
    for (const char* pattern : perl)
        CHECK_MESSAGE(statusOf(pattern) == PrStatus_Ok, pattern);
    // What RE2 does not have (re2/#magic): lookaround, backreferences and \C, and flags and names that it does not.
    const char* const others[] = {
        "(?<=foo).*", "(?<!foo).*", "(?=a)", "(?!a)", "(a)\\1", "\\8", "(?P=name)", "(?P>name)", "\\C",
        "(?x)a", "(?i-)a", "(?--i)a", "(?", "(?i", "(?P<n>a)(?P<n>b)", "(?<n>a)(?P<n>b)",
        "\\x{110000}", "\\x{}", "\\x{41", "\\xG0", "\\x4", "\\p{Foo}", "\\pX", "\\p{Grek}", "\\p{Cn}", "\\p{",
        "[[:foo:]]", "\\\xc3\xa9", "[\\b]", "[\\Q]", "\\Z",
    };
    for (const char* pattern : others)
        CHECK_MESSAGE(statusOf(pattern) == PrStatus_Syntax, pattern);
}

TEST_CASE("flags set within their group, or during theirs, and a dash clears them") {
    CHECK(Compiled("(?i)abc").match("aBC"));
    CHECK(Compiled("(?i:a)b").match("Ab"));
    CHECK_FALSE(Compiled("(?i:a)b").match("AB"));
    // A flag set alone lasts to the end of its group, past its alternatives.
    CHECK(Compiled("a(?i)b|c").match("C"));
    CHECK_FALSE(Compiled("(a(?i)b)c").match("aBC"));
    CHECK(Compiled("(?i)a(?-i)b").match("Ab"));
    CHECK_FALSE(Compiled("(?i)a(?-i)b").match("AB"));
    CHECK(Compiled("(?im-s:^.$)").search("x\nY"));
    CHECK(Compiled("(?)a(?:)").match("a"));
    // The options set the flags the pattern starts with, which it may clear.
    CHECK(Compiled("abc", PrRegexFlag_IgnoreCase).match("ABC"));
    CHECK_FALSE(Compiled("(?-i)abc", PrRegexFlag_IgnoreCase).match("ABC"));
    // U swaps which way a repetition prefers.
    CHECK(Compiled("(?U)a+").range("aaa").end == 1);
    CHECK(Compiled("(?U)a+?").range("aaa").end == 3);
    CHECK(Compiled("(?U)a{1,3}").range("aaa").end == 1);
}

TEST_CASE("without regard to case, code points compare by simple case folding") {
    // The Kelvin sign and the long s fold to k and s.
    CHECK(Compiled("(?i)k").match("\xe2\x84\xaa"));
    CHECK(Compiled("(?i)\xe2\x84\xaa").match("K"));
    CHECK(Compiled("(?i)\xc5\xbf").match("S"));
    CHECK(Compiled("(?i)[a-z]+").match("Hello\xe2\x84\xaa"));
    CHECK_FALSE(Compiled("(?i)[^k]").match("\xe2\x84\xaa"));
    CHECK_FALSE(Compiled("(?i)[^k]").match("K"));
    CHECK(Compiled("(?i)\xce\xa3").match("\xcf\x82"));
    CHECK(Compiled("(?i)\\x{3a3}").match("\xcf\x83"));
    CHECK(Compiled("(?i)\\w").match("\xe2\x84\xaa"));
    CHECK_FALSE(Compiled("(?i)\\W").match("\xe2\x84\xaa"));
    CHECK(Compiled("(?i)\\p{Lu}").match("a"));
    CHECK(Compiled("(?i)[[:upper:]]").match("a"));
    CHECK_FALSE(Compiled("[[:upper:]]").match("a"));
}

TEST_CASE("^ and $ match at the ends of lines with the m flag, and . matches a line feed with the s flag") {
    CHECK_FALSE(Compiled("^b$").search("a\nb\nc"));
    PrRegexGroup line = Compiled("(?m)^b$").range("a\nb\nc");
    CHECK(line.start == 2);
    CHECK(line.end == 3);
    CHECK(Compiled("^b$", PrRegexFlag_Multiline).search("a\nb\nc"));
    // $ is at the end of the text alone, as \z is, and not before a line feed that ends it.
    CHECK_FALSE(Compiled("a$").search("a\n"));
    CHECK(Compiled("(?m)a$").search("a\n"));
    CHECK_FALSE(Compiled("(?m)\\Ab").search("a\nb"));
    CHECK_FALSE(Compiled("(?m)a\\z").search("a\nb"));
    CHECK_FALSE(Compiled("a.b").search("a\nb"));
    CHECK(Compiled("(?s)a.b").search("a\nb"));
    CHECK(Compiled("a.b", PrRegexFlag_DotAll).search("a\nb"));
}

TEST_CASE("\\b and \\B are where an ASCII word character is on one side alone, and where not") {
    PrRegexGroup word = Compiled("\\bfoo\\b").range("a foo b");
    CHECK(word.start == 2);
    CHECK(word.end == 5);
    CHECK_FALSE(Compiled("\\bfoo\\b").search("afoo"));
    CHECK(Compiled("\\Boo\\b").search("foo"));
    CHECK(Compiled("\\b").range("  x").start == 2);
    CHECK_FALSE(Compiled("\\b").search(" "));
    CHECK(Compiled("\\B").search(""));
    // A letter past ASCII is no word character.
    CHECK(Compiled("\\bx").search("\xc3\xa9x"));
}

TEST_CASE("escapes of control characters, codes, punctuation and quoted text") {
    CHECK(Compiled("\\a\\f\\t\\n\\r\\v").match("\a\f\t\n\r\v"));
    CHECK(Compiled("\\101\\0\\00\\1010").match(PrStringView{"A\0\0A0", 5}));
    CHECK(Compiled("\\x41\\x{42}\\x{1F600}").match("AB\xf0\x9f\x98\x80"));
    CHECK(Compiled("[\\x{1F600}-\\x{1F64F}]").match("\xf0\x9f\x98\x8a"));
    CHECK(Compiled("\\_\\ \\~\\#").match("_ ~#"));
    CHECK(Compiled("\\Q.*+?\\E").match(".*+?"));
    CHECK_FALSE(Compiled("\\Q.*\\E").match("ab"));
    // A repetition after \Q...\E repeats its last code point, and one without \E runs to the end.
    CHECK(Compiled("\\Qab\\E*").match("abbb"));
    CHECK_FALSE(Compiled("\\Qab\\E*").match("abab"));
    CHECK(Compiled("a\\Q(b").match("a(b"));
}

TEST_CASE("ASCII classes, and Unicode's by General_Category and by script") {
    CHECK(Compiled("[[:alpha:]]+").match("abcXYZ"));
    CHECK_FALSE(Compiled("[[:alpha:]]").match("\xc3\xa9"));
    CHECK(Compiled("[[:^digit:]]+").match("abc"));
    CHECK_FALSE(Compiled("[[:^digit:]]").match("5"));
    CHECK(Compiled("[^[:space:]]").match("x"));
    CHECK(Compiled("[[:punct:][:digit:]]+").match("1!2@"));
    // A `[` that no `:]` follows is a member.
    CHECK(Compiled("[[:a]+").match(":[a"));
    CHECK(Compiled("\\pL+").match("abc\xc3\xa9\xce\xbb"));
    CHECK(Compiled("\\p{L}").match("\xc3\xa9"));
    CHECK_FALSE(Compiled("\\PL").match("\xc3\xa9"));
    CHECK(Compiled("\\p{Greek}+").match("\xce\xbb\xce\xbf"));
    CHECK_FALSE(Compiled("\\p{Greek}").match("a"));
    CHECK(Compiled("\\p{^Greek}").match("a"));
    CHECK(Compiled("\\P{^Greek}").match("\xce\xbb"));
    CHECK(Compiled("[\\p{Greek}\\d]+").match("\xce\xbb" "7"));
    CHECK(Compiled("[^\\p{Greek}]").match("a"));
    CHECK(Compiled("\\p{Any}").match("\xf4\x8f\xbf\xbf"));
    CHECK(Compiled("\\pN\\p{Nd}").match("\xc2\xbd" "5"));
    // C is the categories of Other that Unicode assigns, without the code points that it does not.
    CHECK(Compiled("\\pC").match("\x01"));
    CHECK_FALSE(Compiled("\\pC").match("\xcd\xb8"));
}

TEST_CASE("named groups give their names, and other groups none") {
    Compiled re("(?P<year>\\d+)-(\\d+)-(?<day>\\d+)");
    REQUIRE(prRegexGroupCount(re.regex) == 4);
    CHECK(prRegexGroupName(re.regex, 0).data == nullptr);
    CHECK(prRegexGroupName(re.regex, 1) == "year");
    CHECK(prRegexGroupName(re.regex, 2).data == nullptr);
    CHECK(prRegexGroupName(re.regex, 3) == "day");
    CHECK(prRegexGroupName(re.regex, 4).data == nullptr);
    Array<PrRegexGroup> g = re.groups("on 2024-05-17");
    REQUIRE(g.count() == 4);
    CHECK(g[3].start == 11);
    // A name may hold any word character, as Unicode's letters, marks, digits and connectors are.
    Compiled unicode("(?P<\xe4\xb8\xad\xe6\x96\x87>a)");
    CHECK(prRegexGroupName(unicode.regex, 1) == "\xe4\xb8\xad\xe6\x96\x87");
}

TEST_CASE("a repetition of what can match empty prefers to end on an iteration that matched empty") {
    PrRegexGroup r = Compiled("(?:|a)*").range("aaa");
    CHECK(r.start == 0);
    CHECK(r.end == 0);
    CHECK(Compiled("(?:a|)*").range("aaa").end == 3);
    CHECK(Compiled("(?:(?:a*?)*)").range("aa").end == 0);
    CHECK(Compiled("(?:|a)*").match("aaa"));
}

TEST_CASE("a flag that does not apply to the syntax is not allowed") {
    PrRegexOptions re2 = {.syntax = PrRegexSyntax_Re2, .flags = PrRegexFlag_Unicode};
    CHECK(statusOf("a", &re2) == PrStatus_NotAllowed);
    re2.flags = PrRegexFlag_UnicodeSets;
    CHECK(statusOf("a", &re2) == PrStatus_NotAllowed);
}

TEST_CASE("a search from an offset reads the text before it as what precedes the match") {
    Compiled re("\\bfoo");
    PrRegexSearchOptions options = {.start = 1};
    CHECK(prRegexSearchFrom(re.regex, "xfoo foo", &options, nullptr, 0) == PrRegexOutcome_Match);
    PrRegexGroup group = {};
    prRegexSearchFrom(re.regex, "xfoo foo", &options, &group, 1);
    CHECK(group.start == 5);
    Compiled start("^foo");
    CHECK(prRegexSearchFrom(start.regex, "xfoo", &options, nullptr, 0) == PrRegexOutcome_NoMatch);
    Compiled line("(?m)^foo");
    options.start = 2;
    CHECK(prRegexSearchFrom(line.regex, "x\nfoo", &options, nullptr, 0) == PrRegexOutcome_Match);
}

TEST_CASE("a counted repetition chooses among its matches as RE2 simplifies it") {
    // x{2,} is x then x+, which ends on an iteration that matched empty before one that goes on.
    Array<PrRegexGroup> g = Compiled("(a|){2,}").groups("aa");
    REQUIRE(g.count() == 2);
    CHECK(g[0].end == 2);
    CHECK(g[1].start == 1);
    CHECK(g[1].end == 2);
    g = Compiled("(a?){2,}").groups("aa");
    CHECK(g[1].start == 1);
    // x{1,3} nests its optional copies, as x(x(x)?)?.
    CHECK(Compiled("(a|b){1,3}").range("abab").end == 3);
}

TEST_CASE("a count with a leading zero begins no interval") {
    CHECK(Compiled("a{01}").match("a{01}"));
    CHECK_FALSE(Compiled("a{01}").match("a"));
    CHECK(Compiled("a{1,02}").match("a{1,02}"));
    CHECK(Compiled("a{0}b").match("b"));
}

TEST_CASE("repetitions that empty items separate squash, and repetitions nest no deeper than groups may") {
    String chained = "a";
    for (uint32_t i = 0; i < 200000; ++i)
        chained.append(i % 2 == 0 ? "(?)*" : "\\Q\\E+");
    Compiled squashed(chained);
    CHECK(squashed.match("aaa"));
    CHECK(squashed.match(""));
    String counted = "a";
    for (uint32_t i = 0; i < 300; ++i)
        counted.append("(?){1}");
    CHECK(statusOf(counted) == PrStatus_Limit);
}

TEST_CASE("a Unicode class names a script that Scripts.txt lists") {
    CHECK(statusOf("\\p{Unknown}") == PrStatus_Syntax);
    CHECK(statusOf("\\p{Katakana_Or_Hiragana}") == PrStatus_Syntax);
    CHECK(statusOf("\\p{Katakana}") == PrStatus_Ok);
}

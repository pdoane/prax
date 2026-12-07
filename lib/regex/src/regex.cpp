// RE2's regular expressions: a parser to a tree of nodes, a compiler of the tree to the steps of a program, and a
// simulation that runs every thread of the program at once over the text, in the order of the pattern's preference.
//
// re2 - https://github.com/google/re2/wiki/Syntax

#include "pr/regex.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/hash.h"
#include "pr/hash_index.h"
#include "pr/raw_array.h"
#include "pr/text_buffer.h"
#include "pr/unicode.h"
#include "pr/unicode_property.h"
#include "pr/utf8.h"

#include "regex/src/regex_ecma.h"
#include "regex/src/regex_range.h"
#include "regex/src/regex_text.h"

namespace pr_impl {

namespace {

// What a step of a program does.
enum {
    Op_Rune,                        // takes the code point `rune`
    Op_Any,                         // takes any code point
    Op_AnyNotLine,                  // takes any code point but a line feed
    Op_Class,                       // takes a code point of the class `x`
    Op_Match,
    Op_Jump,                        // goes on at `x`
    Op_Split,                       // goes on at `x`, which it prefers, and at `y`
    Op_Save,                        // records the offset in slot `x`
    Op_Assert,                      // goes on only where the empty string `x` is
};
typedef uint8_t Op;

// The empty strings that a pattern asserts (re2/#empty-strings), as bits, so that a matcher finds those at an offset at
// once.
enum {
    Assert_BeginText = 1 << 0,       // \A, and ^ without the m flag
    Assert_EndText = 1 << 1,         // \z, and $ without the m flag
    Assert_BeginLine = 1 << 2,       // ^ with the m flag: at the start of the text or after a line feed
    Assert_EndLine = 1 << 3,         // $ with the m flag: at the end of the text or before a line feed
    Assert_WordBoundary = 1 << 4,    // \b
    Assert_NotWordBoundary = 1 << 5, // \B
};
typedef uint8_t Assert;

struct Step {
    Op op;
    uint32_t rune;
    uint32_t x;
    uint32_t y;
};

// A class: a run of the program's ranges, in order and apart, and the ASCII code points that they hold, by bit.
struct RuneClass {
    uint32_t first;
    uint32_t count;
    uint64_t ascii[2];
};

// What a pattern compiles to.
struct Program {
    RawArray<Step> steps;
    RawArray<RegexRange> ranges;
    RawArray<RuneClass> classes;
    RawArray<PrRawString> names;    // each group's name, or the null string
    uint32_t groups;                // with group 0
};

// The most that a repetition counts, and that the counts of repetitions nested in each other multiply to, the deepest
// that groups and repetitions nest, and the most steps of a program.
constexpr int32_t kMaxRepeat = 1000;
constexpr uint32_t kMaxDepth = 256;
constexpr uint32_t kMaxSteps = 1u << 20;

// An offset of a slot that no step has recorded.
constexpr uint32_t kSlotNone = 0xffffffffu;

// A named class: its name and its ranges.
struct NamedClass {
    const char* name;
    RegexRange ranges[4];
    uint32_t count;
};

// The ASCII classes (re2/#ascii-character-classes).
constexpr NamedClass kAsciiClasses[] = {
    {"alnum", {{'0', '9'}, {'A', 'Z'}, {'a', 'z'}}, 3},
    {"alpha", {{'A', 'Z'}, {'a', 'z'}}, 2},
    {"ascii", {{0x00, 0x7f}}, 1},
    {"blank", {{'\t', '\t'}, {' ', ' '}}, 2},
    {"cntrl", {{0x00, 0x1f}, {0x7f, 0x7f}}, 2},
    {"digit", {{'0', '9'}}, 1},
    {"graph", {{'!', '~'}}, 1},
    {"lower", {{'a', 'z'}}, 1},
    {"print", {{' ', '~'}}, 1},
    {"punct", {{'!', '/'}, {':', '@'}, {'[', '`'}, {'{', '~'}}, 4},
    {"space", {{'\t', '\r'}, {' ', ' '}}, 2},
    {"upper", {{'A', 'Z'}}, 1},
    {"word", {{'0', '9'}, {'A', 'Z'}, {'_', '_'}, {'a', 'z'}}, 4},
    {"xdigit", {{'0', '9'}, {'A', 'F'}, {'a', 'f'}}, 3},
};

// The Perl classes, by lowercase letter (re2/#perl-character-classes-all-ascii-only).
constexpr NamedClass kPerlClasses[] = {
    {"d", {{'0', '9'}}, 1},
    {"s", {{'\t', '\n'}, {'\f', '\r'}, {' ', ' '}}, 3},
    {"w", {{'0', '9'}, {'A', 'Z'}, {'_', '_'}, {'a', 'z'}}, 4},
};

// The General_Category values that a Unicode class names (re2/#unicode-character-class-names--general-category), but C,
// which is its values that Unicode assigns.
constexpr const char* kCategories[] = {
    "Cc", "Cf", "Co", "Cs", "L", "Ll", "Lm", "Lo", "Lt", "Lu", "M", "Mc", "Me", "Mn", "N", "Nd", "Nl", "No",
    "P", "Pc", "Pd", "Pe", "Pf", "Pi", "Po", "Ps", "S", "Sc", "Sk", "Sm", "So", "Z", "Zl", "Zp", "Zs",
};

// The General_Category values of C, as RE2 reads it.
constexpr const char* kOtherCategories[] = {"Cc", "Cf", "Co", "Cs"};

bool isPerlClass(char c) {
    return c == 'd' || c == 'D' || c == 'w' || c == 'W' || c == 's' || c == 'S';
}

bool isOctalDigit(char c) {
    return c >= '0' && c <= '7';
}

bool isAsciiWord(uint32_t c) {
    return c < 0x80 && (prAsciiIsLetter(char(c)) || prAsciiIsDigit(char(c)) || c == '_');
}

// Whether a group's name may hold `c`: a word character, as RE2 reads one (re2/#grouping).
bool isNameRune(uint32_t c) {
    if (c < 0x80)
        return isAsciiWord(c);
    switch (prUnicodeGeneralCategory(c)) {
        case PrUnicodeGeneralCategory_UppercaseLetter:
        case PrUnicodeGeneralCategory_LowercaseLetter:
        case PrUnicodeGeneralCategory_TitlecaseLetter:
        case PrUnicodeGeneralCategory_ModifierLetter:
        case PrUnicodeGeneralCategory_OtherLetter:
        case PrUnicodeGeneralCategory_LetterNumber:
        case PrUnicodeGeneralCategory_NonspacingMark:
        case PrUnicodeGeneralCategory_SpacingMark:
        case PrUnicodeGeneralCategory_DecimalNumber:
        case PrUnicodeGeneralCategory_ConnectorPunctuation: return true;
        default: return false;
    }
}

// Appends the ranges of a property's set.
void appendProperty(RawArray<RegexRange>* out, PrUnicodePropertySet set) {
    uint32_t count = prUnicodePropertyRanges(set, nullptr, 0);
    uint32_t first = out->count;
    out->resize(first + count);
    // A range of the property's is a range of the class's: the layouts agree.
    static_assert(sizeof(PrUnicodeRange) == sizeof(RegexRange));
    prUnicodePropertyRanges(set, reinterpret_cast<PrUnicodeRange*>(out->data + first), count);
}

// Appends the ranges of a General_Category value.
void appendCategory(RawArray<RegexRange>* out, PrStringView name) {
    PrUnicodePropertySet set = 0;
    bool found = prUnicodePropertyFind("General_Category", name, &set);
    PR_ASSERT(found);
    appendProperty(out, set);
}

// The pattern's flags (re2/#flags).
enum {
    Flag_FoldCase = 1 << 0,         // i
    Flag_MultiLine = 1 << 1,        // m
    Flag_DotAll = 1 << 2,           // s
    Flag_Ungreedy = 1 << 3,         // U
};
typedef uint8_t Flags;

// What a node of the tree is.
enum {
    NodeKind_Empty,
    NodeKind_Rune,
    NodeKind_Any,
    NodeKind_AnyNotLine,
    NodeKind_Class,
    NodeKind_Assert,                    // the empty string `assertion`
    NodeKind_Concat,                    // `a` then `b`
    NodeKind_Alternate,                 // `a` or `b`, preferring `a`
    NodeKind_Star,
    NodeKind_Plus,
    NodeKind_Quest,
    NodeKind_Repeat,                    // `a` from `minimum` to `maximum` times, or without bound for a maximum of -1
    NodeKind_Group,                     // `a`, recording what it matches as group `group`
};
typedef uint8_t NodeKind;

struct Node {
    NodeKind kind;
    bool greedy;
    bool nullable;                      // the node can match without taking a code point
    Assert assertion;
    uint32_t rune;
    uint32_t classIndex;
    uint32_t group;
    int32_t minimum;
    int32_t maximum;
    uint32_t weight;                    // what the counts of the repetitions nested in the node multiply to, at most
    uint32_t depth;                     // how deep the groups and repetitions in the node nest
    uint32_t a;
    uint32_t b;
};

// A parser by recursive descent, whose recursion follows the nesting of groups:
//
//   alternate := concat ('|' concat)*
//   concat    := (item | repetition | '(?' flags ')')*
//   item      := '(' group ')' | '[' class ']' | '.' | '^' | '$' | '\Q' literals '\E' | '\' escape | literal
//
// A repetition repeats the item before it in its concatenation, which no other repetition may have repeated. A class's
// ranges go into the program, and its node names the class.
struct Parser {
    PrStringView pattern;
    size_t at;
    uint32_t depth;
    Flags flags;
    Program* program;
    RawArray<Node> nodes;
    RawArray<uint32_t> items;           // the items of the concatenations being parsed, the innermost last
    RawArray<RegexRange> classRanges;   // the class being parsed
    RawArray<RegexRange> itemRanges;    // the element of the class being parsed
    HashIndex names;                    // the named groups, by the hash of the name
    PrStatus status;

    void fail(PrStatus failure) {
        if (status == PrStatus_Ok)
            status = failure;
    }

    bool ok() const { return status == PrStatus_Ok; }
    bool done() const { return at >= pattern.size; }
    char peek() const { return done() ? '\0' : pattern.data[at]; }
    char peekAt(size_t offset) const { return at + offset < pattern.size ? pattern.data[at + offset] : '\0'; }

    uint32_t decodeRune() {
        uint32_t rune = 0;
        at += prWtf8Decode(pattern, at, &rune);
        return rune;
    }

    uint32_t node(NodeKind kind) {
        bool nullable = kind == NodeKind_Empty || kind == NodeKind_Assert;
        nodes.push(Node{.kind = kind, .greedy = true, .nullable = nullable, .weight = 1});
        return nodes.count - 1;
    }

    uint32_t binary(NodeKind kind, uint32_t a, uint32_t b) {
        uint32_t n = node(kind);
        nodes.data[n].a = a;
        nodes.data[n].b = b;
        uint32_t weightA = nodes.data[a].weight;
        uint32_t weightB = nodes.data[b].weight;
        nodes.data[n].weight = weightA > weightB ? weightA : weightB;
        uint32_t depthA = nodes.data[a].depth;
        uint32_t depthB = nodes.data[b].depth;
        nodes.data[n].depth = depthA > depthB ? depthA : depthB;
        bool nullableA = nodes.data[a].nullable;
        bool nullableB = nodes.data[b].nullable;
        nodes.data[n].nullable = kind == NodeKind_Concat ? nullableA && nullableB : nullableA || nullableB;
        return n;
    }

    uint32_t assertion(Assert kind) {
        uint32_t n = node(NodeKind_Assert);
        nodes.data[n].assertion = kind;
        return n;
    }

    // Adds a class of `classRanges`, which are in order and apart, to the program, empties them, and returns its index.
    uint32_t addClass() {
        RuneClass c{.first = program->ranges.count, .count = classRanges.count};
        for (uint32_t i = 0; i < classRanges.count; ++i) {
            for (uint32_t r = classRanges.data[i].low; r <= classRanges.data[i].high && r < 0x80; ++r)
                c.ascii[r >> 6] |= uint64_t(1) << (r & 63);
        }
        program->ranges.append(classRanges.data, classRanges.count);
        program->classes.push(c);
        classRanges.clear();
        return program->classes.count - 1;
    }

    uint32_t classNode() {
        uint32_t index = addClass();
        uint32_t n = node(NodeKind_Class);
        nodes.data[n].classIndex = index;
        return n;
    }

    // Makes the node of a literal, which without regard to case is a class of the code points equal to it.
    uint32_t runeNode(uint32_t rune) {
        if ((flags & Flag_FoldCase) != 0 && prUnicodeCaseOrbitNext(rune) != rune) {
            classRanges.clear();
            itemRanges.push({rune, rune});
            addItem(false);
            regexRangesMerge(&classRanges);
            return classNode();
        }
        uint32_t n = node(NodeKind_Rune);
        nodes.data[n].rune = rune;
        return n;
    }

    // Adds the element of a class in `itemRanges` to the class in `classRanges` (re2/#character-class-elements):
    // without regard to case, with the code points equal to its own, and then its complement if `negated`.
    void addItem(bool negated) {
        regexRangesMerge(&itemRanges);
        if ((flags & Flag_FoldCase) != 0)
            regexRangesAddCaseOrbits(&itemRanges);
        if (negated)
            regexRangesComplement(&itemRanges);
        classRanges.append(itemRanges.data, itemRanges.count);
        itemRanges.clear();
    }

    // Adds the ranges of a named class to `itemRanges`.
    void addNamed(const NamedClass& named) {
        itemRanges.append(named.ranges, named.count);
    }

    // Parses the pattern.
    uint32_t parse() {
        if (prWtf8Validate(pattern) != pattern.size) {
            fail(PrStatus_Syntax);
            return node(NodeKind_Empty);
        }
        uint32_t root = parseAlternate();
        // What stops the outermost alternation before the end is a `)` that no `(` opened.
        if (ok() && !done())
            fail(PrStatus_Syntax);
        return root;
    }

    uint32_t parseAlternate() {
        uint32_t left = parseConcat();
        while (ok() && peek() == '|') {
            ++at;
            uint32_t right = parseConcat();
            left = binary(NodeKind_Alternate, left, right);
        }
        return left;
    }

    uint32_t parseConcat() {
        uint32_t base = items.count;
        bool repeated = false;
        while (ok() && !done() && peek() != '|' && peek() != ')') {
            if (parseRepeat(base, repeated)) {
                repeated = true;
                continue;
            }
            repeated = false;
            if (peek() == '\\' && peekAt(1) == 'Q') {
                parseQuoted();
            } else if (peek() == '(') {
                uint32_t group = 0;
                if (parseGroup(&group))
                    items.push(group);
            } else {
                items.push(parseAtom());
            }
        }
        uint32_t result = items.count == base ? node(NodeKind_Empty) : items.data[base];
        for (uint32_t i = base + 1; i < items.count; ++i)
            result = binary(NodeKind_Concat, result, items.data[i]);
        items.count = base;
        return result;
    }

    // Parses a repetition (re2/#repetitions) of the last item of the concatenation whose items start at `base`, if one
    // comes next. The item must be there, and not a repetition itself, as `repeated` says. Returns false, and moves
    // nothing, if no repetition comes next.
    bool parseRepeat(uint32_t base, bool repeated) {
        char c = peek();
        NodeKind kind = NodeKind_Repeat;
        int32_t minimum = 0;
        int32_t maximum = -1;
        if (c == '*' || c == '+' || c == '?') {
            kind = c == '*' ? NodeKind_Star : c == '+' ? NodeKind_Plus : NodeKind_Quest;
            ++at;
        } else if (c != '{' || !parseInterval(&minimum, &maximum)) {
            // A `{` that begins no interval is a literal.
            return false;
        }
        if (items.count == base || repeated) {
            fail(PrStatus_Syntax);
            return true;
        }
        bool greedy = peek() != '?';
        if (!greedy)
            ++at;
        if ((flags & Flag_Ungreedy) != 0)
            greedy = !greedy;
        uint32_t child = items.last();
        // A repetition of a star, a plus or a quest that prefers the same way, which an empty item such as `(?)` may
        // separate from it, is the one alone if they are the same, and otherwise a star, as RE2 squashes them.
        Node& last = nodes.data[child];
        bool simple = kind == NodeKind_Star || kind == NodeKind_Plus || kind == NodeKind_Quest;
        bool lastSimple = last.kind == NodeKind_Star || last.kind == NodeKind_Plus || last.kind == NodeKind_Quest;
        if (simple && lastSimple && last.greedy == greedy) {
            if (last.kind != kind) {
                last.kind = NodeKind_Star;
                last.nullable = true;
            }
            return true;
        }
        if (nodes.data[child].depth >= kMaxDepth) {
            fail(PrStatus_Limit);
            return true;
        }
        uint64_t weight = nodes.data[child].weight;
        if (kind == NodeKind_Repeat) {
            if (maximum != -1 && maximum < minimum) {
                fail(PrStatus_Syntax);
                return true;
            }
            // A repetition counts at most kMaxRepeat, and so do the repetitions nested in it, multiplied, unless it
            // counts none.
            int32_t count = maximum == -1 ? minimum : maximum;
            if (count != 0)
                weight *= uint64_t(count);
            if (minimum > kMaxRepeat || maximum > kMaxRepeat || weight > uint64_t(kMaxRepeat)) {
                fail(PrStatus_Limit);
                return true;
            }
        }
        uint32_t n = node(kind);
        nodes.data[n].a = child;
        nodes.data[n].greedy = greedy;
        nodes.data[n].minimum = minimum;
        nodes.data[n].maximum = maximum;
        nodes.data[n].weight = uint32_t(weight);
        nodes.data[n].depth = nodes.data[child].depth + 1;
        nodes.data[n].nullable = kind == NodeKind_Star || kind == NodeKind_Quest ||
            (kind == NodeKind_Repeat && minimum == 0) || nodes.data[child].nullable;
        items.last() = n;
        return true;
    }

    // Parses a count, which has no leading zero.
    bool parseDecimal(int32_t* out) {
        if (!prAsciiIsDigit(peek()) || (peek() == '0' && prAsciiIsDigit(peekAt(1))))
            return false;
        int32_t value = 0;
        while (prAsciiIsDigit(peek())) {
            value = value * 10 + (peek() - '0');
            value = value > kMaxRepeat ? kMaxRepeat + 1 : value;
            ++at;
        }
        *out = value;
        return true;
    }

    // Parses `{n}`, `{n,}` or `{n,m}`, with -1 for no upper bound. Leaves the position where it was if the text is no
    // interval.
    bool parseInterval(int32_t* minimum, int32_t* maximum) {
        size_t start = at;
        ++at;
        int32_t low = 0;
        if (parseDecimal(&low)) {
            if (peek() == '}') {
                ++at;
                *minimum = *maximum = low;
                return true;
            }
            if (peek() == ',') {
                ++at;
                int32_t high = 0;
                if (peek() == '}') {
                    ++at;
                    *minimum = low;
                    *maximum = -1;
                    return true;
                }
                if (parseDecimal(&high) && peek() == '}') {
                    ++at;
                    *minimum = low;
                    *maximum = high;
                    return true;
                }
            }
        }
        at = start;
        return false;
    }

    // Parses `\Q...\E` (re2/#escape-sequences): each code point up to `\E`, or to the end of the pattern, is an item
    // that matches itself.
    void parseQuoted() {
        at += 2;
        while (!done()) {
            if (peek() == '\\' && peekAt(1) == 'E') {
                at += 2;
                return;
            }
            items.push(runeNode(decodeRune()));
        }
    }

    // Parses a group (re2/#grouping) at its `(`, into `*out`. Returns false for a group that only sets flags, which
    // makes no item, and when the group does not parse.
    bool parseGroup(uint32_t* out) {
        uint8_t outer = flags;
        ++at;
        PrStringView name{};
        bool records = true;
        if (peek() == '?') {
            if (peekAt(1) == 'P' && peekAt(2) == '<') {
                at += 3;
                if (!parseName(&name))
                    return false;
            } else if (peekAt(1) == '<') {
                at += 2;
                if (!parseName(&name))
                    return false;
            } else {
                ++at;
                char end = parseFlags();
                if (end != ':')
                    return false;
                records = false;
            }
        }
        if (++depth > kMaxDepth) {
            fail(PrStatus_Limit);
            return false;
        }
        uint32_t group = 0;
        if (records) {
            group = program->groups++;
            program->names.push(name.data != nullptr ? prRawStringCopy(name) : prRawStringNull());
            if (name.data != nullptr)
                names.insert(hashOf(name), group);
        }
        uint32_t child = parseAlternate();
        --depth;
        flags = outer;
        if (!ok())
            return false;
        if (peek() != ')') {
            fail(PrStatus_Syntax);
            return false;
        }
        ++at;
        if (!records) {
            *out = child;
            return true;
        }
        uint32_t n = node(NodeKind_Group);
        nodes.data[n].a = child;
        nodes.data[n].group = group;
        nodes.data[n].weight = nodes.data[child].weight;
        nodes.data[n].depth = nodes.data[child].depth + 1;
        nodes.data[n].nullable = nodes.data[child].nullable;
        *out = n;
        return true;
    }

    static uint32_t hashOf(PrStringView name) {
        return uint32_t(prHashString(name, 0));
    }

    // Parses a group's name up to and past its `>`: one or more word characters, which no other group's name is.
    bool parseName(PrStringView* out) {
        size_t start = at;
        while (!done() && peek() != '>') {
            if (!isNameRune(decodeRune())) {
                fail(PrStatus_Syntax);
                return false;
            }
        }
        if (done() || at == start) {
            fail(PrStatus_Syntax);
            return false;
        }
        PrStringView name{pattern.data + start, at - start};
        ++at;
        const RawArray<PrRawString>& known = program->names;
        if (names.find(hashOf(name), [&](uint32_t g) { return prRawStringView(&known.data[g]) == name; }) !=
                kHashMissing) {
            fail(PrStatus_Syntax);
            return false;
        }
        *out = name;
        return true;
    }

    static Flags flagOf(char letter) {
        switch (letter) {
            case 'i': return Flag_FoldCase;
            case 'm': return Flag_MultiLine;
            case 's': return Flag_DotAll;
            case 'U': return Flag_Ungreedy;
            default: return 0;
        }
    }

    // Parses the flags of `(?flags)` or `(?flags:re)` after the `?` (re2/#flags), and past the `)` or `:` that ends
    // them, which it returns, or '\0' if they do not parse. Each letter sets its flag, or after `-`, clears it.
    char parseFlags() {
        Flags set = flags;
        bool clearing = false;
        bool letter = false;
        while (!done()) {
            char c = peek();
            ++at;
            Flags bit = flagOf(c);
            if (bit != 0) {
                set = clearing ? Flags(set & ~bit) : Flags(set | bit);
                letter = true;
                continue;
            }
            if (c == '-' && !clearing) {
                clearing = true;
                letter = false;
                continue;
            }
            // A `-` clears at least one flag.
            if ((c == ':' || c == ')') && (!clearing || letter)) {
                flags = set;
                return c;
            }
            break;
        }
        fail(PrStatus_Syntax);
        return '\0';
    }

    uint32_t parseAtom() {
        switch (peek()) {
            case '[': return parseClass();
            case '.': ++at; return node((flags & Flag_DotAll) != 0 ? NodeKind_Any : NodeKind_AnyNotLine);
            case '^': ++at; return assertion((flags & Flag_MultiLine) != 0 ? Assert_BeginLine : Assert_BeginText);
            case '$': ++at; return assertion((flags & Flag_MultiLine) != 0 ? Assert_EndLine : Assert_EndText);
            case '\\': return parseEscape();
            default: return runeNode(decodeRune());
        }
    }

    uint32_t parseEscape() {
        switch (peekAt(1)) {
            case 'A': at += 2; return assertion(Assert_BeginText);
            case 'z': at += 2; return assertion(Assert_EndText);
            case 'b': at += 2; return assertion(Assert_WordBoundary);
            case 'B': at += 2; return assertion(Assert_NotWordBoundary);
            default: break;
        }
        classRanges.clear();
        if (parseClassEscape()) {
            if (!ok())
                return node(NodeKind_Empty);
            regexRangesMerge(&classRanges);
            return classNode();
        }
        ++at;
        uint32_t rune = 0;
        if (!parseEscapedRune(&rune))
            return node(NodeKind_Empty);
        return runeNode(rune);
    }

    // Parses an escape at its backslash that names a class, a Perl class or a Unicode class, and adds the class to
    // `classRanges`. Returns false, and moves nothing, for an escape that names no class.
    bool parseClassEscape() {
        char c = peekAt(1);
        if (isPerlClass(c)) {
            at += 2;
            char lower = prAsciiLower(c);
            addNamed(kPerlClasses[lower == 'd' ? 0 : lower == 's' ? 1 : 2]);
            addItem(prAsciiIsUpper(c));
            return true;
        }
        if (c != 'p' && c != 'P')
            return false;
        at += 2;
        bool negated = c == 'P';
        PrStringView name{};
        if (peek() == '{') {
            size_t start = ++at;
            while (!done() && peek() != '}')
                ++at;
            if (done()) {
                fail(PrStatus_Syntax);
                return true;
            }
            name = PrStringView{pattern.data + start, at - start};
            ++at;
            if (name.size != 0 && name.data[0] == '^') {
                negated = !negated;
                name = PrStringView{name.data + 1, name.size - 1};
            }
        } else {
            if (done()) {
                fail(PrStatus_Syntax);
                return true;
            }
            size_t start = at;
            decodeRune();
            name = PrStringView{pattern.data + start, at - start};
        }
        if (!addUnicodeClass(name)) {
            fail(PrStatus_Syntax);
            return true;
        }
        addItem(negated);
        return true;
    }

    // Adds the code points of the Unicode class `name` to `itemRanges`: Any, a General_Category value
    // (re2/#unicode-character-class-names--general-category), or a script by its long name
    // (re2/#unicode-character-class-names--scripts). Returns false for a name of none.
    bool addUnicodeClass(PrStringView name) {
        if (name == "Any") {
            itemRanges.push({0, kPrUtf8MaxCodePoint});
            return true;
        }
        if (name == "C") {
            for (const char* category : kOtherCategories)
                appendCategory(&itemRanges, category);
            return true;
        }
        for (const char* category : kCategories) {
            if (name == category) {
                appendCategory(&itemRanges, name);
                return true;
            }
        }
        PrUnicodePropertySet set = 0;
        if (!prUnicodeScriptFind(name, &set))
            return false;
        appendProperty(&itemRanges, set);
        return true;
    }

    // Decodes an escape after its backslash that stands for one code point (re2/#escape-sequences): a control
    // character's, an octal or hexadecimal code, or an ASCII character that is not a letter or a digit.
    bool parseEscapedRune(uint32_t* out) {
        if (done()) {
            fail(PrStatus_Syntax);
            return false;
        }
        char c = peek();
        // A lone digit but 0 would be a backreference, which RE2 does not have.
        if (isOctalDigit(c) && (c == '0' || isOctalDigit(peekAt(1)))) {
            uint32_t value = 0;
            for (uint32_t i = 0; i < 3 && isOctalDigit(peek()); ++i, ++at)
                value = value * 8 + uint32_t(peek() - '0');
            *out = value;
            return true;
        }
        if (c == 'x') {
            ++at;
            return parseHex(out);
        }
        uint32_t control = 0;
        switch (c) {
            case 'a': control = 0x07; break;
            case 'f': control = 0x0c; break;
            case 't': control = 0x09; break;
            case 'n': control = 0x0a; break;
            case 'r': control = 0x0d; break;
            case 'v': control = 0x0b; break;
            default:
                if (uint8_t(c) >= 0x80 || prAsciiIsLetter(c) || prAsciiIsDigit(c)) {
                    fail(PrStatus_Syntax);
                    return false;
                }
                control = uint32_t(c);
                break;
        }
        ++at;
        *out = control;
        return true;
    }

    // Parses the code of `\x7F`, exactly two digits, or of `\x{10FFFF}`, one or more, after the `x`.
    bool parseHex(uint32_t* out) {
        uint32_t value = 0;
        if (peek() != '{') {
            if (!prAsciiIsHexDigit(peek()) || !prAsciiIsHexDigit(peekAt(1))) {
                fail(PrStatus_Syntax);
                return false;
            }
            *out = uint32_t(prAsciiHexValue(peek()) * 16 + prAsciiHexValue(peekAt(1)));
            at += 2;
            return true;
        }
        ++at;
        size_t start = at;
        while (prAsciiIsHexDigit(peek()) && value <= kPrUtf8MaxCodePoint) {
            value = value * 16 + uint32_t(prAsciiHexValue(peek()));
            ++at;
        }
        if (at == start || value > kPrUtf8MaxCodePoint || peek() != '}') {
            fail(PrStatus_Syntax);
            return false;
        }
        ++at;
        *out = value;
        return true;
    }

    // Parses a class (re2/#character-class-elements) at its `[`.
    uint32_t parseClass() {
        ++at;
        bool negated = peek() == '^';
        if (negated)
            ++at;
        classRanges.clear();
        // A `]` that comes first in a class is a member.
        for (bool first = true;; first = false) {
            if (done()) {
                fail(PrStatus_Syntax);
                return node(NodeKind_Empty);
            }
            if (peek() == ']' && !first) {
                ++at;
                break;
            }
            if ((peek() == '[' && peekAt(1) == ':' && parseAsciiClass()) || (peek() == '\\' && parseClassEscape())) {
                if (!ok())
                    return node(NodeKind_Empty);
                continue;
            }
            uint32_t low = 0;
            if (!parseClassRune(&low))
                return node(NodeKind_Empty);
            uint32_t high = low;
            // A `-` before the `]` is a member.
            if (peek() == '-' && at + 1 < pattern.size && peekAt(1) != ']') {
                ++at;
                if (!parseClassRune(&high))
                    return node(NodeKind_Empty);
                if (high < low) {
                    fail(PrStatus_Syntax);
                    return node(NodeKind_Empty);
                }
            }
            itemRanges.push({low, high});
            addItem(false);
        }
        regexRangesMerge(&classRanges);
        if (negated)
            regexRangesComplement(&classRanges);
        return classNode();
    }

    // Parses `[:name:]` or `[:^name:]` (re2/#named-character-classes-as-character-class-elements) into the class, at
    // its `[`. The name ends at the first `:]`. Returns false, and moves nothing, if no `:]` follows, which leaves the
    // `[` a member.
    bool parseAsciiClass() {
        size_t end = at + 2;
        while (end + 1 < pattern.size && !(pattern.data[end] == ':' && pattern.data[end + 1] == ']'))
            ++end;
        if (end + 1 >= pattern.size)
            return false;
        PrStringView name{pattern.data + at + 2, end - at - 2};
        at = end + 2;
        bool negated = name.size != 0 && name.data[0] == '^';
        if (negated)
            name = PrStringView{name.data + 1, name.size - 1};
        for (const NamedClass& named : kAsciiClasses) {
            if (name == named.name) {
                addNamed(named);
                addItem(negated);
                return true;
            }
        }
        fail(PrStatus_Syntax);
        return true;
    }

    bool parseClassRune(uint32_t* out) {
        if (peek() != '\\') {
            *out = decodeRune();
            return true;
        }
        ++at;
        return parseEscapedRune(out);
    }

    void reset() {
        nodes.reset();
        items.reset();
        classRanges.reset();
        itemRanges.reset();
        names.reset();
    }
};

// A compiler of the tree to steps, by the constructions of Thompson. Which way a split prefers is what makes a
// quantifier greedy or not. A run of concatenations or alternatives compiles in a loop, so that only the nesting of
// groups and quantifiers recurses.
struct Compiler {
    Program* program;
    const RawArray<Node>* nodes;
    RawArray<uint32_t> chain;
    PrStatus status;

    uint32_t here() const { return program->steps.count; }

    uint32_t emit(Step step) {
        if (program->steps.count >= kMaxSteps) {
            status = PrStatus_Limit;
            return here();
        }
        program->steps.push(step);
        return here() - 1;
    }

    void preferring(uint32_t split, uint32_t preferred, uint32_t other, bool greedy) {
        if (status != PrStatus_Ok)
            return;
        program->steps.data[split].x = greedy ? preferred : other;
        program->steps.data[split].y = greedy ? other : preferred;
    }

    void compile(uint32_t root) {
        emit(Step{.op = Op_Save, .x = 0});
        compileNode(root);
        emit(Step{.op = Op_Save, .x = 1});
        emit(Step{.op = Op_Match});
    }

    // Writes the operands of a left-leaning run of `kind` under `index` to `chain`, from `base`, in order.
    void flatten(uint32_t index, NodeKind kind, uint32_t base) {
        uint32_t at = index;
        while (nodes->data[at].kind == kind) {
            chain.push(nodes->data[at].b);
            at = nodes->data[at].a;
        }
        chain.push(at);
        for (uint32_t i = base, j = chain.count - 1; i < j; ++i, --j) {
            uint32_t swap = chain.data[i];
            chain.data[i] = chain.data[j];
            chain.data[j] = swap;
        }
    }

    void compileNode(uint32_t index) {
        if (status != PrStatus_Ok)
            return;
        Node n = nodes->data[index];
        switch (n.kind) {
            case NodeKind_Empty: break;
            case NodeKind_Rune: emit(Step{.op = Op_Rune, .rune = n.rune}); break;
            case NodeKind_Any: emit(Step{.op = Op_Any}); break;
            case NodeKind_AnyNotLine: emit(Step{.op = Op_AnyNotLine}); break;
            case NodeKind_Class: emit(Step{.op = Op_Class, .x = n.classIndex}); break;
            case NodeKind_Assert: emit(Step{.op = Op_Assert, .x = n.assertion}); break;
            case NodeKind_Concat: {
                uint32_t base = chain.count;
                flatten(index, NodeKind_Concat, base);
                for (uint32_t i = base; i < chain.count; ++i)
                    compileNode(chain.data[i]);
                chain.count = base;
                break;
            }
            case NodeKind_Alternate: {
                // Each alternative but the last splits to itself, preferred, and to the alternatives after it, and all
                // jump to the end.
                uint32_t base = chain.count;
                flatten(index, NodeKind_Alternate, base);
                uint32_t count = chain.count - base;
                uint32_t jumps = chain.count;
                for (uint32_t i = 0; i < count; ++i) {
                    uint32_t split = 0;
                    if (i + 1 < count)
                        split = emit(Step{.op = Op_Split, .x = here() + 1});
                    compileNode(chain.data[base + i]);
                    if (i + 1 < count) {
                        chain.push(emit(Step{.op = Op_Jump}));
                        if (status == PrStatus_Ok)
                            program->steps.data[split].y = here();
                    }
                }
                for (uint32_t j = jumps; status == PrStatus_Ok && j < chain.count; ++j)
                    program->steps.data[chain.data[j]].x = here();
                chain.count = base;
                break;
            }
            case NodeKind_Star: compileStar(n.a, n.greedy); break;
            case NodeKind_Plus: compilePlus(n.a, n.greedy); break;
            case NodeKind_Quest: compileQuest(n.a, n.greedy); break;
            case NodeKind_Repeat: compileRepeat(n); break;
            case NodeKind_Group:
                emit(Step{.op = Op_Save, .x = 2 * n.group});
                compileNode(n.a);
                emit(Step{.op = Op_Save, .x = 2 * n.group + 1});
                break;
            default: PR_ASSERT(false); break;
        }
    }

    void compilePlus(uint32_t child, bool greedy) {
        uint32_t enter = here();
        compileNode(child);
        uint32_t split = emit(Step{.op = Op_Split});
        preferring(split, enter, here(), greedy);
    }

    void compileStar(uint32_t child, bool greedy) {
        // A star of what can match empty is `(x+)?`, so that an iteration that matches empty goes on past the star
        // ahead of the iterations after it, as RE2 prefers, rather than back to a split that the thread has passed.
        if (nodes->data[child].nullable) {
            uint32_t split = emit(Step{.op = Op_Split});
            uint32_t enter = here();
            compilePlus(child, greedy);
            preferring(split, enter, here(), greedy);
            return;
        }
        uint32_t split = emit(Step{.op = Op_Split});
        uint32_t enter = here();
        compileNode(child);
        emit(Step{.op = Op_Jump, .x = split});
        preferring(split, enter, here(), greedy);
    }

    // Compiles a counted repetition as RE2 simplifies one, which decides the order of its threads: `x{n,}` is n - 1
    // copies and then `x+`, or `x*` for none, and `x{n,m}` is n copies and then the others nested, each optional, as
    // `xx(x(x)?)?` is for `x{2,4}`.
    void compileRepeat(const Node& n) {
        if (n.maximum == -1) {
            for (int32_t i = 1; i < n.minimum && status == PrStatus_Ok; ++i)
                compileNode(n.a);
            if (n.minimum == 0)
                compileStar(n.a, n.greedy);
            else
                compilePlus(n.a, n.greedy);
            return;
        }
        for (int32_t i = 0; i < n.minimum && status == PrStatus_Ok; ++i)
            compileNode(n.a);
        // Each optional copy splits to itself and to the end of them all.
        uint32_t base = chain.count;
        for (int32_t i = n.minimum; i < n.maximum && status == PrStatus_Ok; ++i) {
            chain.push(emit(Step{.op = Op_Split}));
            compileNode(n.a);
        }
        for (uint32_t i = base; i < chain.count; ++i)
            preferring(chain.data[i], chain.data[i] + 1, here(), n.greedy);
        chain.count = base;
    }

    void compileQuest(uint32_t child, bool greedy) {
        uint32_t split = emit(Step{.op = Op_Split});
        uint32_t enter = here();
        compileNode(child);
        preferring(split, enter, here(), greedy);
    }
};

// The threads at one offset of the text, in the order of preference, each with its slots, and the generation that last
// reached each step, so that a step takes one thread at an offset: the one that the pattern prefers.
struct Threads {
    RawArray<uint32_t> steps;
    RawArray<uint32_t> slots;          // `slotCount` for each thread, in turn
    RawArray<uint32_t> seen;           // by index of the program's steps
    uint32_t generation;
};

// An entry of the stack that follows the steps that take no code point: a step to visit, or a slot to restore once what
// follows a Save has been visited.
struct Visit {
    uint32_t step;
    uint32_t slot;                  // kSlotNone for a step to visit
    uint32_t value;
};

// A simulation of every thread of a program over a text at once, from `start`.
template <typename Text>
struct Matcher {
    const Program* program;
    const Text* text;
    uint32_t start;
    bool anchored;                  // the match starts at `start`
    bool whole;                     // the match ends at the end of the text
    uint32_t slotCount;
    Threads lists[2];
    RawArray<uint32_t> work;
    RawArray<uint32_t> best;
    RawArray<Visit> stack;
    bool matched;
    uint32_t assertedAt;            // the offset whose empty strings `asserted` holds, or kSlotNone
    uint8_t asserted;

    bool classTakes(uint32_t index, uint32_t rune) const {
        const RuneClass& c = program->classes.data[index];
        if (rune < 0x80)
            return ((c.ascii[rune >> 6] >> (rune & 63)) & 1) != 0;
        return regexRangesHold(program->ranges.data + c.first, c.count, rune);
    }

    bool isWord(uint32_t rune) const {
        return isAsciiWord(rune);
    }

    // The empty strings at `offset`, as Assert_ bits. The text before the start of a search is what they read there.
    uint8_t assertionsAt(uint32_t offset) {
        if (offset == assertedAt)
            return asserted;
        uint32_t size = text->size();
        uint32_t before = 0;
        uint32_t after = 0;
        bool hasBefore = offset > 0 && text->previous(offset, &before) != 0;
        bool hasAfter = offset < size && text->next(offset, &after) != 0;
        uint8_t out = 0;
        if (!hasBefore)
            out |= Assert_BeginText | Assert_BeginLine;
        else if (before == '\n')
            out |= Assert_BeginLine;
        if (!hasAfter)
            out |= Assert_EndText | Assert_EndLine;
        else if (after == '\n')
            out |= Assert_EndLine;
        bool boundary = (hasBefore && isWord(before)) != (hasAfter && isWord(after));
        out |= boundary ? Assert_WordBoundary : Assert_NotWordBoundary;
        assertedAt = offset;
        asserted = out;
        return out;
    }

    // Adds the threads that the steps from `first` reach at `offset` without taking a code point, with `slots`, in the
    // order of preference.
    void addThread(Threads& list, uint32_t first, uint32_t offset, uint32_t* slots) {
        stack.clear();
        stack.push(Visit{first, kSlotNone, 0});
        while (stack.count != 0) {
            Visit visit = stack.last();
            stack.pop();
            if (visit.slot != kSlotNone) {
                slots[visit.slot] = visit.value;
                continue;
            }
            uint32_t at = visit.step;
            if (list.seen.data[at] == list.generation)
                continue;
            list.seen.data[at] = list.generation;
            const Step& step = program->steps.data[at];
            switch (step.op) {
                case Op_Jump: stack.push(Visit{step.x, kSlotNone, 0}); break;
                case Op_Split:
                    // The preferred way is visited first, and the slots that it records are restored before the other.
                    stack.push(Visit{step.y, kSlotNone, 0});
                    stack.push(Visit{step.x, kSlotNone, 0});
                    break;
                case Op_Save:
                    stack.push(Visit{0, step.x, slots[step.x]});
                    slots[step.x] = offset;
                    stack.push(Visit{at + 1, kSlotNone, 0});
                    break;
                case Op_Assert:
                    if ((assertionsAt(offset) & step.x) != 0)
                        stack.push(Visit{at + 1, kSlotNone, 0});
                    break;
                default:
                    list.steps.push(at);
                    list.slots.append(slots, slotCount);
                    break;
            }
        }
    }

    void addFresh(Threads& list, uint32_t offset) {
        for (uint32_t i = 0; i < slotCount; ++i)
            work.data[i] = kSlotNone;
        addThread(list, 0, offset, work.data);
    }

    bool run() {
        uint32_t steps = program->steps.count;
        for (Threads& list : lists) {
            list.seen.resize(steps);
            for (uint32_t i = 0; i < steps; ++i)
                list.seen.data[i] = 0;
            list.generation = 0;
        }
        work.resize(slotCount);
        best.resize(slotCount);
        Threads* current = &lists[0];
        Threads* next = &lists[1];
        current->steps.clear();
        current->slots.clear();
        ++current->generation;
        addFresh(*current, start);
        uint32_t offset = start;
        uint32_t size = text->size();
        for (;;) {
            uint32_t rune = 0;
            uint32_t width = offset < size ? text->next(offset, &rune) : 0;
            uint32_t after = offset + width;
            next->steps.clear();
            next->slots.clear();
            ++next->generation;
            for (uint32_t i = 0; i < current->steps.count; ++i) {
                const uint32_t* slots = current->slots.data + i * slotCount;
                const Step& step = program->steps.data[current->steps.data[i]];
                bool takes = false;
                if (step.op == Op_Match) {
                    if (!whole || offset == size) {
                        for (uint32_t s = 0; s < slotCount; ++s)
                            best.data[s] = slots[s];
                        matched = true;
                        // The threads after this one are less preferred, so none of them can win.
                        break;
                    }
                } else if (offset < size) {
                    if (step.op == Op_Rune)
                        takes = rune == step.rune;
                    else if (step.op == Op_Any)
                        takes = true;
                    else if (step.op == Op_AnyNotLine)
                        takes = rune != '\n';
                    else if (step.op == Op_Class)
                        takes = classTakes(step.x, rune);
                }
                if (takes) {
                    for (uint32_t s = 0; s < slotCount; ++s)
                        work.data[s] = slots[s];
                    addThread(*next, current->steps.data[i] + 1, after, work.data);
                }
            }
            // A search may start at any offset, as the least preferred thread, until a match is found.
            if (!anchored && !matched && offset < size)
                addFresh(*next, after);
            Threads* swap = current;
            current = next;
            next = swap;
            if (offset >= size || (current->steps.count == 0 && (matched || anchored)))
                break;
            offset = after;
        }
        return matched;
    }
};

// Runs `program` over `text`, and writes the groups of a match to `out`.
template <typename Text>
bool matchProgram(const Program* program, const Text& text, uint32_t start, bool anchored, bool whole,
        PrRegexGroup* PR_NULLABLE out, uint32_t capacity) {
    Matcher<Text> m{};
    m.program = program;
    m.text = &text;
    m.start = start;
    m.anchored = anchored;
    m.whole = whole;
    m.slotCount = 2 * program->groups;
    m.assertedAt = kSlotNone;
    bool matched = m.run();
    for (uint32_t g = 0; matched && g < program->groups && g < capacity; ++g) {
        uint32_t from = m.best.data[2 * g];
        uint32_t to = m.best.data[2 * g + 1];
        bool set = from != kSlotNone && to != kSlotNone;
        out[g] = set ? PrRegexGroup{from, to} : PrRegexGroup{kPrRegexGroupNone, kPrRegexGroupNone};
    }
    for (Threads& list : m.lists) {
        list.steps.reset();
        list.slots.reset();
        list.seen.reset();
    }
    m.work.reset();
    m.best.reset();
    m.stack.reset();
    return matched;
}

void resetProgram(Program* program) {
    program->steps.reset();
    program->ranges.reset();
    program->classes.reset();
    for (uint32_t i = 0; i < program->names.count; ++i)
        prRawStringReset(&program->names.data[i]);
    program->names.reset();
}

// A compiled pattern: its syntax, and the program of that syntax.
struct Regex {
    Atomic<uint32_t> references;
    PrRegexSyntax syntax;
    Program program;            // the program of an RE2 pattern
    RegexEcmaProgram ecma;
};

// Searches `text` as the regex's syntax reads it: an ECMAScript pattern without the u flag by UTF-16 code units, and
// every other by code points.
PrRegexOutcome searchText(const Regex* regex, PrStringView text, uint32_t start, bool anchored, bool whole,
        const PrRegexSearchOptions* PR_NULLABLE options, PrRegexGroup* PR_NULLABLE out, uint32_t capacity) {
    PR_ASSERT(text.size < 0xffffffffu);
    if (regex->syntax == PrRegexSyntax_EcmaScript && (regex->ecma.flags & PrRegexFlag_Unicode) == 0)
        return regexEcmaSearch(&regex->ecma, RegexWtf8UnitText{text}, start, anchored, whole, options, out, capacity);
    if (regex->syntax == PrRegexSyntax_EcmaScript)
        return regexEcmaSearch(&regex->ecma, RegexUtf8Text{text}, start, anchored, whole, options, out, capacity);
    bool matched = matchProgram(&regex->program, RegexUtf8Text{text}, start, anchored, whole, out, capacity);
    return matched ? PrRegexOutcome_Match : PrRegexOutcome_NoMatch;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrRegex : Regex {};

PrStatus prRegexCreate(PrStringView pattern, const PrRegexOptions* PR_NULLABLE options, PrRegex* PR_NULLABLE* PR_NONNULL out) {
    PrRegexSyntax syntax = options != nullptr ? options->syntax : PrRegexSyntax_Re2;
    PrRegexFlags flags = options != nullptr ? options->flags : 0;
    constexpr PrRegexFlags kShared = PrRegexFlag_IgnoreCase | PrRegexFlag_Multiline | PrRegexFlag_DotAll;
    PrRegexFlags allowed = kShared;
    if (syntax == PrRegexSyntax_EcmaScript)
        allowed = kShared | PrRegexFlag_Unicode | PrRegexFlag_UnicodeSets;
    if ((flags & ~allowed) != 0) {
        *out = nullptr;
        return PrStatus_NotAllowed;
    }
    PrRegex* regex = allocZeroed<PrRegex>();
    regex->references.storeRelaxed(1);
    regex->syntax = syntax;
    PrStatus status = PrStatus_Ok;
    if (regex->syntax == PrRegexSyntax_EcmaScript) {
        status = regexEcmaCompile(pattern, flags, &regex->ecma);
    } else {
        regex->program.groups = 1;
        regex->program.names.push(prRawStringNull());
        Parser parser{};
        parser.pattern = pattern;
        parser.program = &regex->program;
        parser.flags = (flags & PrRegexFlag_IgnoreCase) != 0 ? Flag_FoldCase : 0;
        parser.flags |= (flags & PrRegexFlag_Multiline) != 0 ? Flag_MultiLine : 0;
        parser.flags |= (flags & PrRegexFlag_DotAll) != 0 ? Flag_DotAll : 0;
        uint32_t root = parser.parse();
        status = parser.status;
        if (status == PrStatus_Ok) {
            Compiler compiler{};
            compiler.program = &regex->program;
            compiler.nodes = &parser.nodes;
            compiler.compile(root);
            status = compiler.status;
            compiler.chain.reset();
        }
        parser.reset();
    }
    if (status != PrStatus_Ok) {
        prRegexRelease(regex);
        *out = nullptr;
        return status;
    }
    *out = regex;
    return PrStatus_Ok;
}

void prRegexRetain(PrRegex* regex) {
    regex->references.fetchAddRelaxed(1);
}

void prRegexRelease(PrRegex* PR_NULLABLE regex) {
    if (regex == nullptr || regex->references.fetchSub(1) != 1)
        return;
    resetProgram(&regex->program);
    regexEcmaReset(&regex->ecma);
    prMemoryFree(regex);
}

uint32_t prRegexGroupCount(const PrRegex* regex) {
    return regex->syntax == PrRegexSyntax_EcmaScript ? regex->ecma.groups : regex->program.groups;
}

PrStringView prRegexGroupName(const PrRegex* regex, uint32_t index) {
    const RawArray<PrRawString>& names =
        regex->syntax == PrRegexSyntax_EcmaScript ? regex->ecma.names : regex->program.names;
    return index < names.count ? prRawStringView(&names.data[index]) : PrStringView{};
}

bool prRegexSearch(const PrRegex* regex, PrStringView text, PrRegexGroup* PR_NULLABLE out, uint32_t capacity) {
    return searchText(regex, text, 0, false, false, nullptr, out, capacity) == PrRegexOutcome_Match;
}

bool prRegexMatch(const PrRegex* regex, PrStringView text, PrRegexGroup* PR_NULLABLE out, uint32_t capacity) {
    return searchText(regex, text, 0, true, true, nullptr, out, capacity) == PrRegexOutcome_Match;
}

PrRegexOutcome prRegexSearchFrom(const PrRegex* regex, PrStringView text, const PrRegexSearchOptions* options,
        PrRegexGroup* PR_NULLABLE out, uint32_t capacity) {
    return searchText(regex, text, options->start, options->anchored, false, options, out, capacity);
}

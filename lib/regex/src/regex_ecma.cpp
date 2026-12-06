// ECMAScript's regular expressions. The parser reads a pattern to a tree, by the grammar of the language and of its
// Annex B outside Unicode mode. The compiler writes the tree as steps, and the matcher runs them, keeping a stack of
// the choices that it can go back to, and a trail of what each step changed, which going back undoes.
//
// ecma262 - https://tc39.es/ecma262/#sec-regexp-regular-expression-objects

#include "regex/src/regex_ecma.h"

#include "pr/ascii.h"
#include "pr/hash.h"
#include "pr/hash_index.h"
#include "pr/search.h"
#include "pr/sort.h"
#include "pr/span.h"
#include "pr/unicode.h"
#include "pr/unicode_property.h"

namespace pr_impl {

namespace {

constexpr uint32_t kNone = 0xffffffffu;

// A quantifier's maximum without a bound.
constexpr uint32_t kInfinite = 0xffffffffu;

// The deepest that groups nest, the most steps of a program, and the steps between questions to an interrupt function.
constexpr uint32_t kMaxDepth = 256;
constexpr uint32_t kMaxSteps = 1u << 20;
constexpr uint32_t kInterruptInterval = 1u << 12;

// What a step does. A step that reads the text takes the element after its position, or before it if it is backward.
enum {
    Op_Char,                // takes the element `a`
    Op_Fold,                // takes an element whose canonical case is `a`
    Op_Class,               // takes an element of class `a`
    Op_Any,                 // takes any element, or any but a line terminator without dotAll
    Op_LineStart,
    Op_LineEnd,
    Op_WordBoundary,        // with `a`, where there is no word boundary
    Op_Backref,             // takes what group `a` matched
    Op_Save,                // sets slot `a` to the position
    Op_Clear,               // clears the slots from `a` to `b`
    Op_Split,               // goes on at `a`, and at `b` if that fails
    Op_Jump,                // goes on at `a`
    Op_Zero,                // sets register `a` to zero
    Op_Mark,                // sets register `a` to the position
    Op_RepeatTest,          // repeats at the next step or ends at `d`, by the count in register `a` and bounds `b`, `c`
    Op_RepeatNext,          // ends a repetition counted in register `a` that began at register `b`'s position, and goes
                            // back to the test at `d`; one that matched nothing past `c` repetitions fails
    Op_Look,                // matches the steps after it on their own, by look kind `a`, and goes on at `b`
    Op_LookEnd,
    Op_Match,
};
typedef uint8_t Op;

// What a lookaround asks.
enum {
    LookFlag_Behind = 1 << 0,
    LookFlag_Negative = 1 << 1,
};
typedef uint8_t LookFlags;

// What a node of the tree is.
enum {
    NodeKind_Empty,
    NodeKind_Char,
    NodeKind_Any,
    NodeKind_Class,
    NodeKind_LineStart,
    NodeKind_LineEnd,
    NodeKind_WordBoundary,
    NodeKind_NotWordBoundary,
    NodeKind_Backref,
    NodeKind_Group,
    NodeKind_Look,
    NodeKind_Repeat,
    NodeKind_Concat,
    NodeKind_Alternate,
};
typedef uint8_t NodeKind;

// A node: a Char's element, a Class's index, a Backref's or a Group's group, a Look's flags, a Repeat's bounds and the
// groups inside it, and a Concat's or an Alternate's children in the parser's list, or the one child of the others.
struct Node {
    NodeKind kind;
    bool greedy;
    PrRegexFlags flags;     // the flags of where the node is, which modifiers may change
    uint32_t value;
    uint32_t minimum;
    uint32_t maximum;
    uint32_t parenFirst;
    uint32_t parenCount;
    uint32_t first;
    uint32_t count;
};

// A class atom: an element, or a class escape that the class takes whole. A ClassAtom: a character, the letter of a
// class escape (\d, \s, \w or a complement), or a property escape's set.
struct ClassAtom {
    uint32_t value;
    bool escape;            // `value` is a class escape's letter, or a property escape's set
    bool property;          // `value` is a property escape's set, which `negated` complements, as \P does
    bool negated;
};

// A backreference by name, which the parser resolves once it has read every group.
struct NamedReference {
    uint32_t node;
    PrRawString name;
};

// A SyntaxCharacter (ecma262/#prod-SyntaxCharacter).
bool isSyntaxCharacter(uint32_t c) {
    return c == '^' || c == '$' || c == '\\' || c == '.' || c == '*' || c == '+' || c == '?' || c == '(' || c == ')' ||
        c == '[' || c == ']' || c == '{' || c == '}' || c == '|';
}

// A LineTerminator (ecma262/#sec-line-terminators).
bool isLineTerminator(uint32_t c) {
    return c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029;
}

// WhiteSpace and LineTerminator, which \s takes.
bool isSpace(uint32_t c) {
    if (c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r' || c == ' ' || c == 0xa0 || c == 0xfeff ||
            c == 0x2028 || c == 0x2029)
        return true;
    return c >= 0x80 && prUnicodeGeneralCategory(c) == PrUnicodeGeneralCategory_SpaceSeparator;
}

// A RegExpIdentifierStart's (ecma262/#prod-RegExpIdentifierStart) code point.
bool isIdentifierStart(uint32_t c) {
    if (c < 0x80)
        return prAsciiIsLetter(char(c)) || c == '$' || c == '_';
    return (prUnicodeFlags(c) & PrUnicodeFlag_IdStart) != 0;
}

// A RegExpIdentifierPart's (ecma262/#prod-RegExpIdentifierPart) code point.
bool isIdentifierPart(uint32_t c) {
    if (c < 0x80)
        return prAsciiIsLetter(char(c)) || prAsciiIsDigit(char(c)) || c == '$' || c == '_';
    return c == 0x200c || c == 0x200d || (prUnicodeFlags(c) & PrUnicodeFlag_IdContinue) != 0;
}

uint32_t hexValue(uint32_t c) {
    return c < 0x80 && prAsciiIsHexDigit(char(c)) ? uint32_t(prAsciiHexValue(char(c))) : kNone;
}

// Canonicalize (ecma262/#sec-runtime-semantics-canonicalize-ch): the case that an element compares by when the pattern
// ignores case. In Unicode mode, its simple case folding; otherwise its uppercase, unless that is more than one
// element, or ASCII for an element that is not.
uint32_t canonicalize(uint32_t c, bool unicode) {
    if (unicode)
        return prUnicodeSimpleFold(c);
    uint32_t upper[kPrUnicodeCaseMaxCodePoints];
    if (prUnicodeUppercase(c, upper) != 1)
        return c;
    if (c >= 0x80 && upper[0] < 0x80)
        return c;
    return upper[0];
}

// The words of \b and \w, WordCharacters (ecma262/#sec-wordcharacters): ASCII letters, digits and _, and in Unicode
// mode without regard to case, the long s and the Kelvin sign, which fold to them.
bool isWordElement(uint32_t c, PrRegexFlags flags) {
    if (c < 0x80)
        return prAsciiIsLetter(char(c)) || prAsciiIsDigit(char(c)) || c == '_';
    bool folded = (flags & (PrRegexFlag_Unicode | PrRegexFlag_IgnoreCase)) ==
        (PrRegexFlag_Unicode | PrRegexFlag_IgnoreCase);
    return folded && (c == 0x17f || c == 0x212a);
}

// The groups of each name (ecma262/#sec-patterns-static-semantics-early-errors): an index from a name to its last
// group, and for each group the group of its name before it and the first, kNone for an unnamed group, so that the
// groups of a name are found at once however many groups the pattern has.
struct GroupNames {
    HashIndex index;
    RawArray<uint32_t> earlier;     // by group
    RawArray<uint32_t> first;       // by group

    static uint32_t hashOf(PrStringView name) {
        return uint32_t(prHashString(name, 0));
    }

    // The last group named `name` of `names`, or kNone.
    uint32_t last(const RawArray<PrRawString>& names, PrStringView name) const {
        uint32_t g = index.find(hashOf(name), [&](uint32_t at) { return prRawStringView(&names.data[at]) == name; });
        return g == kHashMissing ? kNone : g;
    }

    // Adds the group that `names` ends with, which may be unnamed.
    void add(const RawArray<PrRawString>& names) {
        uint32_t group = names.count - 1;
        const PrRawString& name = names.data[group];
        if (prRawStringIsNull(&name)) {
            earlier.push(kNone);
            first.push(kNone);
            return;
        }
        uint32_t hash = hashOf(prRawStringView(&name));
        uint32_t before = last(names, prRawStringView(&name));
        uint32_t firstOfName = before != kNone ? first.data[before] : group;
        earlier.push(before);
        first.push(firstOfName);
        if (before != kNone)
            index.relocate(hash, before, group);
        else
            index.insert(hash, group);
    }

    void reset() {
        index.reset();
        earlier.reset();
        first.reset();
    }
};

// Puts ranges in order and joins those that overlap or touch, and returns how many remain.
uint32_t mergeRanges(RegexEcmaRange* ranges, uint32_t count) {
    sortItems(Span(ranges, count), [](const RegexEcmaRange& a, const RegexEcmaRange& b) { return a.low < b.low; });
    uint32_t out = 0;
    for (uint32_t j = 0; j < count; ++j) {
        RegexEcmaRange* last = out != 0 ? &ranges[out - 1] : nullptr;
        if (last != nullptr && (last->high == kPrUtf8MaxCodePoint || ranges[j].low <= last->high + 1)) {
            if (ranges[j].high > last->high)
                last->high = ranges[j].high;
            continue;
        }
        ranges[out++] = ranges[j];
    }
    return out;
}

void mergeRanges(RawArray<RegexEcmaRange>* ranges) {
    ranges->resize(mergeRanges(ranges->data, ranges->count));
}

// Whether ranges in order hold a code point.
bool rangesHold(const RawArray<RegexEcmaRange>& ranges, uint32_t c) {
    uint32_t after = partitionPoint(0, ranges.count, [&](uint32_t i) { return ranges.data[i].low <= c; });
    return after != 0 && c <= ranges.data[after - 1].high;
}

// Writes what two sets of ranges in order both hold, in order.
void intersectRanges(const RawArray<RegexEcmaRange>& a, const RawArray<RegexEcmaRange>& b, RawArray<RegexEcmaRange>* out) {
    uint32_t i = 0;
    uint32_t j = 0;
    while (i < a.count && j < b.count) {
        uint32_t low = a.data[i].low > b.data[j].low ? a.data[i].low : b.data[j].low;
        uint32_t high = a.data[i].high < b.data[j].high ? a.data[i].high : b.data[j].high;
        if (low <= high)
            out->push({low, high});
        if (a.data[i].high < b.data[j].high)
            ++i;
        else
            ++j;
    }
}

// Writes what ranges in order `a` hold and `b` do not, in order.
void subtractRanges(const RawArray<RegexEcmaRange>& a, const RawArray<RegexEcmaRange>& b, RawArray<RegexEcmaRange>* out) {
    uint32_t j = 0;
    for (uint32_t i = 0; i < a.count; ++i) {
        uint32_t low = a.data[i].low;
        uint32_t high = a.data[i].high;
        while (j < b.count && b.data[j].high < low)
            ++j;
        bool open = true;
        for (uint32_t k = j; open && k < b.count && b.data[k].low <= high; ++k) {
            if (b.data[k].low > low)
                out->push({low, b.data[k].low - 1});
            if (b.data[k].high >= high)
                open = false;
            else
                low = b.data[k].high + 1;
        }
        if (open)
            out->push({low, high});
    }
}

// A string of a set: its code points in the set's pool.
struct SetString {
    uint32_t start;
    uint32_t count;
};

// A class of the v flag (ecma262/#sec-compiletocharset): its code points, and its strings of other lengths than one,
// which the class matches before its code points, longest first.
struct ClassSet {
    RawArray<RegexEcmaRange> ranges;    // in order and apart
    RawArray<uint32_t> pool;
    RawArray<SetString> strings;        // in order (stringBefore) and distinct
    bool mayContainStrings;             // MayContainStrings (ecma262/#sec-static-semantics-maycontainstrings)

    void reset() {
        ranges.reset();
        pool.reset();
        strings.reset();
    }

    bool stringBefore(SetString a, SetString b) const {
        if (a.count != b.count)
            return a.count < b.count;
        for (uint32_t i = 0; i < a.count; ++i) {
            if (pool.data[a.start + i] != pool.data[b.start + i])
                return pool.data[a.start + i] < pool.data[b.start + i];
        }
        return false;
    }

    bool sameString(SetString a, SetString b) const {
        return !stringBefore(a, b) && !stringBefore(b, a);
    }

    // Puts the strings in order and drops repeats.
    void sortStrings() {
        sortItems(Span(strings.data, strings.count), [&](SetString a, SetString b) { return stringBefore(a, b); });
        uint32_t out = 0;
        for (uint32_t i = 0; i < strings.count; ++i) {
            if (out == 0 || !sameString(strings.data[out - 1], strings.data[i]))
                strings.data[out++] = strings.data[i];
        }
        strings.resize(out);
    }

    void addString(const uint32_t* codePoints, uint32_t count) {
        strings.push({pool.count, count});
        pool.append(codePoints, count);
    }

    // Adds what `other` holds, and frees it, leaving the ranges and strings out of order until normalize, so that a
    // union of many operands puts them in order once.
    void gather(ClassSet* other) {
        ranges.append(other->ranges.data, other->ranges.count);
        for (uint32_t i = 0; i < other->strings.count; ++i)
            addString(other->pool.data + other->strings.data[i].start, other->strings.data[i].count);
        mayContainStrings = mayContainStrings || other->mayContainStrings;
        other->reset();
    }

    // Puts the ranges and the strings in order, after gather.
    void normalize() {
        mergeRanges(&ranges);
        sortStrings();
    }

    // Keeps what `other` holds too, or keeps what it does not, and frees it.
    void combine(ClassSet* other, bool intersect) {
        RawArray<RegexEcmaRange> kept{};
        if (intersect)
            intersectRanges(ranges, other->ranges, &kept);
        else
            subtractRanges(ranges, other->ranges, &kept);
        ranges.reset();
        ranges = kept;
        uint32_t out = 0;
        uint32_t j = 0;
        for (uint32_t i = 0; i < strings.count; ++i) {
            SetString s = strings.data[i];
            // Both lists are in one order, which compares code points, not where they lie in either pool.
            auto before = [&](SetString o) {
                if (o.count != s.count)
                    return o.count < s.count;
                for (uint32_t k = 0; k < s.count; ++k) {
                    uint32_t x = other->pool.data[o.start + k];
                    uint32_t y = pool.data[s.start + k];
                    if (x != y)
                        return x < y;
                }
                return false;
            };
            while (j < other->strings.count && before(other->strings.data[j]))
                ++j;
            bool found = false;
            if (j < other->strings.count && other->strings.data[j].count == s.count) {
                found = true;
                for (uint32_t k = 0; k < s.count && found; ++k)
                    found = other->pool.data[other->strings.data[j].start + k] == pool.data[s.start + k];
            }
            if (found == intersect)
                strings.data[out++] = s;
        }
        strings.resize(out);
        if (intersect)
            mayContainStrings = mayContainStrings && other->mayContainStrings;
        other->reset();
    }
};

// A parser by recursive descent, whose recursion follows the nesting of groups.
struct Parser {
    PrStringView pattern;
    size_t at;
    PrRegexFlags flags;
    bool unicode;
    bool sets;                      // the v flag's classes
    uint32_t groupTotal;            // the groups of the whole pattern, which a decimal escape is read against
    bool namedGroups;
    uint32_t depth;
    uint32_t pendingUnit;           // the low surrogate of an astral class atom, outside Unicode mode
    RegexEcmaProgram* program;
    RawArray<Node> nodes;
    RawArray<uint32_t> children;
    RawArray<NamedReference> references;
    GroupNames groupNames;          // of program->names, group by group
    PrStatus status;

    // The alternatives that enclose the parser's place, outermost first: each a disjunction's serial number above the
    // index of its alternative. A group's path is a copy, which tells which groups may take part in one match.
    RawArray<uint64_t> alternatives;
    uint32_t disjunctions;
    RawArray<RegexEcmaRange> universe;  // what a v flag class's complement takes from, once one needs it
    RawArray<uint64_t> paths;
    RawArray<uint32_t> pathStarts;      // for each group, where its path starts in `paths`, with the end of the last

    void fail(PrStatus failure) {
        if (status == PrStatus_Ok)
            status = failure;
        at = pattern.size;
    }

    bool done() const {
        return at >= pattern.size;
    }

    uint32_t peek() const {
        return done() ? 0 : uint8_t(pattern.data[at]);
    }

    uint32_t peekAt(size_t offset) const {
        return at + offset < pattern.size ? uint8_t(pattern.data[at + offset]) : 0;
    }

    uint32_t decode() {
        uint32_t value = 0;
        at += prWtf8Decode(pattern, at, &value);
        return value;
    }

    uint32_t node(NodeKind kind) {
        Node n = {};
        n.kind = kind;
        n.greedy = true;
        n.flags = flags;
        n.first = kNone;
        nodes.push(n);
        return nodes.count - 1;
    }

    uint32_t list(NodeKind kind, const RawArray<uint32_t>& items) {
        if (items.count == 1)
            return items.data[0];
        uint32_t n = node(items.count == 0 ? NodeKind_Empty : kind);
        nodes.data[n].first = children.count;
        nodes.data[n].count = items.count;
        children.append(items.data, items.count);
        return n;
    }

    uint32_t charNode(uint32_t value) {
        uint32_t n = node(NodeKind_Char);
        nodes.data[n].value = value;
        return n;
    }

    // Counts the groups of the whole pattern, and notes whether any is named, which decide what an escape means.
    void prescan() {
        bool inClass = false;
        for (size_t i = 0; i < pattern.size; ++i) {
            char c = pattern.data[i];
            if (c == '\\') {
                ++i;
            } else if (inClass) {
                inClass = c != ']';
            } else if (c == '[') {
                inClass = true;
            } else if (c == '(') {
                if (i + 1 >= pattern.size || pattern.data[i + 1] != '?') {
                    ++groupTotal;
                } else if (i + 3 < pattern.size && pattern.data[i + 2] == '<' && pattern.data[i + 3] != '=' &&
                        pattern.data[i + 3] != '!') {
                    ++groupTotal;
                    namedGroups = true;
                }
            }
        }
    }

    // A Pattern (ecma262/#prod-Pattern).
    uint32_t parse() {
        prescan();
        uint32_t root = parseDisjunction();
        if (status == PrStatus_Ok && !done())
            fail(PrStatus_Syntax);
        for (uint32_t i = 0; i < references.count; ++i) {
            // A reference names the first group of its name, and the others through it (linkSameNames).
            uint32_t group = groupNames.last(program->names, prRawStringView(&references.data[i].name));
            if (group != kNone)
                group = groupNames.first.data[group];
            if (group == kNone)
                fail(PrStatus_Syntax);
            else
                nodes.data[references.data[i].node].value = group;
            prRawStringReset(&references.data[i].name);
        }
        references.reset();
        return root;
    }

    // A Disjunction (ecma262/#prod-Disjunction).
    uint32_t parseDisjunction() {
        RawArray<uint32_t> items{};
        alternatives.push(uint64_t(disjunctions++) << 32);
        items.push(parseAlternative());
        while (status == PrStatus_Ok && peek() == '|') {
            ++at;
            ++alternatives.data[alternatives.count - 1];
            items.push(parseAlternative());
        }
        alternatives.pop();
        uint32_t result = list(NodeKind_Alternate, items);
        items.reset();
        return result;
    }

    // MightBothParticipate (ecma262/#sec-mightbothparticipate): whether group `g` and the group at the parser's place
    // could both take part in a match, which they cannot if they are in two alternatives of one disjunction.
    bool mightBothParticipate(uint32_t g) const {
        const uint64_t* path = paths.data + pathStarts.data[g];
        uint32_t count = pathStarts.data[g + 1] - pathStarts.data[g];
        for (uint32_t i = 0; i < count && i < alternatives.count; ++i) {
            if (path[i] != alternatives.data[i])
                return (path[i] >> 32) != (alternatives.data[i] >> 32);
        }
        return true;
    }

    // An Alternative (ecma262/#prod-Alternative).
    uint32_t parseAlternative() {
        RawArray<uint32_t> terms{};
        while (status == PrStatus_Ok && !done() && peek() != '|' && peek() != ')')
            parseTerm(&terms);
        uint32_t result = list(NodeKind_Concat, terms);
        terms.reset();
        return result;
    }

    // Parses a Term (ecma262/#prod-Term) into `terms`: an assertion, or an atom and its quantifier.
    void parseTerm(RawArray<uint32_t>* terms) {
        uint32_t c = peek();
        if (c == '^' || c == '$') {
            ++at;
            terms->push(node(c == '^' ? NodeKind_LineStart : NodeKind_LineEnd));
            return;
        }
        if (c == '\\' && (peekAt(1) == 'b' || peekAt(1) == 'B')) {
            bool negated = peekAt(1) == 'B';
            at += 2;
            terms->push(node(negated ? NodeKind_NotWordBoundary : NodeKind_WordBoundary));
            return;
        }
        bool quantifiable = true;
        uint32_t parenFirst = program->names.count - 1;
        uint32_t atom = kNone;
        if (c == '(' && peekAt(1) == '?' && (peekAt(2) == '=' || peekAt(2) == '!' ||
                (peekAt(2) == '<' && (peekAt(3) == '=' || peekAt(3) == '!')))) {
            bool behind = peekAt(2) == '<';
            LookFlags look = behind ? LookFlag_Behind : 0;
            if (peekAt(behind ? 3 : 2) == '!')
                look |= LookFlag_Negative;
            at += behind ? 4 : 3;
            atom = node(NodeKind_Look);
            uint32_t child = parseNested();
            nodes.data[atom].value = look;
            nodes.data[atom].first = child;
            // Annex B lets a lookahead be quantified outside Unicode mode.
            quantifiable = !behind && !unicode;
        } else {
            atom = parseAtom(terms);
        }
        if (status != PrStatus_Ok)
            return;
        uint32_t minimum = 0;
        uint32_t maximum = 0;
        bool greedy = true;
        if (!parseQuantifier(&minimum, &maximum, &greedy)) {
            terms->push(atom);
            return;
        }
        if (!quantifiable) {
            fail(PrStatus_Syntax);
            return;
        }
        uint32_t repeat = node(NodeKind_Repeat);
        Node& n = nodes.data[repeat];
        n.minimum = minimum;
        n.maximum = maximum;
        n.greedy = greedy;
        n.parenFirst = parenFirst;
        n.parenCount = program->names.count - 1 - parenFirst;
        n.first = atom;
        terms->push(repeat);
    }

    // Parses a group's contents and its closing parenthesis, after its opening.
    uint32_t parseNested() {
        if (++depth > kMaxDepth) {
            fail(PrStatus_Limit);
            return node(NodeKind_Empty);
        }
        uint32_t child = parseDisjunction();
        --depth;
        if (status == PrStatus_Ok && peek() != ')')
            fail(PrStatus_Syntax);
        ++at;
        return child;
    }

    // Reads a decimal number, saturating past the largest count.
    bool parseDecimal(uint32_t* out) {
        if (!prAsciiIsDigit(char(peek())))
            return false;
        uint64_t value = 0;
        while (prAsciiIsDigit(char(peek()))) {
            value = value * 10 + (peek() - '0');
            if (value > kInfinite - 1)
                value = kInfinite - 1;
            ++at;
        }
        *out = uint32_t(value);
        return true;
    }

    // Reads `{n}`, `{n,}` or `{n,m}` at a `{`, or leaves the position where it was if the text is no quantifier.
    bool parseBraces(uint32_t* minimum, uint32_t* maximum) {
        size_t start = at;
        ++at;
        uint32_t low = 0;
        if (parseDecimal(&low)) {
            if (peek() == '}') {
                ++at;
                *minimum = *maximum = low;
                return true;
            }
            if (peek() == ',') {
                ++at;
                uint32_t high = kInfinite;
                if (peek() == '}' || (parseDecimal(&high) && peek() == '}')) {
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

    // A Quantifier (ecma262/#prod-Quantifier).
    bool parseQuantifier(uint32_t* minimum, uint32_t* maximum, bool* greedy) {
        uint32_t c = peek();
        if (c == '*' || c == '+' || c == '?') {
            ++at;
            *minimum = c == '+' ? 1 : 0;
            *maximum = c == '?' ? 1 : kInfinite;
        } else if (c == '{' && parseBraces(minimum, maximum)) {
            if (*maximum < *minimum) {
                fail(PrStatus_Syntax);
                return false;
            }
        } else {
            return false;
        }
        *greedy = peek() != '?';
        if (!*greedy)
            ++at;
        return true;
    }

    // An Atom (ecma262/#prod-Atom).
    uint32_t parseAtom(RawArray<uint32_t>* terms) {
        uint32_t c = peek();
        switch (c) {
            case '.':
                ++at;
                return node(NodeKind_Any);
            case '(':
                return parseGroup();
            case '[':
                return parseClass();
            case '\\':
                return parseAtomEscape();
            case '*':
            case '+':
            case '?':
                fail(PrStatus_Syntax);
                return kNone;
            case '{': {
                uint32_t minimum = 0;
                uint32_t maximum = 0;
                // A quantifier with nothing before it is an error; otherwise Annex B reads a brace as itself.
                if (unicode || parseBraces(&minimum, &maximum)) {
                    fail(PrStatus_Syntax);
                    return kNone;
                }
                ++at;
                return charNode('{');
            }
            case '}':
            case ']':
                if (unicode) {
                    fail(PrStatus_Syntax);
                    return kNone;
                }
                ++at;
                return charNode(c);
            default:
                break;
        }
        uint32_t value = decode();
        if (!unicode && value >= 0x10000) {
            // Outside Unicode mode the pattern is code units, so a quantifier takes the low surrogate alone.
            terms->push(charNode(0xd800 + ((value - 0x10000) >> 10)));
            return charNode(0xdc00 + ((value - 0x10000) & 0x3ff));
        }
        return charNode(value);
    }

    // A group after its `(`, which may begin with a GroupName (ecma262/#prod-GroupName).
    uint32_t parseGroup() {
        ++at;
        bool capture = true;
        PrRawString name = prRawStringNull();
        if (peek() == '?') {
            if (peekAt(1) == ':') {
                at += 2;
                capture = false;
            } else if (isModifier(peekAt(1)) || peekAt(1) == '-') {
                ++at;
                PrRegexFlags add = 0;
                PrRegexFlags remove = 0;
                if (!parseModifiers(&add, &remove))
                    return kNone;
                PrRegexFlags outer = flags;
                flags = PrRegexFlags((flags | add) & ~remove);
                uint32_t child = parseNested();
                flags = outer;
                return child;
            } else if (peekAt(1) == '<') {
                at += 2;
                if (!parseGroupName(&name))
                    return kNone;
            } else {
                fail(PrStatus_Syntax);
                return kNone;
            }
        }
        uint32_t group = 0;
        if (capture) {
            group = program->names.count;
            if (!prRawStringIsNull(&name)) {
                uint32_t g = groupNames.last(program->names, prRawStringView(&name));
                for (; g != kNone; g = groupNames.earlier.data[g]) {
                    if (mightBothParticipate(g)) {
                        prRawStringReset(&name);
                        fail(PrStatus_Syntax);
                        return kNone;
                    }
                }
            }
            program->names.push(name);
            groupNames.add(program->names);
            paths.append(alternatives.data, alternatives.count);
            pathStarts.push(paths.count);
        }
        uint32_t child = parseNested();
        if (!capture)
            return child;
        uint32_t n = node(NodeKind_Group);
        nodes.data[n].value = group;
        nodes.data[n].first = child;
        return n;
    }

    static bool isModifier(uint32_t c) {
        return c == 'i' || c == 'm' || c == 's';
    }

    // Reads a modifier group's flags after its `(?`, through its `:`: the flags that it adds, and those after a `-`
    // that it removes (ecma262/#prod-RegularExpressionModifiers). A flag may appear once, and a `-` needs a flag around
    // it.
    bool parseModifiers(PrRegexFlags* add, PrRegexFlags* remove) {
        PrRegexFlags* into = add;
        bool minus = false;
        for (;;) {
            uint32_t c = peek();
            if (c == ':')
                break;
            PrRegexFlags bit = 0;
            if (c == 'i')
                bit = PrRegexFlag_IgnoreCase;
            else if (c == 'm')
                bit = PrRegexFlag_Multiline;
            else if (c == 's')
                bit = PrRegexFlag_DotAll;
            if (c == '-' && !minus) {
                minus = true;
                into = remove;
            } else if (bit == 0 || ((*add | *remove) & bit) != 0) {
                fail(PrStatus_Syntax);
                return false;
            } else {
                *into = PrRegexFlags(*into | bit);
            }
            ++at;
        }
        if (minus && *add == 0 && *remove == 0) {
            fail(PrStatus_Syntax);
            return false;
        }
        ++at;
        return true;
    }

    // Reads a group's name and its closing `>`: a RegExpIdentifierName (ecma262/#prod-RegExpIdentifierName), whose
    // escapes are read as in Unicode mode.
    bool parseGroupName(PrRawString* out) {
        PrRawString name = prRawStringEmpty();
        bool first = true;
        while (!done() && peek() != '>') {
            uint32_t value = 0;
            if (peek() == '\\') {
                ++at;
                if (peek() != 'u' || !parseUnicodeEscape(true, &value)) {
                    prRawStringReset(&name);
                    fail(PrStatus_Syntax);
                    return false;
                }
            } else {
                value = decode();
            }
            if (first ? !isIdentifierStart(value) : !isIdentifierPart(value)) {
                prRawStringReset(&name);
                fail(PrStatus_Syntax);
                return false;
            }
            char bytes[kPrUtf8MaxBytes];
            prRawStringAppend(&name, {bytes, prWtf8Encode(value, bytes)});
            first = false;
        }
        if (first || peek() != '>') {
            prRawStringReset(&name);
            fail(PrStatus_Syntax);
            return false;
        }
        ++at;
        *out = name;
        return true;
    }

    // Reads a RegExpUnicodeEscapeSequence (ecma262/#prod-RegExpUnicodeEscapeSequence) at the `u`: four hex digits, and
    // in Unicode mode a surrogate pair of them or a code point in braces. Leaves the position where it was and returns
    // false if the text is no such escape.
    bool parseUnicodeEscape(bool unicodeMode, uint32_t* out) {
        size_t start = at;
        ++at;
        if (unicodeMode && peek() == '{') {
            ++at;
            uint32_t value = 0;
            bool any = false;
            while (hexValue(peek()) != kNone) {
                value = value * 16 + hexValue(peek());
                if (value > kPrUtf8MaxCodePoint) {
                    at = start;
                    return false;
                }
                ++at;
                any = true;
            }
            if (!any || peek() != '}') {
                at = start;
                return false;
            }
            ++at;
            *out = value;
            return true;
        }
        uint32_t value = 0;
        if (!hexUnits(&value)) {
            at = start;
            return false;
        }
        if (unicodeMode && value >= 0xd800 && value < 0xdc00 && peek() == '\\' && peekAt(1) == 'u') {
            size_t back = at;
            at += 2;
            uint32_t low = 0;
            if (hexUnits(&low) && low >= 0xdc00 && low < 0xe000) {
                *out = 0x10000 + ((value - 0xd800) << 10) + (low - 0xdc00);
                return true;
            }
            at = back;
        }
        *out = value;
        return true;
    }

    bool hexUnits(uint32_t* out) {
        uint32_t value = 0;
        for (size_t i = 0; i < 4; ++i) {
            uint32_t digit = hexValue(peekAt(i));
            if (digit == kNone)
                return false;
            value = value * 16 + digit;
        }
        at += 4;
        *out = value;
        return true;
    }

    // Reads a LegacyOctalEscapeSequence (ecma262/#prod-LegacyOctalEscapeSequence) at its first digit: up to three
    // digits, of value at most 0377.
    uint32_t parseLegacyOctal() {
        uint32_t first = peek() - '0';
        ++at;
        uint32_t value = first;
        if (peek() >= '0' && peek() <= '7') {
            value = value * 8 + (peek() - '0');
            ++at;
            if (first <= 3 && peek() >= '0' && peek() <= '7') {
                value = value * 8 + (peek() - '0');
                ++at;
            }
        }
        return value;
    }

    // Reads a CharacterEscape (ecma262/#prod-CharacterEscape) after its backslash, inside a class or not, and returns
    // its element, or kNone if the pattern is in error.
    uint32_t parseCharacterEscape(bool inClass) {
        uint32_t c = peek();
        switch (c) {
            case 'f':
                ++at;
                return '\f';
            case 'n':
                ++at;
                return '\n';
            case 'r':
                ++at;
                return '\r';
            case 't':
                ++at;
                return '\t';
            case 'v':
                ++at;
                return '\v';
            case 'c': {
                uint32_t letter = peekAt(1);
                if (letter < 0x80 && prAsciiIsLetter(char(letter))) {
                    at += 2;
                    return letter % 32;
                }
                if (inClass && !unicode && letter < 0x80 && (prAsciiIsDigit(char(letter)) || letter == '_')) {
                    at += 2;
                    return letter % 32;
                }
                if (unicode) {
                    fail(PrStatus_Syntax);
                    return kNone;
                }
                // Annex B: the backslash is itself, and the c that follows is read as a character.
                return '\\';
            }
            case 'x': {
                uint32_t high = hexValue(peekAt(1));
                uint32_t low = hexValue(peekAt(2));
                if (high != kNone && low != kNone) {
                    at += 3;
                    return high * 16 + low;
                }
                break;
            }
            case 'u': {
                uint32_t value = 0;
                if (parseUnicodeEscape(unicode, &value))
                    return value;
                break;
            }
            case '0':
                if (!prAsciiIsDigit(char(peekAt(1)))) {
                    ++at;
                    return 0;
                }
                if (unicode) {
                    fail(PrStatus_Syntax);
                    return kNone;
                }
                return parseLegacyOctal();
            default:
                break;
        }
        if (unicode) {
            if (isSyntaxCharacter(c) || c == '/' || (inClass && c == '-')) {
                ++at;
                return c;
            }
            fail(PrStatus_Syntax);
            return kNone;
        }
        if (prAsciiIsDigit(char(c))) {
            if (c >= '8') {
                ++at;
                return c;
            }
            return parseLegacyOctal();
        }
        if (c == 'k' && namedGroups) {
            fail(PrStatus_Syntax);
            return kNone;
        }
        return decode();
    }

    // Adds the ranges of a CharacterClassEscape (ecma262/#prod-CharacterClassEscape), \d, \w or their complements, or
    // the white space of \s or \S, to the class at `index`.
    void addClassEscape(uint32_t index, uint32_t letter) {
        RegexEcmaClass& c = program->classes.data[index];
        uint32_t lower = letter | 0x20;
        if (lower == 's') {
            (letter == 's' ? c.space : c.notSpace) = true;
            return;
        }
        RegexEcmaRange digits[] = {{'0', '9'}};
        RegexEcmaRange words[] = {{'0', '9'}, {'A', 'Z'}, {'_', '_'}, {'a', 'z'}, {0x17f, 0x17f}, {0x212a, 0x212a}};
        bool folded = (flags & (PrRegexFlag_Unicode | PrRegexFlag_IgnoreCase)) ==
            (PrRegexFlag_Unicode | PrRegexFlag_IgnoreCase);
        const RegexEcmaRange* ranges = lower == 'd' ? digits : words;
        uint32_t count = lower == 'd' ? 1 : folded ? 6 : 4;
        if (letter == lower) {
            program->ranges.append(ranges, count);
        } else {
            uint32_t next = 0;
            for (uint32_t i = 0; i < count; ++i) {
                if (ranges[i].low > next)
                    program->ranges.push({next, ranges[i].low - 1});
                next = ranges[i].high + 1;
            }
            program->ranges.push({next, kPrUtf8MaxCodePoint});
        }
        c.count = program->ranges.count - c.first;
    }

    // Reads the braces of a property escape (ecma262/#prod-UnicodePropertyValueExpression) after its \p or \P, and
    // finds the set that its name, and its value if it has one, name.
    bool parsePropertyEscape(PrUnicodePropertySet* out) {
        if (peek() != '{') {
            fail(PrStatus_Syntax);
            return false;
        }
        ++at;
        size_t nameStart = at;
        while (!done() && (prAsciiIsLetter(char(peek())) || peek() == '_'))
            ++at;
        PrStringView name = {pattern.data + nameStart, at - nameStart};
        PrStringView value = {};
        if (peek() == '=') {
            ++at;
            size_t valueStart = at;
            while (!done() && (prAsciiIsLetter(char(peek())) || prAsciiIsDigit(char(peek())) || peek() == '_'))
                ++at;
            value = {pattern.data + valueStart, at - valueStart};
        }
        bool named = name.size != 0 && (value.data == nullptr || value.size != 0);
        if (!named || peek() != '}' || !prUnicodePropertyFind(name, value, out)) {
            fail(PrStatus_Syntax);
            return false;
        }
        ++at;
        return true;
    }

    // Adds the code points of a property's set, or of its complement, to the class at `index`.
    void addPropertyEscape(uint32_t index, PrUnicodePropertySet set, bool negated) {
        uint32_t count = prUnicodePropertyRanges(set, nullptr, 0);
        uint32_t first = program->ranges.count;
        program->ranges.resize(first + count);
        // A range of the property's is a range of the class's: the layouts agree.
        static_assert(sizeof(PrUnicodeRange) == sizeof(RegexEcmaRange));
        prUnicodePropertyRanges(set, reinterpret_cast<PrUnicodeRange*>(program->ranges.data + first), count);
        if (negated) {
            uint32_t next = 0;
            uint32_t out = first;
            for (uint32_t i = first; i < first + count; ++i) {
                RegexEcmaRange r = program->ranges.data[i];
                if (r.low > next)
                    program->ranges.data[out++] = {next, r.low - 1};
                next = r.high + 1;
            }
            program->ranges.resize(out);
            if (next <= kPrUtf8MaxCodePoint)
                program->ranges.push({next, kPrUtf8MaxCodePoint});
        }
        RegexEcmaClass& c = program->classes.data[index];
        c.count = program->ranges.count - c.first;
    }

    uint32_t classNode(bool negated) {
        program->classes.push({.first = program->ranges.count, .negated = negated});
        uint32_t n = node(NodeKind_Class);
        nodes.data[n].value = program->classes.count - 1;
        return n;
    }

    bool isClassEscape(uint32_t c) const {
        return c == 'd' || c == 'D' || c == 's' || c == 'S' || c == 'w' || c == 'W';
    }

    // An AtomEscape (ecma262/#prod-AtomEscape) after its backslash.
    uint32_t parseAtomEscape() {
        ++at;
        if (done()) {
            fail(PrStatus_Syntax);
            return kNone;
        }
        uint32_t c = peek();
        if (sets && (isClassEscape(c) || c == 'p' || c == 'P')) {
            --at;
            ClassSet set{};
            uint32_t n = parseSetEscape(&set) ? setNode(&set) : kNone;
            set.reset();
            return n;
        }
        if (isClassEscape(c)) {
            ++at;
            uint32_t n = classNode(false);
            addClassEscape(nodes.data[n].value, c);
            return n;
        }
        if ((c == 'p' || c == 'P') && unicode) {
            ++at;
            PrUnicodePropertySet set = 0;
            if (!parsePropertyEscape(&set))
                return kNone;
            if (prUnicodePropertyHasStrings(set)) {
                fail(PrStatus_Syntax);
                return kNone;
            }
            uint32_t n = classNode(false);
            addPropertyEscape(nodes.data[n].value, set, c == 'P');
            return n;
        }
        if (c >= '1' && c <= '9') {
            size_t start = at;
            uint32_t group = 0;
            parseDecimal(&group);
            if (group < groupTotal + 1) {
                uint32_t n = node(NodeKind_Backref);
                nodes.data[n].value = group;
                return n;
            }
            if (unicode) {
                fail(PrStatus_Syntax);
                return kNone;
            }
            at = start;
        }
        if (c == 'k' && (unicode || namedGroups)) {
            ++at;
            if (peek() != '<') {
                fail(PrStatus_Syntax);
                return kNone;
            }
            ++at;
            PrRawString name = prRawStringNull();
            if (!parseGroupName(&name))
                return kNone;
            uint32_t n = node(NodeKind_Backref);
            nodes.data[n].count = 1;
            references.push({n, name});
            return n;
        }
        uint32_t value = parseCharacterEscape(false);
        if (value == kNone)
            return kNone;
        return charNode(value);
    }

    // Reads a ClassAtom (ecma262/#prod-ClassAtom): an element, or a class escape's letter with `escape` set.
    bool parseClassAtom(ClassAtom* out) {
        if (pendingUnit != kNone) {
            *out = {pendingUnit, false};
            pendingUnit = kNone;
            return true;
        }
        if (done()) {
            fail(PrStatus_Syntax);
            return false;
        }
        if (peek() != '\\') {
            uint32_t value = decode();
            if (!unicode && value >= 0x10000) {
                pendingUnit = 0xdc00 + ((value - 0x10000) & 0x3ff);
                value = 0xd800 + ((value - 0x10000) >> 10);
            }
            *out = {value, false};
            return true;
        }
        ++at;
        uint32_t c = peek();
        if (done()) {
            fail(PrStatus_Syntax);
            return false;
        }
        if (c == 'b') {
            ++at;
            *out = {'\b', false};
            return true;
        }
        if (isClassEscape(c)) {
            ++at;
            *out = {.value = c, .escape = true};
            return true;
        }
        if ((c == 'p' || c == 'P') && unicode) {
            ++at;
            PrUnicodePropertySet set = 0;
            if (!parsePropertyEscape(&set))
                return false;
            if (prUnicodePropertyHasStrings(set)) {
                fail(PrStatus_Syntax);
                return false;
            }
            *out = {.value = set, .escape = true, .property = true, .negated = c == 'P'};
            return true;
        }
        if (c == 'B' && unicode) {
            fail(PrStatus_Syntax);
            return false;
        }
        uint32_t value = parseCharacterEscape(true);
        if (value == kNone)
            return false;
        *out = {value, false};
        return true;
    }

    void addAtom(uint32_t index, const ClassAtom& atom) {
        if (atom.property) {
            addPropertyEscape(index, PrUnicodePropertySet(atom.value), atom.negated);
            return;
        }
        if (atom.escape) {
            addClassEscape(index, atom.value);
            return;
        }
        program->ranges.push({atom.value, atom.value});
        program->classes.data[index].count = program->ranges.count - program->classes.data[index].first;
    }

    // The v flag's classes (ecma262/#prod-ClassSetExpression) follow.

    bool ignoreCase() const {
        return (flags & PrRegexFlag_IgnoreCase) != 0;
    }

    // AllCharacters (ecma262/#sec-allcharacters): what a complement takes from, every code point, or without regard to
    // case, those that fold to themselves.
    const RawArray<RegexEcmaRange>& allCharacters() {
        if (universe.count != 0)
            return universe;
        RawArray<RegexEcmaRange> all{};
        all.push({0, kPrUtf8MaxCodePoint});
        RawArray<RegexEcmaRange> sources{};
        uint32_t count = 0;
        const uint32_t* folded = prUnicodeSimpleFoldSources(&count);
        for (uint32_t i = 0; i < count; ++i)
            sources.push({folded[i], folded[i]});
        mergeRanges(&sources);
        subtractRanges(all, sources, &universe);
        all.reset();
        sources.reset();
        return universe;
    }

    // CharacterComplement (ecma262/#sec-charactercomplement), of a set without strings.
    void complement(ClassSet* set) {
        RawArray<RegexEcmaRange> out{};
        if (ignoreCase()) {
            subtractRanges(allCharacters(), set->ranges, &out);
        } else {
            RawArray<RegexEcmaRange> all{};
            all.push({0, kPrUtf8MaxCodePoint});
            subtractRanges(all, set->ranges, &out);
            all.reset();
        }
        set->ranges.reset();
        set->ranges = out;
    }

    // MaybeSimpleCaseFolding (ecma262/#sec-maybesimplecasefolding): without regard to case, each code point of the set,
    // and of its strings, is its simple folding.
    void fold(ClassSet* set) {
        if (!ignoreCase())
            return;
        uint32_t count = 0;
        const uint32_t* sources = prUnicodeSimpleFoldSources(&count);
        RawArray<RegexEcmaRange> removed{};
        RawArray<RegexEcmaRange> added{};
        // A set of fewer code points than fold looks at each of its own, and a larger one each that folds.
        uint64_t size = 0;
        for (uint32_t i = 0; i < set->ranges.count && size <= count; ++i)
            size += uint64_t(set->ranges.data[i].high) - set->ranges.data[i].low + 1;
        auto foldOne = [&](uint32_t c) {
            uint32_t target = prUnicodeSimpleFold(c);
            if (target == c)
                return;
            removed.push({c, c});
            added.push({target, target});
        };
        if (size <= count) {
            for (uint32_t i = 0; i < set->ranges.count; ++i) {
                for (uint32_t c = set->ranges.data[i].low; c <= set->ranges.data[i].high; ++c)
                    foldOne(c);
            }
            mergeRanges(&removed);
        } else {
            for (uint32_t i = 0; i < count; ++i) {
                if (rangesHold(set->ranges, sources[i]))
                    foldOne(sources[i]);
            }
        }
        if (removed.count != 0) {
            RawArray<RegexEcmaRange> kept{};
            subtractRanges(set->ranges, removed, &kept);
            kept.append(added.data, added.count);
            mergeRanges(&kept);
            set->ranges.reset();
            set->ranges = kept;
        }
        removed.reset();
        added.reset();
        for (uint32_t i = 0; i < set->pool.count; ++i)
            set->pool.data[i] = prUnicodeSimpleFold(set->pool.data[i]);
        set->sortStrings();
    }

    static bool isClassSetSyntaxCharacter(uint32_t c) {
        return c == '(' || c == ')' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '-' ||
            c == '\\' || c == '|';
    }

    static bool isClassSetReservedPunctuator(uint32_t c) {
        return c == '&' || c == '-' || c == '!' || c == '#' || c == '%' || c == ',' || c == ':' || c == ';' ||
            c == '<' || c == '=' || c == '>' || c == '@' || c == '`' || c == '~';
    }

    // Whether `c` doubled is a ClassSetReservedDoublePunctuator (ecma262/#prod-ClassSetReservedDoublePunctuator).
    static bool isDoublePunctuator(uint32_t c) {
        return c == '&' || c == '!' || c == '#' || c == '$' || c == '%' || c == '*' || c == '+' || c == ',' ||
            c == '.' || c == ':' || c == ';' || c == '<' || c == '=' || c == '>' || c == '?' || c == '@' || c == '^' ||
            c == '`' || c == '~';
    }

    // A ClassSetCharacter (ecma262/#prod-ClassSetCharacter), or kNone after failing.
    uint32_t parseClassSetCharacter() {
        uint32_t c = peek();
        if (done()) {
            fail(PrStatus_Syntax);
            return kNone;
        }
        if (c == '\\') {
            uint32_t next = peekAt(1);
            if (isClassSetReservedPunctuator(next) || next == 'b') {
                at += 2;
                return next == 'b' ? '\b' : next;
            }
            ++at;
            return parseCharacterEscape(true);
        }
        if (isClassSetSyntaxCharacter(c) || (isDoublePunctuator(c) && peekAt(1) == c)) {
            fail(PrStatus_Syntax);
            return kNone;
        }
        return decode();
    }

    // A class escape as a set, from its backslash: \d, \s, \w, their complements, \p or \P
    // (ecma262/#sec-compiletocharset).
    bool parseSetEscape(ClassSet* out) {
        ++at;
        uint32_t letter = peek();
        ++at;
        uint32_t lower = letter | 0x20;
        if (lower == 'p') {
            PrUnicodePropertySet property = 0;
            if (!parsePropertyEscape(&property))
                return false;
            bool strings = prUnicodePropertyHasStrings(property);
            if (strings && letter == 'P') {
                fail(PrStatus_Syntax);
                return false;
            }
            uint32_t count = prUnicodePropertyRanges(property, nullptr, 0);
            out->ranges.resize(count);
            static_assert(sizeof(PrUnicodeRange) == sizeof(RegexEcmaRange));
            prUnicodePropertyRanges(property, reinterpret_cast<PrUnicodeRange*>(out->ranges.data), count);
            if (strings) {
                RawArray<uint32_t> values{};
                values.resize(prUnicodePropertyStrings(property, nullptr, 0));
                prUnicodePropertyStrings(property, values.data, values.count);
                for (uint32_t i = 0; i < values.count; i += values.data[i] + 1)
                    out->addString(values.data + i + 1, values.data[i]);
                values.reset();
                out->sortStrings();
                out->mayContainStrings = true;
            }
            fold(out);
            if (letter == 'P')
                complement(out);
            return true;
        }
        if (lower == 'd') {
            out->ranges.push({'0', '9'});
        } else if (lower == 's') {
            PrUnicodePropertySet spaces = 0;
            prUnicodePropertyFind("Zs", {}, &spaces);
            uint32_t count = prUnicodePropertyRanges(spaces, nullptr, 0);
            out->ranges.resize(count);
            prUnicodePropertyRanges(spaces, reinterpret_cast<PrUnicodeRange*>(out->ranges.data), count);
            const RegexEcmaRange others[] = {{'\t', '\r'}, {0x2028, 0x2029}, {0xfeff, 0xfeff}};
            out->ranges.append(others, 3);
            mergeRanges(&out->ranges);
        } else {
            // WordCharacters (ecma262/#sec-wordcharacters), with the long s and the Kelvin sign without regard to case.
            const RegexEcmaRange words[] = {{'0', '9'}, {'A', 'Z'}, {'_', '_'}, {'a', 'z'}, {0x17f, 0x17f}, {0x212a, 0x212a}};
            out->ranges.append(words, ignoreCase() ? 6 : 4);
        }
        // Without regard to case, the set is of simple foldings before it is complemented, as an operand of the set
        // operations is (ecma262/#sec-compiletocharset).
        fold(out);
        if (letter != lower)
            complement(out);
        return true;
    }

    // A ClassStringDisjunction (ecma262/#prod-ClassStringDisjunction) after its \q: its strings, of which those of one
    // code point are the set's code points.
    bool parseStringDisjunction(ClassSet* out) {
        if (peek() != '{') {
            fail(PrStatus_Syntax);
            return false;
        }
        ++at;
        RawArray<uint32_t> codePoints{};
        for (;;) {
            codePoints.clear();
            while (!done() && peek() != '|' && peek() != '}') {
                uint32_t c = parseClassSetCharacter();
                if (c == kNone) {
                    codePoints.reset();
                    return false;
                }
                codePoints.push(c);
            }
            if (codePoints.count == 1) {
                out->ranges.push({codePoints.data[0], codePoints.data[0]});
            } else {
                out->addString(codePoints.data, codePoints.count);
                out->mayContainStrings = true;
            }
            if (done()) {
                codePoints.reset();
                fail(PrStatus_Syntax);
                return false;
            }
            ++at;
            if (pattern.data[at - 1] == '}')
                break;
        }
        codePoints.reset();
        mergeRanges(&out->ranges);
        out->sortStrings();
        fold(out);
        return true;
    }

    // A ClassSetOperand (ecma262/#prod-ClassSetOperand): a nested class, a class escape, strings, or a character.
    bool parseClassSetOperand(ClassSet* out) {
        if (peek() == '[')
            return parseNestedClass(out);
        if (peek() == '\\' && peekAt(1) == 'q') {
            at += 2;
            return parseStringDisjunction(out);
        }
        uint32_t next = peekAt(1);
        if (peek() == '\\' && (isClassEscape(next) || next == 'p' || next == 'P'))
            return parseSetEscape(out);
        uint32_t c = parseClassSetCharacter();
        if (c == kNone)
            return false;
        out->ranges.push({c, c});
        fold(out);
        return true;
    }

    // An operand of a ClassUnion (ecma262/#prod-ClassUnion), which may be a ClassSetRange: writes whether it was.
    bool parseUnionOperand(ClassSet* out, bool* range) {
        *range = false;
        uint32_t next = peekAt(1);
        bool character = peek() != '[' && !(peek() == '\\' && (isClassEscape(next) || next == 'p' || next == 'P' || next == 'q'));
        if (!character)
            return parseClassSetOperand(out);
        uint32_t low = parseClassSetCharacter();
        if (low == kNone)
            return false;
        uint32_t high = low;
        if (peek() == '-' && peekAt(1) != '-') {
            ++at;
            high = parseClassSetCharacter();
            if (high == kNone)
                return false;
            if (high < low) {
                fail(PrStatus_Syntax);
                return false;
            }
            *range = true;
        }
        out->ranges.push({low, high});
        fold(out);
        return true;
    }

    // ClassContents (ecma262/#prod-ClassContents) of the v flag: a union, an intersection or a subtraction, up to the
    // class's `]`.
    bool parseClassContents(ClassSet* out) {
        if (peek() == ']')
            return true;
        bool range = false;
        if (!parseUnionOperand(out, &range))
            return false;
        bool intersect = peek() == '&' && peekAt(1) == '&';
        if (intersect || (peek() == '-' && peekAt(1) == '-')) {
            if (range) {
                fail(PrStatus_Syntax);
                return false;
            }
            char op = intersect ? '&' : '-';
            while (peek() == uint32_t(op) && peekAt(1) == uint32_t(op)) {
                at += 2;
                if (intersect && peek() == '&') {
                    fail(PrStatus_Syntax);
                    return false;
                }
                ClassSet operand{};
                if (!parseClassSetOperand(&operand)) {
                    operand.reset();
                    return false;
                }
                out->combine(&operand, intersect);
            }
            if (peek() != ']') {
                fail(PrStatus_Syntax);
                return false;
            }
            return true;
        }
        while (status == PrStatus_Ok && !done() && peek() != ']') {
            if ((peek() == '&' && peekAt(1) == '&') || (peek() == '-' && peekAt(1) == '-')) {
                fail(PrStatus_Syntax);
                return false;
            }
            ClassSet operand{};
            if (!parseUnionOperand(&operand, &range)) {
                operand.reset();
                return false;
            }
            out->gather(&operand);
        }
        out->normalize();
        if (done())
            fail(PrStatus_Syntax);
        return status == PrStatus_Ok;
    }

    // A class from its `[`, with `[^` its complement, which may hold no strings.
    bool parseNestedClass(ClassSet* out) {
        if (++depth > kMaxDepth) {
            fail(PrStatus_Limit);
            return false;
        }
        ++at;
        bool negated = peek() == '^';
        if (negated)
            ++at;
        bool ok = parseClassContents(out);
        --depth;
        if (!ok)
            return false;
        ++at;
        if (negated) {
            if (out->mayContainStrings) {
                fail(PrStatus_Syntax);
                return false;
            }
            complement(out);
        }
        return true;
    }

    // The node of a v flag class: its strings, longest first, then its code points, then the empty string if it holds
    // it, as CompileAtom (ecma262/#sec-compileatom) tries them.
    uint32_t setNode(ClassSet* set) {
        uint32_t n = classNode(false);
        RegexEcmaClass& c = program->classes.data[nodes.data[n].value];
        program->ranges.append(set->ranges.data, set->ranges.count);
        c.count = set->ranges.count;
        if (set->strings.count == 0)
            return n;
        RawArray<uint32_t> items{};
        RawArray<uint32_t> characters{};
        bool empty = false;
        for (uint32_t i = set->strings.count; i-- > 0;) {
            SetString s = set->strings.data[i];
            if (s.count == 0) {
                empty = true;
                continue;
            }
            characters.clear();
            for (uint32_t k = 0; k < s.count; ++k)
                characters.push(charNode(set->pool.data[s.start + k]));
            items.push(list(NodeKind_Concat, characters));
        }
        if (set->ranges.count != 0)
            items.push(n);
        if (empty)
            items.push(node(NodeKind_Empty));
        uint32_t result = list(NodeKind_Alternate, items);
        items.reset();
        characters.reset();
        return result;
    }

    // A CharacterClass (ecma262/#prod-CharacterClass) after its `[`.
    uint32_t parseClass() {
        if (sets) {
            ClassSet set{};
            uint32_t n = parseNestedClass(&set) ? setNode(&set) : kNone;
            set.reset();
            return n;
        }
        ++at;
        bool negated = peek() == '^';
        if (negated)
            ++at;
        uint32_t n = classNode(negated);
        uint32_t index = nodes.data[n].value;
        while (status == PrStatus_Ok && (pendingUnit != kNone || peek() != ']')) {
            ClassAtom low = {};
            if (!parseClassAtom(&low))
                return n;
            if (pendingUnit == kNone && peek() == '-' && peekAt(1) != ']' && at + 1 < pattern.size) {
                ++at;
                ClassAtom high = {};
                if (!parseClassAtom(&high))
                    return n;
                if (low.escape || high.escape) {
                    // Annex B reads a range with a class escape at an end as its ends and a hyphen.
                    if (unicode) {
                        fail(PrStatus_Syntax);
                        return n;
                    }
                    addAtom(index, low);
                    addAtom(index, {'-', false});
                    addAtom(index, high);
                    continue;
                }
                if (high.value < low.value) {
                    fail(PrStatus_Syntax);
                    return n;
                }
                program->ranges.push({low.value, high.value});
                program->classes.data[index].count = program->ranges.count - program->classes.data[index].first;
                continue;
            }
            addAtom(index, low);
        }
        if (status == PrStatus_Ok && peek() != ']')
            fail(PrStatus_Syntax);
        ++at;
        return n;
    }
};

// A compiler of the tree to steps. A node in a lookbehind compiles backward: its sequences in reverse, and each of its
// steps reading before its position.
struct Compiler {
    RegexEcmaProgram* program;
    const Parser* parser;
    RawArray<uint32_t> jumps;
    PrStatus status;

    uint32_t here() const {
        return program->steps.count;
    }

    uint32_t emit(RegexEcmaStep step) {
        if (program->steps.count >= kMaxSteps) {
            status = PrStatus_Limit;
            return here();
        }
        program->steps.push(step);
        return here() - 1;
    }

    void patch(uint32_t step, uint32_t RegexEcmaStep::*field, uint32_t value) {
        if (status == PrStatus_Ok)
            program->steps.data[step].*field = value;
    }

    // CompilePattern (ecma262/#sec-compilepattern): the steps of the whole pattern.
    void compile(uint32_t root) {
        emit({.op = Op_Save, .a = 0});
        compileNode(root, false);
        emit({.op = Op_Save, .a = 1});
        emit({.op = Op_Match});
    }

    // CompileSubpattern (ecma262/#sec-compilesubpattern): a node's steps, which match backward in a lookbehind.
    void compileNode(uint32_t index, bool backward) {
        if (status != PrStatus_Ok)
            return;
        const Node n = parser->nodes.data[index];
        bool ignoreCase = (n.flags & PrRegexFlag_IgnoreCase) != 0;
        bool unicode = (program->flags & PrRegexFlag_Unicode) != 0;
        switch (n.kind) {
            case NodeKind_Empty:
                break;
            case NodeKind_Char:
                if (ignoreCase)
                    emit({.op = Op_Fold, .backward = backward, .flags = n.flags, .a = canonicalize(n.value, unicode)});
                else
                    emit({.op = Op_Char, .backward = backward, .flags = n.flags, .a = n.value});
                break;
            case NodeKind_Any:
                emit({.op = Op_Any, .backward = backward, .flags = n.flags});
                break;
            case NodeKind_Class:
                emit({.op = Op_Class, .backward = backward, .flags = n.flags, .a = n.value});
                break;
            case NodeKind_LineStart:
                emit({.op = Op_LineStart, .flags = n.flags});
                break;
            case NodeKind_LineEnd:
                emit({.op = Op_LineEnd, .flags = n.flags});
                break;
            case NodeKind_WordBoundary:
            case NodeKind_NotWordBoundary:
                emit({.op = Op_WordBoundary, .flags = n.flags, .a = n.kind == NodeKind_NotWordBoundary ? 1u : 0u});
                break;
            case NodeKind_Backref:
                emit({.op = Op_Backref, .backward = backward, .flags = n.flags, .a = n.value, .b = n.count});
                break;
            case NodeKind_Group:
                emit({.op = Op_Save, .a = 2 * n.value + (backward ? 1 : 0)});
                compileNode(n.first, backward);
                emit({.op = Op_Save, .a = 2 * n.value + (backward ? 0 : 1)});
                break;
            case NodeKind_Look: {
                uint32_t look = emit({.op = Op_Look, .a = n.value});
                compileNode(n.first, (n.value & LookFlag_Behind) != 0);
                emit({.op = Op_LookEnd});
                patch(look, &RegexEcmaStep::b, here());
                break;
            }
            case NodeKind_Concat:
                for (uint32_t i = 0; i < n.count; ++i)
                    compileNode(parser->children.data[n.first + (backward ? n.count - 1 - i : i)], backward);
                break;
            case NodeKind_Alternate: {
                // Each alternative but the last splits to itself, preferred, and to the alternatives after it, and all
                // jump to the end.
                uint32_t base = jumps.count;
                for (uint32_t i = 0; i < n.count; ++i) {
                    uint32_t split = kNone;
                    if (i + 1 < n.count)
                        split = emit({.op = Op_Split, .a = here() + 1});
                    compileNode(parser->children.data[n.first + i], backward);
                    if (i + 1 < n.count) {
                        jumps.push(emit({.op = Op_Jump}));
                        patch(split, &RegexEcmaStep::b, here());
                    }
                }
                for (uint32_t j = base; j < jumps.count; ++j)
                    patch(jumps.data[j], &RegexEcmaStep::a, here());
                jumps.count = base;
                break;
            }
            case NodeKind_Repeat: {
                if (n.maximum == 0)
                    break;
                uint32_t count = program->groups * 2 + program->registers;
                program->registers += 2;
                emit({.op = Op_Zero, .a = count});
                uint32_t test = emit({
                    .op = Op_RepeatTest,
                    .greedy = n.greedy,
                    .a = count,
                    .b = n.minimum,
                    .c = n.maximum,
                });
                emit({.op = Op_Mark, .a = count + 1});
                if (n.parenCount != 0)
                    emit({.op = Op_Clear, .a = 2 * (n.parenFirst + 1), .b = 2 * (n.parenFirst + n.parenCount + 1)});
                compileNode(n.first, backward);
                emit({.op = Op_RepeatNext, .a = count, .b = count + 1, .c = n.minimum, .d = test});
                patch(test, &RegexEcmaStep::d, here());
                break;
            }
            default:
                break;
        }
    }
};

// A choice that the matcher can go back to: where it goes on, at what position, and how much of the trail it keeps.
struct Choice {
    uint32_t step;
    uint32_t position;
    uint32_t trail;
};

// A change to the state, which going back undoes.
struct Undo {
    uint32_t index;
    uint32_t value;
};

// What a run of the steps ends in.
enum {
    RunResult_Fail,
    RunResult_Succeed,
    RunResult_Interrupted,
    RunResult_Exhausted,
};
typedef uint8_t RunResult;

template <typename Text>
struct Matcher {
    const RegexEcmaProgram* program;
    const Text* text;
    bool whole;
    const PrRegexSearchOptions* PR_NULLABLE options;
    size_t backtrackLimit;          // the most bytes that the choices and the trail may take
    uint32_t work;
    RawArray<uint32_t> state;
    RawArray<Undo> trail;
    RawArray<Choice> choices;

    void set(uint32_t index, uint32_t value) {
        if (state.data[index] == value)
            return;
        trail.push({index, state.data[index]});
        state.data[index] = value;
    }

    void undo(uint32_t to) {
        while (trail.count > to) {
            const Undo& u = trail.last();
            state.data[u.index] = u.value;
            trail.pop();
        }
    }

    bool flag(PrRegexFlags f) const {
        return (program->flags & f) != 0;
    }

    // Reads the element after `position`, or before it if `backward`, and moves past it. Returns false at the end.
    bool read(uint32_t* position, bool backward, uint32_t* out) const {
        if (backward) {
            if (*position == 0)
                return false;
            *position -= text->previous(*position, out);
            return true;
        }
        if (*position >= text->size())
            return false;
        *position += text->next(*position, out);
        return true;
    }

    bool classTakesRaw(const RegexEcmaClass& c, uint32_t element) const {
        // The class's ranges are in order and apart (sortClassRanges), so the one that may hold the element is the last
        // that starts at or before it.
        const RegexEcmaRange* ranges = program->ranges.data + c.first;
        uint32_t after = partitionPoint(0, c.count, [&](uint32_t i) { return ranges[i].low <= element; });
        if (after != 0 && element <= ranges[after - 1].high)
            return true;
        return (c.space && isSpace(element)) || (c.notSpace && !isSpace(element));
    }

    // CharacterSetMatcher (ecma262/#sec-runtime-semantics-charactersetmatcher-abstract-operation): whether the class
    // holds an element equal to `element` in its canonical case, if `flags` ignore case.
    bool classTakes(uint32_t index, uint32_t element, PrRegexFlags flags) const {
        const RegexEcmaClass& c = program->classes.data[index];
        bool found = classTakesRaw(c, element);
        if (!found && (flags & PrRegexFlag_IgnoreCase) != 0) {
            bool unicode = flag(PrRegexFlag_Unicode);
            uint32_t canonical = canonicalize(element, unicode);
            // The elements with the same canonical case are among those with the same simple folding.
            for (uint32_t other = prUnicodeCaseOrbitNext(element); other != element && !found;
                    other = prUnicodeCaseOrbitNext(other))
                found = canonicalize(other, unicode) == canonical && classTakesRaw(c, other);
        }
        return found != c.negated;
    }

    bool wordAt(uint32_t position, bool before, PrRegexFlags flags) const {
        uint32_t element = 0;
        uint32_t at = position;
        return read(&at, before, &element) && isWordElement(element, flags);
    }

    // BackreferenceMatcher (ecma262/#sec-backreference-matcher): takes what the group matched, or by its name what the
    // group of the name that took part matched, and nothing if none did.
    bool backreference(uint32_t* position, uint32_t group, bool byName, bool backward, PrRegexFlags flags) const {
        if (byName) {
            for (uint32_t g = program->sameName.data[group]; state.data[2 * group] == kNone && g != group;
                    g = program->sameName.data[g]) {
                if (state.data[2 * g] != kNone && state.data[2 * g + 1] != kNone)
                    group = g;
            }
        }
        uint32_t start = state.data[2 * group];
        uint32_t end = state.data[2 * group + 1];
        if (start == kNone || end == kNone)
            return true;
        bool ignoreCase = (flags & PrRegexFlag_IgnoreCase) != 0;
        bool unicode = flag(PrRegexFlag_Unicode);
        // The group's elements against the subject's, one by one, from the group's start forward or from its end back.
        // Each side steps by its own elements' sizes, which differ where the same unit is half of a pair on one side
        // and a lone surrogate on the other, or where case folding pairs code points of different sizes, so the match
        // ends where the subject's elements do.
        uint32_t a = backward ? end : start;
        uint32_t b = *position;
        while (backward ? a > start : a < end) {
            uint32_t x = 0;
            uint32_t y = 0;
            if (backward)
                a -= text->previous(a, &x);
            else
                a += text->next(a, &x);
            if (!read(&b, backward, &y))
                return false;
            if (x != y && (!ignoreCase || canonicalize(x, unicode) != canonicalize(y, unicode)))
                return false;
        }
        *position = b;
        return true;
    }

    // Runs the steps from `step` at `position` until a Match or a LookEnd, going back to the choices above `base`.
    RunResult run(uint32_t step, uint32_t position, uint32_t base) {
        const RegexEcmaStep* steps = program->steps.data;
        bool unicode = flag(PrRegexFlag_Unicode);
        for (;;) {
            if (++work % kInterruptInterval == 0) {
                if (options != nullptr && options->interruptFn != nullptr && options->interruptFn(options->context))
                    return RunResult_Interrupted;
                if (size_t(choices.count) * sizeof(Choice) + size_t(trail.count) * sizeof(Undo) > backtrackLimit)
                    return RunResult_Exhausted;
            }
            const RegexEcmaStep& s = steps[step];
            bool ok = true;
            switch (s.op) {
                case Op_Char:
                case Op_Fold:
                case Op_Class:
                case Op_Any: {
                    uint32_t element = 0;
                    ok = read(&position, s.backward, &element);
                    if (ok && s.op == Op_Char)
                        ok = element == s.a;
                    else if (ok && s.op == Op_Fold)
                        ok = canonicalize(element, unicode) == s.a;
                    else if (ok && s.op == Op_Class)
                        ok = classTakes(s.a, element, s.flags);
                    else if (ok)
                        ok = (s.flags & PrRegexFlag_DotAll) != 0 || !isLineTerminator(element);
                    ++step;
                    break;
                }
                case Op_LineStart: {
                    uint32_t element = 0;
                    uint32_t at = position;
                    ok = position == 0 || ((s.flags & PrRegexFlag_Multiline) != 0 && read(&at, true, &element) &&
                        isLineTerminator(element));
                    ++step;
                    break;
                }
                case Op_LineEnd: {
                    uint32_t element = 0;
                    uint32_t at = position;
                    ok = position == text->size() ||
                        ((s.flags & PrRegexFlag_Multiline) != 0 && read(&at, false, &element) &&
                            isLineTerminator(element));
                    ++step;
                    break;
                }
                case Op_WordBoundary:
                    ok = (wordAt(position, true, s.flags) != wordAt(position, false, s.flags)) != (s.a != 0);
                    ++step;
                    break;
                case Op_Backref:
                    ok = backreference(&position, s.a, s.b != 0, s.backward, s.flags);
                    ++step;
                    break;
                case Op_Save:
                    set(s.a, position);
                    ++step;
                    break;
                case Op_Clear:
                    for (uint32_t i = s.a; i < s.b; ++i)
                        set(i, kNone);
                    ++step;
                    break;
                case Op_Split:
                    choices.push({s.b, position, trail.count});
                    step = s.a;
                    break;
                case Op_Jump:
                    step = s.a;
                    break;
                case Op_Zero:
                    set(s.a, 0);
                    ++step;
                    break;
                case Op_Mark:
                    set(s.a, position);
                    ++step;
                    break;
                case Op_RepeatTest: {
                    uint32_t count = state.data[s.a];
                    if (count < s.b) {
                        ++step;
                    } else if (s.c != kInfinite && count >= s.c) {
                        step = s.d;
                    } else if (s.greedy) {
                        choices.push({s.d, position, trail.count});
                        ++step;
                    } else {
                        choices.push({step + 1, position, trail.count});
                        step = s.d;
                    }
                    break;
                }
                case Op_RepeatNext: {
                    uint32_t count = state.data[s.a];
                    // A repetition past the minimum that matched nothing fails, so that an empty loop ends.
                    ok = !(count >= s.c && position == state.data[s.b]);
                    if (ok) {
                        set(s.a, count + 1);
                        step = s.d;
                    }
                    break;
                }
                case Op_Look: {
                    uint32_t mark = trail.count;
                    uint32_t below = choices.count;
                    RunResult inner = run(step + 1, position, below);
                    if (inner == RunResult_Interrupted || inner == RunResult_Exhausted)
                        return inner;
                    // A lookaround is atomic: the choices inside it are gone once it has matched.
                    choices.count = below;
                    bool negative = (s.a & LookFlag_Negative) != 0;
                    if (negative || inner == RunResult_Fail)
                        undo(mark);
                    ok = (inner == RunResult_Succeed) != negative;
                    step = s.b;
                    break;
                }
                case Op_LookEnd:
                    return RunResult_Succeed;
                case Op_Match:
                    if (!whole || position == text->size())
                        return RunResult_Succeed;
                    ok = false;
                    break;
                default:
                    ok = false;
                    break;
            }
            if (ok)
                continue;
            if (choices.count == base)
                return RunResult_Fail;
            Choice choice = choices.last();
            choices.pop();
            undo(choice.trail);
            step = choice.step;
            position = choice.position;
        }
    }

    // Whether a match can start with the element (RegexEcmaProgram::hasFirst).
    bool startsMatch(uint32_t element) const {
        if (element < 128)
            return (program->firstAscii[element >> 6] >> (element & 63) & 1) != 0;
        const RawArray<RegexEcmaRange>& ranges = program->firstRanges;
        uint32_t after = partitionPoint(0, ranges.count, [&](uint32_t i) { return ranges.data[i].low <= element; });
        return after != 0 && element <= ranges.data[after - 1].high;
    }

    PrRegexOutcome search(uint32_t start, bool anchored, PrRegexGroup* PR_NULLABLE out, uint32_t capacity) {
        uint32_t size = program->groups * 2 + program->registers;
        state.resize(size);
        for (uint32_t at = start; at <= text->size();) {
            if (program->hasFirst && !anchored) {
                // A match that cannot be empty starts with one of the first elements, so the positions before one are
                // passed over without a run, and none can start at the end.
                uint32_t element = 0;
                while (at < text->size()) {
                    uint32_t step = text->next(at, &element);
                    if (startsMatch(element))
                        break;
                    at += step;
                }
                if (at == text->size())
                    break;
            }
            for (uint32_t i = 0; i < size; ++i)
                state.data[i] = i < program->groups * 2 ? kNone : 0;
            trail.clear();
            choices.clear();
            RunResult result = run(0, at, 0);
            if (result == RunResult_Interrupted)
                return PrRegexOutcome_Interrupted;
            if (result == RunResult_Exhausted)
                return PrRegexOutcome_Exhausted;
            if (result == RunResult_Succeed) {
                for (uint32_t g = 0; g < program->groups && g < capacity; ++g) {
                    uint32_t from = state.data[2 * g];
                    uint32_t to = state.data[2 * g + 1];
                    bool set = from != kNone && to != kNone;
                    out[g] = set ? PrRegexGroup{from, to} : PrRegexGroup{kPrRegexGroupNone, kPrRegexGroupNone};
                }
                return PrRegexOutcome_Match;
            }
            if (anchored || at == text->size())
                break;
            uint32_t element = 0;
            at += text->next(at, &element);
        }
        return PrRegexOutcome_NoMatch;
    }

    void reset() {
        state.reset();
        trail.reset();
        choices.reset();
    }
};

template <typename Text>
PrRegexOutcome searchText(const RegexEcmaProgram* program, const Text& text, uint32_t start, bool anchored, bool whole,
        const PrRegexSearchOptions* PR_NULLABLE options, PrRegexGroup* PR_NULLABLE out, uint32_t capacity) {
    size_t backtrackLimit = kPrRegexMaxBacktrackBytes;
    if (options != nullptr && options->maxBacktrackBytes != 0)
        backtrackLimit = options->maxBacktrackBytes;
    Matcher<Text> m = {
        .program = program,
        .text = &text,
        .whole = whole,
        .options = options,
        .backtrackLimit = backtrackLimit,
    };
    PrRegexOutcome outcome = m.search(start, anchored, out, capacity);
    m.reset();
    return outcome;
}

// The elements that a node's matches can start with, for the search's prefilter: `ranges`, unless `any` says that the
// node may start with any element, and whether it can match nothing, which lets what follows it start the match.
struct FirstSet {
    RawArray<RegexEcmaRange> ranges;
    bool any;
    bool empty;
};

// Adds what a node's matches can start with to `out`, from the parse tree: an assertion or a lookaround takes nothing,
// and a backreference, a dot, or an element compared without regard to case can start with anything.
void firstOf(const Parser& parser, const RegexEcmaProgram* program, uint32_t index, FirstSet* out) {
    if (out->any || index == kNone)
        return;
    const Node& n = parser.nodes.data[index];
    switch (n.kind) {
        case NodeKind_Empty:
        case NodeKind_LineStart:
        case NodeKind_LineEnd:
        case NodeKind_WordBoundary:
        case NodeKind_NotWordBoundary:
        case NodeKind_Look:
            out->empty = true;
            return;
        case NodeKind_Char:
            if ((n.flags & PrRegexFlag_IgnoreCase) != 0)
                out->any = true;
            else
                out->ranges.push({n.value, n.value});
            return;
        case NodeKind_Class: {
            const RegexEcmaClass& c = program->classes.data[n.value];
            if (c.negated || c.space || c.notSpace || (n.flags & PrRegexFlag_IgnoreCase) != 0) {
                out->any = true;
                return;
            }
            out->ranges.append(program->ranges.data + c.first, c.count);
            return;
        }
        case NodeKind_Group:
            firstOf(parser, program, n.first, out);
            return;
        case NodeKind_Repeat: {
            bool outer = out->empty;
            out->empty = false;
            firstOf(parser, program, n.first, out);
            out->empty = outer || out->empty || n.minimum == 0;
            return;
        }
        case NodeKind_Concat: {
            for (uint32_t i = 0; i < n.count && !out->any; ++i) {
                out->empty = false;
                firstOf(parser, program, parser.children.data[n.first + i], out);
                if (!out->empty)
                    return;
            }
            return;
        }
        case NodeKind_Alternate: {
            bool empty = false;
            for (uint32_t i = 0; i < n.count && !out->any; ++i) {
                out->empty = false;
                firstOf(parser, program, parser.children.data[n.first + i], out);
                empty = empty || out->empty;
            }
            out->empty = empty;
            return;
        }
        default:
            out->any = true;
            return;
    }
}

// Finds the elements that the pattern's matches start with, if a match cannot be empty and they are known.
void computeFirst(const Parser& parser, uint32_t root, RegexEcmaProgram* program) {
    FirstSet first = {};
    firstOf(parser, program, root, &first);
    if (!first.any && !first.empty) {
        first.ranges.resize(mergeRanges(first.ranges.data, first.ranges.count));
        program->hasFirst = true;
        for (uint32_t i = 0; i < first.ranges.count; ++i) {
            RegexEcmaRange r = first.ranges.data[i];
            for (uint32_t c = r.low; c <= r.high && c < 128; ++c)
                program->firstAscii[c >> 6] |= uint64_t(1) << (c & 63);
            if (r.high >= 128)
                program->firstRanges.push({r.low < 128 ? 128 : r.low, r.high});
        }
    }
    first.ranges.reset();
}

// Links each group to the next of its name, in a ring, and an unnamed group to itself: each group's earlier one links
// to it, and the first of a name to the last.
void linkSameNames(RegexEcmaProgram* program, const GroupNames& names) {
    uint32_t count = program->names.count;
    program->sameName.resize(count);
    for (uint32_t g = 0; g < count; ++g)
        program->sameName.data[g] = g;
    for (uint32_t g = 0; g < count; ++g) {
        uint32_t before = names.earlier.data[g];
        if (before != kNone)
            program->sameName.data[before] = g;
    }
    for (uint32_t g = 0; g < count; ++g) {
        uint32_t first = names.first.data[g];
        if (first != kNone && program->sameName.data[g] == g && first != g)
            program->sameName.data[g] = first;
    }
}

// Puts each class's ranges in order and joins those that overlap or touch, which a match then searches.
void sortClassRanges(RegexEcmaProgram* program) {
    for (uint32_t i = 0; i < program->classes.count; ++i) {
        RegexEcmaClass& c = program->classes.data[i];
        c.count = mergeRanges(program->ranges.data + c.first, c.count);
    }
}

} // namespace

PrStatus regexEcmaCompile(PrStringView pattern, PrRegexFlags flags, RegexEcmaProgram* program) {
    // The v flag is Unicode mode too.
    if ((flags & PrRegexFlag_UnicodeSets) != 0)
        flags |= PrRegexFlag_Unicode;
    program->flags = flags;
    program->names.push(prRawStringNull());
    Parser parser = {
        .pattern = pattern,
        .flags = flags,
        .unicode = (flags & PrRegexFlag_Unicode) != 0,
        .sets = (flags & PrRegexFlag_UnicodeSets) != 0,
        .pendingUnit = kNone,
        .program = program,
    };
    // Group 0, the whole match, is in no alternative, and has no name.
    parser.pathStarts.push(0);
    parser.pathStarts.push(0);
    parser.groupNames.add(program->names);
    uint32_t root = parser.parse();
    PrStatus status = parser.status;
    program->groups = program->names.count;
    if (status == PrStatus_Ok) {
        sortClassRanges(program);
        linkSameNames(program, parser.groupNames);
        computeFirst(parser, root, program);
    }
    if (status == PrStatus_Ok) {
        Compiler compiler = {.program = program, .parser = &parser};
        compiler.compile(root);
        status = compiler.status;
        compiler.jumps.reset();
    }
    parser.nodes.reset();
    parser.children.reset();
    for (uint32_t i = 0; i < parser.references.count; ++i)
        prRawStringReset(&parser.references.data[i].name);
    parser.references.reset();
    parser.alternatives.reset();
    parser.universe.reset();
    parser.paths.reset();
    parser.pathStarts.reset();
    parser.groupNames.reset();
    if (status != PrStatus_Ok)
        regexEcmaReset(program);
    return status;
}

void regexEcmaReset(RegexEcmaProgram* program) {
    program->steps.reset();
    program->ranges.reset();
    program->classes.reset();
    for (uint32_t i = 0; i < program->names.count; ++i)
        prRawStringReset(&program->names.data[i]);
    program->names.reset();
    program->sameName.reset();
    program->firstRanges.reset();
}

PrRegexOutcome regexEcmaSearch(const RegexEcmaProgram* program, const RegexUtf8Text& text, uint32_t start, bool anchored,
        bool whole, const PrRegexSearchOptions* PR_NULLABLE options, PrRegexGroup* PR_NULLABLE out, uint32_t capacity) {
    return searchText(program, text, start, anchored, whole, options, out, capacity);
}

PrRegexOutcome regexEcmaSearch(const RegexEcmaProgram* program, const RegexWtf8UnitText& text, uint32_t start, bool anchored,
        bool whole, const PrRegexSearchOptions* PR_NULLABLE options, PrRegexGroup* PR_NULLABLE out, uint32_t capacity) {
    return searchText(program, text, start, anchored, whole, options, out, capacity);
}

} // namespace pr_impl

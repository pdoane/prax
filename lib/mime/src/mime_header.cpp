// Header field values: unstructured text (RFC 2047), address lists and message identifiers (RFC 5322 sections 3.4 and
// 3.6.4), dates (RFC 5322 section 3.3), parameters (RFC 2045 section 5.1 and RFC 2231), and authentication results (RFC
// 8601).

#include "pr/mime_header.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/random.h"
#include "pr/raw_array.h"
#include "pr/sort.h"
#include "pr/span.h"
#include "pr/string_ops.h"

#include "mime/src/mime_text.h"

namespace pr_impl {

// The mailboxes of an address list. Its views point into the arena.
struct MimeAddressList {
    Arena arena;
    RawArray<PrMimeAddress> items;
};

// A field's leading word and its parameters. Its views point into the arena.
struct MimeParameterList {
    Arena arena;
    PrStringView value;
    RawArray<PrMimeParameter> items;
};

// A server's authentication results. Its views point into the arena, and each result's properties are a range of
// `properties`.
struct MimeAuthResults {
    Arena arena;
    PrStringView server;
    RawArray<PrMimeAuthResult> items;
    RawArray<PrMimeAuthProperty> properties;
};

namespace {

// The longest run of text without a space that the writers write as it is. A longer one, which no fold can break, goes
// as encoded words, so that no line passes RFC 5322's limit of 998 characters (section 2.1.1).
constexpr size_t kMaxPlainRun = 900;

// The line length that the writers keep to where possible (RFC 5322 section 2.1.1).
constexpr uint32_t kLineLimit = 78;

// The longest address that a written header holds, with room on its line for the field's name and the angle brackets,
// and for a display name before it, which goes as encoded words when it would not fit beside it. The longest address
// that SMTP carries is 254 bytes (RFC 5321 section 4.5.3.1.3).
constexpr size_t kMaxAddressChars = 890;

// The most percent-encoded characters in one section of an encoded parameter, which keeps each section's line within
// the limit (RFC 2231 section 3).
constexpr size_t kSectionChars = 50;

bool isAscii(PrStringView text) {
    for (char c : text) {
        if (uint8_t(c) > 127)
            return false;
    }
    return true;
}

// RFC 5322's atext: the characters allowed in an atom (RFC 5322 section 3.2.3).
bool isAtomText(char c) {
    constexpr PrStringView kSymbols = "!#$%&'*+-/=?^_`{|}~";
    return prAsciiIsLetter(c) || prAsciiIsDigit(c) || prStringFindByte(kSymbols, c) != kSymbols.size;
}

// RFC 2231's attribute characters, which an encoded value writes without percent-encoding (RFC 2231 section 7).
bool isAttributeChar(char c) {
    return mimeIsTokenChar(c) && c != '*' && c != '\'' && c != '%';
}

// ---------------------------------------------------------------------------------------------------------------------
// Comments, quoted strings and phrases

// Returns the index after the comment that starts with the "(" at `at`, or the end of `text` if the comment is not
// closed. Comments nest, and a backslash escapes the next character (RFC 5322 section 3.2.2).
size_t skipComment(PrStringView text, size_t at) {
    uint32_t depth = 0;
    for (; at < text.size; ++at) {
        char c = text.data[at];
        if (c == '\\')
            ++at;
        else if (c == '(')
            ++depth;
        else if (c == ')' && --depth == 0)
            return at + 1;
    }
    return text.size;
}

// Returns the index after the quoted string that starts with the quote at `at`, or the end of `text` if the string is
// not closed. If `content` is not null, appends the string's content to it, without the quotes, escapes and line
// breaks.
size_t skipQuoted(PrStringView text, size_t at, PrTextBuffer* PR_NULLABLE content) {
    for (++at; at < text.size; ++at) {
        char c = text.data[at];
        if (c == '"')
            return at + 1;
        if (c == '\\' && at + 1 < text.size)
            c = text.data[++at];
        if (content != nullptr && c != '\r' && c != '\n')
            prTextBufferAppendChar(content, c);
    }
    return text.size;
}

// Returns the index after the domain literal that starts with the "[" at `at`, as in "user@[IPv6:::1]", or the end of
// `text` if it is not closed. A backslash escapes the next character (RFC 5322 section 4.4).
size_t skipDomainLiteral(PrStringView text, size_t at) {
    for (++at; at < text.size; ++at) {
        if (text.data[at] == '\\')
            ++at;
        else if (text.data[at] == ']')
            return at + 1;
    }
    return text.size;
}

// Returns the index after the comment, quoted string or domain literal at `at`, or otherwise after the single character
// there.
size_t skipItem(PrStringView text, size_t at) {
    if (text.data[at] == '"')
        return skipQuoted(text, at, nullptr);
    if (text.data[at] == '(')
        return skipComment(text, at);
    if (text.data[at] == '[')
        return skipDomainLiteral(text, at);
    return at + 1;
}

bool hasControl(PrStringView text) {
    for (char c : text) {
        if (uint8_t(c) < 0x20 || uint8_t(c) == 0x7f)
            return true;
    }
    return false;
}

// Returns true if `text` is a dot-atom (RFC 5322 section 3.2.3), whose atoms may hold UTF-8 (RFC 6532 section 3.2).
bool isDotAtom(PrStringView text) {
    if (text.size == 0 || text.data[0] == '.' || text.data[text.size - 1] == '.')
        return false;
    for (size_t i = 0; i < text.size; ++i) {
        char c = text.data[i];
        if (c == '.' ? text.data[i - 1] == '.' : !isAtomText(c) && uint8_t(c) < 0x80)
            return false;
    }
    return true;
}

// Returns true if `text` is one quoted string, or one domain literal if `open` is '[', closed at its end, without
// control characters.
bool isEnclosed(PrStringView text, char open) {
    if (text.size < 2 || text.data[0] != open || hasControl(text))
        return false;
    size_t end = open == '[' ? skipDomainLiteral(text, 0) : skipQuoted(text, 0, nullptr);
    return end == text.size && text.data[end - 1] == (open == '[' ? ']' : '"') && !(end >= 3 && text.data[end - 2] == '\\');
}

// Appends `text` to `out` without comments, and without whitespace outside quoted strings, which is how an addr-spec or
// a token is normalized.
void appendWithoutSpace(PrStringView text, PrTextBuffer* out) {
    for (size_t at = 0; at < text.size;) {
        char c = text.data[at];
        if (c == '(') {
            at = skipComment(text, at);
        } else if (c == '"') {
            size_t end = skipQuoted(text, at, nullptr);
            prTextBufferAppend(out, prStringSlice(text, at, end - at));
            at = end;
        } else {
            if (!mimeIsFoldSpace(c))
                prTextBufferAppendChar(out, c);
            ++at;
        }
    }
}

// Appends the addr-spec in `text` to `out` without its comments, and without the whitespace beside its dots and at
// sign, which the obsolete syntax allows there (RFC 5322 section 4.4). Whitespace anywhere else parts what no addr-spec
// holds, as in "a@b.com bob", so a run of it stays as one space, which keeps the text from naming another mailbox.
void appendAddressText(PrStringView text, PrTextBuffer* out) {
    bool gap = false;
    for (size_t at = 0; at < text.size;) {
        char c = text.data[at];
        if (c == '(' || mimeIsFoldSpace(c)) {
            at = c == '(' ? skipComment(text, at) : at + 1;
            gap = true;
            continue;
        }
        PrStringView held = prTextBufferView(out);
        bool joined = held.size == 0 || held.data[held.size - 1] == '.' || held.data[held.size - 1] == '@' ||
            c == '.' || c == '@';
        if (gap && !joined)
            prTextBufferAppendChar(out, ' ');
        gap = false;
        if (c == '"') {
            size_t end = skipQuoted(text, at, nullptr);
            prTextBufferAppend(out, prStringSlice(text, at, end - at));
            at = end;
        } else {
            prTextBufferAppendChar(out, c);
            ++at;
        }
    }
}

// Appends the phrase in `text` to `out` as a UTF-8 display name: quoted strings lose their quotes, comments are
// removed, each run of whitespace becomes one space, and encoded words are decoded.
void appendPhrase(PrStringView text, PrTextBuffer* out) {
    PrTextBuffer raw = {};
    bool space = false;
    for (size_t at = 0; at < text.size;) {
        char c = text.data[at];
        if (mimeIsFoldSpace(c)) {
            space = true;
            ++at;
            continue;
        }
        if (space && raw.size != 0)
            prTextBufferAppendChar(&raw, ' ');
        space = false;
        if (c == '(') {
            at = skipComment(text, at);
            space = true;
        } else if (c == '"') {
            at = skipQuoted(text, at, &raw);
        } else {
            prTextBufferAppendChar(&raw, c);
            ++at;
        }
    }
    mimeDecodeText(prTextBufferView(&raw), out);
    prTextBufferReset(&raw);
}

// Returns the content of the last comment in `text`, or the null view if there is none.
PrStringView lastComment(PrStringView text) {
    PrStringView found = {};
    for (size_t at = 0; at < text.size;) {
        if (text.data[at] != '(') {
            at = skipItem(text, at);
            continue;
        }
        size_t end = skipComment(text, at);
        size_t contentEnd = text.data[end - 1] == ')' ? end - 1 : end;
        found = prStringSlice(text, at + 1, contentEnd - at - 1);
        at = end;
    }
    return found;
}

// Returns true if `name` is atoms and spaces, which a phrase writes as they are.
bool isAtoms(PrStringView name) {
    if (name.size == 0 || name.data[0] == ' ' || name.data[name.size - 1] == ' ')
        return false;
    for (char c : name) {
        if (!isAtomText(c) && c != ' ')
            return false;
    }
    return true;
}

// Returns true if `name` goes as encoded words: if it is not ASCII, looks like an encoded word, or is longer, written
// as it is, than `room`. Encoded words fold between them (RFC 2047 section 2), so a long name keeps its lines within
// RFC 5322's limit, which a name written as it is, with what follows it on its line, might pass.
bool phraseNeedsWords(PrStringView name, size_t room) {
    size_t quoted = name.size + 2;
    for (char c : name)
        quoted += c == '"' || c == '\\' ? 1 : 0;
    size_t plain = isAtoms(name) ? name.size : quoted;
    return !isAscii(name) || prStringFind(name, "=?") != name.size || plain > room;
}

// Appends `name`, which needs no encoded words (phraseNeedsWords), as a phrase: unchanged if it is atoms and spaces,
// and otherwise as a quoted string that escapes its quotes and backslashes.
void appendPlainPhrase(PrStringView name, PrTextBuffer* out) {
    if (isAtoms(name)) {
        prTextBufferAppend(out, name);
        return;
    }
    prTextBufferAppendChar(out, '"');
    for (char c : name) {
        if (c == '"' || c == '\\')
            prTextBufferAppendChar(out, '\\');
        if (c != '\r' && c != '\n')
            prTextBufferAppendChar(out, c);
    }
    prTextBufferAppendChar(out, '"');
}

// ---------------------------------------------------------------------------------------------------------------------
// Addresses

// What an address that is not an addr-spec leaves out as it is written into an address field: what would end it or the
// field, and what would open a quoted string, a comment or a group that swallows the addresses after it.
constexpr PrStringView kAddressExcluded = "<>,\"():; ";

// Appends `address` as an addr-spec (RFC 5322 section 3.4.1) that names the same mailbox: its local part as a dot-atom
// or a quoted string, quoted if it needs to be, and its domain as a dot-atom or a domain literal. Control characters
// are left out, and so is what would end the address or open what swallows the addresses after it, in an address
// without an "@" or a domain that is neither.
void appendAddrSpec(PrStringView address, PrTextBuffer* out) {
    size_t at = prStringFindLastByte(address, '@');
    if (at == address.size) {
        mimeAppendToken(address, kAddressExcluded, out);
        return;
    }
    PrStringView local = prStringHead(address, at);
    PrStringView domain = prStringFrom(address, at + 1);
    if (isDotAtom(local) || isEnclosed(local, '"')) {
        prTextBufferAppend(out, local);
    } else {
        // A local part with characters that an atom cannot hold, as "john smith", is one quoted string.
        PrTextBuffer content = {};
        if (local.size >= 2 && local.data[0] == '"')
            skipQuoted(local, 0, &content);
        else
            prTextBufferAppend(&content, local);
        prTextBufferAppendChar(out, '"');
        for (char c : prTextBufferView(&content)) {
            if (c == '"' || c == '\\')
                prTextBufferAppendChar(out, '\\');
            if (uint8_t(c) >= 0x20 && uint8_t(c) != 0x7f)
                prTextBufferAppendChar(out, c);
        }
        prTextBufferAppendChar(out, '"');
        prTextBufferReset(&content);
    }
    prTextBufferAppendChar(out, '@');
    if (isDotAtom(domain) || isEnclosed(domain, '['))
        prTextBufferAppend(out, domain);
    else
        mimeAppendToken(domain, kAddressExcluded, out);
}

// Adds the mailbox in `item`, which belongs to group `group`, to `list` if it has an address.
void readMailbox(MimeAddressList* list, PrStringView item, PrStringView group) {
    // Find the angle-bracketed address, outside quoted strings and comments, if there is one.
    size_t open = 0;
    while (open < item.size && item.data[open] != '<')
        open = skipItem(item, open);
    PrTextBuffer name = {};
    PrTextBuffer address = {};
    if (open < item.size) {
        appendPhrase(prStringHead(item, open), &name);
        size_t close = open + 1;
        while (close < item.size && item.data[close] != '>')
            close = item.data[close] == '"' ? skipQuoted(item, close, nullptr) : close + 1;
        appendAddressText(prStringSlice(item, open + 1, (close < item.size ? close : item.size) - open - 1), &address);
    } else {
        appendAddressText(item, &address);
        PrStringView comment = lastComment(item);
        if (!comment.isNull())
            mimeDecodeText(comment, &name);
    }
    PrStringView spec = prTextBufferView(&address);
    // An obsolete route, as in "<@relay.example:user@example.com>", is not part of the address (RFC 5322 section 4.4).
    if (spec.size != 0 && spec.data[0] == '@') {
        size_t colon = prStringFindByte(spec, ':');
        spec = colon < spec.size ? prStringFrom(spec, colon + 1) : PrStringView("");
    }
    if (spec.size != 0) {
        list->items.push(PrMimeAddress{
            .name = mimeKeep(&list->arena, name.size != 0 ? prTextBufferView(&name) : PrStringView("")),
            .address = mimeKeep(&list->arena, spec),
            .group = group,
        });
    }
    prTextBufferReset(&name);
    prTextBufferReset(&address);
}

void readAddressList(MimeAddressList* list, PrStringView value) {
    PrStringView group = "";
    bool inGroup = false;
    bool inAngle = false;
    size_t itemStart = 0;
    for (size_t at = 0; at <= value.size;) {
        if (at < value.size && (value.data[at] == '"' || value.data[at] == '(' || value.data[at] == '[')) {
            at = skipItem(value, at);
            continue;
        }
        char c = at < value.size ? value.data[at] : ',';
        if (c == '<')
            inAngle = true;
        else if (c == '>')
            inAngle = false;
        if (!inAngle && c == ':' && !inGroup) {
            // A group: its display name, then its mailboxes up to the semicolon (RFC 5322 section 3.4).
            PrTextBuffer name = {};
            appendPhrase(prStringSlice(value, itemStart, at - itemStart), &name);
            group = mimeKeep(&list->arena, name.size != 0 ? prTextBufferView(&name) : PrStringView(""));
            prTextBufferReset(&name);
            inGroup = true;
            itemStart = at + 1;
        } else if (!inAngle && (c == ',' || (c == ';' && inGroup))) {
            size_t end = at < value.size ? at : value.size;
            readMailbox(list, prStringSlice(value, itemStart, end - itemStart), group);
            if (c == ';') {
                inGroup = false;
                group = "";
            }
            itemStart = at + 1;
        } else if (at == value.size) {
            readMailbox(list, prStringFrom(value, itemStart), group);
        }
        ++at;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Parameters

// A parameter as written, before RFC 2231 sections are joined. Its views point into the field's value or the list's
// arena.
struct RawParameter {
    PrStringView base;          // the lowercase name without its section number or `*`
    int32_t section;            // the section number, or -1 for an unsectioned parameter
    bool extended;              // percent-encoded; the first section starts with the charset
    PrStringView value;         // with quotes and escapes removed
};

// Appends `text`, percent-decoded, to `out`.
void appendPercentDecoded(PrStringView text, PrTextBuffer* out) {
    for (size_t i = 0; i < text.size; ++i) {
        int high = text.data[i] == '%' && i + 2 < text.size ? mimeHexValue(text.data[i + 1]) : -1;
        int low = high >= 0 ? mimeHexValue(text.data[i + 2]) : -1;
        if (high >= 0 && low >= 0) {
            prTextBufferAppendChar(out, char(high << 4 | low));
            i += 2;
        } else {
            prTextBufferAppendChar(out, text.data[i]);
        }
    }
}

// Splits the lowercase name `lower` into its base, its section number and its encoded flag (RFC 2231 sections 3 and 4).
void splitName(PrStringView lower, RawParameter* out) {
    if (lower.size != 0 && lower.data[lower.size - 1] == '*') {
        out->extended = true;
        lower = prStringHead(lower, lower.size - 1);
    }
    size_t star = prStringFindByte(lower, '*');
    PrStringView digits = star < lower.size ? prStringFrom(lower, star + 1) : PrStringView("");
    bool numeric = digits.size != 0 && digits.size < 6;
    int32_t section = 0;
    for (char c : digits) {
        numeric = numeric && prAsciiIsDigit(c);
        section = section * 10 + (c - '0');
    }
    out->base = numeric ? prStringHead(lower, star) : lower;
    out->section = numeric ? section : -1;
}

// Reads the raw parameters in `text`, the part of the field after its leading word, into `out`.
void readParameters(MimeParameterList* list, PrStringView text, RawArray<RawParameter>* out) {
    PrTextBuffer scratch = {};
    size_t at = 0;
    while (at < text.size) {
        // Each parameter follows a semicolon.
        while (at < text.size && text.data[at] != ';')
            at = text.data[at] == '"' ? skipQuoted(text, at, nullptr) : at + 1;
        if (at >= text.size)
            break;
        ++at;
        size_t nameStart = at;
        while (at < text.size && text.data[at] != '=' && text.data[at] != ';')
            at = text.data[at] == '(' ? skipComment(text, at) : at + 1;
        if (at >= text.size || text.data[at] != '=')
            continue;
        prTextBufferResize(&scratch, 0);
        appendWithoutSpace(prStringSlice(text, nameStart, at - nameStart), &scratch);
        prTextBufferAsciiLower(&scratch);
        RawParameter parameter = {.base = {}, .section = -1, .extended = false, .value = {}};
        splitName(mimeKeep(&list->arena, prTextBufferView(&scratch)), &parameter);
        ++at;
        while (at < text.size && mimeIsFoldSpace(text.data[at]))
            ++at;
        prTextBufferResize(&scratch, 0);
        if (at < text.size && text.data[at] == '"') {
            at = skipQuoted(text, at, &scratch);
        } else {
            // A token, or the text up to the next semicolon if a mailer left the value unquoted, without comments.
            size_t start = at;
            while (at < text.size && text.data[at] != ';')
                ++at;
            PrStringView raw = prStringSlice(text, start, at - start);
            for (size_t i = 0; i < raw.size;) {
                if (raw.data[i] == '(') {
                    i = skipComment(raw, i);
                    continue;
                }
                if (raw.data[i] != '\r' && raw.data[i] != '\n')
                    prTextBufferAppendChar(&scratch, raw.data[i]);
                ++i;
            }
        }
        parameter.value = mimeKeep(&list->arena, prStringTrim(prTextBufferView(&scratch)));
        if (parameter.base.size != 0)
            out->push(parameter);
    }
    prTextBufferReset(&scratch);
}

// Appends the value of one parameter to `out` in UTF-8, from its raw parameters: the `count` indices in `group`, which
// are sorted by section and then by position. The encoded or sectioned form takes precedence if present (RFC 2231
// sections 3 and 4); otherwise the plain form is used. Of several raw parameters for one section, the first counts.
void joinParameter(const RawArray<RawParameter>& raw, const uint32_t* group, uint32_t count, PrTextBuffer* out) {
    uint32_t single = raw.count;
    uint32_t plain = raw.count;
    uint32_t sections = count;      // where the numbered sections start in `group`
    for (uint32_t i = 0; i < count; ++i) {
        const RawParameter& parameter = raw.data[group[i]];
        if (parameter.section >= 0) {
            sections = i;
            break;
        }
        if (parameter.extended && single == raw.count)
            single = group[i];
        else if (!parameter.extended && plain == raw.count)
            plain = group[i];
    }
    bool sectioned = sections < count && raw.data[group[sections]].section == 0;
    if (!sectioned && single == raw.count) {
        if (plain != raw.count)
            mimeDecodeText(raw.data[plain].value, out);
        return;
    }
    PrTextBuffer bytes = {};
    PrStringView charset = {};
    bool anyExtended = false;
    // Join the sections in numeric order, which may differ from the order in which they appear, up to the first
    // missing.
    int32_t section = sectioned ? 0 : -1;
    for (uint32_t at = sectioned ? sections : 0; at < count;) {
        uint32_t found = sectioned ? group[at] : single;
        if (sectioned && raw.data[found].section != section)
            break;
        PrStringView text = raw.data[found].value;
        if (raw.data[found].extended) {
            anyExtended = true;
            if (section <= 0) {
                // charset'language'value (RFC 2231 section 4).
                size_t first = prStringFindByte(text, '\'');
                size_t second = first < text.size ? first + 1 + prStringFindByte(prStringFrom(text, first + 1), '\'') : 0;
                if (first < text.size && second < text.size) {
                    charset = prStringHead(text, first);
                    text = prStringFrom(text, second + 1);
                }
            }
            appendPercentDecoded(text, &bytes);
        } else {
            prTextBufferAppend(&bytes, text);
        }
        if (!sectioned)
            break;
        // Skip later raw parameters for the same section.
        while (at < count && raw.data[group[at]].section == section)
            ++at;
        ++section;
    }
    if (anyExtended)
        mimeDecodeCharset(charset, prTextBufferView(&bytes), out);
    else
        mimeDecodeText(prTextBufferView(&bytes), out);
    prTextBufferReset(&bytes);
}

void readParameterList(MimeParameterList* list, PrStringView value) {
    size_t end = 0;
    while (end < value.size && value.data[end] != ';')
        end = skipItem(value, end);
    PrTextBuffer scratch = {};
    appendWithoutSpace(prStringHead(value, end), &scratch);
    prTextBufferAsciiLower(&scratch);
    list->value = mimeKeep(&list->arena, scratch.size != 0 ? prTextBufferView(&scratch) : PrStringView(""));
    RawArray<RawParameter> raw = {};
    readParameters(list, prStringFrom(value, end), &raw);
    // Sort the raw parameters by name, then section, then position, so that each name's parameters are together and its
    // sections in order. Each name is listed once, in the order of its first parameter.
    RawArray<uint32_t> order = {};
    for (uint32_t i = 0; i < raw.count; ++i)
        order.push(i);
    sortItems(Span<uint32_t>(order.data, order.count), [&](uint32_t a, uint32_t b) {
        int names = prStringCompare(raw.data[a].base, raw.data[b].base);
        if (names != 0)
            return names < 0;
        return raw.data[a].section != raw.data[b].section ? raw.data[a].section < raw.data[b].section : a < b;
    });
    struct Group {
        uint32_t start;
        uint32_t count;
        uint32_t first;             // the position of the name's first parameter
    };
    RawArray<Group> groups = {};
    for (uint32_t i = 0; i < order.count;) {
        Group group{.start = i, .count = 0, .first = order.data[i]};
        for (; i < order.count && raw.data[order.data[i]].base == raw.data[order.data[group.start]].base; ++i) {
            group.first = order.data[i] < group.first ? order.data[i] : group.first;
            ++group.count;
        }
        groups.push(group);
    }
    sortItems(Span<Group>(groups.data, groups.count), [](const Group& a, const Group& b) { return a.first < b.first; });
    for (const Group& group : groups) {
        prTextBufferResize(&scratch, 0);
        joinParameter(raw, order.data + group.start, group.count, &scratch);
        list->items.push(PrMimeParameter{
            .name = raw.data[group.first].base,
            .value = mimeKeep(&list->arena, scratch.size != 0 ? prTextBufferView(&scratch) : PrStringView("")),
        });
    }
    groups.reset();
    order.reset();
    raw.reset();
    prTextBufferReset(&scratch);
}

void appendDecimal(uint32_t value, PrTextBuffer* out) {
    prTextBufferAppendU64(out, value, 10);
}

// ---------------------------------------------------------------------------------------------------------------------
// Authentication results

// Returns `text` lowercased (ASCII), stored in `arena`.
PrStringView keepLowered(Arena* arena, PrStringView text) {
    PrTextBuffer lowered = {};
    for (char c : text)
        prTextBufferAppendChar(&lowered, prAsciiLower(c));
    PrStringView kept = mimeKeep(arena, prTextBufferView(&lowered));
    prTextBufferReset(&lowered);
    return kept;
}

// Returns the value of a `name=value` word, stored in `arena`: a token, or a quoted string's content without quotes.
PrStringView wordValue(Arena* arena, PrStringView word, size_t equals) {
    PrStringView value = prStringFrom(word, equals + 1);
    if (value.size == 0 || value.data[0] != '"')
        return mimeKeep(arena, value);
    PrTextBuffer content = {};
    skipQuoted(value, 0, &content);
    PrStringView kept = mimeKeep(arena, prTextBufferView(&content));
    prTextBufferReset(&content);
    return kept;
}

// Reads one result from `text`, the words between two semicolons (RFC 8601 section 2.2). The first word is
// `method=result`, where the method may be followed by a slash and a version. The reason and properties follow. Adds
// the result, and the index of its first property to `firsts`, unless `text` has no result.
void readAuthResult(MimeAuthResults* results, PrStringView text, RawArray<uint32_t>* firsts) {
    PrMimeAuthResult result{};
    uint32_t first = results->properties.count;
    for (size_t at = 0; at < text.size;) {
        while (at < text.size && mimeIsFoldSpace(text.data[at]))
            ++at;
        size_t start = at;
        while (at < text.size && !mimeIsFoldSpace(text.data[at]))
            at = text.data[at] == '"' ? skipQuoted(text, at, nullptr) : at + 1;
        PrStringView word = prStringSlice(text, start, at - start);
        size_t equals = prStringFindByte(word, '=');
        if (word.size == 0 || equals == word.size)
            continue;
        PrStringView name = prStringHead(word, equals);
        if (result.method.isNull()) {
            size_t slash = prStringFindByte(name, '/');
            result.method = keepLowered(&results->arena, prStringHead(name, slash));
            result.result = keepLowered(&results->arena, prStringFrom(word, equals + 1));
        } else if (prAsciiEqualsFold(name, "reason")) {
            result.reason = wordValue(&results->arena, word, equals);
        } else {
            size_t dot = prStringFindByte(name, '.');
            if (dot == name.size)
                continue;
            results->properties.push(PrMimeAuthProperty{
                .type = keepLowered(&results->arena, prStringHead(name, dot)),
                .name = keepLowered(&results->arena, prStringFrom(name, dot + 1)),
                .value = wordValue(&results->arena, word, equals),
            });
        }
    }
    if (result.method.size == 0 || result.result.size == 0) {
        results->properties.count = first;
        return;
    }
    result.propertyCount = results->properties.count - first;
    results->items.push(result);
    firsts->push(first);
}

// Reads the value of an Authentication-Results field: the server's identifier, optionally followed by a version, then
// results separated by semicolons.
void readAuthResults(MimeAuthResults* results, PrStringView value) {
    PrTextBuffer text = {};
    for (size_t at = 0; at < value.size;) {
        size_t next = skipItem(value, at);
        if (value.data[at] == '(')
            prTextBufferAppendChar(&text, ' ');
        else
            prTextBufferAppend(&text, prStringSlice(value, at, next - at));
        at = next;
    }
    PrStringView rest = prTextBufferView(&text);
    RawArray<uint32_t> firsts;
    bool first = true;
    while (true) {
        size_t end = 0;
        while (end < rest.size && rest.data[end] != ';')
            end = rest.data[end] == '"' ? skipQuoted(rest, end, nullptr) : end + 1;
        PrStringView piece = prStringTrim(prStringHead(rest, end));
        if (first) {
            size_t space = 0;
            while (space < piece.size && !mimeIsFoldSpace(piece.data[space]))
                ++space;
            results->server = keepLowered(&results->arena, prStringHead(piece, space));
            first = false;
        } else if (!prAsciiEqualsFold(piece, "none")) {
            readAuthResult(results, piece, &firsts);
        }
        if (end >= rest.size)
            break;
        rest = prStringFrom(rest, end + 1);
    }
    // The properties array can reallocate while reading, so results reference their properties only after all are read.
    for (uint32_t i = 0; i < results->items.count; ++i) {
        PrMimeAuthResult& result = results->items.data[i];
        result.properties = result.propertyCount != 0 ? results->properties.data + firsts.data[i] : nullptr;
    }
    firsts.reset();
    prTextBufferReset(&text);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrMimeAddressList : MimeAddressList {};
struct PrMimeParameterList : MimeParameterList {};
struct PrMimeAuthResults : MimeAuthResults {};

// ---------------------------------------------------------------------------------------------------------------------
// Text

void prMimeHeaderDecodeText(PrStringView value, PrTextBuffer* out) {
    mimeDecodeText(value, out);
}

void prMimeHeaderEncodeText(PrStringView text, uint32_t used, PrTextBuffer* out) {
    // Text is written as it is, folded at its spaces and tabs, unless a line that a fold starts would be too long: a
    // fold carries the whitespace before a word to the next line with it. Text that ends in whitespace is encoded too,
    // since a fold before it would leave a line of nothing but whitespace, which ends the header for some readers (RFC
    // 5322 section 3.2.2).
    bool plain = isAscii(text) && prStringFind(text, "=?") == text.size;
    plain = plain && (text.size == 0 || !prAsciiIsTabOrSpace(text.data[text.size - 1]));
    size_t run = 0;
    bool inWord = false;
    for (char c : text) {
        plain = plain && (c == '\t' || (c >= ' ' && c < 127));
        if (prAsciiIsTabOrSpace(c) && inWord)
            run = 0;
        inWord = !prAsciiIsTabOrSpace(c);
        ++run;
        plain = plain && run <= kMaxPlainRun;
    }
    if (!plain) {
        mimeEncodeWords(text, used, out);
        return;
    }
    // Fold at the spaces between words; each fold goes before a space, which stays at the start of the next line.
    uint32_t column = used;
    for (size_t at = 0; at < text.size;) {
        size_t wordStart = at;
        while (wordStart < text.size && prAsciiIsTabOrSpace(text.data[wordStart]))
            ++wordStart;
        size_t wordEnd = wordStart;
        while (wordEnd < text.size && !prAsciiIsTabOrSpace(text.data[wordEnd]))
            ++wordEnd;
        uint32_t width = uint32_t(wordEnd - at);
        if (at != 0 && wordStart > at && column + width > kLineLimit) {
            prTextBufferAppend(out, "\r\n");
            column = 0;
        }
        prTextBufferAppend(out, prStringSlice(text, at, wordEnd - at));
        column += width;
        at = wordEnd;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Addresses

PrMimeAddressList* prMimeAddressListCreate(PrStringView value) {
    PrMimeAddressList* list = allocZeroed<PrMimeAddressList>();
    readAddressList(list, value);
    return list;
}

void prMimeAddressListDestroy(PrMimeAddressList* PR_NULLABLE list) {
    if (list == nullptr)
        return;
    list->items.reset();
    list->arena.reset();
    prMemoryFree(list);
}

uint32_t prMimeAddressListCount(const PrMimeAddressList* list) {
    return list->items.count;
}

const PrMimeAddress* PR_NULLABLE prMimeAddressListItems(const PrMimeAddressList* list) {
    return list->items.data;
}

void prMimeHeaderEncodeAddresses(const PrMimeAddress* PR_NULLABLE addresses, uint32_t count, uint32_t used,
        PrTextBuffer* out) {
    PrTextBuffer piece = {};
    uint32_t column = used;
    uint32_t written = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const PrMimeAddress& mailbox = addresses[i];
        // An address is one token, which no fold can break, so one that no line could hold is left out.
        if (mailbox.address.size > kMaxAddressChars)
            continue;
        // A name written as it is shares its line with the angle-addr after it, and one written as encoded words folds
        // between its words, and before the angle-addr if its line has no room for it.
        bool words = mailbox.name.size != 0 && phraseNeedsWords(mailbox.name, kMaxPlainRun - (mailbox.address.size + 3));
        prTextBufferResize(&piece, 0);
        if (mailbox.name.size != 0 && !words) {
            appendPlainPhrase(mailbox.name, &piece);
            prTextBufferAppend(&piece, " <");
            appendAddrSpec(mailbox.address, &piece);
            prTextBufferAppendChar(&piece, '>');
        } else {
            appendAddrSpec(mailbox.address, &piece);
        }
        if (written++ != 0) {
            prTextBufferAppendChar(out, ',');
            ++column;
            // What starts the next line: the mailbox written as it is, or the first of its name's encoded words.
            size_t width = words ? kMimeSmallestEncodedWord : piece.size;
            uint32_t limit = words ? kMimeEncodedWordLineLimit : kLineLimit;
            if (column + 1 + width > limit) {
                prTextBufferAppend(out, "\r\n");
                column = 0;
            }
            prTextBufferAppendChar(out, ' ');
            ++column;
        }
        if (!words) {
            prTextBufferAppend(out, prTextBufferView(&piece));
            column += piece.size;
            continue;
        }
        column = mimeEncodeWords(mailbox.name, column, out);
        uint32_t width = piece.size + 3;
        if (column + width > kMimeEncodedWordLineLimit) {
            prTextBufferAppend(out, "\r\n");
            column = 0;
        }
        prTextBufferAppend(out, " <");
        prTextBufferAppend(out, prTextBufferView(&piece));
        prTextBufferAppendChar(out, '>');
        column += width;
    }
    prTextBufferReset(&piece);
}

void prMimeHeaderAppendShown(PrStringView value, PrMimeAddressShow show, PrTextBuffer* out) {
    PrMimeAddressList* list = prMimeAddressListCreate(value);
    for (uint32_t i = 0; i < list->items.count; ++i) {
        const PrMimeAddress& mailbox = list->items.data[i];
        if (i != 0)
            prTextBufferAppend(out, ", ");
        PrStringView name = prMimeAddressShownName(&mailbox);
        PrStringView given = prStringTrim(mailbox.name);
        if (show == PrMimeAddressShow_Name) {
            prTextBufferAppend(out, given.size != 0 ? given : mailbox.address);
        } else if (name.size == 0) {
            prTextBufferAppend(out, mailbox.address);
        } else {
            prTextBufferAppend(out, name);
            prTextBufferAppend(out, " <");
            prTextBufferAppend(out, mailbox.address);
            prTextBufferAppendChar(out, '>');
        }
    }
    prMimeAddressListDestroy(list);
}

PrStringView prMimeAddressShownName(const PrMimeAddress* address) {
    PrStringView name = prStringTrim(address->name);
    if (name.size >= 2 && name.data[0] == '\'' && name.data[name.size - 1] == '\'')
        name = prStringTrim(PrStringView{name.data + 1, name.size - 2});
    if (prAsciiEqualsFold(name, address->address))
        return "";
    return name;
}

bool prMimeHeaderFirstAddress(PrStringView value, PrTextBuffer* out) {
    PrMimeAddressList* list = prMimeAddressListCreate(value);
    bool found = list->items.count != 0;
    if (found)
        prTextBufferAppend(out, list->items.data[0].address);
    prMimeAddressListDestroy(list);
    return found;
}

PrStringView prMimeAddressDomain(PrStringView address) {
    size_t at = prStringFindLastByte(address, '@');
    return at < address.size ? prStringFrom(address, at + 1) : PrStringView("");
}

// ---------------------------------------------------------------------------------------------------------------------
// Message identifiers

bool prMimeHeaderNextMessageId(PrStringView* rest, PrStringView* out) {
    PrStringView text = *rest;
    size_t at = 0;
    while (at < text.size) {
        char c = text.data[at];
        if (c == '(') {
            at = skipComment(text, at);
        } else if (c == '<') {
            size_t close = at + 1;
            while (close < text.size && text.data[close] != '>')
                ++close;
            PrStringView id = prStringTrim(prStringSlice(text, at + 1, close - at - 1));
            at = close < text.size ? close + 1 : close;
            if (id.size != 0) {
                *rest = prStringFrom(text, at);
                *out = id;
                return true;
            }
        } else if (mimeIsFoldSpace(c) || c == ',') {
            ++at;
        } else {
            size_t end = at;
            while (end < text.size && !mimeIsFoldSpace(text.data[end]) && text.data[end] != '<' && text.data[end] != ',' &&
                    text.data[end] != '(')
                ++end;
            PrStringView word = prStringSlice(text, at, end - at);
            at = end;
            if (prStringFindByte(word, '@') != word.size) {
                *rest = prStringFrom(text, at);
                *out = word;
                return true;
            }
        }
    }
    *rest = prStringFrom(text, text.size);
    *out = {};
    return false;
}

void prMimeHeaderNewMessageId(PrStringView domain, PrTextBuffer* out) {
    constexpr char kAlphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    uint8_t random[24];
    prRandomBytes(random, sizeof(random));
    for (uint8_t byte : random)
        prTextBufferAppendChar(out, kAlphabet[byte % 36]);
    prTextBufferAppendChar(out, '@');
    prTextBufferAppend(out, domain);
}

void prMimeHeaderAppendIdUrl(PrStringView scheme, PrStringView id, PrTextBuffer* out) {
    // A path's characters (RFC 3986 section 3.3): the unreserved ones, the sub-delimiters, ":" and "@".
    constexpr PrStringView kKept = "-._~!$&'()*+,;=:@";
    constexpr char kHex[] = "0123456789ABCDEF";
    prTextBufferAppend(out, scheme);
    prTextBufferAppendChar(out, ':');
    for (char c : id) {
        if (prAsciiIsDigit(c) || prAsciiIsLetter(c) || prStringFindByte(kKept, c) != kKept.size) {
            prTextBufferAppendChar(out, c);
            continue;
        }
        uint8_t byte = uint8_t(c);
        prTextBufferAppendChar(out, '%');
        prTextBufferAppendChar(out, kHex[byte >> 4]);
        prTextBufferAppendChar(out, kHex[byte & 15]);
    }
}

bool prMimeHeaderIdOfUrl(PrStringView url, PrStringView scheme, PrTextBuffer* out) {
    if (url.size <= scheme.size || url.data[scheme.size] != ':' || !prAsciiEqualsFold(prStringHead(url, scheme.size), scheme))
        return false;
    PrStringView id = prStringFrom(url, scheme.size + 1);
    auto hex = [](char d) { return prAsciiIsDigit(d) ? d - '0' : prAsciiLower(d) - 'a' + 10; };
    for (size_t i = 0; i < id.size; ++i) {
        char c = id.data[i];
        if (c == '%' && i + 2 < id.size && prAsciiIsHexDigit(id.data[i + 1]) && prAsciiIsHexDigit(id.data[i + 2])) {
            prTextBufferAppendChar(out, char(hex(id.data[i + 1]) << 4 | hex(id.data[i + 2])));
            i += 2;
        } else {
            prTextBufferAppendChar(out, c);
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Dates

bool prMimeHeaderDate(PrStringView value, PrDateTime* out) {
    // Replace comments with spaces and collapse whitespace runs to one space, as the RFC 5322 date parser expects.
    PrTextBuffer text = {};
    bool space = false;
    for (size_t at = 0; at < value.size;) {
        char c = value.data[at];
        if (c == '(' || mimeIsFoldSpace(c)) {
            at = c == '(' ? skipComment(value, at) : at + 1;
            space = true;
            continue;
        }
        if (space && text.size != 0)
            prTextBufferAppendChar(&text, ' ');
        space = false;
        prTextBufferAppendChar(&text, c);
        ++at;
    }
    bool read = prDateTimeParse(prTextBufferView(&text), PrDateTimeFormat_Rfc5322, out);
    prTextBufferReset(&text);
    return read;
}

// ---------------------------------------------------------------------------------------------------------------------
// Parameters

PrMimeParameterList* prMimeParameterListCreate(PrStringView value) {
    PrMimeParameterList* list = allocZeroed<PrMimeParameterList>();
    readParameterList(list, value);
    return list;
}

void prMimeParameterListDestroy(PrMimeParameterList* PR_NULLABLE list) {
    if (list == nullptr)
        return;
    list->items.reset();
    list->arena.reset();
    prMemoryFree(list);
}

PrStringView prMimeParameterListValue(const PrMimeParameterList* list) {
    return list->value;
}

uint32_t prMimeParameterListCount(const PrMimeParameterList* list) {
    return list->items.count;
}

const PrMimeParameter* PR_NULLABLE prMimeParameterListItems(const PrMimeParameterList* list) {
    return list->items.data;
}

PrStringView prMimeParameterListFind(const PrMimeParameterList* list, PrStringView name) {
    for (const PrMimeParameter& parameter : list->items) {
        if (prAsciiEqualsFold(parameter.name, name))
            return parameter.value;
    }
    return {};
}

void prMimeHeaderEncodeParameter(PrStringView name, PrStringView value, PrTextBuffer* out) {
    prTextBufferAppend(out, ";\r\n ");
    bool token = value.size != 0;
    bool ascii = true;
    for (char c : value) {
        token = token && mimeIsTokenChar(c);
        ascii = ascii && uint8_t(c) >= ' ' && uint8_t(c) < 127;
    }
    // A value too long for one line goes in sections below, whatever its characters.
    if ((token || ascii) && value.size <= kSectionChars) {
        prTextBufferAppend(out, name);
        prTextBufferAppendChar(out, '=');
        if (token) {
            prTextBufferAppend(out, value);
            return;
        }
        prTextBufferAppendChar(out, '"');
        for (char c : value) {
            if (c == '"' || c == '\\')
                prTextBufferAppendChar(out, '\\');
            prTextBufferAppendChar(out, c);
        }
        prTextBufferAppendChar(out, '"');
        return;
    }
    // Percent-encoded UTF-8, split into one-line sections if it doesn't fit on one line (RFC 2231 sections 3 and 4).
    PrTextBuffer percent = {};
    for (char c : value) {
        if (isAttributeChar(c)) {
            prTextBufferAppendChar(&percent, c);
        } else {
            prTextBufferAppendChar(&percent, '%');
            prTextBufferAppendChar(&percent, kMimeHexDigits[uint8_t(c) >> 4]);
            prTextBufferAppendChar(&percent, kMimeHexDigits[uint8_t(c) & 15]);
        }
    }
    PrStringView text = prTextBufferView(&percent);
    bool sectioned = text.size > kSectionChars;
    uint32_t section = 0;
    for (size_t at = 0; at < text.size; ++section) {
        size_t end = sectioned && at + kSectionChars < text.size ? at + kSectionChars : text.size;
        // Never split a percent escape between sections.
        if (end < text.size && text.data[end - 1] == '%')
            end -= 1;
        else if (end < text.size && text.data[end - 2] == '%')
            end -= 2;
        if (section != 0)
            prTextBufferAppend(out, ";\r\n ");
        prTextBufferAppend(out, name);
        if (sectioned) {
            prTextBufferAppendChar(out, '*');
            appendDecimal(section, out);
        }
        prTextBufferAppend(out, section == 0 ? "*=utf-8''" : "*=");
        prTextBufferAppend(out, prStringSlice(text, at, end - at));
        at = end;
    }
    prTextBufferReset(&percent);
}

// ---------------------------------------------------------------------------------------------------------------------
// Authentication results

PrMimeAuthResults* prMimeAuthResultsCreate(PrStringView value) {
    PrMimeAuthResults* results = allocZeroed<PrMimeAuthResults>();
    readAuthResults(results, value);
    return results;
}

void prMimeAuthResultsDestroy(PrMimeAuthResults* PR_NULLABLE results) {
    if (results == nullptr)
        return;
    results->items.reset();
    results->properties.reset();
    results->arena.reset();
    prMemoryFree(results);
}

PrStringView prMimeAuthResultsServer(const PrMimeAuthResults* results) {
    return results->server;
}

uint32_t prMimeAuthResultsCount(const PrMimeAuthResults* results) {
    return results->items.count;
}

const PrMimeAuthResult* PR_NULLABLE prMimeAuthResultsItems(const PrMimeAuthResults* results) {
    return results->items.data;
}

PrStringView prMimeAuthResultProperty(const PrMimeAuthResult* result, PrStringView type, PrStringView name) {
    for (uint32_t i = 0; i < result->propertyCount; ++i) {
        const PrMimeAuthProperty& property = result->properties[i];
        if (prAsciiEqualsFold(property.type, type) && prAsciiEqualsFold(property.name, name))
            return property.value;
    }
    return PrStringView{};
}

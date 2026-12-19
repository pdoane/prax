// Front matter (markdown_front_matter.h).

#include "markdown/src/markdown_front_matter.h"

#include "pr/ascii.h"
#include "pr/string_ops.h"
#include "pr/string_trim.h"
#include "pr/utf8.h"

namespace pr_impl {

namespace {

bool isBlank(char c) {
    return c == ' ' || c == '\t' || c == '\r';
}

PrStringView trimBlanks(PrStringView text) {
    return stringTrimBy(text, isBlank);
}

// Returns true if `line` is a fence of front matter: three hyphens, or three periods if `closing`, and spaces or tabs.
bool isFence(PrStringView line, bool closing) {
    PrStringView fence = trimBlanks(line);
    return fence == "---" || (closing && fence == "...");
}

// A line of YAML, without its line ending, and where the next line starts.
struct YamlLine {
    PrStringView text;
    size_t next;
};

YamlLine lineAt(PrStringView content, size_t at) {
    size_t end = at + prStringFindByte(prStringFrom(content, at), '\n');
    PrStringView text = prStringSlice(content, at, end - at);
    if (text.size != 0 && text.data[text.size - 1] == '\r')
        --text.size;
    return YamlLine{text, end < content.size ? end + 1 : end};
}

// Returns `text` up to a comment: a '#' that starts the text or follows a space or a tab, as YAML 1.2 has it.
PrStringView beforeComment(PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        if (text.data[i] == '#' && (i == 0 || text.data[i - 1] == ' ' || text.data[i - 1] == '\t'))
            return prStringHead(text, i);
    }
    return text;
}

// Returns true if what follows a quoted scalar on its line is blank or a comment.
bool endsLine(PrStringView rest) {
    PrStringView left = trimBlanks(rest);
    return left.size == 0 || (left.data[0] == '#' && rest.data[0] != '#');
}

void appendCodePoint(RawArray<char>* out, uint32_t codePoint) {
    char bytes[kPrUtf8MaxBytes];
    out->append(bytes, prUtf8Encode(codePoint, bytes));
}

// Appends the scalar in single quotes at the start of `text`, in which '' is a quote, as YAML 1.2 has it.
bool appendSingleQuoted(PrStringView text, RawArray<char>* out) {
    for (size_t i = 1; i < text.size; ++i) {
        if (text.data[i] != '\'') {
            out->push(text.data[i]);
        } else if (i + 1 < text.size && text.data[i + 1] == '\'') {
            out->push('\'');
            ++i;
        } else {
            return endsLine(prStringFrom(text, i + 1));
        }
    }
    return false;
}

// Appends the scalar in double quotes at the start of `text`, with the escapes of YAML 1.2.
bool appendDoubleQuoted(PrStringView text, RawArray<char>* out) {
    for (size_t i = 1; i < text.size; ++i) {
        char c = text.data[i];
        if (c == '"')
            return endsLine(prStringFrom(text, i + 1));
        if (c != '\\') {
            out->push(c);
            continue;
        }
        if (++i == text.size)
            return false;
        uint32_t digits = 0;
        switch (text.data[i]) {
            case '0': out->push('\0'); break;
            case 'a': out->push('\a'); break;
            case 'b': out->push('\b'); break;
            case 't': case '\t': out->push('\t'); break;
            case 'n': out->push('\n'); break;
            case 'v': out->push('\v'); break;
            case 'f': out->push('\f'); break;
            case 'r': out->push('\r'); break;
            case 'e': out->push('\x1b'); break;
            case ' ': case '"': case '/': case '\\': out->push(text.data[i]); break;
            case 'N': appendCodePoint(out, 0x85); break;
            case '_': appendCodePoint(out, 0xa0); break;
            case 'L': appendCodePoint(out, 0x2028); break;
            case 'P': appendCodePoint(out, 0x2029); break;
            case 'x': digits = 2; break;
            case 'u': digits = 4; break;
            case 'U': digits = 8; break;
            default: return false;
        }
        if (digits == 0)
            continue;
        uint32_t codePoint = 0;
        for (uint32_t d = 0; d < digits; ++d) {
            if (++i == text.size || !prAsciiIsHexDigit(text.data[i]))
                return false;
            codePoint = codePoint * 16 + prAsciiHexValue(text.data[i]);
        }
        if (codePoint > 0x10ffff || (codePoint >= 0xd800 && codePoint <= 0xdfff))
            return false;
        appendCodePoint(out, codePoint);
    }
    return false;
}

// Appends the plain scalar that starts with `first`, the rest of the key's line, and continues on the more indented
// lines from `at`, as YAML 1.2 has it. Its lines fold: a line break is a space, and each blank line between two of its
// lines is a line feed.
bool appendPlain(PrStringView content, PrStringView first, size_t at, RawArray<char>* out) {
    PrStringView uncommented = beforeComment(first);
    PrStringView value = trimBlanks(uncommented);
    if (value == "~" || value == "null" || value == "Null" || value == "NULL")
        return false;
    out->append(value.data, uint32_t(value.size));
    if (uncommented.size != first.size)
        return true;            // a comment ends the scalar
    uint32_t blanks = 0;
    while (at < content.size) {
        YamlLine line = lineAt(content, at);
        PrStringView text = trimBlanks(line.text);
        if (text.size == 0) {
            ++blanks;
            at = line.next;
            continue;
        }
        if (!isBlank(line.text.data[0]) || text.data[0] == '#')
            break;
        PrStringView more = trimBlanks(beforeComment(text));
        if (blanks == 0) {
            out->push(' ');
        } else {
            for (uint32_t i = 0; i < blanks; ++i)
                out->push('\n');
        }
        out->append(more.data, uint32_t(more.size));
        if (more.size != text.size)
            break;
        blanks = 0;
        at = line.next;
    }
    return true;
}

// Returns true if `value` starts a plain scalar, and not a block scalar, a collection, an anchor, an alias or a tag in
// YAML 1.2. Of the indicators, '-', '?' and ':' start one if a character other than a blank follows them.
bool startsPlain(PrStringView value) {
    switch (value.data[0]) {
        case '|': case '>': case '[': case ']': case '{': case '}': case ',': case '&': case '*': case '!': case '%':
        case '@': case '`':
            return false;
        case '-': case '?': case ':':
            return value.size > 1 && !isBlank(value.data[1]);
        default:
            return true;
    }
}

} // namespace

MarkdownFrontMatter markdownFindFrontMatter(PrStringView source, bool ended, PrStringView* outContent, size_t* outEnd) {
    size_t first = prStringFindByte(source, '\n');
    if (first == source.size) {
        // A first line that is not complete may yet be a fence.
        PrStringView line = trimBlanks(source);
        bool prefix = line.size <= 3 && prStringStartsWith("---", line);
        return !ended && prefix ? MarkdownFrontMatter_Pending : MarkdownFrontMatter_None;
    }
    if (!isFence(prStringSlice(source, 0, first), false))
        return MarkdownFrontMatter_None;
    size_t start = first + 1;
    size_t line = start;
    while (line < source.size) {
        size_t end = line + prStringFindByte(prStringFrom(source, line), '\n');
        bool complete = end < source.size;
        if ((complete || ended) && isFence(prStringSlice(source, line, end - line), true)) {
            *outContent = prStringSlice(source, start, line - start);
            *outEnd = complete ? end + 1 : end;
            return MarkdownFrontMatter_Found;
        }
        line = complete ? end + 1 : source.size;
    }
    return ended ? MarkdownFrontMatter_None : MarkdownFrontMatter_Pending;
}

bool markdownFrontMatterValue(PrStringView content, PrStringView key, RawArray<char>* out) {
    size_t at = 0;
    while (at < content.size) {
        YamlLine line = lineAt(content, at);
        at = line.next;
        // A top-level key starts its line, and is followed by a colon and a blank or the end of the line.
        if (!prStringStartsWith(line.text, key))
            continue;
        PrStringView rest = trimBlanks(prStringFrom(line.text, key.size));
        if (rest.size == 0 || rest.data[0] != ':')
            continue;
        PrStringView after = prStringFrom(rest, 1);
        if (after.size != 0 && !isBlank(after.data[0]))
            continue;
        PrStringView value = trimBlanks(after);
        uint32_t mark = out->count;
        bool given = false;
        if (value.size == 0 || value.data[0] == '#')
            given = false;
        else if (value.data[0] == '\'')
            given = appendSingleQuoted(value, out);
        else if (value.data[0] == '"')
            given = appendDoubleQuoted(value, out);
        else if (startsPlain(value))
            given = appendPlain(content, value, at, out);
        if (!given)
            out->resize(mark);
        return given;
    }
    return false;
}

} // namespace pr_impl

// Type 1 fonts, converted to CFF: the font's program is decrypted and read for its dictionaries, and each charstring is
// run to the outline that it draws, which a Type 2 charstring then writes. A CID-keyed Type 1 font (CIDFontType 0)
// becomes a CID-keyed CFF font, each glyph run with the subroutines of its font dictionary.
//
// Adobe Type 1 Font Format - https://adobe-type-tools.github.io/font-tech-notes/pdfs/T1_SPEC.pdf
// CIDFont - https://adobe-type-tools.github.io/font-tech-notes/pdfs/5014.CIDFont_Spec.pdf

#include "font/src/type1.h"

#include "pr/float.h"
#include "pr/float_convert.h"
#include "pr/geom.h"
#include "pr/mem.h"
#include "pr/path.h"
#include "pr/string_view.h"

#include "font/src/cff_tables.h"
#include "font/src/font_write.h"

namespace pr_impl {

namespace {

// The keys of the encryption of the eexec part and of charstrings (7.2).
constexpr uint16_t kEexecKey = 55665;
constexpr uint16_t kCharStringKey = 4330;

// The most operands that the interpreter holds, the deepest that subroutines nest, and the most points of a flex.
constexpr uint32_t kMaxStack = 48;
constexpr uint32_t kMaxCallDepth = 10;
constexpr uint32_t kFlexPoints = 7;

// Decrypts `size` bytes in place with the key, and returns the plaintext after the first `skip` bytes (7.1).
void decrypt(uint8_t* data, size_t size, uint16_t key) {
    uint16_t r = key;
    for (size_t i = 0; i < size; ++i) {
        uint8_t cipher = data[i];
        data[i] = uint8_t(cipher ^ (r >> 8));
        r = uint16_t((cipher + r) * 52845u + 22719u);
    }
}

bool isSpace(uint8_t c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == 0;
}

// The white space that separates eexec from the encrypted part: a binary part may begin with a zero or a form feed.
bool isLineSpace(uint8_t c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// Returns true if the binary eexec part that starts at `data` decrypts to text, as the PostScript of a font's private
// dictionary is, after its four random bytes.
bool decryptsToText(const uint8_t* data, size_t size) {
    constexpr size_t kChecked = 32;
    if (size < 4 + kChecked)
        return false;
    uint8_t plain[4 + kChecked];
    prMemCopy(plain, data, sizeof(plain));
    decrypt(plain, sizeof(plain), kEexecKey);
    for (size_t i = 4; i < sizeof(plain); ++i) {
        if ((plain[i] < 0x20 || plain[i] > 0x7e) && !isLineSpace(plain[i]))
            return false;
    }
    return true;
}

bool isDelimiter(uint8_t c) {
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '%';
}

int32_t hexDigit(uint8_t c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// A token of the font's PostScript, in the bytes that a scanner reads.
struct Token {
    const uint8_t* data;
    uint32_t size;
    bool name;                      // a literal name, without its slash

    bool is(const char* text) const {
        PrStringView view{text};
        return !name && view.size == size && prMemCompare(view.data, data, size) == 0;
    }

    PrStringView view() const { return PrStringView{reinterpret_cast<const char*>(data), size}; }
};

// Reads tokens of PostScript: names, numbers, words and the delimiters of arrays and procedures. Strings are skipped
// whole, and comments are skipped.
struct Scanner {
    const uint8_t* data;
    uint32_t size;
    uint32_t at;

    bool next(Token* out) {
        for (;;) {
            while (at < size && isSpace(data[at]))
                ++at;
            if (at < size && data[at] == '%') {
                while (at < size && data[at] != '\r' && data[at] != '\n')
                    ++at;
                continue;
            }
            break;
        }
        if (at >= size)
            return false;
        uint8_t c = data[at];
        *out = Token{data + at, 1, false};
        if (c == '[' || c == ']' || c == '{' || c == '}') {
            ++at;
            return true;
        }
        if (c == '(') {
            uint32_t depth = 0;
            uint32_t start = at;
            while (at < size) {
                uint8_t b = data[at++];
                if (b == '\\') {
                    ++at;
                } else if (b == '(') {
                    ++depth;
                } else if (b == ')' && --depth == 0) {
                    break;
                }
            }
            *out = Token{data + start, at - start, false};
            return true;
        }
        if (c == '<' || c == '>') {
            uint32_t start = at;
            while (at < size && data[at] != '>' && c == '<')
                ++at;
            ++at;
            *out = Token{data + start, at - start, false};
            return true;
        }
        bool name = c == '/';
        if (name)
            ++at;
        uint32_t start = at;
        while (at < size && !isSpace(data[at]) && !isDelimiter(data[at]))
            ++at;
        if (at == start && !name)
            ++at;
        *out = Token{data + start, at - start, name};
        return true;
    }

    // Moves to the token after the first literal name `key` from the current position. Returns false if there is none.
    bool seek(const char* key) {
        PrStringView view{key};
        Token token{};
        while (next(&token)) {
            if (token.name && token.size == view.size && prMemCompare(token.data, view.data, view.size) == 0)
                return true;
        }
        return false;
    }
};

// Returns the number of the token, or false if it is not one. A radix number is not read.
bool numberOf(const Token& token, double* out) {
    if (token.name || token.size == 0 || token.size > 40)
        return false;
    for (uint32_t i = 0; i < token.size; ++i) {
        uint8_t c = token.data[i];
        if (!((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E'))
            return false;
    }
    const char* text = reinterpret_cast<const char*>(token.data);
    uint32_t size = token.size;
    if (text[0] == '+') {
        ++text;
        --size;
    }
    return prF64ParsePrefix(PrStringView{text, size}, out) == size;
}

// Reads `count` numbers of an array or procedure after the scanner's position.
bool readNumbers(Scanner& s, double* out, uint32_t count) {
    Token token{};
    if (!s.next(&token) || !(token.is("[") || token.is("{")))
        return false;
    for (uint32_t i = 0; i < count; ++i) {
        if (!s.next(&token) || !numberOf(token, &out[i]))
            return false;
    }
    return true;
}

// A glyph of the font: its name and its decrypted charstring.
struct Glyph {
    PrStringView name;
    const uint8_t* code;
    uint32_t size;
};

// The parts of a Type 1 font that the conversion reads.
struct Type1 {
    RawArray<uint8_t> clear;        // the cleartext part
    RawArray<uint8_t> secret;       // the eexec part, decrypted
    PrStringView fontName;
    double matrix[6];
    double bbox[4];
    bool standardEncoding;
    PrStringView encoding[256];     // the names that the font's encoding gives each code, null for none
    int32_t lenIV;
    RawArray<Glyph> subrs;
    RawArray<Glyph> glyphs;

    void reset() {
        clear.reset();
        secret.reset();
        subrs.reset();
        glyphs.reset();
    }
};

// Splits the font into its cleartext and its decrypted eexec part.
bool split(PrByteView bytes, Type1& font) {
    const uint8_t* data = bytes.data;
    size_t size = bytes.size;
    RawArray<uint8_t> encrypted;
    if (size >= 2 && data[0] == 0x80) {
        // PFB: segments of ASCII (1) and binary (2) data, to an end (3). The first is the cleartext, and the binary
        // segments are the eexec part.
        size_t at = 0;
        bool first = true;
        while (at + 2 <= size && data[at] == 0x80 && data[at + 1] != 3) {
            if (at + 6 > size)
                break;
            uint8_t type = data[at + 1];
            size_t length = size_t(data[at + 2]) | size_t(data[at + 3]) << 8 | size_t(data[at + 4]) << 16 |
                size_t(data[at + 5]) << 24;
            at += 6;
            if (length > size - at)
                length = size - at;
            if (type == 1 && first)
                font.clear.append(data + at, uint32_t(length));
            else if (type == 2)
                encrypted.append(data + at, uint32_t(length));
            first = first && type != 1;
            at += length;
        }
    } else {
        // The cleartext runs to the eexec that starts the encrypted part.
        size_t at = 0;
        size_t found = size;
        for (; at + 5 <= size; ++at) {
            if (prMemCompare(data + at, "eexec", 5) == 0) {
                found = at + 5;
                break;
            }
        }
        if (found == size)
            return false;
        font.clear.append(data, uint32_t(found));
        at = found;
        while (at < size && isLineSpace(data[at]))
            ++at;
        // A part that begins with four hexadecimal digits is in hexadecimal (7.2).
        bool hex = at + 4 <= size;
        for (size_t i = 0; i < 4 && hex; ++i)
            hex = hexDigit(data[at + i]) >= 0;
        if (hex) {
            int32_t high = -1;
            for (; at < size; ++at) {
                if (isSpace(data[at]))
                    continue;
                int32_t digit = hexDigit(data[at]);
                if (digit < 0)
                    break;
                if (high < 0) {
                    high = digit;
                } else {
                    encrypted.push(uint8_t(high << 4 | digit));
                    high = -1;
                }
            }
        } else {
            // The binary part follows the white space after eexec, whose own first bytes may be white space too: it
            // starts where it decrypts to PostScript, nearest the end of that white space.
            size_t start = at;
            for (size_t candidate = at + 1; candidate-- > found;) {
                if (decryptsToText(data + candidate, size - candidate)) {
                    start = candidate;
                    break;
                }
            }
            encrypted.append(data + start, uint32_t(size - start));
        }
    }
    if (encrypted.count < 4) {
        encrypted.reset();
        return false;
    }
    decrypt(encrypted.data, encrypted.count, kEexecKey);
    font.secret.append(encrypted.data + 4, encrypted.count - 4);
    encrypted.reset();
    return true;
}

// Reads the charstring after the word that reads it (RD or -|): one space, and its `length` bytes, which it decrypts in
// place and returns without the bytes that lenIV skips.
bool readCharString(Scanner& s, double length, int32_t lenIV, Glyph* out) {
    if (length < 0)
        return false;
    uint32_t start = s.at + 1;
    if (start > s.size || uint32_t(length) > s.size - start)
        return false;
    uint32_t size = uint32_t(length);
    uint8_t* code = const_cast<uint8_t*>(s.data) + start;
    s.at = start + size;
    if (lenIV >= 0) {
        decrypt(code, size, kCharStringKey);
        uint32_t skip = uint32_t(lenIV) < size ? uint32_t(lenIV) : size;
        code += skip;
        size -= skip;
    }
    out->code = code;
    out->size = size;
    return true;
}

// Reads the font's dictionaries: its name, matrix, bounds and encoding from the cleartext, and its subroutines and
// charstrings from the eexec part.
bool parse(Type1& font) {
    Scanner clear{font.clear.data, font.clear.count, 0};
    Token token{};
    if (clear.seek("FontName") && clear.next(&token) && token.name)
        font.fontName = token.view();
    double identity[6] = {0.001, 0, 0, 0.001, 0, 0};
    clear.at = 0;
    if (!clear.seek("FontMatrix") || !readNumbers(clear, font.matrix, 6))
        prMemCopy(font.matrix, identity, sizeof(identity));
    clear.at = 0;
    if (!clear.seek("FontBBox") || !readNumbers(clear, font.bbox, 4))
        prMemZero(font.bbox, sizeof(font.bbox));
    clear.at = 0;
    font.standardEncoding = true;
    if (clear.seek("Encoding") && clear.next(&token) && !token.is("StandardEncoding")) {
        // An array that `dup code /name put` fills, up to the def that ends it.
        font.standardEncoding = false;
        Token window[4] = {};
        while (clear.next(&token) && !token.is("def") && !token.is("readonly")) {
            window[0] = window[1];
            window[1] = window[2];
            window[2] = window[3];
            window[3] = token;
            double code = 0;
            if (window[0].is("dup") && numberOf(window[1], &code) && window[2].name && window[3].is("put") &&
                    code >= 0 && code < 256)
                font.encoding[uint32_t(code)] = window[2].view();
        }
    }

    // The eexec part is read in one pass, in order, since its charstrings are binary: a scan that did not skip them
    // would read their bytes as PostScript, where a parenthesis opens a string that runs past what follows. Each
    // charstring is `length RD bytes`, or `-|` for RD: `dup index length RD bytes NP` in Subrs, and `/name length RD
    // bytes ND` in CharStrings. A font that defines Subrs more than once, for devices of different resolutions, is read
    // by its first, as a font of a high resolution is.
    Scanner secret{font.secret.data, font.secret.count, 0};
    font.lenIV = 4;
    bool charStrings = false;
    uint32_t subrsArrays = 0;
    Token previous[3] = {};
    while (secret.next(&token)) {
        double value = 0;
        if (token.name && token.view() == "lenIV") {
            if (secret.next(&token) && numberOf(token, &value))
                font.lenIV = int32_t(value);
            continue;
        }
        if (token.name && token.view() == "Subrs" && !charStrings) {
            if (++subrsArrays == 1 && secret.next(&token) && numberOf(token, &value) && value > 0 && value < 65536) {
                for (uint32_t i = 0; i < uint32_t(value); ++i)
                    font.subrs.push(Glyph{});
            }
            continue;
        }
        if (token.name && token.view() == "CharStrings") {
            charStrings = true;
            continue;
        }
        if (token.is("closefile"))
            break;
        if (token.is("RD") || token.is("-|")) {
            double length = 0;
            Glyph glyph{};
            if (!numberOf(previous[2], &length) || !readCharString(secret, length, font.lenIV, &glyph))
                break;
            double index = 0;
            if (charStrings && previous[1].name) {
                glyph.name = previous[1].view();
                font.glyphs.push(glyph);
            } else if (!charStrings && subrsArrays == 1 && previous[0].is("dup") && numberOf(previous[1], &index) &&
                    index >= 0 && index < font.subrs.count) {
                font.subrs.data[uint32_t(index)] = glyph;
            }
            previous[0] = previous[1] = previous[2] = Token{};
            continue;
        }
        previous[0] = previous[1];
        previous[1] = previous[2];
        previous[2] = token;
    }
    return font.glyphs.count != 0;
}

// Returns the index of the glyph of the name, or -1 for none.
int32_t glyphNamed(const Type1& font, PrStringView name) {
    for (uint32_t i = 0; i < font.glyphs.count; ++i) {
        if (font.glyphs.data[i].name == name)
            return int32_t(i);
    }
    return -1;
}

// The interpretation of a charstring (chapter 6), into the outline that it draws in font units with y up.
struct Interpreter {
    const Type1& font;
    PrPath* path;
    double stack[kMaxStack];
    uint32_t count;
    double others[kMaxStack];       // the PostScript stack that callothersubr leaves for pop
    uint32_t otherCount;
    PrVec2 point;
    PrVec2 origin;                  // where a seac component is placed
    PrVec2 width;
    PrVec2 sidebearing;
    bool open;                      // a contour is open
    bool flexing;
    PrVec2 flex[kFlexPoints];
    uint32_t flexCount;
    bool ended;
};

void close(Interpreter& in) {
    if (in.open) {
        prPathClose(in.path);
        in.open = false;
    }
}

void moveTo(Interpreter& in, PrVec2 to) {
    in.point = to;
    if (in.flexing) {
        if (in.flexCount < kFlexPoints)
            in.flex[in.flexCount++] = to;
        return;
    }
    close(in);
}

// Starts the contour at the current point if none is open: a moveto only sets the point.
void begin(Interpreter& in) {
    if (!in.open) {
        prPathMoveTo(in.path, in.point + in.origin);
        in.open = true;
    }
}

void lineTo(Interpreter& in, PrVec2 to) {
    begin(in);
    in.point = to;
    prPathLineTo(in.path, to + in.origin);
}

void curveTo(Interpreter& in, PrVec2 c1, PrVec2 c2, PrVec2 to) {
    begin(in);
    in.point = to;
    prPathCubicTo(in.path, c1 + in.origin, c2 + in.origin, to + in.origin);
}

bool run(Interpreter& in, const Glyph& glyph, uint32_t depth);

// Draws a seac's components: the base glyph at the origin and the accent where adx and ady place its origin, offset by
// the left sidebearings of the composite and of the accent (asb).
void seac(Interpreter& in, double asb, double adx, double ady, uint32_t base, uint32_t accent) {
    if (base > 255 || accent > 255)
        return;
    uint16_t baseSid = kCffStandardEncoding[base];
    uint16_t accentSid = kCffStandardEncoding[accent];
    int32_t baseGlyph = baseSid != 0 ? glyphNamed(in.font, kCffStandardStrings[baseSid]) : -1;
    int32_t accentGlyph = accentSid != 0 ? glyphNamed(in.font, kCffStandardStrings[accentSid]) : -1;
    if (baseGlyph < 0 || accentGlyph < 0)
        return;
    close(in);
    PrVec2 width = in.width;
    PrVec2 sidebearing = in.sidebearing;
    for (uint32_t component = 0; component < 2; ++component) {
        Interpreter part{.font = in.font, .path = in.path};
        part.origin = component == 0 ? PrVec2{0, 0} : PrVec2{float(adx - asb) + sidebearing.x, float(ady)};
        run(part, in.font.glyphs.data[component == 0 ? baseGlyph : accentGlyph], 0);
        close(part);
    }
    in.width = width;
    in.sidebearing = sidebearing;
    in.ended = true;
}

// Runs an OtherSubr (8.4): the flex mechanism (0 through 2) and hint replacement (3) draw or return what they mean to,
// and another passes its arguments back to the pops that follow it.
void callOther(Interpreter& in, uint32_t index, const double* args, uint32_t count) {
    in.otherCount = 0;
    switch (index) {
        case 0:
            // The end of a flex: its reference point and six points that are two curves.
            if (in.flexing && in.flexCount == kFlexPoints) {
                in.flexing = false;
                curveTo(in, in.flex[1], in.flex[2], in.flex[3]);
                curveTo(in, in.flex[4], in.flex[5], in.flex[6]);
            }
            in.flexing = false;
            in.others[in.otherCount++] = double(in.point.y);
            in.others[in.otherCount++] = double(in.point.x);
            return;
        case 1:
            in.flexing = true;
            in.flexCount = 0;
            return;
        case 2:
            return;
        case 3:
            in.others[in.otherCount++] = 3;
            return;
        default:
            for (uint32_t i = count; i-- > 0;)
                in.others[in.otherCount++] = args[i];
            return;
    }
}

bool run(Interpreter& in, const Glyph& glyph, uint32_t depth) {
    if (depth > kMaxCallDepth)
        return false;
    const uint8_t* code = glyph.code;
    uint32_t size = glyph.size;
    uint32_t at = 0;
    double* s = in.stack;
    while (at < size && !in.ended) {
        uint8_t v = code[at++];
        if (v >= 32) {
            double value = 0;
            if (v <= 246) {
                value = int32_t(v) - 139;
            } else if (v <= 250) {
                if (at >= size)
                    return false;
                value = (int32_t(v) - 247) * 256 + code[at++] + 108;
            } else if (v <= 254) {
                if (at >= size)
                    return false;
                value = -(int32_t(v) - 251) * 256 - code[at++] - 108;
            } else {
                if (at + 4 > size)
                    return false;
                value = int32_t(uint32_t(code[at]) << 24 | uint32_t(code[at + 1]) << 16 |
                    uint32_t(code[at + 2]) << 8 | code[at + 3]);
                at += 4;
            }
            if (in.count < kMaxStack)
                s[in.count++] = value;
            continue;
        }
        uint32_t n = in.count;
        PrVec2 p = in.point;
        switch (v) {
            case 1:                 // hstem
            case 3:                 // vstem
                break;
            case 4:                 // vmoveto
                if (n >= 1)
                    moveTo(in, PrVec2{p.x, p.y + float(s[n - 1])});
                break;
            case 5:                 // rlineto
                if (n >= 2)
                    lineTo(in, PrVec2{p.x + float(s[n - 2]), p.y + float(s[n - 1])});
                break;
            case 6:                 // hlineto
                if (n >= 1)
                    lineTo(in, PrVec2{p.x + float(s[n - 1]), p.y});
                break;
            case 7:                 // vlineto
                if (n >= 1)
                    lineTo(in, PrVec2{p.x, p.y + float(s[n - 1])});
                break;
            case 8:                 // rrcurveto
                if (n >= 6) {
                    PrVec2 c1{p.x + float(s[n - 6]), p.y + float(s[n - 5])};
                    PrVec2 c2{c1.x + float(s[n - 4]), c1.y + float(s[n - 3])};
                    curveTo(in, c1, c2, PrVec2{c2.x + float(s[n - 2]), c2.y + float(s[n - 1])});
                }
                break;
            case 9:                 // closepath
                close(in);
                break;
            case 10: {              // callsubr
                if (n < 1)
                    return false;
                in.count = n - 1;
                int32_t index = int32_t(s[n - 1]);
                if (index < 0 || uint32_t(index) >= in.font.subrs.count)
                    return false;
                if (!run(in, in.font.subrs.data[index], depth + 1))
                    return false;
                continue;
            }
            case 11:                // return
                return true;
            case 13:                // hsbw
                if (n >= 2) {
                    in.sidebearing = PrVec2{float(s[0]), 0};
                    in.width = PrVec2{float(s[1]), 0};
                    in.point = in.sidebearing;
                }
                break;
            case 14:                // endchar
                close(in);
                in.ended = true;
                break;
            case 21:                // rmoveto
                if (n >= 2)
                    moveTo(in, PrVec2{p.x + float(s[n - 2]), p.y + float(s[n - 1])});
                break;
            case 22:                // hmoveto
                if (n >= 1)
                    moveTo(in, PrVec2{p.x + float(s[n - 1]), p.y});
                break;
            case 30:                // vhcurveto
                if (n >= 4) {
                    PrVec2 c1{p.x, p.y + float(s[n - 4])};
                    PrVec2 c2{c1.x + float(s[n - 3]), c1.y + float(s[n - 2])};
                    curveTo(in, c1, c2, PrVec2{c2.x + float(s[n - 1]), c2.y});
                }
                break;
            case 31:                // hvcurveto
                if (n >= 4) {
                    PrVec2 c1{p.x + float(s[n - 4]), p.y};
                    PrVec2 c2{c1.x + float(s[n - 3]), c1.y + float(s[n - 2])};
                    curveTo(in, c1, c2, PrVec2{c2.x, c2.y + float(s[n - 1])});
                }
                break;
            case 12: {
                if (at >= size)
                    return false;
                uint8_t escape = code[at++];
                switch (escape) {
                    case 0:         // dotsection
                    case 1:         // vstem3
                    case 2:         // hstem3
                        break;
                    case 6:         // seac
                        if (n >= 5)
                            seac(in, s[n - 5], s[n - 4], s[n - 3], uint32_t(s[n - 2]), uint32_t(s[n - 1]));
                        in.count = 0;
                        return true;
                    case 7:         // sbw
                        if (n >= 4) {
                            in.sidebearing = PrVec2{float(s[0]), float(s[1])};
                            in.width = PrVec2{float(s[2]), float(s[3])};
                            in.point = in.sidebearing;
                        }
                        break;
                    case 12:        // div, which leaves its quotient
                        if (n >= 2) {
                            s[n - 2] = s[n - 1] != 0 ? s[n - 2] / s[n - 1] : 0;
                            in.count = n - 1;
                        }
                        continue;
                    case 16: {      // callothersubr
                        if (n < 2)
                            return false;
                        uint32_t index = uint32_t(s[n - 1]);
                        uint32_t args = uint32_t(s[n - 2]);
                        if (args > n - 2)
                            return false;
                        in.count = n - 2 - args;
                        callOther(in, index, s + in.count, args);
                        continue;
                    }
                    case 17:        // pop, which takes what callothersubr left
                        if (in.count < kMaxStack)
                            s[in.count++] = in.otherCount != 0 ? in.others[--in.otherCount] : 0;
                        continue;
                    case 33:        // setcurrentpoint
                        if (n >= 2)
                            in.point = PrVec2{float(s[n - 2]), float(s[n - 1])};
                        break;
                    default:
                        break;
                }
                break;
            }
            default:
                break;
        }
        in.count = 0;
    }
    return true;
}

// Returns the SID of a standard string, or 0 for a name that is not one.
uint32_t standardSid(PrStringView name) {
    for (uint32_t sid = 1; sid < kCffStandardStringCount; ++sid) {
        if (name == PrStringView{kCffStandardStrings[sid]})
            return sid;
    }
    return 0;
}

// Appends an INDEX of one item.
void putIndexOf(RawArray<uint8_t>& out, PrStringView item) {
    RawArray<uint8_t> data;
    RawArray<uint32_t> ends;
    data.append(reinterpret_cast<const uint8_t*>(item.data), uint32_t(item.size));
    ends.push(data.count);
    cffWriteIndex(out, data, ends);
    data.reset();
    ends.reset();
}

// Writes the font as CFF: its glyphs with .notdef first, then those that the encoding names in the order of their first
// codes, then the rest, so that the encoding is a format 0 array of codes with supplements for the codes after a
// glyph's first.
void writeCff(const Type1& font, RawArray<uint8_t>& out) {
    RawArray<uint32_t> order;
    RawArray<uint8_t> placed;
    for (uint32_t i = 0; i < font.glyphs.count; ++i)
        placed.push(0);
    int32_t notdef = glyphNamed(font, ".notdef");
    if (notdef >= 0) {
        order.push(uint32_t(notdef));
        placed.data[notdef] = 1;
    } else {
        order.push(~0u);
    }
    PrStringView names[256];
    for (uint32_t code = 0; code < 256; ++code) {
        if (font.standardEncoding)
            names[code] = PrStringView{kCffStandardStrings[kCffStandardEncoding[code]]};
        else
            names[code] = font.encoding[code];
    }
    RawArray<uint8_t> codes;
    RawArray<uint8_t> supplementCodes;
    RawArray<uint32_t> supplementGlyphs;
    for (uint32_t code = 0; code < 256; ++code) {
        if (names[code].size == 0)
            continue;
        int32_t glyph = glyphNamed(font, names[code]);
        if (glyph < 0 || glyph == notdef)
            continue;
        if (placed.data[glyph] == 0) {
            placed.data[glyph] = 1;
            order.push(uint32_t(glyph));
            codes.push(uint8_t(code));
        } else {
            supplementCodes.push(uint8_t(code));
            supplementGlyphs.push(uint32_t(glyph));
        }
    }
    for (uint32_t i = 0; i < font.glyphs.count; ++i) {
        if (placed.data[i] == 0)
            order.push(i);
    }

    // The glyphs' names, as SIDs, with the strings that are not standard.
    RawArray<uint8_t> strings;
    RawArray<uint32_t> stringEnds;
    auto sidOf = [&](PrStringView name) {
        uint32_t sid = standardSid(name);
        if (sid != 0)
            return sid;
        strings.append(reinterpret_cast<const uint8_t*>(name.data), uint32_t(name.size));
        stringEnds.push(strings.count);
        return kCffStandardStringCount + stringEnds.count - 1;
    };
    // Each glyph's SID, by its index in the font's program, which the supplements of the encoding name it by too.
    RawArray<uint32_t> sids;
    for (uint32_t i = 0; i < font.glyphs.count; ++i)
        sids.push(0);
    RawArray<uint8_t> charset;
    charset.push(0);
    for (uint32_t i = 1; i < order.count; ++i) {
        uint32_t sid = sidOf(font.glyphs.data[order.data[i]].name);
        sids.data[order.data[i]] = sid;
        fontPut16(charset, sid);
    }

    RawArray<uint8_t> encoding;
    encoding.push(supplementCodes.count != 0 ? 0x80 : 0);
    uint32_t encoded = codes.count < 255 ? codes.count : 255;
    encoding.push(uint8_t(encoded));
    encoding.append(codes.data, encoded);
    if (supplementCodes.count != 0) {
        uint32_t supplements = supplementCodes.count < 255 ? supplementCodes.count : 255;
        encoding.push(uint8_t(supplements));
        for (uint32_t i = 0; i < supplements; ++i) {
            encoding.push(supplementCodes.data[i]);
            fontPut16(encoding, sids.data[supplementGlyphs.data[i]]);
        }
    }

    // The charstrings, each run to its outline and written with its width.
    RawArray<uint8_t> charData;
    RawArray<uint32_t> charEnds;
    PrPath* path = prPathCreate();
    for (uint32_t i = 0; i < order.count; ++i) {
        prPathClear(path);
        float width = 0;
        if (order.data[i] != ~0u) {
            Interpreter in{.font = font, .path = path};
            run(in, font.glyphs.data[order.data[i]], 0);
            close(in);
            width = in.width.x;
        }
        cffWriteCharString(charData, path, &width, CffCoordinates_Exact);
        charEnds.push(charData.count);
    }
    prPathDestroy(path);

    RawArray<uint8_t> privateDict;
    cffWriteNumber(privateDict, 0);
    cffWriteOperator(privateDict, CffDictOp_NominalWidthX);

    // The top DICT, whose offsets are of a fixed size so that its size is known before they are.
    bool defaultMatrix = font.matrix[0] == 0.001 && font.matrix[1] == 0 && font.matrix[2] == 0 &&
        font.matrix[3] == 0.001 && font.matrix[4] == 0 && font.matrix[5] == 0;
    auto topDict = [&](int32_t charsetAt, int32_t encodingAt, int32_t charStringsAt, int32_t privateAt) {
        RawArray<uint8_t> top;
        for (uint32_t i = 0; i < 4; ++i)
            cffWriteNumber(top, font.bbox[i]);
        cffWriteOperator(top, CffDictOp_FontBBox);
        if (!defaultMatrix) {
            for (uint32_t i = 0; i < 6; ++i)
                cffWriteNumber(top, font.matrix[i]);
            cffWriteOperator(top, CffDictOp_FontMatrix);
        }
        cffWriteOffset(top, charsetAt);
        cffWriteOperator(top, CffDictOp_Charset);
        cffWriteOffset(top, encodingAt);
        cffWriteOperator(top, CffDictOp_Encoding);
        cffWriteOffset(top, charStringsAt);
        cffWriteOperator(top, CffDictOp_CharStrings);
        cffWriteOffset(top, int32_t(privateDict.count));
        cffWriteOffset(top, privateAt);
        cffWriteOperator(top, CffDictOp_Private);
        return top;
    };
    PrStringView fontName = font.fontName.size != 0 ? font.fontName : PrStringView{"Type1"};
    RawArray<uint8_t> head;
    head.push(1);
    head.push(0);
    head.push(4);
    head.push(4);
    putIndexOf(head, fontName);
    RawArray<uint8_t> placeholder = topDict(0, 0, 0, 0);
    uint32_t topSize = placeholder.count;
    placeholder.reset();
    RawArray<uint8_t> tail;
    cffWriteIndex(tail, strings, stringEnds);
    fontPut16(tail, 0);                     // no global subroutines

    // An INDEX of one item of `topSize` bytes takes 2 + 1 + 2 * offSize bytes before it.
    uint32_t offSize = topSize + 1 <= 0xff ? 1 : 2;
    uint32_t base = head.count + 3 + 2 * offSize + topSize + tail.count;
    int32_t charsetAt = int32_t(base);
    int32_t encodingAt = charsetAt + int32_t(charset.count);
    int32_t charStringsAt = encodingAt + int32_t(encoding.count);
    RawArray<uint8_t> charStrings;
    cffWriteIndex(charStrings, charData, charEnds);
    int32_t privateAt = charStringsAt + int32_t(charStrings.count);
    RawArray<uint8_t> top = topDict(charsetAt, encodingAt, charStringsAt, privateAt);
    RawArray<uint8_t> topIndex;
    RawArray<uint32_t> topEnds;
    topEnds.push(top.count);
    cffWriteIndex(topIndex, top, topEnds);

    out.append(head.data, head.count);
    out.append(topIndex.data, topIndex.count);
    out.append(tail.data, tail.count);
    out.append(charset.data, charset.count);
    out.append(encoding.data, encoding.count);
    out.append(charStrings.data, charStrings.count);
    out.append(privateDict.data, privateDict.count);

    placed.reset();
    codes.reset();
    supplementCodes.reset();
    strings.reset();
    charset.reset();
    encoding.reset();
    charData.reset();
    privateDict.reset();
    head.reset();
    tail.reset();
    charStrings.reset();
    top.reset();
    topIndex.reset();
    order.reset();
    supplementGlyphs.reset();
    stringEnds.reset();
    sids.reset();
    charEnds.reset();
    topEnds.reset();
}

// ---------------------------------------------------------------------------------------------------------------------
// CID-keyed fonts (CIDFontType 0)

// The most CIDs and font dictionaries that a CFF font holds.
constexpr uint32_t kMaxCids = 65535;
constexpr uint32_t kMaxFontDicts = 256;

// A font dictionary of FDArray: its matrix and its Private's subroutine map, and `font`, which holds its subroutines
// and its lenIV.
struct FontDict {
    Type1 font;
    double matrix[6];
    uint32_t subrMapOffset;
    uint32_t subrBytes;
    uint32_t subrCount;
};

// The parts of a CID-keyed font that the conversion reads: its header, and the binary data after StartData, which holds
// the CIDMap, the subroutine maps and the charstrings that they point to.
struct CidFont {
    PrStringView fontName;
    PrStringView registry;
    PrStringView ordering;
    double supplement;
    double matrix[6];
    double bbox[4];
    uint32_t cidMapOffset;
    uint32_t fdBytes;
    uint32_t gdBytes;
    uint32_t cidCount;
    RawArray<FontDict> fontDicts;
    RawArray<uint8_t> data;             // the binary data
    RawArray<uint8_t> decrypted;        // the charstrings and subroutines, decrypted, which glyphs point into
    RawArray<Glyph> glyphs;             // by CID, empty for a CID that has no charstring
    RawArray<uint8_t> glyphFontDicts;   // by CID

    void reset() {
        for (FontDict& fd : fontDicts)
            fd.font.reset();
        fontDicts.reset();
        data.reset();
        decrypted.reset();
        glyphs.reset();
        glyphFontDicts.reset();
    }
};

// Returns the offset of the first `text` in `bytes` from `from`, or `bytes.size` if there is none.
size_t find(PrByteView bytes, size_t from, PrStringView text) {
    for (size_t at = from; at + text.size <= bytes.size; ++at) {
        if (prMemCompare(bytes.data + at, text.data, text.size) == 0)
            return at;
    }
    return bytes.size;
}

// Returns true if the font is CID-keyed: its header names it a CIDFont resource, or gives its CIDFontType.
bool isCidKeyed(PrByteView bytes) {
    PrByteView header{bytes.data, bytes.size < 4096 ? bytes.size : 4096};
    if (find(header, 0, "Resource-CIDFont") != header.size)
        return true;
    Scanner s{header.data, uint32_t(header.size), 0};
    return s.seek("CIDFontType");
}

// Reads the string after the key, without its parentheses, from the scanner's position.
PrStringView stringAfter(Scanner s, const char* key) {
    Token token{};
    if (!s.seek(key) || !s.next(&token) || token.size < 2 || token.data[0] != '(')
        return PrStringView{};
    return PrStringView{reinterpret_cast<const char*>(token.data + 1), token.size - 2};
}

// Reads the number after the key from the scanner's position, within [low, high], or returns `fallback` if there is
// none.
double numberAfter(Scanner s, const char* key, double fallback, double low, double high) {
    Token token{};
    double value = 0;
    return s.seek(key) && s.next(&token) && numberOf(token, &value) ? prF64Clamp(value, low, high) : fallback;
}

// Reads the big-endian integer of `size` bytes at `at` of the data, or returns false if it is outside it.
bool readOffset(const RawArray<uint8_t>& data, uint64_t at, uint32_t size, uint32_t* out) {
    if (size > 4 || at + size > data.count)
        return false;
    uint32_t value = 0;
    for (uint32_t i = 0; i < size; ++i)
        value = value << 8 | data.data[at + i];
    *out = value;
    return true;
}

// Reads the font dictionaries of FDArray, each from its begin to its end: its matrix, and its Private's lenIV and
// subroutine map. Procedures, which OtherSubrs holds, are skipped.
void readFontDicts(Scanner s, CidFont& font) {
    Token token{};
    double count = 0;
    if (!s.seek("FDArray") || !s.next(&token) || !numberOf(token, &count) || count < 1)
        return;
    uint32_t dicts = count < kMaxFontDicts ? uint32_t(count) : kMaxFontDicts;
    uint32_t depth = 0;
    uint32_t procedures = 0;
    FontDict* fd = nullptr;
    while (s.next(&token)) {
        if (token.is("{")) {
            ++procedures;
        } else if (token.is("}")) {
            procedures -= procedures != 0 ? 1 : 0;
        } else if (procedures != 0) {
            continue;
        } else if (token.is("begin")) {
            if (depth++ == 0) {
                if (font.fontDicts.count == dicts)
                    break;
                font.fontDicts.push(FontDict{
                    .font = {},
                    .matrix = {0.001, 0, 0, 0.001, 0, 0},
                    .subrMapOffset = 0,
                    .subrBytes = 0,
                    .subrCount = 0,
                });
                fd = &font.fontDicts.last();
                fd->font.lenIV = 4;
            }
        } else if (token.is("end")) {
            depth -= depth != 0 ? 1 : 0;
        } else if (fd != nullptr && depth != 0 && token.name) {
            PrStringView key = token.view();
            double value = 0;
            if (key == "FontMatrix") {
                double matrix[6] = {};
                if (readNumbers(s, matrix, 6))
                    prMemCopy(fd->matrix, matrix, sizeof(matrix));
            } else if (key == "lenIV" || key == "SubrMapOffset" || key == "SDBytes" || key == "SubrCount") {
                if (!s.next(&token) || !numberOf(token, &value))
                    continue;
                if (key == "lenIV")
                    fd->font.lenIV = int32_t(prF64Clamp(value, -1, 64));
                else if (key == "SubrMapOffset")
                    fd->subrMapOffset = uint32_t(prF64Clamp(value, 0, 4294967295.0));
                else if (key == "SDBytes")
                    fd->subrBytes = uint32_t(prF64Clamp(value, 0, 4));
                else
                    fd->subrCount = uint32_t(prF64Clamp(value, 0, 65536));
            }
        }
    }
}

// Reads the font's header, which runs to StartData, and its data, which follows StartData and the one space after it,
// in binary or hexadecimal as the `(Binary) length` or `(Hex) length` before StartData says.
bool parseCidHeader(PrByteView bytes, CidFont& font) {
    size_t found = find(bytes, 0, "StartData");
    if (found == bytes.size)
        return false;
    Scanner s{bytes.data, uint32_t(found), 0};
    Scanner last = s;
    Token token{};
    Token previous[2] = {};
    while (last.next(&token)) {
        previous[0] = previous[1];
        previous[1] = token;
    }
    double length = 0;
    if (!numberOf(previous[1], &length) || length <= 0)
        return false;
    size_t at = found + 10;
    if (at > bytes.size)
        return false;
    if (previous[0].view() == "(Hex)") {
        int32_t high = -1;
        for (; at < bytes.size && font.data.count < length && bytes.data[at] != '>'; ++at) {
            int32_t digit = hexDigit(bytes.data[at]);
            if (digit < 0)
                continue;
            if (high < 0) {
                high = digit;
            } else {
                font.data.push(uint8_t(high << 4 | digit));
                high = -1;
            }
        }
    } else {
        size_t size = double(bytes.size - at) < length ? bytes.size - at : size_t(length);
        font.data.append(bytes.data + at, uint32_t(size));
    }

    Scanner name = s;
    if (name.seek("CIDFontName") && name.next(&token) && token.name)
        font.fontName = token.view();
    font.registry = stringAfter(s, "Registry");
    font.ordering = stringAfter(s, "Ordering");
    font.supplement = numberAfter(s, "Supplement", 0, 0, 65535);
    font.cidMapOffset = uint32_t(numberAfter(s, "CIDMapOffset", 0, 0, 4294967295.0));
    font.fdBytes = uint32_t(numberAfter(s, "FDBytes", 0, 0, 4));
    font.gdBytes = uint32_t(numberAfter(s, "GDBytes", 0, 0, 4));
    font.cidCount = uint32_t(numberAfter(s, "CIDCount", 0, 0, kMaxCids));
    // The FontMatrix and FontBBox of the CIDFont itself are those before FDArray, whose dictionaries have their own.
    double identity[6] = {1, 0, 0, 1, 0, 0};
    prMemCopy(font.matrix, identity, sizeof(identity));
    prMemZero(font.bbox, sizeof(font.bbox));
    Scanner before = s;
    while (before.next(&token) && !(token.name && token.view() == "FDArray")) {
        if (token.name && token.view() == "FontMatrix") {
            double matrix[6] = {};
            if (readNumbers(before, matrix, 6))
                prMemCopy(font.matrix, matrix, sizeof(matrix));
        } else if (token.name && token.view() == "FontBBox") {
            double bbox[4] = {};
            if (readNumbers(before, bbox, 4))
                prMemCopy(font.bbox, bbox, sizeof(bbox));
        }
    }
    readFontDicts(s, font);
    return font.fontDicts.count != 0 && font.gdBytes != 0 && font.cidCount != 0;
}

// Where a charstring or subroutine's decrypted bytes are in `decrypted`.
struct Part {
    uint32_t start;
    uint32_t size;
};

// Copies the bytes [start, end) of the data to the decrypted bytes, decrypted unless lenIV is -1, and returns where
// they are without the bytes that lenIV skips. Returns an empty part if they are not within the data.
Part decryptPart(CidFont& font, uint32_t start, uint32_t end, int32_t lenIV) {
    if (end <= start || end > font.data.count)
        return Part{};
    uint32_t size = end - start;
    uint32_t at = font.decrypted.count;
    font.decrypted.append(font.data.data + start, size);
    uint32_t skip = 0;
    if (lenIV >= 0) {
        decrypt(font.decrypted.data + at, size, kCharStringKey);
        skip = uint32_t(lenIV) < size ? uint32_t(lenIV) : size;
    }
    return Part{at + skip, size - skip};
}

// Reads each CID's charstring and font dictionary by the CIDMap, and each font dictionary's subroutines by its
// subroutine map, whose offsets each end the part that the one before begins. Returns false if no CID has a charstring.
bool parseCidData(CidFont& font) {
    RawArray<Part> subrs;
    for (const FontDict& fd : font.fontDicts) {
        for (uint32_t i = 0; i < fd.subrCount; ++i) {
            uint64_t at = uint64_t(fd.subrMapOffset) + uint64_t(i) * fd.subrBytes;
            uint32_t start = 0;
            uint32_t end = 0;
            bool read = readOffset(font.data, at, fd.subrBytes, &start) &&
                readOffset(font.data, at + fd.subrBytes, fd.subrBytes, &end);
            subrs.push(read ? decryptPart(font, start, end, fd.font.lenIV) : Part{});
        }
    }
    RawArray<Part> charStrings;
    uint32_t entry = font.fdBytes + font.gdBytes;
    for (uint32_t cid = 0; cid < font.cidCount; ++cid) {
        uint64_t at = uint64_t(font.cidMapOffset) + uint64_t(cid) * entry;
        uint32_t fd = 0;
        uint32_t start = 0;
        uint32_t end = 0;
        if (!readOffset(font.data, at, font.fdBytes, &fd) || !readOffset(font.data, at + font.fdBytes, font.gdBytes, &start) ||
                !readOffset(font.data, at + entry + font.fdBytes, font.gdBytes, &end))
            break;
        bool known = fd < font.fontDicts.count;
        charStrings.push(known ? decryptPart(font, start, end, font.fontDicts.data[fd].font.lenIV) : Part{});
        font.glyphFontDicts.push(uint8_t(known ? fd : 0));
    }
    // The decrypted bytes are whole, and the glyphs and subroutines point into them.
    uint32_t next = 0;
    for (FontDict& fd : font.fontDicts) {
        for (uint32_t i = 0; i < fd.subrCount; ++i, ++next)
            fd.font.subrs.push(Glyph{{}, font.decrypted.data + subrs.data[next].start, subrs.data[next].size});
    }
    bool any = false;
    for (Part part : charStrings) {
        font.glyphs.push(Glyph{{}, font.decrypted.data + part.start, part.size});
        any = any || part.size != 0;
    }
    subrs.reset();
    charStrings.reset();
    return any;
}

// Returns the matrix of a PostScript array's six numbers.
PrAffine2 affineOf(const double (&m)[6]) {
    return PrAffine2{float(m[0]), float(m[1]), float(m[2]), float(m[3]), float(m[4]), float(m[5])};
}

// Writes the font as a CID-keyed CFF font: CID 0 as its .notdef, then each CID that has a charstring in order. Its one
// font DICT's matrix is that of the first font dictionary with the CIDFont's own, and the outlines and widths of a
// glyph of another font dictionary are transformed from that dictionary's to it, so that every glyph's units are the
// same.
void writeCidCff(const CidFont& font, RawArray<uint8_t>& out) {
    PrAffine2 top = affineOf(font.matrix);
    PrAffine2 common = prAffine2Concat(affineOf(font.fontDicts.data[0].matrix), top);
    PrAffine2 toCommon = prAffine2Identity();
    if (!prAffine2Invert(common, &toCommon))
        common = PrAffine2{0.001f, 0, 0, 0.001f, 0, 0};
    RawArray<uint8_t> charData;
    RawArray<uint32_t> charEnds;
    RawArray<uint8_t> charset;
    charset.push(0);
    uint32_t glyphCount = 0;
    PrPath* path = prPathCreate();
    for (uint32_t cid = 0; cid < font.glyphs.count; ++cid) {
        const Glyph& glyph = font.glyphs.data[cid];
        if (cid != 0 && glyph.size == 0)
            continue;
        prPathClear(path);
        float width = 0;
        if (glyph.size != 0) {
            const FontDict& fd = font.fontDicts.data[font.glyphFontDicts.data[cid]];
            Interpreter in{.font = fd.font, .path = path};
            run(in, glyph, 0);
            close(in);
            PrAffine2 transform = prAffine2Concat(prAffine2Concat(affineOf(fd.matrix), top), toCommon);
            prPathTransform(path, transform);
            width = in.width.x * transform.a + in.width.y * transform.c;
        }
        cffWriteCharString(charData, path, &width, CffCoordinates_Exact);
        charEnds.push(charData.count);
        if (cid != 0)
            fontPut16(charset, cid);
        ++glyphCount;
    }
    prPathDestroy(path);

    // FDSelect: every glyph is in the one font DICT, as one range.
    RawArray<uint8_t> fdSelect;
    fdSelect.push(3);
    fontPut16(fdSelect, 1);
    fontPut16(fdSelect, 0);
    fdSelect.push(0);
    fontPut16(fdSelect, glyphCount);

    // The strings that ROS names.
    RawArray<uint8_t> strings;
    RawArray<uint32_t> stringEnds;
    PrStringView registry = font.registry.size != 0 ? font.registry : PrStringView{"Adobe"};
    PrStringView ordering = font.ordering.size != 0 ? font.ordering : PrStringView{"Identity"};
    strings.append(reinterpret_cast<const uint8_t*>(registry.data), uint32_t(registry.size));
    stringEnds.push(strings.count);
    strings.append(reinterpret_cast<const uint8_t*>(ordering.data), uint32_t(ordering.size));
    stringEnds.push(strings.count);

    // The font DICT's Private DICT holds only the nominal width, since the charstrings draw their subroutines' outlines
    // themselves. The DICTs' operands are of fixed size, so their sizes do not depend on the offsets that they hold.
    RawArray<uint8_t> privateDict;
    cffWriteNumber(privateDict, 0);
    cffWriteOperator(privateDict, CffDictOp_NominalWidthX);
    auto fontDict = [&](RawArray<uint8_t>& index, int32_t privateAt) {
        RawArray<uint8_t> dict;
        RawArray<uint32_t> ends;
        cffWriteOffset(dict, int32_t(privateDict.count));
        cffWriteOffset(dict, privateAt);
        cffWriteOperator(dict, CffDictOp_Private);
        ends.push(dict.count);
        cffWriteIndex(index, dict, ends);
        dict.reset();
        ends.reset();
    };
    double matrix[6] = {
        double(common.a), double(common.b), double(common.c), double(common.d), double(common.e), double(common.f),
    };
    auto topDict = [&](RawArray<uint8_t>& dict, int32_t charsetAt, int32_t fdSelectAt, int32_t charStringsAt,
            int32_t fdArrayAt) {
        cffWriteOffset(dict, int32_t(kCffStandardStringCount));
        cffWriteOffset(dict, int32_t(kCffStandardStringCount) + 1);
        cffWriteNumber(dict, font.supplement);
        cffWriteOperator(dict, CffDictOp_Ros);
        for (uint32_t i = 0; i < 4; ++i)
            cffWriteNumber(dict, font.bbox[i]);
        cffWriteOperator(dict, CffDictOp_FontBBox);
        for (uint32_t i = 0; i < 6; ++i)
            cffWriteNumber(dict, matrix[i]);
        cffWriteOperator(dict, CffDictOp_FontMatrix);
        cffWriteOffset(dict, int32_t(font.cidCount));
        cffWriteOperator(dict, CffDictOp_CidCount);
        cffWriteOffset(dict, charsetAt);
        cffWriteOperator(dict, CffDictOp_Charset);
        cffWriteOffset(dict, fdSelectAt);
        cffWriteOperator(dict, CffDictOp_FdSelect);
        cffWriteOffset(dict, charStringsAt);
        cffWriteOperator(dict, CffDictOp_CharStrings);
        cffWriteOffset(dict, fdArrayAt);
        cffWriteOperator(dict, CffDictOp_FdArray);
    };

    RawArray<uint8_t> head;
    head.push(1);
    head.push(0);
    head.push(4);
    head.push(4);
    putIndexOf(head, font.fontName.size != 0 ? font.fontName : PrStringView{"CIDFont"});
    RawArray<uint8_t> dict;
    topDict(dict, 0, 0, 0, 0);
    RawArray<uint32_t> topEnds;
    topEnds.push(dict.count);
    RawArray<uint8_t> topIndex;
    cffWriteIndex(topIndex, dict, topEnds);
    RawArray<uint8_t> tail;
    cffWriteIndex(tail, strings, stringEnds);
    fontPut16(tail, 0);                     // no global subroutines
    uint32_t base = head.count + topIndex.count;
    int32_t charsetAt = int32_t(base + tail.count);
    tail.append(charset.data, charset.count);
    int32_t fdSelectAt = int32_t(base + tail.count);
    tail.append(fdSelect.data, fdSelect.count);
    int32_t charStringsAt = int32_t(base + tail.count);
    cffWriteIndex(tail, charData, charEnds);
    int32_t fdArrayAt = int32_t(base + tail.count);
    RawArray<uint8_t> measured;
    fontDict(measured, 0);
    fontDict(tail, fdArrayAt + int32_t(measured.count));
    tail.append(privateDict.data, privateDict.count);
    dict.clear();
    topDict(dict, charsetAt, fdSelectAt, charStringsAt, fdArrayAt);
    topIndex.clear();
    cffWriteIndex(topIndex, dict, topEnds);

    out.append(head.data, head.count);
    out.append(topIndex.data, topIndex.count);
    out.append(tail.data, tail.count);

    charData.reset();
    charEnds.reset();
    charset.reset();
    fdSelect.reset();
    strings.reset();
    stringEnds.reset();
    privateDict.reset();
    head.reset();
    dict.reset();
    topEnds.reset();
    topIndex.reset();
    tail.reset();
    measured.reset();
}

} // namespace

bool fontIsType1(PrByteView bytes) {
    if (bytes.size >= 2 && bytes.data[0] == 0x80 && bytes.data[1] == 0x01)
        return true;
    return bytes.size >= 2 && bytes.data[0] == '%' && bytes.data[1] == '!';
}

bool fontCffFromType1(PrByteView bytes, RawArray<uint8_t>& out) {
    if (isCidKeyed(bytes)) {
        CidFont font{};
        bool ok = parseCidHeader(bytes, font) && parseCidData(font);
        if (ok)
            writeCidCff(font, out);
        font.reset();
        return ok;
    }
    Type1 font{};
    bool ok = split(bytes, font) && parse(font);
    if (ok)
        writeCff(font, out);
    font.reset();
    return ok;
}

} // namespace pr_impl

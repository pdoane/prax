// The harness of the harfbuzz suite, which tools/suite/harfbuzz.py drives with HarfBuzz's shaping tests.
//
// A case is a run to shape, given as lines of a name and its values. The code points of a text are in hexadecimal, and
// a feature's range counts them.
//
//   font PATH
//   index FACE
//   text CODEPOINT...
//   before CODEPOINT...                the context on either side
//   after CODEPOINT...
//   direction ltr|rtl|ttb              the direction of the script unless given
//   script CODE
//   language TAG
//   size SIZE
//   variation TAG VALUE
//   feature TAG VALUE START END        END is -1 for the end of the text
//
// The harness answers with a line of JSON: whether the run was shaped, the font's units per em, the glyph of the space,
// the code points of the text that are default ignorable, and the glyphs, each its id, its name, the code point that
// its cluster starts at, and the position of its origin in font units with y up. The last position is that of the pen
// after the run.

#include "pr/array.h"
#include "pr/ascii.h"
#include "pr/file.h"
#include "pr/float_convert.h"
#include "pr/font.h"
#include "pr/string.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/unicode.h"
#include "pr/utf8.h"

#include "tools/harness/harness.h"
#include "tools/harness/harness_files.h"

using namespace harness;
using namespace pr;

namespace {

// A feature of a case, whose range counts code points.
struct CaseFeature {
    PrTextFeature feature;
    int32_t start;
    int32_t end;
};

// A case.
struct Case {
    String path;
    uint32_t index = 0;
    String text;
    String before;
    String after;
    Array<uint32_t> offsets;            // the byte that each code point of the text starts at, and the text's end
    String direction;
    String script;
    String language;
    float size = 0;
    Array<PrFontVariation> variations;
    Array<CaseFeature> features;
};

// The font of the last case, which the next often has too.
struct OpenFont {
    String path;
    uint32_t index;
    const PrFont* PR_NULLABLE font;
};

// Takes the first word of `*rest`.
PrStringView nextWord(PrStringView* rest) {
    size_t start = 0;
    while (start < rest->size && rest->data[start] == ' ')
        ++start;
    size_t end = start;
    while (end < rest->size && rest->data[end] != ' ')
        ++end;
    PrStringView word{rest->data + start, end - start};
    *rest = PrStringView{rest->data + end, rest->size - end};
    return word;
}

float nextNumber(PrStringView* rest) {
    double value = 0;
    prF64ParsePrefix(nextWord(rest), &value);
    return float(value);
}

int32_t nextInteger(PrStringView* rest) {
    return int32_t(nextNumber(rest));
}

// Takes a tag, which is written with an underscore for a space.
uint32_t nextTag(PrStringView* rest) {
    PrStringView word = nextWord(rest);
    uint8_t bytes[4] = {' ', ' ', ' ', ' '};
    for (size_t i = 0; i < 4 && i < word.size; ++i)
        bytes[i] = word.data[i] == '_' ? uint8_t(' ') : uint8_t(word.data[i]);
    return PR_FONT_TAG(bytes[0], bytes[1], bytes[2], bytes[3]);
}

// Appends the code points of `rest` to `out`, and the byte that each starts at to `offsets`.
void readCodePoints(PrStringView rest, String* out, Array<uint32_t>* PR_NULLABLE offsets) {
    for (PrStringView word = nextWord(&rest); word.size != 0; word = nextWord(&rest)) {
        uint32_t codePoint = 0;
        for (size_t i = 0; i < word.size; ++i)
            codePoint = codePoint << 4 | prAsciiHexValue(word.data[i]);
        char bytes[4];
        uint32_t length = prWtf8Encode(codePoint, bytes);
        if (offsets != nullptr)
            offsets->push(uint32_t(PrStringView(*out).size));
        out->append(PrStringView{bytes, length});
    }
    if (offsets != nullptr)
        offsets->push(uint32_t(PrStringView(*out).size));
}

bool readCase(PrStringView input, Case* out) {
    while (input.size != 0) {
        size_t end = 0;
        while (end < input.size && input.data[end] != '\n')
            ++end;
        PrStringView rest{input.data, end};
        input = PrStringView{input.data + end, input.size - end};
        if (input.size != 0)
            input = PrStringView{input.data + 1, input.size - 1};
        PrStringView name = nextWord(&rest);
        if (name == "font") {
            out->path = String(PrStringView{rest.data + 1, rest.size - 1});
        } else if (name == "index") {
            out->index = uint32_t(nextInteger(&rest));
        } else if (name == "text") {
            readCodePoints(rest, &out->text, &out->offsets);
        } else if (name == "before") {
            readCodePoints(rest, &out->before, nullptr);
        } else if (name == "after") {
            readCodePoints(rest, &out->after, nullptr);
        } else if (name == "direction") {
            out->direction = String(nextWord(&rest));
        } else if (name == "script") {
            out->script = String(nextWord(&rest));
        } else if (name == "language") {
            out->language = String(nextWord(&rest));
        } else if (name == "size") {
            out->size = nextNumber(&rest);
        } else if (name == "variation") {
            uint32_t tag = nextTag(&rest);
            out->variations.push(PrFontVariation{tag, nextNumber(&rest)});
        } else if (name == "feature") {
            CaseFeature feature{};
            feature.feature.tag = nextTag(&rest);
            feature.feature.value = uint32_t(nextInteger(&rest));
            feature.start = nextInteger(&rest);
            feature.end = nextInteger(&rest);
            out->features.push(feature);
        } else {
            return false;
        }
    }
    return out->offsets.count() != 0;
}

// Returns the byte that code point `index` of the text starts at, or UINT32_MAX for an index of -1.
uint32_t offsetOf(const Case& test, int32_t index) {
    if (index < 0)
        return UINT32_MAX;
    uint32_t last = test.offsets.count() - 1;
    return test.offsets[uint32_t(index) < last ? uint32_t(index) : last];
}

// Returns the font of the case, or null for a file that is no font.
const PrFont* PR_NULLABLE openFont(OpenFont* open, const Case& test) {
    if (open->font != nullptr && open->path == test.path && open->index == test.index)
        return open->font;
    if (open->font != nullptr)
        prFontRelease(open->font);
    *open = OpenFont{test.path, test.index, nullptr};
    const PrBlob* blob = prFileOpen(systemFiles(), test.path);
    if (blob == nullptr)
        return nullptr;
    const PrFont* font = nullptr;
    if (prFontCreate(blob, test.index, nullptr, &font) == PrStatus_Ok)
        open->font = font;
    prBlobRelease(blob);
    return open->font;
}

void writeRun(PrTextBuffer* out, const Case& test, const PrFont* font, PrStatus status, const PrTextGlyphBuffer* buffer) {
    float unitsPerEm = float(prFontMetrics(font).unitsPerEm);
    harnessAppendFormat(out, "{\"shaped\":%s,\"unitsPerEm\":%g,\"space\":%u,\"ignorable\":[",
        status == PrStatus_Ok ? "true" : "false", double(unitsPerEm), unsigned(prFontCodePointGlyph(font, ' ')));
    const char* separator = "";
    for (uint32_t i = 0; i + 1 < test.offsets.count(); ++i) {
        uint32_t codePoint = 0;
        prWtf8Decode(test.text, test.offsets[i], &codePoint);
        if ((prUnicodeFlags(codePoint) & PrUnicodeFlag_DefaultIgnorable) == 0)
            continue;
        harnessAppendFormat(out, "%s%u", separator, unsigned(i));
        separator = ",";
    }
    prTextBufferAppend(out, "],\"glyphs\":[");
    PrVec2 pen{0, 0};
    for (uint32_t i = 0; i < prTextGlyphBufferGlyphCount(buffer); ++i) {
        const PrTextGlyph& glyph = prTextGlyphBufferGlyphs(buffer)[i];
        uint32_t cluster = 0;
        while (test.offsets[cluster + 1] <= glyph.cluster)
            ++cluster;
        PrVec2 at = (pen + glyph.offset) * unitsPerEm;
        harnessAppendFormat(out, "%s[%u,", i != 0 ? "," : "", unsigned(glyph.id));
        harnessWriteString(out, prFontGlyphName(font, glyph.id));
        harnessAppendFormat(out, ",%u,%.6g,%.6g]", unsigned(cluster), double(at.x), double(-at.y));
        pen = pen + glyph.advance;
    }
    harnessAppendFormat(out, "],\"end\":[%.6g,%.6g]}", double(pen.x * unitsPerEm), double(-pen.y * unitsPerEm));
}

} // namespace

int main() {
    prCrashHandler();
    PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrTextGlyphBuffer* glyphs = prTextGlyphBufferCreate();
    HarnessCase input{};
    OpenFont open{};
    PrTextBuffer out{};
    while (harnessReadCase(&input)) {
        Case test;
        if (!readCase(prTextBufferView(&input.input), &test))
            return 1;
        prTextBufferClear(&out);
        const PrFont* font = openFont(&open, test);
        if (font == nullptr) {
            harnessWriteLine("{\"shaped\":false}");
            continue;
        }
        const PrFont* derived = nullptr;
        if (!test.variations.isEmpty()) {
            PrFontDerivation derivation = prFontDerivationDefault();
            derivation.variations = test.variations.begin();
            derivation.variationCount = test.variations.count();
            derived = prFontCreateDerived(font, &derivation);
            font = derived;
        }
        Array<PrTextFeature> features;
        for (const CaseFeature& feature : test.features) {
            PrTextFeature own = feature.feature;
            own.start = offsetOf(test, feature.start);
            own.end = offsetOf(test, feature.end);
            features.push(own);
        }
        PrTextRun run{};
        run.font = font;
        run.text = test.text;
        run.before = test.before;
        run.after = test.after;
        run.script = PrScript_Zzzz;
        for (uint32_t i = 0; i + 1 < test.offsets.count() && run.script == PrScript_Zzzz; ++i) {
            uint32_t codePoint = 0;
            prWtf8Decode(test.text, test.offsets[i], &codePoint);
            PrScript script = prUnicodeScript(codePoint);
            if (script != PrScript_Zyyy && script != PrScript_Zinh)
                run.script = script;
        }
        if (!test.script.isEmpty())
            run.script = prScriptFromCode(test.script);
        if (!test.language.isEmpty())
            run.locale = prLocaleFromTag(test.language);
        bool isBackward = test.direction == "rtl";
        if (test.direction.isEmpty())
            isBackward = prScriptDirection(run.script) == PrScriptDirection_RightToLeft;
        run.direction = isBackward ? PrTextDirection_Rtl : PrTextDirection_Ltr;
        run.axis = test.direction == "ttb" ? PrTextAxis_Vertical : PrTextAxis_Horizontal;
        run.size = test.size;
        run.features = features.begin();
        run.featureCount = features.count();
        PrStatus status = prTextShaperShape(shaper, &run, glyphs);
        writeRun(&out, test, font, status, glyphs);
        harnessWriteLine(prTextBufferView(&out));
        if (derived != nullptr)
            prFontRelease(derived);
    }
    if (open.font != nullptr)
        prFontRelease(open.font);
    prTextBufferReset(&out);
    harnessCaseReset(&input);
    prTextGlyphBufferDestroy(glyphs);
    prTextShaperDestroy(shaper);
    return 0;
}

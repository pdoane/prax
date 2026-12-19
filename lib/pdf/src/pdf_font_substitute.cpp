// The substitutes for fonts that are not embedded (ISO 32000-2, 9.6.2.2, 9.8).

#include "pdf/src/pdf_font_substitute.h"

#include "pr/ascii.h"
#include "pr/count_of.h"
#include "pr/mem.h"

namespace pr_impl {

namespace {

// The most words of a name that are read.
constexpr uint32_t kMaxWords = 24;

// The families of the standard fonts, and the fonts of their metrics that writers name instead (9.6.2.2), by the name
// of their family folded to lowercase, without spaces and without the MT and PS of Monotype's and PostScript's names.
struct StandardFamily {
    const char* name;
    const char* standard;               // the family of the standard font
};
constexpr StandardFamily kStandardFamilies[] = {
    {"arial", "Helvetica"},
    {"courier", "Courier"},
    {"couriernew", "Courier"},
    {"helvetica", "Helvetica"},
    {"liberationmono", "Courier"},
    {"liberationsans", "Helvetica"},
    {"liberationserif", "Times"},
    {"nimbusmonl", "Courier"},
    {"nimbusmonol", "Courier"},
    {"nimbusromno9l", "Times"},
    {"nimbussanl", "Helvetica"},
    {"standardsymbolsps", "Symbol"},
    {"standardsyml", "Symbol"},
    {"symbol", "Symbol"},
    {"times", "Times"},
    {"timesnewroman", "Times"},
    {"zapfdingbats", "ZapfDingbats"},
};

// Words of a family's name that place it in a class, by their lowercase text, found anywhere in the name. The classes
// are tried in this order, so that "SansSerif" is sans and "CenturyGothic" is not serif.
struct ClassWord {
    const char* word;
    PdfFontClass fontClass;
};
constexpr ClassWord kClassWords[] = {
    // Dingbats, before the words of text designs, and Wingdings, whose symbols are drawn in the Zapf Dingbats that a
    // reader has, as pdf.js draws them.
    {"dingbat", PdfFontClass_Dingbats},
    {"wingding", PdfFontClass_Dingbats},
    {"webding", PdfFontClass_Dingbats},
    // Monospaced designs.
    {"courier", PdfFontClass_Mono},
    {"mono", PdfFontClass_Mono},
    {"consol", PdfFontClass_Mono},
    {"typewriter", PdfFontClass_Mono},
    {"fixedsys", PdfFontClass_Mono},
    {"terminal", PdfFontClass_Mono},
    {"cmtt", PdfFontClass_Mono},
    {"lucidaconsole", PdfFontClass_Mono},
    {"monaco", PdfFontClass_Mono},
    {"menlo", PdfFontClass_Mono},
    {"ocr", PdfFontClass_Mono},
    // Sans serif designs.
    {"sans", PdfFontClass_Sans},
    {"arial", PdfFontClass_Sans},
    {"helvetica", PdfFontClass_Sans},
    {"helv", PdfFontClass_Sans},
    {"swiss", PdfFontClass_Sans},
    {"univers", PdfFontClass_Sans},
    {"frutiger", PdfFontClass_Sans},
    {"myriad", PdfFontClass_Sans},
    {"verdana", PdfFontClass_Sans},
    {"tahoma", PdfFontClass_Sans},
    {"calibri", PdfFontClass_Sans},
    {"candara", PdfFontClass_Sans},
    {"corbel", PdfFontClass_Sans},
    {"segoe", PdfFontClass_Sans},
    {"trebuchet", PdfFontClass_Sans},
    {"gill", PdfFontClass_Sans},
    {"futura", PdfFontClass_Sans},
    {"avenir", PdfFontClass_Sans},
    {"optima", PdfFontClass_Sans},
    {"lucidagrande", PdfFontClass_Sans},
    {"franklin", PdfFontClass_Sans},
    {"gothic", PdfFontClass_Sans},
    {"grotesk", PdfFontClass_Sans},
    {"grotesque", PdfFontClass_Sans},
    {"akzidenz", PdfFontClass_Sans},
    {"geneva", PdfFontClass_Sans},
    {"impact", PdfFontClass_Sans},
    {"rotis", PdfFontClass_Sans},
    {"officina", PdfFontClass_Sans},
    {"eurostile", PdfFontClass_Sans},
    {"roboto", PdfFontClass_Sans},
    {"arimo", PdfFontClass_Sans},
    {"meiryo", PdfFontClass_Sans},
    {"simhei", PdfFontClass_Sans},
    {"heiti", PdfFontClass_Sans},
    {"yahei", PdfFontClass_Sans},
    {"gulim", PdfFontClass_Sans},
    {"dotum", PdfFontClass_Sans},
    {"kakugo", PdfFontClass_Sans},
    {"kozgo", PdfFontClass_Sans},
    {"cmss", PdfFontClass_Sans},
    // Serif designs.
    {"serif", PdfFontClass_Serif},
    {"times", PdfFontClass_Serif},
    {"garamond", PdfFontClass_Serif},
    {"georgia", PdfFontClass_Serif},
    {"antiqua", PdfFontClass_Serif},
    {"minion", PdfFontClass_Serif},
    {"palatino", PdfFontClass_Serif},
    {"palladio", PdfFontClass_Serif},
    {"bookman", PdfFontClass_Serif},
    {"century", PdfFontClass_Serif},
    {"schoolbook", PdfFontClass_Serif},
    {"cambria", PdfFontClass_Serif},
    {"constantia", PdfFontClass_Serif},
    {"baskerville", PdfFontClass_Serif},
    {"bodoni", PdfFontClass_Serif},
    {"caslon", PdfFontClass_Serif},
    {"didot", PdfFontClass_Serif},
    {"perpetua", PdfFontClass_Serif},
    {"plantin", PdfFontClass_Serif},
    {"sabon", PdfFontClass_Serif},
    {"utopia", PdfFontClass_Serif},
    {"charter", PdfFontClass_Serif},
    {"bembo", PdfFontClass_Serif},
    {"goudy", PdfFontClass_Serif},
    {"janson", PdfFontClass_Serif},
    {"jenson", PdfFontClass_Serif},
    {"usherwood", PdfFontClass_Serif},
    {"rockwell", PdfFontClass_Serif},
    {"clarendon", PdfFontClass_Serif},
    {"lucidabright", PdfFontClass_Serif},
    {"souvenir", PdfFontClass_Serif},
    {"cochin", PdfFontClass_Serif},
    {"hoefler", PdfFontClass_Serif},
    {"stix", PdfFontClass_Serif},
    {"tinos", PdfFontClass_Serif},
    {"nimbusrom", PdfFontClass_Serif},
    {"dutch", PdfFontClass_Serif},
    {"mincho", PdfFontClass_Serif},
    {"ming", PdfFontClass_Serif},
    {"song", PdfFontClass_Serif},
    {"batang", PdfFontClass_Serif},
    {"fangsong", PdfFontClass_Serif},
    {"kaiti", PdfFontClass_Serif},
    {"kozmin", PdfFontClass_Serif},
    {"ryumin", PdfFontClass_Serif},
    {"heiseimin", PdfFontClass_Serif},
};

// The words of a style, and what each says: a weight, a slope or a width. A weak weight (Medium) gives way to the
// descriptor's weight, since some families name their bold Medium.
struct StyleWord {
    const char* word;
    float weight;
    bool weak;
    bool italic;
    float width;
};
constexpr StyleWord kStyleWords[] = {
    {"thin", 100, false, false, 0},
    {"hairline", 100, false, false, 0},
    {"extralight", 200, false, false, 0},
    {"ultralight", 200, false, false, 0},
    {"light", 300, false, false, 0},
    {"lt", 300, false, false, 0},
    {"regular", 400, false, false, 0},
    {"regu", 400, false, false, 0},
    {"reg", 400, false, false, 0},
    {"normal", 400, false, false, 0},
    {"roman", 400, false, false, 0},
    {"book", 400, false, false, 0},
    {"plain", 400, false, false, 0},
    {"medium", 500, true, false, 0},
    {"medi", 700, true, false, 0},          // URW's name for the bold of its Nimbus families
    {"med", 500, true, false, 0},
    {"md", 500, true, false, 0},
    {"semibold", 600, false, false, 0},
    {"demibold", 600, false, false, 0},
    {"demi", 600, false, false, 0},
    {"bold", 700, false, false, 0},
    {"bd", 700, false, false, 0},
    {"extrabold", 800, false, false, 0},
    {"ultrabold", 800, false, false, 0},
    {"heavy", 900, false, false, 0},
    {"black", 900, false, false, 0},
    {"blk", 900, false, false, 0},
    {"italic", 0, false, true, 0},
    {"ital", 0, false, true, 0},
    {"it", 0, false, true, 0},
    {"oblique", 0, false, true, 0},
    {"obl", 0, false, true, 0},
    {"slanted", 0, false, true, 0},
    {"slant", 0, false, true, 0},
    {"inclined", 0, false, true, 0},
    {"kursiv", 0, false, true, 0},
    {"ultracondensed", 0, false, false, 50},
    {"extracondensed", 0, false, false, 62.5f},
    {"compressed", 0, false, false, 62.5f},
    {"condensed", 0, false, false, 75},
    {"cond", 0, false, false, 75},
    {"cn", 0, false, false, 75},
    {"narrow", 0, false, false, 82},
    {"semicondensed", 0, false, false, 87.5f},
    {"semiexpanded", 0, false, false, 112.5f},
    {"expanded", 0, false, false, 125},
    {"extended", 0, false, false, 125},
    {"wide", 0, false, false, 125},
    {"extraexpanded", 0, false, false, 150},
    {"ultraexpanded", 0, false, false, 200},
};

// The words that join the word after them: Extra Bold, Semi Condensed.
constexpr const char* kModifiers[] = {"extra", "ultra", "semi", "demi"};

// Suffixes that writers add to a family's name and that are no part of it: Monotype's and PostScript's.
constexpr const char* kSuffixes[] = {"mt", "ps", "psmt"};

// A word of a name, lowercase, and as the name has it.
struct Word {
    char text[32];
    uint32_t size;
    PrStringView original;

    PrStringView view() const { return PrStringView{text, size}; }
};

// A name split into words: at its separators, between a lowercase letter and an uppercase one, before the last letter
// of a run of uppercase letters that a lowercase letter follows, and between letters and digits.
struct Words {
    Word words[kMaxWords];
    uint32_t count;
    uint32_t firstPart;                 // the number of words of the first part
};

bool isSeparator(char c) {
    return c == '-' || c == ',' || c == '_' || c == '.' || c == ' ' || c == '+';
}

Words split(PrStringView name) {
    Words out{};
    out.firstPart = ~0u;
    Word current{};
    auto finish = [&]() {
        if (current.size != 0 && out.count < kMaxWords)
            out.words[out.count++] = current;
        current = Word{};
    };
    for (size_t i = 0; i < name.size; ++i) {
        char c = name.data[i];
        if (isSeparator(c)) {
            finish();
            if (out.firstPart == ~0u && out.count != 0)
                out.firstPart = out.count;
            continue;
        }
        if (current.size != 0) {
            char previous = name.data[i - 1];
            char next = i + 1 < name.size ? name.data[i + 1] : '\0';
            bool boundary = (prAsciiIsLower(previous) && prAsciiIsUpper(c)) ||
                (prAsciiIsUpper(previous) && prAsciiIsUpper(c) && prAsciiIsLower(next)) ||
                (prAsciiIsDigit(previous) != prAsciiIsDigit(c));
            if (boundary)
                finish();
        }
        if (current.original.size == 0)
            current.original.data = name.data + i;
        ++current.original.size;
        if (current.size < sizeof(current.text))
            current.text[current.size++] = prAsciiLower(c);
    }
    finish();
    if (out.firstPart == ~0u)
        out.firstPart = out.count;
    return out;
}

const StyleWord* PR_NULLABLE styleWord(PrStringView word) {
    for (const StyleWord& style : kStyleWords) {
        if (word == PrStringView{style.word})
            return &style;
    }
    return nullptr;
}

bool isModifier(PrStringView word) {
    for (const char* modifier : kModifiers) {
        if (word == PrStringView{modifier})
            return true;
    }
    return false;
}

bool isSuffix(PrStringView word) {
    for (const char* suffix : kSuffixes) {
        if (word == PrStringView{suffix})
            return true;
    }
    return false;
}

// Returns the style word that the words from `at` make, a modifier joined with the word after it, and sets `used` to
// the number of words it takes; null for none.
const StyleWord* PR_NULLABLE styleAt(const Words& words, uint32_t at, uint32_t* used) {
    *used = 1;
    PrStringView word = words.words[at].view();
    if (isModifier(word) && at + 1 < words.count) {
        char joined[64];
        PrStringView next = words.words[at + 1].view();
        prMemCopy(joined, word.data, word.size);
        prMemCopy(joined + word.size, next.data, next.size);
        if (const StyleWord* style = styleWord(PrStringView{joined, word.size + next.size})) {
            *used = 2;
            return style;
        }
    }
    return styleWord(word);
}

// Returns true if `text` contains `part`.
bool contains(PrStringView text, PrStringView part) {
    for (size_t i = 0; part.size <= text.size && i + part.size <= text.size; ++i) {
        if (prMemCompare(text.data + i, part.data, part.size) == 0)
            return true;
    }
    return false;
}

// Appends `text` to the family, with a space before it if the family is not empty.
void appendFamily(PdfFontDesign& design, uint32_t* size, PrStringView text, bool space) {
    if (space && *size != 0 && *size + 1 < sizeof(design.family))
        design.family[(*size)++] = ' ';
    for (size_t i = 0; i < text.size && *size + 1 < sizeof(design.family); ++i)
        design.family[(*size)++] = text.data[i];
    design.family[*size] = '\0';
}

// The standard font of a standard family, of a weight and slope: Times-BoldItalic, Helvetica-Oblique.
const PdfStandardFont* PR_NULLABLE standardOf(PrStringView family, float weight, bool italic) {
    bool bold = weight >= 600;
    char name[40];
    uint32_t size = 0;
    auto append = [&](PrStringView text) {
        for (size_t i = 0; i < text.size && size < sizeof(name); ++i)
            name[size++] = text.data[i];
    };
    append(family);
    if (family == "Symbol" || family == "ZapfDingbats")
        return pdfStandardFont(family);
    bool times = family == "Times";
    if (bold || italic)
        append("-");
    if (bold)
        append("Bold");
    if (italic)
        append(times ? "Italic" : "Oblique");
    if (!bold && !italic && times)
        append("-Roman");
    return pdfStandardFont(PrStringView{name, size});
}

// Returns the class of a family, by the words of its name, or -1 if they place it in none.
int32_t classOf(PrStringView folded, PrStringView first) {
    for (const ClassWord& word : kClassWords) {
        if (contains(folded, PrStringView{word.word}))
            return word.fontClass;
    }
    // Roman, which is also a style word, when it is part of the family's name.
    if (contains(first, "roman"))
        return PdfFontClass_Serif;
    // TeX's Computer Modern families, named cm, the letters of their style and their design size, as cmr10 and cmbx12.
    if (first.size >= 3 && first.size <= 8 && first.data[0] == 'c' && first.data[1] == 'm') {
        size_t at = 2;
        while (at < first.size && prAsciiIsLower(first.data[at]))
            ++at;
        while (at < first.size && prAsciiIsDigit(first.data[at]))
            ++at;
        if (at == first.size)
            return PdfFontClass_Serif;
    }
    return -1;
}

} // namespace

PdfFontDesign pdfFontDesign(const PdfFontRequest& request) {
    PdfFontDesign design{};
    design.width = kPrFontWidthNormal;
    // A standard font's own name names it whatever its descriptor says (9.6.2.2).
    if (const PdfStandardFont* standard = pdfStandardFont(request.name)) {
        PrStringView family{standard->family};
        design.standard = standard;
        design.fontClass = PdfFontClass_Sans;
        if (family == "Symbol")
            design.fontClass = PdfFontClass_Symbol;
        else if (family == "ZapfDingbats")
            design.fontClass = PdfFontClass_Dingbats;
        else if (family == "Courier")
            design.fontClass = PdfFontClass_Mono;
        else if (family == "Times")
            design.fontClass = PdfFontClass_Serif;
        design.weight = float(standard->weight);
        design.italic = standard->italicAngle != 0;
        uint32_t size = 0;
        appendFamily(design, &size, family, false);
        return design;
    }

    // The family: the words of the first part of the name, less the style words that end it (TimesNewRomanBold) and the
    // suffixes of its writer (ArialMT), and the style: the words after them.
    Words words = split(request.name);
    uint32_t familyEnd = words.firstPart;
    while (familyEnd > 1) {
        PrStringView last = words.words[familyEnd - 1].view();
        const StyleWord* style = styleWord(last);
        bool strippable = isSuffix(last) || (style != nullptr && last.size >= 4 && last != "roman" && last != "book");
        if (!strippable)
            break;
        --familyEnd;
        // The modifier of a style word goes with it: the Extra of ExtraBold.
        if (style != nullptr && familyEnd > 1 && isModifier(words.words[familyEnd - 1].view()))
            --familyEnd;
    }
    char folded[96];
    uint32_t foldedSize = 0;
    uint32_t familySize = 0;
    for (uint32_t i = 0; i < familyEnd; ++i) {
        PrStringView word = words.words[i].view();
        for (size_t k = 0; k < word.size && foldedSize < sizeof(folded); ++k)
            folded[foldedSize++] = word.data[k];
    }
    PrStringView familyFolded{folded, foldedSize};
    // The family's own words, in the case of the name and separated by spaces, for a host's family: "Times New Roman"
    // of TimesNewRomanPS.
    for (uint32_t i = 0; i < familyEnd; ++i)
        appendFamily(design, &familySize, words.words[i].original, true);

    // The style words of the name, after the family.
    float nameWeight = 0;
    bool weakWeight = false;
    bool nameItalic = false;
    float nameWidth = 0;
    for (uint32_t i = familyEnd; i < words.count;) {
        uint32_t used = 1;
        const StyleWord* style = styleAt(words, i, &used);
        if (style != nullptr) {
            // A strong word over a weak one, and the heavier of two alike: Black over the Roman of MetaPlusBlack-Roman.
            bool heavier = style->weak == weakWeight && style->weight > nameWeight;
            if (style->weight != 0 && (nameWeight == 0 || (weakWeight && !style->weak) || heavier)) {
                nameWeight = style->weight;
                weakWeight = style->weak;
            }
            nameItalic = nameItalic || style->italic;
            if (style->width != 0)
                nameWidth = style->width;
        }
        i += used;
    }

    // The weight: the name's, unless it only says Medium; else FontWeight. StemV, which writers often fill with a value
    // of no meaning, only settles a Medium: as PDFium estimates a weight from it.
    float weight = kPrFontWeightNormal;
    if (nameWeight != 0 && !weakWeight)
        weight = nameWeight;
    else if (request.weight > 0)
        weight = request.weight;
    else if (weakWeight && request.stemV > 0)
        weight = request.stemV < 140 ? request.stemV * 5 : request.stemV * 4 + 140;
    else if (nameWeight != 0)
        weight = nameWeight;
    weight = weight < 100 ? 100 : weight > 900 ? 900 : weight;
    if ((request.flags & kPdfFontForceBold) != 0 && weight < kPrFontWeightBold)
        weight = kPrFontWeightBold;
    design.weight = weight;
    design.italic = nameItalic || (request.flags & kPdfFontItalic) != 0 || request.italicAngle <= -1 ||
        request.italicAngle >= 1;
    design.width = nameWidth != 0 ? nameWidth : request.width > 0 ? request.width : kPrFontWidthNormal;

    // The class: a standard family or one of its metrics; else by the words of the family's name, its first part's or
    // the descriptor's FontFamily; else by the flags.
    PrStringView standardFamily{};
    for (const StandardFamily& family : kStandardFamilies) {
        if (familyFolded == PrStringView{family.name})
            standardFamily = PrStringView{family.standard};
    }
    if (standardFamily.size != 0) {
        const PdfStandardFont* standard = standardOf(standardFamily, design.weight, design.italic);
        if (standard != nullptr) {
            PdfFontDesign out = pdfFontDesign(PdfFontRequest{.name = PrStringView{standard->name}});
            out.width = design.width;
            return out;
        }
    }
    char descriptorFamily[96];
    uint32_t descriptorSize = 0;
    for (size_t i = 0; i < request.family.size && descriptorSize < sizeof(descriptorFamily); ++i) {
        char c = request.family.data[i];
        if (!isSeparator(c))
            descriptorFamily[descriptorSize++] = prAsciiLower(c);
    }
    char whole[96];
    uint32_t wholeSize = 0;
    for (uint32_t i = 0; i < words.count; ++i) {
        PrStringView word = words.words[i].view();
        for (size_t k = 0; k < word.size && wholeSize < sizeof(whole); ++k)
            whole[wholeSize++] = word.data[k];
    }
    bool fixed = (request.flags & kPdfFontFixedPitch) != 0;
    int32_t named = classOf(PrStringView{whole, wholeSize}, familyFolded);
    if (named < 0)
        named = classOf(PrStringView{descriptorFamily, descriptorSize}, PrStringView{descriptorFamily, descriptorSize});
    if (named >= 0)
        design.fontClass = PdfFontClass(named);
    else if (fixed)
        design.fontClass = PdfFontClass_Mono;
    else if ((request.flags & (kPdfFontSerif | kPdfFontScript)) != 0)
        design.fontClass = PdfFontClass_Serif;
    else
        design.fontClass = PdfFontClass_Sans;
    return design;
}

const PrFont* PR_NULLABLE pdfFontSubstitute(PrFontSet* fonts, const PdfFontRequest& request,
        const PdfFontDesign& design, PrScript script) {
    PrFontStyle style = prFontStyleDefault();
    style.weight = design.weight;
    style.width = design.width;
    style.slope = design.italic ? PrFontSlope_Italic : PrFontSlope_Normal;
    PrFontMatch* match = prFontMatchCreate();
    // The family that the name or FontFamily names, which a host may have: as its words name it, as the name is, or as
    // the descriptor gives it.
    if (design.standard == nullptr) {
        PrStringView names[] = {PrStringView{design.family}, request.name, request.family};
        for (PrStringView name : names) {
            if (name.size != 0 && prFontMatchFaceCount(match) == 0)
                prFontSetMatch(fonts, prFontFamilyFromName(name), &style, match);
        }
    }
    if (prFontMatchFaceCount(match) == 0 && script != PrScript_Zzzz) {
        PrFontGeneric generic = design.fontClass == PdfFontClass_Serif ? PrFontGeneric_Serif : PrFontGeneric_SansSerif;
        uint32_t chosen = UINT32_MAX;
        for (uint32_t i = 0; i < prFontSetFallbackCount(fonts); ++i) {
            PrFontFallbackFamily fallback = prFontSetFallbackFamily(fonts, i);
            if (fallback.locale == 0 || prLocaleScript(fallback.locale) != script)
                continue;
            if (chosen == UINT32_MAX ||
                    (fallback.generic == generic && prFontSetFallbackFamily(fonts, chosen).generic != generic))
                chosen = i;
        }
        if (chosen != UINT32_MAX)
            prFontSetMatchFallback(fonts, chosen, &style, match);
    }
    if (prFontMatchFaceCount(match) == 0) {
        const char* standard[] = {"Helvetica", "Times", "Courier", "Symbol", "ZapfDingbats"};
        prFontSetMatch(fonts, prFontFamilyFromName(standard[design.fontClass]), &style, match);
    }
    if (prFontMatchFaceCount(match) == 0)
        prFontSetMatch(fonts, prFontFamilyGeneric(PrFontGeneric_Serif), &style, match);
    const PrFont* found = nullptr;
    for (uint32_t i = 0; i < prFontMatchFaceCount(match) && found == nullptr; ++i) {
        PrFontFace face = prFontMatchFace(match, i);
        if (face.font != nullptr) {
            found = face.font;
            prFontRetain(found);
        }
    }
    prFontMatchDestroy(match);
    return found;
}

const PrFont* PR_NULLABLE pdfFontNamed(PrFontSet* fonts, const PdfFontRequest& request, const PdfFontDesign& design) {
    PrStringView family{design.family};
    if (family.size == 0 || request.name.size == 0)
        return nullptr;
    // A style name follows a comma in a TrueType font's BaseFont (Calibri,Bold), and a hyphen in its PostScript name.
    char postScript[128];
    if (request.name.size > sizeof(postScript))
        return nullptr;
    for (size_t i = 0; i < request.name.size; ++i)
        postScript[i] = request.name.data[i] == ',' ? '-' : request.name.data[i];
    PrStringView name{postScript, request.name.size};
    PrFontStyle style = prFontStyleDefault();
    style.weight = design.weight;
    style.width = design.width;
    style.slope = design.italic ? PrFontSlope_Italic : PrFontSlope_Normal;
    PrFontMatch* match = prFontMatchCreate();
    prFontSetMatch(fonts, prFontFamilyFromName(family), &style, match);
    const PrFont* found = nullptr;
    for (uint32_t i = 0; i < prFontMatchFaceCount(match) && found == nullptr; ++i) {
        PrFontFace face = prFontMatchFace(match, i);
        if (face.font == nullptr)
            continue;
        PrRawString faceName = prFontPostScriptName(face.font);
        PrRawString faceFamily = prFontFamilyName(face.font);
        if (prAsciiEqualsFold(prRawStringView(&faceName), name) || prAsciiEqualsFold(prRawStringView(&faceFamily), family)) {
            found = face.font;
            prFontRetain(found);
        }
        prRawStringReset(&faceName);
        prRawStringReset(&faceFamily);
    }
    prFontMatchDestroy(match);
    return found;
}

} // namespace pr_impl

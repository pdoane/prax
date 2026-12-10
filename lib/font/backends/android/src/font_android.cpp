// The Android backend of lib/font (font_android.h).

#include "pr/font_android.h"
#include "font/backends/android/src/font_android.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/blob.h"
#include "pr/file.h"
#include "pr/font_system_backend.h"
#include "pr/integer.h"
#include "pr/locale.h"
#include "pr/memory.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/sort.h"
#include "pr/string_array.h"
#include "pr/string_ops.h"
#include "pr/utf8.h"
#include "pr/xml.h"

#if defined(__ANDROID__)
#include <android/log.h>
#endif

namespace pr_impl {

namespace {

// A language of a family's lang attribute, such as `zh-Hant` or `und-Zsye`: its language, None for und, and its script,
// Zzzz where the tag has none.
struct FamilyLanguage {
    PrLanguage language;
    PrScript script;
};

// A font that a family lists: its file and its face in the file, the weight and slope that fonts.xml gives it, zero for
// a weight that it does not give, and the generic family that it is the fallback for instead of its family's other
// fonts, such as serif. Its face is opened when first needed, under the system's lock.
struct AndroidFont {
    PrRawString path;
    uint32_t index;
    uint32_t weight;
    bool italic;
    PrRawString fallbackFor;            // empty for none
    bool opened;                        // `font` has been opened
    const PrFont* PR_NULLABLE font;     // null if it cannot be read
    PrRawString family;                 // the family that the face reads as, once opened
};

// The variants of a family, by which text that is not set in a compact UI prefers the elegant one.
enum : uint8_t { Variant_Default, Variant_Elegant, Variant_Compact };

// A family of the configuration: a named family, which text asks for by name, or one of the fallback chain, in the
// order that fonts.xml lists them. A family of the directory scan is both, by the family that its files read as.
struct AndroidFamily {
    PrRawString name;                   // empty for a family of the fallback chain alone
    RawArray<FamilyLanguage> languages;
    uint8_t variant;
    bool fallback;
    RawArray<AndroidFont> fonts;
};

// A name that stands for a named family, as `sans-serif-medium` stands for sans-serif at weight 500, or zero for every
// weight of the family.
struct AndroidAlias {
    PrRawString name;
    PrRawString to;
    uint32_t weight;
};

// The system's fonts. The configuration is read once and does not change, and `lock` serializes the reads of the fonts'
// files that the answers cache.
struct AndroidSystem : PrFontSystem {
    RawArray<AndroidFamily> families;
    RawArray<AndroidAlias> aliases;
    PrMutex lock;
};

// The names of the families that each generic family is answered with, the first that the system has, by PrFontGeneric,
// and the script of a fallback family that answers it if none is named. A directory scan's families are named by the
// families that their files read as, so the names include the families that Android installs.
struct GenericNames {
    const char* PR_NULLABLE names[4];
    const char* PR_NULLABLE script;
};
constexpr GenericNames kGenericNames[PrFontGeneric_Count] = {
    {{}, nullptr},                                                             // None
    {{"serif", "Noto Serif", "Droid Serif"}, nullptr},                         // Serif
    {{"sans-serif", "Roboto", "Noto Sans", "Droid Sans"}, nullptr},            // SansSerif
    {{"monospace", "Droid Sans Mono", "Roboto Mono", "Cutive Mono"}, nullptr}, // Monospace
    {{"cursive", "Dancing Script"}, nullptr},                                  // Cursive
    {{"fantasy", "casual", "Coming Soon"}, nullptr},                           // Fantasy
    {{"system-ui", "sans-serif", "Roboto", "Noto Sans"}, nullptr},             // SystemUi
    {{"math"}, "Zmth"},                                                        // Math
    {{"emoji", "Noto Color Emoji"}, "Zsye"},                                   // Emoji
    {{"serif", "Noto Serif", "Droid Serif"}, nullptr},                         // UiSerif
    {{"sans-serif", "Roboto", "Noto Sans", "Droid Sans"}, nullptr},            // UiSansSerif
    {{"monospace", "Droid Sans Mono", "Roboto Mono", "Cutive Mono"}, nullptr}, // UiMonospace
    {{"ui-rounded", "sans-serif", "Roboto", "Noto Sans"}, nullptr},            // UiRounded
    {{"fangsong"}, nullptr},                                                   // Fangsong
    {{"kai"}, nullptr},                                                        // Kai
    {{"khmer-mul"}, "Khmr"},                                                   // KhmerMul
    {{"nastaliq", "Noto Nastaliq Urdu"}, nullptr},                             // Nastaliq
};

PrStringView view(const PrRawString& string) {
    return prRawStringView(&string);
}

void fontReset(AndroidFont& font) {
    prRawStringReset(&font.path);
    prRawStringReset(&font.fallbackFor);
    prRawStringReset(&font.family);
    prFontRelease(font.font);
    font = AndroidFont{};
}

void familyReset(AndroidFamily& family) {
    prRawStringReset(&family.name);
    family.languages.reset();
    for (AndroidFont& font : family.fonts.span())
        fontReset(font);
    family.fonts.reset();
    family = AndroidFamily{};
}

// Returns true if the generic family's text is sans-serif when the system names no family for it.
bool defaultsToFirstFamily(PrFontGeneric generic) {
    return generic == PrFontGeneric_SansSerif || generic == PrFontGeneric_SystemUi ||
        generic == PrFontGeneric_UiSansSerif;
}

// Opens the font's face, once, and reads its family. Returns null if it cannot be read.
const PrFont* PR_NULLABLE fontOf(AndroidFont& font) {
    if (!font.opened) {
        font.opened = true;
        if (PrBlob* file = prFileOpen(view(font.path))) {
            const PrFont* opened = nullptr;
            if (prFontCreate(file, font.index, nullptr, &opened) == PrStatus_Ok) {
                font.font = opened;
                font.family = prFontFamilyName(opened);
            }
            prBlobRelease(file);
        }
    }
    return font.font;
}

// Returns the family that the font's face reads as, or the empty view if it cannot be read.
PrStringView familyOf(AndroidFont& font) {
    fontOf(font);
    return view(font.family);
}

// Returns true if the font is one of its family's fonts for `generic`: those that are the fallback for it, if the
// family has any, or else those that are the fallback for no generic family in particular.
bool isFor(const AndroidFamily& family, const AndroidFont& font, PrFontGeneric generic) {
    bool serif = false;
    if (generic == PrFontGeneric_Serif || generic == PrFontGeneric_UiSerif) {
        for (const AndroidFont& other : family.fonts.span())
            serif = serif || prAsciiEqualsFold(view(other.fallbackFor), "serif");
    }
    return serif ? prAsciiEqualsFold(view(font.fallbackFor), "serif") : view(font.fallbackFor).size == 0;
}

// Returns the family's first font for `generic`, or null if it has none.
AndroidFont* PR_NULLABLE firstFontFor(AndroidFamily& family, PrFontGeneric generic) {
    for (AndroidFont& font : family.fonts.span()) {
        if (isFor(family, font, generic))
            return &font;
    }
    return nullptr;
}

// Returns the name that a family is known by: its name, or else the family that its first font for `generic` reads as.
// Returns the empty view if it has neither.
PrStringView knownName(AndroidFamily& family, PrFontGeneric generic) {
    if (view(family.name).size != 0)
        return view(family.name);
    AndroidFont* PR_NULLABLE first = firstFontFor(family, generic);
    return first != nullptr ? familyOf(*first) : PrStringView{};
}

// Returns true if the set has faces of `family` of its own.
bool setHasFamily(const PrFontSet* set, PrStringView family) {
    for (uint32_t i = 0; i < prFontSetFamilyCount(set); ++i) {
        if (prAsciiEqualsFold(prFontSetFamily(set, i), family))
            return true;
    }
    return false;
}

// Adds the face of `font` to `set` as a face of `family`, and returns true if it did. A font that is the only face of
// its file is added by its file, which the set reads when text first matches the family. A face of a collection is
// created and added at once, since the set adds a file's every face. A nonzero `weight` is the weight of the face, and
// limits a variable font's weight axis to it, as an alias with a weight asks.
bool addFont(PrFontSet* set, const AndroidFont& font, PrStringView family, uint32_t weight) {
    PrBlob* file = prFileOpen(view(font.path));
    if (file == nullptr)
        return false;
    bool added = false;
    uint32_t faces = prFontCount(prBlobBytes(file));
    if (faces == 1 && weight == 0) {
        prFontSetAddFileFamily(set, family, view(font.path));
        added = true;
    } else if (font.index < faces) {
        const PrFont* face = nullptr;
        if (prFontCreate(file, font.index, nullptr, &face) == PrStatus_Ok) {
            PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
            descriptor.family = family;
            descriptor.automatic = PrFontFaceAutoFlags(descriptor.automatic & ~PrFontFaceAutoFlag_Family);
            if (weight != 0) {
                descriptor.weightMin = float(weight);
                descriptor.weightMax = float(weight);
                descriptor.automatic = PrFontFaceAutoFlags(descriptor.automatic & ~PrFontFaceAutoFlag_Weight);
            }
            prFontSetAdd(set, &descriptor, face);
            prFontRelease(face);
            added = true;
        }
    }
    prBlobRelease(file);
    return added;
}

// Adds the faces of `fonts` to `set` as faces of `family`, each file and face once (addFont), and returns true if it
// added any.
bool addFonts(PrFontSet* set, Span<AndroidFont*> fonts, PrStringView family, uint32_t weight) {
    bool added = false;
    for (uint32_t i = 0; i < fonts.count(); ++i) {
        bool repeated = false;
        for (uint32_t j = 0; j < i && !repeated; ++j)
            repeated = view(fonts[j]->path) == view(fonts[i]->path) && fonts[j]->index == fonts[i]->index;
        if (!repeated)
            added = addFont(set, *fonts[i], family, weight) || added;
    }
    return added;
}

// Returns the named family `name`, ignoring ASCII case, or null if the system has none.
AndroidFamily* PR_NULLABLE namedFamily(AndroidSystem* system, PrStringView name) {
    for (AndroidFamily& family : system->families.span()) {
        if (view(family.name).size != 0 && prAsciiEqualsFold(view(family.name), name))
            return &family;
    }
    return nullptr;
}

// Returns the alias `name`, ignoring ASCII case, or null if the system has none.
const AndroidAlias* PR_NULLABLE aliasNamed(AndroidSystem* system, PrStringView name) {
    for (const AndroidAlias& alias : system->aliases.span()) {
        if (prAsciiEqualsFold(view(alias.name), name))
            return &alias;
    }
    return nullptr;
}

void destroySystem(PrFontSystem* system) {
    AndroidSystem* a = static_cast<AndroidSystem*>(system);
    for (AndroidFamily& family : a->families.span())
        familyReset(family);
    a->families.reset();
    for (AndroidAlias& alias : a->aliases.span()) {
        prRawStringReset(&alias.name);
        prRawStringReset(&alias.to);
    }
    a->aliases.reset();
    prMutexReset(&a->lock);
    prMemoryFree(a);
}

// Adds the faces of the family `name` to `set`, under the system's lock (addFamily).
bool addFamilyLocked(AndroidSystem* a, PrFontSet* set, PrStringView name) {
    RawArray<AndroidFont*> fonts;
    uint32_t weight = 0;
    if (AndroidFamily* named = namedFamily(a, name)) {
        for (AndroidFont& font : named->fonts.span())
            fonts.push(&font);
    } else if (const AndroidAlias* alias = aliasNamed(a, name)) {
        // An alias names a family, which may be another alias. A weight limits the faces to those of that weight, or
        // makes every face that weight if the family lists none of it.
        weight = alias->weight;
        PrStringView to = view(alias->to);
        for (uint32_t hops = 0; hops < 8 && namedFamily(a, to) == nullptr; ++hops) {
            const AndroidAlias* PR_NULLABLE next = aliasNamed(a, to);
            if (next == nullptr)
                break;
            weight = weight != 0 ? weight : next->weight;
            to = view(next->to);
        }
        if (AndroidFamily* family = namedFamily(a, to)) {
            for (AndroidFont& font : family->fonts.span()) {
                if (weight == 0 || font.weight == weight)
                    fonts.push(&font);
            }
            for (uint32_t i = 0; fonts.count == 0 && i < family->fonts.count; ++i)
                fonts.push(&family->fonts.data[i]);
        }
    } else {
        // Any other name is the family that the faces of the fonts read as, as text names Roboto or Noto Sans CJK JP.
        for (AndroidFamily& family : a->families.span()) {
            for (AndroidFont& font : family.fonts.span()) {
                if (prAsciiEqualsFold(familyOf(font), name))
                    fonts.push(&font);
            }
        }
    }
    bool added = addFonts(set, fonts.span(), name, weight);
    fonts.reset();
    return added;
}

bool addFamily(PrFontSystem* system, PrFontSet* set, PrStringView name) {
    AndroidSystem* a = static_cast<AndroidSystem*>(system);
    prMutexLock(&a->lock);
    bool added = addFamilyLocked(a, set, name);
    prMutexUnlock(&a->lock);
    return added;
}

// Returns the family that answers `generic`, under the system's lock (genericFamily).
PrStringView genericOf(AndroidSystem* a, PrFontGeneric generic) {
    const GenericNames& names = kGenericNames[generic];
    for (const char* PR_NULLABLE name : names.names) {
        if (name != nullptr && (namedFamily(a, name) != nullptr || aliasNamed(a, name) != nullptr))
            return name;
    }
    if (names.script != nullptr) {
        PrScript script = prScriptFromCode(names.script);
        for (AndroidFamily& family : a->families.span()) {
            for (const FamilyLanguage& language : family.languages.span()) {
                PrStringView known = language.script == script ? knownName(family, generic) : PrStringView{};
                if (known.size != 0)
                    return known;
            }
        }
    }
    if (defaultsToFirstFamily(generic)) {
        for (const AndroidFamily& family : a->families.span()) {
            if (view(family.name).size != 0)
                return view(family.name);
        }
    }
    return PrStringView{};
}

PrRawString genericFamily(PrFontSystem* system, PrFontGeneric generic) {
    AndroidSystem* a = static_cast<AndroidSystem*>(system);
    prMutexLock(&a->lock);
    PrStringView family = genericOf(a, generic);
    PrRawString copy = family.size != 0 ? prRawStringCopy(family) : prRawStringNull();
    prMutexUnlock(&a->lock);
    return copy;
}

// Returns true if the code point takes no glyph of its own, so that a font needs none to serve a cluster with it:
// variation selectors, joiners and tags.
bool isIgnorable(uint32_t codePoint) {
    return (codePoint >= 0xfe00 && codePoint <= 0xfe0f) || codePoint == 0x200c || codePoint == 0x200d ||
        (codePoint >= 0xe0020 && codePoint <= 0xe007f) || (codePoint >= 0xe0100 && codePoint <= 0xe01ef);
}

// Returns true if the family's first font for `generic` serves every code point of `codePoints`.
bool covers(AndroidFamily& family, PrFontGeneric generic, Span<const uint32_t> codePoints) {
    AndroidFont* PR_NULLABLE first = firstFontFor(family, generic);
    const PrFont* PR_NULLABLE font = first != nullptr ? fontOf(*first) : nullptr;
    if (font == nullptr)
        return false;
    for (uint32_t codePoint : codePoints) {
        if (prFontCodePointGlyph(font, codePoint) == 0)
            return false;
    }
    return true;
}

// Returns true if the language is made for text in `locale`: the same script, and the same language unless the language
// is und, or, for a language without a script, the same language.
bool madeFor(const FamilyLanguage& language, PrLocale locale) {
    if (locale == 0)
        return false;
    if (language.script == PrScript_Zzzz)
        return language.language != PrLanguage_None && language.language == prLocaleLanguage(locale);
    return language.script == prLocaleScript(locale) &&
        (language.language == PrLanguage_None || language.language == prLocaleLanguage(locale));
}

// Returns true if one of the family's languages is made for text in `locale`.
bool familyMadeFor(const AndroidFamily& family, PrLocale locale) {
    for (const FamilyLanguage& language : family.languages.span()) {
        if (madeFor(language, locale))
            return true;
    }
    return false;
}

// Returns true if one of the family's languages is written in `script`.
bool writes(const AndroidFamily& family, PrScript script) {
    for (const FamilyLanguage& language : family.languages.span()) {
        if (language.script == script)
            return true;
    }
    return false;
}

// Returns the family that serves the code points, under the system's lock (addFallback), or null if none does. The
// named family of the generic family, or else sans-serif, comes first, as the first family of fonts.xml is the default
// that text tries before the fallback chain. Then comes the first family of the chain that serves them, preferring a
// family of emoji for a cluster of emoji presentation and one of text for text presentation, then a family made for the
// locale, then a variant that is not compact.
AndroidFamily* PR_NULLABLE fallbackOf(AndroidSystem* a, Span<const uint32_t> codePoints, bool emoji, bool textual,
        PrLocale locale, PrFontGeneric generic) {
    AndroidFamily* PR_NULLABLE preferred =
        namedFamily(a, genericOf(a, generic != PrFontGeneric_None ? generic : PrFontGeneric_SansSerif));
    if (preferred != nullptr && !preferred->fallback && covers(*preferred, generic, codePoints))
        return preferred;
    PrScript emojiScript = prScriptFromCode("Zsye");
    AndroidFamily* PR_NULLABLE chosen = nullptr;
    int best = -1;
    for (AndroidFamily& family : a->families.span()) {
        if (!family.fallback || !covers(family, generic, codePoints))
            continue;
        bool drawsEmoji = writes(family, emojiScript);
        int score = 0;
        if ((emoji && drawsEmoji) || (textual && !drawsEmoji))
            score += 4;
        if (familyMadeFor(family, locale))
            score += 2;
        if (family.variant != Variant_Compact)
            score += 1;
        if (score > best) {
            best = score;
            chosen = &family;
        }
    }
    return chosen;
}

PrRawString addFallback(PrFontSystem* system, PrFontSet* set, PrStringView text, PrLocale locale, PrFontGeneric generic) {
    AndroidSystem* a = static_cast<AndroidSystem*>(system);
    RawArray<uint32_t> codePoints;
    bool emoji = generic == PrFontGeneric_Emoji;
    bool textual = false;
    uint32_t codePoint = 0;
    for (size_t at = 0, size = 0; (size = prUtf8Decode(text, at, &codePoint)) != 0; at += size) {
        emoji = emoji || codePoint == 0xfe0f || (codePoint >= 0x1f300 && codePoint <= 0x1faff);
        textual = textual || codePoint == 0xfe0e;
        if (!isIgnorable(codePoint))
            codePoints.push(codePoint);
    }
    PrRawString name = prRawStringNull();
    prMutexLock(&a->lock);
    AndroidFamily* PR_NULLABLE chosen =
        codePoints.count != 0 ? fallbackOf(a, codePoints.span(), emoji, textual, locale, generic) : nullptr;
    PrStringView known = chosen != nullptr ? knownName(*chosen, generic) : PrStringView{};
    if (known.size != 0) {
        // A family that the set already has, as text asked for it by name, is not added again.
        bool added = setHasFamily(set, known);
        if (!added) {
            RawArray<AndroidFont*> fonts;
            for (AndroidFont& font : chosen->fonts.span()) {
                if (isFor(*chosen, font, generic))
                    fonts.push(&font);
            }
            added = addFonts(set, fonts.span(), known, 0);
            fonts.reset();
        }
        if (added)
            name = prRawStringCopy(known);
    }
    prMutexUnlock(&a->lock);
    codePoints.reset();
    return name;
}

// ---------------------------------------------------------------------------------------------------------------------
// Reading fonts.xml

// The state of a read of fonts.xml: where it is in the elements that it reads, and what it has read.
struct Reader {
    AndroidSystem* system;
    PrStringView fontsDirectory;        // with a trailing separator
    uint32_t depth;                     // of the element being read, 1 for familyset
    uint32_t familyDepth;               // of the family being read, or zero
    uint32_t listDepth;                 // of the family-list being read, or zero
    uint32_t fontDepth;                 // of the font being read, or zero
    bool ignored;                       // the family being read is ignored
    AndroidFamily family;
    AndroidFamily list;
    AndroidFont font;
    PrRawString fileName;
};

// Returns the value of the attribute `name` of no namespace, or the null view if the element has none.
PrStringView attribute(const PrXmlAttribute* PR_NULLABLE attributes, uint32_t count, PrStringView name) {
    for (uint32_t i = 0; i < count; ++i) {
        if (attributes[i].name.space.size == 0 && attributes[i].name.local == name)
            return attributes[i].value;
    }
    return PrStringView{};
}

// Reads the number `text` into `*out`. Returns false if it is not a number of fewer than ten digits.
bool readNumber(PrStringView text, uint32_t* out) {
    uint64_t value = 0;
    if (text.size == 0 || text.size > 9 || !prU64Parse(text.data, text.size, &value, 10))
        return false;
    *out = uint32_t(value);
    return true;
}

// Reads a language tag of a lang attribute: its first subtag is the language, and a subtag of four letters after it the
// script.
FamilyLanguage readLanguage(PrStringView tag) {
    FamilyLanguage language{PrLanguage_None, PrScript_Zzzz};
    size_t part = 0;
    for (size_t i = 0, from = 0; i <= tag.size; ++i) {
        if (i < tag.size && tag.data[i] != '-')
            continue;
        PrStringView subtag{tag.data + from, i - from};
        from = i + 1;
        if (part++ == 0) {
            if (!prAsciiEqualsFold(subtag, "und"))
                language.language = prLanguageFromSubtag(subtag);
        } else if (subtag.size == 4 && language.script == PrScript_Zzzz) {
            language.script = prScriptFromCode(subtag);
        }
    }
    return language;
}

// Reads a lang attribute, tags separated by commas or spaces, into `out`.
void readLanguages(PrStringView text, RawArray<FamilyLanguage>& out) {
    size_t start = 0;
    for (size_t at = 0; at <= text.size; ++at) {
        if (at < text.size && text.data[at] != ',' && text.data[at] != ' ')
            continue;
        PrStringView tag{text.data + start, at - start};
        start = at + 1;
        if (tag.size != 0)
            out.push(readLanguage(tag));
    }
}

PrStatus startElement(void* PR_NULLABLE context, PrXmlParser* parser, const PrXmlName* name,
        const PrXmlAttribute* PR_NULLABLE attributes, uint32_t count) {
    Reader& r = *static_cast<Reader*>(context);
    PrStringView local = name->local;
    ++r.depth;
    if (r.depth == 1)
        return local == "familyset" ? PrStatus_Ok : prXmlParserFail(parser, "the root of fonts.xml is not familyset");
    if (r.depth == 2 && local == "alias") {
        AndroidAlias alias{};
        PrStringView weight = attribute(attributes, count, "weight");
        if (!weight.isNull() && !readNumber(weight, &alias.weight))
            return prXmlParserFail(parser, "an alias's weight is not a number");
        PrStringView aliasName = attribute(attributes, count, "name");
        PrStringView to = attribute(attributes, count, "to");
        if (aliasName.size != 0 && to.size != 0) {
            alias.name = prRawStringCopy(aliasName);
            alias.to = prRawStringCopy(to);
            r.system->aliases.push(alias);
        }
        return PrStatus_Ok;
    }
    if (r.depth == 2 && local == "family-list") {
        r.listDepth = r.depth;
        familyReset(r.list);
        r.list.name = prRawStringCopy(attribute(attributes, count, "name"));
        return PrStatus_Ok;
    }
    bool inList = r.listDepth != 0 && r.depth == r.listDepth + 1;
    if ((r.depth == 2 || inList) && local == "family") {
        r.familyDepth = r.depth;
        familyReset(r.family);
        r.family.name = prRawStringCopy(attribute(attributes, count, "name"));
        readLanguages(attribute(attributes, count, "lang"), r.family.languages);
        PrStringView variant = attribute(attributes, count, "variant");
        if (variant == "elegant")
            r.family.variant = Variant_Elegant;
        else if (variant == "compact")
            r.family.variant = Variant_Compact;
        PrStringView ignore = attribute(attributes, count, "ignore");
        r.ignored = ignore == "true" || ignore == "1";
        return PrStatus_Ok;
    }
    if (r.familyDepth != 0 && r.depth == r.familyDepth + 1 && local == "font") {
        r.fontDepth = r.depth;
        fontReset(r.font);
        prRawStringClear(&r.fileName);
        PrStringView weight = attribute(attributes, count, "weight");
        if (!weight.isNull() && !readNumber(weight, &r.font.weight))
            return prXmlParserFail(parser, "a font's weight is not a number");
        PrStringView index = attribute(attributes, count, "index");
        if (!index.isNull() && !readNumber(index, &r.font.index))
            return prXmlParserFail(parser, "a font's index is not a number");
        r.font.italic = attribute(attributes, count, "style") == "italic";
        r.font.fallbackFor = prRawStringCopy(attribute(attributes, count, "fallbackFor"));
    }
    return PrStatus_Ok;
}

PrStatus text(void* PR_NULLABLE context, PrXmlParser*, PrStringView data) {
    Reader& r = *static_cast<Reader*>(context);
    // The file is the font's own text, apart from its axis elements.
    if (r.fontDepth != 0 && r.depth == r.fontDepth)
        prRawStringAppend(&r.fileName, data);
    return PrStatus_Ok;
}

// Returns `text` without the whitespace around it.
PrStringView trimmed(PrStringView text) {
    size_t start = 0;
    size_t end = text.size;
    while (start < end && prAsciiIsSpace(text.data[start]))
        ++start;
    while (end > start && prAsciiIsSpace(text.data[end - 1]))
        --end;
    return PrStringView{text.data + start, end - start};
}

// Ends the font being read, which joins its family if its file is there, as Android leaves out a font whose file is
// missing.
PrStatus endFont(Reader& r, PrXmlParser* parser) {
    r.fontDepth = 0;
    PrStringView file = trimmed(view(r.fileName));
    if (file.size == 0)
        return prXmlParserFail(parser, "a font names no file");
    prRawStringReplace(&r.font.path, r.fontsDirectory);
    prRawStringAppend(&r.font.path, file);
    PrFileInfo info;
    if (prFileInfo(view(r.font.path), &info) && info.kind == PrFileKind_Regular) {
        r.family.fonts.push(r.font);
        r.font = AndroidFont{};
    }
    return PrStatus_Ok;
}

// Ends the family being read, which joins the family-list being read, or else the system unless it is ignored or has no
// font.
void endFamily(Reader& r) {
    r.familyDepth = 0;
    if (r.listDepth != 0) {
        r.list.fonts.append(r.family.fonts.data, r.family.fonts.count);
        r.family.fonts.clear();
    } else if (!r.ignored && r.family.fonts.count != 0) {
        r.family.fallback = view(r.family.name).size == 0;
        r.system->families.push(r.family);
        r.family = AndroidFamily{};
    }
}

PrStatus endElement(void* PR_NULLABLE context, PrXmlParser* parser, const PrXmlName*) {
    Reader& r = *static_cast<Reader*>(context);
    PrStatus status = PrStatus_Ok;
    if (r.fontDepth != 0 && r.depth == r.fontDepth) {
        status = endFont(r, parser);
    } else if (r.familyDepth != 0 && r.depth == r.familyDepth) {
        endFamily(r);
    } else if (r.listDepth != 0 && r.depth == r.listDepth) {
        r.listDepth = 0;
        if (view(r.list.name).size != 0 && r.list.fonts.count != 0) {
            r.system->families.push(r.list);
            r.list = AndroidFamily{};
        }
    }
    --r.depth;
    return status;
}

// Reads fonts.xml into the system. Returns Syntax, and describes where in `*refusal`, if the file is refused.
PrStatus readConfiguration(AndroidSystem* system, PrStringView source, PrStringView fontsDirectory,
        FontAndroidRefusal* PR_NULLABLE refusal) {
    Reader reader{};
    reader.system = system;
    reader.fontsDirectory = fontsDirectory;
    PrXmlHandler handler{};
    handler.context = &reader;
    handler.startElement = startElement;
    handler.endElement = endElement;
    handler.text = text;
    PrXmlError error{};
    PrStatus status = prXmlParse(source, &handler, &error);
    familyReset(reader.family);
    familyReset(reader.list);
    fontReset(reader.font);
    prRawStringReset(&reader.fileName);
    if (status != PrStatus_Ok && refusal != nullptr) {
        refusal->status = status;
        refusal->message = error.message;
        if (refusal->message.size == 0)
            refusal->message = "fonts.xml cannot be read";
        refusal->line = error.line;
        refusal->column = error.column;
    }
    return status;
}

// ---------------------------------------------------------------------------------------------------------------------
// The directory scan

// Returns true if the file name is that of a font file that Android installs.
bool isFontFile(PrStringView name) {
    return prAsciiEndsWithFold(name, ".ttf") || prAsciiEndsWithFold(name, ".otf") || prAsciiEndsWithFold(name, ".ttc") ||
        prAsciiEndsWithFold(name, ".otc");
}

void collectFontFile(void* PR_NULLABLE context, const PrFileEntry* entry) {
    if (entry->info.kind == PrFileKind_Regular && isFontFile(entry->name))
        static_cast<RawArray<PrRawString>*>(context)->push(prRawStringCopy(entry->name));
}

// Adds the face `index` of the file at `path` to the system, in the family that it reads as, which is named and in the
// fallback chain.
void addScannedFace(AndroidSystem* system, PrBlob* file, PrStringView path, uint32_t index) {
    const PrFont* face = nullptr;
    if (prFontCreate(file, index, nullptr, &face) != PrStatus_Ok)
        return;
    PrRawString family = prFontFamilyName(face);
    if (view(family).size == 0) {
        prRawStringReset(&family);
        prFontRelease(face);
        return;
    }
    AndroidFamily* known = namedFamily(system, view(family));
    if (known == nullptr) {
        known = &system->families.emplace();
        *known = AndroidFamily{};
        known->name = prRawStringCopy(view(family));
        known->fallback = true;
    }
    AndroidFont& font = known->fonts.emplace();
    font = AndroidFont{};
    font.path = prRawStringCopy(path);
    font.index = index;
    font.opened = true;
    font.font = face;
    font.family = family;
}

// Reads the faces of the font files in the directory, in the order of their names, into families by the family that
// each face reads as.
void scanDirectory(AndroidSystem* system, PrStringView fontsDirectory) {
    RawArray<PrRawString> names;
    prFileEachEntry(fontsDirectory, collectFontFile, &names);
    sortItems(names.span(), [](const PrRawString& a, const PrRawString& b) {
        return prAsciiCompareFold(view(a), view(b)) < 0;
    });
    PrRawString path = prRawStringNull();
    for (const PrRawString& name : names.span()) {
        prRawStringReplace(&path, fontsDirectory);
        prRawStringAppend(&path, view(name));
        PrBlob* file = prFileOpen(view(path));
        if (file == nullptr)
            continue;
        uint32_t faces = prFontCount(prBlobBytes(file));
        for (uint32_t index = 0; index < faces; ++index)
            addScannedFace(system, file, view(path), index);
        prBlobRelease(file);
    }
    prRawStringReset(&path);
    stringsReset(&names);
}

} // namespace

PrFontSystem* PR_NULLABLE fontAndroidCreateAt(PrStringView root, FontAndroidRefusal* PR_NULLABLE refusal) {
    AndroidSystem* system = allocZeroed<AndroidSystem>();
    system->destroyFn = destroySystem;
    system->addFamilyFn = addFamily;
    system->genericFamilyFn = genericFamily;
    system->addFallbackFn = addFallback;
    prMutexInit(&system->lock);
    PrRawString fontsDirectory = prRawStringCopy(root);
    prRawStringAppend(&fontsDirectory, "/fonts/");
    PrRawString configuration = prRawStringCopy(root);
    prRawStringAppend(&configuration, "/etc/fonts.xml");
    PrStatus status = PrStatus_Ok;
    if (PrBlob* file = prFileOpen(view(configuration))) {
        status = readConfiguration(system, prStringFromBytes(prBlobBytes(file)), view(fontsDirectory), refusal);
        prBlobRelease(file);
    } else {
        scanDirectory(system, view(fontsDirectory));
    }
    prRawStringReset(&configuration);
    prRawStringReset(&fontsDirectory);
    if (status == PrStatus_Ok && system->families.count == 0) {
        status = PrStatus_NotFound;
        if (refusal != nullptr)
            *refusal = FontAndroidRefusal{status, "the system lists no font that it has", 0, 0};
    }
    if (status != PrStatus_Ok) {
        destroySystem(system);
        return nullptr;
    }
    return system;
}

} // namespace pr_impl

using namespace pr_impl;

PrFontSystem* PR_NULLABLE prFontAndroidCreate(void) {
    FontAndroidRefusal refusal{};
    PrFontSystem* system = fontAndroidCreateAt("/system", &refusal);
#if defined(__ANDROID__)
    if (system == nullptr) {
        __android_log_print(ANDROID_LOG_ERROR, "prax", "the system's fonts are refused: %.*s, at line %u, column %u of "
            "/system/etc/fonts.xml", int(refusal.message.size), refusal.message.data, refusal.line, refusal.column);
    }
#endif
    return system;
}

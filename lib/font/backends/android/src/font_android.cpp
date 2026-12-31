// The Android backend of lib/font (font_android.h).

#include "pr/font_android.h"

#include "pr/alloc.h"
#include "pr/android_java.h"
#include "pr/blob.h"
#include "pr/font.h"
#include "pr/font_system_backend.h"
#include "pr/locale.h"
#include "pr/memory.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/utf8.h"

#include <android/font.h>
#include <android/font_matcher.h>
#include <android/system_fonts.h>

namespace pr_impl {

namespace {

// A family by the name that its fonts read as, and the files that hold it.
struct Family {
    PrRawString name;
    RawArray<PrRawString> files;
};

struct AndroidSystem : PrFontSystem {
    PrFileSystem* fs;
    PrMutex lock;               // guards what follows
    RawArray<Family> families;  // those that a generic family or fallback gave, and once `listed`, every other
    bool listed;
};

// The name that Android's configuration has for each generic family, by PrFontGeneric, or null for one that it does not
// tell apart. Android sets its own text in sans-serif.
constexpr const char* PR_NULLABLE kGenericNames[PrFontGeneric_Count] = {
    nullptr,            // None
    "serif",            // Serif
    "sans-serif",       // SansSerif
    "monospace",        // Monospace
    "cursive",          // Cursive
    "fantasy",          // Fantasy
    "sans-serif",       // SystemUi
    nullptr,            // Math
    "sans-serif",       // Emoji: the family that serves an emoji
    "serif",            // UiSerif
    "sans-serif",       // UiSansSerif
    "monospace",        // UiMonospace
    "sans-serif",       // UiRounded
    nullptr,            // Fangsong
    nullptr,            // Kai
    nullptr,            // KhmerMul
    nullptr,            // Nastaliq
};

// A name that no configuration has, which Android matches as its default family.
constexpr const char* kNoFamily = "prax-no-such-family";

// U+1F600, and the locale that asks for emoji presentation.
constexpr uint16_t kEmojiText[] = {0xd83d, 0xde00};
constexpr const char* kEmojiLocale = "und-Zsye";

constexpr uint16_t kLatinText[] = {'A'};

// What Android is asked to match: text, in a family by Android's name for it, for a locale, which may be empty.
struct Request {
    const char* family;
    const uint16_t* text;
    uint32_t count;
    const char* locale;
};

// Returns the font that Android sets the request in, which the caller closes. It is never null: text that no font
// serves gets the family's own. Writes to `run` how many units of the text the font is for, if it is not null.
AFont* matchFont(AFontMatcher* matcher, const Request& request, uint16_t weight, bool italic, uint32_t* PR_NULLABLE run) {
    AFontMatcher_setStyle(matcher, weight, italic);
    return AFontMatcher_match(matcher, request.family, request.text, request.count, run);
}

AFontMatcher* createMatcher(const Request& request) {
    AFontMatcher* matcher = AFontMatcher_create();
    AFontMatcher_setLocales(matcher, request.locale);
    return matcher;
}

// Returns true if `codePoint` only selects among glyphs or joins them, so that a font may serve its cluster without it.
bool isSelector(uint32_t codePoint) {
    return codePoint == 0x200c || codePoint == 0x200d || (codePoint >= 0xfe00 && codePoint <= 0xfe0f) ||
        (codePoint >= 0xe0020 && codePoint <= 0xe007f) || (codePoint >= 0xe0100 && codePoint <= 0xe01ef);
}

bool serves(const PrFont* font, PrStringView text) {
    uint32_t codePoint = 0;
    for (size_t at = 0, size = 0; (size = prUtf8Decode(text, at, &codePoint)) != 0; at += size) {
        if (!isSelector(codePoint) && prFontCodePointGlyph(font, codePoint) == 0)
            return false;
    }
    return true;
}

// Opens the font of `found`, or returns null if its file cannot be read.
const PrFont* PR_NULLABLE openFont(AndroidSystem* system, const AFont* found) {
    const PrBlob* file = prFileOpen(system->fs, AFont_getFontFilePath(found));
    if (file == nullptr)
        return nullptr;
    const PrFont* font = nullptr;
    PrStatus status = prFontCreate(file, uint32_t(AFont_getCollectionIndex(found)), nullptr, &font);
    prBlobRelease(file);
    return status == PrStatus_Ok ? font : nullptr;
}

Family* PR_NULLABLE findFamily(AndroidSystem* system, PrStringView name) {
    for (Family& family : system->families) {
        if (prAsciiEqualsFold(prRawStringView(&family.name), name))
            return &family;
    }
    return nullptr;
}

// Records that `path` holds the family `name`. Under the lock.
void recordFile(AndroidSystem* system, PrStringView name, PrStringView path) {
    Family* family = findFamily(system, name);
    if (family == nullptr) {
        family = &system->families.emplace();
        *family = Family{.name = prRawStringCopy(name)};
    }
    for (const PrRawString& file : family->files) {
        if (prRawStringView(&file) == path)
            return;
    }
    family->files.push(prRawStringCopy(path));
}

// Returns the family of the font that Android sets the request in, if that font serves `text`, the request's in UTF-8,
// or else the null string. Records the files that hold the family's weights and slopes.
PrRawString matchFamily(AndroidSystem* system, const Request& request, PrStringView text) {
    AFontMatcher* matcher = createMatcher(request);
    uint32_t run = 0;
    AFont* regular = matchFont(matcher, request, AFONT_WEIGHT_NORMAL, false, &run);
    const PrFont* PR_NULLABLE font = run == request.count ? openFont(system, regular) : nullptr;
    AFont_close(regular);
    PrRawString name = font != nullptr && serves(font, text) ? prFontFamilyName(font) : prRawStringNull();
    prFontRelease(font);
    if (!prRawStringIsNull(&name)) {
        prMutexLock(&system->lock);
        for (uint16_t weight = AFONT_WEIGHT_THIN; weight <= AFONT_WEIGHT_BLACK; weight += 100) {
            for (uint32_t slope = 0; slope < 2; ++slope) {
                AFont* styled = matchFont(matcher, request, weight, slope == 1, nullptr);
                recordFile(system, prRawStringView(&name), AFont_getFontFilePath(styled));
                AFont_close(styled);
            }
        }
        prMutexUnlock(&system->lock);
    }
    AFontMatcher_destroy(matcher);
    return name;
}

// Records every font that the system has, by the family that it reads as. Under the lock.
void listFonts(AndroidSystem* system) {
    struct Listed {
        PrRawString path;
        size_t index;
    };
    RawArray<Listed> seen;
    ASystemFontIterator* fonts = ASystemFontIterator_open();
    while (AFont* found = fonts != nullptr ? ASystemFontIterator_next(fonts) : nullptr) {
        PrStringView path = AFont_getFontFilePath(found);
        size_t index = AFont_getCollectionIndex(found);
        // The system lists a variable font once for each style that it takes from it.
        bool known = false;
        for (uint32_t i = seen.count; i > 0 && !known; --i)
            known = seen.data[i - 1].index == index && prRawStringView(&seen.data[i - 1].path) == path;
        if (!known) {
            seen.push(Listed{prRawStringCopy(path), index});
            if (const PrFont* font = openFont(system, found)) {
                PrRawString name = prFontFamilyName(font);
                if (!prRawStringIsNull(&name))
                    recordFile(system, prRawStringView(&name), path);
                prRawStringReset(&name);
                prFontRelease(font);
            }
        }
        AFont_close(found);
    }
    if (fonts != nullptr)
        ASystemFontIterator_close(fonts);
    for (Listed& listed : seen)
        prRawStringReset(&listed.path);
    seen.reset();
}

// Returns true if Android's configuration has the request's family, rather than setting it in the default family.
bool isConfigured(const Request& request) {
    Request other = request;
    other.family = kNoFamily;
    AFontMatcher* matcher = createMatcher(request);
    AFont* font = matchFont(matcher, request, AFONT_WEIGHT_NORMAL, false, nullptr);
    AFont* fallback = matchFont(matcher, other, AFONT_WEIGHT_NORMAL, false, nullptr);
    bool configured = PrStringView(AFont_getFontFilePath(font)) != PrStringView(AFont_getFontFilePath(fallback));
    AFont_close(font);
    AFont_close(fallback);
    AFontMatcher_destroy(matcher);
    return configured;
}

void destroy(PrFontSystem* base) {
    AndroidSystem* system = static_cast<AndroidSystem*>(base);
    for (Family& family : system->families) {
        prRawStringReset(&family.name);
        for (PrRawString& file : family.files)
            prRawStringReset(&file);
        family.files.reset();
    }
    system->families.reset();
    prMutexReset(&system->lock);
    prMemoryFree(system);
}

bool addFamily(PrFontSystem* base, PrFontSet* set, PrStringView name) {
    AndroidSystem* system = static_cast<AndroidSystem*>(base);
    prMutexLock(&system->lock);
    const Family* family = findFamily(system, name);
    if (family == nullptr && !system->listed) {
        listFonts(system);
        system->listed = true;
        family = findFamily(system, name);
    }
    if (family != nullptr) {
        for (const PrRawString& file : family->files)
            prFontSetAddFileFamily(set, system->fs, name, prRawStringView(&file));
    }
    prMutexUnlock(&system->lock);
    return family != nullptr;
}

PrRawString genericFamily(PrFontSystem* base, PrFontGeneric generic) {
    AndroidSystem* system = static_cast<AndroidSystem*>(base);
    const char* PR_NULLABLE name = kGenericNames[generic];
    if (name == nullptr)
        return prRawStringNull();
    if (generic == PrFontGeneric_Emoji)
        return matchFamily(system, Request{name, kEmojiText, 2, kEmojiLocale}, "\xf0\x9f\x98\x80");
    Request request{name, kLatinText, 1, ""};
    bool isDefault = PrStringView(name) == "sans-serif";
    return isDefault || isConfigured(request) ? matchFamily(system, request, "A") : prRawStringNull();
}

PrRawString addFallback(PrFontSystem* base, PrFontSet* set, PrStringView text, PrLocale locale, PrFontGeneric generic) {
    AndroidSystem* system = static_cast<AndroidSystem*>(base);
    RawArray<uint16_t> units;
    units.resize(uint32_t(text.size));
    uint32_t count = prWtf8ToUtf16(text, units.data, units.count);
    PrRawString family = prRawStringNull();
    if (count != 0 && count != kPrWtf8Invalid) {
        const char* PR_NULLABLE name = kGenericNames[generic];
        char tag[kPrLocaleMaxTag + 1];
        tag[locale != 0 ? prLocaleTag(locale, tag) : 0] = 0;
        Request request{name != nullptr ? name : "sans-serif", units.data, count, tag};
        if (generic == PrFontGeneric_Emoji)
            request.locale = kEmojiLocale;
        family = matchFamily(system, request, text);
    }
    units.reset();
    if (!prRawStringIsNull(&family))
        addFamily(system, set, prRawStringView(&family));
    return family;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrFontSystem* PR_NULLABLE prFontAndroidCreate(PrFileSystem* fs) {
    // The matcher crashes in a process whose runtime has not set up its fonts.
    if (prAndroidJavaEnv() == nullptr)
        return nullptr;
    AndroidSystem* system = allocZeroed<AndroidSystem>();
    system->fs = fs;
    system->destroyFn = destroy;
    system->addFamilyFn = addFamily;
    system->genericFamilyFn = genericFamily;
    system->addFallbackFn = addFallback;
    prMutexInit(&system->lock);
    return system;
}

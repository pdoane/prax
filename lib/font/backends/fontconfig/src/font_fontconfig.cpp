// The fontconfig backend of lib/font (font_fontconfig.h).

#include "pr/font_fontconfig.h"

#include "pr/alloc.h"
#include "pr/font_system_backend.h"
#include "pr/locale.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/mutex.h"
#include "pr/utf8.h"

#include <fontconfig/fontconfig.h>

namespace pr_impl {

namespace {

// The system's fonts, from the configuration that fontconfig loads. `lock` serializes the queries of the configuration,
// which fontconfig may rescan as it answers them.
struct FontconfigSystem : PrFontSystem {
    PrFileSystem* fs;
    FcConfig* config;
    PrMutex lock;
};

// The names that fontconfig's configuration may alias for each generic family, by PrFontGeneric, in the order that they
// are asked for, or none for None. Not every configuration names the UI's families, which are then the desktop's
// ordinary ones.
constexpr const char* PR_NULLABLE kGenericNames[PrFontGeneric_Count][2] = {
    {nullptr, nullptr},                 // None
    {"serif", nullptr},                 // Serif
    {"sans-serif", nullptr},            // SansSerif
    {"monospace", nullptr},             // Monospace
    {"cursive", nullptr},               // Cursive
    {"fantasy", nullptr},               // Fantasy
    {"system-ui", "sans-serif"},        // SystemUi
    {"math", nullptr},                  // Math
    {"emoji", nullptr},                 // Emoji
    {"ui-serif", "serif"},              // UiSerif
    {"ui-sans-serif", "sans-serif"},    // UiSansSerif
    {"ui-monospace", "monospace"},      // UiMonospace
    {"ui-rounded", "sans-serif"},       // UiRounded
    {"fangsong", nullptr},              // Fangsong
    {"kai", nullptr},                   // Kai
    {"khmer-mul", nullptr},             // KhmerMul
    {"nastaliq", nullptr},              // Nastaliq
};

// Returns `text` as a string that fontconfig reads, which the caller frees with prMemoryFree.
FcChar8* terminated(PrStringView text) {
    FcChar8* copy = static_cast<FcChar8*>(prMemoryAlloc(text.size + 1));
    prMemCopy(copy, text.data, text.size);
    copy[text.size] = 0;
    return copy;
}

// Returns the family of `font` that the pattern `listed` names at an index below `before`, ignoring case, or the null
// string if it has none of them.
PrRawString familyListed(FcPattern* font, FcPattern* listed, int before) {
    FcChar8* family = nullptr;
    for (int i = 0; FcPatternGetString(font, FC_FAMILY, i, &family) == FcResultMatch; ++i) {
        FcChar8* name = nullptr;
        for (int j = 0; j < before && FcPatternGetString(listed, FC_FAMILY, j, &name) == FcResultMatch; ++j) {
            if (FcStrCmpIgnoreCase(family, name) == 0)
                return prRawStringCopy(reinterpret_cast<const char*>(family));
        }
    }
    return prRawStringNull();
}

// Adds the file of `font` to `set` as a file of `family`. Returns false if the font has no file.
bool addFileOf(PrFontSet* set, PrFileSystem* fs, FcPattern* font, PrStringView family) {
    FcChar8* file = nullptr;
    if (FcPatternGetString(font, FC_FILE, 0, &file) != FcResultMatch)
        return false;
    prFontSetAddFileFamily(set, fs, family, reinterpret_cast<const char*>(file));
    return true;
}

void destroy(PrFontSystem* system) {
    FontconfigSystem* f = static_cast<FontconfigSystem*>(system);
    FcConfigDestroy(f->config);
    prMutexReset(&f->lock);
    prMemoryFree(f);
}

bool addFamily(PrFontSystem* system, PrFontSet* set, PrStringView family) {
    FontconfigSystem* f = static_cast<FontconfigSystem*>(system);
    FcChar8* name = terminated(family);
    FcPattern* pattern = FcPatternCreate();
    FcPatternAddString(pattern, FC_FAMILY, name);
    FcObjectSet* objects = FcObjectSetBuild(FC_FILE, nullptr);
    // A list matches the family by name alone, without the configuration's substitutions, so that a family that the
    // system lacks matches nothing.
    prMutexLock(&f->lock);
    FcFontSet* fonts = FcFontList(f->config, pattern, objects);
    prMutexUnlock(&f->lock);
    bool added = false;
    for (int i = 0; fonts != nullptr && i < fonts->nfont; ++i)
        added = addFileOf(set, f->fs, fonts->fonts[i], family) || added;
    if (fonts != nullptr)
        FcFontSetDestroy(fonts);
    FcObjectSetDestroy(objects);
    FcPatternDestroy(pattern);
    prMemoryFree(name);
    return added;
}

// Returns the pattern that asks the configuration for the generic family `name`, substituted as a match substitutes it,
// and the index of `name` among its families in `*outAt`. The families before that index are those that the
// configuration prefers for the generic. The caller destroys the pattern.
FcPattern* genericPattern(FontconfigSystem* f, const char* name, int* outAt) {
    FcPattern* pattern = FcPatternCreate();
    FcPatternAddString(pattern, FC_FAMILY, reinterpret_cast<const FcChar8*>(name));
    FcConfigSubstitute(f->config, pattern, FcMatchPattern);
    FcDefaultSubstitute(pattern);
    *outAt = 0;
    FcChar8* family = nullptr;
    for (int i = 0; FcPatternGetString(pattern, FC_FAMILY, i, &family) == FcResultMatch; ++i) {
        if (FcStrCmpIgnoreCase(family, reinterpret_cast<const FcChar8*>(name)) == 0) {
            *outAt = i;
            break;
        }
    }
    return pattern;
}

PrRawString genericFamily(PrFontSystem* system, PrFontGeneric generic) {
    FontconfigSystem* f = static_cast<FontconfigSystem*>(system);
    PrRawString family = prRawStringNull();
    for (const char* PR_NULLABLE name : kGenericNames[generic]) {
        if (name == nullptr || !prRawStringIsNull(&family))
            break;
        prMutexLock(&f->lock);
        int at = 0;
        FcPattern* pattern = genericPattern(f, name, &at);
        FcResult result = FcResultNoMatch;
        FcPattern* font = FcFontMatch(f->config, pattern, &result);
        prMutexUnlock(&f->lock);
        // The configuration has a family for the name only if the match is one of the families that it prefers for the
        // name. Any other match is the default that every pattern falls back to.
        if (font != nullptr) {
            family = familyListed(font, pattern, at);
            FcPatternDestroy(font);
        }
        FcPatternDestroy(pattern);
    }
    return family;
}

// Returns the region that names the language of `locale` to fontconfig, whose languages are a language and a region
// without a script. A script of Chinese is the region's that writes it, whatever the locale's own region is.
PrRegion languageRegion(PrLocale locale) {
    PrRegion region = prLocaleRegion(locale);
    PrScript script = prLocaleScript(locale);
    if (script == PrScript_Hans && region != PrRegion_SG)
        return PrRegion_CN;
    if (script == PrScript_Hant && region != PrRegion_HK && region != PrRegion_MO)
        return PrRegion_TW;
    return region;
}

PrRawString addFallback(PrFontSystem* system, PrFontSet* set, PrStringView text, PrLocale locale, PrFontGeneric generic) {
    FontconfigSystem* f = static_cast<FontconfigSystem*>(system);
    FcCharSet* cluster = FcCharSetCreate();
    uint32_t codePoint = 0;
    for (size_t at = 0, size = 0; (size = prUtf8Decode(text, at, &codePoint)) != 0; at += size)
        FcCharSetAddChar(cluster, codePoint);
    if (FcCharSetCount(cluster) == 0) {
        FcCharSetDestroy(cluster);
        return prRawStringNull();
    }
    // The fallback starts from the families of the generic family, or else from the UI's.
    FcPattern* pattern = FcPatternCreate();
    for (const char* PR_NULLABLE name : kGenericNames[generic != PrFontGeneric_None ? generic : PrFontGeneric_SystemUi]) {
        if (name != nullptr)
            FcPatternAddString(pattern, FC_FAMILY, reinterpret_cast<const FcChar8*>(name));
    }
    FcPatternAddCharSet(pattern, FC_CHARSET, cluster);
    if (locale != 0) {
        char tag[kPrLocaleMaxTag + 1];
        tag[prLocaleTag(prLocaleMake(prLocaleLanguage(locale), 0, languageRegion(locale)), tag)] = 0;
        FcChar8* language = FcLangNormalize(reinterpret_cast<const FcChar8*>(tag));
        if (language != nullptr) {
            FcPatternAddString(pattern, FC_LANG, language);
            FcStrFree(language);
        }
    }
    prMutexLock(&f->lock);
    FcConfigSubstitute(f->config, pattern, FcMatchPattern);
    FcDefaultSubstitute(pattern);
    FcResult result = FcResultNoMatch;
    FcFontSet* fonts = FcFontSort(f->config, pattern, FcFalse, nullptr, &result);
    prMutexUnlock(&f->lock);
    // The first of the sorted fonts that covers the whole cluster serves it.
    PrRawString family = prRawStringNull();
    for (int i = 0; fonts != nullptr && i < fonts->nfont; ++i) {
        FcPattern* font = fonts->fonts[i];
        FcCharSet* covered = nullptr;
        FcChar8* name = nullptr;
        if (FcPatternGetCharSet(font, FC_CHARSET, 0, &covered) != FcResultMatch || !FcCharSetIsSubset(cluster, covered) ||
                FcPatternGetString(font, FC_FAMILY, 0, &name) != FcResultMatch)
            continue;
        family = prRawStringCopy(reinterpret_cast<const char*>(name));
        if (!addFileOf(set, f->fs, font, prRawStringView(&family)))
            prRawStringReset(&family);
        break;
    }
    if (fonts != nullptr)
        FcFontSetDestroy(fonts);
    FcPatternDestroy(pattern);
    FcCharSetDestroy(cluster);
    return family;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrFontSystem* PR_NULLABLE prFontFontconfigCreate(PrFileSystem* fs) {
    FcConfig* config = FcInitLoadConfigAndFonts();
    if (config == nullptr)
        return nullptr;
    FontconfigSystem* system = allocZeroed<FontconfigSystem>();
    system->fs = fs;
    system->destroyFn = destroy;
    system->addFamilyFn = addFamily;
    system->genericFamilyFn = genericFamily;
    system->addFallbackFn = addFallback;
    system->config = config;
    prMutexInit(&system->lock);
    return system;
}

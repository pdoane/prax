#include "pr/locale.h"
#include "pr/locale_id.h"
#include "pr/locale_preferences.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// Returns the canonical form of `tag`, or `!` if it is not well-formed.
String canonical(const char* tag) {
    PrTextBuffer out = {};
    bool ok = prLocaleIdCanonicalize(tag, &out);
    String text = ok ? String(prTextBufferView(&out)) : String("!");
    prTextBufferReset(&out);
    return text;
}

String maximized(const char* tag) {
    PrTextBuffer out = {};
    prLocaleIdMaximize(tag, &out);
    String text(prTextBufferView(&out));
    prTextBufferReset(&out);
    return text;
}

String minimized(const char* tag) {
    PrTextBuffer out = {};
    prLocaleIdMinimize(tag, &out);
    String text(prTextBufferView(&out));
    prTextBufferReset(&out);
    return text;
}

String changed(const char* tag, const PrLocaleIdChanges& changes) {
    PrTextBuffer out = {};
    bool ok = prLocaleIdChange(tag, &changes, &out);
    String text = ok ? String(prTextBufferView(&out)) : String("!");
    prTextBufferReset(&out);
    return text;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a platform's list of languages becomes canonical tags, each once, without those that are not well-formed") {
    PrTextBuffer list = {};
    prLocaleIdListCanonicalize("fr-ca,en_US,,en-US,x-private,zh-Hant-TW", &list);
    prLocaleIdListCanonicalize("iw,fr-CA", &list);
    CHECK(prTextBufferView(&list) == "fr-CA,en-US,zh-Hant-TW,he");
    prTextBufferReset(&list);
}

TEST_CASE("an identifier is well-formed by the BCP 47 form of UTS #35's syntax, whatever the registry lists") {
    const char* const wellFormed[] = {
        "en", "xyz", "abcdefgh", "en-Latn-US", "es-419", "sl-rozaj-biske-1994",
        "en-u-0c", "en-x-u-foo", "en-a-bar-u-baz-x-u-foo", "en-t-m0-true", "da-u-attr",
        "de-u-kf",
    };
    for (const char* tag : wellFormed) {
        CAPTURE(tag);
        CHECK(prLocaleIdIsWellFormed(tag));
    }
    const char* const illFormed[] = {
        "", "e", "abcd", "abcdefghi", "en_US", "en--US", "en-", "x-private",
        "en-u-c0", "en-u-00", "en-u", "en-a", "en-t", "en-t-root", "en-t-ar-aao",
        "en-t-en-latn-latn", "en-t-en-latn-gb-ab", "en-t-d0", "en-t-d0-m0",
        "en-t-d0-x-private", "de-1996-1996", "en-u-ca-a-x-u-b-u-c", "i-klingon",
        "zh-min-nan", "en-gb-oed", "no-bok",
    };
    for (const char* tag : illFormed) {
        CAPTURE(tag);
        CHECK(!prLocaleIdIsWellFormed(tag));
    }
}

TEST_CASE("canonicalization gives each subtag its case and sorts variants, extensions and keywords") {
    CHECK(canonical("DE-de") == "de-DE");
    CHECK(canonical("sr-cyrl-ekavsk") == "sr-Cyrl-ekavsk");
    CHECK(canonical("sl-rozaj-biske-1994") == "sl-1994-biske-rozaj");
    CHECK(canonical("it-u-nu-latn-ca-gregory") == "it-u-ca-gregory-nu-latn");
    CHECK(canonical("cmn-hans-cn-u-ca-t-ca-x-t-u") == "zh-Hans-CN-t-ca-u-ca-x-t-u");
    CHECK(canonical("da-u-attr-co-search") == "da-u-attr-co-search");
    CHECK(canonical("en-a-bar-u-baz-x-u-foo") == "en-a-bar-u-baz-x-u-foo");
    CHECK(canonical("DE-T-M0-DIN-K0-QWERTZ") == "de-t-k0-qwertz-m0-din");
    CHECK(canonical("sl-t-sl-rozaj-biske-1994") == "sl-t-sl-1994-biske-rozaj");
    CHECK(canonical("en-u-ca-gregory-ca-buddhist") == "en-u-ca-gregory");
    CHECK(canonical("en-u-zz-aa-zz") == "en-u-aa-zz");
    CHECK(canonical("abcdefgh-x-private") == "abcdefgh-x-private");
}

TEST_CASE("canonicalization replaces languages, scripts, regions and variants by CLDR's aliases") {
    CHECK(canonical("cmn") == "zh");
    CHECK(canonical("in") == "id");
    CHECK(canonical("ji") == "yi");
    CHECK(canonical("aar-x-private") == "aa-x-private");
    CHECK(canonical("ces") == "cs");
    CHECK(canonical("mo") == "ro");
    CHECK(canonical("sgn-GR") == "gss");
    CHECK(canonical("sh") == "sr-Latn");
    CHECK(canonical("sh-Cyrl") == "sr-Cyrl");
    CHECK(canonical("cnr") == "sr-ME");
    CHECK(canonical("cnr-BA") == "sr-BA");
    CHECK(canonical("art-lojban") == "jbo");
    CHECK(canonical("zh-guoyu") == "zh");
    CHECK(canonical("cel-gaulish") == "xtg");
    CHECK(canonical("hy-arevela") == "hy");
    CHECK(canonical("hy-arevmda") == "hyw");
    CHECK(canonical("ja-latn-hepburn-heploc") == "ja-Latn-alalc97");
    CHECK(canonical("de-DD") == "de-DE");
    CHECK(canonical("en-t-iw") == "en-t-he");
}

TEST_CASE("a region that CLDR splits takes the region of the identifier's likely subtags, or else the first") {
    CHECK(canonical("ru-SU") == "ru-RU");
    CHECK(canonical("en-810") == "en-RU");
    CHECK(canonical("und-Latn-SU") == "und-Latn-RU");
    CHECK(canonical("hy-SU") == "hy-AM");
    CHECK(canonical("und-Armn-810") == "und-Armn-AM");
    CHECK(canonical("sr-CS") == "sr-RS");
    CHECK(canonical("sr-Latn-CS") == "sr-Latn-RS");
}

TEST_CASE("canonicalization replaces keyword values by CLDR's BCP 47 aliases, and drops a -u- value of true") {
    CHECK(canonical("und-u-ca-islamicc") == "und-u-ca-islamic-civil");
    CHECK(canonical("und-u-ca-ethiopic-amete-alem") == "und-u-ca-ethioaa");
    CHECK(canonical("und-u-ms-imperial") == "und-u-ms-uksystem");
    CHECK(canonical("und-u-ks-primary") == "und-u-ks-level1");
    CHECK(canonical("und-u-kb-yes") == "und-u-kb");
    CHECK(canonical("und-u-kf-yes") == "und-u-kf-yes");
    CHECK(canonical("und-u-kn-true") == "und-u-kn");
    CHECK(canonical("und-u-tz-eire") == "und-u-tz-iedub");
    CHECK(canonical("und-u-tz-cnckg") == "und-u-tz-cnsha");
    CHECK(canonical("und-NO-u-sd-no23") == "und-NO-u-sd-no50");
    CHECK(canonical("und-u-rg-cn11") == "und-u-rg-cnbj");
    CHECK(canonical("und-u-rg-lud") == "und-u-rg-lucl");
    CHECK(canonical("en-t-m0-true") == "en-t-m0-true");
    CHECK(canonical("und-Latn-t-und-hani-m0-names") == "und-Latn-t-und-hani-m0-prprname");
}

TEST_CASE("likely subtags maximize and minimize the language, script and region, and keep the rest") {
    CHECK(maximized("en") == "en-Latn-US");
    CHECK(maximized("en-Shaw") == "en-Shaw-GB");
    CHECK(maximized("en-FR") == "en-Latn-FR");
    CHECK(maximized("it-Kana-CA") == "it-Kana-CA");
    CHECK(maximized("und") == "en-Latn-US");
    CHECK(maximized("und-Thai") == "th-Thai-TH");
    CHECK(maximized("und-419") == "es-Latn-419");
    CHECK(maximized("und-AT") == "de-Latn-AT");
    CHECK(maximized("und-Cyrl-RO") == "bg-Cyrl-RO");
    CHECK(maximized("und-AQ") == "en-Latn-AQ");
    CHECK(maximized("abcdefgh") == "abcdefgh");
    CHECK(maximized("en-fonipa-u-co-phonebk-x-private") == "en-Latn-US-fonipa-u-co-phonebk-x-private");
    CHECK(minimized("en-Latn-US") == "en");
    CHECK(minimized("en-Latn-GB") == "en-GB");
    CHECK(minimized("en-Shaw-GB") == "en-Shaw");
    CHECK(minimized("es-Latn-419") == "es-419");
    CHECK(minimized("bg-Cyrl-RO") == "bg-RO");
    CHECK(minimized("und-Latn-AQ") == "en-AQ");
    CHECK(minimized("und") == "en");
    CHECK(minimized("und-CW") == "pap");
    CHECK(minimized("zh-Hant") == "zh-TW");
    CHECK(minimized("zh-Hani") == "zh-Hani");
    CHECK(minimized("aae-Latn-IT") == "aae");
    CHECK(minimized("aae-Thai-CO") == "aae-Thai-CO");
    CHECK(minimized("en-Latn-US-u-attr") == "en-u-attr");
}

TEST_CASE("the parts of an identifier are views into it") {
    PrStringView id = "zh-Hant-TW-1994-u-ca-chinese-nu-hanidec-x-private";
    PrLocaleIdParts parts = prLocaleIdParts(id);
    CHECK(parts.base == "zh-Hant-TW-1994");
    CHECK(parts.language == "zh");
    CHECK(parts.script == "Hant");
    CHECK(parts.region == "TW");
    CHECK(parts.variants == "1994");
    CHECK(parts.unicodeExtension == "ca-chinese-nu-hanidec");
    PrStringView value = {};
    CHECK(prLocaleIdKeyword(id, "nu", &value));
    CHECK(value == "hanidec");
    CHECK(value.data >= id.data);
    CHECK(!prLocaleIdKeyword(id, "co", &value));
    CHECK(prLocaleIdKeyword("en-u-kn", "kn", &value));
    CHECK(value.size == 0);
}

TEST_CASE("changes replace parts and keywords, and the result is canonical") {
    PrLocaleIdChanges changes = {};
    changes.language = "cmn";
    changes.region = "tw";
    CHECK(changed("en-Latn-US-u-ca-gregory", changes) == "zh-Latn-TW-u-ca-gregory");

    PrLocaleIdChange keywords[] = {{"nu", "arab"}, {"ca", {}}, {"hc", "h23"}};
    changes = {};
    changes.keywords = keywords;
    changes.keywordCount = 3;
    CHECK(changed("ar-u-ca-islamic", changes) == "ar-u-hc-h23-nu-arab");

    changes = {};
    changes.removeUnicodeExtension = true;
    CHECK(changed("en-u-attr-ca-gregory", changes) == "en");

    changes = {};
    changes.script = "latin";
    CHECK(changed("en", changes) == "!");
    changes = {};
    changes.language = "";
    CHECK(changed("en", changes) == "!");
}

TEST_CASE("an identifier resolves to the locale of its language, script and region") {
    CHECK(prLocaleFromId("sr-Latn") == prLocaleMake(prLanguageFromSubtag("sr"), PrScript_Latn, PrRegion_RS));
    CHECK(prLocaleFromId("en-u-ca-buddhist") == prLocaleMake(PrLanguage_En, PrScript_Latn, PrRegion_US));
    CHECK(prLocaleFromId("abcdefgh") == 0);
}

TEST_CASE("preferences read the keywords that services read, and leave the rest as none") {
    PrLocalePreferences preferences =
        prLocalePreferencesFromId("th-u-ca-buddhist-co-phonebk-fw-mon-hc-h23-kf-upper-kn-ms-ussystem-nu-thai-rg-gbzzzz");
    CHECK(preferences.calendar == PrCalendar_Buddhist);
    CHECK(preferences.collation == PrCollation_Phonebk);
    CHECK(preferences.firstDay == PrDateTimeWeekday_Monday + 1);
    CHECK(preferences.hourCycle == PrHourCycle_H23);
    CHECK(preferences.caseFirst == PrCaseFirst_Upper);
    CHECK(preferences.numeric == PrCollationNumeric_On);
    CHECK(preferences.measurement == PrMeasurementSystem_UsSystem);
    CHECK(preferences.numbering == PrNumberingSystem_Thai);
    CHECK(preferences.region == PrRegion_GB);
    CHECK(prLocalePreferencesRegion("th", &preferences) == PrRegion_GB);

    CHECK(prScriptDirection(PrScript_Arab) == PrScriptDirection_RightToLeft);
    CHECK(prScriptDirection(PrScript_Latn) == PrScriptDirection_LeftToRight);
    CHECK(prScriptDirection(PrScript_Zyyy) == PrScriptDirection_Unknown);

    // The region preference: -u-rg, then the region subtag, then -u-sd, then the likely region, then the world.
    struct RegionCase {
        const char* id;
        PrRegion region;
    };
    const RegionCase regions[] = {
        {"fa-JP-u-rg-afzzzz-sd-inka", PrRegion_AF},
        {"fa-JP-u-sd-inka", PrRegion_JP},
        {"fa-u-sd-inka", PrRegion_IN},
        {"fa", PrRegion_IR},
        {"eo", PrRegion_001},
    };
    for (const RegionCase& c : regions) {
        PrLocalePreferences of = prLocalePreferencesFromId(c.id);
        CHECK(prLocalePreferencesRegion(c.id, &of) == c.region);
    }

    PrLocalePreferences none = prLocalePreferencesFromId("en-u-ca-nonsense-hc-h99");
    CHECK(none.calendar == PrCalendar_None);
    CHECK(none.hourCycle == PrHourCycle_None);

    CHECK(prCalendarFromType("Gregory") == PrCalendar_Gregory);
    CHECK(prCalendarFromType("islamicc") == PrCalendar_IslamicCivil);
    CHECK(prCalendarType(PrCalendar_IslamicUmalqura) == "islamic-umalqura");
    CHECK(prNumberingSystemType(PrNumberingSystem_Latn) == "latn");
    CHECK(prCollationFromType("dict") == PrCollation_Dict);
    CHECK(prCalendarType(PrCalendar_None).size == 0);
}

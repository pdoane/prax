#include "pr/intl.h"
#include "pr/intl_js.h"
#include "pr/js.h"
#include "pr/time_zones.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

// A case's decorator that skips it in a build that leaves out any of `languages`' data (PR_INTL_LANGUAGES): a language
// whose tag names no available locale.
template <typename... Languages>
doctest::skip intlNeeds(Languages... languages) {
    const char* names[] = {languages...};
    bool kept = true;
    for (const char* name : names) {
        PrIntlLocale locale = prIntlLocaleFromId(name);
        kept = kept && locale != kPrIntlLocaleMissing && prIntlLocaleTag(locale) == PrStringView(name);
    }
    return doctest::skip(!kept);
}

// Evaluates `source` as a script of `realm`, and fails the case if it throws.
void evaluate(PrJsRealm* realm, PrStringView source) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t scope = prJsScopeBegin(heap);
    if (!prJsEvaluate(realm, source, "intl", 1, nullptr)) {
        PrJsValue exception = prJsExceptionTake(heap);
        PrStringView text = "an exception";
        if (!prJsValueToString(realm, exception, &text))
            prJsExceptionTake(heap);
        INFO(String(text));
        CHECK(false);
    }
    prJsScopeEnd(heap, scope);
}

// Runs `source` in a realm with Intl, whose local time zone is UTC, after functions that throw where a check fails:
// `same(actual, expected)` and `throws(kind, f)`.
void run(PrStringView source) {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    prJsHeapSetLocalTimeZone(heap, PrTimeZone_UTC);
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    prIntlJsBind(realm);
    evaluate(realm, R"JS(
        function same(actual, expected) {
            if (actual !== expected)
                throw new Error('expected ' + JSON.stringify(expected) + ' but got ' + JSON.stringify(actual));
        }
        function throws(kind, f) {
            try { f(); } catch (e) { if (e instanceof kind) return; throw e; }
            throw new Error('expected ' + kind.name);
        }
    )JS");
    evaluate(realm, source);
    prJsHeapDestroy(heap);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("Intl.getCanonicalLocales canonicalizes a list once each, and rejects what is not well-formed") {
    run(R"JS(
        same(Intl.getCanonicalLocales('EN-gb').join(), 'en-GB');
        same(Intl.getCanonicalLocales(['ab-cd', 'ff', 'de-rt', 'ab-Cd']).join(), 'ab-CD,ff,de-RT');
        same(Intl.getCanonicalLocales().length, 0);
        same(Intl.getCanonicalLocales(['cmn-hans-cn-u-ca-t-ca-x-t-u'])[0], 'zh-Hans-CN-t-ca-u-ca-x-t-u');
        same(Intl.getCanonicalLocales([new Intl.Locale('jp', {calendar: 'gregory'})])[0], 'jp-u-ca-gregory');
        throws(RangeError, () => Intl.getCanonicalLocales('en_US'));
        throws(TypeError, () => Intl.getCanonicalLocales([1]));
        same(Object.prototype.toString.call(Intl), '[object Intl]');
    )JS");
}

TEST_CASE("Intl.Locale holds a canonical identifier, which its options change") {
    run(R"JS(
        const locale = new Intl.Locale('EN-latn-us-u-ca-gregory-nu-latn-kn', {hourCycle: 'h23'});
        same(locale.toString(), 'en-Latn-US-u-ca-gregory-hc-h23-kn-nu-latn');
        same(locale.baseName, 'en-Latn-US');
        same(locale.language, 'en');
        same(locale.script, 'Latn');
        same(locale.region, 'US');
        same(locale.variants, undefined);
        same(locale.calendar, 'gregory');
        same(locale.hourCycle, 'h23');
        same(locale.numeric, true);
        same(locale.numberingSystem, 'latn');
        same(locale.collation, undefined);
        same(new Intl.Locale('en', {language: 'cmn', region: 'tw', numeric: false}).toString(), 'zh-TW-u-kn-false');
        same(new Intl.Locale('en', {firstDayOfWeek: 1}).firstDayOfWeek, 'mon');
        same(new Intl.Locale('sl', {variants: 'Rozaj-biske'}).toString(), 'sl-biske-rozaj');
        throws(RangeError, () => new Intl.Locale('en', {variants: 'rozaj-ROZAJ'}));
        throws(RangeError, () => new Intl.Locale('en', {script: 'latin'}));
        throws(RangeError, () => new Intl.Locale('en', {hourCycle: 'h25'}));
        throws(RangeError, () => new Intl.Locale('x-private'));
        throws(TypeError, () => new Intl.Locale(5));
        throws(TypeError, () => Intl.Locale('en'));
        same(new Intl.Locale('und-Cyrl-RO').maximize().toString(), 'bg-Cyrl-RO');
        same(new Intl.Locale('zh-Hant-TW-u-co-stroke').minimize().toString(), 'zh-TW-u-co-stroke');
        same(new Intl.Locale('en').getTimeZones(), undefined);
        same(new Intl.Locale('en-XZ').getTimeZones().length, 0);
        same(new Intl.Locale('en-IN').getTimeZones().join(), 'Asia/Kolkata');
        same(Object.prototype.toString.call(locale), '[object Intl.Locale]');
        same(JSON.stringify({locale}), '{"locale":"en-Latn-US-u-ca-gregory-hc-h23-kn-nu-latn"}');
    )JS");
}

TEST_CASE("Intl.DateTimeFormat formats moments, their parts and ranges, and Date formats with it" * intlNeeds("de")) {
    run(R"JS(
        const moment = Date.UTC(2026, 10, 24, 15, 7, 9);
        const dates = new Intl.DateTimeFormat('en-US', {timeZone: 'UTC', dateStyle: 'medium', timeStyle: 'short'});
        same(dates.format(moment), 'Nov 24, 2026, 3:07 PM');
        same(dates.format, dates.format);
        same(dates.formatToParts(moment).map(p => p.type).join(), 'month,literal,day,literal,year,literal,hour,literal,minute,literal,dayPeriod');
        same(dates.formatRange(moment, moment + 3600000), 'Nov 24, 2026, 3:07\u2009\u2013\u20094:07 PM');
        same(dates.formatRangeToParts(moment, moment + 3600000)[0].source, 'shared');
        throws(RangeError, () => dates.format(NaN));
        throws(TypeError, () => dates.formatRange(moment));
        // Both ends convert before either is checked.
        const converted = [];
        throws(RangeError, () => dates.formatRange(NaN, {valueOf() { converted.push('end'); return 0; }}));
        same(converted.join(), 'end');
        same(new Date(moment).toLocaleDateString('de-DE', {timeZone: 'UTC'}), '24.11.2026');
        same(new Date(moment).toLocaleTimeString('en-GB', {timeZone: 'Asia/Kolkata'}), '20:37:09');
        same(new Date(NaN).toLocaleString(), 'Invalid Date');
        throws(TypeError, () => new Date(moment).toLocaleDateString('en', {timeStyle: 'short'}));
    )JS");
}

TEST_CASE("Intl.DateTimeFormat resolves its locale's keywords and its options" * intlNeeds("ja", "th")) {
    run(R"JS(
        const resolved = new Intl.DateTimeFormat('th-TH-u-nu-thai-hc-h23', {hour: 'numeric', timeZone: '+05:30'})
            .resolvedOptions();
        same(resolved.locale, 'th-TH-u-hc-h23-nu-thai');
        same(resolved.calendar, 'buddhist');
        same(resolved.numberingSystem, 'thai');
        same(resolved.hourCycle, 'h23');
        same(resolved.hour12, false);
        same(resolved.timeZone, '+05:30');
        same(new Intl.DateTimeFormat('ja', {hour: 'numeric', hour12: true}).resolvedOptions().hourCycle, 'h11');
        same(new Intl.DateTimeFormat('en', {timeZone: 'utc'}).resolvedOptions().timeZone, 'UTC');
        same(new Intl.DateTimeFormat('en', {timeZone: 'Asia/Calcutta'}).resolvedOptions().timeZone, 'Asia/Calcutta');
        throws(RangeError, () => new Intl.DateTimeFormat('en', {timeZone: 'Mars/Olympus'}));
        throws(TypeError, () => new Intl.DateTimeFormat('en', {dateStyle: 'short', year: 'numeric'}));
    )JS");
}

TEST_CASE("Intl.DateTimeFormat and Intl.NumberFormat called on an instance chain to it") {
    run(R"JS(
        for (const Constructor of [Intl.DateTimeFormat, Intl.NumberFormat]) {
            const object = Object.create(Constructor.prototype);
            same(Constructor.call(object), object);
            const symbol = Object.getOwnPropertySymbols(object)[0];
            same(symbol.description, 'IntlLegacyConstructedSymbol');
            same(object[symbol] instanceof Constructor, true);
            same(typeof Constructor.prototype.resolvedOptions.call(object).locale, 'string');
            same(Constructor.call({}) instanceof Constructor, true);
        }
    )JS");
}

TEST_CASE("Intl.RelativeTimeFormat formats relative times and their parts, and resolves its options" * intlNeeds("ar")) {
    run(R"JS(
        const times = new Intl.RelativeTimeFormat('en', {numeric: 'auto'});
        same(times.format(-1, 'day'), 'yesterday');
        same(times.format(3, 'hours'), 'in 3 hours');
        same(times.formatToParts(-1000, 'minute').map(p => p.type + ':' + (p.unit || '')).join(),
            'integer:minute,group:minute,integer:minute,literal:');
        throws(RangeError, () => times.format(1, 'decade'));
        throws(RangeError, () => times.format(Infinity, 'day'));
        throws(TypeError, () => Intl.RelativeTimeFormat());
        const resolved = new Intl.RelativeTimeFormat('ar-u-nu-arab', {style: 'narrow'}).resolvedOptions();
        same(Object.keys(resolved).join(), 'locale,style,numeric,numberingSystem');
        same(resolved.locale, 'ar-u-nu-arab');
        same(resolved.numberingSystem, 'arab');
    )JS");
}

TEST_CASE("Intl.ListFormat joins the strings of an iterable, and rejects any other value") {
    run(R"JS(
        const lists = new Intl.ListFormat('en', {type: 'disjunction'});
        same(lists.format(['a', 'b', 'c']), 'a, b, or c');
        same(lists.format(new Set(['x', 'y'])), 'x or y');
        same(lists.format(), '');
        same(lists.formatToParts(['a', 'b']).map(p => p.type).join(), 'element,literal,element');
        throws(TypeError, () => lists.format(['a', 1]));
        throws(TypeError, () => new Intl.ListFormat('en', 'long'));
        same(Object.keys(new Intl.ListFormat('es-u-nu-arab').resolvedOptions()).join(), 'locale,type,style');
        same(new Intl.ListFormat('es-u-nu-arab').resolvedOptions().locale, 'es');
    )JS");
}

TEST_CASE("Intl.DisplayNames names codes of its type, canonical, and rejects codes that are not well-formed") {
    run(R"JS(
        const languages = new Intl.DisplayNames('en', {type: 'language'});
        same(languages.of('en-gb'), 'British English');
        same(languages.of('zzz'), 'zzz');
        same(new Intl.DisplayNames('en', {type: 'language', fallback: 'none'}).of('zzz'), undefined);
        throws(RangeError, () => languages.of('en-u-ca-gregory'));
        throws(RangeError, () => languages.of('root'));
        same(new Intl.DisplayNames('en', {type: 'region'}).of('gb'), 'United Kingdom');
        throws(RangeError, () => new Intl.DisplayNames('en', {type: 'region'}).of('a01'));
        same(new Intl.DisplayNames('en', {type: 'script'}).of('latn'), 'Latin');
        same(new Intl.DisplayNames('en', {type: 'currency'}).of('xyz'), 'XYZ');
        same(new Intl.DisplayNames('en', {type: 'calendar'}).of('GREGORY'), 'Gregorian Calendar');
        throws(TypeError, () => new Intl.DisplayNames('en'));
        throws(TypeError, () => new Intl.DisplayNames('en', 'language'));
        same(Object.keys(languages.resolvedOptions()).join(), 'locale,style,type,fallback,languageDisplay');
        same(Object.keys(new Intl.DisplayNames('en', {type: 'region'}).resolvedOptions()).join(),
            'locale,style,type,fallback');
    )JS");
}

TEST_CASE("Intl.Segmenter iterates the segments of a string, and finds the one that holds a code unit") {
    run(R"JS(
        const words = new Intl.Segmenter('en', {granularity: 'word'});
        const segments = words.segment('Hi 👋🏽 there!');
        same([...segments].map(s => s.segment + ':' + s.index + ':' + s.isWordLike).join('|'),
            'Hi:0:true| :2:false|👋🏽:3:false| :7:false|there:8:true|!:13:false');
        same(segments.containing(5).segment, '👋🏽');
        same(segments.containing(9).index, 8);
        same(segments.containing(14), undefined);
        same(segments.containing(-1), undefined);
        same(Object.keys(segments.containing(0)).join(), 'segment,index,input,isWordLike');
        const graphemes = new Intl.Segmenter('en').segment('a\u0301b');
        same([...graphemes].length, 2);
        same(Object.keys([...graphemes][0]).join(), 'segment,index,input');
        same(Object.prototype.toString.call(graphemes[Symbol.iterator]()), '[object Segmenter String Iterator]');
        same(new Intl.Segmenter('en', {granularity: 'sentence'}).resolvedOptions().granularity, 'sentence');
        throws(TypeError, () => Intl.Segmenter());
    )JS");
}

TEST_CASE("Intl.DurationFormat writes each unit, or a clock, in the style's lengths") {
    run(R"JS(
        const d = {years: 1, months: 2, weeks: 3, days: 4, hours: 5, minutes: 6, seconds: 7, milliseconds: 8,
                   microseconds: 9, nanoseconds: 10};
        same(new Intl.DurationFormat('en').format(d),
            '1 yr, 2 mths, 3 wks, 4 days, 5 hr, 6 min, 7 sec, 8 ms, 9 \u03bcs, 10 ns');
        same(new Intl.DurationFormat('en', {style: 'narrow'}).format(d), '1y 2m 3w 4d 5h 6m 7s 8ms 9\u03bcs 10ns');
        same(new Intl.DurationFormat('en', {style: 'digital'}).format(d), '1 yr, 2 mths, 3 wks, 4 days, 5:06:07.00800901');
        same(new Intl.DurationFormat('en', {style: 'digital', fractionalDigits: 2})
            .format({hours: 1, minutes: 2, seconds: 3, milliseconds: 456}), '1:02:03.45');
        same(new Intl.DurationFormat('en', {style: 'digital'}).format({minutes: 5}), '0:05:00');
        same(new Intl.DurationFormat('en', {hours: 'numeric'}).format({hours: 1, seconds: 5}), '1:00:05');
        same(new Intl.DurationFormat('en').format({hours: -1, minutes: -30}), '-1 hr, 30 min');
        same(new Intl.DurationFormat('en', {style: 'digital'}).format({hours: 0, minutes: -5}), '-0:05:00');
        same(new Intl.DurationFormat('en', {seconds: 'numeric'}).format({seconds: 3, milliseconds: 5}), '3.005');
        throws(RangeError, () => new Intl.DurationFormat('en').format({hours: 1, minutes: -1}));
        throws(RangeError, () => new Intl.DurationFormat('en').format({hours: 1.5}));
        throws(TypeError, () => new Intl.DurationFormat('en').format({}));
        throws(RangeError, () => new Intl.DurationFormat('en', {hours: 'numeric', minutes: 'long'}));
        same(new Intl.DurationFormat('en', {hours: 'numeric'}).resolvedOptions().minutes, '2-digit');
    )JS");
}

TEST_CASE("Intl.DurationFormat writes in the locale's lists, digits and separators" * intlNeeds("fr", "ar", "ja")) {
    run(R"JS(
        same(new Intl.DurationFormat('fr', {style: 'long'}).format({hours: 2, minutes: 30}),
            '2\u00a0heures et 30 minutes');
        same(new Intl.DurationFormat('ar-u-nu-arab', {style: 'digital'}).format({hours: 2, minutes: 3}),
            '\u0662:\u0660\u0663:\u0660\u0660');
        same(new Intl.DurationFormat('ja').format({days: 2, hours: 3}), '2 \u65e5 3 \u6642\u9593');
    )JS");
}

TEST_CASE("Intl.Collator compares in its locale's order, and resolves its keywords and options" * intlNeeds("de", "da", "th")) {
    run(R"JS(
        same(['b', 'ä', 'a', 'af', 'ae'].sort(new Intl.Collator('de').compare).join(), 'a,ä,ae,af,b');
        same(['b', 'ä', 'a', 'af', 'ae'].sort(new Intl.Collator('de-u-co-phonebk').compare).join(), 'a,ae,ä,af,b');
        same(['b', 'ä', 'a', 'af', 'ae'].sort(new Intl.Collator('de', {collation: 'phonebk'}).compare).join(),
             'a,ae,ä,af,b');
        same(new Intl.Collator('en', {sensitivity: 'base'}).compare('a', 'Á'), 0);
        same(new Intl.Collator('en', {sensitivity: 'accent'}).compare('a', 'A'), 0);
        same(new Intl.Collator('en', {sensitivity: 'case'}).compare('a', 'á'), 0);
        same(new Intl.Collator('en', {numeric: true}).compare('a2', 'a10'), -1);
        same(new Intl.Collator('en').compare('a2', 'a10'), 1);
        same(new Intl.Collator('en', {ignorePunctuation: true}).compare('a-b', 'ab'), 0);
        // The locale keeps a keyword whose value it takes, and drops one that an option replaces.
        const o = new Intl.Collator('de-u-co-phonebk-kf-upper-kn').resolvedOptions();
        same(o.locale, 'de-u-co-phonebk-kf-upper-kn');
        same(o.collation, 'phonebk');
        same(o.caseFirst, 'upper');
        same(o.numeric, true);
        same(new Intl.Collator('de-u-kn', {numeric: false}).resolvedOptions().locale, 'de');
        same(new Intl.Collator('en-u-co-phonebk').resolvedOptions().collation, 'default');
        // The defaults of a locale's collation: Danish orders uppercase first, and Thai ignores punctuation.
        same(new Intl.Collator('da').resolvedOptions().caseFirst, 'upper');
        same(new Intl.Collator('da', {caseFirst: 'false'}).resolvedOptions().caseFirst, 'false');
        same(new Intl.Collator('th').resolvedOptions().ignorePunctuation, true);
        same(new Intl.Collator('en', {usage: 'search'}).resolvedOptions().usage, 'search');
        throws(RangeError, () => new Intl.Collator('en', {collation: 'a'}));
        throws(RangeError, () => new Intl.Collator('en', {sensitivity: 'none'}));
        same(Intl.Collator() instanceof Intl.Collator, true);
        const collator = new Intl.Collator('en');
        same(collator.compare, collator.compare);
        same(collator.compare.length, 2);
    )JS");
}

TEST_CASE("String.prototype.localeCompare compares by a Collator of its locales and options" * intlNeeds("de", "sv")) {
    run(R"JS(
        same('ä'.localeCompare('z', 'de'), -1);
        same('ä'.localeCompare('z', 'sv'), 1);
        same('a'.localeCompare('A', 'en', {sensitivity: 'base'}), 0);
        same(String.prototype.localeCompare.length, 1);
        throws(TypeError, () => String.prototype.localeCompare.call(null, 'a'));
    )JS");
}

TEST_CASE("String.prototype.toLocaleLowerCase and toLocaleUpperCase map in the first locale's language") {
    run(R"JS(
        same('I'.toLocaleLowerCase('tr'), 'ı');
        same('i'.toLocaleUpperCase(['az', 'en']), 'İ');
        same('I'.toLocaleLowerCase('en'), 'i');
        same('i'.toLocaleUpperCase('tr-u-co-search'), 'İ');
        same('ΟΔΟΣ'.toLocaleLowerCase('el'), 'οδος');
        same('\uD800a'.toLocaleUpperCase('en'), '\uD800A');
        throws(RangeError, () => 'a'.toLocaleLowerCase(['en', 'x']));
        throws(TypeError, () => String.prototype.toLocaleUpperCase.call(undefined));
        same(String.prototype.toLocaleUpperCase.length, 0);
    )JS");
}

TEST_CASE("Intl's classes are built-ins: their members are not enumerable, and their constructors subclass") {
    run(R"JS(
        const methods = Object.getOwnPropertyDescriptor(Intl.NumberFormat.prototype, 'formatToParts');
        same(methods.enumerable, false);
        same(methods.writable, true);
        const getter = Object.getOwnPropertyDescriptor(Intl.NumberFormat.prototype, 'format');
        same(getter.enumerable, false);
        same(getter.get.name, 'get format');
        same(Object.getOwnPropertyDescriptor(Intl, 'Collator').enumerable, false);
        same(Object.getOwnPropertyDescriptor(Intl.Collator, 'prototype').writable, false);
        same(Intl.Collator.supportedLocalesOf.length, 1);
        class Mine extends Intl.Collator {}
        const mine = new Mine('en');
        same(Object.getPrototypeOf(mine), Mine.prototype);
        same(mine.compare('a', 'b'), -1);
        same(new Intl.NumberFormat('en').format.name, '');
        same(Object.prototype.toString.call(new Intl.PluralRules('en')), '[object Intl.PluralRules]');
    )JS");
}

TEST_CASE("Intl's default locale is the heap's languages', and its default time zone the heap's local zone" *
        intlNeeds("de")) {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    prJsHeapSetLocalTimeZone(heap, PrTimeZone_Asia_Kolkata);
    prIntlJsSetLanguages(heap, "de,en-US");
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    prIntlJsBind(realm);
    evaluate(realm, R"JS(
        if (new Intl.NumberFormat().resolvedOptions().locale !== 'de')
            throw new Error('the default locale is not the first language');
        if (new Intl.DateTimeFormat().resolvedOptions().timeZone !== 'Asia/Kolkata')
            throw new Error('the default time zone is not the local zone');
        if (new Date(0).toLocaleTimeString('en-GB') !== '05:30:00')
            throw new Error('Date formats in another zone than its own');
    )JS");
    // A local zone of a fixed offset is an offset time zone, by which Date and Intl agree.
    prJsHeapSetLocalTimeZone(heap, prTimeZoneFromOffset(-150));
    evaluate(realm, R"JS(
        if (new Intl.DateTimeFormat().resolvedOptions().timeZone !== '-02:30')
            throw new Error('the default time zone is not the local offset time zone');
        if (new Date(0).getTimezoneOffset() !== 150 || new Date(0).getHours() !== 21)
            throw new Error('Date keeps another offset than the local zone');
        if (new Date(0).toLocaleTimeString('en-GB') !== '21:30:00')
            throw new Error('Date formats in another zone than its own');
    )JS");
    prJsHeapDestroy(heap);
}

TEST_CASE("Array and TypedArray toLocaleString pass their locales and options to each element" * intlNeeds("de")) {
    run(R"JS(
        same([1234.5, 'x', null, 7].toLocaleString('de-DE'), '1.234,5,x,,7');
        same([0.5].toLocaleString('en', {style: 'percent'}), '50%');
        same(new Float64Array([1234.5, 2]).toLocaleString('en-US', {minimumFractionDigits: 2}), '1,234.50,2.00');
    )JS");
}

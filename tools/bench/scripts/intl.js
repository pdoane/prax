// Measures ECMA-402's services, the same way on every engine: constructing each, and the calls that a page makes of
// it, with the Collator's comparisons and sorts in more detail: in several scripts, and with the options that change
// how strings weigh.
//
// Nothing here is engine specific. tools/bench/measure.js describes the loader, which runs this file the same way in
// pr_shell, in a browser and in Node.js.
//
// The words are generated from a fixed seed, so that every engine sorts the same words.

// Returns `count` words of 3 to 10 letters, from a generator with a fixed seed, drawn from `letters`.
function words(count, letters) {
    let seed = 12345;
    const out = [];
    for (let i = 0; i < count; ++i) {
        let word = "";
        seed = (seed * 1103515245 + 12345) >>> 0;
        const length = 3 + (seed >>> 16) % 8;
        for (let j = 0; j < length; ++j) {
            seed = (seed * 1103515245 + 12345) >>> 0;
            word += letters[(seed >>> 16) % letters.length];
        }
        out.push(word);
    }
    return out;
}

const kLatin = [..."abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"];
const kAccented = [..."aäåbcçdeéèfghiíjklmnñoöpqrsßtuüvwxyz"];
const kHan = [..."中文字一二三阿爱波安了吧人大小日月山水火木金土天地上下左右東西南北"];
const kHangul = [..."가나다라마바사아자차카타파하각난닫랄맘밥삿앙잦찿캌탙팦핳"];
const kKana = [..."あいうえおかきくけこさしすアイウエオカキクケコーゃゅょっ"];
const kCyrillic = [..."абвгдеёжзийклмнопрстуфхцчшщъыьэюяАБВГДЕЁЖЗ"];
const kPunctuated = [..."abcdefghijklmnop-.,' "];
const kParagraph = "The quick brown fox jumps over the lazy dog, and then it runs into the forest to find its den. ";
const kMoment = Date.UTC(2026, 10, 24, 15, 7, 30);

// Returns the cases. Each has a name, and the operation that it times. A case's `items` is the number of values that
// one run handles.
function cases() {
    const english = new Intl.Collator("en");
    const german = new Intl.Collator("de");
    const pinyin = new Intl.Collator("zh");
    const base = new Intl.Collator("en", {sensitivity: "base"});
    const numeric = new Intl.Collator("en", {numeric: true});
    const korean = new Intl.Collator("ko");
    const japanese = new Intl.Collator("ja");
    const russian = new Intl.Collator("ru");
    const punctuation = new Intl.Collator("en", {ignorePunctuation: true});
    const search = new Intl.Collator("en", {usage: "search", sensitivity: "base"});
    const hangul = words(500, kHangul);
    const kana = words(500, kKana);
    const cyrillic = words(1000, kCyrillic);
    const punctuated = words(1000, kPunctuated);
    const latin = words(1000, kLatin);
    const accented = words(1000, kAccented);
    const han = words(500, kHan);
    const long = kParagraph.repeat(20);
    const longOther = long.slice(0, -2) + "x.";
    const numbers = new Intl.NumberFormat("en");
    const currency = new Intl.NumberFormat("de", {style: "currency", currency: "EUR"});
    const compact = new Intl.NumberFormat("en", {notation: "compact"});
    const percent = new Intl.NumberFormat("en", {style: "percent"});
    const unit = new Intl.NumberFormat("en", {style: "unit", unit: "kilometer-per-hour", unitDisplay: "long"});
    const days = new Intl.DateTimeFormat("en", {year: "numeric", month: "short", day: "numeric", timeZone: "UTC"});
    const imperial = new Intl.DateTimeFormat("ja-u-ca-japanese", {dateStyle: "long", timeZone: "UTC"});
    const graphemes = new Intl.Segmenter("en", {granularity: "grapheme"});
    const sentences = new Intl.Segmenter("en", {granularity: "sentence"});
    // Combining marks, a ZWJ sequence, a modifier and a Devanagari conjunct, which graphemes join.
    const marked = ("Cafe\u0301 na\u00efve \u{1F469}\u200D\u{1F4BB} \u{1F44D}\u{1F3FD} " +
        "\u0939\u093F\u0928\u094D\u0926\u0940 ").repeat(8);
    const dates = new Intl.DateTimeFormat("en", {dateStyle: "medium", timeStyle: "short", timeZone: "UTC"});
    const plurals = new Intl.PluralRules("en");
    const lists = new Intl.ListFormat("en");
    const relative = new Intl.RelativeTimeFormat("en");
    const segmenter = new Intl.Segmenter("en", {granularity: "word"});
    const names = new Intl.DisplayNames("en", {type: "region"});
    const paragraph = kParagraph.repeat(4);

    return [
        {name: "collator construct", items: 1,
         run() { new Intl.Collator("de", {sensitivity: "base"}); }},
        {name: "collator compare ascii", items: 1,
         run() { english.compare("apple", "apply"); }},
        {name: "collator compare equal", items: 1,
         run() { english.compare("collation", "collation"); }},
        {name: "collator compare accented", items: 1,
         run() { german.compare("Äpfel", "Apfel"); }},
        {name: "collator compare base", items: 1,
         run() { base.compare("résumé", "Resume"); }},
        {name: "collator compare numeric", items: 1,
         run() { numeric.compare("item 10", "item 9"); }},
        {name: "collator compare long", items: 1,
         run() { english.compare(long, longOther); }},
        {name: "collator compare han", items: 1,
         run() { pinyin.compare("中文字", "中文学"); }},
        {name: "collator sort latin", items: latin.length,
         run() { latin.slice().sort(english.compare); }},
        {name: "collator sort accented", items: accented.length,
         run() { accented.slice().sort(german.compare); }},
        {name: "collator sort han", items: han.length,
         run() { han.slice().sort(pinyin.compare); }},
        {name: "collator compare hangul", items: 1,
         run() { korean.compare("한국어", "한국인"); }},
        {name: "collator sort hangul", items: hangul.length,
         run() { hangul.slice().sort(korean.compare); }},
        {name: "collator compare kana", items: 1,
         run() { japanese.compare("カード", "カタログ"); }},
        {name: "collator sort kana", items: kana.length,
         run() { kana.slice().sort(japanese.compare); }},
        {name: "collator compare cyrillic", items: 1,
         run() { russian.compare("ёлка", "елка"); }},
        {name: "collator sort cyrillic", items: cyrillic.length,
         run() { cyrillic.slice().sort(russian.compare); }},
        {name: "collator compare ignore punctuation", items: 1,
         run() { punctuation.compare("co-op", "coop"); }},
        {name: "collator sort ignore punctuation", items: punctuated.length,
         run() { punctuated.slice().sort(punctuation.compare); }},
        {name: "collator compare search", items: 1,
         run() { search.compare("résumé", "RESUME"); }},
        {name: "localeCompare", items: 1,
         run() { "apple".localeCompare("apply"); }},
        {name: "localeCompare locale", items: 1,
         run() { "Äpfel".localeCompare("Apfel", "de"); }},
        {name: "localeCompare sort", items: 100,
         run() { latin.slice(0, 100).sort((a, b) => a.localeCompare(b)); }},

        {name: "number construct", items: 1,
         run() { new Intl.NumberFormat("en", {maximumFractionDigits: 2}); }},
        {name: "number format", items: 1,
         run() { numbers.format(1234567.891); }},
        {name: "number format currency", items: 1,
         run() { currency.format(1234.5); }},
        {name: "number toLocaleString", items: 1,
         run() { (1234.5).toLocaleString("en"); }},
        {name: "number format compact", items: 1,
         run() { compact.format(1234567); }},
        {name: "number format percent", items: 1,
         run() { percent.format(0.256); }},
        {name: "number format unit", items: 1,
         run() { unit.format(88.5); }},
        {name: "number format bigint", items: 1,
         run() { numbers.format(123456789012345678901234567890n); }},
        {name: "number formatToParts", items: 1,
         run() { numbers.formatToParts(1234567.891); }},
        {name: "date construct", items: 1,
         run() { new Intl.DateTimeFormat("en", {dateStyle: "medium"}); }},
        {name: "date format", items: 1,
         run() { dates.format(kMoment); }},
        {name: "date formatToParts", items: 1,
         run() { dates.formatToParts(kMoment); }},
        {name: "date formatRange", items: 1,
         run() { days.formatRange(kMoment, kMoment + 3 * 86400000); }},
        {name: "date format japanese", items: 1,
         run() { imperial.format(kMoment); }},
        {name: "plural select", items: 1,
         run() { plurals.select(2); }},
        {name: "list format", items: 3,
         run() { lists.format(["apples", "pears", "plums"]); }},
        {name: "relative format", items: 1,
         run() { relative.format(-3, "day"); }},
        {name: "segmenter words", items: 1,
         run() { for (const s of segmenter.segment(paragraph)) s.isWordLike; }},
        {name: "segmenter graphemes", items: 1,
         run() { for (const s of graphemes.segment(marked)) s.index; }},
        {name: "segmenter sentences", items: 1,
         run() { for (const s of sentences.segment(paragraph)) s.index; }},
        {name: "display names", items: 1,
         run() { names.of("DE"); }},
        {name: "toLocaleUpperCase", items: 1,
         run() { paragraph.toLocaleUpperCase("tr"); }},
    ];
}

function benchmark(only) {
    const rows = [];
    for (const c of cases()) {
        if (only !== undefined && only.name !== c.name)
            continue;
        const row = {name: c.name, items: c.items};
        if (only !== undefined) {
            row.time = only.runs !== 0 ? elapsed(() => c.run(), only.runs) / only.runs : 0;
            row.runs = only.runs;
        } else {
            Object.assign(row, measuredFields({time: measure(() => c.run())}));
        }
        rows.push(row);
    }
    return rows;
}

globalThis.__REPORT__(benchmark(globalThis.__ONLY__));

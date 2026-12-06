// The reference of the intl-calendars suite (tools/suite/intl/calendars.py): a calendar's dates through a run of
// Gregorian years, as Node.js's Intl gives them from ICU, in the lines that the intl_calendars harness writes, with each
// era by its English short name in place of its number.
//
//     node calendars.mjs <calendar> <first year> <last year>
//
// ICU writes a year of the Islamic calendars before the Hijra as a year of AH of 0 or less, which this writes as a year
// of the era before it, as CLDR's eras number them. ICU writes a Coptic year before its era's first as a year of the era
// before it, which this writes as a year of the Coptic era of 0 or less, as Coptic is a calendar of one era. ICU writes a Hebrew month by its name, which this writes as its
// ordinal in the year, Tishri first.

const [calendar, first, last] = process.argv.slice(2);
const format = new Intl.DateTimeFormat(`en-u-ca-${calendar}`, {
    timeZone: "UTC", era: "short", year: "numeric", month: "numeric", day: "numeric",
});

const hebrewMonths = ["Tishri", "Heshvan", "Kislev", "Tevet", "Shevat", "Adar I", "Adar II", "Nisan", "Iyar", "Sivan",
                      "Tamuz", "Av", "Elul"];

function hebrewOrdinal(name, year) {
    const leap = ((7 * year + 1) % 19 + 19) % 19 < 7;
    if (name === "Adar")
        return 6;
    const index = hebrewMonths.indexOf(name) + 1;
    return leap || index < 6 ? index : index - 1;
}

// The Coptic era, as ICU names it: its era of today's years.
const copticEra = calendar === "coptic" ?
    format.formatToParts(new Date(Date.UTC(2025, 0, 1))).find(part => part.type === "era").value : null;

const day = 86400000;
const lines = [];
for (let year = Number(first); year <= Number(last); ++year) {
    // setUTCFullYear reads a year below 100 as that year, where Date.UTC would read it as 1900 and after.
    const startDate = new Date(0);
    startDate.setUTCFullYear(year, 0, 1);
    const end = new Date(0);
    end.setUTCFullYear(year + 1, 0, 1);
    let line = `${year}|`;
    let previous = null;
    for (let t = startDate.getTime(), i = 0; t < end.getTime(); t += day, ++i) {
        const parts = {};
        for (const part of format.formatToParts(new Date(t)))
            parts[part.type] = part.value;
        let era = parts.era;
        let y = Number(parts.year);
        if (calendar.startsWith("islamic") && y <= 0) {
            era = `before ${era}`;
            y = 1 - y;
        } else if (calendar === "coptic" && era !== copticEra) {
            era = copticEra;
            y = 1 - y;
        }
        const month = calendar === "hebrew" ? hebrewOrdinal(parts.month, y) : Number(parts.month);
        const date = {era, year: y, month, day: Number(parts.day)};
        const continues = previous !== null && date.era === previous.era && date.year === previous.year &&
            date.month === previous.month && date.day === previous.day + 1;
        if (!continues)
            line += `${i},${date.era},${date.year},${date.month},${date.day};`;
        previous = date;
    }
    lines.push(line);
}
process.stdout.write(lines.join("\n") + "\n");

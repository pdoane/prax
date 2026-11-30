// The reference of the intl-tailorings suite (tools/suite/intl/tailorings.py): each collation's words in the order of
// Node.js's Intl.Collator, from ICU, each with its relation to the word before it, < or =.
//
//     node tailorings.mjs <input> <output>
//
// The input is a JSON array of {part, locale, usage, isDefault, words}, and the output a JSON object of each part's
// [[relation, word], ...], or null for a collation that ICU's data does not have: a locale that it falls back from, or
// a type that the locale resolves to another than, which for the locale's default collation ICU names "default".

import fs from "node:fs";

const [input, output] = process.argv.slice(2);
const parts = JSON.parse(fs.readFileSync(input, "utf8"));
const out = {};
for (const {part, locale, usage, isDefault, words} of parts) {
    const collator = new Intl.Collator(locale, {usage});
    const type = locale.includes("-u-co-") ? locale.split("-u-co-")[1] : "default";
    const base = locale.split("-u-co-")[0];
    const resolved = collator.resolvedOptions().collation;
    if (Intl.Collator.supportedLocalesOf([base]).length === 0 || (resolved !== type && !(isDefault && resolved === "default"))) {
        out[part] = null;
        continue;
    }
    const sorted = words.slice().sort(collator.compare);
    out[part] = sorted.map((word, i) => [i > 0 && collator.compare(sorted[i - 1], word) === 0 ? "=" : "<", word]);
}
fs.writeFileSync(output, JSON.stringify(out));

// Font palettes.

#include "css/src/css_palette.h"

#include "pr/ascii.h"
#include "pr/hash.h"

#include "css/src/css_color_value.h"
#include "css/src/css_counter.h"
#include "css/src/css_rule.h"
#include "css/src/css_style.h"

namespace pr_impl {

namespace {

// The deepest that palette-mix() nests in a palette that a text font takes.
constexpr uint32_t kMaxMixDepth = 8;

// Returns the descriptor's value in the rule, or an empty run.
CssValueRun descriptorOf(const CssRuleData* rule, PrCssDescriptor descriptor) {
    const CssDeclarationBlock* block = &rule->style;
    uint32_t at = cssDeclarationBlockFind(block, cssDescriptorDeclaredName(descriptor));
    return at < block->count ? cssDeclarationValue(block, cssDeclarations(block) + at) : CssValueRun{};
}

// A palette that a rule gives a family: the family's name in the palettes' names, its base palette, and its colors in
// their colors.
struct Given {
    uint32_t nameStart;
    uint32_t nameSize;
    PrTextPaletteKind base;
    uint32_t index;
    uint32_t firstColor;
    uint32_t colorCount;
};

// Adds what the rule gives each family that it names to `given`, in place of what an earlier rule of its name gave the
// family, with the families' names in `names` and the colors in `colors`.
void addRule(const CssRuleData* rule, const CssStyleContext& context, PrTextBuffer* names, RawArray<Given>& given,
        RawArray<PrFontPaletteColor>& colors) {
    Given base{.base = PrTextPaletteKind_Normal, .firstColor = colors.count};
    CssValueRun palette = descriptorOf(rule, PrCssDescriptor_FontPaletteValuesBasePalette);
    int32_t number = 0;
    if (palette.count != 0) {
        const CssValueNode* v = palette.values;
        if (cssValueIsKeyword(v, PrCssKeyword_Light)) {
            base.base = PrTextPaletteKind_Light;
        } else if (cssValueIsKeyword(v, PrCssKeyword_Dark)) {
            base.base = PrTextPaletteKind_Dark;
        } else if (cssDescriptorInteger(palette, v, context, &number) && number >= 0) {
            base.base = PrTextPaletteKind_Index;
            base.index = uint32_t(number);
        }
    }
    // Each color is an index and an absolute color, the items separated by commas.
    CssValueRun list = descriptorOf(rule, PrCssDescriptor_FontPaletteValuesOverrideColors);
    const CssColorContext colorContext{.current = PrColor{0, 0, 0, 1}, .environment = kCssDefaultColorEnvironment};
    for (uint32_t i = 0; i < list.count;) {
        const CssValueNode* index = &list.values[i];
        uint32_t color = i + index->next;
        if (color >= list.count)
            break;
        PrColor resolved{};
        if (cssDescriptorInteger(list, index, context, &number) && number >= 0 &&
                cssResolveColor(list, color, colorContext, &resolved))
            colors.push(PrFontPaletteColor{uint32_t(number), resolved});
        i = color + list.values[color].next;
        if (i < list.count && cssValueIsLiteral(&list.values[i], ','))
            ++i;
    }
    base.colorCount = colors.count - base.firstColor;
    RawArray<PrFontFamily> families;
    PrTextBuffer scratch{};
    cssFontFamilies(descriptorOf(rule, PrCssDescriptor_FontPaletteValuesFontFamily), &scratch, &families);
    for (const PrFontFamily& family : families) {
        if (family.generic != PrFontGeneric_None)
            continue;
        PrStringView written = prTextBufferView(names);
        uint32_t at = 0;
        // Family names match ASCII case-insensitively (css-fonts-4/#font-family-prop).
        while (at < given.count &&
                !prAsciiEqualsFold(PrStringView{written.data + given.data[at].nameStart, given.data[at].nameSize},
                    family.name))
            ++at;
        Given g = base;
        g.nameStart = uint32_t(written.size);
        g.nameSize = uint32_t(family.name.size);
        prTextBufferAppend(names, family.name);
        if (at == given.count)
            given.push(g);
        else
            given.data[at] = g;
    }
    families.reset();
    prTextBufferReset(&scratch);
}

uint64_t palettesHash(const CssFontPalettes& palettes) {
    uint64_t hash = palettes.palettes.count;
    for (const CssFontPalette& p : palettes.palettes) {
        PrStringView name = prRawStringView(&p.name);
        hash = prHashBytes(name.data, name.size, hash);
        for (const PrTextPaletteValues& v : p.values) {
            hash = prHashBytes(v.family.data, v.family.size, hash);
            hash = prHashMixKeys(hash, uint64_t(v.base) << 32 | v.index);
        }
        if (p.colors.count != 0)
            hash = prHashBytes(p.colors.data, sizeof(PrFontPaletteColor) * p.colors.count, hash);
    }
    return hash;
}

const CssFontPalette* PR_NULLABLE paletteNamed(const CssFontPalettes& palettes, PrStringView name) {
    for (const CssFontPalette& p : palettes.palettes) {
        if (prRawStringView(&p.name) == name)
            return &p;
    }
    return nullptr;
}

// Adds the node of the palette at `index` of `run`, and the nodes that it mixes, to `out`, and returns its index, or
// kArrayMissing for normal, or a name of no palette, which is normal.
uint32_t addNode(const CssFontPalettes& palettes, CssValueRun run, uint32_t index, uint32_t depth, CssPaletteChoice* out) {
    const CssValueNode* v = &run.values[index];
    PrTextPaletteNode node{.kind = PrTextPaletteKind_Normal};
    uint32_t items[2] = {kArrayMissing, kArrayMissing};
    if (cssValueIsKeyword(v, PrCssKeyword_Light)) {
        node.kind = PrTextPaletteKind_Light;
    } else if (cssValueIsKeyword(v, PrCssKeyword_Dark)) {
        node.kind = PrTextPaletteKind_Dark;
    } else if (v->kind == PrCssValueKind_Ident) {
        const CssFontPalette* palette = paletteNamed(palettes, cssValueText(run, v));
        if (palette == nullptr || palette->values.count == 0)
            return kArrayMissing;
        node.kind = PrTextPaletteKind_Values;
        node.first = out->values.count;
        node.count = palette->values.count;
        out->values.append(palette->values.data, palette->values.count);
    } else if (cssValueIsFunction(v, PrCssKeyword_PaletteMix) && depth < kMaxMixDepth) {
        // palette-mix(): an interpolation method, oklab by default, then two palettes, each with its percentage.
        node.kind = PrTextPaletteKind_Mix;
        node.space = PrColorSpace_Oklab;
        node.hue = PrColorHueMethod_Shorter;
        uint32_t end = index + v->next;
        uint32_t at = index + 1;
        if (at + 1 < end && cssValueIsKeyword(&run.values[at], PrCssKeyword_In)) {
            PrColorSpace space = cssColorSpaceFromKeyword(cssValueKeyword(&run.values[at + 1]));
            node.space = space != PrColorSpace_Count ? space : PrColorSpace_Oklab;
            at += 2;
            if (at + 1 < end && cssValueIsKeyword(&run.values[at + 1], PrCssKeyword_Hue)) {
                PrCssKeyword method = cssValueKeyword(&run.values[at]);
                if (method == PrCssKeyword_Longer)
                    node.hue = PrColorHueMethod_Longer;
                else if (method == PrCssKeyword_Increasing)
                    node.hue = PrColorHueMethod_Increasing;
                else if (method == PrCssKeyword_Decreasing)
                    node.hue = PrColorHueMethod_Decreasing;
                at += 2;
            }
            if (at < end && cssValueIsLiteral(&run.values[at], ','))
                ++at;
        }
        double shares[2] = {-1, -1};
        uint32_t count = 0;
        while (at < end && count < 2) {
            items[count] = at;
            at += run.values[at].next;
            if (at < end && run.values[at].kind == PrCssValueKind_Percentage) {
                shares[count] = run.values[at].number;
                at += run.values[at].next;
            }
            ++count;
            if (at < end && cssValueIsLiteral(&run.values[at], ','))
                ++at;
        }
        if (count != 2)
            return kArrayMissing;
        // An omitted percentage is what the other leaves of 100%, and percentages that do not sum to 100% scale to it.
        if (shares[0] < 0 && shares[1] < 0)
            shares[0] = shares[1] = 50;
        else if (shares[0] < 0)
            shares[0] = 100 - shares[1];
        else if (shares[1] < 0)
            shares[1] = 100 - shares[0];
        double sum = shares[0] + shares[1];
        node.amount = sum > 0 ? float(shares[1] / sum) : 0.5f;
    } else {
        return kArrayMissing;
    }
    uint32_t at = out->nodes.count;
    out->nodes.push(node);
    if (node.kind == PrTextPaletteKind_Mix) {
        // Each side is a node after this one, normal a node of its own.
        uint32_t sides[2];
        for (uint32_t k = 0; k < 2; ++k) {
            sides[k] = addNode(palettes, run, items[k], depth + 1, out);
            if (sides[k] == kArrayMissing) {
                sides[k] = out->nodes.count;
                out->nodes.push(PrTextPaletteNode{.kind = PrTextPaletteKind_Normal});
            }
        }
        out->nodes.data[at].first = sides[0];
        out->nodes.data[at].count = sides[1];
    }
    return at;
}

} // namespace

void cssFontPalettesBuild(CssFontPalettes* out, const CssRuleData* const PR_NONNULL* PR_NULLABLE rules, uint32_t count,
        const CssStyleContext& context) {
    cssFontPalettesReset(out);
    // The palettes by name, in the order of their names' first rules.
    RawArray<PrStringView> names;
    for (uint32_t i = 0; i < count; ++i) {
        CssValueRun prelude = cssValueListRun(&rules[i]->prelude);
        if (prelude.count != 0 && prelude.values[0].kind == PrCssValueKind_Ident &&
                names.find(cssValueText(prelude, prelude.values)) == kArrayMissing)
            names.push(cssValueText(prelude, prelude.values));
    }
    RawArray<Given> given;
    for (PrStringView name : names) {
        CssFontPalette& palette = out->palettes.emplace();
        palette = CssFontPalette{.name = prRawStringCopy(name)};
        given.clear();
        for (uint32_t i = 0; i < count; ++i) {
            CssValueRun prelude = cssValueListRun(&rules[i]->prelude);
            if (prelude.count != 0 && prelude.values[0].kind == PrCssValueKind_Ident &&
                    cssValueText(prelude, prelude.values) == name)
                addRule(rules[i], context, &palette.families, given, palette.colors);
        }
        // The families and colors are viewed once their storage no longer grows.
        PrStringView text = prTextBufferView(&palette.families);
        for (const Given& g : given) {
            palette.values.push(PrTextPaletteValues{
                .family = PrStringView{text.data + g.nameStart, g.nameSize},
                .base = g.base,
                .index = g.index,
                .colors = g.colorCount != 0 ? palette.colors.data + g.firstColor : nullptr,
                .colorCount = g.colorCount,
            });
        }
    }
    given.reset();
    names.reset();
    out->hash = palettesHash(*out);
}

void cssFontPalettesReset(CssFontPalettes* palettes) {
    for (CssFontPalette& p : palettes->palettes) {
        prRawStringReset(&p.name);
        prTextBufferReset(&p.families);
        p.values.reset();
        p.colors.reset();
    }
    palettes->palettes.reset();
    palettes->hash = 0;
}

const PrTextPaletteDesc* PR_NULLABLE cssPaletteChoose(const CssFontPalettes& palettes, CssValueRun value,
        CssPaletteChoice* out) {
    out->nodes.clear();
    out->values.clear();
    if (value.count == 0 || addNode(palettes, value, 0, 0, out) == kArrayMissing)
        return nullptr;
    out->desc = PrTextPaletteDesc{
        .nodes = out->nodes.data,
        .nodeCount = out->nodes.count,
        .values = out->values.count != 0 ? out->values.data : nullptr,
        .valueCount = out->values.count,
    };
    return &out->desc;
}

void cssPaletteChoiceReset(CssPaletteChoice* choice) {
    choice->nodes.reset();
    choice->values.reset();
}

} // namespace pr_impl

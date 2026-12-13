// Studio Kit's text: labels and paragraphs in the theme's roles and tones.

#include "pr/kit_text.h"
#include "components/kit/src/kit_text.h"

#include "pr/sort.h"
#include "pr/unicode.h"

namespace pr_impl {

namespace {

// A label's box: a block, which clips its text and gives way to its parent if `clips` is set, and is as wide as its
// content needs otherwise.
PR_NO_PADDING_BEGIN
struct LabelBox {
    static constexpr PrLayoutGroup kKind = PrLayoutGroup_Box;
    bool clips;
    bool ellipsis;

    void make(const PrKit&, PrLayoutBoxStyle& box) const {
        box.display = PrLayoutDisplay_Block;
        if (clips) {
            box.overflowX = box.overflowY = PrLayoutOverflow_Clip;
            box.minWidth = prLayoutLengthPx(0);
        }
        if (ellipsis)
            box.textOverflow = PrLayoutTextOverflow_Ellipsis;
    }
};
PR_NO_PADDING_END

// Returns the record of a label or a paragraph in `style`.
PrLayoutStyleIndex labelStyle(PrKit& kit, const PrKitTextStyle& style) {
    PrKitWrap wrap = kitTextWrap(kit, style.role, style.wrap);
    bool ellipsis = wrap == PrKitWrap_Ellipsis;
    return kitStyle(kit, LabelBox{.clips = wrap == PrKitWrap_Clip || ellipsis, .ellipsis = ellipsis},
        KitFont{.role = style.role, .wrap = wrap, .align = style.align, .preserve = style.preserve},
        KitToneInk{.tone = kitTextTone(kit, style.role, style.tone)});
}

} // namespace

PrLayoutNode kitLabel(PrKit& kit, PrLayoutNode parent, const PrKitLabel& label, const PrKitTextStyle& style,
        PrLayoutNode* text) {
    PrLayoutNode node = prLayoutTreeFrameElement(kit.tree, parent, kitKey(kit, parent, label.key), labelStyle(kit, style));
    *text = prLayoutTreeFrameText(kit.tree, node, 0, label.text);
    return node;
}

void kitMarkSearch(PrKit& kit, PrLayoutNode text, PrStringView value, const PrStringView* PR_NULLABLE folded, uint32_t count) {
    if (count == 0)
        return;
    RawArray<PrLayoutHighlight> matches{};
    for (uint32_t i = 0; i < count; ++i) {
        size_t start = 0;
        size_t end = 0;
        while (prUnicodeFindFold(value, folded[i], end, &start, &end))
            matches.push({.start = uint32_t(start), .end = uint32_t(end)});
    }
    sortItems(matches.span(), [](const PrLayoutHighlight& a, const PrLayoutHighlight& b) { return a.start < b.start; });
    PrColor16 match = kitColor16(kit.theme.palette.textMatch);
    uint32_t runs = 0;
    for (uint32_t i = 0; i < matches.count; ++i) {
        PrLayoutHighlight& last = matches.data[runs == 0 ? 0 : runs - 1];
        if (runs != 0 && matches.data[i].start <= last.end) {
            last.end = matches.data[i].end > last.end ? matches.data[i].end : last.end;
            continue;
        }
        matches.data[runs] = matches.data[i];
        matches.data[runs++].background = match;
    }
    if (runs != 0)
        prLayoutTreeFrameSetHighlights(kit.tree, text, matches.data, runs);
    matches.reset();
}

const PrStringView* PR_NULLABLE kitFoldSearch(PrKit& kit, PrLayoutNode node, const PrStringView* PR_NULLABLE words,
        uint32_t count) {
    if (count == 0)
        return nullptr;
    PrTextBuffer text{};
    RawArray<uint32_t> ends{};
    for (uint32_t i = 0; i < count; ++i) {
        prUnicodeFoldText(words[i], &text);
        ends.push(text.size);
    }
    // The views, then the text that they point into.
    uint32_t viewBytes = uint32_t(sizeof(PrStringView) * count);
    uint8_t* storage = static_cast<uint8_t*>(
        prUiProvide(kit.ui, node, &kKitOwner, KitContext_Search, viewBytes + text.size));
    PrStringView* views = reinterpret_cast<PrStringView*>(storage);
    char* chars = reinterpret_cast<char*>(storage + viewBytes);
    if (text.size != 0)
        prMemCopy(chars, text.data, text.size);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t start = i == 0 ? 0 : ends.data[i - 1];
        views[i] = PrStringView(chars + start, ends.data[i] - start);
    }
    ends.reset();
    prTextBufferReset(&text);
    return views;
}

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prKitLabel(PrKit* kit, PrLayoutNode parent, PrKitLabel label, PrKitTextStyle style) {
    PrLayoutNode text = kPrLayoutNodeNone;
    return kitLabel(*kit, parent, label, style, &text);
}

PrLayoutNode prKitText(PrKit* kit, PrLayoutNode parent, PrKitText text, PrKitTextStyle style) {
    PrLayoutNode paragraph =
        prLayoutTreeFrameElement(kit->tree, parent, kitKey(*kit, parent, text.key), labelStyle(*kit, style));
    for (uint32_t i = 0; i < text.count; ++i) {
        const PrKitTextRun& run = text.runs[i];
        // A run is an inline box, layout's default, in its own role and tone.
        KitToneInk ink{.tone = kitTextTone(*kit, run.role, run.tone)};
        PrLayoutStyleIndex record = kitStyle(*kit, KitFont{.role = run.role}, ink);
        PrLayoutNode node = prLayoutTreeFrameElement(kit->tree, paragraph, 0, record);
        prLayoutTreeFrameText(kit->tree, node, 0, run.text);
    }
    return paragraph;
}

PrColor prKitToneColor(const PrKit* kit, PrKitTone tone) {
    return kitToneColor(*kit, tone);
}

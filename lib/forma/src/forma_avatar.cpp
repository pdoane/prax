#include "pr/forma_avatar.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// Returns the first character of `word`, as many bytes as its UTF-8 takes.
PrStringView firstCharacter(PrStringView word) {
    size_t length = 1;
    while (length < word.size && (uint8_t(word.data[length]) & 0xc0) == 0x80)
        ++length;
    return PrStringView(word.data, length);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaAvatar(PrUiBuilder* builder, PrLayoutNode parent, PrFormaAvatar avatar) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    FormaToneColors tone = formaTone(t, avatar.tone);
    float side = formaHeight(s, avatar.size);
    UiElement e = ui.div(parent, avatar.key).inlineFlex().itemsCenter().justifyCenter().shrink0().size(side)
        .roundedFull().overflowHidden().bg(tone.soft).textColor(tone.softText).textSize(side * 0.4f).semibold()
        .whitespaceNowrap();

    // The initials: the first character of each of the first two words.
    char initials[16];
    size_t count = 0;
    uint32_t words = 0;
    for (size_t i = 0; i < avatar.name.size && words < 2; ++i) {
        bool starts = avatar.name.data[i] != ' ' && (i == 0 || avatar.name.data[i - 1] == ' ');
        if (!starts)
            continue;
        PrStringView first = firstCharacter(PrStringView(avatar.name.data + i, avatar.name.size - i));
        for (size_t b = 0; b < first.size && count < sizeof(initials); ++b)
            initials[count++] = first.data[b];
        ++words;
    }
    PrSemanticNodeDesc semantics{.role = PrSemanticRole_Image, .name = avatar.name};
    e.semantics(semantics);
    e.text(PrStringView(initials, count));
    return e.node();
}

// Studio Kit's images: pictures fitted into the boxes that they are placed in.

#include "pr/kit_image.h"

#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/draw_picture.h"
#include "pr/hash.h"
#include "pr/string_ops.h"
#include "pr/utf8.h"

#include "components/kit/src/kit.h"

namespace pr_impl {

namespace {

// Returns where an image sits along an axis of the room that its fit leaves, as a percentage of that room.
float alignPercent(PrKitAlign align) {
    return align == PrKitAlign_Start ? 0 : align == PrKitAlign_End ? 100 : 50;
}

// An image's decoration: how it fits its box, and where it sits in the room its fit leaves.
PR_NO_PADDING_BEGIN
struct ImageFill {
    static constexpr PrLayoutGroup kKind = PrLayoutGroup_Decoration;
    PrKitImageFit fit;
    PrKitAlign alignX;
    PrKitAlign alignY;
    uint8_t _pad;

    void make(const PrKit&, PrLayoutDecorationStyle& decoration) const {
        static const PrLayoutObjectFit kFits[] = {
            PrLayoutObjectFit_Fill, PrLayoutObjectFit_Contain,
            PrLayoutObjectFit_Cover, PrLayoutObjectFit_None,
            PrLayoutObjectFit_ScaleDown,
        };
        decoration.objectFit = kFits[fit];
        decoration.objectPositionX = prLayoutLengthPercent(alignPercent(alignX));
        decoration.objectPositionY = prLayoutLengthPercent(alignPercent(alignY));
    }
};
PR_NO_PADDING_END

// Background colors for avatars without an image: muted hues under which light text is readable in both light and dark
// themes.
constexpr PrColor kAvatarColors[] = {
    {0.42f, 0.35f, 0.70f, 1}, {0.20f, 0.48f, 0.62f, 1}, {0.16f, 0.52f, 0.40f, 1}, {0.55f, 0.47f, 0.18f, 1},
    {0.70f, 0.38f, 0.20f, 1}, {0.68f, 0.28f, 0.36f, 1}, {0.55f, 0.30f, 0.60f, 1}, {0.36f, 0.42f, 0.48f, 1},
};

// Writes the initials of `name`, which has no white space at either end, to `out` as UTF-8, and returns their size: the
// first characters of its first and last words, which white space separates, with ASCII letters in uppercase. A word
// that starts with an ill-formed sequence gives no initial.
size_t initialsOf(PrStringView name, char (&out)[2 * kPrUtf8MaxBytes]) {
    size_t size = 0;
    auto take = [&](PrStringView word) {
        uint32_t codePoint = 0;
        uint32_t length = prUtf8Decode(word, 0, &codePoint);
        if (length == 0 || codePoint == kPrUtf8Replacement)
            return;
        for (uint32_t i = 0; i < length; ++i)
            out[size++] = prAsciiUpper(word.data[i]);
    };
    take(name);
    size_t last = name.size;
    while (last != 0 && !prAsciiIsSpace(name.data[last - 1]))
        --last;
    if (last != 0)
        take(prStringFrom(name, last));
    return size;
}

// An avatar's box: a circle of `size` px that clips its content and centers its initials.
PR_NO_PADDING_BEGIN
struct AvatarBox {
    static constexpr PrLayoutGroup kKind = PrLayoutGroup_Box;
    float size;

    void make(const PrKit&, PrLayoutBoxStyle& box) const {
        box.display = PrLayoutDisplay_Flex;
        box.boxSizing = PrLayoutBoxSizing_BorderBox;
        box.width = prLayoutLengthPx(size);
        box.height = prLayoutLengthPx(size);
        box.overflowX = PrLayoutOverflow_Hidden;
        box.overflowY = PrLayoutOverflow_Hidden;
    }
};
PR_NO_PADDING_END

struct AvatarFlex {
    static constexpr PrLayoutGroup kKind = PrLayoutGroup_Flex;
    void make(const PrKit&, PrLayoutFlexStyle& flex) const {
        flex.alignItems = PrLayoutAlignment_Center;
        flex.justifyContent = PrLayoutAlignment_Center;
        flex.shrink = 0;
    }
};

// An avatar's fill: its color, with corners rounded into a circle.
PR_NO_PADDING_BEGIN
struct AvatarFill {
    static constexpr PrLayoutGroup kKind = PrLayoutGroup_Decoration;
    PrColor color;

    void make(const PrKit&, PrLayoutDecorationStyle& decoration) const {
        decoration.background = kitColor16(color);
        for (PrLayoutLength& radius : decoration.radii)
            radius = prLayoutLengthPercent(50);
    }
};
PR_NO_PADDING_END

// Creates the replaced element of an image of `size` px under `parent`, fitted as `style` says.
PrLayoutNode imageNode(PrKit* kit, PrLayoutNode parent, PrUiKey key, PrVec2 size, const PrKitImageStyle& style) {
    PR_ASSERT(style.fit <= PrKitImageFit_ScaleDown);
    PrLayoutTree* tree = kit->tree;
    ImageFill fill{.fit = style.fit, .alignX = style.alignX, .alignY = style.alignY};
    PrLayoutNode node =
        prLayoutTreeFrameReplaced(tree, parent, kitKey(*kit, parent, key), kitStyle(*kit, KitBlock{}, KitFixed{}, fill));
    PrLayoutNaturalSize natural{
        .width = prLayoutUnitFromPx(size.x),
        .height = prLayoutUnitFromPx(size.y),
        .ratio = size.y != 0 ? size.x / size.y : 0,
    };
    prLayoutTreeFrameSetNaturalSize(tree, node, natural);
    return node;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prKitImage(PrKit* kit, PrLayoutNode parent, PrKitImage image, PrKitImageStyle style) {
    PrLayoutTree* tree = kit->tree;
    PrUVec2 texels = prTextureDescDisplayedExtent(prTextureSourceDesc(image.image));
    PrLayoutNode node = imageNode(kit, parent, image.key, PrVec2{float(texels.x), float(texels.y)}, style);
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Image;
    content.image = image.image;
    content.timeline = image.timeline;
    content.upright = true;
    prLayoutTreeFrameSetContent(tree, node, &content);
    prKitPlace(kit, node, style.place);
    return node;
}

PrLayoutNode prKitAvatar(PrKit* kit, PrLayoutNode parent, PrKitAvatar avatar, PrKitAvatarStyle style) {
    PrKit& k = *kit;
    float size = style.size > 0 ? style.size : 32;
    PrColor color = kAvatarColors[avatar.seed % countOf(kAvatarColors)];
    if (avatar.image != nullptr)
        color = PrColor{0, 0, 0, 0};
    // A small avatar uses smaller text for its initials.
    PrKitTextRole role = size >= 28 ? PrKitTextRole_Body : PrKitTextRole_BodySmall;
    KitFont font{.role = role, .wrap = PrKitWrap_Nowrap};
    PrLayoutStyleIndex record = kitStyle(k, AvatarBox{.size = size}, AvatarFlex{}, AvatarFill{.color = color}, font,
        KitInk{.color = PrColor{1, 1, 1, 0.92f}});
    PrLayoutNode node = prLayoutTreeFrameElement(k.tree, parent, kitKey(k, parent, avatar.key), record);
    if (avatar.image != nullptr) {
        PrKitImageStyle cover{
            .fit = PrKitImageFit_Cover,
            .place = {.width = prKitPx(size), .height = prKitPx(size), .flex = PrKitFlex_Fixed},
        };
        prKitImage(kit, node, {.image = avatar.image}, cover);
    } else {
        char initials[2 * kPrUtf8MaxBytes];
        size_t length = initialsOf(prStringTrim(avatar.name), initials);
        if (length != 0)
            prLayoutTreeFrameText(k.tree, node, 0, PrStringView{initials, length});
    }
    return node;
}

PrLayoutNode prKitTexture(PrKit* kit, PrLayoutNode parent, PrKitTexture texture, PrKitImageStyle style) {
    PrLayoutTree* tree = kit->tree;
    PrTextureView view{};
    prTextureView(texture.texture, &view);
    PrUVec2 extent = view.source.x != 0 ? view.source : view.extent;
    PrLayoutNode node = imageNode(kit, parent, texture.key, PrVec2{float(extent.x), float(extent.y)}, style);
    // The picture draws the texture over the content's natural space, and painting maps that space onto the box. A node
    // that persists from the previous frame may have shown another texture. The content's revision therefore combines
    // the texture and the extent, and the picture is recorded again when either changes. The picture samples what the
    // texture holds when it renders, so the texels that the application renders show without a new picture.
    uint64_t revision = prHashMixKeys(uint64_t(reinterpret_cast<uintptr_t>(texture.texture)),
        (uint64_t(extent.x) << 32) | extent.y);
    PrLayoutContent current = prLayoutNodeContent(tree, node);
    if (current.kind != PrLayoutContentKind_Picture || current.revision != revision) {
        PrDrawRecorder* recorder = kitRecorderBegin(*kit);
        PrRect texels{0, 0, float(extent.x), float(extent.y)};
        PrDrawSource source = prDrawSourceTexture(texture.texture, texels, 0);
        PrDrawBrush brush = prDrawBrushImage(source, texels, PrDrawSampling_Linear);
        prDrawShape(recorder, prDrawGeometryRect(texels), {.brush = &brush});
        PrLayoutContent content{};
        content.kind = PrLayoutContentKind_Picture;
        content.picture = prDrawRecorderFinish(recorder);
        content.revision = revision;
        prLayoutTreeFrameSetContent(tree, node, &content);
        prDrawPictureRelease(content.picture);
    }
    prKitPlace(kit, node, style.place);
    return node;
}

PrLayoutNode prKitDrawing(PrKit* kit, PrLayoutNode parent, PrKitDrawing drawing, PrKitImageStyle style) {
    PrLayoutTree* tree = kit->tree;
    PrLayoutNode node = imageNode(kit, parent, drawing.key, drawing.extent, style);
    // The content's picture fills the content's natural space with the drawing, as a picture source, and is made again
    // when the node, which may persist from the previous frame, shows another picture or extent.
    PrColor16 background = prColor16FromColor(drawing.background);
    uint64_t id = drawing.picture != nullptr ? prDrawPictureId(drawing.picture) : 0;
    uint64_t revision = prHashBytes(&drawing.extent, sizeof(drawing.extent), id);
    revision = prHashBytes(&background, sizeof(background), revision);
    PrLayoutContent current = prLayoutNodeContent(tree, node);
    if (current.kind != PrLayoutContentKind_Picture || current.revision != revision) {
        PrDrawRecorder* recorder = kitRecorderBegin(*kit);
        PrRect area{0, 0, drawing.extent.x, drawing.extent.y};
        PrDrawGeometry rect = prDrawGeometryRect(area);
        if (drawing.background.a > 0)
            prDrawShape(recorder, rect, {.color = background});
        if (drawing.picture != nullptr) {
            PrDrawBrush brush =
                prDrawBrushImage(prDrawSourcePicture(drawing.picture, area), area, PrDrawSampling_Linear);
            prDrawShape(recorder, rect, {.brush = &brush});
        }
        PrLayoutContent content{};
        content.kind = PrLayoutContentKind_Picture;
        content.picture = prDrawRecorderFinish(recorder);
        content.revision = revision;
        prLayoutTreeFrameSetContent(tree, node, &content);
        prDrawPictureRelease(content.picture);
    }
    prKitPlace(kit, node, style.place);
    return node;
}

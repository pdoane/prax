// Groups in the fragment builder's walk: the layers that groups with effects draw into, what lies beneath a group for
// its backdrop and its filter, and how a group's layer composites when the group pops, through a projection for a
// projected group and from the host's texture for a group that draws into one.

#include "draw/backends/fragment/src/draw_fragment_group.h"

#include "pr/draw_commands.h"
#include "pr/draw_filter.h"
#include "pr/draw_lower.h"
#include "pr/draw_projection.h"
#include "pr/draw_transform.h"
#include "pr/float.h"
#include "pr/path.h"
#include "pr/path_polyline.h"

#include "draw/backends/fragment/src/draw_fragment_filter.h"
#include "draw/backends/fragment/src/draw_fragment_kept.h"
#include "draw/backends/shared/src/draw_shared_layer.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Layers

// Returns the target pixels that a box of a layer's pixels covers through the projective transform, within `limit`. The
// result includes one more pixel for sampling between pixels. Returns the whole limit if the transform takes a corner
// past infinity.
PrIRect mappedBox(const PrMatrix3& matrix, PrIRect box, PrIRect limit) {
    float left = kPrF32Infinity, top = kPrF32Infinity, right = -kPrF32Infinity, bottom = -kPrF32Infinity;
    const float xs[2] = {float(box.left), float(box.right)};
    const float ys[2] = {float(box.top), float(box.bottom)};
    for (float x : xs) {
        for (float y : ys) {
            PrVec2 p{};
            if (!prMatrix3MapPoint(&matrix, PrVec2{x, y}, &p))
                return limit;
            left = prF32Min(left, p.x);
            top = prF32Min(top, p.y);
            right = prF32Max(right, p.x);
            bottom = prF32Max(bottom, p.y);
        }
    }
    return prIRectIntersect(prIRectOutset(prIRectRoundOut(PrRect{left, top, right, bottom}), 1), limit);
}

// Returns true if the host's texture holds what lies beneath the target. The frame's beneath layer names that texture.
bool beneathTextured(const FragmentWalk& w) {
    return w.beneath != nullptr && w.beneath->kind == PrDrawBeneathKind_Texture;
}

// Returns true if the host redraws what lies beneath the target into the passes that need it.
bool beneathDrawn(const FragmentWalk& w) {
    return w.beneath != nullptr && w.beneath->kind == PrDrawBeneathKind_Draw;
}

// Returns true if a color lies beneath the target. The frame draws that color itself.
bool beneathColored(const FragmentWalk& w) {
    return w.beneath != nullptr && w.beneath->kind == PrDrawBeneathKind_Color && prFloat16ToFloat(w.beneath->color.a) > 0;
}

// Draws the color that lies beneath the target over the box of the current layer.
void drawBeneathColor(FragmentWalk& w, PrIRect box) {
    FragmentPaint r{};
    float color[4];
    PrRect rect{float(box.left), float(box.top), float(box.right), float(box.bottom)};
    if (fragmentMakePaint(w, nullptr, w.beneath->color, rect, &r, color))
        fragmentDrawSolid(w, box, fragmentInkOf(w, r, color));
}

// Returns the texture of the layer that the host's texture fills, which is created on first use. The layer covers the
// target, and no pass draws into it.
uint32_t beneathTexture(FragmentWalk& w) {
    if (w.b->beneath == 0) {
        uint32_t texture = ++w.f->nextTexture;
        w.b->beneath = w.b->layers.count + 1;
        w.f->layerIndex.insert(texture, w.b->layers.count);
        w.b->layers.push(FragmentLayer{
            .texture = texture,
            .extent = {uint32_t(w.target.right), uint32_t(w.target.bottom)},
            .cause = PrDrawLayerCause_Backdrop,
        });
    }
    return w.b->layers.data[w.b->beneath - 1].texture;
}

// Creates a layer over the box, into which the host draws what lies beneath the target, and returns its texture. The
// host draws in a pass of its own that draws nothing else. `cause` is what reads the layer.
uint32_t drawnBeneath(FragmentWalk& w, PrIRect box, PrDrawLayerCause cause) {
    uint32_t texture = fragmentEnterLayer(w, box, cause, false);
    fragmentOpenPass(w).beneath = true;
    fragmentLeaveLayer(w);
    return texture;
}

// Returns a texture that reads as `top` over `under`, or over the premultiplied color if `under` is zero.
uint32_t stackedOf(FragmentWalk& w, uint32_t top, uint32_t under, PrColor16 color) {
    uint32_t texture = ++w.f->nextTexture;
    w.stacked.push(FragmentStacked{texture, top, under, color, PrIVec2{0, 0}});
    return texture;
}

uint32_t seenBeneath(FragmentWalk& w, uint32_t layer, PrDrawLayerCause cause);
void placeLayer(FragmentWalk& w, FragmentPaint& r, const FragmentLayer& layer, const PrMatrix3& toSpace,
    PrDrawExtend extend = PrDrawExtend_None);

// Writes the textures that a backdrop reads beneath drawing into the layer, bottom first, and returns their number.
// They are in the layer's pixels, over `read`. The layer is read over what lies beneath the target if it is the list's
// own layer, and over what lies beneath its group if the group is not a backdrop root. Writes whether the color beneath
// the target lies under them. `cause` is what reads them.
uint32_t texturesUnder(FragmentWalk& w, uint32_t layer, PrIRect read, PrDrawLayerCause cause, uint32_t out[2], bool* colored) {
    *colored = false;
    uint32_t top = w.b->layers.data[layer - 1].texture;
    if (layer != w.root) {
        uint32_t below = seenBeneath(w, layer, cause);
        uint32_t count = 0;
        if (below != 0)
            out[count++] = below;
        // A layer that nothing has drawn into is transparent, and reading it would only split the list.
        if (!fragmentLayerIsBlank(w, layer)) {
            fragmentSplitList(w, layer);
            out[count++] = top;
        }
        return count;
    }
    uint32_t count = 0;
    if (beneathTextured(w))
        out[count++] = beneathTexture(w);
    else if (beneathDrawn(w) && !prIRectIsEmpty(read))
        out[count++] = drawnBeneath(w, read, cause);
    *colored = beneathColored(w);
    if (!prIRectIsEmpty(prIRectIntersect(w.drawn.data[1], read))) {
        fragmentSplitList(w, layer);
        out[count++] = top;
    }
    return count;
}

// Returns a new layer over `box` that holds what a backdrop reads beneath drawing into the layer `beneath`, resampled
// through `toDevice`, which maps the new layer's pixels to the pixels of `beneath`. `cause` is what reads the layer.
uint32_t resampledUnder(FragmentWalk& w, uint32_t beneath, const PrMatrix3& toDevice, PrIRect box, PrDrawLayerCause cause) {
    PrIRect read = mappedBox(toDevice, box, w.target);
    uint32_t layers[2] = {};
    bool colored = false;
    uint32_t count = texturesUnder(w, beneath, read, cause, layers, &colored);
    uint32_t under = fragmentEnterLayer(w, box, cause, false);
    if (colored)
        drawBeneathColor(w, box);
    for (uint32_t i = 0; i < count; ++i) {
        float color[4];
        FragmentPaint r = fragmentLayerPaint(w, 1, color);
        placeLayer(w, r, fragmentLayerOf(w, layers[i]), toDevice);
        fragmentDrawSolid(w, box, fragmentInkOf(w, r, color));
    }
    fragmentLeaveLayer(w);
    return under;
}

// Returns the texture of what lies beneath the group whose layer is `layer`, resampled into that layer
// (FragmentGroupFrame::seen), or 0 if `layer` is not the layer of a group that is not a backdrop root. It is built the
// first time a backdrop reads it, which is before anything draws over the group's parent again. `cause` is what reads
// it.
uint32_t seenBeneath(FragmentWalk& w, uint32_t layer, PrDrawLayerCause cause) {
    for (uint32_t i = w.groups.count; i-- > 0;) {
        if (w.groups.data[i].layer != layer)
            continue;
        if (prDrawGroupIsBackdropRoot(w.groups.data[i].group) || w.groups.data[i].beneath == 0)
            return 0;
        if (w.groups.data[i].seen == 0) {
            const FragmentLayer drawn = w.b->layers.data[layer - 1];
            FragmentGroupFrame frame = w.groups.data[i];
            uint32_t seen = resampledUnder(w, frame.beneath, frame.toDevice, prIRectAt(drawn.origin, drawn.extent), cause);
            w.groups.data[i].seen = fragmentLayerIndex(w, seen) + 1;
        }
        return w.b->layers.data[w.groups.data[i].seen - 1].texture;
    }
    return 0;
}

// Returns the texture of what lies beneath a group, over the box. This is the layer that the group draws over. If that
// is the list's own layer, the texture is that layer read over what lies beneath the target, and if it is the layer of
// a group that is not a backdrop root, that layer read over what lies beneath that group. Only a host redraw takes a
// pass. What lies beneath the target is read alone only if the list drew nothing in the box. `cause` is what reads the
// texture.
uint32_t underOf(FragmentWalk& w, const FragmentGroupFrame& frame, PrIRect box, PrDrawLayerCause cause) {
    if (frame.under == 0)
        return 0;
    uint32_t under = w.b->layers.data[frame.under - 1].texture;
    if (frame.under != w.root) {
        uint32_t below = seenBeneath(w, frame.under, cause);
        // A layer that nothing has drawn into is transparent over what lies beneath it. The reader still needs a
        // texture if nothing lies beneath.
        if (below != 0 && fragmentLayerIsBlank(w, frame.under))
            return below;
        fragmentSplitList(w, frame.under);
        return below != 0 ? stackedOf(w, under, below, PrColor16{}) : under;
    }
    bool drew = !prIRectIsEmpty(prIRectIntersect(w.drawn.data[1], box));
    uint32_t beneath = beneathTextured(w) ? beneathTexture(w) : beneathDrawn(w) ? drawnBeneath(w, box, cause) : 0;
    if (beneath != 0 && !drew)
        return beneath;
    fragmentSplitList(w, frame.under);
    if (beneath != 0)
        return stackedOf(w, under, beneath, PrColor16{});
    if (beneathColored(w)) {
        PrColor c = w.beneath->color;
        float a = prF32Clamp(c.a, 0, 1);
        return stackedOf(w, under, 0, fragmentRecordColor(w, PrColor{c.r * a, c.g * a, c.b * a, a}));
    }
    return under;
}

// Makes the record paint a layer at the position that another space gives it, sampled between its pixels, and past its
// edges as `extend` says: transparent for None, and its edge texels for Pad. `toSpace` maps the pixels drawn into to
// the space of the layer's pixels. The texels beyond the layer's extent are transparent, which is the gutter of a tile
// that extends by None. On a device whose samplers cannot read transparency past a texture's edge, the shader reads the
// texels of a layer that extends by None itself.
void placeLayer(FragmentWalk& w, FragmentPaint& r, const FragmentLayer& layer, const PrMatrix3& toSpace, PrDrawExtend extend) {
    r.brush = toSpace;
    r.kind = FragmentPaintKind_Image;
    r.sampling = PrDrawSampling_Linear;
    bool sampler = w.f->border || extend == PrDrawExtend_Pad;
    r.read = sampler ? FragmentImageRead_Sampler : FragmentImageRead_Texels;
    r.texels = PrRect{0, 0, float(layer.extent.x), float(layer.extent.y)};
    r.tile = prRectFromIRect(prIRectAt(layer.origin, layer.extent));
    r.tileX = extend;
    r.tileY = extend;
    r.wholeX = layer.exact || layer.mipmapped;
    r.wholeY = r.wholeX;
    r.texture = fragmentTableOf(w, layer.texture);
}

// ---------------------------------------------------------------------------------------------------------------------
// Groups

// Returns what makes a group that draws into a layer of its own need the layer: the first of its effects in the order
// of PrDrawLayerCause.
PrDrawLayerCause groupCause(const PrDrawGroup& g) {
    if (g.projection != nullptr)
        return PrDrawLayerCause_Projection;
    if (g.filter != nullptr)
        return PrDrawLayerCause_Filter;
    if (g.backdrop != nullptr)
        return PrDrawLayerCause_Backdrop;
    if (g.mask != nullptr)
        return PrDrawLayerCause_Mask;
    if (g.composite != PrDrawComposite_SourceOver || g.blendMode != PrDrawBlendMode_Normal ||
            g.space != PrColorSpace_Srgb)
        return PrDrawLayerCause_Blending;
    if (g.isolated || g.knockout)
        return PrDrawLayerCause_Isolation;
    return PrDrawLayerCause_Opacity;
}

// Returns the device box that a group's contents may cover: the clip's box, within the group's bounds if it has them.
PrIRect groupBox(const FragmentWalk& w, const PrDrawGroup& g, PrIRect visible) {
    if (prRectIsEmpty(g.bounds))
        return visible;
    return prIRectIntersect(visible, fragmentDeviceBox(w, g.bounds));
}

// Pushes a group whose transform rotates or skews its space into a layer in its own space, at `resolution` of the
// device's resolution. What lies beneath the group is resampled into that space. Returns false if the group covers
// nothing there.
bool pushLocalGroup(FragmentWalk& w, const PrDrawCommand& c, FragmentGroupFrame& frame, PrIRect visible,
        float resolution) {
    const PrDrawGroup& g = *c.group;
    const PrDrawTransform x = w.transforms.last();
    PrAffine2 inverse{};
    if (!prAffine2Invert(x.affine, &inverse))
        return false;
    PrMatrix3 deviceToUser = prMatrix3FromAffine2(inverse);
    // The area of the group's space that shows, at the device's scale.
    PrRect area = prAffine2MapRect(inverse, prRectFromIRect(visible));
    float scale = prAffine2MaxScale(x.affine) * resolution;
    if (prRectIsEmpty(area) || !(scale > 0))
        return false;
    frame.local = true;
    frame.toLocal = prAffine2Scale(PrVec2{scale, scale});
    PrMatrix3 userToLocal = prMatrix3FromAffine2(frame.toLocal);
    PrMatrix3 deviceToLocal = prMatrix3Concat(&deviceToUser, &userToLocal);
    if (!prMatrix3Invert(&deviceToLocal, &frame.toDevice))
        return false;
    PrDrawTransform local = prDrawTransformFromAffine2(frame.toLocal);
    PrIRect box = prIRectRoundOut(prAffine2MapRect(frame.toLocal, area));
    int32_t filterReach = g.filter != nullptr ? fragmentFilterReach(g.filter, local) : 0;
    int32_t reach = filterReach;
    if (g.backdrop != nullptr) {
        int32_t backdropReach = fragmentFilterReach(g.backdrop, local);
        reach = backdropReach > reach ? backdropReach : reach;
    }
    box = prIRectOutset(box, filterReach);
    PrRect result{};
    if (prDrawGroupResultArea(&g, &result))
        box = prIRectIntersect(box, prIRectRoundOut(prAffine2MapRect(frame.toLocal, result)));
    if (prIRectIsEmpty(box))
        return false;
    // What lies beneath, resampled into the group's space.
    frame.beneath = frame.under;
    uint32_t under = 0;
    if (g.backdrop != nullptr && frame.under != 0)
        under = resampledUnder(w, frame.under, frame.toDevice, prIRectOutset(box, reach), PrDrawLayerCause_Backdrop);
    uint32_t backdrop =
        under != 0 ? fragmentRunFilter(w, g.backdrop, under, under, box, local, PrDrawLayerCause_Backdrop, box) : 0;
    frame.transform = local;
    frame.under = under != 0 ? fragmentLayerIndex(w, under) + 1 : 0;
    fragmentEnterLayer(w, box, groupCause(g), false);
    frame.layer = w.layers.last();
    w.groups.push(frame);
    w.knockouts.last() = g.knockout;
    w.transforms.push(local);
    if (backdrop != 0) {
        float color[4];
        FragmentPaint r = fragmentLayerPaint(w, 1, color);
        fragmentCompositeLayer(w, backdrop, box, r, color);
    }
    return true;
}

// Pushes a projected group into a layer that holds the visible part of its plane, at the projection's scale. The layer
// starts with the group's backdrop, which reads what lies beneath the plane through the projection. Returns false if
// the group draws nothing, where prDrawProjectionPlace places nothing.
bool pushProjectedGroup(FragmentWalk& w, FragmentGroupFrame& frame, PrIRect visible) {
    const PrDrawGroup& g = *frame.group;
    const PrDrawTransform& x = w.transforms.last();
    if (prIRectIsEmpty(visible) || !prDrawProjectionPlace(g.projection, x.affine, g.bounds, prRectFromIRect(visible),
            float(kFragmentListTextureMaxSize), &frame.projection))
        return false;
    float scale = frame.projection.scale;
    frame.toLocal = prAffine2Scale(PrVec2{scale, scale});
    PrIRect box = prIRectRoundOut(prAffine2MapRect(frame.toLocal, frame.projection.area));
    if (prIRectIsEmpty(box))
        return false;
    frame.local = true;
    frame.projected = true;
    frame.toDevice = frame.projection.layerToTarget;
    frame.transform = prDrawTransformFromAffine2(frame.toLocal);
    frame.beneath = frame.under;
    frame.under = 0;
    uint32_t backdrop = 0;
    if ((g.backdrop != nullptr || g.filter != nullptr) && frame.beneath != 0) {
        PrDrawLayerCause reader = g.backdrop != nullptr ? PrDrawLayerCause_Backdrop : PrDrawLayerCause_Filter;
        uint32_t under = resampledUnder(w, frame.beneath, frame.toDevice, box, reader);
        frame.under = fragmentLayerIndex(w, under) + 1;
        if (g.backdrop != nullptr)
            backdrop = fragmentRunFilter(w, g.backdrop, under, under, box, frame.transform, PrDrawLayerCause_Backdrop, box);
    }
    fragmentEnterLayer(w, box, PrDrawLayerCause_Projection, false);
    w.tracks.last() = true;
    frame.layer = w.layers.last();
    w.groups.push(frame);
    w.knockouts.last() = g.knockout;
    w.transforms.push(frame.transform);
    if (backdrop != 0) {
        float color[4];
        FragmentPaint r = fragmentLayerPaint(w, 1, color);
        fragmentCompositeLayer(w, backdrop, box, r, color);
    }
    return true;
}

// Pushes a group whose contents draw nothing that shows. Its contents draw into nothing.
void pushHiddenGroup(FragmentWalk& w, FragmentGroupFrame frame) {
    FragmentWalkClip nothing = fragmentClipOf(w);
    nothing.box = PrIRect{0, 0, 0, 0};
    w.clips.push(nothing);
    w.opacities.push(0);
    frame.hidden = true;
    w.groups.push(frame);
}

// Returns the innermost group that draws into a layer of the host's, or null.
FragmentGroupFrame* PR_NULLABLE hostGroupOf(FragmentWalk& w) {
    for (uint32_t i = w.groups.count; i-- > 0;) {
        if (w.groups.data[i].host)
            return &w.groups.data[i];
    }
    return nullptr;
}

// Pushes a group that draws into the host's texture, which keeps what it held. The group's bounds map onto the
// texture's texels, and its contents draw there in that space. Returns false if the group covers nothing.
bool pushHostGroup(FragmentWalk& w, FragmentGroupFrame& frame) {
    const PrDrawGroup& g = *frame.group;
    const PrDrawGroupLayer& layer = *g.layer;
    PrAffine2 inverse{};
    float width = prRectWidth(g.bounds);
    float height = prRectHeight(g.bounds);
    if (layer.extent.x == 0 || layer.extent.y == 0 || !(width > 0) || !(height > 0) ||
            !prAffine2Invert(w.transforms.last().affine, &inverse))
        return false;
    // The group's space to the texture's texels.
    float sx = float(layer.extent.x) / width;
    float sy = float(layer.extent.y) / height;
    frame.toLocal = PrAffine2{sx, 0, 0, sy, -g.bounds.left * sx, -g.bounds.top * sy};
    PrMatrix3 deviceToUser = prMatrix3FromAffine2(inverse);
    PrMatrix3 userToLocal = prMatrix3FromAffine2(frame.toLocal);
    PrMatrix3 deviceToLocal = prMatrix3Concat(&deviceToUser, &userToLocal);
    if (!prMatrix3Invert(&deviceToLocal, &frame.toDevice))
        return false;
    frame.local = true;
    frame.host = true;
    frame.drawn = drawSharedClaimLayer(layer);
    if (frame.drawn < layer.revision)
        w.b->claims.push(FragmentClaim{layer.drawn, frame.drawn, layer.revision});
    frame.transform = prDrawTransformFromAffine2(frame.toLocal);
    frame.under = 0;
    w.b->hostTextures.push(layer.texture);
    uint32_t texture = ++w.f->nextTexture;
    uint32_t index = w.b->layers.count + 1;
    w.f->layerIndex.insert(texture, w.b->layers.count);
    PrIRect box{0, 0, int32_t(layer.extent.x), int32_t(layer.extent.y)};
    w.b->layers.push(FragmentLayer{
        .texture = texture,
        .extent = layer.extent,
        .cause = PrDrawLayerCause_HostLayer,
        .precise = w.extended,
        .exact = true,
        .hostTexture = w.b->hostTextures.count,
    });
    w.layers.push(index);
    w.knockouts.push(g.knockout);
    w.tracks.push(false);
    w.drawn.push(PrIRect{0, 0, 0, 0});
    // The texture keeps what it held: its pass loads it.
    w.passes.push(fragmentAddPass(w, FragmentPass{.layer = index}));
    w.snapshotCopy = 0;
    w.clips.push(fragmentClipOfBox(w, box));
    w.opacities.push(1);
    frame.layer = index;
    w.groups.push(frame);
    w.transforms.push(frame.transform);
    return true;
}

// Composites the host's texture of a group over the group's bounds, through the transform in force where the group was
// pushed, sampled as its layer says.
void popHostGroup(FragmentWalk& w, const FragmentGroupFrame& frame, uint32_t texture) {
    const PrDrawGroup& g = *frame.group;
    PrDrawComposite composite = w.composite;
    PrDrawBlendMode blendMode = w.blendMode;
    w.composite = frame.composite;
    w.blendMode = frame.blendMode;
    float color[4];
    FragmentPaint r = fragmentLayerPaint(w, prF32Clamp(g.opacity, 0, 1) * fragmentOpacityOf(w), color);
    PrMatrix3 deviceToLocal{};
    if (prMatrix3Invert(&frame.toDevice, &deviceToLocal)) {
        // The bounds cover the texture whole, so its edge texels extend to the edges instead of fading.
        placeLayer(w, r, fragmentLayerOf(w, texture), deviceToLocal, PrDrawExtend_Pad);
        r.sampling = g.layer->sampling;
        FragmentInk ink = fragmentInkOf(w, r, color);
        if (prDrawCompositeIsUnbounded(frame.composite)) {
            fragmentDrawSolid(w, fragmentClipOf(w).box, ink);
        } else {
            prPathClear(w.f->region);
            prPathAddRect(w.f->region, g.bounds);
            fragmentFillPath(w, w.f->region, PrPathFillRule_NonZero, true, ink);
        }
    }
    w.composite = composite;
    w.blendMode = blendMode;
}

// Pushes the group that `push` opens, whose contents and pop lie in the `count` commands from `push`, which draws as
// prDrawGroupDrawing says for the surface and the clips in force. A group that draws into a layer draws its contents
// over the area that they may cover, clipped only by that area. With a filter, the area reaches as far as the filter
// may move what it reads. With a backdrop, the layer starts with what lies beneath it, filtered and clipped in the same
// way as the group. The layer composites when the group pops. A group with an effect that needs no layer draws its
// contents straight onto the current surface, within the box that its layer would cover.
void pushGroup(FragmentWalk& w, const PrDrawCommand& c, const PrDrawCommand* push, uint32_t count) {
    const PrDrawGroup& g = *c.group;
    FragmentGroupFrame frame{};
    frame.composite = c.composite;
    frame.blendMode = c.blendMode;
    frame.group = &g;
    frame.transform = w.transforms.last();
    frame.under = w.layers.last();
    if (!prDrawGroupHasEffect(&g)) {
        // Contents of a revision that the host's texture already holds have been drawn into it, and contents past the
        // layer's revision are not claimed.
        if (FragmentGroupFrame* host = g.revision != 0 ? hostGroupOf(w) : nullptr) {
            if (g.revision <= host->drawn || g.revision > host->group->layer->revision) {
                pushHiddenGroup(w, frame);
                return;
            }
        }
        w.groups.push(frame);
        w.opacities.push(fragmentOpacityOf(w));
        return;
    }
    // The clips cover pixels of the box in part where they hold shapes or a mask, or where the edges of their rectangle
    // cut its pixels.
    const FragmentWalkClip& enclosing = fragmentClipOf(w);
    PrIRect into = fragmentTargetBox(w);
    PrIRect layerBox = groupBox(w, g, prIRectIntersect(enclosing.box, into));
    PrDrawGroupSurface surface{
        .knockout = w.knockouts.last(),
        .clippedInPart = !enclosing.whole &&
            (enclosing.count != 0 || enclosing.mask != 0 || prDrawClipRectCoversInPart(enclosing.rect, layerBox)),
    };
    PrDrawGroupDrawing drawing = prDrawGroupDrawing(push, count, surface);
    if (drawing != PrDrawGroupDrawing_Layer) {
        PrIRect box = layerBox;
        if (prIRectIsEmpty(box)) {
            pushHiddenGroup(w, frame);
            return;
        }
        FragmentWalkClip clip = fragmentClipOf(w);
        clip.record = 0;
        clip.whole = clip.whole && box.left <= into.left && box.top <= into.top && box.right >= into.right &&
            box.bottom >= into.bottom;
        clip.rect = prRectIntersect(clip.rect, prRectFromIRect(box));
        clip.box = prIRectIntersect(clip.box, box);
        w.clips.push(clip);
        float opacity = drawing == PrDrawGroupDrawing_Faded ? prF32Clamp(g.opacity, 0, 1) : 1;
        w.opacities.push(fragmentOpacityOf(w) * opacity);
        w.groups.push(frame);
        return;
    }
    if (g.layer != nullptr) {
        if (!pushHostGroup(w, frame))
            pushHiddenGroup(w, frame);
        return;
    }
    PrIRect visible = prIRectIntersect(fragmentClipOf(w).box, fragmentTargetBox(w));
    if (g.projection != nullptr) {
        if (!pushProjectedGroup(w, frame, visible))
            pushHiddenGroup(w, frame);
        return;
    }
    const PrDrawTransform& x = w.transforms.last();
    bool turned = !(x.affine.b == 0 && x.affine.c == 0);
    // A filter that reaches too far draws the group at a lower resolution, in its own space.
    bool filters = g.filter != nullptr || g.backdrop != nullptr;
    float resolution = 1;
    if (filters) {
        int32_t reach = g.filter != nullptr ? fragmentFilterReach(g.filter, x) : 0;
        if (g.backdrop != nullptr) {
            int32_t backdropReach = fragmentFilterReach(g.backdrop, x);
            reach = backdropReach > reach ? backdropReach : reach;
        }
        resolution = prDrawLayerResolution(float(reach));
    }
    if (filters && (turned || resolution < 1) && pushLocalGroup(w, c, frame, visible, resolution))
        return;
    // The layer covers what shows of the group's result, and as far past it as the filter reads.
    PrIRect box = visible;
    if (g.filter != nullptr && !prIRectIsEmpty(box))
        box = prIRectOutset(box, fragmentFilterReach(g.filter, w.transforms.last()));
    PrRect result{};
    if (prDrawGroupResultArea(&g, &result))
        box = prIRectIntersect(box, fragmentDeviceBox(w, result));
    if (prIRectIsEmpty(box)) {
        pushHiddenGroup(w, frame);
        return;
    }
    frame.beneath = frame.under;
    frame.toDevice = prMatrix3FromAffine2(prAffine2Identity());
    uint32_t backdrop = 0;
    FragmentWalkClip outer = fragmentClipOf(w);
    if (g.backdrop != nullptr && frame.under != 0) {
        uint32_t under = underOf(w, frame, box, PrDrawLayerCause_Backdrop);
        backdrop = fragmentRunFilter(w, g.backdrop, under, under, box, w.transforms.last(), PrDrawLayerCause_Backdrop,
            prIRectIntersect(outer.box, box));
    }
    fragmentEnterLayer(w, box, groupCause(g), false);
    frame.layer = w.layers.last();
    w.groups.push(frame);
    w.knockouts.last() = g.knockout;
    if (backdrop != 0) {
        outer.box = prIRectIntersect(outer.box, box);
        w.clips.push(outer);
        float color[4];
        FragmentPaint r = fragmentLayerPaint(w, 1, color);
        fragmentCompositeLayer(w, backdrop, box, r, color);
        w.clips.pop();
    }
}

// Returns how a paint reads the layer of a group's mask (FragmentMaskFlags).
FragmentMaskFlags maskFlagsOf(const PrDrawMask& mask) {
    FragmentMaskFlags flags = FragmentMask_Luminance;
    if (mask.mode == PrDrawMaskMode_Alpha)
        flags = FragmentMask_Alpha;
    else if (mask.space == PrColorSpace_SrgbLinear)
        flags = FragmentMask_LinearLuminance;
    if (mask.invert)
        flags |= FragmentMaskFlag_Invert;
    return flags;
}

// Draws a group's mask into its own layer over the box, and returns the layer's texture. The mask is its brush times
// its color, filling the area of the group's result (prDrawGroupResultArea), or the box.
uint32_t drawGroupMask(FragmentWalk& w, const FragmentGroupFrame& frame, PrIRect box) {
    // The mask is read only over the layer, so a list's mask renders no more of its area than the layer covers.
    PrDrawMask mask = prDrawMaskWithin(frame.group->mask, frame.transform.affine, box);
    uint32_t texture = fragmentEnterLayer(w, box, PrDrawLayerCause_Mask, false);
    w.transforms.push(frame.transform);
    PrRect area{};
    PrAffine2 fromDevice{};
    if (!prDrawGroupResultArea(frame.group, &area) && prAffine2Invert(frame.transform.affine, &fromDevice))
        area = prAffine2MapRect(fromDevice, PrRect{
            float(box.left), float(box.top), float(box.right),
            float(box.bottom),
        });
    if (!prRectIsEmpty(area)) {
        PrDrawCommand fill{};
        fill.kind = PrDrawCommandKind_Rect;
        fill.antialias = true;
        fill.color = PrColor{1, 1, 1, mask.brush.opacity};
        fill.brush = &mask.brush;
        fill.rect = area;
        fragmentDrawShape(w, fill);
    }
    w.transforms.pop();
    fragmentLeaveLayer(w);
    return texture;
}

// Composites a projected group's layer over `box` where the part of its plane within `drawn` lands, through the record,
// whose compositing is set, times the color. Each target pixel samples the layer at its point of the plane, from the
// mip level that its footprint selects.
void compositeProjected(FragmentWalk& w, const FragmentGroupFrame& frame, uint32_t texture, PrIRect box, PrIRect drawn,
        FragmentPaint& r, const float color[4]) {
    fragmentMipmapLayer(w, texture);
    // The quad cuts the layer's edges, so the samples extend the edge texels instead of fading them.
    placeLayer(w, r, fragmentLayerOf(w, texture), frame.projection.targetToLayer, PrDrawExtend_Pad);
    r.sampling = PrDrawSampling_Mipmap;
    r.tile = prRectFromIRect(box);
    FragmentInk ink = fragmentInkOf(w, r, color);
    if (prDrawCompositeIsUnbounded(frame.composite)) {
        fragmentDrawSolid(w, fragmentClipOf(w).box, ink);
        return;
    }
    PrRect plane = prRectIntersect(prAffine2MapRect(frame.toLocal, frame.projection.area), prRectFromIRect(drawn));
    prPathPolylineClear(&w.f->landed);
    if (prRectIsEmpty(plane))
        return;
    prDrawProjectionQuad(&frame.projection, plane, &w.f->landed);
    fragmentFillDevice(w, w.f->landed, PrPathFillRule_NonZero, true, ink);
}

// Filters and masks a group's layer in its own space, then composites it through the rest of its transform.
void popLocalGroup(FragmentWalk& w, const FragmentGroupFrame& frame, uint32_t texture, PrIRect box, PrIRect drawn) {
    const PrDrawGroup& g = *frame.group;
    uint32_t result = texture;
    if (g.filter != nullptr) {
        uint32_t under = frame.under != 0 ? w.b->layers.data[frame.under - 1].texture : 0;
        result = fragmentRunFilter(w, g.filter, texture, under, box, frame.transform, PrDrawLayerCause_Filter, box);
        drawn = box;
    }
    if (g.mask != nullptr) {
        uint32_t mask = drawGroupMask(w, frame, box);
        uint32_t masked = fragmentEnterLayer(w, box, PrDrawLayerCause_Mask, false);
        float color[4];
        FragmentPaint r = fragmentLayerPaint(w, 1, color);
        r.groupMask = maskFlagsOf(*g.mask);
        r.groupMaskTexture = fragmentTableOf(w, mask);
        fragmentCompositeLayer(w, result, box, r, color);
        fragmentLeaveLayer(w);
        result = masked;
    }
    // Composites through the parent's clips, with the group's operator and blend mode, over the layer's area on the
    // device.
    PrDrawComposite composite = w.composite;
    PrDrawBlendMode blendMode = w.blendMode;
    w.composite = frame.composite;
    w.blendMode = frame.blendMode;
    float color[4];
    FragmentPaint r = fragmentLayerPaint(w, prF32Clamp(g.opacity, 0, 1) * fragmentOpacityOf(w), color);
    PrMatrix3 deviceToLocal{};
    if (frame.projected) {
        compositeProjected(w, frame, result, box, drawn, r, color);
    } else if (prMatrix3Invert(&frame.toDevice, &deviceToLocal)) {
        placeLayer(w, r, fragmentLayerOf(w, result), deviceToLocal);
        FragmentInk ink = fragmentInkOf(w, r, color);
        if (prDrawCompositeIsUnbounded(frame.composite)) {
            fragmentDrawSolid(w, fragmentClipOf(w).box, ink);
        } else {
            // The layer's area in the group's space, under the transform in force where the group was pushed.
            float inverse = 1 / frame.toLocal.a;
            prPathClear(w.f->region);
            prPathAddRect(w.f->region, PrRect{float(box.left) * inverse, float(box.top) * inverse,
                float(box.right) * inverse, float(box.bottom) * inverse});
            fragmentFillPath(w, w.f->region, PrPathFillRule_NonZero, true, ink);
        }
    }
    w.composite = composite;
    w.blendMode = blendMode;
}

} // namespace

void fragmentPushGroup(FragmentWalk& w, const PrDrawCommand& c, const PrDrawCommand* push, uint32_t count) {
    pushGroup(w, c, push, count);
}

void fragmentPopGroup(FragmentWalk& w) {
    FragmentGroupFrame frame = w.groups.data[--w.groups.count];
    if (frame.layer == 0) {
        w.opacities.pop();
        if (prDrawGroupHasEffect(frame.group) || frame.hidden)
            w.clips.pop();
        return;
    }
    const FragmentLayer layer = w.b->layers.data[frame.layer - 1];
    PrIRect box = prIRectAt(layer.origin, layer.extent);
    if (frame.local)
        w.transforms.pop();
    PrIRect drawn = fragmentLeaveLayer(w);
    if (frame.host) {
        popHostGroup(w, frame, layer.texture);
        return;
    }
    if (frame.local) {
        popLocalGroup(w, frame, layer.texture, box, drawn);
        return;
    }
    const PrDrawGroup& g = *frame.group;
    uint32_t result = layer.texture;
    FragmentFilterFold fold{};
    if (g.filter != nullptr) {
        // Only a filter that reads the backdrop reads what the group draws over.
        uint32_t under = prDrawFilterReadsBackdrop(g.filter) ? underOf(w, frame, box, PrDrawLayerCause_Filter) : 0;
        // The result composites through the clip in force, as the group's layer does. A last node that transforms color
        // applies as the result composites, over its region, unless the operator changes what lies outside it.
        bool bounded = !prDrawCompositeIsUnbounded(frame.composite);
        result = fragmentRunFilter(w, g.filter, layer.texture, under, box, frame.transform, PrDrawLayerCause_Filter,
            prIRectIntersect(fragmentClipOf(w).box, box), bounded ? &fold : nullptr);
    }
    uint32_t mask = g.mask != nullptr ? drawGroupMask(w, frame, box) : 0;
    // Composites through the parent's clips, with the group's operator and blend mode. An operator that changes what
    // lies outside the contents covers the whole clip.
    PrDrawComposite composite = w.composite;
    PrDrawBlendMode blendMode = w.blendMode;
    w.composite = frame.composite;
    w.blendMode = frame.blendMode;
    float color[4];
    FragmentPaint r = fragmentLayerPaint(w, prF32Clamp(g.opacity, 0, 1) * fragmentOpacityOf(w), color);
    r.groupMask = g.mask != nullptr ? maskFlagsOf(*g.mask) : FragmentMaskFlags(FragmentMask_None);
    r.groupMaskTexture = fragmentTableOf(w, mask);
    PrIRect area = prDrawCompositeIsUnbounded(frame.composite) ? fragmentClipOf(w).box : box;
    if (fold.folded) {
        area = fold.region;
        // A matrix that only scales alpha is an opacity, which the color carries.
        bool opacity = true;
        for (uint32_t row = 0; row < 4; ++row) {
            for (uint32_t c = 0; c < 5; ++c)
                opacity = opacity && (row == c ? (row == 3 || fold.matrix.m[row][c] == 1) : fold.matrix.m[row][c] == 0);
        }
        // The filter clamps alpha, which a factor within [0, 1] keeps within range.
        float alpha = fold.matrix.m[3][3];
        if (opacity && alpha >= 0 && alpha <= 1) {
            for (float& channel : color)
                channel *= alpha;
        } else {
            r.matrix = w.b->filterData.count + 1;
            w.b->filterData.append(&fold.matrix.m[0][0], 20);
        }
    }
    if (!prIRectIsEmpty(area))
        fragmentCompositeLayer(w, result, area, r, color);
    w.composite = composite;
    w.blendMode = blendMode;
}

} // namespace pr_impl

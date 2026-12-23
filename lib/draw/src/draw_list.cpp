// Draw lists: recorded commands that a backend renders.

#include "pr/draw_list.h"
#include "draw/src/draw_list.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/bitset.h"
#include "pr/draw_commands.h"
#include "pr/draw_filter.h"
#include "pr/draw_glyph.h"
#include "pr/draw_lower.h"
#include "pr/draw_projection.h"
#include "pr/float.h"
#include "pr/float16.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/vec.h"

#include "draw/src/identity.h"

namespace pr_impl {

namespace {

constexpr PrRect kUnbounded{-kPrF32Infinity, -kPrF32Infinity, kPrF32Infinity, kPrF32Infinity};

// Empties the recording. Releases its references and keeps the storage of its arrays.
void clearRecording(DrawRecording& r) {
    for (uint32_t i = 0; i < r.paths.count; ++i)
        prPathDestroy(r.paths.data[i]);
    for (uint32_t i = 0; i < r.fonts.count; ++i)
        prFontRelease(r.fonts.data[i]);
    for (uint32_t i = 0; i < r.lists.count; ++i)
        drawListRelease(r.lists.data[i]);
    for (uint32_t i = 0; i < r.filters.count; ++i)
        prDrawFilterRelease(r.filters.data[i]);
    for (uint32_t i = 0; i < r.textures.count; ++i)
        prTextureRelease(r.textures.data[i]);
    for (uint32_t i = 0; i < r.held.count; ++i)
        r.held.data[i].release(r.held.data[i].context);
    for (uint32_t i = 0; i < r.awaited.count; ++i)
        prTextureSourceRelease(r.awaited.data[i].source);
    r.commands.clear();
    r.side.clear();
    r.paths.clear();
    r.fonts.clear();
    r.lists.clear();
    r.filters.clear();
    r.textures.clear();
    r.held.clear();
    r.awaited.clear();
    r.unsettled = false;
}

void resetRecording(DrawRecording& r) {
    clearRecording(r);
    r.commands.reset();
    r.side.reset();
    r.paths.reset();
    r.fonts.reset();
    r.lists.reset();
    r.filters.reset();
    r.textures.reset();
    r.held.reset();
    r.awaited.reset();
}

const PrPath* holdPath(DrawRecording& r, const PrPath* path) {
    PrPath* clone = prPathClone(path);
    r.paths.push(clone);
    return clone;
}

void holdFont(DrawRecording& r, const PrFont* font) {
    prFontRetain(font);
    r.fonts.push(font);
}

PrRect recordingBounds(const DrawRecording& r);

// Takes a reference to another list, which is frozen.
void holdList(DrawRecording& r, const PrDrawList* list) {
    PR_ASSERT(list->frozen);
    drawListRetain(list);
    r.lists.push(list);
    r.unsettled = r.unsettled || !list->settled;
    // What the other list awaits, this one awaits too. The other list is frozen, so its asks are final.
    const RawArray<PrDrawAwaited>& awaited = list->recording.awaited;
    for (uint32_t i = 0; i < awaited.count; ++i) {
        prTextureSourceRetain(awaited.data[i].source);
        r.awaited.push(awaited.data[i]);
    }
}

void holdFilter(DrawRecording& r, const PrDrawFilter* filter) {
    prDrawFilterRetain(filter);
    r.filters.push(filter);
    r.unsettled = r.unsettled || !prDrawFilterIsSettled(filter);
}

// Takes a reference to the list of a List source, or to the texture of a Texture source, and notes whether the texture
// animates, which keeps the list from being settled.
void holdSource(DrawRecording& r, const PrDrawSource& source) {
    if (source.kind == PrDrawSourceKind_List && source.list != nullptr) {
        holdList(r, source.list);
    } else if (source.kind == PrDrawSourceKind_Texture && source.texture != nullptr) {
        prTextureRetain(source.texture);
        r.textures.push(source.texture);
        r.unsettled = r.unsettled || (prTextureFlags(source.texture) & PrTextureFlag_Animates) != 0;
    }
}

// Copies the brush's stops into side storage and takes a reference to its image or list.
void holdBrush(DrawRecording& r, PrDrawBrush& brush) {
    for (uint32_t i = 0; brush.stops != nullptr && i < brush.stopCount; ++i)
        PR_ASSERT(brush.stops[i].hint >= 0 && brush.stops[i].hint < 1);
    if (brush.stops != nullptr && brush.stopCount != 0)
        brush.stops = r.side.copy(brush.stops, brush.stopCount);
    else
        brush.stopCount = 0;
    if (brush.kind == PrDrawBrushKind_Image)
        holdSource(r, brush.image.source);
}

const PrDrawBrush* copyBrush(DrawRecording& r, const PrDrawBrush* brush) {
    PrDrawBrush* copy = r.side.copy(brush, 1);
    holdBrush(r, *copy);
    return copy;
}

// Returns true if two brushes have the same fields and the same stops. A brush has no padding, so its bytes compare.
bool brushesEqual(const PrDrawBrush& a, const PrDrawBrush& b) {
    uint32_t count = a.stops != nullptr ? a.stopCount : 0;
    if (count != (b.stops != nullptr ? b.stopCount : 0))
        return false;
    PrDrawBrush bWithStops = b;
    bWithStops.stops = a.stops;
    bWithStops.stopCount = a.stopCount;
    return prMemEquals(&a, &bWithStops, sizeof(PrDrawBrush)) &&
        (count == 0 || prMemEquals(a.stops, b.stops, sizeof(PrDrawColorStop) * count));
}

// Drops the brush's source if it is the list that the brush is recorded into. Such a list would draw itself forever.
void withoutSelf(const DrawList* list, PrDrawBrush& brush) {
    if (brush.kind == PrDrawBrushKind_Image && brush.image.source.kind == PrDrawSourceKind_List &&
            brush.image.source.list == list)
        brush.image.source.list = nullptr;
}

// Returns true if a brush paints anything: a gradient with stops, or an image brush with a valid source.
bool brushPaints(const PrDrawBrush* brush) {
    if (brush->kind == PrDrawBrushKind_Image)
        return prDrawSourceIsValid(brush->image.source);
    return brush->stops != nullptr && brush->stopCount != 0;
}

// Returns true if two strokes have the same shape, measure, alignment and mapping.
bool strokesEqual(const PrDrawStroke& a, const PrDrawStroke& b) {
    const PrPathStroke& x = a.shape;
    const PrPathStroke& y = b.shape;
    uint32_t dashes = x.dashes != nullptr ? x.dashCount : 0;
    uint32_t profile = x.profile != nullptr ? x.profileCount : 0;
    return a.align == b.align && a.mapping == b.mapping && x.width == y.width &&
        x.miterLimit == y.miterLimit && x.dashOffset == y.dashOffset && x.join == y.join &&
        x.startCap == y.startCap && x.endCap == y.endCap && x.dashCap == y.dashCap &&
        x.zeroLengthDirection.x == y.zeroLengthDirection.x && x.zeroLengthDirection.y == y.zeroLengthDirection.y &&
        dashes == (y.dashes != nullptr ? y.dashCount : 0) && profile == (y.profile != nullptr ? y.profileCount : 0) &&
        (dashes == 0 || prMemEquals(x.dashes, y.dashes, sizeof(float) * dashes)) &&
        (profile == 0 || prMemEquals(x.profile, y.profile, sizeof(PrPathWidthPoint) * profile));
}

const PrDrawStroke* copyStroke(DrawRecording& r, const PrDrawStroke* stroke) {
    PrDrawStroke* copy = r.side.copy(stroke, 1);
    PrPathStroke& shape = copy->shape;
    if (shape.dashes != nullptr && shape.dashCount != 0) {
        shape.dashes = r.side.copy(shape.dashes, shape.dashCount);
    } else {
        shape.dashes = nullptr;
        shape.dashCount = 0;
    }
    if (shape.profile != nullptr && shape.profileCount != 0) {
        shape.profile = r.side.copy(shape.profile, shape.profileCount);
    } else {
        shape.profile = nullptr;
        shape.profileCount = 0;
    }
    return copy;
}

// Every change to a list gives it a new id.
void changed(DrawList* list) {
    PR_ASSERT(!list->frozen);
    list->id = 0;
}

PrDrawCommand* add(DrawList* list, PrDrawCommandKind kind, PrDrawEdges edges) {
    changed(list);
    DrawRecording& r = list->recording;
    PrDrawCommand* command = &r.commands.emplace();
    prMemZero(command, sizeof(PrDrawCommand));
    command->kind = kind;
    command->antialias = edges != PrDrawEdges_Aliased;
    command->snap = edges == PrDrawEdges_Snapped ? PrDrawSnapFlag_X | PrDrawSnapFlag_Y : 0;
    return command;
}

// Returns the list's copy of `brush`: the last copy if the brush equals it, and otherwise a new copy.
const PrDrawBrush* recordBrush(DrawList* list, const PrDrawBrush& brush) {
    if (list->lastBrush == nullptr || !brushesEqual(*list->lastBrush, brush))
        list->lastBrush = copyBrush(list->recording, &brush);
    return list->lastBrush;
}

// Returns the list's copy of `stroke`: the last copy if the stroke equals it, and otherwise a new copy.
const PrDrawStroke* recordStroke(DrawList* list, const PrDrawStroke& stroke) {
    if (list->lastStroke == nullptr || !strokesEqual(*list->lastStroke, stroke))
        list->lastStroke = copyStroke(list->recording, &stroke);
    return list->lastStroke;
}

// Adds a painting command in `paint`, or returns null if the command cannot paint: its color has no alpha, or its brush
// paints nothing. The command's color is the paint's color, or white at the brush's opacity.
PrDrawCommand* PR_NULLABLE addPainting(DrawList* list, PrDrawCommandKind kind, const PrDrawPaint& paint) {
    PrColor16 color = paint.color;
    PrDrawBrush brush;
    if (paint.brush != nullptr) {
        brush = *paint.brush;
        withoutSelf(list, brush);
        if (!brushPaints(&brush))
            return nullptr;
        color = PR_COLOR16(1, 1, 1, brush.opacity);
    }
    if (!(prFloat16ToFloat(color.a) > 0))
        return nullptr;
    PrDrawCommand* command = add(list, kind, paint.edges);
    command->composite = paint.composite;
    command->blendMode = paint.blendMode;
    command->color = color;
    if (paint.brush != nullptr)
        command->brush = recordBrush(list, brush);
    return command;
}

// Adds a shape in `paint` if it can paint, or returns null. A fill needs area, and a stroke needs a width above zero.
PrDrawCommand* PR_NULLABLE addShape(DrawList* list, PrDrawCommandKind kind, bool hasArea, const PrDrawPaint& paint) {
    if (paint.stroke == nullptr ? !hasArea : !(paint.stroke->shape.width > 0))
        return nullptr;
    PrDrawCommand* command = addPainting(list, kind, paint);
    if (command != nullptr && paint.stroke != nullptr)
        command->stroke = recordStroke(list, *paint.stroke);
    return command;
}

PrDrawCommand* push(DrawList* list, PrDrawCommandKind kind, PrDrawCommandKind group, PrDrawEdges edges) {
    list->open.push(group);
    return add(list, kind, edges);
}

// Closes the most recent open push, which is of the kind `push`. A pop that closes no such push records nothing.
void pop(DrawList* list, PrDrawCommandKind push, PrDrawCommandKind kind) {
    PR_ASSERT(list->open.count != 0 && list->open.last() == push);
    if (list->open.count == 0 || list->open.last() != push)
        return;
    list->open.pop();
    add(list, kind, PrDrawEdges_Antialiased);
}

// ---------------------------------------------------------------------------------------------------------------------
// Bounds

PrRect outset(PrRect r, float by) {
    return PrRect{r.left - by, r.top - by, r.right + by, r.bottom + by};
}

bool unbounded(PrRect r) {
    const float infinity = kPrF32Infinity;
    return r.left == -infinity || r.top == -infinity || r.right == infinity || r.bottom == infinity;
}

PrRect mapBounds(PrAffine2 t, PrRect r) {
    if (prRectIsEmpty(r) || unbounded(r))
        return r;
    if (!prF32IsFinite(t.a))
        return kUnbounded;
    return prAffine2MapRect(t, r);
}

// Returns how far a stroke may extend past its geometry, in the stroke's space.
float strokeReach(const PrDrawStroke* stroke) {
    return prDrawStrokeReach(stroke) * stroke->shape.width;
}

// Returns the area that a glyph run may cover: each glyph's outline and its cell, which color layers may reach. Returns
// the box of `r` mapped through `t`. A transform that only scales and moves maps a box to a box.
PrRect mappedBox(PrAffine2 t, PrRect r) {
    if (t.b != 0 || t.c != 0)
        return prAffine2MapRect(t, r);
    float x0 = r.left * t.a + t.e;
    float x1 = r.right * t.a + t.e;
    float y0 = r.top * t.d + t.f;
    float y1 = r.bottom * t.d + t.f;
    return PrRect{prF32Min(x0, x1), prF32Min(y0, y1), prF32Max(x0, x1), prF32Max(y0, y1)};
}

PrRect glyphRunBounds(const PrFontGlyphRun* run) {
    PrFontMetrics metrics = prFontMetrics(run->font);
    // Glyphs without transforms of their own share the first glyph's transform, moved to each glyph's position.
    bool shared = run->transforms == nullptr && run->glyphCount != 0;
    PrAffine2 base = shared ? prDrawGlyphTransform(run, 0) : prAffine2Identity();
    PrRect bounds{0, 0, 0, 0};
    for (uint32_t i = 0; i < run->glyphCount; ++i) {
        const PrFontGlyph& g = run->glyphs[i];
        float advance = prFontGlyphAdvance(run->font, g.id, 0);
        PrRect cell{0, -metrics.ascent, advance, metrics.descent};
        PrRect glyph = prRectUnion(cell, prFontGlyphBounds(run->font, g.id));
        PrAffine2 t = base;
        if (shared) {
            t.e = g.position.x;
            t.f = g.position.y;
        } else {
            t = prDrawGlyphTransform(run, i);
        }
        bounds = prRectUnion(bounds, mappedBox(t, glyph));
    }
    return bounds;
}

// Returns the bounds of commands as they play, using the transforms and clips that they push. The commands close every
// scope that they open.
PrRect commandsBounds(const PrDrawCommand* commands, uint32_t count) {
    RawArray<PrDAffine2> transforms;
    RawArray<PrRect> clips;
    transforms.push(prDAffine2Identity());
    clips.push(kUnbounded);
    PrRect bounds{0, 0, 0, 0};
    for (uint32_t i = 0; i < count; ++i) {
        const PrDrawCommand& c = commands[i];
        // Transforms compose in doubles, and map bounds in floats.
        PrAffine2 t = prAffine2FromDAffine2(transforms.last());
        PrRect clip = clips.last();
        PrRect local{0, 0, 0, 0};
        float device = 0;
        bool painting = true;
        switch (c.kind) {
            case PrDrawCommandKind_Clear:
                local = kUnbounded;
                break;
            case PrDrawCommandKind_WritePixels: {
                // Placed in target pixels, regardless of the transforms and clips.
                PrIRect box = prIRectAt(c.writePixels.origin, prDrawSourceTexels(c.writePixels.source));
                bounds = prRectUnion(bounds, prRectFromIRect(box));
                painting = false;
                break;
            }
            case PrDrawCommandKind_Border:
                local = c.border->shape.rect;
                break;
            case PrDrawCommandKind_DropShadow: {
                const PrDrawShadow* s = c.shadow;
                const PrRect& rect = s->shape.rect;
                PrRect caster = PrRect{
                    rect.left + s->offset.x, rect.top + s->offset.y, rect.right + s->offset.x,
                    rect.bottom + s->offset.y,
                };
                float reach = prF32Max(s->spread, 0) + prDrawBlurReach(s->sigma);
                if (s->nonScaling) {
                    local = rect;
                    device = reach + prF32Abs(s->offset.x) + prF32Abs(s->offset.y);
                } else {
                    local = outset(prRectUnion(caster, rect), reach);
                }
                break;
            }
            case PrDrawCommandKind_InnerShadow:
                local = c.shadow->shape.rect;
                break;
            case PrDrawCommandKind_Decoration: {
                const PrDrawDecoration* d = c.decoration;
                float half = d->thickness * 2 + prF32Max(d->amplitude, 0);
                local = PrRect{d->origin.x, d->origin.y - half, d->origin.x + d->length, d->origin.y + half};
                break;
            }
            case PrDrawCommandKind_NineSlice:
                local = c.nineSlice.destination;
                break;
            case PrDrawCommandKind_Embed:
                // Pixels that the embedded list writes land in the target's space, wherever this list plays.
                if (prDrawListWritesPixels(c.embed.list)) {
                    local = kUnbounded;
                } else {
                    PrRect b = prDrawListBounds(c.embed.list);
                    float x = float(c.embed.offset.x);
                    float y = float(c.embed.offset.y);
                    local = PrRect{b.left + x, b.top + y, b.right + x, b.bottom + y};
                }
                break;
            case PrDrawCommandKind_Glyphs:
                local = glyphRunBounds(c.glyphs);
                if (c.stroke != nullptr)
                    local = outset(local, strokeReach(c.stroke));
                break;
            case PrDrawCommandKind_PushTransformAffine2:
                transforms.push(prDAffine2Concat(c.affine, transforms.last()));
                painting = false;
                break;
            case PrDrawCommandKind_PopTransform:
                transforms.pop();
                painting = false;
                break;
            case PrDrawCommandKind_PushClipRect:
                clips.push(prRectIntersect(clip, mapBounds(t, c.rect)));
                painting = false;
                break;
            case PrDrawCommandKind_PushClipCornerRect:
                clips.push(prRectIntersect(clip, mapBounds(t, c.cornerRect->rect)));
                painting = false;
                break;
            case PrDrawCommandKind_PushClipTargetRect:
                // The rect is in the target's pixels, which the commands' space need not be, so it cuts nothing here.
                clips.push(clip);
                painting = false;
                break;
            case PrDrawCommandKind_PushClipPath:
                clips.push(prRectIntersect(clip, mapBounds(t, prPathTightBounds(c.path))));
                painting = false;
                break;
            case PrDrawCommandKind_PushGroup: {
                const PrDrawGroup* g = c.group;
                if (g->projection != nullptr) {
                    // The contents are in the plane, and cover at most the plane's bounds, projected.
                    PrRect landed = prDrawProjectionBounds(g->projection, g->bounds);
                    if (!prRectIsEmpty(landed))
                        bounds = prRectUnion(bounds, prRectIntersect(clip, mapBounds(t, landed)));
                    i = prDrawCommandGroupEnd(commands, count, i);
                    painting = false;
                    break;
                }
                PrRect groupClip = clip;
                if (!prRectIsEmpty(g->bounds))
                    groupClip = prRectIntersect(clip, mapBounds(t, g->bounds));
                clips.push(groupClip);
                // These effects can draw where the contents do not: over the area of the group's result, or over the
                // clip if nothing bounds the result.
                if (g->filter != nullptr || g->backdrop != nullptr || g->layer != nullptr ||
                        prDrawCompositeIsUnbounded(g->composite)) {
                    PrRect area{};
                    if (prDrawGroupResultArea(g, &area))
                        bounds = prRectUnion(bounds, prRectIntersect(clip, mapBounds(t, outset(area, 1))));
                    else
                        bounds = prRectUnion(bounds, clip);
                }
                painting = false;
                break;
            }
            case PrDrawCommandKind_PopClip:
            case PrDrawCommandKind_PopGroup:
                clips.pop();
                painting = false;
                break;
            case PrDrawCommandKind_PushMark:
            case PrDrawCommandKind_PopMark:
                painting = false;
                break;
            default: {
                // Shapes.
                switch (c.kind) {
                    case PrDrawCommandKind_Rect:
                        local = c.rect;
                        break;
                    case PrDrawCommandKind_CornerRect:
                        local = c.cornerRect->rect;
                        break;
                    case PrDrawCommandKind_Ellipse: {
                        float radius = prF32Max(c.ellipse.radii.x, c.ellipse.radii.y);
                        local = PrRect{
                            c.ellipse.center.x - radius, c.ellipse.center.y - radius,
                            c.ellipse.center.x + radius, c.ellipse.center.y + radius,
                        };
                        break;
                    }
                    case PrDrawCommandKind_Sector: {
                        float radius = c.sector.outerRadius;
                        local = PrRect{
                            c.sector.center.x - radius, c.sector.center.y - radius,
                            c.sector.center.x + radius, c.sector.center.y + radius,
                        };
                        break;
                    }
                    case PrDrawCommandKind_Capsule: {
                        float radius = c.capsule.radius;
                        PrVec2 a = c.capsule.start;
                        PrVec2 b = c.capsule.end;
                        local = PrRect{
                            prF32Min(a.x, b.x) - radius, prF32Min(a.y, b.y) - radius,
                            prF32Max(a.x, b.x) + radius, prF32Max(a.y, b.y) + radius,
                        };
                        break;
                    }
                    case PrDrawCommandKind_Line:
                        local = PrRect{
                            prF32Min(c.line.start.x, c.line.end.x),
                            prF32Min(c.line.start.y, c.line.end.y),
                            prF32Max(c.line.start.x, c.line.end.x),
                            prF32Max(c.line.start.y, c.line.end.y),
                        };
                        break;
                    case PrDrawCommandKind_Polyline: {
                        const PrVec2* p = c.polyline->points;
                        local = PrRect{p[0].x, p[0].y, p[0].x, p[0].y};
                        for (uint32_t k = 1; k < c.polyline->pointCount; ++k) {
                            local.left = prF32Min(local.left, p[k].x);
                            local.top = prF32Min(local.top, p[k].y);
                            local.right = prF32Max(local.right, p[k].x);
                            local.bottom = prF32Max(local.bottom, p[k].y);
                        }
                        break;
                    }
                    case PrDrawCommandKind_Path:
                        local = prPathTightBounds(c.path);
                        break;
                    default:
                        break;
                }
                if (c.stroke != nullptr)
                    local = outset(local, strokeReach(c.stroke));
                break;
            }
        }
        if (!painting)
            continue;
        // An operator that changes what lies outside the shape covers the whole clip.
        if (c.kind != PrDrawCommandKind_Embed && prDrawCompositeIsUnbounded(c.composite))
            local = kUnbounded;
        PrRect mapped = mapBounds(t, local);
        if (device > 0 && !unbounded(mapped))
            mapped = outset(mapped, device);
        // A shape with no area still covers the area that its outline or antialiasing reaches.
        if (!unbounded(mapped))
            mapped = outset(mapped, 1);
        bounds = prRectUnion(bounds, prRectIntersect(mapped, clip));
    }
    transforms.reset();
    clips.reset();
    return bounds;
}

PrRect recordingBounds(const DrawRecording& r) {
    return commandsBounds(r.commands.data, r.commands.count);
}

// Returns true if any group among the commands, or in the lists that they play, reads what lies beneath it.
bool commandsReadBackdrop(const PrDrawCommand* commands, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const PrDrawCommand& c = commands[i];
        bool group = c.kind == PrDrawCommandKind_PushGroup;
        if (group && (c.group->backdrop != nullptr || prDrawFilterReadsBackdrop(c.group->filter)))
            return true;
        if (c.kind == PrDrawCommandKind_Embed && prDrawListReadsBackdrop(c.embed.list))
            return true;
    }
    return false;
}

// What commands read of the destination: whether they read it under any transform, and whether they have a Clear that
// is not opaque within a clip (prDrawListReadsDestination).
struct DestinationReads {
    bool always;
    bool unclamped;             // it reads a destination that does not clamp its channels, under any transform
    bool clearsInClips;
    bool clears;                // it has a Clear that is not opaque, within a clip or not
};

DestinationReads listDestinationReads(const PrDrawList* list);

DestinationReads commandsDestinationReads(const PrDrawCommand* commands, uint32_t count) {
    DestinationReads reads{};
    uint32_t clips = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const PrDrawCommand& c = commands[i];
        if (prDrawCompositeReadsDestination(c.composite, c.blendMode, true))
            reads.always = true;
        else if (prDrawCompositeReadsDestination(c.composite, c.blendMode, false))
            reads.unclamped = true;
        switch (c.kind) {
            case PrDrawCommandKind_PushClipRect:
            case PrDrawCommandKind_PushClipTargetRect:
            case PrDrawCommandKind_PushClipCornerRect:
            case PrDrawCommandKind_PushClipPath:
                ++clips;
                break;
            case PrDrawCommandKind_PopClip:
                clips = clips != 0 ? clips - 1 : 0;
                break;
            case PrDrawCommandKind_Clear:
                if (prFloat16ToFloat(c.color.a) < 1) {
                    reads.clears = true;
                    reads.clearsInClips = reads.clearsInClips || clips != 0;
                }
                break;
            case PrDrawCommandKind_PushGroup:
                if (c.group->knockout)
                    reads.always = true;
                break;
            case PrDrawCommandKind_Embed: {
                DestinationReads inner = listDestinationReads(c.embed.list);
                reads.always = reads.always || inner.always;
                reads.unclamped = reads.unclamped || inner.unclamped;
                reads.clears = reads.clears || inner.clears;
                // A Clear of the embedded list lies within the clips in force here too.
                reads.clearsInClips = reads.clearsInClips || inner.clearsInClips || (clips != 0 && inner.clears);
                break;
            }
            default:
                break;
        }
    }
    return reads;
}

// Returns what the list reads of the destination, as it was cached when the list was frozen.
DestinationReads listDestinationReads(const PrDrawList* list) {
    if (list->frozen)
        return DestinationReads{list->readsDestination, list->readsUnclamped, list->clearsInClips, list->clears};
    return commandsDestinationReads(list->recording.commands.data, list->recording.commands.count);
}

// Returns the rectangle of the pixels whose centers lie inside the rectangle, which an aliased edge covers.
PrRect pixelCentersOf(PrRect r) {
    return PrRect{prF32Ceil(r.left - 0.5f), prF32Ceil(r.top - 0.5f), prF32Ceil(r.right - 0.5f), prF32Ceil(r.bottom - 0.5f)};
}

// Returns true if a clip lets through whole pixels under `transform`: a rectangle that stays axis-aligned, whose edges
// lie on pixels or are aliased.
bool clipCoversWholePixels(const PrDrawCommand& c, const PrDrawTransform& transform) {
    PrRect rect{};
    if (c.kind == PrDrawCommandKind_PushClipTargetRect) {
        rect = c.rect;
    } else if (!prAffine2IsAxisAligned(transform.affine)) {
        return false;
    } else if (c.kind == PrDrawCommandKind_PushClipRect) {
        rect = prAffine2MapRect(transform.affine, c.rect);
    } else if (c.kind == PrDrawCommandKind_PushClipCornerRect) {
        for (const PrCorner& corner : c.cornerRect->corners) {
            if (corner.radii.x > 0 || corner.radii.y > 0)
                return false;
        }
        rect = prAffine2MapRect(transform.affine, c.cornerRect->rect);
    } else {
        return false;
    }
    return prRectIsOnPixels(c.antialias ? rect : pixelCentersOf(rect));
}

// Returns true if a Clear among the commands, or in the lists that they play, that is not opaque lies within a clip
// that covers pixels in part, under `transform`, with the clips in force covering whole pixels if `whole`.
bool commandsClearInPart(const PrDrawCommand* commands, uint32_t count, PrDrawTransform transform, bool whole) {
    RawArray<PrDrawTransform> transforms;
    RawArray<bool> clips;           // for each clip in force, whether it and those under it cover whole pixels
    transforms.push(transform);
    bool found = false;
    for (uint32_t i = 0; i < count && !found; ++i) {
        const PrDrawCommand& c = commands[i];
        bool inForce = clips.count != 0 ? clips.last() : whole;
        switch (c.kind) {
            case PrDrawCommandKind_PushTransformAffine2:
                transforms.push(prDrawTransformPush(&transforms.last(), &c));
                break;
            case PrDrawCommandKind_PopTransform:
                if (transforms.count > 1)
                    transforms.pop();
                break;
            case PrDrawCommandKind_PushClipRect:
            case PrDrawCommandKind_PushClipTargetRect:
            case PrDrawCommandKind_PushClipCornerRect:
            case PrDrawCommandKind_PushClipPath:
                clips.push(inForce && clipCoversWholePixels(c, transforms.last()));
                break;
            case PrDrawCommandKind_PopClip:
                if (clips.count != 0)
                    clips.pop();
                break;
            // A group that draws in a space of its own maps its clips there, which this walk does not follow, so its
            // contents count as covering pixels in part.
            case PrDrawCommandKind_PushGroup:
                clips.push(inForce && c.group->projection == nullptr && c.group->filter == nullptr &&
                    c.group->backdrop == nullptr);
                break;
            case PrDrawCommandKind_PopGroup:
                if (clips.count != 0)
                    clips.pop();
                break;
            case PrDrawCommandKind_Clear:
                found = !inForce && prFloat16ToFloat(c.color.a) < 1;
                break;
            case PrDrawCommandKind_Embed: {
                const PrDrawList* embedded = c.embed.list;
                found = listDestinationReads(embedded).clears &&
                    commandsClearInPart(embedded->recording.commands.data, embedded->recording.commands.count,
                        prDrawTransformMoved(&transforms.last(), c.embed.offset), inForce);
                break;
            }
            default:
                break;
        }
    }
    transforms.reset();
    clips.reset();
    return found;
}

// Returns true if any of the commands, or any command in the lists that they play, writes pixels.
bool commandsWritePixels(const PrDrawCommand* commands, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const PrDrawCommand& c = commands[i];
        // Pixels written inside a projected group land in its layer.
        if (c.kind == PrDrawCommandKind_PushGroup && c.group->projection != nullptr) {
            i = prDrawCommandGroupEnd(commands, count, i);
            continue;
        }
        if (c.kind == PrDrawCommandKind_WritePixels ||
                (c.kind == PrDrawCommandKind_Embed && prDrawListWritesPixels(c.embed.list)))
            return true;
    }
    return false;
}

// Records a push of a group that composites in sRGB.
void recordGroup(DrawList* list, const PrDrawGroup* group) {
    PrDrawCommand* c = push(list, PrDrawCommandKind_PushGroup, PrDrawCommandKind_PushGroup, PrDrawEdges_Antialiased);
    DrawRecording& r = list->recording;
    c->composite = group->composite;
    c->blendMode = group->blendMode;
    PrDrawGroup* copy = r.side.copy(group, 1);
    if (copy->projection != nullptr) {
        PR_ASSERT(!prRectIsEmpty(copy->bounds));
        copy->projection = r.side.copy(copy->projection, 1);
    }
    // The host's texture keeps what the group drew into it, and changes from frame to frame.
    if (copy->layer != nullptr) {
        PR_ASSERT(!prRectIsEmpty(copy->bounds) && copy->layer->drawn != nullptr);
        copy->layer = r.side.copy(copy->layer, 1);
        r.unsettled = true;
    }
    if (copy->filter != nullptr)
        holdFilter(r, copy->filter);
    if (copy->backdrop != nullptr)
        holdFilter(r, copy->backdrop);
    if (copy->mask != nullptr) {
        PrDrawMask* mask = r.side.copy(copy->mask, 1);
        withoutSelf(list, mask->brush);
        holdBrush(r, mask->brush);
        copy->mask = mask;
    }
    copy->space = PrColorSpace_Srgb;
    c->group = copy;
    list->groups.push(r.commands.count - 1);
}

// Closes the innermost open group. A group without bounds takes the bounds of its contents (prDrawListPushGroup),
// unless they are unbounded or the contents write pixels, whose bounds are not in the group's space. A group that draws
// nothing, because it is transparent, or because its contents cover nothing and none of its effects draws without them,
// is removed with its contents. A group in a knockout group, a group that draws into the host's texture, and contents
// that write pixels are kept.
void popGroup(DrawList* list) {
    if (list->open.count == 0 || list->open.last() != PrDrawCommandKind_PushGroup) {
        pop(list, PrDrawCommandKind_PushGroup, PrDrawCommandKind_PopGroup);
        return;
    }
    uint32_t push = list->groups.last();
    list->groups.pop();
    pop(list, PrDrawCommandKind_PushGroup, PrDrawCommandKind_PopGroup);
    RawArray<PrDrawCommand>& commands = list->recording.commands;
    const PrDrawCommand* contents = commands.data + push + 1;
    uint32_t count = commands.count - push - 2;
    // The list owns the side copy of the group, which nothing has read yet.
    PrDrawGroup* group = const_cast<PrDrawGroup*>(commands.data[push].group);
    bool bounded = !prDrawCompositeIsUnbounded(group->composite);
    bool removable = bounded && group->layer == nullptr &&
        !(list->groups.count != 0 && commands.data[list->groups.last()].group->knockout) &&
        !commandsWritePixels(contents, count);
    if (removable && !(group->opacity > 0)) {
        commands.resize(push);
        return;
    }
    if (!prRectIsEmpty(group->bounds))
        return;
    PrRect covered = commandsBounds(contents, count);
    if (prRectIsEmpty(covered)) {
        // A backdrop, and a filter that draws where its input is transparent, draw without contents.
        bool drawsAlone = group->backdrop != nullptr ||
            (group->filter != nullptr && !prDrawFilterKeepsTransparency(group->filter));
        if (removable && !drawsAlone)
            commands.resize(push);
    } else if (!unbounded(covered) && prF32IsFinite(covered.left) && prF32IsFinite(covered.top) &&
            prF32IsFinite(covered.right) && prF32IsFinite(covered.bottom) && !commandsWritePixels(contents, count)) {
        group->bounds = covered;
    }
}

// Records a group that composites in sRGB-linear as two groups that composite in sRGB. The outer group reads what lies
// beneath, blends its contents onto it in sRGB-linear by a filter, and copies the result over it. The inner group holds
// the group's other effects, and is left out if it has none.
void pushLinearGroup(DrawList* list, const PrDrawGroup* group) {
    PR_ASSERT(group->backdrop == nullptr);
    PrDrawFilterNode node{
        .space = PrColorSpace_SrgbLinear,
        .inputs = {PrDrawFilterInput_Source, PrDrawFilterInput_Backdrop},
    };
    if (group->composite == PrDrawComposite_SourceOver) {
        node.kind = PrDrawFilterKind_Blend;
        node.blend = group->blendMode;
    } else {
        node.kind = PrDrawFilterKind_Composite;
        node.composite = group->composite;
    }
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    prDrawFilterBuilderAdd(builder, &node);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    PrDrawGroup outer = prDrawGroupDefault();
    outer.bounds = group->bounds;
    outer.composite = PrDrawComposite_Copy;
    outer.filter = filter;
    recordGroup(list, &outer);
    prDrawFilterRelease(filter);
    PrDrawGroup inner = *group;
    inner.space = PrColorSpace_Srgb;
    inner.composite = PrDrawComposite_SourceOver;
    inner.blendMode = PrDrawBlendMode_Normal;
    bool nested = prDrawGroupHasEffect(&inner);
    if (nested)
        recordGroup(list, &inner);
    list->lowered.push(DrawLoweredGroup{.depth = list->open.count, .nested = nested});
}

void pushGroup(DrawList* list, const PrDrawGroup* group) {
    if (group->space != PrColorSpace_Srgb && group->projection == nullptr)
        pushLinearGroup(list, group);
    else
        recordGroup(list, group);
}

} // namespace

void drawListFreeze(DrawList* list) {
    if (!list->frozen) {
        if (list->id == 0)
            list->id = drawNextId();
        list->bounds = recordingBounds(list->recording);
        list->writesPixels = commandsWritePixels(list->recording.commands.data, list->recording.commands.count);
        list->readsBackdrop = commandsReadBackdrop(list->recording.commands.data, list->recording.commands.count);
        const RawArray<PrDrawCommand>& commands = list->recording.commands;
        DestinationReads reads = commandsDestinationReads(commands.data, commands.count);
        list->readsDestination = reads.always;
        list->readsUnclamped = reads.unclamped;
        list->clearsInClips = reads.clearsInClips;
        list->clears = reads.clears;
        // A list that awaits an ask draws an approximation or leaves an image out, and its holder records a new list
        // when the texture arrives.
        list->settled = !list->recording.unsettled && list->recording.awaited.count == 0;
        list->frozen = true;
    }
}

const RawArray<PrDrawCommand>& drawListCommands(const DrawList* list) {
    return list->recording.commands;
}

void drawListRetain(const DrawList* list) {
    list->references.fetchAdd(1);
}

void drawListRelease(const DrawList* PR_NULLABLE list) {
    if (list == nullptr || list->references.fetchSub(1) != 1)
        return;
    // The last reference owns the list, which no holder reads any longer.
    DrawList* owned = const_cast<DrawList*>(list);
    resetRecording(owned->recording);
    owned->open.reset();
    owned->lowered.reset();
    owned->groups.reset();
    prMemoryFree(owned);
}

} // namespace pr_impl

using namespace pr_impl;

PrDrawList* prDrawListCreate(void) {
    PrDrawList* list = allocZeroed<PrDrawList>();
    list->references.storeRelaxed(1);
    return list;
}

void prDrawListRetain(PrDrawList* list) {
    drawListRetain(list);
}

void prDrawListRelease(PrDrawList* PR_NULLABLE list) {
    drawListRelease(list);
}

void prDrawListHold(PrDrawList* list, void (*release)(void* PR_NULLABLE context), void* PR_NULLABLE context) {
    PR_ASSERT(!list->frozen);
    list->recording.held.push(DrawHeld{release, context});
}

void prDrawListAwait(PrDrawList* list, const PrTextureSource* source, PrTextureCacheAsk ask) {
    PR_ASSERT(!list->frozen);
    prTextureSourceRetain(source);
    list->recording.awaited.push(PrDrawAwaited{source, ask});
}

uint32_t prDrawListAwaitedCount(const PrDrawList* list) {
    return list->recording.awaited.count;
}

PrDrawAwaited prDrawListAwaited(const PrDrawList* list, uint32_t index) {
    PR_ASSERT(index < list->recording.awaited.count);
    return list->recording.awaited.data[index];
}

PrTextureCacheState prDrawListRealize(PrDrawList* list, PrTextureCache* cache, const PrTextureSource* source,
        PrTextureCacheAsk ask, const PrTexture* PR_NULLABLE* PR_NONNULL out) {
    PrTextureCacheState state = prTextureCacheRealize(cache, source, ask, out);
    if (state == PrTextureCacheState_Pending || state == PrTextureCacheState_Partial)
        prDrawListAwait(list, source, ask);
    return state;
}

void prDrawListClear(PrDrawList* list) {
    changed(list);
    clearRecording(list->recording);
    list->open.clear();
    list->lowered.clear();
    list->groups.clear();
    list->lastBrush = nullptr;
    list->lastStroke = nullptr;
}

void prDrawListClearRect(PrDrawList* list, PrRect rect, PrColor16 color) {
    if (prRectIsEmpty(rect))
        return;
    prDrawListPushClipRect(list, rect, PrDrawEdges_Antialiased);
    add(list, PrDrawCommandKind_Clear, PrDrawEdges_Antialiased)->color = color;
    prDrawListPopClip(list);
}

void prDrawListRect(PrDrawList* list, PrRect rect, PrDrawPaint paint) {
    if (PrDrawCommand* c = addShape(list, PrDrawCommandKind_Rect, !prRectIsEmpty(rect), paint))
        c->rect = rect;
}

void prDrawListCornerRect(PrDrawList* list, PrCornerRect shape, PrDrawPaint paint) {
    if (PrDrawCommand* c = addShape(list, PrDrawCommandKind_CornerRect, !prRectIsEmpty(shape.rect), paint))
        c->cornerRect = list->recording.side.copy(&shape, 1);
}

void prDrawListEllipse(PrDrawList* list, PrVec2 center, PrVec2 radii, float rotation, PrDrawPaint paint) {
    bool area = radii.x > 0 && radii.y > 0;
    if (PrDrawCommand* c = addShape(list, PrDrawCommandKind_Ellipse, area, paint)) {
        c->ellipse.center = center;
        c->ellipse.radii = radii;
        c->ellipse.rotation = rotation;
    }
}

void prDrawListSector(PrDrawList* list, PrVec2 center, float innerRadius, float outerRadius, float startAngle,
        float sweep, PrDrawPaint paint) {
    bool area = outerRadius > 0 && sweep != 0 && innerRadius < outerRadius;
    if (PrDrawCommand* c = addShape(list, PrDrawCommandKind_Sector, area, paint)) {
        c->sector.center = center;
        c->sector.innerRadius = innerRadius;
        c->sector.outerRadius = outerRadius;
        c->sector.startAngle = startAngle;
        c->sector.sweep = sweep;
    }
}

void prDrawListCapsule(PrDrawList* list, PrVec2 start, PrVec2 end, float radius, PrDrawPaint paint) {
    if (PrDrawCommand* c = addShape(list, PrDrawCommandKind_Capsule, radius > 0, paint)) {
        c->capsule.start = start;
        c->capsule.end = end;
        c->capsule.radius = radius;
    }
}

void prDrawListLine(PrDrawList* list, PrVec2 start, PrVec2 end, PrDrawPaint paint) {
    PR_ASSERT(paint.stroke != nullptr);
    if (PrDrawCommand* c = addShape(list, PrDrawCommandKind_Line, false, paint)) {
        c->line.start = start;
        c->line.end = end;
    }
}

void prDrawListPolyline(PrDrawList* list, const PrPathPolyline* polyline, PrPathFillRule rule, PrDrawPaint paint) {
    if (polyline->pointCount == 0 || polyline->contourCount == 0)
        return;
    bool area = false;
    for (uint32_t i = 0; i < polyline->contourCount && !area; ++i)
        area = prPathPolylineContourEnd(polyline, i) - polyline->contours[i] >= 3;
    if (PrDrawCommand* c = addShape(list, PrDrawCommandKind_Polyline, area, paint)) {
        DrawRecording& r = list->recording;
        PrPathPolyline* copy = r.side.copy(polyline, 1);
        copy->points = r.side.copy(polyline->points, polyline->pointCount);
        copy->contours = r.side.copy(polyline->contours, polyline->contourCount);
        copy->closed = r.side.copy(polyline->closed, uint32_t(bitsetWords(polyline->contourCount)));
        copy->pointCapacity = copy->pointCount;
        copy->contourCapacity = copy->contourCount;
        c->rule = rule;
        c->polyline = copy;
    }
}

void prDrawListPolylineContour(PrDrawList* list, const PrVec2* points, uint32_t pointCount, PrDrawContour contour,
        PrPathFillRule rule, PrDrawPaint paint) {
    uint32_t start = 0;
    uint64_t closedBits = contour == PrDrawContour_Closed ? 1 : 0;
    PrPathPolyline polyline{const_cast<PrVec2*>(points), &start, &closedBits, pointCount, pointCount, 1, 1};
    prDrawListPolyline(list, &polyline, rule, paint);
}

void prDrawListPath(PrDrawList* list, const PrPath* path, PrPathFillRule rule, PrDrawPaint paint) {
    if (prPathVerbCount(path) == 0)
        return;
    if (PrDrawCommand* c = addShape(list, PrDrawCommandKind_Path, true, paint)) {
        c->rule = rule;
        c->path = holdPath(list->recording, path);
    }
}

void prDrawListBorder(PrDrawList* list, const PrDrawBorder* border, PrDrawPaint paint) {
    PrDrawBrush brushes[4];
    bool paints = false;
    for (uint32_t i = 0; i < 4; ++i) {
        const PrDrawBorderSide& side = border->sides[i];
        if (side.brush != nullptr) {
            brushes[i] = *side.brush;
            withoutSelf(list, brushes[i]);
        }
        paints = paints || (side.width > 0 && prDrawBorderStylePaints(side.style) &&
            (side.brush != nullptr ? brushPaints(&brushes[i]) && brushes[i].opacity > 0 : prFloat16ToFloat(side.color.a) > 0));
    }
    if (prRectIsEmpty(border->shape.rect) || !paints)
        return;
    DrawRecording& r = list->recording;
    PrDrawCommand* c = add(list, PrDrawCommandKind_Border, paint.edges);
    c->composite = paint.composite;
    c->blendMode = paint.blendMode;
    PrDrawBorder* copy = r.side.copy(border, 1);
    for (uint32_t i = 0; i < 4; ++i) {
        if (copy->sides[i].brush != nullptr)
            copy->sides[i].brush = copyBrush(r, &brushes[i]);
    }
    c->border = copy;
}

void prDrawListDropShadow(PrDrawList* list, const PrDrawShadow* shadow, PrDrawPaint paint) {
    PR_ASSERT(paint.stroke == nullptr);
    if (prRectIsEmpty(shadow->shape.rect))
        return;
    if (PrDrawCommand* c = addPainting(list, PrDrawCommandKind_DropShadow, paint))
        c->shadow = list->recording.side.copy(shadow, 1);
}

void prDrawListInnerShadow(PrDrawList* list, const PrDrawShadow* shadow, PrDrawPaint paint) {
    PR_ASSERT(paint.stroke == nullptr);
    if (prRectIsEmpty(shadow->shape.rect))
        return;
    if (PrDrawCommand* c = addPainting(list, PrDrawCommandKind_InnerShadow, paint))
        c->shadow = list->recording.side.copy(shadow, 1);
}

void prDrawListDecoration(PrDrawList* list, const PrDrawDecoration* decoration, PrDrawPaint paint) {
    PR_ASSERT(paint.stroke == nullptr);
    if (!(decoration->length > 0 && decoration->thickness > 0))
        return;
    if (PrDrawCommand* c = addPainting(list, PrDrawCommandKind_Decoration, paint))
        c->decoration = list->recording.side.copy(decoration, 1);
}

void prDrawListNineSlice(PrDrawList* list, PrDrawSource source, const PrDrawNineSlice* slices, PrRect destination,
        PrDrawSampling sampling, PrDrawPaint paint) {
    PR_ASSERT(paint.brush == nullptr && paint.stroke == nullptr);
    if (!prDrawSourceIsValid(source) || prRectIsEmpty(destination) ||
            (source.kind == PrDrawSourceKind_List && source.list == list))
        return;
    if (PrDrawCommand* c = addPainting(list, PrDrawCommandKind_NineSlice, paint)) {
        holdSource(list->recording, source);
        c->sampling = sampling;
        c->nineSlice.source = source;
        c->nineSlice.destination = destination;
        c->nineSlice.slices = list->recording.side.copy(slices, 1);
    }
}

void prDrawListWritePixels(PrDrawList* list, PrDrawSource source, PrIVec2 origin) {
    if (!prDrawSourceIsValid(source))
        return;
    PR_ASSERT(source.kind != PrDrawSourceKind_List);
    PrDrawCommand* c = add(list, PrDrawCommandKind_WritePixels, PrDrawEdges_Antialiased);
    holdSource(list->recording, source);
    c->writePixels.source = source;
    c->writePixels.origin = origin;
}

void prDrawListGlyphs(PrDrawList* list, const PrFontGlyphRun* run, PrVec2 origin, PrDrawPaint paint) {
    if (run->glyphCount == 0 || !(run->size > 0) || !prF32IsFinite(run->size))
        return;
    if (PrDrawCommand* c = addShape(list, PrDrawCommandKind_Glyphs, true, paint)) {
        DrawRecording& r = list->recording;
        PrFontGlyphRun* copy = r.side.copy(run, 1);
        PrFontGlyph* glyphs = r.side.copy(run->glyphs, run->glyphCount);
        if (origin.x != 0 || origin.y != 0) {
            for (uint32_t i = 0; i < run->glyphCount; ++i)
                glyphs[i].position = glyphs[i].position + origin;
        }
        copy->glyphs = glyphs;
        if (run->transforms != nullptr)
            copy->transforms = r.side.copy(run->transforms, run->glyphCount);
        if (run->palette.colors != nullptr && run->palette.colorCount != 0)
            copy->palette.colors = r.side.copy(run->palette.colors, run->palette.colorCount);
        else
            copy->palette.colorCount = 0;
        if (run->text.data != nullptr && run->text.size != 0 && run->text.size < UINT32_MAX) {
            copy->text.data = r.side.copy(run->text.data, uint32_t(run->text.size));
        } else {
            copy->text = PrStringView{};
            copy->clusters = nullptr;
        }
        if (copy->clusters != nullptr) {
            for (uint32_t i = 0; i < run->glyphCount; ++i)
                PR_ASSERT(run->clusters[i] < run->text.size);
            copy->clusters = r.side.copy(run->clusters, run->glyphCount);
        }
        holdFont(r, copy->font);
        c->glyphs = copy;
        if (prFontIsAliased(copy->font))
            c->antialias = false;
    }
}

void prDrawListEmbed(PrDrawList* list, PrDrawList* embedded, PrDVec2 offset) {
    if (embedded == list || prDrawListCommandCount(embedded) == 0 || prDrawListDepth(embedded) != 0)
        return;
    drawListFreeze(embedded);
    holdList(list->recording, embedded);
    PrDrawCommand* c = add(list, PrDrawCommandKind_Embed, PrDrawEdges_Antialiased);
    c->embed.list = embedded;
    c->embed.offset = offset;
}

void prDrawListFreeze(PrDrawList* list) {
    drawListFreeze(list);
}

void prDrawListPushTransformAffine2(PrDrawList* list, PrAffine2 transform) {
    prDrawListPushTransformDAffine2(list, prDAffine2FromAffine2(transform));
}

void prDrawListPushTransformDAffine2(PrDrawList* list, PrDAffine2 transform) {
    prDrawListPushTransformSnapped(list, transform, 0);
}

void prDrawListPopTransform(PrDrawList* list) {
    pop(list, PrDrawCommandKind_PushTransformAffine2, PrDrawCommandKind_PopTransform);
}

void prDrawListPushTransformSnapped(PrDrawList* list, PrDAffine2 transform, PrDrawSnapFlags flags) {
    PrDrawCommand* c = push(list, PrDrawCommandKind_PushTransformAffine2, PrDrawCommandKind_PushTransformAffine2,
        PrDrawEdges_Antialiased);
    c->affine = transform;
    c->snap = flags;
}

void prDrawListPushTransformSnappedRect(PrDrawList* list, PrDAffine2 transform, PrVec2 extent) {
    prDrawListPushTransformSnapped(list, transform, PrDrawSnapFlag_Rect);
    list->recording.commands.last().snapExtent = extent;
}

void prDrawListPushClipRect(PrDrawList* list, PrRect rect, PrDrawEdges edges) {
    push(list, PrDrawCommandKind_PushClipRect, PrDrawCommandKind_PushClipRect, edges)->rect = rect;
}

void prDrawListPushClipTargetRect(PrDrawList* list, PrRect targetRect, PrDrawEdges edges) {
    push(list, PrDrawCommandKind_PushClipTargetRect, PrDrawCommandKind_PushClipRect, edges)->rect = targetRect;
}

void prDrawListPushClipCornerRect(PrDrawList* list, PrCornerRect shape, PrDrawEdges edges) {
    PrDrawCommand* c = push(list, PrDrawCommandKind_PushClipCornerRect, PrDrawCommandKind_PushClipRect, edges);
    c->cornerRect = list->recording.side.copy(&shape, 1);
}

void prDrawListPushClipPath(PrDrawList* list, const PrPath* path, PrPathFillRule rule, PrDrawEdges edges) {
    // A path's edges do not snap, so the shape that replaces it does not snap either.
    PrCornerRect shape{};
    if (prPathToCornerRect(path, &shape)) {
        PrDrawEdges unsnapped = edges == PrDrawEdges_Snapped ? PrDrawEdges_Antialiased : edges;
        bool square = true;
        for (const PrCorner& corner : shape.corners)
            square = square && prCornerIsSquare(corner);
        if (square)
            prDrawListPushClipRect(list, shape.rect, unsnapped);
        else
            prDrawListPushClipCornerRect(list, shape, unsnapped);
        return;
    }
    PrDrawCommand* c = push(list, PrDrawCommandKind_PushClipPath, PrDrawCommandKind_PushClipRect, edges);
    c->rule = rule;
    c->path = holdPath(list->recording, path);
}

void prDrawListPopClip(PrDrawList* list) {
    pop(list, PrDrawCommandKind_PushClipRect, PrDrawCommandKind_PopClip);
}

void prDrawListPushGroup(PrDrawList* list, const PrDrawGroup* group) {
    pushGroup(list, group);
}

void prDrawListPopGroup(PrDrawList* list) {
    // A group that composites in sRGB-linear may have been recorded as two groups, which this pop closes together.
    bool lowered = list->lowered.count != 0 && list->lowered.last().depth == list->open.count;
    bool nested = lowered && list->lowered.last().nested;
    if (lowered)
        list->lowered.pop();
    popGroup(list);
    if (nested)
        popGroup(list);
}

void prDrawListPushMark(PrDrawList* list, uint64_t key) {
    PR_ASSERT(key != 0);
    push(list, PrDrawCommandKind_PushMark, PrDrawCommandKind_PushMark, PrDrawEdges_Antialiased)->key = key;
}

void prDrawListPopMark(PrDrawList* list) {
    pop(list, PrDrawCommandKind_PushMark, PrDrawCommandKind_PopMark);
}

uint32_t prDrawListDepth(const PrDrawList* list) {
    return list->open.count;
}

PrRect prDrawListBounds(const PrDrawList* list) {
    return list->frozen ? list->bounds : recordingBounds(list->recording);
}

bool prDrawListMisses(const PrDrawList* list, PrAffine2 transform, PrRect clip) {
    if (prDrawListWritesPixels(list))
        return false;
    PrRect bounds = prDrawListBounds(list);
    if (prRectIsEmpty(bounds) || prRectIsEmpty(clip))
        return true;
    if (unbounded(bounds) || !prF32IsFinite(bounds.left) || !prF32IsFinite(bounds.top) ||
            !prF32IsFinite(bounds.right) || !prF32IsFinite(bounds.bottom))
        return false;
    PrRect mapped = prAffine2MapRect(transform, bounds);
    if (!prF32IsFinite(mapped.left) || !prF32IsFinite(mapped.top) || !prF32IsFinite(mapped.right) ||
            !prF32IsFinite(mapped.bottom))
        return false;
    return mapped.right <= clip.left || mapped.left >= clip.right || mapped.bottom <= clip.top ||
        mapped.top >= clip.bottom;
}

PrRect prDrawCommandsBounds(const PrDrawCommand* PR_NULLABLE commands, uint32_t count) {
    return count != 0 ? commandsBounds(commands, count) : PrRect{0, 0, 0, 0};
}

bool prDrawListReadsBackdrop(const PrDrawList* list) {
    if (list->frozen)
        return list->readsBackdrop;
    return commandsReadBackdrop(list->recording.commands.data, list->recording.commands.count);
}

bool prDrawListReadsDestination(const PrDrawList* list, const PrDrawTransform* transform, bool clamped) {
    DestinationReads reads = listDestinationReads(list);
    if (reads.always || (!clamped && reads.unclamped))
        return true;
    return reads.clearsInClips &&
        commandsClearInPart(list->recording.commands.data, list->recording.commands.count, *transform, true);
}

PrDrawGroupDrawing prDrawGroupDrawing(const PrDrawCommand* push, uint32_t count, PrDrawGroupSurface surface) {
    PR_ASSERT(count != 0 && push->kind == PrDrawCommandKind_PushGroup);
    const PrDrawGroup& g = *push->group;
    if (!prDrawGroupHasEffect(&g))
        return PrDrawGroupDrawing_Direct;
    if (surface.knockout)
        return PrDrawGroupDrawing_Layer;
    PrDrawGroup plain = g;
    plain.isolated = false;
    plain.opacity = 1;
    if (prDrawGroupHasEffect(&plain))
        return PrDrawGroupDrawing_Layer;
    // An opaque group is only isolated, and draws Direct unless its contents read. A translucent one draws Faded or
    // into a layer. The scan stops once the answer is known.
    bool opaque = g.opacity >= 1;
    bool reads = false;
    uint32_t paints = 0;            // painting commands, which Faded allows one of
    bool fadable = true;
    uint32_t depth = 1;
    for (uint32_t i = 1; i < count && depth != 0 && (opaque ? !reads : fadable); ++i) {
        const PrDrawCommand& c = push[i];
        switch (c.kind) {
            case PrDrawCommandKind_PushGroup: {
                const PrDrawGroup& inner = *c.group;
                ++depth;
                fadable = false;
                reads = reads || inner.composite != PrDrawComposite_SourceOver ||
                    inner.blendMode != PrDrawBlendMode_Normal || inner.knockout || inner.space != PrColorSpace_Srgb;
                break;
            }
            case PrDrawCommandKind_PopGroup:
                --depth;
                break;
            case PrDrawCommandKind_Embed: {
                DestinationReads inner = listDestinationReads(c.embed.list);
                fadable = false;
                reads = reads || inner.always || inner.clears || prDrawListWritesPixels(c.embed.list);
                break;
            }
            case PrDrawCommandKind_PushTransformAffine2:
            case PrDrawCommandKind_PopTransform:
            case PrDrawCommandKind_PushClipRect:
            case PrDrawCommandKind_PushClipTargetRect:
            case PrDrawCommandKind_PushClipCornerRect:
            case PrDrawCommandKind_PushClipPath:
            case PrDrawCommandKind_PopClip:
            case PrDrawCommandKind_PushMark:
            case PrDrawCommandKind_PopMark:
                break;
            default: {
                bool plainly = c.composite == PrDrawComposite_SourceOver && c.blendMode == PrDrawBlendMode_Normal;
                bool shape = c.kind == PrDrawCommandKind_Rect || c.kind == PrDrawCommandKind_CornerRect ||
                    c.kind == PrDrawCommandKind_Ellipse;
                bool translucent = c.kind == PrDrawCommandKind_Clear && prFloat16ToFloat(c.color.a) < 1;
                reads = reads || !plainly || translucent || c.kind == PrDrawCommandKind_WritePixels;
                fadable = fadable && ++paints == 1 && plainly && shape && c.stroke == nullptr;
                break;
            }
        }
    }
    if (opaque)
        return reads || surface.clippedInPart ? PrDrawGroupDrawing_Layer : PrDrawGroupDrawing_Direct;
    return fadable && paints == 1 ? PrDrawGroupDrawing_Faded : PrDrawGroupDrawing_Layer;
}

bool prDrawClipRectCoversInPart(PrRect rect, PrIRect box) {
    PrIRect touched = prIRectIntersect(box, prIRectRoundOut(rect));
    if (prIRectIsEmpty(touched))
        return false;
    PrIRect whole = prIRectRoundIn(rect);
    return touched.left < whole.left || touched.top < whole.top || touched.right > whole.right ||
        touched.bottom > whole.bottom;
}

bool prDrawGroupResultArea(const PrDrawGroup* group, PrRect* area) {
    const PrDrawGroup& g = *group;
    *area = PrRect{0, 0, 0, 0};
    if (prDrawCompositeIsUnbounded(g.composite))
        return false;
    bool known = !prRectIsEmpty(g.bounds);
    PrRect result = g.bounds;
    if (g.filter != nullptr) {
        PrRect region = prDrawFilterRegion(g.filter);
        if (known && prDrawFilterKeepsTransparency(g.filter)) {
            // The outset is how far the result reads from its inputs, so the result spreads from the contents the other
            // way: a shadow moved right reads to the left.
            PrRect reach = prDrawFilterOutset(g.filter);
            result = PrRect{
                result.left - reach.right, result.top - reach.bottom, result.right - reach.left,
                result.bottom - reach.top,
            };
            if (!prRectIsEmpty(region))
                result = prRectIntersect(result, region);
        } else {
            known = !prRectIsEmpty(region);
            result = region;
        }
    }
    if (g.backdrop != nullptr) {
        // The layer holds what lies beneath as far past the backdrop's region as its filter reads.
        PrRect region = prDrawFilterRegion(g.backdrop);
        PrRect reach = prDrawFilterOutset(g.backdrop);
        known = known && !prRectIsEmpty(region);
        result = prRectUnion(result, PrRect{
            region.left + reach.left, region.top + reach.top, region.right + reach.right, region.bottom + reach.bottom,
        });
    }
    if (!known)
        return false;
    *area = result;
    return true;
}

bool prDrawListWritesPixels(const PrDrawList* list) {
    if (list->frozen)
        return list->writesPixels;
    return commandsWritePixels(list->recording.commands.data, list->recording.commands.count);
}

bool prDrawListIsSettled(const PrDrawList* list) {
    return list->frozen && list->settled;
}

uint64_t prDrawListId(const PrDrawList* list) {
    if (list->id == 0)
        list->id = drawNextId();
    return list->id;
}

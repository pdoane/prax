// The interpreter of content streams (ISO 32000-2, 8 and 11), which records what a page's content paints into a
// picture.
//
// The picture's space is the page's default user space: the page's transform is pushed once around everything. Each
// painting operator pushes the current transformation matrix around what it records, so that paths, strokes and brushes
// are in user space as the content gives them. Clips and marks are pushed in default user space, since they outlive the
// operators that set them, and are kept on one stack in the order pushed. A restore that ends clips below an open mark,
// or an end of marked content below open clips, pops past them and pushes them again, so that the recording's scopes
// nest. A transparency group and a soft mask are layers around what they apply to.

#include "pr/pdf_draw.h"
#include "pdf/src/pdf_draw.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/blob.h"
#include "pr/count_of.h"
#include "pr/draw.h"
#include "pr/float.h"
#include "pr/font.h"
#include "pr/format.h"
#include "pr/hash.h"
#include "pr/path.h"
#include "pr/path_polyline.h"
#include "pr/pdf_content.h"
#include "pr/pdf_file.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/texture.h"
#include "pr/utf8.h"

#include "pdf/src/pdf_annotation.h"
#include "pdf/src/pdf_color.h"
#include "pdf/src/pdf_document.h"
#include "pdf/src/pdf_font.h"
#include "pdf/src/pdf_function.h"
#include "pdf/src/pdf_image.h"
#include "pdf/src/pdf_optional.h"
#include "pdf/src/pdf_shading.h"

namespace pr_impl {

namespace {

// The most diagnostics that one draw adds. Damaged content repeats its damage, and the first of each are what matter.
constexpr uint32_t kMaxDiagnostics = 64;

// The most dashes of a dash pattern that are kept.
constexpr uint32_t kMaxDashes = 16;

// The most copies of a tiling pattern's cell that one tile holds, where the cell is larger than its step.
constexpr int32_t kMaxCellCopies = 8;

// The largest side of the pixels of a function-based shading.
constexpr float kMaxShadingPixels = 1024;

// A color: a space and its components, and for a Pattern space the pattern.
struct InkColor {
    const PdfColorSpace* space;
    float components[kPdfColorMaxComponents];
    PrPdfValue pattern;                 // resolved, or null
    uint32_t patternObject;             // the pattern's object, or none
};

// The text state (9.3) and the text object's matrices (9.4.2).
struct TextState {
    float charSpacing;
    float wordSpacing;
    float scale;                        // Tz, a percentage
    float leading;
    float size;
    float rise;
    uint32_t mode;                      // Tr
    bool knockout;                      // TK
    PrPdfValue font;                    // resolved, or null
    uint32_t fontObject;                // the font's object, or none for a direct dictionary
};

// A soft mask in force (11.6.5.1): the mask that one built, by its index in the draw's masks, or none.
constexpr uint32_t kNoMask = ~0u;

// A transfer function in force (10.5): the function of each of red, green and blue, which the output device's
// components are, or null for the identity; and the filter that applies them to what an object paints, made when first
// needed and released when the draw ends.
struct Transfer {
    const PdfFunction* PR_NULLABLE functions[3];
    const PrDrawFilter* PR_NULLABLE filter;
};

// The graphics state (8.4).
struct GraphicsState {
    PrAffine2 ctm;
    float lineWidth;
    PrPathCap cap;
    PrPathJoin join;
    float miterLimit;
    float dashes[kMaxDashes];
    uint32_t dashCount;
    float dashPhase;
    float flatness;
    PrColorIntent intent;
    InkColor fill;
    InkColor stroke;
    float fillAlpha;
    float strokeAlpha;
    PrDrawBlendMode blend;
    uint32_t mask;                      // kNoMask or an index of the draw's masks
    Transfer* PR_NULLABLE transfer;     // null for the identity
    TextState text;
};

// An open marked-content sequence: the index of the entry of its mark, or ~0u, whether it hides optional content, and
// whether it gives the text of what it shows (14.9.4).
struct Mark {
    uint32_t entry;
    bool hides;
    bool actualText;
};

// An entry of the stack of clips and marks that the recording holds open.
struct StackEntry {
    PrPath* PR_NULLABLE clip;           // a clip, in default user space, or null for a mark
    PrPathFillRule rule;
    uint32_t level;                     // a clip's: the depth of the graphics state stack when it was set
    uint64_t key;                       // the key of a mark, or zero for a marked-content sequence that pushed nothing
};

// What a content stream is interpreted in: its resources, the object that its marks are keyed by, the space that its
// patterns map to, and the area of the picture's space that it draws within.
struct Scope {
    PrPdfValue resources;
    uint32_t markObject;
    PrAffine2 base;                     // the content's default space, in the picture's space
    PrRect area;                        // in the picture's space
    PrAffine2 toPage;                   // the picture's space in the page's default space, whose unit a hairline is
    bool uncolored;                     // an uncolored pattern's cell, whose color is `forced`
    PrColor forced;
    bool shapeOnly;                     // a Type 3 glyph that d1 declares a shape, in the text's colors (Table 111)
    bool translucent;                   // within a group painted with alpha, a blend mode or a soft mask (11.7.5.2)
    uint32_t stackBase;                 // the entries of the stack below the content's
    uint32_t stateBase;                 // the graphics states below the content's
    uint32_t marksBase;                 // the open marked-content sequences below the content's
};

// A built soft mask, and the picture that its brush draws from, which the draw holds until it ends.
struct BuiltMask {
    PrDrawMask mask;
    const PrDrawPicture* picture;
};

struct Interpreter {
    const PrPdfDocument* document;
    PrPdfFile* file;
    PrPdfDrawOptions options;
    PrDrawRecorder* recorder;           // what the content is recorded into: the page's, or a group's, cell's or mask's
    RawArray<PrDrawRecorder*> idle;     // the recorders of finished groups, cells and masks, to record the next
    Arena arena;
    PdfColorCache colors;
    RawArray<GraphicsState> states;
    RawArray<StackEntry> stack;
    RawArray<Mark> marks;               // the open marked-content sequences
    RawArray<BuiltMask> masks;
    RawArray<uint32_t> forms;                 // the form XObjects and patterns being drawn, against loops
    RawArray<const PrDrawFilter*> filters;    // of transfer functions and backdrops, released when the draw ends
    const PrDrawFilter* PR_NULLABLE identity; // the filter that passes its source, made when first needed
    bool readsBackdrop;                       // a group of the isolated group being recorded reads what lies beneath it
    uint32_t translucentObjects;              // the elementary objects painted that are not fully opaque (11.7.5.2)
    Scope scope;
    PrPath* path;                       // the current path, in user space
    bool hasPoint;
    PrVec2 point;                       // the current point
    PrVec2 subpathStart;
    bool clipPending;
    PrPathFillRule clipRule;
    bool inText;
    PrAffine2 textMatrix;
    PrAffine2 lineMatrix;
    PrPath* PR_NULLABLE textClip;       // in the picture's space: the text object's glyphs' outlines that clip at ET
    bool textClipped;                   // a glyph was shown in a mode that clips
    PrRawString actualText;             // the replacement text of the open sequence that gives one, as UTF-8
    uint32_t actualTextDepth;           // the open sequences that give replacement text
    bool actualTextShown;               // a glyph run has carried the replacement text
    RawArray<PrFontGlyph> glyphs;       // the glyph run being built
    RawArray<PrAffine2> glyphTransforms;
    RawArray<uint32_t> clusters;
    PrRawString runText;
    uint32_t compatibility;             // the depth of BX
    uint32_t diagnostics;
    uint32_t depth;                     // of forms, patterns and soft masks
    uint32_t hidden;                    // the open sequences of optional content that is hidden
    bool texturesMissing;
    PdfShownText* PR_NULLABLE shown;    // what collects the characters that the page's content shows, or null
    PrAffine2 pageTransform;            // the page's default user space to its space
    uint32_t page;                      // the index of the page
    uint32_t pageRotation;
    PdfOptionalContent oc;              // whom optional content shows to
    uint32_t unshown;                   // the soft masks, patterns and glyph procedures being drawn, whose text is not
                                        // the page's
    bool actualTextCollected;           // a shown character has taken the open sequence's replacement text
};

GraphicsState& state(Interpreter& in) {
    return in.states.last();
}

// Starts recording a picture of its own, of a group's contents, a pattern's cell or a soft mask's group, in place of
// the recording in progress, which it returns.
PrDrawRecorder* beginPicture(Interpreter& in) {
    PrDrawRecorder* outer = in.recorder;
    PrDrawRecorder* recorder = nullptr;
    if (in.idle.count != 0) {
        recorder = in.idle.last();
        in.idle.pop();
    } else {
        recorder = prDrawRecorderCreate();
    }
    prDrawRecorderBegin(recorder);
    in.recorder = recorder;
    return outer;
}

// Finishes the picture that beginPicture began, and returns to the recording `outer`. The caller holds the picture.
const PrDrawPicture* finishPicture(Interpreter& in, PrDrawRecorder* outer) {
    const PrDrawPicture* picture = prDrawRecorderFinish(in.recorder);
    in.idle.push(in.recorder);
    in.recorder = outer;
    return picture;
}

void pushTransform(PrDrawRecorder* recorder, PrAffine2 transform) {
    prDrawPushTransform(recorder, PrDrawTransform{.affine = prDAffine2FromAffine2(transform)});
}

void drawPathShape(PrDrawRecorder* recorder, const PrPath* path, PrPathFillRule rule, PrDrawPaint paint) {
    prDrawShape(recorder, prDrawGeometryPath(path, rule), paint);
}

void diagnose(Interpreter& in, PrPdfDiagnosticKind kind, PrPdfReference object, PrStringView detail) {
    if (in.diagnostics >= kMaxDiagnostics)
        return;
    ++in.diagnostics;
    pdfDocumentDiagnose(in.options.diagnostics, kind, object, detail);
}

PrPdfReference referenceOf(uint32_t number) {
    return PrPdfReference{number, 0};
}

PdfColorContext colorContext(Interpreter& in) {
    return PdfColorContext{in.document, in.scope.resources, &in.arena, &in.colors};
}

InkColor initialColor(const PdfColorSpace* space) {
    InkColor color{};
    color.space = space;
    pdfColorSpaceInitial(*space, color.components);
    return color;
}

GraphicsState initialState(const Interpreter& in, PrAffine2 ctm) {
    GraphicsState gs{};
    gs.ctm = ctm;
    gs.lineWidth = 1;
    gs.cap = PrPathCap_Butt;
    gs.join = PrPathJoin_Miter;
    gs.miterLimit = 10;
    gs.flatness = 1;
    gs.intent = PrColorIntent_RelativeColorimetric;
    gs.fill = initialColor(pdfColorSpaceDevice(in.colors, PdfColorFamily_DeviceGray));
    gs.stroke = gs.fill;
    gs.fillAlpha = 1;
    gs.strokeAlpha = 1;
    gs.blend = PrDrawBlendMode_Normal;
    gs.mask = kNoMask;
    gs.text.scale = 100;
    gs.text.knockout = true;
    return gs;
}

// ---------------------------------------------------------------------------------------------------------------------
// The stack of clips and marks

void pushEntry(Interpreter& in, const StackEntry& entry) {
    if (entry.clip != nullptr)
        prDrawPushClip(in.recorder, PrDrawClip{.geometry = prDrawGeometryPath(entry.clip, entry.rule)});
    else if (entry.key != 0)
        prDrawPushMark(in.recorder, entry.key);
}

void popEntry(Interpreter& in, const StackEntry& entry) {
    if (entry.clip != nullptr || entry.key != 0)
        prDrawPop(in.recorder);
}

// Removes the entries from `from` up that `remove` selects: pops every entry down to the lowest of them, and pushes the
// others again in their order. Removed clips are destroyed.
template <typename Remove>
void removeEntries(Interpreter& in, uint32_t from, Remove remove) {
    uint32_t lowest = in.stack.count;
    for (uint32_t i = in.stack.count; i > from; --i) {
        if (remove(in.stack.data[i - 1], i - 1))
            lowest = i - 1;
    }
    if (lowest == in.stack.count)
        return;
    for (uint32_t i = in.stack.count; i > lowest; --i)
        popEntry(in, in.stack.data[i - 1]);
    uint32_t kept = lowest;
    uint32_t count = in.stack.count;
    for (uint32_t i = lowest; i < count; ++i) {
        StackEntry entry = in.stack.data[i];
        if (remove(entry, i)) {
            prPathDestroy(entry.clip);
            continue;
        }
        // A mark that moves keeps its sequence's index current.
        for (Mark& mark : in.marks) {
            if (mark.entry == i)
                mark.entry = kept;
        }
        in.stack.data[kept++] = entry;
        pushEntry(in, entry);
    }
    in.stack.count = kept;
}

void pushClip(Interpreter& in, const PrPath* path, PrPathFillRule rule) {
    PrPath* clip = prPathClone(path);
    prPathTransform(clip, state(in).ctm);
    StackEntry entry{.clip = clip, .rule = rule, .level = in.states.count};
    in.stack.push(entry);
    pushEntry(in, entry);
}

void pushClipRect(Interpreter& in, PrRect rect, PrAffine2 transform) {
    PrPath* path = prPathCreate();
    prPathAddRect(path, rect);
    GraphicsState& gs = state(in);
    PrAffine2 saved = gs.ctm;
    gs.ctm = transform;
    pushClip(in, path, PrPathFillRule_NonZero);
    gs.ctm = saved;
    prPathDestroy(path);
}

// Pops the entries from `count` up, for good.
void popEntriesTo(Interpreter& in, uint32_t count) {
    while (in.stack.count > count) {
        StackEntry entry = in.stack.last();
        popEntry(in, entry);
        prPathDestroy(entry.clip);
        in.stack.pop();
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Operands

struct Operands {
    const PrPdfValue* values;
    uint32_t count;
};

// Returns true if the operation has at least `count` operands, and diagnoses it otherwise. An operator uses its last
// operands, which a writer that leaves extras before them intends.
bool expect(Interpreter& in, const PrPdfOperation& op, uint32_t count, Operands* out) {
    if (op.operandCount < count) {
        char detail[96];
        diagnose(in, PrPdfDiagnosticKind_OperandsWrong, referenceOf(in.scope.markObject),
            formatToBuffer(Span<char>(detail, sizeof(detail)), "{} has too few operands, and is skipped", op.keyword));
        return false;
    }
    out->values = op.operands + (op.operandCount - count);
    out->count = count;
    return true;
}

bool numbers(Interpreter& in, const PrPdfOperation& op, uint32_t count, float* out) {
    Operands operands{};
    if (!expect(in, op, count, &operands))
        return false;
    for (uint32_t i = 0; i < count; ++i) {
        if (!prPdfValueIsNumber(&operands.values[i])) {
            char detail[96];
            diagnose(in, PrPdfDiagnosticKind_OperandsWrong, referenceOf(in.scope.markObject),
                formatToBuffer(Span<char>(detail, sizeof(detail)), "{} has an operand that is not a number, and is skipped",
                    op.keyword));
            return false;
        }
        out[i] = float(prPdfValueNumber(&operands.values[i]));
    }
    return true;
}

bool name(Interpreter& in, const PrPdfOperation& op, PrStringView* out) {
    Operands operands{};
    if (!expect(in, op, 1, &operands))
        return false;
    if (operands.values[0].kind != PrPdfKind_Name) {
        char detail[96];
        diagnose(in, PrPdfDiagnosticKind_OperandsWrong, referenceOf(in.scope.markObject),
            formatToBuffer(Span<char>(detail, sizeof(detail)), "{} has an operand that is not a name, and is skipped",
                op.keyword));
        return false;
    }
    *out = prPdfValueName(&operands.values[0]);
    return true;
}

PrPdfValue resource(Interpreter& in, PrPdfResource category, PrStringView key) {
    PrPdfValue value = prPdfDocumentFindResource(in.document, &in.scope.resources, category, key);
    if (value.kind == PrPdfKind_Null) {
        char detail[128];
        diagnose(in, PrPdfDiagnosticKind_ResourceMissing, referenceOf(in.scope.markObject),
            formatToBuffer(Span<char>(detail, sizeof(detail)), "the resources define no {} named {}",
                prPdfResourceName(category), key));
    }
    return value;
}

// Returns the object number that `name` of `category` refers to, or none for a direct resource.
uint32_t resourceObject(Interpreter& in, PrPdfResource category, PrStringView key) {
    PrPdfValue resources = prPdfFileResolve(in.file, &in.scope.resources);
    if (resources.kind != PrPdfKind_Dictionary)
        return kPrPdfObjectNone;
    const PrPdfValue* map = prPdfDictionaryFind(&resources, prPdfResourceName(category));
    if (map == nullptr)
        return kPrPdfObjectNone;
    PrPdfValue dictionary = prPdfFileResolve(in.file, map);
    const PrPdfValue* value = prPdfDictionaryFind(&dictionary, key);
    return value != nullptr && value->kind == PrPdfKind_Reference ? value->reference.number : kPrPdfObjectNone;
}

// ---------------------------------------------------------------------------------------------------------------------
// Paint

PrColor colorOf(Interpreter& in, const InkColor& color) {
    if (in.scope.uncolored)
        return in.scope.forced;
    return pdfColorToSrgb(*color.space, color.components, state(in).intent);
}

PrColorIntent intentFromName(PrStringView value) {
    if (value == "AbsoluteColorimetric")
        return PrColorIntent_AbsoluteColorimetric;
    if (value == "Saturation")
        return PrColorIntent_Saturation;
    if (value == "Perceptual")
        return PrColorIntent_Perceptual;
    return PrColorIntent_RelativeColorimetric;
}

PrDrawBlendMode blendFromName(PrStringView value) {
    struct Entry {
        PrStringView name;
        PrDrawBlendMode mode;
    };
    static const Entry kModes[] = {
        {"Normal", PrDrawBlendMode_Normal}, {"Compatible", PrDrawBlendMode_Normal},
        {"Multiply", PrDrawBlendMode_Multiply}, {"Screen", PrDrawBlendMode_Screen},
        {"Overlay", PrDrawBlendMode_Overlay}, {"Darken", PrDrawBlendMode_Darken},
        {"Lighten", PrDrawBlendMode_Lighten}, {"ColorDodge", PrDrawBlendMode_ColorDodge},
        {"ColorBurn", PrDrawBlendMode_ColorBurn}, {"HardLight", PrDrawBlendMode_HardLight},
        {"SoftLight", PrDrawBlendMode_SoftLight}, {"Difference", PrDrawBlendMode_Difference},
        {"Exclusion", PrDrawBlendMode_Exclusion}, {"Hue", PrDrawBlendMode_Hue},
        {"Saturation", PrDrawBlendMode_Saturation}, {"Color", PrDrawBlendMode_Color},
        {"Luminosity", PrDrawBlendMode_Luminosity},
    };
    for (const Entry& entry : kModes) {
        if (entry.name == value)
            return entry.mode;
    }
    return PrDrawBlendMode_Normal;
}

// Opens a group of the soft mask in force, if there is one, around what a painting operator records.
bool beginMasked(Interpreter& in) {
    uint32_t mask = state(in).mask;
    if (mask == kNoMask)
        return false;
    PrDrawLayer layer = prDrawLayerDefault();
    layer.mask = &in.masks.data[mask].mask;
    layer.isolated = true;
    prDrawPushLayer(in.recorder, &layer);
    return true;
}

void endMasked(Interpreter& in, bool masked) {
    if (masked)
        prDrawPop(in.recorder);
}

// Returns the transfer function that applies to an elementary object that the state in force paints at `alpha`
// (11.7.5.2): the one in force if the object is fully opaque, and otherwise none, since the default of a display is the
// identity. `opaque` says whether the object's own source is: an image without a soft mask, or a tiling pattern whose
// cell paints only fully opaque objects. An object that is not fully opaque is counted, for the cell that holds it.
Transfer* PR_NULLABLE objectTransfer(Interpreter& in, float alpha, bool opaque) {
    const GraphicsState& gs = state(in);
    if (!opaque || alpha < 1 || gs.blend != PrDrawBlendMode_Normal || gs.mask != kNoMask || in.scope.translucent) {
        ++in.translucentObjects;
        return nullptr;
    }
    return gs.transfer;
}

// Returns `color` through `transfer`, each component clamped to [0, 1] first.
PrColor transferColor(const Transfer& transfer, PrColor color) {
    float* channels[3] = {&color.r, &color.g, &color.b};
    for (uint32_t i = 0; i < 3; ++i) {
        if (transfer.functions[i] == nullptr)
            continue;
        float x = prF32Clamp(*channels[i], 0, 1);
        float outputs[kPdfFunctionMaxOutputs];
        pdfFunctionEvaluate(*transfer.functions[i], &x, outputs);
        *channels[i] = prF32Clamp(outputs[0], 0, 1);
    }
    return color;
}

// Opens a group that applies `transfer`, if it is not null, to what an object paints, and returns whether it did.
bool beginTransfer(Interpreter& in, Transfer* PR_NULLABLE transfer) {
    if (transfer == nullptr)
        return false;
    if (transfer->filter == nullptr) {
        PrDrawFilterNode node{};
        node.kind = PrDrawFilterKind_ComponentTransfer;
        node.space = PrColorSpace_Srgb;
        node.inputs[0] = PrDrawFilterInput_Source;
        node.inputs[1] = PrDrawFilterInput_Source;
        for (uint32_t channel = 0; channel < PrDrawChannel_Count; ++channel)
            node.transfer[channel] = PrDrawTransfer{};
        for (uint32_t i = 0; i < 3; ++i) {
            if (transfer->functions[i] != nullptr)
                pdfFunctionTransfer(*transfer->functions[i], 0, in.arena, &node.transfer[i]);
        }
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        prDrawFilterBuilderAdd(builder, &node);
        transfer->filter = prDrawFilterCreate(builder);
        prDrawFilterBuilderDestroy(builder);
        in.filters.push(transfer->filter);
    }
    PrDrawLayer layer = prDrawLayerDefault();
    layer.filter = transfer->filter;
    prDrawPushLayer(in.recorder, &layer);
    return true;
}

void endTransfer(Interpreter& in, bool transferred) {
    if (transferred)
        prDrawPop(in.recorder);
}

// Returns the backdrop filter that passes what lies beneath unchanged, for a group that starts with it.
const PrDrawFilter* identityFilter(Interpreter& in) {
    if (in.identity == nullptr) {
        PrDrawFilterNode node{};
        node.kind = PrDrawFilterKind_ComponentTransfer;
        node.space = PrColorSpace_Srgb;
        node.inputs[0] = PrDrawFilterInput_Backdrop;
        node.inputs[1] = PrDrawFilterInput_Backdrop;
        for (uint32_t channel = 0; channel < PrDrawChannel_Count; ++channel)
            node.transfer[channel] = PrDrawTransfer{};
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        prDrawFilterBuilderAdd(builder, &node);
        in.identity = prDrawFilterCreate(builder);
        prDrawFilterBuilderDestroy(builder);
        in.filters.push(in.identity);
    }
    return in.identity;
}

PrAffine2 inverseOr(PrAffine2 transform) {
    PrAffine2 inverse{};
    return prAffine2Invert(transform, &inverse) ? inverse : prAffine2Identity();
}

void interpretContent(Interpreter& in, PrByteView content);

// Returns the texture source of `pixels`.
const PrTextureSource* textureOf(const PdfImagePixels& pixels) {
    PrPixelView view{pixels.pixels.data, size_t(pixels.width) * 4, PrUVec2{pixels.width, pixels.height}};
    return prTextureSourceCreateCopy(view, PrPixelFormat_Rgba8,
        pixels.opaque ? PrTextureAlpha_None : PrTextureAlpha_Straight);
}

// Writes an image brush of `source`, which spans `rect` of its brush space. Returns false if the texture has not
// arrived or there is no cache.
bool imageBrush(Interpreter& in, const PrTextureSource* source, PrRect rect, PrDrawSampling sampling, PrDrawBrush* out) {
    if (in.options.textures == nullptr) {
        if (!in.texturesMissing)
            diagnose(in, PrPdfDiagnosticKind_ResourceUnsupported, referenceOf(kPrPdfObjectNone),
                "no texture cache draws images, and they draw nothing");
        in.texturesMissing = true;
        return false;
    }
    const PrTexture* texture = nullptr;
    PrTextureCacheState cacheState = prDrawRealize(in.recorder, in.options.textures, source,
        prTextureCacheAskEncoded(0), &texture);
    // The picture that the brush is recorded into holds its texture.
    prTextureRelease(texture);
    if (cacheState != PrTextureCacheState_Ready && cacheState != PrTextureCacheState_Partial)
        return false;
    const PrTextureDesc& desc = *prTextureSourceDesc(source);
    PrRect texels{0, 0, float(desc.extent.x), float(desc.extent.y)};
    *out = prDrawBrushImage(prDrawSourceTexture(texture, texels, 0), rect, sampling);
    return true;
}

// The sampling of an image drawn on the unit square of user space: interpolated if it asks to be or it is minified, and
// otherwise each texel a square, as an image that does not interpolate shows (8.9.5.3).
PrDrawSampling samplingOf(Interpreter& in, uint32_t width, uint32_t height, bool interpolate) {
    PrAffine2 ctm = state(in).ctm;
    float across = prF32Hypot(ctm.a, ctm.b);
    float down = prF32Hypot(ctm.c, ctm.d);
    if (across < float(width) || down < float(height))
        return PrDrawSampling_Mipmap;
    return interpolate ? PrDrawSampling_Linear : PrDrawSampling_Nearest;
}

// A paint of the fill or the stroke: a color, or a brush whose storage it holds.
struct Paint {
    PrDrawPaint paint;
    PrDrawBrush brush;
    RawArray<PrDrawColorStop> stops;
    const PrDrawPicture* PR_NULLABLE tile; // the picture of a tiling pattern's tile, which the brush draws
    bool background;                       // a shading pattern's background is painted first, in `backgroundColor`
    PrColor backgroundColor;
    bool none;                          // paints nothing
    bool translucent;                   // a tiling pattern whose cell paints an object that is not fully opaque
    Transfer* PR_NULLABLE transfer;     // the transfer function that a group applies to the brush (beginTransfer)
};

void paintReset(Paint& paint) {
    paint.stops.reset();
    prDrawPictureRelease(paint.tile);
    paint.tile = nullptr;
}

// Writes the brush of a shading, in a space that `toCommand` maps the shading's target space into. Returns false if the
// shading paints nothing.
bool shadingBrush(Interpreter& in, const PdfShading& shading, PrAffine2 toCommand, Paint& out) {
    if (!pdfShadingIsDrawn(shading)) {
        diagnose(in, PrPdfDiagnosticKind_ResourceUnsupported, referenceOf(in.scope.markObject),
            "a mesh shading, of types 4 to 7, is not drawn yet");
        return false;
    }
    PrColorIntent intent = state(in).intent;
    if (shading.type == 1) {
        // The function is sampled over its domain at about the density of the picture's space, and the pixels are drawn
        // there with nothing outside them.
        PrAffine2 toList = prAffine2Concat(shading.matrix, state(in).ctm);
        const float* d = shading.domain;
        float across = prF32Abs(d[1] - d[0]) * prF32Hypot(toList.a, toList.b);
        float down = prF32Abs(d[3] - d[2]) * prF32Hypot(toList.c, toList.d);
        uint32_t width = uint32_t(prF32Clamp(prF32Ceil(across), 1, kMaxShadingPixels));
        uint32_t height = uint32_t(prF32Clamp(prF32Ceil(down), 1, kMaxShadingPixels));
        PdfImagePixels pixels{};
        pdfShadingPixels(shading, intent, width, height, &pixels);
        const PrTextureSource* source = textureOf(pixels);
        pdfImagePixelsReset(pixels);
        PrRect rect{prF32Min(d[0], d[1]), prF32Min(d[2], d[3]), prF32Max(d[0], d[1]), prF32Max(d[2], d[3])};
        bool ok = imageBrush(in, source, rect, PrDrawSampling_Linear, &out.brush);
        prTextureSourceRelease(source);
        if (!ok)
            return false;
        out.brush.image.tiles.x = PrDrawExtend_None;
        out.brush.image.tiles.y = PrDrawExtend_None;
        out.brush.transform = prAffine2Concat(shading.matrix, toCommand);
    } else {
        if (!pdfShadingBrush(shading, intent, out.stops, &out.brush))
            return false;
        out.brush.transform = toCommand;
    }
    out.paint.brush = &out.brush;
    return true;
}

// Writes the tile of a tiling pattern (8.7.3.1) into `out`'s brush, whose pattern space `toCommand` maps into the
// command's space. An uncolored pattern's cell paints `color`.
bool tilingBrush(Interpreter& in, const PrPdfValue& pattern, uint32_t object, PrAffine2 toCommand, bool uncolored,
    PrColor color, Paint& out);

// Writes the paint of `color` at `alpha`, in a command drawn in user space, by which an elementary object is painted. A
// transfer function that applies to it applies to a color here, and to a brush through `out.transfer`.
void paintOf(Interpreter& in, const InkColor& color, float alpha, Paint& out) {
    out = Paint{};
    PrAffine2 ctm = state(in).ctm;
    PrColorIntent intent = state(in).intent;
    out.paint.blendMode = state(in).blend;
    if (color.space->family != PdfColorFamily_Pattern || in.scope.uncolored) {
        PrColor c = colorOf(in, color);
        if (const Transfer* transfer = objectTransfer(in, alpha, true))
            c = transferColor(*transfer, c);
        c.a *= alpha;
        out.paint.color = prColor16FromColor(c);
        return;
    }
    out.none = true;
    PrPdfValue pattern = color.pattern;
    if (pattern.kind != PrPdfKind_Dictionary && pattern.kind != PrPdfKind_Stream)
        return;
    PrPdfFile* file = in.file;
    PrAffine2 matrix = prAffine2Identity();
    pdfDocumentMatrix(file, pdfDocumentGet(file, pattern, "Matrix"), &matrix);
    // Pattern space maps to the default space of the content that paints (8.7.3.1), and from there to user space.
    PrAffine2 toCommand = prAffine2Concat(prAffine2Concat(matrix, in.scope.base), inverseOr(ctm));
    PrPdfValue type = pdfDocumentGet(file, pattern, "PatternType");
    if (type.kind == PrPdfKind_Integer && type.integer == 2) {
        const PdfShading* shading = pdfShadingCreate(colorContext(in), pdfDocumentGet(file, pattern, "Shading"), in.arena);
        if (shading == nullptr) {
            diagnose(in, PrPdfDiagnosticKind_ResourceDamaged, referenceOf(in.scope.markObject),
                "a shading pattern's shading is damaged, and paints nothing");
            return;
        }
        if (!shadingBrush(in, *shading, toCommand, out))
            return;
        if (shading->hasBackground) {
            out.background = true;
            out.backgroundColor = pdfShadingBackground(*shading, intent);
            out.backgroundColor.a *= alpha;
        }
    } else if (type.kind == PrPdfKind_Integer && type.integer == 1 && pattern.kind == PrPdfKind_Stream) {
        PrPdfValue paintType = pdfDocumentGet(file, pattern, "PaintType");
        bool uncolored = paintType.kind == PrPdfKind_Integer && paintType.integer == 2;
        PrColor tint{};
        if (uncolored) {
            if (color.space->base == nullptr) {
                diagnose(in, PrPdfDiagnosticKind_ResourceDamaged, referenceOf(in.scope.markObject),
                    "an uncolored pattern is painted in a Pattern space without a base space, and paints nothing");
                return;
            }
            tint = pdfColorToSrgb(*color.space->base, color.components, intent);
        }
        if (!tilingBrush(in, pattern, color.patternObject, toCommand, uncolored, tint, out))
            return;
    } else {
        diagnose(in, PrPdfDiagnosticKind_ResourceDamaged, referenceOf(in.scope.markObject),
            "a pattern is of no pattern type, and paints nothing");
        return;
    }
    out.brush.opacity *= alpha;
    out.none = false;
    out.transfer = objectTransfer(in, alpha, !out.translucent);
}

PrDrawStroke strokeOf(const GraphicsState& gs) {
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = gs.lineWidth;
    stroke.shape.miterLimit = gs.miterLimit;
    stroke.shape.join = gs.join;
    stroke.shape.startCap = gs.cap;
    stroke.shape.endCap = gs.cap;
    stroke.shape.dashCap = gs.cap;
    if (gs.dashCount != 0) {
        stroke.shape.dashes = gs.dashes;
        stroke.shape.dashCount = gs.dashCount;
        stroke.shape.dashOffset = gs.dashPhase;
    }
    return stroke;
}

// The most dashes that a stroke cuts from its contours as they are. A path whose contours could cut more is first cut
// to its runs near the area drawn, whose dashes are the ones that can show.
constexpr double kMaxPathDashes = 10000;

// A run of a dashed stroke's contour, which starts `offset` into the dash pattern.
struct DashRun {
    PrPath* path;
    float offset;
};

// Returns the length of the lines through the points of `path` in turn, contour by contour, which bounds the length of
// its contours, as no curve is longer than the lines through its control points.
double controlLength(const PrPath* path) {
    const PrPathVerb* verbs = prPathVerbs(path);
    const PrVec2* points = prPathPoints(path);
    double length = 0;
    PrVec2 start{};
    PrVec2 last{};
    uint32_t p = 0;
    auto to = [&](PrVec2 point) {
        double dx = double(point.x) - double(last.x);
        double dy = double(point.y) - double(last.y);
        length += prF64Sqrt(dx * dx + dy * dy);
        last = point;
    };
    for (uint32_t i = 0; i < prPathVerbCount(path); ++i) {
        switch (verbs[i]) {
            case PrPathVerb_Move:
                start = last = points[p++];
                break;
            case PrPathVerb_Line:
                to(points[p++]);
                break;
            case PrPathVerb_Quad:
                to(points[p++]);
                to(points[p++]);
                break;
            case PrPathVerb_Cubic:
                to(points[p++]);
                to(points[p++]);
                to(points[p++]);
                break;
            case PrPathVerb_Close:
                to(start);
                break;
        }
    }
    return length;
}

// Clips the line from `a` to `b` to `rect` (Liang and Barsky), and writes the parameters of the part within it to `t0`
// and `t1`. Returns false if no part is within.
bool clipLine(PrDVec2 a, PrDVec2 b, PrRect rect, double* t0, double* t1) {
    double dx = b.x - a.x;
    double dy = b.y - a.y;
    double p[4] = {-dx, dx, -dy, dy};
    double q[4] = {a.x - double(rect.left), double(rect.right) - a.x, a.y - double(rect.top), double(rect.bottom) - a.y};
    *t0 = 0;
    *t1 = 1;
    for (uint32_t i = 0; i < 4; ++i) {
        if (p[i] == 0) {
            if (q[i] < 0)
                return false;
            continue;
        }
        double t = q[i] / p[i];
        if (p[i] < 0)
            *t0 = t > *t0 ? t : *t0;
        else
            *t1 = t < *t1 ? t : *t1;
    }
    return *t0 <= *t1;
}

// Appends to `runs` the runs of the contours of `path`, in user space, that the dashed stroke of `gs` could show within
// the area drawn, each with the offset into the pattern of its start along its contour, and returns true; or returns
// false if the path's contours are too short to need it (kMaxPathDashes). Curves are flattened to within a tenth of a
// unit of the picture's space. Lengths along a contour are measured in double precision, so that the dashes of a run
// fall where they fall along the whole contour.
bool cutDashes(Interpreter& in, const PrPath* path, const GraphicsState& gs, RawArray<DashRun>& runs) {
    double sum = 0;
    for (uint32_t i = 0; i < gs.dashCount; ++i)
        sum += double(gs.dashes[i]);
    double period = gs.dashCount % 2 != 0 ? 2 * sum : sum;
    if (controlLength(path) / period <= kMaxPathDashes)
        return false;
    // The area drawn in user space, widened by how far a stroke reaches from its path: half its width, by the miter
    // limit at a join, or a hairline's pixel. A run ends beyond it, where its cap does not show.
    PrAffine2 ctm = gs.ctm;
    float scale = prF32Sqrt(prF32Abs(ctm.a * ctm.d - ctm.b * ctm.c));
    float pixel = scale > 0 ? 1 / scale : 1;
    float reach = gs.lineWidth * prF32Max(gs.miterLimit, 1) + 2 * pixel;
    PrRect visible = prAffine2MapRect(inverseOr(ctm), in.scope.area);
    visible = PrRect{visible.left - reach, visible.top - reach, visible.right + reach, visible.bottom + reach};

    PrPathPolyline polyline{};
    prPathFlatten(path, prAffine2Identity(), pixel / 10, PrPathFlattening_Inside, &polyline);
    for (uint32_t c = 0; c < polyline.contourCount; ++c) {
        uint32_t first = polyline.contours[c];
        uint32_t end = prPathPolylineContourEnd(&polyline, c);
        bool closed = prPathPolylineContourIsClosed(&polyline, c);
        uint32_t segments = end - first - 1 + (closed ? 1 : 0);
        double along = 0;
        PrPath* run = nullptr;
        for (uint32_t s = 0; s < segments; ++s) {
            PrVec2 from = polyline.points[first + s];
            PrVec2 to = polyline.points[first + (s + 1) % (end - first)];
            PrDVec2 a{double(from.x), double(from.y)};
            PrDVec2 b{double(to.x), double(to.y)};
            double length = prF64Sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y));
            double t0 = 0;
            double t1 = 0;
            if (clipLine(a, b, visible, &t0, &t1)) {
                auto at = [&](double t) {
                    return PrVec2{float(a.x + (b.x - a.x) * t), float(a.y + (b.y - a.y) * t)};
                };
                if (run == nullptr || t0 > 0) {
                    run = prPathCreate();
                    prPathMoveTo(run, at(t0));
                    double offset = prF64Fmod(double(gs.dashPhase) + along + length * t0, period);
                    runs.push(DashRun{run, float(offset)});
                }
                prPathLineTo(run, at(t1));
                if (t1 < 1)
                    run = nullptr;
            } else {
                run = nullptr;
            }
            along += length;
        }
    }
    prPathPolylineReset(&polyline);
    return true;
}

// Records `path`, in user space, filled by `rule` or stroked, in the paint of the fill or the stroke.
void drawPath(Interpreter& in, const PrPath* path, PrPathFillRule rule, bool stroke) {
    if (in.hidden != 0)
        return;
    // A pattern's cell is interpreted on the stack of states, which may move this state, so it is copied.
    GraphicsState gs = state(in);
    Paint paint{};
    paintOf(in, stroke ? gs.stroke : gs.fill, stroke ? gs.strokeAlpha : gs.fillAlpha, paint);
    if (paint.none) {
        paintReset(paint);
        return;
    }
    PrDrawStroke shape = strokeOf(gs);
    bool masked = beginMasked(in);
    bool transferred = beginTransfer(in, paint.transfer);
    // A width of zero is the thinnest line (8.4.3.2): a hairline of one unit of the page's space, a pixel. A line
    // narrower than that is drawn as one too, as scan conversion paints every pixel that a shape touches (10.7.4). It
    // is stroked in the picture's space, its dashes mapped there.
    PrAffine2 toPage = prAffine2Concat(gs.ctm, in.scope.toPage);
    float scale = prF32Sqrt(prF32Abs(toPage.a * toPage.d - toPage.b * toPage.c));
    bool hairline = stroke && gs.lineWidth * scale < 1;
    float toList = prF32Sqrt(prF32Abs(gs.ctm.a * gs.ctm.d - gs.ctm.b * gs.ctm.c));
    float listDashes[kMaxDashes];
    if (hairline) {
        PrAffine2 list = in.scope.toPage;
        float listScale = prF32Sqrt(prF32Abs(list.a * list.d - list.b * list.c));
        shape.shape.width = listScale > 0 ? 1 / listScale : 1;
        for (uint32_t i = 0; i < gs.dashCount; ++i)
            listDashes[i] = gs.dashes[i] * toList;
        shape.shape.dashes = gs.dashCount != 0 ? listDashes : nullptr;
        if (paint.paint.brush != nullptr)
            paint.brush.transform = prAffine2Concat(paint.brush.transform, gs.ctm);
    }
    if (stroke)
        paint.paint.stroke = &shape;
    auto record = [&](const PrPath* recorded, float dashOffset) {
        shape.shape.dashOffset = hairline ? dashOffset * toList : dashOffset;
        if (hairline) {
            PrPath* mapped = prPathClone(recorded);
            prPathTransform(mapped, gs.ctm);
            drawPathShape(in.recorder, mapped, rule, paint.paint);
            prPathDestroy(mapped);
            return;
        }
        pushTransform(in.recorder, gs.ctm);
        if (paint.background) {
            PrDrawPaint background{.color = prColor16FromColor(paint.backgroundColor), .blendMode = gs.blend};
            if (stroke)
                background.stroke = &shape;
            drawPathShape(in.recorder, recorded, rule, background);
        }
        drawPathShape(in.recorder, recorded, rule, paint.paint);
        prDrawPop(in.recorder);
    };
    RawArray<DashRun> runs;
    if (stroke && gs.dashCount != 0 && cutDashes(in, path, gs, runs)) {
        for (const DashRun& run : runs) {
            record(run.path, run.offset);
            prPathDestroy(run.path);
        }
        runs.reset();
    } else {
        record(path, gs.dashPhase);
    }
    endTransfer(in, transferred);
    endMasked(in, masked);
    paintReset(paint);
}

// Ends the path: paints it as `fill` and `stroke` say, applies the clip that W or W* set, and starts a new path.
void endPath(Interpreter& in, bool fill, PrPathFillRule rule, bool stroke) {
    if (prPathVerbCount(in.path) != 0) {
        // A fill and stroke in one operator are one object, a non-isolated knockout group (11.7.4.4), so that the
        // stroke composites with the backdrop and not with the fill. Opaque normal painting has no need of one.
        const GraphicsState& gs = state(in);
        bool grouped = fill && stroke && in.hidden == 0 &&
            (gs.fillAlpha < 1 || gs.strokeAlpha < 1 || gs.blend != PrDrawBlendMode_Normal || gs.mask != kNoMask);
        if (grouped) {
            PrDrawLayer layer = prDrawLayerDefault();
            layer.knockout = true;
            prDrawPushLayer(in.recorder, &layer);
        }
        if (fill)
            drawPath(in, in.path, rule, false);
        if (stroke)
            drawPath(in, in.path, rule, true);
        if (grouped)
            prDrawPop(in.recorder);
        if (in.clipPending)
            pushClip(in, in.path, in.clipRule);
    } else if (in.clipPending) {
        // A clip to an empty path clips everything (8.5.4).
        PrPath* empty = prPathCreate();
        prPathAddRect(empty, PrRect{0, 0, 0, 0});
        pushClip(in, empty, PrPathFillRule_NonZero);
        prPathDestroy(empty);
    }
    in.clipPending = false;
    prPathClear(in.path);
    in.hasPoint = false;
}

// ---------------------------------------------------------------------------------------------------------------------
// Images

// Draws `pixels` on the unit square of user space, the first row at the top, through `transfer` if it is not null. A
// stencil mask that paints a pattern applies the pattern's transfer function instead.
void drawPixels(Interpreter& in, const PrTextureSource* source, uint32_t width, uint32_t height, bool interpolate,
        bool stencil, Transfer* PR_NULLABLE transfer) {
    GraphicsState gs = state(in);
    PrDrawBrush brush{};
    if (!imageBrush(in, source, PrRect{0, 0, 1, 1}, samplingOf(in, width, height, interpolate), &brush))
        return;
    brush.opacity = gs.fillAlpha;
    // The unit square's top row is at y = 1 of user space (8.9.4).
    PrAffine2 flip{1, 0, 0, -1, 0, 1};
    bool masked = beginMasked(in);
    if (stencil && gs.fill.space->family == PdfColorFamily_Pattern && !in.scope.uncolored) {
        // A stencil mask paints a pattern through itself: the pattern fills the square in a group that the mask cuts.
        Paint paint{};
        paintOf(in, gs.fill, gs.fillAlpha, paint);
        if (!paint.none) {
            bool transferred = beginTransfer(in, paint.transfer);
            PrDrawBrush maskBrush = brush;
            maskBrush.opacity = 1;
            maskBrush.transform = prAffine2Concat(maskBrush.transform, prAffine2Concat(flip, gs.ctm));
            PrDrawMask mask{.brush = maskBrush, .mode = PrDrawMaskMode_Alpha, .space = PrColorSpace_Srgb};
            PrDrawLayer layer = prDrawLayerDefault();
            layer.mask = &mask;
            prDrawPushLayer(in.recorder, &layer);
            pushTransform(in.recorder, gs.ctm);
            prDrawShape(in.recorder, prDrawGeometryRect(PrRect{0, 0, 1, 1}), paint.paint);
            prDrawPop(in.recorder);
            prDrawPop(in.recorder);
            endTransfer(in, transferred);
        }
        paintReset(paint);
        endMasked(in, masked);
        return;
    }
    bool transferred = beginTransfer(in, transfer);
    pushTransform(in.recorder, prAffine2Concat(flip, gs.ctm));
    PrDrawPaint paint{.brush = &brush, .blendMode = gs.blend};
    prDrawShape(in.recorder, prDrawGeometryRect(PrRect{0, 0, 1, 1}), paint);
    prDrawPop(in.recorder);
    endTransfer(in, transferred);
    endMasked(in, masked);
}

// Returns true if the boolean `key` of `dictionary` is true.
bool flagOf(Interpreter& in, const PrPdfValue& dictionary, PrStringView key) {
    PrPdfValue value = pdfDocumentGet(in.file, dictionary, key);
    return value.kind == PrPdfKind_Boolean && value.boolean;
}

// Reduces `pixels` along each axis that is larger than a texture can be (prTextureLimitsDefault) to that extent, which
// a renderer could not draw otherwise.
void fitPixels(PdfImagePixels& pixels) {
    uint32_t most = prTextureLimitsDefault().extent;
    if (pixels.width <= most && pixels.height <= most)
        return;
    uint32_t width = pixels.width < most ? pixels.width : most;
    uint32_t height = pixels.height < most ? pixels.height : most;
    RawArray<uint8_t> reduced;
    reduced.resize(width * height * 4);
    prImageResize(PrPixelView{pixels.pixels.data, size_t(pixels.width) * 4, PrUVec2{pixels.width, pixels.height}},
        PrPixels{reduced.data, size_t(width) * 4, PrUVec2{width, height}});
    pixels.pixels.reset();
    pixels.pixels = reduced;
    pixels.width = width;
    pixels.height = height;
}

// Returns the key of the texture of an image (PdfDocumentImage): the image object `object`, or the inline image whose
// content hashes to `content`; the color of a stencil mask; the rendering intent; and the default color spaces that the
// resources give the device spaces (8.6.5.6), by where the file holds them.
uint64_t imageKey(Interpreter& in, uint32_t object, uint64_t content, PrColor16 color, PrColorIntent intent) {
    PR_NO_PADDING_BEGIN
    struct Key {
        uint64_t defaults[3];           // the addresses of the spaces, in 64 bits on every target
        uint64_t content;
        PrColor16 color;
        uint32_t object;
        uint32_t intent;
    };
    PR_NO_PADDING_END
    Key key{.defaults = {}, .content = content, .color = color, .object = object, .intent = intent};
    PrPdfValue spaces = pdfDocumentGet(in.file, in.scope.resources, "ColorSpace");
    const PrStringView names[] = {"DefaultGray", "DefaultRGB", "DefaultCMYK"};
    for (uint32_t i = 0; i < countOf(names); ++i) {
        PrPdfValue space = pdfDocumentGet(in.file, spaces, names[i]);
        key.defaults[i] = space.kind != PrPdfKind_Null ? uint64_t(uintptr_t(space.items)) : 0;
    }
    return prHashBytes(&key, sizeof(key), 0);
}

// Draws the image `image`, which is object `object`, or an inline image whose content hashes to `content`. The document
// keeps the texture of either, so that it is decoded once for every page and every draw of a page that shows it, and
// once for an inline image that a content repeats.
void drawImage(Interpreter& in, const PrPdfValue& image, uint32_t object, uint64_t content) {
    GraphicsState gs = state(in);
    bool stencil = flagOf(in, image, "ImageMask");
    // A Type 3 glyph's shape draws a stencil mask, which paints the text's color, and no other image (Table 111).
    if (!stencil && in.scope.shapeOnly)
        return;
    // A stencil mask takes the fill's color, which its cached texture is keyed by. A transfer function applies to that
    // color, and to any other image's pixels through a group.
    bool solid = gs.fill.space->family != PdfColorFamily_Pattern || in.scope.uncolored;
    PrColor fill = solid ? colorOf(in, gs.fill) : PrColor{0, 0, 0, 1};
    Transfer* transfer = nullptr;
    if (!stencil) {
        PrPdfValue inData = pdfDocumentGet(in.file, image, "SMaskInData");
        bool softMasked = pdfDocumentGet(in.file, image, "SMask").kind == PrPdfKind_Stream ||
            (inData.kind == PrPdfKind_Integer && inData.integer != 0);
        transfer = objectTransfer(in, gs.fillAlpha, !softMasked);
    } else if (solid) {
        if (const Transfer* applied = objectTransfer(in, gs.fillAlpha, true))
            fill = transferColor(*applied, fill);
    }
    // An image that is neither an object nor inline has no identity to keep its texture by.
    const bool identified = object != kPrPdfObjectNone || content != 0;
    uint64_t key = imageKey(in, object, content, prColor16FromColor(fill), gs.intent);
    PdfDocumentImage kept{};
    if (identified && pdfDocumentFindImage(*in.document, key, &kept)) {
        drawPixels(in, kept.source, kept.width, kept.height, kept.interpolate, stencil, transfer);
        prTextureSourceRelease(kept.source);
        return;
    }
    PdfImageContext context{colorContext(in), in.options.codec, in.options.diagnostics, gs.intent};
    PdfImagePixels pixels{};
    if (!pdfImageDecode(context, image, referenceOf(object), &pixels)) {
        pdfImagePixelsReset(pixels);
        return;
    }
    if (pixels.stencil) {
        uint8_t rgb[3] = {
            uint8_t(prF32Clamp(fill.r, 0, 1) * 255 + 0.5f),
            uint8_t(prF32Clamp(fill.g, 0, 1) * 255 + 0.5f),
            uint8_t(prF32Clamp(fill.b, 0, 1) * 255 + 0.5f),
        };
        for (uint32_t i = 0; i < pixels.width * pixels.height; ++i) {
            for (uint32_t c = 0; c < 3; ++c)
                pixels.pixels.data[size_t(i) * 4 + c] = rgb[c];
        }
    }
    fitPixels(pixels);
    const PrTextureSource* source = textureOf(pixels);
    if (identified) {
        pdfDocumentKeepImage(*in.document, PdfDocumentImage{
            .key = key,
            .source = source,
            .width = pixels.width,
            .height = pixels.height,
            .interpolate = pixels.interpolate,
        });
    }
    drawPixels(in, source, pixels.width, pixels.height, pixels.interpolate, pixels.stencil, transfer);
    prTextureSourceRelease(source);
    pdfImagePixelsReset(pixels);
}

// The full names of an inline image's abbreviated keys (ISO 32000-2, Table 91).
struct Abbreviation {
    PrStringView abbreviated;
    PrStringView full;
};
constexpr Abbreviation kInlineKeys[] = {
    {"BPC", "BitsPerComponent"}, {"CS", "ColorSpace"}, {"D", "Decode"}, {"DP", "DecodeParms"}, {"F", "Filter"},
    {"H", "Height"}, {"IM", "ImageMask"}, {"I", "Interpolate"}, {"W", "Width"}, {"L", "Length"},
};

void drawInlineImage(Interpreter& in, const PrPdfOperation& op) {
    if (op.image.kind != PrPdfKind_Dictionary)
        return;
    // The image is a stream of its dictionary, with its keys in full, and its data.
    PrPdfEntry* entries = in.arena.alloc<PrPdfEntry>(op.image.count);
    for (uint32_t i = 0; i < op.image.count; ++i) {
        entries[i] = op.image.entries[i];
        for (const Abbreviation& abbreviation : kInlineKeys) {
            if (entries[i].key == abbreviation.abbreviated)
                entries[i].key = abbreviation.full;
        }
    }
    PrPdfStream* stream = in.arena.allocZeroed<PrPdfStream>();
    stream->dictionary = prPdfValueFromEntries(entries, op.image.count);
    stream->data = op.imageData;
    stream->offset = kPrPdfOffsetNone;
    // The image's content: its dictionary as written, its data, and the resources that name its color space.
    PrTextBuffer written = {};
    prPdfValueWrite(&op.image, &written);
    const PrStringView dictionary = prTextBufferView(&written);
    const void* resources = in.scope.resources.items;
    uint64_t content = prHashBytes(dictionary.data, dictionary.size, 0);
    content = prHashBytes(op.imageData.data, op.imageData.size, content);
    content = prHashBytes(&resources, sizeof(resources), content);
    prTextBufferReset(&written);
    drawImage(in, prPdfValueFromStream(stream), kPrPdfObjectNone, content);
}

// ---------------------------------------------------------------------------------------------------------------------
// Forms, patterns and soft masks

// Returns the content of `value`, a stream or an array of streams, decoded and joined by white space, which the caller
// releases. Diagnoses data that does not decode.
const PrBlob* PR_NULLABLE contentOf(Interpreter& in, const PrPdfValue& value, uint32_t object) {
    PrPdfValue resolved = prPdfFileResolve(in.file, &value);
    if (resolved.kind == PrPdfKind_Stream) {
        PrPdfStreamData data{};
        PrStatus status = prPdfStreamDecode(in.file, &resolved, &data);
        if (data.filter != PrPdfFilter_None) {
            diagnose(in, PrPdfDiagnosticKind_ContentDamaged, referenceOf(object),
                "a content stream is filtered by an image codec, and draws nothing");
            prBlobRelease(data.data);
            return nullptr;
        }
        if (status != PrStatus_Ok && data.data != nullptr)
            diagnose(in, PrPdfDiagnosticKind_ContentDamaged, referenceOf(object),
                "a content stream does not decode whole, and what decoded is drawn");
        return data.data;
    }
    if (resolved.kind != PrPdfKind_Array)
        return nullptr;
    // The streams of an array are one content, split at token boundaries (7.8.2).
    RawArray<uint8_t> joined;
    for (uint32_t i = 0; i < resolved.count; ++i) {
        PrPdfValue part = prPdfFileResolve(in.file, &resolved.items[i]);
        const PrBlob* blob = part.kind == PrPdfKind_Stream ? contentOf(in, part, object) : nullptr;
        if (blob != nullptr) {
            PrByteView bytes = prBlobBytes(blob);
            joined.append(bytes.data, uint32_t(bytes.size));
            prBlobRelease(blob);
        }
        joined.push('\n');
    }
    const PrBlob* blob = prBlobCopy(PrByteView{joined.data, joined.count});
    joined.reset();
    return blob;
}

// Returns true if `object` is being drawn, which draws it again inside itself, and diagnoses it.
bool loops(Interpreter& in, uint32_t object) {
    if (in.depth >= kPdfDocumentMaxDepth) {
        diagnose(in, PrPdfDiagnosticKind_ResourceDamaged, referenceOf(object),
            "forms, patterns and soft masks nest too deep, and the deepest draws nothing");
        return true;
    }
    if (object == kPrPdfObjectNone)
        return false;
    for (uint32_t drawing : in.forms) {
        if (drawing == object) {
            diagnose(in, PrPdfDiagnosticKind_ResourceDamaged, referenceOf(object),
                "a form or a pattern draws itself, and draws nothing inside itself");
            return true;
        }
    }
    return false;
}

// What a scope draws into, besides its resources and its state: the area of the picture's space that it draws within,
// the picture's space in the page's (Scope::toPage), the color of an uncolored pattern's cell, whether it is a Type 3
// glyph's shape (Scope::shapeOnly), and whether it is a group painted with alpha, a blend mode or a soft mask.
struct ScopeFrame {
    PrRect area;
    PrAffine2 toPage;
    bool uncolored;
    PrColor forced;
    bool shapeOnly;
    bool translucent;
};

// Interprets `content` in a new scope with `resources`, from the graphics state `initial`, into `frame`, and closes
// what it leaves open.
void interpretScoped(Interpreter& in, PrByteView content, const PrPdfValue& resources, uint32_t markObject,
        const GraphicsState& initial, const ScopeFrame& frame) {
    PrRect area = frame.area;
    bool uncolored = frame.uncolored;
    PrColor forced = frame.forced;
    Scope saved = in.scope;
    PrPath* savedPath = in.path;
    bool savedText = in.inText;
    in.path = prPathCreate();
    in.hasPoint = false;
    in.clipPending = false;
    in.inText = false;
    // A content without resources of its own takes those of the content around it, as writers that rely on it intend.
    PrPdfValue own = prPdfFileResolve(in.file, &resources);
    in.scope.resources = own.kind == PrPdfKind_Dictionary ? own : saved.resources;
    in.scope.markObject = markObject;
    in.scope.base = initial.ctm;
    in.scope.area = area;
    in.scope.uncolored = uncolored || saved.uncolored;
    in.scope.forced = uncolored ? forced : saved.forced;
    in.scope.shapeOnly = frame.shapeOnly || saved.shapeOnly;
    in.scope.translucent = frame.translucent || saved.translucent;
    in.scope.toPage = frame.toPage;
    in.scope.stackBase = in.stack.count;
    in.scope.stateBase = in.states.count;
    in.scope.marksBase = in.marks.count;
    in.states.push(initial);
    uint32_t savedHidden = in.hidden;
    ++in.depth;
    interpretContent(in, content);
    --in.depth;
    in.hidden = savedHidden;
    popEntriesTo(in, in.scope.stackBase);
    in.states.count = in.scope.stateBase;
    in.marks.count = in.scope.marksBase;
    prPathDestroy(in.path);
    in.path = savedPath;
    in.inText = savedText;
    in.scope = saved;
}

// The state that a form, a pattern's cell or a soft mask's group starts from: the state in force, or the initial one,
// with `ctm`. A transparency group's contents start without the group's own alpha, blend mode and soft mask (11.6.6).
GraphicsState scopedState(Interpreter& in, PrAffine2 ctm, bool fresh, bool group) {
    GraphicsState gs = fresh ? initialState(in, ctm) : state(in);
    gs.ctm = ctm;
    if (group) {
        gs.fillAlpha = 1;
        gs.strokeAlpha = 1;
        gs.blend = PrDrawBlendMode_Normal;
        gs.mask = kNoMask;
    }
    return gs;
}

PrRect boundsOf(PrRect rect, PrAffine2 transform) {
    return prAffine2MapRect(transform, rect);
}

// Draws a form XObject (8.10), which is object `object` or none.
void drawForm(Interpreter& in, const PrPdfValue& form, uint32_t object) {
    if (loops(in, object))
        return;
    PrPdfFile* file = in.file;
    PrRect bbox{};
    if (!pdfDocumentRect(file, pdfDocumentGet(file, form, "BBox"), &bbox)) {
        diagnose(in, PrPdfDiagnosticKind_ResourceDamaged, referenceOf(object), "a form has no bounding box, and draws nothing");
        return;
    }
    const PrBlob* content = contentOf(in, form, object);
    if (content == nullptr)
        return;
    PrAffine2 matrix = prAffine2Identity();
    pdfDocumentMatrix(file, pdfDocumentGet(file, form, "Matrix"), &matrix);
    GraphicsState gs = state(in);
    PrAffine2 ctm = prAffine2Concat(matrix, gs.ctm);
    PrPdfValue group = pdfDocumentGet(file, form, "Group");
    PrPdfValue subtype = pdfDocumentGet(file, group, "S");
    bool transparency = group.kind == PrPdfKind_Dictionary && prPdfValueIsName(&subtype, "Transparency");
    PrRect bounds = boundsOf(bbox, ctm);

    // The form's bounding box clips it, at the level of a state saved around it.
    in.states.push(gs);
    uint32_t stackBase = in.stack.count;
    pushClipRect(in, bbox, ctm);
    in.forms.push(object);
    GraphicsState initial = scopedState(in, ctm, false, transparency);
    // A group painted other than fully opaquely leaves the objects in it not fully opaque (11.7.5.2).
    ScopeFrame frame{.area = bounds, .toPage = in.scope.toPage};
    frame.translucent = transparency && (gs.fillAlpha < 1 || gs.blend != PrDrawBlendMode_Normal || gs.mask != kNoMask);
    PrPdfValue resources = pdfDocumentGet(file, form, "Resources");
    if (!transparency) {
        interpretScoped(in, prBlobBytes(content), resources, object, initial, frame);
    } else {
        PrPdfValue isolated = pdfDocumentGet(file, group, "I");
        PrPdfValue knockout = pdfDocumentGet(file, group, "K");
        PrDrawLayer drawGroup = prDrawLayerDefault();
        drawGroup.bounds = bounds;
        drawGroup.opacity = gs.fillAlpha;
        drawGroup.blendMode = gs.blend;
        drawGroup.isolated = isolated.kind == PrPdfKind_Boolean && isolated.boolean;
        drawGroup.knockout = knockout.kind == PrPdfKind_Boolean && knockout.boolean;
        // A non-isolated group's contents composite with its backdrop, and its result is that, the backdrop's share
        // removed, composited with the group's alpha (11.4.4). For a group of the normal blend mode that is the
        // backdrop interpolated toward the contents over it by the alpha, which a layer that starts with what lies
        // beneath gives where that is opaque or clear. A group of another blend mode, or a knockout group, starts
        // clear.
        if (!drawGroup.isolated && !drawGroup.knockout && gs.blend == PrDrawBlendMode_Normal &&
                (gs.fillAlpha < 1 || gs.mask != kNoMask)) {
            drawGroup.backdrop = identityFilter(in);
            in.readsBackdrop = true;
        }
        if (drawGroup.isolated) {
            // An isolated group's contents see none of what lies beneath it (11.4.5), which a backdrop within reads
            // unless the group is a root of backdrops. The contents are recorded first, to learn whether one reads.
            bool outerReads = in.readsBackdrop;
            in.readsBackdrop = false;
            PrDrawRecorder* outer = beginPicture(in);
            interpretScoped(in, prBlobBytes(content), resources, object, initial, frame);
            const PrDrawPicture* contents = finishPicture(in, outer);
            drawGroup.backdropRoot = in.readsBackdrop;
            in.readsBackdrop = outerReads;
            if (gs.mask != kNoMask)
                drawGroup.mask = &in.masks.data[gs.mask].mask;
            prDrawPushLayer(in.recorder, &drawGroup);
            prDrawEmbed(in.recorder, contents, PrDVec2{0, 0});
            prDrawPop(in.recorder);
            prDrawPictureRelease(contents);
        } else {
            if (gs.mask != kNoMask)
                drawGroup.mask = &in.masks.data[gs.mask].mask;
            prDrawPushLayer(in.recorder, &drawGroup);
            interpretScoped(in, prBlobBytes(content), resources, object, initial, frame);
            prDrawPop(in.recorder);
        }
    }
    in.forms.pop();
    popEntriesTo(in, stackBase);
    in.states.pop();
    prBlobRelease(content);
}

// Builds the soft mask that the dictionary `mask` of an ExtGState defines (11.6.5.1), in the space of `ctm`, and
// returns its index in the draw's masks, or kNoMask if it is damaged.
uint32_t buildMask(Interpreter& in, const PrPdfValue& mask, uint32_t object) {
    PrPdfFile* file = in.file;
    PrPdfValue subtype = pdfDocumentGet(file, mask, "S");
    bool luminosity = prPdfValueIsName(&subtype, "Luminosity");
    if (!luminosity && !prPdfValueIsName(&subtype, "Alpha")) {
        diagnose(in, PrPdfDiagnosticKind_ResourceDamaged, referenceOf(object), "a soft mask is of no type, and is ignored");
        return kNoMask;
    }
    PrPdfValue groupValue =
        prPdfDictionaryFind(&mask, "G") != nullptr ? *prPdfDictionaryFind(&mask, "G") : prPdfValueNull();
    uint32_t groupObject = groupValue.kind == PrPdfKind_Reference ? groupValue.reference.number : kPrPdfObjectNone;
    PrPdfValue group = prPdfFileResolve(file, &groupValue);
    if (group.kind != PrPdfKind_Stream || loops(in, groupObject)) {
        diagnose(in, PrPdfDiagnosticKind_ResourceDamaged, referenceOf(object), "a soft mask has no group, and is ignored");
        return kNoMask;
    }
    // The transfer function maps the group's alpha or luminosity to the mask's values (Table 142).
    PrPdfValue transferValue = pdfDocumentGet(file, mask, "TR");
    const PdfFunction* transfer = nullptr;
    if (transferValue.kind != PrPdfKind_Null && !prPdfValueIsName(&transferValue, "Identity")) {
        transfer = pdfFunctionCreate(file, transferValue, in.arena);
        if (transfer == nullptr || pdfFunctionInputs(*transfer) != 1) {
            diagnose(in, PrPdfDiagnosticKind_ResourceDamaged, referenceOf(object),
                "a soft mask's transfer function is damaged, and is the identity");
            transfer = nullptr;
        }
    }

    PrDrawRecorder* outer = beginPicture(in);
    PrRect area = in.scope.area;
    if (transfer != nullptr) {
        // A filter over the whole area derives each value, the group's alpha or the luminosity of the group over its
        // backdrop, as alpha, and passes it through the transfer function. Where the group paints nothing, the value is
        // the function's of the backdrop's (11.6.5.1).
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        prDrawFilterBuilderSetRegion(builder, area);
        PrDrawFilterInput input = PrDrawFilterInput_Source;
        if (luminosity) {
            PrDrawFilterNode matrix{};
            matrix.kind = PrDrawFilterKind_ColorMatrix;
            matrix.space = PrColorSpace_Srgb;
            matrix.inputs[0] = PrDrawFilterInput_Source;
            matrix.inputs[1] = PrDrawFilterInput_Source;
            matrix.matrix = PrAffine4{};
            matrix.matrix.m[3][0] = kPrColorLuminanceRed;
            matrix.matrix.m[3][1] = kPrColorLuminanceGreen;
            matrix.matrix.m[3][2] = kPrColorLuminanceBlue;
            input = prDrawFilterBuilderAdd(builder, &matrix);
        }
        PrDrawFilterNode node{};
        node.kind = PrDrawFilterKind_ComponentTransfer;
        node.space = PrColorSpace_Srgb;
        node.inputs[0] = input;
        node.inputs[1] = input;
        for (uint32_t channel = 0; channel < PrDrawChannel_Count; ++channel)
            node.transfer[channel] = PrDrawTransfer{};
        pdfFunctionTransfer(*transfer, 0, in.arena, &node.transfer[PrDrawChannel_A]);
        prDrawFilterBuilderAdd(builder, &node);
        const PrDrawFilter* filter = prDrawFilterCreate(builder);
        prDrawFilterBuilderDestroy(builder);
        in.filters.push(filter);
        PrDrawLayer filtered = prDrawLayerDefault();
        filtered.bounds = area;
        filtered.filter = filter;
        prDrawPushLayer(in.recorder, &filtered);
    }
    if (luminosity) {
        // The backdrop is the group's backdrop color, black by default, in the group's color space (11.6.5.1).
        PrPdfValue groupAttributes = pdfDocumentGet(file, group, "Group");
        PrPdfValue spaceValue = pdfDocumentGet(file, groupAttributes, "CS");
        const PdfColorSpace* space =
            spaceValue.kind != PrPdfKind_Null ? pdfColorSpaceCreate(colorContext(in), spaceValue) : nullptr;
        if (space == nullptr)
            space = pdfColorSpaceDevice(in.colors, PdfColorFamily_DeviceGray);
        float backdrop[kPdfColorMaxComponents];
        pdfColorSpaceInitial(*space, backdrop);
        pdfDocumentNumbers(file, pdfDocumentGet(file, mask, "BC"), backdrop, space->components);
        PrColor color = pdfColorToSrgb(*space, backdrop, state(in).intent);
        prDrawShape(in.recorder, prDrawGeometryRect(area), PrDrawPaint{.color = prColor16FromColor(color)});
    }
    // The group draws as a form whose state is the initial one in the space in force when the mask was set. Its colors
    // are the mask's values, which neither an uncolored pattern's cell nor a Type 3 glyph's shape that set the mask
    // paints over.
    in.states.push(scopedState(in, state(in).ctm, true, true));
    bool uncolored = in.scope.uncolored;
    bool shapeOnly = in.scope.shapeOnly;
    in.scope.uncolored = false;
    in.scope.shapeOnly = false;
    ++in.unshown;
    drawForm(in, group, groupObject);
    --in.unshown;
    in.scope.uncolored = uncolored;
    in.scope.shapeOnly = shapeOnly;
    in.states.pop();
    if (transfer != nullptr)
        prDrawPop(in.recorder);
    const PrDrawPicture* picture = finishPicture(in, outer);
    // The mask reads what the picture draws over the area, and is zero outside it.
    bool byLuminance = luminosity && transfer == nullptr;
    BuiltMask built{
        .mask = PrDrawMask{
            .brush = prDrawBrushImage(prDrawSourcePicture(picture, area), area, PrDrawSampling_Linear),
            .mode = PrDrawMaskMode(byLuminance ? PrDrawMaskMode_Luminance : PrDrawMaskMode_Alpha),
            .space = PrColorSpace_Srgb,
        },
        .picture = picture,
    };
    built.mask.brush.image.tiles.x = PrDrawExtend_None;
    built.mask.brush.image.tiles.y = PrDrawExtend_None;
    in.masks.push(built);
    return in.masks.count - 1;
}

bool tilingBrush(Interpreter& in, const PrPdfValue& pattern, uint32_t object, PrAffine2 toCommand, bool uncolored,
        PrColor color, Paint& out) {
    PrPdfFile* file = in.file;
    PrRect bbox{};
    double xStep = 0;
    double yStep = 0;
    if (!pdfDocumentRect(file, pdfDocumentGet(file, pattern, "BBox"), &bbox) ||
            !pdfDocumentNumber(file, pdfDocumentGet(file, pattern, "XStep"), &xStep) ||
            !pdfDocumentNumber(file, pdfDocumentGet(file, pattern, "YStep"), &yStep) || xStep == 0 || yStep == 0) {
        diagnose(in, PrPdfDiagnosticKind_ResourceDamaged, referenceOf(object),
            "a tiling pattern's bounding box or steps are missing, and it paints nothing");
        return false;
    }
    if (loops(in, object))
        return false;
    const PrBlob* content = contentOf(in, pattern, object);
    if (content == nullptr)
        return false;
    float stepX = prF32Abs(float(xStep));
    float stepY = prF32Abs(float(yStep));
    // The tile is one step from the cell's corner: the cell, clipped to its box, and as many of its neighbors as
    // overlap the tile, so that a cell larger than its step paints over the next as tiling does.
    PrRect tile{bbox.left, bbox.top, bbox.left + stepX, bbox.top + stepY};
    PrDrawRecorder* outer = beginPicture(in);
    GraphicsState initial = scopedState(in, prAffine2Identity(), true, false);
    in.states.push(initial);
    uint32_t stackBase = in.stack.count;
    pushClipRect(in, bbox, prAffine2Identity());
    in.forms.push(object);
    // The cell's objects decide whether the tile is fully opaque (11.7.5.2); its pattern space lies in the page's as
    // the command's space does.
    uint32_t translucentBefore = in.translucentObjects;
    ScopeFrame frame{
        .area = bbox,
        .toPage = prAffine2Concat(prAffine2Concat(toCommand, state(in).ctm), in.scope.toPage),
        .uncolored = uncolored,
        .forced = color,
    };
    ++in.unshown;
    interpretScoped(in, prBlobBytes(content), pdfDocumentGet(file, pattern, "Resources"), object, initial, frame);
    --in.unshown;
    out.translucent = in.translucentObjects != translucentBefore;
    in.forms.pop();
    popEntriesTo(in, stackBase);
    in.states.pop();
    const PrDrawPicture* cell = finishPicture(in, outer);
    prBlobRelease(content);

    beginPicture(in);
    float width = bbox.right - bbox.left;
    float height = bbox.bottom - bbox.top;
    int32_t across = int32_t(prF32Min(prF32Ceil(width / stepX), float(kMaxCellCopies)));
    int32_t down = int32_t(prF32Min(prF32Ceil(height / stepY), float(kMaxCellCopies)));
    for (int32_t j = -down; j <= 0; ++j) {
        for (int32_t i = -across; i <= 0; ++i)
            prDrawEmbed(in.recorder, cell, PrDVec2{double(i) * double(stepX), double(j) * double(stepY)});
    }
    prDrawPictureRelease(cell);
    const PrDrawPicture* tiles = finishPicture(in, outer);
    out.tile = tiles;
    out.brush = prDrawBrushImage(prDrawSourcePicture(tiles, tile), tile, PrDrawSampling_Linear);
    out.brush.image.tiles.x = PrDrawExtend_Repeat;
    out.brush.image.tiles.y = PrDrawExtend_Repeat;
    out.brush.transform = prAffine2Concat(out.brush.transform, toCommand);
    out.paint.brush = &out.brush;
    return true;
}

// Paints a shading over the area that the clip leaves (8.7.4.2).
void drawShading(Interpreter& in, const PrPdfValue& value, uint32_t object) {
    const PdfShading* shading = pdfShadingCreate(colorContext(in), value, in.arena);
    if (shading == nullptr) {
        diagnose(in, PrPdfDiagnosticKind_ResourceDamaged, referenceOf(object), "a shading is damaged, and paints nothing");
        return;
    }
    GraphicsState& gs = state(in);
    Paint paint{};
    paint.paint.blendMode = gs.blend;
    if (!shadingBrush(in, *shading, gs.ctm, paint)) {
        paintReset(paint);
        return;
    }
    paint.brush.opacity *= gs.fillAlpha;
    uint32_t stackBase = in.stack.count;
    if (shading->hasBBox)
        pushClipRect(in, shading->bbox, gs.ctm);
    bool masked = beginMasked(in);
    bool transferred = beginTransfer(in, objectTransfer(in, gs.fillAlpha, true));
    prDrawShape(in.recorder, prDrawGeometryRect(in.scope.area), paint.paint);
    endTransfer(in, transferred);
    endMasked(in, masked);
    popEntriesTo(in, stackBase);
    paintReset(paint);
}

// ---------------------------------------------------------------------------------------------------------------------
// Graphics state parameters

// Sets the dash pattern of `array` and `phase` (8.4.3.6). A pattern with a negative length is damaged, as PostScript's
// setdash, which d is, rejects it, and the pattern in force stays. A pattern of no positive length is a solid line.
void setDash(GraphicsState& gs, Interpreter& in, const PrPdfValue& array, const PrPdfValue& phase) {
    PrPdfValue resolved = prPdfFileResolve(in.file, &array);
    uint32_t count = resolved.kind == PrPdfKind_Array && resolved.count <= kMaxDashes ? resolved.count : 0;
    double dashes[kMaxDashes];
    double sum = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (!pdfDocumentNumber(in.file, pdfDocumentItem(in.file, resolved, i), &dashes[i])) {
            count = 0;
            break;
        }
        if (dashes[i] < 0) {
            diagnose(in, PrPdfDiagnosticKind_OperandsWrong, referenceOf(in.scope.markObject),
                "a dash pattern has a negative length, and is ignored");
            return;
        }
        sum += dashes[i];
    }
    gs.dashCount = sum > 0 ? count : 0;
    for (uint32_t i = 0; i < gs.dashCount; ++i)
        gs.dashes[i] = float(dashes[i]);
    // The phase is reduced to one period of the pattern, twice its lengths for an odd count, in the precision of the
    // file's numbers, so that a phase far beyond its lengths keeps its place within them. A negative phase is a period
    // further on.
    double offset = 0;
    pdfDocumentNumber(in.file, phase, &offset);
    if (gs.dashCount != 0) {
        double period = gs.dashCount % 2 != 0 ? 2 * sum : sum;
        offset = prF64Fmod(offset, period);
        if (offset < 0)
            offset += period;
    }
    gs.dashPhase = float(offset);
}

PrPathJoin joinOf(int64_t value) {
    return value == 1 ? PrPathJoin_Round : value == 2 ? PrPathJoin_Bevel : PrPathJoin_Miter;
}

PrPathCap capOf(int64_t value) {
    return value == 1 ? PrPathCap_Round : value == 2 ? PrPathCap_Square : PrPathCap_Butt;
}

// Returns the transfer function parameter that `value`, the TR or TR2 entry of a graphics state parameter dictionary
// that is object `object` or none, sets (10.5): a function for every component or an array of one for each of red,
// green, blue and gray, of which a display uses the first three. The identity, and the function in force at the start
// of the page (Default), which is the identity, are null. Writes false to `valid` if the value is damaged.
Transfer* PR_NULLABLE transferOf(Interpreter& in, const PrPdfValue& value, uint32_t object, bool* valid) {
    *valid = true;
    if (prPdfValueIsName(&value, "Identity") || prPdfValueIsName(&value, "Default"))
        return nullptr;
    PrPdfFile* file = in.file;
    const PdfFunction* functions[3] = {};
    bool array = value.kind == PrPdfKind_Array;
    if (array && value.count != 4) {
        *valid = false;
    } else {
        for (uint32_t i = 0; i < 3 && *valid; ++i) {
            PrPdfValue item = array ? pdfDocumentItem(file, value, i) : value;
            if (array && prPdfValueIsName(&item, "Identity"))
                continue;
            functions[i] = pdfFunctionCreate(file, item, in.arena);
            *valid = functions[i] != nullptr && pdfFunctionInputs(*functions[i]) == 1 &&
                pdfFunctionOutputs(*functions[i]) == 1;
        }
    }
    if (!*valid) {
        diagnose(in, PrPdfDiagnosticKind_ResourceDamaged, referenceOf(object), "a transfer function is damaged, and is ignored");
        return nullptr;
    }
    Transfer* transfer = in.arena.alloc<Transfer>();
    *transfer = Transfer{.functions = {functions[0], functions[1], functions[2]}};
    return transfer;
}

// Sets the entries of the graphics state parameter dictionary `dictionary` (8.4.5), which is object `object` or none,
// that are parameters of color and transparency other than the soft mask.
void setColorParameters(Interpreter& in, const PrPdfValue& dictionary, uint32_t object) {
    PrPdfFile* file = in.file;
    GraphicsState& gs = state(in);
    double number = 0;
    PrPdfValue intent = pdfDocumentGet(file, dictionary, "RI");
    if (intent.kind == PrPdfKind_Name)
        gs.intent = intentFromName(prPdfValueName(&intent));
    if (pdfDocumentNumber(file, pdfDocumentGet(file, dictionary, "CA"), &number))
        gs.strokeAlpha = prF32Clamp(float(number), 0, 1);
    if (pdfDocumentNumber(file, pdfDocumentGet(file, dictionary, "ca"), &number))
        gs.fillAlpha = prF32Clamp(float(number), 0, 1);
    PrPdfValue blend = pdfDocumentGet(file, dictionary, "BM");
    if (blend.kind == PrPdfKind_Name) {
        gs.blend = blendFromName(prPdfValueName(&blend));
    } else if (blend.kind == PrPdfKind_Array) {
        // The first mode of an array that is recognized (11.3.5).
        for (uint32_t i = 0; i < blend.count; ++i) {
            PrPdfValue item = pdfDocumentItem(file, blend, i);
            if (item.kind == PrPdfKind_Name) {
                gs.blend = blendFromName(prPdfValueName(&item));
                break;
            }
        }
    }
    // TR2 takes precedence over TR (Table 57). An uncolored pattern's cell ignores both (8.7.3.3).
    PrPdfValue transfer = pdfDocumentGet(file, dictionary, "TR2");
    if (transfer.kind == PrPdfKind_Null)
        transfer = pdfDocumentGet(file, dictionary, "TR");
    if (transfer.kind != PrPdfKind_Null && !in.scope.uncolored) {
        bool valid = false;
        Transfer* set = transferOf(in, transfer, object, &valid);
        if (valid)
            gs.transfer = set;
    }
}

// Sets the entries of the graphics state parameter dictionary `dictionary` (8.4.5), which is object `object` or none.
void setExtGState(Interpreter& in, const PrPdfValue& dictionary, uint32_t object) {
    PrPdfFile* file = in.file;
    GraphicsState& gs = state(in);
    double number = 0;
    if (pdfDocumentNumber(file, pdfDocumentGet(file, dictionary, "LW"), &number))
        gs.lineWidth = float(number);
    if (pdfDocumentNumber(file, pdfDocumentGet(file, dictionary, "LC"), &number))
        gs.cap = capOf(int64_t(number));
    if (pdfDocumentNumber(file, pdfDocumentGet(file, dictionary, "LJ"), &number))
        gs.join = joinOf(int64_t(number));
    if (pdfDocumentNumber(file, pdfDocumentGet(file, dictionary, "ML"), &number))
        gs.miterLimit = float(number);
    PrPdfValue dash = pdfDocumentGet(file, dictionary, "D");
    if (dash.kind == PrPdfKind_Array && dash.count == 2)
        setDash(gs, in, dash.items[0], dash.items[1]);
    if (pdfDocumentNumber(file, pdfDocumentGet(file, dictionary, "FL"), &number))
        gs.flatness = float(number);
    PrPdfValue knockout = pdfDocumentGet(file, dictionary, "TK");
    if (knockout.kind == PrPdfKind_Boolean)
        gs.text.knockout = knockout.boolean;
    PrPdfValue font = pdfDocumentGet(file, dictionary, "Font");
    if (font.kind == PrPdfKind_Array && font.count == 2) {
        gs.text.font = pdfDocumentItem(file, font, 0);
        if (pdfDocumentNumber(file, font.items[1], &number))
            gs.text.size = float(number);
    }
    // A Type 3 glyph's shape ignores the parameters of color and transparency, but for a soft mask: that is coverage,
    // which shapes what is painted as a stencil mask does, and writers antialias such glyphs with it, as pdf.js and
    // PDFium draw them.
    if (!in.scope.shapeOnly)
        setColorParameters(in, dictionary, object);
    PrPdfValue mask = pdfDocumentGet(file, dictionary, "SMask");
    if (prPdfValueIsName(&mask, "None")) {
        gs.mask = kNoMask;
    } else if (mask.kind == PrPdfKind_Dictionary) {
        // Building the mask interprets its group on the stack of states, which may move this state.
        uint32_t built = buildMask(in, mask, object);
        state(in).mask = built;
    }
}

// Sets the color space of the fill or the stroke to the one that `value` names, and its color to the initial one.
void setColorSpace(Interpreter& in, const PrPdfOperation& op, bool stroke) {
    PrStringView spaceName;
    if (!name(in, op, &spaceName))
        return;
    PrPdfValue value = prPdfValueFromName(spaceName);
    const PdfColorSpace* space = pdfColorSpaceCreate(colorContext(in), value);
    if (space == nullptr) {
        char detail[128];
        diagnose(in, PrPdfDiagnosticKind_ResourceDamaged, referenceOf(in.scope.markObject),
            formatToBuffer(Span<char>(detail, sizeof(detail)), "the color space {} is missing or damaged, and is ignored",
                spaceName));
        return;
    }
    GraphicsState& gs = state(in);
    (stroke ? gs.stroke : gs.fill) = initialColor(space);
}

// Sets the color of the fill or the stroke from the operands of sc, scn, SC or SCN.
void setColor(Interpreter& in, const PrPdfOperation& op, bool stroke) {
    GraphicsState& gs = state(in);
    InkColor& color = stroke ? gs.stroke : gs.fill;
    bool named = op.operandCount != 0 && op.operands[op.operandCount - 1].kind == PrPdfKind_Name;
    if (named && color.space->family != PdfColorFamily_Pattern) {
        // A pattern's name states the writer's intent, which a missing cs or CS leaves unsaid.
        diagnose(in, PrPdfDiagnosticKind_OperandsWrong, referenceOf(in.scope.markObject),
            "a pattern is named in a space that is not a Pattern space, which becomes one");
        color = initialColor(pdfColorSpaceDevice(in.colors, PdfColorFamily_Pattern));
    }
    if (color.space->family == PdfColorFamily_Pattern) {
        // A pattern's name, after the components of an uncolored pattern's color.
        if (op.operandCount == 0 || op.operands[op.operandCount - 1].kind != PrPdfKind_Name) {
            diagnose(in, PrPdfDiagnosticKind_OperandsWrong, referenceOf(in.scope.markObject),
                "a pattern color names no pattern, and is ignored");
            return;
        }
        PrStringView patternName = prPdfValueName(&op.operands[op.operandCount - 1]);
        color.pattern = resource(in, PrPdfResource_Pattern, patternName);
        color.patternObject = resourceObject(in, PrPdfResource_Pattern, patternName);
        const PdfColorSpace* base = color.space->base;
        if (base != nullptr) {
            uint32_t count = op.operandCount - 1 < base->components ? op.operandCount - 1 : base->components;
            for (uint32_t i = 0; i < count; ++i) {
                const PrPdfValue& operand = op.operands[op.operandCount - 1 - count + i];
                color.components[i] = prPdfValueIsNumber(&operand) ? float(prPdfValueNumber(&operand)) : 0;
            }
        }
        return;
    }
    // A color of more components than the space's is that of another space, whose first components are taken, as other
    // readers take them.
    uint32_t count = color.space->components;
    if (op.operandCount < count) {
        diagnose(in, PrPdfDiagnosticKind_OperandsWrong, referenceOf(in.scope.markObject),
            "a color has too few components, and is skipped");
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!prPdfValueIsNumber(&op.operands[i])) {
            diagnose(in, PrPdfDiagnosticKind_OperandsWrong, referenceOf(in.scope.markObject),
                "a color has a component that is not a number, and is skipped");
            return;
        }
    }
    for (uint32_t i = 0; i < count; ++i)
        color.components[i] = float(prPdfValueNumber(&op.operands[i]));
}

// Sets the color of the fill or the stroke in a device space, from the operands of g, rg, k and their stroking forms.
// The space's default space applies (8.6.5.6).
void setDeviceColor(Interpreter& in, const PrPdfOperation& op, PdfColorFamily family, bool stroke) {
    const PdfColorSpace* device = pdfColorSpaceDevice(in.colors, family);
    float components[4];
    if (!numbers(in, op, device->components, components))
        return;
    PrStringView familyName = "DeviceCMYK";
    if (family == PdfColorFamily_DeviceGray)
        familyName = "DeviceGray";
    else if (family == PdfColorFamily_DeviceRgb)
        familyName = "DeviceRGB";
    const PdfColorSpace* space = pdfColorSpaceCreate(colorContext(in), prPdfValueFromName(familyName));
    GraphicsState& gs = state(in);
    InkColor& color = stroke ? gs.stroke : gs.fill;
    color = InkColor{};
    color.space = space != nullptr ? space : device;
    for (uint32_t i = 0; i < device->components; ++i)
        color.components[i] = components[i];
}

// ---------------------------------------------------------------------------------------------------------------------
// Marked content

void beginMarked(Interpreter& in, const PrPdfOperation& op) {
    uint64_t key = 0;
    Mark mark{.entry = ~0u, .hides = false, .actualText = false};
    if (op.op == PrPdfOperator_BDC && op.operandCount >= 2) {
        PrPdfValue properties = op.operands[op.operandCount - 1];
        if (properties.kind == PrPdfKind_Name)
            properties = prPdfDocumentFindResource(in.document, &in.scope.resources, PrPdfResource_Properties,
                prPdfValueName(&properties));
        PrPdfValue mcid = pdfDocumentGet(in.file, properties, "MCID");
        if (mcid.kind == PrPdfKind_Integer && mcid.integer >= 0 && mcid.integer <= int64_t(UINT32_MAX))
            key = prPdfMarkKey(in.scope.markObject, uint32_t(mcid.integer));
        // A sequence tagged OC is optional content, whose properties are a group or a membership dictionary.
        const PrPdfValue& tag = op.operands[op.operandCount - 2];
        if (prPdfValueIsName(&tag, "OC") && !pdfOptionalContentVisible(in.oc, properties)) {
            mark.hides = true;
            ++in.hidden;
        }
        // Replacement text stands for the text of the glyphs that the sequence shows (14.9.4). An inner sequence's
        // replaces the outer's.
        PrPdfValue actual = pdfDocumentGet(in.file, properties, "ActualText");
        if (actual.kind == PrPdfKind_String) {
            PrRawString decoded = prRawStringEmpty();
            prRawStringReplace(&in.actualText, prPdfTextDecode(prPdfValueString(&actual), &decoded));
            prRawStringReset(&decoded);
            in.actualTextShown = false;
            in.actualTextCollected = false;
            mark.actualText = true;
            ++in.actualTextDepth;
        }
    }
    if (key != 0) {
        StackEntry entry{.key = key};
        in.stack.push(entry);
        pushEntry(in, entry);
        mark.entry = in.stack.count - 1;
    }
    in.marks.push(mark);
}

void endMarked(Interpreter& in) {
    if (in.marks.count <= in.scope.marksBase) {
        diagnose(in, PrPdfDiagnosticKind_NestingUnbalanced, referenceOf(in.scope.markObject),
            "EMC ends no marked-content sequence, and is ignored");
        return;
    }
    Mark mark = in.marks.last();
    in.marks.pop();
    if (mark.hides)
        --in.hidden;
    if (mark.actualText)
        --in.actualTextDepth;
    if (mark.entry != ~0u)
        removeEntries(in, mark.entry, [&](const StackEntry&, uint32_t i) { return i == mark.entry; });
}

// ---------------------------------------------------------------------------------------------------------------------
// Text

// Pushes the clip that the text object's glyphs add (9.3.6), if a mode that clips showed any: their outlines, which are
// in the picture's space, by the nonzero rule. Ends the text object.
void endText(Interpreter& in) {
    in.inText = false;
    if (!in.textClipped)
        return;
    in.textClipped = false;
    StackEntry entry{.clip = prPathClone(in.textClip), .rule = PrPathFillRule_NonZero, .level = in.states.count};
    prPathClear(in.textClip);
    in.stack.push(entry);
    pushEntry(in, entry);
}

// Records the glyph run that is built, filled or stroked in the state in force. Each glyph is its own object, and a
// glyph that is filled and stroked is one object, as a path is (endPath). The run carries its text once, on the first
// paint that records it.
void drawGlyphRun(Interpreter& in, const PdfFont& font, bool fill, bool stroke) {
    if (in.glyphs.count == 0 || font.program == nullptr)
        return;
    GraphicsState gs = state(in);
    PrFontGlyphRun run{};
    run.font = font.program;
    run.size = 1;
    run.glyphs = in.glyphs.data;
    run.glyphCount = in.glyphs.count;
    run.transforms = in.glyphTransforms.data;
    run.text = prRawStringView(&in.runText);
    run.clusters = in.clusters.data;
    bool grouped = fill && stroke &&
        (gs.fillAlpha < 1 || gs.strokeAlpha < 1 || gs.blend != PrDrawBlendMode_Normal || gs.mask != kNoMask);
    if (grouped) {
        PrDrawLayer layer = prDrawLayerDefault();
        layer.knockout = true;
        prDrawPushLayer(in.recorder, &layer);
    }
    for (uint32_t pass = 0; pass < 2; ++pass) {
        bool stroking = pass == 1;
        if ((stroking && !stroke) || (!stroking && !fill))
            continue;
        Paint paint{};
        paintOf(in, stroking ? gs.stroke : gs.fill, stroking ? gs.strokeAlpha : gs.fillAlpha, paint);
        if (paint.none) {
            paintReset(paint);
            continue;
        }
        PrDrawStroke shape = strokeOf(gs);
        if (stroking)
            paint.paint.stroke = &shape;
        bool masked = beginMasked(in);
        bool transferred = beginTransfer(in, paint.transfer);
        pushTransform(in.recorder, gs.ctm);
        prDrawGlyphs(in.recorder, &run, PrVec2{0, 0}, paint.paint);
        prDrawPop(in.recorder);
        endTransfer(in, transferred);
        endMasked(in, masked);
        paintReset(paint);
        run.text = PrStringView{};
        run.clusters = nullptr;
    }
    if (grouped)
        prDrawPop(in.recorder);
}

// Returns true if the glyph procedure's first operator is d1, whose glyph is a shape that the text's colors paint
// (Table 111).
bool shapeGlyph(PrByteView content) {
    PrPdfContentReader* reader = prPdfContentReaderCreate(content);
    PrPdfOperation op{};
    bool d1 = prPdfContentReaderNext(reader, &op) && op.op == PrPdfOperator_d1;
    prPdfContentReaderDestroy(reader);
    return d1;
}

// Draws a Type 3 font's glyph for `code` (9.6.4): its procedure, interpreted with glyph space mapped to user space by
// `toUser` and with the font's resources.
void drawType3Glyph(Interpreter& in, const PdfFont& font, uint32_t code, PrAffine2 toUser) {
    uint32_t object = kPrPdfObjectNone;
    PrPdfValue proc = pdfFontCharProc(in.file, font, code, &object);
    if (proc.kind != PrPdfKind_Stream || loops(in, object))
        return;
    const PrBlob* content = contentOf(in, proc, object);
    if (content == nullptr)
        return;
    GraphicsState gs = state(in);
    bool shape = shapeGlyph(prBlobBytes(content));
    // The procedure inherits the text's state (9.6.4). A shape is painted in the text's fill and stroke and their
    // alpha. A glyph that d0 declares paints its own colors, opaque: pdf.js and PDFium draw it without the text's
    // constant alpha, which writers rely on: color emoji are written as such glyphs, shown in a state whose ca is 0.
    GraphicsState initial = scopedState(in, prAffine2Concat(toUser, gs.ctm), false, false);
    if (!shape) {
        initial.fillAlpha = 1;
        initial.strokeAlpha = 1;
    }
    ScopeFrame frame{.area = in.scope.area, .toPage = in.scope.toPage, .shapeOnly = shape, .translucent = false};
    // The procedure is content of its own, which may show text: the text object around it is kept.
    PrAffine2 textMatrix = in.textMatrix;
    PrAffine2 lineMatrix = in.lineMatrix;
    bool textClipped = in.textClipped;
    PrPath* textClip = in.textClip;
    in.textClip = prPathCreate();
    in.textClipped = false;
    in.forms.push(object);
    ++in.unshown;
    interpretScoped(in, prBlobBytes(content), font.resources, in.scope.markObject, initial, frame);
    --in.unshown;
    in.forms.pop();
    prPathDestroy(in.textClip);
    in.textClip = textClip;
    in.textClipped = textClipped;
    in.textMatrix = textMatrix;
    in.lineMatrix = lineMatrix;
    prBlobRelease(content);
}

// Appends the character's text to the run's, as the text of the glyph that is appended next. A glyph without text
// belongs to the cluster of the glyph before it, and one before any text to the cluster of the text that follows it, so
// that each cluster is within the run's text (PrFontGlyphRun). A run with no text has no clusters.
void appendRunText(Interpreter& in, const PdfFontChar& c) {
    bool joins = c.textCount == 0 && in.actualTextDepth == 0 && in.clusters.count != 0;
    in.clusters.push(joins ? in.clusters.last() : uint32_t(prRawStringView(&in.runText).size));
    // Replacement text is the text of every glyph of its sequence, and is carried once, by the first of them.
    if (in.actualTextDepth != 0) {
        in.clusters.last() = 0;
        if (!in.actualTextShown && prRawStringView(&in.runText).size == 0) {
            prRawStringAppend(&in.runText, prRawStringView(&in.actualText));
            in.actualTextShown = true;
        }
        return;
    }
    for (uint32_t i = 0; i < c.textCount; ++i) {
        char bytes[kPrUtf8MaxBytes];
        uint32_t size = prUtf8Encode(c.text[i], bytes);
        prRawStringAppend(&in.runText, PrStringView{bytes, size});
    }
}

// Returns the key of the innermost open marked-content sequence that has an MCID, or zero.
uint64_t markOf(const Interpreter& in) {
    for (uint32_t i = in.marks.count; i > 0; --i) {
        if (in.marks.data[i - 1].entry != ~0u)
            return in.stack.data[in.marks.data[i - 1].entry].key;
    }
    return 0;
}

// Adds the character `c` that is shown through `toUser`, text space at a font size of one to user space, to the
// characters that the page shows. Its box is its advance, and across it the em box: from the font's descent to its
// ascent, or in vertical writing the em's width centered on the glyph's vertical origin.
void collectChar(Interpreter& in, const PdfFont& font, const PdfFontChar& c, PrAffine2 toUser, float ascent, float descent) {
    PdfShownText& shown = *in.shown;
    PrAffine2 toPage = prAffine2Concat(prAffine2Concat(prAffine2Concat(toUser, state(in).ctm), in.scope.toPage),
        in.pageTransform);
    PrVec2 advance = font.vertical ? PrVec2{0, c.displacement.y} : PrVec2{c.displacement.x, 0};
    PrVec2 over = font.vertical ? PrVec2{c.origin.x > 0 ? c.origin.x : 0.5f, 0} : PrVec2{0, ascent};
    PrVec2 under = font.vertical ? PrVec2{-over.x, 0} : PrVec2{0, -descent};
    PrAffine2 linear = toPage;
    linear.e = 0;
    linear.f = 0;
    PdfShownChar out{
        .start = prAffine2MapPoint(toPage, PrVec2{0, 0}),
        .end = prAffine2MapPoint(toPage, advance),
        .over = prAffine2MapPoint(linear, over),
        .under = prAffine2MapPoint(linear, under),
        .mark = markOf(in),
        .textStart = uint32_t(prRawStringView(&shown.text).size),
        .textSize = 0,
    };
    // Replacement text is the text of every glyph of its sequence, and is taken once, by the first of them.
    if (in.actualTextDepth != 0) {
        if (!in.actualTextCollected)
            prRawStringAppend(&shown.text, prRawStringView(&in.actualText));
        in.actualTextCollected = true;
    } else {
        for (uint32_t i = 0; i < c.textCount; ++i) {
            char bytes[kPrUtf8MaxBytes];
            uint32_t size = prUtf8Encode(c.text[i], bytes);
            prRawStringAppend(&shown.text, PrStringView{bytes, size});
        }
    }
    out.textSize = uint32_t(prRawStringView(&shown.text).size) - out.textStart;
    shown.chars.push(out);
}

// Shows the characters of `bytes` in the font and the text state in force, and moves the text matrix past each (9.4.4).
void showString(Interpreter& in, const PdfFont& font, PrByteView bytes) {
    const GraphicsState& gs = state(in);
    const TextState& t = gs.text;
    float size = t.size;
    float th = t.scale / 100;
    uint32_t mode = t.mode;
    bool fill = mode == 0 || mode == 2 || mode == 4 || mode == 6;
    bool stroke = mode == 1 || mode == 2 || mode == 5 || mode == 6;
    bool clip = mode >= 4;
    bool shown = in.hidden == 0;
    // Text space at a font size of one, scaled horizontally, from which the glyph's em (y down) is mapped.
    PrAffine2 sizeMatrix{size * th, 0, 0, size, 0, t.rise};
    // Text that is hidden is not shown, and text that is invisible (mode 3 and 7) is, as a scan's recognized text is.
    bool collect = in.shown != nullptr && shown && in.unshown == 0;
    float ascent = 0.8f;
    float descent = 0.2f;
    if (collect && font.program != nullptr && font.kind != PdfFontKind_Type3) {
        PrFontMetrics metrics = prFontMetrics(font.program);
        if (metrics.ascent + metrics.descent > 0) {
            ascent = metrics.ascent;
            descent = metrics.descent;
        }
    }
    size_t at = 0;
    while (at < bytes.size) {
        PdfFontChar c{};
        at += pdfFontNext(font, bytes.data + at, bytes.size - at, &c);
        PrAffine2 toUser = prAffine2Concat(sizeMatrix, in.textMatrix);
        if (collect)
            collectChar(in, font, c, toUser, ascent, descent);
        if (font.kind == PdfFontKind_Type3) {
            if (shown && mode != 3 && mode != 7)
                drawType3Glyph(in, font, c.code, prAffine2Concat(font.matrix, toUser));
        } else if (font.program != nullptr && (c.glyph != 0 || !font.substituted) && (shown || clip)) {
            // A code that selects no glyph of an embedded program draws its .notdef glyph, glyph 0 (9.6.5, 9.7.6.3). A
            // substitute's .notdef stands for nothing of the font, and is not drawn. The glyph's origin: the current
            // point, or in vertical writing that point less the position vector.
            PrVec2 origin = font.vertical ? PrVec2{-c.origin.x, -c.origin.y} : PrVec2{c.offsetX, 0};
            PrVec2 position = prAffine2MapPoint(toUser, origin);
            PrAffine2 em{c.scaleX, 0, 0, -1, 0, 0};
            PrAffine2 linear = prAffine2Concat(em, toUser);
            linear.e = 0;
            linear.f = 0;
            if (shown && (fill || stroke)) {
                appendRunText(in, c);
                in.glyphs.push(PrFontGlyph{.id = c.glyph, .position = position});
                in.glyphTransforms.push(linear);
            }
            if (clip) {
                PrAffine2 placed = linear;
                placed.e = position.x;
                placed.f = position.y;
                prFontGlyphOutline(font.program, c.glyph, 0, prAffine2Concat(placed, gs.ctm), in.textClip);
            }
        }
        if (clip && font.kind != PdfFontKind_Type3)
            in.textClipped = true;
        float spacing = t.charSpacing + (c.wordSpace ? t.wordSpacing : 0);
        PrAffine2 move = prAffine2Identity();
        if (font.vertical)
            move.f = c.displacement.y * size + spacing;
        else
            move.e = (c.displacement.x * size + spacing) * th;
        in.textMatrix = prAffine2Concat(move, in.textMatrix);
    }
    drawGlyphRun(in, font, fill, stroke);
    in.glyphs.count = 0;
    in.glyphTransforms.count = 0;
    in.clusters.count = 0;
    prRawStringClear(&in.runText);
}

// Shows a string, or the strings of TJ's array with the adjustments between them, in the text state (9.4.3).
void showText(Interpreter& in, const PrPdfValue& operand) {
    const GraphicsState& gs = state(in);
    const PdfFont* font = pdfDocumentFont(*in.document, gs.text.font, gs.text.fontObject, in.options.diagnostics);
    if (font == nullptr) {
        diagnose(in, PrPdfDiagnosticKind_OperandsWrong, referenceOf(in.scope.markObject),
            "text is shown with no font set, and draws nothing");
        return;
    }
    if (operand.kind == PrPdfKind_String) {
        showString(in, *font, prPdfValueString(&operand));
        return;
    }
    if (operand.kind != PrPdfKind_Array)
        return;
    for (uint32_t i = 0; i < operand.count; ++i) {
        const PrPdfValue& item = operand.items[i];
        if (item.kind == PrPdfKind_String) {
            showString(in, *font, prPdfValueString(&item));
        } else if (prPdfValueIsNumber(&item)) {
            // A number moves the next glyph back by thousandths of the font size.
            float adjust = -float(prPdfValueNumber(&item)) / 1000 * state(in).text.size;
            PrAffine2 move = prAffine2Identity();
            if (font->vertical)
                move.f = adjust;
            else
                move.e = adjust * state(in).text.scale / 100;
            in.textMatrix = prAffine2Concat(move, in.textMatrix);
        }
    }
}

void nextLine(Interpreter& in, float tx, float ty) {
    PrAffine2 move{1, 0, 0, 1, tx, ty};
    in.lineMatrix = prAffine2Concat(move, in.lineMatrix);
    in.textMatrix = in.lineMatrix;
}

// ---------------------------------------------------------------------------------------------------------------------
// The operators

void operate(Interpreter& in, const PrPdfOperation& op) {
    float n[6];
    GraphicsState& gs = state(in);
    switch (op.op) {
        // General graphics state (Table 56)
        case PrPdfOperator_w:
            if (numbers(in, op, 1, n))
                gs.lineWidth = n[0];
            break;
        case PrPdfOperator_J:
            if (numbers(in, op, 1, n))
                gs.cap = capOf(int64_t(n[0]));
            break;
        case PrPdfOperator_j:
            if (numbers(in, op, 1, n))
                gs.join = joinOf(int64_t(n[0]));
            break;
        case PrPdfOperator_M:
            if (numbers(in, op, 1, n))
                gs.miterLimit = n[0];
            break;
        case PrPdfOperator_d: {
            Operands operands{};
            if (expect(in, op, 2, &operands))
                setDash(gs, in, operands.values[0], operands.values[1]);
            break;
        }
        case PrPdfOperator_ri: {
            PrStringView value;
            if (name(in, op, &value) && !in.scope.shapeOnly)
                gs.intent = intentFromName(value);
            break;
        }
        case PrPdfOperator_i:
            if (numbers(in, op, 1, n))
                gs.flatness = n[0];
            break;
        case PrPdfOperator_gs: {
            PrStringView key;
            if (!name(in, op, &key))
                break;
            PrPdfValue dictionary = resource(in, PrPdfResource_ExtGState, key);
            if (dictionary.kind == PrPdfKind_Dictionary)
                setExtGState(in, dictionary, resourceObject(in, PrPdfResource_ExtGState, key));
            break;
        }

        // Special graphics state (Table 56)
        case PrPdfOperator_q: {
            GraphicsState saved = gs;
            in.states.push(saved);
            break;
        }
        case PrPdfOperator_Q: {
            if (in.states.count <= in.scope.stateBase + 1) {
                diagnose(in, PrPdfDiagnosticKind_NestingUnbalanced, referenceOf(in.scope.markObject),
                    "Q restores no saved state, and is ignored");
                break;
            }
            uint32_t level = in.states.count;
            removeEntries(in, in.scope.stackBase,
                [&](const StackEntry& entry, uint32_t) { return entry.clip != nullptr && entry.level >= level; });
            in.states.pop();
            break;
        }
        case PrPdfOperator_cm:
            if (numbers(in, op, 6, n))
                gs.ctm = prAffine2Concat(PrAffine2{n[0], n[1], n[2], n[3], n[4], n[5]}, gs.ctm);
            break;

        // Path construction (Table 58)
        case PrPdfOperator_m:
            if (numbers(in, op, 2, n)) {
                in.point = in.subpathStart = PrVec2{n[0], n[1]};
                in.hasPoint = true;
                prPathMoveTo(in.path, in.point);
            }
            break;
        case PrPdfOperator_l:
            if (numbers(in, op, 2, n)) {
                in.point = PrVec2{n[0], n[1]};
                if (!in.hasPoint)
                    prPathMoveTo(in.path, in.point);
                else
                    prPathLineTo(in.path, in.point);
                in.hasPoint = true;
            }
            break;
        case PrPdfOperator_c:
        case PrPdfOperator_v:
        case PrPdfOperator_y: {
            uint32_t count = op.op == PrPdfOperator_c ? 6 : 4;
            if (!numbers(in, op, count, n))
                break;
            PrVec2 c1;
            PrVec2 c2;
            PrVec2 end;
            if (op.op == PrPdfOperator_c) {
                c1 = PrVec2{n[0], n[1]};
                c2 = PrVec2{n[2], n[3]};
                end = PrVec2{n[4], n[5]};
            } else if (op.op == PrPdfOperator_v) {
                c1 = in.point;
                c2 = PrVec2{n[0], n[1]};
                end = PrVec2{n[2], n[3]};
            } else {
                c1 = PrVec2{n[0], n[1]};
                c2 = PrVec2{n[2], n[3]};
                end = c2;
            }
            if (!in.hasPoint) {
                prPathMoveTo(in.path, c1);
                in.hasPoint = true;
            }
            prPathCubicTo(in.path, c1, c2, end);
            in.point = end;
            break;
        }
        case PrPdfOperator_h:
            if (in.hasPoint) {
                prPathClose(in.path);
                in.point = in.subpathStart;
            }
            break;
        case PrPdfOperator_re:
            if (numbers(in, op, 4, n)) {
                // A rectangle is a closed subpath from (x, y), counterclockwise for a positive width and height.
                PrVec2 corner{n[0], n[1]};
                prPathMoveTo(in.path, corner);
                prPathLineTo(in.path, PrVec2{n[0] + n[2], n[1]});
                prPathLineTo(in.path, PrVec2{n[0] + n[2], n[1] + n[3]});
                prPathLineTo(in.path, PrVec2{n[0], n[1] + n[3]});
                prPathClose(in.path);
                in.point = in.subpathStart = corner;
                in.hasPoint = true;
            }
            break;

        // Path painting (Table 59)
        case PrPdfOperator_S:
            endPath(in, false, PrPathFillRule_NonZero, true);
            break;
        case PrPdfOperator_s:
            if (in.hasPoint)
                prPathClose(in.path);
            endPath(in, false, PrPathFillRule_NonZero, true);
            break;
        case PrPdfOperator_f:
        case PrPdfOperator_F:
            endPath(in, true, PrPathFillRule_NonZero, false);
            break;
        case PrPdfOperator_fStar:
            endPath(in, true, PrPathFillRule_EvenOdd, false);
            break;
        case PrPdfOperator_B:
            endPath(in, true, PrPathFillRule_NonZero, true);
            break;
        case PrPdfOperator_BStar:
            endPath(in, true, PrPathFillRule_EvenOdd, true);
            break;
        case PrPdfOperator_b:
        case PrPdfOperator_bStar:
            if (in.hasPoint)
                prPathClose(in.path);
            endPath(in, true, op.op == PrPdfOperator_b ? PrPathFillRule_NonZero : PrPathFillRule_EvenOdd, true);
            break;
        case PrPdfOperator_n:
            endPath(in, false, PrPathFillRule_NonZero, false);
            break;

        // Clipping paths (Table 60)
        case PrPdfOperator_W:
        case PrPdfOperator_WStar:
            in.clipPending = true;
            in.clipRule = op.op == PrPdfOperator_W ? PrPathFillRule_NonZero : PrPathFillRule_EvenOdd;
            break;

        // Color (Table 73), which a Type 3 glyph's shape ignores.
        case PrPdfOperator_CS:
        case PrPdfOperator_cs:
            if (!in.scope.shapeOnly)
                setColorSpace(in, op, op.op == PrPdfOperator_CS);
            break;
        case PrPdfOperator_SC:
        case PrPdfOperator_SCN:
        case PrPdfOperator_sc:
        case PrPdfOperator_scn:
            if (!in.scope.shapeOnly)
                setColor(in, op, op.op == PrPdfOperator_SC || op.op == PrPdfOperator_SCN);
            break;
        case PrPdfOperator_G:
        case PrPdfOperator_g:
            if (!in.scope.shapeOnly)
                setDeviceColor(in, op, PdfColorFamily_DeviceGray, op.op == PrPdfOperator_G);
            break;
        case PrPdfOperator_RG:
        case PrPdfOperator_rg:
            if (!in.scope.shapeOnly)
                setDeviceColor(in, op, PdfColorFamily_DeviceRgb, op.op == PrPdfOperator_RG);
            break;
        case PrPdfOperator_K:
        case PrPdfOperator_k:
            if (!in.scope.shapeOnly)
                setDeviceColor(in, op, PdfColorFamily_DeviceCmyk, op.op == PrPdfOperator_K);
            break;

        // Shading (Table 76), whose colors a Type 3 glyph's shape does not paint.
        case PrPdfOperator_sh: {
            PrStringView key;
            if (in.scope.shapeOnly || !name(in, op, &key))
                break;
            PrPdfValue shading = resource(in, PrPdfResource_Shading, key);
            if (shading.kind != PrPdfKind_Null && in.hidden == 0)
                drawShading(in, shading, resourceObject(in, PrPdfResource_Shading, key));
            break;
        }

        // XObjects (Table 86)
        case PrPdfOperator_Do: {
            PrStringView key;
            if (!name(in, op, &key))
                break;
            PrPdfValue xobject = resource(in, PrPdfResource_XObject, key);
            if (xobject.kind == PrPdfKind_Null || in.hidden != 0 || !pdfOptionalContentShows(in.oc, xobject))
                break;
            uint32_t object = resourceObject(in, PrPdfResource_XObject, key);
            PrPdfValue subtype = pdfDocumentGet(in.file, xobject, "Subtype");
            if (xobject.kind != PrPdfKind_Stream) {
                diagnose(in, PrPdfDiagnosticKind_ResourceDamaged, referenceOf(object), "an XObject is not a stream");
            } else if (prPdfValueIsName(&subtype, "Image")) {
                drawImage(in, xobject, object, 0);
            } else if (prPdfValueIsName(&subtype, "Form")) {
                drawForm(in, xobject, object);
            } else if (!prPdfValueIsName(&subtype, "PS")) {
                // A PostScript XObject paints nothing in PDF 2.0 (8.8.2).
                diagnose(in, PrPdfDiagnosticKind_ResourceDamaged, referenceOf(object), "an XObject is of no subtype");
            }
            break;
        }

        // Inline images (Table 90)
        case PrPdfOperator_BI:
            if (in.hidden == 0)
                drawInlineImage(in, op);
            break;

        // Marked content (Table 352)
        case PrPdfOperator_BMC:
        case PrPdfOperator_BDC:
            beginMarked(in, op);
            break;
        case PrPdfOperator_EMC:
            endMarked(in);
            break;
        case PrPdfOperator_MP:
        case PrPdfOperator_DP:
            break;

        // Compatibility (Table 33)
        case PrPdfOperator_BX:
            ++in.compatibility;
            break;
        case PrPdfOperator_EX:
            if (in.compatibility != 0)
                --in.compatibility;
            break;

        // Text objects (Table 105)
        case PrPdfOperator_BT:
            in.inText = true;
            in.textMatrix = prAffine2Identity();
            in.lineMatrix = prAffine2Identity();
            in.textClipped = false;
            if (in.textClip != nullptr)
                prPathClear(in.textClip);
            break;
        case PrPdfOperator_ET:
            if (!in.inText)
                diagnose(in, PrPdfDiagnosticKind_NestingUnbalanced, referenceOf(in.scope.markObject),
                    "ET ends no text object, and is ignored");
            endText(in);
            break;

        // Text state (Table 103)
        case PrPdfOperator_Tc:
            if (numbers(in, op, 1, n))
                gs.text.charSpacing = n[0];
            break;
        case PrPdfOperator_Tw:
            if (numbers(in, op, 1, n))
                gs.text.wordSpacing = n[0];
            break;
        case PrPdfOperator_Tz:
            if (numbers(in, op, 1, n))
                gs.text.scale = n[0];
            break;
        case PrPdfOperator_TL:
            if (numbers(in, op, 1, n))
                gs.text.leading = n[0];
            break;
        case PrPdfOperator_Ts:
            if (numbers(in, op, 1, n))
                gs.text.rise = n[0];
            break;
        case PrPdfOperator_Tr:
            if (numbers(in, op, 1, n))
                gs.text.mode = n[0] >= 0 && n[0] <= 7 ? uint32_t(n[0]) : 0;
            break;
        case PrPdfOperator_Tf: {
            Operands operands{};
            if (!expect(in, op, 2, &operands) || operands.values[0].kind != PrPdfKind_Name ||
                    !prPdfValueIsNumber(&operands.values[1])) {
                if (operands.count == 2)
                    diagnose(in, PrPdfDiagnosticKind_OperandsWrong, referenceOf(in.scope.markObject),
                        "Tf's operands are not a name and a size, and it is skipped");
                break;
            }
            gs.text.font = resource(in, PrPdfResource_Font, prPdfValueName(&operands.values[0]));
            gs.text.fontObject = resourceObject(in, PrPdfResource_Font, prPdfValueName(&operands.values[0]));
            gs.text.size = float(prPdfValueNumber(&operands.values[1]));
            break;
        }

        // Text positioning (Table 106)
        case PrPdfOperator_Td:
            if (numbers(in, op, 2, n))
                nextLine(in, n[0], n[1]);
            break;
        case PrPdfOperator_TD:
            if (numbers(in, op, 2, n)) {
                gs.text.leading = -n[1];
                nextLine(in, n[0], n[1]);
            }
            break;
        case PrPdfOperator_Tm:
            if (numbers(in, op, 6, n)) {
                in.lineMatrix = PrAffine2{n[0], n[1], n[2], n[3], n[4], n[5]};
                in.textMatrix = in.lineMatrix;
            }
            break;
        case PrPdfOperator_TStar:
            nextLine(in, 0, -gs.text.leading);
            break;

        // Text showing (Table 107)
        case PrPdfOperator_Tj: {
            Operands operands{};
            if (expect(in, op, 1, &operands))
                showText(in, operands.values[0]);
            break;
        }
        case PrPdfOperator_Quote: {
            Operands operands{};
            if (expect(in, op, 1, &operands)) {
                nextLine(in, 0, -gs.text.leading);
                showText(in, operands.values[0]);
            }
            break;
        }
        case PrPdfOperator_DoubleQuote: {
            Operands operands{};
            if (expect(in, op, 3, &operands)) {
                gs.text.wordSpacing = float(prPdfValueNumber(&operands.values[0]));
                gs.text.charSpacing = float(prPdfValueNumber(&operands.values[1]));
                nextLine(in, 0, -gs.text.leading);
                showText(in, operands.values[2]);
            }
            break;
        }
        case PrPdfOperator_TJ: {
            Operands operands{};
            if (expect(in, op, 1, &operands))
                showText(in, operands.values[0]);
            break;
        }

        // Type 3 fonts (Table 111): a glyph's metrics, which matter where its glyph is drawn.
        case PrPdfOperator_d0:
        case PrPdfOperator_d1:
            break;

        case PrPdfOperator_ID:
        case PrPdfOperator_EI:
        case PrPdfOperator_None:
        default:
            if (in.compatibility == 0) {
                char detail[96];
                diagnose(in, PrPdfDiagnosticKind_OperatorUnknown, referenceOf(in.scope.markObject),
                    formatToBuffer(Span<char>(detail, sizeof(detail)), "{} is no operator, and is skipped",
                        op.keyword));
            }
            break;
    }
}

void interpretContent(Interpreter& in, PrByteView content) {
    PrPdfContentReader* reader = prPdfContentReaderCreate(content);
    PrPdfOperation op{};
    bool damaged = false;
    while (prPdfContentReaderNext(reader, &op)) {
        if (op.damaged && !damaged) {
            diagnose(in, PrPdfDiagnosticKind_ContentDamaged, referenceOf(in.scope.markObject),
                "the content's syntax breaks, and what parses is drawn");
            damaged = true;
        }
        operate(in, op);
    }
    prPdfContentReaderDestroy(reader);
    if (in.inText)
        endText(in);
}

// ---------------------------------------------------------------------------------------------------------------------
// Annotations (12.5)

// Returns the transform that places an annotation's appearance on the page (12.5.5): the form's bounding box, as its
// matrix transforms it, mapped onto the annotation's rectangle, or moved to it unscaled where either is empty, as
// pdf.js places it.
PrAffine2 fitted(Interpreter& in, const PrPdfValue& form, PrRect rect) {
    PrRect bbox{};
    pdfDocumentRect(in.file, pdfDocumentGet(in.file, form, "BBox"), &bbox);
    PrAffine2 matrix = prAffine2Identity();
    pdfDocumentMatrix(in.file, pdfDocumentGet(in.file, form, "Matrix"), &matrix);
    PrRect box = boundsOf(bbox, matrix);
    float width = prRectWidth(box);
    float height = prRectHeight(box);
    if (!(width > 0) || !(height > 0))
        return PrAffine2{1, 0, 0, 1, rect.left, rect.top};
    float sx = prRectWidth(rect) / width;
    float sy = prRectHeight(rect) / height;
    return PrAffine2{sx, 0, 0, sy, rect.left - box.left * sx, rect.top - box.top * sy};
}

// Returns the transform of an annotation's default user space that keeps it from zooming or rotating with the page, as
// its flags ask (12.5.3): about the corner of its rectangle that shows at the top left of the page, it is scaled by the
// inverse of the zoom, and drawn as the page would draw it unrotated.
PrAffine2 unzoomedUnrotated(Interpreter& in, const PrPdfAnnotation& annotation) {
    bool noZoom = (annotation.flags & PrPdfAnnotationFlag_NoZoom) != 0 && in.options.zoom > 0 && in.options.zoom != 1;
    bool noRotate = (annotation.flags & PrPdfAnnotationFlag_NoRotate) != 0 && in.pageRotation != 0;
    if (!noZoom && !noRotate)
        return prAffine2Identity();
    PrAffine2 page = in.pageTransform;
    PrRect r = annotation.rect;
    PrVec2 corners[4] = {{r.left, r.top}, {r.right, r.top}, {r.left, r.bottom}, {r.right, r.bottom}};
    PrVec2 anchor = corners[0];
    PrVec2 shown = prAffine2MapPoint(page, anchor);
    for (PrVec2 corner : corners) {
        PrVec2 p = prAffine2MapPoint(page, corner);
        if (p.x + p.y < shown.x + shown.y) {
            anchor = corner;
            shown = p;
        }
    }
    // The page's transform without its rotation scales by the user unit and turns y down.
    PrAffine2 linear = page;
    if (noRotate) {
        float unit = prF32Sqrt(page.a * page.a + page.b * page.b);
        linear = PrAffine2{unit, 0, 0, -unit, 0, 0};
    }
    linear.e = 0;
    linear.f = 0;
    if (noZoom)
        linear = prAffine2Concat(linear, prAffine2Scale(PrVec2{1 / in.options.zoom, 1 / in.options.zoom}));
    PrAffine2 placed = prAffine2Concat(prAffine2Concat(prAffine2Translate(PrVec2{-anchor.x, -anchor.y}), linear),
        prAffine2Translate(shown));
    return prAffine2Concat(placed, inverseOr(page));
}

// Draws the annotation at `index` of the page, if it shows for the draw's intent and zoom, from its appearance, over
// what the recording holds. What it shows is not the page's text.
void drawAnnotation(Interpreter& in, uint32_t index) {
    const PdfPageAnnotations& annotations = pdfDocumentAnnotations(*in.document, in.page);
    const PrPdfAnnotation& annotation = annotations.annotations[index];
    if (!prPdfAnnotationShows(in.document, &annotation, in.options.intent, in.options.zoom))
        return;
    PdfAppearance appearance = pdfAnnotationAppearance(*in.document, in.page, index, in.options.diagnostics);
    if (appearance.form.kind != PrPdfKind_Stream)
        return;
    PrAffine2 placement = appearance.made ? prAffine2Identity() : fitted(in, appearance.form, annotation.rect);
    placement = prAffine2Concat(placement, unzoomedUnrotated(in, annotation));
    in.states.push(initialState(in, placement));
    ++in.unshown;
    drawForm(in, appearance.form, appearance.object);
    --in.unshown;
    in.states.pop();
}

// Begins the draw of the page at `index` into `recorder`, in the page's space: the interpreter's state, the page's
// transform and its clip to its crop box.
void beginPage(Interpreter& in, const PrPdfDocument* document, uint32_t index, const PrPdfDrawOptions& options,
        PrDrawRecorder* recorder) {
    PrPdfPage page = prPdfDocumentPage(document, index);
    in.document = document;
    in.file = prPdfDocumentFile(document);
    in.options = options;
    in.recorder = recorder;
    in.page = index;
    in.oc = PdfOptionalContent{.document = document, .intent = options.intent, .zoom = options.zoom};
    in.pageTransform = prAffine2FromDAffine2(prPdfPageTransform(&page));
    in.pageRotation = page.rotation;
    in.textClip = prPathCreate();
    in.path = prPathCreate();
    in.scope.resources = page.resources;
    // A page's own output intents are used over the document's (14.11.5).
    PrPdfValue intents = pdfDocumentPageFind(*document, index, "OutputIntents");
    if (intents.kind != PrPdfKind_Array || intents.count == 0)
        intents = pdfDocumentGet(in.file, prPdfDocumentCatalog(document), "OutputIntents");
    pdfColorCacheSetOutputIntents(colorContext(in), intents);
    in.scope.markObject = page.object.number;
    in.scope.base = prAffine2Identity();
    in.scope.toPage = prAffine2Identity();
    in.scope.area = page.boxes[PrPdfBox_Crop];
    prDrawPushTransform(recorder, PrDrawTransform{.affine = prPdfPageTransform(&page)});
    prDrawPushClip(recorder, PrDrawClip{.geometry = prDrawGeometryRect(page.boxes[PrPdfBox_Crop])});
}

// Ends the draw that beginPage began, and frees what it held.
void endPage(Interpreter& in) {
    prDrawPop(in.recorder);
    prDrawPop(in.recorder);
    for (const PrDrawFilter* filter : in.filters)
        prDrawFilterRelease(filter);
    for (const BuiltMask& mask : in.masks)
        prDrawPictureRelease(mask.picture);
    for (PrDrawRecorder* recorder : in.idle)
        prDrawRecorderDestroy(recorder);
    in.idle.reset();
    prPathDestroy(in.textClip);
    prPathDestroy(in.path);
    prRawStringReset(&in.actualText);
    prRawStringReset(&in.runText);
    in.glyphs.reset();
    in.glyphTransforms.reset();
    in.clusters.reset();
    in.states.reset();
    in.stack.reset();
    in.marks.reset();
    in.masks.reset();
    in.filters.reset();
    in.forms.reset();
    pdfColorCacheReset(in.colors);
    in.arena.reset();
}

// Records the page at `index` into `recorder` as prPdfPageDraw does, and adds the characters that it shows to `shown`,
// if it is not null.
void drawPage(const PrPdfDocument* document, uint32_t index, const PrPdfDrawOptions& options, PrDrawRecorder* recorder,
        PdfShownText* PR_NULLABLE shown) {
    Interpreter in{};
    in.shown = shown;
    beginPage(in, document, index, options, recorder);
    PrPdfPage page = prPdfDocumentPage(document, index);
    PrRect crop = page.boxes[PrPdfBox_Crop];
    // The page group is isolated (11.4.7): its blend modes blend with a transparent backdrop, not with the paper, and a
    // group within that starts with its backdrop reads no further than the page. The content is recorded first, to
    // learn whether one does.
    PrDrawRecorder* outer = beginPicture(in);
    const PrBlob* content = contentOf(in, page.contents, page.object.number);
    if (content != nullptr) {
        in.states.push(initialState(in, prAffine2Identity()));
        interpretContent(in, prBlobBytes(content));
        popEntriesTo(in, 0);
        in.states.count = 0;
        prBlobRelease(content);
    }
    const PrDrawPicture* contents = finishPicture(in, outer);
    PrDrawLayer pageGroup = prDrawLayerDefault();
    pageGroup.bounds = crop;
    pageGroup.isolated = true;
    pageGroup.backdropRoot = in.readsBackdrop;
    prDrawPushLayer(recorder, &pageGroup);
    prDrawEmbed(recorder, contents, PrDVec2{0, 0});
    prDrawPop(recorder);
    prDrawPictureRelease(contents);
    // The annotations draw over the page as it composites over the paper, in the order of Annots (12.5.2).
    if (options.annotations) {
        uint32_t count = pdfDocumentAnnotations(*document, index).count;
        for (uint32_t i = 0; i < count; ++i)
            drawAnnotation(in, i);
    }
    endPage(in);
}

} // namespace

void pdfPageShowText(const PrPdfDocument* document, uint32_t index, PrPdfDiagnostics* PR_NULLABLE diagnostics,
        PdfShownText* out) {
    PR_ASSERT(index < prPdfDocumentPageCount(document));
    PrPdfDrawOptions options = prPdfDrawOptionsDefault();
    options.diagnostics = diagnostics;
    options.annotations = false;
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    drawPage(document, index, options, recorder, out);
    prDrawPictureRelease(prDrawRecorderFinish(recorder));
    prDrawRecorderDestroy(recorder);
}

} // namespace pr_impl

using namespace pr_impl;

PrPdfDrawOptions prPdfDrawOptionsDefault(void) {
    return PrPdfDrawOptions{
        .codec = nullptr,
        .textures = nullptr,
        .diagnostics = nullptr,
        .intent = PrPdfIntent_Display,
        .zoom = 1,
        .annotations = true,
    };
}

void prPdfPageDraw(const PrPdfDocument* document, uint32_t index, const PrPdfDrawOptions* PR_NULLABLE options,
        PrDrawRecorder* recorder) {
    PR_ASSERT(index < prPdfDocumentPageCount(document));
    drawPage(document, index, options != nullptr ? *options : prPdfDrawOptionsDefault(), recorder, nullptr);
}

void prPdfAnnotationDraw(const PrPdfDocument* document, uint32_t index, uint32_t annotation,
        const PrPdfDrawOptions* PR_NULLABLE options, PrDrawRecorder* recorder) {
    PR_ASSERT(index < prPdfDocumentPageCount(document));
    PR_ASSERT(annotation < pdfDocumentAnnotations(*document, index).count);
    Interpreter in{};
    beginPage(in, document, index, options != nullptr ? *options : prPdfDrawOptionsDefault(), recorder);
    drawAnnotation(in, annotation);
    endPage(in);
}

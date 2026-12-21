// Plans as text, for tests and diagnostics, and what steps read.

#include "pr/draw_plan.h"

#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/mem.h"
#include "pr/raw_array.h"

#include "draw/src/draw_shadow.h"
#include "draw/src/draw_stream.h"

namespace pr_impl {

namespace {

using namespace pr;

void appendText(PrRawString* out, PrStringView text) {
    prRawStringAppend(out, text);
}

void appendNumber(PrRawString* out, float value) {
    char text[kPrF64TextMaxBytes + 1];
    text[0] = ' ';
    size_t size = prF32Format(value, text + 1);
    prRawStringAppend(out, PrStringView{text, size + 1});
}

void appendU32(PrRawString* out, uint32_t value) {
    appendText(out, " ");
    prRawStringAppendU64(out, value, 10);
}

void appendI32(PrRawString* out, int32_t value) {
    appendText(out, value < 0 ? " -" : " ");
    prRawStringAppendU64(out, uint64_t(value < 0 ? -int64_t(value) : int64_t(value)), 10);
}

void appendBox(PrRawString* out, PrIRect box) {
    appendText(out, " [");
    appendI32(out, box.left);
    appendI32(out, box.top);
    appendI32(out, box.right);
    appendI32(out, box.bottom);
    appendText(out, " ]");
}

void appendColor(PrRawString* out, PrColor16 color) {
    PrColor c = prColorFromColor16(color);
    appendText(out, " color");
    appendNumber(out, c.r);
    appendNumber(out, c.g);
    appendNumber(out, c.b);
    appendNumber(out, c.a);
}

const char* const kSurfaceKinds[] = {"target", "transient", "kept", "node", "beneath"};
const char* const kSurfaceFormats[] = {"color8", "colorf16", "alphaf16", "coverage8", "target"};
const char* const kStepOps[] = {
    "offset", "flood", "color-matrix", "transfer", "composite", "arithmetic", "blend", "blur-x", "blur-y", "reduce",
    "expand", "morphology-x", "morphology-y", "convolution", "turbulence", "pad", "shadow", "displacement", "lighting",
    "mix", "convert", "limit",
};

void appendName(PrRawString* out, const char* const* names, uint32_t count, uint32_t value) {
    appendText(out, " ");
    if (value < count) {
        appendText(out, names[value]);
    } else {
        appendText(out, "?");
        prRawStringAppendU64(out, value, 10);
    }
}

// Appends a surface's cause as one word: its name with hyphens between its words.
void appendCause(PrRawString* out, PrDrawSurfaceCause cause) {
    PrStringView name = prDrawSurfaceCauseName(cause);
    appendText(out, " ");
    for (size_t i = 0; i < name.size; ++i) {
        char c = name.data[i] == ' ' ? '-' : name.data[i];
        prRawStringAppend(out, PrStringView{&c, 1});
    }
}

const char* const kModes[] = {"blend", "opaque", "add", "read", "write"};
const char* const kPrograms[] = {"solid", "glyph", "image", "generic", "read"};
const char* const kPaintForms[] = {"", " image", " view", " ramp"};
const char* const kCovers[] = {"", "rounded", "ring", "shadow", "wedge", "page", "cell", "view"};

// Appends a stream pass's runs, in the order they draw, each with its instances: their quads of pixels, colors, paints
// and covers.
void appendStream(PrRawString* out, const PrDrawStream* stream, uint32_t pass) {
    PrDrawStreamPassData data;
    prDrawStreamPass(stream, pass, &data);
    const uint32_t runCount = data.runCount;
    RawArray<uint8_t> written;
    RawArray<uint8_t> records;
    RawArray<uint32_t> firsts;
    written.resize(data.instanceBytes);
    records.resize(data.recordBytes);
    firsts.resize(runCount);
    prDrawStreamWriteInstances(stream, pass, 0, nullptr, written.data, firsts.data);
    prDrawStreamWriteRecords(stream, pass, nullptr, nullptr, records.data);
    for (uint32_t r = 0; r < runCount; ++r) {
        const PrDrawStreamRun& run = data.runs[r];
        appendText(out, "    run");
        appendName(out, kModes, uint32_t(countOf(kModes)), run.mode);
        appendName(out, kPrograms, uint32_t(countOf(kPrograms)), run.program);
        appendText(out, "\n");
        const uint32_t bytes = prDrawStreamInstanceBytes(run.program);
        for (uint32_t i = 0; i < run.count; ++i) {
            PrDrawStreamInstanceQuad q;
            prDrawStreamInstanceRead(run.program, written.data + firsts.data[r] + i * bytes, &q);
            appendText(out, "      quad");
            appendBox(out, PrIRect{q.lo.x, q.lo.y, q.hi.x, q.hi.y});
            appendColor(out, q.color);
            appendText(out, q.paint <= PrDrawStreamPaintForm_Ramp ? kPaintForms[q.paint] : " ?");
            if (q.paint == PrDrawStreamPaintForm_View) {
                PrDrawStreamViewRecord view;
                prMemCopy(&view, records.data + (q.paintAt - data.recordBase), sizeof(view));
                appendText(out, " slot");
                appendU32(out, view.slot);
            }
            for (const PrDrawStreamCoverRef& c : q.covers) {
                const uint32_t kind = c.kind & kPrDrawStreamCoverKind;
                if (kind == PrDrawStreamCover_None)
                    continue;
                appendText(out, " ");
                appendText(out, kind < 8 ? kCovers[kind] : "?");
                if (kind == PrDrawStreamCover_View)
                    appendU32(out, c.source);
                if ((c.kind & kPrDrawStreamCoverAliased) != 0)
                    appendText(out, "-aliased");
                if ((c.kind & kPrDrawStreamCoverInvert) != 0)
                    appendText(out, "-inverted");
            }
            appendText(out, "\n");
        }
    }
    firsts.reset();
    records.reset();
    written.reset();
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrStringView prDrawSurfaceCauseName(PrDrawSurfaceCause cause) {
    switch (cause) {
        case PrDrawSurfaceCause_Projection: return "projection";
        case PrDrawSurfaceCause_Filter: return "filter";
        case PrDrawSurfaceCause_Backdrop: return "backdrop";
        case PrDrawSurfaceCause_Mask: return "mask";
        case PrDrawSurfaceCause_Blending: return "blending";
        case PrDrawSurfaceCause_Isolation: return "isolation";
        case PrDrawSurfaceCause_Opacity: return "opacity";
        case PrDrawSurfaceCause_ClipMask: return "clip mask";
        case PrDrawSurfaceCause_Source: return "source";
        case PrDrawSurfaceCause_Snapshot: return "snapshot";
        case PrDrawSurfaceCause_Root: return "root";
        case PrDrawSurfaceCause_Glyphs: return "glyphs";
        default: return "";
    }
}

void prDrawPlanRampTable(const PrDrawRampPiece* pieces, uint32_t pieceCount, PrDrawRampTable* table) {
    constexpr uint32_t steps = kPrDrawPlanRampSteps;
    if (pieceCount == 0) {
        prMemZero(table->cells, sizeof(table->cells));
        return;
    }
    // A step holds the parameters from its start up to the next step's, and the last step holds 1 as well. A piece that
    // starts at the next step's start belongs to that step alone.
    uint32_t first = prDrawRampPieceAt(pieces, pieceCount, 0, 0);
    for (uint32_t i = 0; i < steps; ++i) {
        float end = float(i + 1) / float(steps);
        uint32_t last = prDrawRampPieceAt(pieces, pieceCount, end, first);
        uint32_t next = last;
        if (i + 1 < steps && last > first && !(pieces[last].start < end))
            --last;
        table->cells[i][0] = first;
        table->cells[i][1] = last;
        first = next;
    }
    table->cells[steps][0] = 0;
    table->cells[steps][1] = prDrawRampPieceAt(pieces, pieceCount, 0, 0);
    table->cells[steps + 1][0] = prDrawRampPieceAt(pieces, pieceCount, 1, 0);
    table->cells[steps + 1][1] = pieceCount - 1;
}

float prDrawPlanShadowCoverage(const PrDrawPlanShadowRecord* record, PrVec2 point, PrVec2 dx, PrVec2 dy) {
    return drawShadowCoverage(record, point, dx, dy);
}

bool prDrawStepReadsAtPixel(PrDrawStepOp op, uint32_t input) {
    switch (op) {
        case PrDrawStepOp_ColorMatrix:
        case PrDrawStepOp_Transfer:
        case PrDrawStepOp_Convert:
        case PrDrawStepOp_Limit:
            return input == 0;
        case PrDrawStepOp_Composite:
        case PrDrawStepOp_Arithmetic:
        case PrDrawStepOp_Blend:
            return input < 2;
        case PrDrawStepOp_Mix:
            return input < 3;
        case PrDrawStepOp_Shadow:
            return input == 0;
        case PrDrawStepOp_Displacement:
            return input == 1;
        default:
            return false;
    }
}

PrRawString prDrawPlanDump(const PrDrawPlan* plan) {
    PrRawString out{};
    PrRawString* o = &out;
    appendText(o, "plan");
    appendU32(o, plan->extent.x);
    appendU32(o, plan->extent.y);
    appendText(o, plan->format == PrPixelFormat_RgbaF16 ? " half\n" : "\n");
    for (uint32_t i = 0; i < plan->surfaceCount; ++i) {
        const PrDrawPlanSurface& s = plan->surfaces[i];
        appendText(o, "surface");
        appendU32(o, i);
        appendName(o, kSurfaceKinds, 5, s.kind);
        appendName(o, kSurfaceFormats, 5, s.format);
        if (i != 0)
            appendCause(o, s.cause);
        appendBox(o, s.box);
        if ((s.flags & PrDrawSurfaceFlag_Drawn) != 0)
            appendText(o, " drawn");
        if ((s.flags & PrDrawSurfaceFlag_Mipmapped) != 0)
            appendText(o, " mipmapped");
        if ((s.flags & PrDrawSurfaceFlag_Exact) != 0)
            appendText(o, " exact");
        if (s.key != 0)
            appendText(o, " keyed");
        appendText(o, " passes");
        appendU32(o, s.firstPass);
        appendU32(o, s.lastPass);
        appendText(o, "\n");
    }
    for (uint32_t i = 0; i < plan->viewCount; ++i) {
        const PrDrawPlanView& v = plan->views[i];
        appendText(o, "view");
        appendU32(o, i);
        if (v.surface != 0) {
            appendText(o, " surface");
            appendU32(o, v.surface - 1);
        }
        if (v.under != 0) {
            appendText(o, " over view");
            appendU32(o, v.under - 1);
        } else {
            appendText(o, " over");
            appendColor(o, v.color);
        }
        appendText(o, "\n");
    }
    // Each Draw pass with the runs of its pass of the streams.
    for (uint32_t i = 0; i < plan->passCount; ++i) {
        const PrDrawPlanPass& pass = plan->passes[i];
        appendText(o, "pass");
        appendU32(o, i);
        appendText(o, pass.kind == PrDrawPassKind_Draw ? " draw" : pass.kind == PrDrawPassKind_Step ? " step" : " copy");
        appendText(o, " surface");
        appendU32(o, pass.surface);
        if ((pass.flags & PrDrawPassFlag_Clear) != 0)
            appendText(o, " clear");
        if ((pass.flags & PrDrawPassFlag_Beneath) != 0)
            appendText(o, " beneath");
        if ((pass.flags & PrDrawPassFlag_Render) != 0)
            appendText(o, " render");
        if (pass.kind == PrDrawPassKind_Copy) {
            appendText(o, " from");
            appendU32(o, pass.from);
            appendBox(o, pass.box);
        }
        if (pass.kind == PrDrawPassKind_Step) {
            for (uint32_t k = 0; k < pass.stepCount; ++k)
                appendName(o, kStepOps, PrDrawStepOp_Count, plan->steps[pass.step + k].op);
            appendBox(o, plan->steps[pass.step + pass.stepCount - 1].box);
        }
        if (pass.snapshot != 0) {
            appendText(o, " snapshot view");
            appendU32(o, pass.snapshot - 1);
        }
        if (pass.readCount != 0) {
            appendText(o, " reads");
            for (uint32_t r = 0; r < pass.readCount; ++r)
                appendU32(o, plan->reads[pass.firstRead + r]);
        }
        if (pass.kind == PrDrawPassKind_Draw && pass.slotCount != 0) {
            appendText(o, " slots");
            for (uint32_t k = 0; k < pass.slotCount; ++k) {
                appendText(o, " view");
                appendU32(o, plan->slots[pass.firstSlot + k]);
            }
        }
        appendText(o, "\n");
        if (pass.kind == PrDrawPassKind_Draw && plan->stream != nullptr)
            appendStream(o, plan->stream, pass.stream);
    }
    for (uint32_t i = 0; i < plan->releaseCount; ++i)
        appendText(o, "release\n");
    return out;
}

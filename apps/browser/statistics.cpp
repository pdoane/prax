// The frames' statistics as a table of rows.

#include "apps/browser/statistics.h"

#include "pr/ascii.h"
#include "pr/kit_box.h"
#include "pr/kit_panel.h"
#include "pr/kit_text.h"
#include "pr/sort.h"
#include "pr/string_ops.h"

namespace browser {

namespace {

// Returns a count of pixels as a multiple of the viewport's, which the renderer's figures are measured against. A
// multiple too small to show at two places is shown as an upper bound, so that it does not read as nothing.
String multiple(uint64_t pixels, uint64_t viewport) {
    double times = viewport != 0 ? double(pixels) / double(viewport) : 0;
    if (pixels != 0 && times < 0.005)
        return "<0.01×";
    return format("{:.2f}×", times);
}

// Returns a count, or nothing for zero.
String count(uint64_t n) {
    return n != 0 ? format("{}", n) : String();
}

// Returns milliseconds at two places, or nothing if none were measured.
String millis(double ms) {
    return ms > 0 ? format("{:.2f}", ms) : String();
}

// Appends a row of the values.
template <typename... Values>
void addRow(StatsPart& part, PrStringView label, Values&&... values) {
    StatsRow row{.label = label};
    (row.values.push(String(static_cast<Values&&>(values))), ...);
    part.rows.push(move(row));
}

// The rows of the GPU's time by what the renderer drew: the frame's data, then groups of surface causes.
struct GpuGroup {
    const char* label;
    uint32_t causes;            // bits of PrDrawSurfaceCause
};

constexpr uint32_t causeBit(PrDrawSurfaceCause cause) {
    return 1u << cause;
}

constexpr GpuGroup kGpuGroups[] = {
    {"backdrop", causeBit(PrDrawSurfaceCause_Backdrop)},
    {"filter", causeBit(PrDrawSurfaceCause_Filter)},
    {
        "layers", causeBit(PrDrawSurfaceCause_Isolation) | causeBit(PrDrawSurfaceCause_Opacity) |
            causeBit(PrDrawSurfaceCause_Blending) | causeBit(PrDrawSurfaceCause_Projection),
    },
    {"masks", causeBit(PrDrawSurfaceCause_Mask) | causeBit(PrDrawSurfaceCause_ClipMask)},
    {
        "other surfaces", causeBit(PrDrawSurfaceCause_Source) | causeBit(PrDrawSurfaceCause_Snapshot) |
            causeBit(PrDrawSurfaceCause_Root) | causeBit(PrDrawSurfaceCause_Glyphs),
    },
};
static_assert(PrDrawSurfaceCause_Count <= 32);

// The height of a row of the panel's tables, in px. Every cell has it, so that the rows of a table's columns line up
// whatever the role of their text.
constexpr float kRowHeight = 15;

// The least width of a column of values, in px: that of the values that it usually shows, so that a column keeps its
// width as they change.
constexpr float kValueWidth = 44;

// The least width of a side of the panel, in px, so that a side keeps its width as the work's names come and go.
constexpr float kSideWidth = 230;

// Creates a cell of a column of the panel's tables.
void cell(PrKit* kit, PrLayoutNode column, PrStringView text, PrKitTextStyle style) {
    PrLayoutNode label = prKitLabel(kit, column, {.text = text}, style);
    prKitPlace(kit, label, {.height = prKitPx(kRowHeight)});
}

} // namespace

PrStringView frameCauseName(FrameCause cause) {
    switch (cause) {
        case FrameCause_Input: return "input";
        case FrameCause_Commit: return "commit";
        case FrameCause_Scroll: return "scroll";
        case FrameCause_Animation: return "animation";
        case FrameCause_Image: return "image";
        case FrameCause_Chrome: return "chrome";
        case FrameCause_Tab: return "tab";
        case FrameCause_Window: return "window";
        case FrameCause_Statistics: return "statistics";
        case FrameCause_Other: return "other";
        case FrameCause_Count: break;
    }
    return "";
}

Array<StatsPart> statsParts(const FrameFigures& figures) {
    const FrameAverages& a = figures.averages;
    const PrDrawStats& s = figures.draw;
    Array<StatsPart> parts;

    // The time of a rendered frame on the window's thread and on the GPU, on average and at most.
    StatsPart time{.heading = "Frame time", .side = StatsSide_Time};
    time.columns.push("ms");
    time.columns.push("max");
    addRow(time, "thread", millis(a.cpu), millis(figures.longestFrame));
    addRow(time, "wait", millis(a.wait), String());
    addRow(time, "submit", millis(a.submit), String());
    addRow(time, "GPU", millis(a.gpu), String());
    addRow(time, "skipped frame", millis(a.skipped), String());
    addRow(time, "event", millis(a.events), millis(figures.longestEvent));
    parts.push(move(time));

    // The GPU's time on what the renderer drew, by the causes of its surfaces, with the surfaces' counts and areas. The
    // target is the rest of the frame's GPU time: the render into the window, and what the device spends around it.
    StatsPart gpu{.heading = "GPU", .side = StatsSide_Time};
    gpu.columns.push("ms");
    gpu.columns.push("surfaces");
    gpu.columns.push("× view");
    bool timed = figures.timed != 0;
    double prepared = a.prepare.data;
    addRow(gpu, "data", timed ? millis(a.prepare.data) : String(), String(), String());
    for (const GpuGroup& group : kGpuGroups) {
        double ms = 0;
        uint32_t surfaces = 0;
        uint64_t pixels = 0;
        for (uint32_t c = 0; c < PrDrawSurfaceCause_Count; ++c) {
            if ((group.causes & causeBit(PrDrawSurfaceCause(c))) == 0)
                continue;
            ms += a.prepare.surfaces[c];
            surfaces += s.plan.surfaceCauses[c].count;
            pixels += s.plan.surfaceCauses[c].pixels;
        }
        prepared += ms;
        addRow(gpu, group.label, timed ? millis(ms) : String(), count(surfaces),
            surfaces != 0 ? multiple(pixels, figures.pixels) : String());
    }
    addRow(gpu, "target", timed ? millis(a.gpu - prepared) : String(), String(), String());
    addRow(gpu, "total", millis(a.gpu), count(s.plan.surfaces),
        s.plan.surfaces != 0 ? multiple(s.plan.surfacePixels, figures.pixels) : String());
    if (a.prepare.untimed != 0)
        addRow(gpu, "untimed spans", String(), count(a.prepare.untimed), String());
    parts.push(move(gpu));

    // The work of the threads by name, so that a kind keeps its place among the others: each kind's count, its average
    // and its longest, in milliseconds.
    StatsPart work{.heading = "Work", .side = StatsSide_Time};
    work.columns.push("count");
    work.columns.push("ms");
    work.columns.push("max");
    Array<const WorkFigure*> kinds;
    for (const WorkFigure& w : figures.work)
        kinds.push(&w);
    sortItems(kinds.span(), [](const WorkFigure* x, const WorkFigure* y) { return prStringCompare(x->name, y->name) < 0; });
    for (const WorkFigure* w : kinds)
        addRow(work, w->name, count(w->count), millis(w->count != 0 ? w->total / double(w->count) : 0),
            millis(w->longest));
    if (!work.rows.isEmpty())
        parts.push(move(work));

    // The frames of the second: the rate and the counters are always shown, so that the panel says whether frames run
    // and render, then the frames by each cause that asked for them.
    StatsPart frames{.heading = "Frames", .side = StatsSide_Content};
    addRow(frames, "per second", format("{:.1f}", a.framesPerSecond));
    addRow(frames, "rendered", format("{}", figures.rendered));
    addRow(frames, "handled", format("{}", figures.handled));
    addRow(frames, "skipped", count(figures.skipped));
    for (uint32_t c = 0; c < FrameCause_Count; ++c)
        addRow(frames, frameCauseName(FrameCause(c)), count(figures.causes[c]));
    parts.push(move(frames));

    // What the renderer drew for the second's last frame, and the surfaces that it keeps: those that the plan read
    // without drawing them, those that it drew to be kept, the texels of all that it keeps, and the memory of the
    // surface textures that the executor keeps for its frames, in MiB.
    StatsPart draw{.heading = "Draw", .side = StatsSide_Content};
    uint64_t shaded = 0;
    for (uint32_t i = 0; i < s.pipelineCount; ++i)
        shaded += s.pipelines[i].pixels;
    addRow(draw, "passes", count(s.devicePasses));
    addRow(draw, "splits", count(s.plan.splits));
    addRow(draw, "draws", count(s.deviceDraws));
    addRow(draw, "primitives", count(s.primitives));
    addRow(draw, "overdraw", shaded != 0 ? multiple(shaded, figures.pixels) : String());
    addRow(draw, "fragments taken", count(s.fragmentsTaken));
    addRow(draw, "fragments planned", count(s.fragmentsPlanned));
    addRow(draw, "kept read", count(s.plan.keptSurfaces));
    addRow(draw, "kept drawn", count(s.plan.keptSurfacesDrawn));
    addRow(draw, "kept held", s.keptTexels != 0 ? multiple(s.keptTexels, figures.pixels) : String());
    addRow(draw, "surface MiB", s.surfaceBytes != 0 ? format("{:.1f}", double(s.surfaceBytes) / double(1u << 20)) : String());
    parts.push(move(draw));

    // How the executor read the images that the last frame sampled: in place, or through a copy by its reason, the slow
    // paths that a page should rarely take. They sit beside the times, the shorter side.
    StatsPart images{.heading = "Images", .side = StatsSide_Time};
    addRow(images, "in place", count(s.images.inPlace));
    addRow(images, "extracted", count(s.images.extracted));
    addRow(images, "limited", count(s.images.limited));
    addRow(images, "premultiplied", count(s.images.premultiplied));
    addRow(images, "resolved", count(s.images.resolved));
    parts.push(move(images));

    StatsPart pipelines{.heading = "Pipelines", .side = StatsSide_Content};
    pipelines.columns.push("instances");
    pipelines.columns.push("draws");
    pipelines.columns.push("share");
    for (uint32_t i = 0; i < s.pipelineCount; ++i) {
        const PrDrawPipelineStats& p = s.pipelines[i];
        if (p.primitives == 0)
            continue;
        addRow(pipelines, p.name, format("{}", p.primitives), format("{}", p.draws),
            format("{:.1f}%", shaded != 0 ? 100 * double(p.pixels) / double(shaded) : 0.0));
    }
    if (!pipelines.rows.isEmpty())
        parts.push(move(pipelines));
    return parts;
}

String statsLine(const Array<StatsPart>& parts) {
    String line;
    for (const StatsPart& part : parts) {
        for (const StatsRow& row : part.rows) {
            bool any = false;
            for (const String& value : row.values)
                any = any || !value.isEmpty();
            if (!any)
                continue;
            if (!line.isEmpty())
                line.append(' ');
            // The part's first word names it, and the row's label follows with hyphens for spaces.
            for (char c : part.heading) {
                if (c == ' ')
                    break;
                line.append(prAsciiLower(c));
            }
            line.append('.');
            for (char c : row.label)
                line.append(c == ' ' ? '-' : c);
            line.append('=');
            // A value that a row leaves empty is left out.
            bool first = true;
            for (const String& value : row.values) {
                if (value.isEmpty())
                    continue;
                if (!first)
                    line.append('/');
                line.append(value);
                first = false;
            }
        }
    }
    return line;
}

PrLayoutNode statsPanel(PrKit* kit, PrLayoutNode parent, const Array<StatsPart>& parts) {
    PrKitPanelStyle style{
        .box = {.direction = PrKitDirection_Row, .gap = 18, .padding = prKitEdgesXY(8, 10)},
        .background = PrKitBackground_Panel,
        .rules = PrKitRuleFlag_All,
    };
    PrLayoutNode panel = prKitPanel(kit, parent, {}, style);
    PrKitTextStyle heading{.role = PrKitTextRole_Caption, .tone = PrKitTone_Muted, .wrap = PrKitWrap_Nowrap};
    PrKitTextStyle label{.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Secondary, .wrap = PrKitWrap_Nowrap};
    PrKitTextStyle header{
        .role = PrKitTextRole_Meta,
        .tone = PrKitTone_Faint,
        .wrap = PrKitWrap_Nowrap,
        .align = PrKitTextAlign_End,
    };
    PrKitTextStyle value{
        .role = PrKitTextRole_Mono,
        .tone = PrKitTone_Primary,
        .wrap = PrKitWrap_Nowrap,
        .align = PrKitTextAlign_End,
    };
    PrKitTextStyle empty = value;
    empty.tone = PrKitTone_Faint;
    PrLayoutNode sides[2];
    for (PrLayoutNode& side : sides)
        side = prKitBox(kit, panel, {}, {.gap = 8, .place = {.minWidth = prKitPx(kSideWidth)}});
    for (const StatsPart& part : parts) {
        // The heading takes the row of the columns' headers, in capitals as the kit's captions are.
        uint32_t columnCount = part.columns.count();
        for (const StatsRow& row : part.rows)
            columnCount = row.values.count() > columnCount ? row.values.count() : columnCount;
        PrLayoutNode table = prKitBox(kit, sides[part.side], {}, {.direction = PrKitDirection_Row, .gap = 10});
        PrLayoutNode labels = prKitBox(kit, table, {}, {.place = {.flex = PrKitFlex_Grow}});
        String capitals;
        for (char c : part.heading)
            capitals.append(prAsciiUpper(c));
        cell(kit, labels, capitals, heading);
        for (const StatsRow& row : part.rows)
            cell(kit, labels, row.label, label);
        for (uint32_t c = 0; c < columnCount; ++c) {
            PrLayoutNode column = prKitBox(kit, table, {},
                {.place = {.minWidth = prKitPx(kValueWidth), .flex = PrKitFlex_Fixed}});
            cell(kit, column, c < part.columns.count() ? part.columns[c].view() : PrStringView(""), header);
            for (const StatsRow& row : part.rows) {
                bool shown = c < row.values.count() && !row.values[c].isEmpty();
                cell(kit, column, shown ? row.values[c].view() : PrStringView("–"), shown ? value : empty);
            }
        }
    }
    return panel;
}

} // namespace browser

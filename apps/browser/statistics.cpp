// The frames' statistics as a table of rows.

#include "apps/browser/statistics.h"

#include "pr/ascii.h"
#include "pr/kit_box.h"
#include "pr/kit_panel.h"
#include "pr/kit_text.h"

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

// Appends a row of one value.
void addRow(StatsPart& part, PrStringView label, String value) {
    StatsRow row{.label = label};
    row.values.push(move(value));
    part.rows.push(move(row));
}

// Appends a row of a count, unless the count is zero.
void addCount(StatsPart& part, PrStringView label, uint64_t count) {
    if (count != 0)
        addRow(part, label, format("{}", count));
}

// Appends a row of milliseconds, unless none were measured.
void addMillis(StatsPart& part, PrStringView label, double millis) {
    if (millis > 0)
        addRow(part, label, format("{:.2f}", millis));
}

// The height of a row of the panel's tables, in px. Every cell has it, so that the rows of a table's columns line up
// whatever the role of their text.
constexpr float kRowHeight = 15;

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

    // The frame: the counters and the rate are always shown, so that the panel says whether frames run and render.
    StatsPart frame{.heading = "Frame"};
    addRow(frame, "handled", format("{}", figures.handled));
    addRow(frame, "rendered", format("{}", figures.rendered));
    addRow(frame, "frames/s", format("{:.1f}", a.framesPerSecond));
    addMillis(frame, "thread ms", a.cpu);
    addMillis(frame, "events ms", a.events);
    addMillis(frame, "longest event ms", figures.longestEvent);
    addMillis(frame, "wait ms", a.wait);
    addMillis(frame, "GPU ms", a.gpu);
    addCount(frame, "passes", s.devicePasses);
    addCount(frame, "splits", s.plan.splits);
    addCount(frame, "draws", s.deviceDraws);
    addCount(frame, "primitives", s.primitives);
    addCount(frame, "fragments taken", s.fragmentsTaken);
    addCount(frame, "fragments planned", s.fragmentsPlanned);
    uint64_t shaded = 0;
    for (uint32_t i = 0; i < s.pipelineCount; ++i)
        shaded += s.pipelines[i].pixels;
    if (shaded != 0)
        addRow(frame, "overdraw", multiple(shaded, figures.pixels));
    parts.push(move(frame));

    StatsPart causes{.heading = "Frames by cause"};
    for (uint32_t c = 0; c < FrameCause_Count; ++c)
        addCount(causes, frameCauseName(FrameCause(c)), figures.causes[c]);
    addCount(causes, "skipped", figures.skipped);
    if (!causes.rows.isEmpty())
        parts.push(move(causes));

    StatsPart surfaces{.heading = "Surfaces"};
    surfaces.columns.push("count");
    surfaces.columns.push("× view");
    for (uint32_t c = 0; c < PrDrawSurfaceCause_Count; ++c) {
        const PrDrawSurfaceStats& cause = s.plan.surfaceCauses[c];
        if (cause.count == 0)
            continue;
        StatsRow row{.label = prDrawSurfaceCauseName(PrDrawSurfaceCause(c))};
        row.values.push(format("{}", cause.count));
        row.values.push(multiple(cause.pixels, figures.pixels));
        surfaces.rows.push(move(row));
    }
    if (s.plan.surfaces != 0) {
        StatsRow total{.label = "total"};
        total.values.push(format("{}", s.plan.surfaces));
        total.values.push(multiple(s.plan.surfacePixels, figures.pixels));
        surfaces.rows.push(move(total));
    }
    // The surfaces that the frame keeps: those that the plan read without drawing them, which no other row counts,
    // those that it drew to be kept, which a cause's row counts, and the texels of all that it keeps.
    addCount(surfaces, "kept read", s.plan.keptSurfaces);
    addCount(surfaces, "kept drawn", s.plan.keptSurfacesDrawn);
    if (s.keptTexels != 0) {
        StatsRow held{.label = "kept held"};
        held.values.push(String());
        held.values.push(multiple(s.keptTexels, figures.pixels));
        surfaces.rows.push(move(held));
    }
    // The memory of the surface textures that the executor keeps for its frames, in MiB.
    if (s.surfaceBytes != 0) {
        StatsRow pool{.label = "surface MiB"};
        pool.values.push(format("{:.1f}", double(s.surfaceBytes) / double(1u << 20)));
        pool.values.push(String());
        surfaces.rows.push(move(pool));
    }
    if (!surfaces.rows.isEmpty())
        parts.push(move(surfaces));

    StatsPart pipelines{.heading = "Pipelines"};
    pipelines.columns.push("instances");
    pipelines.columns.push("draws");
    pipelines.columns.push("share");
    for (uint32_t i = 0; i < s.pipelineCount; ++i) {
        const PrDrawPipelineStats& p = s.pipelines[i];
        if (p.primitives == 0)
            continue;
        StatsRow row{.label = p.name};
        row.values.push(format("{}", p.primitives));
        row.values.push(format("{}", p.draws));
        row.values.push(format("{:.1f}%", shaded != 0 ? 100 * double(p.pixels) / double(shaded) : 0.0));
        pipelines.rows.push(move(row));
    }
    if (!pipelines.rows.isEmpty())
        parts.push(move(pipelines));
    return parts;
}

String statsLine(const Array<StatsPart>& parts) {
    String line;
    for (const StatsPart& part : parts) {
        for (const StatsRow& row : part.rows) {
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
            // A value that a row leaves blank, under a column that does not apply to it, is left out.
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
        .box = {.gap = 8, .padding = prKitEdgesXY(8, 10)},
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
    for (const StatsPart& part : parts) {
        // The heading takes the row of the columns' headers, in capitals as the kit's captions are.
        uint32_t columnCount = part.columns.count();
        for (const StatsRow& row : part.rows)
            columnCount = row.values.count() > columnCount ? row.values.count() : columnCount;
        PrLayoutNode table = prKitBox(kit, panel, {}, {.direction = PrKitDirection_Row, .gap = 14});
        PrLayoutNode labels = prKitBox(kit, table, {}, {.place = {.flex = PrKitFlex_Grow}});
        String capitals;
        for (char c : part.heading)
            capitals.append(prAsciiUpper(c));
        cell(kit, labels, capitals, heading);
        for (const StatsRow& row : part.rows)
            cell(kit, labels, row.label, label);
        for (uint32_t c = 0; c < columnCount; ++c) {
            PrLayoutNode column = prKitBox(kit, table, {}, {.place = {.flex = PrKitFlex_Fixed}});
            cell(kit, column, c < part.columns.count() ? part.columns[c].view() : PrStringView(""), header);
            for (const StatsRow& row : part.rows)
                cell(kit, column, c < row.values.count() ? row.values[c].view() : PrStringView(""), value);
        }
    }
    return panel;
}

} // namespace browser

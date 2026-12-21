#include "pr/forma_chart.h"

#include "pr/bit_cast.h"
#include "pr/draw_picture.h"
#include "pr/float.h"
#include "pr/hash.h"
#include "pr/path.h"
#include "pr/text_buffer.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

constexpr float kDefaultHeight = 240;
constexpr float kBarMax = 24;                   // the thickest that a bar grows, in px
constexpr float kBarEnd = 4;                    // the radius of the end of a bar that is away from zero
constexpr float kGap = 2;                       // between bars side by side, and between the parts of a stack
constexpr float kLine = 2;
constexpr float kDot = 4;                       // the radius of a point on a line
constexpr float kRing = 2;                      // the ring around a point, in the surface's color
constexpr float kWash = 0.12f;                  // how much of a series' color the wash below its line shows
constexpr float kLabelLine = 16;                // the height of a line of an axis' labels
constexpr float kLabelRoom = 56;                // the room that a category's label takes along the axis

// What a chart keeps: the category that the keys reach.
struct ChartState {
    uint32_t focus;
};

// The values that a chart's axis spans, from `lo` to `hi`, and the step between its ticks, which both are multiples of.
struct Axis {
    double lo;
    double hi;
    double step;
};

// Where a chart's plot draws: its size in px, whether its categories run from its end toward its start, and the
// category that the pointer or the keys reach, or UINT32_MAX.
struct Plot {
    PrVec2 size;
    bool mirrored;
    uint32_t active;
};

// Returns the axis that values from `least` to `most` fit on, with zero on it, in about four round steps.
Axis axisOf(double least, double most) {
    least = least < 0 ? least : 0;
    most = most > 0 ? most : 0;
    double span = most - least;
    if (span <= 0)
        span = 1;
    double raw = span / 4;
    double magnitude = prF64Pow(10, prF64Floor(prF64Log10(raw)));
    double unit = raw / magnitude;
    double step = unit <= 1 ? 1 : unit <= 2 ? 2 : unit <= 2.5 ? 2.5 : unit <= 5 ? 5 : 10;
    step *= magnitude;
    double lo = prF64Floor(least / step) * step;
    double hi = prF64Ceil(most / step) * step;
    if (hi <= lo)
        hi = lo + step;
    return Axis{.lo = lo, .hi = hi, .step = step};
}

// Returns the distance of `value` from the top of a plot `height` px tall, on `axis`.
float placeOf(const Axis& axis, double value, float height) {
    return float((axis.hi - value) / (axis.hi - axis.lo)) * height;
}

// Returns the value of `series` in `category`, as the chart's marks place it: its own, or the top of its part of the
// stack.
double reachOf(const PrFormaChart& chart, uint32_t series, uint32_t category) {
    if (!chart.stacked)
        return chart.series[series].values[category];
    double sum = 0;
    for (uint32_t s = 0; s <= series; ++s)
        sum += chart.series[s].values[category];
    return sum;
}

// Returns the color of `series` in the look of `colors`.
PrColor seriesColor(const PrFormaColors& colors, const PrFormaChartSeries& series) {
    return colors.series[series.color % kPrFormaSeriesCount];
}

// Returns the identity of what drawPlot draws with the same arguments: a hash of everything that it reads.
uint64_t drawnIdentity(const PrFormaChart& chart, const Axis& axis, const Plot& plot, float thick, const PrFormaColors& c) {
    uint64_t hash = prHashBytes(&c, sizeof c, chart.kind);
    hash = prHashBytes(&axis, sizeof axis, hash);
    const uint64_t values[] = {
        bitCast<uint32_t>(plot.size.x),
        bitCast<uint32_t>(plot.size.y),
        bitCast<uint32_t>(thick),
        plot.mirrored,
        plot.active,
        chart.stacked,
        chart.categoryCount,
        chart.seriesCount,
    };
    hash = prHashBytes(values, sizeof values, hash);
    for (uint32_t k = 0; k < chart.seriesCount; ++k) {
        hash = prHashBytes(&chart.series[k].color, sizeof chart.series[k].color, hash);
        hash = prHashBytes(chart.series[k].values, chart.categoryCount * sizeof(double), hash);
    }
    // Zero names no identity.
    return hash != 0 ? hash : 1;
}

// Returns a paint that fills in `color`.
PrDrawPaint fillOf(PrColor color) {
    return PrDrawPaint{.color = prColor16FromColor(color)};
}

// Returns the rectangle from `x` to `x + width` in a plot that runs from its end if mirrored.
PrRect spanOf(const Plot& plot, float x, float width, float top, float bottom) {
    float left = plot.mirrored ? plot.size.x - x - width : x;
    return PrRect{.left = left, .top = top, .right = left + width, .bottom = bottom};
}

// Returns the middle of `category`'s band along the plot.
float middleOf(const Plot& plot, uint32_t category, uint32_t count) {
    float x = (float(category) + 0.5f) * plot.size.x / float(count);
    return plot.mirrored ? plot.size.x - x : x;
}

// Records the bars of each category, `thick` px each, side by side, or one stack, each with a rounded end away from
// zero, the parts of a stack apart by a gap.
void drawBars(PrDrawRecorder* recorder, const PrFormaChart& chart, const Axis& axis, const Plot& plot, float thick,
        const PrFormaColors& c) {
    uint32_t count = chart.categoryCount;
    float band = plot.size.x / float(count);
    uint32_t across = chart.stacked ? 1 : chart.seriesCount;
    float group = thick * float(across) + kGap * float(across - 1);
    for (uint32_t i = 0; i < count; ++i) {
        float start = (float(i) + 0.5f) * band - group / 2;
        for (uint32_t a = 0; a < across; ++a) {
            uint32_t from = chart.stacked ? 0 : a;
            uint32_t to = chart.stacked ? chart.seriesCount : a + 1;
            uint32_t end = from;
            for (uint32_t k = from; k < to; ++k)
                end = chart.series[k].values[i] != 0 ? k : end;
            for (uint32_t k = from; k < to; ++k) {
                double value = chart.series[k].values[i];
                if (value == 0)
                    continue;
                double base = chart.stacked && k > 0 ? reachOf(chart, k - 1, i) : 0;
                float y0 = placeOf(axis, base, plot.size.y);
                float y1 = placeOf(axis, base + value, plot.size.y);
                float top = y1 < y0 ? y1 : y0;
                float bottom = y1 < y0 ? y0 : y1;
                if (base != 0)
                    bottom -= kGap;
                if (bottom <= top)
                    continue;
                PrCornerRect shape{.rect = spanOf(plot, start + float(a) * (thick + kGap), thick, top, bottom)};
                if (k == end) {
                    float radius = kBarEnd < (bottom - top) ? kBarEnd : bottom - top;
                    PrCorner round{.radii = PrVec2{radius, radius}, .shape = 1};
                    bool up = value > 0;
                    shape.corners[up ? PrRectCorner_TopLeft : PrRectCorner_BottomLeft] = round;
                    shape.corners[up ? PrRectCorner_TopRight : PrRectCorner_BottomRight] = round;
                }
                prDrawShape(recorder, prDrawGeometryCornerRect(shape), fillOf(seriesColor(c, chart.series[k])));
            }
        }
    }
}

// Records the line of each series, and its wash for an area, down to zero or to the line of the series before it in a
// stack.
void drawLines(PrDrawRecorder* recorder, const PrFormaChart& chart, const Axis& axis, const Plot& plot,
        const PrFormaColors& c) {
    uint32_t count = chart.categoryCount;
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = kLine;
    stroke.shape.join = PrPathJoin_Round;
    stroke.shape.startCap = PrPathCap_Round;
    stroke.shape.endCap = PrPathCap_Round;
    PrPath* path = prPathCreate();
    for (uint32_t k = 0; k < chart.seriesCount; ++k) {
        PrColor color = seriesColor(c, chart.series[k]);
        prPathClear(path);
        for (uint32_t i = 0; i < count; ++i) {
            PrVec2 point{middleOf(plot, i, count), placeOf(axis, reachOf(chart, k, i), plot.size.y)};
            if (i == 0)
                prPathMoveTo(path, point);
            else
                prPathLineTo(path, point);
        }
        if (chart.kind == PrFormaChartKind_Area) {
            PrPath* wash = prPathClone(path);
            for (uint32_t i = count; i > 0; --i) {
                double base = chart.stacked && k > 0 ? reachOf(chart, k - 1, i - 1) : 0;
                prPathLineTo(wash, PrVec2{middleOf(plot, i - 1, count), placeOf(axis, base, plot.size.y)});
            }
            prPathClose(wash);
            float shown = chart.stacked ? kWash * 2 : kWash;
            prDrawShape(recorder, prDrawGeometryPath(wash, PrPathFillRule_NonZero), fillOf(formaFade(color, shown)));
            prPathDestroy(wash);
        }
        PrDrawPaint paint = fillOf(color);
        paint.stroke = &stroke;
        prDrawShape(recorder, prDrawGeometryPath(path, PrPathFillRule_NonZero), paint);
    }
    prPathDestroy(path);
}

// Records the plot: a line across it at each tick, the one at zero a step stronger, the marks of the values, and at the
// active category, a wash behind its bars, or a line down the plot with a point on each line.
void drawPlot(PrDrawRecorder* recorder, const PrFormaChart& chart, const Axis& axis, const Plot& plot, float thick,
        const PrFormaColors& c) {
    uint32_t count = chart.categoryCount;
    float band = plot.size.x / float(count);
    bool bars = chart.kind == PrFormaChartKind_Bar;
    if (bars && plot.active != UINT32_MAX) {
        PrRect wash = spanOf(plot, float(plot.active) * band, band, 0, plot.size.y);
        PrCorner round{.radii = PrVec2{kBarEnd, kBarEnd}, .shape = 1};
        PrCornerRect shape{.rect = wash, .corners = {round, round, round, round}};
        prDrawShape(recorder, prDrawGeometryCornerRect(shape), fillOf(c.hover));
    }
    uint32_t steps = uint32_t((axis.hi - axis.lo) / axis.step + 0.5);
    for (uint32_t i = 0; i <= steps; ++i) {
        double value = axis.hi - double(i) * axis.step;
        bool zero = value > -axis.step / 2 && value < axis.step / 2;
        float y = prF32Floor(placeOf(axis, value, plot.size.y));
        y = y < plot.size.y - 1 ? y : plot.size.y - 1;
        PrRect line{.left = 0, .top = y, .right = plot.size.x, .bottom = y + 1};
        prDrawShape(recorder, prDrawGeometryRect(line), fillOf(zero ? c.borderStrong : c.border));
    }
    if (bars) {
        drawBars(recorder, chart, axis, plot, thick, c);
        return;
    }
    drawLines(recorder, chart, axis, plot, c);
    if (plot.active == UINT32_MAX)
        return;
    float x = middleOf(plot, plot.active, count);
    PrRect cross{.left = x - 0.5f, .top = 0, .right = x + 0.5f, .bottom = plot.size.y};
    prDrawShape(recorder, prDrawGeometryRect(cross), fillOf(c.borderStrong));
    for (uint32_t k = 0; k < chart.seriesCount; ++k) {
        PrVec2 point{x, placeOf(axis, reachOf(chart, k, plot.active), plot.size.y)};
        prDrawShape(recorder, prDrawGeometryEllipse(point, PrVec2{kDot + kRing, kDot + kRing}), fillOf(c.surface));
        PrDrawPaint dot = fillOf(seriesColor(c, chart.series[k]));
        prDrawShape(recorder, prDrawGeometryEllipse(point, PrVec2{kDot, kDot}), dot);
    }
}

// Writes the name of `category`: its label and the value of each series in it.
PrStringView nameOf(const PrFormaChart& chart, uint32_t category, PrIntlNumberFormat* format, PrIntlFormatted* number,
        PrTextBuffer* out) {
    prTextBufferClear(out);
    prTextBufferAppendUtf8(out, chart.categories[category]);
    for (uint32_t s = 0; s < chart.seriesCount; ++s) {
        prTextBufferAppendUtf8(out, s == 0 ? ": " : ", ");
        prTextBufferAppendUtf8(out, chart.series[s].label);
        prTextBufferAppendUtf8(out, " ");
        prTextBufferAppendUtf8(out, formaNumber(format, chart.series[s].values[category], number));
    }
    return prTextBufferView(out);
}

// Creates the tooltip of `category`'s values beside its band `cell`.
void tooltipOf(UiBuilder& ui, PrLayoutNode cell, PrLayoutNode plot, const PrFormaChart& chart, uint32_t category,
        const PrFormaTokens& t, PrIntlNumberFormat* format, PrIntlFormatted* number) {
    const PrFormaColors& c = t.colors;
    UiElement tip = ui.popup({
        .from = cell,
        .key = formaPortalKey(ui, plot, FormaFloatKind_Chart, 0),
        .anchor = cell,
        .placement = formaPlacement(ui, cell, PrFormaSide_End, PrFormaAlign_Start, 8),
        .takesFocus = false,
    });
    formaPanel(tip, t);
    tip.flexCol().gap(4).px(10).py(8).minW(140).textSize(t.sizes.textSmall).pointerEventsNone();
    ui.div(tip, 1).medium().textColor(c.text).text(chart.categories[category]);
    for (uint32_t k = 0; k < chart.seriesCount; ++k) {
        UiElement row = ui.div(tip, k + 2).flex().itemsCenter().gap(8);
        ui.div(row, 1).size(10).rounded(2).shrink0().bg(seriesColor(c, chart.series[k]));
        ui.div(row, 2).flex1().textColor(c.textMuted).text(chart.series[k].label);
        ui.div(row, 3).medium().textColor(c.text).tabularNums()
            .text(formaNumber(format, chart.series[k].values[category], number));
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaChart(PrUiBuilder* builder, PrLayoutNode parent, PrFormaChart chart) {
    PR_ASSERT(chart.categoryCount > 0);
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    const FormaNumbers& numbers = formaNumbers(ui, parent);
    uint32_t count = chart.categoryCount;
    float height = chart.height > 0 ? chart.height : kDefaultHeight;

    double least = 0;
    double most = 0;
    for (uint32_t i = 0; i < count; ++i) {
        for (uint32_t k = 0; k < chart.seriesCount; ++k) {
            PR_ASSERT(!chart.stacked || chart.series[k].values[i] >= 0);
            double value = reachOf(chart, k, i);
            least = value < least ? value : least;
            most = value > most ? value : most;
        }
    }
    Axis axis = axisOf(least, most);
    double reach = -axis.lo > axis.hi ? -axis.lo : axis.hi;
    PrIntlNumberFormat* tickFormat = reach >= 10000 ? numbers.compact : numbers.decimal;
    PrIntlFormatted number{};

    UiElement e = ui.div(parent, chart.key).flexCol().gap(s.gap * 1.5f).w(uiFull()).minW(0);
    UiElement body = ui.div(e, 1).flex().itemsStart().gap(s.gap);

    // The axis' labels, a tick's at each line across the plot, top to bottom, their middles on the lines. The plot's
    // list names each category's values, so the labels only show them.
    UiElement ticks = ui.div(body, 1).flexCol().justifyBetween().itemsEnd().h(height + kLabelLine).mt(-kLabelLine / 2)
        .shrink0().textSize(s.textSmall).textColor(c.textMuted).tabularNums().hideSemantics();
    uint32_t steps = uint32_t((axis.hi - axis.lo) / axis.step + 0.5);
    for (uint32_t i = 0; i <= steps; ++i)
        ui.div(ticks, i + 1).h(kLabelLine).leading(kLabelLine).whitespaceNowrap()
            .text(formaNumber(tickFormat, axis.hi - double(i) * axis.step, &number));

    // The plot, which the keys move along, a list of its categories.
    UiElement column = ui.div(body, 2).flex1().minW(0).flexCol().gap(6);
    UiElement plot = ui.div(column, 1).relative().h(height).rounded(s.radius).focusable();
    PrVec2 extent{};
    prUiExtent(context, plot.node(), PrUiAxisFlag_Both, &extent);
    if (extent.x <= 0)
        prUiRequestRound(context, PrUiRoundTiming_ThisFrame);
    Plot drawn{
        .size = PrVec2{extent.x, height},
        .mirrored = ui.nodeDirection(parent) == PrTextDirection_Rtl,
        .active = UINT32_MAX,
    };
    ChartState& state = ui.state<ChartState>(plot.node());
    state.focus = state.focus < count ? state.focus : count - 1;
    PrAppKey forward = PrAppKey(drawn.mirrored ? PrAppKey_Left : PrAppKey_Right);
    PrAppKey back = PrAppKey(drawn.mirrored ? PrAppKey_Right : PrAppKey_Left);
    if (prUiKeyPressed(context, plot.node(), forward, 0) && state.focus + 1 < count)
        ++state.focus;
    if (prUiKeyPressed(context, plot.node(), back, 0) && state.focus > 0)
        --state.focus;
    if (prUiKeyPressed(context, plot.node(), PrAppKey_Home, 0))
        state.focus = 0;
    if (prUiKeyPressed(context, plot.node(), PrAppKey_End, 0))
        state.focus = count - 1;
    plot.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_List, .name = chart.name});
    formaFocusRing(plot, t, plot.focusVisible());

    // A band for each category, in the direction of the text, that the pointer reaches, and the tooltip of the one that
    // the pointer is on, or else that the keys reach while focus shows.
    UiElement bands = ui.div(plot, 1).absolute().inset(0).flex();
    bool pointed = bands.hovered();
    bool keyed = !pointed && plot.focusVisible();
    PrTextBuffer name{};
    for (uint32_t i = 0; i < count; ++i) {
        UiElement cell = ui.div(bands, i + 1).flex1().minW(0).hFull();
        cell.semantics(PrSemanticNodeDesc{
            .role = PrSemanticRole_ListItem,
            .name = nameOf(chart, i, numbers.decimal, &number, &name),
        });
        bool active = pointed ? cell.hovered() : keyed && i == state.focus;
        if (!active)
            continue;
        drawn.active = i;
        state.focus = i;
        tooltipOf(ui, cell.node(), plot.node(), chart, i, t, numbers.decimal, &number);
        prUiActiveDescendant(context, plot.node(), cell.node());
    }
    prTextBufferReset(&name);

    // The marks, drawn over the bands, which the pointer passes through, as the plot was laid out last.
    float band = drawn.size.x / float(count);
    uint32_t across = chart.stacked ? 1 : chart.seriesCount;
    float thick = (band * 0.8f - kGap * float(across - 1)) / float(across);
    thick = thick < kBarMax ? thick : kBarMax;
    thick = thick > 1 ? thick : 1;
    auto record = [&](PrDrawRecorder* recorder) {
        if (drawn.size.x > 0)
            drawPlot(recorder, chart, axis, drawn, thick, c);
    };
    ui.drawing(plot, drawnIdentity(chart, axis, drawn, thick, c), record, 2).absolute().top(0).left(0).sizeFull()
        .pointerEventsNone();

    // The categories' labels below the plot, as many as have room, which the plot's list names.
    UiElement labels = ui.div(column, 2).flex().textSize(s.textSmall).textColor(c.textMuted).hideSemantics();
    uint32_t every = band > 0 && band < kLabelRoom ? uint32_t(prF64Ceil(double(kLabelRoom / band))) : 1;
    for (uint32_t i = 0; i < count; ++i) {
        UiElement label = ui.div(labels, i + 1).flex1().minW(0).textCenter().whitespaceNowrap();
        if (i % every == 0)
            label.text(chart.categories[i]);
    }

    // A legend for more than one series.
    if (chart.seriesCount > 1) {
        UiElement legend = ui.div(e, 2).flex().flexWrap().justifyCenter().gapX(16).gapY(4).textSize(s.textSmall)
            .textColor(c.textMuted);
        for (uint32_t k = 0; k < chart.seriesCount; ++k) {
            UiElement item = ui.div(legend, k + 1).flex().itemsCenter().gap(6);
            ui.div(item, 1).size(10).rounded(2).bg(seriesColor(c, chart.series[k]));
            ui.div(item, 2).text(chart.series[k].label);
        }
    }
    prIntlFormattedReset(&number);
    return e.node();
}

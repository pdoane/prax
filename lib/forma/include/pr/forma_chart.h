// Forma's chart: the values of a few series across categories, as bars, lines or areas, on one axis.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What marks a chart draws its values with: a bar for each value, rising from zero, a line through the values of each
// series, or a line with a wash below it down to zero.
enum {
    PrFormaChartKind_Bar,
    PrFormaChartKind_Line,
    PrFormaChartKind_Area,
};
typedef uint8_t PrFormaChartKind;

// A series of a chart: its label, its value in each category, and its color, by its place among the look's series
// colors (PrFormaColors), below kPrFormaSeriesCount. The caller keeps a series' color with it, so that its color does
// not change as other series come and go.
typedef struct PrFormaChartSeries {
    PrStringView label;
    const double* values;
    uint32_t color;
} PrFormaChartSeries;

// A chart: its key, its kind, its name, the labels of its categories, and its series, each with a value for every
// category. Its series stack, each on those before it, if `stacked` is set, and their values are then none below zero.
// The height of its plot in px, 240 for 0.
typedef struct PrFormaChart {
    PrUiKey key;
    PrFormaChartKind kind;
    PrStringView name;
    const PrStringView* categories;
    uint32_t categoryCount;
    const PrFormaChartSeries* series;
    uint32_t seriesCount;
    bool stacked;
    float height;
} PrFormaChart;

// Creates a chart that fills the width of `parent`, and returns it. Its axis starts from zero, or reaches it, and has
// round values, which it writes in the forma's locale, as does its tooltip. A legend names its series when it has more
// than one. The pointer on a category, or Left and Right, Home and End while the plot has focus, show that category's
// values in a tooltip. The plot is a list of the categories, each named by its label and its values.
PrLayoutNode prFormaChart(PrUiBuilder* builder, PrLayoutNode parent, PrFormaChart chart);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

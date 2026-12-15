#include "text/src/text_geometry.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/text_unit.h"
#include "pr/unicode_grapheme.h"

namespace pr_impl {

namespace {

// The geometry of text with no layout: its bytes' paragraphs as lines, in the paragraph's direction, a unit apart.
struct TextLines {
    PrStringView text;
    uint64_t node;
    PrTextDirection direction;
    RawArray<PrTextLineStop> stops;
};

// Answers the line that starts at byte `start`, which is line `index`.
void textLinesAnswer(TextLines& lines, uint32_t start, uint32_t index, PrTextLine* out) {
    PrStringView text = lines.text;
    uint32_t end = prTextParagraphEnd(text, start);
    PrStringView view{text.data, end};
    lines.stops.clear();
    bool reversed = lines.direction == PrTextDirection_Rtl;
    float along = 0;
    for (uint32_t b = start;; b = uint32_t(prUnicodeGraphemeNext(view, b))) {
        lines.stops.push(PrTextLineStop{{lines.node, b, PrTextAffinity_Downstream}, reversed ? -along : along});
        along += 1;
        if (b >= end)
            break;
    }
    for (uint32_t i = 0, j = lines.stops.count; reversed && i + 1 < j; ++i) {
        --j;
        PrTextLineStop kept = lines.stops.data[i];
        lines.stops.data[i] = lines.stops.data[j];
        lines.stops.data[j] = kept;
    }
    float first = lines.stops.data[0].along;
    float last = lines.stops.last().along;
    *out = PrTextLine{
        .stops = lines.stops.data,
        .stopCount = lines.stops.count,
        .flow = PrTextFlow_HorizontalTb,
        .direction = lines.direction,
        .startStop = reversed ? lines.stops.count - 1 : 0,
        .endStop = reversed ? 0 : lines.stops.count - 1,
        .bounds = PrRect{first, float(index), last, float(index + 1)},
    };
}

// Returns the number of paragraphs that end before byte `at`.
uint32_t textLinesIndex(PrStringView text, uint32_t at) {
    uint32_t index = 0;
    for (uint32_t i = 0; i < at && i < text.size; ++i)
        index += text.data[i] == '\n' ? 1 : 0;
    return index;
}

bool textLinesLine(void* PR_NULLABLE context, PrTextPosition at, PrTextStep step, PrTextLine* out) {
    TextLines& lines = *static_cast<TextLines*>(context);
    PrStringView text = lines.text;
    uint32_t start = prTextParagraphStart(text, at.offset);
    if (step == PrTextStep_Next) {
        uint32_t end = prTextParagraphEnd(text, at.offset);
        if (end >= text.size)
            return false;
        start = end + 1;
    } else if (step == PrTextStep_Previous) {
        if (start == 0)
            return false;
        start = prTextParagraphStart(text, start - 1);
    }
    textLinesAnswer(lines, start, textLinesIndex(text, start), out);
    return true;
}

bool textLinesNear(void* PR_NULLABLE context, PrVec2 point, PrTextLine* out) {
    TextLines& lines = *static_cast<TextLines*>(context);
    PrStringView text = lines.text;
    uint32_t wanted = point.y > 0 ? uint32_t(point.y) : 0;
    uint32_t start = 0;
    uint32_t index = 0;
    while (index < wanted) {
        uint32_t end = prTextParagraphEnd(text, start);
        if (end >= text.size)
            break;
        start = end + 1;
        ++index;
    }
    textLinesAnswer(lines, start, index, out);
    return true;
}

PrStringView textLinesText(void* PR_NULLABLE context, uint64_t) {
    return static_cast<TextLines*>(context)->text;
}

void textLinesDestroy(void* PR_NULLABLE context) {
    TextLines* lines = static_cast<TextLines*>(context);
    lines->stops.reset();
    prMemoryFree(lines);
}

// Returns the physical coordinate of `along` on a line of `flow`.
float physicalAlong(PrTextFlow flow, float along) {
    return flow == PrTextFlow_SidewaysLr ? -along : along;
}

// Returns the coordinate along a line of `flow` of `point`.
float alongOf(PrTextFlow flow, PrVec2 point) {
    switch (flow) {
        case PrTextFlow_HorizontalTb: return point.x;
        case PrTextFlow_SidewaysLr: return -point.y;
        default: return point.y;
    }
}

// Returns the rectangle from `a` to `b` along a line of `flow`, across its bounds.
PrRect spanRect(PrTextFlow flow, const PrRect& bounds, float a, float b) {
    float low = physicalAlong(flow, a);
    float high = physicalAlong(flow, b);
    if (low > high) {
        float kept = low;
        low = high;
        high = kept;
    }
    if (flow == PrTextFlow_HorizontalTb)
        return PrRect{low, bounds.top, high, bounds.bottom};
    return PrRect{bounds.left, low, bounds.right, high};
}

// The nodes of a range in the order of the text, and the bytes of each that it holds.
struct RangeNodes {
    struct Part {
        uint64_t node;
        uint32_t low;
        uint32_t high;
    };

    RawArray<Part> parts;

    void gather(const PrTextGeometry& g, PrTextPosition start, PrTextPosition end) {
        uint64_t node = start.node;
        for (;;) {
            uint32_t low = node == start.node ? start.offset : 0;
            uint32_t high = node == end.node ? end.offset : UINT32_MAX;
            parts.push(Part{node, low, high});
            if (node == end.node)
                break;
            PrTextSeparation separation = PrTextSeparation_None;
            node = textNodeStep(g, node, PrTextStep_Next, &separation);
            if (node == 0)
                break;
        }
    }

    const Part* PR_NULLABLE find(uint64_t node) const {
        for (uint32_t i = 0; i < parts.count; ++i) {
            if (parts.data[i].node == node)
                return &parts.data[i];
        }
        return nullptr;
    }
};

// How near two places stand along a line to be one, in the units of `along`.
constexpr float kSamePlace = 0.01f;

// A copy of a line, whose stops outlive the geometry's next call.
struct LineCopy {
    PrTextLine line;
    RawArray<PrTextLineStop> stops;

    void take(const PrTextLine& from) {
        line = from;
        stops.clear();
        stops.append(from.stops, from.stopCount);
        line.stops = stops.data;
    }
};

// Returns true if two lines are one: they start at one place and lie in one box.
bool sameLine(const PrTextLine& a, const PrTextLine& b) {
    if (a.stopCount != b.stopCount || a.stopCount == 0)
        return false;
    PrTextPosition p = a.stops[a.startStop].position;
    PrTextPosition q = b.stops[b.startStop].position;
    return textSameOffset(p, q) && p.affinity == q.affinity && a.bounds == b.bounds;
}

// Appends the rectangles of `range`'s text on `line`, merging runs that meet.
void appendLineRects(const PrTextLine& line, const RangeNodes& range, RawArray<PrRect>& out) {
    bool open = false;
    float runLow = 0;
    float runHigh = 0;
    auto flush = [&]() {
        if (open)
            out.push(spanRect(line.flow, line.bounds, runLow, runHigh));
        open = false;
    };
    for (uint32_t k = 0; k + 1 < line.stopCount; ++k) {
        const PrTextLineStop& a = line.stops[k];
        const PrTextLineStop& b = line.stops[k + 1];
        if (a.position.node != b.position.node || b.along - a.along < kSamePlace)
            continue;
        const RangeNodes::Part* part = range.find(a.position.node);
        if (part == nullptr)
            continue;
        // The text between the two stops, and the place of each of its ends.
        bool ascending = a.position.offset <= b.position.offset;
        uint32_t low = ascending ? a.position.offset : b.position.offset;
        uint32_t high = ascending ? b.position.offset : a.position.offset;
        float lowAlong = ascending ? a.along : b.along;
        float highAlong = ascending ? b.along : a.along;
        uint32_t from = low > part->low ? low : part->low;
        uint32_t to = high < part->high ? high : part->high;
        if (from >= to)
            continue;
        // A range that ends inside a cluster, such as a ligature, holds the part of it that its bytes make.
        float span = float(high - low);
        float fromAlong = lowAlong + (highAlong - lowAlong) * float(from - low) / span;
        float toAlong = lowAlong + (highAlong - lowAlong) * float(to - low) / span;
        float x0 = fromAlong < toAlong ? fromAlong : toAlong;
        float x1 = fromAlong < toAlong ? toAlong : fromAlong;
        if (open && x0 <= runHigh + kSamePlace && x1 >= runLow - kSamePlace) {
            runLow = x0 < runLow ? x0 : runLow;
            runHigh = x1 > runHigh ? x1 : runHigh;
            continue;
        }
        flush();
        open = true;
        runLow = x0;
        runHigh = x1;
    }
    flush();
}

// Returns the text that `separation` puts between two nodes in a copy.
PrStringView separatorOf(PrTextSeparation separation) {
    switch (separation) {
        case PrTextSeparation_Line: return PR_SV("\n");
        case PrTextSeparation_Paragraph: return PR_SV("\n\n");
        default: return PrStringView{};
    }
}

// Returns the bytes of `text` from `low` to `high`, clamped to it.
PrStringView slice(PrStringView text, uint32_t low, uint32_t high) {
    uint32_t size = uint32_t(text.size);
    high = high < size ? high : size;
    low = low < high ? low : high;
    return PrStringView{text.data + low, high - low};
}

} // namespace

uint32_t textStopIndex(const PrTextLine& line, PrTextPosition at) {
    uint32_t found = UINT32_MAX;
    uint32_t nearest = UINT32_MAX;
    for (uint32_t i = 0; i < line.stopCount; ++i) {
        PrTextPosition p = line.stops[i].position;
        if (textSameOffset(p, at) && p.affinity == at.affinity)
            return i;
        if (p.node != at.node)
            continue;
        uint32_t distance = p.offset < at.offset ? at.offset - p.offset : p.offset - at.offset;
        if (distance < nearest) {
            nearest = distance;
            found = i;
        }
    }
    return found != UINT32_MAX ? found : 0;
}

uint64_t textNodeStep(const PrTextGeometry& g, uint64_t node, PrTextStep step, PrTextSeparation* separation) {
    *separation = PrTextSeparation_None;
    if (g.nodeStep == nullptr)
        return 0;
    return g.nodeStep(g.context, node, step, separation);
}

PrTextPosition textEdge(const PrTextGeometry& g, PrTextPosition at, bool end) {
    uint64_t node = at.node;
    PrTextSeparation separation = PrTextSeparation_None;
    PrTextStep step = end ? PrTextStep_Next : PrTextStep_Previous;
    for (uint64_t adjacent = textNodeStep(g, node, step, &separation); adjacent != 0;
            adjacent = textNodeStep(g, node, step, &separation))
        node = adjacent;
    uint32_t offset = end ? uint32_t(g.nodeText(g.context, node).size) : 0;
    return PrTextPosition{node, offset, PrTextAffinity_Downstream};
}

void TextJoinedParagraph::gather(const PrTextGeometry& g, uint64_t node) {
    uint64_t first = node;
    PrTextSeparation separation = PrTextSeparation_None;
    for (;;) {
        uint64_t before = textNodeStep(g, first, PrTextStep_Previous, &separation);
        if (before == 0 || separation != PrTextSeparation_None)
            break;
        first = before;
    }
    uint32_t size = 0;
    for (uint64_t at = first; at != 0;) {
        PrStringView t = g.nodeText(g.context, at);
        pieces.push(Piece{at, size, uint32_t(t.size)});
        size += uint32_t(t.size);
        uint64_t after = textNodeStep(g, at, PrTextStep_Next, &separation);
        at = after != 0 && separation == PrTextSeparation_None ? after : 0;
    }
    if (pieces.count == 1) {
        text = g.nodeText(g.context, first);
        return;
    }
    for (uint32_t i = 0; i < pieces.count; ++i) {
        PrStringView t = g.nodeText(g.context, pieces.data[i].node);
        joined.append(t.data, uint32_t(t.size));
    }
    text = PrStringView{joined.data, joined.count};
}

uint32_t TextJoinedParagraph::flatten(PrTextPosition at) const {
    for (uint32_t i = 0; i < pieces.count; ++i) {
        if (pieces.data[i].node == at.node) {
            uint32_t offset = at.offset < pieces.data[i].size ? at.offset : pieces.data[i].size;
            return pieces.data[i].start + offset;
        }
    }
    return 0;
}

PrTextPosition TextJoinedParagraph::position(uint32_t flat, bool forward) const {
    uint32_t chosen = 0;
    for (uint32_t i = 0; i < pieces.count; ++i) {
        const Piece& p = pieces.data[i];
        if (forward ? flat <= p.start + p.size : flat >= p.start) {
            chosen = i;
            if (forward)
                break;
        }
    }
    const Piece& p = pieces.data[chosen];
    uint32_t offset = flat - p.start;
    bool ends = forward && offset == p.size && offset != 0 && chosen + 1 < pieces.count;
    PrTextAffinity affinity = ends ? PrTextAffinity_Upstream : PrTextAffinity_Downstream;
    return PrTextPosition{p.node, offset, affinity};
}

void TextJoinedParagraph::reset() {
    pieces.reset();
    joined.reset();
}

bool textHit(const PrTextGeometry& g, PrVec2 point, TextHit* out) {
    PrTextLine line{};
    if (g.lineNear == nullptr || !g.lineNear(g.context, point, &line) || line.stopCount == 0)
        return false;
    float along = alongOf(line.flow, point);
    uint32_t nearest = 0;
    float distance = kPrF32Infinity;
    for (uint32_t i = 0; i < line.stopCount; ++i) {
        float d = prF32Abs(line.stops[i].along - along);
        if (d < distance) {
            distance = d;
            nearest = i;
        }
    }
    // Of the stops at one place, the point's side chooses: the line-left one for a point line-left of it.
    float place = line.stops[nearest].along;
    uint32_t first = nearest;
    uint32_t last = nearest;
    while (first > 0 && line.stops[first - 1].along == place)
        --first;
    while (last + 1 < line.stopCount && line.stops[last + 1].along == place)
        ++last;
    uint32_t chosen = along < place ? first : last;
    out->caret = line.stops[chosen].position;
    // The character under the point lies between the stops on either side of it, at different places of one node.
    uint32_t left = UINT32_MAX;
    for (uint32_t k = 0; k + 1 < line.stopCount; ++k) {
        const PrTextLineStop& a = line.stops[k];
        const PrTextLineStop& b = line.stops[k + 1];
        if (a.position.node != b.position.node || b.along - a.along < kSamePlace)
            continue;
        if (left == UINT32_MAX || along >= a.along)
            left = k;
        if (along < b.along)
            break;
    }
    if (left == UINT32_MAX) {
        out->character = out->caret;
        out->character.affinity = PrTextAffinity_Downstream;
        return true;
    }
    PrTextPosition a = line.stops[left].position;
    PrTextPosition b = line.stops[left + 1].position;
    out->character = PrTextPosition{a.node, a.offset < b.offset ? a.offset : b.offset, PrTextAffinity_Downstream};
    return true;
}

} // namespace pr_impl

using namespace pr_impl;

PrTextGeometry prTextGeometryFromText(PrStringView text, uint64_t node, PrTextDirection direction) {
    TextLines* lines = allocZeroed<TextLines>();
    lines->text = text;
    lines->node = node;
    lines->direction = direction;
    return PrTextGeometry{
        .context = lines,
        .line = textLinesLine,
        .nodeText = textLinesText,
        .lineNear = textLinesNear,
        .destroy = textLinesDestroy,
    };
}

void prTextGeometryReset(PrTextGeometry* geometry) {
    if (geometry->destroy != nullptr)
        geometry->destroy(geometry->context);
    *geometry = PrTextGeometry{};
}

int32_t prTextPositionCompare(const PrTextGeometry* geometry, PrTextPosition a, PrTextPosition b) {
    const PrTextGeometry& g = *geometry;
    if (a.node == b.node)
        return a.offset < b.offset ? -1 : a.offset > b.offset ? 1 : 0;
    if (g.nodeOrder != nullptr)
        return g.nodeOrder(g.context, a.node, b.node) < 0 ? -1 : 1;
    // Steps out from `a` both ways at once, so that the cost is the distance between the two.
    uint64_t after = a.node;
    uint64_t before = a.node;
    PrTextSeparation separation = PrTextSeparation_None;
    while (after != 0 || before != 0) {
        if (after != 0) {
            after = textNodeStep(g, after, PrTextStep_Next, &separation);
            if (after == b.node)
                return -1;
        }
        if (before != 0) {
            before = textNodeStep(g, before, PrTextStep_Previous, &separation);
            if (before == b.node)
                return 1;
        }
    }
    return a.node < b.node ? -1 : 1;
}

bool prTextPositionFromPoint(const PrTextGeometry* geometry, PrVec2 point, PrTextPosition* out) {
    TextHit hit{};
    if (!textHit(*geometry, point, &hit))
        return false;
    *out = hit.caret;
    return true;
}

bool prTextCaretRect(const PrTextGeometry* geometry, PrTextPosition at, PrRect* out) {
    const PrTextGeometry& g = *geometry;
    PrTextLine line{};
    if (!g.line(g.context, at, PrTextStep_Same, &line) || line.stopCount == 0)
        return false;
    float along = line.stops[textStopIndex(line, at)].along;
    *out = spanRect(line.flow, line.bounds, along, along);
    return true;
}

uint32_t prTextRangeRects(const PrTextGeometry* geometry, PrTextPosition start, PrTextPosition end,
        PrRect* PR_NULLABLE out, uint32_t capacity) {
    const PrTextGeometry& g = *geometry;
    RawArray<PrRect> rects;
    RangeNodes range;
    LineCopy last{};
    LineCopy line{};
    PrTextLine answered{};
    bool lastFound = g.line(g.context, end, PrTextStep_Same, &answered);
    if (lastFound)
        last.take(answered);
    bool found = g.line(g.context, start, PrTextStep_Same, &answered);
    if (found && !textSameOffset(start, end)) {
        range.gather(g, start, end);
        line.take(answered);
        for (;;) {
            appendLineRects(line.line, range, rects);
            if (!lastFound || sameLine(line.line, last.line) || line.line.stopCount == 0)
                break;
            PrTextPosition on = line.line.stops[line.line.endStop].position;
            if (!g.line(g.context, on, PrTextStep_Next, &answered) || answered.stopCount == 0)
                break;
            line.take(answered);
            // A line that starts past the range's end is past the last line, as one that a layout dropped would be.
            if (prTextPositionCompare(geometry, line.line.stops[line.line.startStop].position, end) > 0)
                break;
        }
    }
    uint32_t count = rects.count;
    for (uint32_t i = 0; i < count && i < capacity; ++i)
        out[i] = rects.data[i];
    rects.reset();
    range.parts.reset();
    last.stops.reset();
    line.stops.reset();
    return count;
}

PrRawString prTextRangeText(const PrTextGeometry* geometry, PrTextPosition start, PrTextPosition end) {
    const PrTextGeometry& g = *geometry;
    PrRawString out = prRawStringEmpty();
    if (start.node == end.node) {
        prRawStringAppend(&out, slice(g.nodeText(g.context, start.node), start.offset, end.offset));
        return out;
    }
    prRawStringAppend(&out, slice(g.nodeText(g.context, start.node), start.offset, UINT32_MAX));
    for (uint64_t node = start.node;;) {
        PrTextSeparation separation = PrTextSeparation_None;
        node = textNodeStep(g, node, PrTextStep_Next, &separation);
        if (node == 0)
            break;
        prRawStringAppend(&out, separatorOf(separation));
        bool last = node == end.node;
        prRawStringAppend(&out, slice(g.nodeText(g.context, node), 0, last ? end.offset : UINT32_MAX));
        if (last)
            break;
    }
    return out;
}

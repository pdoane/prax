// The text of a PDF's pages (pr/pdf_text.h).
//
// A page's characters come from the interpreter (pdf/src/pdf_draw.h). They are grouped as pdfminer.six's layout
// analysis groups them, with its default parameters (LAParams): a character continues the line of the one before it in
// reading order where the two overlap across the line by half the smaller's height, and lie apart along it by less than
// twice the wider's width; a gap within a line of more than a tenth of a character's larger side is a word space; and a
// line joins the block of another that it overlaps along, lies within half its height of, is as high as and is aligned
// with at the left, the right or the center. Each character is measured in the frame of its own advance's axis, so that
// every direction of line groups alike. pdfminer orders the blocks of a page by grouping the two nearest again and
// again, nearest by the area that their union adds to theirs, and reading the groups that result in order of a key that
// weighs position across and along (boxes_flow 0.5). A tagged page's reading order is its structure tree's
// (pdf/src/pdf_structure.h), which the document's semantics reads too.

#include "pr/pdf_text.h"
#include "pdf/src/pdf_text.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/min_max.h"
#include "pr/pdf_draw.h"
#include "pr/pdf_file.h"
#include "pr/raw_array.h"
#include "pr/search.h"
#include "pr/sort.h"
#include "pr/unicode_bidi.h"
#include "pr/utf8.h"

#include "pdf/src/pdf_document.h"
#include "pdf/src/pdf_draw.h"
#include "pdf/src/pdf_structure.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

namespace {

// pdfminer.six's LAParams, as its defaults give them.
constexpr float kLineOverlap = 0.5f;
constexpr float kCharMargin = 2.0f;
constexpr float kWordMargin = 0.1f;
constexpr float kLineMargin = 0.5f;
constexpr float kBoxesFlow = 0.5f;

constexpr uint32_t kNone = ~0u;

// ---------------------------------------------------------------------------------------------------------------------
// Frames

// Returns the coordinate of `point` along lines of `flow`, which grows line-right.
float alongOf(PrTextFlow flow, PrVec2 point) {
    switch (flow) {
        case PrTextFlow_HorizontalTb: return point.x;
        case PrTextFlow_SidewaysLr: return -point.y;
        default: return point.y;
    }
}

// Returns the coordinate of `point` across lines of `flow`: y for horizontal lines, x for vertical ones.
float acrossOf(PrTextFlow flow, PrVec2 point) {
    return flow == PrTextFlow_HorizontalTb ? point.y : point.x;
}

// Returns the rectangle of the geometry's space whose extents are [a0, a1] along lines of `flow` and [c0, c1] across.
PrRect rectOf(PrTextFlow flow, float a0, float a1, float c0, float c1) {
    switch (flow) {
        case PrTextFlow_HorizontalTb: return PrRect{a0, c0, a1, c1};
        case PrTextFlow_SidewaysLr: return PrRect{c0, -a1, c1, -a0};
        default: return PrRect{c0, a0, c1, a1};
    }
}

// A character of a page. Along the axis of its flow, `a0` and `a1` bound its advance, and across it `c0` and `c1` bound
// its em box. `progress` is 1 for an advance that runs line-right and -1 for one that runs line-left, as upside-down
// text's does, and `sense` is 1 if its text starts at its line-left side. A line groups by the frame of its characters'
// own advance, `u`, so that a line at any angle groups as a horizontal one does.
struct Glyph {
    uint32_t shown;
    PrTextFlow flow;
    int8_t progress;
    int8_t sense;
    bool space;
    bool rtl;
    PrVec2 start;
    PrVec2 end;
    PrVec2 corners[4];
    PrVec2 u;
    float a0;
    float a1;
    float c0;
    float c1;
    uint32_t order;                 // in reading order, the place of its sequence, or kNone
    uint32_t element;               // the structure element that holds it, or kNone
};

float dot(PrVec2 a, PrVec2 b) {
    return a.x * b.x + a.y * b.y;
}

// The extent of a character in the frame whose axis is `u`: along it, and across it.
struct Extent {
    float a0;
    float a1;
    float c0;
    float c1;
};

Extent extentIn(const Glyph& g, PrVec2 u) {
    PrVec2 v{-u.y, u.x};
    Extent e{kPrF32Infinity, -kPrF32Infinity, kPrF32Infinity, -kPrF32Infinity};
    for (PrVec2 corner : g.corners) {
        e.a0 = min(e.a0, dot(corner, u));
        e.a1 = max(e.a1, dot(corner, u));
        e.c0 = min(e.c0, dot(corner, v));
        e.c1 = max(e.c1, dot(corner, v));
    }
    return e;
}

// Measures the shown character `c`, offset by `origin`.
Glyph glyphOf(const PdfShownChar& c, PrStringView text, PrVec2 origin) {
    Glyph g{};
    g.start = PrVec2{c.start.x + origin.x, c.start.y + origin.y};
    g.end = PrVec2{c.end.x + origin.x, c.end.y + origin.y};
    PrVec2 d{g.end.x - g.start.x, g.end.y - g.start.y};
    // A character with no advance lies as its em box does: across the baseline from under to over.
    if (abs(d.x) + abs(d.y) <= 1e-6f)
        d = PrVec2{c.under.y - c.over.y, c.over.x - c.under.x};
    float length = prF32Sqrt(dot(d, d));
    g.u = length > 1e-6f ? PrVec2{d.x / length, d.y / length} : PrVec2{1, 0};
    g.progress = 1;
    if (abs(d.x) >= abs(d.y)) {
        g.flow = PrTextFlow_HorizontalTb;
        g.progress = d.x < 0 ? -1 : 1;
    } else if (d.y > 0) {
        // Lines that run down stack toward the side under their characters.
        g.flow = c.over.x - c.under.x > 0 ? PrTextFlow_VerticalRl : PrTextFlow_VerticalLr;
    } else {
        g.flow = PrTextFlow_SidewaysLr;
    }
    g.corners[0] = PrVec2{g.start.x + c.over.x, g.start.y + c.over.y};
    g.corners[1] = PrVec2{g.start.x + c.under.x, g.start.y + c.under.y};
    g.corners[2] = PrVec2{g.end.x + c.over.x, g.end.y + c.over.y};
    g.corners[3] = PrVec2{g.end.x + c.under.x, g.end.y + c.under.y};
    g.a0 = min(alongOf(g.flow, g.start), alongOf(g.flow, g.end));
    g.a1 = max(alongOf(g.flow, g.start), alongOf(g.flow, g.end));
    g.c0 = kPrF32Infinity;
    g.c1 = -kPrF32Infinity;
    for (PrVec2 corner : g.corners) {
        g.c0 = min(g.c0, acrossOf(g.flow, corner));
        g.c1 = max(g.c1, acrossOf(g.flow, corner));
    }
    PrStringView own{text.data + c.textStart, c.textSize};
    g.rtl = prUnicodeBidiFirstStrong(own) == PrUnicodeBidiStrong_Right;
    g.space = own.size != 0;
    for (size_t i = 0; i < own.size && g.space; ++i)
        g.space = own.data[i] == ' ' || own.data[i] == '\t' || own.data[i] == '\n' || own.data[i] == '\r';
    g.sense = int8_t(g.rtl ? -g.progress : g.progress);
    g.order = kNone;
    g.element = kNone;
    return g;
}

// The least cosine of the angle between the advances of two characters of one line.
constexpr float kSameDirection = 0.95f;

// Returns true if `next` continues the line of `previous` (pdfminer.six's halign), in the frame of the advance of
// `previous`: both run alike, they overlap across by more than line_overlap of the smaller's height, and lie apart
// along by less than char_margin of the wider's width.
bool continuesLine(const Glyph& previous, const Glyph& next) {
    if (previous.flow != next.flow || previous.progress != next.progress || dot(previous.u, next.u) < kSameDirection)
        return false;
    Extent p = extentIn(previous, previous.u);
    Extent n = extentIn(next, previous.u);
    float overlap = min(p.c1, n.c1) - max(p.c0, n.c0);
    float apart = max(0.0f, max(n.a0 - p.a1, p.a0 - n.a1));
    return overlap > min(p.c1 - p.c0, n.c1 - n.c0) * kLineOverlap &&
        apart < max(p.a1 - p.a0, n.a1 - n.a0) * kCharMargin;
}

// Puts right-to-left text that the content shows in the order it shows along its advance into the order of its text:
// each run of right-to-left characters, with the spaces between them, whose characters advance one after another is
// reversed.
void readRightToLeft(Span<Glyph> line) {
    uint32_t i = 0;
    while (i < line.count()) {
        if (!line[i].rtl) {
            ++i;
            continue;
        }
        uint32_t end = i + 1;
        uint32_t last = i;
        while (end < line.count() && (line[end].rtl || line[end].space)) {
            if (line[end].rtl)
                last = end;
            ++end;
        }
        bool shownForward = last > i;
        for (uint32_t k = i; k < last && shownForward; ++k) {
            PrVec2 step{line[k + 1].start.x - line[k].start.x, line[k + 1].start.y - line[k].start.y};
            shownForward = dot(step, line[k].u) > 0;
        }
        if (shownForward)
            reverseItems(Span<Glyph>(line.data() + i, last - i + 1));
        i = last + 1;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Lines

PrRect unionOf(PrRect a, PrRect b) {
    return PrRect{min(a.left, b.left), min(a.top, b.top), max(a.right, b.right), max(a.bottom, b.bottom)};
}

// A run of a line's text that shows in one place: a character, the characters that share its text, or a word space.
// Along the line's own advance, `r0` and `r1` bound it, and `height` is its extent across.
struct Item {
    uint32_t textStart;             // of the page's shown text, or kNone for a word space
    uint32_t textSize;
    uint64_t mark;                  // the sequence that shows it, or zero
    int8_t sense;
    bool rtl;
    float a0;
    float a1;
    float c0;
    float c1;
    float r0;
    float r1;
    float height;
};

// Returns the edge of `item` that its text starts at, along the line.
float startEdge(const Item& item) {
    return item.sense > 0 ? item.a0 : item.a1;
}

float endEdge(const Item& item) {
    return item.sense > 0 ? item.a1 : item.a0;
}

// Returns the gap between the items `previous` and `next` of a line, in the line's own frame, from where the text of
// `previous` ends to where the text of `next` starts.
float gapBetween(const Item& previous, const Item& next) {
    if (previous.rtl == next.rtl)
        return next.rtl ? previous.r0 - next.r1 : next.r0 - previous.r1;
    return max(next.r0 - previous.r1, previous.r0 - next.r1);
}

// A line as it is built, before its page's reading order is known.
struct BuiltLine {
    uint32_t textStart;             // of the page's text
    uint32_t textSize;
    uint32_t firstStop;             // of the page's stops, whose nodes are set once the order is
    uint32_t stopCount;
    uint32_t startStop;
    uint32_t endStop;
    PrTextFlow flow;
    PrTextDirection direction;
    float a0;
    float a1;
    float c0;
    float c1;
    float stack;                    // 1 if the lines after it in a block lie further across, -1 if nearer
    uint32_t order;                 // the place in reading order of its first character
    uint32_t element;
    uint32_t block;
};

// A stop as it is built: its place, and whether the text that it bounds lies line-left of it.
struct BuiltStop {
    uint32_t offset;
    PrTextAffinity affinity;
    bool left;
    float along;
};

// Builds the line `index` from the characters `glyphs`, in the order of their text, appending its text, its stops and
// the runs of its sequences to the page's.
BuiltLine buildLine(Span<const Glyph> glyphs, const PdfShownText& shown, uint32_t index, PrRawString& text,
        RawArray<PrTextLineStop>& stops, RawArray<PdfTextRun>& runs) {
    const PdfShownChar* chars = shown.chars.data;
    const char* bytes = prRawStringView(&shown.text).data;
    PrVec2 u = glyphs[0].u;
    RawArray<Item> items;
    for (const Glyph& g : glyphs) {
        const PdfShownChar& c = chars[g.shown];
        Extent own = extentIn(g, u);
        float r0 = min(dot(g.start, u), dot(g.end, u));
        float r1 = max(dot(g.start, u), dot(g.end, u));
        // A character whose text another carries shows as part of the one before it.
        if (c.textSize == 0) {
            if (items.count != 0) {
                Item& last = items.last();
                last.a0 = min(last.a0, g.a0);
                last.a1 = max(last.a1, g.a1);
                last.c0 = min(last.c0, g.c0);
                last.c1 = max(last.c1, g.c1);
                last.r0 = min(last.r0, r0);
                last.r1 = max(last.r1, r1);
            }
            continue;
        }
        Item item{
            .textStart = c.textStart,
            .textSize = c.textSize,
            .mark = c.mark,
            .sense = g.sense,
            .rtl = g.rtl,
            .a0 = g.a0,
            .a1 = g.a1,
            .c0 = g.c0,
            .c1 = g.c1,
            .r0 = r0,
            .r1 = r1,
            .height = own.c1 - own.c0,
        };
        if (items.count != 0) {
            // A gap wider than word_margin of the character's larger side is a word space (pdfminer.six's word_margin),
            // unless a space shows there.
            const Item& previous = items.last();
            bool spaced = previous.textStart == kNone || bytes[previous.textStart + previous.textSize - 1] == ' ' ||
                bytes[item.textStart] == ' ';
            if (!spaced && gapBetween(previous, item) > kWordMargin * max(r1 - r0, item.height)) {
                float from = endEdge(previous);
                float to = startEdge(item);
                // The space between two characters of one sequence is that sequence's.
                items.push(Item{
                    .textStart = kNone,
                    .textSize = 1,
                    .mark = previous.mark == item.mark ? item.mark : 0,
                    .sense = item.sense,
                    .rtl = item.rtl,
                    .a0 = min(from, to),
                    .a1 = max(from, to),
                    .c0 = min(previous.c0, item.c0),
                    .c1 = max(previous.c1, item.c1),
                    .r0 = previous.r1,
                    .r1 = item.r0,
                    .height = item.height,
                });
            }
        }
        items.push(item);
    }
    BuiltLine line{};
    line.textStart = uint32_t(prRawStringView(&text).size);
    line.firstStop = stops.count;
    line.flow = glyphs[0].flow;
    line.order = glyphs[0].order;
    line.element = glyphs[0].element;
    line.a0 = line.c0 = kPrF32Infinity;
    line.a1 = line.c1 = -kPrF32Infinity;
    RawArray<BuiltStop> built;
    for (uint32_t i = 0; i < items.count; ++i) {
        const Item& item = items.data[i];
        uint32_t offset = uint32_t(prRawStringView(&text).size) - line.textStart;
        if (item.textStart == kNone)
            prRawStringAppend(&text, " ");
        else
            prRawStringAppend(&text, PrStringView{prRawStringView(&shown.text).data + item.textStart, item.textSize});
        uint32_t after = uint32_t(prRawStringView(&text).size) - line.textStart;
        // A run goes on while its sequence does.
        PrRect shownAt = rectOf(line.flow, item.a0, item.a1, item.c0, item.c1);
        if (item.mark != 0 && runs.count != 0 && runs.last().line == index && runs.last().key == item.mark &&
                runs.last().textStart + runs.last().textSize == line.textStart + offset) {
            runs.last().textSize += after - offset;
            runs.last().bounds = unionOf(runs.last().bounds, shownAt);
        } else if (item.mark != 0) {
            runs.push(PdfTextRun{
                .key = item.mark,
                .line = index,
                .textStart = line.textStart + offset,
                .textSize = after - offset,
                .bounds = shownAt,
            });
        }
        built.push(BuiltStop{offset, PrTextAffinity_Downstream, item.sense < 0, startEdge(item)});
        // Where the direction changes, or the line ends, the text's end has a place of its own.
        if (i + 1 == items.count || items.data[i + 1].sense != item.sense)
            built.push(BuiltStop{after, PrTextAffinity_Upstream, item.sense > 0, endEdge(item)});
        line.a0 = min(line.a0, item.a0);
        line.a1 = max(line.a1, item.a1);
        line.c0 = min(line.c0, item.c0);
        line.c1 = max(line.c1, item.c1);
    }
    items.reset();
    line.textSize = uint32_t(prRawStringView(&text).size) - line.textStart;
    // In order along the line, and at one place the text that lies line-left first.
    stableSortItems(built.span(), [](const BuiltStop& a, const BuiltStop& b) {
        if (a.along != b.along)
            return a.along < b.along;
        return a.left && !b.left;
    });
    line.startStop = 0;
    line.endStop = 0;
    for (uint32_t i = 0; i < built.count; ++i) {
        const BuiltStop& stop = built.data[i];
        if (stop.offset < built.data[line.startStop].offset)
            line.startStop = i;
        if (stop.offset > built.data[line.endStop].offset)
            line.endStop = i;
        stops.push(PrTextLineStop{
            .position = {.node = 0, .offset = stop.offset, .affinity = stop.affinity},
            .along = stop.along,
        });
    }
    line.stopCount = built.count;
    built.reset();
    line.direction = glyphs[0].sense > 0 ? PrTextDirection_Ltr : PrTextDirection_Rtl;
    // Lines stack toward the side under their characters.
    const PdfShownChar& first = chars[glyphs[0].shown];
    PrVec2 down{first.under.x - first.over.x, first.under.y - first.over.y};
    line.stack = acrossOf(line.flow, down) < 0 ? -1.0f : 1.0f;
    return line;
}

// ---------------------------------------------------------------------------------------------------------------------
// Blocks

// Returns true if `other` is a neighbor of `line` in a block (pdfminer.six's find_neighbors): within line_margin of the
// line's height across, overlapping it along, as high as it within that margin, and aligned with it at the line-left,
// the line-right or the center.
bool neighbors(const BuiltLine& line, const BuiltLine& other) {
    if (line.flow != other.flow)
        return false;
    float d = kLineMargin * (line.c1 - line.c0);
    if (other.c0 > line.c1 + d || other.c1 < line.c0 - d || other.a0 > line.a1 || other.a1 < line.a0)
        return false;
    if (abs((other.c1 - other.c0) - (line.c1 - line.c0)) > d)
        return false;
    return abs(other.a0 - line.a0) <= d || abs(other.a1 - line.a1) <= d ||
        abs((other.a0 + other.a1) - (line.a0 + line.a1)) / 2 <= d;
}

uint32_t findRoot(RawArray<uint32_t>& parents, uint32_t at) {
    while (parents.data[at] != at) {
        parents.data[at] = parents.data[parents.data[at]];
        at = parents.data[at];
    }
    return at;
}

// A block, or a group of two that pdfminer.six's hierarchical grouping made: its box in the geometry's space, whether
// it reads top to bottom then right to left, as vertical text does, and its block or its two parts in reading order.
struct BoxGroup {
    PrRect box;
    bool vertical;
    bool alive;
    uint32_t block;                 // kNone for a group
    uint32_t parts[2];
};

// A candidate grouping: its distance, and whether another box lies within the two's union.
struct Candidate {
    bool skip;
    float distance;
    uint32_t a;
    uint32_t b;
};

bool candidateBefore(const Candidate& x, const Candidate& y) {
    if (x.skip != y.skip)
        return !x.skip;
    if (x.distance != y.distance)
        return x.distance < y.distance;
    return x.a != y.a ? x.a < y.a : x.b < y.b;
}

void heapPush(RawArray<Candidate>& heap, const Candidate& candidate) {
    heap.push(candidate);
    uint32_t at = heap.count - 1;
    while (at > 0) {
        uint32_t parent = (at - 1) / 2;
        if (!candidateBefore(heap.data[at], heap.data[parent]))
            break;
        swapValues(heap.data[at], heap.data[parent]);
        at = parent;
    }
}

Candidate heapPop(RawArray<Candidate>& heap) {
    Candidate top = heap.data[0];
    heap.data[0] = heap.last();
    heap.pop();
    uint32_t at = 0;
    for (;;) {
        uint32_t best = at;
        for (uint32_t child = 2 * at + 1; child <= 2 * at + 2 && child < heap.count; ++child) {
            if (candidateBefore(heap.data[child], heap.data[best]))
                best = child;
        }
        if (best == at)
            break;
        swapValues(heap.data[at], heap.data[best]);
        at = best;
    }
    return top;
}

float areaOf(PrRect r) {
    return (r.right - r.left) * (r.bottom - r.top);
}

// Returns the key that orders the parts of a group (pdfminer.six's LTTextGroupLRTB and LTTextGroupTBRL), in a space
// whose y grows downward: left to right and top to bottom, weighted by boxes_flow, or for vertical text right to left
// and top to bottom.
float groupKey(const BoxGroup& part, bool vertical) {
    PrRect r = part.box;
    if (vertical)
        return -(1 + kBoxesFlow) * (r.left + r.right) + (1 - kBoxesFlow) * r.top;
    return (1 - kBoxesFlow) * r.left + (1 + kBoxesFlow) * (r.top + r.bottom);
}

// Appends the blocks of `group` to `out`, in reading order.
void appendBlocks(const RawArray<BoxGroup>& groups, uint32_t group, RawArray<uint32_t>& out) {
    const BoxGroup& g = groups.data[group];
    if (g.block != kNone) {
        out.push(g.block);
        return;
    }
    appendBlocks(groups, g.parts[0], out);
    appendBlocks(groups, g.parts[1], out);
}

// Orders the blocks whose boxes are `boxes` as pdfminer.six's group_textboxes does: the two nearest are grouped, again
// and again, preferring a pair whose union holds no other box, until one group holds them all.
void orderBlocks(Span<const PrRect> boxes, Span<const bool> vertical, RawArray<uint32_t>& out) {
    RawArray<BoxGroup> groups;
    for (uint32_t i = 0; i < boxes.count(); ++i) {
        groups.push(BoxGroup{.box = boxes[i], .vertical = vertical[i], .alive = true, .block = i, .parts = {}});
    }
    RawArray<Candidate> heap;
    auto distance = [&](uint32_t a, uint32_t b) {
        const PrRect& x = groups.data[a].box;
        const PrRect& y = groups.data[b].box;
        return areaOf(unionOf(x, y)) - areaOf(x) - areaOf(y);
    };
    for (uint32_t a = 0; a < groups.count; ++a) {
        for (uint32_t b = a + 1; b < groups.count; ++b)
            heapPush(heap, Candidate{false, distance(a, b), a, b});
    }
    uint32_t root = groups.count != 0 ? 0 : kNone;
    while (heap.count != 0) {
        Candidate c = heapPop(heap);
        if (!groups.data[c.a].alive || !groups.data[c.b].alive)
            continue;
        PrRect joined = unionOf(groups.data[c.a].box, groups.data[c.b].box);
        if (!c.skip) {
            bool holds = false;
            for (uint32_t i = 0; i < groups.count && !holds; ++i) {
                const PrRect& r = groups.data[i].box;
                holds = groups.data[i].alive && i != c.a && i != c.b && r.left < joined.right &&
                    joined.left < r.right && r.top < joined.bottom && joined.top < r.bottom;
            }
            if (holds) {
                heapPush(heap, Candidate{true, c.distance, c.a, c.b});
                continue;
            }
        }
        groups.data[c.a].alive = false;
        groups.data[c.b].alive = false;
        BoxGroup group{
            .box = joined,
            .vertical = groups.data[c.a].vertical || groups.data[c.b].vertical,
            .alive = true,
            .block = kNone,
            .parts = {c.a, c.b},
        };
        if (groupKey(groups.data[c.b], group.vertical) < groupKey(groups.data[c.a], group.vertical))
            swapValues(group.parts[0], group.parts[1]);
        groups.push(group);
        root = groups.count - 1;
        for (uint32_t i = 0; i + 1 < groups.count; ++i) {
            if (groups.data[i].alive)
                heapPush(heap, Candidate{false, distance(i, root), i, root});
        }
    }
    if (root != kNone)
        appendBlocks(groups, root, out);
    heap.reset();
    groups.reset();
}

// ---------------------------------------------------------------------------------------------------------------------
// Pages

uint64_t nodeOf(uint32_t page, uint32_t line) {
    return pdfTextLineNode(page, line);
}

uint32_t lineOfNode(uint64_t node) {
    return uint32_t(node & 0xffffffffu) - 1;
}

// Forgets the text of a page, which is read again as it is next asked for.
void forgetPage(PdfTextPage& page) {
    prRawStringReset(&page.text);
    page.stops.reset();
    page.lines.reset();
    page.runs.reset();
    page.read = false;
}

// Makes the page at `index` the page read most recently, and forgets the least recent past what the text keeps.
void touchPage(PdfText& text, uint32_t index) {
    RawArray<uint32_t>& recent = text.recent;
    if (recent.count != 0 && recent.last() == index)
        return;
    uint32_t at = recent.find(index);
    if (at != kArrayMissing)
        recent.erase(at);
    recent.push(index);
    if (recent.count > kPdfTextPagesKept) {
        forgetPage(text.pages[recent.data[0]]);
        recent.erase(0);
    }
}

// Reads the text of the page at `index`, unless it is kept.
PdfTextPage& readPage(PdfText& text, uint32_t index) {
    PdfTextPage& page = text.pages[index];
    touchPage(text, index);
    if (page.read)
        return page;
    page.read = true;
    const PdfStructure& structure = pdfTextStructure(text);
    PdfShownText shown{};
    pdfPageShowText(text.document, index, text.diagnostics, &shown);
    PrStringView shownText = prRawStringView(&shown.text);
    RawArray<Glyph> glyphs;
    bool tagged = false;
    for (uint32_t i = 0; i < shown.chars.count; ++i) {
        Glyph g = glyphOf(shown.chars.data[i], shownText, page.origin);
        g.shown = i;
        if (const PdfStructMark* mark = pdfStructureMark(structure, shown.chars.data[i].mark)) {
            g.order = mark->order;
            g.element = mark->element;
            tagged = true;
        }
        glyphs.push(g);
    }
    // A tagged page reads in the order of its structure, and what no element holds after it, as it shows.
    if (tagged) {
        stableSortItems(glyphs.span(), [](const Glyph& a, const Glyph& b) { return a.order < b.order; });
    }

    // The characters that continue one another make lines.
    RawArray<BuiltLine> built;
    PrRawString lineText{};
    RawArray<PrTextLineStop> stops;
    RawArray<PdfTextRun> runs;
    for (uint32_t first = 0; first < glyphs.count;) {
        uint32_t end = first + 1;
        while (end < glyphs.count && continuesLine(glyphs.data[end - 1], glyphs.data[end]))
            ++end;
        Span<Glyph> line(glyphs.data + first, end - first);
        readRightToLeft(line);
        uint32_t runCount = runs.count;
        BuiltLine b = buildLine(line, shown, built.count, lineText, stops, runs);
        if (b.textSize != 0)
            built.push(b);
        else
            runs.count = runCount;
        first = end;
    }

    // Lines that neighbor one another make blocks.
    RawArray<uint32_t> parents;
    for (uint32_t i = 0; i < built.count; ++i)
        parents.push(i);
    for (uint32_t i = 0; i < built.count; ++i) {
        for (uint32_t j = 0; j < built.count; ++j) {
            if (i != j && neighbors(built.data[i], built.data[j]))
                parents.data[findRoot(parents, i)] = findRoot(parents, j);
        }
    }
    uint32_t blockCount = 0;
    RawArray<uint32_t> rootBlock;
    rootBlock.resize(built.count);
    for (uint32_t i = 0; i < built.count; ++i)
        rootBlock.data[i] = kNone;
    for (uint32_t i = 0; i < built.count; ++i) {
        uint32_t root = findRoot(parents, i);
        if (rootBlock.data[root] == kNone)
            rootBlock.data[root] = blockCount++;
        built.data[i].block = rootBlock.data[root];
    }

    // The order of the lines.
    RawArray<uint32_t> order;
    if (tagged) {
        for (uint32_t i = 0; i < built.count; ++i)
            order.push(i);
    } else {
        RawArray<PrRect> boxes;
        RawArray<bool> vertical;
        boxes.resize(blockCount);
        vertical.resize(blockCount);
        for (uint32_t b = 0; b < blockCount; ++b)
            boxes.data[b] = PrRect{kPrF32Infinity, kPrF32Infinity, -kPrF32Infinity, -kPrF32Infinity};
        for (const BuiltLine& line : built) {
            PrRect r = rectOf(line.flow, line.a0, line.a1, line.c0, line.c1);
            boxes.data[line.block] = unionOf(boxes.data[line.block], r);
            vertical.data[line.block] = line.flow != PrTextFlow_HorizontalTb;
        }
        RawArray<uint32_t> blocks;
        orderBlocks(boxes.span(), vertical.span(), blocks);
        for (uint32_t block : blocks) {
            uint32_t start = order.count;
            for (uint32_t i = 0; i < built.count; ++i) {
                if (built.data[i].block == block)
                    order.push(i);
            }
            // A block's lines read in the order that they stack.
            stableSortItems(Span<uint32_t>(order.data + start, order.count - start), [&](uint32_t a, uint32_t b) {
                const BuiltLine& x = built.data[a];
                const BuiltLine& y = built.data[b];
                return x.stack * (x.c0 + x.c1) < y.stack * (y.c0 + y.c1);
            });
        }
        blocks.reset();
        boxes.reset();
        vertical.reset();
    }

    // The page's lines, as nodes.
    page.text = lineText;
    for (uint32_t i = 0; i < order.count; ++i) {
        const BuiltLine& b = built.data[order.data[i]];
        PdfTextLine line{
            .textStart = b.textStart,
            .textSize = b.textSize,
            .firstStop = page.stops.count,
            .stopCount = b.stopCount,
            .startStop = b.startStop,
            .endStop = b.endStop,
            .flow = b.flow,
            .direction = b.direction,
            .before = PrTextSeparation_Paragraph,
            .bounds = rectOf(b.flow, b.a0, b.a1, b.c0, b.c1),
        };
        if (i != 0) {
            const BuiltLine& previous = built.data[order.data[i - 1]];
            bool same = tagged && b.element != kNone ? b.element == previous.element : b.block == previous.block;
            line.before = same ? PrTextSeparation_Line : PrTextSeparation_Paragraph;
        }
        uint64_t node = nodeOf(index, i);
        for (uint32_t s = 0; s < b.stopCount; ++s) {
            PrTextLineStop stop = stops.data[b.firstStop + s];
            stop.position.node = node;
            page.stops.push(stop);
        }
        page.lines.push(line);
    }
    // The runs, by the lines in reading order.
    RawArray<uint32_t> lineOfBuilt;
    lineOfBuilt.resize(built.count);
    for (uint32_t i = 0; i < order.count; ++i)
        lineOfBuilt.data[order.data[i]] = i;
    for (PdfTextRun& run : runs)
        run.line = lineOfBuilt.data[run.line];
    stableSortItems(runs.span(), [](const PdfTextRun& a, const PdfTextRun& b) { return a.line < b.line; });
    page.runs = static_cast<RawArray<PdfTextRun>&&>(runs);
    lineOfBuilt.reset();
    order.reset();
    rootBlock.reset();
    parents.reset();
    stops.reset();
    built.reset();
    glyphs.reset();
    shown.chars.reset();
    prRawStringReset(&shown.text);
    return page;
}

// Returns the line `node`, reading its page, or null if the document has no such line.
const PdfTextLine* PR_NULLABLE lineOf(PdfText& text, uint64_t node, uint32_t* page) {
    if (node == 0)
        return nullptr;
    *page = prPdfTextNodePage(node);
    uint32_t line = lineOfNode(node);
    if (*page >= text.pageCount)
        return nullptr;
    PdfTextPage& read = readPage(text, *page);
    return line < read.lines.count ? &read.lines.data[line] : nullptr;
}

// Returns the node that follows or precedes `node` by `step`, across pages, or zero, and what separates the two.
uint64_t stepNode(PdfText& text, uint64_t node, PrTextStep step, PrTextSeparation* separation) {
    *separation = PrTextSeparation_None;
    uint32_t page = 0;
    const PdfTextLine* line = lineOf(text, node, &page);
    if (line == nullptr)
        return 0;
    if (step == PrTextStep_Same)
        return node;
    uint32_t at = lineOfNode(node);
    const PdfTextPage& own = text.pages[page];
    if (step == PrTextStep_Next && at + 1 < own.lines.count) {
        *separation = own.lines.data[at + 1].before;
        return node + 1;
    }
    if (step == PrTextStep_Previous && at > 0) {
        *separation = line->before;
        return node - 1;
    }
    *separation = PrTextSeparation_Paragraph;
    if (step == PrTextStep_Next) {
        for (uint32_t p = page + 1; p < text.pageCount; ++p) {
            if (readPage(text, p).lines.count != 0)
                return nodeOf(p, 0);
        }
    } else {
        for (uint32_t p = page; p > 0; --p) {
            const PdfTextPage& read = readPage(text, p - 1);
            if (read.lines.count != 0)
                return nodeOf(p - 1, read.lines.count - 1);
        }
    }
    *separation = PrTextSeparation_None;
    return 0;
}

void writeLine(const PdfTextPage& page, const PdfTextLine& line, PrTextLine* out) {
    *out = PrTextLine{
        .stops = page.stops.data + line.firstStop,
        .stopCount = line.stopCount,
        .flow = line.flow,
        .direction = line.direction,
        .startStop = line.startStop,
        .endStop = line.endStop,
        .bounds = line.bounds,
    };
}

// ---------------------------------------------------------------------------------------------------------------------
// The geometry

bool geometryLine(void* PR_NULLABLE context, PrTextPosition at, PrTextStep step, PrTextLine* out) {
    PdfText& text = *static_cast<PdfText*>(context);
    PrTextSeparation separation = PrTextSeparation_None;
    uint64_t node = stepNode(text, at.node, step, &separation);
    uint32_t page = 0;
    const PdfTextLine* line = node != 0 ? lineOf(text, node, &page) : nullptr;
    if (line == nullptr)
        return false;
    writeLine(text.pages[page], *line, out);
    return true;
}

// Returns the page whose space holds `point`, or of those above and below it, the nearest.
uint32_t pageAt(const PdfText& text, PrVec2 point) {
    if (text.pageCount == 0)
        return 0;
    // The pages go down the geometry's space, so the page is the last whose top is not below the point.
    uint32_t after = partitionPoint(1, text.pageCount, [&](uint32_t i) { return text.pages[i].origin.y <= point.y; });
    return after != 0 ? after - 1 : 0;
}

// Returns how far `point` lies from `line`'s bounds across it, and along it.
void distanceTo(const PdfTextLine& line, PrVec2 point, float* across, float* along) {
    PrRect b = line.bounds;
    float dx = max(0.0f, max(b.left - point.x, point.x - b.right));
    float dy = max(0.0f, max(b.top - point.y, point.y - b.bottom));
    bool horizontal = line.flow == PrTextFlow_HorizontalTb;
    *across = horizontal ? dy : dx;
    *along = horizontal ? dx : dy;
}

bool geometryLineNear(void* PR_NULLABLE context, PrVec2 point, PrTextLine* out) {
    PdfText& text = *static_cast<PdfText*>(context);
    if (text.pageCount == 0)
        return false;
    // The nearest page that shows text, from the page that the point is on, outward.
    uint32_t at = pageAt(text, point);
    for (uint32_t reach = 0; reach < text.pageCount; ++reach) {
        uint32_t candidates[2] = {at + reach, at >= reach ? at - reach : kNone};
        for (uint32_t index : candidates) {
            if (index >= text.pageCount)
                continue;
            const PdfTextPage& page = readPage(text, index);
            const PdfTextLine* best = nullptr;
            float bestAcross = kPrF32Infinity;
            float bestAlong = kPrF32Infinity;
            for (const PdfTextLine& line : page.lines) {
                float across = 0;
                float along = 0;
                distanceTo(line, point, &across, &along);
                if (across < bestAcross || (across == bestAcross && along < bestAlong)) {
                    best = &line;
                    bestAcross = across;
                    bestAlong = along;
                }
            }
            if (best != nullptr) {
                writeLine(page, *best, out);
                return true;
            }
        }
    }
    return false;
}

PrStringView geometryNodeText(void* PR_NULLABLE context, uint64_t node) {
    PdfText& text = *static_cast<PdfText*>(context);
    uint32_t page = 0;
    const PdfTextLine* line = lineOf(text, node, &page);
    if (line == nullptr)
        return PrStringView{};
    return PrStringView{prRawStringView(&text.pages[page].text).data + line->textStart, line->textSize};
}

uint64_t geometryNodeStep(void* PR_NULLABLE context, uint64_t node, PrTextStep step, PrTextSeparation* separation) {
    return stepNode(*static_cast<PdfText*>(context), node, step, separation);
}

int32_t geometryNodeOrder(void* PR_NULLABLE context, uint64_t a, uint64_t b) {
    (void)context;
    return a < b ? -1 : a > b ? 1 : 0;
}

} // namespace

const PdfTextPage& pdfTextReadPage(PdfText& text, uint32_t index) {
    PR_ASSERT(index < text.pageCount);
    return readPage(text, index);
}

const PdfStructure& pdfTextStructure(PdfText& text) {
    if (!text.structureRead) {
        text.structureRead = true;
        pdfStructureRead(text.document, &text.structure);
    }
    return text.structure;
}

uint64_t pdfTextLineNode(uint32_t page, uint32_t line) {
    return (uint64_t(page) + 1) << 32 | (uint64_t(line) + 1);
}

} // namespace pr_impl

using namespace pr_impl;

PrPdfText* prPdfTextCreate(const PrPdfDocument* document, PrPdfDiagnostics* PR_NULLABLE diagnostics) {
    PrPdfText* text = allocZeroed<PrPdfText>();
    text->document = document;
    text->diagnostics = diagnostics;
    text->pageCount = prPdfDocumentPageCount(document);
    text->pages = allocZeroedArray<PdfTextPage>(text->pageCount);
    float y = 0;
    for (uint32_t i = 0; i < text->pageCount; ++i) {
        PrPdfPage page = prPdfDocumentPage(document, i);
        text->pages[i].origin = PrVec2{0, y};
        text->pages[i].extent = prPdfPageExtent(&page);
        y += text->pages[i].extent.y;
    }
    return text;
}

void prPdfTextDestroy(PrPdfText* PR_NULLABLE text) {
    if (text == nullptr)
        return;
    for (uint32_t i = 0; i < text->pageCount; ++i)
        forgetPage(text->pages[i]);
    text->recent.reset();
    prMemoryFree(text->pages);
    pdfStructureReset(&text->structure);
    prMemoryFree(text);
}

PrTextGeometry prPdfTextGeometry(PrPdfText* text) {
    return PrTextGeometry{
        .context = text,
        .line = geometryLine,
        .nodeText = geometryNodeText,
        .nodeStep = geometryNodeStep,
        .nodeOrder = geometryNodeOrder,
        .lineNear = geometryLineNear,
        .destroy = nullptr,
    };
}

PrVec2 prPdfTextPageOrigin(const PrPdfText* text, uint32_t index) {
    PR_ASSERT(index < text->pageCount);
    return text->pages[index].origin;
}

uint32_t prPdfTextPageAt(const PrPdfText* text, PrVec2 point) {
    return pageAt(*text, point);
}

bool prPdfTextPageIsRead(const PrPdfText* text, uint32_t index) {
    PR_ASSERT(index < text->pageCount);
    return text->pages[index].read;
}

uint32_t prPdfTextNodePage(uint64_t node) {
    return uint32_t(node >> 32) - 1;
}

PrRawString prPdfTextPageString(PrPdfText* text, uint32_t index) {
    PR_ASSERT(index < text->pageCount);
    const PdfTextPage& page = readPage(*text, index);
    PrRawString out = prRawStringEmpty();
    for (uint32_t i = 0; i < page.lines.count; ++i) {
        const PdfTextLine& line = page.lines.data[i];
        if (i != 0)
            prRawStringAppend(&out, line.before == PrTextSeparation_Paragraph ? "\n\n" : "\n");
        prRawStringAppend(&out, PrStringView{prRawStringView(&page.text).data + line.textStart, line.textSize});
    }
    return out;
}

PR_ASSUME_NONNULL_END

// The geometry of shown text: an interface that answers where a text's lines lie and where a caret can stand on them,
// so that motion (pr/text_motion.h), selection (pr/text_selection.h), hit testing and highlighting serve every source
// of shown text alike: flat text, a layout tree, a PDF page. They are tested without a window.
//
// A geometry's text is a sequence of nodes, each a run of UTF-8 text that the geometry names by a value, never zero for
// a node that a step reaches. Its lines lie in a space of the geometry's own: px of a layout, points of a page. A
// geometry's answers stay valid until its next call, and it does not change while it is in use.

#pragma once

#include "pr/base.h"
#include "pr/geom.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"
#include "pr/text.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Positions

// Which side of a position a caret stands on, where one offset has two places in what is shown, as at a soft wrap or a
// change of direction: with the text after it in the order of the text, or with the text before it.
enum {
    PrTextAffinity_Downstream,
    PrTextAffinity_Upstream,
};
typedef uint8_t PrTextAffinity;

// A caret in shown text: before byte `offset` of the text of `node`.
typedef struct PrTextPosition {
    uint64_t node;
    uint32_t offset;
    PrTextAffinity affinity;
} PrTextPosition;

// ---------------------------------------------------------------------------------------------------------------------
// Lines

// How lines lie, which decides the axis that `along` runs on and what each arrow key means.
enum {
    PrTextFlow_HorizontalTb,        // lines run right and stack downward: `along` is x
    PrTextFlow_VerticalRl,          // lines run down and stack leftward: `along` is y
    PrTextFlow_VerticalLr,          // lines run down and stack rightward: `along` is y
    PrTextFlow_SidewaysLr,          // lines run up and stack rightward: `along` is -y
};
typedef uint8_t PrTextFlow;

// A place on a line where a caret can stand, at `along`: the coordinate of the geometry's space along the line's axis,
// which grows in the line-right direction.
typedef struct PrTextLineStop {
    PrTextPosition position;
    float along;
} PrTextLineStop;

// A visual line. Its stops are in order of `along`. Where two parts of the text meet, as at a change of direction or
// between two nodes, the line has a stop at the same `along` for each part, the part on the line-left first. Between
// two stops at different places of one node lies the text between their offsets.
typedef struct PrTextLine {
    const PrTextLineStop* stops;
    uint32_t stopCount;
    PrTextFlow flow;
    PrTextDirection direction;      // the paragraph's: a right-to-left line starts at its line-right end

    // The stops that come first and last in the order of the text.
    uint32_t startStop;
    uint32_t endStop;

    // The line's box in the geometry's space: across the line, the extent that its carets and highlights span; along
    // it, the extent of its stops.
    PrRect bounds;
} PrTextLine;

// Which line or node a geometry answers for, relative to another, in the order of the text.
enum {
    PrTextStep_Same,
    PrTextStep_Next,
    PrTextStep_Previous,
};
typedef uint8_t PrTextStep;

// What separates two nodes that follow one another, which decides whether a word or a cluster can span them, and what
// stands between their texts in a copy (prTextRangeText).
enum {
    PrTextSeparation_None,          // one text continues: nothing
    PrTextSeparation_Line,          // a line break, or a block boundary of a document's flow: a line feed
    PrTextSeparation_Paragraph,     // a paragraph's end in text whose lines are not its paragraphs: an empty line
};
typedef uint8_t PrTextSeparation;

// ---------------------------------------------------------------------------------------------------------------------
// The interface

// Writes a line relative to the one that holds `at`. Returns false if there is no such line, or if the text is not
// shown as it stands.
typedef bool (*PrTextLineFn)(void* PR_NULLABLE context, PrTextPosition at, PrTextStep step, PrTextLine* out);

// Writes the line nearest `point` in the geometry's space: the nearest across lines, and of lines at one distance, the
// nearest along them. Returns false if the geometry shows no line.
typedef bool (*PrTextLineNearFn)(void* PR_NULLABLE context, PrVec2 point, PrTextLine* out);

// Returns the text of `node`, in which offsets count. It is valid until the text changes.
typedef PrStringView (*PrTextNodeTextFn)(void* PR_NULLABLE context, uint64_t node);

// Returns the node next to `node` in the order of the text, by `step`, or zero if there is none. Writes what separates
// the two to `separation`.
typedef uint64_t (*PrTextNodeStepFn)(void* PR_NULLABLE context, uint64_t node, PrTextStep step,
    PrTextSeparation* separation);

// Returns a negative number, zero or a positive number as node `a` comes before, is, or comes after node `b` in the
// order of the text.
typedef int32_t (*PrTextNodeOrderFn)(void* PR_NULLABLE context, uint64_t a, uint64_t b);

// Frees what the geometry holds.
typedef void (*PrTextGeometryDestroyFn)(void* PR_NULLABLE context);

// How text is shown. Every function but `line` and `nodeText` may be null. Without `nodeStep`, the text is one node.
// Without `nodeOrder`, the order of two nodes is found by stepping from one to the other. Without `lineNear`, the
// geometry has no points, and is not hit tested.
typedef struct PrTextGeometry {
    void* PR_NULLABLE context;
    PrTextLineFn line;
    PrTextNodeTextFn nodeText;
    PrTextNodeStepFn PR_NULLABLE nodeStep;
    PrTextNodeOrderFn PR_NULLABLE nodeOrder;
    PrTextLineNearFn PR_NULLABLE lineNear;
    PrTextGeometryDestroyFn PR_NULLABLE destroy;
} PrTextGeometry;

// Creates the geometry of `text` as one node, `node`, with no reordering or wrapping: each paragraph of its bytes is a
// line, which runs in the paragraph's direction. A line's stops are a unit apart, one for each grapheme cluster, and
// line `i` lies from `i` to `i + 1` across. It is for text that no layout shows as it stands, such as masked text, and
// for tests. `text` must stay valid while the geometry is in use.
PrTextGeometry prTextGeometryFromText(PrStringView text, uint64_t node, PrTextDirection direction);

// Frees what a geometry holds.
void prTextGeometryReset(PrTextGeometry* geometry);

// ---------------------------------------------------------------------------------------------------------------------
// Queries

// Returns a negative number, zero or a positive number as `a` comes before, is at, or comes after `b` in the order of
// the text. Affinity does not order.
int32_t prTextPositionCompare(const PrTextGeometry* geometry, PrTextPosition a, PrTextPosition b);

// Writes the caret position nearest `point`, in the geometry's space, to `out`: on the nearest line, the stop nearest
// along it. Where two stops stand at one place, the point's side of it chooses: the line-left one for a point line-left
// of it. The position stands on the line that the point is nearest, so a position at a soft wrap takes the affinity
// that puts it there. Returns false if the geometry is not hit tested or shows no line.
bool prTextPositionFromPoint(const PrTextGeometry* geometry, PrVec2 point, PrTextPosition* out);

// Writes the caret of `at` to `out` in the geometry's space: a rectangle with no extent along the line, across its
// bounds. Returns false if the text is not shown as it stands.
bool prTextCaretRect(const PrTextGeometry* geometry, PrTextPosition at, PrRect* out);

// Writes the rectangles that the text from `start` to `end` covers to `out`, up to `capacity`, and returns the total
// count: on each line, one for each run of the range's text that shows unbroken along it, across the line's bounds. A
// line of bidi text may have several. They are in the order of the lines, and along each line in order of `along`.
// `start` comes before `end` in the order of the text.
uint32_t prTextRangeRects(const PrTextGeometry* geometry, PrTextPosition start, PrTextPosition end,
    PrRect* PR_NULLABLE out, uint32_t capacity);

// Returns the text from `start` to `end`, in the order of the text, with what separates its nodes between them
// (PrTextSeparation). The caller releases the string.
PrRawString prTextRangeText(const PrTextGeometry* geometry, PrTextPosition start, PrTextPosition end);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

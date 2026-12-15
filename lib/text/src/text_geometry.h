// Geometry internals: what motion, selection and the queries of a geometry share.

#pragma once

#include "pr/raw_array.h"
#include "pr/text_geometry.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns true if the positions are the same caret offset in the same node, whichever side they stand on.
inline bool textSameOffset(PrTextPosition a, PrTextPosition b) {
    return a.node == b.node && a.offset == b.offset;
}

// Returns the index of the stop of `at` in `line`: the one with its offset and affinity, or else its offset, or else
// the nearest offset in its node, or else the first stop.
uint32_t textStopIndex(const PrTextLine& line, PrTextPosition at);

// Returns the node next to `node` by `step`, or zero, and writes what separates them. A geometry without steps is one
// node.
uint64_t textNodeStep(const PrTextGeometry& g, uint64_t node, PrTextStep step, PrTextSeparation* separation);

// Returns the first or last position of all the text, from the node of `at`.
PrTextPosition textEdge(const PrTextGeometry& g, PrTextPosition at, bool end);

// The text around a node that a word or a cluster can span: the nodes that no separation divides, joined. Flat text is
// its own storage.
struct TextJoinedParagraph {
    // A node of the paragraph, and where its text starts in the paragraph's.
    struct Piece {
        uint64_t node;
        uint32_t start;
        uint32_t size;
    };

    RawArray<Piece> pieces;
    RawArray<char> joined;
    PrStringView text;

    void gather(const PrTextGeometry& g, uint64_t node);

    // Returns the offset of `at` in the paragraph's text.
    uint32_t flatten(PrTextPosition at) const;

    // Returns the position of `flat`. A position where two nodes meet is at the end of the first if `forward`, and at
    // the start of the second otherwise, as a visual motion leaves it.
    PrTextPosition position(uint32_t flat, bool forward) const;

    void reset();
};

// What a point hits: the caret nearest it, and the character under it, as the position at its start in the order of the
// text. A point past the ends of its line is over the character at that end.
struct TextHit {
    PrTextPosition caret;
    PrTextPosition character;
};

// Hits `point`. Returns false if the geometry is not hit tested or shows no line.
bool textHit(const PrTextGeometry& g, PrVec2 point, TextHit* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

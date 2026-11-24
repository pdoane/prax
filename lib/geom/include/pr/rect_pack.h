// A packer of rectangles into an extent, such as the slots of a texture shared by many small images.

#pragma once

#include "pr/base.h"
#include "pr/geom.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Places rectangles in an extent on shelves: rows that fill from the top of the extent down, each of one height, whose
// columns rectangles take from the left. A rectangle is placed once and stays where it is placed until it is removed,
// one at a time, or until the packer is cleared, all at once. A packer serves both lifetimes: one that only places and
// then empties the whole extent, and one that removes rectangles one by one and places others in their columns.
//
// Each rectangle holds a reservation: the rectangle outset by the gutter on every side. The packer promises that
//
// - no two reservations overlap, and every reservation lies within the extent, so that the gutter around each rectangle
//   is free of every other rectangle;
// - a reservation's left edge and its width are multiples of the alignment;
// - a placement fails only if no shelf has a free run of columns for the reservation and no new shelf fits below the
//   others. A failed placement changes nothing.
//
// Placing costs time linear in the shelves and in the free runs of the shelves that take the rectangle. Removing costs
// time logarithmic in the shelves and linear in the free runs of the rectangle's shelf. Storage does not grow when the
// same placements and removals repeat, and a cleared packer keeps its storage.
//
// A packer owns the storage of its shelves, whose free runs grow in number as removals part them, so it is a handle
// rather than a structure over the caller's storage. A packer is used by one thread at a time.
typedef struct PrRectPack PrRectPack;

// How a packer chooses the height of a shelf, and which rectangles a shelf takes. Heights are a reservation's.
enum {
    // A new shelf is as tall as the rectangle that opens it. A shelf takes a rectangle from three quarters of its
    // height up to its height, so that rectangles of varied heights, such as glyphs, waste at most a quarter of a
    // shelf's rows.
    PrRectPackShelves_Fitted,

    // Shelves are powers of two tall, at least `minShelfHeight`. A shelf takes the rectangles whose height rounds up to
    // its own. A freed run of columns then serves any rectangle of the same class, and an extent holds few shelves.
    PrRectPackShelves_PowerOfTwo,
};
typedef uint8_t PrRectPackShelves;

// The extent that a packer fills and how it places rectangles.
typedef struct PrRectPackDesc {
    PrUVec2 extent;
    uint32_t alignment;             // the multiple of a reservation's left edge and width, at least one
    uint32_t gutter;                // the free columns and rows around each rectangle
    PrRectPackShelves shelves;
    uint32_t minShelfHeight;        // PowerOfTwo: the lowest shelf, a power of two
} PrRectPackDesc;

// Fitted shelves over `extent`, with an alignment of one and no gutter.
PrRectPackDesc prRectPackDescDefault(PrUVec2 extent);

// What a packer holds.
typedef struct PrRectPackInfo {
    uint32_t rects;                 // the rectangles placed and not removed
    uint32_t shelves;

    // The rows from the top of the extent that the shelves take. Every reservation lies above it, so a texture of the
    // packer's width and this height holds every rectangle.
    uint32_t height;

    uint64_t bytes;                 // the storage that the packer holds, which its operations reuse
} PrRectPackInfo;

// Creates an empty packer.
PrRectPack* prRectPackCreate(const PrRectPackDesc* desc);

// Frees the packer.
void prRectPackDestroy(PrRectPack* PR_NULLABLE pack);

// Removes every rectangle and every shelf, keeping the storage.
void prRectPackClear(PrRectPack* pack);

// Places a rectangle of `extent`, whose sides must be positive, and writes it to `out`. Returns false if it does not
// fit, and leaves the packer unchanged.
bool prRectPackPlace(PrRectPack* pack, PrUVec2 extent, PrIRect* out);

// Removes a rectangle that prRectPackPlace wrote and that has not been removed since, so that its columns serve later
// rectangles of its shelf. The last shelf is removed once it holds no rectangle, which frees its rows for shelves of
// any height.
void prRectPackRemove(PrRectPack* pack, PrIRect rect);

// Returns what the packer holds.
PrRectPackInfo prRectPackInfo(const PrRectPack* pack);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

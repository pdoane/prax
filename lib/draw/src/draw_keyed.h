// Keyed scopes: what the scopes of a picture hold of the keyed scopes whose values a play gives (PrDrawValue), which a
// picture finds once for its life, and what a scope draws as a play gives them those values.
//
// A play's values place what its keyed scopes hold: a scroll scope moves its content within its range, which the facts
// of the scopes around it hold, and a keyed layer takes a transform or a projection, which may draw it past the facts
// that it and the scopes around it were recorded with. So the planner and prDrawPlayFacts read a scope's facts as the
// play draws it where a keyed layer in it decides them, and the planner keys what it keeps of a scope's contents on the
// values of the keys in them alone, so that a scroll outside a layer changes nothing that the layer's contents drew.
//
// A picture's keyed index holds, for each scope that holds keyed scopes, the entries of its children that hold or are
// keyed scopes, and the facts of its other children, which no value moves. It is a tree as large as the scopes on the
// way to keyed scopes, whatever the keys below them: a scope lists its children, not the keys below it, and an embed
// leads to the embedded picture's index rather than copying it. Finding a scope's facts as played reads only the scopes
// on the way to the keyed layers that its values move, so its cost follows those layers and the scopes around them, not
// the size of the picture.
//
// A planner reads the values below a scope once per plan and play, from the scope's children's, each of them read once
// too however many places embed their picture, so that a plan reads each scope of each picture that it draws at most
// once. What it keeps of a scope's contents it keys on the hash of the scope's values.

#pragma once

#include "pr/draw.h"
#include "pr/draw_items.h"
#include "pr/draw_picture.h"
#include "pr/draw_play.h"
#include "pr/hash_index.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct DrawPlayIndex;

// A scope of a picture that holds keyed scopes, or the picture's root, as the picture's keyed index holds it. The items
// inside an Embed scope are the embedded picture's, which its root in that picture's index describes.
struct DrawKeyedEntry {
    uint32_t offset;                // its record's offset in its picture, or zero for the root
    uint32_t children;              // in `children`: its children that hold or are keyed scopes, in order
    uint32_t childCount;
    PrDrawPictureFacts held;        // the facts of what is inside it, as recorded
    PrDrawPictureFacts still;       // the facts of its children that hold no keyed layer, which no value moves
};

// A picture's keyed index.
struct DrawKeyedIndex {
    RawArray<DrawKeyedEntry> entries;   // the root, then the scopes in the order of their offsets
    RawArray<uint32_t> children;
};

// Returns the picture's keyed index, found the first time a reader asks. Any thread may ask.
const DrawKeyedIndex& drawKeyedIndex(const PrDrawPicture* picture);

// Frees an index that a picture owned.
void drawKeyedIndexDestroy(DrawKeyedIndex* PR_NULLABLE index);

// What a planner keeps of a scope that holds keyed scopes, or of a picture's root, as one play draws it.
struct DrawKeyedScope {
    const PrDrawPicture* picture;   // its picture, which it holds a reference to
    const DrawPlayIndex* PR_NULLABLE play;
    uint32_t offset;                // its offset in its picture
    uint32_t entry;                 // its entry in its picture's keyed index
    uint64_t used;                  // the plan that last read it

    // Hashes of the values that the play gives the keyed layers inside it, and those and the scroll scopes inside it,
    // and whether one of those values places a keyed layer, as of the plan `read`.
    uint64_t read;
    uint64_t layers;
    uint64_t values;
    bool moves;

    // A hash of the values that a play gave the scope's own key, if it is a keyed layer, and the keyed layers inside
    // it, and its facts and those of its children as that play drew them, if `played`.
    bool played;
    uint64_t moved;
    PrDrawPictureFacts facts;
    PrDrawPictureFacts inside;
};

// The keyed scopes that plans read, by picture, offset and play.
struct DrawKeyedScopes {
    RawArray<DrawKeyedScope*> scopes;
    KeyIndex index;
    uint64_t plans;                 // the number of the plan in progress
};

// What reads keyed scopes as a plan plays them: the planner's scopes, and the play whose values it reads.
struct DrawKeyedReader {
    DrawKeyedScopes* scopes;
    const DrawPlayIndex* PR_NULLABLE play;
};

// Begins a plan: forgets the scopes that no plan read for a while.
void drawKeyedScopesBegin(DrawKeyedScopes& scopes);

// Frees the scopes.
void drawKeyedScopesReset(DrawKeyedScopes& scopes);

// Returns the facts of `item` of `picture` as the reader's play draws it: those that it was recorded with, but for the
// keyed layers in it that the play gives a transform or a projection, which are where those values place them.
PrDrawPictureFacts drawPlayedFacts(const DrawKeyedReader& r, const PrDrawPicture* picture, PrDrawItem item);

// Returns the layer `item` of `picture` as the reader's play gives it (drawLayerPlayed), with bounds that hold what its
// children draw as the play draws them, and writes the transform that the play applies around it, or null for none.
PrDrawLayer drawLayerReach(const DrawKeyedReader& r, const PrDrawPicture* picture, PrDrawItem item,
    const PrDrawTransform* PR_NULLABLE* PR_NONNULL transform);

// Returns a hash of the values that the reader's play gives the keyed scopes inside the scope `item` of `picture`,
// which what its children draw depends on.
uint64_t drawPlayedValues(const DrawKeyedReader& r, const PrDrawPicture* picture, PrDrawItem item);

// Returns the facts of `item` of `picture`, or of the whole picture for null, as `play` places them (prDrawPlayFacts,
// prDrawPlayItemFacts).
PrDrawPictureFacts drawKeyedPlayFacts(const PrDrawPlay& play, const PrDrawPicture* picture,
    const PrDrawItem* PR_NULLABLE item);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

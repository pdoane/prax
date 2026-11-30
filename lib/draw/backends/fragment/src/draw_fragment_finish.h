// The fragment builder's work on a frame once the walk has finished it: the order in which its passes run, the small
// layers that share atlases, the instances that later opaque instances hide, the order of each pass's instances by
// class, and the passes that use each layer.

#pragma once

#include "pr/base.h"

#include "draw/backends/fragment/src/draw_fragment_walk.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Moves the passes that can move and shares their small layers in atlases, as FragmentAtlas describes, by rewriting the
// order in which the passes closed. Runs before the instances are sorted by pass (fragmentOrderPasses).
void fragmentShareLayers(FragmentWalk& w);

// Puts the frame's passes in the order that they closed, and sorts the instances by pass in that order, keeping their
// order within each pass, so that each pass's instances are one run from its `first`. A pass into a layer that draws,
// clears, filters, copies and fills nothing is dropped, and so is a pass into the target that draws nothing.
void fragmentOrderPasses(FragmentWalk& w);

// Leaves out the pixels of each pass's rectangles that later opaque rectangles of the pass hide, without changing a
// pixel that the pass draws. It sweeps back over each pass that paints, keeping the largest opaque rectangles after the
// instance in hand (trimOpaque), of kTrimMinOccluder pixels or more. An instance over a box of whole pixels (trimBox)
// that one of them covers is left out. Otherwise it is cut to the boxes that they leave, if those are few and each
// saves enough pixels. Cutting changes only the quad: every pixel that a piece covers takes the coverage and the paint
// that the whole instance gave it, since neither reads the instance's local point.
//
// An instance that reads or writes the destination is never cut, and no rectangle after it hides one before it, since
// it reads what lies beneath. A pass ends where a list split reads the layer's partial contents, so the rectangles of
// one pass hide nothing that a read before them sees. The build trims the frame's instances, which copies of kept
// records are, and never the kept records themselves, so a kept list trims anew in each frame.
//
// It costs time linear in the instances, times kTrimOccluders, and copies the instances only if it trims one.
void fragmentTrimHidden(FragmentWalk& w);

// Orders each pass's instances so that instances of one class form runs, which the device draws each with one pipeline
// (FragmentClass). An instance moves ahead of instances of other classes only if its pixels touch none of theirs, so
// each pixel blends its instances in the order that the list drew them. An instance's pixels are its box
// (fragmentInstancePixels) within its clip's rectangle, outside which it changes no pixel. An instance that reads or
// writes the destination keeps its place, and no instance moves past it. On a device of slots, an instance joins a run
// only if one draw binds the textures of both (FragmentSlotTextures).
//
// The order depends only on the frame's instances and records. The kept records of an embedded list (copyPrepared) are
// in the order that the walk made them, so each frame orders the instances that it copies with the rest.
void fragmentOrderClasses(FragmentWalk& w, const FragmentFrame& frame);

// Sets the passes that use each layer (FragmentLayer::firstPass), once the passes and their instances are in order:
// from the first pass into the layer to the last pass that reads it, through an instance's paint, group mask or clip
// mask, a filter step's inputs, or a snapshot. An entry of the table reads the layers of the entries that it stacks on
// too. A layer that the device does not take from its pool for this frame alone is in use for the whole frame: a kept
// layer, a host's texture, the beneath layer, and a mipmapped layer, whose levels its device fills outside a pass. An
// atlas spans the passes of its layers (FragmentAtlas).
void fragmentSpanLayers(FragmentWalk& w);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

// A filter (pr/draw_filter.h) as lib/draw holds it: its graph, and how far it reads, whether it keeps transparency and
// whether it reads what lies beneath, which prDrawFilterCreate finds once from the normalized graph.

#pragma once

#include "pr/atomic.h"
#include "pr/base.h"
#include "pr/draw_filter.h"
#include "pr/geom.h"
#include "pr/raw_array.h"

#include "draw/src/draw_picture.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The nodes and the data that they point to. A builder owns them while it builds, and the filter owns them afterward.
struct DrawFilterGraph {
    RawArray<PrDrawFilterNode> nodes;

    // The copies that nodes point to (tables, kernels, merge inputs and stops), and the references to what nodes draw.
    RawArray<DrawResource> resources;

    PrRect region;
};

// A filter: its normalized graph, and what lib/draw knows of it beyond its nodes, which prDrawFilterCreate finds once.
struct DrawFilter {
    mutable Atomic<uint32_t> references;    // changes behind const, as holders retain and release the immutable filter
    DrawFilterGraph graph;

    // How far the graph reads the content that it filters, in the layer's space: for each side, how far beyond a pixel
    // of the result the inputs that it depends on lie, along the graph's longest path, so that a layer's surface
    // extends this far beyond the region that the graph produces. A shadow moved right reads to its left: its outset's
    // left is below zero.
    PrRect outset;

    // Whether the graph's result is transparent wherever the layer's contents are transparent farther than the outset
    // reaches, so that the result lies within the contents' bounds widened by the outset. A node keeps transparency if
    // its output is transparent where the inputs that it depends on are, and the contents and their alpha are such
    // inputs. The backdrop is not, and neither is a node that produces color from nothing: Flood of any alpha,
    // Turbulence, Image, Tile and Lighting, Arithmetic with a constant term, a ColorMatrix or ComponentTransfer that
    // maps zero alpha above zero, and a Convolution that adds a bias to alpha. Nor is a Blur or Convolution with an
    // edge mode, which reads the far side of its input's region. A Composite keeps transparency if the inputs that its
    // operator needs are clear: both for source-over, either for source-in, and the first for copy. Plus-darker does
    // not.
    bool keepsTransparency;

    // Whether a node of the graph reads what lies beneath the layer (PrDrawFilterInput_Backdrop). A filter that does
    // not leaves a renderer free to skip gathering it.
    bool readsBackdrop;
};

} // namespace pr_impl

// C opaque types
struct PrDrawFilter : pr_impl::DrawFilter {};

PR_ASSUME_NONNULL_END

// The fragment renderer's reference paths, which a renderer takes in place of the optimizations that they replace.

#include "pr/draw_fragment_reference.h"

#include "draw/backends/fragment/src/draw_fragment.h"

using namespace pr_impl;

void prDrawFragmentSetReference(PrDrawRenderer* renderer, PrDrawFragmentReferenceFlags flags) {
    fragmentRendererSetReference(renderer, flags);
}

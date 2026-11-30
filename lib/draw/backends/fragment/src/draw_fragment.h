// What the fragment renderer's reference paths (pr/draw_fragment_reference.h) reach of the renderer that
// prDrawFragmentCreate makes.

#pragma once

#include "pr/base.h"
#include "pr/draw_fragment_reference.h"
#include "pr/draw_renderer.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Makes the renderer take the reference paths that `reference` names, as prDrawFragmentSetReference does.
void fragmentRendererSetReference(PrDrawRenderer* renderer, PrDrawFragmentReferenceFlags reference);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

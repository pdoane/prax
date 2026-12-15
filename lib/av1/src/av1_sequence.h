// AV1's sequence header (AV1 5.5, 6.4): the features, extents and color of a coded video sequence, and its operating
// points.

#pragma once

#include "pr/av1.h"
#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/status.h"

#include "av1/src/av1_tables.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Reads the sequence header that `payload`, a sequence header OBU's payload, holds, with its trailing bits. Returns
// InvalidData for a header that breaks the specification or that ends early.
PrStatus av1SequenceHeaderRead(PrByteView payload, PrAv1SequenceHeader* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

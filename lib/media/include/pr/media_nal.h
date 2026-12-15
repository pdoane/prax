// The network abstraction layer units of H.264 and H.265 bitstreams (itu-t-h264 7.3.1, itu-t-h265 7.3.1), as a byte
// stream frames them with start codes (itu-t-h264 B) and as an ISO base media file's samples frame them with lengths
// (iso-14496-15 5.3.2).

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Writes to `out` the NAL unit of `stream` that starts at or after `*offset`, without its start code or its length, and
// moves `*offset` past it. `lengthSize` is the number of bytes of the big-endian length before each unit, 1, 2 or 4, or
// zero for a byte stream, whose units follow start codes and whose zero bytes after a unit are not part of it. Returns
// false, and writes an empty view, at the end of the stream, or where a length runs past it.
bool prMediaNalNext(PrByteView stream, uint32_t lengthSize, size_t* offset, PrByteView* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

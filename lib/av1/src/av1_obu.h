// AV1's open bitstream units (AV1 5.3): their headers and sizes, the walk over a span of them in the low overhead
// bitstream format (AV1 5.2), and the units that an operating point keeps.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/status.h"

#include "av1/src/av1_tables.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The header of an OBU (AV1 5.3.2, 5.3.3). The layer IDs are zero if the header has no extension.
struct Av1ObuHeader {
    Av1ObuType type;
    bool hasExtension;
    uint8_t temporalId;
    uint8_t spatialId;
};

// An OBU: its header and its payload, which ends with the OBU's trailing bits.
struct Av1Obu {
    Av1ObuHeader header;
    PrByteView payload;
};

// A position in a span of OBUs.
struct Av1ObuReader {
    PrByteView bytes;
    size_t at;
};

// Reads the OBU at the reader's position and moves past it. An OBU without a size field extends to the end of the span
// (AV1 6.2.1). Returns NotFound at the end of the span, Truncated for an OBU that the span ends inside, and InvalidData
// for a header that breaks the specification.
PrStatus av1ObuRead(Av1ObuReader& reader, Av1Obu* out);

// Returns true if an operating point whose operating_point_idc is `operatingPointIdc` decodes the OBU, and false if it
// drops it (AV1 5.3.1, drop_obu).
bool av1ObuInOperatingPoint(const Av1ObuHeader& header, uint32_t operatingPointIdc);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

// The bits of the payload of a NAL unit of H.264 or H.265, as their syntax reads them (itu-t-h264 7.2, itu-t-h265 7.2).

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Reads the bits of a NAL unit's payload, which drops the emulation prevention bytes that the unit holds: each 3 after
// two zero bytes (itu-t-h264 7.4.1, itu-t-h265 7.4.2). A read past the end reads zeros and fails the reader, as does a
// value out of the range that its syntax allows.
struct MediaBits {
    const uint8_t* bytes;
    size_t size;
    size_t next;                // the next byte of the unit to read
    uint32_t zeros = 0;         // the zero bytes of the payload just read
    uint8_t current = 0;        // the byte whose bits are read
    uint32_t bit = 8;           // the next bit of `current`, from the high bit; 8 once they are all read
    uint32_t read = 0;          // the bits of the payload read
    bool failed = false;

    MediaBits(PrByteView nal, size_t header) : bytes(nal.data), size(nal.size), next(header) {}

    // Reads the next byte of the payload, past an emulation prevention byte. Returns false at the end.
    bool nextByte() {
        if (zeros >= 2 && next < size && bytes[next] == 3) {
            ++next;
            zeros = 0;
        }
        if (next >= size) {
            failed = true;
            return false;
        }
        current = bytes[next++];
        zeros = current == 0 ? zeros + 1 : 0;
        bit = 0;
        return true;
    }

    uint32_t read1() {
        if (bit == 8 && !nextByte())
            return 0;
        ++read;
        return (uint32_t(current) >> (7 - bit++)) & 1;
    }

    uint32_t u(uint32_t count) {
        uint32_t value = 0;
        for (uint32_t i = 0; i < count; ++i)
            value = (value << 1) | read1();
        return value;
    }

    bool flag() {
        return read1() != 0;
    }

    // ue(v): an Exp-Golomb code of at most 32 bits of value.
    uint32_t ue() {
        uint32_t leading = 0;
        while (read1() == 0) {
            if (failed || ++leading > 31) {
                failed = true;
                return 0;
            }
        }
        if (leading == 0)
            return 0;
        return uint32_t((uint64_t(1) << leading) - 1 + u(leading));
    }

    // ue(v) of at most `max`.
    uint32_t ue(uint32_t max) {
        uint32_t value = ue();
        if (value > max)
            failed = true;
        return value <= max ? value : 0;
    }

    // se(v): a signed Exp-Golomb code.
    int32_t se() {
        uint32_t code = ue();
        int64_t magnitude = (int64_t(code) + 1) / 2;
        return int32_t((code & 1) != 0 ? magnitude : -magnitude);
    }

    // se(v) from `min` to `max`.
    int32_t se(int32_t min, int32_t max) {
        int32_t value = se();
        if (value < min || value > max)
            failed = true;
        return value >= min && value <= max ? value : 0;
    }

    // more_rbsp_data(): true if a bit of 1 follows the next bits before the stop bit, the last bit of 1.
    bool moreRbspData() const {
        MediaBits ahead = *this;
        uint32_t ones = 0;
        while (ones < 2) {
            uint32_t value = ahead.read1();
            if (ahead.failed)
                break;
            ones += value;
        }
        return ones >= 2;
    }
};

} // namespace pr_impl

PR_ASSUME_NONNULL_END

#include "pr/media_nal.h"

namespace pr_impl {

namespace {

// Returns the offset of the first three-byte start code at or after `at`, or `size` if there is none.
size_t findStartCode(const uint8_t* bytes, size_t size, size_t at) {
    for (size_t i = at; i + 3 <= size; ++i) {
        if (bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 1)
            return i;
    }
    return size;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

bool prMediaNalNext(PrByteView stream, uint32_t lengthSize, size_t* offset, PrByteView* out) {
    *out = PrByteView{};
    const uint8_t* bytes = stream.data;
    size_t size = stream.size;
    if (bytes == nullptr || *offset >= size)
        return false;
    if (lengthSize != 0) {
        if (size - *offset < lengthSize)
            return false;
        size_t length = 0;
        for (uint32_t i = 0; i < lengthSize; ++i)
            length = (length << 8) | bytes[*offset + i];
        size_t start = *offset + lengthSize;
        if (size - start < length)
            return false;
        *out = PrByteView{bytes + start, length};
        *offset = start + length;
        return true;
    }
    size_t code = findStartCode(bytes, size, *offset);
    if (code == size) {
        *offset = size;
        return false;
    }
    size_t start = code + 3;
    // The unit ends at the next start code, or at the zero bytes before it, which a four-byte start code begins with.
    size_t end = findStartCode(bytes, size, start);
    while (end > start && bytes[end - 1] == 0)
        --end;
    *out = PrByteView{bytes + start, end - start};
    *offset = end;
    return true;
}

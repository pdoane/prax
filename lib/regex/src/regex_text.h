// The texts that a regex matches: UTF-8 or WTF-8 by code points, and WTF-8 by UTF-16 code units. A matcher reads the
// element at or before an offset, and steps past it.

#pragma once

#include "pr/string_view.h"
#include "pr/utf8.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// UTF-8 text, or WTF-8, whose offsets count bytes and whose elements are code points.
struct RegexUtf8Text {
    PrStringView text;

    uint32_t size() const {
        return uint32_t(text.size);
    }

    // Reads the element at `at`, which is before the end, and returns its size.
    uint32_t next(uint32_t at, uint32_t* out) const {
        return prWtf8Decode(text, at, out);
    }

    // Reads the element that ends at `at`, which is after the start, and returns its size.
    uint32_t previous(uint32_t at, uint32_t* out) const {
        uint32_t start = at - 1;
        while (start > 0 && at - start < kPrUtf8MaxBytes && (uint8_t(text.data[start]) & 0xc0) == 0x80)
            --start;
        uint32_t size = prWtf8Decode(text, start, out);
        if (start + size != at) {
            // A byte that no sequence ending here begins reads as itself, as prWtf8Decode reads it forward.
            return prWtf8Decode(text, at - 1, out);
        }
        return size;
    }
};

// WTF-8 text that is well formed, whose offsets count bytes and whose elements are UTF-16 code units, as an ECMAScript
// pattern without the u flag reads them. A code point above U+FFFF is two elements, its high surrogate and then its low
// one, and the offset two bytes into its four, which no code point starts at, lies between them.
struct RegexWtf8UnitText {
    PrStringView text;

    uint32_t size() const {
        return uint32_t(text.size);
    }

    uint32_t next(uint32_t at, uint32_t* out) const {
        uint8_t byte = uint8_t(text.data[at]);
        if (byte < 0x80) {
            *out = byte;
            return 1;
        }
        uint32_t codePoint = 0;
        if (between(at)) {
            prWtf8Decode(text, at - 2, &codePoint);
            *out = 0xdc00 + ((codePoint - 0x10000) & 0x3ff);
            return 2;
        }
        uint32_t size = prWtf8Decode(text, at, &codePoint);
        if (codePoint < 0x10000) {
            *out = codePoint;
            return size;
        }
        *out = 0xd800 + ((codePoint - 0x10000) >> 10);
        return 2;
    }

    uint32_t previous(uint32_t at, uint32_t* out) const {
        uint8_t byte = uint8_t(text.data[at - 1]);
        if (byte < 0x80) {
            *out = byte;
            return 1;
        }
        uint32_t codePoint = 0;
        if (between(at)) {
            prWtf8Decode(text, at - 2, &codePoint);
            *out = 0xd800 + ((codePoint - 0x10000) >> 10);
            return 2;
        }
        uint32_t start = at - 1;
        while (start > 0 && (uint8_t(text.data[start]) & 0xc0) == 0x80)
            --start;
        prWtf8Decode(text, start, &codePoint);
        if (codePoint < 0x10000) {
            *out = codePoint;
            return at - start;
        }
        *out = 0xdc00 + ((codePoint - 0x10000) & 0x3ff);
        return 2;
    }

    // Returns true if `at` lies between the halves of a code point above U+FFFF: in well-formed text, only there does
    // an offset before the end fall on a continuation byte.
    bool between(uint32_t at) const {
        return at < text.size && (uint8_t(text.data[at]) & 0xc0) == 0x80;
    }
};

} // namespace pr_impl

PR_ASSUME_NONNULL_END

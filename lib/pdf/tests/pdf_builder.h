// PDF files made by hand for lib/pdf's tests: their objects and cross-reference sections placed where a test chooses.

#pragma once

#include "pr/array.h"
#include "pr/base.h"
#include "pr/integer.h"
#include "pr/string.h"
#include "pr/string_ops.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

// The whole of a literal, NUL bytes among it, but not the NUL that ends it.
template <size_t N>
PrStringView literal(const char (&text)[N]) {
    return PrStringView{text, N - 1};
}

// The text of an unsigned number.
inline String decimal(uint64_t value) {
    char digits[kPrU64TextMaxBytes];
    return String(PrStringView{digits, prU64Format(value, digits, 10)});
}

// The text of an unsigned number with `width` digits.
inline String padded(uint64_t value, uint32_t width) {
    String digits = decimal(value);
    String out;
    out.append(width > digits.count() ? width - uint32_t(digits.count()) : 0, '0');
    out.append(digits);
    return out;
}

// A PDF file made by hand, whose objects and cross-reference sections the test places where it chooses.
struct Builder {
    String text;
    Array<uint64_t> offsets;    // where each object was last written, or zero

    explicit Builder(PrStringView header = "%PDF-1.7\n") { text.append(header); }

    uint64_t at() const { return text.count(); }

    // Writes object `number` with `body`, and returns where it starts.
    uint64_t object(uint32_t number, PrStringView body, uint32_t generation = 0) {
        uint64_t offset = at();
        while (offsets.count() <= number)
            offsets.push(0);
        offsets[number] = offset;
        text.append(decimal(number)).append(" ").append(decimal(generation)).append(" obj\n").append(body);
        text.append("\nendobj\n");
        return offset;
    }

    // Writes a stream object of `data` with the entries of `dictionary`, and its length.
    uint64_t stream(uint32_t number, PrStringView dictionary, PrStringView data) {
        String body("<< ");
        body.append(dictionary).append(" /Length ").append(decimal(data.size)).append(" >>\nstream\n").append(data);
        body.append("\nendstream");
        return object(number, body);
    }

    // Writes a cross-reference table of the objects from `first` to the last that was written, and its trailer. Returns
    // where the table starts. Objects with no offset are free.
    uint64_t table(PrStringView trailer, uint32_t first = 0) {
        uint64_t start = at();
        text.append("xref\n").append(decimal(first)).append(" ").append(decimal(offsets.count() - first)).append("\n");
        for (uint32_t i = first; i < offsets.count(); ++i) {
            if (i == 0)
                text.append("0000000000 65535 f\r\n");
            else if (offsets[i] == 0)
                text.append("0000000000 00001 f\r\n");
            else
                text.append(padded(offsets[i], 10)).append(" 00000 n\r\n");
        }
        text.append("trailer\n").append(trailer).append("\n");
        return start;
    }

    // Writes the end of the file: startxref and the offset of the newest cross-reference section.
    void end(uint64_t xref) { text.append("startxref\n").append(decimal(xref)).append("\n%%EOF\n"); }

    // Writes a table whose trailer names object 1 as the catalog, and the end of the file.
    void finish() {
        String trailer("<< /Size ");
        trailer.append(decimal(offsets.count())).append(" /Root 1 0 R >>");
        end(table(trailer));
    }
};

} // namespace pr_impl

PR_ASSUME_NONNULL_END

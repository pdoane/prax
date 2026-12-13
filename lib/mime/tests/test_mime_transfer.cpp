#include "pr/mime_transfer.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace pr;

// Returns the text of `buffer` and frees the buffer.
String take(PrTextBuffer* buffer) {
    String text = prTextBufferView(buffer);
    prTextBufferReset(buffer);
    return text;
}

String decoded(PrMimeTransferEncoding encoding, PrStringView text) {
    PrTextBuffer out = {};
    prMimeTransferDecode(encoding, text, &out);
    return take(&out);
}

String base64(PrStringView bytes) {
    PrTextBuffer out = {};
    prMimeTransferEncodeBase64(prStringBytes(bytes), &out);
    return take(&out);
}

String quotedPrintable(PrStringView text) {
    PrTextBuffer out = {};
    prMimeTransferEncodeQuotedPrintable(text, &out);
    return take(&out);
}

// Returns true if every line of `text` ends with CRLF and has at most `limit` characters before it.
bool hasLinesWithin(PrStringView text, size_t limit) {
    size_t column = 0;
    for (size_t i = 0; i < text.size; ++i) {
        if (text.data[i] == '\n') {
            if (i == 0 || text.data[i - 1] != '\r')
                return false;
            column = 0;
        } else if (text.data[i] != '\r' && ++column > limit) {
            return false;
        }
    }
    return true;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a transfer encoding is named in any case, with comments and whitespace around it") {
    CHECK(prMimeTransferEncodingFromName("") == PrMimeTransferEncoding_SevenBit);
    CHECK(prMimeTransferEncodingFromName("7BIT") == PrMimeTransferEncoding_SevenBit);
    CHECK(prMimeTransferEncodingFromName(" 8bit") == PrMimeTransferEncoding_EightBit);
    CHECK(prMimeTransferEncodingFromName("binary") == PrMimeTransferEncoding_Binary);
    CHECK(prMimeTransferEncodingFromName("Quoted-Printable") == PrMimeTransferEncoding_QuotedPrintable);
    CHECK(prMimeTransferEncodingFromName("(old (nested)) base64 (comment)") == PrMimeTransferEncoding_Base64);
    CHECK(prMimeTransferEncodingFromName("x-uuencode") == PrMimeTransferEncoding_Unknown);
    CHECK(prMimeTransferEncodingName(PrMimeTransferEncoding_QuotedPrintable) == "quoted-printable");
    CHECK(prMimeTransferEncodingName(PrMimeTransferEncoding_Unknown).isNull());
}

TEST_CASE("base64 decodes across lines, skips what is outside its alphabet, and goes on after padding") {
    CHECK(decoded(PrMimeTransferEncoding_Base64, "aGVsbG8gd29y\r\nbGQ=\r\n") == "hello world");
    CHECK(decoded(PrMimeTransferEncoding_Base64, "aGVs*bG8") == "hello");
    CHECK(decoded(PrMimeTransferEncoding_Base64, "YQ==YWJj") == "aabc");
    // Chunks that were padded each, as some mailers join them.
    CHECK(decoded(PrMimeTransferEncoding_Base64, "QQ==\r\nQg==\r\n") == "AB");
    CHECK(decoded(PrMimeTransferEncoding_Base64, "QUI=QQ") == "ABA");
    CHECK(decoded(PrMimeTransferEncoding_Base64, "YWI") == "ab");
    CHECK(decoded(PrMimeTransferEncoding_Base64, "") == "");
}

TEST_CASE("quoted-printable decodes escapes and soft line breaks, and keeps what is not an escape") {
    CHECK(decoded(PrMimeTransferEncoding_QuotedPrintable, "caf=C3=A9 =3d sign") == "caf\xC3\xA9 = sign");
    CHECK(decoded(PrMimeTransferEncoding_QuotedPrintable, "soft=\r\nbreak") == "softbreak");
    CHECK(decoded(PrMimeTransferEncoding_QuotedPrintable, "soft=  \nbreak") == "softbreak");
    CHECK(decoded(PrMimeTransferEncoding_QuotedPrintable, "line one   \nline two") == "line one\r\nline two");
    CHECK(decoded(PrMimeTransferEncoding_QuotedPrintable, "a=XYb =4") == "a=XYb =4");
}

TEST_CASE("the identity encodings decode to the text itself") {
    CHECK(decoded(PrMimeTransferEncoding_SevenBit, "a=3D\nb") == "a=3D\nb");
    CHECK(decoded(PrMimeTransferEncoding_Unknown, "begin 644") == "begin 644");
}

TEST_CASE("base64 encodes in lines of 76 characters, and decodes to the bytes it encoded") {
    CHECK(base64("") == "");
    CHECK(base64("hello") == "aGVsbG8=\r\n");
    String bytes;
    for (uint32_t i = 0; i < 1000; ++i)
        bytes.append(char(i * 37));
    String encoded = base64(bytes.view());
    CHECK(hasLinesWithin(encoded.view(), 76));
    CHECK(prStringFind(encoded.view(), "\r\n") == 76);
    CHECK(decoded(PrMimeTransferEncoding_Base64, encoded.view()) == bytes.view());
}

TEST_CASE("quoted-printable escapes what it must, breaks long lines, and decodes to the text it encoded") {
    CHECK(quotedPrintable("caf\xC3\xA9 = 1") == "caf=C3=A9 =3D 1");
    CHECK(quotedPrintable("trailing \nline") == "trailing=20\r\nline");
    CHECK(quotedPrintable("tab\t") == "tab=09");
    CHECK(quotedPrintable(".\nFrom here") == "=2E\r\n=46rom here");
    // A soft line break that puts a dot or an F at the start of a line escapes it too.
    String full;
    for (int i = 0; i < 75; ++i)
        full.append('a');
    CHECK(quotedPrintable(format("{}.", full).view()) == format("{}=\r\n=2E", full));
    CHECK(quotedPrintable(format("{}From", full).view()) == format("{}=\r\n=46rom", full));
    String longLine;
    for (uint32_t i = 0; i < 200; ++i)
        longLine.append(i % 10 == 9 ? "\xC3\xA9" : "x");
    String encoded = quotedPrintable(longLine.view());
    CHECK(hasLinesWithin(encoded.view(), 76));
    CHECK(decoded(PrMimeTransferEncoding_QuotedPrintable, encoded.view()) == longLine.view());
    CHECK(decoded(PrMimeTransferEncoding_QuotedPrintable, quotedPrintable("a\r\nb\nc").view()) == "a\r\nb\r\nc");
}

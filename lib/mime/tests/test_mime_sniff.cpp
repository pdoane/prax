#include "pr/mime_sniff.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace pr;

// Returns the computed type of a resource with `supplied` and `flags` whose resource header is `bytes`.
String computed(PrStringView supplied, PrStringView bytes, PrMimeSniffFlags flags = 0) {
    PrMimeSniffResource resource{supplied, flags};
    return String(prMimeSniffComputedType(&resource, prStringBytes(bytes)));
}

constexpr PrStringView kNone{nullptr, 0};

// Two MPEG-1 Layer III frames at 128 kbit/s and 44.1 kHz, each 417 bytes, without an ID3 tag.
String mp3Frames() {
    String frames;
    for (int i = 0; i < 2; ++i) {
        frames.append({"\xff\xfb\x90\x00", 4});
        frames.append(417 - 4, '\0');
    }
    return frames;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a resource of no type, or an unknown one, is identified by the scriptable patterns") {
    CHECK(computed(kNone, "  \n<!DOCTYPE html><p>") == "text/html");
    CHECK(computed("*/*", "<b>bold") == "text/html");
    CHECK(computed("unknown/unknown", "<Table>") == "text/html");
    CHECK(computed("application/unknown", "<!-- c -->") == "text/html");
    // A comment is HTML whatever follows it.
    CHECK(computed(kNone, "<!-- x --> <svg xmlns='http://www.w3.org/2000/svg'/>") == "text/html");
    CHECK(computed(kNone, "<?xml version='1.0'?><svg/>") == "text/xml");
    CHECK(computed(kNone, "%PDF-1.4\n") == "application/pdf");
    CHECK(computed(kNone, "%!PS-Adobe-3.0\n") == "application/postscript");
    // A tag-terminating byte must follow a tag, and a letter is not one.
    CHECK(computed(kNone, "<bxyz") == "text/plain");
    // Text in any language, or any encoding, is plain text, and so is an SVG document without an XML declaration.
    CHECK(computed(kNone, "{\"json\": true}") == "text/plain");
    CHECK(computed(kNone, "#!/bin/sh\necho") == "text/plain");
    CHECK(computed(kNone, "caf\xe9") == "text/plain");
    CHECK(computed(kNone, "<svg xmlns='http://www.w3.org/2000/svg'/>") == "text/plain");
    // A byte order mark makes text, which no HTML pattern then matches.
    CHECK(computed(kNone, "\xef\xbb\xbf<html>") == "text/plain");
    CHECK(computed(kNone, {"words\0and a NUL", 15}) == "application/octet-stream");
    // With no-sniff, HTML, XML and PDF are not identified.
    CHECK(computed(kNone, "<html>", PrMimeSniffFlag_NoSniff) == "text/plain");
    CHECK(computed(kNone, "<?xml version='1.0'?>", PrMimeSniffFlag_NoSniff) == "text/plain");
}

TEST_CASE("a resource of no type takes the type that the image, media and archive tables give") {
    CHECK(computed(kNone, {"\x89PNG\r\n\x1a\n", 8}) == "image/png");
    CHECK(computed(kNone, "GIF89a") == "image/gif");
    CHECK(computed(kNone, {"\0\0\x01\0", 4}) == "image/x-icon");
    CHECK(computed(kNone, "BM") == "image/bmp");
    CHECK(computed(kNone, {"RIFF\0\0\0\0WEBPVP8 ", 16}) == "image/webp");
    CHECK(computed(kNone, {"RIFF\0\0\0\0WAVEfmt ", 16}) == "audio/wave");
    CHECK(computed(kNone, {"RIFF\0\0\0\0AVI LIST", 16}) == "video/avi");
    CHECK(computed(kNone, {"FORM\0\0\0\0AIFF", 12}) == "audio/aiff");
    CHECK(computed(kNone, {"OggS\0\x02", 6}) == "application/ogg");
    CHECK(computed(kNone, {"MThd\0\0\0\x06", 8}) == "audio/midi");
    CHECK(computed(kNone, "ID3\x04") == "audio/mpeg");
    CHECK(computed(kNone, {"\0\0\0\x14" "ftypisom\0\0\0\0mp42", 20}) == "video/mp4");
    CHECK(computed(kNone, {"\x1a\x45\xdf\xa3\x9f\x42\x82\x84webm\0\0", 14}) == "video/webm");
    CHECK(computed(kNone, mp3Frames()) == "audio/mpeg");
    CHECK(computed(kNone, {"\x1f\x8b\x08\x00", 4}) == "application/x-gzip");
    CHECK(computed(kNone, {"PK\x03\x04", 4}) == "application/zip");
    CHECK(computed(kNone, {"Rar!\x1a\x07\0", 7}) == "application/x-rar-compressed");
    // Formats outside the tables are binary data.
    CHECK(computed(kNone, {"\xfd" "7zXZ\0", 6}) == "application/octet-stream");
}

TEST_CASE("a supplied type is the computed type, but for the Apache bug's and a mislabeled image's or medium's") {
    // HTML and XML are never sniffed, and neither is a type with no-sniff.
    CHECK(computed("text/html;charset=utf-8", "%PDF-") == "text/html;charset=utf-8");
    CHECK(computed("image/svg+xml", "GIF89a") == "image/svg+xml");
    CHECK(computed("image/png", "GIF89a", PrMimeSniffFlag_NoSniff) == "image/png");
    CHECK(computed("text/css", "<html>") == "text/css");
    // The Content-Type that old Apache servers sent is text if its bytes are, and binary otherwise.
    CHECK(computed("text/plain", "<html>", PrMimeSniffFlag_CheckForApacheBug) == "text/plain");
    CHECK(computed("text/plain", {"a\0b", 3}, PrMimeSniffFlag_CheckForApacheBug) == "application/octet-stream");
    CHECK(computed("text/plain", {"\xff\xfe\0\0", 4}, PrMimeSniffFlag_CheckForApacheBug) == "text/plain");
    CHECK(computed("text/plain", {"a\0b", 3}) == "text/plain");
    // An image takes the image type that its bytes match, and audio or video the audio or video type.
    CHECK(computed("image/png", "GIF89a") == "image/gif");
    CHECK(computed("image/png", "not an image") == "image/png");
    CHECK(computed("image/png", "<svg/>") == "image/png");
    CHECK(computed("audio/ogg", "ID3\x03") == "audio/mpeg");
    CHECK(computed("application/ogg", {"RIFF\0\0\0\0WAVEfmt ", 16}) == "audio/wave");
}

TEST_CASE("a resource needs its header only if its bytes can change its type") {
    PrMimeSniffResource unknown{kNone, 0};
    CHECK(prMimeSniffNeedsHeader(&unknown));
    PrMimeSniffResource html{"text/html", 0};
    CHECK_FALSE(prMimeSniffNeedsHeader(&html));
    PrMimeSniffResource image{"image/png", 0};
    CHECK(prMimeSniffNeedsHeader(&image));
    PrMimeSniffResource opted{"image/png", PrMimeSniffFlag_NoSniff};
    CHECK_FALSE(prMimeSniffNeedsHeader(&opted));
    PrMimeSniffResource apache{"text/plain", PrMimeSniffFlag_CheckForApacheBug};
    CHECK(prMimeSniffNeedsHeader(&apache));
    // Bytes past the resource header are not read.
    String header;
    header.append(kPrMimeSniffMaxHeaderBytes, 'a');
    header.append(1, '\0');
    CHECK(computed(kNone, header) == "text/plain");
    CHECK(prMimeSniffIsApacheBugType("text/plain; charset=UTF-8"));
    CHECK_FALSE(prMimeSniffIsApacheBugType("text/plain;charset=UTF-8"));
}

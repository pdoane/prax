// exr_check: lib/exr's decoder over files, which the exr suite (tools/suite/exr.py) and the exr benchmark drive.
//
// `exr_check <path>...` decodes the file at each path as exr_image.h describes, and writes a line of JSON for each:
//
//   {"status": the name of lib/exr's status, or empty for Ok, "digest": the digest of the decode (exr::digest)}
//
// The suite compares each with what the exr comparison recorded (compare/exr), for a file that lib/exr decoded as
// OpenEXR does.
//
// `exr_check --bench <path>...` writes a row of the benchmark for each file that decodes: {"engine": "prax", "name":
// the file's name and its first part's compression, "time": milliseconds, "counts": ...}, the cost of decoding every
// level of every part, measured as the harness measures a benchmark (harnessMeasure).
//
// `exr_check --repeat <path>` decodes the file over and over for kHarnessRepeatSeconds, for ./dev.sh profile to sample.

#include "pr/array.h"
#include "pr/count_of.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

#include "tools/harness/harness.h"
#include "tools/suite/exr/exr_image.h"

using namespace harness;
using namespace pr;

namespace {

// The names of the compressions, by the value of the compression attribute.
constexpr const char* kCompressions[] = {
    "none", "rle", "zips", "zip", "piz", "pxr24", "b44", "b44a", "dwaa", "dwab", "htj2k256", "htj2k32",
};

const char* compressionName(uint32_t compression) {
    return compression < countOf(kCompressions) ? kCompressions[compression] : "unknown";
}

void check(const char* path) {
    PrTextBuffer bytes = {};
    PrTextBuffer line = {};
    if (!harnessReadFile(&bytes, path)) {
        prTextBufferAppend(&line, "{\"status\": \"Io\", \"digest\": \"\"}");
        harnessWriteLine(prTextBufferView(&line));
        prTextBufferReset(&line);
        return;
    }
    const PrByteView file = {reinterpret_cast<const uint8_t*>(bytes.data), bytes.size};
    exr::Image image;
    const PrStatus status = exr::praxImage(file, &image);
    prTextBufferAppend(&line, "{\"status\": ");
    harnessWriteString(&line, status == PrStatus_Ok ? PrStringView("") : prStatusName(status));
    harnessAppendFormat(&line, ", \"digest\": \"%016llx\"}", static_cast<unsigned long long>(exr::digest(image)));
    harnessWriteLine(prTextBufferView(&line));
    prTextBufferReset(&line);
    prTextBufferReset(&bytes);
}

void bench(const char* path) {
    PrTextBuffer bytes = {};
    if (!harnessReadFile(&bytes, path))
        return;
    const PrByteView file = {reinterpret_cast<const uint8_t*>(bytes.data), bytes.size};
    exr::Image image;
    Array<uint8_t> scratch;
    if (exr::praxImage(file, &image) != PrStatus_Ok || image.parts.count() == 0 ||
            exr::praxDecode(file, &scratch) != PrStatus_Ok) {
        prTextBufferReset(&bytes);
        return;
    }
    HarnessCounters cost = harnessMeasure([&] { (void)exr::praxDecode(file, &scratch); });
    HarnessCounts counts{};
    harnessCountsAdd(&counts, "time", cost);
    PrTextBuffer row = {};
    prTextBufferAppend(&row, "{\"engine\": \"prax\", \"name\": ");
    PrTextBuffer name = {};
    harnessAppendFormat(&name, "%.*s %s", int(harnessFileName(path).size), harnessFileName(path).data,
        compressionName(image.parts[0].compression));
    harnessWriteString(&row, prTextBufferView(&name));
    harnessAppendFormat(&row, ", \"time\": %.6f", cost.millis);
    harnessCountsWrite(&counts, &row);
    prTextBufferAppend(&row, "}");
    harnessWriteLine(prTextBufferView(&row));
    prTextBufferReset(&row);
    prTextBufferReset(&name);
    prTextBufferReset(&bytes);
}

int repeat(const char* path) {
    PrTextBuffer bytes = {};
    if (!harnessReadFile(&bytes, path))
        return 1;
    const PrByteView file = {reinterpret_cast<const uint8_t*>(bytes.data), bytes.size};
    Array<uint8_t> scratch;
    harnessRepeat([&] { (void)exr::praxDecode(file, &scratch); });
    prTextBufferReset(&bytes);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && PrStringView(argv[1]) == "--repeat")
        return repeat(argv[2]);
    if (argc >= 2 && PrStringView(argv[1]) == "--bench") {
        for (int i = 2; i < argc; ++i)
            bench(argv[i]);
        return 0;
    }
    for (int i = 1; i < argc; ++i)
        check(argv[i]);
    return 0;
}

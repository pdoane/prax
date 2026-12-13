// av1_bench: what decoding AV1 still images costs in lib/av1, and what decoding AVIF files to RGB costs in lib/image's
// AVIF codec. ./dev.sh bench av1 runs it, and the av1 comparison measures the same beside dav1d and libavif
// (compare/av1/av1_speed.cpp).
//
// A case is a file: an AVIF file, whose primary image decodes, every tile of it if it is a grid, or an IVF file, whose
// first frame, a key frame, decodes.
//
// `av1_bench <path>...` writes a row for each case, and one more for an AVIF file's whole decode, as a line of JSON:
//
//   {"engine": "prax", "name": the file's name, with " rgb" after it for a whole decode, "pixels": the pixels that the
//    row decodes, "time": milliseconds, "counts": ...}
//
// The cost of one decode is measured as the harness measures a benchmark (harnessMeasure): lib/av1 decoding the case's
// AV1 frames on one thread, with film grain, its decoder and storage kept from one decode to the next; and lib/image's
// AVIF codec decoding an AVIF file into its own format, R'G'B' or gray, with alpha if the image has it, in 8 bits or
// 16. The second is a whole decode, opened each time as for a new file: the container, the frames, a grid's assembly,
// and the conversion to R'G'B'. --help writes this usage, as any other option or none does, which fails.

#include "pr/array.h"
#include "pr/av1.h"
#include "pr/blob.h"
#include "pr/image.h"
#include "pr/image_avif.h"
#include "pr/string_ops.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

#include "tools/bench/av1_cases.h"
#include "tools/harness/harness.h"

#include <stdio.h>

using namespace av1_cases;
using namespace harness;
using namespace pr;

namespace {

// The decoders of a run, each kept from one decode to the next.
struct Decoders {
    PrAv1Decoder* av1 = nullptr;
    PrImageCodec* codec = nullptr;
    PrImageCodecSet* set = nullptr;
    PrImageDecoder* image = nullptr;
    Array<uint8_t> pixels;
};

// Decodes the case's frames with lib/av1. Returns the luma samples of its pictures, or zero if a frame fails.
uint64_t decodeFrames(PrAv1Decoder* decoder, const Case& source) {
    uint64_t pixels = 0;
    for (const Frame& frame : source.frames) {
        PrAv1Picture picture = {};
        if (prAv1DecoderDecode(decoder, frame.config, frame.unit, 0, &picture) != PrStatus_Ok)
            return 0;
        pixels += uint64_t(picture.extent.x) * picture.extent.y;
    }
    return pixels;
}

// Decodes the file whole with lib/image's AVIF codec into `pixels`, in its own format. Returns the pixels of the image,
// or zero if it fails.
uint64_t decodeRgb(PrImageDecoder* decoder, const Case& source, Array<uint8_t>* pixels) {
    const PrBlob* blob = prBlobCopy({reinterpret_cast<const uint8_t*>(source.bytes.data), source.bytes.size});
    const PrBlobSource* input = prBlobSourceCreateBlob(blob);
    PrStatus status = prImageDecoderOpen(decoder, input, nullptr);
    prBlobSourceRelease(input);
    prBlobRelease(blob);
    uint64_t count = 0;
    if (status == PrStatus_Ok) {
        const PrImageInfo& info = *prImageDecoderInfo(decoder);
        const size_t stride = size_t(info.extent.x) * prImageFormatSize(&info.format);
        pixels->resize(uint32_t(stride * info.extent.y));
        status = prImageDecoderRead(decoder, 0, PrPixels{pixels->data(), stride, info.extent});
        count = status == PrStatus_Ok ? uint64_t(info.extent.x) * info.extent.y : 0;
    }
    prImageDecoderClose(decoder);
    return count;
}

void writeRow(PrStringView name, bool rgb, uint64_t pixels, const HarnessCounters& cost) {
    HarnessCounts counts{};
    harnessCountsAdd(&counts, "time", cost);
    PrTextBuffer row = {};
    prTextBufferAppend(&row, "{\"engine\": \"prax\"");
    PrTextBuffer label = {};
    harnessAppendFormat(&label, "%.*s%s", int(name.size), name.data, rgb ? " rgb" : "");
    prTextBufferAppend(&row, ", \"name\": ");
    harnessWriteString(&row, prTextBufferView(&label));
    prTextBufferAppend(&row, ", \"pixels\": ");
    harnessWriteNumber(&row, pixels);
    harnessAppendFormat(&row, ", \"time\": %.6f", cost.millis);
    harnessCountsWrite(&counts, &row);
    prTextBufferAppend(&row, "}");
    harnessWriteLine(prTextBufferView(&row));
    prTextBufferReset(&label);
    prTextBufferReset(&row);
}

// Measures the case's frames, and an AVIF file's whole decode, and writes their rows.
void bench(Decoders* decoders, const char* path) {
    Case source;
    const PrStatus status = caseRead(path, &source);
    if (status != PrStatus_Ok) {
        fprintf(stderr, "%s: %.*s\n", path, int(prStatusName(status).size), prStatusName(status).data);
        caseReset(&source);
        return;
    }
    const uint64_t frames = decodeFrames(decoders->av1, source);
    if (frames != 0)
        writeRow(source.name, false, frames, harnessMeasure([&] { (void)decodeFrames(decoders->av1, source); }));
    const uint64_t rgb = source.avif ? decodeRgb(decoders->image, source, &decoders->pixels) : 0;
    if (rgb != 0) {
        writeRow(source.name, true, rgb,
            harnessMeasure([&] { (void)decodeRgb(decoders->image, source, &decoders->pixels); }));
    }
    caseReset(&source);
}

} // namespace

int main(int argc, char** argv) {
    const PrStringView option = argc >= 2 ? PrStringView(argv[1]) : PrStringView();
    if (argc < 2 || prStringStartsWith(option, "--")) {
        fprintf(stderr, "usage: av1_bench <path>...\n");
        return option == "--help" ? 0 : 2;
    }
    Decoders decoders;
    decoders.av1 = prAv1DecoderCreate(nullptr);
    decoders.codec = prImageAvifCreate();
    decoders.set = prImageCodecSetCreate(&decoders.codec, 1);
    decoders.image = prImageDecoderCreate(decoders.set);
    for (int i = 1; i < argc; ++i)
        bench(&decoders, argv[i]);
    prImageDecoderDestroy(decoders.image);
    prImageCodecSetDestroy(decoders.set);
    prAv1DecoderDestroy(decoders.av1);
    decoders.pixels.reset();
    return 0;
}

// av1_bench: what decoding AV1 still images costs in lib/av1 and in dav1d, and what decoding AVIF files to RGB costs in
// lib/image's AVIF codec and in libavif. ./dev.sh bench av1 runs it.
//
// A case is a file: an AVIF file, whose primary image decodes, every tile of it if it is a grid, or an IVF file, whose
// first frame, a key frame, decodes.
//
// `av1_bench [--engines NAME,...] <path>...` writes a row for each case and engine, as a line of JSON:
//
//   {"engine": the engine, "name": the file's name, with " rgb" after it for a whole decode, "pixels": the pixels that
//    the row decodes, "time": milliseconds, "counts": ...}
//
// The cost of one decode is measured as the harness measures a benchmark (harnessMeasure). The engines are:
// - prax: lib/av1 decoding the case's AV1 frames, and lib/image's AVIF codec decoding an AVIF file into its own format,
//   R'G'B' or gray, with alpha if the image has it, in 8 bits or 16. The second is a whole decode: the container, the
//   frames, a grid's assembly, and the conversion to R'G'B'.
// - dav1d, or dav1d-asm in the build with dav1d's assembly: dav1d decoding the same frames.
// - libavif, or libavif-asm over dav1d's assembly: libavif decoding the AVIF file and converting it to R'G'B' of the
//   same layout and depth as lib/image's. libavif converts gray to R'G'B', which it does not write alone.
//
// Each decoder decodes on one thread and applies film grain. lib/av1's decoder and dav1d's context are kept from one
// decode to the next, with their storage. A whole decode opens the file each time, as for a new file: lib/image's codec
// creates its reader and AV1 decoder at each open, and libavif its decoder. lib/av1 and dav1d each write 8-bit samples
// at 8 bits, and 16-bit samples above. Without --engines, the build's engines run: prax, dav1d and libavif, or
// dav1d-asm and libavif-asm.
//
// `av1_bench --info <path>...` writes a line for each case that says what its frames use, as dav1d reads their headers:
// {"name", "extent", "depth", "layout", "frames", "tiles", "qindex", "cdef", "restoration", "superres", "grain"}.
//
// `av1_bench --repeat ENGINE <path>` decodes the case with one engine over and over for kHarnessRepeatSeconds, for
// ./dev.sh profile to sample, and `av1_bench --once ENGINE <path>` decodes it once, for a run that counts or traces
// what a decode does. --help writes this usage, as any other option or none does, which fails.

#include "pr/array.h"
#include "pr/av1.h"
#include "pr/blob.h"
#include "pr/heif.h"
#include "pr/image.h"
#include "pr/image_avif.h"
#include "pr/string_ops.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

#include "avif/avif.h"
#include "dav1d/dav1d.h"
#include "tools/harness/harness.h"

#include <stdio.h>

using namespace harness;
using namespace pr;

#if PR_AV1_BENCH_ASM
#define DAV1D_ENGINE "dav1d-asm"
#define LIBAVIF_ENGINE "libavif-asm"
#else
#define DAV1D_ENGINE "dav1d"
#define LIBAVIF_ENGINE "libavif"
#endif

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Cases

// An AV1 frame that a case decodes: the configuration OBUs that the container carries beside it, which may be empty,
// and the temporal unit that codes it.
struct Frame {
    PrByteView config;
    PrByteView unit;
};

// A case: the file's bytes, and the frames that its image decodes from, which view them or the HEIF's blobs.
struct Case {
    PrTextBuffer bytes = {};
    PrStringView name;
    bool avif = false;
    PrHeif* heif = nullptr;
    Array<const PrBlob*> blobs;
    Array<Frame> frames;
};

void caseReset(Case* source) {
    for (const PrBlob* blob : source->blobs)
        prBlobRelease(blob);
    prHeifDestroy(source->heif);
    prTextBufferReset(&source->bytes);
    *source = Case{};
}

uint32_t readLe32(const uint8_t* bytes) {
    return uint32_t(bytes[0]) | uint32_t(bytes[1]) << 8 | uint32_t(bytes[2]) << 16 | uint32_t(bytes[3]) << 24;
}

// Returns the first frame of an IVF file, which follows a 32-byte header that gives its own size and a 12-byte frame
// header, or an empty view if the file is not IVF.
PrByteView ivfFirstFrame(PrByteView file) {
    if (file.size < 32 || PrStringView(reinterpret_cast<const char*>(file.data), 4) != "DKIF")
        return {};
    const size_t at = uint32_t(file.data[6]) | uint32_t(file.data[7]) << 8;
    if (file.size < at + 12)
        return {};
    const uint32_t size = readLe32(file.data + at);
    if (size > file.size - at - 12)
        return {};
    return {file.data + at + 12, size};
}

// Appends the frame of AV1 image `index` of the case's HEIF.
PrStatus addImage(Case* source, uint32_t index) {
    const PrHeifImage* image = prHeifImage(source->heif, index);
    if (image->type != PR_ISOBMFF_TYPE("av01"))
        return PrStatus_NotSupported;
    PrAv1Config config = {};
    if (image->configType != PR_ISOBMFF_TYPE("av1C") || !prAv1ConfigRead(image->config, &config))
        return PrStatus_InvalidData;
    const PrBlob* data = nullptr;
    const PrStatus status = prHeifImageData(source->heif, index, &data);
    if (status != PrStatus_Ok)
        return status;
    source->blobs.push(data);
    source->frames.push({config.obus, prBlobBytes(data)});
    return PrStatus_Ok;
}

// Reads the case of the file at `path` into `out`.
PrStatus caseRead(const char* path, Case* out) {
    out->name = harnessFileName(path);
    if (!harnessReadFile(&out->bytes, path))
        return PrStatus_Io;
    const PrByteView file = {reinterpret_cast<const uint8_t*>(out->bytes.data), out->bytes.size};
    if (prStringEndsWith(out->name, ".ivf")) {
        const PrByteView unit = ivfFirstFrame(file);
        if (unit.size == 0)
            return PrStatus_InvalidData;
        out->frames.push({{}, unit});
        return PrStatus_Ok;
    }
    out->avif = true;
    const PrBlob* blob = prBlobCopy(file);
    PrStatus status = prHeifCreate(blob, nullptr, &out->heif);
    prBlobRelease(blob);
    if (status != PrStatus_Ok)
        return status;
    const uint32_t primary = prHeifPrimaryImage(out->heif);
    if (primary == kPrHeifImageNone)
        return PrStatus_NotFound;
    const PrHeifImage* image = prHeifImage(out->heif, primary);
    if (image->type != PR_ISOBMFF_TYPE("grid"))
        return addImage(out, primary);
    for (uint32_t i = 0; i < image->inputCount && status == PrStatus_Ok; ++i)
        status = addImage(out, image->inputs[i]);
    return status;
}

// ---------------------------------------------------------------------------------------------------------------------
// Decoders

// lib/av1's decoder. Returns the luma samples of the case's pictures, or zero if a frame fails.
uint64_t praxDecode(PrAv1Decoder* decoder, const Case& source) {
    uint64_t pixels = 0;
    for (const Frame& frame : source.frames) {
        PrAv1Picture picture = {};
        if (prAv1DecoderDecode(decoder, frame.config, frame.unit, 0, &picture) != PrStatus_Ok)
            return 0;
        pixels += uint64_t(picture.extent.x) * picture.extent.y;
    }
    return pixels;
}

Dav1dContext* dav1dOpen() {
    Dav1dSettings settings;
    dav1d_default_settings(&settings);
    settings.n_threads = 1;
    settings.max_frame_delay = 1;
    settings.apply_grain = 1;
    settings.operating_point = 0;
    settings.all_layers = 0;
    Dav1dContext* context = nullptr;
    return dav1d_open(&context, &settings) == 0 ? context : nullptr;
}

void dav1dKeep(const uint8_t*, void*) {}

// Decodes the temporal unit with dav1d and passes the picture that it shows to `take`, before releasing it. Returns
// false if dav1d refuses the unit or shows no picture.
template <typename Take>
bool dav1dDecodeUnit(Dav1dContext* context, PrByteView unit, Take take) {
    Dav1dData data = {};
    if (dav1d_data_wrap(&data, unit.data, unit.size, dav1dKeep, nullptr) != 0)
        return false;
    bool decoded = false;
    for (;;) {
        if (data.sz > 0) {
            const int sent = dav1d_send_data(context, &data);
            if (sent != 0 && sent != DAV1D_ERR(EAGAIN))
                break;
        }
        Dav1dPicture picture = {};
        const int taken = dav1d_get_picture(context, &picture);
        if (taken == 0) {
            take(picture);
            dav1d_picture_unref(&picture);
            decoded = true;
            break;
        }
        if (taken != DAV1D_ERR(EAGAIN) || data.sz == 0)
            break;
    }
    dav1d_data_unref(&data);
    // Each decode starts from a context with nothing pending, as for a new file.
    dav1d_flush(context);
    return decoded;
}

// dav1d. Returns the luma samples of the case's pictures, or zero if a frame fails. dav1d reads the sequence header
// from the unit, which an AVIF image's item data holds as a sync sample does (AV1 Image File Format, 2.1).
uint64_t dav1dDecode(Dav1dContext* context, const Case& source) {
    uint64_t pixels = 0;
    for (const Frame& frame : source.frames) {
        const bool decoded = dav1dDecodeUnit(context, frame.unit, [&](const Dav1dPicture& picture) {
            pixels += uint64_t(picture.p.w) * uint64_t(picture.p.h);
        });
        if (!decoded)
            return 0;
    }
    return pixels;
}

// lib/image's AVIF codec, which decodes the file whole into `pixels` in its own format. Returns the pixels of the
// image, or zero if it fails, and writes its format to `format`.
uint64_t imageDecode(PrImageDecoder* decoder, const Case& source, Array<uint8_t>* pixels, PrImageFormat* format) {
    const PrBlob* blob = prBlobCopy({reinterpret_cast<const uint8_t*>(source.bytes.data), source.bytes.size});
    const PrBlobSource* input = prBlobSourceCreateBlob(blob);
    PrStatus status = prImageDecoderOpen(decoder, input, nullptr);
    prBlobSourceRelease(input);
    prBlobRelease(blob);
    uint64_t count = 0;
    if (status == PrStatus_Ok) {
        const PrImageInfo& info = *prImageDecoderInfo(decoder);
        *format = info.format;
        const size_t stride = size_t(info.extent.x) * prImageFormatSize(&info.format);
        pixels->resize(uint32_t(stride * info.extent.y));
        status = prImageDecoderRead(decoder, 0, PrPixels{pixels->data(), stride, info.extent});
        count = status == PrStatus_Ok ? uint64_t(info.extent.x) * info.extent.y : 0;
    }
    prImageDecoderClose(decoder);
    return count;
}

// libavif, which decodes the file and converts it to R'G'B' of `format`'s alpha and sample size. Returns the pixels of
// the image, or zero if it fails.
uint64_t libavifDecode(const Case& source, const PrImageFormat& format) {
    avifDecoder* decoder = avifDecoderCreate();
    decoder->maxThreads = 1;
    decoder->codecChoice = AVIF_CODEC_CHOICE_DAV1D;
    decoder->requestedSource = AVIF_DECODER_SOURCE_PRIMARY_ITEM;
    avifResult result = avifDecoderSetIOMemory(decoder, reinterpret_cast<const uint8_t*>(source.bytes.data),
        source.bytes.size);
    if (result == AVIF_RESULT_OK)
        result = avifDecoderParse(decoder);
    if (result == AVIF_RESULT_OK)
        result = avifDecoderNextImage(decoder);
    avifRGBImage rgb = {};
    if (result == AVIF_RESULT_OK) {
        avifRGBImageSetDefaults(&rgb, decoder->image);
        rgb.format = format.alpha == PrImageAlpha_None ? AVIF_RGB_FORMAT_RGB : AVIF_RGB_FORMAT_RGBA;
        rgb.depth = format.sample == PrImageSample_U8 ? 8 : 16;
        rgb.chromaUpsampling = AVIF_CHROMA_UPSAMPLING_BILINEAR;
        rgb.avoidLibYUV = AVIF_TRUE;
        rgb.alphaPremultiplied = decoder->image->alphaPremultiplied;
        result = avifRGBImageAllocatePixels(&rgb);
    }
    if (result == AVIF_RESULT_OK)
        result = avifImageYUVToRGB(decoder->image, &rgb);
    const uint64_t count = result == AVIF_RESULT_OK ? uint64_t(rgb.width) * rgb.height : 0;
    avifRGBImageFreePixels(&rgb);
    avifDecoderDestroy(decoder);
    return count;
}

// The decoders of a run, each kept from one decode to the next.
struct Decoders {
    PrAv1Decoder* av1 = nullptr;
    Dav1dContext* dav1d = nullptr;
    PrImageCodec* codec = nullptr;
    PrImageCodecSet* set = nullptr;
    PrImageDecoder* image = nullptr;
    Array<uint8_t> pixels;
    PrImageFormat format = {};
};

void decodersCreate(Decoders* decoders) {
    decoders->av1 = prAv1DecoderCreate(nullptr);
    decoders->dav1d = dav1dOpen();
    decoders->codec = prImageAvifCreate();
    decoders->set = prImageCodecSetCreate(&decoders->codec, 1);
    decoders->image = prImageDecoderCreate(decoders->set);
}

void decodersDestroy(Decoders* decoders) {
    prImageDecoderDestroy(decoders->image);
    prImageCodecSetDestroy(decoders->set);
    dav1d_close(&decoders->dav1d);
    prAv1DecoderDestroy(decoders->av1);
    decoders->pixels.reset();
}

// What an engine decodes: the case's AV1 frames, or the AVIF file whole into R'G'B'.
enum {
    Work_Frames,
    Work_Rgb,
};
typedef uint8_t Work;

// Decodes the case once with `engine` doing `work`, and returns the pixels decoded, or zero if the engine fails or does
// not do the work. A libavif decode converts to the format of lib/image's last decode of the case.
uint64_t decodeOnce(Decoders* decoders, const Case& source, PrStringView engine, Work work) {
    if (work == Work_Frames && engine == "prax")
        return praxDecode(decoders->av1, source);
    if (work == Work_Frames && engine == DAV1D_ENGINE)
        return decoders->dav1d != nullptr ? dav1dDecode(decoders->dav1d, source) : 0;
    if (work == Work_Rgb && engine == "prax" && source.avif)
        return imageDecode(decoders->image, source, &decoders->pixels, &decoders->format);
    if (work == Work_Rgb && engine == LIBAVIF_ENGINE && source.avif)
        return libavifDecode(source, decoders->format);
    return 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// Modes

void writeRow(PrStringView engine, PrStringView name, bool rgb, uint64_t pixels, const HarnessCounters& cost) {
    HarnessCounts counts{};
    harnessCountsAdd(&counts, "time", cost);
    PrTextBuffer row = {};
    prTextBufferAppend(&row, "{\"engine\": ");
    harnessWriteString(&row, engine);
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

// Returns true if `engines`, a list separated by commas, names `engine`.
bool listed(PrStringView engines, PrStringView engine) {
    while (!engines.isEmpty()) {
        const size_t comma = prStringFindByte(engines, ',');
        const size_t end = comma < engines.size ? comma : engines.size;
        if (prStringHead(engines, end) == engine)
            return true;
        engines = prStringFrom(engines, end < engines.size ? end + 1 : end);
    }
    return false;
}

// Measures the case with each engine of `engines`, a list separated by commas, and writes their rows. lib/image's
// decode runs before libavif's, which converts to its format.
void bench(Decoders* decoders, const char* path, PrStringView engines) {
    Case source;
    const PrStatus status = caseRead(path, &source);
    if (status != PrStatus_Ok) {
        fprintf(stderr, "%s: %.*s\n", path, int(prStatusName(status).size), prStatusName(status).data);
        caseReset(&source);
        return;
    }
    const char* order[] = {"prax", DAV1D_ENGINE, LIBAVIF_ENGINE};
    const Work works[] = {Work_Frames, Work_Rgb};
    for (const Work work : works) {
        // libavif converts to lib/image's format, which a decode of the file with lib/image reads.
        if (work == Work_Rgb && source.avif)
            (void)decodeOnce(decoders, source, "prax", Work_Rgb);
        for (const char* engine : order) {
            if (!listed(engines, engine))
                continue;
            const uint64_t pixels = decodeOnce(decoders, source, engine, work);
            if (pixels == 0)
                continue;
            const HarnessCounters cost = harnessMeasure([&] { (void)decodeOnce(decoders, source, engine, work); });
            writeRow(engine, source.name, work == Work_Rgb, pixels, cost);
        }
    }
    caseReset(&source);
}

const char* layoutName(Dav1dPixelLayout layout) {
    switch (layout) {
        case DAV1D_PIXEL_LAYOUT_I400: return "4:0:0";
        case DAV1D_PIXEL_LAYOUT_I420: return "4:2:0";
        case DAV1D_PIXEL_LAYOUT_I422: return "4:2:2";
        case DAV1D_PIXEL_LAYOUT_I444: return "4:4:4";
    }
    return "";
}

// Returns true if a preset of the frame's CDEF has a strength that is not zero.
bool cdefIsOn(const Dav1dFrameHeader& header) {
    for (uint32_t i = 0; i < 1u << header.cdef.n_bits; ++i) {
        if (header.cdef.y_strength[i] != 0 || header.cdef.uv_strength[i] != 0)
            return true;
    }
    return false;
}

// Writes what the case's frames use, from dav1d's reading of the first frame's headers, and the tiles of them all.
void info(Decoders* decoders, const char* path) {
    Case source;
    PrStatus status = caseRead(path, &source);
    PrTextBuffer line = {};
    uint32_t tiles = 0;
    bool first = true;
    for (uint32_t i = 0; i < source.frames.count() && status == PrStatus_Ok; ++i) {
        const bool decoded = dav1dDecodeUnit(decoders->dav1d, source.frames[i].unit, [&](const Dav1dPicture& picture) {
            const Dav1dFrameHeader& header = *picture.frame_hdr;
            tiles += uint32_t(header.tiling.cols) * header.tiling.rows;
            if (!first)
                return;
            first = false;
            const char* const restorations[] = {"none", "switchable", "wiener", "sgrproj"};
            const bool cdef = cdefIsOn(header);
            harnessAppendFormat(&line, ", \"extent\": \"%dx%d\", \"depth\": %d, \"layout\": \"%s\", \"qindex\": %u, "
                "\"cdef\": %s, \"restoration\": \"%s/%s/%s\", \"superres\": %s, \"grain\": %s", picture.p.w,
                picture.p.h, picture.p.bpc, layoutName(picture.p.layout), header.quant.yac, cdef ? "true" : "false",
                restorations[header.restoration.type[0]], restorations[header.restoration.type[1]],
                restorations[header.restoration.type[2]], header.super_res.enabled ? "true" : "false",
                header.film_grain.present ? "true" : "false");
        });
        status = decoded ? PrStatus_Ok : PrStatus_InvalidData;
    }
    PrTextBuffer row = {};
    prTextBufferAppend(&row, "{\"name\": ");
    harnessWriteString(&row, source.name);
    if (status != PrStatus_Ok) {
        prTextBufferAppend(&row, ", \"error\": ");
        harnessWriteString(&row, prStatusName(status));
    } else {
        prTextBufferAppend(&row, prTextBufferView(&line));
        harnessAppendFormat(&row, ", \"frames\": %u, \"tiles\": %u", source.frames.count(), tiles);
    }
    prTextBufferAppend(&row, "}");
    harnessWriteLine(prTextBufferView(&row));
    prTextBufferReset(&row);
    prTextBufferReset(&line);
    caseReset(&source);
}

// Decodes the case with `engine`, its frames for prax and dav1d, and the file whole for libavif and for "prax-rgb",
// lib/image's codec: once, and then over and over if `repeated`.
int decodeCase(Decoders* decoders, PrStringView engine, const char* path, bool repeated) {
    Case source;
    if (caseRead(path, &source) != PrStatus_Ok) {
        caseReset(&source);
        return 1;
    }
    const bool rgb = engine == "prax-rgb" || engine == LIBAVIF_ENGINE;
    const PrStringView decoder = engine == "prax-rgb" ? PrStringView("prax") : engine;
    if (rgb)
        (void)decodeOnce(decoders, source, "prax", Work_Rgb);
    const Work work = rgb ? Work_Rgb : Work_Frames;
    if (decodeOnce(decoders, source, decoder, work) == 0) {
        caseReset(&source);
        return 1;
    }
    if (repeated)
        harnessRepeat([&] { (void)decodeOnce(decoders, source, decoder, work); });
    caseReset(&source);
    return 0;
}

void writeUsage() {
    fprintf(stderr, "usage: av1_bench [--engines NAME,...] <path>...\n"
        "       av1_bench --info <path>...\n"
        "       av1_bench --repeat ENGINE <path>\n"
        "       av1_bench --once ENGINE <path>\n"
        "ENGINE is prax, prax-rgb, " DAV1D_ENGINE " or " LIBAVIF_ENGINE ".\n");
}

} // namespace

int main(int argc, char** argv) {
    Decoders decoders;
    decodersCreate(&decoders);
    int status = 0;
    const PrStringView option = argc >= 2 ? PrStringView(argv[1]) : PrStringView();
    const bool engines = option == "--engines" && argc >= 4;
    if (argc == 4 && (option == "--repeat" || option == "--once")) {
        status = decodeCase(&decoders, argv[2], argv[3], option == "--repeat");
    } else if (argc < 2 || (prStringStartsWith(option, "--") && option != "--info" && !engines)) {
        writeUsage();
        status = option == "--help" ? 0 : 2;
    } else if (option == "--info") {
        for (int i = 2; i < argc; ++i)
            info(&decoders, argv[i]);
    } else {
        PrStringView engineList = "prax," DAV1D_ENGINE "," LIBAVIF_ENGINE;
        int first = 1;
        if (engines) {
            engineList = argv[2];
            first = 3;
        }
        for (int i = first; i < argc; ++i)
            bench(&decoders, argv[i], engineList);
    }
    decodersDestroy(&decoders);
    return status;
}

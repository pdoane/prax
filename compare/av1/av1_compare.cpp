// av1_compare: lib/av1's decoder beside dav1d over the av1 suite's cases (tools/suite/av1/av1_case.h), which the av1
// comparison drives (compare/av1.py).
//
// `av1_compare --list <path>...` writes a line of JSON for each file: {"ids": [the IDs of its cases]}, or {"error": the
// status that reading it failed with}.
//
// `av1_compare <path> <id> [<path> <id>...]` decodes each case with both decoders and writes a line of JSON for each:
//
//   {"status": the name of lib/av1's status, or empty for Ok, "reference": whether dav1d decodes the case, "frame":
//    the frame type that dav1d decodes, "extent": dav1d's extent, "differs": the first way in which the two pictures
//    differ, or empty, "compared": the samples compared, "differ": those that differ, "largest": the largest
//    difference of one, "md5" and "referenceMd5": the MD5 of each decoder's picture, as libaom's tests compute it, or
//    empty if the decoder refuses the case}
//
// `av1_compare --dump <directory> <path> <id>` writes each plane that each decoder decodes for the case to the
// directory as a PGM file, named for the decoder and the plane, as prax.Y.pgm or dav1d.U.pgm, and writes the case's
// line.
//
// dav1d decodes an AVIF image's item data alone, which holds its sequence header as an AV1 sync sample does (AV1 Image
// File Format, 2.1), and every temporal unit of a vector up to the case's, as a player does. It decodes operating point
// 0 on one thread, applies film grain, and outputs every spatial layer, of which the case's picture is the first that
// its unit shows, as lib/av1's is.

#include "pr/array.h"
#include "pr/av1.h"
#include "pr/blob.h"
#include "pr/file.h"
#include "pr/heif.h"
#include "pr/mem.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

#include "dav1d/dav1d.h"
#include "tools/harness/harness.h"
#include "tools/harness/harness_files.h"
#include "tools/suite/av1/av1_case.h"

using namespace av1_case;
using namespace harness;
using namespace pr;

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Pictures

const char* frameTypeName(Dav1dFrameType type) {
    switch (type) {
        case DAV1D_FRAME_TYPE_KEY:
            return "key";
        case DAV1D_FRAME_TYPE_INTER:
            return "inter";
        case DAV1D_FRAME_TYPE_INTRA:
            return "intra";
        case DAV1D_FRAME_TYPE_SWITCH:
            return "switch";
    }
    return "";
}

void pictureFromDav1d(const Dav1dPicture& from, Picture* out, const char** frame) {
    out->extent = {uint32_t(from.p.w), uint32_t(from.p.h)};
    out->bitDepth = uint8_t(from.p.bpc);
    out->monochrome = from.p.layout == DAV1D_PIXEL_LAYOUT_I400;
    // A monochrome sequence's subsampling is 1 by 1 (AV1 6.4.2).
    const bool horizontal = from.p.layout != DAV1D_PIXEL_LAYOUT_I444;
    const bool vertical = from.p.layout == DAV1D_PIXEL_LAYOUT_I420 || from.p.layout == DAV1D_PIXEL_LAYOUT_I400;
    out->subsampling = {horizontal ? 1u : 0u, vertical ? 1u : 0u};
    out->planeCount = out->monochrome ? 1 : 3;
    *frame = from.frame_hdr != nullptr ? frameTypeName(from.frame_hdr->frame_type) : "";
    for (uint32_t p = 0; p < out->planeCount; ++p) {
        const PrUVec2 extent = p == 0 ? out->extent : chromaExtent(out->extent, out->subsampling);
        out->extents[p] = extent;
        out->planes[p].resize(extent.x * extent.y);
        const uint8_t* rows = static_cast<const uint8_t*>(from.data[p]);
        const ptrdiff_t stride = from.stride[p == 0 ? 0 : 1];
        for (uint32_t y = 0; y < extent.y; ++y) {
            const uint8_t* row = rows + ptrdiff_t(y) * stride;
            uint16_t* samples = out->planes[p].data() + size_t(y) * extent.x;
            if (out->bitDepth == 8) {
                for (uint32_t x = 0; x < extent.x; ++x)
                    samples[x] = row[x];
            } else {
                prMemCopy(samples, row, extent.x * sizeof(uint16_t));
            }
        }
    }
}

// How two pictures differ. `differs` describes the first difference, or is empty if there is none. The counts are of
// the samples of the planes, which are compared if the pictures' shapes agree.
struct Comparison {
    PrTextBuffer differs = {};
    uint64_t compared = 0;
    uint64_t differ = 0;
    uint32_t largest = 0;
};

void compare(const Picture& prax, const Picture& reference, Comparison* out) {
    if (prax.extent.x != reference.extent.x || prax.extent.y != reference.extent.y) {
        harnessAppendFormat(&out->differs, "extent %ux%u, dav1d's %ux%u", prax.extent.x, prax.extent.y,
            reference.extent.x, reference.extent.y);
        return;
    }
    if (prax.bitDepth != reference.bitDepth) {
        harnessAppendFormat(&out->differs, "bit depth %u, dav1d's %u", prax.bitDepth, reference.bitDepth);
        return;
    }
    if (prax.monochrome != reference.monochrome || prax.subsampling.x != reference.subsampling.x ||
            prax.subsampling.y != reference.subsampling.y) {
        harnessAppendFormat(&out->differs, "%s subsampling %u,%u, dav1d's %s %u,%u",
            prax.monochrome ? "monochrome" : "color", prax.subsampling.x, prax.subsampling.y,
            reference.monochrome ? "monochrome" : "color", reference.subsampling.x, reference.subsampling.y);
        return;
    }
    for (uint32_t p = 0; p < prax.planeCount; ++p) {
        if (prax.extents[p].x != reference.extents[p].x || prax.extents[p].y != reference.extents[p].y) {
            harnessAppendFormat(&out->differs, "plane %s extent %ux%u, dav1d's %ux%u", kPlaneNames[p],
                prax.extents[p].x, prax.extents[p].y, reference.extents[p].x, reference.extents[p].y);
            return;
        }
    }
    for (uint32_t p = 0; p < prax.planeCount; ++p) {
        const uint32_t width = prax.extents[p].x;
        for (uint32_t i = 0; i < prax.planes[p].count(); ++i) {
            const uint32_t a = prax.planes[p][i];
            const uint32_t b = reference.planes[p][i];
            const uint32_t delta = a > b ? a - b : b - a;
            out->compared += 1;
            if (delta == 0)
                continue;
            if (out->differ == 0)
                harnessAppendFormat(&out->differs, "plane %s at (%u, %u): %u, dav1d's %u", kPlaneNames[p],
                    i % width, i / width, a, b);
            out->differ += 1;
            out->largest = delta > out->largest ? delta : out->largest;
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Decoding

// Decodes the source's units in order with dav1d, and writes the first picture that the last one shows. Returns false
// if dav1d refuses a unit or the last shows no picture.
bool referenceDecode(const Source& source, Picture* out, const char** frame) {
    Dav1dSettings settings;
    dav1d_default_settings(&settings);
    settings.n_threads = 1;
    settings.max_frame_delay = 1;
    settings.apply_grain = 1;
    settings.operating_point = 0;
    settings.all_layers = 1;
    Dav1dContext* context = nullptr;
    if (dav1d_open(&context, &settings) != 0)
        return false;
    bool decoded = false;
    bool failed = false;
    for (uint32_t i = 0; i < source.units.count() && !failed; ++i) {
        const PrByteView unit = source.units[i];
        Dav1dData data = {};
        uint8_t* bytes = dav1d_data_create(&data, unit.size);
        if (bytes == nullptr)
            break;
        prMemCopy(bytes, unit.data, unit.size);
        const bool last = i + 1 == source.units.count();
        // dav1d takes the unit in pieces, and asks for its pictures to be taken before it takes more. Every picture of
        // the unit is taken, so that the next unit's pictures follow.
        while (!failed) {
            if (data.sz > 0) {
                const int sent = dav1d_send_data(context, &data);
                failed = sent != 0 && sent != DAV1D_ERR(EAGAIN);
                if (failed)
                    break;
            }
            Dav1dPicture picture = {};
            const int taken = dav1d_get_picture(context, &picture);
            if (taken == 0) {
                if (last && !decoded) {
                    pictureFromDav1d(picture, out, frame);
                    decoded = true;
                }
                dav1d_picture_unref(&picture);
            } else if (taken != DAV1D_ERR(EAGAIN)) {
                failed = true;
            } else if (data.sz == 0) {
                break;
            }
        }
        dav1d_data_unref(&data);
    }
    dav1d_close(&context);
    return decoded;
}

// Decodes case `id` of the file at `path` with both decoders and writes its line. With a `dump` directory, also writes
// each decoder's planes there.
void run(const char* path, uint32_t id, PrStringView dump) {
    PrTextBuffer line = {};
    Source source;
    const PrStatus read = sourceRead(path, id, &source);
    Picture prax;
    Picture reference;
    const char* frame = "";
    PrStatus status = read;
    bool decoded = false;
    if (read == PrStatus_Ok) {
        status = decode(source, &prax);
        decoded = referenceDecode(source, &reference, &frame);
    }
    Comparison comparison;
    if (status == PrStatus_Ok && decoded)
        compare(prax, reference, &comparison);
    prTextBufferAppend(&line, "{\"status\": ");
    harnessWriteString(&line, status == PrStatus_Ok ? PrStringView("") : prStatusName(status));
    harnessAppendFormat(&line, ", \"reference\": %s, \"frame\": \"%s\", \"extent\": \"%ux%u\", \"differs\": ",
        decoded ? "true" : "false", frame, reference.extent.x, reference.extent.y);
    harnessWriteString(&line, prTextBufferView(&comparison.differs));
    harnessAppendFormat(&line, ", \"compared\": %llu, \"differ\": %llu, \"largest\": %u",
        static_cast<unsigned long long>(comparison.compared), static_cast<unsigned long long>(comparison.differ),
        comparison.largest);
    prTextBufferAppend(&line, ", \"md5\": \"");
    if (status == PrStatus_Ok)
        appendMd5(prax, &line);
    prTextBufferAppend(&line, "\", \"referenceMd5\": \"");
    if (decoded)
        appendMd5(reference, &line);
    prTextBufferAppend(&line, "\"");
    if (dump.size > 0) {
        PrTextBuffer written = {};
        prFileDirectoryCreate(systemFiles(), dump, PrFileDirectoryMode_Shared);
        if (status == PrStatus_Ok)
            dumpPlanes(prax, dump, "prax", &written);
        if (decoded)
            dumpPlanes(reference, dump, "dav1d", &written);
        prTextBufferAppend(&line, ", \"dumped\": [");
        prTextBufferAppend(&line, prTextBufferView(&written));
        prTextBufferAppend(&line, "]");
        prTextBufferReset(&written);
    }
    prTextBufferAppend(&line, "}");
    harnessWriteLine(prTextBufferView(&line));
    prTextBufferReset(&comparison.differs);
    prTextBufferReset(&line);
    sourceReset(&source);
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && PrStringView(argv[1]) == "--list") {
        writeIds(argc - 2, argv + 2);
        return 0;
    }
    if (argc == 5 && PrStringView(argv[1]) == "--dump") {
        run(argv[3], parseId(argv[4]), argv[2]);
        return 0;
    }
    for (int i = 1; i + 1 < argc; i += 2)
        run(argv[i], parseId(argv[i + 1]), "");
    return 0;
}

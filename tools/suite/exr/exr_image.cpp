#include "tools/suite/exr/exr_image.h"

#include "pr/exr.h"
#include "pr/mem.h"
#include "pr/xxh64.h"

#include "tools/harness/harness_codecs.h"

using namespace harness;
using namespace pr;

namespace exr {

namespace {

// Decodes the selected part of the open image into `out`.
PrStatus praxPart(PrExrImage* image, Part* out) {
    const PrExrPartInfo& info = *prExrImagePartInfo(image);
    PrExrHeader header{};
    PrStatus status = prExrImageHeaderRead(image, &header);
    if (status != PrStatus_Ok)
        return status;
    out->displayX = header.displayWindow.xMin;
    out->displayY = header.displayWindow.yMin;
    out->displayWidth = info.extent.x;
    out->displayHeight = info.extent.y;
    out->compression = header.compression;
    Array<uint8_t> samples;
    for (uint32_t index = 0; index < info.levelCount; ++index) {
        PrUVec2 extent = prExrImageLevelExtent(image, index);
        Level level;
        level.x = header.dataWindow.xMin;
        level.y = header.dataWindow.yMin;
        if (index == 0) {
            level.width = uint32_t(int64_t(header.dataWindow.xMax) - header.dataWindow.xMin + 1);
            level.height = uint32_t(int64_t(header.dataWindow.yMax) - header.dataWindow.yMin + 1);
        } else {
            level.width = extent.x;
            level.height = extent.y;
        }
        // The output's first pixel: the display window's at the first level, and the data window's at the rest.
        int64_t originX = index == 0 ? header.displayWindow.xMin : header.dataWindow.xMin;
        int64_t originY = index == 0 ? header.displayWindow.yMin : header.dataWindow.yMin;
        for (uint32_t c = 0; c < info.channelCount; ++c) {
            PrExrChannel channel = prExrImageChannel(image, c);
            Plane plane;
            plane.name = channel.name;
            plane.pixel = channel.sample;
            plane.linear = channel.perceptual;
            plane.xSampling = channel.sampling.x;
            plane.ySampling = channel.sampling.y;
            plane.sampleBytes = channel.sample == PrExrSample_Half ? 2 : 4;
            plane.width = level.width / plane.xSampling;
            plane.height = sampledLines(level.y, level.height, plane.ySampling);
            plane.samples.resize(plane.width * plane.height * plane.sampleBytes);
            prMemZero(plane.samples.data(), plane.samples.count());
            samples.resize(uint32_t(size_t(extent.x) * extent.y * plane.sampleBytes));
            PrPixels pixels{samples.data(), size_t(extent.x) * plane.sampleBytes, extent};
            PrStatus read = prExrImageReadChannels(image, index, &c, 1, channel.sample, pixels);
            if (read != PrStatus_Ok && read != PrStatus_Truncated)
                return read;
            status = read == PrStatus_Truncated ? read : status;
            // The first line with samples, and then each sampled line.
            int64_t firstLine = level.y;
            while (plane.ySampling != 1 && firstLine % int64_t(plane.ySampling) != 0)
                ++firstLine;
            for (uint32_t row = 0; row < plane.height; ++row) {
                int64_t py = firstLine + int64_t(row) * plane.ySampling - originY;
                if (py < 0 || py >= extent.y)
                    continue;
                for (uint32_t column = 0; column < plane.width; ++column) {
                    int64_t px = level.x + int64_t(column) * plane.xSampling - originX;
                    if (px < 0 || px >= extent.x)
                        continue;
                    prMemCopy(plane.samples.data() + (size_t(row) * plane.width + column) * plane.sampleBytes,
                        samples.data() + (size_t(py) * extent.x + size_t(px)) * plane.sampleBytes, plane.sampleBytes);
                }
            }
            level.planes.push(static_cast<Plane&&>(plane));
        }
        out->levels.push(static_cast<Level&&>(level));
    }
    return status;
}

// Adds `value`'s bytes to the hash.
template <typename T>
void add(PrXxh64* hash, T value) {
    prXxh64Update(hash, PrByteView{reinterpret_cast<const uint8_t*>(&value), sizeof(value)});
}

} // namespace

uint32_t sampledLines(int64_t y, int64_t height, int64_t sampling) {
    if (sampling == 1 || height <= 0)
        return uint32_t(height > 0 ? height : 0);
    int64_t last = y + height - 1;
    int64_t high = last >= 0 ? last / sampling : -((-last + sampling - 1) / sampling);
    int64_t low = y >= 0 ? (y + sampling - 1) / sampling : -((-y) / sampling);
    return high >= low ? uint32_t(high - low + 1) : 0;
}

PrStatus praxImage(PrByteView file, Image* out) {
    *out = Image{};
    PrExrImage* image = nullptr;
    PrStatus status = prExrImageCreate(file, harnessCompress(), nullptr, file.size, &image);
    uint32_t parts = image != nullptr ? prExrImagePartCount(image) : 0;
    bool truncated = status == PrStatus_Truncated;
    for (uint32_t part = 0; part < parts; ++part) {
        Part decoded;
        PrStatus selected = prExrImageSelectPart(image, part);
        // A part that lib/exr does not read, such as deep data, is not decoded, and the part before stays selected.
        if (selected == PrStatus_NotSupported) {
            decoded.decoded = false;
            out->parts.push(static_cast<Part&&>(decoded));
            continue;
        }
        status = selected == PrStatus_Ok || selected == PrStatus_Truncated ? praxPart(image, &decoded) : selected;
        truncated = truncated || selected == PrStatus_Truncated;
        if (status != PrStatus_Ok && status != PrStatus_Truncated)
            break;
        out->parts.push(static_cast<Part&&>(decoded));
    }
    prExrImageDestroy(image);
    return status == PrStatus_Ok && truncated ? PrStatus_Truncated : status;
}

PrStatus praxDecode(PrByteView file, Array<uint8_t>* scratch) {
    PrExrImage* image = nullptr;
    PrStatus status = prExrImageCreate(file, harnessCompress(), nullptr, file.size, &image);
    uint32_t parts = status == PrStatus_Ok ? prExrImagePartCount(image) : 0;
    for (uint32_t part = 0; part < parts && status == PrStatus_Ok; ++part) {
        if (part != 0)
            status = prExrImageSelectPart(image, part);
        if (status == PrStatus_NotSupported) {
            status = PrStatus_Ok;
            continue;
        }
        const PrExrPartInfo& info = *prExrImagePartInfo(image);
        uint32_t pixelSize = (info.colors + (info.alpha ? 1 : 0)) * (info.sample == PrExrSample_Half ? 2 : 4);
        for (uint32_t level = 0; level < info.levelCount && status == PrStatus_Ok; ++level) {
            PrUVec2 extent = prExrImageLevelExtent(image, level);
            scratch->resize(uint32_t(size_t(extent.x) * extent.y * pixelSize));
            status = prExrImageRead(image, level, PrPixels{scratch->data(), size_t(extent.x) * pixelSize, extent});
        }
    }
    prExrImageDestroy(image);
    return status;
}

uint64_t digest(const Image& image) {
    PrXxh64 hash = prXxh64Start(0);
    add(&hash, image.parts.count());
    for (const Part& part : image.parts) {
        add(&hash, part.displayX);
        add(&hash, part.displayY);
        add(&hash, part.displayWidth);
        add(&hash, part.displayHeight);
        add(&hash, part.compression);
        add(&hash, part.decoded);
        add(&hash, part.deep);
        add(&hash, part.levels.count());
        for (const Level& level : part.levels) {
            add(&hash, level.x);
            add(&hash, level.y);
            add(&hash, level.width);
            add(&hash, level.height);
            add(&hash, level.planes.count());
            for (const Plane& plane : level.planes) {
                prXxh64Update(&hash, PrByteView{
                    reinterpret_cast<const uint8_t*>(plane.name.data()),
                    plane.name.count() + 1,
                });
                add(&hash, plane.pixel);
                add(&hash, plane.linear);
                add(&hash, plane.width);
                add(&hash, plane.height);
                add(&hash, plane.sampleBytes);
                add(&hash, plane.xSampling);
                add(&hash, plane.ySampling);
                prXxh64Update(&hash, PrByteView{plane.samples.data(), plane.samples.count()});
            }
        }
    }
    return prXxh64Digest(&hash);
}

} // namespace exr

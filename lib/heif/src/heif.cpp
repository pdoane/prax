// The High Efficiency Image File Format (ISO/IEC 23008-12), and MIAF's profile of it (ISO/IEC 23000-22).

#include "pr/heif.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/span.h"

namespace pr_impl {

namespace {

constexpr uint32_t fourCc(const char (&code)[5]) {
    return PR_ISOBMFF_TYPE(code);
}

// The URNs of the auxiliary images of alpha and depth (ISO/IEC 23008-12 6.5.8, and ISO/IEC 23002-7).
constexpr PrStringView kAlphaUrns[] = {"urn:mpeg:mpegB:cicp:systems:auxiliary:alpha", "urn:mpeg:hevc:2015:auxid:1"};
constexpr PrStringView kDepthUrns[] = {"urn:mpeg:mpegB:cicp:systems:auxiliary:depth", "urn:mpeg:hevc:2015:auxid:2"};

// The brands of a file of HEIF's structure, and those of the codecs' profiles that imply it.
constexpr uint32_t kBrands[] = {
    fourCc("mif1"), fourCc("mif2"), fourCc("msf1"), fourCc("heic"), fourCc("heix"), fourCc("heim"), fourCc("heis"),
    fourCc("hevc"), fourCc("hevx"), fourCc("avif"), fourCc("avis"), fourCc("avio"),
};

// The configuration property of each codec's item type.
struct HeifCodecConfig {
    uint32_t itemType;
    uint32_t configType;
};

constexpr HeifCodecConfig kConfigs[] = {
    {fourCc("av01"), fourCc("av1C")},
    {fourCc("hvc1"), fourCc("hvcC")},
    {fourCc("hev1"), fourCc("hvcC")},
    {fourCc("avc1"), fourCc("avcC")},
    {fourCc("vvc1"), fourCc("vvcC")},
    {fourCc("jpeg"), fourCc("jpgC")},
};

// Reads big-endian fields from a span, and remembers whether any read ran past its end.
struct Reader {
    const uint8_t* data;
    size_t size;
    size_t at;
    bool ok;

    bool has(size_t count) {
        ok = ok && count <= size - at;
        return ok;
    }
    uint8_t read8() { return has(1) ? data[at++] : 0; }
    uint16_t read16() {
        if (!has(2))
            return 0;
        uint16_t value = prMemReadBeU16(data + at);
        at += 2;
        return value;
    }
    uint32_t read32() {
        if (!has(4))
            return 0;
        uint32_t value = prMemReadBeU32(data + at);
        at += 4;
        return value;
    }
    PrByteView rest() const { return ok ? PrByteView{data + at, size - at} : PrByteView{}; }
};

Reader readerOf(PrByteView bytes) {
    return Reader{.data = bytes.data, .size = bytes.size, .at = 0, .ok = bytes.data != nullptr};
}

// What the HEIF keeps of an image besides its PrHeifImage: its item, the ranges of its lists until the lists stop
// growing, and the layout of a derived image.
struct HeifImageRecord {
    uint32_t item;                  // the index of its item in the meta
    uint32_t essentialsAt;
    uint32_t thumbnailsAt;
    uint32_t inputsAt;
    uint32_t offsetsAt;
    PrStatus layout;                // the status of the layout of a grid or an overlay, or NotSupported for neither
    PrHeifGrid grid;
    PrHeifOverlay overlay;
};

struct Heif {
    const PrBlob* file;
    PrIsobmffFileType fileType;     // its views are of the file
    PrIsobmffMeta* PR_NULLABLE meta;
    PrIsobmffMovie* PR_NULLABLE movie;
    RawArray<PrHeifImage> images;
    RawArray<HeifImageRecord> records;      // by image
    RawArray<uint32_t> imageOfItem;         // by item: the index of its image, or kPrHeifImageNone
    RawArray<uint32_t> essentials;          // the images' essential property types
    RawArray<uint32_t> related;             // the images' thumbnails and inputs, as indices of the images
    RawArray<PrIVec2> offsets;              // the overlays' offsets
    uint32_t primary;
};

// Returns true if the file type has a brand of HEIF's structure among its brands.
bool hasHeifBrand(const PrIsobmffFileType& fileType) {
    for (uint32_t brand : kBrands) {
        if (prIsobmffFileTypeHasBrand(&fileType, brand))
            return true;
    }
    return false;
}

// Returns true if the item type names an item that is not an image: metadata, or a URI.
bool isMetadata(uint32_t type) {
    return type == fourCc("Exif") || type == fourCc("mime") || type == fourCc("uri ");
}

uint32_t configTypeOf(uint32_t itemType) {
    for (const HeifCodecConfig& config : kConfigs) {
        if (config.itemType == itemType)
            return config.configType;
    }
    return 0;
}

bool isOneOf(PrStringView text, Span<const PrStringView> options) {
    for (PrStringView option : options) {
        if (text == option)
            return true;
    }
    return false;
}

uint32_t imageOf(const Heif& heif, uint32_t id) {
    uint32_t item = prIsobmffMetaFindItem(heif.meta, id);
    return item == kPrIsobmffItemMissing ? kPrHeifImageNone : heif.imageOfItem.data[item];
}

// Reads a colr property into `color`: code points, or an ICC profile (ISO/IEC 23008-12, 6.5.5).
void readColor(PrByteView payload, PrHeifColor* color) {
    Reader r = readerOf(payload);
    uint32_t type = r.read32();
    if (type == fourCc("nclx")) {
        uint16_t primaries = r.read16();
        uint16_t transfer = r.read16();
        uint16_t matrix = r.read16();
        uint8_t range = r.read8();
        if (r.ok) {
            color->hasCodePoints = true;
            color->primaries = primaries;
            color->transfer = transfer;
            color->matrix = matrix;
            color->fullRange = (range & 0x80) != 0;
        }
    } else if ((type == fourCc("prof") || type == fourCc("rICC")) && r.ok) {
        color->profile = r.rest();
    }
}

// Computes the edge of a clean aperture on one axis, where `spare` is how much shorter the aperture is than the image,
// and its center is offset from the image's by `offsetN` / `offsetD`, which is positive. The edge is at spare / 2 +
// offsetN / offsetD, or (spare * offsetD + 2 * offsetN) / (2 * offsetD), which is whole only if offsetD divides 2 *
// offsetN, and then only if spare + 2 * offsetN / offsetD is even, which 64 bits hold. Returns false for an edge that
// is not whole.
bool apertureEdge(int64_t spare, int64_t offsetN, int64_t offsetD, int64_t* out) {
    if (2 * offsetN % offsetD != 0)
        return false;
    const int64_t twice = spare + 2 * offsetN / offsetD;
    if (twice % 2 != 0)
        return false;
    *out = twice / 2;
    return true;
}

// Computes the clean aperture of an image of `extent` that a clap property gives (ISO/IEC 14496-12, 12.1.4, as ISO/IEC
// 23000-22 7.3.6.7 constrains it): a rectangle of whole pixels within the image. Returns false for one that is not.
bool readCrop(PrByteView payload, PrUVec2 extent, PrHeifTransform* out) {
    Reader r = readerOf(payload);
    int64_t fields[8];
    for (uint32_t i = 0; i < 8; ++i)
        fields[i] = i == 4 || i == 6 ? int64_t(int32_t(r.read32())) : int64_t(r.read32());
    if (!r.ok || fields[1] <= 0 || fields[3] <= 0 || fields[5] <= 0 || fields[7] <= 0)
        return false;
    // The aperture is centered at its offset from the center of the image, so its left edge is at (width -
    // apertureWidth) / 2 + offset, which must be whole, as must its extent.
    if (fields[0] % fields[1] != 0 || fields[2] % fields[3] != 0)
        return false;
    int64_t width = fields[0] / fields[1];
    int64_t height = fields[2] / fields[3];
    if (width <= 0 || height <= 0 || width > extent.x || height > extent.y)
        return false;
    int64_t left = 0;
    int64_t top = 0;
    if (!apertureEdge(int64_t(extent.x) - width, fields[4], fields[5], &left) ||
            !apertureEdge(int64_t(extent.y) - height, fields[6], fields[7], &top))
        return false;
    // The origin is a signed coordinate.
    if (left < 0 || top < 0 || left + width > extent.x || top + height > extent.y || left > INT32_MAX || top > INT32_MAX)
        return false;
    *out = PrHeifTransform{
        .kind = PrHeifTransformKind_Crop,
        .cropOrigin = PrIVec2{int32_t(left), int32_t(top)},
        .cropExtent = PrUVec2{uint32_t(width), uint32_t(height)},
    };
    return true;
}

// Reads the properties of image `index` from its associations, in order.
void readProperties(Heif& heif, uint32_t index) {
    PrHeifImage& image = heif.images.data[index];
    const PrIsobmffItem& item = *prIsobmffMetaItem(heif.meta, heif.records.data[index].item);
    uint32_t configType = configTypeOf(item.type);
    // The extent that the next transform applies to, once the ispe property gives it.
    PrUVec2 current{};
    heif.records.data[index].essentialsAt = heif.essentials.count;
    for (uint32_t i = 0; i < item.associationCount; ++i) {
        const PrIsobmffAssociation& association = item.associations[i];
        PrIsobmffBox property = prIsobmffMetaProperty(heif.meta, association.property);
        PrIsobmffFullBox full{};
        bool isFull = prIsobmffFullBoxRead(property.payload, &full);
        Reader r = readerOf(full.fields);
        bool understood = true;
        switch (property.type) {
            case fourCc("ispe"): {
                uint32_t width = r.read32();
                uint32_t height = r.read32();
                if (isFull && r.ok && image.extent.x == 0) {
                    image.extent = PrUVec2{width, height};
                    current = image.extent;
                }
                break;
            }
            case fourCc("pixi"): {
                uint32_t count = r.read8();
                uint8_t depth = 0;
                for (uint32_t c = 0; c < count; ++c) {
                    uint8_t bits = r.read8();
                    depth = bits > depth ? bits : depth;
                }
                if (isFull && r.ok) {
                    image.channelCount = count;
                    image.bitDepth = depth;
                }
                break;
            }
            case fourCc("colr"):
                readColor(property.payload, &image.color);
                break;
            case fourCc("clli"): {
                Reader levels = readerOf(property.payload);
                image.lightLevel = PrHeifLightLevel{.maxContent = levels.read16(), .maxFrameAverage = levels.read16()};
                image.hasLightLevel = levels.ok;
                break;
            }
            case fourCc("mdcv"): {
                // The primaries are in the order of Rec. ITU-T H.265's SEI message: green, blue, then red.
                Reader display = readerOf(property.payload);
                PrHeifMasteringDisplay volume{};
                const uint32_t order[] = {1, 2, 0};
                for (uint32_t c : order) {
                    uint32_t x = display.read16();
                    volume.primaries[c] = PrUVec2{x, display.read16()};
                }
                uint32_t x = display.read16();
                volume.white = PrUVec2{x, display.read16()};
                volume.maxLuminance = display.read32();
                volume.minLuminance = display.read32();
                image.masteringDisplay = volume;
                image.hasMasteringDisplay = display.ok;
                break;
            }
            case fourCc("irot"): {
                Reader angle = readerOf(property.payload);
                uint8_t turns = angle.read8() & 3;
                understood = angle.ok && image.transformCount < kPrHeifImageMaxTransforms;
                if (understood && turns != 0) {
                    image.transforms[image.transformCount++] = PrHeifTransform{
                        .kind = PrHeifTransformKind_Rotate,
                        .quarterTurns = turns,
                    };
                    if (turns % 2 != 0)
                        current = PrUVec2{current.y, current.x};
                }
                break;
            }
            case fourCc("imir"): {
                Reader axis = readerOf(property.payload);
                bool horizontal = (axis.read8() & 1) != 0;
                understood = axis.ok && image.transformCount < kPrHeifImageMaxTransforms;
                if (understood) {
                    image.transforms[image.transformCount++] = PrHeifTransform{
                        .kind = PrHeifTransformKind_Mirror,
                        .horizontalAxis = horizontal,
                    };
                }
                break;
            }
            case fourCc("clap"): {
                PrHeifTransform crop{};
                understood = current.x != 0 && image.transformCount < kPrHeifImageMaxTransforms &&
                    readCrop(property.payload, current, &crop);
                if (understood) {
                    image.transforms[image.transformCount++] = crop;
                    current = crop.cropExtent;
                }
                break;
            }
            case fourCc("auxC"): {
                // The type is a URN, which ends at a NUL byte, before the subtype.
                if (!isFull)
                    break;
                size_t end = 0;
                while (end < full.fields.size && full.fields.data[end] != 0)
                    ++end;
                PrStringView type{reinterpret_cast<const char*>(full.fields.data), end};
                if (isOneOf(type, kAlphaUrns))
                    image.auxiliary = PrHeifAuxiliary_Alpha;
                else if (isOneOf(type, kDepthUrns))
                    image.auxiliary = PrHeifAuxiliary_Depth;
                else
                    image.auxiliary = PrHeifAuxiliary_Other;
                break;
            }
            default:
                if (property.type == configType && configType != 0 && image.configType == 0) {
                    image.configType = configType;
                    image.config = property.payload;
                } else {
                    understood = false;
                }
                break;
        }
        if (!understood && association.essential)
            heif.essentials.push(property.type);
    }
    image.essentialCount = heif.essentials.count - heif.records.data[index].essentialsAt;
}

// Reads the layout of grid image `index` from its data (ISO/IEC 23008-12, 6.6.2.3.2).
PrStatus readGrid(Heif& heif, uint32_t index, PrByteView data) {
    HeifImageRecord& record = heif.records.data[index];
    const PrHeifImage& image = heif.images.data[index];
    Reader r = readerOf(data);
    uint8_t version = r.read8();
    uint8_t flags = r.read8();
    uint32_t rows = uint32_t(r.read8()) + 1;
    uint32_t columns = uint32_t(r.read8()) + 1;
    bool wide = (flags & 1) != 0;
    uint32_t width = wide ? r.read32() : r.read16();
    uint32_t height = wide ? r.read32() : r.read16();
    if (!r.ok || version != 0 || width == 0 || height == 0)
        return PrStatus_InvalidData;
    if (image.inputCount != rows * columns)
        return PrStatus_InvalidData;
    record.grid = PrHeifGrid{.rows = rows, .columns = columns, .extent = PrUVec2{width, height}};
    return PrStatus_Ok;
}

// Reads the layout of overlay image `index` from its data (ISO/IEC 23008-12, 6.6.2.2.2).
PrStatus readOverlay(Heif& heif, uint32_t index, PrByteView data) {
    HeifImageRecord& record = heif.records.data[index];
    const PrHeifImage& image = heif.images.data[index];
    Reader r = readerOf(data);
    uint8_t version = r.read8();
    uint8_t flags = r.read8();
    bool wide = (flags & 1) != 0;
    PrHeifOverlay overlay{};
    for (uint16_t& channel : overlay.fill)
        channel = r.read16();
    overlay.extent.x = wide ? r.read32() : r.read16();
    overlay.extent.y = wide ? r.read32() : r.read16();
    record.offsetsAt = heif.offsets.count;
    for (uint32_t i = 0; i < image.inputCount && r.ok; ++i) {
        int32_t x = wide ? int32_t(r.read32()) : int16_t(r.read16());
        int32_t y = wide ? int32_t(r.read32()) : int16_t(r.read16());
        heif.offsets.push(PrIVec2{x, y});
    }
    if (!r.ok || version != 0 || overlay.extent.x == 0 || overlay.extent.y == 0) {
        heif.offsets.resize(record.offsetsAt);
        return PrStatus_InvalidData;
    }
    overlay.inputCount = image.inputCount;
    record.overlay = overlay;
    return PrStatus_Ok;
}

// Returns true if no image is among the inputs that it is derived from, directly or through other derived images. The
// inputs are those that record.inputsAt and image.inputCount give.
bool inputsAreAcyclic(const Heif& heif) {
    // A depth-first walk, which marks each image as it enters it and as it leaves it. An input that is entered and not
    // left closes a cycle.
    enum : uint8_t { Unvisited, Entered, Left };
    struct Frame {
        uint32_t image;
        uint32_t next;              // the next of its inputs to walk
    };
    const uint32_t count = heif.images.count;
    RawArray<uint8_t> marks{};
    marks.resizeZeroed(count);
    RawArray<Frame> stack{};
    bool acyclic = true;
    for (uint32_t root = 0; root < count && acyclic; ++root) {
        if (marks.data[root] != Unvisited)
            continue;
        marks.data[root] = Entered;
        stack.push(Frame{.image = root, .next = 0});
        while (stack.count != 0 && acyclic) {
            Frame& frame = stack.data[stack.count - 1];
            const PrHeifImage& image = heif.images.data[frame.image];
            if (frame.next == image.inputCount) {
                marks.data[frame.image] = Left;
                --stack.count;
                continue;
            }
            uint32_t input = heif.related.data[heif.records.data[frame.image].inputsAt + frame.next++];
            if (marks.data[input] == Entered)
                acyclic = false;
            else if (marks.data[input] == Unvisited) {
                marks.data[input] = Entered;
                stack.push(Frame{.image = input, .next = 0});
            }
        }
    }
    marks.reset();
    stack.reset();
    return acyclic;
}

// The bytes that a HEIF holds: its own, and its meta's and its movie's.
uint64_t heifWorkingBytes(const Heif& heif) {
    uint64_t bytes = sizeof(Heif) + heif.images.capacityBytes() + heif.records.capacityBytes() +
        heif.imageOfItem.capacityBytes() + heif.essentials.capacityBytes() + heif.related.capacityBytes() +
        heif.offsets.capacityBytes();
    if (heif.meta != nullptr)
        bytes += prIsobmffMetaWorkingBytes(heif.meta);
    if (heif.movie != nullptr)
        bytes += prIsobmffMovieWorkingBytes(heif.movie);
    return bytes;
}

// Returns the limits of a box of the HEIF that it reads next: what `limits` leave of what it holds so far.
PrIsobmffLimits remainingLimits(const Heif& heif, const PrHeifLimits& limits) {
    const uint64_t held = heifWorkingBytes(heif);
    return PrIsobmffLimits{.workingBytes = held < limits.workingBytes ? limits.workingBytes - held : 0};
}

// Reads the images of the meta's items, their properties, and the references between them, within `limits`. The images'
// lists are no longer than the meta's, and the limits bound them once they are read.
PrStatus readImages(Heif& heif, const PrHeifLimits& limits) {
    const PrIsobmffMeta* meta = heif.meta;
    if (prIsobmffMetaHandler(meta) != fourCc("pict"))
        return PrStatus_InvalidData;
    uint32_t itemCount = prIsobmffMetaItemCount(meta);
    const uint64_t imageBytes =
        uint64_t(itemCount) * (sizeof(PrHeifImage) + sizeof(HeifImageRecord) + sizeof(uint32_t));
    if (imageBytes > remainingLimits(heif, limits).workingBytes)
        return PrStatus_Limit;
    heif.imageOfItem.resize(itemCount);
    for (uint32_t i = 0; i < itemCount; ++i) {
        const PrIsobmffItem& item = *prIsobmffMetaItem(meta, i);
        heif.imageOfItem.data[i] = kPrHeifImageNone;
        if (isMetadata(item.type))
            continue;
        heif.imageOfItem.data[i] = heif.images.count;
        heif.images.push(PrHeifImage{
            .item = item.id,
            .type = item.type,
            .hidden = item.hidden,
            .master = kPrHeifImageNone,
            .alpha = kPrHeifImageNone,
            .depth = kPrHeifImageNone,
        });
        heif.records.push(HeifImageRecord{.item = i, .layout = PrStatus_NotSupported});
    }
    for (uint32_t i = 0; i < heif.images.count; ++i)
        readProperties(heif, i);

    // An auxiliary image refers to the image that it is auxiliary to, and an image whose color is premultiplied refers
    // to its alpha (ISO/IEC 23008-12, 6.6.1 and 6.4.6).
    uint32_t referenceCount = prIsobmffMetaReferenceCount(meta);
    for (uint32_t r = 0; r < referenceCount; ++r) {
        const PrIsobmffReference& reference = *prIsobmffMetaReference(meta, r);
        uint32_t from = imageOf(heif, reference.from);
        if (from == kPrHeifImageNone || reference.toCount == 0)
            continue;
        uint32_t to = imageOf(heif, reference.to[0]);
        if (to == kPrHeifImageNone)
            continue;
        PrHeifImage& source = heif.images.data[from];
        if (reference.type == fourCc("auxl")) {
            source.master = to;
            PrHeifImage& master = heif.images.data[to];
            if (source.auxiliary == PrHeifAuxiliary_Alpha && master.alpha == kPrHeifImageNone)
                master.alpha = from;
            if (source.auxiliary == PrHeifAuxiliary_Depth && master.depth == kPrHeifImageNone)
                master.depth = from;
        }
    }
    for (uint32_t r = 0; r < referenceCount; ++r) {
        const PrIsobmffReference& reference = *prIsobmffMetaReference(meta, r);
        uint32_t from = imageOf(heif, reference.from);
        if (reference.type == fourCc("prem") && from != kPrHeifImageNone && reference.toCount != 0 &&
                imageOf(heif, reference.to[0]) == heif.images.data[from].alpha)
            heif.images.data[from].premultiplied = true;
    }

    // The thumbnails of each image, in the order of the references that name it, which a counting sort over the
    // references gathers in linear time: one pass counts each image's, and a second places them.
    RawArray<uint32_t> starts{};
    starts.resizeZeroed(heif.images.count + 1);
    for (uint32_t pass = 0; pass < 2; ++pass) {
        for (uint32_t r = 0; r < referenceCount; ++r) {
            const PrIsobmffReference& reference = *prIsobmffMetaReference(meta, r);
            uint32_t from = imageOf(heif, reference.from);
            if (reference.type != fourCc("thmb") || from == kPrHeifImageNone)
                continue;
            for (uint32_t k = 0; k < reference.toCount; ++k) {
                uint32_t to = imageOf(heif, reference.to[k]);
                if (to == kPrHeifImageNone)
                    continue;
                if (pass == 0)
                    ++starts.data[to + 1];
                else
                    heif.related.data[starts.data[to]++] = from;
            }
        }
        if (pass == 0) {
            for (uint32_t i = 0; i < heif.images.count; ++i) {
                starts.data[i + 1] += starts.data[i];
                heif.records.data[i].thumbnailsAt = starts.data[i];
                heif.images.data[i].thumbnailCount = starts.data[i + 1] - starts.data[i];
            }
            heif.related.resize(starts.data[heif.images.count]);
        }
    }
    starts.reset();

    // The inputs of each image, after every image's thumbnails.
    for (uint32_t i = 0; i < heif.images.count; ++i) {
        HeifImageRecord& record = heif.records.data[i];
        PrHeifImage& image = heif.images.data[i];
        record.inputsAt = heif.related.count;
        PrIsobmffReference inputs{};
        if (prIsobmffMetaFindReference(meta, fourCc("dimg"), image.item, &inputs)) {
            for (uint32_t k = 0; k < inputs.toCount; ++k) {
                uint32_t input = imageOf(heif, inputs.to[k]);
                if (input == kPrHeifImageNone)
                    return PrStatus_InvalidData;
                heif.related.push(input);
            }
        }
        image.inputCount = heif.related.count - record.inputsAt;
    }
    // An image is derived from images that are not derived from it (ISO/IEC 23008-12, 6.6.1).
    if (!inputsAreAcyclic(heif))
        return PrStatus_InvalidData;

    // The layouts of the derived images, which their data give.
    for (uint32_t i = 0; i < heif.images.count; ++i) {
        uint32_t type = heif.images.data[i].type;
        if (type != fourCc("grid") && type != fourCc("iovl"))
            continue;
        const PrBlob* data = nullptr;
        PrStatus status = prIsobmffMetaItemBlob(meta, heif.records.data[i].item, heif.file, &data);
        if (status == PrStatus_Ok && type == fourCc("grid"))
            status = readGrid(heif, i, prBlobBytes(data));
        else if (status == PrStatus_Ok)
            status = readOverlay(heif, i, prBlobBytes(data));
        prBlobRelease(data);
        heif.records.data[i].layout = status;
    }

    // The lists point into the arrays, which no longer grow.
    for (uint32_t i = 0; i < heif.images.count; ++i) {
        HeifImageRecord& record = heif.records.data[i];
        PrHeifImage& image = heif.images.data[i];
        image.essentials = image.essentialCount != 0 ? heif.essentials.data + record.essentialsAt : nullptr;
        image.thumbnails = image.thumbnailCount != 0 ? heif.related.data + record.thumbnailsAt : nullptr;
        image.inputs = image.inputCount != 0 ? heif.related.data + record.inputsAt : nullptr;
        if (record.layout == PrStatus_Ok && image.type == fourCc("iovl"))
            record.overlay.offsets = record.overlay.inputCount != 0 ? heif.offsets.data + record.offsetsAt : nullptr;
    }
    uint32_t primary = prIsobmffMetaPrimaryItem(meta);
    heif.primary = primary != 0 ? imageOf(heif, primary) : kPrHeifImageNone;
    return heifWorkingBytes(heif) > limits.workingBytes ? PrStatus_Limit : PrStatus_Ok;
}

// Returns a blob of `payload`, a view of the file's bytes.
const PrBlob* sliceOf(const Heif& heif, PrByteView payload) {
    PrByteView file = prBlobBytes(heif.file);
    return prBlobSlice(heif.file, uint64_t(payload.data - file.data), payload.size);
}

// Reads the file's top-level boxes: its file type, and its meta and movie boxes, which must be whole.
PrStatus heifRead(Heif& heif, const PrHeifLimits& limits) {
    PrByteView bytes = prBlobBytes(heif.file);
    size_t at = 0;
    bool typed = false;
    bool truncated = false;
    while (at < bytes.size) {
        PrByteView rest{bytes.data + at, bytes.size - at};
        PrIsobmffBoxHeader header{};
        PrStatus status = prIsobmffBoxHeaderRead(rest, &header);
        if (status == PrStatus_Truncated) {
            truncated = true;
            break;
        }
        if (status != PrStatus_Ok)
            return typed ? PrStatus_InvalidData : PrStatus_NotSupported;
        uint64_t size = header.size != 0 ? header.size : rest.size;
        // The file type box comes first (ISO/IEC 23008-12, 10.2.1).
        if (!typed && header.type != fourCc("ftyp"))
            return PrStatus_NotSupported;
        bool wanted = header.type == fourCc("ftyp") || header.type == fourCc("meta") || header.type == fourCc("moov");
        if (size > rest.size) {
            // A box of data that is still arriving ends the walk, and one that describes the images truncates it.
            truncated = true;
            if (wanted)
                return PrStatus_Truncated;
            break;
        }
        PrByteView payload{rest.data + header.headerBytes, size_t(size) - header.headerBytes};
        if (header.type == fourCc("ftyp") && !typed) {
            if (!prIsobmffFileTypeRead(payload, &heif.fileType))
                return PrStatus_InvalidData;
            if (!hasHeifBrand(heif.fileType))
                return PrStatus_NotSupported;
            typed = true;
        } else if (header.type == fourCc("meta") && heif.meta == nullptr) {
            const PrBlob* slice = sliceOf(heif, payload);
            const PrIsobmffLimits bounds = remainingLimits(heif, limits);
            status = prIsobmffMetaCreate(slice, &bounds, &heif.meta);
            prBlobRelease(slice);
            if (status != PrStatus_Ok)
                return status;
        } else if (header.type == fourCc("moov") && heif.movie == nullptr) {
            const PrBlob* slice = sliceOf(heif, payload);
            const PrIsobmffLimits bounds = remainingLimits(heif, limits);
            status = prIsobmffMovieCreate(slice, &bounds, &heif.movie);
            prBlobRelease(slice);
            if (status != PrStatus_Ok)
                return status;
        }
        at += size_t(size);
    }
    if (!typed)
        return truncated || bytes.size == 0 ? PrStatus_Truncated : PrStatus_NotSupported;
    if (heif.meta == nullptr && heif.movie == nullptr)
        return truncated ? PrStatus_Truncated : PrStatus_InvalidData;
    heif.primary = kPrHeifImageNone;
    return heif.meta != nullptr ? readImages(heif, limits) : PrStatus_Ok;
}

void heifReset(Heif& heif) {
    prIsobmffMetaDestroy(heif.meta);
    prIsobmffMovieDestroy(heif.movie);
    prBlobRelease(heif.file);
    heif.images.reset();
    heif.records.reset();
    heif.imageOfItem.reset();
    heif.essentials.reset();
    heif.related.reset();
    heif.offsets.reset();
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrHeif : Heif {};

PrHeifLimits prHeifLimitsDefault(void) {
    return PrHeifLimits{.workingBytes = prIsobmffLimitsDefault().workingBytes};
}

uint64_t prHeifSignatureBytes(PrByteView bytes) {
    // A file type box is at least its header and its major brand and minor version.
    constexpr uint64_t kSmallest = 16;
    PrIsobmffBoxHeader header{};
    const PrStatus status = prIsobmffBoxHeaderRead(bytes, &header);
    if (status == PrStatus_Truncated)
        return kSmallest;
    if (status != PrStatus_Ok || header.type != fourCc("ftyp"))
        return bytes.size;
    return header.size != 0 ? header.size : UINT64_MAX;
}

bool prHeifHasSignature(PrByteView bytes, PrIsobmffFileType* PR_NULLABLE fileType) {
    PrIsobmffBoxReader boxes = prIsobmffBoxReaderCreate(bytes);
    PrIsobmffBox box{};
    PrIsobmffFileType read{};
    if (!prIsobmffBoxReaderNext(&boxes, &box) || box.type != fourCc("ftyp") || !prIsobmffFileTypeRead(box.payload, &read) ||
            !hasHeifBrand(read))
        return false;
    if (fileType != nullptr)
        *fileType = read;
    return true;
}

PrStatus prHeifCreate(const PrBlob* file, const PrHeifLimits* PR_NULLABLE limits, PrHeif* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrHeif* heif = allocZeroed<PrHeif>();
    prBlobRetain(file);
    heif->file = file;
    PrStatus status = heifRead(*heif, limits != nullptr ? *limits : prHeifLimitsDefault());
    if (status != PrStatus_Ok) {
        prHeifDestroy(heif);
        return status;
    }
    *out = heif;
    return PrStatus_Ok;
}

void prHeifDestroy(PrHeif* PR_NULLABLE heif) {
    if (heif == nullptr)
        return;
    heifReset(*heif);
    prMemoryFree(heif);
}

uint64_t prHeifWorkingBytes(const PrHeif* heif) {
    return heifWorkingBytes(*heif);
}

const PrIsobmffFileType* prHeifFileType(const PrHeif* heif) {
    return &heif->fileType;
}

const PrIsobmffMeta* PR_NULLABLE prHeifMeta(const PrHeif* heif) {
    return heif->meta;
}

uint32_t prHeifImageCount(const PrHeif* heif) {
    return heif->images.count;
}

const PrHeifImage* prHeifImage(const PrHeif* heif, uint32_t index) {
    PR_ASSERT(index < heif->images.count);
    return &heif->images.data[index];
}

uint32_t prHeifPrimaryImage(const PrHeif* heif) {
    return heif->primary;
}

PrStatus prHeifImageData(const PrHeif* heif, uint32_t index, const PrBlob* PR_NULLABLE* PR_NONNULL out) {
    PR_ASSERT(index < heif->images.count);
    return prIsobmffMetaItemBlob(heif->meta, heif->records.data[index].item, heif->file, out);
}

PrStatus prHeifGrid(const PrHeif* heif, uint32_t index, PrHeifGrid* out) {
    PR_ASSERT(index < heif->images.count);
    const HeifImageRecord& record = heif->records.data[index];
    *out = PrHeifGrid{};
    if (heif->images.data[index].type != fourCc("grid"))
        return PrStatus_NotSupported;
    if (record.layout == PrStatus_Ok)
        *out = record.grid;
    return record.layout;
}

PrStatus prHeifOverlay(const PrHeif* heif, uint32_t index, PrHeifOverlay* out) {
    PR_ASSERT(index < heif->images.count);
    const HeifImageRecord& record = heif->records.data[index];
    *out = PrHeifOverlay{};
    if (heif->images.data[index].type != fourCc("iovl"))
        return PrStatus_NotSupported;
    if (record.layout == PrStatus_Ok)
        *out = record.overlay;
    return record.layout;
}

PrStatus prHeifImageMetadata(const PrHeif* heif, uint32_t index, PrHeifMetadata kind,
        const PrBlob* PR_NULLABLE* PR_NONNULL out) {
    PR_ASSERT(index < heif->images.count);
    *out = nullptr;
    const PrIsobmffMeta* meta = heif->meta;
    uint32_t id = heif->images.data[index].item;
    // A metadata item describes the images that its cdsc reference names (ISO/IEC 23008-12, 6.4.2).
    for (uint32_t r = 0; r < prIsobmffMetaReferenceCount(meta); ++r) {
        const PrIsobmffReference& reference = *prIsobmffMetaReference(meta, r);
        if (reference.type != fourCc("cdsc"))
            continue;
        bool describes = false;
        for (uint32_t k = 0; k < reference.toCount; ++k)
            describes = describes || reference.to[k] == id;
        uint32_t item = prIsobmffMetaFindItem(meta, reference.from);
        if (!describes || item == kPrIsobmffItemMissing)
            continue;
        const PrIsobmffItem& described = *prIsobmffMetaItem(meta, item);
        bool exif = kind == PrHeifMetadata_Exif && described.type == fourCc("Exif");
        bool xmp = kind == PrHeifMetadata_Xmp && described.type == fourCc("mime") &&
            described.contentType == "application/rdf+xml";
        if (!exif && !xmp)
            continue;
        const PrBlob* data = nullptr;
        PrStatus status = prIsobmffMetaItemBlob(meta, item, heif->file, &data);
        if (status != PrStatus_Ok || xmp) {
            *out = data;
            return status;
        }
        // Exif data begins with the offset of its TIFF header from the end of the offset (ISO/IEC 23008-12, A.2.1).
        PrByteView bytes = prBlobBytes(data);
        uint64_t start = bytes.size >= 4 ? uint64_t(prMemReadBeU32(bytes.data)) + 4 : UINT64_MAX;
        if (start > bytes.size) {
            prBlobRelease(data);
            return PrStatus_InvalidData;
        }
        *out = prBlobSlice(data, start, bytes.size - start);
        prBlobRelease(data);
        return PrStatus_Ok;
    }
    return PrStatus_NotFound;
}

const PrIsobmffMovie* PR_NULLABLE prHeifMovie(const PrHeif* heif) {
    return heif->movie;
}

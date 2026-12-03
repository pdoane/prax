// HEIF files that the tests build: the images of a file, their properties, the references between them, derived images,
// metadata, and the movie of an image sequence.

#include "pr/array.h"
#include "pr/blob_ref.h"
#include "pr/heif.h"
#include "pr/mem.h"
#include "pr/span.h"

#include "tools/harness/test.h"

extern "C" int prTestHeifCApi(void);

namespace pr_impl {

namespace {

using Bytes = Array<uint8_t>;

void put16(Bytes& out, uint32_t value) {
    out.push(uint8_t(value >> 8));
    out.push(uint8_t(value));
}

void put32(Bytes& out, uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8)
        out.push(uint8_t(value >> shift));
}

void putType(Bytes& out, const char* code) {
    out.append(reinterpret_cast<const uint8_t*>(code), 4);
}

void putText(Bytes& out, const char* text) {
    while (*text != 0)
        out.push(uint8_t(*text++));
    out.push(0);
}

Bytes cat(Span<const Bytes> parts) {
    Bytes out;
    for (const Bytes& part : parts)
        out.append(part.span());
    return out;
}

Bytes box(const char* code, const Bytes& payload) {
    Bytes out;
    put32(out, uint32_t(8 + payload.count()));
    putType(out, code);
    out.append(payload.span());
    return out;
}

Bytes fullBox(const char* code, uint8_t version, uint32_t flags, const Bytes& fields) {
    Bytes out;
    put32(out, uint32_t(version) << 24 | flags);
    out.append(fields.span());
    return box(code, out);
}

Bytes fileType(const char* major, const char* compatible) {
    Bytes out;
    putType(out, major);
    put32(out, 0);
    putType(out, compatible);
    return box("ftyp", out);
}

// The essential bit of an association with a property.
constexpr uint32_t kEssential = 0x80;

// An item of the file that the builder writes: its data go in the idat box.
struct Item {
    uint32_t id;
    const char* type;
    bool hidden = false;
    Bytes data;
    Array<uint32_t> properties;     // indices of the builder's properties, from one, with kEssential
    const char* contentType = nullptr;
};

// A reference of `type` from one item to others.
struct Reference {
    const char* type;
    uint32_t from;
    Array<uint32_t> to;
};

// Writes a HEIF of items, properties and references, with an optional movie after its meta box.
struct Builder {
    Array<Item> items;
    Array<Bytes> properties;
    Array<Reference> references;
    uint32_t primary = 0;
    Bytes movie;

    // Adds a property and returns its index, from one.
    uint32_t property(const Bytes& bytes) {
        properties.push(bytes);
        return properties.count();
    }

    Bytes meta() const {
        Bytes hdlr(4);
        putType(hdlr, "pict");
        hdlr.append(Bytes(12).span());
        putText(hdlr, "");
        Bytes pitm;
        put16(pitm, primary);
        Bytes infos;
        put16(infos, items.count());
        Bytes iloc({0x44, 0x40});
        put16(iloc, items.count());
        Bytes idat;
        Bytes ipma;
        put32(ipma, items.count());
        for (const Item& item : items) {
            Bytes infe;
            put16(infe, item.id);
            put16(infe, 0);
            putType(infe, item.type);
            putText(infe, "");
            if (item.contentType != nullptr)
                putText(infe, item.contentType);
            infos.append(fullBox("infe", 2, item.hidden ? 1 : 0, infe).span());
            put16(iloc, item.id);
            put16(iloc, 1);
            put16(iloc, 0);
            put32(iloc, 0);
            put16(iloc, 1);
            put32(iloc, idat.count());
            put32(iloc, item.data.count());
            idat.append(item.data.span());
            put16(ipma, item.id);
            ipma.push(uint8_t(item.properties.count()));
            for (uint32_t property : item.properties)
                ipma.push(uint8_t(property));
        }
        Bytes iref;
        for (const Reference& reference : references) {
            Bytes entry;
            put16(entry, reference.from);
            put16(entry, reference.to.count());
            for (uint32_t to : reference.to)
                put16(entry, to);
            iref.append(box(reference.type, entry).span());
        }
        Bytes ipco;
        for (const Bytes& property : properties)
            ipco.append(property.span());
        const Bytes iprp[] = {box("ipco", ipco), fullBox("ipma", 0, 0, ipma)};
        const Bytes children[] = {
            fullBox("hdlr", 0, 0, hdlr),
            fullBox("pitm", 0, 0, pitm),
            fullBox("iinf", 0, 0, infos),
            fullBox("iloc", 1, 0, iloc),
            fullBox("iref", 0, 0, iref),
            box("iprp", cat(iprp)),
            box("idat", idat),
        };
        return fullBox("meta", 0, 0, cat(children));
    }

    Bytes file() const {
        const Bytes parts[] = {fileType("avif", "mif1"), meta(), movie};
        return cat(parts);
    }
};

Bytes ispe(uint32_t width, uint32_t height) {
    Bytes fields;
    put32(fields, width);
    put32(fields, height);
    return fullBox("ispe", 0, 0, fields);
}

Bytes auxC(const char* urn) {
    Bytes fields;
    putText(fields, urn);
    return fullBox("auxC", 0, 0, fields);
}

// Returns the index of the image of item `id`.
uint32_t imageOfItem(const PrHeif* heif, uint32_t id) {
    for (uint32_t i = 0; i < prHeifImageCount(heif); ++i) {
        if (prHeifImage(heif, i)->item == id)
            return i;
    }
    return kPrHeifImageNone;
}

// Reads `file` as a HEIF, which the caller destroys.
PrHeif* PR_NULLABLE open(const Bytes& file, PrStatus* status = nullptr) {
    BlobRef blob = BlobRef::adopt(prBlobCopy(file));
    PrHeif* heif = nullptr;
    PrStatus opened = prHeifCreate(blob, nullptr, &heif);
    if (status != nullptr)
        *status = opened;
    return heif;
}

Bytes bytesOf(const PrBlob* blob) {
    Bytes out;
    out.append(prBlobBytes(blob).data, uint32_t(prBlobBytes(blob).size));
    return out;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the C API compiles as C") {
    CHECK(prTestHeifCApi() == 0);
}

TEST_CASE("an image has its extent, depth, color, light levels, codec configuration and transforms") {
    Builder b;
    Bytes nclx;
    putType(nclx, "nclx");
    put16(nclx, 9);
    put16(nclx, 16);
    put16(nclx, 9);
    nclx.push(0x80);
    Bytes icc;
    putType(icc, "prof");
    icc.append(Bytes({1, 2, 3}).span());
    Bytes pixi({3, 10, 10, 10});
    Bytes clli;
    put16(clli, 1000);
    put16(clli, 400);
    Bytes mdcv;
    const uint32_t chromaticities[] = {8500, 39850, 6550, 2300, 35400, 14600, 15635, 16450};
    for (uint32_t value : chromaticities)
        put16(mdcv, value);
    put32(mdcv, 10000000);
    put32(mdcv, 50);
    // A clean aperture of 6 by 4 centered in the 8 by 6 image, then a quarter turn, then a mirror of its rows.
    Bytes clap;
    const uint32_t aperture[] = {6, 1, 4, 1, 0, 1, 0, 1};
    for (uint32_t value : aperture)
        put32(clap, value);
    Item primary{.id = 1, .type = "av01", .data = Bytes({0xa1, 0xa2})};
    const uint32_t properties[] = {
        b.property(ispe(8, 6)),
        b.property(fullBox("pixi", 0, 0, pixi)),
        b.property(box("colr", nclx)),
        b.property(box("colr", icc)),
        b.property(box("av1C", Bytes({0x81, 0, 0, 0}))) | kEssential,
        b.property(box("clli", clli)),
        b.property(box("mdcv", mdcv)),
        b.property(box("clap", clap)) | kEssential,
        b.property(box("irot", Bytes({1}))) | kEssential,
        b.property(box("imir", Bytes({1}))) | kEssential,
        b.property(box("frob", Bytes({0}))),
    };
    primary.properties.append(Span(properties));
    b.items.push(primary);
    b.primary = 1;

    PrStatus status = PrStatus_Ok;
    PrHeif* heif = open(b.file(), &status);
    REQUIRE(status == PrStatus_Ok);
    CHECK(prHeifFileType(heif)->majorBrand == PR_ISOBMFF_TYPE("avif"));
    REQUIRE(prHeifImageCount(heif) == 1);
    CHECK(prHeifPrimaryImage(heif) == 0);
    CHECK(prHeifMovie(heif) == nullptr);
    const PrHeifImage& image = *prHeifImage(heif, 0);
    CHECK(image.item == 1);
    CHECK(image.type == PR_ISOBMFF_TYPE("av01"));
    CHECK(!image.hidden);
    CHECK(image.extent == PrUVec2{8, 6});
    CHECK(image.channelCount == 3);
    CHECK(image.bitDepth == 10);
    CHECK(image.color.hasCodePoints);
    CHECK(image.color.primaries == 9);
    CHECK(image.color.transfer == 16);
    CHECK(image.color.fullRange);
    CHECK(image.color.profile == PrByteView(Bytes({1, 2, 3})));
    REQUIRE(image.hasLightLevel);
    CHECK(image.lightLevel.maxContent == 1000);
    CHECK(image.lightLevel.maxFrameAverage == 400);
    REQUIRE(image.hasMasteringDisplay);
    // The box gives green, blue and red, which the image gives red, green and blue.
    CHECK(image.masteringDisplay.primaries[0] == PrUVec2{35400, 14600});
    CHECK(image.masteringDisplay.primaries[1] == PrUVec2{8500, 39850});
    CHECK(image.masteringDisplay.white == PrUVec2{15635, 16450});
    CHECK(image.masteringDisplay.maxLuminance == 10000000);
    CHECK(image.configType == PR_ISOBMFF_TYPE("av1C"));
    CHECK(image.config.size == 4);
    CHECK(image.essentialCount == 0);
    REQUIRE(image.transformCount == 3);
    CHECK(image.transforms[0].kind == PrHeifTransformKind_Crop);
    CHECK(image.transforms[0].cropOrigin == PrIVec2{1, 1});
    CHECK(image.transforms[0].cropExtent == PrUVec2{6, 4});
    CHECK(image.transforms[1].kind == PrHeifTransformKind_Rotate);
    CHECK(image.transforms[1].quarterTurns == 1);
    CHECK(image.transforms[2].kind == PrHeifTransformKind_Mirror);
    CHECK(image.transforms[2].horizontalAxis);

    const PrBlob* data = nullptr;
    REQUIRE(prHeifImageData(heif, 0, &data) == PrStatus_Ok);
    CHECK(bytesOf(data) == Bytes({0xa1, 0xa2}));
    prBlobRelease(data);
    prHeifDestroy(heif);
}

TEST_CASE("an image lists the essential properties that the layer does not interpret, and no others") {
    Builder b;
    Item primary{.id = 1, .type = "av01"};
    const uint32_t properties[] = {
        b.property(ispe(2, 2)),
        b.property(box("frob", Bytes({0}))),
        b.property(box("a1op", Bytes({0}))) | kEssential,
        b.property(box("lsel", Bytes({0, 0}))) | kEssential,
    };
    primary.properties.append(Span(properties));
    b.items.push(primary);
    // An HEVC image's configuration is hvcC, so an av1C property is one that it does not interpret.
    Item hevc{.id = 2, .type = "hvc1"};
    const uint32_t hevcProperties[] = {b.property(ispe(2, 2)), b.property(box("av1C", Bytes(4))) | kEssential};
    hevc.properties.append(Span(hevcProperties));
    b.items.push(hevc);
    PrHeif* heif = open(b.file());
    REQUIRE(heif != nullptr);
    const PrHeifImage& first = *prHeifImage(heif, 0);
    REQUIRE(first.essentialCount == 2);
    CHECK(first.essentials[0] == PR_ISOBMFF_TYPE("a1op"));
    CHECK(first.essentials[1] == PR_ISOBMFF_TYPE("lsel"));
    const PrHeifImage& second = *prHeifImage(heif, 1);
    REQUIRE(second.essentialCount == 1);
    CHECK(second.essentials[0] == PR_ISOBMFF_TYPE("av1C"));
    CHECK(prHeifImage(heif, 1)->configType == 0);
    CHECK(prHeifPrimaryImage(heif) == kPrHeifImageNone);
    prHeifDestroy(heif);
}

TEST_CASE("an image has its alpha and depth, its premultiplication, its thumbnails and its metadata") {
    Builder b;
    uint32_t extent = b.property(ispe(4, 4));
    uint32_t alphaType = b.property(auxC("urn:mpeg:mpegB:cicp:systems:auxiliary:alpha"));
    uint32_t depthType = b.property(auxC("urn:mpeg:hevc:2015:auxid:2"));
    uint32_t small = b.property(ispe(2, 2));
    Item color{.id = 1, .type = "av01"};
    color.properties.push(extent);
    Item alpha{.id = 2, .type = "av01", .hidden = true};
    alpha.properties.push(extent);
    alpha.properties.push(alphaType);
    Item depth{.id = 3, .type = "av01", .hidden = true};
    depth.properties.push(extent);
    depth.properties.push(depthType);
    Item thumbnail{.id = 4, .type = "av01"};
    thumbnail.properties.push(small);
    // Exif data whose TIFF header follows two bytes of padding after the offset.
    Item exif{.id = 5, .type = "Exif", .data = Bytes({0, 0, 0, 2, 0xee, 0xee, 'M', 'M', 0, 42})};
    Item xmp{.id = 6, .type = "mime", .data = Bytes({'<', 'x', '/', '>'}), .contentType = "application/rdf+xml"};
    const Item items[] = {color, alpha, depth, thumbnail, exif, xmp};
    b.items.append(Span(items));
    b.references.push(Reference{"auxl", 2, Array<uint32_t>({1u})});
    b.references.push(Reference{"auxl", 3, Array<uint32_t>({1u})});
    b.references.push(Reference{"prem", 1, Array<uint32_t>({2u})});
    b.references.push(Reference{"thmb", 4, Array<uint32_t>({1u})});
    b.references.push(Reference{"cdsc", 5, Array<uint32_t>({1u})});
    b.references.push(Reference{"cdsc", 6, Array<uint32_t>({1u})});
    b.primary = 1;
    PrHeif* heif = open(b.file());
    REQUIRE(heif != nullptr);
    // The metadata items are not images.
    REQUIRE(prHeifImageCount(heif) == 4);
    const PrHeifImage& image = *prHeifImage(heif, prHeifPrimaryImage(heif));
    CHECK(image.item == 1);
    CHECK(image.auxiliary == PrHeifAuxiliary_None);
    CHECK(image.master == kPrHeifImageNone);
    REQUIRE(image.alpha != kPrHeifImageNone);
    CHECK(prHeifImage(heif, image.alpha)->item == 2);
    CHECK(prHeifImage(heif, image.alpha)->auxiliary == PrHeifAuxiliary_Alpha);
    CHECK(prHeifImage(heif, image.alpha)->master == imageOfItem(heif, 1));
    CHECK(prHeifImage(heif, image.alpha)->hidden);
    REQUIRE(image.depth != kPrHeifImageNone);
    CHECK(prHeifImage(heif, image.depth)->auxiliary == PrHeifAuxiliary_Depth);
    CHECK(image.premultiplied);
    REQUIRE(image.thumbnailCount == 1);
    CHECK(prHeifImage(heif, image.thumbnails[0])->extent == PrUVec2{2, 2});

    const PrBlob* data = nullptr;
    REQUIRE(prHeifImageMetadata(heif, 0, PrHeifMetadata_Exif, &data) == PrStatus_Ok);
    CHECK(bytesOf(data) == Bytes({'M', 'M', 0, 42}));
    prBlobRelease(data);
    REQUIRE(prHeifImageMetadata(heif, 0, PrHeifMetadata_Xmp, &data) == PrStatus_Ok);
    CHECK(bytesOf(data) == Bytes({'<', 'x', '/', '>'}));
    prBlobRelease(data);
    CHECK(prHeifImageMetadata(heif, image.alpha, PrHeifMetadata_Exif, &data) == PrStatus_NotFound);
    CHECK(data == nullptr);
    prHeifDestroy(heif);
}

TEST_CASE("a grid has its rows and columns of tiles, and an overlay its canvas and the offsets of its layers") {
    Builder b;
    uint32_t tileExtent = b.property(ispe(4, 4));
    uint32_t gridExtent = b.property(ispe(7, 6));
    for (uint32_t id = 2; id <= 5; ++id) {
        Item tile{.id = id, .type = "av01", .hidden = true};
        tile.properties.push(tileExtent);
        b.items.push(tile);
    }
    // Two rows of two tiles, cropped to 7 by 6, with fields of 16 bits.
    Item grid{.id = 1, .type = "grid", .data = Bytes({0, 0, 1, 1, 0, 7, 0, 6})};
    grid.properties.push(gridExtent);
    b.items.push(grid);
    b.references.push(Reference{"dimg", 1, Array<uint32_t>({2u, 3u, 4u, 5u})});
    // An overlay of two tiles on a canvas of opaque red, with fields of 32 bits, the second at (-1, 3).
    Item overlay{.id = 6, .type = "iovl"};
    overlay.data = Bytes({0, 1, 0xff, 0xff, 0, 0, 0, 0, 0xff, 0xff, 0, 0, 0, 9, 0, 0, 0, 8});
    const uint32_t offsets[] = {0, 0, 0xffffffff, 3};
    for (uint32_t value : offsets)
        put32(overlay.data, value);
    b.items.push(overlay);
    b.references.push(Reference{"dimg", 6, Array<uint32_t>({2u, 3u})});
    // A grid whose tiles are fewer than its rows and columns.
    Item broken{.id = 7, .type = "grid", .data = Bytes({0, 0, 1, 1, 0, 7, 0, 6})};
    b.items.push(broken);
    b.references.push(Reference{"dimg", 7, Array<uint32_t>({2u, 3u})});
    b.primary = 1;
    PrHeif* heif = open(b.file());
    REQUIRE(heif != nullptr);

    const uint32_t index = prHeifPrimaryImage(heif);
    const PrHeifImage& image = *prHeifImage(heif, index);
    CHECK(image.extent == PrUVec2{7, 6});
    REQUIRE(image.inputCount == 4);
    for (uint32_t i = 0; i < 4; ++i)
        CHECK(prHeifImage(heif, image.inputs[i])->item == i + 2);
    PrHeifGrid layout{};
    REQUIRE(prHeifGrid(heif, index, &layout) == PrStatus_Ok);
    CHECK(layout.rows == 2);
    CHECK(layout.columns == 2);
    CHECK(layout.extent == PrUVec2{7, 6});
    CHECK(prHeifGrid(heif, image.inputs[0], &layout) == PrStatus_NotSupported);
    CHECK(prHeifGrid(heif, imageOfItem(heif, 7), &layout) == PrStatus_InvalidData);

    PrHeifOverlay canvas{};
    REQUIRE(prHeifOverlay(heif, imageOfItem(heif, 6), &canvas) == PrStatus_Ok);
    CHECK(canvas.fill[0] == 0xffff);
    CHECK(canvas.fill[1] == 0);
    CHECK(canvas.fill[3] == 0xffff);
    CHECK(canvas.extent == PrUVec2{9, 8});
    REQUIRE(canvas.inputCount == 2);
    CHECK(canvas.offsets[0] == PrIVec2{0, 0});
    CHECK(canvas.offsets[1] == PrIVec2{-1, 3});
    CHECK(prHeifOverlay(heif, index, &canvas) == PrStatus_NotSupported);
    prHeifDestroy(heif);
}

TEST_CASE("a clean aperture outside its image is not a crop, however large its fields") {
    // Apertures wider than the image, with offsets whose products with the image's extent pass 63 bits, and one that
    // fits only if its offset is ignored.
    const uint32_t apertures[][8] = {
        {0xffffffff, 1, 1, 1, 0, 0xffffffff, 0, 1},
        {1, 1, 0xffffffff, 1, 0, 1, 0x7fffffff, 0xffffffff},
        {2, 1, 2, 1, 0x7fffffff, 1, 0, 1},
    };
    for (const uint32_t (&aperture)[8] : apertures) {
        Builder b;
        Bytes clap;
        for (uint32_t value : aperture)
            put32(clap, value);
        Item primary{.id = 1, .type = "av01"};
        const uint32_t properties[] = {b.property(ispe(4, 4)), b.property(box("clap", clap)) | kEssential};
        primary.properties.append(Span(properties));
        b.items.push(primary);
        PrHeif* heif = open(b.file());
        REQUIRE(heif != nullptr);
        const PrHeifImage& image = *prHeifImage(heif, 0);
        CHECK(image.transformCount == 0);
        REQUIRE(image.essentialCount == 1);
        CHECK(image.essentials[0] == PR_ISOBMFF_TYPE("clap"));
        prHeifDestroy(heif);
    }
}

TEST_CASE("a clean aperture whose offset has a large denominator is a crop of whole pixels") {
    // An aperture 2 wide in an image 5 wide, offset by 0x7fffffff / 0xfffffffe, a half: its left edge is 1.5 + 0.5.
    const uint32_t aperture[8] = {2, 1, 4, 1, 0x7fffffff, 0xfffffffe, 0, 1};
    Builder b;
    Bytes clap;
    for (uint32_t value : aperture)
        put32(clap, value);
    Item primary{.id = 1, .type = "av01"};
    const uint32_t properties[] = {b.property(ispe(5, 4)), b.property(box("clap", clap)) | kEssential};
    primary.properties.append(Span(properties));
    b.items.push(primary);
    PrHeif* heif = open(b.file());
    REQUIRE(heif != nullptr);
    const PrHeifImage& image = *prHeifImage(heif, 0);
    REQUIRE(image.transformCount == 1);
    CHECK(image.transforms[0].cropOrigin == PrIVec2{2, 0});
    CHECK(image.transforms[0].cropExtent == PrUVec2{2, 4});
    CHECK(image.essentialCount == 0);
    prHeifDestroy(heif);
}

TEST_CASE("an image derived from itself, directly or through others, breaks the format") {
    struct Case {
        const char* name;
        uint32_t links[3][2];       // dimg references, from and to, or zeros
    };
    const Case cases[] = {
        {"itself", {{1, 1}}},
        {"a loop of two", {{1, 2}, {2, 1}}},
        {"a loop of three below a root", {{1, 2}, {2, 3}, {3, 2}}},
    };
    for (const Case& c : cases) {
        CAPTURE(c.name);
        Builder b;
        for (uint32_t id = 1; id <= 3; ++id)
            b.items.push(Item{.id = id, .type = "iden"});
        for (const uint32_t (&link)[2] : c.links) {
            if (link[0] != 0)
                b.references.push(Reference{"dimg", link[0], Array<uint32_t>({link[1]})});
        }
        PrStatus status = PrStatus_Ok;
        CHECK(open(b.file(), &status) == nullptr);
        CHECK(status == PrStatus_InvalidData);
    }
    // A diamond shares an input, which is no cycle.
    Builder b;
    for (uint32_t id = 1; id <= 4; ++id)
        b.items.push(Item{.id = id, .type = "iden"});
    b.references.push(Reference{"dimg", 1, Array<uint32_t>({2u, 3u})});
    b.references.push(Reference{"dimg", 2, Array<uint32_t>({4u})});
    b.references.push(Reference{"dimg", 3, Array<uint32_t>({4u})});
    PrHeif* heif = open(b.file());
    REQUIRE(heif != nullptr);
    prHeifDestroy(heif);
}

TEST_CASE("a HEIF holds what its limits allow, which its working bytes report") {
    Builder b;
    for (uint32_t id = 1; id <= 64; ++id)
        b.items.push(Item{.id = id, .type = "av01"});
    b.references.push(Reference{"thmb", 2, Array<uint32_t>({1u})});
    BlobRef blob = BlobRef::adopt(prBlobCopy(b.file()));
    PrHeif* heif = nullptr;
    REQUIRE(prHeifCreate(blob, nullptr, &heif) == PrStatus_Ok);
    const uint64_t held = prHeifWorkingBytes(heif);
    CHECK(held > 64 * sizeof(PrHeifImage));
    prHeifDestroy(heif);
    const PrHeifLimits limits{.workingBytes = held - 1};
    CHECK(prHeifCreate(blob, &limits, &heif) == PrStatus_Limit);
    CHECK(heif == nullptr);
}

TEST_CASE("a file of an image sequence has the movie of its track of pictures") {
    Builder b;
    Item primary{.id = 1, .type = "av01"};
    primary.properties.push(b.property(ispe(2, 2)));
    b.items.push(primary);
    b.primary = 1;
    Bytes mvhd(12);
    put32(mvhd, 1000);
    put32(mvhd, 0);
    mvhd.append(Bytes(80).span());
    Bytes tkhd(12);
    put32(tkhd, 1);
    tkhd.resize(84);
    Bytes mdhd(12);
    put32(mdhd, 1000);
    mdhd.resize(24);
    Bytes hdlr(8);
    putType(hdlr, "pict");
    hdlr.resize(25);
    Bytes stsd(4);
    put32(stsd, 1);
    stsd.append(box("av01", Bytes(78)).span());
    const Bytes media[] = {box("mdhd", mdhd), box("hdlr", hdlr), box("minf", box("stbl", box("stsd", stsd)))};
    const Bytes trak[] = {box("tkhd", tkhd), box("mdia", cat(media))};
    const Bytes moov[] = {box("mvhd", mvhd), box("trak", cat(trak))};
    b.movie = box("moov", cat(moov));
    PrHeif* heif = open(b.file());
    REQUIRE(heif != nullptr);
    const PrIsobmffMovie* movie = prHeifMovie(heif);
    REQUIRE(movie != nullptr);
    REQUIRE(prIsobmffMovieTrackCount(movie) == 1);
    CHECK(prIsobmffMovieTrack(movie, 0)->handler == PR_ISOBMFF_TYPE("pict"));
    CHECK(prIsobmffMovieTrack(movie, 0)->entries[0].format == PR_ISOBMFF_TYPE("av01"));
    prHeifDestroy(heif);
}

TEST_CASE("a file is HEIF by its brands, and one whose boxes describing it have not arrived is truncated") {
    Builder b;
    Item primary{.id = 1, .type = "av01"};
    primary.properties.push(b.property(ispe(2, 2)));
    b.items.push(primary);
    b.primary = 1;
    Bytes file = b.file();
    PrIsobmffFileType type{};
    CHECK(prHeifHasSignature(file, &type));
    CHECK(type.majorBrand == PR_ISOBMFF_TYPE("avif"));
    // The signature is the whole file type box, which its header sizes.
    CHECK(prHeifSignatureBytes(PrByteView{file.data(), 4}) == 16);
    const uint64_t signature = prHeifSignatureBytes(PrByteView{file.data(), 8});
    CHECK(signature == prMemReadBeU32(file.data()));
    CHECK(prHeifSignatureBytes(file) == signature);
    CHECK(prHeifHasSignature(PrByteView{file.data(), size_t(signature)}, nullptr));
    CHECK(!prHeifHasSignature(PrByteView{file.data(), size_t(signature) - 1}, nullptr));
    const Bytes video[] = {fileType("isom", "mp41"), b.meta()};
    Bytes mp4 = cat(video);
    CHECK(!prHeifHasSignature(mp4, nullptr));
    const Bytes freeFirst[] = {box("free", Bytes()), file};
    const Bytes notSignature = cat(freeFirst);
    CHECK(prHeifSignatureBytes(notSignature) <= notSignature.count());
    CHECK(!prHeifHasSignature(notSignature, nullptr));
    PrStatus status = PrStatus_Ok;
    CHECK(open(mp4, &status) == nullptr);
    CHECK(status == PrStatus_NotSupported);
    // The file type box comes first.
    const Bytes late[] = {box("free", Bytes()), file};
    CHECK(open(cat(late), &status) == nullptr);
    CHECK(status == PrStatus_NotSupported);
    // A file that ends within its meta box is truncated, and one with no meta or movie box is invalid.
    Bytes cut = file;
    cut.resize(cut.count() - 3);
    CHECK(open(cut, &status) == nullptr);
    CHECK(status == PrStatus_Truncated);
    CHECK(open(fileType("avif", "mif1"), &status) == nullptr);
    CHECK(status == PrStatus_InvalidData);
    // A meta box of another handler than pict holds no images.
    Bytes other = file;
    for (uint32_t i = 0; i + 4 <= other.count(); ++i) {
        if (other[i] == 'p' && other[i + 1] == 'i' && other[i + 2] == 'c' && other[i + 3] == 't') {
            other[i] = 'm';
            break;
        }
    }
    CHECK(open(other, &status) == nullptr);
    CHECK(status == PrStatus_InvalidData);
}

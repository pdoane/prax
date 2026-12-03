// The ISO base media file format over boxes that the tests build: headers, movies and their sample tables, movie
// fragments, and the items of a meta box.

#include "pr/array.h"
#include "pr/blob_ref.h"
#include "pr/isobmff.h"
#include "pr/span.h"

#include "tools/harness/test.h"

extern "C" int prTestIsobmffCApi(void);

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

void put64(Bytes& out, uint64_t value) {
    put32(out, uint32_t(value >> 32));
    put32(out, uint32_t(value));
}

void putType(Bytes& out, const char* code) {
    out.append(reinterpret_cast<const uint8_t*>(code), 4);
}

void putText(Bytes& out, const char* text) {
    while (*text != 0)
        out.push(uint8_t(*text++));
    out.push(0);
}

// The parts one after another.
Bytes cat(Span<const Bytes> parts) {
    Bytes out;
    for (const Bytes& part : parts)
        out.append(part.span());
    return out;
}

// A box of `code` around its payload.
Bytes box(const char* code, const Bytes& payload) {
    Bytes out;
    put32(out, uint32_t(8 + payload.count()));
    putType(out, code);
    out.append(payload.span());
    return out;
}

// A full box's version and flags.
Bytes full(uint8_t version, uint32_t flags) {
    Bytes out;
    put32(out, uint32_t(version) << 24 | flags);
    return out;
}

// A full box of `code` with the version and flags, around its fields.
Bytes fullBox(const char* code, uint8_t version, uint32_t flags, const Bytes& fields) {
    const Bytes parts[] = {full(version, flags), fields};
    return box(code, cat(parts));
}

// A table of 32-bit fields after an entry count of `count`.
Bytes table(uint32_t count, Span<const uint32_t> fields) {
    Bytes out;
    put32(out, count);
    for (uint32_t field : fields)
        put32(out, field);
    return out;
}

Bytes mvhd(uint32_t timescale, uint32_t duration) {
    Bytes fields(8);
    put32(fields, timescale);
    put32(fields, duration);
    fields.append(Bytes(80).span());
    return fullBox("mvhd", 0, 0, fields);
}

Bytes tkhd(uint32_t id, uint32_t width, uint32_t height) {
    Bytes fields(8);
    put32(fields, id);
    fields.append(Bytes(4 + 4 + 8 + 2 + 2 + 2 + 2).span());
    const uint32_t matrix[] = {0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000};
    for (uint32_t value : matrix)
        put32(fields, value);
    put32(fields, width << 16);
    put32(fields, height << 16);
    return fullBox("tkhd", 0, 3, fields);
}

Bytes mdhd(uint32_t timescale, uint32_t duration) {
    Bytes fields(8);
    put32(fields, timescale);
    put32(fields, duration);
    put16(fields, ('e' - 0x60) << 10 | ('n' - 0x60) << 5 | ('g' - 0x60));
    put16(fields, 0);
    return fullBox("mdhd", 0, 0, fields);
}

Bytes hdlr(const char* handler) {
    Bytes fields(4);
    putType(fields, handler);
    fields.append(Bytes(12).span());
    putText(fields, "");
    return fullBox("hdlr", 0, 0, fields);
}

// A visual sample entry of `code`, of an extent, with its child boxes.
Bytes visualEntry(const char* code, uint32_t width, uint32_t height, const Bytes& children) {
    Bytes fields(6);
    put16(fields, 1);
    fields.append(Bytes(16).span());
    put16(fields, width);
    put16(fields, height);
    fields.append(Bytes(14 + 32).span());
    put16(fields, 24);
    put16(fields, 0xffff);
    fields.append(children.span());
    return box(code, fields);
}

// An audio sample entry of the version that ISO/IEC 14496-12 gives.
Bytes audioEntry(uint32_t channels, uint32_t rate, const Bytes& children) {
    Bytes fields(6);
    put16(fields, 1);
    fields.append(Bytes(8).span());
    put16(fields, channels);
    put16(fields, 16);
    fields.append(Bytes(4).span());
    put32(fields, rate << 16);
    fields.append(children.span());
    return box("mp4a", fields);
}

// A trak box of a track whose stsd holds `entries` and whose stbl holds `tables` too.
Bytes trak(uint32_t id, const char* handler, uint32_t timescale, const Bytes& entries, uint32_t entryCount,
        const Bytes& tables, const Bytes& extra = Bytes()) {
    Bytes stsd = full(0, 0);
    put32(stsd, entryCount);
    stsd.append(entries.span());
    const Bytes stbl[] = {box("stsd", stsd), tables};
    const Bytes media[] = {mdhd(timescale, 0), hdlr(handler), box("minf", box("stbl", cat(stbl)))};
    const Bytes parts[] = {tkhd(id, 320, 240), extra, box("mdia", cat(media))};
    return box("trak", cat(parts));
}

// Returns a blob of a copy of `bytes`.
BlobRef blobOf(PrByteView bytes) {
    return BlobRef::adopt(prBlobCopy(bytes));
}

// Returns the payload of the first top-level box of `code` in `file`.
PrByteView payloadOf(const Bytes& file, const char* code) {
    PrIsobmffBox found{};
    REQUIRE(prIsobmffBoxFind(file, PR_ISOBMFF_TYPE(code), &found));
    return found.payload;
}

// A fragmented movie of a video track (1) and an audio track (2), whose trex boxes give their defaults.
Bytes fragmentedMovie() {
    Bytes stsz = full(0, 0);
    put32(stsz, 0);
    put32(stsz, 0);
    const Bytes tables[] = {
        box("stsz", stsz),
        fullBox("stts", 0, 0, table(0, Span<const uint32_t>())),
        fullBox("stsc", 0, 0, table(0, Span<const uint32_t>())),
        fullBox("stco", 0, 0, table(0, Span<const uint32_t>())),
    };
    const uint32_t videoDefaults[] = {1, 1, 3000, 0, 0x10000};
    const uint32_t audioDefaults[] = {2, 1, 1024, 7, 0};
    Bytes mehd;
    put32(mehd, 60000);
    const Bytes mvex[] = {
        fullBox("mehd", 0, 0, mehd),
        fullBox("trex", 0, 0, Bytes(table(videoDefaults[0], Span<const uint32_t>(videoDefaults + 1, 4)))),
        fullBox("trex", 0, 0, Bytes(table(audioDefaults[0], Span<const uint32_t>(audioDefaults + 1, 4)))),
    };
    const Bytes moov[] = {
        mvhd(1000, 0),
        box("mvex", cat(mvex)),
        trak(1, "vide", 90000, visualEntry("avc1", 320, 240, Bytes()), 1, cat(tables)),
        trak(2, "soun", 44100, audioEntry(2, 44100, Bytes()), 1, cat(tables)),
    };
    return cat(moov);
}

// An infe box of version 2.
Bytes infe(uint32_t id, const char* itemType, uint32_t flags = 0) {
    Bytes fields;
    put16(fields, id);
    put16(fields, 0);
    putType(fields, itemType);
    putText(fields, "");
    return fullBox("infe", 2, flags, fields);
}

// The meta box of an image file whose items are:
//   1, the primary item, av01 in the file at [`dataAt`, +6), with ispe and av1C properties, av1C essential;
//   2, Exif in the idat box, which describes item 1;
//   3, av01 in two extents of the file;
//   4, an item constructed from bytes 1 to 4 of item 3, and then all of item 2.
Bytes imageMeta(uint32_t dataAt) {
    Bytes pitm;
    put16(pitm, 1);
    const Bytes infos[] = {infe(1, "av01"), infe(2, "Exif", 1), infe(3, "av01"), infe(4, "av01")};
    Bytes iinf;
    put16(iinf, 4);
    iinf.append(cat(infos).span());

    // Version 1: offsets, lengths and base offsets of four bytes, and extent indices of four.
    Bytes iloc({0x44, 0x44});
    put16(iloc, 4);
    auto location = [&](uint32_t id, uint32_t construction, uint32_t base, Span<const uint32_t> extents) {
        put16(iloc, id);
        put16(iloc, construction);
        put16(iloc, 0);
        put32(iloc, base);
        put16(iloc, uint32_t(extents.count() / 3));
        for (uint32_t field : extents)
            put32(iloc, field);
    };
    const uint32_t first[] = {0, 0, 6};
    location(1, 0, dataAt, first);
    const uint32_t second[] = {0, 2, 3};
    location(2, 1, 0, second);
    const uint32_t third[] = {0, 6, 2, 0, 10, 3};
    location(3, 0, dataAt, third);
    const uint32_t fourth[] = {1, 1, 3, 2, 0, 0};
    location(4, 2, 0, fourth);

    Bytes describes;
    put16(describes, 2);
    put16(describes, 1);
    put16(describes, 1);
    Bytes constructed;
    put16(constructed, 4);
    put16(constructed, 2);
    put16(constructed, 3);
    put16(constructed, 2);
    const Bytes references[] = {box("cdsc", describes), box("iloc", constructed)};

    Bytes ispe;
    put32(ispe, 64);
    put32(ispe, 48);
    const Bytes properties[] = {fullBox("ispe", 0, 0, ispe), box("av1C", Bytes({0x81, 0, 0, 0}))};
    Bytes ipma;
    put32(ipma, 1);
    put16(ipma, 1);
    ipma.push(3);
    ipma.push(1);
    ipma.push(0x82);
    ipma.push(0);
    const Bytes iprp[] = {box("ipco", cat(properties)), fullBox("ipma", 0, 0, ipma)};

    const Bytes children[] = {
        hdlr("pict"),
        fullBox("pitm", 0, 0, pitm),
        fullBox("iinf", 0, 0, iinf),
        fullBox("iloc", 1, 0, iloc),
        fullBox("iref", 0, 0, cat(references)),
        box("iprp", cat(iprp)),
        box("idat", Bytes({9, 9, 'E', 'x', 'f'})),
    };
    return fullBox("meta", 0, 0, cat(children));
}

// The meta box of a chain of constructed items: items 1 to `levels` each take `fanout` extents of `length` bytes from
// the start of the next item, or all of it for a length of zero, and item `levels` + 1 is the `leaf` bytes of the idat
// box. Item 1 also names item 2 in two cdsc references, the first to item 3 and the second to item 4.
Bytes chainMeta(uint32_t levels, uint32_t fanout, uint32_t length, const Bytes& leaf) {
    const uint32_t count = levels + 1;
    Bytes iinf;
    put16(iinf, count);
    for (uint32_t id = 1; id <= count; ++id)
        iinf.append(infe(id, "av01").span());

    // Version 1: offsets, lengths and base offsets of four bytes, and extent indices of four.
    Bytes iloc({0x44, 0x44});
    put16(iloc, count);
    for (uint32_t id = 1; id <= levels; ++id) {
        put16(iloc, id);
        put16(iloc, PrIsobmffConstruction_Item);
        put16(iloc, 0);
        put32(iloc, 0);
        put16(iloc, fanout);
        for (uint32_t k = 0; k < fanout; ++k) {
            put32(iloc, 1);
            put32(iloc, 0);
            put32(iloc, length);
        }
    }
    put16(iloc, count);
    put16(iloc, PrIsobmffConstruction_Idat);
    put16(iloc, 0);
    put32(iloc, 0);
    put16(iloc, 1);
    put32(iloc, 0);
    put32(iloc, 0);
    put32(iloc, leaf.count());

    Bytes references;
    for (uint32_t id = 1; id <= levels; ++id) {
        Bytes next;
        put16(next, id);
        put16(next, 1);
        put16(next, id + 1);
        references.append(box("iloc", next).span());
    }
    for (uint32_t described = 3; described <= 4; ++described) {
        Bytes describes;
        put16(describes, 1);
        put16(describes, 1);
        put16(describes, described);
        references.append(box("cdsc", describes).span());
    }
    const Bytes children[] = {
        hdlr("pict"),
        fullBox("iinf", 0, 0, iinf),
        fullBox("iloc", 1, 0, iloc),
        fullBox("iref", 0, 0, references),
        box("idat", leaf),
    };
    return fullBox("meta", 0, 0, cat(children));
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the C API compiles as C") {
    CHECK(prTestIsobmffCApi() == 0);
}

TEST_CASE("a box header is read from its first bytes, whatever follows") {
    PrIsobmffBoxHeader header{};
    const uint8_t compact[] = {0, 0, 0, 100, 'm', 'd', 'a', 't'};
    REQUIRE(prIsobmffBoxHeaderRead(compact, &header) == PrStatus_Ok);
    CHECK(header.type == PR_ISOBMFF_TYPE("mdat"));
    CHECK(header.size == 100);
    CHECK(header.headerBytes == 8);
    CHECK(prIsobmffBoxHeaderRead(PrByteView{compact, 7}, &header) == PrStatus_Truncated);

    const uint8_t wide[] = {0, 0, 0, 1, 'm', 'd', 'a', 't', 0, 0, 0, 1, 0, 0, 0, 0};
    REQUIRE(prIsobmffBoxHeaderRead(wide, &header) == PrStatus_Ok);
    CHECK(header.size == uint64_t(1) << 32);
    CHECK(header.headerBytes == 16);
    CHECK(prIsobmffBoxHeaderRead(PrByteView{wide, 12}, &header) == PrStatus_Truncated);

    const uint8_t toEnd[] = {0, 0, 0, 0, 'm', 'd', 'a', 't'};
    REQUIRE(prIsobmffBoxHeaderRead(toEnd, &header) == PrStatus_Ok);
    CHECK(header.size == 0);

    const uint8_t uuid[] = {0, 0, 0, 24, 'u', 'u', 'i', 'd', 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    REQUIRE(prIsobmffBoxHeaderRead(uuid, &header) == PrStatus_Ok);
    CHECK(header.headerBytes == 24);
    CHECK(header.extendedType[0] == 1);
    CHECK(header.extendedType[15] == 16);

    const uint8_t small[] = {0, 0, 0, 4, 'f', 'r', 'e', 'e'};
    CHECK(prIsobmffBoxHeaderRead(small, &header) == PrStatus_InvalidData);
}

TEST_CASE("a box reader walks a span's boxes, stops at a terminator, and flags a box past the end") {
    const Bytes parts[] = {box("free", Bytes(3)), box("skip", Bytes()), Bytes(4)};
    Bytes bytes = cat(parts);
    PrIsobmffBoxReader reader = prIsobmffBoxReaderCreate(bytes);
    PrIsobmffBox found{};
    REQUIRE(prIsobmffBoxReaderNext(&reader, &found));
    CHECK(found.type == PR_ISOBMFF_TYPE("free"));
    CHECK(found.payload.size == 3);
    CHECK(found.bytes.size == 11);
    CHECK(found.bytes.data == bytes.data());
    REQUIRE(prIsobmffBoxReaderNext(&reader, &found));
    CHECK(found.type == PR_ISOBMFF_TYPE("skip"));
    CHECK(!prIsobmffBoxReaderNext(&reader, &found));
    CHECK(!reader.invalid);

    Bytes cut = box("free", Bytes(8));
    cut.resize(12);
    reader = prIsobmffBoxReaderCreate(cut);
    CHECK(!prIsobmffBoxReaderNext(&reader, &found));
    CHECK(reader.invalid);
}

TEST_CASE("a file type has its major brand and its compatible brands") {
    Bytes payload;
    putType(payload, "avif");
    put32(payload, 0);
    putType(payload, "mif1");
    putType(payload, "miaf");
    PrIsobmffFileType fileType{};
    REQUIRE(prIsobmffFileTypeRead(payload, &fileType));
    CHECK(fileType.majorBrand == PR_ISOBMFF_TYPE("avif"));
    CHECK(prIsobmffFileTypeHasBrand(&fileType, PR_ISOBMFF_TYPE("avif")));
    CHECK(prIsobmffFileTypeHasBrand(&fileType, PR_ISOBMFF_TYPE("miaf")));
    CHECK(!prIsobmffFileTypeHasBrand(&fileType, PR_ISOBMFF_TYPE("isom")));
    payload.resize(10);
    CHECK(!prIsobmffFileTypeRead(payload, &fileType));
}

TEST_CASE("a movie's sample table resolves to samples with offsets, times, entries and sync") {
    // Five samples in three chunks: two chunks of two samples with the first entry, then one of one with the second.
    const Bytes entryParts[] = {
        visualEntry("avc1", 320, 240, box("avcC", Bytes({1, 0x64, 0, 0x1f}))),
        visualEntry("avc3", 640, 480, Bytes()),
    };
    const uint32_t sizes[] = {10, 20, 30, 40, 50};
    Bytes stsz = full(0, 0);
    put32(stsz, 0);
    stsz.append(table(5, sizes).span());
    const uint32_t times[] = {4, 1000, 1, 2000};
    const uint32_t offsets[] = {1, 1000, 1, 0xfffffc18, 3, 0};
    const uint32_t chunks[] = {1, 2, 1, 3, 1, 2};
    const uint32_t chunkOffsets[] = {100, 500, 900};
    const uint32_t syncs[] = {1, 4};
    const Bytes tables[] = {
        box("stsz", stsz),
        fullBox("stts", 0, 0, table(2, times)),
        fullBox("ctts", 1, 0, table(3, offsets)),
        fullBox("stsc", 0, 0, table(2, chunks)),
        fullBox("stco", 0, 0, table(3, chunkOffsets)),
        fullBox("stss", 0, 0, table(2, syncs)),
        fullBox("sdtp", 0, 0, Bytes({0x20, 0x10, 0x10, 0x20, 0x18})),
    };
    Bytes edit;
    put32(edit, 1);
    put32(edit, 500);
    put32(edit, 1000);
    put32(edit, 0x10000);
    Bytes references;
    put32(references, 7);
    const Bytes extra[] = {box("edts", fullBox("elst", 0, 0, edit)), box("tref", box("auxl", references))};
    const Bytes moov[] = {mvhd(1000, 9000), trak(1, "vide", 30000, cat(entryParts), 2, cat(tables), cat(extra))};
    Bytes payload = cat(moov);

    PrIsobmffMovie* movie = nullptr;
    REQUIRE(prIsobmffMovieCreate(blobOf(payload), nullptr, &movie) == PrStatus_Ok);
    const PrIsobmffMovieInfo* info = prIsobmffMovieInfo(movie);
    CHECK(info->timescale == 1000);
    CHECK(info->duration == 9000);
    CHECK(!info->fragmented);
    REQUIRE(prIsobmffMovieTrackCount(movie) == 1);
    CHECK(prIsobmffMovieFindTrack(movie, 1) == 0);
    CHECK(prIsobmffMovieFindTrack(movie, 2) == kPrIsobmffTrackMissing);

    const PrIsobmffTrack* track = prIsobmffMovieTrack(movie, 0);
    CHECK(track->id == 1);
    CHECK(track->handler == PR_ISOBMFF_TYPE("vide"));
    CHECK(track->timescale == 30000);
    CHECK(track->language[0] == 'e');
    CHECK(track->language[2] == 'g');
    CHECK(track->extent.x == 320);
    CHECK(track->matrix[8] == 0x40000000);
    REQUIRE(track->editCount == 1);
    CHECK(track->edits[0].duration == 500);
    CHECK(track->edits[0].mediaTime == 1000);
    CHECK(track->edits[0].rate == 0x10000);
    REQUIRE(track->referenceCount == 1);
    CHECK(track->references[0].type == PR_ISOBMFF_TYPE("auxl"));
    REQUIRE(track->references[0].toCount == 1);
    CHECK(track->references[0].to[0] == 7);

    REQUIRE(track->entryCount == 2);
    const PrIsobmffSampleEntry& entry = track->entries[0];
    CHECK(entry.format == PR_ISOBMFF_TYPE("avc1"));
    CHECK(entry.dataReference == 1);
    CHECK(entry.extent.x == 320);
    CHECK(entry.extent.y == 240);
    CHECK(entry.depth == 24);
    CHECK(entry.box.size == 8 + 78 + 12);
    PrIsobmffBox avcc{};
    REQUIRE(prIsobmffBoxFind(entry.children, PR_ISOBMFF_TYPE("avcC"), &avcc));
    CHECK(avcc.payload.size == 4);
    CHECK(track->entries[1].extent.x == 640);

    REQUIRE(track->sampleCount == 5);
    const PrIsobmffSample* samples = track->samples;
    const uint64_t expectOffsets[] = {100, 110, 500, 530, 900};
    const uint64_t expectTimes[] = {0, 1000, 2000, 3000, 4000};
    const int32_t expectComposition[] = {1000, -1000, 0, 0, 0};
    const uint32_t expectEntries[] = {0, 0, 0, 0, 1};
    for (uint32_t i = 0; i < 5; ++i) {
        CAPTURE(i);
        CHECK(samples[i].offset == expectOffsets[i]);
        CHECK(samples[i].size == sizes[i]);
        CHECK(samples[i].decodeTime == expectTimes[i]);
        CHECK(samples[i].compositionOffset == expectComposition[i]);
        CHECK(samples[i].entry == expectEntries[i]);
    }
    CHECK(samples[4].duration == 2000);
    CHECK(prIsobmffSampleIsSync(&samples[0]));
    CHECK(!prIsobmffSampleIsSync(&samples[1]));
    CHECK(prIsobmffSampleIsSync(&samples[3]));
    CHECK(((samples[0].flags >> PrIsobmffSampleFlag_DependsOnShift) & PrIsobmffSampleFlag_PairMask) == 2);
    CHECK(((samples[1].flags >> PrIsobmffSampleFlag_DependsOnShift) & PrIsobmffSampleFlag_PairMask) == 1);
    CHECK(((samples[4].flags >> PrIsobmffSampleFlag_DependedOnShift) & PrIsobmffSampleFlag_PairMask) == 2);
    prIsobmffMovieDestroy(movie);
}

TEST_CASE("a movie's tables that disagree are invalid, and a table past the limits is refused") {
    const uint32_t chunks[] = {1, 1, 1};
    const uint32_t chunkOffsets[] = {0};
    auto tables = [&](uint32_t sampleCount, uint32_t timeCount) {
        Bytes stsz = full(0, 0);
        put32(stsz, 4);
        put32(stsz, sampleCount);
        const uint32_t times[] = {timeCount, 1};
        const Bytes parts[] = {
            box("stsz", stsz),
            fullBox("stts", 0, 0, table(1, times)),
            fullBox("stsc", 0, 0, table(1, chunks)),
            fullBox("stco", 0, 0, table(1, chunkOffsets)),
        };
        return cat(parts);
    };
    auto create = [&](const Bytes& sampleTables, const PrIsobmffLimits* limits) {
        const Bytes moov[] =
            {mvhd(1000, 0), trak(1, "vide", 1000, visualEntry("av01", 8, 8, Bytes()), 1, sampleTables)};
        PrIsobmffMovie* movie = nullptr;
        PrStatus status = prIsobmffMovieCreate(blobOf(cat(moov)), limits, &movie);
        CHECK((movie != nullptr) == (status == PrStatus_Ok));
        prIsobmffMovieDestroy(movie);
        return status;
    };
    // The one chunk holds a sample per chunk, which leaves the second sample in none.
    CHECK(create(tables(2, 2), nullptr) == PrStatus_InvalidData);
    CHECK(create(tables(1, 1), nullptr) == PrStatus_Ok);
    CHECK(create(tables(2, 1), nullptr) == PrStatus_InvalidData);
    // A fixed size describes any number of samples in a few bytes.
    PrIsobmffLimits limits{.workingBytes = 1 << 16};
    CHECK(create(tables(1 << 20, 1 << 20), &limits) == PrStatus_Limit);
}

TEST_CASE("a movie holds no more than its limits, however much its boxes expand") {
    // An entry of a handler that the reader does not know takes 16 bytes of the box, and several times that read.
    constexpr uint32_t kEntries = 4096;
    Bytes entries;
    for (uint32_t i = 0; i < kEntries; ++i) {
        Bytes fields(6);
        put16(fields, 1);
        entries.append(box("text", fields).span());
    }
    const Bytes moov[] = {mvhd(1000, 0), trak(1, "text", 1000, entries, kEntries, Bytes())};
    const Bytes payload = cat(moov);
    auto create = [&](uint64_t workingBytes, uint64_t* held) {
        const PrIsobmffLimits limits{.workingBytes = workingBytes};
        PrIsobmffMovie* movie = nullptr;
        const PrStatus status = prIsobmffMovieCreate(blobOf(payload), &limits, &movie);
        *held = movie != nullptr ? prIsobmffMovieWorkingBytes(movie) : 0;
        prIsobmffMovieDestroy(movie);
        return status;
    };
    uint64_t held = 0;
    REQUIRE(create(prIsobmffLimitsDefault().workingBytes, &held) == PrStatus_Ok);
    CHECK(held > 2 * payload.count());
    uint64_t within = 0;
    CHECK(create(held, &within) == PrStatus_Ok);
    CHECK(within <= held);
    CHECK(create(2 * payload.count(), &within) == PrStatus_Limit);
}

TEST_CASE("each track of a movie has its own samples") {
    auto tables = [&](uint32_t sampleCount, uint32_t size, uint32_t chunkOffset) {
        Bytes stsz = full(0, 0);
        put32(stsz, size);
        put32(stsz, sampleCount);
        const uint32_t times[] = {sampleCount, 1};
        const uint32_t chunks[] = {1, sampleCount, 1};
        const uint32_t chunkOffsets[] = {chunkOffset};
        const Bytes parts[] = {
            box("stsz", stsz),
            fullBox("stts", 0, 0, table(1, times)),
            fullBox("stsc", 0, 0, table(1, chunks)),
            fullBox("stco", 0, 0, table(1, chunkOffsets)),
        };
        return cat(parts);
    };
    const Bytes moov[] = {
        mvhd(1000, 0),
        trak(1, "pict", 1000, visualEntry("av01", 8, 8, Bytes()), 1, tables(2, 10, 100)),
        trak(2, "auxv", 1000, visualEntry("av01", 8, 8, Bytes()), 1, tables(3, 4, 200)),
    };
    PrIsobmffMovie* movie = nullptr;
    REQUIRE(prIsobmffMovieCreate(blobOf(cat(moov)), nullptr, &movie) == PrStatus_Ok);
    REQUIRE(prIsobmffMovieTrackCount(movie) == 2);
    const PrIsobmffTrack* color = prIsobmffMovieTrack(movie, 0);
    const PrIsobmffTrack* alpha = prIsobmffMovieTrack(movie, 1);
    REQUIRE(color->sampleCount == 2);
    REQUIRE(alpha->sampleCount == 3);
    CHECK(color->samples[1].offset == 110);
    CHECK(color->samples[1].decodeTime == 1);
    CHECK(alpha->samples[0].offset == 200);
    CHECK(alpha->samples[2].offset == 208);
    CHECK(alpha->samples[2].size == 4);
    CHECK(alpha->samples[2].decodeTime == 2);
    prIsobmffMovieDestroy(movie);
}

TEST_CASE("an audio sample entry has its channels and rate, and QuickTime's version 1 its longer fields") {
    Bytes esds = fullBox("esds", 0, 0, Bytes({3, 0}));
    Bytes stsz = full(0, 0);
    put32(stsz, 0);
    put32(stsz, 0);
    const Bytes tables[] = {
        box("stsz", stsz),
        fullBox("stts", 0, 0, table(0, Span<const uint32_t>())),
        fullBox("stsc", 0, 0, table(0, Span<const uint32_t>())),
        fullBox("stco", 0, 0, table(0, Span<const uint32_t>())),
    };
    Bytes quickTime = audioEntry(6, 48000, Bytes());
    // Version 1, at the start of the fields, adds 16 bytes before the boxes.
    quickTime[8 + 8] = 0;
    quickTime[8 + 9] = 1;
    const Bytes rest[] = {Bytes(16), esds};
    quickTime.append(cat(rest).span());
    quickTime[3] = uint8_t(quickTime.count());
    const Bytes entries[] = {audioEntry(2, 44100, esds), quickTime};
    const Bytes moov[] = {mvhd(1000, 0), trak(2, "soun", 44100, cat(entries), 2, cat(tables))};
    PrIsobmffMovie* movie = nullptr;
    REQUIRE(prIsobmffMovieCreate(blobOf(cat(moov)), nullptr, &movie) == PrStatus_Ok);
    const PrIsobmffTrack* track = prIsobmffMovieTrack(movie, 0);
    CHECK(track->sampleCount == 0);
    REQUIRE(track->entryCount == 2);
    for (uint32_t i = 0; i < 2; ++i) {
        const PrIsobmffSampleEntry& entry = track->entries[i];
        CHECK(entry.format == PR_ISOBMFF_TYPE("mp4a"));
        PrIsobmffBox found{};
        CHECK(prIsobmffBoxFind(entry.children, PR_ISOBMFF_TYPE("esds"), &found));
    }
    CHECK(track->entries[0].channels == 2);
    CHECK(track->entries[0].sampleBits == 16);
    CHECK(track->entries[0].sampleRate == 44100);
    CHECK(track->entries[1].channels == 6);
    CHECK(track->entries[1].sampleRate == 48000);
    prIsobmffMovieDestroy(movie);
}

TEST_CASE("a movie fragment's runs resolve to samples from their bases, and continue each track's decode time") {
    Bytes moov = fragmentedMovie();
    PrIsobmffMovie* movie = nullptr;
    REQUIRE(prIsobmffMovieCreate(blobOf(moov), nullptr, &movie) == PrStatus_Ok);
    CHECK(prIsobmffMovieInfo(movie)->fragmented);
    CHECK(prIsobmffMovieInfo(movie)->fragmentDuration == 60000);
    CHECK(prIsobmffMovieTrack(movie, 1)->defaults.duration == 1024);
    PrIsobmffFragmentReader* reader = prIsobmffFragmentReaderCreate(movie, nullptr);

    // The video track fragment's moof is its base, and its run gives a data offset, the first sample's flags, and each
    // sample's size and composition offset. The audio track fragment has no base, so its data follows the video's, and
    // no tfdt, so it starts where the reader left the track.
    Bytes mfhd;
    put32(mfhd, 9);
    Bytes videoHeader;
    put32(videoHeader, 1);
    Bytes videoTime;
    put64(videoTime, 180000);
    Bytes videoRun;
    put32(videoRun, 2);
    put32(videoRun, 200);
    put32(videoRun, 0);
    put32(videoRun, 100);
    put32(videoRun, 3000);
    put32(videoRun, 50);
    put32(videoRun, uint32_t(-3000));
    Bytes audioHeader;
    put32(audioHeader, 2);
    Bytes audioRun;
    put32(audioRun, 3);
    const Bytes videoTraf[] = {
        fullBox("tfhd", 0, 0x20000, videoHeader),
        fullBox("tfdt", 1, 0, videoTime),
        fullBox("trun", 1, 0x1 | 0x4 | 0x200 | 0x800, videoRun),
    };
    const Bytes audioTraf[] = {fullBox("tfhd", 0, 0, audioHeader), fullBox("trun", 0, 0, audioRun)};
    const Bytes moof[] = {fullBox("mfhd", 0, 0, mfhd), box("traf", cat(videoTraf)), box("traf", cat(audioTraf))};
    Bytes payload = cat(moof);
    prIsobmffFragmentReaderSetDecodeTime(reader, 1, 4096);
    REQUIRE(prIsobmffFragmentReaderRead(reader, payload, 1000) == PrStatus_Ok);
    CHECK(prIsobmffFragmentReaderSequence(reader) == 9);
    REQUIRE(prIsobmffFragmentReaderTrackCount(reader) == 2);

    const PrIsobmffFragmentTrack* video = prIsobmffFragmentReaderTrack(reader, 0);
    CHECK(video->track == 0);
    REQUIRE(video->sampleCount == 2);
    CHECK(video->samples[0].offset == 1200);
    CHECK(video->samples[0].size == 100);
    CHECK(video->samples[0].decodeTime == 180000);
    CHECK(video->samples[0].duration == 3000);
    CHECK(video->samples[0].compositionOffset == 3000);
    CHECK(prIsobmffSampleIsSync(&video->samples[0]));
    CHECK(video->samples[1].offset == 1300);
    CHECK(video->samples[1].decodeTime == 183000);
    CHECK(video->samples[1].compositionOffset == -3000);
    CHECK(!prIsobmffSampleIsSync(&video->samples[1]));

    const PrIsobmffFragmentTrack* audio = prIsobmffFragmentReaderTrack(reader, 1);
    CHECK(audio->track == 1);
    REQUIRE(audio->sampleCount == 3);
    CHECK(audio->samples[0].offset == 1350);
    CHECK(audio->samples[2].offset == 1364);
    CHECK(audio->samples[0].decodeTime == 4096);
    CHECK(audio->samples[2].decodeTime == 4096 + 2048);

    // A track fragment of a track that the movie does not have is invalid, and a fragment that fails leaves the decode
    // times as they were, though its audio came before the failure.
    Bytes unknown;
    put32(unknown, 5);
    const Bytes stray[] = {
        fullBox("mfhd", 0, 0, mfhd),
        box("traf", cat(audioTraf)),
        box("traf", fullBox("tfhd", 0, 0, unknown)),
    };
    CHECK(prIsobmffFragmentReaderRead(reader, cat(stray), 0) == PrStatus_InvalidData);
    CHECK(prIsobmffFragmentReaderTrackCount(reader) == 0);

    // The next fragment's audio continues where the last that was read ended.
    REQUIRE(prIsobmffFragmentReaderRead(reader, payload, 0) == PrStatus_Ok);
    CHECK(prIsobmffFragmentReaderTrack(reader, 1)->samples[0].decodeTime == 4096 + 3072);
    CHECK(prIsobmffFragmentReaderTrack(reader, 0)->samples[0].offset == 200);
    prIsobmffFragmentReaderDestroy(reader);
    prIsobmffMovieDestroy(movie);
}

TEST_CASE("a meta's items have their information, locations, references and properties") {
    Bytes ftyp;
    putType(ftyp, "avif");
    put32(ftyp, 0);
    putType(ftyp, "mif1");
    const Bytes head[] = {box("ftyp", ftyp), imageMeta(0)};
    // The item data follows the meta box: its offset depends on the meta's size, which the offset does not change.
    uint32_t dataAt = uint32_t(cat(head).count()) + 8;
    const Bytes parts[] = {
        box("ftyp", ftyp), imageMeta(dataAt), box("mdat", Bytes({1, 2, 3, 4, 5, 6, 7, 8, 0, 0, 11, 12, 13})),
    };
    Bytes file = cat(parts);
    BlobRef whole = blobOf(file);
    PrByteView metaBytes = payloadOf(file, "meta");
    BlobRef metaPayload = BlobRef::adopt(prBlobSlice(whole, uint64_t(metaBytes.data - file.data()), metaBytes.size));

    PrIsobmffMeta* meta = nullptr;
    REQUIRE(prIsobmffMetaCreate(metaPayload, nullptr, &meta) == PrStatus_Ok);
    CHECK(prIsobmffMetaHandler(meta) == PR_ISOBMFF_TYPE("pict"));
    CHECK(prIsobmffMetaPrimaryItem(meta) == 1);
    REQUIRE(prIsobmffMetaItemCount(meta) == 4);
    CHECK(prIsobmffMetaFindItem(meta, 3) == 2);
    CHECK(prIsobmffMetaFindItem(meta, 5) == kPrIsobmffItemMissing);

    const PrIsobmffItem* primary = prIsobmffMetaItem(meta, 0);
    CHECK(primary->type == PR_ISOBMFF_TYPE("av01"));
    CHECK(!primary->hidden);
    CHECK(prIsobmffMetaItem(meta, 1)->hidden);
    CHECK(prIsobmffMetaItem(meta, 1)->construction == PrIsobmffConstruction_Idat);
    REQUIRE(primary->associationCount == 2);
    PrIsobmffBox property{};
    bool essential = true;
    REQUIRE(prIsobmffMetaFindProperty(meta, 0, PR_ISOBMFF_TYPE("ispe"), &property, &essential));
    CHECK(!essential);
    CHECK(property.payload.size == 12);
    REQUIRE(prIsobmffMetaFindProperty(meta, 0, PR_ISOBMFF_TYPE("av1C"), &property, &essential));
    CHECK(essential);
    CHECK(!prIsobmffMetaFindProperty(meta, 2, PR_ISOBMFF_TYPE("ispe"), &property, nullptr));
    CHECK(prIsobmffMetaPropertyCount(meta) == 2);

    PrIsobmffReference reference{};
    REQUIRE(prIsobmffMetaFindReference(meta, PR_ISOBMFF_TYPE("cdsc"), 2, &reference));
    REQUIRE(reference.toCount == 1);
    CHECK(reference.to[0] == 1);
    CHECK(!prIsobmffMetaFindReference(meta, PR_ISOBMFF_TYPE("cdsc"), 1, &reference));
    CHECK(prIsobmffMetaReferenceCount(meta) == 2);

    // An item of one extent is a slice of the blob that holds it: the file's, or the meta's for its idat box.
    const PrBlob* item = nullptr;
    REQUIRE(prIsobmffMetaItemBlob(meta, 0, whole, &item) == PrStatus_Ok);
    CHECK(prBlobBytes(item) == PrByteView(Bytes({1, 2, 3, 4, 5, 6})));
    CHECK(prBlobBytes(item).data == prBlobBytes(whole).data + dataAt);
    prBlobRelease(item);
    REQUIRE(prIsobmffMetaItemBlob(meta, 1, whole, &item) == PrStatus_Ok);
    CHECK(prBlobBytes(item) == PrByteView(Bytes({'E', 'x', 'f'})));
    PrByteView payload = prBlobBytes(metaPayload);
    CHECK(prBlobBytes(item).data > payload.data);
    CHECK(prBlobBytes(item).data < payload.data + payload.size);
    prBlobRelease(item);

    // Two extents are copied into one blob.
    REQUIRE(prIsobmffMetaItemBlob(meta, 2, whole, &item) == PrStatus_Ok);
    CHECK(prBlobBytes(item) == PrByteView(Bytes({7, 8, 11, 12, 13})));
    prBlobRelease(item);

    // A constructed item takes bytes 1 to 4 of item 3, across its extents, and then all of item 2.
    REQUIRE(prIsobmffMetaItemBlob(meta, 3, whole, &item) == PrStatus_Ok);
    CHECK(prBlobBytes(item) == PrByteView(Bytes({8, 11, 12, 'E', 'x', 'f'})));
    prBlobRelease(item);

    // A file whose bytes stop before an item's is truncated, and the idat box is not.
    BlobRef start = blobOf(PrByteView{file.data(), dataAt + 3});
    CHECK(prIsobmffMetaItemBlob(meta, 0, start, &item) == PrStatus_Truncated);
    CHECK(item == nullptr);
    REQUIRE(prIsobmffMetaItemBlob(meta, 1, start, &item) == PrStatus_Ok);
    prBlobRelease(item);

    // The meta keeps what it read after the blob that it was created from is released.
    metaPayload = BlobRef();
    CHECK(prIsobmffMetaItem(meta, 0)->associationCount == 2);
    REQUIRE(prIsobmffMetaItemBlob(meta, 1, whole, &item) == PrStatus_Ok);
    CHECK(prBlobBytes(item) == PrByteView(Bytes({'E', 'x', 'f'})));
    prBlobRelease(item);
    prIsobmffMetaDestroy(meta);
}

TEST_CASE("constructed items take as long to walk as their meta's limits allow, however they nest") {
    BlobRef file = blobOf(PrByteView{});
    const PrBlob* item = nullptr;
    PrIsobmffMeta* meta = nullptr;

    // Seven levels of 64 extents, each of a whole item, would walk 64^7 runs, which is past the limits.
    Bytes whole = chainMeta(7, 64, 0, Bytes({7}));
    REQUIRE(prIsobmffMetaCreate(blobOf(payloadOf(whole, "meta")), nullptr, &meta) == PrStatus_Ok);
    CHECK(prIsobmffMetaItemBlob(meta, 0, file, &item) == PrStatus_Limit);
    CHECK(item == nullptr);
    // A level below its last takes 64 runs of its one byte.
    REQUIRE(prIsobmffMetaItemBlob(meta, 6, file, &item) == PrStatus_Ok);
    CHECK(prBlobBytes(item).size == 64);
    prBlobRelease(item);
    prIsobmffMetaDestroy(meta);

    // An extent of the first byte stops its walk once it has it, so the same nesting takes one byte at each level.
    Bytes first = chainMeta(7, 64, 1, Bytes({5, 6}));
    REQUIRE(prIsobmffMetaCreate(blobOf(payloadOf(first, "meta")), nullptr, &meta) == PrStatus_Ok);
    REQUIRE(prIsobmffMetaItemBlob(meta, 0, file, &item) == PrStatus_Ok);
    CHECK(prBlobBytes(item) == PrByteView(Bytes(64, uint8_t(5))));
    prBlobRelease(item);

    // The first of an item's references of a type is the first in the iref box, among references of other types.
    PrIsobmffReference reference{};
    REQUIRE(prIsobmffMetaFindReference(meta, PR_ISOBMFF_TYPE("cdsc"), 1, &reference));
    REQUIRE(reference.toCount == 1);
    CHECK(reference.to[0] == 3);
    REQUIRE(prIsobmffMetaFindReference(meta, PR_ISOBMFF_TYPE("iloc"), 1, &reference));
    CHECK(reference.to[0] == 2);
    CHECK(!prIsobmffMetaFindReference(meta, PR_ISOBMFF_TYPE("cdsc"), 2, &reference));
    CHECK(!prIsobmffMetaFindReference(meta, PR_ISOBMFF_TYPE("dimg"), 1, &reference));
    CHECK(prIsobmffMetaWorkingBytes(meta) > prIsobmffMetaItemCount(meta) * sizeof(PrIsobmffItem));
    prIsobmffMetaDestroy(meta);
}

TEST_CASE("a meta whose properties or items break the format is invalid") {
    Bytes ipma;
    put32(ipma, 1);
    put16(ipma, 1);
    ipma.push(1);
    ipma.push(5);
    Bytes iinf;
    put16(iinf, 1);
    iinf.append(infe(1, "av01").span());
    const Bytes iprp[] = {box("ipco", fullBox("ispe", 0, 0, Bytes(8))), fullBox("ipma", 0, 0, ipma)};
    const Bytes children[] = {hdlr("pict"), fullBox("iinf", 0, 0, iinf), box("iprp", cat(iprp))};
    PrIsobmffMeta* meta = nullptr;
    Bytes invalid = fullBox("meta", 0, 0, cat(children));
    CHECK(prIsobmffMetaCreate(blobOf(payloadOf(invalid, "meta")), nullptr, &meta) == PrStatus_InvalidData);
    CHECK(meta == nullptr);

    Bytes twice;
    put16(twice, 2);
    twice.append(infe(1, "av01").span());
    twice.append(infe(1, "av01").span());
    const Bytes duplicate[] = {hdlr("pict"), fullBox("iinf", 0, 0, twice)};
    Bytes repeated = fullBox("meta", 0, 0, cat(duplicate));
    CHECK(prIsobmffMetaCreate(blobOf(payloadOf(repeated, "meta")), nullptr, &meta) == PrStatus_InvalidData);
}

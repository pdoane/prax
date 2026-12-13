// The ISO base media file format (ISO/IEC 14496-12): its boxes, the tracks of a movie and their samples, movie
// fragments, and the items of a meta box.

#include "pr/isobmff.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/blob.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/min_max.h"
#include "pr/raw_array.h"
#include "pr/sort.h"

namespace pr_impl {

namespace {

constexpr uint32_t fourCc(const char (&code)[5]) {
    return PR_ISOBMFF_TYPE(code);
}

// Reads big-endian fields from a span, and remembers whether any read ran past its end. A read past the end returns
// zero and reads nothing more.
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
    uint64_t read64() {
        if (!has(8))
            return 0;
        uint64_t value = prMemReadBeU64(data + at);
        at += 8;
        return value;
    }

    // Reads an unsigned integer of `bytes` bytes: 0, 2, 4 or 8, as an iloc box sizes its fields.
    uint64_t readSized(uint32_t bytes) {
        switch (bytes) {
            case 0: return 0;
            case 2: return read16();
            case 4: return read32();
            case 8: return read64();
        }
        ok = false;
        return 0;
    }

    void skip(size_t count) {
        if (has(count))
            at += count;
    }

    // Reads a string that ends at a NUL byte, or at the span's end without one. The view excludes the NUL.
    PrStringView text() {
        if (!ok)
            return PrStringView{};
        size_t start = at;
        while (at < size && data[at] != 0)
            ++at;
        PrStringView view{reinterpret_cast<const char*>(data + start), at - start};
        if (at < size)
            ++at;
        return view;
    }

    PrByteView rest() const { return ok ? PrByteView{data + at, size - at} : PrByteView{}; }
    size_t left() const { return ok ? size - at : 0; }
};

Reader readerOf(PrByteView bytes) {
    return Reader{.data = bytes.data, .size = bytes.size, .at = 0, .ok = true};
}

// Returns a reader of a full box's fields, and its version and flags.
Reader fullReader(PrByteView payload, uint8_t* version, uint32_t* flags) {
    Reader r = readerOf(payload);
    uint32_t head = r.read32();
    *version = uint8_t(head >> 24);
    *flags = head & 0xffffff;
    return r;
}

// Returns true if `count` more items of `itemBytes` each fit in the bytes that the reader has left. A count that a box
// gives is checked so before anything is sized from it.
bool fits(const Reader& r, uint64_t count, uint64_t itemBytes) {
    return r.ok && count <= r.left() / itemBytes;
}

// The bytes that `count` items of `itemBytes` each take, or UINT64_MAX past what a limit can allow.
uint64_t bytesOf(uint64_t count, uint64_t itemBytes) {
    return count > UINT64_MAX / itemBytes ? UINT64_MAX : count * itemBytes;
}

// Grows `array` to hold `more` elements past its count, as RawArray grows, if the growth takes no more than `room`
// bytes. Returns false, and grows nothing, if it does not. An owner whose arrays all grow through it holds no more than
// its limit.
template <typename T>
bool reserveWithin(RawArray<T>& array, uint64_t more, uint64_t room) {
    const uint64_t needed = uint64_t(array.count) + more;
    if (needed <= array.capacity)
        return true;
    if (needed >= kArrayMaxGrowth)
        return false;
    const uint64_t doubled = array.capacity != 0 ? 2 * uint64_t(array.capacity) : arrayInitialCapacity<T>();
    const uint64_t capacity = min(max(needed, doubled), uint64_t(kArrayMaxGrowth - 1));
    if (bytesOf(capacity - array.capacity, sizeof(T)) > room)
        return false;
    array.reserveExact(uint32_t(capacity));
    return true;
}

// Finds the first child of `type` in a box's payload. Returns the null view if there is none.
PrByteView childOf(PrByteView payload, uint32_t type) {
    PrIsobmffBox box{};
    return prIsobmffBoxFind(payload, type, &box) ? box.payload : PrByteView{};
}

// ---------------------------------------------------------------------------------------------------------------------
// Movies

// The ranges of a movie's arrays that a track's lists are, until the arrays stop growing.
struct TrackRanges {
    uint32_t editsAt;
    uint32_t entriesAt;
    uint32_t referencesAt;
    uint32_t samplesAt;
};

struct IsobmffMovie {
    PrIsobmffMovieInfo info;
    const PrBlob* blob;                           // the moov box's payload, which the views are of
    RawArray<PrIsobmffTrack> tracks;
    RawArray<TrackRanges> ranges;           // by track
    RawArray<PrIsobmffEdit> edits;
    RawArray<PrIsobmffSampleEntry> entries;
    RawArray<PrIsobmffReference> references;
    RawArray<uint32_t> referenceIds;
    RawArray<PrIsobmffSample> samples;
    uint64_t workingBytes;                  // the most that the movie may hold
};

// The bytes that the movie holds: its own, and its arrays' storage.
uint64_t movieHeld(const IsobmffMovie* movie) {
    return sizeof(IsobmffMovie) + movie->tracks.capacityBytes() + movie->ranges.capacityBytes() +
        movie->edits.capacityBytes() + movie->entries.capacityBytes() + movie->references.capacityBytes() +
        movie->referenceIds.capacityBytes() + movie->samples.capacityBytes();
}

// Grows `array`, one of the movie's, to hold `more` elements past its count, if the growth fits the movie's limit.
// Every array of the movie grows through it, so the movie never holds more than its limit.
template <typename T>
bool movieReserve(IsobmffMovie* movie, RawArray<T>& array, uint64_t more) {
    return reserveWithin(array, more, movie->workingBytes - movieHeld(movie));
}

uint32_t movieFindTrack(const IsobmffMovie* movie, uint32_t id) {
    for (uint32_t i = 0; i < movie->tracks.count; ++i) {
        if (movie->tracks.data[i].id == id)
            return i;
    }
    return kPrIsobmffTrackMissing;
}

// Reads an edts box's edit list into the movie. Returns InvalidData for a list that breaks the format, and Limit past
// the movie's limit.
PrStatus readEdits(IsobmffMovie* movie, PrByteView edts) {
    PrByteView elst = childOf(edts, fourCc("elst"));
    if (elst.data == nullptr)
        return PrStatus_Ok;
    uint8_t version = 0;
    uint32_t flags = 0;
    Reader r = fullReader(elst, &version, &flags);
    uint32_t count = r.read32();
    if (!fits(r, count, version == 1 ? 20 : 12))
        return PrStatus_InvalidData;
    if (!movieReserve(movie, movie->edits, count))
        return PrStatus_Limit;
    for (uint32_t i = 0; i < count; ++i) {
        PrIsobmffEdit edit{};
        edit.duration = version == 1 ? r.read64() : r.read32();
        edit.mediaTime = version == 1 ? int64_t(r.read64()) : int64_t(int32_t(r.read32()));
        edit.rate = int32_t(r.read32());
        movie->edits.push(edit);
    }
    return r.ok ? PrStatus_Ok : PrStatus_InvalidData;
}

// Reads a sample entry box into `entry`: the fields that the track's handler gives it, and where its child boxes start.
// `isoVersion` is the stsd box's version, which says whether an audio entry's version is ISO/IEC 14496-12's or the
// QuickTime file format's.
bool readSampleEntry(const PrIsobmffBox& box, uint32_t handler, uint8_t isoVersion, PrIsobmffSampleEntry* entry) {
    *entry = PrIsobmffSampleEntry{.format = box.type, .box = box.bytes};
    Reader r = readerOf(box.payload);
    r.skip(6);
    entry->dataReference = r.read16();
    if (handler == fourCc("vide") || handler == fourCc("pict") || handler == fourCc("auxv")) {
        r.skip(16);
        uint32_t width = r.read16();
        uint32_t height = r.read16();
        r.skip(14 + 32);
        entry->depth = r.read16();
        r.skip(2);
        entry->extent = PrUVec2{width, height};
    } else if (handler == fourCc("soun")) {
        uint16_t version = r.read16();
        r.skip(6);
        entry->channels = r.read16();
        entry->sampleBits = r.read16();
        r.skip(4);
        entry->sampleRate = double(r.read32()) / 65536.0;
        if (isoVersion == 0 && version == 1) {
            // QuickTime's version 1 adds four fields of the packets' layout.
            r.skip(16);
        } else if (isoVersion == 0 && version == 2) {
            // QuickTime's version 2 gives the rate as a double and the channels in 32 bits.
            r.skip(4);
            uint64_t rate = r.read64();
            double value = 0;
            prMemCopy(&value, &rate, sizeof(value));
            entry->sampleRate = value;
            entry->channels = r.read32();
            r.skip(4);
            entry->sampleBits = r.read32();
            r.skip(12);
        }
    } else {
        // A handler that this reader does not know has fields of its own before its boxes, which are left unread.
        return r.ok;
    }
    if (!r.ok)
        return false;
    entry->children = r.rest();
    return true;
}

// Reads an stsd box's entries into the movie. Returns InvalidData for entries that break the format, and Limit past the
// movie's limit.
PrStatus readSampleEntries(IsobmffMovie* movie, PrByteView stsd, uint32_t handler) {
    uint8_t version = 0;
    uint32_t flags = 0;
    Reader r = fullReader(stsd, &version, &flags);
    uint32_t count = r.read32();
    if (!r.ok)
        return PrStatus_InvalidData;
    PrIsobmffBoxReader boxes = prIsobmffBoxReaderCreate(r.rest());
    PrIsobmffBox box{};
    uint32_t read = 0;
    while (read < count && prIsobmffBoxReaderNext(&boxes, &box)) {
        PrIsobmffSampleEntry entry{};
        if (!readSampleEntry(box, handler, version, &entry))
            return PrStatus_InvalidData;
        if (!movieReserve(movie, movie->entries, 1))
            return PrStatus_Limit;
        movie->entries.push(entry);
        ++read;
    }
    return !boxes.invalid && read == count && count != 0 ? PrStatus_Ok : PrStatus_InvalidData;
}

// Reads a tref box's references into the movie. Returns InvalidData for boxes that break the format, and Limit past the
// movie's limit.
PrStatus readTrackReferences(IsobmffMovie* movie, PrByteView tref) {
    PrIsobmffBoxReader boxes = prIsobmffBoxReaderCreate(tref);
    PrIsobmffBox box{};
    while (prIsobmffBoxReaderNext(&boxes, &box)) {
        Reader r = readerOf(box.payload);
        uint32_t count = uint32_t(box.payload.size / 4);
        uint32_t at = movie->referenceIds.count;
        if (!movieReserve(movie, movie->referenceIds, count) || !movieReserve(movie, movie->references, 1))
            return PrStatus_Limit;
        for (uint32_t i = 0; i < count; ++i)
            movie->referenceIds.push(r.read32());
        // The IDs are offsets into referenceIds until the arrays stop growing.
        movie->references.push(PrIsobmffReference{
            .type = box.type,
            .toCount = count,
            .to = reinterpret_cast<const uint32_t*>(uintptr_t(at)),
        });
    }
    return boxes.invalid ? PrStatus_InvalidData : PrStatus_Ok;
}

// The sample table boxes of a track (ISO/IEC 14496-12, 8.5 to 8.7).
struct SampleTables {
    PrByteView stsz;                // or stz2
    bool compact;                   // the sizes are an stz2 box's
    PrByteView stts;
    PrByteView ctts;
    PrByteView stsc;
    PrByteView stco;                // or co64
    bool wide;                      // the chunk offsets are a co64 box's
    PrByteView stss;
    PrByteView sdtp;
};

// Reads a track's sample table into the movie's samples. Returns InvalidData for tables that disagree and Limit past
// the movie's limit.
PrStatus readSamples(IsobmffMovie* movie, const SampleTables& tables, uint32_t entryCount, uint32_t* count) {
    *count = 0;
    if (tables.stsz.data == nullptr && tables.stts.data == nullptr)
        return PrStatus_Ok;
    if (tables.stsz.data == nullptr || tables.stts.data == nullptr || tables.stsc.data == nullptr || tables.stco.data == nullptr)
        return PrStatus_InvalidData;
    uint8_t version = 0;
    uint32_t flags = 0;

    // The sizes.
    Reader sizes = fullReader(tables.stsz, &version, &flags);
    uint32_t fixedSize = 0;
    uint32_t fieldBits = 32;
    if (tables.compact) {
        sizes.skip(3);
        fieldBits = sizes.read8();
        if (fieldBits != 4 && fieldBits != 8 && fieldBits != 16)
            return PrStatus_InvalidData;
    } else {
        fixedSize = sizes.read32();
    }
    uint32_t sampleCount = sizes.read32();
    if (!sizes.ok)
        return PrStatus_InvalidData;
    if (fixedSize == 0 && (sizes.left() * 8) / fieldBits < sampleCount)
        return PrStatus_InvalidData;
    if (sampleCount == 0)
        return PrStatus_Ok;
    if (!movieReserve(movie, movie->samples, sampleCount))
        return PrStatus_Limit;
    uint32_t first = movie->samples.count;
    // Each track appends its samples to those of the tracks before it.
    movie->samples.resize(first + sampleCount);
    PrIsobmffSample* samples = movie->samples.data + first;
    prMemZero(samples, size_t(sampleCount) * sizeof(PrIsobmffSample));
    for (uint32_t i = 0; i < sampleCount; ++i) {
        if (fixedSize != 0) {
            samples[i].size = fixedSize;
        } else if (fieldBits == 32) {
            samples[i].size = sizes.read32();
        } else if (fieldBits == 16) {
            samples[i].size = sizes.read16();
        } else if (fieldBits == 8) {
            samples[i].size = sizes.read8();
        } else {
            uint8_t pair = sizes.data[sizes.at + i / 2];
            samples[i].size = i % 2 == 0 ? pair >> 4 : pair & 15;
        }
    }

    // The decode times and durations.
    Reader times = fullReader(tables.stts, &version, &flags);
    uint32_t timeEntries = times.read32();
    if (!fits(times, timeEntries, 8))
        return PrStatus_InvalidData;
    uint64_t decodeTime = 0;
    uint32_t sample = 0;
    for (uint32_t i = 0; i < timeEntries && sample < sampleCount; ++i) {
        uint32_t run = times.read32();
        uint32_t delta = times.read32();
        for (uint32_t k = 0; k < run && sample < sampleCount; ++k, ++sample) {
            samples[sample].decodeTime = decodeTime;
            samples[sample].duration = delta;
            decodeTime += delta;
        }
    }
    if (sample != sampleCount)
        return PrStatus_InvalidData;

    // The composition offsets. Version 0 declares them unsigned, but writers put negative offsets in them too.
    if (tables.ctts.data != nullptr) {
        Reader offsets = fullReader(tables.ctts, &version, &flags);
        uint32_t offsetEntries = offsets.read32();
        if (!fits(offsets, offsetEntries, 8))
            return PrStatus_InvalidData;
        sample = 0;
        for (uint32_t i = 0; i < offsetEntries && sample < sampleCount; ++i) {
            uint32_t run = offsets.read32();
            int32_t offset = int32_t(offsets.read32());
            for (uint32_t k = 0; k < run && sample < sampleCount; ++k)
                samples[sample++].compositionOffset = offset;
        }
    }

    // The chunks: their offsets, and the samples and entry of each.
    Reader chunks = fullReader(tables.stco, &version, &flags);
    uint32_t chunkCount = chunks.read32();
    uint32_t offsetBytes = tables.wide ? 8 : 4;
    if (!fits(chunks, chunkCount, offsetBytes))
        return PrStatus_InvalidData;
    Reader runs = fullReader(tables.stsc, &version, &flags);
    uint32_t runCount = runs.read32();
    if (!fits(runs, runCount, 12) || runCount == 0)
        return PrStatus_InvalidData;
    sample = 0;
    uint32_t firstChunk = runs.read32();
    uint32_t perChunk = runs.read32();
    uint32_t description = runs.read32();
    if (firstChunk != 1)
        return PrStatus_InvalidData;
    for (uint32_t run = 0; run < runCount && sample < sampleCount; ++run) {
        uint32_t nextChunk = chunkCount + 1;
        uint32_t nextPerChunk = 0;
        uint32_t nextDescription = 0;
        if (run + 1 < runCount) {
            nextChunk = runs.read32();
            nextPerChunk = runs.read32();
            nextDescription = runs.read32();
            if (nextChunk <= firstChunk || nextChunk > chunkCount + 1)
                return PrStatus_InvalidData;
        }
        if (description == 0 || description > entryCount)
            return PrStatus_InvalidData;
        for (uint32_t chunk = firstChunk; chunk < nextChunk && sample < sampleCount; ++chunk) {
            size_t at = chunks.at + size_t(chunk - 1) * offsetBytes;
            uint64_t offset = tables.wide ? prMemReadBeU64(chunks.data + at) : prMemReadBeU32(chunks.data + at);
            for (uint32_t k = 0; k < perChunk && sample < sampleCount; ++k, ++sample) {
                samples[sample].offset = offset;
                samples[sample].entry = description - 1;
                if (offset + samples[sample].size < offset)
                    return PrStatus_InvalidData;
                offset += samples[sample].size;
            }
        }
        firstChunk = nextChunk;
        perChunk = nextPerChunk;
        description = nextDescription;
    }
    if (sample != sampleCount)
        return PrStatus_InvalidData;

    // The sync samples: every one, without an stss box.
    if (tables.stss.data != nullptr) {
        Reader syncs = fullReader(tables.stss, &version, &flags);
        uint32_t syncCount = syncs.read32();
        if (!fits(syncs, syncCount, 4))
            return PrStatus_InvalidData;
        for (uint32_t i = 0; i < sampleCount; ++i)
            samples[i].flags |= PrIsobmffSampleFlag_NonSync;
        for (uint32_t i = 0; i < syncCount; ++i) {
            uint32_t number = syncs.read32();
            if (number != 0 && number <= sampleCount)
                samples[number - 1].flags &= ~uint32_t(PrIsobmffSampleFlag_NonSync);
        }
    }

    // The dependencies, whose bits are those of the sample flags, two places up.
    if (tables.sdtp.data != nullptr) {
        Reader dependencies = fullReader(tables.sdtp, &version, &flags);
        for (uint32_t i = 0; i < sampleCount && dependencies.left() != 0; ++i)
            samples[i].flags |= uint32_t(dependencies.read8()) << PrIsobmffSampleFlag_RedundancyShift;
    }
    *count = sampleCount;
    return PrStatus_Ok;
}

// Reads a trak box into the movie.
PrStatus readTrack(IsobmffMovie* movie, PrByteView trak) {
    PrIsobmffTrack track{};
    TrackRanges ranges{
        .editsAt = movie->edits.count,
        .entriesAt = movie->entries.count,
        .referencesAt = movie->references.count,
        .samplesAt = movie->samples.count,
    };
    PrByteView tkhd = childOf(trak, fourCc("tkhd"));
    PrByteView mdia = childOf(trak, fourCc("mdia"));
    if (tkhd.data == nullptr || mdia.data == nullptr)
        return PrStatus_InvalidData;

    uint8_t version = 0;
    Reader header = fullReader(tkhd, &version, &track.headerFlags);
    header.skip(version == 1 ? 16 : 8);
    track.id = header.read32();
    header.skip(4 + (version == 1 ? 8 : 4) + 8);
    track.layer = int16_t(header.read16());
    track.alternateGroup = header.read16();
    header.skip(4);
    for (int32_t& value : track.matrix)
        value = int32_t(header.read32());
    track.extent = PrVec2{float(header.read32()) / 65536.0f, float(header.read32()) / 65536.0f};
    if (!header.ok || track.id == 0)
        return PrStatus_InvalidData;

    PrByteView mdhd = childOf(mdia, fourCc("mdhd"));
    PrByteView hdlr = childOf(mdia, fourCc("hdlr"));
    uint32_t flags = 0;
    Reader media = fullReader(mdhd, &version, &flags);
    media.skip(version == 1 ? 16 : 8);
    track.timescale = media.read32();
    track.duration = version == 1 ? media.read64() : media.read32();
    if (track.duration == (version == 1 ? UINT64_MAX : UINT32_MAX))
        track.duration = 0;
    // The language is three letters of five bits each, offset from 0x60 (ISO/IEC 14496-12, 8.4.2.3).
    uint16_t language = media.read16();
    for (int i = 0; i < 3; ++i)
        track.language[i] = char(((language >> (10 - 5 * i)) & 31) + 0x60);
    Reader handler = fullReader(hdlr, &version, &flags);
    handler.skip(4);
    track.handler = handler.read32();
    if (mdhd.data == nullptr || hdlr.data == nullptr || !media.ok || !handler.ok || track.timescale == 0)
        return PrStatus_InvalidData;

    PrByteView edts = childOf(trak, fourCc("edts"));
    PrStatus status = edts.data != nullptr ? readEdits(movie, edts) : PrStatus_Ok;
    if (status != PrStatus_Ok)
        return status;
    PrByteView tref = childOf(trak, fourCc("tref"));
    status = tref.data != nullptr ? readTrackReferences(movie, tref) : PrStatus_Ok;
    if (status != PrStatus_Ok)
        return status;

    PrByteView minf = childOf(mdia, fourCc("minf"));
    PrByteView stbl = minf.data != nullptr ? childOf(minf, fourCc("stbl")) : minf;
    PrByteView stsd = stbl.data != nullptr ? childOf(stbl, fourCc("stsd")) : stbl;
    if (stsd.data == nullptr)
        return PrStatus_InvalidData;
    status = readSampleEntries(movie, stsd, track.handler);
    if (status != PrStatus_Ok)
        return status;

    SampleTables tables{};
    PrIsobmffBoxReader boxes = prIsobmffBoxReaderCreate(stbl);
    PrIsobmffBox box{};
    while (prIsobmffBoxReaderNext(&boxes, &box)) {
        switch (box.type) {
            case fourCc("stsz"): tables.stsz = box.payload; break;
            case fourCc("stz2"):
                tables.stsz = box.payload;
                tables.compact = true;
                break;
            case fourCc("stts"): tables.stts = box.payload; break;
            case fourCc("ctts"): tables.ctts = box.payload; break;
            case fourCc("stsc"): tables.stsc = box.payload; break;
            case fourCc("stco"): tables.stco = box.payload; break;
            case fourCc("co64"):
                tables.stco = box.payload;
                tables.wide = true;
                break;
            case fourCc("stss"): tables.stss = box.payload; break;
            case fourCc("sdtp"): tables.sdtp = box.payload; break;
        }
    }
    if (boxes.invalid)
        return PrStatus_InvalidData;
    uint32_t entryCount = movie->entries.count - ranges.entriesAt;
    status = readSamples(movie, tables, entryCount, &track.sampleCount);
    if (status != PrStatus_Ok)
        return status;

    track.editCount = movie->edits.count - ranges.editsAt;
    track.entryCount = entryCount;
    track.referenceCount = movie->references.count - ranges.referencesAt;
    if (!movieReserve(movie, movie->tracks, 1) || !movieReserve(movie, movie->ranges, 1))
        return PrStatus_Limit;
    movie->tracks.push(track);
    movie->ranges.push(ranges);
    return PrStatus_Ok;
}

// Reads an mvex box's defaults into the movie's tracks.
bool readExtends(IsobmffMovie* movie, PrByteView mvex) {
    PrIsobmffBoxReader boxes = prIsobmffBoxReaderCreate(mvex);
    PrIsobmffBox box{};
    while (prIsobmffBoxReaderNext(&boxes, &box)) {
        uint8_t version = 0;
        uint32_t flags = 0;
        Reader r = fullReader(box.payload, &version, &flags);
        if (box.type == fourCc("mehd")) {
            movie->info.fragmentDuration = version == 1 ? r.read64() : r.read32();
        } else if (box.type == fourCc("trex")) {
            uint32_t id = r.read32();
            uint32_t description = r.read32();
            PrIsobmffSampleDefaults defaults{
                .entry = description != 0 ? description - 1 : 0,
                .duration = r.read32(),
                .size = r.read32(),
                .flags = r.read32(),
            };
            uint32_t index = movieFindTrack(movie, id);
            if (index != kPrIsobmffTrackMissing)
                movie->tracks.data[index].defaults = defaults;
        } else {
            continue;
        }
        if (!r.ok)
            return false;
    }
    return !boxes.invalid;
}

// Points each track's lists at the movie's arrays, which no longer grow.
void movieFinish(IsobmffMovie* movie) {
    for (uint32_t i = 0; i < movie->references.count; ++i) {
        PrIsobmffReference& reference = movie->references.data[i];
        reference.to = movie->referenceIds.data + uintptr_t(reference.to);
    }
    for (uint32_t i = 0; i < movie->tracks.count; ++i) {
        PrIsobmffTrack& track = movie->tracks.data[i];
        const TrackRanges& ranges = movie->ranges.data[i];
        track.edits = track.editCount != 0 ? movie->edits.data + ranges.editsAt : nullptr;
        track.entries = movie->entries.data + ranges.entriesAt;
        track.references = track.referenceCount != 0 ? movie->references.data + ranges.referencesAt : nullptr;
        track.samples = track.sampleCount != 0 ? movie->samples.data + ranges.samplesAt : nullptr;
    }
}

void movieReset(IsobmffMovie* movie) {
    prBlobRelease(movie->blob);
    movie->tracks.reset();
    movie->ranges.reset();
    movie->edits.reset();
    movie->entries.reset();
    movie->references.reset();
    movie->referenceIds.reset();
    movie->samples.reset();
}

// Reads the payload of a moov box, which the movie's blob holds.
PrStatus movieRead(IsobmffMovie* movie) {
    PrByteView payload = prBlobBytes(movie->blob);
    PrByteView mvhd = childOf(payload, fourCc("mvhd"));
    uint8_t version = 0;
    uint32_t flags = 0;
    Reader header = fullReader(mvhd, &version, &flags);
    header.skip(version == 1 ? 16 : 8);
    movie->info.timescale = header.read32();
    movie->info.duration = version == 1 ? header.read64() : header.read32();
    if (movie->info.duration == (version == 1 ? UINT64_MAX : UINT32_MAX))
        movie->info.duration = 0;
    if (mvhd.data == nullptr || !header.ok || movie->info.timescale == 0)
        return PrStatus_InvalidData;
    PrIsobmffBoxReader boxes = prIsobmffBoxReaderCreate(payload);
    PrIsobmffBox box{};
    while (prIsobmffBoxReaderNext(&boxes, &box)) {
        if (box.type != fourCc("trak"))
            continue;
        PrStatus status = readTrack(movie, box.payload);
        if (status != PrStatus_Ok)
            return status;
    }
    if (boxes.invalid || movie->tracks.count == 0)
        return PrStatus_InvalidData;
    for (uint32_t i = 0; i < movie->tracks.count; ++i) {
        for (uint32_t k = 0; k < i; ++k) {
            if (movie->tracks.data[i].id == movie->tracks.data[k].id)
                return PrStatus_InvalidData;
        }
    }
    // An mvex box can come before or after the traks, so its defaults are read once every track is known.
    PrByteView mvex = childOf(payload, fourCc("mvex"));
    if (mvex.data != nullptr) {
        movie->info.fragmented = true;
        if (!readExtends(movie, mvex))
            return PrStatus_InvalidData;
    }
    movieFinish(movie);
    return PrStatus_Ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Movie fragments

struct IsobmffFragmentReader {
    const IsobmffMovie* movie;
    uint64_t workingBytes;
    RawArray<uint64_t> decodeTimes;         // by track: where a fragment without a tfdt box continues
    RawArray<uint64_t> nextDecodeTimes;     // by track: decodeTimes as the fragment being read leaves them
    RawArray<PrIsobmffFragmentTrack> tracks;
    RawArray<uint32_t> starts;              // by track fragment: its first sample's index in samples
    RawArray<PrIsobmffSample> samples;
    uint32_t sequence;
};

// The bytes that the reader holds: its own, and its arrays' storage.
uint64_t fragmentHeld(const IsobmffFragmentReader* reader) {
    return sizeof(IsobmffFragmentReader) + reader->decodeTimes.capacityBytes() +
        reader->nextDecodeTimes.capacityBytes() + reader->tracks.capacityBytes() + reader->starts.capacityBytes() +
        reader->samples.capacityBytes();
}

// Grows `array`, one of the reader's, to hold `more` elements past its count, if the growth fits the reader's limit.
// Every array that a read grows grows through it.
template <typename T>
bool fragmentReserve(IsobmffFragmentReader* reader, RawArray<T>& array, uint64_t more) {
    const uint64_t held = fragmentHeld(reader);
    return held <= reader->workingBytes && reserveWithin(array, more, reader->workingBytes - held);
}

// Reads a traf box of a moof box at `offset` into the reader. `dataEnd` is where the previous track fragment's data
// ended, from which a track fragment without a base continues, and is updated to this one's end.
PrStatus readTrackFragment(IsobmffFragmentReader* reader, PrByteView traf, uint64_t offset, uint64_t* dataEnd) {
    const IsobmffMovie* movie = reader->movie;
    PrByteView tfhd = childOf(traf, fourCc("tfhd"));
    uint8_t version = 0;
    uint32_t flags = 0;
    Reader header = fullReader(tfhd, &version, &flags);
    uint32_t id = header.read32();
    uint32_t index = movieFindTrack(movie, id);
    if (tfhd.data == nullptr || !header.ok || index == kPrIsobmffTrackMissing)
        return PrStatus_InvalidData;
    const PrIsobmffTrack& track = movie->tracks.data[index];
    PrIsobmffSampleDefaults defaults = track.defaults;
    // The first track fragment's data starts at the moof, and each later one's where the one before it ended, unless
    // the track fragment gives a base, or says that the moof is the base (ISO/IEC 14496-12, 8.8.7.1).
    uint64_t base = (flags & 0x20000) != 0 ? offset : *dataEnd;
    if ((flags & 0x1) != 0)
        base = header.read64();
    if ((flags & 0x2) != 0) {
        uint32_t description = header.read32();
        defaults.entry = description != 0 ? description - 1 : defaults.entry;
    }
    if ((flags & 0x8) != 0)
        defaults.duration = header.read32();
    if ((flags & 0x10) != 0)
        defaults.size = header.read32();
    if ((flags & 0x20) != 0)
        defaults.flags = header.read32();
    if (!header.ok || defaults.entry >= track.entryCount)
        return PrStatus_InvalidData;

    uint64_t decodeTime = reader->nextDecodeTimes.data[index];
    PrByteView tfdt = childOf(traf, fourCc("tfdt"));
    if (tfdt.data != nullptr) {
        Reader r = fullReader(tfdt, &version, &flags);
        decodeTime = version == 1 ? r.read64() : r.read32();
        if (!r.ok)
            return PrStatus_InvalidData;
    }

    if (!fragmentReserve(reader, reader->starts, 1) || !fragmentReserve(reader, reader->tracks, 1))
        return PrStatus_Limit;
    reader->starts.push(reader->samples.count);
    reader->tracks.push(PrIsobmffFragmentTrack{.track = index});
    uint64_t dataAt = base;
    PrIsobmffBoxReader boxes = prIsobmffBoxReaderCreate(traf);
    PrIsobmffBox box{};
    while (prIsobmffBoxReaderNext(&boxes, &box)) {
        if (box.type != fourCc("trun"))
            continue;
        uint32_t runFlags = 0;
        Reader r = fullReader(box.payload, &version, &runFlags);
        uint32_t count = r.read32();
        // A run without a data offset starts where the run before it in the track fragment ended.
        if ((runFlags & 0x1) != 0)
            dataAt = base + uint64_t(int64_t(int32_t(r.read32())));
        bool firstFlagsPresent = (runFlags & 0x4) != 0;
        uint32_t firstFlags = firstFlagsPresent ? r.read32() : 0;
        uint32_t fieldBytes = 4 * (((runFlags >> 8) & 1) + ((runFlags >> 9) & 1) + ((runFlags >> 10) & 1) +
            ((runFlags >> 11) & 1));
        if (!r.ok || (fieldBytes != 0 && !fits(r, count, fieldBytes)))
            return PrStatus_InvalidData;
        if (!fragmentReserve(reader, reader->samples, count))
            return PrStatus_Limit;
        for (uint32_t i = 0; i < count; ++i) {
            PrIsobmffSample sample{.offset = dataAt, .decodeTime = decodeTime, .entry = defaults.entry};
            sample.duration = (runFlags & 0x100) != 0 ? r.read32() : defaults.duration;
            sample.size = (runFlags & 0x200) != 0 ? r.read32() : defaults.size;
            sample.flags = i == 0 && firstFlagsPresent ? firstFlags : defaults.flags;
            if ((runFlags & 0x400) != 0)
                sample.flags = r.read32();
            if ((runFlags & 0x800) != 0)
                sample.compositionOffset = int32_t(r.read32());
            if (dataAt + sample.size < dataAt)
                return PrStatus_InvalidData;
            dataAt += sample.size;
            decodeTime += sample.duration;
            reader->samples.push(sample);
        }
        if (!r.ok)
            return PrStatus_InvalidData;
    }
    if (boxes.invalid)
        return PrStatus_InvalidData;
    reader->tracks.last().sampleCount = reader->samples.count - reader->starts.last();
    reader->nextDecodeTimes.data[index] = decodeTime;
    *dataEnd = dataAt;
    return PrStatus_Ok;
}

PrStatus fragmentRead(IsobmffFragmentReader* reader, PrByteView payload, uint64_t offset) {
    PrByteView mfhd = childOf(payload, fourCc("mfhd"));
    uint8_t version = 0;
    uint32_t flags = 0;
    Reader header = fullReader(mfhd, &version, &flags);
    uint32_t sequence = header.read32();
    if (mfhd.data == nullptr || !header.ok)
        return PrStatus_InvalidData;
    uint64_t dataEnd = offset;
    PrIsobmffBoxReader boxes = prIsobmffBoxReaderCreate(payload);
    PrIsobmffBox box{};
    while (prIsobmffBoxReaderNext(&boxes, &box)) {
        if (box.type != fourCc("traf"))
            continue;
        PrStatus status = readTrackFragment(reader, box.payload, offset, &dataEnd);
        if (status != PrStatus_Ok)
            return status;
    }
    if (boxes.invalid)
        return PrStatus_InvalidData;
    reader->sequence = sequence;
    return PrStatus_Ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Items

// An item's ID beside its index, which the meta sorts by ID.
struct ItemKey {
    uint32_t id;
    uint32_t index;                 // of the meta's items
};

// The type and the referring item of a reference beside its index, which the meta sorts by both, then by index.
struct ReferenceKey {
    uint32_t from;
    uint32_t type;
    uint32_t index;                 // of the meta's references
};

// The ranges of a meta's arrays that an item's lists are, until the arrays stop growing.
struct ItemRanges {
    uint32_t extentsAt;
    uint32_t associationsAt;
    bool located;                   // an iloc entry has given the item's location
    bool associated;                // an ipma entry has given the item's properties
};

struct IsobmffMeta {
    const PrBlob* blob;             // the meta box's payload, which the views are of
    uint64_t workingBytes;          // the most that the meta may hold, and that an item's blob may copy
    uint32_t handler;
    uint32_t primary;
    PrByteView idat;
    RawArray<PrIsobmffItem> items;
    RawArray<ItemRanges> ranges;    // by item
    RawArray<ItemKey> keys;         // by ID
    RawArray<PrIsobmffExtent> extents;
    RawArray<PrIsobmffAssociation> associations;
    RawArray<PrIsobmffReference> references;
    RawArray<ReferenceKey> referenceKeys;   // by referring item and type
    RawArray<uint32_t> referenceIds;
    RawArray<PrIsobmffBox> properties;
};

// The most items whose references an item's bytes pass through, which bounds a chain of constructed items.
constexpr uint32_t kMaxItemDepth = 8;

uint32_t metaFind(const IsobmffMeta* meta, uint32_t id) {
    uint32_t low = 0;
    uint32_t high = meta->keys.count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (meta->keys.data[middle].id < id)
            low = middle + 1;
        else
            high = middle;
    }
    if (low < meta->keys.count && meta->keys.data[low].id == id)
        return meta->keys.data[low].index;
    return kPrIsobmffItemMissing;
}

bool referenceKeyLess(const ReferenceKey& a, const ReferenceKey& b) {
    if (a.from != b.from)
        return a.from < b.from;
    if (a.type != b.type)
        return a.type < b.type;
    return a.index < b.index;
}

// Finds the first reference of `type` from `from`, in the order of the iref box.
bool metaFindReference(const IsobmffMeta* meta, uint32_t type, uint32_t from, PrIsobmffReference* out) {
    const ReferenceKey wanted{.from = from, .type = type, .index = 0};
    uint32_t low = 0;
    uint32_t high = meta->referenceKeys.count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (referenceKeyLess(meta->referenceKeys.data[middle], wanted))
            low = middle + 1;
        else
            high = middle;
    }
    if (low == meta->referenceKeys.count)
        return false;
    const ReferenceKey& key = meta->referenceKeys.data[low];
    if (key.from != from || key.type != type)
        return false;
    *out = meta->references.data[key.index];
    return true;
}

// Reads an iinf box's item information entries into the meta.
bool readItemInfos(IsobmffMeta* meta, PrByteView iinf) {
    uint8_t version = 0;
    uint32_t flags = 0;
    Reader r = fullReader(iinf, &version, &flags);
    uint32_t count = version == 0 ? r.read16() : r.read32();
    if (!r.ok)
        return false;
    PrIsobmffBoxReader boxes = prIsobmffBoxReaderCreate(r.rest());
    PrIsobmffBox box{};
    uint32_t read = 0;
    while (prIsobmffBoxReaderNext(&boxes, &box)) {
        if (box.type != fourCc("infe"))
            continue;
        uint8_t entryVersion = 0;
        uint32_t entryFlags = 0;
        Reader entry = fullReader(box.payload, &entryVersion, &entryFlags);
        PrIsobmffItem item{.hidden = (entryFlags & 1) != 0};
        item.id = entryVersion == 3 ? entry.read32() : entry.read16();
        item.protection = entry.read16();
        if (entryVersion >= 2)
            item.type = entry.read32();
        item.name = entry.text();
        if (entryVersion < 2 || item.type == fourCc("mime")) {
            item.contentType = entry.text();
            item.contentEncoding = entry.left() != 0 ? entry.text() : PrStringView{};
        } else if (item.type == fourCc("uri ")) {
            item.uriType = entry.text();
        }
        if (!entry.ok)
            return false;
        meta->items.push(item);
        meta->ranges.push(ItemRanges{});
        ++read;
    }
    return !boxes.invalid && read == count;
}

// Reads an iloc box's locations into the meta's items.
bool readLocations(IsobmffMeta* meta, PrByteView iloc) {
    uint8_t version = 0;
    uint32_t flags = 0;
    Reader r = fullReader(iloc, &version, &flags);
    if (version > 2)
        return false;
    uint8_t sizes = r.read8();
    uint32_t offsetBytes = sizes >> 4;
    uint32_t lengthBytes = sizes & 15;
    sizes = r.read8();
    uint32_t baseBytes = sizes >> 4;
    uint32_t indexBytes = version != 0 ? sizes & 15 : 0;
    uint32_t count = version < 2 ? r.read16() : r.read32();
    for (uint32_t i = 0; i < count && r.ok; ++i) {
        uint32_t id = version < 2 ? r.read16() : r.read32();
        uint8_t construction = version != 0 ? r.read16() & 15 : 0;
        uint16_t dataReference = r.read16();
        uint64_t base = r.readSized(baseBytes);
        uint16_t extentCount = r.read16();
        if (construction > PrIsobmffConstruction_Item)
            return false;
        uint32_t index = metaFind(meta, id);
        uint32_t extentsAt = meta->extents.count;
        for (uint32_t k = 0; k < extentCount && r.ok; ++k) {
            PrIsobmffExtent extent{};
            extent.index = r.readSized(indexBytes);
            extent.offset = r.readSized(offsetBytes);
            extent.length = r.readSized(lengthBytes);
            if (extent.offset + base < extent.offset)
                return false;
            extent.offset += base;
            meta->extents.push(extent);
        }
        // A location of an item that the iinf box does not list describes nothing.
        if (index == kPrIsobmffItemMissing) {
            meta->extents.resize(extentsAt);
            continue;
        }
        // Each item has one location (ISO/IEC 14496-12, 8.11.3.1).
        PrIsobmffItem& item = meta->items.data[index];
        ItemRanges& ranges = meta->ranges.data[index];
        if (ranges.located)
            return false;
        item.construction = construction;
        item.dataReference = dataReference;
        item.extentCount = extentCount;
        ranges.extentsAt = extentsAt;
        ranges.located = true;
    }
    return r.ok;
}

// Reads an iref box's references into the meta.
bool readItemReferences(IsobmffMeta* meta, PrByteView iref) {
    uint8_t version = 0;
    uint32_t flags = 0;
    Reader r = fullReader(iref, &version, &flags);
    if (!r.ok)
        return false;
    PrIsobmffBoxReader boxes = prIsobmffBoxReaderCreate(r.rest());
    PrIsobmffBox box{};
    while (prIsobmffBoxReaderNext(&boxes, &box)) {
        Reader entry = readerOf(box.payload);
        uint32_t from = version == 0 ? entry.read16() : entry.read32();
        uint16_t count = entry.read16();
        uint32_t at = meta->referenceIds.count;
        for (uint32_t i = 0; i < count && entry.ok; ++i)
            meta->referenceIds.push(version == 0 ? entry.read16() : entry.read32());
        if (!entry.ok)
            return false;
        // The IDs are offsets into referenceIds until the arrays stop growing.
        meta->references.push(PrIsobmffReference{
            .type = box.type,
            .from = from,
            .toCount = count,
            .to = reinterpret_cast<const uint32_t*>(uintptr_t(at)),
        });
    }
    return !boxes.invalid;
}

// The associations of one item, as an ipma box gives them, until every ipma box is read.
struct PendingAssociations {
    uint32_t item;                  // the index of the item
    uint32_t at;                    // of the first in the meta's associations
    uint32_t count;
};

// Reads an iprp box's properties and their associations into the meta.
bool readProperties(IsobmffMeta* meta, PrByteView iprp) {
    PrByteView ipco = childOf(iprp, fourCc("ipco"));
    if (ipco.data == nullptr)
        return false;
    PrIsobmffBoxReader boxes = prIsobmffBoxReaderCreate(ipco);
    PrIsobmffBox box{};
    while (prIsobmffBoxReaderNext(&boxes, &box))
        meta->properties.push(box);
    if (boxes.invalid)
        return false;

    // The associations, gathered by item, since each ipma box lists items in its own order.
    RawArray<PendingAssociations> pending{};
    RawArray<PrIsobmffAssociation> gathered{};
    bool ok = true;
    boxes = prIsobmffBoxReaderCreate(iprp);
    while (ok && prIsobmffBoxReaderNext(&boxes, &box)) {
        if (box.type != fourCc("ipma"))
            continue;
        uint8_t version = 0;
        uint32_t flags = 0;
        Reader r = fullReader(box.payload, &version, &flags);
        uint32_t count = r.read32();
        for (uint32_t i = 0; i < count && r.ok && ok; ++i) {
            uint32_t id = version < 1 ? r.read16() : r.read32();
            uint8_t associationCount = r.read8();
            uint32_t at = gathered.count;
            for (uint32_t k = 0; k < associationCount && r.ok; ++k) {
                uint32_t value = (flags & 1) != 0 ? r.read16() : r.read8();
                uint32_t essentialBit = (flags & 1) != 0 ? 0x8000 : 0x80;
                uint32_t property = value & (essentialBit - 1);
                // Index zero associates the item with no property.
                if (property == 0)
                    continue;
                if (property > meta->properties.count) {
                    ok = false;
                    break;
                }
                gathered.push(PrIsobmffAssociation{.property = property - 1, .essential = (value & essentialBit) != 0});
            }
            uint32_t index = metaFind(meta, id);
            if (index != kPrIsobmffItemMissing)
                pending.push(PendingAssociations{.item = index, .at = at, .count = gathered.count - at});
        }
        ok = ok && r.ok;
    }
    ok = ok && !boxes.invalid;
    for (uint32_t i = 0; ok && i < pending.count; ++i) {
        const PendingAssociations& entry = pending.data[i];
        PrIsobmffItem& item = meta->items.data[entry.item];
        ItemRanges& ranges = meta->ranges.data[entry.item];
        // Each item has one entry across the ipma boxes (ISO/IEC 14496-12, 8.11.14.1).
        if (ranges.associated) {
            ok = false;
            break;
        }
        ranges.associated = true;
        ranges.associationsAt = meta->associations.count;
        meta->associations.append(gathered.data + entry.at, entry.count);
        item.associationCount = entry.count;
    }
    pending.reset();
    gathered.reset();
    return ok;
}

// Points each item's lists at the meta's arrays, which no longer grow, and indexes the references.
void metaFinish(IsobmffMeta* meta) {
    meta->referenceKeys.reserveExact(meta->references.count);
    for (uint32_t i = 0; i < meta->references.count; ++i) {
        PrIsobmffReference& reference = meta->references.data[i];
        reference.to = meta->referenceIds.data + uintptr_t(reference.to);
        meta->referenceKeys.push(ReferenceKey{.from = reference.from, .type = reference.type, .index = i});
    }
    sortItems(Span<ReferenceKey>(meta->referenceKeys.data, meta->referenceKeys.count), referenceKeyLess);
    for (uint32_t i = 0; i < meta->items.count; ++i) {
        PrIsobmffItem& item = meta->items.data[i];
        const ItemRanges& ranges = meta->ranges.data[i];
        item.extents = item.extentCount != 0 ? meta->extents.data + ranges.extentsAt : nullptr;
        item.associations = item.associationCount != 0 ? meta->associations.data + ranges.associationsAt : nullptr;
    }
}

void metaReset(IsobmffMeta* meta) {
    prBlobRelease(meta->blob);
    meta->items.reset();
    meta->ranges.reset();
    meta->keys.reset();
    meta->extents.reset();
    meta->associations.reset();
    meta->references.reset();
    meta->referenceKeys.reset();
    meta->referenceIds.reset();
    meta->properties.reset();
}

// Reads the payload of a meta box, which the meta's blob holds.
PrStatus metaRead(IsobmffMeta* meta) {
    uint8_t version = 0;
    uint32_t flags = 0;
    Reader r = fullReader(prBlobBytes(meta->blob), &version, &flags);
    if (!r.ok)
        return PrStatus_InvalidData;
    PrByteView children = r.rest();
    PrByteView hdlr = childOf(children, fourCc("hdlr"));
    Reader handler = fullReader(hdlr, &version, &flags);
    handler.skip(4);
    meta->handler = handler.read32();
    if (hdlr.data == nullptr || !handler.ok)
        return PrStatus_InvalidData;
    PrByteView pitm = childOf(children, fourCc("pitm"));
    if (pitm.data != nullptr) {
        Reader primary = fullReader(pitm, &version, &flags);
        meta->primary = version == 0 ? primary.read16() : primary.read32();
        if (!primary.ok)
            return PrStatus_InvalidData;
    }
    meta->idat = childOf(children, fourCc("idat"));

    PrByteView iinf = childOf(children, fourCc("iinf"));
    if (iinf.data != nullptr && !readItemInfos(meta, iinf))
        return PrStatus_InvalidData;
    for (uint32_t i = 0; i < meta->items.count; ++i)
        meta->keys.push(ItemKey{.id = meta->items.data[i].id, .index = i});
    sortItems(Span<ItemKey>(meta->keys.data, meta->keys.count), [](const ItemKey& a, const ItemKey& b) {
        return a.id < b.id;
    });
    for (uint32_t i = 1; i < meta->keys.count; ++i) {
        if (meta->keys.data[i].id == meta->keys.data[i - 1].id)
            return PrStatus_InvalidData;
    }
    PrByteView iloc = childOf(children, fourCc("iloc"));
    if (iloc.data != nullptr && !readLocations(meta, iloc))
        return PrStatus_InvalidData;
    PrByteView iref = childOf(children, fourCc("iref"));
    if (iref.data != nullptr && !readItemReferences(meta, iref))
        return PrStatus_InvalidData;
    PrByteView iprp = childOf(children, fourCc("iprp"));
    if (iprp.data != nullptr && !readProperties(meta, iprp))
        return PrStatus_InvalidData;
    metaFinish(meta);
    return PrStatus_Ok;
}

// What a visitor of an item's runs asks of the walk after a run.
enum {
    ItemRunNext_Continue,
    ItemRunNext_Done,               // the visitor needs no more runs, which ends the walk without failing
    ItemRunNext_Invalid,            // the walk fails with InvalidData
};
typedef uint8_t ItemRunNext;

// Receives the runs of an item's bytes in order.
struct ItemRunVisitor {
    ItemRunNext (*fn)(void* context, PrByteView run);
    void* context;
};

// Returns a visitor that calls `visit`, a callable that takes a run and returns an ItemRunNext.
template <typename Visit>
ItemRunVisitor itemRunVisitor(Visit& visit) {
    return ItemRunVisitor{
        .fn = [](void* context, PrByteView run) -> ItemRunNext { return (*static_cast<Visit*>(context))(run); },
        .context = &visit,
    };
}

// The part of another item's runs that an extent of a constructed item takes: the bytes from `skip` on, and `left` of
// them unless the extent takes the rest. `innerDone` records that the visitor of the constructed item needs no more.
struct ItemRunWindow {
    ItemRunVisitor inner;
    uint64_t skip;
    uint64_t left;
    bool rest;
    bool innerDone;
};

ItemRunNext itemRunWindowVisit(void* context, PrByteView run) {
    ItemRunWindow* window = static_cast<ItemRunWindow*>(context);
    if (window->skip >= run.size) {
        window->skip -= run.size;
        return ItemRunNext_Continue;
    }
    PrByteView part{run.data + window->skip, run.size - size_t(window->skip)};
    window->skip = 0;
    if (!window->rest) {
        if (part.size > window->left)
            part.size = size_t(window->left);
        window->left -= part.size;
    }
    if (part.size != 0) {
        const ItemRunNext next = window->inner.fn(window->inner.context, part);
        if (next == ItemRunNext_Done)
            window->innerDone = true;
        if (next != ItemRunNext_Continue)
            return next;
    }
    return !window->rest && window->left == 0 ? ItemRunNext_Done : ItemRunNext_Continue;
}

// Returns the steps that a walk of an item's runs may take: as many as the meta's limit would hold extents, so that the
// time of a walk is bounded as the memory of the meta is, however its constructed items nest.
uint64_t itemRunSteps(const IsobmffMeta* meta) {
    return meta->workingBytes / sizeof(PrIsobmffExtent);
}

// Passes each run of item `index`'s bytes to `visitor`, in order, until it is done, which sets `*done`. `depth` is the
// number of constructed items whose extents led here, and `*steps` the steps that the walk has left: each item and each
// run takes one. Returns NotSupported for an item in another file, InvalidData for extents outside their source or a
// chain of constructed items past kMaxItemDepth, Truncated for an extent past the end of `file`, and Limit for a walk
// that runs out of steps.
PrStatus eachItemRun(const IsobmffMeta* meta, uint32_t index, PrByteView file, uint32_t depth, ItemRunVisitor visitor,
        uint64_t* steps, bool* done) {
    if (depth == kMaxItemDepth)
        return PrStatus_InvalidData;
    if (*steps == 0)
        return PrStatus_Limit;
    --*steps;
    const PrIsobmffItem& item = meta->items.data[index];
    if (item.dataReference != 0)
        return PrStatus_NotSupported;
    PrIsobmffReference references{};
    if (item.construction == PrIsobmffConstruction_Item &&
            !metaFindReference(meta, fourCc("iloc"), item.id, &references))
        return PrStatus_InvalidData;
    // The file may stop short of its end, which an extent past it reveals, while the idat box is whole.
    bool partial = item.construction == PrIsobmffConstruction_File;
    PrByteView source = partial ? file : meta->idat;
    for (uint32_t i = 0; i < item.extentCount; ++i) {
        const PrIsobmffExtent& extent = item.extents[i];
        if (item.construction == PrIsobmffConstruction_Item) {
            // The extent is a run of another item's bytes, which may themselves be constructed.
            uint64_t which = extent.index != 0 ? extent.index : 1;
            uint32_t from = kPrIsobmffItemMissing;
            if (which <= references.toCount)
                from = metaFind(meta, references.to[which - 1]);
            if (from == kPrIsobmffItemMissing)
                return PrStatus_InvalidData;
            ItemRunWindow window{
                .inner = visitor,
                .skip = extent.offset,
                .left = extent.length,
                .rest = extent.length == 0,
            };
            bool windowDone = false;
            PrStatus status = eachItemRun(meta, from, file, depth + 1, ItemRunVisitor{itemRunWindowVisit, &window},
                steps, &windowDone);
            if (status != PrStatus_Ok)
                return status;
            if (window.innerDone) {
                *done = true;
                return PrStatus_Ok;
            }
            if (window.skip != 0 || window.left != 0)
                return PrStatus_InvalidData;
            continue;
        }
        if (extent.offset > source.size)
            return partial ? PrStatus_Truncated : PrStatus_InvalidData;
        uint64_t available = source.size - extent.offset;
        uint64_t length = extent.length != 0 ? extent.length : available;
        if (length > available)
            return partial ? PrStatus_Truncated : PrStatus_InvalidData;
        if (*steps == 0)
            return PrStatus_Limit;
        --*steps;
        const ItemRunNext next = visitor.fn(visitor.context, PrByteView{source.data + extent.offset, size_t(length)});
        if (next == ItemRunNext_Invalid)
            return PrStatus_InvalidData;
        if (next == ItemRunNext_Done) {
            *done = true;
            return PrStatus_Ok;
        }
    }
    return PrStatus_Ok;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrIsobmffMovie : IsobmffMovie {};
struct PrIsobmffFragmentReader : IsobmffFragmentReader {};
struct PrIsobmffMeta : IsobmffMeta {};

PrIsobmffLimits prIsobmffLimitsDefault(void) {
    return PrIsobmffLimits{.workingBytes = 256u * 1024u * 1024u};
}

PrStatus prIsobmffBoxHeaderRead(PrByteView bytes, PrIsobmffBoxHeader* out) {
    *out = PrIsobmffBoxHeader{};
    if (bytes.size < 8)
        return PrStatus_Truncated;
    uint64_t size = prMemReadBeU32(bytes.data);
    uint32_t headerBytes = 8;
    if (size == 1) {
        if (bytes.size < 16)
            return PrStatus_Truncated;
        size = prMemReadBeU64(bytes.data + 8);
        headerBytes = 16;
    }
    out->type = prMemReadBeU32(bytes.data + 4);
    if (out->type == fourCc("uuid")) {
        if (bytes.size < headerBytes + 16)
            return PrStatus_Truncated;
        prMemCopy(out->extendedType, bytes.data + headerBytes, 16);
        headerBytes += 16;
    }
    out->headerBytes = headerBytes;
    out->size = size;
    if (size != 0 && size < headerBytes)
        return PrStatus_InvalidData;
    return PrStatus_Ok;
}

PrIsobmffBoxReader prIsobmffBoxReaderCreate(PrByteView bytes) {
    return PrIsobmffBoxReader{.bytes = bytes};
}

bool prIsobmffBoxReaderNext(PrIsobmffBoxReader* reader, PrIsobmffBox* out) {
    if (reader->invalid || reader->bytes.data == nullptr || reader->bytes.size - reader->at < 8)
        return false;
    PrByteView rest{reader->bytes.data + reader->at, reader->bytes.size - reader->at};
    PrIsobmffBoxHeader header{};
    PrStatus status = prIsobmffBoxHeaderRead(rest, &header);
    uint64_t size = header.size != 0 ? header.size : rest.size;
    if (status != PrStatus_Ok || size > rest.size) {
        reader->invalid = true;
        return false;
    }
    *out = PrIsobmffBox{
        .type = header.type,
        .bytes = PrByteView{rest.data, size_t(size)},
        .payload = PrByteView{rest.data + header.headerBytes, size_t(size) - header.headerBytes},
        .extendedType = header.type == fourCc("uuid") ? rest.data + header.headerBytes - 16 : nullptr,
    };
    reader->at += size_t(size);
    return true;
}

bool prIsobmffBoxFind(PrByteView bytes, uint32_t type, PrIsobmffBox* out) {
    PrIsobmffBoxReader reader = prIsobmffBoxReaderCreate(bytes);
    while (prIsobmffBoxReaderNext(&reader, out)) {
        if (out->type == type)
            return true;
    }
    return false;
}

bool prIsobmffFullBoxRead(PrByteView payload, PrIsobmffFullBox* out) {
    if (payload.size < 4)
        return false;
    uint32_t head = prMemReadBeU32(payload.data);
    *out = PrIsobmffFullBox{
        .version = uint8_t(head >> 24),
        .flags = head & 0xffffff,
        .fields = PrByteView{payload.data + 4, payload.size - 4},
    };
    return true;
}

bool prIsobmffFileTypeRead(PrByteView payload, PrIsobmffFileType* out) {
    if (payload.size < 8 || payload.size % 4 != 0)
        return false;
    *out = PrIsobmffFileType{
        .majorBrand = prMemReadBeU32(payload.data),
        .minorVersion = prMemReadBeU32(payload.data + 4),
        .compatibleBrands = PrByteView{payload.data + 8, payload.size - 8},
    };
    return true;
}

bool prIsobmffFileTypeHasBrand(const PrIsobmffFileType* fileType, uint32_t brand) {
    if (fileType->majorBrand == brand)
        return true;
    for (size_t at = 0; at + 4 <= fileType->compatibleBrands.size; at += 4) {
        if (prMemReadBeU32(fileType->compatibleBrands.data + at) == brand)
            return true;
    }
    return false;
}

bool prIsobmffSampleIsSync(const PrIsobmffSample* sample) {
    return (sample->flags & PrIsobmffSampleFlag_NonSync) == 0;
}

PrStatus prIsobmffMovieCreate(const PrBlob* payload, const PrIsobmffLimits* PR_NULLABLE limits,
        PrIsobmffMovie* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    const PrIsobmffLimits bounds = limits != nullptr ? *limits : prIsobmffLimitsDefault();
    if (sizeof(PrIsobmffMovie) > bounds.workingBytes)
        return PrStatus_Limit;
    PrIsobmffMovie* movie = allocZeroed<PrIsobmffMovie>();
    movie->workingBytes = bounds.workingBytes;
    prBlobRetain(payload);
    movie->blob = payload;
    PrStatus status = movieRead(movie);
    if (status != PrStatus_Ok) {
        prIsobmffMovieDestroy(movie);
        return status;
    }
    *out = movie;
    return PrStatus_Ok;
}

void prIsobmffMovieDestroy(PrIsobmffMovie* PR_NULLABLE movie) {
    if (movie == nullptr)
        return;
    movieReset(movie);
    prMemoryFree(movie);
}

const PrIsobmffMovieInfo* prIsobmffMovieInfo(const PrIsobmffMovie* movie) {
    return &movie->info;
}

uint64_t prIsobmffMovieWorkingBytes(const PrIsobmffMovie* movie) {
    return movieHeld(movie);
}

uint32_t prIsobmffMovieTrackCount(const PrIsobmffMovie* movie) {
    return movie->tracks.count;
}

const PrIsobmffTrack* prIsobmffMovieTrack(const PrIsobmffMovie* movie, uint32_t index) {
    PR_ASSERT(index < movie->tracks.count);
    return &movie->tracks.data[index];
}

uint32_t prIsobmffMovieFindTrack(const PrIsobmffMovie* movie, uint32_t id) {
    return movieFindTrack(movie, id);
}

PrIsobmffFragmentReader* prIsobmffFragmentReaderCreate(const PrIsobmffMovie* movie, const PrIsobmffLimits* PR_NULLABLE limits) {
    PrIsobmffFragmentReader* reader = allocZeroed<PrIsobmffFragmentReader>();
    reader->movie = movie;
    reader->workingBytes = (limits != nullptr ? *limits : prIsobmffLimitsDefault()).workingBytes;
    reader->decodeTimes.resizeZeroed(movie->tracks.count);
    reader->nextDecodeTimes.resizeZeroed(movie->tracks.count);
    return reader;
}

void prIsobmffFragmentReaderDestroy(PrIsobmffFragmentReader* PR_NULLABLE reader) {
    if (reader == nullptr)
        return;
    reader->decodeTimes.reset();
    reader->nextDecodeTimes.reset();
    reader->tracks.reset();
    reader->starts.reset();
    reader->samples.reset();
    prMemoryFree(reader);
}

PrStatus prIsobmffFragmentReaderRead(PrIsobmffFragmentReader* reader, PrByteView payload, uint64_t offset) {
    reader->tracks.clear();
    reader->starts.clear();
    reader->samples.clear();
    prMemCopy(reader->nextDecodeTimes.data, reader->decodeTimes.data, reader->decodeTimes.count * sizeof(uint64_t));
    PrStatus status = fragmentRead(reader, payload, offset);
    if (status != PrStatus_Ok) {
        reader->tracks.clear();
        reader->starts.clear();
        reader->samples.clear();
        return status;
    }
    prMemCopy(reader->decodeTimes.data, reader->nextDecodeTimes.data, reader->decodeTimes.count * sizeof(uint64_t));
    for (uint32_t i = 0; i < reader->tracks.count; ++i) {
        PrIsobmffFragmentTrack& track = reader->tracks.data[i];
        track.samples = track.sampleCount != 0 ? reader->samples.data + reader->starts.data[i] : nullptr;
    }
    return PrStatus_Ok;
}

uint32_t prIsobmffFragmentReaderSequence(const PrIsobmffFragmentReader* reader) {
    return reader->sequence;
}

uint32_t prIsobmffFragmentReaderTrackCount(const PrIsobmffFragmentReader* reader) {
    return reader->tracks.count;
}

const PrIsobmffFragmentTrack* prIsobmffFragmentReaderTrack(const PrIsobmffFragmentReader* reader, uint32_t index) {
    PR_ASSERT(index < reader->tracks.count);
    return &reader->tracks.data[index];
}

void prIsobmffFragmentReaderSetDecodeTime(PrIsobmffFragmentReader* reader, uint32_t track, uint64_t decodeTime) {
    PR_ASSERT(track < reader->decodeTimes.count);
    reader->decodeTimes.data[track] = decodeTime;
}

PrStatus prIsobmffMetaCreate(const PrBlob* payload, const PrIsobmffLimits* PR_NULLABLE limits,
        PrIsobmffMeta* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    const PrIsobmffLimits bounds = limits != nullptr ? *limits : prIsobmffLimitsDefault();
    // The meta's lists are bounded by its box's bytes. An item's information expands the most, to at most 16 times the
    // bytes of its infe box.
    uint64_t size = prBlobBytes(payload).size;
    if (size > bounds.workingBytes / 16 || size >= kArrayMaxGrowth)
        return PrStatus_Limit;
    PrIsobmffMeta* meta = allocZeroed<PrIsobmffMeta>();
    meta->workingBytes = bounds.workingBytes;
    prBlobRetain(payload);
    meta->blob = payload;
    PrStatus status = metaRead(meta);
    if (status != PrStatus_Ok) {
        prIsobmffMetaDestroy(meta);
        return status;
    }
    *out = meta;
    return PrStatus_Ok;
}

void prIsobmffMetaDestroy(PrIsobmffMeta* PR_NULLABLE meta) {
    if (meta == nullptr)
        return;
    metaReset(meta);
    prMemoryFree(meta);
}

uint64_t prIsobmffMetaWorkingBytes(const PrIsobmffMeta* meta) {
    return sizeof(PrIsobmffMeta) + meta->items.capacityBytes() + meta->ranges.capacityBytes() +
        meta->keys.capacityBytes() + meta->extents.capacityBytes() + meta->associations.capacityBytes() +
        meta->references.capacityBytes() + meta->referenceKeys.capacityBytes() + meta->referenceIds.capacityBytes() +
        meta->properties.capacityBytes();
}

uint32_t prIsobmffMetaHandler(const PrIsobmffMeta* meta) {
    return meta->handler;
}

uint32_t prIsobmffMetaPrimaryItem(const PrIsobmffMeta* meta) {
    return meta->primary;
}

uint32_t prIsobmffMetaItemCount(const PrIsobmffMeta* meta) {
    return meta->items.count;
}

const PrIsobmffItem* prIsobmffMetaItem(const PrIsobmffMeta* meta, uint32_t index) {
    PR_ASSERT(index < meta->items.count);
    return &meta->items.data[index];
}

uint32_t prIsobmffMetaFindItem(const PrIsobmffMeta* meta, uint32_t id) {
    return metaFind(meta, id);
}

uint32_t prIsobmffMetaReferenceCount(const PrIsobmffMeta* meta) {
    return meta->references.count;
}

const PrIsobmffReference* prIsobmffMetaReference(const PrIsobmffMeta* meta, uint32_t index) {
    PR_ASSERT(index < meta->references.count);
    return &meta->references.data[index];
}

bool prIsobmffMetaFindReference(const PrIsobmffMeta* meta, uint32_t type, uint32_t from, PrIsobmffReference* out) {
    return metaFindReference(meta, type, from, out);
}

uint32_t prIsobmffMetaPropertyCount(const PrIsobmffMeta* meta) {
    return meta->properties.count;
}

PrIsobmffBox prIsobmffMetaProperty(const PrIsobmffMeta* meta, uint32_t index) {
    PR_ASSERT(index < meta->properties.count);
    return meta->properties.data[index];
}

bool prIsobmffMetaFindProperty(const PrIsobmffMeta* meta, uint32_t index, uint32_t type, PrIsobmffBox* out,
        bool* PR_NULLABLE essential) {
    PR_ASSERT(index < meta->items.count);
    const PrIsobmffItem& item = meta->items.data[index];
    for (uint32_t i = 0; i < item.associationCount; ++i) {
        const PrIsobmffAssociation& association = item.associations[i];
        const PrIsobmffBox& property = meta->properties.data[association.property];
        if (property.type == type) {
            *out = property;
            if (essential != nullptr)
                *essential = association.essential;
            return true;
        }
    }
    return false;
}

PrStatus prIsobmffMetaItemBlob(const PrIsobmffMeta* meta, uint32_t index, const PrBlob* file,
        const PrBlob* PR_NULLABLE* PR_NONNULL out) {
    PR_ASSERT(index < meta->items.count);
    *out = nullptr;
    PrByteView bytes = prBlobBytes(file);
    uint64_t size = 0;
    uint32_t runs = 0;
    PrByteView only{};
    auto measure = [&](PrByteView run) {
        size += run.size;
        if (run.size != 0) {
            ++runs;
            only = run;
        }
        return ItemRunNext_Continue;
    };
    uint64_t steps = itemRunSteps(meta);
    bool done = false;
    PrStatus status = eachItemRun(meta, index, bytes, 0, itemRunVisitor(measure), &steps, &done);
    if (status != PrStatus_Ok)
        return status;
    // One run is a slice of the blob that holds it, the file's or the meta's idat box's.
    if (runs <= 1) {
        const PrBlob* source = file;
        PrByteView within = bytes;
        PrByteView payload = prBlobBytes(meta->blob);
        if (runs == 1 && only.data >= payload.data && only.data < payload.data + payload.size) {
            source = meta->blob;
            within = payload;
        }
        uint64_t offset = runs == 1 ? uint64_t(only.data - within.data) : 0;
        *out = prBlobSlice(source, offset, size);
        return PrStatus_Ok;
    }
    // Several runs are copied into one, by a walk of the same runs, which the walk that measured them bounds.
    if (size > meta->workingBytes || size > size_t(-1))
        return PrStatus_Limit;
    uint8_t* storage = static_cast<uint8_t*>(prMemoryAlloc(size_t(size)));
    size_t at = 0;
    auto copy = [&](PrByteView run) {
        prMemCopy(storage + at, run.data, run.size);
        at += run.size;
        return ItemRunNext_Continue;
    };
    steps = itemRunSteps(meta);
    status = eachItemRun(meta, index, bytes, 0, itemRunVisitor(copy), &steps, &done);
    PR_ASSERT(status == PrStatus_Ok && at == size);
    *out = prBlobCreate(PrByteView{storage, size_t(size)}, [](void* PR_NULLABLE, PrByteView held) {
        prMemoryFree(const_cast<uint8_t*>(held.data));
    }, nullptr);
    return PrStatus_Ok;
}

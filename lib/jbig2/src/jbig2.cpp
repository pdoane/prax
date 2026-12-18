// JBIG2's segments (T.88, clause 7), the file and embedded organizations of them (Annex D), and the decoding of pages.

#include "pr/jbig2.h"

#include "pr/alloc.h"
#include "pr/mem.h"
#include "pr/raw_array.h"

#include "jbig2/src/jbig2_bitmap.h"
#include "jbig2/src/jbig2_generic.h"
#include "jbig2/src/jbig2_halftone.h"
#include "jbig2/src/jbig2_huffman.h"
#include "jbig2/src/jbig2_text.h"

namespace pr_impl {

// The segment types (T.88, 7.3).
enum {
    SegmentType_SymbolDictionary = 0,
    SegmentType_IntermediateText = 4,
    SegmentType_ImmediateText = 6,
    SegmentType_ImmediateLosslessText = 7,
    SegmentType_PatternDictionary = 16,
    SegmentType_IntermediateHalftone = 20,
    SegmentType_ImmediateHalftone = 22,
    SegmentType_ImmediateLosslessHalftone = 23,
    SegmentType_IntermediateGeneric = 36,
    SegmentType_ImmediateGeneric = 38,
    SegmentType_ImmediateLosslessGeneric = 39,
    SegmentType_IntermediateRefinement = 40,
    SegmentType_ImmediateRefinement = 42,
    SegmentType_ImmediateLosslessRefinement = 43,
    SegmentType_PageInformation = 48,
    SegmentType_EndOfPage = 49,
    SegmentType_EndOfStripe = 50,
    SegmentType_EndOfFile = 51,
    SegmentType_Profiles = 52,
    SegmentType_Tables = 53,
    SegmentType_ColourPalette = 54,
    SegmentType_Extension = 62,
};
typedef uint8_t SegmentType;

// A segment (T.88, 7.2): its header, and where its data is.
struct Segment {
    PrByteView data;
    uint32_t number;
    uint32_t page;              // 0 for a global segment
    uint32_t firstReference;    // into the decoder's references
    uint32_t referenceCount;
    SegmentType type;
    bool truncated;             // the data ends before the length that the header gives
};

// What a decoded segment keeps for the segments that refer to it.
enum {
    ResultKind_None,
    ResultKind_Symbols,
    ResultKind_Patterns,
    ResultKind_Table,
    ResultKind_Region,
};
typedef uint8_t ResultKind;

// What a decoded segment keeps.
struct Result {
    Jbig2SymbolDictionary symbols;
    Jbig2Patterns patterns;
    Jbig2HuffmanTable table;
    Jbig2Bitmap region;
    PrStatus status;
    ResultKind kind;
    bool decoded;
};

// A decoder: its segments, what it has decoded of them, and the page that it decoded last.
struct Jbig2Decoder {
    Jbig2Context context;
    RawArray<Segment> segments;
    RawArray<uint32_t> references;  // the segment numbers that segments refer to
    RawArray<Result> results;       // by segment
    RawArray<uint32_t> pages;       // the indices of the page information segments
    Jbig2Bitmap page;
};

namespace {

// The identification string of a file (T.88, D.4.1).
constexpr uint8_t kSignature[kPrJbig2SignatureBytes] = {0x97, 0x4A, 0x42, 0x32, 0x0D, 0x0A, 0x1A, 0x0A};

// The data length of a segment whose length is unknown until its data ends (T.88, 7.2.7).
constexpr uint32_t kUnknownLength = 0xFFFFFFFFu;

// The size of a region segment's information field (T.88, 7.4.1).
constexpr size_t kRegionInfoBytes = 17;

// A region segment's information field (T.88, 7.4.1).
struct RegionInfo {
    uint32_t width;
    uint32_t height;
    int64_t x;
    int64_t y;
    Jbig2Combination combination;
};

uint32_t readBig(const uint8_t* bytes, uint32_t count) {
    uint32_t value = 0;
    for (uint32_t i = 0; i < count; ++i)
        value = value << 8 | bytes[i];
    return value;
}

bool readRegionInfo(PrByteView data, RegionInfo* out) {
    if (data.size < kRegionInfoBytes)
        return false;
    *out = RegionInfo{
        .width = readBig(data.data, 4),
        .height = readBig(data.data + 4, 4),
        .x = int32_t(readBig(data.data + 8, 4)),
        .y = int32_t(readBig(data.data + 12, 4)),
        .combination = Jbig2Combination(data.data[16] & 7),
    };
    return out->combination <= Jbig2Combination_Replace;
}

// Returns the length of an immediate generic region's data whose length the header leaves unknown: to its end marker
// and the row count that follows it (T.88, 7.2.7), or kUnknownLength if it has none.
uint32_t findUnknownLength(PrByteView rest) {
    if (rest.size < kRegionInfoBytes + 1)
        return kUnknownLength;
    const bool mmr = (rest.data[kRegionInfoBytes] & 1) != 0;
    const uint8_t first = mmr ? 0x00 : 0xFF;
    const uint8_t second = mmr ? 0x00 : 0xAC;
    for (size_t at = kRegionInfoBytes + 1; at + 6 <= rest.size; ++at) {
        if (rest.data[at] == first && rest.data[at + 1] == second && at + 6 <= 0xFFFFFFFFu)
            return uint32_t(at + 6);
    }
    return kUnknownLength;
}

// Reads a segment header (T.88, 7.2) at `*at` of `bytes`, and moves past it. Returns Truncated for a header that ends
// early, and InvalidData for one that breaks the format. `*length` is the data length that it gives.
PrStatus readHeader(PrByteView bytes, size_t* at, RawArray<uint32_t>& references, Segment* out, uint32_t* length) {
    size_t position = *at;
    auto need = [&](size_t count) { return bytes.size - position >= count; };
    if (!need(6))
        return PrStatus_Truncated;
    *out = Segment{};
    out->number = readBig(bytes.data + position, 4);
    const uint32_t flags = bytes.data[position + 4];
    out->type = uint8_t(flags & 0x3F);
    const bool longPage = (flags & 0x40) != 0;
    position += 5;
    // The referred-to segments: their count, and the retention flags, which the decoder does not need.
    uint32_t count = bytes.data[position] >> 5;
    if (count <= 4) {
        position += 1;
    } else if (count == 7) {
        if (!need(4))
            return PrStatus_Truncated;
        count = readBig(bytes.data + position, 4) & 0x1FFFFFFF;
        const uint64_t skip = 4 + (uint64_t(count) + 1 + 7) / 8;
        if (bytes.size - position < skip)
            return PrStatus_Truncated;
        position += size_t(skip);
    } else {
        return PrStatus_InvalidData;
    }
    const uint32_t size = out->number <= 256 ? 1 : out->number <= 65536 ? 2 : 4;
    if ((bytes.size - position) / size < count)
        return PrStatus_Truncated;
    out->firstReference = references.count;
    out->referenceCount = count;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t reference = readBig(bytes.data + position, size);
        // A segment refers only to segments before it.
        if (reference >= out->number)
            return PrStatus_InvalidData;
        references.push(reference);
        position += size;
    }
    const uint32_t pageBytes = longPage ? 4 : 1;
    if (!need(pageBytes + 4))
        return PrStatus_Truncated;
    out->page = readBig(bytes.data + position, pageBytes);
    *length = readBig(bytes.data + position + pageBytes, 4);
    *at = position + pageBytes + 4;
    return PrStatus_Ok;
}

// Takes the data of `segment`, of `length`, at `*at` of `bytes`, and moves past it. Returns Truncated if it ends early,
// with the data that there is.
PrStatus takeData(PrByteView bytes, size_t* at, uint32_t length, Segment& segment) {
    const PrByteView rest(bytes.data + *at, bytes.size - *at);
    if (length == kUnknownLength) {
        if (segment.type != SegmentType_ImmediateGeneric)
            return PrStatus_InvalidData;
        length = findUnknownLength(rest);
        if (length == kUnknownLength) {
            segment.data = rest;
            segment.truncated = true;
            *at = bytes.size;
            return PrStatus_Truncated;
        }
    }
    if (length > rest.size) {
        segment.data = rest;
        segment.truncated = true;
        *at = bytes.size;
        return PrStatus_Truncated;
    }
    segment.data = PrByteView(rest.data, length);
    *at += length;
    return PrStatus_Ok;
}

// Reads the segments of the sequential organization from `bytes`, each header followed by its data, to an end of file
// segment or the end of the bytes.
PrStatus readSequential(Jbig2Decoder& decoder, PrByteView bytes, bool global) {
    size_t at = 0;
    while (at < bytes.size) {
        Segment segment{};
        uint32_t length = 0;
        PrStatus status = readHeader(bytes, &at, decoder.references, &segment, &length);
        if (status != PrStatus_Ok)
            return status;
        status = takeData(bytes, &at, length, segment);
        if (status == PrStatus_InvalidData)
            return status;
        if (global)
            segment.page = 0;
        decoder.segments.push(segment);
        if (status != PrStatus_Ok || segment.type == SegmentType_EndOfFile)
            return status;
    }
    return PrStatus_Ok;
}

// Reads the segments of the random-access organization from `bytes`: their headers, to an end of file segment, and then
// their data in order.
PrStatus readRandomAccess(Jbig2Decoder& decoder, PrByteView bytes) {
    size_t at = 0;
    RawArray<uint32_t> lengths;
    PrStatus status = PrStatus_Ok;
    while (at < bytes.size) {
        Segment segment{};
        uint32_t length = 0;
        status = readHeader(bytes, &at, decoder.references, &segment, &length);
        if (status != PrStatus_Ok)
            break;
        if (length == kUnknownLength) {
            status = PrStatus_InvalidData;
            break;
        }
        decoder.segments.push(segment);
        lengths.push(length);
        if (segment.type == SegmentType_EndOfFile)
            break;
    }
    for (uint32_t i = 0; status == PrStatus_Ok && i < decoder.segments.count; ++i) {
        status = takeData(bytes, &at, lengths.data[i], decoder.segments.data[i]);
        if (status != PrStatus_Ok)
            decoder.segments.count = i + 1;
    }
    lengths.reset();
    return status;
}

// Finds the pages, and makes room for the segments' results.
void indexPages(Jbig2Decoder& decoder) {
    for (uint32_t i = 0; i < decoder.segments.count; ++i) {
        if (decoder.segments.data[i].type == SegmentType_PageInformation && decoder.segments.data[i].page != 0)
            decoder.pages.push(i);
    }
    decoder.results.resizeZeroed(decoder.segments.count);
}

void resetResult(Jbig2Decoder& decoder, Result& result) {
    switch (result.kind) {
        case ResultKind_Symbols:
            jbig2SymbolDictionaryReset(decoder.context, result.symbols);
            break;
        case ResultKind_Patterns:
            jbig2PatternsReset(decoder.context, result.patterns);
            break;
        case ResultKind_Table:
            jbig2HuffmanTableReset(result.table);
            break;
        case ResultKind_Region:
            jbig2BitmapReset(decoder.context.budget, result.region);
            break;
        default:
            break;
    }
    result = Result{};
}

// Returns the index of the segment numbered `number` before `before`, or `before` if there is none.
uint32_t findSegment(const Jbig2Decoder& decoder, uint32_t number, uint32_t before) {
    for (uint32_t i = before; i-- > 0;) {
        if (decoder.segments.data[i].number == number)
            return i;
    }
    return before;
}

// Returns the worse of two statuses: a failure that stops the page over one that damages it, and that over Ok.
PrStatus worse(PrStatus current, PrStatus next) {
    auto rank = [](PrStatus status) {
        if (status == PrStatus_Ok)
            return 0;
        if (status == PrStatus_Truncated || status == PrStatus_InvalidData)
            return 1;
        return 2;
    };
    return rank(next) > rank(current) ? next : current;
}

// Returns true for a status after which the page's decode stops.
bool stops(PrStatus status) {
    return status != PrStatus_Ok && status != PrStatus_Truncated && status != PrStatus_InvalidData;
}

PrStatus decodeSegment(Jbig2Decoder& decoder, uint32_t index, uint32_t depth);

// Decodes the segments that segment `index` refers to, and gathers the dictionaries and tables among them.
PrStatus gatherReferences(Jbig2Decoder& decoder, uint32_t index, uint32_t depth,
        RawArray<const Jbig2SymbolDictionary*>& dictionaries, RawArray<const Jbig2HuffmanTable*>& tables,
        RawArray<uint32_t>& others) {
    const Segment segment = decoder.segments.data[index];
    PrStatus status = PrStatus_Ok;
    for (uint32_t i = 0; i < segment.referenceCount; ++i) {
        const uint32_t referred = findSegment(decoder, decoder.references.data[segment.firstReference + i], index);
        if (referred == index)
            return worse(status, PrStatus_InvalidData);
        status = worse(status, decodeSegment(decoder, referred, depth + 1));
        if (stops(status))
            return status;
        const Result& result = decoder.results.data[referred];
        if (result.kind == ResultKind_Symbols)
            dictionaries.push(&result.symbols);
        else if (result.kind == ResultKind_Table)
            tables.push(&result.table);
        else
            others.push(referred);
    }
    return status;
}

// What the decoding of a page keeps of its page information.
struct PageState {
    uint32_t defaultPixel;
    bool growable;          // the height is unknown until the stripes end
};

// Grows the page, whose height is unknown until its stripes end, to `height` rows.
bool growPage(Jbig2Decoder& decoder, const PageState& page, uint64_t height) {
    if (!page.growable || height <= decoder.page.height)
        return true;
    if (height > 0xFFFFFFFFu) {
        decoder.context.budget.exceeded = true;
        return false;
    }
    return jbig2BitmapGrow(decoder.context.budget, decoder.page, uint32_t(height), page.defaultPixel);
}

// Decodes a generic region segment's data after its region information (T.88, 7.4.6) into `*region`, which it creates
// of `info`'s extent.
PrStatus decodeGeneric(Jbig2Decoder& decoder, PrByteView data, RegionInfo& info, Jbig2Bitmap* region) {
    if (data.size < 1)
        return PrStatus_Truncated;
    const uint32_t flags = data.data[0];
    const bool mmr = (flags & 1) != 0;
    // EXTTEMPLATE, of 12 adaptive pixels, comes from an amendment that the decoder does not implement.
    if ((flags & 0x10) != 0)
        return PrStatus_NotSupported;
    Jbig2GenericParams params{.templateIndex = uint8_t((flags >> 1) & 3), .typicalPrediction = (flags & 8) != 0};
    size_t at = 1;
    if (!mmr) {
        const uint32_t count = params.templateIndex == 0 ? 4 : 1;
        if (data.size < at + 2 * count)
            return PrStatus_Truncated;
        for (uint32_t i = 0; i < 2 * count; ++i)
            params.adaptive[i] = int8_t(data.data[at + i]);
        at += 2 * count;
    }
    PrByteView coded(data.data + at, data.size - at);
    // A region of unknown height ends with the count of its rows (T.88, 7.2.7).
    if (info.height == 0xFFFFFFFFu) {
        if (coded.size < 4)
            return PrStatus_Truncated;
        info.height = readBig(coded.data + coded.size - 4, 4);
        coded.size -= 4;
    }
    if (!jbig2BitmapCreate(decoder.context.budget, info.width, info.height, region) ||
            !jbig2BudgetWork(decoder.context.budget, uint64_t(info.width) * info.height))
        return PrStatus_Limit;
    if (mmr) {
        size_t used = 0;
        return jbig2GenericDecodeMmr(coded, *region, &used);
    }
    PrCodingMqContext* contexts = static_cast<PrCodingMqContext*>(prMemoryAllocZeroed(kJbig2GenericContexts));
    PrCodingMqDecoder mq{};
    prCodingMqDecoderInit(&mq, coded);
    jbig2GenericDecode(mq, contexts, params, *region);
    prMemoryFree(contexts);
    return PrStatus_Ok;
}

// Decodes a refinement region segment's data after its region information (T.88, 7.4.7) into `*region`, refining the
// intermediate region `reference`, or the page's pixels under the region if it is null.
PrStatus decodeRefinementRegion(Jbig2Decoder& decoder, PrByteView data, const RegionInfo& info,
        const Jbig2Bitmap* PR_NULLABLE reference, Jbig2Bitmap* region) {
    if (data.size < 1)
        return PrStatus_Truncated;
    const uint32_t flags = data.data[0];
    Jbig2RefinementParams params{.templateIndex = uint8_t(flags & 1), .typicalPrediction = (flags & 2) != 0};
    size_t at = 1;
    if (params.templateIndex == 0) {
        if (data.size < 5)
            return PrStatus_Truncated;
        for (uint32_t i = 0; i < 4; ++i)
            params.adaptive[i] = int8_t(data.data[1 + i]);
        at = 5;
    }
    Jbig2Bitmap pageReference{};
    if (reference == nullptr) {
        if (!jbig2BitmapCopy(decoder.context.budget, decoder.page, info.x, info.y, info.width, info.height,
                &pageReference))
            return PrStatus_Limit;
        reference = &pageReference;
    }
    params.reference = reference;
    PrStatus status = PrStatus_Ok;
    if (!jbig2BitmapCreate(decoder.context.budget, info.width, info.height, region) ||
            !jbig2BudgetWork(decoder.context.budget, uint64_t(info.width) * info.height)) {
        status = PrStatus_Limit;
    } else {
        PrCodingMqContext* contexts = static_cast<PrCodingMqContext*>(prMemoryAllocZeroed(kJbig2RefinementContexts));
        PrCodingMqDecoder mq{};
        prCodingMqDecoderInit(&mq, PrByteView(data.data + at, data.size - at));
        jbig2RefinementDecode(mq, contexts, params, *region);
        prMemoryFree(contexts);
    }
    jbig2BitmapReset(decoder.context.budget, pageReference);
    return status;
}

// Decodes a region segment, and combines an immediate region with the page or keeps an intermediate one.
PrStatus decodeRegion(Jbig2Decoder& decoder, uint32_t index, const PageState& page) {
    const Segment segment = decoder.segments.data[index];
    Result& result = decoder.results.data[index];
    RegionInfo info{};
    if (!readRegionInfo(segment.data, &info))
        return segment.data.size < kRegionInfoBytes ? PrStatus_Truncated : PrStatus_InvalidData;
    const PrByteView data(segment.data.data + kRegionInfoBytes, segment.data.size - kRegionInfoBytes);
    RawArray<const Jbig2SymbolDictionary*> dictionaries;
    RawArray<const Jbig2HuffmanTable*> tables;
    RawArray<uint32_t> others;
    PrStatus status = gatherReferences(decoder, index, 0, dictionaries, tables, others);
    const uint8_t kind = segment.type & ~uint8_t(3);
    const bool immediate = (segment.type & 2) != 0;
    if (!stops(status) && kind != SegmentType_IntermediateGeneric && info.height == 0xFFFFFFFFu)
        status = PrStatus_InvalidData;
    else if (!stops(status) && info.height != 0xFFFFFFFFu &&
            uint64_t(info.width) * info.height > decoder.context.budget.limits.pixels)
        status = PrStatus_Limit;
    Jbig2Bitmap region{};
    PrStatus decoded = PrStatus_Ok;
    if (stops(status)) {
        decoded = status;
    } else if (kind == SegmentType_IntermediateText) {
        if (!jbig2BitmapCreate(decoder.context.budget, info.width, info.height, &region)) {
            decoded = PrStatus_Limit;
        } else {
            const Jbig2References references{
                .dictionaries = dictionaries.data,
                .dictionaryCount = dictionaries.count,
                .tables = tables.data,
                .tableCount = tables.count,
            };
            decoded = jbig2TextRegionDecode(decoder.context, data, references, region);
        }
    } else if (kind == SegmentType_IntermediateHalftone) {
        const Result* patterns = nullptr;
        for (uint32_t other : others) {
            if (decoder.results.data[other].kind == ResultKind_Patterns)
                patterns = &decoder.results.data[other];
        }
        if (patterns == nullptr)
            decoded = PrStatus_InvalidData;
        else if (!jbig2BitmapCreate(decoder.context.budget, info.width, info.height, &region))
            decoded = PrStatus_Limit;
        else
            decoded = jbig2HalftoneRegionDecode(decoder.context, data, patterns->patterns, region);
    } else if (kind == SegmentType_IntermediateGeneric) {
        decoded = decodeGeneric(decoder, data, info, &region);
    } else {
        const Jbig2Bitmap* reference = nullptr;
        for (uint32_t other : others) {
            if (decoder.results.data[other].kind == ResultKind_Region)
                reference = &decoder.results.data[other].region;
        }
        if (reference == nullptr && !immediate)
            decoded = PrStatus_InvalidData;
        else
            decoded = decodeRefinementRegion(decoder, data, info, reference, &region);
    }
    dictionaries.reset();
    tables.reset();
    others.reset();
    if (segment.truncated && decoded == PrStatus_Ok)
        decoded = PrStatus_Truncated;
    status = worse(status, decoded);
    if (stops(decoded)) {
        jbig2BitmapReset(decoder.context.budget, region);
        return status;
    }
    if (!immediate) {
        result.kind = ResultKind_Region;
        result.region = region;
        return status;
    }
    if (!growPage(decoder, page, uint64_t(info.y < 0 ? 0 : info.y) + region.height))
        status = worse(status, PrStatus_Limit);
    else
        jbig2BitmapCompose(decoder.page, region, info.x, info.y, info.combination);
    jbig2BitmapReset(decoder.context.budget, region);
    return status;
}

// Decodes the dictionary or table of segment `index`, once, and the segments that it refers to. Regions decode with
// their page.
PrStatus decodeSegment(Jbig2Decoder& decoder, uint32_t index, uint32_t depth) {
    Result& result = decoder.results.data[index];
    if (result.decoded)
        return result.status;
    result.decoded = true;
    // The segments that a segment refers to come before it, so a chain of references ends; this bounds its length.
    if (depth > 64) {
        result.status = PrStatus_InvalidData;
        return result.status;
    }
    const Segment segment = decoder.segments.data[index];
    RawArray<const Jbig2SymbolDictionary*> dictionaries;
    RawArray<const Jbig2HuffmanTable*> tables;
    RawArray<uint32_t> others;
    PrStatus status = PrStatus_Ok;
    switch (segment.type) {
        case SegmentType_SymbolDictionary: {
            status = gatherReferences(decoder, index, depth, dictionaries, tables, others);
            if (stops(status))
                break;
            const Jbig2References references{
                .dictionaries = dictionaries.data,
                .dictionaryCount = dictionaries.count,
                .tables = tables.data,
                .tableCount = tables.count,
            };
            result.kind = ResultKind_Symbols;
            status = worse(status, jbig2SymbolDictionaryDecode(decoder.context, segment.data, references,
                &result.symbols));
            break;
        }
        case SegmentType_PatternDictionary:
            result.kind = ResultKind_Patterns;
            status = jbig2PatternDictionaryDecode(decoder.context, segment.data, &result.patterns);
            break;
        case SegmentType_Tables:
            result.kind = ResultKind_Table;
            status = jbig2HuffmanTableRead(segment.data, &result.table) ? PrStatus_Ok : PrStatus_InvalidData;
            break;
        default:
            break;
    }
    dictionaries.reset();
    tables.reset();
    others.reset();
    if (segment.truncated)
        status = worse(status, PrStatus_Truncated);
    result.status = status;
    return status;
}

// Frees the results of the segments of pages, which the next page does not use.
void resetPageResults(Jbig2Decoder& decoder) {
    for (uint32_t i = 0; i < decoder.segments.count; ++i) {
        if (decoder.segments.data[i].page != 0)
            resetResult(decoder, decoder.results.data[i]);
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

struct PrJbig2Decoder : Jbig2Decoder {};

bool prJbig2HasSignature(PrByteView bytes) {
    return bytes.size >= kPrJbig2SignatureBytes && prMemEquals(bytes.data, kSignature, kPrJbig2SignatureBytes);
}

PrJbig2Limits prJbig2LimitsDefault(void) {
    return PrJbig2Limits{.pixels = uint64_t(1) << 30, .workingBytes = 512u * 1024u * 1024u, .work = uint64_t(1) << 34};
}

PrStatus prJbig2DecoderCreate(PrByteView bytes, const PrJbig2Limits* PR_NULLABLE limits,
        PrJbig2Decoder* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (!prJbig2HasSignature(bytes))
        return PrStatus_NotSupported;
    size_t at = kPrJbig2SignatureBytes;
    if (bytes.size < at + 1)
        return PrStatus_Truncated;
    const uint32_t flags = bytes.data[at++];
    // The number of pages, if the file gives it, which the decoder counts for itself.
    if ((flags & 2) == 0) {
        if (bytes.size < at + 4)
            return PrStatus_Truncated;
        at += 4;
    }
    PrJbig2Decoder* decoder = allocZeroed<PrJbig2Decoder>();
    decoder->context.budget.limits = limits != nullptr ? *limits : prJbig2LimitsDefault();
    const PrByteView rest(bytes.data + at, bytes.size - at);
    const PrStatus status = (flags & 1) != 0 ? readSequential(*decoder, rest, false) : readRandomAccess(*decoder, rest);
    indexPages(*decoder);
    *out = decoder;
    return status;
}

PrStatus prJbig2DecoderCreateEmbedded(PrByteView globals, PrByteView segments, const PrJbig2Limits* PR_NULLABLE limits,
        PrJbig2Decoder* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrJbig2Decoder* decoder = allocZeroed<PrJbig2Decoder>();
    decoder->context.budget.limits = limits != nullptr ? *limits : prJbig2LimitsDefault();
    // Damaged globals leave the page's segments to decode as well as they can without the rest of them.
    const PrStatus status = readSequential(*decoder, globals, true);
    const PrStatus pages = readSequential(*decoder, segments, false);
    indexPages(*decoder);
    *out = decoder;
    return worse(status, pages);
}

void prJbig2DecoderDestroy(PrJbig2Decoder* PR_NULLABLE decoder) {
    if (decoder == nullptr)
        return;
    for (Result& result : decoder->results)
        resetResult(*decoder, result);
    jbig2BitmapReset(decoder->context.budget, decoder->page);
    for (Jbig2HuffmanTable& table : decoder->context.standard)
        jbig2HuffmanTableReset(table);
    decoder->segments.reset();
    decoder->references.reset();
    decoder->results.reset();
    decoder->pages.reset();
    prMemoryFree(decoder);
}

uint32_t prJbig2DecoderPageCount(const PrJbig2Decoder* decoder) {
    return decoder->pages.count;
}

PrJbig2Page prJbig2DecoderPage(const PrJbig2Decoder* decoder, uint32_t index) {
    PR_ASSERT(index < decoder->pages.count);
    const Segment& segment = decoder->segments.data[decoder->pages.data[index]];
    PrJbig2Page page{.number = segment.page};
    if (segment.data.size >= 16) {
        page.extent = PrUVec2{readBig(segment.data.data, 4), readBig(segment.data.data + 4, 4)};
        page.pixelsPerMeter = PrVec2{float(readBig(segment.data.data + 8, 4)), float(readBig(segment.data.data + 12, 4))};
        // A page whose height is unknown takes it from its stripes.
        if (page.extent.y == 0xFFFFFFFFu) {
            page.extent.y = 0;
            for (uint32_t i = decoder->pages.data[index] + 1; i < decoder->segments.count; ++i) {
                const Segment& stripe = decoder->segments.data[i];
                if (stripe.page == segment.page && stripe.type == SegmentType_EndOfStripe && stripe.data.size >= 4)
                    page.extent.y = readBig(stripe.data.data, 4) + 1;
            }
        }
    }
    return page;
}

PrStatus prJbig2DecoderReadPage(PrJbig2Decoder* decoder, uint32_t index, PrJbig2PageBitmap* out) {
    PR_ASSERT(index < decoder->pages.count);
    *out = PrJbig2PageBitmap{};
    resetPageResults(*decoder);
    jbig2BitmapReset(decoder->context.budget, decoder->page);
    decoder->context.budget.exceeded = false;
    decoder->context.budget.work = 0;
    const uint32_t first = decoder->pages.data[index];
    const Segment& info = decoder->segments.data[first];
    if (info.data.size < 19)
        return PrStatus_Truncated;
    const uint32_t width = readBig(info.data.data, 4);
    const uint32_t height = readBig(info.data.data + 4, 4);
    const uint32_t flags = info.data.data[16];
    const uint32_t defaultPixel = (flags >> 2) & 1;
    const bool unknownHeight = height == 0xFFFFFFFFu;
    if (uint64_t(width) * (unknownHeight ? 1 : height) > decoder->context.budget.limits.pixels)
        return PrStatus_Limit;
    if (!jbig2BitmapCreate(decoder->context.budget, width, unknownHeight ? 0 : height, &decoder->page))
        return PrStatus_Limit;
    jbig2BitmapFill(decoder->page, defaultPixel);
    const PageState page{.defaultPixel = defaultPixel, .growable = unknownHeight};

    // The global dictionaries and tables decode first, in order, so that the chains of references among them are short.
    PrStatus status = PrStatus_Ok;
    for (uint32_t i = 0; i < decoder->segments.count && !stops(status); ++i) {
        const uint8_t type = decoder->segments.data[i].type;
        if (decoder->segments.data[i].page == 0 &&
                (type == SegmentType_SymbolDictionary || type == SegmentType_PatternDictionary ||
                    type == SegmentType_Tables))
            status = worse(status, decodeSegment(*decoder, i, 0));
    }
    for (uint32_t i = first + 1; i < decoder->segments.count && !stops(status); ++i) {
        const Segment& segment = decoder->segments.data[i];
        if (segment.page != info.page)
            continue;
        if (segment.type == SegmentType_EndOfPage || segment.type == SegmentType_PageInformation)
            break;
        switch (segment.type) {
            case SegmentType_SymbolDictionary:
            case SegmentType_PatternDictionary:
            case SegmentType_Tables:
                status = worse(status, decodeSegment(*decoder, i, 0));
                break;
            case SegmentType_IntermediateText:
            case SegmentType_ImmediateText:
            case SegmentType_ImmediateLosslessText:
            case SegmentType_IntermediateHalftone:
            case SegmentType_ImmediateHalftone:
            case SegmentType_ImmediateLosslessHalftone:
            case SegmentType_IntermediateGeneric:
            case SegmentType_ImmediateGeneric:
            case SegmentType_ImmediateLosslessGeneric:
            case SegmentType_IntermediateRefinement:
            case SegmentType_ImmediateRefinement:
            case SegmentType_ImmediateLosslessRefinement:
                decoder->results.data[i].decoded = true;
                status = worse(status, decodeRegion(*decoder, i, page));
                break;
            case SegmentType_EndOfStripe:
                if (segment.data.size < 4)
                    status = worse(status, PrStatus_Truncated);
                else if (page.growable && !growPage(*decoder, page, uint64_t(readBig(segment.data.data, 4)) + 1))
                    status = worse(status, PrStatus_Limit);
                break;
            case SegmentType_ColourPalette:
                status = worse(status, PrStatus_NotSupported);
                break;
            default:
                // Profiles, extensions and the end of the file change nothing on the page.
                break;
        }
    }
    if (decoder->context.budget.exceeded)
        status = worse(status, PrStatus_Limit);
    if (stops(status)) {
        jbig2BitmapReset(decoder->context.budget, decoder->page);
        return status;
    }
    *out = PrJbig2PageBitmap{
        .bytes = decoder->page.bytes,
        .stride = decoder->page.stride,
        .extent = PrUVec2{decoder->page.width, decoder->page.height},
    };
    return status;
}

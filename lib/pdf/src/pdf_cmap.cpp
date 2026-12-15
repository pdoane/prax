// CMaps (ISO 32000-2, 9.7.5 and 9.10.3). The PostScript of a CMap is read as content is, as operands and the keywords
// after them: each end...range or end...char keyword ends its entries, and def sets what the CMap declares.

#include "pdf/src/pdf_cmap.h"

#include "pr/mem.h"
#include "pr/pdf.h"
#include "pr/pdf_content.h"
#include "pr/sort.h"

#include "pdf/src/pdf_cmap_data.h"

namespace pr_impl {

namespace {

// Writes the bytes of a string as a code, and returns their count, or zero for a string of no bytes or more than
// kPdfCMapMaxCodeBytes.
uint32_t codeOf(const PrPdfValue& value, uint32_t* code) {
    if (value.kind != PrPdfKind_String || value.count == 0 || value.count > kPdfCMapMaxCodeBytes)
        return 0;
    uint32_t out = 0;
    for (uint32_t i = 0; i < value.count; ++i)
        out = out << 8 | value.string[i];
    *code = out;
    return value.count;
}

// Appends the code points of a string of UTF-16BE, a destination of bfchar and bfrange, and returns how many.
uint32_t appendUtf16(const PrPdfValue& value, RawArray<uint32_t>& out) {
    if (value.kind != PrPdfKind_String)
        return 0;
    uint32_t count = 0;
    for (uint32_t i = 0; i + 1 < value.count && count < kPdfCMapMaxCodePoints; i += 2) {
        uint32_t unit = uint32_t(value.string[i]) << 8 | value.string[i + 1];
        if (unit >= 0xd800 && unit < 0xdc00 && i + 3 < value.count) {
            uint32_t low = uint32_t(value.string[i + 2]) << 8 | value.string[i + 3];
            if (low >= 0xdc00 && low < 0xe000) {
                unit = 0x10000 + ((unit - 0xd800) << 10) + (low - 0xdc00);
                i += 2;
            }
        }
        out.push(unit);
        ++count;
    }
    // A string of one byte, which some writers give for a code point below 256.
    if (value.count == 1) {
        out.push(value.string[0]);
        ++count;
    }
    return count;
}

void copyName(char* out, size_t capacity, const PrPdfValue& value) {
    if (value.kind != PrPdfKind_String && value.kind != PrPdfKind_Name)
        return;
    const char* data = value.kind == PrPdfKind_String ? reinterpret_cast<const char*>(value.string) : value.name;
    size_t size = value.count < capacity - 1 ? value.count : capacity - 1;
    prMemCopy(out, data, size);
    out[size] = 0;
}

// The place of a code in the order of a finished list: by its bytes, then the code.
uint64_t keyOf(uint32_t bytes, uint32_t code) {
    return uint64_t(bytes) << 32 | code;
}

// Appends the part of `from` that holds the codes `low` to `high`, its value moved to `low`'s, or extends the last
// range of `out` if that is the part of the same range, `source`, just before. A range of Unicode whose codes share one
// text, whose last code point they increment, gives a part that starts past its first code a text of its own.
void appendPart(RawArray<PdfCMapRange>& out, RawArray<uint32_t>& codePoints, const PdfCMapRange& from, uint32_t source,
        uint32_t lastSource, uint32_t low, uint32_t high, bool unicode) {
    if (out.count != 0 && lastSource == source && out.last().high + 1 == low) {
        out.last().high = high;
        return;
    }
    PdfCMapRange part = from;
    part.low = low;
    part.high = high;
    uint32_t offset = low - from.low;
    if (!unicode) {
        part.value = from.value + offset;
    } else if (from.each) {
        part.value = from.value + offset * from.length;
    } else if (offset != 0) {
        part.value = codePoints.count;
        for (uint32_t i = 0; i < from.length; ++i) {
            uint32_t point = codePoints.data[from.value + i];
            codePoints.push(point);
        }
        codePoints.last() += offset;
    }
    out.push(part);
}

// The ranges that hold the codes at a place of the sweep of resolve(), by the order that they were added: a heap whose
// top is the one added last.
struct Covering {
    RawArray<uint32_t> heap;

    void push(uint32_t index) {
        heap.push(index);
        for (uint32_t at = heap.count - 1; at > 0 && heap.data[(at - 1) / 2] < heap.data[at]; at = (at - 1) / 2)
            swapValues(heap.data[(at - 1) / 2], heap.data[at]);
    }

    void pop() {
        heap.data[0] = heap.last();
        heap.pop();
        for (uint32_t at = 0;;) {
            uint32_t largest = at;
            for (uint32_t child = 2 * at + 1; child <= 2 * at + 2 && child < heap.count; ++child) {
                if (heap.data[child] > heap.data[largest])
                    largest = child;
            }
            if (largest == at)
                break;
            swapValues(heap.data[at], heap.data[largest]);
            at = largest;
        }
    }
};

// Sorts `ranges`, which are in the order that they were added, and makes them disjoint: each code takes the range added
// last of those that hold it. `codePoints` holds the texts of a list of Unicode ranges.
void resolve(RawArray<PdfCMapRange>& ranges, RawArray<uint32_t>& codePoints, bool unicode) {
    const RawArray<PdfCMapRange>& r = ranges;
    RawArray<uint32_t> order;
    order.resize(r.count);
    for (uint32_t i = 0; i < r.count; ++i)
        order.data[i] = i;
    stableSortItems(order.span(), [&](uint32_t a, uint32_t b) {
        return keyOf(r.data[a].bytes, r.data[a].low) < keyOf(r.data[b].bytes, r.data[b].low);
    });
    bool disjoint = true;
    for (uint32_t i = 1; i < order.count && disjoint; ++i) {
        const PdfCMapRange& before = r.data[order.data[i - 1]];
        const PdfCMapRange& after = r.data[order.data[i]];
        disjoint = keyOf(before.bytes, before.high) < keyOf(after.bytes, after.low);
    }
    RawArray<PdfCMapRange> out;
    out.reserve(r.count);
    if (disjoint) {
        for (uint32_t index : order)
            out.push(r.data[index]);
    } else {
        // A sweep over the places where a range starts or ends. Between two of them, the same ranges hold every code,
        // and the one of them added last gives the codes.
        RawArray<uint64_t> bounds;
        for (const PdfCMapRange& range : r) {
            bounds.push(keyOf(range.bytes, range.low));
            bounds.push(keyOf(range.bytes, range.high) + 1);
        }
        sortItems(bounds.span(), [](uint64_t a, uint64_t b) { return a < b; });
        Covering covering;
        uint32_t next = 0;
        uint32_t lastSource = UINT32_MAX;
        for (uint32_t b = 0; b + 1 < bounds.count; ++b) {
            uint64_t start = bounds.data[b];
            uint64_t end = bounds.data[b + 1];
            if (start == end)
                continue;
            while (next < order.count && keyOf(r.data[order.data[next]].bytes, r.data[order.data[next]].low) <= start)
                covering.push(order.data[next++]);
            while (covering.heap.count != 0 &&
                    keyOf(r.data[covering.heap.data[0]].bytes, r.data[covering.heap.data[0]].high) < start)
                covering.pop();
            if (covering.heap.count == 0) {
                lastSource = UINT32_MAX;
                continue;
            }
            uint32_t source = covering.heap.data[0];
            appendPart(out, codePoints, r.data[source], source, lastSource, uint32_t(start), uint32_t(end - 1), unicode);
            lastSource = source;
        }
        covering.heap.reset();
        bounds.reset();
    }
    order.reset();
    ranges.reset();
    ranges = out;
}

// Returns the range of `bytes` bytes that holds the code, or null.
const PdfCMapRange* PR_NULLABLE findRange(const RawArray<PdfCMapRange>& ranges, uint32_t code, uint32_t bytes) {
    uint64_t key = keyOf(bytes, code);
    uint32_t low = 0;
    uint32_t high = ranges.count;
    while (low < high) {
        uint32_t middle = (low + high) / 2;
        if (keyOf(ranges.data[middle].bytes, ranges.data[middle].low) <= key)
            low = middle + 1;
        else
            high = middle;
    }
    if (low == 0)
        return nullptr;
    const PdfCMapRange& range = ranges.data[low - 1];
    return range.bytes == bytes && code <= range.high ? &range : nullptr;
}

// Reads the numbers of a stream that tools/gen/gen_pdf_cmaps.py writes, each in LEB128.
struct DataReader {
    const uint8_t* at;
    const uint8_t* end;

    uint32_t next() {
        uint32_t value = 0;
        for (uint32_t shift = 0; at < end && shift < 35; shift += 7) {
            uint8_t byte = *at++;
            value |= uint32_t(byte & 0x7f) << shift;
            if ((byte & 0x80) == 0)
                break;
        }
        return value;
    }

    // A number in zigzag form.
    int32_t nextSigned() {
        uint32_t value = next();
        return (value & 1) != 0 ? -int32_t(value >> 1) - 1 : int32_t(value >> 1);
    }
};

// Reads a list of CID or notdef ranges of a predefined CMap's stream.
void readDataRanges(DataReader& reader, RawArray<PdfCMapRange>& out) {
    uint32_t count = reader.next();
    for (uint32_t read = 0; read < count && reader.at < reader.end;) {
        uint32_t bytes = reader.next();
        uint32_t group = reader.next();
        uint32_t code = 0;
        uint32_t value = 0;
        for (uint32_t i = 0; i < group; ++i) {
            uint32_t low = code + reader.next();
            uint32_t high = low + reader.next();
            uint32_t first = value + uint32_t(reader.nextSigned());
            out.push(PdfCMapRange{.low = low, .high = high, .value = first, .bytes = uint8_t(bytes)});
            code = high + 1;
            value = first + (high - low) + 1;
        }
        read += group;
    }
}

// Reads the CID ranges of the predefined CMap at `index` into `cmap`, after those of the CMap that they are read over.
// The CMap that a font names (`named`) gives the codespace, notdef ranges, writing mode and collection, which its
// stream holds whole.
void readData(int32_t index, PdfCMap& cmap, bool named) {
    PdfCMapData data = pdfCMapDataAt(index);
    if (data.base >= 0)
        readData(data.base, cmap, false);
    DataReader reader{data.ranges.data, data.ranges.data + data.ranges.size};
    uint32_t count = reader.next();
    for (uint32_t read = 0; read < count && reader.at < reader.end;) {
        uint32_t bytes = reader.next();
        uint32_t group = reader.next();
        for (uint32_t i = 0; i < group; ++i) {
            uint32_t low = reader.next();
            uint32_t high = reader.next();
            if (named)
                cmap.codespaces.push(PdfCMapCodespace{low, high, uint8_t(bytes)});
        }
        read += group;
    }
    readDataRanges(reader, cmap.cids);
    if (!named)
        return;
    readDataRanges(reader, cmap.notdefs);
    cmap.vertical = data.vertical;
    prMemCopy(cmap.registry, "Adobe", 6);
    PrStringView ordering = pdfCMapCollectionOrdering(data.collection);
    prMemCopy(cmap.ordering, ordering.data, ordering.size);
    cmap.ordering[ordering.size] = 0;
}

} // namespace

void pdfCMapReset(PdfCMap& cmap) {
    cmap.codespaces.reset();
    cmap.cids.reset();
    cmap.notdefs.reset();
    cmap.unicode.reset();
    cmap.codePoints.reset();
}

bool pdfCMapParseWith(PrByteView program, PdfCMap& cmap, void (*parent)(void* context, PrStringView name, PdfCMap& cmap),
        void* context) {
    PrPdfContentReader* reader = prPdfContentReaderCreate(program);
    PrPdfOperation op{};
    while (prPdfContentReaderNext(reader, &op)) {
        PrStringView keyword = op.keyword;
        const PrPdfValue* v = op.operands;
        uint32_t n = op.operandCount;
        if (keyword == "endcodespacerange") {
            for (uint32_t i = 0; i + 1 < n; i += 2) {
                uint32_t low = 0;
                uint32_t high = 0;
                uint32_t bytes = codeOf(v[i], &low);
                if (bytes != 0 && codeOf(v[i + 1], &high) == bytes)
                    cmap.codespaces.push(PdfCMapCodespace{low, high, uint8_t(bytes)});
            }
        } else if (keyword == "endcidrange" || keyword == "endnotdefrange") {
            RawArray<PdfCMapRange>& out = keyword == "endcidrange" ? cmap.cids : cmap.notdefs;
            for (uint32_t i = 0; i + 2 < n; i += 3) {
                uint32_t low = 0;
                uint32_t high = 0;
                uint32_t bytes = codeOf(v[i], &low);
                if (bytes != 0 && codeOf(v[i + 1], &high) == bytes && high >= low && v[i + 2].kind == PrPdfKind_Integer &&
                        v[i + 2].integer >= 0 && v[i + 2].integer <= 0xffffffll)
                    out.push(PdfCMapRange{
                        .low = low,
                        .high = high,
                        .value = uint32_t(v[i + 2].integer),
                        .bytes = uint8_t(bytes),
                    });
            }
        } else if (keyword == "endcidchar" || keyword == "endnotdefchar") {
            RawArray<PdfCMapRange>& out = keyword == "endcidchar" ? cmap.cids : cmap.notdefs;
            for (uint32_t i = 0; i + 1 < n; i += 2) {
                uint32_t code = 0;
                uint32_t bytes = codeOf(v[i], &code);
                if (bytes != 0 && v[i + 1].kind == PrPdfKind_Integer && v[i + 1].integer >= 0 &&
                        v[i + 1].integer <= 0xffffffll)
                    out.push(PdfCMapRange{
                        .low = code,
                        .high = code,
                        .value = uint32_t(v[i + 1].integer),
                        .bytes = uint8_t(bytes),
                    });
            }
        } else if (keyword == "endbfchar") {
            for (uint32_t i = 0; i + 1 < n; i += 2) {
                uint32_t code = 0;
                uint32_t bytes = codeOf(v[i], &code);
                uint32_t start = cmap.codePoints.count;
                uint32_t length = bytes != 0 ? appendUtf16(v[i + 1], cmap.codePoints) : 0;
                if (length != 0)
                    cmap.unicode.push(PdfCMapRange{
                        .low = code,
                        .high = code,
                        .value = start,
                        .bytes = uint8_t(bytes),
                        .length = uint8_t(length),
                    });
            }
        } else if (keyword == "endbfrange") {
            for (uint32_t i = 0; i + 2 < n; i += 3) {
                uint32_t low = 0;
                uint32_t high = 0;
                uint32_t bytes = codeOf(v[i], &low);
                if (bytes == 0 || codeOf(v[i + 1], &high) != bytes || high < low)
                    continue;
                const PrPdfValue& dst = v[i + 2];
                uint32_t start = cmap.codePoints.count;
                if (dst.kind == PrPdfKind_Array) {
                    // A text for each code, all of one length, as the array's first gives it.
                    uint32_t count = high - low + 1 < dst.count ? high - low + 1 : dst.count;
                    uint32_t length = 0;
                    for (uint32_t k = 0; k < count; ++k) {
                        RawArray<uint32_t> text;
                        uint32_t size = appendUtf16(dst.items[k], text);
                        if (k == 0)
                            length = size;
                        for (uint32_t c = 0; c < length; ++c)
                            cmap.codePoints.push(c < size ? text.data[c] : 0);
                        text.reset();
                    }
                    if (length != 0 && count != 0)
                        cmap.unicode.push(PdfCMapRange{
                            .low = low,
                            .high = low + count - 1,
                            .value = start,
                            .bytes = uint8_t(bytes),
                            .length = uint8_t(length),
                            .each = true,
                        });
                } else {
                    uint32_t length = appendUtf16(dst, cmap.codePoints);
                    if (length != 0)
                        cmap.unicode.push(PdfCMapRange{
                            .low = low,
                            .high = high,
                            .value = start,
                            .bytes = uint8_t(bytes),
                            .length = uint8_t(length),
                        });
                }
            }
        } else if (keyword == "usecmap") {
            if (n >= 1 && v[n - 1].kind == PrPdfKind_Name)
                parent(context, prPdfValueName(&v[n - 1]), cmap);
        } else if (keyword == "def" && n >= 2 && v[n - 2].kind == PrPdfKind_Name) {
            PrStringView key = prPdfValueName(&v[n - 2]);
            const PrPdfValue& value = v[n - 1];
            if (key == "WMode" && value.kind == PrPdfKind_Integer) {
                cmap.vertical = value.integer == 1;
            } else if (key == "Registry") {
                copyName(cmap.registry, sizeof(cmap.registry), value);
            } else if (key == "Ordering") {
                copyName(cmap.ordering, sizeof(cmap.ordering), value);
            } else if (key == "CIDSystemInfo" && value.kind == PrPdfKind_Dictionary) {
                if (const PrPdfValue* registry = prPdfDictionaryFind(&value, "Registry"))
                    copyName(cmap.registry, sizeof(cmap.registry), *registry);
                if (const PrPdfValue* ordering = prPdfDictionaryFind(&value, "Ordering"))
                    copyName(cmap.ordering, sizeof(cmap.ordering), *ordering);
            }
        }
    }
    prPdfContentReaderDestroy(reader);
    pdfCMapFinish(cmap);
    return cmap.codespaces.count != 0 || cmap.cids.count != 0 || cmap.unicode.count != 0;
}

void pdfCMapIdentity(PdfCMap& cmap, bool vertical) {
    cmap.codespaces.push(PdfCMapCodespace{0, 0xffff, 2});
    cmap.cids.push(PdfCMapRange{.low = 0, .high = 0xffff, .value = 0, .bytes = 2});
    cmap.vertical = vertical;
    prMemCopy(cmap.registry, "Adobe", 6);
    prMemCopy(cmap.ordering, "Identity", 9);
}

bool pdfCMapPredefined(PrStringView name, PdfCMap& cmap) {
    if (name == "Identity-H" || name == "Identity-V") {
        pdfCMapIdentity(cmap, name == "Identity-V");
        return true;
    }
    int32_t index = pdfCMapDataFind(name);
    if (index < 0)
        return false;
    readData(index, cmap, true);
    pdfCMapFinish(cmap);
    return true;
}

bool pdfCMapCollectionToUnicode(PrStringView registry, PrStringView ordering, PdfCMap& cmap) {
    PdfCMapCollection collection = registry == "Adobe" ? pdfCMapCollectionFind(ordering) : PdfCMapCollection_Count;
    if (collection == PdfCMapCollection_Count)
        return false;
    PrByteView stream = pdfCMapCollectionUnicode(collection);
    DataReader reader{stream.data, stream.data + stream.size};
    cmap.codespaces.push(PdfCMapCodespace{0, 0xffff, 2});
    uint32_t count = reader.next();
    uint32_t cid = 0;
    uint32_t point = 0;
    for (uint32_t i = 0; i < count && reader.at < reader.end; ++i) {
        uint32_t low = cid + reader.next();
        uint32_t high = low + reader.next();
        uint32_t length = reader.next();
        PdfCMapRange range{
            .low = low,
            .high = high,
            .value = cmap.codePoints.count,
            .bytes = 2,
            .length = uint8_t(length),
        };
        if (length == 1) {
            point += uint32_t(reader.nextSigned());
            cmap.codePoints.push(point);
            point += high - low + 1;
        } else {
            for (uint32_t k = 0; k < length; ++k)
                cmap.codePoints.push(reader.next());
        }
        cmap.unicode.push(range);
        cid = high + 1;
    }
    prMemCopy(cmap.registry, "Adobe", 6);
    prMemCopy(cmap.ordering, ordering.data, ordering.size);
    cmap.ordering[ordering.size] = 0;
    return true;
}

bool pdfCMapVerticalForm(const PdfCMap& collection, uint32_t cid) {
    if (PrStringView{collection.registry} != "Adobe")
        return false;
    PdfCMapCollection found = pdfCMapCollectionFind(PrStringView{collection.ordering});
    return found != PdfCMapCollection_Count && pdfCMapCollectionVerticalForm(found, cid);
}

void pdfCMapFinish(PdfCMap& cmap) {
    resolve(cmap.cids, cmap.codePoints, false);
    resolve(cmap.notdefs, cmap.codePoints, false);
    resolve(cmap.unicode, cmap.codePoints, true);
}

bool pdfCMapInCodespace(const PdfCMap& cmap, uint32_t code, uint32_t bytes) {
    for (const PdfCMapCodespace& range : cmap.codespaces) {
        if (range.bytes != bytes)
            continue;
        // Each byte is within the range's bytes at its place.
        bool inside = true;
        for (uint32_t b = 0; b < bytes && inside; ++b) {
            uint32_t shift = (bytes - 1 - b) * 8;
            uint32_t value = (code >> shift) & 0xff;
            inside = value >= ((range.low >> shift) & 0xff) && value <= ((range.high >> shift) & 0xff);
        }
        if (inside)
            return true;
    }
    return false;
}

uint32_t pdfCMapNextCode(const PdfCMap& cmap, const uint8_t* data, size_t size, uint32_t* code) {
    *code = 0;
    if (size == 0)
        return 0;
    if (cmap.codespaces.count == 0) {
        *code = data[0];
        return 1;
    }
    uint32_t value = 0;
    for (uint32_t bytes = 1; bytes <= kPdfCMapMaxCodeBytes && bytes <= size; ++bytes) {
        value = value << 8 | data[bytes - 1];
        if (pdfCMapInCodespace(cmap, value, bytes)) {
            *code = value;
            return bytes;
        }
    }
    // No range holds the code: it takes the bytes of the shortest range that holds its first byte, or else of the
    // shortest range (9.7.6.3).
    uint32_t chosen = 0;
    for (const PdfCMapCodespace& range : cmap.codespaces) {
        uint32_t shift = (range.bytes - 1u) * 8;
        bool first = data[0] >= ((range.low >> shift) & 0xff) && data[0] <= ((range.high >> shift) & 0xff);
        if (first && (chosen == 0 || range.bytes < chosen))
            chosen = range.bytes;
    }
    if (chosen == 0) {
        for (const PdfCMapCodespace& range : cmap.codespaces)
            chosen = chosen == 0 || range.bytes < chosen ? range.bytes : chosen;
    }
    chosen = chosen < size ? chosen : uint32_t(size);
    value = 0;
    for (uint32_t i = 0; i < chosen; ++i)
        value = value << 8 | data[i];
    *code = value;
    return chosen;
}

uint32_t pdfCMapCid(const PdfCMap& cmap, uint32_t code, uint32_t bytes) {
    if (const PdfCMapRange* range = findRange(cmap.cids, code, bytes))
        return range->value + (code - range->low);
    if (const PdfCMapRange* range = findRange(cmap.notdefs, code, bytes))
        return range->value;
    return 0;
}

uint32_t pdfCMapUnicode(const PdfCMap& cmap, uint32_t code, uint32_t bytes,
        uint32_t out[PR_NONNULL kPdfCMapMaxCodePoints]) {
    const PdfCMapRange* range = findRange(cmap.unicode, code, bytes);
    for (uint32_t other = 1; range == nullptr && other <= kPdfCMapMaxCodeBytes; ++other) {
        if (other != bytes)
            range = findRange(cmap.unicode, code, other);
    }
    if (range == nullptr)
        return 0;
    uint32_t offset = code - range->low;
    uint32_t length = range->length;
    if (range->each) {
        uint32_t start = range->value + offset * length;
        if (start + length > cmap.codePoints.count)
            return 0;
        for (uint32_t i = 0; i < length; ++i)
            out[i] = cmap.codePoints.data[start + i];
    } else {
        if (range->value + length > cmap.codePoints.count)
            return 0;
        for (uint32_t i = 0; i < length; ++i)
            out[i] = cmap.codePoints.data[range->value + i];
        out[length - 1] += offset;
    }
    // A text of U+0000 alone stands for no text.
    if (length == 1 && out[0] == 0)
        return 0;
    return length;
}

} // namespace pr_impl

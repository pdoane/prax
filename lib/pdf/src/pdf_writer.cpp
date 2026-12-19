// PDF files written from values: the header, the indirect objects and object streams, and the cross-reference data.

#include "pr/pdf_writer.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/hash.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

namespace pr_impl {

namespace {

// The most objects, and the most bytes, that wait for streams to be compressed on the pool's threads before they are
// written.
constexpr uint32_t kPendingObjects = 64;
constexpr size_t kPendingBytes = 16u << 20;

// The most bytes of data that are written as they are, since compressing them saves too little.
constexpr size_t kUncompressedBytes = 32;

// The seed of the hash that makes the second half of a file's identifier.
constexpr uint64_t kIdentifierSeed = 0x5044462d322e30ull;

// How an object is written.
enum : uint8_t {
    PdfBodyKind_Object,     // its syntax, between obj and endobj
    PdfBodyKind_Stream,     // a stream of data that is already encoded
    PdfBodyKind_Compress,   // a stream of data that the writer compresses if it has codecs and compressing saves
};
typedef uint8_t PdfBodyKind;

// An object that waits to be written, behind a stream that is compressed on the threads of the writer's pool, so that
// the file's bytes are the same with a pool and without one.
struct PdfPending {
    uint32_t object;
    PdfBodyKind kind;
    PrTextBuffer dictionary;        // a stream's entries besides /Length and /Filter
    RawArray<uint8_t> data;         // an object's syntax, or a stream's data
    RawArray<uint8_t> encoded;
    size_t encodedSize;             // the size of the compressed data, or zero if the data is written as it is
};

struct PdfWriter {
    PrPdfWriteFn write;
    void* PR_NULLABLE context;
    PrPdfWriterOptions options;
    uint64_t written;               // bytes written so far
    uint64_t hash;                  // of the bytes written so far, which the file's identifier is made from

    // Where each object is: where it starts in the file, or its index in the object stream that holds it, or zero for
    // an object not yet written.
    RawArray<uint64_t> offsets;     // by object
    RawArray<uint32_t> containers;  // by object: the object stream that holds it, or zero

    // The object stream being gathered (ISO 32000-2, 7.5.7).
    uint32_t packedStream;          // its object, or zero for none
    uint32_t packedCount;           // the number of objects that it holds
    PrTextBuffer packedIndex;       // the number and the offset of each of its objects
    PrTextBuffer packed;            // its objects

    // The objects that wait to be written, the first `pendingCount` of `pending`, and the bytes that they hold.
    RawArray<PdfPending> pending;
    uint32_t pendingCount;
    size_t pendingBytes;

    PrTextBuffer out;               // the object being written
    PrTextBuffer scratch;
    RawArray<uint8_t> encoded;
    bool finished;
};

void emit(PdfWriter& w, PrByteView bytes) {
    if (bytes.size == 0)
        return;
    w.write(w.context, bytes);
    w.written += bytes.size;
    w.hash = prHashBytes(bytes.data, bytes.size, w.hash);
}

void emitText(PdfWriter& w, PrStringView text) {
    emit(w, prStringBytes(text));
}

uint32_t allocate(PdfWriter& w) {
    w.offsets.push(0);
    w.containers.push(0);
    return w.offsets.count - 1;
}

// Appends the entries of a dictionary, each after a space, leaving out those whose keys the writer sets itself.
void appendEntries(PrTextBuffer* out, const PrPdfValue& dictionary, bool keepFilter) {
    if (dictionary.kind != PrPdfKind_Dictionary)
        return;
    for (uint32_t i = 0; i < dictionary.count; ++i) {
        const PrPdfEntry& entry = dictionary.entries[i];
        if (entry.key == "Length")
            continue;
        PR_ASSERT(keepFilter || (entry.key != "Filter" && entry.key != "DecodeParms"));
        prTextBufferAppendChar(out, ' ');
        PrPdfValue key = prPdfValueFromName(entry.key);
        prPdfValueWrite(&key, out);
        prTextBufferAppendChar(out, ' ');
        prPdfValueWrite(&entry.value, out);
    }
}

// Writes object `object` as a stream of `body`, with the entries of `dictionary` beside its length, and the Flate
// filter if the body is compressed.
void emitStream(PdfWriter& w, uint32_t object, PrStringView dictionary, PrByteView body, bool compressed) {
    w.offsets.data[object] = w.written;
    prTextBufferClear(&w.scratch);
    prTextBufferAppendU64(&w.scratch, object, 10);
    prTextBufferAppend(&w.scratch, " 0 obj\n<<");
    prTextBufferAppend(&w.scratch, dictionary);
    prTextBufferAppend(&w.scratch, " /Length ");
    prTextBufferAppendU64(&w.scratch, body.size, 10);
    if (compressed)
        prTextBufferAppend(&w.scratch, " /Filter /FlateDecode");
    prTextBufferAppend(&w.scratch, " >>\nstream\n");
    emitText(w, prTextBufferView(&w.scratch));
    emit(w, body);
    emitText(w, "\nendstream\nendobj\n");
}

// Compresses `data` as zlib into `encoded`, and returns the size of the compressed data, or zero if compressing does
// not make the data smaller.
size_t compress(const PrCompressCodecSet* codecs, PrByteView data, RawArray<uint8_t>& encoded) {
    if (data.size <= kUncompressedBytes)
        return 0;
    size_t bound = prCompressCodecSetEncodeBound(codecs, PrCompressFormat_Zlib, data.size);
    if (bound == 0)
        return 0;
    encoded.resize(uint32_t(bound));
    size_t written = 0;
    if (prCompressCodecSetEncode(codecs, PrCompressFormat_Zlib, PrCompressLevel_Default, data, encoded.data,
            &written) != PrStatus_Ok || written >= data.size)
        return 0;
    return written;
}

// Writes object `object` now as `kind` says, with the entries of a stream's `dictionary`. `encoded`, if it is not
// empty, is the compressed data of a stream to compress.
void emitBody(PdfWriter& w, uint32_t object, PdfBodyKind kind, PrStringView dictionary, PrByteView data, PrByteView encoded) {
    if (kind != PdfBodyKind_Object) {
        if (encoded.size != 0)
            emitStream(w, object, dictionary, encoded, true);
        else
            emitStream(w, object, dictionary, data, false);
        return;
    }
    w.offsets.data[object] = w.written;
    prTextBufferClear(&w.scratch);
    prTextBufferAppendU64(&w.scratch, object, 10);
    prTextBufferAppend(&w.scratch, " 0 obj\n");
    emitText(w, prTextBufferView(&w.scratch));
    emit(w, data);
    emitText(w, "\nendobj\n");
}

// Writes object `object` now, compressing a stream to compress on the calling thread.
void emitNow(PdfWriter& w, uint32_t object, PdfBodyKind kind, PrStringView dictionary, PrByteView data) {
    size_t encoded = 0;
    if (kind == PdfBodyKind_Compress && w.options.compress != nullptr)
        encoded = compress(w.options.compress, data, w.encoded);
    emitBody(w, object, kind, dictionary, data, PrByteView{w.encoded.data, encoded});
}

// Compresses the queued streams on the pool's threads, and writes the queued objects in their order.
void flushPending(PdfWriter& w) {
    if (w.pendingCount == 0)
        return;
    PrTaskPool* tasks = w.options.tasks;
    prTaskPoolRun(tasks, w.pendingCount, prTaskPoolWidth(tasks), [](void* PR_NULLABLE context, uint32_t index, uint32_t) {
        PdfWriter& writer = *static_cast<PdfWriter*>(context);
        PdfPending& queued = writer.pending.data[index];
        queued.encodedSize = 0;
        if (queued.kind == PdfBodyKind_Compress)
            queued.encodedSize = compress(writer.options.compress, PrByteView{queued.data.data, queued.data.count},
                queued.encoded);
    }, &w);
    for (uint32_t i = 0; i < w.pendingCount; ++i) {
        PdfPending& queued = w.pending.data[i];
        emitBody(w, queued.object, queued.kind, prTextBufferView(&queued.dictionary),
            PrByteView{queued.data.data, queued.data.count}, PrByteView{queued.encoded.data, queued.encodedSize});
    }
    w.pendingCount = 0;
    w.pendingBytes = 0;
}

// Writes object `object` as emitNow does, or, if the writer has a pool, queues it: a stream to compress, to be
// compressed with others on the pool's threads, and anything behind one, to be written in its turn.
void writeBody(PdfWriter& w, uint32_t object, PdfBodyKind kind, PrStringView dictionary, PrByteView data) {
    bool parallel = kind == PdfBodyKind_Compress && w.options.compress != nullptr && w.options.tasks != nullptr &&
        data.size > kUncompressedBytes;
    if (!parallel && w.pendingCount == 0) {
        emitNow(w, object, kind, dictionary, data);
        return;
    }
    if (w.pendingCount == w.pending.count)
        w.pending.emplace() = PdfPending{};
    PdfPending& queued = w.pending.data[w.pendingCount++];
    queued.object = object;
    queued.kind = kind;
    prTextBufferClear(&queued.dictionary);
    prTextBufferAppend(&queued.dictionary, dictionary);
    queued.data.clear();
    queued.data.append(data.data, uint32_t(data.size));
    w.pendingBytes += data.size;
    if (w.pendingCount == kPendingObjects || w.pendingBytes >= kPendingBytes)
        flushPending(w);
}

// Writes the object stream being gathered, if there is one.
void flushPacked(PdfWriter& w) {
    if (w.packedStream == 0)
        return;
    prTextBufferAppendChar(&w.packedIndex, '\n');
    uint32_t first = w.packedIndex.size;
    prTextBufferAppend(&w.packedIndex, prTextBufferView(&w.packed));
    PrTextBuffer dictionary{};
    prTextBufferAppend(&dictionary, " /Type /ObjStm /N ");
    prTextBufferAppendU64(&dictionary, w.packedCount, 10);
    prTextBufferAppend(&dictionary, " /First ");
    prTextBufferAppendU64(&dictionary, first, 10);
    writeBody(w, w.packedStream, PdfBodyKind_Compress, prTextBufferView(&dictionary),
        prStringBytes(prTextBufferView(&w.packedIndex)));
    prTextBufferReset(&dictionary);
    w.packedStream = 0;
    w.packedCount = 0;
    prTextBufferClear(&w.packedIndex);
    prTextBufferClear(&w.packed);
}

// Writes `w.out` as the syntax of object `object`: in an object stream if the writer gathers them, and on its own
// otherwise.
void writeSyntax(PdfWriter& w, uint32_t object) {
    if (w.options.objectStreamCapacity != 0) {
        if (w.packedStream == 0)
            w.packedStream = allocate(w);
        w.containers.data[object] = w.packedStream;
        w.offsets.data[object] = w.packedCount++;
        prTextBufferAppendU64(&w.packedIndex, object, 10);
        prTextBufferAppendChar(&w.packedIndex, ' ');
        prTextBufferAppendU64(&w.packedIndex, w.packed.size, 10);
        prTextBufferAppendChar(&w.packedIndex, ' ');
        prTextBufferAppend(&w.packed, prTextBufferView(&w.out));
        prTextBufferAppendChar(&w.packed, '\n');
        prTextBufferClear(&w.out);
        if (w.packedCount == w.options.objectStreamCapacity)
            flushPacked(w);
        return;
    }
    writeBody(w, object, PdfBodyKind_Object, {}, prStringBytes(prTextBufferView(&w.out)));
    prTextBufferClear(&w.out);
}

// Returns the object that `reference` names, which the writer reserved and has not written.
uint32_t reservedObject(const PdfWriter& w, PrPdfReference reference) {
    PR_ASSERT(!w.finished);
    PR_ASSERT(reference.number != kPrPdfObjectNone && reference.number < w.offsets.count && reference.generation == 0);
    PR_ASSERT(w.offsets.data[reference.number] == 0 && w.containers.data[reference.number] == 0);
    return reference.number;
}

// Returns the next free object after `object`, or zero if there is none: the link of a free entry (ISO 32000-2, 7.5.4).
uint32_t nextFree(const PdfWriter& w, uint32_t object) {
    for (uint32_t next = object + 1; next < w.offsets.count; ++next) {
        if (w.offsets.data[next] == 0 && w.containers.data[next] == 0)
            return next;
    }
    return 0;
}

// Appends the trailer's entries that the caller gave, leaving out those that the writer sets.
void appendTrailer(PrTextBuffer* out, const PrPdfValue& trailer) {
    if (trailer.kind != PrPdfKind_Dictionary)
        return;
    for (uint32_t i = 0; i < trailer.count; ++i) {
        const PrPdfEntry& entry = trailer.entries[i];
        PR_ASSERT(entry.key != "Encrypt");
        if (entry.key == "Size" || entry.key == "Prev" || entry.key == "XRefStm" || entry.key == "Type" ||
                entry.key == "W" || entry.key == "Index" || entry.key == "Length" || entry.key == "Filter" ||
                entry.key == "DecodeParms")
            continue;
        prTextBufferAppendChar(out, ' ');
        PrPdfValue key = prPdfValueFromName(entry.key);
        prPdfValueWrite(&key, out);
        prTextBufferAppendChar(out, ' ');
        prPdfValueWrite(&entry.value, out);
    }
}

void appendHex(PrTextBuffer* out, uint64_t value) {
    for (uint32_t shift = 64; shift != 0;) {
        shift -= 4;
        prTextBufferAppendChar(out, "0123456789ABCDEF"[(value >> shift) & 15]);
    }
}

// Appends the file's identifier (ISO 32000-2, 14.4), a hash of what the file holds before it, as both of its parts,
// since a new file's two identifiers are the same.
void appendIdentifier(PdfWriter& w, PrTextBuffer* out) {
    uint64_t made[2] = {w.hash, prHashBytes(&w.hash, sizeof(w.hash), kIdentifierSeed)};
    prTextBufferAppend(out, " /ID [<");
    appendHex(out, made[0]);
    appendHex(out, made[1]);
    prTextBufferAppend(out, "> <");
    appendHex(out, made[0]);
    appendHex(out, made[1]);
    prTextBufferAppend(out, ">]");
}

// Writes the cross-reference table (ISO 32000-2, 7.5.4), the trailer and the end of the file.
void writeXrefTable(PdfWriter& w, const PrPdfValue& trailer) {
    uint64_t xref = w.written;
    PrTextBuffer& out = w.out;
    prTextBufferClear(&out);
    prTextBufferAppend(&out, "xref\n0 ");
    prTextBufferAppendU64(&out, w.offsets.count, 10);
    prTextBufferAppendChar(&out, '\n');
    for (uint32_t i = 0; i < w.offsets.count; ++i) {
        // Each entry is 20 bytes: 10 digits of offset, or of the next free object, then 5 of generation.
        bool free = i == 0 || w.offsets.data[i] == 0;
        uint64_t field = free ? nextFree(w, i) : w.offsets.data[i];
        char digits[kPrU64TextMaxBytes];
        size_t count = prU64Format(field, digits, 10);
        for (size_t k = count; k < 10; ++k)
            prTextBufferAppendChar(&out, '0');
        prTextBufferAppend(&out, PrStringView{digits, count});
        if (i == 0)
            prTextBufferAppend(&out, " 65535 f\r\n");
        else
            prTextBufferAppend(&out, free ? " 00000 f\r\n" : " 00000 n\r\n");
    }
    prTextBufferAppend(&out, "trailer\n<< /Size ");
    prTextBufferAppendU64(&out, w.offsets.count, 10);
    appendTrailer(&out, trailer);
    if (prPdfDictionaryFind(&trailer, "ID") == nullptr)
        appendIdentifier(w, &out);
    prTextBufferAppend(&out, " >>\nstartxref\n");
    prTextBufferAppendU64(&out, xref, 10);
    prTextBufferAppend(&out, "\n%%EOF\n");
    emitText(w, prTextBufferView(&out));
    prTextBufferClear(&out);
}

// Writes the cross-reference stream (ISO 32000-2, 7.5.8), which also locates the objects in object streams, with the
// trailer's entries, and the end of the file. Each entry is its type, then a field as wide as the largest offset or
// object number needs, then two bytes.
void writeXrefStream(PdfWriter& w, const PrPdfValue& trailer) {
    uint32_t xref = allocate(w);
    uint64_t at = w.written;
    w.offsets.data[xref] = at;
    uint64_t largest = at > w.offsets.count ? at : w.offsets.count;
    uint32_t width = 1;
    while (width < 8 && (largest >> (8 * width)) != 0)
        ++width;
    RawArray<uint8_t> entries;
    entries.resize(w.offsets.count * (width + 3));
    uint8_t* entry = entries.data;
    for (uint32_t i = 0; i < w.offsets.count; ++i) {
        uint8_t type = 0;
        uint64_t field = 0;
        uint32_t last = 0;
        if (i != 0 && w.containers.data[i] != 0) {
            type = 2;
            field = w.containers.data[i];
            last = uint32_t(w.offsets.data[i]);
        } else if (i != 0 && w.offsets.data[i] != 0) {
            type = 1;
            field = w.offsets.data[i];
        } else {
            field = nextFree(w, i);
            last = i == 0 ? 0xffff : 0;
        }
        *entry++ = type;
        for (uint32_t k = width; k-- > 0;)
            *entry++ = uint8_t(field >> (8 * k));
        *entry++ = uint8_t(last >> 8);
        *entry++ = uint8_t(last);
    }
    PrTextBuffer dictionary{};
    prTextBufferAppend(&dictionary, " /Type /XRef /Size ");
    prTextBufferAppendU64(&dictionary, w.offsets.count, 10);
    prTextBufferAppend(&dictionary, " /W [1 ");
    prTextBufferAppendU64(&dictionary, width, 10);
    prTextBufferAppend(&dictionary, " 2]");
    appendTrailer(&dictionary, trailer);
    if (prPdfDictionaryFind(&trailer, "ID") == nullptr)
        appendIdentifier(w, &dictionary);
    emitNow(w, xref, PdfBodyKind_Compress, prTextBufferView(&dictionary), PrByteView{entries.data, entries.count});
    prTextBufferReset(&dictionary);
    entries.reset();
    prTextBufferClear(&w.out);
    prTextBufferAppend(&w.out, "startxref\n");
    prTextBufferAppendU64(&w.out, at, 10);
    prTextBufferAppend(&w.out, "\n%%EOF\n");
    emitText(w, prTextBufferView(&w.out));
    prTextBufferClear(&w.out);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrPdfWriter : PdfWriter {};

PrPdfWriterOptions prPdfWriterOptionsDefault(void) {
    return PrPdfWriterOptions{
        .version = PrPdfVersion{2, 0},
        .xref = PrPdfXrefForm_Table,
        .objectStreamCapacity = 0,
        .compress = nullptr,
        .tasks = nullptr,
    };
}

PrPdfWriter* prPdfWriterCreate(PrPdfWriteFn write, void* PR_NULLABLE context, const PrPdfWriterOptions* PR_NULLABLE options) {
    PrPdfWriter* w = allocZeroed<PrPdfWriter>();
    w->write = write;
    w->context = context;
    w->options = options != nullptr ? *options : prPdfWriterOptionsDefault();
    PR_ASSERT(w->options.objectStreamCapacity == 0 || w->options.xref == PrPdfXrefForm_Stream);
    PR_ASSERT(w->options.version.major <= 9 && w->options.version.minor <= 9);
    // Object 0 heads the list of free objects.
    allocate(*w);
    // The header, then a comment of bytes above 127, which marks the file as binary (ISO 32000-2, 7.5.2).
    char header[] = "%PDF-0.0\n%\xE2\xE3\xCF\xD3\n";
    header[5] = char('0' + w->options.version.major);
    header[7] = char('0' + w->options.version.minor);
    emitText(*w, PrStringView{header, sizeof(header) - 1});
    return w;
}

void prPdfWriterDestroy(PrPdfWriter* PR_NULLABLE writer) {
    if (writer == nullptr)
        return;
    for (PdfPending& queued : writer->pending) {
        prTextBufferReset(&queued.dictionary);
        queued.data.reset();
        queued.encoded.reset();
    }
    writer->pending.reset();
    writer->offsets.reset();
    writer->containers.reset();
    prTextBufferReset(&writer->packedIndex);
    prTextBufferReset(&writer->packed);
    prTextBufferReset(&writer->out);
    prTextBufferReset(&writer->scratch);
    writer->encoded.reset();
    prMemoryFree(writer);
}

PrPdfReference prPdfWriterReserve(PrPdfWriter* writer) {
    PR_ASSERT(!writer->finished);
    return PrPdfReference{allocate(*writer), 0};
}

void prPdfWriterWriteObject(PrPdfWriter* writer, PrPdfReference object, const PrPdfValue* value) {
    uint32_t number = reservedObject(*writer, object);
    if (value->kind != PrPdfKind_Stream) {
        prTextBufferClear(&writer->out);
        prPdfValueWrite(value, &writer->out);
        writeSyntax(*writer, number);
        return;
    }
    // A stream's data is already encoded by the filters that its dictionary names, so it is written as it is.
    PrTextBuffer dictionary{};
    appendEntries(&dictionary, value->stream->dictionary, true);
    writeBody(*writer, number, PdfBodyKind_Stream, prTextBufferView(&dictionary), value->stream->data);
    prTextBufferReset(&dictionary);
}

void prPdfWriterWriteStream(PrPdfWriter* writer, PrPdfReference object, const PrPdfValue* PR_NULLABLE dictionary,
        PrByteView data) {
    uint32_t number = reservedObject(*writer, object);
    PrTextBuffer entries{};
    if (dictionary != nullptr)
        appendEntries(&entries, *dictionary, false);
    writeBody(*writer, number, PdfBodyKind_Compress, prTextBufferView(&entries), data);
    prTextBufferReset(&entries);
}

uint64_t prPdfWriterOffset(const PrPdfWriter* writer) {
    return writer->written;
}

void prPdfWriterFinish(PrPdfWriter* writer, const PrPdfValue* trailer) {
    PR_ASSERT(!writer->finished);
    flushPacked(*writer);
    flushPending(*writer);
    if (writer->options.xref == PrPdfXrefForm_Stream)
        writeXrefStream(*writer, *trailer);
    else
        writeXrefTable(*writer, *trailer);
    writer->finished = true;
}

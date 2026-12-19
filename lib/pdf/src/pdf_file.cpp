// PDF files read from their bytes: cross-reference data, indirect objects resolved on demand and decrypted as they are
// parsed, recovery by scanning, and the decoding of streams.

#include "pr/pdf_file.h"

#include "pr/alloc.h"
#include "pr/arena.h"
#include "pr/assert.h"
#include "pr/hash_index.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/search.h"
#include "pr/sort.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/type_traits.h"

#include "pdf/src/pdf_decode.h"
#include "pdf/src/pdf_security.h"
#include "pdf/src/pdf_syntax.h"

namespace pr_impl {

namespace {

// How far into the bytes the header may start (ISO 32000-2, 7.5.2, counts offsets from the header and allows bytes
// before it).
constexpr size_t kHeaderSearchBytes = 1024;

// The most references that resolution follows from one value before it calls the chain a loop.
constexpr uint32_t kMaxReferenceChain = 32;

// How much decoded data of object streams is kept, of the streams read most recently.
constexpr uint64_t kObjectStreamBytes = 16 << 20;

// The kinds of cross-reference entry.
enum : uint8_t {
    PdfEntryKind_Free,
    PdfEntryKind_Direct,
    PdfEntryKind_Compressed,
};
typedef uint8_t PdfEntryKind;

// How far an object's resolution has come.
enum : uint8_t {
    PdfObjectState_Unparsed,
    PdfObjectState_Parsing,         // being parsed, so that a reference back to it is a loop
    PdfObjectState_Parsed,
};
typedef uint8_t PdfObjectState;

// An object as the cross-reference data gives it, and its value once it is parsed.
struct PdfObject {
    PrPdfValue value;
    uint64_t offset;                // Direct: where the object starts. Compressed: its index in its object stream.
                                    // Free: where the cross-reference section that lists it as free starts
    uint32_t number;
    uint32_t generation;
    uint32_t container;             // Compressed: the object stream
    uint32_t sequence;              // the order in which the entry was found, newest first, which decides duplicates
    PdfEntryKind kind;
    PdfObjectState state;
};

// The objects that an object stream's header lists, and its decoded data while it is among those read most recently.
struct PdfObjectStream {
    uint32_t number;
    bool valid;
    const PrBlob* PR_NULLABLE data;
    size_t first;                   // where the first object starts
    uint32_t count;
    uint32_t* PR_NULLABLE numbers;  // by index: the object number, in the file's arena
    uint64_t* PR_NULLABLE offsets;  // by index: the offset from `first`
    uint64_t* PR_NULLABLE ends;     // by index: the offset from `first` where the object ends, or UINT64_MAX
    uint64_t used;                  // when it was last read
};

// A cross-reference section as it is read: its entries and its trailer.
struct PdfSection {
    uint32_t firstEntry;            // in the list of entries being gathered
    PrPdfValue trailer;
};

struct PdfFile {
    const PrBlob* blob;
    const uint8_t* PR_NULLABLE bytes;   // the bytes from the header on, which every offset counts from
    size_t size;
    const PrCompressCodecSet* compress;
    PrPdfFileOptions options;
    PrPdfVersion version;
    PrMutex lock;
    Arena arena;                    // every value that the file parsed

    RawArray<PdfObject> objects;    // by number, increasing, one for each number
    RawArray<uint64_t> offsets;     // the offsets of the direct entries, in order, once a stream's bounds need them
    bool offsetsCurrent;
    RawArray<PdfObjectStream> objectStreams;
    KeyIndex streamIndex;           // by number
    uint64_t streamBytes;           // the decoded data that the object streams hold
    uint64_t streamClock;
    PrPdfValue trailer;
    bool opening;                   // the cross-reference data is being read, and no object resolves
    bool rebuilt;                   // the data was rebuilt by a scan, which places every entry it makes
    bool rebuildPending;            // a resolution found an entry whose offset holds another object
    uint64_t revision;

    // The security handler, which the trailer's /Encrypt names, is opened once the trailer is known and before any
    // other object is resolved, so that each object decrypts as it is parsed.
    bool securityOpened;            // the trailer has been read for /Encrypt, whatever it found
    bool encrypted;                 // the security handler is open, and objects decrypt
    PrStatus securityStatus;        // how opening it ended
    uint32_t encryptObject;         // the encryption dictionary's object, which is never decrypted, or kPrPdfObjectNone
    PdfSecurityHandler security;
};

// ---------------------------------------------------------------------------------------------------------------------
// Diagnostics

void report(PdfFile& file, PrPdfDiagnosticKind kind, uint32_t number, uint32_t generation, size_t offset, PrStringView detail) {
    if (file.options.diagnostics == nullptr)
        return;
    PrPdfDiagnostic diagnostic{
        .kind = kind,
        .object = PrPdfReference{number, generation},
        .offset = offset == kPdfNowhere ? kPrPdfOffsetNone : uint64_t(offset),
        .detail = detail,
    };
    prPdfDiagnosticsAdd(file.options.diagnostics, &diagnostic);
}

// Reports the damage that a parse found, if it found any.
void reportParse(PdfFile& file, const PdfParser& parser, uint32_t number, uint32_t generation) {
    if (parser.damage != kPdfNowhere)
        report(file, PrPdfDiagnosticKind_ObjectDamaged, number, generation, parser.damage,
            "the object breaks the syntax, and keeps what parsed");
}

// ---------------------------------------------------------------------------------------------------------------------
// Objects

PrPdfValue resolve(PdfFile& file, const PrPdfValue& value);

// Returns the index of object `number` in the file's objects, or kArrayMissing.
uint32_t findObject(const PdfFile& file, uint32_t number) {
    uint32_t low = 0;
    uint32_t high = file.objects.count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (file.objects.data[middle].number < number)
            low = middle + 1;
        else
            high = middle;
    }
    return low < file.objects.count && file.objects.data[low].number == number ? low : kArrayMissing;
}

// Returns the offset of the first direct entry after `offset`, or the end of the bytes.
uint64_t nextOffset(PdfFile& file, uint64_t offset) {
    if (!file.offsetsCurrent) {
        file.offsets.clear();
        for (const PdfObject& object : file.objects) {
            if (object.kind == PdfEntryKind_Direct)
                file.offsets.push(object.offset);
        }
        sortItems(file.offsets.span(), [](uint64_t a, uint64_t b) { return a < b; });
        file.offsetsCurrent = true;
    }
    uint32_t at = partitionPoint(0, file.offsets.count, [&](uint32_t i) { return file.offsets.data[i] <= offset; });
    return at < file.offsets.count ? file.offsets.data[at] : uint64_t(file.size);
}

// Returns the integer that `value` resolves to, or `fallback`.
int64_t integerOf(PdfFile& file, const PrPdfValue* PR_NULLABLE value, int64_t fallback) {
    if (value == nullptr)
        return fallback;
    PrPdfValue resolved = resolve(file, *value);
    return resolved.kind == PrPdfKind_Integer ? resolved.integer : fallback;
}

// The keys of a trailer that describe its own section rather than the file, which the file's trailer leaves out: the
// links to other sections, and a cross-reference stream's own entries.
constexpr PrStringView kSectionKeys[] = {
    "Prev", "XRefStm", "Type", "W", "Index", "Length", "Filter", "DecodeParms", "F", "FFilter", "FDecodeParms", "DL",
};

// Returns true if `key` is one of kSectionKeys.
bool isSectionKey(PrStringView key) {
    for (PrStringView sectionKey : kSectionKeys) {
        if (key == sectionKey)
            return true;
    }
    return false;
}

// Returns the value of `key` in a dictionary or stream, or null if it has none.
PrPdfValue lookup(const PrPdfValue& dictionary, PrStringView key) {
    const PrPdfValue* value = prPdfDictionaryFind(&dictionary, key);
    return value != nullptr ? *value : prPdfValueNull();
}

// Returns the bounds of a stream's data that starts at `start`, from its declared length if `length` is not negative
// and endstream follows it. Sets `*damaged` if the length was not used, and then the data ends at the first endstream
// or endobj after it, which ends the object. The end-of-line marker before endstream is not part of the data (ISO
// 32000-2, 7.3.8.1 and Table 5); a stream that lacks endstream keeps what precedes endobj whole. If another object of
// the cross-reference data starts before that keyword, the keyword is that object's, and the data is empty. The bounds
// depend on the cross-reference data alone, which is one for each revision, and not on what resolved first.
void streamBounds(PdfFile& file, size_t start, int64_t length, size_t* end, bool* damaged) {
    *damaged = false;
    if (length >= 0 && uint64_t(length) <= file.size - start) {
        PdfLexer lexer{file.bytes, file.size, start + size_t(length)};
        PdfToken token = pdfLexerNext(lexer);
        if (pdfTokenIs(lexer, token, "endstream")) {
            *end = start + size_t(length);
            return;
        }
    }
    *damaged = true;
    size_t endstream = pdfFind(file.bytes, file.size, start, "endstream");
    size_t endobj = pdfFind(file.bytes, endstream != kPdfNowhere ? endstream : file.size, start, "endobj");
    size_t at = endobj != kPdfNowhere ? endobj : endstream != kPdfNowhere ? endstream : file.size;
    if (nextOffset(file, start) < at) {
        *end = start;
        return;
    }
    if (at == endstream) {
        if (at > start && file.bytes[at - 1] == '\n')
            --at;
        if (at > start && file.bytes[at - 1] == '\r')
            --at;
    }
    *end = at;
}

// Returns where the value of object `number` and `generation` starts if the bytes at `offset` are its header (`number
// generation obj`), or kPdfNowhere.
size_t objectBody(const PdfFile& file, size_t offset, uint32_t number, uint32_t generation) {
    if (offset >= file.size)
        return kPdfNowhere;
    PdfLexer header{file.bytes, file.size, offset};
    uint32_t foundNumber = 0;
    uint32_t foundGeneration = 0;
    if (!pdfParseObjectHeader(header, &foundNumber, &foundGeneration) || foundNumber != number ||
            foundGeneration != generation)
        return kPdfNowhere;
    return header.at;
}

// Parses the indirect object at `offset` into `*out`. Returns false if the bytes there are not the header of object
// `number` and `generation`.
bool parseIndirect(PdfFile& file, size_t offset, uint32_t number, uint32_t generation, PrPdfValue* out) {
    size_t body = objectBody(file, offset, number, generation);
    if (body == kPdfNowhere)
        return false;
    PdfParser parser{};
    pdfParserBegin(parser, file.bytes, file.size, body, &file.arena);
    PrPdfValue value = prPdfValueNull();
    if (!pdfParseValue(parser, &value))
        parser.damage = parser.lexer.at;
    size_t after = parser.lexer.at;
    PdfToken token = pdfLexerNext(parser.lexer);
    reportParse(file, parser, number, generation);
    pdfParserReset(parser);
    if (pdfTokenIs(parser.lexer, token, "stream") && value.kind == PrPdfKind_Dictionary) {
        // The data starts after the end-of-line marker that follows the keyword, which is CR LF or LF, and a lone CR is
        // read as one too. Spaces and tabs that a writer put between the keyword and the marker are not data.
        size_t start = token.end;
        while (start < file.size && (file.bytes[start] == ' ' || file.bytes[start] == '\t'))
            ++start;
        start += pdfEndOfLine(file.bytes, file.size, start);
        int64_t length = integerOf(file, prPdfDictionaryFind(&value, "Length"), -1);
        size_t end = 0;
        bool damaged = false;
        streamBounds(file, start, length, &end, &damaged);
        if (damaged)
            report(file, PrPdfDiagnosticKind_StreamLength, number, generation, start,
                "the stream's /Length is missing or wrong, and its data ends where the object does");
        PrPdfStream* stream = file.arena.alloc<PrPdfStream>();
        *stream = PrPdfStream{
            .dictionary = value,
            .data = PrByteView{file.bytes + start, end - start},
            .offset = start,
        };
        *out = prPdfValueFromStream(stream);
        return true;
    }
    if (!pdfTokenIs(parser.lexer, token, "endobj") && parser.damage == kPdfNowhere)
        report(file, PrPdfDiagnosticKind_ObjectDamaged, number, generation, after, "the object lacks endobj");
    *out = value;
    return true;
}

PrStatus decodeStream(PdfFile& file, const PrPdfValue& stream, uint64_t limit, RawArray<uint8_t>& out,
    PrPdfFilter* undecoded, PrPdfValue* parameters, bool* applied);

// Returns a blob of `bytes`: a slice of the file's blob if they are among its bytes, which they are unless they are in
// an object stream, and a copy otherwise.
const PrBlob* fileSlice(PdfFile& file, PrByteView bytes) {
    PrByteView all = prBlobBytes(file.blob);
    if (bytes.data != nullptr && bytes.data >= all.data && bytes.data + bytes.size <= all.data + all.size)
        return prBlobSlice(file.blob, uint64_t(bytes.data - all.data), bytes.size);
    return prBlobCopy(bytes);
}

// Lets go of the decoded data of the object streams read least recently, past what the file keeps.
void trimObjectStreams(PdfFile& file) {
    while (file.streamBytes > kObjectStreamBytes) {
        PdfObjectStream* oldest = nullptr;
        for (PdfObjectStream& stream : file.objectStreams) {
            if (stream.data != nullptr && (oldest == nullptr || stream.used < oldest->used))
                oldest = &stream;
        }
        if (oldest == nullptr)
            return;
        file.streamBytes -= prBlobBytes(oldest->data).size;
        prBlobRelease(oldest->data);
        oldest->data = nullptr;
    }
}

// Lets go of every object stream, whose objects the cross-reference data may place elsewhere, or that decrypt.
void forgetObjectStreams(PdfFile& file) {
    for (PdfObjectStream& stream : file.objectStreams)
        prBlobRelease(stream.data);
    file.objectStreams.clear();
    file.streamIndex.clear();
    file.streamBytes = 0;
}

// Decodes the data of the object stream `value`, or returns null if it does not decode.
const PrBlob* PR_NULLABLE objectStreamData(PdfFile& file, const PrPdfValue& value) {
    RawArray<uint8_t> bytes;
    PrPdfFilter undecoded = PrPdfFilter_None;
    PrPdfValue parameters{};
    bool applied = false;
    PrStatus status = decodeStream(file, value, file.options.decodeLimit, bytes, &undecoded, &parameters, &applied);
    const PrBlob* data = nullptr;
    if ((status == PrStatus_Ok || status == PrStatus_Truncated) && undecoded == PrPdfFilter_None)
        data = applied ? pdfBlobFromArray(bytes) : fileSlice(file, value.stream->data);
    bytes.reset();
    return data;
}

// Returns the object stream `number`, reading its header the first time, with its data decoded. The pointer is valid
// until another object stream is read.
const PdfObjectStream& objectStream(PdfFile& file, uint32_t number) {
    uint32_t at = file.streamIndex.find(number, [&](uint32_t i) { return uint64_t(file.objectStreams.data[i].number); });
    if (at != kHashMissing) {
        PdfObjectStream& cached = file.objectStreams.data[at];
        cached.used = ++file.streamClock;
        if (cached.valid && cached.data == nullptr) {
            // Its data was let go, and decodes again from its value, which stays.
            PrPdfValue value = resolve(file, prPdfValueFromReference(PrPdfReference{number, 0}));
            cached.data = value.kind == PrPdfKind_Stream ? objectStreamData(file, value) : nullptr;
            if (cached.data == nullptr)
                cached.data = prBlobCopy(PrByteView{});
            file.streamBytes += prBlobBytes(cached.data).size;
            trimObjectStreams(file);
        }
        return cached;
    }
    PdfObjectStream decoded{};
    decoded.number = number;
    PrPdfValue value = resolve(file, prPdfValueFromReference(PrPdfReference{number, 0}));
    if (value.kind == PrPdfKind_Stream) {
        const PrBlob* data = objectStreamData(file, value);
        PrByteView view = data != nullptr ? prBlobBytes(data) : PrByteView{};
        int64_t count = integerOf(file, prPdfDictionaryFind(&value, "N"), -1);
        int64_t first = integerOf(file, prPdfDictionaryFind(&value, "First"), -1);
        // Each object of the header takes at least four bytes, which bounds a damaged /N.
        if (data != nullptr && count >= 0 && first >= 0 && uint64_t(first) <= view.size &&
                uint64_t(count) <= uint64_t(first) / 4 + 1) {
            // The header is N pairs of an object number and an offset from /First (ISO 32000-2, 7.5.7).
            decoded.first = size_t(first);
            decoded.numbers = file.arena.alloc<uint32_t>(uint32_t(count));
            decoded.offsets = file.arena.alloc<uint64_t>(uint32_t(count));
            PdfLexer lexer{view.data, size_t(first), 0};
            for (uint32_t i = 0; i < uint32_t(count); ++i) {
                PdfToken objectNumber = pdfLexerNext(lexer);
                PdfToken objectOffset = pdfLexerNext(lexer);
                if (objectNumber.kind != PdfTokenKind_Integer || objectOffset.kind != PdfTokenKind_Integer ||
                        objectNumber.integer < 0 || objectNumber.integer > UINT32_MAX || objectOffset.integer < 0)
                    break;
                decoded.numbers[i] = uint32_t(objectNumber.integer);
                decoded.offsets[i] = uint64_t(objectOffset.integer);
                decoded.count = i + 1;
            }
            // Each object ends where the next of the stream starts (ISO 32000-2, 7.5.7), even if no white space
            // separates the two, in whatever order the header lists them.
            decoded.ends = file.arena.alloc<uint64_t>(decoded.count);
            RawArray<uint32_t> order;
            for (uint32_t i = 0; i < decoded.count; ++i)
                order.push(i);
            const uint64_t* offsets = decoded.offsets;
            sortItems(order.span(), [&](uint32_t x, uint32_t y) { return offsets[x] < offsets[y]; });
            for (uint32_t i = 0; i < order.count;) {
                uint32_t same = i;
                while (same < order.count && offsets[order.data[same]] == offsets[order.data[i]])
                    ++same;
                uint64_t next = same < order.count ? offsets[order.data[same]] : UINT64_MAX;
                for (; i < same; ++i)
                    decoded.ends[order.data[i]] = next;
            }
            order.reset();
            decoded.valid = true;
            if (decoded.count != uint32_t(count))
                report(file, PrPdfDiagnosticKind_ObjectStreamDamaged, number, 0, kPdfNowhere,
                    "the object stream's header lists fewer objects than /N");
            decoded.data = data;
            file.streamBytes += view.size;
        } else {
            prBlobRelease(data);
        }
    }
    if (!decoded.valid)
        report(file, PrPdfDiagnosticKind_ObjectStreamDamaged, number, 0, kPdfNowhere,
            "the object stream does not decode, or lacks /N or /First");
    decoded.used = ++file.streamClock;
    file.objectStreams.push(decoded);
    file.streamIndex.insert(number, file.objectStreams.count - 1);
    // The stream read last is the most recent, so trimming keeps its data.
    trimObjectStreams(file);
    return file.objectStreams.last();
}

// Parses object `number`, whose entry is compressed in `container` at `index`.
PrPdfValue parseCompressed(PdfFile& file, uint32_t number, uint32_t container, uint64_t index) {
    const PdfObjectStream& stream = objectStream(file, container);
    if (!stream.valid)
        return prPdfValueNull();
    uint32_t at = index < stream.count && stream.numbers[index] == number ? uint32_t(index) : kArrayMissing;
    if (at == kArrayMissing) {
        // The entry's index is wrong, so the object is found by its number in the header.
        for (uint32_t i = 0; i < stream.count && at == kArrayMissing; ++i) {
            if (stream.numbers[i] == number)
                at = i;
        }
        if (at == kArrayMissing) {
            report(file, PrPdfDiagnosticKind_ObjectStreamDamaged, number, 0, kPdfNowhere,
                "the object stream does not hold the object");
            return prPdfValueNull();
        }
        report(file, PrPdfDiagnosticKind_ObjectStreamDamaged, number, 0, kPdfNowhere,
            "the object is at another index of its object stream");
    }
    PrByteView bytes = prBlobBytes(stream.data);
    uint64_t start = stream.first + stream.offsets[at];
    if (start >= bytes.size)
        return prPdfValueNull();
    uint64_t end = stream.ends[at] < bytes.size - stream.first ? stream.first + stream.ends[at] : bytes.size;
    PdfParser parser{};
    pdfParserBegin(parser, bytes.data, size_t(end), size_t(start), &file.arena);
    PrPdfValue value = prPdfValueNull();
    if (!pdfParseValue(parser, &value))
        parser.damage = parser.lexer.at;
    reportParse(file, parser, number, 0);
    pdfParserReset(parser);
    return value;
}

// ---------------------------------------------------------------------------------------------------------------------
// Decryption

// Returns the bytes of `data` decrypted by `method` as of `object`'s, in the file's arena, reporting damage.
PrByteView decrypt(PdfFile& file, PrPdfCryptMethod method, PrPdfReference object, PrByteView data, PrStringView what) {
    RawArray<uint8_t> plain;
    PrStatus status = pdfSecurityDecrypt(file.security, method, object, data, plain);
    if (status == PrStatus_Truncated)
        report(file, PrPdfDiagnosticKind_DecryptDamaged, object.number, object.generation, kPdfNowhere, what);
    else if (status == PrStatus_NotSupported)
        report(file, PrPdfDiagnosticKind_EncryptionUnsupported, object.number, object.generation, kPdfNowhere,
            "the crypt filter that applies is of a method that the reader does not support, or is not defined, and "
                "the data is kept as it is");
    else if (status == PrStatus_NotAllowed)
        report(file, PrPdfDiagnosticKind_PasswordRequired, object.number, object.generation, kPdfNowhere,
            "the embedded file is encrypted by a filter that needs the password, which was not given, and is empty");
    PrByteView out{file.arena.copy(plain.data, plain.count), plain.count};
    plain.reset();
    return out;
}

// Returns true if a dictionary is a signature's, whose /Contents is not encrypted (ISO 32000-2, 7.6.2): it has
// /ByteRange, and its /Type, if it has one, is /Sig or /DocTimeStamp (Table 255).
bool isSignature(const PrPdfValue& dictionary) {
    if (prPdfDictionaryFind(&dictionary, "ByteRange") == nullptr)
        return false;
    const PrPdfValue* type = prPdfDictionaryFind(&dictionary, "Type");
    return type == nullptr || prPdfValueIsName(type, "Sig") || prPdfValueIsName(type, "DocTimeStamp");
}

// Decrypts the strings that `value` holds, a value of `object` that the file parsed into its arena, in place.
void decryptStrings(PdfFile& file, PrPdfReference object, PrPdfValue& value) {
    switch (value.kind) {
        case PrPdfKind_String: {
            PrByteView plain = decrypt(file, file.security.encryption.strings, object,
                PrByteView{value.string, value.count}, "a string's encrypted data is not whole blocks or its padding "
                    "is wrong, and keeps what decrypted");
            value.string = plain.data;
            value.count = uint32_t(plain.size);
            return;
        }
        case PrPdfKind_Array:
            for (uint32_t i = 0; i < value.count; ++i)
                decryptStrings(file, object, const_cast<PrPdfValue&>(value.items[i]));
            return;
        case PrPdfKind_Dictionary: {
            bool signature = isSignature(value);
            for (uint32_t i = 0; i < value.count; ++i) {
                PrPdfEntry& entry = const_cast<PrPdfEntry&>(value.entries[i]);
                if (!(signature && entry.key == "Contents"))
                    decryptStrings(file, object, entry.value);
            }
            return;
        }
        default:
            return;
    }
}

// Returns the method that a stream of the file is encrypted by (ISO 32000-2, 7.6.5): that of the crypt filter that its
// first filter names, if that is /Crypt; else the embedded files' for an embedded file, none for metadata if
// /EncryptMetadata is false, and the streams' for any other.
PrPdfCryptMethod streamMethod(PdfFile& file, const PrPdfValue& stream) {
    const PrPdfEncryption& e = file.security.encryption;
    PrPdfValue filter = resolve(file, lookup(stream, "Filter"));
    PrPdfValue first = filter.kind == PrPdfKind_Array && filter.count != 0 ? resolve(file, filter.items[0]) : filter;
    if (prPdfValueIsName(&first, "Crypt")) {
        PrPdfValue parameters = resolve(file, lookup(stream, "DecodeParms"));
        if (parameters.kind == PrPdfKind_Array)
            parameters = parameters.count != 0 ? resolve(file, parameters.items[0]) : prPdfValueNull();
        PrPdfValue name = resolve(file, lookup(parameters, "Name"));
        PrPdfCryptMethod method = PrPdfCryptMethod_None;
        if (name.kind == PrPdfKind_Name && !pdfSecurityFilter(file.security, prPdfValueName(&name), &method))
            return PrPdfCryptMethod_Unsupported;
        return method;
    }
    PrPdfValue type = resolve(file, lookup(stream, "Type"));
    if (prPdfValueIsName(&type, "EmbeddedFile"))
        return e.embeddedFiles;
    if (prPdfValueIsName(&type, "Metadata") && !e.encryptMetadata)
        return PrPdfCryptMethod_None;
    return e.streams;
}

// Decrypts what `value`, the value of `object` as the file parsed it from its own offset, holds: its strings, and a
// stream's data. A cross-reference stream is never encrypted (ISO 32000-2, 7.5.8.2 and 7.6.2).
void decryptObject(PdfFile& file, PrPdfReference object, PrPdfValue& value) {
    if (value.kind != PrPdfKind_Stream) {
        decryptStrings(file, object, value);
        return;
    }
    PrPdfStream& stream = const_cast<PrPdfStream&>(*value.stream);
    PrPdfValue type = resolve(file, lookup(stream.dictionary, "Type"));
    if (prPdfValueIsName(&type, "XRef"))
        return;
    decryptStrings(file, object, stream.dictionary);
    stream.data = decrypt(file, streamMethod(file, value), object, stream.data,
        "the stream's encrypted data is not whole blocks or its padding is wrong, and keeps what decrypted");
}

// Returns the value of object `number` of `generation`, parsing it the first time. An entry whose offset holds another
// object asks for the data to be rebuilt (rebuildPending), which the call that resolves does before it resolves again;
// the object is not kept, and resolves to null until then.
PrPdfValue resolveObject(PdfFile& file, uint32_t number, uint32_t generation) {
    if (file.opening)
        return prPdfValueNull();
    uint32_t index = findObject(file, number);
    if (index == kArrayMissing)
        return prPdfValueNull();
    PdfObject object = file.objects.data[index];
    if (object.kind == PdfEntryKind_Free || object.generation != generation)
        return prPdfValueNull();
    if (object.state == PdfObjectState_Parsed)
        return object.value;
    if (object.state == PdfObjectState_Parsing) {
        report(file, PrPdfDiagnosticKind_ReferenceLoop, number, generation, kPdfNowhere,
            "the object refers to itself while it is parsed, and the reference is null");
        return prPdfValueNull();
    }
    file.objects.data[index].state = PdfObjectState_Parsing;
    PrPdfValue value = prPdfValueNull();
    bool found = true;
    if (object.kind == PdfEntryKind_Direct) {
        found = parseIndirect(file, size_t(object.offset), number, generation, &value);
        if (found && file.encrypted && number != file.encryptObject)
            decryptObject(file, PrPdfReference{number, generation}, value);
    } else {
        value = parseCompressed(file, number, object.container, object.offset);
    }
    // An entry of the file's own data that holds another object means that the data is wrong, as opening would have
    // found had it checked every entry. A rebuilt file's entries are where the scan found them.
    if (!found) {
        report(file, PrPdfDiagnosticKind_ObjectMisplaced, number, generation, size_t(object.offset),
            "the entry's offset holds another object or none");
        if (!file.rebuilt) {
            file.objects.data[index].state = PdfObjectState_Unparsed;
            file.rebuildPending = true;
            return prPdfValueNull();
        }
    }
    file.objects.data[index].value = value;
    file.objects.data[index].state = PdfObjectState_Parsed;
    return value;
}

PrPdfValue resolve(PdfFile& file, const PrPdfValue& value) {
    PrPdfValue resolved = value;
    for (uint32_t i = 0; resolved.kind == PrPdfKind_Reference; ++i) {
        if (i == kMaxReferenceChain) {
            report(file, PrPdfDiagnosticKind_ReferenceLoop, value.reference.number, value.reference.generation,
                kPdfNowhere, "the chain of references loops, and resolves to null");
            return prPdfValueNull();
        }
        resolved = resolveObject(file, resolved.reference.number, resolved.reference.generation);
    }
    return resolved;
}

// ---------------------------------------------------------------------------------------------------------------------
// Streams

// Appends the filters of a stream and their decode parameters, resolved, to arrays of equal length. Returns false if
// /Filter is neither a name nor an array (ISO 32000-2, Table 5), which names no filter that the data can be read
// through.
bool streamFilters(PdfFile& file, const PrPdfValue& stream, RawArray<PrPdfValue>& filters,
        RawArray<PrPdfValue>& parameters) {
    PrPdfValue filter = resolve(file, lookup(stream, "Filter"));
    PrPdfValue decodeParameters = resolve(file, lookup(stream, "DecodeParms"));
    if (filter.kind == PrPdfKind_Null)
        return true;
    if (filter.kind == PrPdfKind_Name) {
        filters.push(filter);
        bool listed = decodeParameters.kind == PrPdfKind_Array && decodeParameters.count != 0;
        parameters.push(listed ? resolve(file, decodeParameters.items[0]) : decodeParameters);
        return true;
    }
    if (filter.kind != PrPdfKind_Array)
        return false;
    for (uint32_t i = 0; i < filter.count; ++i) {
        filters.push(resolve(file, filter.items[i]));
        PrPdfValue parameter = prPdfValueNull();
        if (decodeParameters.kind == PrPdfKind_Array && i < decodeParameters.count)
            parameter = resolve(file, decodeParameters.items[i]);
        else if (decodeParameters.kind == PrPdfKind_Dictionary && filter.count == 1)
            parameter = decodeParameters;
        parameters.push(parameter);
    }
    return true;
}

// Returns the parameters of a decode parameters dictionary, each entry resolved.
PrPdfFilterParameters filterParameters(PdfFile& file, const PrPdfValue& dictionary) {
    PrPdfFilterParameters p = prPdfFilterParametersDefault();
    if (dictionary.kind != PrPdfKind_Dictionary)
        return p;
    auto read = [&](PrStringView key, uint32_t fallback) {
        int64_t value = integerOf(file, prPdfDictionaryFind(&dictionary, key), fallback);
        return value < 0 ? 0 : value > int64_t(UINT32_MAX) ? UINT32_MAX : uint32_t(value);
    };
    p.predictor = read("Predictor", p.predictor);
    p.colors = read("Colors", p.colors);
    p.bitsPerComponent = read("BitsPerComponent", p.bitsPerComponent);
    p.columns = read("Columns", p.columns);
    p.earlyChange = read("EarlyChange", 1) != 0;
    return p;
}

// Decodes `stream` through its filters up to the first that is an image codec's, appending to `out`. Sets `*undecoded`
// and `*parameters` to that filter and its parameters, and `*applied` if any filter was applied. The data is copied to
// `out` only if a filter was applied. Reports damage and what is not supported.
PrStatus decodeStream(PdfFile& file, const PrPdfValue& stream, uint64_t limit, RawArray<uint8_t>& out,
        PrPdfFilter* undecoded, PrPdfValue* parameters, bool* applied) {
    *undecoded = PrPdfFilter_None;
    *parameters = prPdfValueNull();
    *applied = false;
    const PrPdfStream& s = *stream.stream;
    uint32_t number = kPrPdfObjectNone;
    if (prPdfDictionaryFind(&stream, "F") != nullptr) {
        report(file, PrPdfDiagnosticKind_FilterUnsupported, number, 0, size_t(s.offset),
            "the stream's data is in an external file");
        return PrStatus_NotSupported;
    }
    RawArray<PrPdfValue> filters;
    RawArray<PrPdfValue> parameterList;
    if (!streamFilters(file, stream, filters, parameterList)) {
        report(file, PrPdfDiagnosticKind_FilterUnsupported, number, 0, size_t(s.offset),
            "the stream's /Filter is neither a name nor an array of names");
        filters.reset();
        parameterList.reset();
        return PrStatus_NotSupported;
    }
    RawArray<uint8_t> input;
    PrByteView current = s.data;
    PrStatus status = PrStatus_Ok;
    for (uint32_t i = 0; i < filters.count; ++i) {
        PrStringView name = prPdfValueName(&filters.data[i]);
        PrPdfFilter filter = prPdfFilterFromName(name);
        if (prPdfFilterIsImageCodec(filter)) {
            if (i + 1 != filters.count) {
                report(file, PrPdfDiagnosticKind_FilterUnsupported, number, 0, size_t(s.offset),
                    "an image codec's filter is followed by another filter");
                status = PrStatus_NotSupported;
                break;
            }
            *undecoded = filter;
            *parameters = parameterList.data[i];
            break;
        }
        if (filter == PrPdfFilter_Crypt) {
            // The Identity crypt filter, which an unnamed one is, leaves the data as it is (ISO 32000-2, 7.4.10), and
            // an encrypted file applied any other as it decrypted the stream.
            const PrPdfValue* cryptName = prPdfDictionaryFind(&parameterList.data[i], "Name");
            if (file.encrypted || cryptName == nullptr || prPdfValueIsName(cryptName, "Identity"))
                continue;
            filter = PrPdfFilter_None;
        }
        if (filter == PrPdfFilter_None) {
            report(file, PrPdfDiagnosticKind_FilterUnsupported, number, 0, size_t(s.offset),
                "the stream names a filter that the reader does not decode");
            status = PrStatus_NotSupported;
            break;
        }
        RawArray<uint8_t> decoded;
        PrStatus result = pdfDecode(filter, filterParameters(file, parameterList.data[i]), current, file.compress, limit,
            decoded);
        input.reset();
        input = decoded;
        current = PrByteView{input.data, input.count};
        *applied = true;
        if (result == PrStatus_Truncated) {
            report(file, PrPdfDiagnosticKind_FilterDamaged, number, 0, size_t(s.offset),
                "the stream's data does not decode whole, and keeps what decoded");
            status = PrStatus_Truncated;
        } else if (result != PrStatus_Ok) {
            status = result;
            break;
        }
    }
    filters.reset();
    parameterList.reset();
    if (status != PrStatus_Ok && status != PrStatus_Truncated) {
        input.reset();
        return status;
    }
    if (*applied) {
        if (out.count == 0) {
            out.reset();
            out = input;
        } else {
            out.append(input.data, input.count);
            input.reset();
        }
    }
    return status;
}

// ---------------------------------------------------------------------------------------------------------------------
// Cross-reference data

// Appends the entries of a cross-reference table whose keyword ends at `at` (ISO 32000-2, 7.5.4), and parses the
// trailer after it into `*trailer`. Returns false if the table does not parse.
bool readTable(PdfFile& file, size_t at, RawArray<PdfObject>& entries, uint32_t sequence, PrPdfValue* trailer) {
    PdfLexer lexer{file.bytes, file.size, at};
    for (;;) {
        size_t before = lexer.at;
        PdfToken first = pdfLexerNext(lexer);
        if (pdfTokenIs(lexer, first, "trailer"))
            break;
        PdfToken count = pdfLexerNext(lexer);
        if (first.kind != PdfTokenKind_Integer || count.kind != PdfTokenKind_Integer || first.integer < 0 ||
                count.integer < 0 || first.integer + count.integer > int64_t(UINT32_MAX))
            return false;
        uint32_t number = uint32_t(first.integer);
        for (int64_t i = 0; i < count.integer; ++i) {
            PdfToken offset = pdfLexerNext(lexer);
            PdfToken generation = pdfLexerNext(lexer);
            PdfToken kind = pdfLexerNext(lexer);
            bool used = pdfTokenIs(lexer, kind, "n");
            if (offset.kind != PdfTokenKind_Integer || generation.kind != PdfTokenKind_Integer || offset.integer < 0 ||
                    generation.integer < 0 || generation.integer > int64_t(UINT32_MAX) ||
                    (!used && !pdfTokenIs(lexer, kind, "f")))
                return false;
            // A table whose first section starts at 1 with the free head that belongs at 0 is numbered from 0.
            if (i == 0 && number == 1 && !used && generation.integer == 65535) {
                report(file, PrPdfDiagnosticKind_XrefDamaged, kPrPdfObjectNone, 0, before,
                    "the table's first section starts at 1 with the entry of object 0, and is read from 0");
                number = 0;
            }
            PdfObject& entry = entries.emplace();
            entry = PdfObject{
                .offset = uint64_t(offset.integer),
                .number = number + uint32_t(i),
                .generation = uint32_t(generation.integer),
                .sequence = sequence,
                // An object in use at offset zero is no object.
                .kind = used && offset.integer != 0 ? PdfEntryKind_Direct : PdfEntryKind_Free,
            };
        }
    }
    PdfParser parser{};
    pdfParserBegin(parser, file.bytes, file.size, lexer.at, &file.arena);
    PrPdfValue value = prPdfValueNull();
    bool parsed = pdfParseValue(parser, &value) && value.kind == PrPdfKind_Dictionary;
    if (parsed && parser.damage != kPdfNowhere)
        report(file, PrPdfDiagnosticKind_XrefDamaged, kPrPdfObjectNone, 0, parser.damage,
            "the trailer breaks the syntax, and keeps what parsed");
    pdfParserReset(parser);
    *trailer = value;
    return parsed;
}

// Appends the entries of the cross-reference stream at `offset` (ISO 32000-2, 7.5.8), and sets `*trailer` to its
// dictionary. Returns false if the bytes there are not a cross-reference stream.
bool readStream(PdfFile& file, size_t offset, RawArray<PdfObject>& entries, uint32_t sequence, PrPdfValue* trailer) {
    PdfLexer lexer{file.bytes, file.size, offset};
    uint32_t number = 0;
    uint32_t generation = 0;
    if (!pdfParseObjectHeader(lexer, &number, &generation))
        return false;
    PrPdfValue value = prPdfValueNull();
    if (!parseIndirect(file, offset, number, generation, &value) || value.kind != PrPdfKind_Stream)
        return false;
    PrPdfValue type = lookup(value, "Type");
    if (!prPdfValueIsName(&type, "XRef"))
        return false;
    const PrPdfValue* w = prPdfDictionaryFind(&value, "W");
    if (w == nullptr || w->kind != PrPdfKind_Array || w->count != 3)
        return false;
    uint32_t widths[3];
    for (uint32_t i = 0; i < 3; ++i) {
        if (w->items[i].kind != PrPdfKind_Integer || w->items[i].integer < 0 || w->items[i].integer > 8)
            return false;
        widths[i] = uint32_t(w->items[i].integer);
    }
    uint32_t rowBytes = widths[0] + widths[1] + widths[2];
    if (rowBytes == 0)
        return false;
    RawArray<uint8_t> data;
    PrPdfFilter undecoded = PrPdfFilter_None;
    PrPdfValue parameters{};
    bool applied = false;
    PrStatus status = decodeStream(file, value, file.options.decodeLimit, data, &undecoded, &parameters, &applied);
    if ((status != PrStatus_Ok && status != PrStatus_Truncated) || undecoded != PrPdfFilter_None) {
        data.reset();
        return false;
    }
    PrByteView bytes = applied ? PrByteView{data.data, data.count} : value.stream->data;
    int64_t size = integerOf(file, prPdfDictionaryFind(&value, "Size"), 0);
    const PrPdfValue* index = prPdfDictionaryFind(&value, "Index");
    PrPdfValue whole[2] = {prPdfValueFromInteger(0), prPdfValueFromInteger(size)};
    PrPdfValue defaultIndex = prPdfValueFromArray(whole, 2);
    if (index == nullptr || index->kind != PrPdfKind_Array)
        index = &defaultIndex;
    // The cross-reference stream is itself an object of the file, at the offset that led here (ISO 32000-2, 7.5.8.1),
    // whatever its rows say of its number: a row that lists it as free, or elsewhere, is wrong. It wins over them,
    // since settling keeps the first of a section's entries for a number and this one comes before the rows.
    PdfObject& self = entries.emplace();
    self = PdfObject{
        .offset = offset,
        .number = number,
        .generation = generation,
        .sequence = sequence,
        .kind = PdfEntryKind_Direct,
    };
    size_t at = 0;
    bool complete = true;
    for (uint32_t pair = 0; pair + 1 < index->count; pair += 2) {
        const PrPdfValue& first = index->items[pair];
        const PrPdfValue& count = index->items[pair + 1];
        if (first.kind != PrPdfKind_Integer || count.kind != PrPdfKind_Integer || first.integer < 0 ||
                count.integer < 0 || first.integer + count.integer > int64_t(UINT32_MAX))
            break;
        if (uint64_t(count.integer) > (bytes.size - at) / rowBytes)
            complete = false;
        for (int64_t i = 0; i < count.integer && at + rowBytes <= bytes.size; ++i) {
            uint64_t fields[3];
            for (uint32_t f = 0; f < 3; ++f) {
                uint64_t field = 0;
                for (uint32_t b = 0; b < widths[f]; ++b)
                    field = field << 8 | bytes.data[at++];
                fields[f] = field;
            }
            // A missing type field means type 1 (ISO 32000-2, Table 17).
            uint64_t entryType = widths[0] == 0 ? 1 : fields[0];
            if (entryType > 2)
                continue;
            PdfObject& entry = entries.emplace();
            entry = PdfObject{.number = uint32_t(first.integer + i), .sequence = sequence};
            if (entryType == 0) {
                entry.kind = PdfEntryKind_Free;
                entry.generation = uint32_t(fields[2]);
            } else if (entryType == 1) {
                entry.kind = fields[1] != 0 ? PdfEntryKind_Direct : PdfEntryKind_Free;
                entry.offset = fields[1];
                entry.generation = uint32_t(fields[2]);
            } else {
                entry.kind = PdfEntryKind_Compressed;
                entry.container = uint32_t(fields[1]);
                entry.offset = fields[2];
            }
        }
    }
    data.reset();
    // Data that did not decode whole and lacks rows that /Index lists is damage, and the rows it does give may be
    // wrong: the section is not read. Data that ended early with every row there, as a Flate stream that lacks its
    // checksum does, is read.
    if (status != PrStatus_Ok && !complete)
        return false;
    *trailer = value.stream->dictionary;
    return true;
}

// Sorts the entries by number, and keeps for each number the newest, which has the lowest sequence. The values of the
// file's objects that are already parsed carry over to entries whose location has not changed.
void settleEntries(PdfFile& file, RawArray<PdfObject>& entries) {
    stableSortItems(Span<PdfObject>(entries.data, entries.count), [](const PdfObject& a, const PdfObject& b) {
        return a.number != b.number ? a.number < b.number : a.sequence < b.sequence;
    });
    uint32_t kept = 0;
    for (uint32_t i = 0; i < entries.count; ++i) {
        if (kept != 0 && entries.data[kept - 1].number == entries.data[i].number)
            continue;
        entries.data[kept++] = entries.data[i];
    }
    entries.count = kept;
    for (PdfObject& entry : entries) {
        entry.state = PdfObjectState_Unparsed;
        entry.value = prPdfValueNull();
        uint32_t index = findObject(file, entry.number);
        if (index == kArrayMissing)
            continue;
        const PdfObject& old = file.objects.data[index];
        if (old.state == PdfObjectState_Parsed && old.kind == entry.kind && old.offset == entry.offset &&
                old.container == entry.container && old.generation == entry.generation) {
            entry.value = old.value;
            entry.state = old.state;
        }
    }
}

// Returns the file's trailer from the trailer of its newest section: the entries that describe the file, without those
// that describe the section.
PrPdfValue fileTrailer(PdfFile& file, const PrPdfValue& trailer) {
    RawArray<PrPdfEntry> kept;
    if (trailer.kind == PrPdfKind_Dictionary) {
        for (uint32_t i = 0; i < trailer.count; ++i) {
            if (!isSectionKey(trailer.entries[i].key))
                kept.push(trailer.entries[i]);
        }
    }
    PrPdfValue result = prPdfValueFromEntries(file.arena.copy(kept.data, kept.count), kept.count);
    kept.reset();
    return result;
}

// Returns true if the bytes at `at` begin an object header that is the start of a token: what precedes it is the start
// of the file, white space or a delimiter.
bool startsToken(const PdfFile& file, size_t at) {
    return at == 0 || !pdfIsRegular(file.bytes[at - 1]);
}

// Returns true if the cross-reference sections that were read before a rebuild delete the object `number` that the
// rebuild found at `offset`: the newest section that lists the number lists it as free, and comes after the object, so
// the object is one that an update deleted. `freed` is in number order.
bool deleted(const RawArray<PdfObject>& freed, uint32_t number, uint64_t offset) {
    uint32_t low = 0;
    uint32_t high = freed.count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (freed.data[middle].number < number)
            low = middle + 1;
        else
            high = middle;
    }
    return low < freed.count && freed.data[low].number == number && freed.data[low].offset > offset;
}

void openSecurity(PdfFile& file);
void findRoot(PdfFile& file);

// Rebuilds the cross-reference data from the file's bytes: every `number generation obj`, the objects of every object
// stream, and every trailer, where those later in the file are newer. An object that the sections read before the
// rebuild delete stays deleted. It runs on the sections' data with no value of it parsed and the security handler
// closed, as the file opens or once a resolution found an entry wrong, so that it makes the same data either way; and
// it opens the security handler.
void rebuild(PdfFile& file) {
    PR_ASSERT(!file.securityOpened && file.objectStreams.count == 0);
    file.rebuilt = true;
    file.offsetsCurrent = false;
    report(file, PrPdfDiagnosticKind_XrefRebuilt, kPrPdfObjectNone, 0, kPdfNowhere,
        "the cross-reference data was rebuilt by scanning the file for objects and trailers");
    RawArray<PdfObject> freed;
    for (const PdfObject& entry : file.objects) {
        if (entry.kind == PdfEntryKind_Free)
            freed.push(entry);
    }

    // Every trailer and cross-reference stream dictionary, with where it is.
    struct Found {
        size_t offset;
        PrPdfValue trailer;
    };
    RawArray<Found> trailers;
    for (size_t at = pdfFind(file.bytes, file.size, 0, "trailer"); at != kPdfNowhere;
            at = pdfFind(file.bytes, file.size, at + 7, "trailer")) {
        if (!startsToken(file, at))
            continue;
        PdfParser parser{};
        pdfParserBegin(parser, file.bytes, file.size, at + 7, &file.arena);
        PrPdfValue value = prPdfValueNull();
        if (pdfParseValue(parser, &value) && value.kind == PrPdfKind_Dictionary)
            trailers.push(Found{.offset = at, .trailer = value});
        pdfParserReset(parser);
    }
    RawArray<PdfObject> entries;
    uint32_t found = 0;
    for (size_t at = 0; at < file.size;) {
        size_t keyword = pdfFind(file.bytes, file.size, at, "obj");
        if (keyword == kPdfNowhere)
            break;
        at = keyword + 3;
        if (!startsToken(file, keyword) || (keyword + 3 < file.size && pdfIsRegular(file.bytes[keyword + 3])))
            continue;
        // Walk back over the generation and the number, each after white space.
        size_t walk = keyword;
        uint64_t parts[2] = {0, 0};
        bool ok = true;
        size_t start = 0;
        for (uint32_t part = 0; part < 2 && ok; ++part) {
            size_t end = walk;
            while (end > 0 && pdfIsWhitespace(file.bytes[end - 1]))
                --end;
            size_t digits = end;
            while (digits > 0 && file.bytes[digits - 1] >= '0' && file.bytes[digits - 1] <= '9')
                --digits;
            ok = digits < end && end < walk && end - digits <= 10;
            uint64_t value = 0;
            for (size_t i = digits; i < end && ok; ++i)
                value = value * 10 + uint64_t(file.bytes[i] - '0');
            parts[1 - part] = value;
            walk = digits;
            start = digits;
        }
        if (!ok || !startsToken(file, start) || parts[0] == 0 || parts[0] > UINT32_MAX || parts[1] > UINT32_MAX ||
                deleted(freed, uint32_t(parts[0]), start))
            continue;
        PdfObject& entry = entries.emplace();
        entry = PdfObject{
            .offset = start,
            .number = uint32_t(parts[0]),
            .generation = uint32_t(parts[1]),
            .sequence = found++,
            .kind = PdfEntryKind_Direct,
        };
    }
    // Later objects are newer, so their sequence, which orders newest first, counts down from the end.
    for (PdfObject& entry : entries)
        entry.sequence = found - entry.sequence;
    settleEntries(file, entries);
    file.objects.reset();
    file.objects = entries;
    file.offsetsCurrent = false;

    // The cross-reference streams' dictionaries are trailers too. The file's trailer names its encryption, which
    // decrypts the objects as they are parsed, so until the security handler is open they are parsed without being
    // kept: a cross-reference stream is never encrypted, and its objects' values are left for their resolution. Their
    // damage is reported as they resolve.
    uint32_t directCount = file.objects.count;
    PrPdfDiagnostics* diagnostics = file.options.diagnostics;
    file.options.diagnostics = nullptr;
    file.opening = true;
    for (uint32_t i = 0; i < directCount; ++i) {
        const PdfObject& object = file.objects.data[i];
        size_t offset = size_t(object.offset);
        PrPdfValue value = prPdfValueNull();
        if (!parseIndirect(file, offset, object.number, object.generation, &value))
            continue;
        const PrPdfValue* type = prPdfDictionaryFind(&value, "Type");
        if (value.kind == PrPdfKind_Stream && type != nullptr && prPdfValueIsName(type, "XRef"))
            trailers.push(Found{.offset = offset, .trailer = value.stream->dictionary});
    }
    file.opening = false;
    file.options.diagnostics = diagnostics;

    // The file's trailer is the newest trailer (ISO 32000-2, 7.5.6), which the rebuild takes to be the last in the
    // file. A trailer without /Root, which a complete trailer has (Table 15), gives way to an earlier one that has it:
    // a linearized file's main section is last in the file, but older than its first page's.
    auto complete = [](const Found& found) { return prPdfDictionaryFind(&found.trailer, "Root") != nullptr; };
    const Found* chosen = nullptr;
    for (const Found& each : trailers) {
        if (chosen == nullptr || complete(each) > complete(*chosen) ||
                (complete(each) == complete(*chosen) && each.offset > chosen->offset))
            chosen = &each;
    }
    file.trailer = chosen != nullptr ? fileTrailer(file, chosen->trailer) : prPdfValueFromEntries(nullptr, 0);
    trailers.reset();
    openSecurity(file);
    if (file.securityStatus != PrStatus_Ok) {
        freed.reset();
        return;
    }

    // The objects of the object streams that the scan found, behind every object found on its own, and newer the later
    // their stream is in the file.
    RawArray<PdfObject> compressed;
    for (uint32_t i = 0; i < directCount; ++i) {
        uint32_t number = file.objects.data[i].number;
        uint32_t containerSequence = file.objects.data[i].sequence;
        size_t offset = size_t(file.objects.data[i].offset);
        PrPdfValue value = resolveObject(file, number, file.objects.data[i].generation);
        if (value.kind != PrPdfKind_Stream)
            continue;
        const PrPdfValue* type = prPdfDictionaryFind(&value, "Type");
        if (type == nullptr || !prPdfValueIsName(type, "ObjStm"))
            continue;
        const PdfObjectStream& stream = objectStream(file, number);
        uint32_t streamCount = stream.count;
        const uint32_t* numbers = stream.numbers;
        for (uint32_t k = 0; k < streamCount; ++k) {
            if (deleted(freed, numbers[k], offset))
                continue;
            PdfObject& entry = compressed.emplace();
            entry = PdfObject{
                .offset = k,
                .number = numbers[k],
                .container = number,
                .sequence = found + containerSequence,
                .kind = PdfEntryKind_Compressed,
            };
        }
    }
    if (compressed.count != 0) {
        // The values parsed so far carry over, since the objects found on their own keep their locations.
        RawArray<PdfObject> all;
        all.append(file.objects.data, file.objects.count);
        all.append(compressed.data, compressed.count);
        settleEntries(file, all);
        file.objects.reset();
        file.objects = all;
        file.offsetsCurrent = false;
    }
    compressed.reset();
    freed.reset();
    findRoot(file);
}

// Reads the cross-reference data from the section at `start` and every section that its /Prev chain reaches. Returns
// false if a section does not parse or the chain loops.
//
// The file's trailer is the newest section's. An update's trailer holds every entry of the trailer before it (ISO
// 32000-2, 7.5.6), so an entry that the newest leaves out is one that the update removed.
bool readSections(PdfFile& file, size_t start) {
    RawArray<PdfObject> entries;
    PrPdfValue newest = prPdfValueNull();
    RawArray<size_t> visited;
    bool ok = true;
    uint32_t sequence = 0;
    for (size_t at = start; at != kPdfNowhere;) {
        if (visited.find(at) != kArrayMissing || at >= file.size) {
            PrStringView detail = "the /Prev chain of the cross-reference sections loops";
            if (at >= file.size)
                detail = "a cross-reference offset is past the end of the file";
            report(file, PrPdfDiagnosticKind_XrefDamaged, kPrPdfObjectNone, 0, at, detail);
            ok = false;
            break;
        }
        visited.push(at);
        PdfLexer lexer{file.bytes, file.size, at};
        PdfToken token = pdfLexerNext(lexer);
        PrPdfValue trailer = prPdfValueNull();
        uint32_t firstEntry = entries.count;
        bool read = false;
        if (pdfTokenIs(lexer, token, "xref"))
            read = readTable(file, lexer.at, entries, sequence++, &trailer);
        else
            read = readStream(file, at, entries, sequence++, &trailer);
        if (!read) {
            report(file, PrPdfDiagnosticKind_XrefDamaged, kPrPdfObjectNone, 0, at, "the cross-reference section does not parse");
            entries.count = firstEntry;
            ok = false;
            break;
        }
        // A hybrid file's table section names a cross-reference stream (ISO 32000-2, 7.5.8.4), whose entries the
        // table's own in-use entries override, and which override the table's free ones. The stream's entries go
        // between the table's and the older sections'.
        const PrPdfValue* hybrid = prPdfDictionaryFind(&trailer, "XRefStm");
        if (hybrid != nullptr && hybrid->kind == PrPdfKind_Integer && hybrid->integer >= 0) {
            for (uint32_t i = firstEntry; i < entries.count; ++i) {
                if (entries.data[i].kind == PdfEntryKind_Free)
                    entries.data[i].sequence = sequence + 1;
            }
            PrPdfValue streamTrailer{};
            uint32_t tableEntries = entries.count;
            if (!readStream(file, size_t(hybrid->integer), entries, sequence++, &streamTrailer)) {
                report(file, PrPdfDiagnosticKind_XrefDamaged, kPrPdfObjectNone, 0, size_t(hybrid->integer),
                    "the hybrid file's cross-reference stream does not parse");
                entries.count = tableEntries;
                ok = false;
                break;
            }
            ++sequence;
        }
        for (uint32_t i = firstEntry; i < entries.count; ++i) {
            if (entries.data[i].kind == PdfEntryKind_Free)
                entries.data[i].offset = at;
        }
        if (visited.count == 1)
            newest = trailer;
        // A /Prev that is not an offset leaves the sections before it unknown, which is damage like a /Prev that leads
        // nowhere.
        const PrPdfValue* prev = prPdfDictionaryFind(&trailer, "Prev");
        if (prev != nullptr && (prev->kind != PrPdfKind_Integer || prev->integer < 0)) {
            report(file, PrPdfDiagnosticKind_XrefDamaged, kPrPdfObjectNone, 0, at,
                "a cross-reference section's /Prev is not an offset");
            ok = false;
            break;
        }
        at = prev != nullptr ? size_t(prev->integer) : kPdfNowhere;
    }
    // The sections that were read stand as the file's objects even if a section after them was not, so that a rebuild
    // knows the objects that they free.
    settleEntries(file, entries);
    file.objects.reset();
    file.objects = entries;
    file.offsetsCurrent = false;
    if (ok)
        file.trailer = fileTrailer(file, newest);
    visited.reset();
    return ok;
}

// Returns the offset that the file's last startxref gives, or kPdfNowhere.
size_t findStartXref(const PdfFile& file) {
    PrStringView text{reinterpret_cast<const char*>(file.bytes), file.size};
    size_t at = prStringFindLast(text, "startxref");
    if (at == text.size)
        return kPdfNowhere;
    PdfLexer lexer{file.bytes, file.size, at + 9};
    PdfToken offset = pdfLexerNext(lexer);
    if (offset.kind != PdfTokenKind_Integer || offset.integer < 0)
        return kPdfNowhere;
    return size_t(offset.integer);
}

// Reads the header's version (ISO 32000-2, 7.5.2) at `at`, where "%PDF-" starts.
PrPdfVersion headerVersion(const uint8_t* bytes, size_t size, size_t at) {
    at += 5;
    PrPdfVersion version{2, 0};
    if (at + 3 <= size && bytes[at] >= '0' && bytes[at] <= '9' && bytes[at + 1] == '.' && bytes[at + 2] >= '0' &&
            bytes[at + 2] <= '9')
        version = PrPdfVersion{uint8_t(bytes[at] - '0'), uint8_t(bytes[at + 2] - '0')};
    return version;
}

// Finds the catalog among the objects, newest last in number order, if the trailer names none: it lacks /Root, or its
// /Root does not resolve to a dictionary, as a reference to an undefined object does not (ISO 32000-2, 7.3.10). The
// catalog found replaces the trailer's /Root.
void findRoot(PdfFile& file) {
    const PrPdfValue* named = prPdfDictionaryFind(&file.trailer, "Root");
    if (named != nullptr && resolve(file, *named).kind == PrPdfKind_Dictionary)
        return;
    uint32_t count = file.objects.count;
    for (uint32_t i = count; i-- > 0;) {
        if (file.objects.data[i].kind == PdfEntryKind_Free)
            continue;
        PrPdfReference reference{file.objects.data[i].number, file.objects.data[i].generation};
        PrPdfValue value = resolveObject(file, reference.number, reference.generation);
        const PrPdfValue* type = prPdfDictionaryFind(&value, "Type");
        if (value.kind != PrPdfKind_Dictionary || type == nullptr || !prPdfValueIsName(type, "Catalog"))
            continue;
        report(file, PrPdfDiagnosticKind_RootMissing, reference.number, reference.generation, kPdfNowhere,
            "the trailer names no catalog, which was found by its type");
        PrPdfEntry* entries = file.arena.alloc<PrPdfEntry>(file.trailer.count + 1);
        uint32_t kept = 0;
        for (uint32_t k = 0; k < file.trailer.count; ++k) {
            if (file.trailer.entries[k].key != "Root")
                entries[kept++] = file.trailer.entries[k];
        }
        entries[kept] = PrPdfEntry{"Root", prPdfValueFromReference(reference)};
        file.trailer = prPdfValueFromEntries(entries, kept + 1);
        return;
    }
}

PrPdfValue resolveForSecurity(void* PR_NULLABLE context, const PrPdfValue& value) {
    return resolve(*static_cast<PdfFile*>(context), value);
}

// Opens the security handler that the trailer's /Encrypt names, once, and sets the file's security status. The
// encryption dictionary and what it refers to are parsed without decryption, as they are not encrypted (ISO 32000-2,
// 7.6.2). Once the handler is open, any other object that was parsed is parsed again, decrypted, as it is next
// resolved.
void openSecurity(PdfFile& file) {
    if (file.securityOpened)
        return;
    file.securityOpened = true;
    file.securityStatus = PrStatus_Ok;
    const PrPdfValue* encrypt = prPdfDictionaryFind(&file.trailer, "Encrypt");
    if (encrypt == nullptr)
        return;
    if (encrypt->kind == PrPdfKind_Reference)
        file.encryptObject = encrypt->reference.number;
    PrPdfValue dictionary = resolve(file, *encrypt);
    // The first string of /ID, which algorithm 2 hashes, or none if the file has no identifier.
    PrPdfValue ids = resolve(file, lookup(file.trailer, "ID"));
    PrPdfValue id = ids.kind == PrPdfKind_Array && ids.count != 0 ? resolve(file, ids.items[0]) : prPdfValueNull();
    PrPdfDiagnosticKind kind = PrPdfDiagnosticKind_EncryptionDamaged;
    PrTextBuffer detail{};
    file.securityStatus = pdfSecurityOpen(dictionary, prPdfValueString(&id), file.options.password,
        resolveForSecurity, &file, &file.security, &kind, &detail);
    if (file.securityStatus != PrStatus_Ok) {
        report(file, kind, file.encryptObject, 0, kPdfNowhere, prTextBufferView(&detail));
        prTextBufferReset(&detail);
        return;
    }
    prTextBufferReset(&detail);
    file.encrypted = true;
    for (PdfObject& object : file.objects) {
        if (object.number != file.encryptObject && object.state == PdfObjectState_Parsed) {
            object.state = PdfObjectState_Unparsed;
            object.value = prPdfValueNull();
        }
    }
    forgetObjectStreams(file);
}

// Lets go of every value that the file parsed and of its security handler, so that every object parses again from the
// data that replaces the current.
void forget(PdfFile& file) {
    for (PdfObject& object : file.objects) {
        object.state = PdfObjectState_Unparsed;
        object.value = prPdfValueNull();
    }
    forgetObjectStreams(file);
    pdfSecurityReset(file.security);
    file.security = PdfSecurityHandler{};
    file.securityOpened = false;
    file.encrypted = false;
    file.securityStatus = PrStatus_Ok;
    file.encryptObject = 0;
}

// Makes the rebuild that a resolution asked for, in a new revision, with the file's lock held.
void rebuildAsked(PdfFile& file) {
    if (!file.rebuildPending)
        return;
    file.rebuildPending = false;
    forget(file);
    rebuild(file);
    ++file.revision;
}

// Runs `fn`, a resolution, with the file's lock held, and again once if it found the data wrong and it was rebuilt.
template <typename Fn, typename Result = decltype(declval<Fn&>()())>
Result locked(PdfFile& file, Fn fn) {
    prMutexLock(&file.lock);
    Result result = fn();
    if (file.rebuildPending) {
        rebuildAsked(file);
        result = fn();
    }
    prMutexUnlock(&file.lock);
    return result;
}

void destroyFile(PdfFile* file) {
    forgetObjectStreams(*file);
    file->objectStreams.reset();
    file->streamIndex.reset();
    file->offsets.reset();
    file->objects.reset();
    pdfSecurityReset(file->security);
    file->arena.reset();
    prMutexReset(&file->lock);
    prBlobRelease(file->blob);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrPdfFile : PdfFile {};

PrPdfFileOptions prPdfFileOptionsDefault(void) {
    return PrPdfFileOptions{.diagnostics = nullptr, .decodeLimit = uint64_t(1) << 30, .password = PrStringView{}};
}

PrStatus prPdfFileCreate(const PrBlob* bytes, const PrCompressCodecSet* compress, const PrPdfFileOptions* PR_NULLABLE options,
        PrPdfFile* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrPdfFile* file = allocZeroed<PrPdfFile>();
    prMutexInit(&file->lock);
    prBlobRetain(bytes);
    file->blob = bytes;
    file->compress = compress;
    file->options = options != nullptr ? *options : prPdfFileOptionsDefault();
    PrByteView all = prBlobBytes(bytes);
    file->bytes = all.data;
    file->size = all.size;
    file->version = PrPdfVersion{2, 0};
    file->trailer = prPdfValueFromEntries(nullptr, 0);

    size_t searched = all.size < kHeaderSearchBytes ? all.size : kHeaderSearchBytes;
    size_t header = all.size != 0 ? pdfFind(all.data, searched, 0, "%PDF-") : kPdfNowhere;
    if (header == kPdfNowhere) {
        report(*file, PrPdfDiagnosticKind_HeaderMissing, kPrPdfObjectNone, 0, 0,
            "the file has no %PDF- header, and is read as PDF 2.0");
    } else {
        file->version = headerVersion(all.data, all.size, header);
        if (header != 0) {
            report(*file, PrPdfDiagnosticKind_HeaderOffset, kPrPdfObjectNone, 0, header,
                "bytes precede the header, and the file's offsets count from it");
            file->bytes = all.data + header;
            file->size = all.size - header;
        }
    }

    file->opening = true;
    size_t start = findStartXref(*file);
    bool read = false;
    if (start == kPdfNowhere)
        report(*file, PrPdfDiagnosticKind_StartXrefMissing, kPrPdfObjectNone, 0, kPdfNowhere,
            "the file does not end with startxref and the offset of its cross-reference data");
    else
        read = readSections(*file, start);
    file->opening = false;
    // A rebuild opens the security handler itself, between reading the trailers and the object streams.
    if (!read || prPdfDictionaryFind(&file->trailer, "Root") == nullptr)
        rebuild(*file);
    openSecurity(*file);
    if (file->rebuildPending) {
        // The encryption dictionary's entry holds another object, which opening rebuilds for, as any resolution does.
        file->rebuildPending = false;
        forget(*file);
        rebuild(*file);
    }
    PrStatus status = file->securityStatus;
    if (status == PrStatus_Ok) {
        findRoot(*file);
        if (file->rebuildPending) {
            file->rebuildPending = false;
            forget(*file);
            rebuild(*file);
        }
    }
    if (header == kPdfNowhere && file->objects.count == 0)
        status = PrStatus_InvalidData;
    if (status != PrStatus_Ok) {
        destroyFile(file);
        prMemoryFree(file);
        return status;
    }
    *out = file;
    return PrStatus_Ok;
}

void prPdfFileDestroy(PrPdfFile* PR_NULLABLE file) {
    if (file == nullptr)
        return;
    destroyFile(file);
    prMemoryFree(file);
}

PrPdfVersion prPdfFileVersion(const PrPdfFile* file) {
    return file->version;
}

PrPdfEncryption prPdfFileEncryption(const PrPdfFile* file) {
    return file->encrypted ? file->security.encryption : PrPdfEncryption{};
}

uint64_t prPdfFileSize(const PrPdfFile* file) {
    return file->size;
}

uint64_t prPdfFileRevision(const PrPdfFile* file) {
    return locked(*const_cast<PrPdfFile*>(file), [&] { return file->revision; });
}

// The trailer and the cross-reference data change only as a resolution rebuilds them, under the lock.
PrPdfValue prPdfFileTrailer(const PrPdfFile* file) {
    return locked(*const_cast<PrPdfFile*>(file), [&] { return file->trailer; });
}

PrPdfValue prPdfFileObject(PrPdfFile* file, PrPdfReference reference) {
    return locked(*file, [&] { return resolveObject(*file, reference.number, reference.generation); });
}

PrPdfValue prPdfFileResolve(PrPdfFile* file, const PrPdfValue* value) {
    if (value->kind != PrPdfKind_Reference)
        return *value;
    return locked(*file, [&] { return resolve(*file, *value); });
}

uint32_t prPdfFileObjects(const PrPdfFile* file, PrPdfReference* PR_NULLABLE out, uint32_t capacity) {
    return locked(*const_cast<PrPdfFile*>(file), [&] {
        uint32_t count = 0;
        for (const PdfObject& object : file->objects) {
            if (object.kind == PdfEntryKind_Free)
                continue;
            if (count < capacity)
                out[count] = PrPdfReference{object.number, object.generation};
            ++count;
        }
        return count;
    });
}

PrPdfObjectLocation prPdfFileObjectLocation(const PrPdfFile* file, uint32_t number) {
    PdfFile& f = *const_cast<PrPdfFile*>(file);
    prMutexLock(&f.lock);
    PrPdfObjectLocation location{};
    uint32_t index = findObject(f, number);
    if (index == kArrayMissing) {
        prMutexUnlock(&f.lock);
        return location;
    }
    // The entry alone, without the value that resolution may be writing beside it.
    const PdfObject object = f.objects.data[index];
    prMutexUnlock(&f.lock);
    location.generation = object.generation;
    switch (object.kind) {
        case PdfEntryKind_Direct:
            location.place = PrPdfObjectPlace_Direct;
            location.offset = object.offset;
            break;
        case PdfEntryKind_Compressed:
            location.place = PrPdfObjectPlace_Compressed;
            location.container = object.container;
            location.index = uint32_t(object.offset);
            break;
        default:
            break;
    }
    return location;
}

PrStatus prPdfStreamDecode(PrPdfFile* file, const PrPdfValue* stream, PrPdfStreamData* out) {
    *out = PrPdfStreamData{};
    if (stream->kind != PrPdfKind_Stream)
        return PrStatus_WrongType;
    RawArray<uint8_t> bytes;
    bool applied = false;
    PrStatus status = locked(*file, [&] {
        bytes.clear();
        return decodeStream(*file, *stream, file->options.decodeLimit, bytes, &out->filter, &out->parameters, &applied);
    });
    if (status != PrStatus_Ok && status != PrStatus_Truncated) {
        bytes.reset();
        out->filter = PrPdfFilter_None;
        out->parameters = prPdfValueNull();
        return status;
    }
    if (applied) {
        out->data = pdfBlobFromArray(bytes);
        return status;
    }
    // Undecoded data is shared with the file's bytes rather than copied.
    out->data = fileSlice(*file, stream->stream->data);
    return status;
}

// The pdf-objects harness, which tools/suite/pdf_objects.py drives: the object graph that lib/pdf reads from a file,
// which the runner compares with qpdf's reading of the same file.
//
// Each case's input is the path of a file, and, after a line feed, the password that opens it if it has one. For each,
// the harness writes one line of JSON:
//
//   {"status": the name of prPdfFileCreate's status, or "" for Ok,
//    "objects": [[number, generation, value], ...] for every object that the file defines, in increasing order,
//    "trailer": the file's trailer,
//    "diagnostics": [the name of each diagnostic's kind, in the order found]}
//
// A value is written as it is read, with nothing lost, and the runner maps it to the canonical form that it compares:
//
//   null, true, false        as themselves
//   integer                  a JSON integer
//   real                     a JSON number with a fraction or an exponent, so that it reads back as a real, or
//                            Infinity or -Infinity
//   name                     "/" and its bytes, each byte outside ! to ~, and each of # ( ) < > [ ] { } / %, as #xx
//   string                   "<" its bytes in hexadecimal ">"
//   reference                "number generation R"
//   array                    a JSON array
//   dictionary               a JSON object by key, each key written as a name
//   stream                   {"stream": its dictionary, "data": its decoded data}, where the data is the SHA-1 of
//                            the bytes in hexadecimal if every filter decoded it, "damaged" and the SHA-1 of what
//                            decoded if a filter's data did not decode whole, and null if a filter that the file layer
//                            does not decode stands in the way

#include "pr/array.h"
#include "pr/assert.h"
#include "pr/blob.h"
#include "pr/compress_select.h"
#include "pr/digest_sha1.h"
#include "pr/float.h"
#include "pr/pdf.h"
#include "pr/pdf_file.h"
#include "pr/print.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "tools/harness/harness.h"

using namespace harness;
using namespace pr;

namespace {

constexpr char kHex[] = "0123456789abcdef";

void writeHex(PrTextBuffer* out, PrByteView bytes) {
    for (size_t i = 0; i < bytes.size; ++i) {
        prTextBufferAppendChar(out, kHex[bytes.data[i] >> 4]);
        prTextBufferAppendChar(out, kHex[bytes.data[i] & 15]);
    }
}

// Returns true if a name writes `byte` as #xx: a byte outside the regular printable characters, a delimiter, or the
// number sign that starts an escape (ISO 32000-2, 7.3.5).
bool nameEscapes(uint8_t byte) {
    if (byte < '!' || byte > '~')
        return true;
    switch (byte) {
        case '#': case '(': case ')': case '<': case '>': case '[': case ']': case '{': case '}': case '/': case '%':
            return true;
        default:
            return false;
    }
}

void writeName(PrTextBuffer* out, PrStringView name) {
    PrTextBuffer text = {};
    prTextBufferAppendChar(&text, '/');
    for (size_t i = 0; i < name.size; ++i) {
        uint8_t byte = uint8_t(name.data[i]);
        if (nameEscapes(byte)) {
            prTextBufferAppendChar(&text, '#');
            prTextBufferAppendChar(&text, kHex[byte >> 4]);
            prTextBufferAppendChar(&text, kHex[byte & 15]);
        } else {
            prTextBufferAppendChar(&text, char(byte));
        }
    }
    harnessWriteString(out, prTextBufferView(&text));
    prTextBufferReset(&text);
}

void writeReal(PrTextBuffer* out, double real) {
    if (!prF64IsFinite(real)) {
        prTextBufferAppend(out, real > 0 ? "Infinity" : "-Infinity");
        return;
    }
    char text[kPrF64TextMaxBytes];
    PrStringView written{text, prF64Format(real, text)};
    prTextBufferAppend(out, written);
    if (!prStringContains(written, ".") && !prStringContains(written, "e"))
        prTextBufferAppend(out, ".0");
}

void writeValue(PrTextBuffer* out, PrPdfFile* file, const PrPdfValue& value);

void writeStream(PrTextBuffer* out, PrPdfFile* file, const PrPdfValue& value) {
    prTextBufferAppend(out, "{\"stream\": ");
    writeValue(out, file, value.stream->dictionary);
    prTextBufferAppend(out, ", \"data\": ");
    PrPdfStreamData data = {};
    PrStatus status = prPdfStreamDecode(file, &value, &data);
    bool decoded = data.data != nullptr && data.filter == PrPdfFilter_None;
    if (status == PrStatus_Truncated || (status == PrStatus_Ok && decoded)) {
        prTextBufferAppendChar(out, '"');
        if (status == PrStatus_Truncated)
            prTextBufferAppend(out, decoded ? "damaged " : "damaged");
        if (decoded) {
            uint8_t digest[kPrDigestSha1Bytes];
            prDigestSha1(prBlobBytes(data.data), digest);
            writeHex(out, PrByteView{digest, kPrDigestSha1Bytes});
        }
        prTextBufferAppendChar(out, '"');
    } else {
        prTextBufferAppend(out, "null");
    }
    prBlobRelease(data.data);
    prTextBufferAppendChar(out, '}');
}

void writeValue(PrTextBuffer* out, PrPdfFile* file, const PrPdfValue& value) {
    switch (value.kind) {
        case PrPdfKind_Null:
            prTextBufferAppend(out, "null");
            return;
        case PrPdfKind_Boolean:
            prTextBufferAppend(out, value.boolean ? "true" : "false");
            return;
        case PrPdfKind_Integer:
            if (value.integer < 0)
                prTextBufferAppendChar(out, '-');
            prTextBufferAppendU64(out, value.integer < 0 ? 0 - uint64_t(value.integer) : uint64_t(value.integer), 10);
            return;
        case PrPdfKind_Real:
            writeReal(out, value.real);
            return;
        case PrPdfKind_Name:
            writeName(out, PrStringView{value.name, value.count});
            return;
        case PrPdfKind_String:
            prTextBufferAppend(out, "\"<");
            writeHex(out, PrByteView{value.string, value.count});
            prTextBufferAppend(out, ">\"");
            return;
        case PrPdfKind_Array:
            prTextBufferAppendChar(out, '[');
            for (uint32_t i = 0; i < value.count; ++i) {
                if (i != 0)
                    prTextBufferAppend(out, ", ");
                writeValue(out, file, value.items[i]);
            }
            prTextBufferAppendChar(out, ']');
            return;
        case PrPdfKind_Dictionary:
            prTextBufferAppendChar(out, '{');
            for (uint32_t i = 0; i < value.count; ++i) {
                if (i != 0)
                    prTextBufferAppend(out, ", ");
                writeName(out, value.entries[i].key);
                prTextBufferAppend(out, ": ");
                writeValue(out, file, value.entries[i].value);
            }
            prTextBufferAppendChar(out, '}');
            return;
        case PrPdfKind_Stream:
            writeStream(out, file, value);
            return;
        case PrPdfKind_Reference:
            prTextBufferAppendChar(out, '"');
            prTextBufferAppendU64(out, value.reference.number, 10);
            prTextBufferAppendChar(out, ' ');
            prTextBufferAppendU64(out, value.reference.generation, 10);
            prTextBufferAppend(out, " R\"");
            return;
    }
    prTextBufferAppend(out, "null");
}

// Returns the references to every object that the file defines.
Array<PrPdfReference> objects(const PrPdfFile* file) {
    Array<PrPdfReference> references;
    references.resize(prPdfFileObjects(file, nullptr, 0));
    references.resize(prPdfFileObjects(file, references.data(), uint32_t(references.count())));
    return references;
}

// Writes the file's objects and trailer. A resolution that finds the cross-reference data wrong rebuilds it in a new
// revision, whose values parse again, so the objects are written again until no resolution changes the revision: the
// values are then those that the file reads with every entry checked.
void writeFile(PrTextBuffer* out, PrPdfFile* file) {
    for (;;) {
        uint64_t revision = prPdfFileRevision(file);
        Array<PrPdfReference> references = objects(file);
        PrTextBuffer dump{};
        prTextBufferAppend(&dump, ", \"objects\": [");
        for (uint32_t i = 0; i < references.count(); ++i) {
            if (i != 0)
                prTextBufferAppend(&dump, ", ");
            prTextBufferAppendChar(&dump, '[');
            prTextBufferAppendU64(&dump, references[i].number, 10);
            prTextBufferAppend(&dump, ", ");
            prTextBufferAppendU64(&dump, references[i].generation, 10);
            prTextBufferAppend(&dump, ", ");
            writeValue(&dump, file, prPdfFileObject(file, references[i]));
            prTextBufferAppendChar(&dump, ']');
        }
        prTextBufferAppend(&dump, "], \"trailer\": ");
        writeValue(&dump, file, prPdfFileTrailer(file));
        bool stable = prPdfFileRevision(file) == revision;
        if (stable)
            prTextBufferAppend(out, prTextBufferView(&dump));
        prTextBufferReset(&dump);
        if (stable)
            return;
    }
}

void writeCase(PrTextBuffer* out, const char* path, PrStringView password, const PrCompressCodecSet* compress) {
    prTextBufferAppend(out, "{\"status\": ");
    PrTextBuffer bytes = {};
    if (!harnessReadFile(&bytes, path)) {
        harnessWriteString(out, prStatusName(PrStatus_Io));
        prTextBufferAppendChar(out, '}');
        prTextBufferReset(&bytes);
        return;
    }
    const PrBlob* blob = prBlobCopy(PrByteView{reinterpret_cast<const uint8_t*>(bytes.data), bytes.size});
    prTextBufferReset(&bytes);

    PrPdfDiagnostics* diagnostics = prPdfDiagnosticsCreate();
    PrPdfFileOptions options = prPdfFileOptionsDefault();
    options.diagnostics = diagnostics;
    options.password = password;
    PrPdfFile* file = nullptr;
    PrStatus status = prPdfFileCreate(blob, compress, &options, &file);
    prBlobRelease(blob);
    harnessWriteString(out, prStatusName(status));
    if (file != nullptr)
        writeFile(out, file);
    prPdfFileDestroy(file);

    prTextBufferAppend(out, ", \"diagnostics\": [");
    for (uint32_t i = 0; i < prPdfDiagnosticCount(diagnostics); ++i) {
        if (i != 0)
            prTextBufferAppend(out, ", ");
        harnessWriteString(out, prPdfDiagnosticKindName(prPdfDiagnostic(diagnostics, i).kind));
    }
    prTextBufferAppend(out, "]}");
    prPdfDiagnosticsDestroy(diagnostics);
}

} // namespace

int main() {
    prCrashHandler();
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    if (compress == nullptr) {
        printError("pdf_objects: no codec decodes zlib\n");
        return 2;
    }
    HarnessCase test = {};
    PrTextBuffer out = {};
    PrTextBuffer path = {};
    while (harnessReadCase(&test)) {
        PrStringView input = prTextBufferView(&test.input);
        size_t end = prStringFindByte(input, '\n');
        prTextBufferClear(&path);
        prTextBufferAppend(&path, prStringHead(input, end));
        prTextBufferAppendChar(&path, '\0');
        PrStringView password = end < input.size ? prStringFrom(input, end + 1) : PrStringView{};
        prTextBufferClear(&out);
        writeCase(&out, path.data, password, compress);
        harnessWriteLine(prTextBufferView(&out));
    }
    harnessCaseReset(&test);
    prTextBufferReset(&out);
    prTextBufferReset(&path);
    prCompressCodecSetDestroy(compress);
    return 0;
}

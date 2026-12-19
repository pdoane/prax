// PDF files written from values (ISO 32000-2, 7.5): a header, indirect objects, optionally gathered into object
// streams, and a cross-reference table or stream with its trailer. What it writes, pr/pdf_file.h reads back as the same
// values.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/compress.h"
#include "pr/pdf.h"
#include "pr/task.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A file being written, from its header to its trailer. One thread uses a writer at a time.
typedef struct PrPdfWriter PrPdfWriter;

// Called with the next bytes of the file, in order.
typedef void (*PrPdfWriteFn)(void* PR_NULLABLE context, PrByteView bytes);

// The form of a file's cross-reference data.
enum {
    PrPdfXrefForm_Table,    // a cross-reference table (ISO 32000-2, 7.5.4)
    PrPdfXrefForm_Stream,   // a cross-reference stream (ISO 32000-2, 7.5.8)
};
typedef uint8_t PrPdfXrefForm;

// How a file is written.
typedef struct PrPdfWriterOptions {
    PrPdfVersion version;       // the version that the header names

    // The form of the cross-reference data. Object streams require a cross-reference stream.
    PrPdfXrefForm xref;

    // The most objects in one object stream (ISO 32000-2, 7.5.7), or zero to write every object on its own. A larger
    // stream compresses better, and a reader decodes the whole stream to read any one of its objects.
    uint32_t objectStreamCapacity;

    // The codecs that compress streams as Flate, or null to write each stream's data as it is given. A stream is
    // compressed only if that makes it smaller.
    const PrCompressCodecSet* PR_NULLABLE compress;

    // The pool on whose threads streams are compressed together, or null to compress each as it is written.
    PrTaskPool* PR_NULLABLE tasks;
} PrPdfWriterOptions;

// PDF 2.0, a cross-reference table, no object streams, and no compression.
PrPdfWriterOptions prPdfWriterOptionsDefault(void);

// Creates a writer that passes the file's bytes to `write`, and writes the header. A null `options` means the defaults.
// The codecs and the pool must outlive the writer.
PrPdfWriter* prPdfWriterCreate(PrPdfWriteFn write, void* PR_NULLABLE context, const PrPdfWriterOptions* PR_NULLABLE options);

// Frees the writer, whether or not it finished.
void prPdfWriterDestroy(PrPdfWriter* PR_NULLABLE writer);

// Returns a reference to a new object, which values may refer to before it is written. An object that is never written
// is free in the cross-reference data.
PrPdfReference prPdfWriterReserve(PrPdfWriter* writer);

// Writes `value` as the object that `object` reserved. Each object is written once. A stream's data is written as it
// is, already encoded by the filters that its dictionary names, and its /Length is the data's. Any other value goes in
// an object stream if the writer gathers them. The writer copies what it keeps, so the value need only last the call.
void prPdfWriterWriteObject(PrPdfWriter* writer, PrPdfReference object, const PrPdfValue* value);

// Writes a stream of `data`, not yet encoded, with the entries of `dictionary`, or none if it is null, as the object
// that `object` reserved. The writer compresses the data if it has codecs, and sets /Length and /Filter itself, so the
// dictionary has neither, nor /DecodeParms. The writer copies what it keeps, so the dictionary and the data need only
// last the call.
void prPdfWriterWriteStream(PrPdfWriter* writer, PrPdfReference object, const PrPdfValue* PR_NULLABLE dictionary,
    PrByteView data);

// Returns the number of bytes written so far.
uint64_t prPdfWriterOffset(const PrPdfWriter* writer);

// Writes what remains of the file: the object streams that are open, the cross-reference data, and the trailer, which
// holds the entries of `trailer` with the /Size that the writer sets. If `trailer` has no /ID, the writer adds one made
// from a hash of the file's bytes (ISO 32000-2, 14.4). The writer writes nothing after this.
void prPdfWriterFinish(PrPdfWriter* writer, const PrPdfValue* trailer);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

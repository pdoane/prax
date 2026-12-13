// The ISO base media file format (ISO/IEC 14496-12): its boxes, the tracks of a movie and their samples, movie
// fragments, and the items of a meta box. The format is the container of MP4, of HEIF and AVIF, and of the fragmented
// streams that Media Source Extensions append.
//
// The structures are read from boxes in memory, and nothing here reads a file. A reader of a whole file walks its
// top-level boxes with prIsobmffBoxHeaderRead, which needs only a box's header, and reads each box that it wants once
// that box's bytes are in memory. A movie's samples and an item's extents locate their data by offsets in the file.
//
// A movie and a meta retain the blob of the box that they read, which their views are of, and copy nothing from it. A
// fragment reader keeps nothing of the boxes that it reads. Each is used by one thread at a time, and a const operation
// is safe on a shared object.

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/byte_view.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The four-character code `code`, a string of four bytes, as the 32-bit big-endian value that a box type, a brand or a
// handler is. In C++ it is a constant expression.
#define PR_ISOBMFF_TYPE(code) \
    ((uint32_t)(uint8_t)(code)[0] << 24 | (uint32_t)(uint8_t)(code)[1] << 16 | (uint32_t)(uint8_t)(code)[2] << 8 | \
        (uint32_t)(uint8_t)(code)[3])

// The largest amount of memory that a movie, a fragment reader or a meta may hold. It is a hard bound: what a box reads
// into can be several times its bytes, and a sample table can describe many more samples than its bytes.
typedef struct PrIsobmffLimits {
    uint64_t workingBytes;
} PrIsobmffLimits;

// Returns the default limits, which bound the memory that a page's media can reasonably use.
PrIsobmffLimits prIsobmffLimitsDefault(void);

// ---------------------------------------------------------------------------------------------------------------------
// Boxes

// The most bytes that a box's header takes, which are enough to read any header.
enum { kPrIsobmffBoxHeaderMaxBytes = 32 };

// The header of a box (ISO/IEC 14496-12, 4.2).
typedef struct PrIsobmffBoxHeader {
    uint32_t type;
    uint32_t headerBytes;           // 8, or 16 with a 64-bit size, and 16 more for a uuid box's extended type
    uint64_t size;                  // in bytes, its header included, or zero for a box that runs to the file's end
    uint8_t extendedType[16];       // a uuid box's type, or zeros
} PrIsobmffBoxHeader;

// Reads the header of the box that begins `bytes`, which may hold only part of the box. Returns Truncated if `bytes`
// end within the header, and InvalidData if its size is less than the header's.
PrStatus prIsobmffBoxHeaderRead(PrByteView bytes, PrIsobmffBoxHeader* out);

// A box whose bytes are in memory.
typedef struct PrIsobmffBox {
    uint32_t type;
    PrByteView bytes;                        // the whole box, its header included
    PrByteView payload;                      // the bytes after the header
    const uint8_t* PR_NULLABLE extendedType; // a uuid box's 16 bytes of type, or null
} PrIsobmffBox;

// Walks the boxes that a span holds one after another, such as a container box's payload. The span must stay valid
// while the boxes are read. A box of size zero runs to the span's end. Fewer than eight bytes after the last box, the
// terminator that some writers put at the end of a container, end the walk.
typedef struct PrIsobmffBoxReader {
    PrByteView bytes;
    size_t at;
    bool invalid;                   // a box ran past the span's end, which ended the walk
} PrIsobmffBoxReader;

// Returns a reader of the boxes in `bytes`.
PrIsobmffBoxReader prIsobmffBoxReaderCreate(PrByteView bytes);

// Reads the next box. Returns false at the span's end, or if the next box runs past it, which sets `invalid`.
bool prIsobmffBoxReaderNext(PrIsobmffBoxReader* reader, PrIsobmffBox* out);

// Finds the first box of `type` in `bytes`. Returns false if there is none before the span ends or a box runs past it.
bool prIsobmffBoxFind(PrByteView bytes, uint32_t type, PrIsobmffBox* out);

// A full box's version, flags and the fields after them (ISO/IEC 14496-12, 4.2).
typedef struct PrIsobmffFullBox {
    uint8_t version;
    uint32_t flags;                 // 24 bits
    PrByteView fields;
} PrIsobmffFullBox;

// Reads `payload` as a full box's. Returns false if it is shorter than a version and flags.
bool prIsobmffFullBoxRead(PrByteView payload, PrIsobmffFullBox* out);

// ---------------------------------------------------------------------------------------------------------------------
// File types

// A file's brands, as its ftyp box gives them (ISO/IEC 14496-12, 4.3), or a segment's, as its styp box does.
typedef struct PrIsobmffFileType {
    uint32_t majorBrand;
    uint32_t minorVersion;
    PrByteView compatibleBrands;    // four bytes each, of the box's payload
} PrIsobmffFileType;

// Reads the payload of an ftyp or styp box. Returns false if it is not one.
bool prIsobmffFileTypeRead(PrByteView payload, PrIsobmffFileType* out);

// Returns true if `brand` is the file type's major brand or one of its compatible brands.
bool prIsobmffFileTypeHasBrand(const PrIsobmffFileType* fileType, uint32_t brand);

// ---------------------------------------------------------------------------------------------------------------------
// Samples

// The bits of a sample's flags (ISO/IEC 14496-12, 8.8.3.1). Each pair of bits is 0 for unknown, 1 for yes and 2 for no,
// which the Shift and Mask members read.
enum {
    PrIsobmffSampleFlag_LeadingShift = 26,
    PrIsobmffSampleFlag_DependsOnShift = 24,
    PrIsobmffSampleFlag_DependedOnShift = 22,
    PrIsobmffSampleFlag_RedundancyShift = 20,
    PrIsobmffSampleFlag_PairMask = 3,
    PrIsobmffSampleFlag_NonSync = 1u << 16,
};
typedef uint32_t PrIsobmffSampleFlags;

// A sample of a track: where its bytes are in the file, and when it decodes and presents, in its track's timescale. A
// track's samples are in decode order.
typedef struct PrIsobmffSample {
    uint64_t offset;                // of its bytes, from the file's start
    uint64_t decodeTime;
    uint32_t size;
    uint32_t duration;
    int32_t compositionOffset;      // from its decode time to its presentation time
    PrIsobmffSampleFlags flags;
    uint32_t entry;                 // the index of its sample entry in its track
} PrIsobmffSample;

// Returns true if the sample is a sync sample, which decodes without the samples before it.
bool prIsobmffSampleIsSync(const PrIsobmffSample* sample);

// ---------------------------------------------------------------------------------------------------------------------
// Movies

// The movie of a moov box: its tracks, their sample entries, and the samples of their sample tables.
typedef struct PrIsobmffMovie PrIsobmffMovie;

// A segment of a track's edit list (ISO/IEC 14496-12, 8.6.6), which maps the track's media onto the movie's timeline.
typedef struct PrIsobmffEdit {
    uint64_t duration;              // in the movie's timescale
    int64_t mediaTime;              // where the segment starts in the media, in its timescale, or -1 for an empty edit
    int32_t rate;                   // 16.16 fixed point
} PrIsobmffEdit;

// The track references of one type (ISO/IEC 14496-12, 8.3.3), such as auxl from an alpha track to its color track, or
// the item references of one type from one item (8.11.12).
typedef struct PrIsobmffReference {
    uint32_t type;
    uint32_t from;                  // the ID of the referring item; zero for a track reference, which is from its track
    uint32_t toCount;
    const uint32_t* PR_NULLABLE to; // the IDs referred to, in order
} PrIsobmffReference;

// The fields of a sample entry that its track's handler gives it (ISO/IEC 14496-12, 12.1.3 and 12.2.3).
typedef struct PrIsobmffSampleEntry {
    uint32_t format;                // the entry's box type, such as avc1, hvc1, av01 or mp4a
    uint16_t dataReference;         // the index of its data reference, from one
    PrByteView box;                 // the whole entry box, its header included
    PrByteView children;            // the boxes after the fields that the handler gives it, such as avcC or esds

    // A visual entry's, of a vide, pict or auxv track.
    PrUVec2 extent;
    uint16_t depth;

    // An audio entry's, of a soun track: its version 1 and 2 fields included.
    uint32_t channels;
    uint32_t sampleBits;
    double sampleRate;
} PrIsobmffSampleEntry;

// The defaults of a track's samples in movie fragments, which its trex box gives (ISO/IEC 14496-12, 8.8.3).
typedef struct PrIsobmffSampleDefaults {
    uint32_t entry;                 // an index of its sample entries, from zero
    uint32_t duration;
    uint32_t size;
    PrIsobmffSampleFlags flags;
} PrIsobmffSampleDefaults;

// A track of a movie.
typedef struct PrIsobmffTrack {
    uint32_t id;
    uint32_t handler;               // its media's handler type, such as vide, soun or pict
    uint32_t timescale;             // units per second of its media's times
    uint64_t duration;              // of its media, in its timescale, or zero if unknown
    char language[3];               // an ISO 639-2/T code, such as und
    uint32_t headerFlags;           // its tkhd box's flags: enabled, in movie and in preview
    int16_t layer;
    uint16_t alternateGroup;
    int32_t matrix[9];              // the transform of its visual presentation, in 16.16 and 2.30 fixed point
    PrVec2 extent;                  // its visual presentation's extent, which the tkhd box gives

    uint32_t editCount;
    const PrIsobmffEdit* PR_NULLABLE edits;
    uint32_t entryCount;
    const PrIsobmffSampleEntry* PR_NULLABLE entries;
    uint32_t referenceCount;
    const PrIsobmffReference* PR_NULLABLE references;
    PrIsobmffSampleDefaults defaults;

    // The samples of its sample table, in decode order. A fragmented movie's tracks may have none.
    uint32_t sampleCount;
    const PrIsobmffSample* PR_NULLABLE samples;
} PrIsobmffTrack;

// A movie's header and the extent of its fragments.
typedef struct PrIsobmffMovieInfo {
    uint32_t timescale;             // units per second of the movie's times
    uint64_t duration;              // in the timescale, or zero if unknown
    bool fragmented;                // the movie has an mvex box, so its samples continue in movie fragments
    uint64_t fragmentDuration;      // of the movie with its fragments, from the mehd box, or zero if unknown
} PrIsobmffMovieInfo;

// Reads `payload`, a moov box's, within `limits`, or the defaults if null. The movie retains the blob. Returns
// InvalidData for boxes that break the format, and Limit past the limits. `*out` is the movie if the status is Ok, and
// null otherwise.
PrStatus prIsobmffMovieCreate(const PrBlob* payload, const PrIsobmffLimits* PR_NULLABLE limits,
    PrIsobmffMovie* PR_NULLABLE* PR_NONNULL out);

// Frees the movie.
void prIsobmffMovieDestroy(PrIsobmffMovie* PR_NULLABLE movie);

// The movie's header.
const PrIsobmffMovieInfo* prIsobmffMovieInfo(const PrIsobmffMovie* movie);

// The bytes that the movie holds, apart from the blob that it retains, which its limits bound.
uint64_t prIsobmffMovieWorkingBytes(const PrIsobmffMovie* movie);

// The movie's tracks, in the order of its trak boxes. A movie has at least one.
uint32_t prIsobmffMovieTrackCount(const PrIsobmffMovie* movie);
const PrIsobmffTrack* prIsobmffMovieTrack(const PrIsobmffMovie* movie, uint32_t index);

// Returns the index of the track whose ID is `id`, or kPrIsobmffTrackMissing if there is none.
PR_CONSTANT uint32_t kPrIsobmffTrackMissing = 0xffffffffu;
uint32_t prIsobmffMovieFindTrack(const PrIsobmffMovie* movie, uint32_t id);

// ---------------------------------------------------------------------------------------------------------------------
// Movie fragments

// Reads the movie fragments of a movie in the order that they come (ISO/IEC 14496-12, 8.8). It continues each track's
// decode time from one fragment to the next, for a fragment that does not give it.
typedef struct PrIsobmffFragmentReader PrIsobmffFragmentReader;

// The samples of one track in a movie fragment, in decode order.
typedef struct PrIsobmffFragmentTrack {
    uint32_t track;                 // the index of the track in the movie
    uint32_t sampleCount;
    const PrIsobmffSample* PR_NULLABLE samples;
} PrIsobmffFragmentTrack;

// Creates a reader of `movie`'s fragments within `limits`, or the defaults if null. The movie must outlive it.
PrIsobmffFragmentReader* prIsobmffFragmentReaderCreate(const PrIsobmffMovie* movie, const PrIsobmffLimits* PR_NULLABLE limits);

// Frees the reader.
void prIsobmffFragmentReaderDestroy(PrIsobmffFragmentReader* PR_NULLABLE reader);

// Reads `payload`, a moof box's, whose box starts at `offset` in the file. Returns InvalidData for boxes that break the
// format, such as a track fragment of a track that the movie does not have, and Limit past the limits. The reader then
// has no tracks, and continues as it was before the call.
PrStatus prIsobmffFragmentReaderRead(PrIsobmffFragmentReader* reader, PrByteView payload, uint64_t offset);

// The sequence number of the fragment that the reader read last, from its mfhd box.
uint32_t prIsobmffFragmentReaderSequence(const PrIsobmffFragmentReader* reader);

// The track fragments of the fragment that the reader read last, in the order of its traf boxes. They are valid until
// the next read.
uint32_t prIsobmffFragmentReaderTrackCount(const PrIsobmffFragmentReader* reader);
const PrIsobmffFragmentTrack* prIsobmffFragmentReaderTrack(const PrIsobmffFragmentReader* reader, uint32_t index);

// Sets the decode time at which `track`, an index of the movie's tracks, continues in a fragment that does not give its
// own, as after a seek.
void prIsobmffFragmentReaderSetDecodeTime(PrIsobmffFragmentReader* reader, uint32_t track, uint64_t decodeTime);

// ---------------------------------------------------------------------------------------------------------------------
// Items

// The items of a meta box (ISO/IEC 14496-12, 8.11): their information, locations, references and properties.
typedef struct PrIsobmffMeta PrIsobmffMeta;

// Where an item's extents are (ISO/IEC 14496-12, 8.11.3).
enum {
    PrIsobmffConstruction_File,     // offsets in the file
    PrIsobmffConstruction_Idat,     // offsets in the meta box's idat box
    PrIsobmffConstruction_Item,     // offsets in the items that the item's iloc references name
};
typedef uint8_t PrIsobmffConstruction;

// A run of an item's bytes. Their offsets include the location's base offset.
typedef struct PrIsobmffExtent {
    uint64_t offset;
    uint64_t length;                // zero for the rest of the item's source
    uint64_t index;                 // for Item construction, which of the item's iloc references holds it, from one
} PrIsobmffExtent;

// An item's association with a property, an index of the meta's properties.
typedef struct PrIsobmffAssociation {
    uint32_t property;
    bool essential;                 // a reader that does not understand the property must not use the item
} PrIsobmffAssociation;

// An item of a meta box.
typedef struct PrIsobmffItem {
    uint32_t id;
    uint32_t type;                  // its item type, such as av01, grid or Exif, or mime for a MIME item
    uint16_t protection;            // the index of its protection scheme, from one, or zero if it is not protected
    bool hidden;                    // not meant to be shown on its own
    PrStringView name;
    PrStringView contentType;       // of a mime item
    PrStringView contentEncoding;
    PrStringView uriType;           // of a uri item

    // Its location. An item without a location has no extents.
    PrIsobmffConstruction construction;
    uint16_t dataReference;         // the index of its data reference, from one, or zero for this file
    uint32_t extentCount;
    const PrIsobmffExtent* PR_NULLABLE extents;

    // Its properties, in the order that its ipma entries give them.
    uint32_t associationCount;
    const PrIsobmffAssociation* PR_NULLABLE associations;
} PrIsobmffItem;

// Reads `payload`, a meta box's, within `limits`, or the defaults if null. The meta retains the blob. Returns
// InvalidData for boxes that break the format, and Limit past the limits. `*out` is the meta if the status is Ok, and
// null otherwise.
PrStatus prIsobmffMetaCreate(const PrBlob* payload, const PrIsobmffLimits* PR_NULLABLE limits,
    PrIsobmffMeta* PR_NULLABLE* PR_NONNULL out);

// Frees the meta.
void prIsobmffMetaDestroy(PrIsobmffMeta* PR_NULLABLE meta);

// The bytes that the meta holds, apart from the blob that it retains, which its limits bound.
uint64_t prIsobmffMetaWorkingBytes(const PrIsobmffMeta* meta);

// The handler type of the meta's metadata, such as pict for an image file.
uint32_t prIsobmffMetaHandler(const PrIsobmffMeta* meta);

// The ID of the primary item, from the pitm box, or zero if there is none.
uint32_t prIsobmffMetaPrimaryItem(const PrIsobmffMeta* meta);

// The meta's items, in the order of their infe boxes.
uint32_t prIsobmffMetaItemCount(const PrIsobmffMeta* meta);
const PrIsobmffItem* prIsobmffMetaItem(const PrIsobmffMeta* meta, uint32_t index);

// Returns the index of the item whose ID is `id`, or kPrIsobmffItemMissing if there is none.
PR_CONSTANT uint32_t kPrIsobmffItemMissing = 0xffffffffu;
uint32_t prIsobmffMetaFindItem(const PrIsobmffMeta* meta, uint32_t id);

// The item references, one for each type and item that the iref box gives.
uint32_t prIsobmffMetaReferenceCount(const PrIsobmffMeta* meta);
const PrIsobmffReference* prIsobmffMetaReference(const PrIsobmffMeta* meta, uint32_t index);

// Finds the first references of `type` from the item `from`, in the order of the iref box, in time logarithmic in the
// references. Returns false if there are none.
bool prIsobmffMetaFindReference(const PrIsobmffMeta* meta, uint32_t type, uint32_t from, PrIsobmffReference* out);

// The property boxes of the ipco box, which items associate with by index.
uint32_t prIsobmffMetaPropertyCount(const PrIsobmffMeta* meta);
PrIsobmffBox prIsobmffMetaProperty(const PrIsobmffMeta* meta, uint32_t index);

// Finds the first property of `type` that item `index` associates with. Returns false if there is none.
bool prIsobmffMetaFindProperty(const PrIsobmffMeta* meta, uint32_t index, uint32_t type, PrIsobmffBox* out,
    bool* PR_NULLABLE essential);

// Returns a blob of item `index`'s bytes. `file` holds the file's bytes from its start, which may stop short of its
// end, as the bytes of a resource that is still arriving do. An item of one run of bytes is a slice of `file`, or of
// the meta's blob for an item in its idat box, and an item of several runs is a copy, within the meta's limits. Returns
// NotSupported for an item in another file, InvalidData for extents that lie outside their source or references that
// loop, Truncated if `file` ends before the item's bytes, and Limit for a copy past the limits or for constructed items
// whose runs take longer to walk than the limits allow. The walk's time is bounded as the meta's memory is, however its
// constructed items nest. `*out` is the blob if the status is Ok, and null otherwise.
PrStatus prIsobmffMetaItemBlob(const PrIsobmffMeta* meta, uint32_t index, const PrBlob* file,
    const PrBlob* PR_NULLABLE* PR_NONNULL out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

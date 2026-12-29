// Textures and the sources that produce them.
//
// A texture source describes a texture (PrTextureDesc) and produces its bits when a read asks for them. A source keeps
// the means to produce the bits, such as a file's path, and never the bits. A consumer can therefore make the texture
// again at any time, for example after a GPU device is lost.
//
// The simplest source is a function that fills the bits (prTextureSourceCreate). Other sources wrap a source and change
// its format. A format's library decodes or transcodes encoded bytes (prTextureSourceReformat), and chooses the form in
// which a consumer samples them (prTextureSourceAnswer). This library converts pixels (prTextureSourceCreateConvert)
// and makes mip levels (prTextureSourceCreateMips). A chain of sources is a load pipeline, and its consumer sees one
// source.
//
// A read goes into memory or into a texture on a device (PrTextureReadDesc). A source that reaches the device by a path
// of its own, such as the device's file I/O, fills the texture itself. A source whose bits are on the device already,
// such as a video decoder's frame, provides the texture: it hands over a texture of its own instead of filling the
// consumer's. For every other source, the library reads the bits into memory, uploads them and frees them.
//
// A source may have previews, which are smaller versions of its picture that read faster (prTextureSourcePreview).
//
// Change. A source's description and its own reads never change. A source whose picture changes, such as an animated
// image or an image whose bytes are still arriving, says what it shows (prTextureSourceShow): a picture, which is a
// still source, and when the source shows another. The answer is a function of a time on a timeline that the consumer
// owns, and of what the source has, such as the bytes that have arrived. The source keeps no time of its own, so any
// number of consumers may show it at once, each on its own timeline. A picture changes at a time on the timeline, when
// the source notifies its notifier, or never.
//
// Threads. A source is immutable. Any number of threads may read it at once. A read completes on the thread of its
// innermost provider. Format sets are immutable too.

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/byte_view.h"
#include "pr/color.h"
#include "pr/color_ycbcr.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/notifier.h"
#include "pr/pixels.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Descriptions

// The largest number of mip levels in a texture, which a side of 32768 texels has.
enum { kPrTextureMaxLevels = 16 };

// How a texture's alpha relates to its color channels.
enum {
    PrTextureAlpha_None,            // the texture is opaque, and its alpha reads as 1
    PrTextureAlpha_Straight,        // the color channels are not multiplied by alpha
    PrTextureAlpha_Premultiplied,   // the color channels are already multiplied by alpha
};
typedef uint8_t PrTextureAlpha;

// The channels of a texture.
enum {
    PrTextureChannelFlag_R = 1u << 0,
    PrTextureChannelFlag_G = 1u << 1,
    PrTextureChannelFlag_B = 1u << 2,
    PrTextureChannelFlag_A = 1u << 3,
};
typedef uint8_t PrTextureChannelFlags;

// How the stored texels map to the displayed picture. With Transpose, the displayed texel at (x, y) is the stored texel
// at (y, x). FlipX then mirrors the picture left to right, and FlipY top to bottom. A consumer that shows the picture
// upright applies the orientation. A consumer that samples the texture as data, such as a material, ignores it.
enum {
    PrTextureOrientationFlag_FlipX = 1u << 0,
    PrTextureOrientationFlag_FlipY = 1u << 1,
    PrTextureOrientationFlag_Transpose = 1u << 2,
};
typedef uint8_t PrTextureOrientationFlags;

// What a texture is.
//
// Layers are those of lib/gpu. A cube has six, one for each face, in the order +X, -X, +Y, -Y, +Z, -Z. An array of
// cubes has six for each element. Each layer has `levelCount` mip levels. Each level is half the size of the one
// before, rounded down, and at least one texel (prTextureLevelExtent).
//
// The extent of a source's description is the size at which its picture displays, and the space in which consumers
// address it. A version of the picture may hold it in other texels: a preview in fewer, and the picture of a source
// whose picture changes in those that it arrived in. A view maps between them (prTextureViewRect).
//
// `format` is a GPU format: plain texels, compressed blocks, or a swizzled form of either (PrGpuSwizzle). The format is
// all that a texture says about color. A format's Srgb form holds values encoded with sRGB's transfer function, which a
// sampler decodes. A plain form holds values that a sampler reads as stored. A texture carries no primaries.
//
// The plain formats, which this library converts and makes mip levels of, are R8, Rg8, Rgba8 and Bgra8, R16, Rg16 and
// Rgba16 (16-bit unsigned values, which keep a 16-bit image's samples exactly), and the half and full floats of one,
// two and four channels.
//
// A source uses the format that its bits are in. A source that cannot tell whether its values are color uses the plain
// form. A PNG is an example, because it may hold a normal map. A consumer that samples such values as color relabels
// them to the Srgb form (prTextureSourceCreateConvert).
//
// A planar format holds a picture of Y'CbCr, which `ycbcr` describes. Its texture is 2D, with one layer and one level,
// and opaque, and its R'G'B' is sRGB encoded. A source of a planar format reads only into textures, which it fills or
// provides (PrTextureSourceFlags).
typedef struct PrTextureDesc {
    PrGpuTextureKind kind;
    PrUVec2 extent;                     // of the first level
    uint32_t depth;                     // the depth of a 3D texture, or one
    uint32_t layerCount;                // at least one
    uint32_t levelCount;                // at least one, at most kPrTextureMaxLevels
    PrGpuFormat format;
    PrTextureAlpha alpha;
    PrTextureOrientationFlags orientation;
    PrColorYcbcr ycbcr;                 // of a planar format, how its planes convert to R'G'B'; zero for any other
} PrTextureDesc;

// Returns the description of a 2D texture with one layer, one level and no orientation.
PrTextureDesc prTextureDesc2d(PrGpuFormat format, PrUVec2 extent, PrTextureAlpha alpha);

// Returns the extent of the displayed picture: the extent of the first level, with its axes swapped if the orientation
// transposes.
PrUVec2 prTextureDescDisplayedExtent(const PrTextureDesc* desc);

// Returns the extent of mip level `level` of a texture whose first level has `extent`.
PrUVec2 prTextureLevelExtent(PrUVec2 extent, uint32_t level);

// Returns the size in bytes of level `level` of one layer. The rows of texels or blocks are packed with no padding. The
// slices of a 3D texture follow one another.
size_t prTextureLevelSize(const PrTextureDesc* desc, uint32_t level);

// Limits on the textures that a format opens: the most texels on a side, as a GPU bounds a texture by its largest side.
// The extent bounds the width and height of the first level, the depth of a 3D texture, and the layers, counting each
// face of a cube. A texture past it is Limit, and a format opens and reads any texture within it.
typedef struct PrTextureLimits {
    uint16_t extent;
} PrTextureLimits;

// Returns limits of the largest side of a texture of Metal and Direct3D: 16384 texels.
PrTextureLimits prTextureLimitsDefault(void);

// Returns true if a texture of `desc` is within `limits` on every axis and in its layers.
bool prTextureLimitsAdmit(const PrTextureLimits* limits, const PrTextureDesc* desc);

// ---------------------------------------------------------------------------------------------------------------------
// Needs

// How a consumer reads a texture's values. This decides the texture's format, the form in which it samples blocks
// (prTextureNeedSampledFormat), and how the mip levels that a consumer makes are filtered.
enum {
    // Color that a shader reads as stored, encoded with sRGB's transfer function. lib/draw blends encoded color. On a
    // device that views a texture through both of its sRGB forms (PrGpuTextureUsageFlag_SrgbViews), 8-bit values share
    // the texture of a Color ask, and the region names it through its plain form. On other devices they are stored in a
    // plain format, and made levels average the encoded values. Floats are stored as half floats in extended sRGB,
    // mirrored below zero.
    PrTextureValues_Encoded,

    // Color that a shader reads in linear light, such as a material's base color. 8-bit values are stored in a format's
    // Srgb form, which a sampler decodes. Floats are stored as linear half floats. Made levels average in linear light.
    PrTextureValues_Color,

    // Data that a shader reads as stored, such as normals or roughness. Values are stored in a plain format, and floats
    // as half floats. Made levels average the stored values.
    PrTextureValues_Data,
};
typedef uint8_t PrTextureValues;

// Returns true if a consumer samples textures of `format` whose first level is `extent`. It is called with the need's
// `context`. A consumer that samples on a device answers for the device: the texture cache asks the device whether it
// samples the format, and a device takes blocks only in a first level of whole blocks. A consumer that converts
// offline, such as a tool that writes BC7, answers for the formats that it writes.
typedef bool (*PrTextureSamplesFn)(void* PR_NULLABLE context, PrGpuFormat format, PrUVec2 extent);

// What a consumer needs of a source (prTextureSourceAnswer): the formats that it samples, how it reads the values, the
// alpha that it takes, the channels that it reads, and whether it needs pixels. A consumer needs pixels to make the
// levels that a texture lacks, which a device makes only from texels that it renders to.
typedef struct PrTextureNeed {
    PrTextureSamplesFn samples;
    void* PR_NULLABLE context;          // passed to `samples`
    PrTextureValues values;
    PrTextureAlpha alpha;               // Straight or Premultiplied
    PrTextureChannelFlags channels;     // the channels that the consumer reads, or zero for all of them
    bool pixels;
} PrTextureNeed;

// Returns the one channel that a need reads alone, 0 to 3, or 4 if it reads several. Only data is read in fewer
// channels than it has. A source of one channel of data may answer in R8.
uint32_t prTextureNeedSingleChannel(const PrTextureNeed* need);

// Returns the form in which a need samples blocks of `format`: its swizzled Luminance form for a format of one channel,
// which reads the value as gray as decoded pixels do, and the Srgb form of that for color. Returns None for color of a
// format without a Srgb form. A source chooses blocks by it, and the texture cache relabels blocks to it.
PrGpuFormat prTextureNeedSampledFormat(const PrTextureNeed* need, PrGpuFormat format);

// Returns true if a need samples blocks of `format` at `extent` in their sampled form (prTextureNeedSampledFormat), and
// blocks of alpha `alpha`: a consumer of straight alpha does not take premultiplied blocks, which keep their alpha.
bool prTextureNeedTakesBlocks(const PrTextureNeed* need, PrGpuFormat format, PrTextureAlpha alpha, PrUVec2 extent);

// ---------------------------------------------------------------------------------------------------------------------
// Timelines

// A timeline on which a consumer shows sources whose pictures change (prTextureSourceShow). A consumer owns it, as a
// value: a document, a view or a widget. Its time is in seconds. It was `time` at the host's time `hostTime`, on the
// host's clock, and runs from there at `rate`, which is zero for a paused timeline and positive for a playing one. A
// timeline that a host with no clock made (an absent `hostTime`) stands at `time`. Seeking and pausing set the three
// again. `id` names the timeline to the consumer that keeps what it learned on it, such as the texture cache
// (prTextureCachePlay). Copies of a timeline are the same timeline. Zero names no timeline.
typedef struct PrTextureTimeline {
    uint64_t id;
    PrClockTime hostTime;
    double time;
    double rate;
} PrTextureTimeline;

// Returns a timeline that is at time zero at `hostTime` and plays, with an id that no other timeline of the process
// has.
PrTextureTimeline prTextureTimelineCreate(PrClockTime hostTime);

// Returns the timeline's time at the host's time `hostTime`.
double prTextureTimelineAt(const PrTextureTimeline* timeline, PrClockTime hostTime);

// Returns the host's time at which the timeline reaches `time`, or the absent time if it never does.
PrClockTime prTextureTimelineHostTime(const PrTextureTimeline* timeline, double time);

// Moves the timeline to `time` at the host's time `hostTime`, at its rate.
void prTextureTimelineSeek(PrTextureTimeline* timeline, PrClockTime hostTime, double time);

// Sets the rate from the host's time `hostTime` on, keeping the time that the timeline has then. Zero pauses it, and
// one plays it.
void prTextureTimelineSetRate(PrTextureTimeline* timeline, PrClockTime hostTime, double rate);

// Returns true if `a` and `b` are the same timeline, at the same time and rate.
bool prTextureTimelineEqual(const PrTextureTimeline* a, const PrTextureTimeline* b);

// ---------------------------------------------------------------------------------------------------------------------
// Sources

// Produces a texture's bits on demand. A source is immutable and reference counted.
typedef struct PrTextureSource PrTextureSource;

// One read of a source's bits. A read completes once.
typedef struct PrTextureRead PrTextureRead;

// Begins a read. It is called with the source's `context`. The provider writes the levels and layers that the read
// names (prTextureReadInfo) to the read's storage (prTextureReadStorage). It then completes the read
// (prTextureReadComplete), during the call or later, on any thread.
//
// A provider that reads encoded bytes reads them again from their byte provider (pr/blob.h) for each read.
//
// A provider that fills textures (PrTextureSourceFlag_FillsTextures) also receives reads into a texture. Such a read
// has no storage. The provider writes the levels and layers to the read's texture instead. A provider that provides
// textures (PrTextureSourceFlag_ProvidesTextures) receives reads into a texture that has none yet, and completes them
// with a texture of its own (prTextureReadCompleteTexture).
typedef void (*PrTextureSourceReadFn)(void* PR_NULLABLE context, PrTextureRead* read);

// Creates a source of the same texture in `format`, another format than the source's own. It is called with the
// source's `context`. Returns NotSupported for a format that the provider does not produce, and otherwise the status
// that prTextureSourceReformat reports.
typedef PrStatus (*PrTextureSourceReformatFn)(void* PR_NULLABLE context, PrGpuFormat format,
    const PrTextureSource* PR_NULLABLE* PR_NONNULL out);

// Writes to `*out` a source of the same texture as `source` in the form that serves `need` (prTextureSourceAnswer). It
// is called with the source's `context`.
typedef PrStatus (*PrTextureSourceAnswerFn)(void* PR_NULLABLE context, const PrTextureSource* source,
    const PrTextureNeed* need, const PrTextureSource* PR_NULLABLE* PR_NONNULL out);

// Called with the source's `context` when the last reference to the source is released, on the releasing thread.
typedef void (*PrTextureSourceReleaseFn)(void* PR_NULLABLE context);

// The largest number of previews that a source has.
enum { kPrTextureSourceMaxPreviews = 16 };

// What a source whose picture changes shows at one time on a timeline, and when that changes: an animation's frame, a
// revision of an image whose bytes are arriving, or a video's frame.
//
// `picture` is a still source, or null for the source itself. As a preview does, it has the source's kind, layers,
// alpha and orientation, and texels of its own: its format and extent may differ from the source's, as a video's frames
// come in the form that its decoder produced, at the size of the rendition that it decoded. A consumer addresses it in
// the texels of the source (prTextureViewRect). The caller holds a reference to it. `serial` names the picture among
// the source's pictures: two answers with the same serial show the same picture, whatever the time or the timeline that
// they were asked at.
//
// The source shows another picture at `next`, a time on the same timeline, unless it is kPrF64Infinity, and when it
// notifies its notifier, if `notifies` is set. Both may hold at once, as for a video whose frame at a time is not
// decoded yet: the answer is the latest frame that is, and the source notifies when the wanted one is. A source that
// says neither shows this picture from then on, and a consumer does not ask again.
//
// `complete` is false for an approximation of a picture that the source will show better, such as the rows of an image
// that have arrived. `status` is Ok, or the failure that stopped the picture from changing, such as bytes that stopped
// arriving. The picture is then the last that the source could show.
typedef struct PrTextureShow {
    const PrTextureSource* PR_NULLABLE picture;
    uint64_t serial;
    double next;
    bool notifies;
    bool complete;
    PrStatus status;
} PrTextureShow;

// Writes what a source shows at `time`, in seconds since the start of a timeline, to `*out`. The answer depends on the
// time and on what the source has, and on nothing that a consumer did before: the source keeps no time of its own. Any
// thread may call it. `*out` arrives as the answer of the source itself, complete, with serial zero, that never
// changes, and the provider sets what differs.
//
// Pictures that are read in order read fastest: a format that stores a picture as its difference from the one before
// composes them as it goes. It keeps that work per reader, so that consumers at different times do not slow each other
// more than their own reads cost.
typedef void (*PrTextureSourceShowFn)(void* PR_NULLABLE context, double time, PrTextureShow* out);

// How a source's provider serves reads.
enum {
    // The provider fills the texture of a read into a texture (PrTextureReadDesc::device). It writes the texture on the
    // device, with no copy of the bits in main memory. A procedural source does this with a compute shader or with
    // render passes. Without the flag, the library serves a read into a texture: it reads the bits into memory, uploads
    // them and frees them.
    PrTextureSourceFlag_FillsTextures = 1u << 0,

    // The provider makes the texture of a read into a texture: a texture of its own on the read's device, such as one
    // that adopts a decoder's frame (prGpuTextureAdopt), with the source's description. A consumer creates no texture
    // for it. The provider serves a read of every level and layer, and the read names no texture to fill.
    PrTextureSourceFlag_ProvidesTextures = 1u << 1,
};
typedef uint8_t PrTextureSourceFlags;

// What a source is created with. `context` is passed to the functions, and stays valid until `release` is called.
typedef struct PrTextureSourceDesc {
    PrTextureDesc texture;
    PrTextureSourceFlags flags;

    // The uses that a texture must have for the provider to fill it, beside being sampled. A compute shader needs
    // Storage, and render passes need RenderTarget. It is zero for a source that does not fill textures. A consumer
    // creates the texture with these uses, in the source's own format, and gives it a texture of its own.
    PrGpuTextureUsageFlags usage;

    PrTextureSourceReadFn read;

    // The function that creates a source of the texture in another format that the source produces by decoding or
    // transcoding, or null for a source of one format.
    PrTextureSourceReformatFn PR_NULLABLE reformat;

    // The function that chooses the form that serves a need, or null for a source whose own form serves every need that
    // it serves at all, as a source of pixels does.
    PrTextureSourceAnswerFn PR_NULLABLE answer;

    // Smaller versions of the same picture, smallest first. Each is a source with one level that reads faster than this
    // source. Examples are an embedded thumbnail and a reduced decode. Each preview has this source's kind, layers,
    // alpha and orientation. The source retains its previews. At most kPrTextureSourceMaxPreviews.
    const PrTextureSource* PR_NONNULL const* PR_NULLABLE previews;
    uint32_t previewCount;

    // The function that says what the source shows at a time, for a source whose picture changes: an animated image, an
    // image whose bytes are arriving, or a video. It is null for a still source. The source's description is the
    // picture as it displays, in which consumers address every picture. Its own reads are those of the picture that a
    // consumer that does not play it shows: an animation's first frame, or the image of all of the bytes.
    PrTextureSourceShowFn PR_NULLABLE show;

    // The notifier that the provider notifies when the source shows another picture than its last answer said, or null
    // for a source whose pictures change only at times. The source retains it.
    PrNotifier* PR_NULLABLE notifier;

    PrTextureSourceReleaseFn PR_NULLABLE release;
    void* PR_NULLABLE context;
} PrTextureSourceDesc;

// Creates a source. The source retains `desc->previews`. The caller holds the one reference.
const PrTextureSource* prTextureSourceCreate(const PrTextureSourceDesc* desc);

// Creates a source that keeps a copy of `pixels`. `desc` describes a 2D texture with one level and one layer, in a
// plain format or a swizzled form of one, with the extent of `pixels`. If `desc->alpha` is None, the copy's alpha is
// set to one.
//
// Use this for pixels that nothing can produce again, such as a canvas's snapshot. A source of a file should read the
// file instead, so that no copy of its pixels stays in memory. The caller holds the one reference.
const PrTextureSource* prTextureSourceCreatePixels(const PrTextureDesc* desc, PrPixelView pixels);

// Creates a source that keeps a copy of `pixels` as a 2D texture of `format` and `alpha` (prTextureSourceCreatePixels).
const PrTextureSource* prTextureSourceCreateCopy(PrPixelView pixels, PrPixelFormat format, PrTextureAlpha alpha);

// Add and release a reference. The last release calls the source's `release` function. A source that wraps another
// source releases it then.
void prTextureSourceRetain(const PrTextureSource* source);
void prTextureSourceRelease(const PrTextureSource* PR_NULLABLE source);

// Returns the source's description, which never changes.
const PrTextureDesc* prTextureSourceDesc(const PrTextureSource* source);

// Returns the number of references to the source. A cache uses it to tell whether anything else holds the source.
// Another thread may change the count at any time.
uint32_t prTextureSourceReferences(const PrTextureSource* source);

// Returns a number that identifies the source. No other source in the process ever has the same number.
uint64_t prTextureSourceId(const PrTextureSource* source);

// Return the number of the source's previews, and the preview at `index`. Previews are ordered smallest first. A
// preview is valid while the source is.
//
// A consumer that shows the picture smaller than it is reads the smallest preview that is large enough. A consumer that
// waits for the picture shows a preview until the picture arrives. The texture cache does both
// (PrTextureCacheAsk::detail).
uint32_t prTextureSourcePreviewCount(const PrTextureSource* source);
const PrTextureSource* prTextureSourcePreview(const PrTextureSource* source, uint32_t index);

// Returns true if the source's picture changes (PrTextureSourceDesc::show).
bool prTextureSourceChanges(const PrTextureSource* source);

// Returns the notifier that the source notifies when its picture changes, or null. It is valid while the source is.
PrNotifier* PR_NULLABLE prTextureSourceNotifier(const PrTextureSource* source);

// Writes what the source shows at `time` on a timeline to `*out` (PrTextureSourceShowFn). `out->picture` is never null:
// it is the source itself for its own picture. The caller releases it. A still source shows itself, complete, at every
// time, with serial zero, and never changes.
void prTextureSourceShow(const PrTextureSource* source, double time, PrTextureShow* out);

// Creates a source of the same texture in `format` and writes it to `*out`. If `format` is the source's own format, the
// result is the source itself, with a new reference. Otherwise the format's library creates a source that decodes or
// transcodes to `format`. Returns NotSupported if the source does not produce `format`. On failure, `*out` is null.
PrStatus prTextureSourceReformat(const PrTextureSource* source, PrGpuFormat format,
    const PrTextureSource* PR_NULLABLE* PR_NONNULL out);

// Writes to `*out` a source of the same texture in the form that serves `need`, which the source's format library
// chooses. The form is one of:
//
// - blocks that the need takes (prTextureNeedTakesBlocks): the source's own blocks, or blocks that it transcodes to,
//   unless the need asks for pixels and the blocks decode;
// - pixels of a format that this library converts: R8, Rg8, Rgba8, Bgra8, their Srgb forms, or floats. A source may
//   answer a need that reads one channel of data in R8;
// - a planar format of Y'CbCr that the need samples, for a need of Encoded values.
//
// The answer is the source itself, with a new reference, if its own form serves. A source without an answer function
// answers with itself. The consumer relabels and converts the answer as it samples (pr/texture_cache.h). Returns
// NotSupported if no form that the source produces serves the need. On failure, `*out` is null.
PrStatus prTextureSourceAnswer(const PrTextureSource* source, const PrTextureNeed* need,
    const PrTextureSource* PR_NULLABLE* PR_NONNULL out);

// ---------------------------------------------------------------------------------------------------------------------
// Reads

// Called once when a read completes, on the thread that completes it.
typedef void (*PrTextureReadDoneFn)(void* PR_NULLABLE context, PrTextureRead* read);

// What a read asks for, and where the bits go. The read covers `levelCount` levels from `firstLevel` and `layerCount`
// layers from `firstLayer`. `done` is called when the read completes, if it is not null.
//
// A read into memory has a null `device`. The bits go to `storage`. If `storage` is null, the read allocates the
// storage and frees it when the read is destroyed. The storage holds prTextureReadSize bytes. The levels are in order.
// Within a level, the layers are in order, and each takes prTextureLevelSize bytes.
//
// A read into a texture names a `device` and a `texture` on it, and has a null `storage`. The texture has the source's
// format, or a format with the same bits, such as its other sRGB form. Level `firstLevel + i` of the source goes to
// level `i` of the texture. Its first texel goes to `origin`, halved `i` times. Layer `firstLayer + j` goes to layer
// `j`. A read of a source that provides textures names no texture: it reads every level and layer, and the provider's
// texture is the read's once it completes (prTextureReadTakeTexture).
//
// A consumer that samples on a device reads into a texture. A source that fills textures then uses its own path to the
// device (PrTextureSourceFlag_FillsTextures). For any other source, the library uploads the bits and frees them before
// the read completes.
typedef struct PrTextureReadDesc {
    uint32_t firstLevel;
    uint32_t levelCount;
    uint32_t firstLayer;
    uint32_t layerCount;
    uint8_t* PR_NULLABLE storage;
    PrGpuDevice* PR_NULLABLE device;
    PrGpuTexture texture;
    PrIVec2 origin;
    PrTextureReadDoneFn PR_NULLABLE done;
    void* PR_NULLABLE context;              // passed to `done`
} PrTextureReadDesc;

// Returns the description of a read of every level and layer of `desc` into storage that the read allocates, with no
// callback.
PrTextureReadDesc prTextureReadDescAll(const PrTextureDesc* desc);

// Return the size in bytes of the storage of a read into memory, and the offset of one layer of one level within it.
size_t prTextureReadSize(const PrTextureDesc* desc, const PrTextureReadDesc* read);
size_t prTextureReadOffset(const PrTextureDesc* desc, const PrTextureReadDesc* read, uint32_t level, uint32_t layer);

// Starts a read of the source. The read retains the source. The caller destroys the read after it completes
// (prTextureReadDestroy), in `done` or later.
PrTextureRead* prTextureReadCreate(const PrTextureSource* source, const PrTextureReadDesc* desc);

// Returns true if the read has completed. Any thread may call it.
bool prTextureReadIsDone(const PrTextureRead* read);

// Returns the status of a completed read: Ok, or the provider's failure.
PrStatus prTextureReadStatus(const PrTextureRead* read);

// Returns the storage of a read into memory, which holds the bits after the read succeeds. It is valid until the read
// is destroyed. A completed read into a texture has no storage, and returns null.
uint8_t* PR_NULLABLE prTextureReadStorage(const PrTextureRead* read);

// Returns the texture that the provider of a completed read made (PrTextureSourceFlag_ProvidesTextures), and the
// reference to it, which the caller then holds. Returns zero for any other read, for a read that failed, and once the
// texture was taken.
PrGpuTexture prTextureReadTakeTexture(PrTextureRead* read);

// Frees a completed read, its storage if the read allocated it, and the provider's texture if no one took it.
void prTextureReadDestroy(PrTextureRead* PR_NULLABLE read);

// For a provider. Return the source that the read reads, and what the read asks for.
const PrTextureSource* prTextureReadSource(const PrTextureRead* read);
const PrTextureReadDesc* prTextureReadInfo(const PrTextureRead* read);

// For a provider. Completes the read with `status`. Pass Ok once the storage or the texture holds the bits. The read's
// `done` callback runs during the call. A read must be completed exactly once.
void prTextureReadComplete(PrTextureRead* read, PrStatus status);

// For a provider of textures. Completes a read into a texture with `texture`, a texture on the read's device that holds
// the source's levels and layers, and passes the read the reference to it. The work that wrote it is submitted. The
// texture may be larger than the source's extent, as a video decoder's is, of whole macroblocks, and then holds the
// picture in its top left.
void prTextureReadCompleteTexture(PrTextureRead* read, PrGpuTexture texture);

// ---------------------------------------------------------------------------------------------------------------------
// Sources that wrap a source

// Constants for PrTextureConvertDesc::channels: the target channel is zero or one, and takes no source channel.
enum {
    kPrTextureChannelZero = 4,
    kPrTextureChannelOne = 5,
};

// A conversion of a source's pixels.
//
// The target has `format`, which is a plain format or a swizzled form of one, and `alpha`. Target channel `c`, counted
// from red, takes source channel `channels[c]` as a sampler reads it. The value is 0 to 3, or one of the constants
// above.
//
// Between two 8-bit formats, the values keep their encoding. A target in a format's Srgb form over plain values only
// states that the values are sRGB encoded. Between 8 bits and floats, the values convert as a sampler reads them: an
// Srgb form decodes to linear floats, and floats encode into an Srgb form.
//
// The transfer function is applied to straight alpha. Premultiplied values are divided by alpha first, and multiplied
// again afterwards if the target is premultiplied.
typedef struct PrTextureConvertDesc {
    PrGpuFormat format;
    PrTextureAlpha alpha;
    uint8_t channels[4];
} PrTextureConvertDesc;

// Returns a conversion to `format` that keeps the source's alpha, channels and values.
PrTextureConvertDesc prTextureConvertDescDefault(PrGpuFormat format);

// Creates a source that converts `source` as `desc` says. The new source retains `source`.
//
// A conversion that changes only the sRGB form or the swizzle is a relabel. It passes the source's bits through
// unchanged, and it works for any format, including blocks. Any other conversion needs plain formats or their swizzled
// forms.
const PrTextureSource* prTextureSourceCreateConvert(const PrTextureSource* source, const PrTextureConvertDesc* desc);

// Creates a source with `levelCount` mip levels, or with every level down to one texel if `levelCount` is zero. The new
// source retains `source`. Each level that `source` lacks is the average of two by two texels of the level before. An
// Srgb form is averaged in linear light. `source` must have a plain format or a swizzled form of one.
const PrTextureSource* prTextureSourceCreateMips(const PrTextureSource* source, uint32_t levelCount);

// One tile of a grid of tiles: its source and its cell. The cell is a column from the left and a row from the top.
typedef struct PrTextureTile {
    const PrTextureSource* source;
    PrUVec2 cell;
} PrTextureTile;

// A texture made of a grid of tiles, such as the UDIM tiles of one image (the MaterialX Specification, "Filename
// Substitutions"). Every cell has the extent of the largest tile on each axis. That extent is halved until the grid
// fits within `maxExtent` texels on each side.
typedef struct PrTextureTilesDesc {
    const PrTextureTile* PR_NULLABLE tiles;
    uint32_t tileCount;
    PrUVec2 grid;               // columns and rows
    uint32_t maxExtent;
} PrTextureTilesDesc;

// Creates a source of a 2D texture with one level that holds the tiles in their cells. The new source retains the
// tiles' sources.
//
// The first level of a tile fills its cell. If their extents differ, the tile is resampled: a cell texel is the average
// of the tile texels that it covers, or a linear interpolation if it covers less than one. A cell with no tile is
// transparent black.
//
// The texture is Rgba8 if every tile decodes to 8 bits a channel, and the values keep their encoding. Otherwise it is
// Rgba16F, with the values that a sampler reads. The alpha is straight if any tile has alpha. A tile that decodes to no
// plain format is left out. Returns null if no tile is left.
const PrTextureSource* PR_NULLABLE prTextureSourceCreateTiles(const PrTextureTilesDesc* desc);

// ---------------------------------------------------------------------------------------------------------------------
// Format sets
//
// A format makes sources from the encoded bytes of one file format. It is a backend of this library
// (pr/texture_backend.h), and it lives in the library of its file format. lib/ktx makes the format of KTX 2.0
// (pr/ktx_texture_source.h), and lib/dds the format of DDS (pr/dds_texture_source.h). lib/image makes the format of
// every image that an image codec set decodes (pr/image_texture_source.h).
//
// A program builds a set of the formats that it wants, or takes the selector's set of every format
// (pr/texture_select.h). It gives the set to the libraries that load textures, so those libraries depend on no file
// format.

// Makes sources from the bytes of one file format.
typedef struct PrTextureFormat PrTextureFormat;

// A list of formats in priority order.
typedef struct PrTextureFormatSet PrTextureFormatSet;

// Frees a format that no set owns.
void prTextureFormatDestroy(PrTextureFormat* PR_NULLABLE format);

// Returns true if the format reads the MIME type `type`. `type` is lowercase and has no parameters.
bool prTextureFormatSupportsType(const PrTextureFormat* format, PrStringView type);

// Creates a set of `count` formats, in priority order, and takes ownership of them. The set never changes, so any
// thread may use it.
PrTextureFormatSet* prTextureFormatSetCreate(PrTextureFormat* PR_NONNULL const* PR_NULLABLE formats, uint32_t count);

// Frees the set and its formats. Sources that the formats made stay valid.
void prTextureFormatSetDestroy(PrTextureFormatSet* PR_NULLABLE set);

// Returns true if a format in the set reads the MIME type `type`.
bool prTextureFormatSetSupportsType(const PrTextureFormatSet* set, PrStringView type);

// Receives the result of an open. On success, `source` is the new source, and the callee owns a reference to it. On
// failure, `source` is null. It runs on the thread that completed the read of the bytes. That may be the thread that
// called prTextureFormatSetOpen, during the call.
typedef void (*PrTextureOpenFn)(void* PR_NULLABLE context, PrStatus status, const PrTextureSource* PR_NULLABLE source);

// Opens the resource that `bytes` provides as a source, and passes the result to `done`.
//
// The call reads the bytes, which may complete later (pr/blob.h). It classifies the first bytes and `name`
// (pr/mime_format.h). The first format in the set that reads the media type makes the source. If a format returns
// NotSupported for the bytes, the next format tries. The source retains `bytes` and reads them again for each read.
//
// Bytes that are still arriving open as soon as their first bytes describe the texture: the set tries the bytes that
// have arrived each time they have doubled, and every byte once they are complete (PrTextureFormat::createFn). A source
// that opens before its bytes are complete shows the picture of the bytes so far, and changes as more arrive
// (prTextureSourceShow). The open completes on the thread that delivered the bytes.
//
// A null `limits` means the defaults. The status is the failure of reading the bytes, NotSupported if no format opens
// them, Limit if the texture is past the limits, or InvalidData if the bytes do not parse, as for bytes that end before
// they describe a texture.
void prTextureFormatSetOpen(const PrTextureFormatSet* set, const PrBlobSource* bytes, PrStringView name,
    const PrTextureLimits* PR_NULLABLE limits, PrTextureOpenFn done, void* PR_NULLABLE context);

// ---------------------------------------------------------------------------------------------------------------------
// Textures

// A texture as a shader samples it, and the part of it that holds one picture: the view that a consumer samples.
//
// `texture` is a GPU texture, or a view of one, in `format`, which says how a sampler reads the values: an Srgb form is
// decoded. A texture of a planar format is opaque, and a shader samples its planes (prGpuTexturePlane) and converts
// them by `ycbcr` to R'G'B', which it reads as sRGB encoded. `ycbcr` is zero for any other format.
//
// A consumer samples only `rect`, which holds the whole picture. It may be the whole texture, or a part of a texture
// that other pictures share, such as a slot of a texture cache's page. Its texels are those of the version of the
// picture that the texture holds: a source, one of its previews (prTextureSourcePreview), or the picture that a source
// that plays shows. A consumer that addresses the picture in the texels of the source converts with prTextureViewRect.
typedef struct PrTextureView {
    PrGpuTexture texture;
    PrGpuFormat format;
    PrTextureAlpha alpha;
    PrColorYcbcr ycbcr;
    PrUVec2 extent;             // of the texture's first level
    uint32_t layer;
    uint32_t levelCount;        // the mip levels of the texture. A consumer minifies from them if there are several.
    PrRect rect;                // in texels of the texture
    PrUVec2 source;             // the extent of the source that the picture is of, or zero if `rect` is in its texels

    // What the texture (PrTexture) held when the view was read from it: a count of the views that its owner set, unique
    // among the counts of every texture, so that a consumer keys what it derives from the texels by the GPU texture,
    // `rect` and this count, and makes it again once the count differs. Every change to what the texture holds counts,
    // its texels in place included. Zero for a view that no texture gave.
    uint64_t changes;
} PrTextureView;

// Returns a view of the whole of `texture`, of its own format and levels, with `alpha`: a texture that a host made,
// whose texels are those of the picture.
PrTextureView prTextureViewWhole(const PrGpuDevice* device, PrGpuTexture texture, PrTextureAlpha alpha);

// Converts `rect` from the texels of the source to the texels of the view's version, and returns it relative to the
// view's texture.
//
// `rect` is in the picture as `orientation` displays it. Pass zero for a rect in stored texels. With an orientation
// that transposes, the rect's horizontal axis is the stored vertical axis, and each axis is scaled by the version's
// extent along the stored axis that it shows. The result is in displayed texels of the version, offset by the view's
// origin in the texture. A consumer that draws the picture upright samples that rect.
PrRect prTextureViewRect(const PrTextureView* view, PrRect rect, PrTextureOrientationFlags orientation);

// A texture that a consumer samples, which its owner keeps current: what it holds may change, as a picture that plays
// does, and a consumer that keeps it, as a picture does, samples what it holds when it draws. Its owner is a texture
// cache, for the textures that it realizes (pr/texture_cache.h), or the host, for a texture that it renders itself.
// Reference counted, and any thread may read it.
//
// What the texture holds is the owner's to keep: a consumer reads it when it draws and depends on nothing else. The
// owner that changes it sets it again, which counts the change (PrTextureView::changes), and asks for a frame, as the
// cache does through its arrivals. A texture that animates says so (PrTextureFlag_Animates), which a consumer may weigh
// in what it keeps made from its texels.
typedef struct PrTexture PrTexture;

// What a texture's owner says of what it holds.
enum {
    // What the texture holds changes without an ask of the consumer's, as a picture that plays or a texture that a host
    // renders into in each frame does: a hint that what a consumer makes from its texels is unlikely to serve for long.
    // Each change counts all the same. A texture without the flag changes only as a consumer that holds it learns
    // otherwise, as when an ask of its realization is answered (prDrawAwait).
    PrTextureFlag_Animates = 1u << 0,
};
typedef uint32_t PrTextureFlags;

// Creates a texture that holds `view`, which a host owns. `device` is the device of the view's GPU texture, which the
// texture holds a reference to, or null for a texture that holds nothing yet. The caller holds the one reference.
PrTexture* prTextureCreate(PrGpuDevice* PR_NULLABLE device, const PrTextureView* view, PrTextureFlags flags);

// Add and release a reference. The last release releases the GPU texture that the texture holds.
void prTextureRetain(const PrTexture* texture);
void prTextureRelease(const PrTexture* PR_NULLABLE texture);

// Returns the number of references to the texture. Its owner uses it to tell whether anything else holds the texture.
// Another thread may change the count at any time.
uint32_t prTextureReferences(const PrTexture* texture);

// For the texture's owner. Makes the texture hold `view` instead, a GPU texture on `device`, with `flags`. Work that
// read the view before keeps the GPU texture that it read.
void prTextureSet(PrTexture* texture, PrGpuDevice* PR_NULLABLE device, const PrTextureView* view, PrTextureFlags flags);

// Writes what the texture holds now to `*out`. A texture that holds nothing yet, as one whose realization is pending,
// has a view of no GPU texture.
void prTextureView(const PrTexture* texture, PrTextureView* out);

// Returns the flags that the texture's owner last gave it.
PrTextureFlags prTextureFlags(const PrTexture* texture);

// Writes what the texture holds now to `*out`, as prTextureView does, and adds a reference to its GPU texture for the
// caller, which keeps it valid for work recorded after the texture moves on (prTextureSet). Returns the device to
// release the reference on (prGpuTextureRelease), or null if it took none, as for a texture that holds nothing.
PrGpuDevice* PR_NULLABLE prTextureHold(const PrTexture* texture, PrTextureView* out);

// Options of an upload.
enum {
    // If the source has one level, the texture gets every level down to one texel, and the device makes them from the
    // first. This needs a format that the device filters and renders to.
    PrTextureUploadFlag_MakesLevels = 1u << 0,

    // The texture can also be viewed through the other sRGB form of its format (PrGpuTextureUsageFlag_SrgbViews), if
    // the format has both forms and the device allows it.
    PrTextureUploadFlag_SrgbViews = 1u << 1,
};
typedef uint8_t PrTextureUploadFlags;

// Receives the result of an upload: a view of the whole texture, whose GPU texture the callee owns the reference to. On
// failure, the view has no GPU texture. It runs on the thread that completed the read of the source.
typedef void (*PrTextureUploadFn)(void* PR_NULLABLE context, PrStatus status, const PrTextureView* view);

// Creates a sampled GPU texture for `source` on `device`, reads every level and layer of the source into it, and passes
// the texture to `done`, or passes on the texture that a source that provides textures makes. The read may complete
// later. `name` labels the GPU texture for tools.
//
// The upload keeps none of the bits. Uploading the source again, as after a lost device, reads them again.
//
// The status is the failure of the read, NotSupported if the device does not sample the format, a failure of
// prGpuTextureCreate, or Lost if the device is lost before the texture is filled.
void prTextureUpload(PrGpuDevice* device, const PrTextureSource* source, PrTextureUploadFlags flags, PrStringView name,
    PrTextureUploadFn done, void* PR_NULLABLE context);

// Returns the size in bytes of the GPU texture that prTextureUpload creates for `desc` with `flags` on `device`. The
// size covers every level of every layer, including levels that the device makes.
uint64_t prTextureUploadSize(const PrGpuDevice* device, const PrTextureDesc* desc, PrTextureUploadFlags flags);

// ---------------------------------------------------------------------------------------------------------------------
// Helpers for sources

// The type of one channel of a stored pixel, in the machine's byte order. Unsigned integers map to [0, 1]. For I16,
// -32767 to 32767 maps to [-1, 1].
enum {
    PrTextureSample_U8,
    PrTextureSample_U16,
    PrTextureSample_I16,
    PrTextureSample_F16,
    PrTextureSample_F32,
    PrTextureSample_U32,
};
typedef uint8_t PrTextureSample;

// The channels of a stored pixel, in order.
enum {
    PrTextureChannels_Gray,
    PrTextureChannels_GrayAlpha,
    PrTextureChannels_Rg,
    PrTextureChannels_Rgb,
    PrTextureChannels_Rgba,
};
typedef uint8_t PrTextureChannels;

// Returns the size in bytes of one stored pixel.
uint32_t prTexturePixelSize(PrTextureChannels channels, PrTextureSample sample);

// Unpacks the stored pixels at `stored`, which have `channels` and `sample`, into `out`. `out` has the same extent and
// has `format`: R8, Rgba8, R16, Rgba16, Rgba16F or Rgba32F.
//
// The values are not converted. Gray goes to red, green and blue. Alpha is one if the pixels store none. R8 and R16
// take the first channel only, which is gray or red. An 8-bit format clamps each value to [0, 1] and rounds it to the
// nearest of 255 steps, and a 16-bit format to the nearest of 65535, so that it keeps 16-bit samples exactly.
void prTexturePixelsUnpack(PrPixelView stored, PrTextureChannels channels, PrTextureSample sample, PrGpuFormat format,
    PrPixels out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

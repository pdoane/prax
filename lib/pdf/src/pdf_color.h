// PDF color spaces (ISO 32000-2, 8.6): each family parsed once into an arena, its initial color and its images' default
// decoding, and the conversion of its colors to the extended sRGB of draw lists.

#pragma once

#include "pr/arena.h"
#include "pr/base.h"
#include "pr/color.h"
#include "pr/color_profile.h"
#include "pr/pdf.h"
#include "pr/pdf_document.h"
#include "pr/raw_array.h"

#include "pdf/src/pdf_function.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The color space families (ISO 32000-2, Table 61).
enum : uint8_t {
    PdfColorFamily_DeviceGray,
    PdfColorFamily_DeviceRgb,
    PdfColorFamily_DeviceCmyk,
    PdfColorFamily_CalGray,
    PdfColorFamily_CalRgb,
    PdfColorFamily_Lab,
    PdfColorFamily_IccBased,
    PdfColorFamily_Indexed,
    PdfColorFamily_Pattern,
    PdfColorFamily_Separation,
    PdfColorFamily_DeviceN,
};
typedef uint8_t PdfColorFamily;

// The most components that a color has: DeviceN's limit of 32 colorants (Annex C).
constexpr uint32_t kPdfColorMaxComponents = 32;

// A color space.
struct PdfColorSpace {
    PdfColorFamily family;
    uint32_t components;            // the operands of sc and scn, and the samples of an image's pixel

    // CalGray, CalRGB and Lab: the white point, the gamma of each component, CalRGB's matrix by column, and the range
    // of Lab's a* and b*. ICCBased and Lab: the range of each component.
    double white[3];
    double gamma[3];
    double matrix[9];
    float range[2 * kPdfColorMaxComponents];

    // ICCBased: the profile, if it parsed, which converts colors. The space's owner destroys it. A profile that names
    // sRGB converts as DeviceRGB does.
    PrColorProfile* PR_NULLABLE profile;
    bool profileIsSrgb;

    // Indexed: the base space, the highest index, and the table of base components, `components` bytes each. Pattern:
    // the space of an uncolored pattern's color, or null. Separation and DeviceN: the space that the tint transform
    // produces. ICCBased: the space that stands in for a profile that does not parse.
    const PdfColorSpace* PR_NULLABLE base;
    uint32_t hival;
    const uint8_t* PR_NULLABLE lookup;

    // Separation and DeviceN: the tint transform, and whether every colorant is None, which paints nothing.
    const PdfFunction* PR_NULLABLE tint;
    bool none;
};

// The ICCBased spaces that were read, by their stream, so that a profile is parsed once; the profiles, which
// pdfColorCacheReset destroys; and the space of the output device that an output intent describes (14.11.5).
struct PdfColorCacheEntry {
    const PrPdfStream* stream;
    const PdfColorSpace* space;
};
struct PdfColorCache {
    RawArray<PdfColorCacheEntry> spaces;
    RawArray<PrColorProfile*> profiles;

    // The ICCBased space of the output intent's profile, which characterizes the device family of its components:
    // DeviceGray, DeviceRGB or DeviceCMYK, its base. Null without an output intent.
    const PdfColorSpace* PR_NULLABLE output;
};

// Frees the cache and destroys its profiles.
void pdfColorCacheReset(PdfColorCache& cache);

// What color spaces are read with: the document, the resources whose ColorSpace category names spaces, which also give
// the default color spaces (8.6.5.6), the arena that the spaces live in, which must outlive the cache, and the cache.
struct PdfColorContext {
    const PrPdfDocument* document;
    PrPdfValue resources;
    Arena* arena;
    PdfColorCache* cache;
};

// Returns the space that `value` names or is: a family's name, a name of the resources' ColorSpace category, or an
// array. A device family's name is the resources' default space for it, if they give one. Returns null for a value that
// is no space, or a space that is damaged.
const PdfColorSpace* PR_NULLABLE pdfColorSpaceCreate(const PdfColorContext& context, const PrPdfValue& value);

// Returns the ICCBased space of the ICC profile in `profile`, as an image's own data gives one, whose alternate is the
// device family of the profile's model. Returns null for bytes that are no profile, or a profile of another model than
// gray, RGB or CMYK.
const PdfColorSpace* PR_NULLABLE pdfColorSpaceFromProfile(const PdfColorContext& context, PrByteView profile);

// Sets the cache's output intent from `intents`, an array of output intent dictionaries (14.11.5): the first whose
// DestOutputProfile is a gray, RGB or CMYK profile that parses. The standard has no selector among them (14.11.5, NOTE
// 1), so the writer's first is taken. Without one, the device families convert as they do alone.
void pdfColorCacheSetOutputIntents(const PdfColorContext& context, const PrPdfValue& intents);

// Returns the space of a device family as the output device characterizes it: the output intent's space for the family
// of its profile, and otherwise the family itself; or the Pattern space without a base for any other family. No default
// space applies (8.6.5.6).
const PdfColorSpace* pdfColorSpaceDevice(const PdfColorCache& cache, PdfColorFamily family);

// Writes the initial color of `space` (8.6.5 and 8.6.6), one value for each component.
void pdfColorSpaceInitial(const PdfColorSpace& space, float* out);

// Writes the default decode array of an image of `space` with `bits` bits per component (Table 90): two values for each
// component.
void pdfColorSpaceDecode(const PdfColorSpace& space, uint32_t bits, float* out);

// Returns the color of DeviceCMYK's `c`, `m`, `y` and `k` without a characterization, by the conversion of 10.4.2.5, in
// extended sRGB, encoded.
PrColor pdfColorFromCmyk(float c, float m, float y, float k);

// Converts the color `components` of `space` to extended sRGB, encoded, with an alpha of one, or of zero for a space
// that paints nothing. A Pattern space has no color of its own and converts as black.
PrColor pdfColorToSrgb(const PdfColorSpace& space, const float* components, PrColorIntent intent);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

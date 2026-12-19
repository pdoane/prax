// PDF color spaces: parsing each family, and converting its colors to extended sRGB.

#include "pdf/src/pdf_color.h"

#include "pr/assert.h"
#include "pr/blob.h"
#include "pr/color_space.h"
#include "pr/float.h"
#include "pr/pdf_file.h"
#include "pr/string_ops.h"

#include "pdf/src/pdf_document.h"

namespace pr_impl {

namespace {

// The spaces of the device families, which hold nothing else.
constexpr PdfColorSpace kDeviceGray = {.family = PdfColorFamily_DeviceGray, .components = 1};
constexpr PdfColorSpace kDeviceRgb = {.family = PdfColorFamily_DeviceRgb, .components = 3};
constexpr PdfColorSpace kDeviceCmyk = {.family = PdfColorFamily_DeviceCmyk, .components = 4};
constexpr PdfColorSpace kPattern = {.family = PdfColorFamily_Pattern, .components = 1};

// The white of CIE XYZ under D50, which lib/color's XYZ D50 is relative to.
constexpr double kD50[3] = {0.9642, 1.0, 0.8249};

// The Bradford cone response matrix and its inverse, by row.
constexpr double kBradford[9] = {0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296};
constexpr double kBradfordInverse[9] = {
    0.9869929, -0.1470543, 0.1599627, 0.4323053, 0.5183603, 0.0492912, -0.0085287, 0.0400428, 0.9684867,
};

void multiply(const double* matrix, const double* in, double* out) {
    double x = in[0];
    double y = in[1];
    double z = in[2];
    out[0] = matrix[0] * x + matrix[1] * y + matrix[2] * z;
    out[1] = matrix[3] * x + matrix[4] * y + matrix[5] * z;
    out[2] = matrix[6] * x + matrix[7] * y + matrix[8] * z;
}

// Converts XYZ relative to `white` to extended sRGB, adapting the white to D50 by Bradford's transform.
PrColor fromXyz(const double* xyz, const double* white) {
    double source[3] = {white[0], white[1], white[2]};
    double sourceCone[3];
    double targetCone[3];
    multiply(kBradford, source, sourceCone);
    multiply(kBradford, kD50, targetCone);
    double cone[3];
    multiply(kBradford, xyz, cone);
    for (uint32_t i = 0; i < 3; ++i)
        cone[i] *= sourceCone[i] != 0 ? targetCone[i] / sourceCone[i] : 1;
    double adapted[3];
    multiply(kBradfordInverse, cone, adapted);
    double rgb[3];
    prColorConvert(PrColorSpace_XyzD50, PrColorSpace_Srgb, adapted, rgb);
    return PrColor{float(rgb[0]), float(rgb[1]), float(rgb[2]), 1};
}

float clamp01(float value) {
    if (!(value >= 0))
        return 0;
    return value > 1 ? 1 : value;
}

// Reads a CIE-based space's dictionary: its white point, which is required, and its gamma or its matrix.
bool readWhite(PrPdfFile* file, const PrPdfValue& dictionary, PdfColorSpace& space) {
    float white[3];
    if (pdfDocumentNumbers(file, pdfDocumentGet(file, dictionary, "WhitePoint"), white, 3) != 3)
        return false;
    for (uint32_t i = 0; i < 3; ++i)
        space.white[i] = double(white[i]);
    // The white point's Y shall be 1 (8.6.5.2); a white point with another is scaled to it.
    if (!(space.white[1] > 0))
        return false;
    for (double& w : space.white)
        w /= space.white[1] == 0 ? 1 : space.white[1];
    return true;
}

const PdfColorSpace* PR_NULLABLE create(const PdfColorContext& context, const PrPdfValue& value, uint32_t depth);

// Returns the space of a device family, as the output intent characterizes it if its profile is of the family.
const PdfColorSpace* deviceSpace(const PdfColorCache& cache, PdfColorFamily family) {
    const PdfColorSpace* output = cache.output;
    const PdfColorSpace* own = &kPattern;
    if (family == PdfColorFamily_DeviceGray)
        own = &kDeviceGray;
    else if (family == PdfColorFamily_DeviceRgb)
        own = &kDeviceRgb;
    else if (family == PdfColorFamily_DeviceCmyk)
        own = &kDeviceCmyk;
    return output != nullptr && output->base == own ? output : own;
}

// Parses the ICC profile in `stream` and returns it, which the cache destroys, or null if it does not parse.
PrColorProfile* PR_NULLABLE readProfile(const PdfColorContext& context, const PrPdfValue& stream) {
    PrPdfFile* file = prPdfDocumentFile(context.document);
    PrPdfStreamData data{};
    prPdfStreamDecode(file, &stream, &data);
    PrColorProfile* profile = nullptr;
    if (data.data != nullptr && data.filter == PrPdfFilter_None &&
            prColorProfileCreate(prBlobBytes(data.data), &profile) == PrStatus_Ok)
        context.cache->profiles.push(profile);
    prBlobRelease(data.data);
    return profile;
}

// Returns the space of `profile`, which the cache owns: an ICCBased space of the device family of its model, or null
// for a profile that is absent or of another model.
const PdfColorSpace* PR_NULLABLE profileSpace(const PdfColorContext& context, PrColorProfile* PR_NULLABLE profile) {
    if (profile == nullptr)
        return nullptr;
    const PdfColorSpace* base = nullptr;
    switch (prColorProfileModel(profile)) {
        case PrColorModel_Gray:
            base = &kDeviceGray;
            break;
        case PrColorModel_Rgb:
            base = &kDeviceRgb;
            break;
        case PrColorModel_Cmyk:
            base = &kDeviceCmyk;
            break;
        default:
            break;
    }
    if (base == nullptr || prColorProfileChannels(profile) != base->components)
        return nullptr;
    PdfColorSpace* space = context.arena->allocZeroed<PdfColorSpace>();
    space->family = PdfColorFamily_IccBased;
    space->components = base->components;
    for (uint32_t i = 0; i < space->components; ++i)
        space->range[2 * i + 1] = 1;
    space->profile = profile;
    space->profileIsSrgb = prColorProfileNamedSpace(profile) == PrColorSpace_Srgb;
    space->base = base;
    return space;
}

// Returns the device family that `name` names, as a family's name or an inline image's abbreviation, or the Pattern
// family; or null.
const PdfColorSpace* PR_NULLABLE named(PrStringView name) {
    if (name == "DeviceGray" || name == "G")
        return &kDeviceGray;
    if (name == "DeviceRGB" || name == "RGB")
        return &kDeviceRgb;
    if (name == "DeviceCMYK" || name == "CMYK")
        return &kDeviceCmyk;
    if (name == "Pattern")
        return &kPattern;
    return nullptr;
}

const PdfColorSpace* PR_NULLABLE createNamed(const PdfColorContext& context, PrStringView name, uint32_t depth) {
    const PdfColorSpace* device = named(name);
    const PrPdfDocument* document = context.document;
    if (device != nullptr) {
        // A device family's default space (8.6.5.6) stands in for it, unless it is the default itself.
        PrStringView defaultName{};
        if (device == &kDeviceGray)
            defaultName = "DefaultGray";
        else if (device == &kDeviceRgb)
            defaultName = "DefaultRGB";
        else if (device == &kDeviceCmyk)
            defaultName = "DefaultCMYK";
        // What a default space does not replace, the output intent characterizes (14.11.5).
        const PdfColorSpace* characterized = deviceSpace(*context.cache, device->family);
        if (defaultName.size == 0 || depth > 0)
            return characterized;
        PrPdfValue space = prPdfDocumentFindResource(document, &context.resources, PrPdfResource_ColorSpace,
            defaultName);
        if (space.kind == PrPdfKind_Null)
            return characterized;
        const PdfColorSpace* replaced = create(context, space, depth + 1);
        // A default space must have the components of the family that it replaces.
        if (replaced == nullptr || replaced->components != device->components ||
                replaced->family == PdfColorFamily_Pattern || replaced->family == PdfColorFamily_Indexed)
            return characterized;
        return replaced;
    }
    PrPdfValue space = prPdfDocumentFindResource(document, &context.resources, PrPdfResource_ColorSpace, name);
    if (space.kind == PrPdfKind_Null || (space.kind == PrPdfKind_Name && prPdfValueName(&space) == name))
        return nullptr;
    return create(context, space, depth + 1);
}

const PdfColorSpace* PR_NULLABLE createIcc(const PdfColorContext& context, const PrPdfValue& stream, uint32_t depth) {
    PrPdfFile* file = prPdfDocumentFile(context.document);
    if (stream.kind != PrPdfKind_Stream)
        return nullptr;
    for (const PdfColorCacheEntry& entry : context.cache->spaces) {
        if (entry.stream == stream.stream)
            return entry.space;
    }
    PdfColorSpace* space = context.arena->allocZeroed<PdfColorSpace>();
    space->family = PdfColorFamily_IccBased;
    PrPdfValue n = pdfDocumentGet(file, stream, "N");
    if (n.kind != PrPdfKind_Integer || (n.integer != 1 && n.integer != 3 && n.integer != 4))
        return nullptr;
    space->components = uint32_t(n.integer);
    for (uint32_t i = 0; i < space->components; ++i) {
        space->range[2 * i] = 0;
        space->range[2 * i + 1] = 1;
    }
    float range[8];
    if (pdfDocumentNumbers(file, pdfDocumentGet(file, stream, "Range"), range, 8) == 2 * space->components) {
        for (uint32_t i = 0; i < 2 * space->components; ++i)
            space->range[i] = range[i];
    }
    PrPdfValue alternate = pdfDocumentGet(file, stream, "Alternate");
    if (alternate.kind != PrPdfKind_Null)
        space->base = create(context, alternate, depth + 1);
    if (space->base == nullptr || space->base->components != space->components) {
        PdfColorFamily family = PdfColorFamily_DeviceCmyk;
        if (space->components == 1)
            family = PdfColorFamily_DeviceGray;
        else if (space->components == 3)
            family = PdfColorFamily_DeviceRgb;
        space->base = deviceSpace(*context.cache, family);
    }
    PrColorProfile* profile = readProfile(context, stream);
    if (profile != nullptr && prColorProfileChannels(profile) == space->components) {
        space->profile = profile;
        space->profileIsSrgb = prColorProfileNamedSpace(profile) == PrColorSpace_Srgb;
    }
    context.cache->spaces.push(PdfColorCacheEntry{stream.stream, space});
    return space;
}

const PdfColorSpace* PR_NULLABLE createArray(const PdfColorContext& context, const PrPdfValue& array, uint32_t depth) {
    PrPdfFile* file = prPdfDocumentFile(context.document);
    PrPdfValue head = pdfDocumentItem(file, array, 0);
    PrStringView family = prPdfValueName(&head);
    if (family.data == nullptr)
        return nullptr;
    if (array.count == 1)
        return createNamed(context, family, depth);
    PrPdfValue second = pdfDocumentItem(file, array, 1);
    if (family == "ICCBased")
        return createIcc(context, second, depth);
    PdfColorSpace* space = context.arena->allocZeroed<PdfColorSpace>();
    if (family == "CalGray" || family == "CalRGB" || family == "Lab") {
        if (second.kind != PrPdfKind_Dictionary || !readWhite(file, second, *space))
            return nullptr;
        if (family == "CalGray") {
            space->family = PdfColorFamily_CalGray;
            space->components = 1;
            space->gamma[0] = 1;
            pdfDocumentNumber(file, pdfDocumentGet(file, second, "Gamma"), &space->gamma[0]);
        } else if (family == "CalRGB") {
            space->family = PdfColorFamily_CalRgb;
            space->components = 3;
            float gamma[3] = {1, 1, 1};
            pdfDocumentNumbers(file, pdfDocumentGet(file, second, "Gamma"), gamma, 3);
            float matrix[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
            if (pdfDocumentNumbers(file, pdfDocumentGet(file, second, "Matrix"), matrix, 9) != 9) {
                const float identity[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
                for (uint32_t i = 0; i < 9; ++i)
                    matrix[i] = identity[i];
            }
            for (uint32_t i = 0; i < 3; ++i)
                space->gamma[i] = double(gamma[i]);
            for (uint32_t i = 0; i < 9; ++i)
                space->matrix[i] = double(matrix[i]);
        } else {
            space->family = PdfColorFamily_Lab;
            space->components = 3;
            float range[4] = {-100, 100, -100, 100};
            pdfDocumentNumbers(file, pdfDocumentGet(file, second, "Range"), range, 4);
            space->range[0] = 0;
            space->range[1] = 100;
            for (uint32_t i = 0; i < 4; ++i)
                space->range[2 + i] = range[i];
        }
        return space;
    }
    if (family == "Indexed" || family == "I") {
        space->family = PdfColorFamily_Indexed;
        space->components = 1;
        space->base = create(context, array.items[1], depth + 1);
        PrPdfValue hival = pdfDocumentItem(file, array, 2);
        PrPdfValue lookup = pdfDocumentItem(file, array, 3);
        if (space->base == nullptr || space->base->family == PdfColorFamily_Pattern ||
                space->base->family == PdfColorFamily_Indexed || !prPdfValueIsNumber(&hival))
            return nullptr;
        double high = prPdfValueNumber(&hival);
        space->hival = high < 0 ? 0 : (high > 255 ? 255 : uint32_t(high));
        uint32_t needed = (space->hival + 1) * space->base->components;
        uint8_t* table = context.arena->allocZeroed<uint8_t>(needed);
        PrByteView bytes{};
        PrPdfStreamData data{};
        if (lookup.kind == PrPdfKind_String) {
            bytes = prPdfValueString(&lookup);
        } else if (lookup.kind == PrPdfKind_Stream) {
            prPdfStreamDecode(file, &lookup, &data);
            if (data.data != nullptr && data.filter == PrPdfFilter_None)
                bytes = prBlobBytes(data.data);
        } else {
            return nullptr;
        }
        // A short table reads as zeros past its end.
        for (uint32_t i = 0; i < needed && i < bytes.size; ++i)
            table[i] = bytes.data[i];
        prBlobRelease(data.data);
        space->lookup = table;
        return space;
    }
    if (family == "Pattern") {
        space->family = PdfColorFamily_Pattern;
        space->components = 1;
        space->base = create(context, array.items[1], depth + 1);
        if (space->base != nullptr && space->base->family == PdfColorFamily_Pattern)
            return nullptr;
        return space;
    }
    if (family == "Separation" || family == "DeviceN") {
        bool separation = family == "Separation";
        space->family = separation ? PdfColorFamily_Separation : PdfColorFamily_DeviceN;
        PrPdfValue names = pdfDocumentItem(file, array, 1);
        if (separation) {
            if (names.kind != PrPdfKind_Name)
                return nullptr;
            space->components = 1;
            space->none = prPdfValueIsName(&names, "None");
        } else {
            if (names.kind != PrPdfKind_Array || names.count == 0 || names.count > kPdfColorMaxComponents)
                return nullptr;
            space->components = names.count;
            space->none = true;
            for (uint32_t i = 0; i < names.count; ++i)
                space->none = space->none && prPdfValueIsName(&names.items[i], "None");
        }
        if (array.count < 4)
            return nullptr;
        space->base = create(context, array.items[2], depth + 1);
        space->tint = pdfFunctionCreate(file, array.items[3], *context.arena);
        if (space->base == nullptr || space->tint == nullptr || space->base->family == PdfColorFamily_Pattern ||
                pdfFunctionOutputs(*space->tint) < space->base->components ||
                pdfFunctionInputs(*space->tint) != space->components)
            return nullptr;
        return space;
    }
    return nullptr;
}

const PdfColorSpace* PR_NULLABLE create(const PdfColorContext& context, const PrPdfValue& value, uint32_t depth) {
    if (depth > 8)
        return nullptr;
    PrPdfValue resolved = prPdfFileResolve(prPdfDocumentFile(context.document), &value);
    if (resolved.kind == PrPdfKind_Name)
        return createNamed(context, prPdfValueName(&resolved), depth);
    if (resolved.kind == PrPdfKind_Array)
        return createArray(context, resolved, depth);
    return nullptr;
}

double decodeLab(double t) {
    return t >= 6.0 / 29 ? t * t * t : 108.0 / 841 * (t - 4.0 / 29);
}

} // namespace

void pdfColorCacheReset(PdfColorCache& cache) {
    for (PrColorProfile* profile : cache.profiles)
        prColorProfileDestroy(profile);
    cache.profiles.reset();
    cache.spaces.reset();
    cache.output = nullptr;
}

const PdfColorSpace* PR_NULLABLE pdfColorSpaceCreate(const PdfColorContext& context, const PrPdfValue& value) {
    return create(context, value, 0);
}

const PdfColorSpace* PR_NULLABLE pdfColorSpaceFromProfile(const PdfColorContext& context, PrByteView profile) {
    PrColorProfile* parsed = nullptr;
    if (prColorProfileCreate(profile, &parsed) != PrStatus_Ok)
        return nullptr;
    context.cache->profiles.push(parsed);
    return profileSpace(context, parsed);
}

void pdfColorCacheSetOutputIntents(const PdfColorContext& context, const PrPdfValue& intents) {
    PrPdfFile* file = prPdfDocumentFile(context.document);
    context.cache->output = nullptr;
    PrPdfValue resolved = prPdfFileResolve(file, &intents);
    for (uint32_t i = 0; resolved.kind == PrPdfKind_Array && i < resolved.count; ++i) {
        PrPdfValue intent = pdfDocumentItem(file, resolved, i);
        PrPdfValue subtype = pdfDocumentGet(file, intent, "S");
        PrPdfValue profile = pdfDocumentGet(file, intent, "DestOutputProfile");
        if (intent.kind != PrPdfKind_Dictionary || subtype.kind != PrPdfKind_Name || profile.kind != PrPdfKind_Stream)
            continue;
        const PdfColorSpace* space = profileSpace(context, readProfile(context, profile));
        if (space != nullptr) {
            context.cache->output = space;
            return;
        }
    }
}

const PdfColorSpace* pdfColorSpaceDevice(const PdfColorCache& cache, PdfColorFamily family) {
    return deviceSpace(cache, family);
}

void pdfColorSpaceInitial(const PdfColorSpace& space, float* out) {
    for (uint32_t i = 0; i < space.components; ++i)
        out[i] = 0;
    switch (space.family) {
        case PdfColorFamily_DeviceCmyk:
            out[3] = 1;
            break;
        case PdfColorFamily_Separation:
        case PdfColorFamily_DeviceN:
            for (uint32_t i = 0; i < space.components; ++i)
                out[i] = 1;
            break;
        case PdfColorFamily_Lab:
        case PdfColorFamily_IccBased:
            // Zero, or the nearest value of a range that excludes it.
            for (uint32_t i = 0; i < space.components; ++i) {
                float low = space.range[2 * i];
                float high = space.range[2 * i + 1];
                out[i] = 0 < low ? low : (0 > high ? high : 0);
            }
            break;
        default:
            break;
    }
}

void pdfColorSpaceDecode(const PdfColorSpace& space, uint32_t bits, float* out) {
    for (uint32_t i = 0; i < space.components; ++i) {
        out[2 * i] = 0;
        out[2 * i + 1] = 1;
    }
    if (space.family == PdfColorFamily_Indexed) {
        out[1] = float((1u << bits) - 1);
    } else if (space.family == PdfColorFamily_Lab || space.family == PdfColorFamily_IccBased) {
        for (uint32_t i = 0; i < 2 * space.components; ++i)
            out[i] = space.range[i];
    }
}

PrColor pdfColorFromCmyk(float c, float m, float y, float k) {
    // Black adds to each ink, and each is then its complement (10.4.2.5).
    float black = clamp01(k);
    return PrColor{
        1 - prF32Min(1, clamp01(c) + black),
        1 - prF32Min(1, clamp01(m) + black),
        1 - prF32Min(1, clamp01(y) + black),
        1,
    };
}

PrColor pdfColorToSrgb(const PdfColorSpace& space, const float* components, PrColorIntent intent) {
    switch (space.family) {
        case PdfColorFamily_DeviceGray: {
            float g = clamp01(components[0]);
            return PrColor{g, g, g, 1};
        }
        case PdfColorFamily_DeviceRgb:
            return PrColor{clamp01(components[0]), clamp01(components[1]), clamp01(components[2]), 1};
        case PdfColorFamily_DeviceCmyk:
            return pdfColorFromCmyk(components[0], components[1], components[2], components[3]);
        case PdfColorFamily_CalGray: {
            double luminance = prF64Pow(double(clamp01(components[0])), space.gamma[0]);
            double xyz[3] = {space.white[0] * luminance, space.white[1] * luminance, space.white[2] * luminance};
            return fromXyz(xyz, space.white);
        }
        case PdfColorFamily_CalRgb: {
            double abc[3];
            for (uint32_t i = 0; i < 3; ++i)
                abc[i] = prF64Pow(double(clamp01(components[i])), space.gamma[i]);
            const double* m = space.matrix;
            double xyz[3] = {
                m[0] * abc[0] + m[3] * abc[1] + m[6] * abc[2],
                m[1] * abc[0] + m[4] * abc[1] + m[7] * abc[2],
                m[2] * abc[0] + m[5] * abc[1] + m[8] * abc[2],
            };
            return fromXyz(xyz, space.white);
        }
        case PdfColorFamily_Lab: {
            double l = prF64Clamp(double(components[0]), 0, 100);
            double a = prF64Clamp(double(components[1]), double(space.range[2]), double(space.range[3]));
            double b = prF64Clamp(double(components[2]), double(space.range[4]), double(space.range[5]));
            double m = (l + 16) / 116;
            double xyz[3] = {
                space.white[0] * decodeLab(m + a / 500),
                space.white[1] * decodeLab(m),
                space.white[2] * decodeLab(m - b / 200),
            };
            return fromXyz(xyz, space.white);
        }
        case PdfColorFamily_IccBased: {
            float clamped[4];
            for (uint32_t i = 0; i < space.components; ++i)
                clamped[i] = prF32Clamp(components[i], space.range[2 * i], space.range[2 * i + 1]);
            if (space.profile == nullptr || space.profileIsSrgb)
                return pdfColorToSrgb(space.profileIsSrgb ? kDeviceRgb : *space.base, clamped, intent);
            double in[4];
            for (uint32_t i = 0; i < space.components; ++i)
                in[i] = double(clamped[i]);
            double xyz[3];
            prColorProfileToXyzD50(space.profile, intent, in, xyz);
            double rgb[3];
            prColorConvert(PrColorSpace_XyzD50, PrColorSpace_Srgb, xyz, rgb);
            return PrColor{float(rgb[0]), float(rgb[1]), float(rgb[2]), 1};
        }
        case PdfColorFamily_Indexed: {
            float index = components[0];
            uint32_t at = index > 0 ? uint32_t(prF64Floor(double(index) + 0.5)) : 0;
            if (at > space.hival)
                at = space.hival;
            const PdfColorSpace& base = *space.base;
            float decode[2 * kPdfColorMaxComponents];
            pdfColorSpaceDecode(base, 8, decode);
            float values[kPdfColorMaxComponents];
            for (uint32_t i = 0; i < base.components; ++i) {
                float byte = space.lookup[at * base.components + i] / 255.0f;
                values[i] = decode[2 * i] + byte * (decode[2 * i + 1] - decode[2 * i]);
            }
            return pdfColorToSrgb(base, values, intent);
        }
        case PdfColorFamily_Separation:
        case PdfColorFamily_DeviceN: {
            if (space.none)
                return PrColor{0, 0, 0, 0};
            float values[kPdfFunctionMaxOutputs];
            pdfFunctionEvaluate(*space.tint, components, values);
            return pdfColorToSrgb(*space.base, values, intent);
        }
        default:
            return PrColor{0, 0, 0, 1};
    }
}

} // namespace pr_impl

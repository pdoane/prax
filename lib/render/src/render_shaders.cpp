// The library's own shader set, which the build generates as it generates an application's (render_shaders.cmake), the
// library's own tables, the lookups by name of a set's types, their parameters, textures and attributes, and the
// parameter records that a loader fills by name.

#include "pr/render_shaders.h"

#include "pr/assert.h"
#include "pr/float16.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/render.h"

#include "render/src/render_ltc_table.h"
#include "render/src/render_split_sum_table.h"
#include "render_shaders/RenderLibraryShaders.h"

namespace pr_impl {

// A pass gives a material at most the slots tier's Texture slots.
static_assert(kPrRenderMaterialMaxTextureSlots == kPrGpuMinTextureSlots);
static_assert(kPrRenderMaterialDefaultTextureSlots <= kPrRenderMaterialMaxTextureSlots);

namespace {

// Returns the vertex format of lib/gpu that fetches an attribute of `format`, which the build checked is one.
PrGpuVertexFormat vertexFormatOf(PrMeshFormat format) {
    uint32_t count = format.count;
    switch (format.component) {
        case PrMeshComponent_Float32:
            return PrGpuVertexFormat(PrGpuVertexFormat_Float + count - 1);
        case PrMeshComponent_Float16:
            return count == 2 ? PrGpuVertexFormat_Half2 : PrGpuVertexFormat_Half4;
        case PrMeshComponent_Uint32:
            return PrGpuVertexFormat(PrGpuVertexFormat_Uint + count - 1);
        case PrMeshComponent_Int32:
            return PrGpuVertexFormat(PrGpuVertexFormat_Sint + count - 1);
        case PrMeshComponent_Uint8:
            return format.normalized ? PrGpuVertexFormat_Unorm8x4 : PrGpuVertexFormat_Uint8x4;
        case PrMeshComponent_Int8:
            return PrGpuVertexFormat_Snorm8x4;
        case PrMeshComponent_Uint16:
            return count == 2 ? PrGpuVertexFormat_Unorm16x2 : PrGpuVertexFormat_Unorm16x4;
        case PrMeshComponent_Int16:
            return count == 2 ? PrGpuVertexFormat_Snorm16x2 : PrGpuVertexFormat_Snorm16x4;
        default:
            PR_ASSERT(false);
            return PrGpuVertexFormat_None;
    }
}

// The geometry of every mesh, as PrRenderGeometryVertex lays it out.
constexpr PrRenderVertexAttribute kGeometryAttributes[] = {
    {"position", PrRenderSemantic_Custom, 0, {PrMeshComponent_Float32, 3, false}, 0, {0, 0, 0, 1}},
    {"normal", PrRenderSemantic_Custom, 1, {PrMeshComponent_Int16, 4, true}, 12, {0, 0, 1, 0}},
    {"tangent", PrRenderSemantic_Custom, 2, {PrMeshComponent_Int16, 4, true}, 20, {0, 0, 0, 1}},
};

constexpr PrRenderVertexLayout kGeometryLayout = {
    .attributes = kGeometryAttributes,
    .attributeCount = 3,
    .stride = kPrRenderGeometryBytes,
};

// Returns the value of a half float whose bits a generated table holds.
float halfFromBits(uint16_t bits) {
    PrFloat16 half;
    prMemCopy(&half, &bits, sizeof(half));
    return prFloat16ToFloat(half);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prRenderSplitSumTable(void* context, PrUVec2 extent, float* texels) {
    (void)context;
    PR_ASSERT(extent.x == kRenderSplitSumSide && extent.y == kRenderSplitSumSide);
    for (uint32_t i = 0; i < extent.x * extent.y; ++i) {
        texels[i * 4] = float(kRenderSplitSum[i * 3]) / 65535;
        texels[i * 4 + 1] = float(kRenderSplitSum[i * 3 + 1]) / 65535;
        texels[i * 4 + 2] = float(kRenderSplitSum[i * 3 + 2]) / 65535;
        texels[i * 4 + 3] = 1;
    }
}

void prRenderLtcMatrixTable(void* context, PrUVec2 extent, float* texels) {
    (void)context;
    PR_ASSERT(extent.x == kRenderLtcSide && extent.y == kRenderLtcSide);
    for (uint32_t i = 0; i < extent.x * extent.y * 4; ++i)
        texels[i] = halfFromBits(kRenderLtcMatrix[i]);
}

void prRenderLtcAmplitudeTable(void* context, PrUVec2 extent, float* texels) {
    (void)context;
    PR_ASSERT(extent.x == kRenderLtcSide && extent.y == kRenderLtcSide);
    for (uint32_t i = 0; i < extent.x * extent.y; ++i) {
        for (uint32_t k = 0; k < 3; ++k)
            texels[i * 4 + k] = halfFromBits(kRenderLtcAmplitude[i * 3 + k]);
        texels[i * 4 + 3] = 1;
    }
}

uint32_t prRenderVertexAttributeFromName(const PrRenderVertexLayout* layout, PrStringView name) {
    for (uint32_t i = 0; i < layout->attributeCount; ++i) {
        if (layout->attributes[i].name == name)
            return i;
    }
    return kPrRenderVertexAttributeMissing;
}

PrStatus prRenderVertexLayoutFill(const PrRenderVertexLayout* layout, const PrRenderAttributeSource* PR_NULLABLE sources,
        uint32_t sourceCount, uint32_t vertexCount, void* out, uint32_t* PR_NULLABLE missing) {
    uint32_t unmatched = 0;
    PrStatus status = PrStatus_Ok;
    for (uint32_t a = 0; a < layout->attributeCount && status == PrStatus_Ok; ++a) {
        const PrRenderVertexAttribute& attribute = layout->attributes[a];
        PrMeshAttributeView values{};
        bool matched = false;
        for (uint32_t i = 0; i < sourceCount && !matched; ++i) {
            const PrRenderAttributeSource& source = sources[i];
            if (source.semantic != attribute.semantic)
                continue;
            if (attribute.semantic == PrRenderSemantic_Custom)
                matched = source.name == attribute.name;
            else
                matched = source.semanticIndex == attribute.semanticIndex;
            if (matched)
                values = source.values;
        }
        unmatched += matched ? 0 : 1;
        PrRenderVec4 f = attribute.fallback;
        const float fallback[4] = {f.x, f.y, f.z, f.w};
        uint8_t* first = static_cast<uint8_t*>(out) + attribute.offset;
        PrMeshAttribute written{first, vertexCount, layout->stride, attribute.format};
        status = prMeshAttributeConvert(values, fallback, written);
    }
    if (missing != nullptr)
        *missing = unmatched;
    return status;
}

uint32_t prRenderMaterialTextureFromName(const PrRenderMaterialType* type, PrStringView name) {
    for (uint32_t i = 0; i < type->textureCount; ++i) {
        if (type->textures[i].name == name)
            return i;
    }
    return kPrRenderMaterialTextureMissing;
}

uint32_t prRenderMaterialParameterFromName(const PrRenderMaterialType* type, PrStringView name) {
    for (uint32_t i = 0; i < type->parameterCount; ++i) {
        if (type->parameters[i].name == name)
            return i;
    }
    return kPrRenderMaterialParameterMissing;
}

void prRenderMaterialParametersDefault(const PrRenderMaterialType* type, void* record) {
    prMemZero(record, type->parameterBytes);
    for (uint32_t i = 0; i < type->parameterCount; ++i) {
        const PrRenderMaterialParameter& p = type->parameters[i];
        const float value[4] = {p.value.x, p.value.y, p.value.z, p.value.w};
        float values[4 * 255];
        for (uint32_t e = 0; e < p.elementCount; ++e)
            prMemCopy(values + e * p.componentCount, value, p.componentCount * sizeof(float));
        prRenderMaterialParameterSet(type, record, i, values, uint32_t(p.elementCount) * p.componentCount);
    }
}

void prRenderMaterialParameterSet(const PrRenderMaterialType* type, void* record, uint32_t parameter, const float* values,
        uint32_t count) {
    PR_ASSERT(parameter < type->parameterCount);
    const PrRenderMaterialParameter& p = type->parameters[parameter];
    uint8_t* at = static_cast<uint8_t*>(record) + p.offset;
    for (uint32_t i = 0; i < count && i < uint32_t(p.componentCount) * p.elementCount; ++i) {
        if (p.kind == PrRenderParameterKind_Float) {
            prMemCopy(at + i * 4, &values[i], 4);
        } else if (p.kind == PrRenderParameterKind_Int) {
            int32_t value = int32_t(values[i]);
            prMemCopy(at + i * 4, &value, 4);
        } else {
            uint32_t value = values[i] > 0 ? uint32_t(values[i]) : 0;
            prMemCopy(at + i * 4, &value, 4);
        }
    }
}

const PrRenderShaderSet* prRenderShaderSetLibrary(void) {
    return renderLibraryShaderSet();
}

uint32_t prRenderMaterialTypeFromName(const PrRenderShaderSet* set, PrStringView name) {
    for (uint32_t i = 0; i < set->materialTypeCount; ++i) {
        if (set->materialTypes[i].name == name)
            return i;
    }
    return kPrRenderMaterialTypeMissing;
}

const PrRenderVertexLayout* prRenderMaterialTypeLayout(const PrRenderShaderSet* set, uint32_t type, uint32_t attributes) {
    PR_ASSERT(type < set->materialTypeCount && attributes < set->materialTypes[type].variantCount);
    return &set->layouts[set->variants[set->materialTypes[type].firstVariant + attributes].layout];
}

uint32_t prRenderShaderSetShader(const PrRenderShaderSet* set, uint32_t geometry, uint32_t variant) {
    PR_ASSERT(geometry < set->geometryCount && variant < set->variantCount);
    const PrRenderGeometry& g = set->geometries[geometry];
    const PrRenderMaterialVariant& v = set->variants[variant];
    if (g.layout != kPrRenderNoLayout)
        return v.layout == g.layout ? variant : kPrRenderNoShader;
    return set->geometryKinds[g.kind].firstShader + v.type;
}

uint32_t prRenderGeometryKindFromName(const PrRenderShaderSet* set, PrStringView name) {
    for (uint32_t i = 0; i < set->geometryKindCount; ++i) {
        if (set->geometryKinds[i].name == name)
            return i;
    }
    return kPrRenderNoGeometryKind;
}

const PrRenderVertexLayout* prRenderGeometryLayout(void) {
    return &kGeometryLayout;
}

void prRenderGeometryVertexLayout(const PrRenderShaderSet* set, uint32_t geometry, PrGpuVertexLayout* layout) {
    PrGpuVertexLayout& v = *layout;
    v = PrGpuVertexLayout{};
    uint32_t index = set->geometries[geometry].layout;
    if (index == kPrRenderNoLayout)
        return;
    v.bufferCount = 1;
    v.buffers[0] = {.stride = kPrRenderGeometryBytes, .step = PrGpuVertexStep_Vertex};
    v.attributes[0] = {.format = PrGpuVertexFormat_Float3, .buffer = 0, .offset = 0};
    v.attributes[1] = {.format = PrGpuVertexFormat_Snorm16x4, .buffer = 0, .offset = 12};
    v.attributes[2] = {.format = PrGpuVertexFormat_Snorm16x4, .buffer = 0, .offset = 20};
    v.attributeCount = 3;
    const PrRenderVertexLayout& described = set->layouts[index];
    if (described.attributeCount == 0)
        return;
    PR_ASSERT(3 + described.attributeCount <= kPrGpuMaxVertexAttributes);
    v.bufferCount = 2;
    v.buffers[1] = {.stride = described.stride, .step = PrGpuVertexStep_Vertex};
    for (uint32_t i = 0; i < described.attributeCount; ++i) {
        const PrRenderVertexAttribute& attribute = described.attributes[i];
        v.attributes[3 + i] = {
            .format = vertexFormatOf(attribute.format),
            .buffer = 1,
            .offset = uint16_t(attribute.offset),
        };
    }
    v.attributeCount = uint8_t(3 + described.attributeCount);
}

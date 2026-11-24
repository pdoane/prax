// Acceleration structures: the checks of pr/gpu_ray.h's calls, and their dispatch to the device's backend.

#include "pr/gpu_ray.h"

#include "pr/assert.h"
#include "pr/gpu_backend.h"

namespace pr_impl {

namespace {

// Returns true if the device has acceleration structures, which a device that is not ready reports it lacks.
bool hasStructures(const PrGpuDevice* device) {
    return device->stageFn(device) == PrGpuDeviceStage_Ready &&
        (device->infoFn(device).features & PrGpuFeatureFlag_RayQuery) != 0;
}

// Returns true if a geometry's numbers are within what pr/gpu_ray.h allows.
bool isValid(const PrGpuTriangles& triangles) {
    return triangles.vertexStride >= 12 && triangles.vertexStride % 4 == 0 && triangles.vertexOffset % 4 == 0 &&
        triangles.indexOffset % 4 == 0;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrStatus prGpuStructureCreate(PrGpuDevice* device, const PrGpuStructureDesc* desc, PrGpuStructure* out) {
    *out = PrGpuStructure{};
    PR_ASSERT(desc->kind == PrGpuStructureKind_Top || desc->geometryCount != 0);
    PR_ASSERT(desc->kind == PrGpuStructureKind_Bottom || desc->instanceCount != 0);
    if (device->stageFn(device) == PrGpuDeviceStage_Creating)
        return PrStatus_InvalidState;
    if (device->stageFn(device) == PrGpuDeviceStage_Failed || device->lostStatusFn(device) != PrStatus_Ok)
        return PrStatus_Lost;
    if (!hasStructures(device))
        return PrStatus_NotSupported;
    for (uint32_t i = 0; desc->kind == PrGpuStructureKind_Bottom && i < desc->geometryCount; ++i)
        PR_ASSERT(isValid(desc->triangles[i]));
    return device->structureCreateFn(device, desc, out);
}

void prGpuStructureRetain(PrGpuDevice* device, PrGpuStructure structure) {
    if (structure.id != 0)
        device->structureRetainFn(device, structure);
}

void prGpuStructureRelease(PrGpuDevice* device, PrGpuStructure structure) {
    if (structure.id != 0)
        device->structureReleaseFn(device, structure);
}

PrGpuStructureInfo prGpuStructureInfo(const PrGpuDevice* device, PrGpuStructure structure) {
    PR_ASSERT(structure.id != 0);
    return device->structureInfoFn(device, structure);
}

void prGpuCommandsBuildStructure(PrGpuCommands* commands, const PrGpuStructureBuild* build) {
    PR_ASSERT(build->structure.id != 0);
    PR_ASSERT(build->triangles == nullptr || build->instances == nullptr);
    PrGpuDevice* device = commands->deviceFn(commands);
    PR_ASSERT(hasStructures(device));
    for (uint32_t i = 0; i < build->geometryCount; ++i)
        PR_ASSERT(isValid(build->triangles[i]) && build->triangles[i].vertices.id != 0 && build->triangles[i].indices.id != 0);
    for (uint32_t i = 0; i < build->instanceCount; ++i)
        PR_ASSERT(build->instances[i].id <= kPrGpuInstanceMaxId && build->instances[i].structure.id != 0);
    commands->buildStructureFn(commands, build);
}

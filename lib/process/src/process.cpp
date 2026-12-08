// Processes: the backends that the build has, and the public functions over the function tables.

#include "pr/process.h"

#include "pr/assert.h"
#include "pr/memory.h"
#include "pr/process_backend.h"
#include "pr/string_ops.h"

namespace pr_impl {

namespace {

// Returns true if no string of the launch holds a NUL, which would end the system's copy early. Asserts that each
// variable that `desc` sets is NAME=value.
bool launchable(const PrProcessDesc* desc, PrStringView outputPath) {
    for (uint32_t i = 0; i < desc->environmentCount; ++i) {
        PrStringView variable = desc->environment[i];
        PR_ASSERT(prStringFindByte(variable, '=') != 0 && prStringFindByte(variable, '=') < variable.size);
    }
    auto hasNul = [](PrStringView text) { return prStringFindByte(text, '\0') != text.size; };
    bool nul = hasNul(desc->program) || hasNul(desc->directory) || hasNul(outputPath);
    for (uint32_t i = 0; i < desc->argumentCount && !nul; ++i)
        nul = hasNul(desc->arguments[i]);
    for (uint32_t i = 0; i < desc->environmentCount && !nul; ++i)
        nul = hasNul(desc->environment[i]);
    for (uint32_t i = 0; i < desc->removedCount && !nul; ++i)
        nul = hasNul(desc->removed[i]);
    return !nul;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prProcessLauncherDestroy(PrProcessLauncher* PR_NULLABLE launcher) {
    if (launcher != nullptr)
        launcher->destroyFn(launcher);
}

PrStatus prProcessLaunch(PrProcessLauncher* launcher, const PrProcessDesc* desc, PrProcess* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PR_ASSERT(desc->streams != PrProcessStreams_Terminal || (desc->terminalExtent.x > 0 && desc->terminalExtent.y > 0));
    if (!launchable(desc, ""))
        return PrStatus_InvalidData;
    PrStatus status = launcher->launchFn(launcher, desc, out);
    PR_ASSERT((status == PrStatus_Ok) == (*out != nullptr));
    return status;
}

PrStatus prProcessLaunchDetached(PrProcessLauncher* launcher, const PrProcessDesc* desc, PrStringView outputPath,
        uint32_t* id) {
    *id = 0;
    PR_ASSERT(outputPath.size != 0);
    if (!launchable(desc, outputPath))
        return PrStatus_InvalidData;
    if (launcher->launchDetachedFn == nullptr)
        return PrStatus_NotSupported;
    PrStatus status = launcher->launchDetachedFn(launcher, desc, outputPath, id);
    PR_ASSERT((status == PrStatus_Ok) == (*id != 0));
    return status;
}

void prProcessDestroy(PrProcess* PR_NULLABLE process) {
    if (process != nullptr)
        process->destroyFn(process);
}

void prProcessWrite(PrProcess* process, PrByteView bytes) {
    if (bytes.size != 0)
        process->writeFn(process, bytes);
}

void prProcessCloseInput(PrProcess* process) {
    process->closeInputFn(process);
}

size_t prProcessRead(PrProcess* process, PrProcessStream stream, uint8_t* PR_NULLABLE output, size_t capacity) {
    return process->readFn(process, stream, output, capacity);
}

PrProcessState prProcessState(const PrProcess* process) {
    return process->stateFn(process);
}

uint32_t prProcessId(const PrProcess* process) {
    return process->idFn(process);
}

void prProcessKill(PrProcess* process) {
    process->killFn(process);
}

void prProcessTerminalResize(PrProcess* process, PrUVec2 extent, PrUVec2 pixelExtent) {
    PR_ASSERT(extent.x > 0 && extent.y > 0);
    PR_ASSERT(process->terminalResizeFn != nullptr);
    process->terminalResizeFn(process, extent, pixelExtent);
}

PrStatus prProcessTerminalForegroundInfo(const PrProcess* process, PrProcessInfoFlags flags, PrProcessInfo* out) {
    *out = PrProcessInfo{};
    if (process->terminalForegroundInfoFn == nullptr)
        return PrStatus_NotSupported;
    PrStatus status = process->terminalForegroundInfoFn(process, flags, out);
    if (status != PrStatus_Ok)
        prProcessInfoReset(out);
    return status;
}

PrStatus prProcessLauncherInfo(PrProcessLauncher* launcher, uint32_t id, PrProcessInfoFlags flags, PrProcessInfo* out) {
    *out = PrProcessInfo{};
    if (launcher->infoFn == nullptr)
        return PrStatus_NotSupported;
    PrStatus status = launcher->infoFn(launcher, id, flags, out);
    if (status != PrStatus_Ok)
        prProcessInfoReset(out);
    return status;
}

PrStatus prProcessLauncherEnd(PrProcessLauncher* launcher, uint32_t id) {
    if (launcher->endFn == nullptr)
        return PrStatus_NotSupported;
    return launcher->endFn(launcher, id);
}

void prProcessInfoReset(PrProcessInfo* info) {
    prRawStringReset(&info->executable);
    for (uint32_t i = 0; i < info->argumentCount; ++i)
        prRawStringReset(&info->arguments[i]);
    prMemoryFree(info->arguments);
    prRawStringReset(&info->directory);
    *info = PrProcessInfo{};
}

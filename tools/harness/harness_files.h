// The files of the tests and the tools: the system's file system.

#pragma once

#include "pr/base.h"
#include "pr/file.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

// The system's file system, which the first call creates (pr/file_select.h) and which lives as long as the process.
PrFileSystem* systemFiles();

} // namespace harness

PR_ASSUME_NONNULL_END

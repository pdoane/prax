// The files that tests read, from the system's file system (tools/harness/harness_files.h). A file that cannot be read
// fails the test.

#pragma once

#include "pr/array.h"
#include "pr/blob_ref.h"
#include "pr/string.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

using namespace pr;

// The bytes of the file at `path`.
Array<uint8_t> readFile(PrStringView path);

// The blob of the file at `path` (prFileOpen), for what keeps its bytes, as a font does.
BlobRef openFile(PrStringView path);

// The text of the file at `path`.
String readText(PrStringView path);

} // namespace harness

PR_ASSUME_NONNULL_END

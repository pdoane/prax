// The files that tests read.

#include "tools/harness/test_files.h"

#include "pr/file.h"

#include "tools/harness/harness_files.h"

#include "tools/harness/test.h"

namespace harness {

Array<uint8_t> readFile(PrStringView path) {
    const PrBlob* blob = prFileOpen(systemFiles(), path);
    REQUIRE_MESSAGE(blob != nullptr, "cannot read ", String(path));
    PrByteView read = prBlobBytes(blob);
    Array<uint8_t> bytes;
    bytes.append(read.data, uint32_t(read.size));
    prBlobRelease(blob);
    return bytes;
}

BlobRef openFile(PrStringView path) {
    BlobRef file = BlobRef::adopt(prFileOpen(systemFiles(), path));
    REQUIRE_MESSAGE(file.get() != nullptr, "cannot open ", String(path));
    return file;
}

String readText(PrStringView path) {
    Array<uint8_t> bytes = readFile(path);
    return String(PrStringView{reinterpret_cast<const char*>(bytes.begin()), bytes.count()});
}

} // namespace harness

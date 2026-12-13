// avif_check: lib/image's AVIF codec over AVIF files (avif_image.h), which the avif suite drives (tools/suite/avif.py).
//
// `avif_check <path>...` decodes the primary image of each file and writes a line of JSON for each:
//
//   {"status": the name of lib/image's status, or empty for Ok, "digest": the digest of the image (avif_image::digest)
//    in hexadecimal, or empty if the codec refuses the file}
//
// The suite compares each with what the avif comparison recorded (compare/av1), for a file that the codec decodes as
// libavif does, or as the comparison's errata say it should.
//
// `avif_check --dump <directory> <path>` writes the image to the directory as prax.pam, and writes the file's line with
// "dumped": [the path].

#include "pr/file.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

#include "tools/harness/harness.h"
#include "tools/harness/harness_files.h"
#include "tools/suite/avif/avif_image.h"

using namespace avif_image;
using namespace harness;
using namespace pr;

namespace {

// Decodes the file at `path` and writes its line. With a `directory`, also writes its image there.
void check(const char* path, PrStringView directory) {
    PrTextBuffer bytes = {};
    Image image;
    PrStatus status = PrStatus_Io;
    if (harnessReadFile(&bytes, path))
        status = decode({reinterpret_cast<const uint8_t*>(bytes.data), bytes.size}, &image);
    PrTextBuffer line = {};
    prTextBufferAppend(&line, "{\"status\": ");
    harnessWriteString(&line, status == PrStatus_Ok ? PrStringView("") : prStatusName(status));
    prTextBufferAppend(&line, ", \"digest\": \"");
    if (status == PrStatus_Ok)
        harnessAppendFormat(&line, "%016llx", static_cast<unsigned long long>(digest(image)));
    prTextBufferAppend(&line, "\"");
    if (directory.size > 0) {
        prFileDirectoryCreate(systemFiles(), directory, PrFileDirectoryMode_Shared);
        PrTextBuffer pam = {};
        harnessAppendFormat(&pam, "%.*s/prax.pam", int(directory.size), directory.data);
        prTextBufferAppend(&line, ", \"dumped\": [");
        if (status == PrStatus_Ok && writePam(image, pam))
            harnessWriteString(&line, prTextBufferView(&pam));
        prTextBufferAppend(&line, "]");
        prTextBufferReset(&pam);
    }
    prTextBufferAppend(&line, "}");
    harnessWriteLine(prTextBufferView(&line));
    prTextBufferReset(&line);
    prTextBufferReset(&bytes);
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 4 && PrStringView(argv[1]) == "--dump") {
        check(argv[3], argv[2]);
        return 0;
    }
    for (int i = 1; i < argc; ++i)
        check(argv[i], "");
    return 0;
}

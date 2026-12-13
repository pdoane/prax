// av1_check: lib/av1's decoder over the av1 suite's cases (av1_case.h), which the suite drives (tools/suite/av1.py).
//
// `av1_check --list <path>...` writes a line of JSON for each file: {"ids": [the IDs of its cases]}, or {"error": the
// status that reading it failed with}.
//
// `av1_check <path> <id> [<path> <id>...]` decodes each case and writes a line of JSON for each:
//
//   {"status": the name of lib/av1's status, or empty for Ok, "md5": the MD5 of the picture, as libaom's tests compute
//    it, or empty if lib/av1 refuses the case}
//
// The suite compares each with what the av1 comparison recorded (compare/av1), for a case that lib/av1 decodes as dav1d
// does.
//
// `av1_check --dump <directory> <path> <id>` writes each plane of the case's picture to the directory as a PGM file,
// named for the plane, as prax.Y.pgm, and writes the case's line with "dumped": [the paths].

#include "pr/file.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

#include "tools/harness/harness.h"
#include "tools/harness/harness_files.h"
#include "tools/suite/av1/av1_case.h"

using namespace av1_case;
using namespace harness;
using namespace pr;

namespace {

// Decodes case `id` of the file at `path` and writes its line. With a `dump` directory, also writes its planes there.
void check(const char* path, uint32_t id, PrStringView dump) {
    Source source;
    Picture picture;
    PrStatus status = sourceRead(path, id, &source);
    if (status == PrStatus_Ok)
        status = decode(source, &picture);
    PrTextBuffer line = {};
    prTextBufferAppend(&line, "{\"status\": ");
    harnessWriteString(&line, status == PrStatus_Ok ? PrStringView("") : prStatusName(status));
    prTextBufferAppend(&line, ", \"md5\": \"");
    if (status == PrStatus_Ok)
        appendMd5(picture, &line);
    prTextBufferAppend(&line, "\"");
    if (dump.size > 0) {
        PrTextBuffer written = {};
        prFileDirectoryCreate(systemFiles(), dump, PrFileDirectoryMode_Shared);
        if (status == PrStatus_Ok)
            dumpPlanes(picture, dump, "prax", &written);
        prTextBufferAppend(&line, ", \"dumped\": [");
        prTextBufferAppend(&line, prTextBufferView(&written));
        prTextBufferAppend(&line, "]");
        prTextBufferReset(&written);
    }
    prTextBufferAppend(&line, "}");
    harnessWriteLine(prTextBufferView(&line));
    prTextBufferReset(&line);
    sourceReset(&source);
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && PrStringView(argv[1]) == "--list") {
        writeIds(argc - 2, argv + 2);
        return 0;
    }
    if (argc == 5 && PrStringView(argv[1]) == "--dump") {
        check(argv[3], parseId(argv[4]), argv[2]);
        return 0;
    }
    for (int i = 1; i + 1 < argc; i += 2)
        check(argv[i], parseId(argv[i + 1]), "");
    return 0;
}

#include "pr/construct.h"
#include "pr/draw_writer.h"
#include "pr/draw_writer_backend.h"
#include "pr/format.h"
#include "pr/string.h"

#include "draw_writer/tests/draw_writer_test.h"

namespace pr_impl {

namespace {

using namespace pr;

// A backend that logs each call it receives.
struct LogWriter : PrDrawWriter {
    String log;
};

void logDestroy(PrDrawWriter* writer) {
    destroy(static_cast<LogWriter*>(writer));
}

void logBegin(PrDrawWriter* writer, const PrDrawWriterDocumentDesc* desc) {
    static_cast<LogWriter*>(writer)->log.append(format("begin {}\n", desc->title));
}

void logAddPage(PrDrawWriter* writer, const PrDrawWriterPage* page) {
    static_cast<LogWriter*>(writer)->log.append(format("page {} {}\n", page->extent.x, page->extent.y));
}

void logEnd(PrDrawWriter* writer) {
    static_cast<LogWriter*>(writer)->log.append("end\n");
}

void discard(void* PR_NULLABLE context, uint32_t output, PrByteView bytes) {
    (void)context;
    (void)output;
    (void)bytes;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a writer writes a document's pages in order, between its beginning and its end") {
    LogWriter* writer = create<LogWriter>();
    writer->destroyFn = logDestroy;
    writer->beginFn = logBegin;
    writer->addPageFn = logAddPage;
    writer->endFn = logEnd;
    PrDrawWriterPage pages[2] = {{.extent = PrVec2{10, 20}}, {.extent = PrVec2{30, 40}}};
    PrDrawWriterDocumentDesc desc{.write = discard, .title = "Doc"};
    prDrawWriterWrite(writer, &desc, pages, 2);
    CHECK(writer->log == "begin Doc\npage 10 20\npage 30 40\nend\n");
    prDrawWriterDestroy(writer);
    CHECK(prDrawWriterOptionsDefault().rasterScale == 2);
}

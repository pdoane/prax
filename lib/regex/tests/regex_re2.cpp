// The harness of the re2 suite, which tools/suite/re2.py drives with the searches that RE2's tester recorded.
//
// A case's one field is its kind. A `pattern` case compiles its bytes as an RE2 pattern, which the cases after it
// search, and answers nothing. A `text` case answers the outcome of the pattern on its bytes, in one line: the status
// of compiling the pattern, and if it compiled, the groups of a match of the whole text and of a search of it, each as
// a list of the groups' starts and ends, with -1 for a group that took no part, or null where there is no match.

#include "pr/alloc.h"
#include "pr/regex.h"

#include "tools/harness/harness.h"

using namespace harness;
using namespace pr_impl;

namespace {

void writeGroups(PrTextBuffer* out, bool matched, const PrRegexGroup* groups, uint32_t count) {
    if (!matched) {
        prTextBufferAppend(out, "null");
        return;
    }
    prTextBufferAppendChar(out, '[');
    for (uint32_t i = 0; i < count; ++i) {
        if (i != 0)
            prTextBufferAppendChar(out, ',');
        if (groups[i].start == kPrRegexGroupNone) {
            prTextBufferAppend(out, "-1,-1");
            continue;
        }
        harnessWriteNumber(out, groups[i].start);
        prTextBufferAppendChar(out, ',');
        harnessWriteNumber(out, groups[i].end);
    }
    prTextBufferAppendChar(out, ']');
}

} // namespace

int main() {
    prCrashHandler();
    HarnessCase test = {};
    PrRegex* regex = nullptr;
    PrStatus status = PrStatus_Ok;
    PrTextBuffer out = {};
    PrRegexGroup* groups = nullptr;
    while (harnessReadCase(&test)) {
        if (test.fieldCount != 1)
            return 1;
        PrStringView payload = prTextBufferView(&test.input);
        if (test.fields[0] == "pattern") {
            prRegexRelease(regex);
            status = prRegexCreate(payload, nullptr, &regex);
            prMemoryFree(groups);
            groups = regex != nullptr ? allocArray<PrRegexGroup>(prRegexGroupCount(regex)) : nullptr;
            continue;
        }
        if (test.fields[0] != "text")
            return 1;
        prTextBufferClear(&out);
        prTextBufferAppend(&out, "{\"status\":");
        harnessWriteString(&out, prStatusName(status));
        if (regex != nullptr) {
            uint32_t count = prRegexGroupCount(regex);
            prTextBufferAppend(&out, ",\"full\":");
            writeGroups(&out, prRegexMatch(regex, payload, groups, count), groups, count);
            prTextBufferAppend(&out, ",\"partial\":");
            writeGroups(&out, prRegexSearch(regex, payload, groups, count), groups, count);
        }
        prTextBufferAppendChar(&out, '}');
        harnessWriteLine(prTextBufferView(&out));
    }
    prTextBufferReset(&out);
    prMemoryFree(groups);
    prRegexRelease(regex);
    harnessCaseReset(&test);
    return 0;
}

// The harness of the hyphen suite, which tools/suite/hyphen.py drives with libhyphen's tests.
//
// The build compiles each test's dictionary (tools/gen/gen_hyphen.py). A case's one field is its kind. A `test` case
// names the test whose dictionary the cases after it hyphenate by, and answers nothing. A `word` case answers, in one
// line, why the dictionary does not compile, if it does not, and if it does, the word in UTF-8 as libhyphen's example
// writes it: with `=` at each place that it breaks.

#include "pr/alloc.h"
#include "pr/text_hyphen.h"
#include "pr/utf8.h"

#include "text/tests/text_hyphen_fixtures.h"
#include "tools/harness/harness.h"

using namespace harness;
using namespace pr;
using namespace pr_impl;

namespace {

// Writes the `count` code points of `word` with a `=` at each of its breaks, as libhyphen's example writes them.
void writeWord(PrTextBuffer* out, const uint32_t* word, uint32_t count, const uint32_t* breaks, uint32_t breakCount) {
    uint32_t next = 0;
    for (uint32_t i = 0; i < count; ++i) {
        prTextBufferAppendCodePoint(out, word[i]);
        if (next < breakCount && breaks[next] == i + 1) {
            prTextBufferAppendChar(out, '=');
            ++next;
        }
    }
}

} // namespace

int main() {
    prCrashHandler();
    HarnessCase test = {};
    const TextHyphenSuiteRules* rules = nullptr;
    PrTextBuffer out = {};
    while (harnessReadCase(&test)) {
        if (test.fieldCount != 1)
            return 1;
        PrStringView payload = prTextBufferView(&test.input);
        if (test.fields[0] == "test") {
            rules = nullptr;
            for (uint32_t i = 0; i < kTextHyphenSuiteRuleCount; ++i) {
                if (kTextHyphenSuiteRules[i].test == payload)
                    rules = &kTextHyphenSuiteRules[i];
            }
            if (rules == nullptr)
                return 1;
            continue;
        }
        if (test.fields[0] != "word" || rules == nullptr)
            return 1;
        const PrTextHyphenator* hyphenator = rules->hyphenator;
        prTextBufferClear(&out);
        prTextBufferAppend(&out, "{\"error\":");
        harnessWriteString(&out, rules->error);
        if (hyphenator != nullptr) {
            uint32_t* word = allocArray<uint32_t>(payload.size + 1);
            uint32_t count = 0;
            for (size_t at = 0; at < payload.size;)
                at += prUtf8Decode(payload, at, &word[count++]);
            uint32_t* breaks = allocArray<uint32_t>(count + 1);
            uint32_t found = prTextHyphenatorFind(hyphenator, word, count, 0, 0, breaks);
            PrTextBuffer hyphenated = {};
            writeWord(&hyphenated, word, count, breaks, found);
            prTextBufferAppend(&out, ",\"hyphenated\":");
            harnessWriteString(&out, prTextBufferView(&hyphenated));
            prTextBufferReset(&hyphenated);
            prMemoryFree(breaks);
            prMemoryFree(word);
        }
        prTextBufferAppendChar(&out, '}');
        harnessWriteLine(prTextBufferView(&out));
    }
    prTextBufferReset(&out);
    harnessCaseReset(&test);
    return 0;
}

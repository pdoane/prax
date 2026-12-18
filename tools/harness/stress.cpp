#include "tools/harness/stress.h"

#include "pr/environment.h"
#include "pr/file.h"
#include "pr/float_convert.h"
#include "pr/integer.h"
#include "pr/raw_string.h"
#include "pr/sort.h"
#include "pr/string_ops.h"
#include "pr/time.h"

#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"

using namespace harness;

namespace harness {

namespace {

// The value of the environment variable `name`, or the empty string.
String variable(const char* name) {
    PrRawString value = prEnvironmentVariable(name);
    String text(prRawStringView(&value));
    prRawStringReset(&value);
    return text;
}

} // namespace

double stressMilliseconds() {
    String text = variable("PR_STRESS_MINUTES");
    double minutes = 0;
    if (!text.isEmpty())
        prF64ParsePrefix(text.view(), &minutes);
    return minutes * 60000;
}

StressSeeds::StressSeeds(uint64_t count) : count_(count) {
    String text = variable("PR_STRESS_SEED");
    uint64_t seed = 0;
    if (!text.isEmpty() && prU64Parse(text.view().data, text.view().size, &seed, 10)) {
        next_ = seed;
        count_ = seed + 1;
        only_ = true;
        return;
    }
    end_ = prClockNow(systemClock()) + stressMilliseconds();
}

bool StressSeeds::next(uint64_t* seed) {
    if (next_ >= count_ && (only_ || prClockNow(systemClock()) >= end_))
        return false;
    *seed = next_++;
    return true;
}

Array<String> stressFixtures(PrStringView directory) {
    Array<String> names;
    prFileDirectoryEachEntry(systemFiles(), directory, [](void* PR_NULLABLE context, const PrFileDirectoryEntry* entry) {
        static_cast<Array<String>*>(context)->push(String(entry->name));
    }, &names);
    sortItems(names.span(), [](const String& a, const String& b) { return prStringCompare(a.view(), b.view()) < 0; });
    Array<String> paths;
    for (const String& name : names)
        paths.push(format("{}/{}", directory, name));
    return paths;
}

} // namespace harness

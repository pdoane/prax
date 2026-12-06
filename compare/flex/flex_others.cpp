// The engines of the flex comparison beside lib/layout: Yoga, and Taffy where the build has Cargo.

#include "compare/flex/taffy_engine.h"
#include "compare/flex/yoga_engine.h"
#include "tools/bench/flex_bench/flex_others.h"

namespace flex_bench {

std::vector<std::unique_ptr<Engine>> otherEngines() {
    std::vector<std::unique_ptr<Engine>> engines;
    engines.push_back(makeYoga());
#if FLEX_COMPARE_TAFFY
    engines.push_back(makeTaffy());
#endif
    return engines;
}

} // namespace flex_bench

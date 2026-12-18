// What the stress tests share (./dev.sh stress, pr_module_stress): how long a run goes on, the seeds of a test that
// draws from them, and the fixtures that a test reads.

#pragma once

#include "pr/array.h"
#include "pr/base.h"
#include "pr/clock.h"
#include "pr/string.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

using namespace pr;

// The milliseconds that `./dev.sh stress --minutes` asks each case that runs for a time to go on for, which it sets as
// PR_STRESS_MINUTES, or zero.
double stressMilliseconds();

// The seeds of a case that draws from seeds, in order: the one that `./dev.sh stress --seed` names alone, which it sets
// as PR_STRESS_SEED, or else 0 to `count` - 1, and on past them for as long as stressMilliseconds asks.
class StressSeeds {
public:
    explicit StressSeeds(uint64_t count);

    // Writes the next seed to `*seed`, and returns false once there is none.
    bool next(uint64_t* seed);

private:
    uint64_t next_ = 0;
    uint64_t count_ = 0;
    PrClockTime end_{};
    bool only_ = false;
};

// The paths of the files in the directory at `directory`, in the order of their names.
Array<String> stressFixtures(PrStringView directory);

} // namespace harness

PR_ASSUME_NONNULL_END

// The engines of the vterm comparison beside lib/vterm: libvterm.

#include "compare/vterm/libvterm_engine.h"
#include "tools/bench/vterm_bench/vterm_others.h"

namespace vterm_bench {

std::vector<std::unique_ptr<Engine>> otherEngines() {
    std::vector<std::unique_ptr<Engine>> engines;
    engines.push_back(makeLibvterm());
    return engines;
}

} // namespace vterm_bench

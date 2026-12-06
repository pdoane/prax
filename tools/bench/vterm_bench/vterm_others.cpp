// The engines of Prax's vterm benchmark beside lib/vterm: none, since the benchmark measures lib/vterm alone. The
// comparison (compare/vterm) links its own, which writes the workloads to libvterm too.

#include "tools/bench/vterm_bench/vterm_others.h"

namespace vterm_bench {

std::vector<std::unique_ptr<Engine>> otherEngines() {
    return {};
}

} // namespace vterm_bench

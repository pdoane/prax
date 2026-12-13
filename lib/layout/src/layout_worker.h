// Layout workers, as the rest of the library sees them: which thread runs a job, so that a tree's reads can check that
// the tree is not a worker's while another thread reads it.

#pragma once

#include "pr/layout_worker.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns true on a thread while it runs a layout worker's job, which holds the job's tree.
bool layoutWorkerRunsJob();

} // namespace pr_impl

PR_ASSUME_NONNULL_END

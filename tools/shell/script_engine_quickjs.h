// The page host's engine on QuickJS (lib/html/quickjs).

#pragma once

#include "tools/shell/script_engine.h"

PR_ASSUME_NONNULL_BEGIN

namespace page_host {

// Creates an engine that asks `shell`.
std::unique_ptr<ScriptEngine> scriptEngineQuickJsCreate(ScriptShell* shell);

} // namespace page_host

PR_ASSUME_NONNULL_END

// The selector for lib/syntax's languages: it creates a registry of every language that the build includes. Only
// programs link it, because a library never creates a backend. A program that wants only some languages adds each one
// itself, such as prSyntaxTreeSitterJson (pr/syntax_treesitter_json.h), and so links only those languages' grammars.

#pragma once

#include "pr/base.h"
#include "pr/syntax.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a registry that holds every language that the build includes, or no language if the build includes none
// (PR_SYNTAX_TREESITTER). prSyntaxRegistryDestroy frees it.
PrSyntaxRegistry* prSyntaxRegistryCreateDefault(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

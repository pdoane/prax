// The XML serialization of nodes
//
// DOM-Parsing - https://w3c.github.io/DOM-Parsing/

#pragma once

#include "pr/base.h"
#include "pr/dom.h"
#include "pr/raw_string.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Writes to `out` the XML serialization of `node` (DOM-Parsing/#dfn-xml-serialization), which declares the namespaces
// of elements and attributes where the declarations in scope do not name them, and which the caller resets. Returns
// InvalidState, with the null string, if `requireWellFormed` and the node or one inside it cannot be written as
// well-formed XML, as a name that is not XML's or a comment that holds "--" cannot.
PrStatus prDomXmlSerialize(const PrDomNode* node, bool requireWellFormed, PrRawString* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

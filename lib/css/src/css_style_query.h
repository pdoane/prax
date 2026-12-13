// Style queries
//
// css-conditional-5 - https://drafts.csswg.org/css-conditional-5/
//
// A style query tests the computed values of an element's custom properties (css-conditional-5/#style-container): that
// a property has a value other than its initial one, that it equals a value that the query computes as the property
// would, or that numeric values compare in a range. An if() asks one of the element that it styles
// (css-values-5/#if-notation).

#pragma once

#include "pr/string_view.h"
#include "pr/text_buffer.h"

#include "css/src/css_registry.h"
#include "css/src/css_style.h"
#include "css/src/css_truth.h"
#include "css/src/css_value.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct CssParser;

// What reading a custom property of the element found.
enum {
    CssStyleRead_Value,             // the property's computed value
    CssStyleRead_Invalid,           // the guaranteed-invalid value

    // The property depends on what the query is for (css-values-5/#cyclic-substitution-contexts).
    CssStyleRead_Cycle,
};
typedef uint8_t CssStyleRead;

// What a style query reads of the element.
struct CssStyleQuerySource {
    // Appends the computed value of the custom property `name` of the element to `out`.
    CssStyleRead (*readFn)(void* PR_NULLABLE context, PrStringView name, PrTextBuffer* out);
    void* PR_NULLABLE context;

    // The parent's custom properties, which `inherit` and `unset` name, or null for the root.
    const CssCustomProperties* PR_NULLABLE parent;
    const CssRegistry* registry;
    CssParser* parser;
    CssStyleContext style;          // what a registered value or a range's operand computes in

    bool cycle;                     // set if a read found a cycle, which makes what the query is for invalid
    bool readParent;                // set if the query read `parent`
    CssFontUnits fontUnits;         // gains the font-relative units of each value that the query computed
};

// Returns the truth of the <style-query> whose node is the first value of `query` (css-conditional-5/#style-container).
// A feature of a property other than a custom property is unknown.
CssTruth cssStyleQueryEvaluate(CssValueRun query, CssStyleQuerySource* source);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

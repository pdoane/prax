// Container Queries
//
// css-conditional-5 - https://drafts.csswg.org/css-conditional-5/
//
// The conditions of @container rules (css-conditional-5/#container-rule), and their evaluation for an element against
// the query containers among its ancestors. A size query reads the content box that layout gives its container, which
// the caller provides: layout asks for the styles of a container's content once it knows that box (PrLayoutStyler).

#pragma once

#include "pr/raw_array.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"
#include "pr/vec.h"

#include "css/src/css_media.h"
#include "css/src/css_rule.h"
#include "css/src/css_style.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The absent index of an @container rule or of a node of its prelude.
constexpr uint32_t kCssContainerNone = UINT32_MAX;

// The axes of a query container that the size features of a condition read (css-conditional-5/#size-container): its
// physical axes, or its own inline and block axes, which its writing mode maps to physical ones.
enum {
    CssContainerAxisFlag_Width = 1 << 0,
    CssContainerAxisFlag_Height = 1 << 1,
    CssContainerAxisFlag_Inline = 1 << 2,
    CssContainerAxisFlag_Block = 1 << 3,
    CssContainerAxisFlag_All = CssContainerAxisFlag_Width | CssContainerAxisFlag_Height | CssContainerAxisFlag_Inline |
        CssContainerAxisFlag_Block,
};
typedef uint8_t CssContainerAxisFlags;

// One <container-condition> of an @container rule, which selects a query container of its own.
struct CssContainerClause {
    uint32_t rule;                  // the index of its @container rule among those of the rule set that files it
    PrStringView name;              // the <container-name>, in the text of the rule's prelude, or empty for none
    uint32_t query;                 // the index of the <container-query> in the rule's prelude, or kCssContainerNone
    CssContainerAxisFlags axes;     // the axes that its size features read, which its container must support

    // Its query holds what no query container supports, so that it selects no container and is unknown: an unknown
    // feature or function outside a style() query, or a query of a kind of container that the engine does not
    // establish, scroll-state() or anchored().
    bool unsupported;
};

// Appends the conditions of the @container rule `rule` to `out`, in order, each with `index` as its rule's index.
void cssContainerConditionsAppend(const CssRuleData* rule, uint32_t index, RawArray<CssContainerClause>* out);

// Returns the axes on which a computed style makes its element a query container for size queries
// (css-conditional-5/#container-type), which are none for an element that is no such container.
CssContainerAxisFlags cssContainerSizeAxes(const CssComputedStyle* style);

// One of the inclusive flat tree ancestors of an element that its container queries may select a query container from.
struct CssContainerAncestor {
    // The ancestor. Before the first, the element whose queries are evaluated, or the originating element of the
    // pseudo-element whose queries are evaluated, which is its own first ancestor
    // (css-conditional-5/#container-queries).
    const PrDomElement* element;
    bool self;                      // before the first, true if `element` is the first ancestor

    const CssComputedStyle* PR_NULLABLE style;   // the ancestor's computed style, or null if it has none

    // The size in px of the content box of the ancestor's principal box, in the physical axes of `sized`
    // (CssContainerAxisFlag_Width, CssContainerAxisFlag_Height): those in which layout gave the content of a size query
    // container its size (PrLayoutQueryState). A query of another axis is unknown.
    PrVec2 size;
    CssContainerAxisFlags sized;

    uint32_t cursor;                // the source's own position; 0 before the first
};

// Moves `at` to the ancestor after it, or to the first. Returns false past the last.
typedef bool (*CssContainerAncestorFn)(const void* PR_NULLABLE context, CssContainerAncestor* at);

// What gives the cascade the ancestors that an element's container queries may select from.
struct CssContainerSource {
    CssContainerAncestorFn nextFn;
    const void* PR_NULLABLE context;
};

// What a condition reads of its query container besides the container's size, which the cascade computes: its custom
// properties and its place among its siblings, against which "relative length units [...] and custom properties in
// container query conditions are evaluated" (css-conditional-5/#size-container), and the computed values that a style()
// query tests (css-conditional-5/#style-container).
struct CssContainerReader {
    // Evaluates the style() function at `index` of `prelude`, whose arguments are a <style-query>, against the computed
    // style of the query container `container`. The values that the query names compute in `style`, the container's own
    // context.
    CssTruth (*styleFn)(void* PR_NULLABLE context, CssValueRun prelude, uint32_t index,
        const CssComputedStyle* container, const CssStyleContext& style);

    // Appends `text` to `out` with its arbitrary substitution functions substituted against the query container
    // `container` (css-values-5/#substitute-arbitrary-substitution-function): its computed custom properties, and its
    // attributes. `parent` is the custom properties of the container's parent, null for the root, and the conditions of
    // an if() compute in `style`, the container's context. Returns false if the substitution is invalid.
    bool (*substituteFn)(void* PR_NULLABLE context, const CssContainerAncestor& container,
        const CssCustomProperties* PR_NULLABLE parent, const CssStyleContext& style, PrStringView text, PrTextBuffer* out);

    // Returns the sibling-index() or the sibling-count() of the query container `container`, by `function`, for a
    // condition from the tree whose root is `tree` (cssSiblingCount). The element whose condition it is then reads the
    // container's siblings.
    uint32_t (*countFn)(void* PR_NULLABLE context, const PrDomElement* container, const PrDomNode* PR_NULLABLE tree,
        PrCssKeyword function);

    CssParser* parser;              // what a substituted value is parsed with
    void* PR_NULLABLE context;
};

// What a style read of a query container's size (CssCascadeScratch::containerReads), from the element whose style read
// it, or the originating element of the pseudo-element whose style did. A condition that a cascade evaluated against
// the container that it selected reads its truth there: the condition is its index among the rule set's
// (CssRuleSet::containerConditions). A container-relative length reads the size of the container in one physical axis
// (`axis`), or whether layout gives the container a size there, which decides whether it is the length's container; its
// condition is kCssContainerNone. A read with no container records that the reader evaluated a condition or a length
// that no container's size decides, which a new container among its ancestors may.
struct CssContainerRead {
    const PrDomElement* reader;
    const PrDomElement* PR_NULLABLE container;
    uint32_t condition;
    CssTruth truth;
    CssContainerAxisFlags axis;     // CssContainerAxisFlag_Width or CssContainerAxisFlag_Height, for a length
};

// What a condition is evaluated against besides its query container.
struct CssContainerContext {
    // The ancestors of the element, whose first is set as CssContainerAncestor describes before the first. A null
    // source has no ancestors, so every query is unknown.
    const CssContainerSource* PR_NULLABLE source;
    CssContainerAncestor first;
    CssFontBases root;               // the root element's font, which root-relative lengths in a query resolve against
    CssViewport viewport;            // the viewport, which viewport-relative lengths resolve against
    bool* PR_NULLABLE readsViewport; // set if a length in a query resolved against the viewport
    const CssContainerReader* reader;

    // The root of the tree of the style sheet whose @container rule is evaluated, or null for the document's, which its
    // tree-counting functions count in.
    const PrDomNode* PR_NULLABLE tree;

    // Where the container-relative lengths in a query record, as reads by `first`'s element, what they read of the
    // query containers of the container that the query selected (cssContainerLengthSelect). Null records nothing.
    RawArray<CssContainerRead>* PR_NULLABLE reads;
};

// Evaluates `condition`, of the @container rule whose prelude is `prelude`: selects the nearest ancestor that is an
// eligible query container for it, and evaluates its <container-query> against that container
// (css-conditional-5/#container-rule). The condition is unknown if no ancestor is eligible. Lengths in a size query
// that are relative to a font resolve against the container's computed values. Writes the selected container to
// `selected` if it is not null, with a null element if none was eligible.
CssTruth cssContainerConditionEvaluate(const CssContainerClause& condition, CssValueRun prelude,
    const CssContainerContext& context, CssContainerAncestor* PR_NULLABLE selected);

// Evaluates the <container-query> of `condition` against `container`, an eligible query container for it, as
// cssContainerConditionEvaluate does once it has selected that container.
CssTruth cssContainerQueryEvaluate(const CssContainerClause& condition, CssValueRun prelude,
    const CssContainerAncestor& container, const CssContainerContext& context);

// Selects the query container of the container-relative lengths of the element whose ancestors `source` gives, from
// `first` as CssContainerAncestor describes it, in the physical axis `axis` (css-conditional-5/#container-lengths): the
// nearest ancestor that is a query container for size queries in that axis and whose content layout gave a size there.
// Sets `*px` to that size and returns true, or returns false if there is none. Appends to `reads`, if it is not null, a
// read by `reader` of each query container in that axis up to the selected one, whose size, or whether it has one,
// decides the length, or a read of no container if no ancestor is a query container in that axis.
bool cssContainerLengthSelect(const CssContainerSource& source, const CssContainerAncestor& first,
    CssContainerAxisFlags axis, const PrDomElement* reader, RawArray<CssContainerRead>* PR_NULLABLE reads, double* px);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

// Random values
//
// css-values-5 - https://drafts.csswg.org/css-values-5/#randomness
//
// A random function, random() or random-item(), takes a random base value in [0, 1) that its <random-key> decides. A
// key of `fixed` gives the base itself. Any other key gives a random cache name, made of the key's <dashed-ident>, its
// <random-ua-ident>, the element if the key is element-scoped, and the document. The same name always gives the same
// base, and distinct names give unrelated bases (css-values-5/#random-caching). The base is known once the element is,
// so a value's random functions resolve to `fixed` keys by its computed value, and its children inherit the result.

#pragma once

#include "pr/string_view.h"

#include "css/src/css_value.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// What names the random functions of a value: the element and document that the value is computed for, and the property
// whose value it is, which a key that is property-scoped or property-index-scoped names
// (css-values-5/#random-simplify).
struct CssRandomScope {
    const void* PR_NULLABLE element;    // the element, or the originating element of `pseudo`
    uint32_t pseudo;                    // the pseudo-element styled, or 0 for the element
    const void* PR_NULLABLE document;
    PrStringView property;              // the property's name
    PrStringView prefix;                // "ua-", or "ua-early-" for a function evaluated during substitution

    // Counts the random functions of the property's value so far, which property-index-scoped numbers from 1. A value
    // that is read in pieces, or substituted in several places, counts on across them.
    uint32_t* PR_NULLABLE index;

    // Set if a random function took its base from the element, which no other element's style may then share.
    bool* PR_NULLABLE readsElement;
};

// Returns true if `value` is part of a <random-key> (css-values-5/#typedef-random-key): one of its keywords, or an
// ident.
bool cssIsRandomKeyPart(const CssValueNode* value);

// Returns true if the idents among the parts `key` of a <random-key> are at most one <dashed-ident> and at most one
// <random-ua-ident>, which starts with `ua-` (css-values-5/#typedef-random-key).
bool cssIsRandomKey(CssValueRun key);

// Returns the random base value, in [0, 1), of the random cache name of `scope` made of the <dashed-ident> `dashed` and
// the <random-ua-ident> `named`, each empty if the key has none, and the element if `element` is set.
double cssRandomBase(const CssRandomScope& scope, PrStringView dashed, PrStringView named, bool element);

// Returns the random base value of the <random-key> whose parts are `key`, all of the run (cssIsRandomKeyPart), in
// `scope`. A key that is property-scoped or property-index-scoped names the scope's property, the latter with the next
// index of `scope.index`, counted whether the key names it or not.
double cssRandomKeyBase(CssValueRun key, const CssRandomScope& scope);

// Returns the random base value that a `fixed` key gives (css-values-5/#valdef-random-fixed), from `number`, the value
// after `fixed`: a number, or a math function whose tree is a number, clamped to [0, 1). Returns NaN if it is neither.
double cssRandomFixedBase(const CssValueNode* number);

// Returns true if `run` holds a random function whose key is not `fixed`, which takes its base value when the value is
// computed for an element (cssResolveRandom).
bool cssHoldsRandom(CssValueRun run);

// Appends `run` to `out`, with the <random-key> of each random() that is not `fixed` replaced by `fixed` and the random
// base value that the key gives in `scope`, so that the function computes as any other math function does.
void cssResolveRandom(CssValuePool* out, CssValueRun run, const CssRandomScope& scope);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

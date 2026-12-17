// Shadow parts
//
// css-shadow-1 - https://drafts.csswg.org/css-shadow-1/#exposing
//
// An element of a shadow tree is exposed to the rules of the tree around the tree's host by its part attribute, and a
// host forwards the parts of its own shadow tree to the tree around it by its exportparts attribute. Each shadow root
// has a part element map from part names to the elements exposed under them, which the spec defines over the whole
// tree. Styling reads it from the other side: for one element, the names that each shadow root around it holds the
// element under. They follow from the element's part attribute and the exportparts attributes of the hosts above it, so
// they are found from the element up, with no map to build or keep current. A change to either attribute changes the
// names at once.

#pragma once

#include "pr/ascii.h"
#include "pr/dom.h"
#include "pr/raw_array.h"
#include "pr/string_view.h"

#include "dom/src/dom_node.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// One mapping of an exportparts attribute (css-shadow-1/#parsing-mapping): the name of a part of the host's shadow
// tree, and the name under which the host's tree exposes it.
struct CssPartMapping {
    PrStringView inner;
    PrStringView outer;
};

// Parses `text` with the rules for parsing a part mapping (css-shadow-1/#parsing-mapping). Returns false for an error.
bool cssParsePartMapping(PrStringView text, CssPartMapping* out);

// Calls `visit` with each mapping of `value`, parsed with the rules for parsing a list of part mappings
// (css-shadow-1/#parsing-mapping-list), in order. A mapping that is not valid is skipped.
template <typename Visit>
void cssEachPartMapping(PrStringView value, Visit visit) {
    size_t start = 0;
    for (size_t i = 0; i <= value.size; ++i) {
        if (i != value.size && value.data[i] != ',')
            continue;
        CssPartMapping mapping;
        if (cssParsePartMapping(PrStringView{value.data + start, i - start}, &mapping))
            visit(mapping);
        start = i + 1;
    }
}

// Returns the shadow root whose part element map can hold `element`: the root of its tree, if that is a shadow root
// other than a use element's, whose instances are styled as part of the use element's tree.
const PrDomShadowRoot* PR_NULLABLE cssPartShadowRoot(const PrDomElement* element);

// Calls visit(host, first, count) for each shadow root whose part element map holds `element`, from the root of the
// element's own tree outward, with the root's host and the names under which the map holds the element: the `count`
// names of `scratch` from `first`. They are the tokens of the element's part attribute in its own tree's map, and in
// the map of the tree around a host, the outer names of the host's exportparts mappings whose inner names are among the
// names in the host's shadow tree. A tree whose map holds the element under no name ends the walk, as does a host in a
// tree that is not a shadow tree. The names of every root stay in `scratch` after the walk. They are views of the
// attributes' values, valid while the attributes are unchanged.
template <typename Visit>
void cssEachPartScope(const PrDomElement* element, RawArray<PrStringView>* scratch, Visit visit) {
    scratch->clear();
    // An element without part names is held in no map, which most elements find before walking to their root.
    PrStringView tokens = domAttributeValue(element, "part");
    if (tokens.size == 0)
        return;
    const PrDomShadowRoot* shadow = cssPartShadowRoot(element);
    if (shadow == nullptr)
        return;
    auto holds = [&](uint32_t start, uint32_t end, PrStringView name) {
        for (uint32_t i = start; i < end; ++i) {
            if (scratch->data[i] == name)
                return true;
        }
        return false;
    };
    size_t at = 0;
    while (at < tokens.size) {
        while (at < tokens.size && prAsciiIsSpace(tokens.data[at]))
            ++at;
        size_t start = at;
        while (at < tokens.size && !prAsciiIsSpace(tokens.data[at]))
            ++at;
        PrStringView token{tokens.data + start, at - start};
        if (token.size != 0 && !holds(0, scratch->count, token))
            scratch->push(token);
    }
    uint32_t first = 0;
    while (scratch->count != first) {
        const PrDomElement* host = shadow->host;
        uint32_t end = scratch->count;
        visit(host, first, end - first);
        shadow = cssPartShadowRoot(host);
        if (shadow == nullptr)
            return;
        cssEachPartMapping(domAttributeValue(host, "exportparts"), [&](const CssPartMapping& mapping) {
            if (holds(first, end, mapping.inner) && !holds(end, scratch->count, mapping.outer))
                scratch->push(mapping.outer);
        });
        first = end;
    }
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END

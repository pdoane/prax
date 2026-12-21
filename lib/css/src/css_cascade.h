// The Cascade
//
// css-cascade-5 - https://drafts.csswg.org/css-cascade-5/
// css-cascade-6 - https://drafts.csswg.org/css-cascade-6/
//
// A rule set holds the style rules of a document's sheets. Each complex selector is an entry, filed under the most
// selective feature of its subject compound: an ID, a class, or a type. An element is matched against the entries filed
// under its own features and the entries filed under none. The declarations of the entries that it matches are ordered
// by origin, importance, layer, specificity and order of appearance (css-cascade-5/#cascade-sort), and the last
// declaration of each property wins.

#pragma once

#include "pr/css_presentation.h"
#include "pr/dom.h"
#include "pr/hash_index.h"
#include "pr/raw_array.h"
#include "pr/string_view.h"

#include "css/src/css_container.h"
#include "css/src/css_counter.h"
#include "css/src/css_keyframes.h"
#include "css/src/css_media.h"
#include "css/src/css_palette.h"
#include "css/src/css_registry.h"
#include "css/src/css_rule.h"
#include "css/src/css_selector_match.h"
#include "css/src/css_style.h"
#include "dom/src/dom_element_state.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct CssParser;
struct CssStyleSheet;

// The layer of a declaration outside every layer. For normal declarations, it wins over every layer
// (css-cascade-5/#layer-ordering).
constexpr uint16_t kCssUnlayered = 0xffff;

// The number of ancestor features that an entry keeps. An element's ancestors must carry all of them for the element to
// match.
constexpr uint32_t kCssAncestorHashes = 4;

// The number of types that an entry keeps of which an element's ancestors must carry one, as for the ancestor compound
// of `:is(ol, ul) li`.
constexpr uint32_t kCssAncestorAlternatives = 6;

// The index of no @scope rule (CssRuleEntry::scope).
constexpr uint32_t kCssScopeNone = UINT32_MAX;

// The index of no matcher (CssRuleSet::lists).
constexpr uint32_t kCssMatcherNone = UINT32_MAX;

// One complex selector of a style rule, and the declarations it applies.
struct CssRuleEntry {
    const PrCssSelectors* selectors;
    const CssDeclarationBlock* block;
    uint32_t complex;               // index of the complex selector among the selectors' records
    uint32_t matcher;               // index of the selectors among the rule set's lists
    CssSpecificity specificity;
    uint32_t order;                 // order of appearance across the rule set
    uint16_t layer;
    CssOrigin origin;
    bool attributes;                // the declarations read attributes through attr() (css-values-5/#attr-notation)

    // True if the entry is filed under several features, more than one of which an element may carry. Matching visits
    // it once (CssCascadeScratch::visited).
    bool alternatives;
    CssPseudo pseudo;               // what the selector styles
    CssAppearance appearance;       // the used appearance that the entry applies under, or None for every element
    const CssSheetData* sheet;      // the sheet that holds the rule, whose URL its url()s resolve against

    // The root of the tree whose sheet holds the rule: the document, or a shadow root. A selector matches the elements
    // of that tree (css-shadow-1/#selectors-data-model), the tree's host through :host, and the elements assigned to
    // the tree's slots through ::slotted(). Null for a rule of the user agent's, which matches in every tree.
    const PrDomNode* PR_NULLABLE tree;
    uint32_t depth;                 // the number of shadow roots around the tree, which orders encapsulation contexts

    // The innermost @scope rule around the rule (CssRuleSet::scopes), or kCssScopeNone. The entry's subject must be in
    // a scope of that rule, whose root is the selector's :scope (css-cascade-6/#scoped-rules).
    uint32_t scope;

    // The innermost @container rule around the rule (CssRuleSet::containers), or kCssContainerNone. The entry applies
    // to an element only where that rule's conditions hold, and those of each rule around it
    // (css-conditional-5/#container-rule).
    uint32_t container;

    // The entry's place in the cascade before its order: its origin, its encapsulation context, its layer and its
    // specificity, compared as one number.
    uint64_t rank;

    // Features of the compounds that the subject reaches through descendant and child combinators alone, and of those
    // that the sole selectors of their :is() and :where() reach in turn, as an `&` of a parent with one selector is,
    // and of the roots of its scopes and their ancestors where those combinators reach an implied :scope, and 0 past
    // the last. A feature is an id, a class, an attribute name or a type. The element's ancestors must carry these
    // features. If no ancestor carries one of them, the element fails to match without a walk of its ancestors. This is
    // an ancestor filter.
    uint32_t ancestors[kCssAncestorHashes];

    // The features of an ancestor compound that requires one of several, as `:is(ol, ul) li` does, and 0 past the last.
    // The element's ancestors must carry at least one of them.
    uint32_t anyAncestor[kCssAncestorAlternatives];
};

// An @scope rule of a rule set, which gives the scopes that its scoped style rules match in
// (css-cascade-6/#scope-limits).
struct CssFiledScope {
    // The matchers (CssRuleSet::lists) of the selectors of the <scope-start> and of the <scope-end>, and their run of
    // the matcher's list, or kCssMatcherNone for a part that is not written.
    uint32_t startMatcher;
    CssSelectorList start;
    uint32_t endMatcher;
    CssSelectorList end;

    // The owner node of the sheet that holds the rule, whose parent is the root if no <scope-start> is written, and the
    // tree of the sheet, whose host or document is the root if that parent is not an element.
    const PrDomNode* PR_NULLABLE owner;
    const PrDomNode* PR_NULLABLE tree;

    // The @scope rule whose block holds this one, with no other between them, or kCssScopeNone. The roots are in its
    // scopes, whose roots are the <scope-start>'s :scope (css-cascade-6/#scope-scope).
    uint32_t outer;
};

// The entries filed under one feature.
struct CssRuleBucket {
    uint32_t hash;                  // hash of the feature's kind and its lowercased name
    RawArray<uint32_t> entries;
};

// The namespaces whose elements a rule index files entries for apart from the universal entries: no namespace, HTML,
// MathML and SVG.
constexpr uint32_t kCssRuleNamespaces = PrDomNamespace_Svg + 1;

// The entries that style one kind of target, filed for matching against an element: the element itself, or one of its
// pseudo-elements.
struct CssRuleIndex {
    RawArray<CssRuleBucket> buckets;
    HashIndex index;
    RawArray<uint32_t> universal;      // the entries filed under no feature

    // By DomNamespaceId: the entries whose subject requires no feature but its namespace, as the selectors of a sheet
    // with a default namespace do. Only the elements of that namespace test them.
    RawArray<uint32_t> spaces[kCssRuleNamespaces];
};

// Returns true if the index files no entry.
inline bool cssRuleIndexIsEmpty(const CssRuleIndex& filed) {
    for (const RawArray<uint32_t>& space : filed.spaces) {
        if (space.count != 0)
            return false;
    }
    return filed.universal.count == 0 && filed.buckets.count == 0;
}

// The kinds of feature that a selector reads from an element. Entries are filed by these features, and a change to one
// of them invalidates styles.
enum {
    CssFeature_Id = 1,
    CssFeature_Class = 2,
    CssFeature_Type = 3,
    CssFeature_Attribute = 4,       // the presence or value of an attribute, by the attribute's name
    CssFeature_PseudoClass = 5,     // a state that is not decided by attributes, by the pseudo-class's name
    CssFeature_State = 6,           // any of the states that attributes decide, under the empty name
    CssFeature_Part = 7,            // a name of ::part(), under which only the entries of ::part() are filed
};
typedef uint8_t CssFeature;

// Returns the hash that a feature of `kind` named `name` is filed and invalidated under, computed from the ASCII
// lowercase form of the name. Never returns 0.
uint32_t cssFeatureHash(CssFeature kind, PrStringView name);

// An element whose :has() argument reads a feature. A change to the feature on the element's descendants or later
// siblings can make the :has() match or stop matching. The anchor records the feature that the element carries, and
// what a change to whether it matches restyles.
struct CssHasAnchor {
    uint32_t feature;               // the feature of the compound that holds the :has(), or 0 for any element
    bool self;
    bool laterSiblings;
    bool siblings;
    bool subtree;
    uint32_t descendant;            // a feature of the descendants restyled, like those in CssInvalidation::descendants
    bool previous;                  // true if the argument reaches later siblings, so earlier siblings can be anchors
};

// A set of :has() anchors, each once, indexed by the feature of the compound that holds each. An element finds the
// anchors that it can be by its own features, so that the cost of finding them grows with the element's features, not
// with the number of anchors.
struct CssHasAnchors {
    RawArray<CssHasAnchor> anchors;
    RawArray<uint32_t> nextOfFeature;  // by index: the next anchor with the same feature, or kHashMissing
    HashIndex byFeature;               // the first anchor of each feature, by the feature
    RawArray<uint32_t> anyElement;     // the anchors without a feature, which any element can be
    RawArray<uint32_t> previous;       // the anchors whose arguments reach later siblings (CssHasAnchor::previous)
};

// Adds `anchor` to the set, unless the set holds it.
void cssHasAnchorsAdd(CssHasAnchors* set, const CssHasAnchor& anchor);

// Frees the set's storage and leaves it empty.
void cssHasAnchorsReset(CssHasAnchors* set);

// Calls `visit` with each anchor of the set that an element carrying the features `features` (cssFeatureHash) can be.
// For an element that is an earlier sibling of the change, which only an anchor whose argument reaches later siblings
// reads, `sibling` is true.
template <typename Visit>
void cssHasAnchorsEach(const CssHasAnchors& set, const uint32_t* features, uint32_t count, bool sibling, Visit visit) {
    auto carried = [&](uint32_t feature) {
        for (uint32_t i = 0; i < count; ++i) {
            if (features[i] == feature)
                return true;
        }
        return false;
    };
    if (sibling) {
        for (uint32_t i = 0; i < set.previous.count; ++i) {
            const CssHasAnchor& anchor = set.anchors.data[set.previous.data[i]];
            if (anchor.feature == 0 || carried(anchor.feature))
                visit(anchor);
        }
        return;
    }
    for (uint32_t i = 0; i < set.anyElement.count; ++i)
        visit(set.anchors.data[set.anyElement.data[i]]);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t first = set.byFeature.find(features[i], [&](uint32_t at) {
            return set.anchors.data[at].feature == features[i];
        });
        for (uint32_t at = first; at != kHashMissing; at = set.nextOfFeature.data[at])
            visit(set.anchors.data[at]);
    }
}

// What a change to one feature of an element can restyle, as an invalidation set. It covers the element itself, its
// siblings with their subtrees, and its descendants: either every descendant, or those that carry one of `descendants`.
// It also covers the anchors among the element's ancestors and earlier siblings whose :has() arguments read the
// feature. A state's invalidations are filed by the feature of the compound that reads the state, so that a change of
// state restyles what it reaches only from an element that carries that feature. The invalidations of one state form a
// chain.
struct CssInvalidation {
    uint32_t hash;                  // hash of the feature (cssFeatureHash)
    uint32_t qualifier;             // a feature that the changed element must carry, or 0 for any element
    uint32_t next;                  // the next invalidation of the same feature, or kHashMissing
    bool self;
    bool laterSiblings;             // the siblings after the element
    bool siblings;                  // every sibling, before and after the element
    bool subtree;                   // every descendant, in place of `descendants`
    RawArray<uint32_t> descendants; // the features of the descendants restyled, each a cssFeatureHash
    CssHasAnchors anchors;
};

// What the selectors of a rule set read beyond the features that invalidations are filed under.
struct CssRuleReads {
    bool structure;                 // structural pseudo-classes: a child added or removed can restyle its siblings
    bool states;                    // pseudo-classes of states that attributes decide: any attribute can be read
    bool global;                    // a combinator across the tree: a change can restyle any element
    bool direction;                 // :dir(): text under an element whose direction is auto can restyle it
    bool attributes;                // an attr() whose name another function gives: any attribute can restyle

    // An attr() that substitutes its attribute's value: an element's attribute whose value holds an attr() can make any
    // other attribute restyle it (cssElementNestsAttr).
    bool nestedAttributes;
};

// An @container rule whose style rules a rule set files (css-conditional-5/#container-rule): its conditions, of which
// one must hold, and the @container rule around it, whose conditions must hold too.
struct CssFiledContainer {
    const CssRuleData* rule;
    const PrDomNode* PR_NULLABLE tree; // the root of its style sheet's tree, or null for the document's
    uint32_t outer;                    // the index of the @container rule around it, or kCssContainerNone
    uint32_t first;                    // the index of its first condition among CssRuleSet::containerConditions
    uint32_t count;                    // the number of its conditions
};

// The keyframes of the @keyframes rule that animations name (css-animations-1/#keyframes).
struct CssNamedKeyframes {
    PrRawString name;
    CssKeyframes* keyframes;        // compiled from the rule, holding a reference
};

// A @counter-style rule, and the root of the shadow tree whose sheet holds it, or null for the document's tree.
struct CssFiledCounterStyle {
    const CssRuleData* rule;
    const PrDomNode* PR_NULLABLE tree;
};

// The counter styles that the @counter-style rules of a shadow tree define, which the entry owns.
struct CssTreeCounterStyles {
    const PrDomNode* tree;
    CssCounterStyles* styles;
};

// A family that the @font-face rules of a shadow tree name (css-shadow-1/#shadow-names), with its ASCII letters
// lowercased, as families match.
struct CssTreeFamily {
    const PrDomNode* tree;
    PrRawString family;
};

// A media query list that the build of a rule set evaluated, and its result.
struct CssMediaAnswer {
    const CssMediaQueries* list;    // the list, in a sheet that the build filed
    bool matched;
};

// An entry whose subject compound holds ::part() (css-shadow-1/#part), which styles an element of a shadow tree, or one
// of its pseudo-elements, through the host that originates the ::part().
struct CssPartEntry {
    uint32_t entry;                 // the index of the entry
    CssPartSelector part;           // the roles of the subject compound's selectors
    bool generates;                 // the declarations set content, for a ::before or an ::after
};

// A shadow root whose part element map holds the element being matched (cssEachPartScope): its host, the root of the
// tree whose rules match the host as any of its elements (treeOf), and the names under which the map holds the element,
// a run of the scratch's part names.
struct CssPartScope {
    const PrDomElement* host;
    const PrDomNode* tree;
    uint32_t first;
    uint32_t count;
};

// The style rules of a document's sheets, filed for matching. A selector of a pseudo-element is filed by the features
// of its originating element, which matching tests, and its features restyle the originating element.
struct CssRuleSet {
    RawArray<CssRuleEntry> entries;
    CssRuleIndex filed[CssPseudo_Count];           // the entries of each target, by the originating element's features

    // The entries of ::before and ::after whose declarations set content, also in `filed`. A pseudo-element that
    // matches none of them generates no box, which most elements' pseudo-elements find without matching every entry.
    CssRuleIndex generating;

    // The entries whose subject ends in ::slotted(), which match an element through the slots it is assigned to, apart
    // from `filed`.
    RawArray<uint32_t> slotted;

    // The entries whose subject compound holds ::part(), which match an element through the hosts that originate it,
    // apart from `filed`. `partIndex` files them, by their index in `parts`, under the first name of their ::part(),
    // which a part must be held under (CssFeature_Part). Only its buckets are used.
    RawArray<CssPartEntry> parts;
    CssRuleIndex partIndex;
    uint32_t partPseudos;                             // what the parts style, one bit each by CssPseudo
    uint32_t partGenerating;                          // the ::before and ::after whose parts set content, by CssPseudo
    RawArray<const PrCssSelectors* PR_NONNULL> lists; // the selectors of each style rule and @scope rule, each list
                                                      // with its own matcher
    RawArray<CssFiledScope> scopes;                   // the @scope rules, in order of appearance

    // `:where(:scope)`, the selector of declarations directly in an @scope rule (css-cascade-6/#scoped-declarations),
    // created on first use, and its matcher.
    PrCssSelectors* PR_NULLABLE scopeRoot;
    uint32_t scopeRootMatcher;
    const PrDomDocument* PR_NULLABLE document;        // the document whose elements the set matches
    uint32_t generation;                              // incremented by each build; the matchers of a scratch follow it
    RawArray<PrRawString> layers;                     // the name of each layer, in layer order
    RawArray<CssNamedKeyframes> keyframes;            // of the last @keyframes rule of each name

    // The @counter-style rules, in cascade order, and the counter styles that they define: those of the document's
    // tree, and of each shadow tree whose sheets define any (cssRuleSetCounterStyles).
    RawArray<CssFiledCounterStyle> counterStyleRules;
    CssCounterStyles counterStyles;
    RawArray<CssTreeCounterStyles> treeCounterStyles;

    // The families that the @font-face rules of each shadow tree name, outside conditional group rules, indexed by
    // their trees and families. A reference from the tree, or from a tree in it, to a family of the tree finds the
    // tree's faces of the family.
    RawArray<CssTreeFamily> treeFamilies;
    HashIndex treeFamilyIndex;

    // The document's registered custom properties: those of its @property rules, in the order of its sheets, under
    // those of CSS.registerProperty (css-properties-values-api-1/#determining-registration). Registrations are global,
    // so the rules of every tree's sheets register alike (css-properties-values-api-1/#shadow-dom).
    RawArray<const CssRuleData* PR_NONNULL> propertyRules;
    CssRegistry registry;

    // The @font-palette-values rules, in cascade order, and the palettes that they define.
    RawArray<const CssRuleData* PR_NONNULL> paletteRules;
    CssFontPalettes palettes;
    RawArray<CssInvalidation> invalidations;
    HashIndex invalidationIndex;    // `invalidations` by feature
    CssHasAnchors anchors;          // every :has() anchor, which a child added or removed below it can change
    RawArray<CssMediaAnswer> media; // the media query lists that decided what the build filed

    // The environment that the build evaluated media queries in, which the media() tests of an if() read, or null for
    // none.
    const CssMediaEnvironment* PR_NULLABLE environment;
    RawArray<CssFiledContainer> containers;           // the @container rules, in order of appearance
    RawArray<CssContainerClause> containerConditions; // their conditions, each rule's in a run (CssFiledContainer)
    CssRuleReads reads;

    // True if the document had a shadow tree when the set was built, so that matching tests each entry's tree. A
    // document's first shadow root builds the set again.
    bool shadows;
};

// Returns true if a declaration of the block reads attributes through attr() (css-values-5/#attr-notation).
bool cssBlockReadsAttributes(const CssDeclarationBlock* block);

// Returns true if an attribute of `element` that attr() can read holds an attr(), through which a substitution of the
// attribute's value reads other attributes of the element (CssRuleReads::nestedAttributes).
bool cssElementNestsAttr(const PrDomElement* element);

// Returns the keyframes of the @keyframes rule that `name` names, as a reference from the shadow tree whose root is
// `tree`, or null for the document's tree: the rule of the tree, or else of its host's tree, out to the document's
// (css-shadow-1/#shadow-names). Returns null if none does.
CssKeyframes* PR_NULLABLE cssRuleSetKeyframes(const CssRuleSet* set, PrStringView name, const PrDomNode* PR_NULLABLE tree);

// Returns the counter styles whose names a reference from the shadow tree whose root is `tree`, or null for the
// document's tree, finds (css-shadow-1/#shadow-names): those of the nearest tree out from it whose sheets define any.
const CssCounterStyles* cssRuleSetCounterStyles(const CssRuleSet* set, const PrDomNode* PR_NULLABLE tree);

// Makes each family of the computed font-family whose values are those of the pool from `start` on, declared in the
// shadow tree whose root is `tree`, a TreeScoped value of the tree that defines it, if that is a shadow tree: the tree
// of the declaration, or the nearest tree out from it whose @font-face rules define the family
// (css-shadow-1/#shadow-names). The document's faces and the platform's the font set matches by their names. The font
// set knows that tree's faces by a name of the tree (cssAppendTreeFamilyScope). Returns the number of values that it
// adds.
uint32_t cssScopeFamilies(CssValuePool* pool, uint32_t start, const CssRuleSet* set, const PrDomNode* tree);

// Returns the root of the shadow tree of the host of the shadow tree whose root is `tree`, or null if the host is in
// the document's tree.
const PrDomNode* PR_NULLABLE cssHostTree(const PrDomNode* tree);

// Returns what a change to the feature that hashes to `hash` invalidates: the first invalidation of its chain
// (CssInvalidation::next). Returns null if no selector reads the feature.
const CssInvalidation* PR_NULLABLE cssRuleSetInvalidation(const CssRuleSet* set, uint32_t hash);

// Appends to `out` the features of the elements that `rule` can style: the most selective feature of the subject of
// each complex selector of its style rules, as they match, in the rule itself or in the conditional, layer, @scope and
// style rules that it holds. Returns false if any element can be styled: for a subject with no feature, or a rule that
// is not of those kinds.
bool cssRuleSubjectFeatures(const CssRuleData* rule, RawArray<uint32_t>* out);

// A user agent's sheet (PrCssUserAgentSheet), parsed: the document's conditions that it applies under, and the used
// appearance of the elements that it styles, or None for every element. A sheet for one appearance declares neither
// `appearance` nor a custom property, because the cascade decides the used appearance before it applies the sheet's
// declarations.
struct CssParsedUserAgentSheet {
    const CssSheetData* data;     // parsed once for the process, and shared by every presentation
    PrCssSheetConditions conditions;
    CssAppearance appearance;
};

// Files the style rules of the user agent's sheets that apply under the document's `conditions` for `document`, in
// order, with their media conditions evaluated against `media`. The rule set is the base that the document's rule set
// builds on (cssRuleSetBuild).
void cssRuleSetBuildUserAgent(CssRuleSet* set, const PrDomDocument* document,
    const CssParsedUserAgentSheet* PR_NULLABLE userAgent, uint32_t userAgentCount,
    PrCssSheetConditions conditions, const CssMediaEnvironment* PR_NULLABLE media);

// The sheets of one tree of a document: the document's own, or a shadow root's
// (cssom-1/#documentorshadowroot-document-or-shadow-root-css-style-sheets).
struct CssTreeSheets {
    const PrDomNode* tree;          // the document or the shadow root
    uint32_t depth;                 // the number of shadow roots around the tree, which is 0 for the document
    const PrCssStyleSheet* const PR_NONNULL* PR_NULLABLE sheets;
    uint32_t count;

    // The tree's adopted sheets, which follow its own.
    const PrCssStyleSheet* const PR_NONNULL* PR_NULLABLE adopted;
    uint32_t adoptedCount;
};

// Files the style rules of each tree's sheets in order, after those of `base`, with their conditions evaluated against
// `media`. Each entry names the tree whose sheet holds its rule (CssRuleEntry::tree). The set starts as a copy of
// `base`, which costs less than filing the user agent's sheets again.
void cssRuleSetBuild(CssRuleSet* set, const CssRuleSet* base, const CssTreeSheets* PR_NULLABLE trees,
    uint32_t treeCount, const CssMediaEnvironment* PR_NULLABLE media);

// Returns true if a media query list that decided what the rule set filed gives a different result in `media`. If so,
// the set is out of date even for the same sheets.
bool cssRuleSetMediaChanged(const CssRuleSet* set, const CssMediaEnvironment* media);

// Frees what the rule set holds.
void cssRuleSetReset(CssRuleSet* set);

// A declaration that applies to an element, and the block that holds it.
struct CssCascaded {
    const CssDeclaration* declaration;
    const CssDeclarationBlock* block;
    PrCssProperty longhand;                // the longhand declared; stays flow-relative in its physical counterpart's
                                           // slot
    CssOrigin origin;                      // the origin of the declaration; an inline style's is the author's
    uint32_t order;                        // position in the order that the element's declarations apply; the later
                                           // wins
    const CssSheetData* PR_NULLABLE sheet; // the sheet of the rule that declares it, or null for no rule

    // The root of the tree whose sheet holds the rule that declares it (CssRuleEntry::tree), or null for a declaration
    // of the user agent's or of the element's own, such as its style attribute.
    const PrDomNode* PR_NULLABLE tree;
};

// An element's presentational hints, in the order that they apply: those that another element gives it
// (cssSharedHints), then those of its own attributes (cssHints).
struct CssHintBlocks {
    const CssDeclarationBlock* PR_NULLABLE shared;
    const CssDeclarationBlock* PR_NULLABLE own;
};

// The declarations of an element's cascade, besides those of the rules that it matched: its presentational hints, its
// style attribute, its animated attributes, the values of its animations and transitions that the cascade reads
// (CssCascadeInput::animations), or a list of blocks that apply in place of every other declaration.
struct CssCascadeSources {
    CssHintBlocks hints;
    const CssDeclarationBlock* PR_NULLABLE inlineStyle;
    const CssDeclarationBlock* PR_NULLABLE animated;
    const CssDeclarationBlock* PR_NULLABLE animations;
    const CssDeclarationBlock* PR_NULLABLE transitions;
    bool userAgentOnly; // only the user agent's declarations apply

    // The encapsulation context of the element, in which its style attribute and its animations apply.
    uint32_t depth;

    const CssDeclarationBlock* PR_NONNULL const* PR_NULLABLE blocks;
    uint32_t blockCount;
};

// What an exclusion leaves out of the cascade, as a rollback replays it.
enum {
    // The declarations of `block` at either importance, where the cascade visits it in `origin`, `depth` and `layer`
    CssExclusionKind_Block,
    CssExclusionKind_Span,   // the blocks that the cascade visits at positions `first` to `last`, inclusive
    CssExclusionKind_Author, // every origin but the user agent's
};
typedef uint8_t CssExclusionKind;

// Declarations that a revert, a revert-layer or a revert-rule leaves out of an element's cascade.
struct CssExclusion {
    CssExclusionKind kind;
    CssOrigin origin;
    uint32_t depth;
    uint32_t layer;
    const CssDeclarationBlock* PR_NULLABLE block;
    uint32_t first;
    uint32_t last;
};

// A slot of a scratch's matched properties cache, which holds computed styles keyed by the entries that the element
// matched. An element that matched the same entries, under a parent with the same inherited style, computes the same
// style, so it uses the cached one. Each slot holds what its style was computed relative to. It holds a reference to
// each of the parent's groups and custom properties that it compares, so that no address is reused while the slot holds
// the style. The style of an element whose own declarations change in place, such as an inline style or presentational
// hints, is never cached.
struct CssMatchedStyle {
    uint32_t hash;                  // hash of `matched`; 0 if the slot is empty
    RawArray<uint32_t> matched;     // the entries, in the order they apply
    const CssComputedStyle* PR_NULLABLE style;
    const CssStyleValues* PR_NULLABLE parentGroups[CssStyleGroup_Count];   // null for the root
    const CssCustomProperties* PR_NULLABLE parentCustom;
    CssFontBases rootFont;          // the root element's font bases, which root-relative lengths resolve against
    CssViewport viewport;           // the viewport, whose extent is compared if the style read it
    bool readsViewport;
    bool root;
    CssStyleFlags parentItems;        // the parent's ChildrenAreItems and ChildrenAreLegacyItems flags
    CssLegacyItems parentLegacyItems; // the parent's CssComputedStyle::legacyItems
    CssPseudo pseudo;                 // what the style is of, which decides some computed values, such as content's

    // What the used appearance is decided from besides the entries: the element's kind of widget, or for a
    // pseudo-element, the used appearance of what originates it.
    DomWidget widget;
    CssAppearance parentAppearance;

    uint32_t used;                  // when the slot was last stored or taken, on the scratch's count of lookups
    uint64_t sharedHints;           // the number of the shared hints that applied (cssSharedHints), or 0 for none

    // The inherited groups that the style took from its parent unchanged. Another element whose parent has other such
    // groups takes the style with its own parent's groups in their place. The style's other groups do not depend on
    // them, unless `readsFont` is set: the style resolved a length relative to its font, mapped a flow-relative
    // property by its writing mode, or computed a value with its parent's direction, which the font group holds.
    CssStyleGroupSet passThrough;
    bool readsFont;
};

// The number of slots in the cache, and the number that one hash may use: a set of kCssMatchedWays slots. A new style
// evicts the least recently used slot of its set. An element that alternates between two sets of entries whose hashes
// map to the same set has a style cached for each.
constexpr uint32_t kCssMatchedStyles = 1024;
constexpr uint32_t kCssMatchedWays = 4;

// A computed group, cached by what it was computed from: the kind of group, the declarations that won its properties,
// and what of the element's surroundings its values can read. Elements that differ elsewhere share it, as the items of
// several lists that each declare an inherited property share their font group.
struct CssCachedGroup {
    uint64_t hash;                  // hash of `key`; 0 if the slot is empty
    RawArray<uint64_t> key;         // what the group was computed from (cssCascadeStyle)
    const CssStyleValues* PR_NULLABLE values;

    // What the key names by address, which the slot holds a reference to, so that no other values take the address
    // while the key names it: the parent's group if the group inherits, and the element's custom properties. The custom
    // properties also stay interned, so an element whose custom properties change back finds the group again.
    const CssStyleValues* PR_NULLABLE parentGroup;
    const CssCustomProperties* PR_NULLABLE custom;

    // What computing the group read beyond its key, and what it left in the cascade's state, which a hit replays.
    const CssStyleValues* PR_NULLABLE parentValues; // the parent's group of the same kind, read if InheritsReset
    CssViewport viewport;                           // the viewport, whose extent is compared if `readsViewport`
    CssFontBases font;                              // the bases of font-relative lengths once the group is computed
    CssFontBases root;                              // the bases of root-relative lengths once the group is computed
    CssStyleFlags flags;                            // CssCascadeScratch::flags that computing the group set
    bool readsViewport;                             // a value resolved a length relative to the viewport's extent
    bool readsFont;                                 // a value depends on the font group (CssStyleContext::readsFont)
    bool readsMetrics;                              // a value read a font's metrics, so the group is not reused
    bool readsElement;                              // a random function took its base from the element: not reused

    // The parent's custom properties, which the condition of an if() read if `readsParentCustom`. The slot holds a
    // reference to them.
    const CssCustomProperties* PR_NULLABLE parentCustom;
    bool readsParentCustom;
    uint32_t used;                                  // CssCascadeScratch::groupLookups when last stored or taken
};

// The number of slots in the cache of computed groups, and the number that one hash may use: a set of
// kCssCachedGroupWays slots. A new group evicts the least recently used slot of its set, so keys that the addresses in
// them happen to put in one set each keep a group.
constexpr uint32_t kCssCachedGroups = 4096;
constexpr uint32_t kCssCachedGroupWays = 4;

// The size of the Bloom filter of the features of an element's ancestors, in 64-bit words.
constexpr uint32_t kCssAncestorFilterWords = 64;

// The state of a declared custom property's value as references to it are resolved.
enum {
    CssCustomResolution_Pending,
    CssCustomResolution_Resolving,  // a reference to it now is a cycle (css-values-5/#cyclic-substitution-contexts)
    CssCustomResolution_Resolved,
    CssCustomResolution_Invalid,    // the guaranteed-invalid value (css-variables-1/#guaranteed-invalid-value)
};
typedef uint8_t CssCustomResolution;

// A keyframe of an animation of a custom property (CssCustomAnimation): a declared value, which the cascade substitutes
// and computes as it computes the element's custom properties, so that its references read their animated values, a
// CSS-wide keyword, or a transition's endpoint, which is computed.
struct CssCustomKeyframe {
    double offset;
    PrStringView value;             // the declared or computed value, or the null view for guaranteed-invalid
    PrStringView base;              // the URL that a declared value's relative URL resolves against, or the null view
    CssValueRun easing;             // the keyframe's own easing, or empty for the animation's
    PrCssComposite composite;
    PrCssKeyword keyword;           // the CSS-wide keyword, or PrCssKeyword_Count for a value
    bool computed;
};

// One effect's animation of a custom property of an element, at the effect's iteration progress. An element's
// animations apply over its cascaded values in composite order, each over what those before it give. Those of the
// animation origin do not apply over an important declaration, which the transition origin does
// (css-cascade-5/#cascade-origin).
struct CssCustomAnimation {
    PrStringView name;
    uint32_t hash;                   // cssCustomHash of the name
    const CssCustomKeyframe* frames; // in order of offset
    uint32_t count;
    double progress;
    CssValueRun easing;             // the effect's easing of keyframes without their own, or empty for linear

    // The times that the effect accumulates its last keyframe's value onto its keyframes, for the iterations before the
    // current one if its iteration composite operation is accumulate.
    uint64_t iterations;

    bool transition;
};

// A custom property that an element declares, as the cascade resolves its value. The views are of the declaration's
// block, which outlives the style's computation.
struct CssDeclaredCustom {
    PrStringView name;
    uint32_t hash;                  // cssCustomHash of the name
    const CssRegistration* PR_NULLABLE registration;
    CssCustomResolution resolution;

    // The root of the tree of its declaration (CssCascaded::tree), from which its tree-counting functions count.
    const PrDomNode* PR_NULLABLE tree;

    // Whether only an animation gives it, which animates the value that the element takes without a declaration,
    // whether the element's declaration is important, and whether an animation animates it.
    bool undeclared;
    bool important;
    bool animated;

    // The font-relative units whose bases its value, or a value that it reads, waits for, and whether a reference from
    // font-size or line-height to it closed a cycle through them (css-properties-values-api-1/#dependency-cycles).
    CssFontUnits units;
    bool cycled;

    CssCustomTraits traits;         // of its value, gained from what its value and its animations' values read
    bool inCycle;                   // a cycle of references passes through it
    PrTextBuffer resolved;          // the value with its references substituted, once resolved
};

// A read by one declared custom property of another whose value is deferred, by their positions.
struct CssCustomRead {
    uint32_t from;
    uint32_t to;
};

// A scope that an element is in (css-cascade-6/#in-scope): its root, the root of the scope of the outer @scope rule
// that the root is in (CssFiledScope::outer), or null outside every other, and the number of generations between the
// root and the element, which is the scope's proximity (css-cascade-6/#cascade-proximity). The root is an element, or a
// document for the root of a tree.
struct CssScopeActivation {
    const PrDomNode* root;
    const PrDomNode* PR_NULLABLE outer;
    uint32_t proximity;
};

// The scopes of one @scope rule that an element is in: a run of CssCascadeScratch::activations, nearest root first.
struct CssScopeMemo {
    const PrDomElement* element;
    uint32_t scope;                 // the @scope rule (CssRuleSet::scopes)
    uint32_t first;
    uint32_t count;
};

// Counts the siblings of elements for their tree-counting functions (cssSiblingCount). What it found is remembered
// until it forgets (cssSiblingCounterForget): the last element whose index was found, from which an element after it
// among the same siblings counts on, and the last parent whose element children were counted. `readStructure` is set
// once a count reads the structure of a parent's children.
struct CssSiblingCounter {
    const PrDomElement* PR_NULLABLE indexed;
    uint32_t index;
    const PrDomNode* PR_NULLABLE counted;
    uint32_t count;
    bool readStructure;
};

struct CssCascadeInput;

// What the cascade of one element reuses from the previous one, on one thread. Threads that compute styles concurrently
// each have their own scratch.
struct CssCascadeScratch {
    RawArray<CssSelectorMatcher> matchers; // one for each of the rule set's lists, reused across a restyle's elements
    RawArray<uint32_t> epochs;             // for each matcher, the epoch in which it last learned of the tree
    uint32_t epoch;                        // incremented as the tree changes, past every epoch a matcher learned in
    const CssRuleSet* PR_NULLABLE set;     // the rule set that the matchers belong to, at `generation`
    uint32_t generation;
    RawArray<uint32_t> candidates;     // the entries that the last element matched, in the order they apply
    RawArray<PrStringView> partNames;  // the part names of the element being matched (cssEachPartScope)
    RawArray<CssPartScope> partScopes; // the shadow roots whose part element maps hold the element being matched

    // True if an entry whose selector the last element matched is inside an @container rule, so that the element's
    // container queries decided which of them apply. `selected` then holds every entry whose selector it matched, in
    // order, and `candidates` those of them whose container queries hold.
    bool queriesContainers;
    RawArray<uint32_t> selected;

    // By @container rule: what its conditions gave the element being matched, or a value past CssTruth_True before they
    // are evaluated.
    RawArray<CssTruth> containerTruths;

    // What the cascades read of the sizes of query containers, in order, since the caller last emptied it: the
    // conditions that they evaluated against the containers that they selected, and the containers of their
    // container-relative lengths. It is what a new size of each container can change (CssContainerRead).
    RawArray<CssContainerRead> containerReads;

    // The input of the style being computed, whose ancestors its container-relative lengths select containers from, and
    // the scratch as what resolves those lengths (CssStyleContext::containers).
    const CssCascadeInput* PR_NULLABLE lengthInput;
    CssContainerLengths containerLengths;

    // True if a value of the style being computed is relative to the size of a query container, which may change while
    // the element and what it matched do not: no memo keeps the style.
    bool readsContainers;

    // For each entry in an @scope rule, the proximity of the scope that it last matched in, which orders the
    // candidates.
    RawArray<uint32_t> proximities;

    // For each entry filed under several features (CssRuleEntry::alternatives), the visit of the rule index that last
    // found it, so that a visit finds it once. `visit` counts the visits.
    RawArray<uint32_t> visited;
    uint32_t visit;

    // The scopes that elements are in, found as matches need them from those of the elements' parents, and kept for the
    // rule set's generation while the tree is as it was at `scopesEpoch`, indexed by element and @scope rule.
    // `scopePath` is scratch for the walk to an element from its nearest ancestor with a memo.
    RawArray<CssScopeMemo> scopeMemos;
    HashIndex scopeMemoIndex;
    RawArray<CssScopeActivation> activations;
    RawArray<const PrDomElement* PR_NONNULL> scopePath;
    uint32_t scopesEpoch;

    // What the matches read of nodes' children (CssSelectorMatcher::structure) since the scratch last forgot the tree.
    RawArray<CssStructureRead> structure;

    RawArray<CssCascaded> winners;     // for each property, the declaration that wins so far
    RawArray<PrCssProperty> declared;  // the properties that have a winner

    // The properties of `declared` whose winners may roll back, until they settle in the context that their values
    // compute in, and what the rollbacks being made leave out of the cascade.
    RawArray<PrCssProperty> unsettled;
    RawArray<CssExclusion> exclusions;
    CssCascadeSources sources;         // what the element's cascade applies besides the rules that it matched

    // The style groups that a property of `declared` belongs to. A group that is not in the set has no winner.
    CssStyleGroupSet declaredGroups;

    uint32_t applied;               // number of declarations applied to the element so far, which orders them

    // The candidates that the cascade applies, in order: `candidates` itself, or for an element that matched entries
    // for one appearance, those of `candidates` that apply under `appearance`, copied to `filtered`. The cascade
    // decides an element's used appearance with `appearance` None, which no entry for one appearance can change.
    CssAppearance appearance;
    const uint32_t* PR_NULLABLE applying;
    uint32_t applyingCount;
    RawArray<uint32_t> filtered;

    RawArray<CssCascaded> custom;          // the custom properties declared; the last of each name wins

    // Positions in `custom` by cssCustomHash of the name, and once the custom properties resolve, positions in
    // `declaredCustom`, which follows `custom` with the properties that only an animation gives.
    HashIndex customIndex;

    // The custom properties declared, by the positions of `custom`, and then those that only the element's animations
    // give, as their values resolve, and which of them read which, of those whose values a font-relative length defers.
    // They are kept while the style's groups compute if a value was deferred (`customDeferred`): the font and text
    // groups compute with the values as given, and then the custom properties resolve again in the element's font.
    RawArray<CssDeclaredCustom> declaredCustom;
    RawArray<CssCustomRead> customReads;
    RawArray<uint32_t> customStack;     // the positions in declaredCustom being resolved, outermost first
    bool customDeferred;
    bool root;                      // the element styled has no parent, so its own font is the root's

    // What the conditions of an if() in the element's values read besides its custom properties
    // (css-values-5/#if-notation): the parent's custom properties, which `inherit` in a style() query names, and the
    // context that a value of a style() query computes in. That is the context of the values being computed: the
    // context of the group being computed, or `parentContext`, which measures the parent's fonts, outside a group.
    // `readsParentCustom` is set when a condition reads `parentCustom`.
    const CssCustomProperties* PR_NULLABLE parentCustom;
    CssStyleContext parentContext;
    const CssStyleContext* conditionContext;
    bool readsParentCustom;

    // The animations of the element's custom properties (CssCascadeInput::customAnimations), and what their values
    // interpolate in.
    const CssCustomAnimation* PR_NULLABLE customAnimations;
    uint32_t customAnimationCount;
    CssInterpolationContext customInterpolation;

    // The parser that registered values are read with, created on first use, and the text of a registered value with
    // its references substituted, which it computes from.
    CssParser* PR_NULLABLE parser;
    PrTextBuffer customSubstituted;
    CssValuePool substituted;       // values with their substitutions made
    CssValuePool randomized;        // a value with its random functions resolved (cssResolveRandom)
    CssValuePool counted;           // a value with its tree-counting functions resolved (cssResolveTreeCounting)

    // The tree-counting functions of the element's values (css-values-5/#tree-counting). `counting` gives the element's
    // sibling-index() and sibling-count(), which `siblings` counts, recording what it reads in `structure`.
    // `readsSiblings` is set if the element's style read one, which then changes as its siblings do, so that its memo
    // does not keep it (CssCascadeInput::memo). `countingTree` is the root of the tree of the declaration whose value
    // is computing, null for the user agent's (cssSiblingCount).
    CssTreeCounting counting;
    CssSiblingCounter siblings;
    bool readsSiblings;
    const PrDomNode* PR_NULLABLE countingTree;

    // True if a value of the style being computed read what is the element's own beyond what it matched, which no other
    // element's style may then share: a random function took its base value from the element
    // (css-values-5/#random-caching), or a length was relative to the size of its query container.
    bool readsElement;
    CssValuePool urls;              // a value with its url()s resolved against its sheet's URL
    PrTextBuffer text = {};

    // The element's last shorthand declaration with a substitution, its substitutions made and its longhands parsed,
    // which each of its longhands reads. Null if the element has read none yet.
    const CssDeclaration* PR_NULLABLE shorthand;
    CssDeclarationBlock shorthandBlock;
    CssCustomTraits shorthandTraits; // of what the shorthand's substitutions replaced and read
    bool shorthandReadsElement;      // its substitutions took a random base value from the element (readsElement)

    // The shorthand and the text that `shorthandBlock` was last parsed from, across elements. A shorthand that
    // substitutes to the same text, as one that reads the same custom properties does on every element, is not parsed
    // again.
    PrCssProperty parsedShorthand = PrCssProperty_Count;
    PrTextBuffer parsedText = {};

    // The element being styled, or the originating element of the pseudo-element being styled, whose attributes attr()
    // reads.
    const PrDomElement* PR_NULLABLE element;
    CssPseudo pseudo;               // the pseudo-element being styled, or CssPseudo_None
    CssStyleGroupSet passThrough;   // the inherited groups that the style takes from its parent with no declaration
    CssStyleFlags flags;            // the style's flags that its groups decide (CssStyleFlag_Groups)

    // True if a style computed since the scratch last forgot the tree resolved a length relative to the viewport, and
    // the media features that the media() tests of an if() in those styles read.
    bool readsViewport;
    CssMediaReads mediaReads;

    // A Bloom filter of the features of the ancestors of the children of `ancestorsOf`, as the tree was at
    // `ancestorsEpoch`. It holds the ids, classes and types of every ancestor. If an element can match an entry, none
    // of the entry's `ancestors` is missing from the filter.
    uint64_t ancestorBits[kCssAncestorFilterWords];
    const PrDomNode* PR_NULLABLE ancestorsOf;
    uint32_t ancestorsEpoch;

    // The bucket hashes of the element matched last, which the matches of its pseudo-elements reuse: its id's, its
    // classes', its type's and its attributes'. They hold for `featuresOf` while the tree is as it was at
    // `featuresEpoch`.
    RawArray<uint32_t> featureHashes;
    const PrDomElement* PR_NULLABLE featuresOf;
    uint32_t featuresEpoch;

    // The cache of computed groups (CssCachedGroup), for the rule set at `generation`, created on first use. It is used
    // while `cacheGroups` is set, which holds while the element's declarations all come from the rule set.
    RawArray<CssCachedGroup> cachedGroups;
    RawArray<uint64_t> groupKey;    // the key of the group being computed
    uint64_t groupSalt;             // the number of the element's shared hints (cssSharedHints), or 0 for none
    uint32_t groupLookups;          // number of lookups, which orders the slots of a set by use
    bool cacheGroups;

    // The matched properties cache, for the rule set at `generation`, created on first use.
    RawArray<CssMatchedStyle> matchedStyles;
    uint32_t matchedLookups;        // number of lookups, which orders the slots of a set by use
    uint32_t matchedHits;           // number of styles taken from the cache; the caller reads and resets it
};

// What an element's style was last computed from: the entries that it matched, the parent's style, the root's font and
// the viewport, of one rule set. A restyle that finds the same reuses the style whole, whatever the matched properties
// cache holds, so an element whose style is costly to compute, such as a root that declares many custom properties,
// does not depend on the cache keeping it. The memo holds a reference to the style and to the parent's style. A style
// whose declarations do not all come from the rule set, or that measured a font, is not kept.
struct CssCascadeMemo {
    const CssComputedStyle* PR_NULLABLE style;  // null if no style is kept
    const CssComputedStyle* PR_NULLABLE parent;
    RawArray<uint32_t> matched;                 // the entries, in the order they apply
    uint32_t generation;                        // the generation of the rule set (CssRuleSet::generation)
    CssFontBases rootFont;
    CssViewport viewport;                       // compared if the style read it
    bool readsViewport;
    DomWidget widget;
    uint64_t sharedHints;                       // the number of the shared hints that applied, or 0 for none
};

// Releases the styles that a memo holds, and empties it. It keeps the storage of its entries.
void cssCascadeMemoClear(CssCascadeMemo* memo);

// Frees what a memo holds.
void cssCascadeMemoReset(CssCascadeMemo* memo);

// What a highlight pseudo-element inherits from (css-pseudo-4/#highlight-cascade). Every property of a highlight
// inherits from the same highlight of its originating element's parent, whether the property is inherited or not, and
// its custom properties come from its originating element. The root element's highlight inherits from the root element
// as a pseudo-element does, except for color, whose inherited value there is currentcolor: the color of the originating
// element of the highlighted text, which the highlight's user resolves.
enum {
    CssHighlightParent_None,        // not a highlight
    CssHighlightParent_Element,     // the root element's highlight, whose parent style is the root element's
    CssHighlightParent_Highlight,   // a highlight whose parent style is its originating element's parent's highlight
};
typedef uint8_t CssHighlightParent;

// The inputs that style an element relative to its surroundings.
struct CssCascadeInput {
    const PrDomElement* element;                // the element, or the originating element of `pseudo`
    const CssComputedStyle* PR_NULLABLE parent; // the parent element's style, or null for the root
    CssFontBases rootFont;                      // the root element's font bases; unused by the root's own style
    CssViewport viewport;
    bool fresh;                     // true to compute from the declarations, bypassing the matched properties cache

    // The entries that the element matched when its style was last computed, in the order they apply, if nothing that
    // it is matched against has changed since. The cascade uses them in place of matching. Null to match.
    const RawArray<uint32_t>* PR_NULLABLE matched;

    // The pseudo-element of `element` to style, or CssPseudo_None for the element. A pseudo-element inherits from what
    // originates it (css-pseudo-4/#treelike), whose style is `parent`: the element's, or for a marker of a ::before or
    // an ::after, that pseudo-element's.
    CssPseudo pseudo;

    // True to apply the user agent's declarations alone, which a revert in the animation origin rolls back to
    // (css-cascade-5/#default). Such a style is computed whole, with no cache.
    bool userAgentOnly;

    // The element's memo of its last style, which the cascade reads and updates, or null.
    CssCascadeMemo* PR_NULLABLE memo;

    // What the highlight pseudo-element `pseudo` inherits from, and the style of its originating element, which a
    // highlight needs. A highlight's style is computed whole, with no cache, and records whether it has highlight
    // colors (CssComputedStyle::highlightColors).
    CssHighlightParent highlight;
    const CssComputedStyle* PR_NULLABLE originating;

    // The animations of the element's custom properties, in composite order. A style that they animate is computed
    // whole, with no cache.
    const CssCustomAnimation* PR_NULLABLE customAnimations;
    uint32_t customAnimationCount;

    // The values that the element's animations and its transitions give the properties that the cascade reads
    // (cssCascadeReads), as declarations of the animation origin, after the author's normal declarations, and of the
    // transition origin, after every other (css-cascade-5/#cascade-origin). A style with either is computed whole, with
    // no cache.
    const CssDeclarationBlock* PR_NULLABLE animations;
    const CssDeclarationBlock* PR_NULLABLE transitions;

    // The ancestors that the element's container queries select query containers from, or null for none, in which case
    // every container query is unknown (css-conditional-5/#container-rule).
    const CssContainerSource* PR_NULLABLE containers;

    // The element's place in its document's top layer (css-position-4/#top-layer). `inTopLayer` says that it is in the
    // top layer and not pending removal, which gives it overlay auto from the user agent's !important origin, where
    // every other element has none. `topLayer` says that it is rendered in the top layer, which computes its position
    // and display as the top layer does (css-position-4/#top-styling) and makes its box a sibling of the root's
    // (CssStyleFlag_TopLayer). An element is rendered there while the top layer holds it and its overlay, after its
    // animations, is auto (css-position-4/#overlay): the base style takes its own overlay, and cssAnimateCascade the
    // one that its animations give. A ::backdrop is rendered there with its element, and is in the top layer never. A
    // style computed with either is computed whole, with no cache.
    bool inTopLayer;
    bool topLayer;
};

// Returns the entries whose selectors the scratch's last element matched, in the order they apply, including those
// whose container queries do not hold for it. A restyle that cannot change what the element matches passes them back
// (CssCascadeInput::matched).
inline const RawArray<uint32_t>& cssCascadeMatched(const CssCascadeScratch* scratch) {
    return scratch->queriesContainers ? scratch->selected : scratch->candidates;
}

// Evaluates the condition at `condition` of the rule set's @container rules (CssRuleSet::containerConditions) against
// `container`, a query container that it selected, as the cascade does (cssContainerQueryEvaluate). Lengths relative to
// the root's font resolve against `rootFont`, those relative to the viewport against `viewport`, and container-relative
// ones against the container's own query containers among the ancestors that `source` gives after it.
CssTruth cssCascadeContainerQuery(const CssRuleSet* set, CssCascadeScratch* scratch, uint32_t condition,
    const CssContainerSource* source, const CssContainerAncestor& container, CssFontBases rootFont, CssViewport viewport);

// Returns true if the cascade reads the property's value as it computes an element's other values, or derives from it
// what it keeps beside them, so that an animated value of it applies in the cascade (CssCascadeInput::animations):
// display, position and float, which blockify the display and make the float none (css-display-4/#transformations,
// CSS2/#dis-pos-flo), the overflow pair, each of which computes by the other, what makes a legacy display clamp its
// lines, the appearance, which decides the user agent's rules that apply (css-ui-4/#appearance-switching), the font
// group and the line height, which lengths relative to the font and flow-relative properties read, and the math depth,
// by which font-size: math computes.
bool cssCascadeReads(PrCssProperty property);

// Returns the computed style of an element, or of its pseudo-element, with one reference that the caller holds. The
// style comes from the element's memo (CssCascadeInput::memo), from the scratch's matched properties cache
// (CssMatchedStyle), or is computed and cached. The element's inline style is parsed if it has a style attribute
// (cssElementInlineStyle). Safe on several threads at once, each with its own builder and scratch, while the document
// and the rule set do not change.
const CssComputedStyle* cssCascadeStyle(const CssRuleSet* set, CssStyleBuilder* builder, CssCascadeScratch* scratch,
    const CssCascadeInput& input);

// Returns the style that the declaration blocks `blocks` give, in the order of the cascade, with one reference that the
// caller holds. The style is one that no element's rules give, such as a page context's or a page-margin box's
// (css-page-3/#cascading-and-page-context). The blocks' normal declarations apply in order, then their important ones.
// The style inherits from the input's parent, and attr() reads the input's element. A pseudo of ::before computes
// content as a ::before does, with normal computing to none. No rule's declarations apply, and nothing is cached.
const CssComputedStyle* cssCascadeBlocks(const CssRuleSet* set, CssStyleBuilder* builder, CssCascadeScratch* scratch,
    const CssCascadeInput& input, const CssDeclarationBlock* PR_NONNULL const* PR_NONNULL blocks, uint32_t count);

// Called with a longhand that a declaration sets and the value that the declaration gives it. The value is the empty
// run if it is invalid at computed-value time (css-values-5/#invalid-at-computed-value-time). It is valid only during
// the call.
typedef void (*CssDeclaredValueFn)(void* PR_NULLABLE context, PrCssProperty longhand, CssValueRun value);

// Calls `fn` with each longhand that `declaration` in `block` sets: the declared property, or each longhand of a
// declared shorthand. Substitution reads the custom properties `custom` and the attributes of `element`
// (css-values-5/#substitute-arbitrary-substitution-function), and the result is parsed as the declared property. A
// shorthand is substituted and parsed once for all of its longhands. The conditions of an if() read `parentCustom` as
// the parent's custom properties, and compute in `conditions`, the context of the declared property's value. The random
// functions of the result take their base values for `element`, or its pseudo-element `pseudo`, and its tree-counting
// functions their integers from `counting`.
void cssCascadeDeclaredValues(CssCascadeScratch* scratch, const CssDeclarationBlock* block,
    const CssDeclaration* declaration, const CssCustomProperties* PR_NULLABLE custom,
    const CssCustomProperties* PR_NULLABLE parentCustom, const CssStyleContext& conditions, const PrDomElement* element,
    CssPseudo pseudo, const CssTreeCounting& counting, CssDeclaredValueFn fn, void* PR_NULLABLE context);

// Returns the pseudo-elements among `pseudos`, bits by CssPseudo, that `element` originates, as bits by CssPseudo. An
// element originates one if an entry of `set` for that pseudo-element matches it. A pseudo-element of which `set` has
// no entries is not matched.
uint32_t cssCascadeOriginating(const CssRuleSet* set, CssCascadeScratch* scratch, const PrDomElement* element, uint32_t pseudos);

// Returns the pseudo-elements of `element` that may generate a box, as bits by CssPseudo: ::before and ::after where
// they match an entry whose declarations set content. Without one, content computes to none, which generates no box
// (css-content-3/#valdef-content-none), so a rule such as `*::before { box-sizing: border-box }`, which matches every
// element, costs no element a style.
uint32_t cssCascadeGenerating(const CssRuleSet* set, CssCascadeScratch* scratch, const PrDomElement* element);

// Returns the sibling-index() or the sibling-count() of `element`, by `function` (css-values-5/#tree-counting), for a
// declaration from the tree whose root is `tree`, or null for the user agent's. A declaration from a tree that does not
// reach the element, as a ::part() from outside the element's shadow tree does not, sees no siblings, and gets 0.
// Appends to `structure` the read of the element's parent's children: the elements before it for its index, and every
// element for the count.
uint32_t cssSiblingCount(CssSiblingCounter* counter, const PrDomElement* element, const PrDomNode* PR_NULLABLE tree,
    PrCssKeyword function, RawArray<CssStructureRead>* structure);

// Forgets what the counter found, which a change to the tree may have changed, and what it read.
void cssSiblingCounterForget(CssSiblingCounter* counter);

// Forgets what the matchers learned of the tree, which has changed since, and what the styles read of the structure and
// the viewport. Each matcher forgets when it is next used.
void cssCascadeScratchForget(CssCascadeScratch* scratch);

// Frees what the scratch holds.
void cssCascadeScratchReset(CssCascadeScratch* scratch);

// Builds what the cascade reads of the element besides the rules: its inline style, parsed if it has a style attribute,
// and its presentational hints (css_hints.h). The cascade cannot build them while it runs on several threads at once,
// so the code that computes an element's style calls this first, on one thread.
void cssStylePrepare(PrDomElement* element);

// Returns the CSS-wide keyword that a declared value of a custom property is, or PrCssKeyword_Count. A custom
// property's value is stored as tokens, so the keyword is recognised from its text: a single identifier
// (css-variables-1/#defining-variables).
PrCssKeyword cssCustomWideKeyword(CssValueRun run);

// Returns the parser that the scratch reads registered values with, which it makes on first use.
CssParser* cssCascadeParser(CssCascadeScratch* scratch);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

// Media Queries
//
// mediaqueries-5 - https://drafts.csswg.org/mediaqueries-5/
// cssom-view-1 - https://drafts.csswg.org/cssom-view-1/

#pragma once

#include "pr/app_display.h"
#include "pr/app_pointers.h"
#include "pr/app_user_preferences.h"
#include "pr/color.h"
#include "pr/css.h"
#include "pr/dom.h"
#include "pr/layout_tree.h"
#include "pr/raw_string.h"
#include "pr/status.h"
#include "pr/string_view.h"

#include "css/src/css_at_rule.h"
#include "css/src/css_keyword.h"
#include "css/src/css_object.h"
#include "css/src/css_truth.h"
#include "dom/src/dom_event.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// ---------------------------------------------------------------------------------------------------------------------
// Environments

// A media feature's value in an environment, or the value that a query compares it with.
struct CssMediaValue {
    // The number, in the canonical unit of its type (css-values-4/#canonical-unit). A ratio is its quotient. NaN if the
    // environment has no value.
    double number;

    PrCssKeyword keyword;     // PrCssKeyword_Unknown if the value is a number

    // A keyword that the feature has as well, as any-pointer has coarse beside fine for a device with both kinds, or
    // PrCssKeyword_Unknown.
    PrCssKeyword also = PrCssKeyword_Unknown;
};

// The number of media features, which are the descriptors from kCssDescriptorMediaFirst up to kCssDescriptorMediaEnd.
constexpr uint32_t kCssMediaFeatureCount = kCssDescriptorMediaEnd - kCssDescriptorMediaFirst;

// The media features that queries read, a bit for each, indexed from kCssDescriptorMediaFirst.
struct CssMediaReads {
    uint64_t bits[(kCssMediaFeatureCount + 63) / 64];
};

// Returns true if a query read `feature`.
inline bool cssMediaReadsHas(const CssMediaReads& reads, PrCssDescriptor feature) {
    uint32_t at = uint32_t(feature - kCssDescriptorMediaFirst);
    return (reads.bits[at / 64] >> (at % 64) & 1) != 0;
}

// The environment that media queries are evaluated against (mediaqueries-5/#media).
struct CssMediaEnvironment {
    PrCssKeyword type;        // the media type (mediaqueries-5/#media-types): screen or print

    // The initial font size in px, against which font-relative lengths resolve (mediaqueries-5/#units).
    double fontSize;

    // The display's HDR headroom in stops, which color-hdr() resolves for (css-color-hdr-1/#hdr-color-function). Script
    // cannot read it.
    float headroom;

    // The display's target pixels per px, which the document renders at. A screen reports it as its resolution, in
    // dppx, but a query's resolution can be set apart from it, and does not change it.
    float pixelRatio;

    // True if the user's scrollbars take room beside the content that they scroll (PrAppUserPreferences), and true if
    // the viewport shows scrollbars at all, which it does unless what shows the document asks it not to. No query reads
    // either.
    bool scrollbarsTakeSpace;
    bool viewportScrollbars;
    bool scrollbarsWhileActive;   // the user's scrollbars show only while their container is active

    // The value of each media feature, indexed from kCssDescriptorMediaFirst. The values of features computed from
    // other features are not read.
    CssMediaValue features[kCssMediaFeatureCount];

    // A script's override of each user preference (mediaqueries-5/#auto-pref), which a query sees instead of the
    // feature's value. The keyword is PrCssKeyword_Unknown for a feature with no override.
    CssMediaValue overrides[kCssMediaFeatureCount];

    // The set that records the features that queries read, or null to record none. A feature computed from others, such
    // as aspect-ratio, records the features that it reads.
    CssMediaReads* PR_NULLABLE reads;
};

// Adds the features of `from` to `to`.
void cssMediaReadsAdd(CssMediaReads* to, const CssMediaReads& from);

// Returns true if `reads` holds a feature.
bool cssMediaReadsAny(const CssMediaReads& reads);

// Returns true if every feature in `reads` has the same value in `a` and in `b`, as a query sees it.
bool cssMediaReadsAgree(const CssMediaReads& reads, const CssMediaEnvironment& a, const CssMediaEnvironment& b);

// Initializes a screen with an 800 by 600 viewport at one dot per px, a fine pointer that hovers, sRGB at 8 bits per
// component, and no preferences. Its scripting (mediaqueries-5/#scripting) is enabled if `scripting` is set, and none
// otherwise.
void cssMediaEnvironmentInit(CssMediaEnvironment* environment, bool scripting);

// Sets the media feature `feature` to `value`, written as in a query. `feature` must not be computed from other
// features. Returns false, and leaves the feature unchanged, if the feature's grammar does not accept `value`.
bool cssMediaEnvironmentSet(CssMediaEnvironment* environment, PrCssDescriptor feature, PrStringView value);

// Overrides the user preference `feature` with `keyword`, or removes its override if `keyword` is PrCssKeyword_Unknown
// (mediaqueries-5/#auto-pref).
void cssMediaEnvironmentOverride(CssMediaEnvironment* environment, PrCssDescriptor feature, PrCssKeyword keyword);

// Returns the keyword of `feature` that a query sees: its override if there is one, and otherwise its value.
PrCssKeyword cssMediaEnvironmentKeyword(const CssMediaEnvironment* environment, PrCssDescriptor feature);

// Returns the environment's target pixels per px, which the document renders at. Returns 1 if `environment` is null, as
// it is for a document with no window.
float cssMediaEnvironmentPixelRatio(const CssMediaEnvironment* PR_NULLABLE environment);

// Returns the kind of the environment's scrollbars: those that take room beside the content that they scroll, or
// overlays over it, as the user prefers, on a screen. Print media, and a null `environment`, have none.
PrLayoutScrollbarKind cssMediaEnvironmentScrollbarKind(const CssMediaEnvironment* PR_NULLABLE environment);

// Returns true if the environment's scrollbars show only while their container is active (PrLayoutScrollbarActivity).
bool cssMediaEnvironmentScrollbarsWhileActive(const CssMediaEnvironment* PR_NULLABLE environment);

// Returns true if the environment's viewport shows scrollbars (prLayoutTreeSetViewportScrollbars). Returns true if
// `environment` is null.
bool cssMediaEnvironmentViewportScrollbars(const CssMediaEnvironment* PR_NULLABLE environment);

// Returns the environment's headroom in stops. Returns 0, for SDR, if `environment` is null.
float cssMediaEnvironmentHeadroom(const CssMediaEnvironment* PR_NULLABLE environment);

// Returns true if the user prefers a dark color scheme (mediaqueries-5/#prefers-color-scheme), as a script's override
// says if there is one. Returns false if `environment` is null.
bool cssMediaEnvironmentPrefersDark(const CssMediaEnvironment* PR_NULLABLE environment);

// Sets what describes the display: its target pixel ratio, the features resolution, which reports the ratio in dppx,
// color-gamut and dynamic-range and their video forms, and the headroom in stops that color-hdr() reads. A display
// whose headroom exceeds 1 is high dynamic range. Returns true if any changed.
bool cssMediaEnvironmentSetDisplay(CssMediaEnvironment* environment, const PrAppDisplay& display);

// Sets the user preference features (mediaqueries-5/#mf-user-preferences): prefers-color-scheme, prefers-contrast,
// prefers-reduced-motion and prefers-reduced-transparency. A script's overrides stay above them. Also sets whether
// scrollbars take room. Returns true if any changed.
bool cssMediaEnvironmentSetUserPreferences(CssMediaEnvironment* environment, const PrAppUserPreferences& preferences);

// Sets the features of the device's pointers (mediaqueries-5/#mf-interaction): a mouse is the primary pointer where
// there is one, and a touch screen where there is none. Returns true if any changed.
bool cssMediaEnvironmentSetPointers(CssMediaEnvironment* environment, PrAppPointers pointers);

// Sets the media type.
void cssMediaEnvironmentSetType(CssMediaEnvironment* environment, PrCssMediaType type);

// ---------------------------------------------------------------------------------------------------------------------
// Features

// What a feature of a query is evaluated against: a media environment for a media feature, or a query container for a
// container feature (css-conditional-5/#container-features).
struct CssFeatureSource {
    // Returns the value of `feature`, whose number is NaN if the source has no value for it.
    CssMediaValue (*valueFn)(const void* PR_NULLABLE context, PrCssDescriptor feature);

    // Writes the px of one `unit` of a relative length and returns true, or returns false if the source gives the unit
    // no length.
    bool (*lengthFn)(const void* PR_NULLABLE context, PrCssUnit unit, double* px);

    const void* PR_NULLABLE context;
};

// Evaluates the feature at `index` of `run`: an <mf-plain> or an <mf-range>, or the <mf-name> of a feature in a boolean
// context (mediaqueries-5/#mq-boolean-context). A feature that the source has no value for is unknown.
CssTruth cssFeatureEvaluate(CssValueRun run, uint32_t index, const CssFeatureSource& source);

// ---------------------------------------------------------------------------------------------------------------------
// Evaluation

// Returns true if the list is empty or one of its queries is true in the environment. An unknown query counts as false
// (mediaqueries-5/#evaluating).
bool cssMediaListMatches(const CssMediaQueries* list, const CssMediaEnvironment* environment);

// Returns the truth of a <media-condition>, or of a <media-feature> written alone, in the environment
// (css-values-5/#typedef-if-test). The condition's node, or the feature's, is the first value of `condition`.
CssTruth cssMediaConditionEvaluate(CssValueRun condition, const CssMediaEnvironment* environment, CssMediaReads* reads);

// Returns true if the media query list in `query` matches the environment, as a media attribute asks
// (html/#matches-the-environment). Each entry that is not a media query counts as `not all`.
bool cssMediaQueryMatches(PrStringView query, const CssMediaEnvironment* environment);

// Returns the environment that the sheet's media queries are evaluated against: the environment of its document, or
// null for a sheet in no document.
const CssMediaEnvironment* PR_NULLABLE cssStyleSheetMedia(const PrCssStyleSheet* sheet);

// ---------------------------------------------------------------------------------------------------------------------
// Media query lists

// A MediaQueryList (cssom-view-1/#the-mediaquerylist-interface).
struct CssMediaQueryList : DomCountedTarget {
    const CssMediaEnvironment* environment;   // the window's media environment, which outlives the list
    CssMediaQueries media;
};

// Creates a list of the media queries in `query` (cssom-view-1/#dom-window-matchmedia). Each entry that is not a media
// query becomes `not all`. The caller holds the list's only reference.
PrCssMediaQueryList* cssMediaQueryListCreate(const CssMediaEnvironment* environment, PrStringView query);

// Adds or releases a reference. The last release frees the list.
void cssMediaQueryListRetain(PrCssMediaQueryList* list);
void cssMediaQueryListRelease(PrCssMediaQueryList* PR_NULLABLE list);

} // namespace pr_impl

// C opaque types
struct PrCssMediaQueryList : pr_impl::CssMediaQueryList {};

PR_ASSUME_NONNULL_END

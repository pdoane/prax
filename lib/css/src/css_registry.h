// Registered custom properties
//
// css-properties-values-api-1 - https://drafts.css-houdini.org/css-properties-values-api-1/
//
// A registration gives a custom property a syntax, an initial value and an inheritance of its own. A document's
// registrations come from CSS.registerProperty and from the @property rules of its sheets, and a registration by script
// wins over a rule of the same name (css-properties-values-api-1/#determining-registration). The cascade reads them as
// it computes an element's custom properties.

#pragma once

#include "pr/hash_index.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

#include "css/src/css_animation.h"
#include "css/src/css_style.h"
#include "css/src/css_syntax_definition.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct CssParser;
struct CssRuleData;

// A registered custom property (css-properties-values-api-1/#custom-property-registration).
struct CssRegistration {
    PrRawString name;
    uint32_t hash;                  // cssCustomHash of the name
    CssSyntaxDefinition syntax;

    // The initial value, or the null string for the guaranteed-invalid value, which only the universal syntax allows
    // (css-properties-values-api-1/#the-registerproperty-function). It is computed, unless it is relative to the
    // viewport. Such a value is kept as written and computes where the cascade uses it (cssRegistrationInitial).
    PrRawString initial;
    bool initialReadsViewport;
    bool inherits;
};

// The registrations of a document, by name.
struct CssRegistry {
    RawArray<CssRegistration> registrations;
    HashIndex byName;               // positions in `registrations` by name hash
};

// Frees what the registry holds and leaves it empty.
void cssRegistryReset(CssRegistry* registry);

// Returns true if the registry holds no registration.
inline bool cssRegistryIsEmpty(const CssRegistry* registry) {
    return registry->registrations.count == 0;
}

// Returns the registration of `name`, whose cssCustomHash is `hash`, or null if the name is not registered.
const CssRegistration* PR_NULLABLE cssRegistryFind(const CssRegistry* registry, PrStringView name, uint32_t hash);

// Validates a registration of `name` (css-properties-values-api-1/#register-a-custom-property): `syntax` must be a
// syntax string, and `initial`, the null view for none, a value that the syntax accepts and that is computationally
// independent, unless the syntax is universal and gives none. Returns false if the registration is not valid. Otherwise
// registers `name` in place of any registration of the name, and returns true.
bool cssRegistryAdd(CssRegistry* registry, CssParser* parser, PrStringView name, PrStringView syntax,
    PrStringView initial, bool inherits);

// Adds every registration of `from` to `registry`, each in place of any of its name, in order.
void cssRegistryAddAll(CssRegistry* registry, const CssRegistry* from);

// Returns true if `syntax` and `initial` are the descriptors of a valid registration (cssRegistryAdd).
bool cssRegistrationValid(CssParser* parser, PrStringView syntax, PrStringView initial);

// Returns true if the @property rule `rule`, whose block declares the syntax, inheritance and, but for the universal
// syntax, the initial value, is a valid registration (css-properties-values-api-1/#at-property-rule).
bool cssPropertyRuleValid(CssParser* parser, const CssRuleData* rule);

// Registers the custom property that the valid @property rule `rule` names, in place of any registration of the name.
void cssRegistryAddRule(CssRegistry* registry, CssParser* parser, const CssRuleData* rule);

// The font-relative lengths of a value, whose bases come from the element's or the root's font group.
enum {
    CssFontUnit_Element = 1u << 0,        // em, ex, cap, ch and ic, relative to the element's font
    CssFontUnit_LineHeight = 1u << 1,     // lh, relative to the element's line height
    CssFontUnit_Root = 1u << 2,           // rem, rex, rcap, rch and ric, relative to the root's font
    CssFontUnit_RootLineHeight = 1u << 3, // rlh, relative to the root's line height
};
typedef uint8_t CssFontUnits;

// Returns the font-relative units of the values of `run`, at any depth.
CssFontUnits cssFontUnitsOf(CssValueRun run);

// What a value of a registered property computes to (cssRegistrationCompute).
enum {
    CssRegisteredValue_Invalid,     // the syntax does not accept the value
    CssRegisteredValue_Computed,
    CssRegisteredValue_Deferred,    // the value is relative to a font whose bases are not yet known
};
typedef uint8_t CssRegisteredValue;

// Writes the computed value that `value`, with its substitutions made, gives the registered property `registration` in
// `context` (css-properties-values-api-1/#calculation-of-computed-values): each item of the value as its data type
// computes (cssStyleComputeTyped), serialized, or the value itself for the universal syntax. A relative URL resolves
// against `base`, the URL of the sheet that declares the value, unless it is null. Returns Invalid, and writes nothing,
// if the syntax does not accept the value. A value with a length in `deferred` units, whose bases `context` does not
// yet hold, is not computed: returns Deferred, writes the value as given, and sets `*units` to the units that it holds.
CssRegisteredValue cssRegistrationCompute(CssParser* parser, const CssRegistration* registration, PrStringView value,
    PrStringView base, const CssStyleContext& context, CssFontUnits deferred, CssFontUnits* units, PrTextBuffer* out);

// Returns true if a value of `registration` may hold a URL: its syntax has a <url> component.
bool cssRegistrationHasUrl(const CssRegistration* registration);

// Writes the computed initial value of `registration` in `context`, or nothing for the guaranteed-invalid value.
// Returns false for the guaranteed-invalid value. Only a value relative to the viewport reads `context`.
bool cssRegistrationInitial(CssParser* parser, const CssRegistration* registration, const CssStyleContext& context,
    PrTextBuffer* out);

// The computed values of a registered property animate as the values of the data type of the syntax component that they
// match, item by item (css-properties-values-api-1/#animation-behavior-of-custom-properties): a pair of values
// interpolates and combines only if both match one component, of a type that interpolates (cssTypeInterpolates), with
// as many items, and each pair of items does. Values that do not interpolate animate discretely, and replace the value
// under them as they combine. An animation combines values as parsed, and writes the result once, so that a value
// outside the range of its serialization, such as a color past white, keeps its range until then.

// Parses `value`, a computed value of `registration`, into `out`, which the caller resets. Returns false, leaving `out`
// empty, if the value does not parse or does not interpolate.
bool cssRegisteredParse(CssParser* parser, const CssRegistration* registration, PrStringView value, CssSyntaxValue* out);

// Writes a value that cssRegisteredParse or a combination of values made, as a computed value serializes.
void cssRegisteredWrite(const CssSyntaxValue& value, PrTextBuffer* out);

// Makes `out`, which is empty, the value at `progress` between `from` and `to`, the value that `value` gives over
// `underlying` by `composite`, or the value that accumulates `final` onto `value` `iteration` times
// (cssAccumulateIterations). Returns false, leaving `out` empty, if the values do not interpolate.
bool cssRegisteredInterpolate(const CssSyntaxValue& from, const CssSyntaxValue& to, double progress,
    const CssInterpolationContext& context, CssSyntaxValue* out);
bool cssRegisteredComposite(const CssSyntaxValue& underlying, const CssSyntaxValue& value, PrCssComposite composite,
    const CssInterpolationContext& context, CssSyntaxValue* out);
bool cssRegisteredAccumulate(const CssSyntaxValue& value, const CssSyntaxValue& final, uint64_t iteration,
    const CssInterpolationContext& context, CssSyntaxValue* out);

// Writes the computed value of `registration` at `progress` between its computed values `from` and `to`. Returns false,
// and writes nothing, if they do not interpolate.
bool cssRegistrationInterpolate(CssParser* parser, const CssRegistration* registration, PrStringView from,
    PrStringView to, double progress, const CssInterpolationContext& context, PrTextBuffer* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

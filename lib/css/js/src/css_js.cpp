// The CSSOM's binding to lib/js. A sheet's and a rule's wrapper holds a counted reference to it. An object without a
// count of its own, such as a rule list or a declaration block, has an Owned for its handle, which holds a reference to
// its owner, and the owner's wrapper keeps the object's wrapper as an internal value, for [SameObject].
//
// cssom-1 - https://drafts.csswg.org/cssom-1/

#include "pr/css_js.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/count_of.h"
#include "pr/css_presentation.h"
#include "pr/css_view.h"
#include "pr/dom_js_binding.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/webidl_js.h"
#include "pr/webidl_js_binding.h"

#include "css/js/src/css_animations_js.h"
#include "css/js/src/css_fonts_js.h"
#include "css/js/src/css_highlights_js.h"
#include "css/js/src/css_js_internal.h"
#include "css/js/src/css_js_lifetime.h"
#include "css/js/src/css_observers_js.h"
#include "css/js/src/css_typed_om_js.h"

namespace pr_impl {

using namespace pr;

namespace {

// Indices of the internal slots in wrappers (prJsWrapperInternal). Each slot holds the value named in its comment, so
// that the value lives as long as the wrapper. Slots of different interfaces may share an index. A node's slots start
// after the slots that the DOM binding uses.
constexpr uint32_t kInternalRules = 0;                                   // cssRules of a sheet or a rule
constexpr uint32_t kInternalMedia = 1;                                   // media of a sheet or a rule
constexpr uint32_t kInternalStyle = 1;                                   // style of a rule
constexpr uint32_t kInternalStyleMap = 2;                                // CSSStyleRule.styleMap
constexpr uint32_t kInternalFeatureMaps = 0;                             // CSSFontFeatureValuesRule's 7 maps
constexpr uint32_t kInternalFeatureBacking = 0;                          // a CSSFontFeatureValuesMap's backing map
constexpr uint32_t kInternalElementStyle = kPrDomJsInternalCount;        // Element.style
constexpr uint32_t kInternalElementStyleMap = kPrDomJsInternalCount + 1; // Element.attributeStyleMap
constexpr uint32_t kInternalStyleSheets = kPrDomJsInternalCount;         // Document's and ShadowRoot's styleSheets
constexpr uint32_t kInternalAdoptedSheets = kPrDomJsInternalCount + 1;   // and adoptedStyleSheets
static_assert(kInternalElementStyleMap < kPrCssJsInternalCount && kInternalAdoptedSheets < kPrCssJsInternalCount);

// ---------------------------------------------------------------------------------------------------------------------
// Classes

PrCssStyleSheet* sheetOf(void* handle) {
    return static_cast<PrCssStyleSheet*>(handle);
}

PrCssRule* ruleOf(void* handle) {
    return static_cast<PrCssRule*>(handle);
}

constexpr PrJsHostClass sheetClass(PrStringView name, const PrJsHostClass* PR_NULLABLE parent) {
    return {
        .name = name,
        .parent = parent,
        .retainFn = [](void* handle) { prCssStyleSheetRetain(sheetOf(handle)); },
        .releaseFn = [](void* handle) { prCssStyleSheetRelease(sheetOf(handle)); },
        .rootFn = cssJsSheetRoot,
    };
}

constexpr PrJsHostClass kStyleSheetClass = sheetClass("StyleSheet", nullptr);
constexpr PrJsHostClass kSheetClass = sheetClass("CSSStyleSheet", &kStyleSheetClass);

bool keyframesIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out);

constexpr PrJsHostClass ruleClass(PrStringView name, const PrJsHostClass* PR_NULLABLE parent,
        bool (*PR_NULLABLE indexFn)(PrJsRealm*, void*, uint32_t, PrJsValue*) = nullptr) {
    return {
        .name = name,
        .parent = parent,
        .retainFn = [](void* handle) { prCssRuleRetain(ruleOf(handle)); },
        .releaseFn = [](void* handle) { prCssRuleRelease(ruleOf(handle)); },
        .rootFn = cssJsRuleRoot,
        .indexFn = indexFn,
    };
}

// The rules' classes. CSSRule, CSSGroupingRule and CSSConditionRule are abstract, and each other class is the interface
// of a kind of rule.
constexpr PrJsHostClass kRuleClass = ruleClass("CSSRule", nullptr);
constexpr PrJsHostClass kGroupingRuleClass = ruleClass("CSSGroupingRule", &kRuleClass);
constexpr PrJsHostClass kConditionRuleClass = ruleClass("CSSConditionRule", &kGroupingRuleClass);
constexpr PrJsHostClass kStyleRuleClass = ruleClass("CSSStyleRule", &kGroupingRuleClass);
constexpr PrJsHostClass kImportRuleClass = ruleClass("CSSImportRule", &kRuleClass);
constexpr PrJsHostClass kNamespaceRuleClass = ruleClass("CSSNamespaceRule", &kRuleClass);
constexpr PrJsHostClass kMediaRuleClass = ruleClass("CSSMediaRule", &kConditionRuleClass);
constexpr PrJsHostClass kSupportsRuleClass = ruleClass("CSSSupportsRule", &kConditionRuleClass);
constexpr PrJsHostClass kContainerRuleClass = ruleClass("CSSContainerRule", &kConditionRuleClass);
constexpr PrJsHostClass kNestedDeclarationsClass = ruleClass("CSSNestedDeclarations", &kRuleClass);
constexpr PrJsHostClass kFontFaceRuleClass = ruleClass("CSSFontFaceRule", &kRuleClass);
constexpr PrJsHostClass kPageRuleClass = ruleClass("CSSPageRule", &kGroupingRuleClass);
constexpr PrJsHostClass kMarginRuleClass = ruleClass("CSSMarginRule", &kRuleClass);
constexpr PrJsHostClass kKeyframesRuleClass = ruleClass("CSSKeyframesRule", &kRuleClass, keyframesIndex);
constexpr PrJsHostClass kKeyframeRuleClass = ruleClass("CSSKeyframeRule", &kRuleClass);
constexpr PrJsHostClass kLayerBlockRuleClass = ruleClass("CSSLayerBlockRule", &kGroupingRuleClass);
constexpr PrJsHostClass kLayerStatementRuleClass = ruleClass("CSSLayerStatementRule", &kRuleClass);
constexpr PrJsHostClass kScopeRuleClass = ruleClass("CSSScopeRule", &kGroupingRuleClass);
constexpr PrJsHostClass kStartingStyleRuleClass = ruleClass("CSSStartingStyleRule", &kGroupingRuleClass);
constexpr PrJsHostClass kCounterStyleRuleClass = ruleClass("CSSCounterStyleRule", &kRuleClass);
constexpr PrJsHostClass kPropertyRuleClass = ruleClass("CSSPropertyRule", &kRuleClass);
constexpr PrJsHostClass kFontFeatureValuesRuleClass = ruleClass("CSSFontFeatureValuesRule", &kRuleClass);
constexpr PrJsHostClass kFontPaletteValuesRuleClass = ruleClass("CSSFontPaletteValuesRule", &kRuleClass);
constexpr PrJsHostClass kPositionTryRuleClass = ruleClass("CSSPositionTryRule", &kRuleClass);
constexpr PrJsHostClass kViewTransitionRuleClass = ruleClass("CSSViewTransitionRule", &kRuleClass);
constexpr PrJsHostClass kFunctionRuleClass = ruleClass("CSSFunctionRule", &kGroupingRuleClass);
constexpr PrJsHostClass kFunctionDeclarationsClass = ruleClass("CSSFunctionDeclarations", &kRuleClass);
constexpr PrJsHostClass kCustomMediaRuleClass = ruleClass("CSSCustomMediaRule", &kRuleClass);
constexpr PrJsHostClass kSupportsConditionRuleClass = ruleClass("CSSSupportsConditionRule", &kGroupingRuleClass);
constexpr PrJsHostClass kMixinRuleClass = ruleClass("CSSMixinRule", &kGroupingRuleClass);
constexpr PrJsHostClass kApplyBlockRuleClass = ruleClass("CSSApplyBlockRule", &kGroupingRuleClass);
constexpr PrJsHostClass kApplyStatementRuleClass = ruleClass("CSSApplyStatementRule", &kRuleClass);
constexpr PrJsHostClass kContentsBlockRuleClass = ruleClass("CSSContentsBlockRule", &kGroupingRuleClass);
constexpr PrJsHostClass kContentsStatementRuleClass = ruleClass("CSSContentsStatementRule", &kRuleClass);

// The class of a rule's wrapper, by the kind of rule (PrCssRuleKind).
constexpr const PrJsHostClass* PR_NONNULL kRuleClasses[PrCssRuleKind_Count] = {
    &kRuleClass,
    &kStyleRuleClass,
    &kImportRuleClass,
    &kNamespaceRuleClass,
    &kMediaRuleClass,
    &kSupportsRuleClass,
    &kContainerRuleClass,
    &kNestedDeclarationsClass,
    &kFontFaceRuleClass,
    &kPageRuleClass,
    &kMarginRuleClass,
    &kKeyframesRuleClass,
    &kKeyframeRuleClass,
    &kLayerBlockRuleClass,
    &kLayerStatementRuleClass,
    &kScopeRuleClass,
    &kStartingStyleRuleClass,
    &kCounterStyleRuleClass,
    &kPropertyRuleClass,
    &kFontFeatureValuesRuleClass,
    &kFontPaletteValuesRuleClass,
    &kPositionTryRuleClass,
    &kViewTransitionRuleClass,
    &kFunctionRuleClass,
    &kFunctionDeclarationsClass,
    &kCustomMediaRuleClass,
    &kSupportsConditionRuleClass,
    &kMixinRuleClass,
    &kApplyBlockRuleClass,
    &kApplyStatementRuleClass,
    &kContentsBlockRuleClass,
    &kContentsStatementRuleClass,
};

// An Owned's class: its owner's reference keeps it alive, and its root is its owner's.
constexpr PrJsHostClass ownedClass(PrStringView name, const PrJsHostClass* PR_NULLABLE parent = nullptr,
        bool (*PR_NULLABLE indexFn)(PrJsRealm*, void*, uint32_t, PrJsValue*) = nullptr) {
    return {
        .name = name,
        .parent = parent,
        .releaseFn = cssJsOwnedRelease,
        .rootFn = cssJsOwnedRoot,
        .indexFn = indexFn,
    };
}

bool ruleListIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out);
bool sheetListIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out);
bool mediaListIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out);
bool declarationIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out);

constexpr PrJsHostClass kRuleListClass = ownedClass("CSSRuleList", nullptr, ruleListIndex);
constexpr PrJsHostClass kSheetListClass = ownedClass("StyleSheetList", nullptr, sheetListIndex);
constexpr PrJsHostClass kMediaListClass = ownedClass("MediaList", nullptr, mediaListIndex);
constexpr PrJsHostClass kFeatureMapClass = ownedClass("CSSFontFeatureValuesMap");

// The declaration blocks' classes: CSSStyleDeclaration, and the interface of each kind of block, which derives from it.
constexpr PrJsHostClass kDeclarationClass = ownedClass("CSSStyleDeclaration", nullptr, declarationIndex);
constexpr PrJsHostClass kStylePropertiesClass = ownedClass("CSSStyleProperties", &kDeclarationClass, declarationIndex);
constexpr PrJsHostClass kFontFaceDescriptorsClass =
    ownedClass("CSSFontFaceDescriptors", &kDeclarationClass, declarationIndex);
constexpr PrJsHostClass kPageDescriptorsClass = ownedClass("CSSPageDescriptors", &kDeclarationClass, declarationIndex);
constexpr PrJsHostClass kPositionTryDescriptorsClass =
    ownedClass("CSSPositionTryDescriptors", &kDeclarationClass, declarationIndex);
constexpr PrJsHostClass kFunctionDescriptorsClass =
    ownedClass("CSSFunctionDescriptors", &kDeclarationClass, declarationIndex);

// ---------------------------------------------------------------------------------------------------------------------
// Values

PrCssJs* bindingOf(void* PR_NULLABLE context) {
    return static_cast<PrCssJs*>(context);
}

PrJsValue textValue(PrJsRealm* realm, PrStringView text) {
    return prJsString(prJsRealmHeap(realm), text);
}

bool resultText(PrJsCall* call, PrStringView text) {
    return prJsCallReturn(call, textValue(prJsCallRealm(call), text));
}

bool resultRaw(PrJsCall* call, PrRawString text) {
    PrJsValue value = textValue(prJsCallRealm(call), prRawStringView(&text));
    prRawStringReset(&text);
    return prJsCallReturn(call, value);
}

bool argText(PrJsCall* call, uint32_t index, PrStringView* out) {
    return prJsValueToString(prJsCallRealm(call), prJsCallArg(call, index), out);
}

// An unsigned long argument, 0 where it is undefined.
bool argIndex(PrJsCall* call, uint32_t index, uint32_t* out) {
    *out = 0;
    PrJsValue value = prJsCallArg(call, index);
    return prJsValueIsUndefined(value) || prJsValueToUint32(prJsCallRealm(call), value, out);
}

void* PR_NULLABLE self(PrJsCall* call, const PrJsHostClass* hostClass) {
    return prJsCallThisHandle(call, hostClass);
}

bool illegalInvocation(PrJsCall* call) {
    return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "Illegal invocation");
}

// The errors that the CSSOM's calls throw: a rule list's insertRule and deleteRule (cssom-1/#insert-a-css-rule,
// cssom-1/#remove-a-css-rule), a declaration block's setters (cssom-1/#dom-cssstyledeclaration-setproperty), and
// selectors that do not parse.
bool throwCssStatus(PrJsCall* call, PrStatus status) {
    PrStringView name = {};
    switch (status) {
        case PrStatus_OutOfRange:
            name = "IndexSizeError";
            break;
        case PrStatus_Syntax:
        case PrStatus_InvalidData:
            name = "SyntaxError";
            break;
        case PrStatus_NotAllowed:
            name = "HierarchyRequestError";
            break;
        case PrStatus_InvalidState:
            name = "InvalidStateError";
            break;
        case PrStatus_NotFound:
            name = "NotFoundError";
            break;
        case PrStatus_ReadOnly:
            name = "NoModificationAllowedError";
            break;
        default:
            PR_FATAL("a CSSOM call answered a status that the binding does not map");
    }
    return prWebIdlJsThrow(prJsCallRealm(call), name, "");
}

PrJsValue ruleValue(PrCssJs* binding, PrCssRule* PR_NULLABLE rule) {
    if (rule == nullptr)
        return prJsNull();
    return prJsObjectValue(prJsWrap(binding->realm, kRuleClasses[prCssRuleKind(rule)], rule));
}

PrJsValue sheetValue(PrCssJs* binding, PrCssStyleSheet* PR_NULLABLE sheet) {
    if (sheet == nullptr)
        return prJsNull();
    return prJsObjectValue(prJsWrap(binding->realm, &kSheetClass, sheet));
}

// The class of a declaration block's wrapper, by the interface of the block.
const PrJsHostClass* declarationClassOf(PrCssStyleDeclaration* declarations) {
    if (prCssStylePropertiesQuery(declarations) != nullptr)
        return &kStylePropertiesClass;
    if (prCssFontFaceDescriptorsQuery(declarations) != nullptr)
        return &kFontFaceDescriptorsClass;
    if (prCssPageDescriptorsQuery(declarations) != nullptr)
        return &kPageDescriptorsClass;
    if (prCssPositionTryDescriptorsQuery(declarations) != nullptr)
        return &kPositionTryDescriptorsClass;
    if (prCssFunctionDescriptorsQuery(declarations) != nullptr)
        return &kFunctionDescriptorsClass;
    return &kDeclarationClass;
}

// ---------------------------------------------------------------------------------------------------------------------
// Traits (js_binding.h)

// The objects of a rule interface: a rule of the class `Class`, cast to `T` by `Query`. An object that the rule owns
// holds a reference to it.
template <typename T, auto Query, const PrJsHostClass* Class>
struct RuleTraits {
    using Native = T*;
    static constexpr CssJsOwnerKind kOwnerKind = CssJsOwnerKind_Rule;
    static const PrJsHostClass* hostClass() {
        return Class;
    }
    static T* fromHandle(void* handle) {
        T* rule = Query(ruleOf(handle));
        PR_ASSERT(rule != nullptr);
        return rule;
    }
    static bool throwStatus(PrJsCall* call, PrStatus status) {
        return throwCssStatus(call, status);
    }
};

PrCssRule* PR_NULLABLE anyRule(PrCssRule* PR_NULLABLE rule) {
    return rule;
}

using AnyRuleTraits = RuleTraits<PrCssRule, anyRule, &kRuleClass>;
using GroupingRuleTraits = RuleTraits<PrCssGroupingRule, prCssGroupingRuleQuery, &kGroupingRuleClass>;
using ConditionRuleTraits = RuleTraits<PrCssConditionRule, prCssConditionRuleQuery, &kConditionRuleClass>;
using StyleRuleTraits = RuleTraits<PrCssStyleRule, prCssStyleRuleQuery, &kStyleRuleClass>;
using ImportRuleTraits = RuleTraits<PrCssImportRule, prCssImportRuleQuery, &kImportRuleClass>;
using NamespaceRuleTraits = RuleTraits<PrCssNamespaceRule, prCssNamespaceRuleQuery, &kNamespaceRuleClass>;
using MediaRuleTraits = RuleTraits<PrCssMediaRule, prCssMediaRuleQuery, &kMediaRuleClass>;
using SupportsRuleTraits = RuleTraits<PrCssSupportsRule, prCssSupportsRuleQuery, &kSupportsRuleClass>;
using ContainerRuleTraits = RuleTraits<PrCssContainerRule, prCssContainerRuleQuery, &kContainerRuleClass>;
using NestedDeclarationsTraits =
    RuleTraits<PrCssNestedDeclarations, prCssNestedDeclarationsQuery, &kNestedDeclarationsClass>;
using FontFaceRuleTraits = RuleTraits<PrCssFontFaceRule, prCssFontFaceRuleQuery, &kFontFaceRuleClass>;
using PageRuleTraits = RuleTraits<PrCssPageRule, prCssPageRuleQuery, &kPageRuleClass>;
using MarginRuleTraits = RuleTraits<PrCssMarginRule, prCssMarginRuleQuery, &kMarginRuleClass>;
using KeyframesRuleTraits = RuleTraits<PrCssKeyframesRule, prCssKeyframesRuleQuery, &kKeyframesRuleClass>;
using KeyframeRuleTraits = RuleTraits<PrCssKeyframeRule, prCssKeyframeRuleQuery, &kKeyframeRuleClass>;
using LayerBlockRuleTraits = RuleTraits<PrCssLayerBlockRule, prCssLayerBlockRuleQuery, &kLayerBlockRuleClass>;
using LayerStatementRuleTraits =
    RuleTraits<PrCssLayerStatementRule, prCssLayerStatementRuleQuery, &kLayerStatementRuleClass>;
using ScopeRuleTraits = RuleTraits<PrCssScopeRule, prCssScopeRuleQuery, &kScopeRuleClass>;
using CounterStyleRuleTraits = RuleTraits<PrCssCounterStyleRule, prCssCounterStyleRuleQuery, &kCounterStyleRuleClass>;
using PropertyRuleTraits = RuleTraits<PrCssPropertyRule, prCssPropertyRuleQuery, &kPropertyRuleClass>;
using FontFeatureValuesRuleTraits =
    RuleTraits<PrCssFontFeatureValuesRule, prCssFontFeatureValuesRuleQuery, &kFontFeatureValuesRuleClass>;
using FontPaletteValuesRuleTraits =
    RuleTraits<PrCssFontPaletteValuesRule, prCssFontPaletteValuesRuleQuery, &kFontPaletteValuesRuleClass>;
using PositionTryRuleTraits = RuleTraits<PrCssPositionTryRule, prCssPositionTryRuleQuery, &kPositionTryRuleClass>;
using ViewTransitionRuleTraits =
    RuleTraits<PrCssViewTransitionRule, prCssViewTransitionRuleQuery, &kViewTransitionRuleClass>;
using FunctionRuleTraits = RuleTraits<PrCssFunctionRule, prCssFunctionRuleQuery, &kFunctionRuleClass>;
using FunctionDeclarationsTraits =
    RuleTraits<PrCssFunctionDeclarations, prCssFunctionDeclarationsQuery, &kFunctionDeclarationsClass>;
using CustomMediaRuleTraits = RuleTraits<PrCssCustomMediaRule, prCssCustomMediaRuleQuery, &kCustomMediaRuleClass>;
using SupportsConditionRuleTraits =
    RuleTraits<PrCssSupportsConditionRule, prCssSupportsConditionRuleQuery, &kSupportsConditionRuleClass>;
using MixinRuleTraits = RuleTraits<PrCssMixinRule, prCssMixinRuleQuery, &kMixinRuleClass>;
using ApplyBlockRuleTraits = RuleTraits<PrCssApplyBlockRule, prCssApplyBlockRuleQuery, &kApplyBlockRuleClass>;
using ApplyStatementRuleTraits =
    RuleTraits<PrCssApplyStatementRule, prCssApplyStatementRuleQuery, &kApplyStatementRuleClass>;

// A rule that a call returns, of any interface, or null.
template <typename T>
struct RuleResult {
    using Native = T*;
    static PrJsValue toValue(void* PR_NULLABLE context, T* PR_NULLABLE rule) {
        return ruleValue(bindingOf(context), PR_POINTER_CAST(PrCssRule*, rule));
    }
};

// The objects of StyleSheet, or of CSSStyleSheet, which every sheet is.
template <const PrJsHostClass* Class>
struct SheetTraits {
    using Native = PrCssStyleSheet*;
    static constexpr CssJsOwnerKind kOwnerKind = CssJsOwnerKind_Sheet;
    static const PrJsHostClass* hostClass() {
        return Class;
    }
    static PrCssStyleSheet* fromHandle(void* handle) {
        return sheetOf(handle);
    }
    static bool throwStatus(PrJsCall* call, PrStatus status) {
        return throwCssStatus(call, status);
    }
    static PrJsValue toValue(void* PR_NULLABLE context, PrCssStyleSheet* PR_NULLABLE sheet) {
        return sheetValue(bindingOf(context), sheet);
    }
};

using StyleSheetTraits = SheetTraits<&kStyleSheetClass>;
using CssStyleSheetTraits = SheetTraits<&kSheetClass>;

// The objects of an Owned's class, of type `T`.
template <typename T, const PrJsHostClass* Class>
struct OwnedTraits {
    using Native = T*;
    static const PrJsHostClass* hostClass() {
        return Class;
    }
    static T* fromHandle(void* handle) {
        return static_cast<T*>(cssJsOwnedOf(handle)->object);
    }
    static bool throwStatus(PrJsCall* call, PrStatus status) {
        return throwCssStatus(call, status);
    }
};

using RuleListTraits = OwnedTraits<PrCssRuleList, &kRuleListClass>;
using SheetListTraits = OwnedTraits<PrCssStyleSheetList, &kSheetListClass>;
using MediaListTraits = OwnedTraits<PrCssMediaList, &kMediaListClass>;
using FeatureMapTraits = OwnedTraits<PrCssFontFeatureValuesMap, &kFeatureMapClass>;
using DeclarationTraits = OwnedTraits<PrCssStyleDeclaration, &kDeclarationClass>;

// Supplies DomJsTraits with the DOM binding of a member's context (dom_js_binding.h).
struct CssDom {
    static PrDomJs* dom(void* PR_NULLABLE context) {
        return bindingOf(context)->dom;
    }
};

using NodeTraits = DomJsNodeTraits<CssDom>;
using ElementTraits = DomJsElementTraits<CssDom>;

// The [SameObject] object that a sheet or a rule owns, `Get` of it, of the class `Result`, which the owner's wrapper
// keeps as its internal value `Internal`. A declaration block's class is its interface's.
template <typename Traits, auto Get, uint32_t Internal, const PrJsHostClass* Result>
bool ownedGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = self(call, Traits::hostClass());
    if (handle == nullptr)
        return false;
    void* object = PR_POINTER_CAST(void*, Get(Traits::fromHandle(handle)));
    const PrJsHostClass* hostClass = Result;
    if constexpr (Result == &kDeclarationClass)
        hostClass = declarationClassOf(static_cast<PrCssStyleDeclaration*>(object));
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, cssJsSameOwned(wrapper, Internal, hostClass, object, handle, Traits::kOwnerKind));
}

// A [SameObject, PutForwards=cssText] style attribute, and a [SameObject, PutForwards=mediaText] media attribute.
template <typename Traits, auto Get>
constexpr PrJsMember styleAttribute() {
    return jsAttribute("style", ownedGet<Traits, Get, kInternalStyle, &kDeclarationClass>,
        jsPutForwards<ownedGet<Traits, Get, kInternalStyle, &kDeclarationClass>, "cssText">);
}

template <typename Traits, auto Get>
constexpr PrJsMember mediaAttribute() {
    return jsAttribute("media", ownedGet<Traits, Get, kInternalMedia, &kMediaListClass>,
        jsPutForwards<ownedGet<Traits, Get, kInternalMedia, &kMediaListClass>, "mediaText">);
}

// The text of a string that a C function returns or writes, which is an owned string or a view, and its release.
PrStringView itemText(const PrRawString& text) {
    return prRawStringView(&text);
}

PrStringView itemText(PrStringView text) {
    return text;
}

void itemReset(PrRawString* text) {
    prRawStringReset(text);
}

void itemReset(PrStringView* text) {
    (void)text;
}

// The type of the items that a function of an object writes, as `uint32_t write(object, items, capacity)`.
template <typename T, typename Item>
Item writtenItem(uint32_t (*write)(const T*, Item* PR_NULLABLE, uint32_t));

// An array of the strings that `Write` writes of the receiver, frozen if `Frozen` (webidl/#js-frozen-array).
template <typename Traits, auto Write, bool Frozen>
bool stringsGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = self(call, Traits::hostClass());
    if (handle == nullptr)
        return false;
    typename Traits::Native object = Traits::fromHandle(handle);
    PrJsRealm* realm = prJsCallRealm(call);
    RawArray<decltype(writtenItem(Write))> items{};
    items.resize(Write(object, nullptr, 0));
    Write(object, items.data, items.count);
    PrJsObject* array = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < items.count; ++i) {
        prJsArrayPush(array, textValue(realm, itemText(items.data[i])));
        itemReset(&items.data[i]);
    }
    items.reset();
    return (!Frozen || prJsObjectFreeze(realm, array)) && prJsCallReturn(call, prJsObjectValue(array));
}

// ---------------------------------------------------------------------------------------------------------------------
// MediaList (cssom-1/#the-medialist-interface)

bool mediaListIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
    PrCssMediaList* list = MediaListTraits::fromHandle(handle);
    if (index >= prCssMediaListLength(list))
        return false;
    PrRawString text = prCssMediaListQueryAt(list, index);
    *out = textValue(realm, prRawStringView(&text));
    prRawStringReset(&text);
    return true;
}

// cssom-1/#dom-medialist-item: the media query at `index`, or null past the last.
bool mediaListItem(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = self(call, &kMediaListClass);
    uint32_t index = 0;
    if (handle == nullptr || !prJsValueToUint32(prJsCallRealm(call), prJsCallArg(call, 0), &index))
        return false;
    PrJsValue item = prJsNull();
    mediaListIndex(prJsCallRealm(call), handle, index, &item);
    return prJsCallReturn(call, item);
}

// ---------------------------------------------------------------------------------------------------------------------
// StyleSheet and CSSStyleSheet (cssom-1/#the-stylesheet-interface, cssom-1/#the-cssstylesheet-interface)

// cssom-1/#dom-stylesheet-type: every sheet here is a CSS style sheet.
bool sheetType(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return self(call, &kStyleSheetClass) != nullptr && resultText(call, "text/css");
}

// cssom-1/#dom-cssstylesheet-cssstylesheet, whose sheet's constructor document is the global's document. The members of
// CSSStyleSheetInit (cssom-1/#dictdef-cssstylesheetinit) are read in lexicographic order.
bool sheetConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "CSSStyleSheet must be called with new");
    PrCssStyleSheetInit init = prCssStyleSheetInitDefault();
    PrJsValue options = prJsCallArg(call, 0);
    if (!prJsValueIsUndefined(options) && !prJsValueIsNull(options)) {
        if (prJsValueObject(options) == nullptr)
            return prJsThrowError(realm, PrJsErrorKind_TypeError, "the options are not a dictionary");
        PrJsValue baseUrl = prJsUndefined();
        PrJsValue disabled = prJsUndefined();
        PrJsValue media = prJsUndefined();
        if (!prJsValueProperty(realm, options, "baseURL", &baseUrl) ||
                (!prJsValueIsUndefined(baseUrl) && !prJsValueToString(realm, baseUrl, &init.baseUrl)) ||
                !prJsValueProperty(realm, options, "disabled", &disabled) || !prJsValueProperty(realm, options, "media", &media))
            return false;
        init.disabled = prJsValueToBoolean(disabled);
        // (MediaList or DOMString) media: a list if the value is one (webidl/#js-union).
        if (void* handle = prJsValueHandle(media, &kMediaListClass))
            init.media.mediaList = MediaListTraits::fromHandle(handle);
        else if (!prJsValueIsUndefined(media) && !prJsValueToString(realm, media, &init.media.string))
            return false;
    }
    PrCssStyleSheet* sheet = nullptr;
    if (prCssStyleSheetCreate(prDomJsGlobalDocument(binding->dom), &init, &sheet) != PrStatus_Ok)
        return prWebIdlJsThrow(realm, "NotAllowedError", "");
    prJsCallReturn(call, sheetValue(binding, sheet));
    prCssStyleSheetRelease(sheet);
    return true;
}

// cssom-1/#dom-cssstylesheet-replacesync: a sheet that script did not construct, or one that an @import is loading,
// throws a NotAllowedError.
bool sheetReplaceSync(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssStyleSheet* sheet = static_cast<PrCssStyleSheet*>(self(call, &kSheetClass));
    PrStringView text = {};
    if (sheet == nullptr || !argText(call, 0, &text))
        return false;
    PrStatus status = prCssStyleSheetReplaceSync(sheet, text);
    if (status == PrStatus_NotAllowed)
        return prWebIdlJsThrow(prJsCallRealm(call), "NotAllowedError", "");
    return status == PrStatus_Ok || throwCssStatus(call, status);
}

// cssom-1/#dom-cssstylesheet-replace. The text is parsed at the call, so no change waits on it, and the promise settles
// with the sheet. An operation that returns a promise rejects it rather than throw (webidl/#es-operations).
bool sheetReplace(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsObject* promise = prJsObjectCreatePromise(realm);
    PrCssStyleSheet* sheet = static_cast<PrCssStyleSheet*>(self(call, &kSheetClass));
    PrStringView text = {};
    if (sheet == nullptr || !argText(call, 0, &text))
        prJsPromiseReject(realm, promise, prJsExceptionTake(prJsRealmHeap(realm)));
    else if (prCssStyleSheetReplaceSync(sheet, text) != PrStatus_Ok)
        prJsPromiseReject(realm, promise, prWebIdlJsDomException(realm, "NotAllowedError", ""));
    else if (!prJsPromiseResolve(realm, promise, prJsCallThis(call)))
        return false;
    return prJsCallReturn(call, prJsObjectValue(promise));
}

bool sheetInsertRule(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssStyleSheet* sheet = static_cast<PrCssStyleSheet*>(self(call, &kSheetClass));
    PrStringView text = {};
    uint32_t index = 0;
    if (sheet == nullptr || !argText(call, 0, &text) || !argIndex(call, 1, &index))
        return false;
    uint32_t inserted = 0;
    PrStatus status = prCssStyleSheetInsertRule(sheet, text, index, &inserted);
    return status == PrStatus_Ok ? prJsCallReturn(call, prJsNumber(inserted)) : throwCssStatus(call, status);
}

// deleteRule, and the legacy removeRule (cssom-1/#dom-cssstylesheet-removerule), whose index is optional.
bool sheetDeleteRule(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssStyleSheet* sheet = static_cast<PrCssStyleSheet*>(self(call, &kSheetClass));
    uint32_t index = 0;
    if (sheet == nullptr || !argIndex(call, 0, &index))
        return false;
    PrStatus status = prCssStyleSheetDeleteRule(sheet, index);
    return status == PrStatus_Ok || throwCssStatus(call, status);
}

// cssom-1/#dom-cssstylesheet-addrule. The selector and the style are "undefined" where they are not given, and the rule
// goes at the end without an index.
bool sheetAddRule(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssStyleSheet* sheet = static_cast<PrCssStyleSheet*>(self(call, &kSheetClass));
    PrStringView selector = {};
    PrStringView style = {};
    uint32_t index = 0;
    bool indexGiven = !prJsValueIsUndefined(prJsCallArg(call, 2));
    if (sheet == nullptr || !argText(call, 0, &selector) || !argText(call, 1, &style) || !argIndex(call, 2, &index))
        return false;
    int32_t added = 0;
    PrStatus status = prCssStyleSheetAddRule(sheet, selector, style, indexGiven ? &index : nullptr, &added);
    return status == PrStatus_Ok ? prJsCallReturn(call, prJsNumber(added)) : throwCssStatus(call, status);
}

// ---------------------------------------------------------------------------------------------------------------------
// CSSRuleList and StyleSheetList (cssom-1/#the-cssrulelist-interface, cssom-1/#the-stylesheetlist-interface)

bool ruleListIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
    (void)realm;
    PrCssRule* rule = prCssRuleListRuleAt(RuleListTraits::fromHandle(handle), index);
    if (rule == nullptr)
        return false;
    *out = ruleValue(cssJsOwnedOf(handle)->binding, rule);
    return true;
}

bool sheetListIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
    (void)realm;
    PrCssStyleSheet* sheet = prCssStyleSheetListStyleSheetAt(SheetListTraits::fromHandle(handle), index);
    if (sheet == nullptr)
        return false;
    *out = sheetValue(cssJsOwnedOf(handle)->binding, sheet);
    return true;
}

// item(index) of a list, by its class's indexed properties: the item at `index`, or null past the last.
template <const PrJsHostClass* Class>
bool listItem(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    void* handle = self(call, Class);
    uint32_t index = 0;
    if (handle == nullptr || !prJsValueToUint32(realm, prJsCallArg(call, 0), &index))
        return false;
    PrJsValue item = prJsNull();
    Class->indexFn(realm, handle, index, &item);
    return prJsCallReturn(call, item);
}

// The document or the shadow root that a value is the wrapper of, as DocumentOrShadowRoot's members take it. Each is
// null for any other value.
struct DocumentOrShadowRoot {
    PrDomNode* PR_NULLABLE node;
    PrDomDocument* PR_NULLABLE document;
    PrDomShadowRoot* PR_NULLABLE shadow;
};

DocumentOrShadowRoot documentOrShadowRoot(PrJsValue value) {
    DocumentOrShadowRoot root = {.node = prDomJsNodeFromValue(value)};
    PrDomEventTarget* target = root.node != nullptr ? prDomNodeAsEventTarget(root.node) : nullptr;
    root.document = prDomDocumentQuery(target);
    root.shadow = prDomShadowRootQuery(target);
    if (root.document == nullptr && root.shadow == nullptr)
        root.node = nullptr;
    return root;
}

// cssom-1/#dom-documentorshadowroot-stylesheets: a [SameObject] list of the document's or the shadow root's sheets.
bool nodeStyleSheets(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    if (prJsCallThisHandle(call, &kDomJsNodeClass) == nullptr)
        return false;
    DocumentOrShadowRoot root = documentOrShadowRoot(prJsCallThis(call));
    if (root.node == nullptr)
        return illegalInvocation(call);
    PrCssStyleSheetList* list = nullptr;
    if (root.document != nullptr)
        list = prCssDocumentStyleSheets(root.document);
    else
        list = prCssShadowRootStyleSheets(root.shadow);
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, cssJsSameOwned(wrapper, kInternalStyleSheets, &kSheetListClass, list,
        root.node, CssJsOwnerKind_Node));
}

// ---------------------------------------------------------------------------------------------------------------------
// The rules' own members

// css-conditional-5/#dom-csscontainerrule-conditions: a frozen array of CSSContainerCondition dictionaries.
bool containerConditions(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = self(call, &kContainerRuleClass);
    if (handle == nullptr)
        return false;
    PrCssContainerRule* rule = ContainerRuleTraits::fromHandle(handle);
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(realm);
    RawArray<PrCssContainerCondition> items{};
    items.resize(prCssContainerRuleConditions(rule, nullptr, 0));
    prCssContainerRuleConditions(rule, items.data, items.count);
    PrJsObject* array = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < items.count; ++i) {
        PrJsObject* condition = prJsObjectCreateInheriting(heap, prJsRealmObjectPrototype(realm));
        prJsObjectDefine(heap, condition, "name", textValue(realm, prRawStringView(&items.data[i].name)),
            PrJsAttribute_All);
        prJsObjectDefine(heap, condition, "query", textValue(realm, prRawStringView(&items.data[i].query)),
            PrJsAttribute_All);
        prJsArrayPush(array, prJsObjectValue(condition));
        prCssContainerConditionReset(&items.data[i]);
    }
    items.reset();
    return prJsObjectFreeze(realm, array) && prJsCallReturn(call, prJsObjectValue(array));
}

// cssom-1/#dom-cssmarginrule-name
PrStringView marginRuleName(PrCssMarginRule* rule) {
    return prCssMarginName(prCssMarginRuleMargin(rule));
}

bool keyframesIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
    (void)realm;
    PrCssKeyframesRule* rule = KeyframesRuleTraits::fromHandle(handle);
    PrCssKeyframeRule* keyframe = prCssKeyframesRuleKeyframeRuleAt(rule, index);
    if (keyframe == nullptr)
        return false;
    *out = prJsObjectValue(prJsWrap(realm, &kKeyframeRuleClass, keyframe));
    return true;
}

// A rule's parameters (css-mixins-1/#dictdef-functionparameter), which `Write` writes: an array of FunctionParameter
// dictionaries.
template <typename Traits, auto Write>
bool getParameters(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = self(call, Traits::hostClass());
    if (handle == nullptr)
        return false;
    typename Traits::Native rule = Traits::fromHandle(handle);
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(realm);
    RawArray<PrCssFunctionParameter> items{};
    items.resize(Write(rule, nullptr, 0));
    Write(rule, items.data, items.count);
    PrJsObject* array = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < items.count; ++i) {
        PrCssFunctionParameter* item = &items.data[i];
        PrJsObject* parameter = prJsObjectCreateInheriting(heap, prJsRealmObjectPrototype(realm));
        prJsObjectDefine(heap, parameter, "name", textValue(realm, prRawStringView(&item->name)), PrJsAttribute_All);
        prJsObjectDefine(heap, parameter, "type", textValue(realm, prRawStringView(&item->type)), PrJsAttribute_All);
        if (!prRawStringIsNull(&item->defaultValue)) {
            prJsObjectDefine(heap, parameter, "defaultValue",
                textValue(realm, prRawStringView(&item->defaultValue)), PrJsAttribute_All);
        }
        prJsArrayPush(array, prJsObjectValue(parameter));
        prCssFunctionParameterReset(item);
    }
    items.reset();
    return prJsCallReturn(call, prJsObjectValue(array));
}

// mediaqueries-5/#dom-csscustommediarule-query: a MediaList, which the rule keeps, or a boolean.
bool customMediaQuery(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = self(call, &kCustomMediaRuleClass);
    if (handle == nullptr)
        return false;
    PrCssMediaListOrBoolean query = prCssCustomMediaRuleQueryValue(CustomMediaRuleTraits::fromHandle(handle));
    if (query.mediaList == nullptr)
        return prJsCallReturn(call, prJsBool(query.boolean));
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, cssJsSameOwned(wrapper, kInternalMedia, &kMediaListClass, query.mediaList,
        handle, CssJsOwnerKind_Rule));
}

// ---------------------------------------------------------------------------------------------------------------------
// CSSFontFeatureValuesMap (css-fonts-4/#cssfontfeaturevaluesmap), a maplike<CSSOMString, sequence<unsigned long>>

// An array of the unsigned longs that `write` writes.
template <typename Write>
PrJsObject* valuesArray(PrJsRealm* realm, Write write) {
    RawArray<uint32_t> items{};
    items.resize(write(nullptr, 0));
    write(items.data, items.count);
    PrJsObject* array = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < items.count; ++i)
        prJsArrayPush(array, prJsNumber(items.data[i]));
    items.reset();
    return array;
}

PrCssFontFeatureValuesMap* PR_NULLABLE mapThis(PrJsCall* call) {
    void* handle = self(call, &kFeatureMapClass);
    return handle != nullptr ? FeatureMapTraits::fromHandle(handle) : nullptr;
}

// The map's backing map (webidl/#dfn-map-entries), from each name to an array of its values.
PrJsObject* mapSync(PrJsRealm* realm, PrJsObject* wrapper, PrCssFontFeatureValuesMap* map) {
    PrJsObject* backing = jsBacking(wrapper, kInternalFeatureBacking, true);
    RawArray<PrJsValue> keys = {};
    RawArray<PrJsValue> values = {};
    for (uint32_t index = 0; index < prCssFontFeatureValuesMapSize(map); ++index) {
        keys.push(textValue(realm, prCssFontFeatureValuesMapKeyAt(map, index)));
        values.push(prJsObjectValue(valuesArray(realm, [&](uint32_t* PR_NULLABLE out, uint32_t capacity) {
            return prCssFontFeatureValuesMapValueAt(map, index, out, capacity);
        })));
    }
    prJsCollectionAssign(backing, keys.data, values.data, keys.count);
    keys.reset();
    values.reset();
    return backing;
}

PrJsObject* PR_NULLABLE mapBacking(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssFontFeatureValuesMap* map = mapThis(call);
    if (map == nullptr)
        return nullptr;
    return mapSync(prJsCallRealm(call), prJsCallThisWrapper(call), map);
}

bool mapGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssFontFeatureValuesMap* map = mapThis(call);
    PrStringView key = {};
    if (map == nullptr || !argText(call, 0, &key))
        return false;
    if (!prCssFontFeatureValuesMapHas(map, key))
        return prJsCallReturn(call, prJsUndefined());
    PrJsObject* values = valuesArray(prJsCallRealm(call), [&](uint32_t* PR_NULLABLE out, uint32_t capacity) {
        return prCssFontFeatureValuesMapGet(map, key, out, capacity);
    });
    return prJsCallReturn(call, prJsObjectValue(values));
}

// css-fonts-4/#dom-cssfontfeaturevaluesmap-set, whose values are (unsigned long or sequence<unsigned long>).
bool mapSet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssFontFeatureValuesMap* map = mapThis(call);
    PrStringView key = {};
    if (map == nullptr || !argText(call, 0, &key))
        return false;
    struct Values {
        PrJsRealm* realm;
        RawArray<uint32_t> items;
    } values = {realm, {}};
    // values: (unsigned long or sequence<unsigned long>).
    auto each = [](void* PR_NULLABLE data, PrJsValue value) {
        Values* at = static_cast<Values*>(data);
        uint32_t number = 0;
        if (!prJsValueToUint32(at->realm, value, &number))
            return false;
        at->items.push(number);
        return true;
    };
    PrJsValue given = prJsCallArg(call, 1);
    bool sequence = false;
    bool ok = webIdlJsUnionSequence(realm, given, each, &values, &sequence);
    if (ok && !sequence) {
        uint32_t number = 0;
        ok = prJsValueToUint32(realm, given, &number);
        values.items.push(number);
    }
    if (ok) {
        prCssFontFeatureValuesMapSet(map, key, values.items.data, values.items.count);
        mapSync(realm, prJsCallThisWrapper(call), map);
    }
    values.items.reset();
    return ok && prJsCallReturn(call, prJsCallThis(call));
}

bool mapDelete(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssFontFeatureValuesMap* map = mapThis(call);
    PrStringView key = {};
    if (map == nullptr || !argText(call, 0, &key))
        return false;
    bool deleted = prCssFontFeatureValuesMapDelete(map, key);
    mapSync(prJsCallRealm(call), prJsCallThisWrapper(call), map);
    return prJsCallReturn(call, prJsBool(deleted));
}

bool mapClear(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssFontFeatureValuesMap* map = mapThis(call);
    if (map == nullptr)
        return false;
    prCssFontFeatureValuesMapClear(map);
    mapSync(prJsCallRealm(call), prJsCallThisWrapper(call), map);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// CSSStyleDeclaration (cssom-1/#the-cssstyledeclaration-interface)

PrCssStyleDeclaration* PR_NULLABLE thisDeclaration(PrJsCall* call) {
    void* handle = self(call, &kDeclarationClass);
    return handle != nullptr ? DeclarationTraits::fromHandle(handle) : nullptr;
}

// A declaration's name as script sees it, which takes the name's strings.
PrJsValue declarationNameValue(PrJsRealm* realm, PrCssDeclarationName* name) {
    PrStringView text = prRawStringView(&name->author);
    if (name->property != PrCssProperty_Count)
        text = prCssPropertyName(name->property);
    else if (name->descriptor != PrCssDescriptor_None)
        text = prCssDescriptorName(name->descriptor);
    PrJsValue value = textValue(realm, text);
    prCssDeclarationNameReset(name);
    return value;
}

// The names of the block's declarations, which are its indexed properties.
bool declarationIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
    PrCssStyleDeclaration* declarations = DeclarationTraits::fromHandle(handle);
    if (index >= prCssStyleDeclarationLength(declarations))
        return false;
    PrCssDeclarationName name = {};
    prCssStyleDeclarationNameAt(declarations, index, &name);
    *out = declarationNameValue(realm, &name);
    return true;
}

// cssom-1/#dom-cssstyledeclaration-item: the empty string past the last declaration.
bool declarationItem(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    void* handle = self(call, &kDeclarationClass);
    uint32_t index = 0;
    if (handle == nullptr || !prJsValueToUint32(realm, prJsCallArg(call, 0), &index))
        return false;
    PrJsValue item = textValue(realm, "");
    declarationIndex(realm, handle, index, &item);
    return prJsCallReturn(call, item);
}

// getPropertyValue, getPropertyPriority and removeProperty.
enum {
    PropertyMethod_GetValue,
    PropertyMethod_GetPriority,
    PropertyMethod_Remove,
};
typedef uint8_t PropertyMethod;

// The method `Method`, which answers the empty string for a name that the block takes no declaration of.
template <PropertyMethod Method>
bool propertyMethod(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssStyleDeclaration* declarations = thisDeclaration(call);
    PrStringView text = {};
    if (declarations == nullptr || !argText(call, 0, &text))
        return false;
    PrCssDeclarationName name = {};
    if (!prCssStyleDeclarationNameFromText(declarations, text, &name))
        return resultText(call, "");
    bool ok = true;
    if (Method == PropertyMethod_GetValue) {
        ok = resultRaw(call, prCssStyleDeclarationGetPropertyValue(declarations, &name));
    } else if (Method == PropertyMethod_GetPriority) {
        ok = resultText(call, prCssStyleDeclarationIsImportant(declarations, &name) ? "important" : "");
    } else {
        PrRawString removed = {};
        PrStatus status = prCssStyleDeclarationRemoveProperty(declarations, &name, &removed);
        ok = status == PrStatus_Ok ? resultRaw(call, removed) : throwCssStatus(call, status);
    }
    prCssDeclarationNameReset(&name);
    return ok;
}

// Throws for a setter's status. A value that the declaration does not take changes nothing and throws nothing
// (cssom-1/#dom-cssstyledeclaration-setproperty).
bool setStatus(PrJsCall* call, PrStatus status) {
    return status == PrStatus_Ok || status == PrStatus_InvalidData || throwCssStatus(call, status);
}

// A [LegacyNullToEmptyString] argument's text.
bool argNullToEmpty(PrJsCall* call, uint32_t index, PrStringView* out) {
    PrJsValue value = prJsCallArg(call, index);
    if (prJsValueIsNull(value)) {
        *out = "";
        return true;
    }
    return prJsValueToString(prJsCallRealm(call), value, out);
}

// cssom-1/#dom-cssstyledeclaration-setproperty. A priority that is neither empty nor "important", or a name that the
// block takes no declaration of, changes nothing.
bool declarationSetProperty(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssStyleDeclaration* declarations = thisDeclaration(call);
    PrStringView text = {};
    PrStringView value = {};
    PrStringView priority = "";
    if (declarations == nullptr || !argText(call, 0, &text) || !argNullToEmpty(call, 1, &value) ||
            (!prJsValueIsUndefined(prJsCallArg(call, 2)) && !argNullToEmpty(call, 2, &priority)))
        return false;
    bool important = prAsciiEqualsFold(priority, "important");
    PrCssDeclarationName name = {};
    if ((!important && priority.size != 0) || !prCssStyleDeclarationNameFromText(declarations, text, &name))
        return true;
    PrStatus status = prCssStyleDeclarationSetProperty(declarations, &name, value, important);
    prCssDeclarationNameReset(&name);
    return setStatus(call, status);
}

// The attribute of a property (cssom-1/#dom-cssstyleproperties-camel-cased-attribute), whose context is the property.
bool propertyGet(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssStyleDeclaration* declarations = thisDeclaration(call);
    if (declarations == nullptr)
        return false;
    PrCssDeclarationName name = prCssDeclarationNameFromProperty(*static_cast<const PrCssProperty*>(context));
    return resultRaw(call, prCssStyleDeclarationGetPropertyValue(declarations, &name));
}

// The setter, which is setProperty() with no priority, and is [LegacyNullToEmptyString].
bool propertySet(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssStyleDeclaration* declarations = thisDeclaration(call);
    PrStringView value = {};
    if (declarations == nullptr || !argNullToEmpty(call, 0, &value))
        return false;
    PrCssDeclarationName name = prCssDeclarationNameFromProperty(*static_cast<const PrCssProperty*>(context));
    return setStatus(call, prCssStyleDeclarationSetProperty(declarations, &name, value, false));
}

// The attribute of a descriptor, whose context is the descriptor's name, which the block resolves.
bool descriptorGet(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssStyleDeclaration* declarations = thisDeclaration(call);
    if (declarations == nullptr)
        return false;
    PrCssDeclarationName name = {};
    if (!prCssStyleDeclarationNameFromText(declarations, *static_cast<const PrStringView*>(context), &name))
        return resultText(call, "");
    bool ok = resultRaw(call, prCssStyleDeclarationGetPropertyValue(declarations, &name));
    prCssDeclarationNameReset(&name);
    return ok;
}

bool descriptorSet(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssStyleDeclaration* declarations = thisDeclaration(call);
    PrStringView value = {};
    if (declarations == nullptr || !argNullToEmpty(call, 0, &value))
        return false;
    PrCssDeclarationName name = {};
    if (!prCssStyleDeclarationNameFromText(declarations, *static_cast<const PrStringView*>(context), &name))
        return true;
    PrStatus status = prCssStyleDeclarationSetProperty(declarations, &name, value, false);
    prCssDeclarationNameReset(&name);
    return setStatus(call, status);
}

// The properties, each the context of its attributes.
struct Properties {
    PrCssProperty values[PrCssProperty_Count];
};

constexpr Properties kProperties = [] {
    Properties properties = {};
    for (uint32_t i = 0; i < uint32_t(PrCssProperty_Count); ++i)
        properties.values[i] = PrCssProperty(i);
    return properties;
}();

// css-fonts-5/#cssfontfacedescriptors
constexpr PrStringView kFontFaceDescriptors[] = {
    "ascent-override", "descent-override", "font-display", "font-family", "font-feature-settings",
    "font-language-override", "font-named-instance", "font-size", "font-stretch", "font-style",
    "font-variation-settings", "font-weight", "font-width", "line-gap-override", "size-adjust", "src",
    "subscript-position-override", "subscript-size-override", "superscript-position-override",
    "superscript-size-override", "unicode-range",
};

// cssom-1/#csspagedescriptors
constexpr PrStringView kPageDescriptors[] = {
    "bleed", "margin", "margin-bottom", "margin-left", "margin-right", "margin-top", "marks", "page-orientation", "size",
};

// css-anchor-position-1/#csspositiontrydescriptors
constexpr PrStringView kPositionTryDescriptors[] = {
    "align-self", "block-size", "bottom", "height", "inline-size", "inset", "inset-block", "inset-block-end",
    "inset-block-start", "inset-inline", "inset-inline-end", "inset-inline-start", "justify-self", "left", "margin",
    "margin-block", "margin-block-end", "margin-block-start", "margin-bottom", "margin-inline", "margin-inline-end",
    "margin-inline-start", "margin-left", "margin-right", "margin-top", "max-block-size", "max-height",
    "max-inline-size", "max-width", "min-block-size", "min-height", "min-inline-size", "min-width", "place-self",
    "position-anchor", "position-area", "right", "top", "width",
};

// css-mixins-1/#cssfunctiondescriptors
constexpr PrStringView kFunctionDescriptors[] = {"result"};

// cssom-1/#css-property-to-idl-attribute. If `lowercaseFirst` is set, it drops the leading dash.
uint32_t idlAttributeName(PrStringView property, bool lowercaseFirst, char* out, uint32_t capacity) {
    uint32_t size = 0;
    bool upper = false;
    for (size_t i = lowercaseFirst ? 1 : 0; i < property.size && size < capacity; ++i) {
        if (property.data[i] == '-') {
            upper = true;
            continue;
        }
        out[size++] = upper ? prAsciiUpper(property.data[i]) : property.data[i];
        upper = false;
    }
    return size;
}

// Defines the attributes of the name `name` on the interface: the dashed attribute, the camel-cased attribute of a name
// with a dash, and the webkit-cased attribute of a -webkit- name (cssom-1/#dom-cssstyleproperties-dashed-attribute,
// cssom-1/#dom-cssstyleproperties-webkit-cased-attribute).
void defineAttributes(PrJsRealm* realm, PrStringView interface, PrStringView name, PrJsNativeFn getter,
        PrJsNativeFn setter, const void* context) {
    char camel[64];
    char webkit[64];
    PrJsMember members[3] = {jsAttribute(name, getter, setter)};
    uint32_t count = 1;
    if (prMemFind(name.data, '-', name.size) != nullptr) {
        uint32_t size = idlAttributeName(name, false, camel, uint32_t(sizeof(camel)));
        members[count++] = jsAttribute({camel, size}, getter, setter);
    }
    if (prStringStartsWith(name, "-webkit-")) {
        uint32_t size = idlAttributeName(name, true, webkit, uint32_t(sizeof(webkit)));
        members[count++] = jsAttribute({webkit, size}, getter, setter);
    }
    prJsRealmExtendClass(realm, interface, members, count, const_cast<void*>(context));
}

// The descriptors interfaces, each with the names of its descriptors.
struct DescriptorList {
    PrStringView interface;
    const PrStringView* names;
    uint32_t count;
};

constexpr DescriptorList kDescriptorLists[] = {
    {"CSSFontFaceDescriptors", kFontFaceDescriptors, countOf(kFontFaceDescriptors)},
    {"CSSPageDescriptors", kPageDescriptors, countOf(kPageDescriptors)},
    {"CSSPositionTryDescriptors", kPositionTryDescriptors, countOf(kPositionTryDescriptors)},
    {"CSSFunctionDescriptors", kFunctionDescriptors, countOf(kFunctionDescriptors)},
};

// ---------------------------------------------------------------------------------------------------------------------
// Element's style and sheet, and its geometry (cssom-1/#elementcssinlinestyle, cssom-view-1)

PrDomElement* PR_NULLABLE thisElement(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kDomJsElementClass);
    return handle != nullptr ? prDomElementQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

// Element.style and Element.attributeStyleMap (css-typed-om-1/#dom-elementcssinlinestyle-attributestylemap): the
// declarations of the element's style attribute, as a [SameObject] CSSStyleProperties or StylePropertyMap.
template <uint32_t Internal>
bool elementInlineStyle(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = thisElement(call);
    if (element == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    PrCssStyleDeclaration* declarations = prCssStylePropertiesAsCssStyleDeclaration(prCssElementStyle(element));
    const PrJsHostClass* hostClass = &kStylePropertiesClass;
    if (Internal == kInternalElementStyleMap)
        hostClass = cssJsStylePropertyMapClass();
    return prJsCallReturn(call, cssJsSameOwned(wrapper, Internal, hostClass, declarations,
        prDomElementAsNode(element), CssJsOwnerKind_Node));
}

// getBoundingClientRect and getClientRects (cssom-view-1/#extension-to-the-element-interface).
bool elementBoundingClientRect(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomElement* element = thisElement(call);
    if (element == nullptr)
        return false;
    PrDomRect rect = prCssElementGetBoundingClientRect(element);
    return prJsCallReturn(call, prJsObjectValue(prDomJsRect(bindingOf(context)->dom, rect)));
}

bool elementClientRects(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomElement* element = thisElement(call);
    if (element == nullptr)
        return false;
    RawArray<PrDomRect> rects{};
    rects.resize(prCssElementGetClientRects(element, nullptr, 0));
    prCssElementGetClientRects(element, rects.data, rects.count);
    PrJsObject* list = prDomJsRectList(bindingOf(context)->dom, rects.data, rects.count);
    rects.reset();
    return prJsCallReturn(call, prJsObjectValue(list));
}

// A style or link element's sheet, or null (cssom-1/#dom-linkstyle-sheet). The measures of an element that
// cssom-view-1/#extension-to-the-element-interface gives as longs.
template <int32_t (*Fn)(PrDomElement*)>
bool elementMeasure(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = thisElement(call);
    return element != nullptr && prJsCallReturn(call, prJsNumber(Fn(element)));
}

// scrollTop and scrollLeft, which are unrestricted doubles.
template <double (*Get)(PrDomElement*)>
bool elementScrollOffset(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = thisElement(call);
    return element != nullptr && prJsCallReturn(call, prJsNumber(Get(element)));
}

template <void (*Set)(PrDomElement*, double)>
bool elementSetScrollOffset(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = thisElement(call);
    double value = 0;
    if (element == nullptr)
        return false;
    if (!prJsValueToNumber(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    Set(element, value);
    return true;
}

// scroll and scrollTo, and scrollBy, by `Scroll`, each of which completes as it is made.
template <void (*Scroll)(PrDomElement*, const PrCssScrollToOptions*)>
bool elementScroll(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomElement* element = thisElement(call);
    PrCssScrollToOptions options = {};
    bool ok = element != nullptr && prCssJsScrollToOptionsRead(call, &options);
    if (ok)
        Scroll(element, &options);
    return prJsCallReturn(call, prJsObjectValue(prCssJsScrollPromise(realm, ok)));
}

// Reads a member of a dictionary that is a ScrollLogicalPosition (cssom-view-1/#enumdef-scrolllogicalposition), which
// the position keeps if the member is undefined. Throws a TypeError for a name that the enumeration does not have.
bool logicalPositionRead(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, PrCssScrollLogicalPosition* out) {
    PrJsValue value = prJsUndefined();
    PrStringView text = {};
    if (!prJsValueProperty(realm, dictionary, name, &value))
        return false;
    if (prJsValueIsUndefined(value))
        return true;
    if (!prJsValueToString(realm, value, &text))
        return false;
    constexpr PrStringView kNames[] = {"start", "center", "end", "nearest"};
    for (uint32_t i = 0; i < countOf(kNames); ++i) {
        if (text == kNames[i]) {
            *out = PrCssScrollLogicalPosition(i);
            return true;
        }
    }
    return prJsThrowError(realm, PrJsErrorKind_TypeError, "The value is not a ScrollLogicalPosition");
}

// Reads ScrollOptions's behavior (cssom-view-1/#enumdef-scrollbehavior), which an omitted member leaves as it is.
// Throws a TypeError for a name that the enumeration does not have.
bool behaviorRead(PrJsRealm* realm, PrJsValue dictionary, PrCssScrollBehavior* out) {
    PrJsValue value = prJsUndefined();
    PrStringView text = {};
    if (!prJsValueProperty(realm, dictionary, "behavior", &value))
        return false;
    if (prJsValueIsUndefined(value))
        return true;
    if (!prJsValueToString(realm, value, &text))
        return false;
    if (text == "auto")
        *out = PrCssScrollBehavior_Auto;
    else if (text == "instant")
        *out = PrCssScrollBehavior_Instant;
    else if (text == "smooth")
        *out = PrCssScrollBehavior_Smooth;
    else
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "The value is not a ScrollBehavior");
    return true;
}

// Reads ScrollIntoViewOptions's container (cssom-view-1/#enumdef-scrollintoviewcontainer): "nearest" scrolls only the
// nearest scrolling box, and "all", as an omitted member does, every one. Throws a TypeError for another name.
bool containerRead(PrJsRealm* realm, PrJsValue dictionary, bool* nearest) {
    PrJsValue value = prJsUndefined();
    PrStringView text = {};
    if (!prJsValueProperty(realm, dictionary, "container", &value))
        return false;
    if (prJsValueIsUndefined(value))
        return true;
    if (!prJsValueToString(realm, value, &text))
        return false;
    if (text != "all" && text != "nearest")
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "The value is not a ScrollIntoViewContainer");
    *nearest = text == "nearest";
    return true;
}

// cssom-view-1/#dom-element-scrollintoview, whose argument is a boolean or a ScrollIntoViewOptions. Its members are
// read in order: ScrollOptions's behavior, then block, container and inline.
bool elementScrollIntoView(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomElement* element = thisElement(call);
    PrCssScrollIntoViewOptions options = prCssScrollIntoViewOptionsDefault();
    PrJsValue arg = prJsCallArg(call, 0);
    bool ok = element != nullptr || illegalInvocation(call);
    if (ok && prJsValueObject(arg) == nullptr && !prJsValueIsUndefined(arg) && !prJsValueIsNull(arg)) {
        if (!prJsValueToBoolean(arg))
            options.block = PrCssScrollLogicalPosition_End;
    } else if (ok && prJsValueObject(arg) != nullptr) {
        ok = behaviorRead(realm, arg, &options.behavior) && logicalPositionRead(realm, arg, "block", &options.block) &&
            containerRead(realm, arg, &options.nearest) &&
            logicalPositionRead(realm, arg, "inline", &options.inlinePosition);
    }
    if (ok)
        prCssElementScrollIntoView(element, &options);
    return prJsCallReturn(call, prJsObjectValue(prCssJsScrollPromise(realm, ok)));
}

PrDomDocument* PR_NULLABLE thisDocument(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kDomJsDocumentClass);
    return handle != nullptr ? prDomDocumentQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

PrJsValue elementValue(PrCssJs* binding, PrDomElement* PR_NULLABLE element) {
    if (element == nullptr)
        return prJsNull();
    return prJsObjectValue(prDomJsWrap(binding->dom, prDomElementAsEventTarget(element)));
}

bool documentScrollingElement(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomDocument* document = thisDocument(call);
    if (document == nullptr)
        return false;
    return prJsCallReturn(call, elementValue(bindingOf(context), prCssDocumentScrollingElement(document)));
}

// Reads the point that elementFromPoint and elementsFromPoint take, two doubles (webidl/#js-double), each of which must
// be finite.
bool pointArguments(PrJsCall* call, double* x, double* y) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsValueToNumber(realm, prJsCallArg(call, 0), x) || !prJsValueToNumber(realm, prJsCallArg(call, 1), y))
        return false;
    return (prF64IsFinite(*x) && prF64IsFinite(*y)) ||
        prJsThrowError(realm, PrJsErrorKind_TypeError, "The provided double value is non-finite");
}

bool documentElementFromPoint(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomDocument* document = thisDocument(call);
    double x = 0;
    double y = 0;
    if (document == nullptr)
        return false;
    if (!pointArguments(call, &x, &y))
        return false;
    return prJsCallReturn(call, elementValue(bindingOf(context), prCssDocumentElementFromPoint(document, x, y)));
}

bool documentElementsFromPoint(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrDomDocument* document = thisDocument(call);
    double x = 0;
    double y = 0;
    if (document == nullptr)
        return false;
    if (!pointArguments(call, &x, &y))
        return false;
    RawArray<PrDomElement*> elements{};
    elements.resize(prCssDocumentElementsFromPoint(document, x, y, nullptr, 0));
    prCssDocumentElementsFromPoint(document, x, y, elements.data, elements.count);
    PrJsObject* array = prJsObjectCreateArray(binding->realm);
    for (uint32_t i = 0; i < elements.count; ++i)
        prJsArrayPush(array, elementValue(binding, elements.data[i]));
    elements.reset();
    return prJsCallReturn(call, prJsObjectValue(array));
}

// ---------------------------------------------------------------------------------------------------------------------
// CaretPosition (cssom-view-1/#the-caretposition-interface)

// A caret position, which holds its node.
struct CaretPositionHandle {
    PrCssCaretPosition position;
};

constexpr PrJsHostClass kCaretPositionClass = {
    .name = "CaretPosition",
    .releaseFn = [](void* handle) {
        CaretPositionHandle* caret = static_cast<CaretPositionHandle*>(handle);
        prDomNodeRelease(caret->position.node);
        prMemoryFree(caret);
    },
    .traceFn = [](void* handle, PrJsTracer* tracer) {
        PrDomNode* node = static_cast<CaretPositionHandle*>(handle)->position.node;
        prJsTracerVisitHandle(tracer, &kDomJsNodeClass, prDomNodeAsEventTarget(node));
    },
};

CaretPositionHandle* PR_NULLABLE thisCaretPosition(PrJsCall* call) {
    return static_cast<CaretPositionHandle*>(self(call, &kCaretPositionClass));
}

bool caretPositionOffsetNode(void* PR_NULLABLE context, PrJsCall* call) {
    CaretPositionHandle* caret = thisCaretPosition(call);
    if (caret == nullptr)
        return illegalInvocation(call);
    PrJsObject* node = prDomJsWrap(bindingOf(context)->dom, prDomNodeAsEventTarget(caret->position.node));
    return prJsCallReturn(call, prJsObjectValue(node));
}

bool caretPositionOffset(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    CaretPositionHandle* caret = thisCaretPosition(call);
    if (caret == nullptr)
        return illegalInvocation(call);
    return prJsCallReturn(call, prJsNumber(caret->position.offset));
}

bool caretPositionClientRect(void* PR_NULLABLE context, PrJsCall* call) {
    CaretPositionHandle* caret = thisCaretPosition(call);
    if (caret == nullptr)
        return illegalInvocation(call);
    PrDomRect rect{};
    if (!prCssCaretPositionGetClientRect(caret->position, &rect))
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call, prJsObjectValue(prDomJsRect(bindingOf(context)->dom, rect)));
}

// The shadow roots of a CaretPositionFromPointOptions dictionary.
struct ShadowRootList {
    PrJsRealm* realm;
    RawArray<PrDomShadowRoot* PR_NONNULL> roots;
};

bool shadowRootItem(void* PR_NULLABLE context, PrJsValue value) {
    ShadowRootList* list = static_cast<ShadowRootList*>(context);
    void* handle = prJsValueHandle(value, &kDomJsShadowRootClass);
    PrDomShadowRoot* root = handle != nullptr ? prDomShadowRootQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
    if (root == nullptr)
        return prJsThrowError(list->realm, PrJsErrorKind_TypeError, "The value is not a ShadowRoot");
    list->roots.push(root);
    return true;
}

// document.caretPositionFromPoint(x, y, options) (cssom-view-1/#dom-document-caretpositionfrompoint).
bool documentCaretPositionFromPoint(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomDocument* document = thisDocument(call);
    if (document == nullptr)
        return illegalInvocation(call);
    PrJsRealm* realm = prJsCallRealm(call);
    double x = 0;
    double y = 0;
    if (!pointArguments(call, &x, &y))
        return false;
    PrJsValue options = prJsCallArg(call, 2);
    ShadowRootList list{.realm = realm};
    bool ok = true;
    if (prJsValueObject(options) != nullptr) {
        PrJsValue roots = prJsUndefined();
        ok = prJsValueProperty(realm, options, "shadowRoots", &roots) &&
            (prJsValueIsUndefined(roots) || prJsValueSequence(realm, roots, shadowRootItem, &list));
    } else if (!prJsValueIsUndefined(options) && !prJsValueIsNull(options)) {
        ok = prJsThrowError(realm, PrJsErrorKind_TypeError, "The value is not a CaretPositionFromPointOptions");
    }
    PrCssCaretPosition position{};
    bool found =
        ok && prCssDocumentCaretPositionFromPoint(document, x, y, list.roots.data, list.roots.count, &position);
    list.roots.reset();
    if (!ok)
        return false;
    if (!found)
        return prJsCallReturn(call, prJsNull());
    CaretPositionHandle* caret = allocZeroed<CaretPositionHandle>();
    caret->position = position;
    prDomNodeRetain(position.node);
    return prJsCallReturn(call, prJsObjectValue(prJsWrap(realm, &kCaretPositionClass, caret)));
}

// ---------------------------------------------------------------------------------------------------------------------
// Range (cssom-view-1/#extensions-to-the-range-interface) and Selection (selection-api/#dom-selection-stringifier)

PrDomRange* PR_NULLABLE thisRange(PrJsCall* call) {
    PrDomRange* range = static_cast<PrDomRange*>(self(call, &kDomJsAbstractRangeClass));
    return range != nullptr && prDomRangeIsLive(range) ? range : nullptr;
}

bool rangeClientRects(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomRange* range = thisRange(call);
    if (range == nullptr)
        return illegalInvocation(call);
    RawArray<PrDomRect> rects{};
    rects.resize(prCssRangeGetClientRects(range, nullptr, 0));
    prCssRangeGetClientRects(range, rects.data, rects.count);
    PrJsObject* list = prDomJsRectList(bindingOf(context)->dom, rects.data, rects.count);
    rects.reset();
    return prJsCallReturn(call, prJsObjectValue(list));
}

bool rangeBoundingClientRect(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomRange* range = thisRange(call);
    if (range == nullptr)
        return illegalInvocation(call);
    PrDomRect rect = prCssRangeGetBoundingClientRect(range);
    return prJsCallReturn(call, prJsObjectValue(prDomJsRect(bindingOf(context)->dom, rect)));
}

bool selectionToString(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomSelection* selection = static_cast<PrDomSelection*>(self(call, &kDomJsSelectionClass));
    if (selection == nullptr)
        return illegalInvocation(call);
    return resultRaw(call, prCssSelectionToString(selection));
}

// ---------------------------------------------------------------------------------------------------------------------
// MediaQueryList (cssom-view-1/#mediaquerylist)

PrCssMediaQueryList* PR_NULLABLE thisMediaQueryList(PrJsCall* call) {
    void* handle = self(call, &kDomJsEventTargetClass);
    return handle != nullptr ? prCssMediaQueryListQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

bool mediaQueryListMedia(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssMediaQueryList* list = thisMediaQueryList(call);
    return list != nullptr ? resultRaw(call, prCssMediaQueryListMedia(list)) : illegalInvocation(call);
}

bool mediaQueryListMatches(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssMediaQueryList* list = thisMediaQueryList(call);
    return list != nullptr ? prJsCallReturn(call, prJsBool(prCssMediaQueryListMatches(list))) : illegalInvocation(call);
}

// addListener and removeListener, by `Add`, which add and remove the callback as addEventListener and
// removeEventListener do for change events.
template <bool Add>
bool mediaQueryListListener(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssMediaQueryList* list = thisMediaQueryList(call);
    if (list == nullptr)
        return illegalInvocation(call);
    PrDomEventListener listener = {};
    if (!prDomJsEventListener(bindingOf(context)->dom, prCssMediaQueryListAsEventTarget(list), prJsCallArg(call, 0),
            &listener))
        return true;
    if (Add)
        prCssMediaQueryListAddListener(list, &listener);
    else
        prCssMediaQueryListRemoveListener(list, &listener);
    listener.release(listener.context);
    return true;
}

// A MediaQueryList's wrapper is a MediaQueryList. MediaQueryList's class, an EventTarget whose wrappers the DOM's
// binding makes, which asks the binding for their class.
constexpr PrJsHostClass kMediaQueryListClass =
    jsDerivedClass(kDomJsEventTargetClass, &kDomJsEventTargetClass, "MediaQueryList");

const PrJsHostClass* PR_NULLABLE mediaQueryListClassOf(void* PR_NULLABLE, PrDomEventTarget* target, const PrJsHostClass* base) {
    (void)base;
    return prCssMediaQueryListQuery(target) != nullptr ? &kMediaQueryListClass : nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------
// ParentNode's querySelector and querySelectorAll (dom/#interface-parentnode), whose selectors are CSS's

bool querySelector(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrDomNode* node = prDomJsNodeFromValue(prJsCallThis(call));
    PrStringView selectors = {};
    if (node == nullptr)
        return illegalInvocation(call);
    if (!argText(call, 0, &selectors))
        return false;
    PrDomElement* element = nullptr;
    PrStatus status = prCssNodeQuerySelector(node, selectors, &element);
    if (status != PrStatus_Ok)
        return throwCssStatus(call, status);
    if (element == nullptr)
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call, prJsObjectValue(prDomJsWrap(binding->dom, prDomElementAsEventTarget(element))));
}

// querySelectorAll's static list, as an array, which iterates and indexes as the list would.
bool querySelectorAll(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrDomNode* node = prDomJsNodeFromValue(prJsCallThis(call));
    PrStringView selectors = {};
    if (node == nullptr)
        return illegalInvocation(call);
    if (!argText(call, 0, &selectors))
        return false;
    PrDomNodeList* list = prDomNodeListCreate();
    PrStatus status = prCssNodeQuerySelectorAll(node, selectors, list);
    if (status != PrStatus_Ok) {
        prDomNodeListDestroy(list);
        return throwCssStatus(call, status);
    }
    // A static NodeList (dom/#dom-parentnode-queryselectorall), which owns the list.
    return prJsCallReturn(call, prJsObjectValue(prDomJsWrapNodeList(binding->dom, list, node, nullptr)));
}

// ---------------------------------------------------------------------------------------------------------------------
// Matrices as CSS text (geometry-1/#dommatrixreadonly-stringification-behavior,
// geometry-1/#dom-dommatrix-setmatrixvalue)

// DOMMatrixReadOnly's stringifier, which writes the matrix as a transform function in CSS's syntax. A matrix with an
// element that is not finite has no text.
bool matrixToString(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomMatrix* matrix = prDomJsMatrixFromValue(prJsCallThis(call), false);
    if (matrix == nullptr)
        return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "the receiver is not a DOMMatrixReadOnly");
    PrRawString text = {};
    if (prCssMatrixToString(matrix, &text) != PrStatus_Ok)
        return prWebIdlJsThrow(prJsCallRealm(call), "InvalidStateError", "");
    return resultRaw(call, text);
}

bool matrixSetMatrixValue(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomMatrix* matrix = prDomJsMatrixFromValue(prJsCallThis(call), true);
    if (matrix == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "the receiver is not a DOMMatrix");
    PrStringView text = {};
    if (!prJsValueToString(realm, prJsCallArg(call, 0), &text))
        return false;
    if (prCssMatrixFromString(text, matrix) != PrStatus_Ok)
        return prWebIdlJsThrow(realm, "SyntaxError", "");
    return prDomJsMatrixCommit(realm, prJsCallThis(call)) && prJsCallReturn(call, prJsCallThis(call));
}

// ---------------------------------------------------------------------------------------------------------------------
// adoptedStyleSheets (cssom-1/#dom-documentorshadowroot-adoptedstylesheets)
//
// The attribute is an observable array of the document or the shadow root, whose backing list the root's adopted sheets
// follow. Each change to the list sets the root's whole list.

// The adopted sheets of a document or a shadow root.
void readAdopted(const DocumentOrShadowRoot& root, RawArray<PrCssStyleSheet* PR_NONNULL>* out) {
    if (root.document != nullptr) {
        out->resize(prCssDocumentAdoptedStyleSheets(root.document, nullptr, 0));
        prCssDocumentAdoptedStyleSheets(root.document, out->data, out->count);
    } else {
        out->resize(prCssShadowRootAdoptedStyleSheets(root.shadow, nullptr, 0));
        prCssShadowRootAdoptedStyleSheets(root.shadow, out->data, out->count);
    }
}

// Sets the adopted sheets of a document or a shadow root. Throws a NotAllowedError for a sheet that it may not adopt.
bool writeAdopted(PrJsRealm* realm, const DocumentOrShadowRoot& root, const RawArray<PrCssStyleSheet* PR_NONNULL>& sheets) {
    PrStatus status = PrStatus_NotAllowed;
    if (root.document != nullptr)
        status = prCssDocumentSetAdoptedStyleSheets(root.document, sheets.data, sheets.count);
    else
        status = prCssShadowRootSetAdoptedStyleSheets(root.shadow, sheets.data, sheets.count);
    return status == PrStatus_Ok || prWebIdlJsThrow(realm, "NotAllowedError", "");
}

// Converts a value to a sheet that the document or shadow root that `owner` is may adopt: a constructed sheet of its
// node document.
bool adoptedConvert(PrJsRealm* realm, PrJsValue owner, PrJsValue value, PrJsValue* out) {
    PrCssStyleSheet* sheet = static_cast<PrCssStyleSheet*>(prJsValueHandle(value, &kSheetClass));
    if (sheet == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "The value is not a CSSStyleSheet");
    DocumentOrShadowRoot root = documentOrShadowRoot(owner);
    PrDomDocument* document = root.document;
    if (document == nullptr)
        document = prDomNodeOwnerDocument(root.node);
    if (prCssStyleSheetConstructorDocument(sheet) != document)
        return prWebIdlJsThrow(realm, "NotAllowedError", "");
    *out = value;
    return true;
}

// The root's list follows the backing list: a set replaces or appends, and a delete removes the last sheet. The delete
// steps run first when a set replaces a value, so a set at the last index finds that index past the end.
bool adoptedSet(PrJsRealm* realm, PrJsValue owner, PrJsValue value, uint32_t index) {
    DocumentOrShadowRoot root = documentOrShadowRoot(owner);
    RawArray<PrCssStyleSheet* PR_NONNULL> sheets{};
    readAdopted(root, &sheets);
    PrCssStyleSheet* sheet = static_cast<PrCssStyleSheet*>(prJsValueHandle(value, &kSheetClass));
    if (index < sheets.count)
        sheets.data[index] = sheet;
    else
        sheets.push(sheet);
    bool ok = writeAdopted(realm, root, sheets);
    sheets.reset();
    return ok;
}

bool adoptedRemove(PrJsRealm* realm, PrJsValue owner, PrJsValue value, uint32_t index) {
    (void)value;
    DocumentOrShadowRoot root = documentOrShadowRoot(owner);
    RawArray<PrCssStyleSheet* PR_NONNULL> sheets{};
    readAdopted(root, &sheets);
    bool ok = true;
    if (index + 1 == sheets.count) {
        sheets.pop();
        ok = writeAdopted(realm, root, sheets);
    }
    sheets.reset();
    return ok;
}

constexpr PrJsObservableArrayHooks kAdoptedHooks = {
    .convert = adoptedConvert,
    .set = adoptedSet,
    .remove = adoptedRemove,
};

// The [SameObject] observable array of a document's or a shadow root's adopted sheets. A shadow root that moved to
// another document let go of its sheets, and its array follows.
bool adoptedArray(PrJsCall* call, PrJsObject** out) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue receiver = prJsCallThis(call);
    DocumentOrShadowRoot root = documentOrShadowRoot(receiver);
    if (root.node == nullptr)
        return illegalInvocation(call);
    PrJsObject* wrapper = prJsValueObject(receiver);
    PrJsValue array = jsSameObject(wrapper, kInternalAdoptedSheets,
        [&](PrJsRealm* home) { return prJsObjectValue(prJsObjectCreateObservableArray(home, receiver, &kAdoptedHooks)); });
    *out = prJsValueObject(array);
    RawArray<PrCssStyleSheet* PR_NONNULL> sheets{};
    readAdopted(root, &sheets);
    bool moved = sheets.count == 0 && prJsObservableArrayLength(*out) != 0;
    sheets.reset();
    return !moved || prJsObservableArraySet(realm, *out, prJsObjectValue(prJsObjectCreateArray(realm)));
}

bool nodeAdoptedStyleSheets(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsObject* array = nullptr;
    return adoptedArray(call, &array) && prJsCallReturn(call, prJsObjectValue(array));
}

bool nodeSetAdoptedStyleSheets(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsObject* array = nullptr;
    return adoptedArray(call, &array) && prJsObservableArraySet(prJsCallRealm(call), array, prJsCallArg(call, 0));
}

// ---------------------------------------------------------------------------------------------------------------------
// CSS (cssom-1/#namespacedef-css)

// cssom-1/#dom-css-escape
bool cssEscape(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrStringView ident = {};
    return argText(call, 0, &ident) && resultRaw(call, prCssEscape(ident));
}

// supports(property, value) and supports(conditionText) (css-conditional-3/#the-css-namespace), by the number of
// arguments (webidl/#dfn-overload-resolution-algorithm).
bool cssSupports(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrStringView first = {};
    PrStringView second = {};
    if (!argText(call, 0, &first))
        return false;
    if (prJsCallArgCount(call) == 1)
        return prJsCallReturn(call, prJsBool(prCssSupportsConditionText(first)));
    if (!argText(call, 1, &second))
        return false;
    PrCssDeclarationName name = {};
    if (!prCssPropertyNameFromText(first, &name))
        return prJsCallReturn(call, prJsBool(false));
    bool supported = prCssSupportsPropertyValue(&name, second);
    prCssDeclarationNameReset(&name);
    return prJsCallReturn(call, prJsBool(supported));
}

// css-properties-values-api-1/#dom-css-registerproperty, with the global's document. The members of PropertyDefinition
// are read in lexicographic order, and inherits and name are required
// (css-properties-values-api-1/#dictdef-propertydefinition).
bool cssRegisterProperty(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue dictionary = prJsCallArg(call, 0);
    // A dictionary that undefined or null stands for lacks the required members.
    if (prJsValueObject(dictionary) == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "A PropertyDefinition needs a name and inherits");
    PrCssPropertyDefinition definition = prCssPropertyDefinitionDefault();
    PrJsValue inherits = prJsUndefined();
    PrJsValue initialValue = prJsUndefined();
    PrJsValue name = prJsUndefined();
    PrJsValue syntax = prJsUndefined();
    // The members in order (webidl/#es-dictionary), of which a required one throws as it is read.
    if (!prJsValueProperty(realm, dictionary, "inherits", &inherits))
        return false;
    if (prJsValueIsUndefined(inherits))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "A PropertyDefinition needs inherits");
    if (!prJsValueProperty(realm, dictionary, "initialValue", &initialValue) ||
            (!prJsValueIsUndefined(initialValue) && !prJsValueToString(realm, initialValue, &definition.initialValue)) ||
            !prJsValueProperty(realm, dictionary, "name", &name))
        return false;
    if (prJsValueIsUndefined(name))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "A PropertyDefinition needs a name");
    if (!prJsValueToString(realm, name, &definition.name) || !prJsValueProperty(realm, dictionary, "syntax", &syntax) ||
            (!prJsValueIsUndefined(syntax) && !prJsValueToString(realm, syntax, &definition.syntax)))
        return false;
    definition.inherits = prJsValueToBoolean(inherits);
    PrDomDocument* document = prDomJsGlobalDocument(binding->dom);
    if (document == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "The global has no document");
    PrStatus status = prCssDocumentRegisterProperty(document, &definition);
    if (status == PrStatus_NotAllowed)
        return prWebIdlJsThrow(realm, "InvalidModificationError", "The property is already registered");
    return status == PrStatus_Ok || prWebIdlJsThrow(realm, "SyntaxError", "The definition is not one that registers");
}

// ---------------------------------------------------------------------------------------------------------------------
// Interfaces

constexpr PrJsMember kMediaListMembers[] = {
    jsAttribute("mediaText", jsBind<prCssMediaListMediaText, idl::DomString, MediaListTraits>,
        jsBindSetter<prCssMediaListSetMediaText, MediaListTraits, idl::NullToEmptyString>),
    jsAttribute("length", jsBind<prCssMediaListLength, idl::UnsignedLong, MediaListTraits>),
    jsOperation("item", 1, mediaListItem),
    jsOperation("appendMedium", 1, jsBind<prCssMediaListAppendMedium, JsUndefined, MediaListTraits, idl::DomString>),
    jsOperation("deleteMedium", 1, jsBind<prCssMediaListDeleteMedium, JsUndefined, MediaListTraits, idl::DomString>),
    jsOperation("toString", 0, jsBind<prCssMediaListMediaText, idl::DomString, MediaListTraits>),
};

constexpr PrJsMember kStyleSheetMembers[] = {
    jsAttribute("type", sheetType),
    jsAttribute("href", jsBind<prCssStyleSheetHref, idl::Nullable<idl::DomString>, StyleSheetTraits>),
    jsAttribute("ownerNode", jsBind<prCssStyleSheetOwnerNode, NodeTraits, StyleSheetTraits>),
    jsAttribute("parentStyleSheet", jsBind<prCssStyleSheetParentStyleSheet, StyleSheetTraits, StyleSheetTraits>),
    jsAttribute("title", jsBind<prCssStyleSheetTitle, idl::Nullable<idl::DomString>, StyleSheetTraits>),
    mediaAttribute<StyleSheetTraits, prCssStyleSheetMedia>(),
    jsAttribute("disabled", jsBind<prCssStyleSheetDisabled, idl::Boolean, StyleSheetTraits>,
        jsBindSetter<prCssStyleSheetSetDisabled, StyleSheetTraits, idl::Boolean>),
};

constexpr PrJsMember kSheetMembers[] = {
    jsAttribute("ownerRule", jsBind<prCssStyleSheetOwnerRule, RuleResult<PrCssRule>, CssStyleSheetTraits>),
    jsAttribute("cssRules", ownedGet<CssStyleSheetTraits, prCssStyleSheetCssRules, kInternalRules, &kRuleListClass>),
    jsOperation("insertRule", 1, sheetInsertRule),
    jsOperation("deleteRule", 1, sheetDeleteRule),
    jsOperation("replace", 1, sheetReplace),
    jsOperation("replaceSync", 1, sheetReplaceSync),
    // The legacy members (cssom-1/#legacy-css-style-sheet-members), whose rules is cssRules.
    jsAttribute("rules", ownedGet<CssStyleSheetTraits, prCssStyleSheetCssRules, kInternalRules, &kRuleListClass>),
    jsOperation("addRule", 0, sheetAddRule),
    jsOperation("removeRule", 0, sheetDeleteRule),
};

constexpr PrJsMember kRuleListMembers[] = {
    jsOperation("item", 1, listItem<&kRuleListClass>),
    jsAttribute("length", jsBind<prCssRuleListLength, idl::UnsignedLong, RuleListTraits>),
};

constexpr PrJsMember kSheetListMembers[] = {
    jsOperation("item", 1, listItem<&kSheetListClass>),
    jsAttribute("length", jsBind<prCssStyleSheetListLength, idl::UnsignedLong, SheetListTraits>),
};

constexpr PrJsMember kRuleMembers[] = {
    // cssom-1/#dom-cssrule-csstext: setting it does nothing.
    jsAttribute("cssText", jsBind<prCssRuleCssText, idl::DomString, AnyRuleTraits>,
        jsBindSetter<prCssRuleSetCssText, AnyRuleTraits, idl::DomString>),
    jsAttribute("parentRule", jsBind<prCssRuleParentRule, RuleResult<PrCssRule>, AnyRuleTraits>),
    jsAttribute("parentStyleSheet", jsBind<prCssRuleParentStyleSheet, CssStyleSheetTraits, AnyRuleTraits>),
    jsAttribute("type", jsBind<prCssRuleType, idl::UnsignedShort, AnyRuleTraits>),
    jsConstant("STYLE_RULE", PrCssRuleType_Style),
    jsConstant("CHARSET_RULE", PrCssRuleType_Charset),
    jsConstant("IMPORT_RULE", PrCssRuleType_Import),
    jsConstant("MEDIA_RULE", PrCssRuleType_Media),
    jsConstant("FONT_FACE_RULE", PrCssRuleType_FontFace),
    jsConstant("PAGE_RULE", PrCssRuleType_Page),
    jsConstant("MARGIN_RULE", PrCssRuleType_Margin),
    jsConstant("NAMESPACE_RULE", PrCssRuleType_Namespace),
    jsConstant("KEYFRAMES_RULE", PrCssRuleType_Keyframes),
    jsConstant("KEYFRAME_RULE", PrCssRuleType_Keyframe),
    jsConstant("SUPPORTS_RULE", PrCssRuleType_Supports),
    jsConstant("COUNTER_STYLE_RULE", PrCssRuleType_CounterStyle),
    jsConstant("FONT_FEATURE_VALUES_RULE", PrCssRuleType_FontFeatureValues),
};

constexpr PrJsMember kGroupingRuleMembers[] = {
    jsAttribute("cssRules", ownedGet<GroupingRuleTraits, prCssGroupingRuleCssRules, kInternalRules, &kRuleListClass>),
    jsOperation("insertRule", 1,
        jsBind<prCssGroupingRuleInsertRule, idl::UnsignedLong, GroupingRuleTraits, idl::DomString, idl::UnsignedLong>),
    jsOperation("deleteRule", 1,
        jsBind<prCssGroupingRuleDeleteRule, JsUndefined, GroupingRuleTraits, idl::UnsignedLong>),
};

constexpr PrJsMember kConditionRuleMembers[] = {
    jsAttribute("conditionText", jsBind<prCssConditionRuleConditionText, idl::DomString, ConditionRuleTraits>),
};

// css-typed-om-1/#dom-cssstylerule-stylemap: the rule's declarations as a [SameObject] StylePropertyMap.
bool styleRuleStyleMap(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = self(call, &kStyleRuleClass);
    if (handle == nullptr)
        return false;
    PrCssStyleRule* rule = StyleRuleTraits::fromHandle(handle);
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    PrCssStyleDeclaration* declarations = prCssStylePropertiesAsCssStyleDeclaration(prCssStyleRuleStyle(rule));
    return prJsCallReturn(call, cssJsSameOwned(wrapper, kInternalStyleMap, cssJsStylePropertyMapClass(),
        declarations, handle, CssJsOwnerKind_Rule));
}

constexpr PrJsMember kStyleRuleMembers[] = {
    jsAttribute("selectorText", jsBind<prCssStyleRuleSelectorText, idl::DomString, StyleRuleTraits>,
        jsBindSetter<prCssStyleRuleSetSelectorText, StyleRuleTraits, idl::DomString>),
    styleAttribute<StyleRuleTraits, prCssStyleRuleStyle>(),
    jsAttribute("styleMap", styleRuleStyleMap),
};

// CSSImportRule.media (cssom-1/#dom-cssimportrule-media): the media of the rule's sheet, the same object, which is the
// rule's own media, or the media that the rule keeps while it has no sheet.
bool importRuleMedia(void* PR_NULLABLE context, PrJsCall* call) {
    void* handle = self(call, &kImportRuleClass);
    if (handle == nullptr)
        return false;
    PrCssStyleSheet* sheet = prCssImportRuleStyleSheet(ImportRuleTraits::fromHandle(handle));
    if (sheet == nullptr)
        return ownedGet<ImportRuleTraits, prCssImportRuleMedia, kInternalMedia, &kMediaListClass>(context, call);
    PrCssJs* binding = bindingOf(context);
    PrJsObject* wrapper = prJsValueObject(sheetValue(binding, sheet));
    return prJsCallReturn(call, cssJsSameOwned(wrapper, kInternalMedia, &kMediaListClass, prCssStyleSheetMedia(sheet),
        sheet, CssJsOwnerKind_Sheet));
}

constexpr PrJsMember kImportRuleMembers[] = {
    jsAttribute("href", jsBind<prCssImportRuleHref, idl::DomString, ImportRuleTraits>),
    jsAttribute("media", importRuleMedia, jsPutForwards<importRuleMedia, "mediaText">),
    jsAttribute("styleSheet", jsBind<prCssImportRuleStyleSheet, CssStyleSheetTraits, ImportRuleTraits>),
    jsAttribute("layerName", jsBind<prCssImportRuleLayerName, idl::Nullable<idl::DomString>, ImportRuleTraits>),
    jsAttribute("supportsText", jsBind<prCssImportRuleSupportsText, idl::Nullable<idl::DomString>, ImportRuleTraits>),
};

constexpr PrJsMember kNamespaceRuleMembers[] = {
    jsAttribute("namespaceURI", jsBind<prCssNamespaceRuleNamespaceUri, idl::DomString, NamespaceRuleTraits>),
    jsAttribute("prefix", jsBind<prCssNamespaceRulePrefix, idl::DomString, NamespaceRuleTraits>),
};

constexpr PrJsMember kMediaRuleMembers[] = {
    mediaAttribute<MediaRuleTraits, prCssMediaRuleMedia>(),
    jsAttribute("matches", jsBind<prCssMediaRuleMatches, idl::Boolean, MediaRuleTraits>),
};

constexpr PrJsMember kSupportsRuleMembers[] = {
    jsAttribute("matches", jsBind<prCssSupportsRuleMatches, idl::Boolean, SupportsRuleTraits>),
};

constexpr PrJsMember kContainerRuleMembers[] = {
    jsAttribute("containerName", jsBind<prCssContainerRuleContainerName, idl::DomString, ContainerRuleTraits>),
    jsAttribute("containerQuery", jsBind<prCssContainerRuleContainerQuery, idl::DomString, ContainerRuleTraits>),
    jsAttribute("conditions", containerConditions),
};

constexpr PrJsMember kNestedDeclarationsMembers[] = {
    styleAttribute<NestedDeclarationsTraits, prCssNestedDeclarationsStyle>(),
};

constexpr PrJsMember kFontFaceRuleMembers[] = {styleAttribute<FontFaceRuleTraits, prCssFontFaceRuleStyle>()};

constexpr PrJsMember kPageRuleMembers[] = {
    jsAttribute("selectorText", jsBind<prCssPageRuleSelectorText, idl::DomString, PageRuleTraits>,
        jsBindSetter<prCssPageRuleSetSelectorText, PageRuleTraits, idl::DomString>),
    styleAttribute<PageRuleTraits, prCssPageRuleStyle>(),
};

constexpr PrJsMember kMarginRuleMembers[] = {
    jsAttribute("name", jsBind<marginRuleName, idl::DomString, MarginRuleTraits>),
    styleAttribute<MarginRuleTraits, prCssMarginRuleStyle>(),
};

constexpr PrJsMember kKeyframesRuleMembers[] = {
    jsAttribute("name", jsBind<prCssKeyframesRuleName, idl::DomString, KeyframesRuleTraits>,
        jsBindSetter<prCssKeyframesRuleSetName, KeyframesRuleTraits, idl::DomString>),
    jsAttribute("cssRules", ownedGet<KeyframesRuleTraits, prCssKeyframesRuleCssRules, kInternalRules, &kRuleListClass>),
    jsAttribute("length", jsBind<prCssKeyframesRuleLength, idl::UnsignedLong, KeyframesRuleTraits>),
    jsOperation("appendRule", 1,
        jsBind<prCssKeyframesRuleAppendRule, JsUndefined, KeyframesRuleTraits, idl::DomString>),
    jsOperation("deleteRule", 1,
        jsBind<prCssKeyframesRuleDeleteRule, JsUndefined, KeyframesRuleTraits, idl::DomString>),
    jsOperation("findRule", 1,
        jsBind<prCssKeyframesRuleFindRule, RuleResult<PrCssKeyframeRule>, KeyframesRuleTraits, idl::DomString>),
};

constexpr PrJsMember kKeyframeRuleMembers[] = {
    jsAttribute("keyText", jsBind<prCssKeyframeRuleKeyText, idl::DomString, KeyframeRuleTraits>,
        jsBindSetter<prCssKeyframeRuleSetKeyText, KeyframeRuleTraits, idl::DomString>),
    styleAttribute<KeyframeRuleTraits, prCssKeyframeRuleStyle>(),
};

constexpr PrJsMember kLayerBlockRuleMembers[] = {
    jsAttribute("name", jsBind<prCssLayerBlockRuleName, idl::DomString, LayerBlockRuleTraits>),
};

constexpr PrJsMember kLayerStatementRuleMembers[] = {
    jsAttribute("nameList", stringsGet<LayerStatementRuleTraits, prCssLayerStatementRuleNameList, true>),
};

constexpr PrJsMember kScopeRuleMembers[] = {
    jsAttribute("start", jsBind<prCssScopeRuleStart, idl::Nullable<idl::DomString>, ScopeRuleTraits>),
    jsAttribute("end", jsBind<prCssScopeRuleEnd, idl::Nullable<idl::DomString>, ScopeRuleTraits>),
};

// A string attribute of a counter style rule, which a setter that does not take its value leaves unchanged.
template <auto Get, auto Set>
constexpr PrJsMember counterStyleAttribute(PrStringView name) {
    return jsAttribute(name, jsBind<Get, idl::DomString, CounterStyleRuleTraits>,
        jsBindSetter<Set, CounterStyleRuleTraits, idl::DomString>);
}

constexpr PrJsMember kCounterStyleRuleMembers[] = {
    counterStyleAttribute<prCssCounterStyleRuleName, prCssCounterStyleRuleSetName>("name"),
    counterStyleAttribute<prCssCounterStyleRuleSystem, prCssCounterStyleRuleSetSystem>("system"),
    counterStyleAttribute<prCssCounterStyleRuleSymbols, prCssCounterStyleRuleSetSymbols>("symbols"),
    counterStyleAttribute<prCssCounterStyleRuleAdditiveSymbols, prCssCounterStyleRuleSetAdditiveSymbols>(
        "additiveSymbols"),
    counterStyleAttribute<prCssCounterStyleRuleNegative, prCssCounterStyleRuleSetNegative>("negative"),
    counterStyleAttribute<prCssCounterStyleRulePrefix, prCssCounterStyleRuleSetPrefix>("prefix"),
    counterStyleAttribute<prCssCounterStyleRuleSuffix, prCssCounterStyleRuleSetSuffix>("suffix"),
    counterStyleAttribute<prCssCounterStyleRuleRange, prCssCounterStyleRuleSetRange>("range"),
    counterStyleAttribute<prCssCounterStyleRulePad, prCssCounterStyleRuleSetPad>("pad"),
    counterStyleAttribute<prCssCounterStyleRuleSpeakAs, prCssCounterStyleRuleSetSpeakAs>("speakAs"),
    counterStyleAttribute<prCssCounterStyleRuleFallback, prCssCounterStyleRuleSetFallback>("fallback"),
};

constexpr PrJsMember kPropertyRuleMembers[] = {
    jsAttribute("name", jsBind<prCssPropertyRuleName, idl::DomString, PropertyRuleTraits>),
    jsAttribute("syntax", jsBind<prCssPropertyRuleSyntax, idl::DomString, PropertyRuleTraits>),
    jsAttribute("inherits", jsBind<prCssPropertyRuleInherits, idl::Boolean, PropertyRuleTraits>),
    jsAttribute("initialValue",
        jsBind<prCssPropertyRuleInitialValue, idl::Nullable<idl::DomString>, PropertyRuleTraits>),
};

// One of a font feature values rule's maps, which the rule keeps at `Internal`.
template <auto Get, uint32_t Internal>
constexpr PrJsMember featureMapAttribute(PrStringView name) {
    return jsAttribute(name,
        ownedGet<FontFeatureValuesRuleTraits, Get, kInternalFeatureMaps + Internal, &kFeatureMapClass>);
}

constexpr PrJsMember kFontFeatureValuesRuleMembers[] = {
    jsAttribute("fontFamily", jsBind<prCssFontFeatureValuesRuleFontFamily, idl::DomString, FontFeatureValuesRuleTraits>,
        jsBindSetter<prCssFontFeatureValuesRuleSetFontFamily, FontFeatureValuesRuleTraits, idl::DomString>),
    featureMapAttribute<prCssFontFeatureValuesRuleAnnotation, 0>("annotation"),
    featureMapAttribute<prCssFontFeatureValuesRuleOrnaments, 1>("ornaments"),
    featureMapAttribute<prCssFontFeatureValuesRuleStylistic, 2>("stylistic"),
    featureMapAttribute<prCssFontFeatureValuesRuleSwash, 3>("swash"),
    featureMapAttribute<prCssFontFeatureValuesRuleCharacterVariant, 4>("characterVariant"),
    featureMapAttribute<prCssFontFeatureValuesRuleStyleset, 5>("styleset"),
    featureMapAttribute<prCssFontFeatureValuesRuleHistoricalForms, 6>("historicalForms"),
};

constexpr PrJsMember kFeatureMapMembers[] = {
    jsOperation("get", 1, mapGet),
    jsOperation("has", 1, jsBind<prCssFontFeatureValuesMapHas, idl::Boolean, FeatureMapTraits, idl::DomString>),
    jsOperation("set", 2, mapSet),
    jsOperation("delete", 1, mapDelete),
    jsOperation("clear", 0, mapClear),
};

constexpr PrJsMember kFontPaletteValuesRuleMembers[] = {
    jsAttribute("name", jsBind<prCssFontPaletteValuesRuleName, idl::DomString, FontPaletteValuesRuleTraits>),
    jsAttribute("fontFamily",
        jsBind<prCssFontPaletteValuesRuleFontFamily, idl::DomString, FontPaletteValuesRuleTraits>),
    jsAttribute("basePalette",
        jsBind<prCssFontPaletteValuesRuleBasePalette, idl::DomString, FontPaletteValuesRuleTraits>),
    jsAttribute("overrideColors",
        jsBind<prCssFontPaletteValuesRuleOverrideColors, idl::DomString, FontPaletteValuesRuleTraits>),
};

constexpr PrJsMember kPositionTryRuleMembers[] = {
    jsAttribute("name", jsBind<prCssPositionTryRuleName, idl::DomString, PositionTryRuleTraits>),
    styleAttribute<PositionTryRuleTraits, prCssPositionTryRuleStyle>(),
};

constexpr PrJsMember kViewTransitionRuleMembers[] = {
    jsAttribute("navigation", jsBind<prCssViewTransitionRuleNavigation, idl::DomString, ViewTransitionRuleTraits>),
    jsAttribute("types", stringsGet<ViewTransitionRuleTraits, prCssViewTransitionRuleTypes, true>),
};

constexpr PrJsMember kFunctionRuleMembers[] = {
    jsAttribute("name", jsBind<prCssFunctionRuleName, idl::DomString, FunctionRuleTraits>),
    jsOperation("getParameters", 0, getParameters<FunctionRuleTraits, prCssFunctionRuleGetParameters>),
    jsAttribute("returnType", jsBind<prCssFunctionRuleReturnType, idl::DomString, FunctionRuleTraits>),
};

constexpr PrJsMember kFunctionDeclarationsMembers[] = {
    styleAttribute<FunctionDeclarationsTraits, prCssFunctionDeclarationsStyle>(),
};

constexpr PrJsMember kCustomMediaRuleMembers[] = {
    jsAttribute("name", jsBind<prCssCustomMediaRuleName, idl::DomString, CustomMediaRuleTraits>),
    jsAttribute("query", customMediaQuery),
};

constexpr PrJsMember kSupportsConditionRuleMembers[] = {
    jsAttribute("name", jsBind<prCssSupportsConditionRuleName, idl::DomString, SupportsConditionRuleTraits>),
};

constexpr PrJsMember kMixinRuleMembers[] = {
    jsAttribute("name", jsBind<prCssMixinRuleName, idl::DomString, MixinRuleTraits>),
    jsOperation("getParameters", 0, getParameters<MixinRuleTraits, prCssMixinRuleGetParameters>),
    jsAttribute("contents", jsBind<prCssMixinRuleContents, idl::Boolean, MixinRuleTraits>),
};

constexpr PrJsMember kApplyBlockRuleMembers[] = {
    jsAttribute("name", jsBind<prCssApplyBlockRuleName, idl::DomString, ApplyBlockRuleTraits>),
    jsOperation("getArguments", 0, stringsGet<ApplyBlockRuleTraits, prCssApplyBlockRuleGetArguments, false>),
};

constexpr PrJsMember kApplyStatementRuleMembers[] = {
    jsAttribute("name", jsBind<prCssApplyStatementRuleName, idl::DomString, ApplyStatementRuleTraits>),
    jsOperation("getArguments", 0, stringsGet<ApplyStatementRuleTraits, prCssApplyStatementRuleGetArguments, false>),
};

constexpr PrJsMember kDeclarationMembers[] = {
    jsAttribute("cssText", jsBind<prCssStyleDeclarationCssText, idl::DomString, DeclarationTraits>,
        jsBindSetter<prCssStyleDeclarationSetCssText, DeclarationTraits, idl::NullToEmptyString>),
    jsAttribute("length", jsBind<prCssStyleDeclarationLength, idl::UnsignedLong, DeclarationTraits>),
    jsOperation("item", 1, declarationItem),
    jsOperation("getPropertyValue", 1, propertyMethod<PropertyMethod_GetValue>),
    jsOperation("getPropertyPriority", 1, propertyMethod<PropertyMethod_GetPriority>),
    jsOperation("setProperty", 2, declarationSetProperty),
    jsOperation("removeProperty", 1, propertyMethod<PropertyMethod_Remove>),
    jsAttribute("parentRule", jsBind<prCssStyleDeclarationParentRule, RuleResult<PrCssRule>, DeclarationTraits>),
};

template <size_t Count>
constexpr PrJsClassDesc classDesc(const PrJsHostClass* hostClass, PrStringView parent,
        const PrJsMember (&members)[Count], PrJsClassFlags flags = 0) {
    return {
        .name = hostClass->name,
        .parent = parent,
        .hostClass = hostClass,
        .members = members,
        .memberCount = uint32_t(Count),
        .flags = flags,
    };
}

constexpr PrJsClassDesc classDesc(const PrJsHostClass* hostClass, PrStringView parent) {
    return {.name = hostClass->name, .parent = parent, .hostClass = hostClass};
}

constexpr PrJsClassDesc kSheet = {
    .name = "CSSStyleSheet",
    .parent = "StyleSheet",
    .hostClass = &kSheetClass,
    .constructor = sheetConstruct,
    .members = kSheetMembers,
    .memberCount = countOf(kSheetMembers),
};

// The interfaces, each after the interface that it inherits.
constexpr PrJsClassDesc kInterfaces[] = {
    classDesc(&kMediaListClass, {}, kMediaListMembers),
    classDesc(&kStyleSheetClass, {}, kStyleSheetMembers),
    kSheet,
    classDesc(&kRuleListClass, {}, kRuleListMembers),
    classDesc(&kSheetListClass, {}, kSheetListMembers),
    classDesc(&kRuleClass, {}, kRuleMembers),
    classDesc(&kGroupingRuleClass, "CSSRule", kGroupingRuleMembers),
    classDesc(&kConditionRuleClass, "CSSGroupingRule", kConditionRuleMembers),
    classDesc(&kStyleRuleClass, "CSSGroupingRule", kStyleRuleMembers),
    classDesc(&kImportRuleClass, "CSSRule", kImportRuleMembers),
    classDesc(&kNamespaceRuleClass, "CSSRule", kNamespaceRuleMembers),
    classDesc(&kMediaRuleClass, "CSSConditionRule", kMediaRuleMembers),
    classDesc(&kSupportsRuleClass, "CSSConditionRule", kSupportsRuleMembers),
    classDesc(&kContainerRuleClass, "CSSConditionRule", kContainerRuleMembers),
    classDesc(&kNestedDeclarationsClass, "CSSRule", kNestedDeclarationsMembers),
    classDesc(&kFontFaceRuleClass, "CSSRule", kFontFaceRuleMembers),
    classDesc(&kPageRuleClass, "CSSGroupingRule", kPageRuleMembers),
    classDesc(&kMarginRuleClass, "CSSRule", kMarginRuleMembers),
    classDesc(&kKeyframesRuleClass, "CSSRule", kKeyframesRuleMembers),
    classDesc(&kKeyframeRuleClass, "CSSRule", kKeyframeRuleMembers),
    classDesc(&kLayerBlockRuleClass, "CSSGroupingRule", kLayerBlockRuleMembers),
    classDesc(&kLayerStatementRuleClass, "CSSRule", kLayerStatementRuleMembers),
    classDesc(&kScopeRuleClass, "CSSGroupingRule", kScopeRuleMembers),
    classDesc(&kStartingStyleRuleClass, "CSSGroupingRule"),
    classDesc(&kCounterStyleRuleClass, "CSSRule", kCounterStyleRuleMembers),
    classDesc(&kPropertyRuleClass, "CSSRule", kPropertyRuleMembers),
    classDesc(&kFontFeatureValuesRuleClass, "CSSRule", kFontFeatureValuesRuleMembers),
    classDesc(&kFeatureMapClass, {}, kFeatureMapMembers),
    classDesc(&kFontPaletteValuesRuleClass, "CSSRule", kFontPaletteValuesRuleMembers),
    classDesc(&kPositionTryRuleClass, "CSSRule", kPositionTryRuleMembers),
    classDesc(&kViewTransitionRuleClass, "CSSRule", kViewTransitionRuleMembers),
    classDesc(&kFunctionRuleClass, "CSSGroupingRule", kFunctionRuleMembers),
    classDesc(&kFunctionDeclarationsClass, "CSSRule", kFunctionDeclarationsMembers),
    classDesc(&kCustomMediaRuleClass, "CSSRule", kCustomMediaRuleMembers),
    classDesc(&kSupportsConditionRuleClass, "CSSGroupingRule", kSupportsConditionRuleMembers),
    classDesc(&kMixinRuleClass, "CSSGroupingRule", kMixinRuleMembers),
    classDesc(&kApplyBlockRuleClass, "CSSGroupingRule", kApplyBlockRuleMembers),
    classDesc(&kApplyStatementRuleClass, "CSSRule", kApplyStatementRuleMembers),
    classDesc(&kContentsBlockRuleClass, "CSSGroupingRule"),
    classDesc(&kContentsStatementRuleClass, "CSSRule"),
    classDesc(&kDeclarationClass, {}, kDeclarationMembers),
    classDesc(&kStylePropertiesClass, "CSSStyleDeclaration"),
    classDesc(&kFontFaceDescriptorsClass, "CSSStyleDeclaration"),
    classDesc(&kPageDescriptorsClass, "CSSStyleDeclaration"),
    classDesc(&kPositionTryDescriptorsClass, "CSSStyleDeclaration"),
    classDesc(&kFunctionDescriptorsClass, "CSSStyleDeclaration"),
};

// ElementCSSInlineStyle (cssom-1/#elementcssinlinestyle), whose style forwards a set to its cssText.
constexpr PrJsMember kInlineStyleMembers[] = {
    jsAttribute("style", elementInlineStyle<kInternalElementStyle>,
        jsPutForwards<elementInlineStyle<kInternalElementStyle>, "cssText">),
    jsAttribute("attributeStyleMap", elementInlineStyle<kInternalElementStyleMap>),
};

// The members that CSS adds to Element: its geometry (cssom-view-1), and closest and matches (dom/#dom-element-closest,
// dom/#dom-element-matches), whose selectors are CSS's.
constexpr PrJsMember kElementMembers[] = {
    jsOperation("getClientRects", 0, elementClientRects),
    jsOperation("getBoundingClientRect", 0, elementBoundingClientRect),
    jsOperation("scrollIntoView", 0, elementScrollIntoView),
    jsOperation("scroll", 0, elementScroll<prCssElementScroll>),
    jsOperation("scrollTo", 0, elementScroll<prCssElementScroll>),
    jsOperation("scrollBy", 0, elementScroll<prCssElementScrollBy>),
    jsAttribute("scrollTop", elementScrollOffset<prCssElementScrollTop>,
        elementSetScrollOffset<prCssElementSetScrollTop>),
    jsAttribute("scrollLeft", elementScrollOffset<prCssElementScrollLeft>,
        elementSetScrollOffset<prCssElementSetScrollLeft>),
    jsAttribute("scrollWidth", elementMeasure<prCssElementScrollWidth>),
    jsAttribute("scrollHeight", elementMeasure<prCssElementScrollHeight>),
    jsAttribute("clientTop", elementMeasure<prCssElementClientTop>),
    jsAttribute("clientLeft", elementMeasure<prCssElementClientLeft>),
    jsAttribute("clientWidth", elementMeasure<prCssElementClientWidth>),
    jsAttribute("clientHeight", elementMeasure<prCssElementClientHeight>),
    jsOperation("closest", 1, jsBind<prCssElementClosest, idl::Nullable<ElementTraits>, ElementTraits, idl::DomString>),
    jsOperation("matches", 1, jsBind<prCssElementMatches, idl::Boolean, ElementTraits, idl::DomString>),
    jsOperation("webkitMatchesSelector", 1, jsBind<prCssElementMatches, idl::Boolean, ElementTraits, idl::DomString>),
};

// The members of CSSOM View on Document (cssom-view-1/#extensions-to-the-document-interface).
constexpr PrJsMember kDocumentMembers[] = {
    jsOperation("elementFromPoint", 2, documentElementFromPoint),
    jsOperation("elementsFromPoint", 2, documentElementsFromPoint),
    jsOperation("caretPositionFromPoint", 2, documentCaretPositionFromPoint),
    jsAttribute("scrollingElement", documentScrollingElement),
};

constexpr PrJsMember kCaretPositionMembers[] = {
    jsAttribute("offsetNode", caretPositionOffsetNode),
    jsAttribute("offset", caretPositionOffset),
    jsOperation("getClientRect", 0, caretPositionClientRect),
};

// The members of CSSOM View on Range (cssom-view-1/#extensions-to-the-range-interface).
constexpr PrJsMember kRangeMembers[] = {
    jsOperation("getClientRects", 0, rangeClientRects),
    jsOperation("getBoundingClientRect", 0, rangeBoundingClientRect),
};

// Selection's stringifier, whose text is rendered.
constexpr PrJsMember kSelectionMembers[] = {jsOperation("toString", 0, selectionToString)};

constexpr PrJsMember kMediaQueryListMembers[] = {
    jsAttribute("media", mediaQueryListMedia),
    jsAttribute("matches", mediaQueryListMatches),
    jsOperation("addListener", 1, mediaQueryListListener<true>),
    jsOperation("removeListener", 1, mediaQueryListListener<false>),
};

constexpr PrJsMember kMatrixReadOnlyMembers[] = {jsOperation("toString", 0, matrixToString)};
constexpr PrJsMember kMatrixMembers[] = {jsOperation("setMatrixValue", 1, matrixSetMatrixValue)};

// The operations of the CSS namespace (cssom-1/#namespacedef-css).
constexpr PrJsMember kCssMembers[] = {
    jsOperation("escape", 1, cssEscape),
    jsOperation("supports", 1, cssSupports),
    jsOperation("registerProperty", 1, cssRegisterProperty),
};

// DocumentOrShadowRoot's members of CSSOM (cssom-1/#extensions-to-the-document-or-shadow-root-interface).
constexpr PrJsMember kDocumentOrShadowRootMembers[] = {
    jsAttribute("styleSheets", nodeStyleSheets),
    jsAttribute("adoptedStyleSheets", nodeAdoptedStyleSheets, nodeSetAdoptedStyleSheets),
};

constexpr PrJsMember kParentNodeMembers[] = {
    jsOperation("querySelector", 1, querySelector),
    jsOperation("querySelectorAll", 1, querySelectorAll),
};

void defineInterfaces(PrCssJs* binding) {
    PrJsRealm* realm = binding->realm;
    for (const PrJsClassDesc& interface : kInterfaces)
        prJsRealmDefineClass(realm, &interface, binding);

    jsExtendCollection<mapBacking>(realm, "CSSFontFeatureValuesMap", true, binding);
    PrJsHeap* heap = binding->heap;

    // The attributes of each property on CSSStyleProperties, and of each descriptor on its interface, whose context is
    // the property or the descriptor's name.
    for (uint32_t i = 0; i < uint32_t(PrCssProperty_Count); ++i) {
        const PrCssProperty* property = &kProperties.values[i];
        defineAttributes(realm, "CSSStyleProperties", prCssPropertyName(*property), propertyGet, propertySet, property);
    }
    const PrJsMember cssFloat = jsAttribute("cssFloat", propertyGet, propertySet);
    prJsRealmExtendClass(realm, "CSSStyleProperties", &cssFloat, 1,
        const_cast<PrCssProperty*>(&kProperties.values[PrCssProperty_Float]));
    for (const DescriptorList& list : kDescriptorLists) {
        for (uint32_t i = 0; i < list.count; ++i)
            defineAttributes(realm, list.interface, list.names[i], descriptorGet, descriptorSet, &list.names[i]);
    }

    jsExtendClass(realm, "Element", kElementMembers, binding);
    jsExtendClass(realm, "Document", kDocumentMembers, binding);
    jsExtendClass(realm, "Range", kRangeMembers, binding);
    jsExtendClass(realm, "Selection", kSelectionMembers, binding);
    const PrJsClassDesc caretPosition = classDesc(&kCaretPositionClass, {}, kCaretPositionMembers);
    prJsRealmDefineClass(realm, &caretPosition, binding);

    const PrJsClassDesc mediaQueryList = {
        .name = "MediaQueryList",
        .parent = "EventTarget",
        .hostClass = &kMediaQueryListClass,
        .members = kMediaQueryListMembers,
        .memberCount = countOf(kMediaQueryListMembers),
    };
    prJsRealmDefineClass(realm, &mediaQueryList, binding);
    const PrDomEventHandler mediaQueryListHandlers[] = {PrDomEventHandler_onchange};
    prDomJsDefineEventHandlers(binding->dom, "MediaQueryList", mediaQueryListHandlers, countOf(mediaQueryListHandlers));
    prDomJsAddTargetClassifier(binding->dom, mediaQueryListClassOf, nullptr);
    jsExtendClass(realm, "Document", kDocumentOrShadowRootMembers, binding);
    jsExtendClass(realm, "ShadowRoot", kDocumentOrShadowRootMembers, binding);
    const PrStringView parents[] = {"Element", "Document", "DocumentFragment"};
    for (PrStringView parent : parents)
        jsExtendClass(realm, parent, kParentNodeMembers, binding);

    // Geometry's matrices, whose strings are transform lists in CSS's syntax.
    jsExtendClass(realm, "DOMMatrixReadOnly", kMatrixReadOnlyMembers, binding);
    jsExtendClass(realm, "DOMMatrix", kMatrixMembers, binding);
    prDomJsSetMatrixParser(binding->dom, prCssMatrixFromString);

    // cssom-1/#namespacedef-css, to which the Typed OM adds its factories.
    PrJsObject* css = prJsObjectCreateInheriting(heap, prJsRealmObjectPrototype(realm));
    prJsObjectDefineSymbol(heap, css, PrJsWellKnownSymbol_ToStringTag, prJsString(heap, "CSS"),
        PrJsAttribute_Configurable);
    prJsObjectDefineMembers(realm, css, kCssMembers, countOf(kCssMembers), binding);
    cssJsDefineTypedOm(binding, css);
    cssJsDefineHighlights(binding, css);
    cssJsDefineAnimations(binding);
    cssJsDefineFonts(binding);
    cssJsDefineObservers(binding);
    prJsObjectDefine(heap, prJsRealmGlobal(realm), "CSS", prJsObjectValue(css),
        PrJsAttribute_Writable | PrJsAttribute_Configurable);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrCssJs* prCssJsCreate(PrDomJs* dom) {
    PrCssJs* binding = allocZeroed<PrCssJs>();
    binding->dom = dom;
    binding->realm = prDomJsRealm(dom);
    binding->heap = prJsRealmHeap(binding->realm);
    cssJsBindingAttach(binding);
    uint32_t scope = prJsScopeBegin(binding->heap);
    defineInterfaces(binding);
    prJsScopeEnd(binding->heap, scope);
    return binding;
}

void prCssJsDefineInlineStyle(PrCssJs* binding, PrStringView interface) {
    jsExtendClass(binding->realm, interface, kInlineStyleMembers, binding);
}

PrJsValue prCssJsComputedStyle(PrCssJs* binding, PrDomElement* element, PrStringView pseudoElement) {
    PrCssStyleProperties* style = prCssElementComputedStyle(element, pseudoElement);
    PrCssStyleDeclaration* declarations = prCssStylePropertiesAsCssStyleDeclaration(style);
    return prJsObjectValue(cssJsOwnedWrap(binding, &kStylePropertiesClass, declarations, prDomElementAsNode(element),
        CssJsOwnerKind_Node));
}

PrJsValue prCssJsStyleSheet(PrCssJs* binding, PrCssStyleSheet* PR_NULLABLE sheet) {
    return sheetValue(binding, sheet);
}

bool prCssJsScrollToOptionsRead(PrJsCall* call, PrCssScrollToOptions* out) {
    PrJsRealm* realm = prJsCallRealm(call);
    *out = {};
    if (prJsCallArgCount(call) >= 2) {
        out->hasLeft = true;
        out->hasTop = true;
        return prJsValueToNumber(realm, prJsCallArg(call, 0), &out->left) &&
            prJsValueToNumber(realm, prJsCallArg(call, 1), &out->top);
    }
    PrJsValue options = prJsCallArg(call, 0);
    if (prJsValueIsUndefined(options) || prJsValueIsNull(options))
        return true;
    if (prJsValueObject(options) == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "The options are not a dictionary");
    // ScrollOptions's behavior, and then left and top (cssom-view-1/#dictdef-scrolltooptions).
    PrJsValue left = prJsUndefined();
    PrJsValue top = prJsUndefined();
    if (!behaviorRead(realm, options, &out->behavior) || !prJsValueProperty(realm, options, "left", &left))
        return false;
    out->hasLeft = !prJsValueIsUndefined(left);
    if (out->hasLeft && !prJsValueToNumber(realm, left, &out->left))
        return false;
    if (!prJsValueProperty(realm, options, "top", &top))
        return false;
    out->hasTop = !prJsValueIsUndefined(top);
    return !out->hasTop || prJsValueToNumber(realm, top, &out->top);
}

PrJsObject* prCssJsScrollPromise(PrJsRealm* realm, bool scrolled) {
    PrJsObject* promise = prJsObjectCreatePromise(realm);
    if (scrolled)
        prJsPromiseResolve(realm, promise, prJsUndefined());
    else
        prJsPromiseReject(realm, promise, prJsExceptionTake(prJsRealmHeap(realm)));
    return promise;
}

void prCssJsDestroy(PrCssJs* PR_NULLABLE binding) {
    if (binding == nullptr)
        return;
    for (uint32_t i = 0; i < binding->treeCount; ++i)
        prCssValueDestroy(binding->trees[i]);
    prMemoryFree(binding);
}

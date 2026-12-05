// A window's custom element registry (html/#custom-elements). The registry keeps its definitions, finds them, upgrades
// and constructs elements by them, and runs their reactions, and a script host does the work of the script values that
// a definition has: its constructor, its prototype and its lifecycle callbacks, which the host keeps by the
// definition's index. Customized built-in elements are not defined.

#pragma once

#include "pr/base.h"
#include "pr/dom.h"
#include "pr/html.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A window's custom element registry (html/#customelementregistry), which its window owns.
typedef struct PrHtmlCustomElementRegistry PrHtmlCustomElementRegistry;

// A custom element definition (html/#custom-element-definition), which lives as long as its registry.
typedef struct PrHtmlCustomElementDefinition PrHtmlCustomElementDefinition;

// What a script host does for a registry, with the script values of its definitions.
typedef struct PrHtmlCustomElementHost {
    void* PR_NULLABLE context;

    // Calls the definition's constructor as new does. Returns false, with the exception reported, if it throws, and
    // otherwise writes the element that it returned, or null if it returned anything else.
    bool (*PR_NONNULL construct)(void* PR_NULLABLE context, const PrHtmlCustomElementDefinition* definition,
        PrDomElement* PR_NULLABLE* PR_NONNULL out);

    // Calls the lifecycle callback of the reaction, with the element as this, and reports any exception that it throws.
    void (*PR_NONNULL invoke)(void* PR_NULLABLE context, PrDomElement* element,
        const PrHtmlCustomElementDefinition* definition, const PrDomCustomReaction* reaction);

    // Reports an exception at the window (html/#report-the-exception): a DOMException with the error name `name`, or a
    // TypeError for "TypeError", with `message`.
    void (*PR_NONNULL report)(void* PR_NULLABLE context, PrStringView name, PrStringView message);

    // Runs `run` with `data` in a microtask (html/#queue-a-microtask), or `drop` with `data` if it never runs.
    void (*PR_NONNULL queueMicrotask)(void* PR_NULLABLE context, void (*PR_NONNULL run)(void* data),
        void (*PR_NONNULL drop)(void* data), void* data);

    // Called once the definition is added, after its candidates are queued to upgrade, for the promises that
    // whenDefined() made for its name to resolve.
    void (*PR_NONNULL defined)(void* PR_NULLABLE context, const PrHtmlCustomElementDefinition* definition);
} PrHtmlCustomElementHost;

// Gives the window's registry the host that keeps its script values, which the window copies, or with null, lets the
// host go: the registry defines nothing from then on, and its definitions do nothing. The window owns the registry,
// which each of its documents uses, and which lives as long as the window, as the elements that name its definitions
// may.
void prHtmlWindowSetCustomElementHost(PrHtmlWindow* window, const PrHtmlCustomElementHost* PR_NULLABLE host);

// Returns the window's registry, or null while it has no host.
PrHtmlCustomElementRegistry* PR_NULLABLE prHtmlWindowCustomElementRegistry(PrHtmlWindow* window);

// The lifecycle callbacks that a definition has, by PrDomCustomCallback, as bits.
typedef uint8_t PrHtmlCustomCallbacks;

// What a definition is made of, as define() reads it from its constructor.
typedef struct PrHtmlCustomElementDesc {
    PrStringView name;
    const void* constructor;    // the constructor's identity, which no other definition's shares
    PrHtmlCustomCallbacks callbacks;
    const PrStringView* PR_NULLABLE observedAttributes;
    uint32_t observedAttributeCount;
    bool disableInternals;
    bool disableShadow;
    bool formAssociated;
} PrHtmlCustomElementDesc;

// The steps of define() (html/#dom-customelementregistry-define) before it reads the constructor's members: Syntax for
// a name that is not a valid custom element name, and NotSupported for a name or a constructor that a definition has,
// for an `extends` (a customized built-in element), or while another define() reads its constructor's members. Once it
// returns Ok, define() reads them, and ends with prHtmlCustomElementRegistryDefineEnd.
PrStatus prHtmlCustomElementRegistryDefineBegin(PrHtmlCustomElementRegistry* registry, PrStringView name,
    const void* constructor, bool extends);

// Ends a define() that began: adds the definition that `desc` describes, queues the upgrades of its candidates in the
// window's document, and tells the host, or adds nothing if reading the constructor's members threw, with `desc` null.
// Returns the definition, or null without one.
PrHtmlCustomElementDefinition* PR_NULLABLE prHtmlCustomElementRegistryDefineEnd(PrHtmlCustomElementRegistry* registry,
    const PrHtmlCustomElementDesc* PR_NULLABLE desc);

// Returns the definition of `name`, or of the constructor that `constructor` identifies, or null if the registry has
// none.
PrHtmlCustomElementDefinition* PR_NULLABLE prHtmlCustomElementRegistryFind(PrHtmlCustomElementRegistry* registry,
    PrStringView name);
PrHtmlCustomElementDefinition* PR_NULLABLE prHtmlCustomElementRegistryFindConstructor(
    PrHtmlCustomElementRegistry* registry, const void* constructor);

// The steps of an HTML element constructor (html/#html-element-constructors) for the definition of new.target: writes a
// new element of the window's document if no element is being upgraded, and otherwise the element being upgraded, which
// is constructed from then on. Returns InvalidState, which script throws as a TypeError, for an element that a
// constructor has already constructed. The caller holds a reference to the element.
PrStatus prHtmlCustomElementRegistryConstruct(PrHtmlCustomElementRegistry* registry,
    PrHtmlCustomElementDefinition* definition, PrDomElement* PR_NULLABLE* PR_NONNULL out);

// The steps of attachInternals() (html/#dom-attachinternals): NotSupported for an element that has an is value, that
// the registry does not define, whose definition disables internals, whose internals are attached, or that is neither
// precustomized nor custom. Otherwise attaches its internals.
PrStatus prHtmlCustomElementRegistryAttachInternals(PrHtmlCustomElementRegistry* registry, PrDomElement* element);

// A definition's name, and its index, its place among the registry's definitions in the order that they were added.
PrStringView prHtmlCustomElementDefinitionName(const PrHtmlCustomElementDefinition* definition);
uint32_t prHtmlCustomElementDefinitionIndex(const PrHtmlCustomElementDefinition* definition);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

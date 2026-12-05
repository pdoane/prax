// A window's custom element registry (pr/html_custom_elements.h). The registry gives lib/dom its hooks
// (PrDomCustomElementRegistry), and passes the work of script values on to its host. Without a host, the hooks find
// nothing and run nothing.

#include "html/src/html_custom_elements.h"

#include "pr/alloc.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/string_array.h"

#include "dom/src/dom_custom.h"
#include "html/src/html_window.h"

PR_ASSUME_NONNULL_BEGIN

using namespace pr;

struct PrHtmlCustomElementDefinition {
    PrRawString name;
    const void* constructor;
    uint32_t index;
    PrHtmlCustomCallbacks callbacks;
    RawArray<PrRawString> observed;     // html/#concept-custom-element-definition-observed-attributes
    bool disableInternals;
    bool disableShadow;
    bool formAssociated;

    // html/#concept-custom-element-definition-construction-stack, where null is the already constructed marker
    RawArray<PrDomElement*> stack;
};

struct PrHtmlCustomElementRegistry {
    PrDomCustomElementRegistry hooks;
    PrHtmlCustomElementHost host;
    bool hasHost;
    PrHtmlWindow* window;
    RawArray<PrHtmlCustomElementDefinition*> definitions;
    bool running;   // html/#element-definition-is-running
};

namespace pr_impl {

namespace {

PrHtmlCustomElementRegistry* registryOf(void* PR_NULLABLE context) {
    return static_cast<PrHtmlCustomElementRegistry*>(context);
}

PrHtmlCustomElementDefinition* definitionOf(void* definition) {
    return static_cast<PrHtmlCustomElementDefinition*>(definition);
}

// html/#look-up-a-custom-element-definition for an autonomous custom element, whose name is its local name.
void* PR_NULLABLE lookup(void* PR_NULLABLE context, PrStringView localName, PrStringView is) {
    (void)is;
    PrHtmlCustomElementRegistry* registry = registryOf(context);
    return registry->hasHost ? prHtmlCustomElementRegistryFind(registry, localName) : nullptr;
}

// Reports an error of the registry's elements to its host, unless the window closed and took the host away, as script
// that a constructor runs may close it.
void hostReport(PrHtmlCustomElementRegistry* registry, PrStringView name, PrStringView message) {
    if (registry->hasHost)
        registry->host.report(registry->host.context, name, message);
}

bool observes(void* PR_NULLABLE context, void* definition, PrDomCustomCallback callback, PrStringView name) {
    const PrHtmlCustomElementDefinition* held = definitionOf(definition);
    if (!registryOf(context)->hasHost || (held->callbacks & (1u << callback)) == 0)
        return false;
    if (callback != PrDomCustomCallback_AttributeChanged)
        return true;
    for (uint32_t i = 0; i < held->observed.count; ++i) {
        if (prRawStringView(&held->observed.data[i]) == name)
            return true;
    }
    return false;
}

// The construction step of html/#concept-upgrade-an-element: the element waits on the definition's construction stack
// while the constructor runs, and the HTML element constructor answers it.
bool upgrade(void* PR_NULLABLE context, PrDomElement* element, void* definition) {
    PrHtmlCustomElementRegistry* registry = registryOf(context);
    PrHtmlCustomElementDefinition* held = definitionOf(definition);
    if (!registry->hasHost)
        return false;
    if (held->disableShadow && prDomElementHostedShadowRoot(element) != nullptr) {
        hostReport(registry, "NotSupportedError", "The definition disables shadow roots");
        return false;
    }
    held->stack.push(element);
    PrDomElement* constructed = nullptr;
    bool ok = registry->host.construct(registry->host.context, held, &constructed);
    held->stack.pop();
    if (ok && constructed != element) {
        hostReport(registry, "TypeError", "The constructor did not answer the element being upgraded");
        ok = false;
    }
    return ok;
}

// Calls the definition's constructor, as dom/#concept-create-element does with the synchronous custom elements flag.
PrDomElement* PR_NULLABLE construct(void* PR_NULLABLE context, void* definition) {
    PrHtmlCustomElementRegistry* registry = registryOf(context);
    if (!registry->hasHost)
        return nullptr;
    PrDomElement* element = nullptr;
    if (!registry->host.construct(registry->host.context, definitionOf(definition), &element))
        return nullptr;
    if (element == nullptr) {
        hostReport(registry, "TypeError", "The constructor did not answer an element");
        return nullptr;
    }
    prDomNodeRetain(prDomElementAsNode(element));
    return element;
}

void report(void* PR_NULLABLE context, PrStringView name) {
    hostReport(registryOf(context), name, "The constructor did not answer a valid element");
}

void invoke(void* PR_NULLABLE context, PrDomElement* element, void* definition, const PrDomCustomReaction* reaction) {
    PrHtmlCustomElementRegistry* registry = registryOf(context);
    if (registry->hasHost)
        registry->host.invoke(registry->host.context, element, definitionOf(definition), reaction);
}

// Without a host, the reactions run at once, and do nothing.
void queueMicrotask(void* PR_NULLABLE context, void (*run)(void* data), void (*drop)(void* data), void* data) {
    PrHtmlCustomElementRegistry* registry = registryOf(context);
    if (registry->hasHost)
        registry->host.queueMicrotask(registry->host.context, run, drop, data);
    else
        run(data);
}

void definitionDestroy(PrHtmlCustomElementDefinition* definition) {
    prRawStringReset(&definition->name);
    stringsReset(&definition->observed);
    definition->stack.reset();
    prMemoryFree(definition);
}

} // namespace

void htmlCustomElementRegistryDestroy(PrHtmlCustomElementRegistry* PR_NULLABLE registry) {
    if (registry == nullptr)
        return;
    for (uint32_t i = 0; i < registry->definitions.count; ++i)
        definitionDestroy(registry->definitions.data[i]);
    registry->definitions.reset();
    prMemoryFree(registry);
}

} // namespace pr_impl

using namespace pr_impl;

void prHtmlWindowSetCustomElementHost(PrHtmlWindow* window, const PrHtmlCustomElementHost* PR_NULLABLE host) {
    PrHtmlCustomElementRegistry* registry = window->customElementRegistry;
    if (registry == nullptr && host == nullptr)
        return;
    if (registry == nullptr) {
        registry = allocZeroed<PrHtmlCustomElementRegistry>();
        registry->hooks = {
            .context = registry,
            .agent = window->agent,
            .lookup = lookup,
            .observes = observes,
            .upgrade = upgrade,
            .construct = construct,
            .report = report,
            .invoke = invoke,
            .queueMicrotask = queueMicrotask,
        };
        registry->window = window;
        window->customElementRegistry = registry;
        prHtmlWindowSetCustomElementRegistry(window, &registry->hooks);
    }
    registry->hasHost = host != nullptr;
    registry->host = host != nullptr ? *host : PrHtmlCustomElementHost{};
}

PrHtmlCustomElementRegistry* PR_NULLABLE prHtmlWindowCustomElementRegistry(PrHtmlWindow* window) {
    PrHtmlCustomElementRegistry* registry = window->customElementRegistry;
    return registry != nullptr && registry->hasHost ? registry : nullptr;
}

PrStatus prHtmlCustomElementRegistryDefineBegin(PrHtmlCustomElementRegistry* registry, PrStringView name,
        const void* constructor, bool extends) {
    if (!prDomIsValidCustomElementName(name))
        return PrStatus_Syntax;
    if (prHtmlCustomElementRegistryFind(registry, name) != nullptr ||
            prHtmlCustomElementRegistryFindConstructor(registry, constructor) != nullptr || extends ||
            registry->running)
        return PrStatus_NotSupported;
    registry->running = true;
    return PrStatus_Ok;
}

PrHtmlCustomElementDefinition* PR_NULLABLE prHtmlCustomElementRegistryDefineEnd(PrHtmlCustomElementRegistry* registry,
        const PrHtmlCustomElementDesc* PR_NULLABLE desc) {
    registry->running = false;
    if (desc == nullptr)
        return nullptr;
    PrHtmlCustomElementDefinition* definition = allocZeroed<PrHtmlCustomElementDefinition>();
    definition->name = prRawStringCopy(desc->name);
    definition->constructor = desc->constructor;
    definition->index = registry->definitions.count;
    definition->callbacks = desc->callbacks;
    for (uint32_t i = 0; i < desc->observedAttributeCount; ++i)
        definition->observed.push(prRawStringCopy(desc->observedAttributes[i]));
    definition->disableInternals = desc->disableInternals;
    definition->disableShadow = desc->disableShadow;
    definition->formAssociated = desc->formAssociated;
    registry->definitions.push(definition);
    prDomDocumentUpgradeCandidates(registry->window->document, desc->name, definition);
    registry->host.defined(registry->host.context, definition);
    return definition;
}

PrHtmlCustomElementDefinition* PR_NULLABLE prHtmlCustomElementRegistryFind(PrHtmlCustomElementRegistry* registry,
        PrStringView name) {
    for (uint32_t i = 0; i < registry->definitions.count; ++i) {
        if (prRawStringView(&registry->definitions.data[i]->name) == name)
            return registry->definitions.data[i];
    }
    return nullptr;
}

PrHtmlCustomElementDefinition* PR_NULLABLE prHtmlCustomElementRegistryFindConstructor(
        PrHtmlCustomElementRegistry* registry, const void* constructor) {
    for (uint32_t i = 0; i < registry->definitions.count; ++i) {
        if (registry->definitions.data[i]->constructor == constructor)
            return registry->definitions.data[i];
    }
    return nullptr;
}

PrStatus prHtmlCustomElementRegistryConstruct(PrHtmlCustomElementRegistry* registry,
        PrHtmlCustomElementDefinition* definition, PrDomElement* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (definition->stack.count == 0) {
        *out = prDomElementCreateCustom(registry->window->document, prRawStringView(&definition->name), definition);
        return PrStatus_Ok;
    }
    PrDomElement*& last = definition->stack.data[definition->stack.count - 1];
    if (last == nullptr)
        return PrStatus_InvalidState;
    *out = last;
    prDomNodeRetain(prDomElementAsNode(last));
    last = nullptr;
    return PrStatus_Ok;
}

PrStatus prHtmlCustomElementRegistryAttachInternals(PrHtmlCustomElementRegistry* registry, PrDomElement* element) {
    if (element->state != nullptr && element->state->custom != nullptr &&
            !prRawStringIsNull(&element->state->custom->is))
        return PrStatus_NotSupported;
    PrHtmlCustomElementDefinition* definition = nullptr;
    if (prDomElementNamespace(element) == PrDomNamespace_Html)
        definition = prHtmlCustomElementRegistryFind(registry, prDomElementLocalName(element));
    PrDomCustomElementState state = prDomElementCustomElementState(element);
    if (definition == nullptr || definition->disableInternals ||
            (state != PrDomCustomElementState_Precustomized && state != PrDomCustomElementState_Custom))
        return PrStatus_NotSupported;
    return prDomElementAttachInternals(element) ? PrStatus_Ok : PrStatus_NotSupported;
}

PrStringView prHtmlCustomElementDefinitionName(const PrHtmlCustomElementDefinition* definition) {
    return prRawStringView(&definition->name);
}

uint32_t prHtmlCustomElementDefinitionIndex(const PrHtmlCustomElementDefinition* definition) {
    return definition->index;
}

PR_ASSUME_NONNULL_END

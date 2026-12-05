// Host classes (js_class.h).
//
// webidl - https://webidl.spec.whatwg.org/

#include "pr/js_class.h"
#include "js/src/js_class.h"

#include "pr/assert.h"
#include "pr/js.h"

#include "js/src/js_api.h"
#include "js/src/js_iterator.h"

namespace pr_impl {

namespace {

PrJsObject* PR_NULLABLE classObject(PrJsRealm* realm, JsObject* table, PrStringView name) {
    return prJsValueObject(prJsObjectOwnProperty(prJsRealmHeap(realm), static_cast<PrJsObject*>(table), name));
}

// Returns the @@unscopables object of the named class. Creates it, and defines it on the prototype, if the class does
// not have one yet.
PrJsObject* classUnscopables(PrJsRealm* realm, PrStringView name, PrJsObject* prototype) {
    if (PrJsObject* unscopables = classObject(realm, realm->classUnscopables, name))
        return unscopables;
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsObject* unscopables = prJsObjectCreateInheriting(heap, nullptr);
    prJsObjectDefine(heap, static_cast<PrJsObject*>(realm->classUnscopables), name, prJsObjectValue(unscopables),
        PrJsAttribute_All);
    prJsObjectDefineSymbol(heap, prototype, PrJsWellKnownSymbol_Unscopables, prJsObjectValue(unscopables),
        PrJsAttribute_Configurable);
    return unscopables;
}

// The key of a class's name in the realm's table of classes, which is never 0.
uintptr_t classNameKey(PrJsRealm* realm, PrStringView name) {
    return uintptr_t(jsNameFromText(realm->heap, name)) + 1;
}

// The index of the named class among the realm's, or kArrayMissing.
uint32_t classIndex(PrJsRealm* realm, PrStringView name) {
    uint32_t found = realm->classNames.find(classNameKey(realm, name));
    return found != kArrayMissing ? realm->classNames.values.data[found] : kArrayMissing;
}

// The index of a host class in the realm's tables of prototypes and Instance members (JsRealm::hostPrototypes).
uint32_t hostIndex(const PrJsRealm* realm, const PrJsHostClass* hostClass) {
    uint32_t found = realm->hostPrototypes.find(uintptr_t(hostClass));
    PR_ASSERT(found != kArrayMissing);
    return realm->hostPrototypes.values.data[found];
}

// The Instance members of the class's parent, which a class with none of its own shares, or null for none.
JsObject* PR_NULLABLE parentUnforgeables(PrJsRealm* realm, const PrJsClassDesc& desc) {
    if (desc.parent.data == nullptr)
        return nullptr;
    const PrJsHostClass* parent = realm->classes.data[classIndex(realm, desc.parent)].desc.hostClass;
    return parent != nullptr ? realm->hostUnforgeables.data[hostIndex(realm, parent)] : nullptr;
}

// The object that holds the named class's Instance members, which its wrappers take (PrJsMemberPlace_Instance): its
// own, which begins with its parent's, made once the class has a member of its own.
PrJsObject* classUnforgeables(PrJsRealm* realm, PrStringView name) {
    const PrJsClassDesc& desc = realm->classes.data[classIndex(realm, name)].desc;
    PR_ASSERT(desc.hostClass != nullptr);
    uint32_t index = hostIndex(realm, desc.hostClass);
    // The members come before any wrapper of the class takes them.
    PR_ASSERT(realm->hostUnforgeableShapes.data[index] == nullptr);
    JsObject* parent = parentUnforgeables(realm, desc);
    JsObject* own = realm->hostUnforgeables.data[index];
    if (own == nullptr || own == parent) {
        own = jsObjectCreate(realm->heap, nullptr, JsObjectClass_Plain);
        if (parent != nullptr)
            jsCopyOwnNamed(realm->heap, parent, own);
        realm->hostUnforgeables.data[index] = own;
    }
    return jsApiObject(own);
}

// Defines each member on the object or objects that its `place` names, and records unscopable members in the class's
// @@unscopables object. A class without a prototype defines every member on its constructor.
void classMembers(PrJsRealm* realm, PrStringView name, PrJsObject* PR_NULLABLE prototype, PrJsObject* constructor,
        const PrJsMember* PR_NULLABLE members, uint32_t count, void* PR_NULLABLE context) {
    // The Global class's regular members are the global object's own, and its constants are its prototype's.
    bool global = prototype != nullptr && prototype == realm->globalClassPrototype;
    for (uint32_t i = 0; i < count; ++i) {
        const PrJsMember& member = members[i];
        // A realm that is not a secure context has none of the [SecureContext] members, nor their unscopables.
        if ((member.flags & PrJsMemberFlag_SecureContext) != 0 && realm->insecure)
            continue;
        // An Instance member is each wrapper's own, and the global object is its class's one object.
        if (member.place == PrJsMemberPlace_Instance) {
            PrJsObject* holder = global ? prJsRealmGlobal(realm) : classUnforgeables(realm, name);
            prJsObjectDefineMembers(realm, holder, &member, 1, context);
            continue;
        }
        if (member.place != PrJsMemberPlace_Prototype)
            prJsObjectDefineMembers(realm, constructor, &member, 1, context);
        PR_ASSERT(prototype != nullptr || member.place != PrJsMemberPlace_Prototype);
        if (member.place == PrJsMemberPlace_Constructor || prototype == nullptr)
            continue;
        PrJsObject* holder = prototype;
        if (global && member.place == PrJsMemberPlace_Prototype)
            holder = prJsRealmGlobal(realm);
        prJsObjectDefineMembers(realm, holder, &member, 1, context);
        if ((member.flags & PrJsMemberFlag_Unscopable) != 0)
            prJsObjectDefine(prJsRealmHeap(realm), classUnscopables(realm, name, prototype), member.name,
                prJsBool(true), PrJsAttribute_All);
    }
}

// Gives a class Array.prototype's values as its @@iterator, and with `members`, as an iterable class, its entries,
// keys, values and forEach too (ecma262/#sec-array.prototype, webidl/#es-iterable).
void classIteration(PrJsRealm* realm, PrJsObject* prototype, bool members) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    const PrStringView names[] = {"entries", "keys", "values", "forEach"};
    for (PrStringView name : names) {
        PrJsValue function = prJsObjectOwnProperty(heap, static_cast<PrJsObject*>(realm->arrayPrototype), name);
        if (members) {
            prJsObjectDefine(heap, prototype, name, function,
                PrJsAttribute_Writable | PrJsAttribute_Enumerable | PrJsAttribute_Configurable);
        }
        if (name == "values")
            prJsObjectDefineSymbol(heap, prototype, PrJsWellKnownSymbol_Iterator, function,
                PrJsAttribute_Writable | PrJsAttribute_Configurable);
    }
}

// Gives a pair iterable class its entries, keys, values, forEach and @@iterator, which is its entries, and its iterator
// prototype (webidl/#es-iterable).
void classPairIteration(PrJsRealm* realm, PrStringView name, const PrJsHostClass* hostClass, PrJsObject* prototype) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    JsObject* iterators = jsPairIteratorPrototype(realm, name);
    const PrJsIterationKind kinds[] = {PrJsIterationKind_Entries, PrJsIterationKind_Keys, PrJsIterationKind_Values};
    const PrStringView names[] = {"entries", "keys", "values"};
    for (uint32_t i = 0; i < 3; ++i) {
        PrJsValue function = jsCellValue(jsPairIteratorFunction(realm, names[i], kinds[i], hostClass, iterators));
        prJsObjectDefine(heap, prototype, names[i], function, PrJsAttribute_All);
        if (kinds[i] == PrJsIterationKind_Entries)
            prJsObjectDefineSymbol(heap, prototype, PrJsWellKnownSymbol_Iterator, function,
                PrJsAttribute_Writable | PrJsAttribute_Configurable);
    }
    prJsObjectDefine(heap, prototype, "forEach", jsCellValue(jsPairForEachFunction(realm, hostClass)),
        PrJsAttribute_All);
}

// Returns true if the class supports indexed properties, which its host class gives and its parent's does not, and has
// a length attribute, which takes Array.prototype.values as its @@iterator if it is not iterable
// (webidl/#define-the-iteration-methods).
bool indexedWithLength(const PrJsClassDesc* desc) {
    const PrJsHostClass* hostClass = desc->hostClass;
    if (hostClass == nullptr || hostClass->indexFn == nullptr ||
            (hostClass->parent != nullptr && hostClass->parent->indexFn != nullptr))
        return false;
    for (uint32_t i = 0; i < desc->memberCount; ++i) {
        const PrJsMember& member = desc->members[i];
        if (member.name == "length" && member.kind == PrJsMemberKind_Accessor &&
                member.place != PrJsMemberPlace_Constructor)
            return true;
    }
    return false;
}

// The constructor of a class that has no constructor steps. It always throws (webidl/#interface-object).
bool classIllegalConstructor(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, "Illegal constructor");
}

// The name that the realm finds a class by: its qualified name if a namespace holds it.
PrStringView recordName(const JsClassRecord& record) {
    return prRawStringIsNull(&record.qualifiedName) ? record.desc.name : prRawStringView(&record.qualifiedName);
}

// The object that holds a class's constructor: its namespace object, or the global object.
PrJsObject* classHolder(PrJsRealm* realm, const PrJsClassDesc& desc) {
    return desc.namespaceObject != nullptr ? desc.namespaceObject : prJsRealmGlobal(realm);
}

// The context of a placeholder (classPlaceholder): the class's index, and the slot of the constructor that it stands in
// for: 0 for the class's own, and k + 1 for its legacy factory function k.
void* placeholderContext(uint32_t index, uint32_t slot) {
    return reinterpret_cast<void*>(uintptr_t(index) << 16 | slot);
}

uint32_t placeholderIndex(const void* PR_NULLABLE context) {
    return uint32_t(uintptr_t(context) >> 16);
}

uint32_t placeholderSlot(const void* PR_NULLABLE context) {
    return uint32_t(uintptr_t(context) & 0xffff);
}

// The name of the property that a placeholder's slot stands in for. A factory's name stays where it is when the realm's
// records move.
PrStringView placeholderName(PrJsRealm* realm, uint32_t index, uint32_t slot) {
    const JsClassRecord& record = realm->classes.data[index];
    if (slot == 0)
        return record.desc.name;
    return prRawStringView(&record.factories.data[slot - 1].name);
}

// Forgets a placeholder whose property script wrote.
void dropPlaceholder(PrJsRealm* realm, uint32_t index, uint32_t slot) {
    if (slot == 0)
        realm->classes.data[index].placeholder = nullptr;
    else
        realm->classes.data[index].factories.data[slot - 1].placeholder = nullptr;
}

// Puts `value` in place of a placeholder on its holder, unless script replaced or deleted the property.
void replacePlaceholder(PrJsRealm* realm, PrJsObject* holder, PrStringView name, JsObject* placeholder, PrJsObject* value) {
    JsProperty found = jsFindOwn(realm->heap, holder, jsKeyName(jsNameFromText(realm->heap, name)));
    if (found.value != nullptr && (found.flags & JsPropertyFlag_Accessor) != 0 &&
            static_cast<const JsAccessor*>(jsCellOf(*found.value))->getter == jsCellValue(placeholder))
        prJsObjectDefine(prJsRealmHeap(realm), holder, name, prJsObjectValue(value),
            PrJsAttribute_Writable | PrJsAttribute_Configurable);
}

// Makes a class's legacy factory function, whose prototype property is the class's prototype, unwritable, and puts it
// in place of its placeholder (webidl/#legacy-factory-functions).
void makeFactory(PrJsRealm* realm, uint32_t index, uint32_t k, PrJsObject* prototype) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    JsClassFactory& factory = realm->classes.data[index].factories.data[k];
    PrJsObject* function = prJsObjectCreateFunction(realm, prRawStringView(&factory.name), factory.length, factory.fn,
        factory.context);
    function->isConstructor = true;
    jsRequireArguments(function, factory.length);
    jsDefineOwn(heap, function, jsKeyName(heap->namePrototype), jsCellValue(prototype), 0);
    factory.function = function;
    JsObject* placeholder = factory.placeholder;
    factory.placeholder = nullptr;
    if (placeholder != nullptr)
        replacePlaceholder(realm, classHolder(realm, realm->classes.data[index].desc), prRawStringView(&factory.name),
            placeholder, function);
}

// Makes the objects of the realm's class at `index`, once: its parent's first, then its prototype and constructor,
// which takes the place of its placeholder on its holder, its members, and the members of the extensions that waited
// for it.
void build(PrJsRealm* realm, uint32_t index) {
    if (realm->classes.data[index].built)
        return;
    realm->classes.data[index].built = true;
    // Making objects may grow nothing of the realm's classes, but a copy reads no moved record.
    const PrJsClassDesc desc = realm->classes.data[index].desc;
    void* context = realm->classes.data[index].context;
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsObject* parentPrototype = prJsRealmObjectPrototype(realm);
    PrJsObject* parentConstructor = jsApiObject(realm->functionPrototype);
    if ((desc.flags & PrJsClassFlag_ErrorPrototype) != 0) {
        PR_ASSERT(desc.parent.data == nullptr);
        parentPrototype = jsApiObject(realm->errorPrototypes[PrJsErrorKind_Error]);
    }
    if (desc.parent.data != nullptr) {
        parentPrototype = prJsRealmClassPrototype(realm, desc.parent);
        parentConstructor = prJsRealmClassConstructor(realm, desc.parent);
        PR_ASSERT(parentPrototype != nullptr && parentConstructor != nullptr);
    }
    PrJsNativeFn steps = desc.constructor != nullptr ? desc.constructor : classIllegalConstructor;
    PrStringView name = recordName(realm->classes.data[index]);
    PrJsObject* prototype = nullptr;
    PrJsObject* constructor = nullptr;
    if ((desc.flags & PrJsClassFlag_NoPrototype) != 0) {
        PR_ASSERT(desc.hostClass == nullptr && desc.parent.data == nullptr);
        constructor = prJsObjectCreateFunction(realm, desc.name, desc.length, steps, context);
    } else {
        prototype = prJsObjectCreateInheriting(heap, parentPrototype);
        constructor = prJsObjectCreateConstructor(realm, desc.name, desc.length, steps, context, prototype);
        prJsObjectSetPrototype(heap, constructor, parentConstructor);
        prJsObjectDefineSymbol(heap, prototype, PrJsWellKnownSymbol_ToStringTag, prJsString(heap, name),
            PrJsAttribute_Configurable);
        prJsObjectDefine(heap, static_cast<PrJsObject*>(realm->classPrototypes), name, prJsObjectValue(prototype),
            PrJsAttribute_All);
        if (desc.hostClass != nullptr) {
            prJsRealmSetPrototype(realm, desc.hostClass, prototype);
            // A class's wrappers take its parent's Instance members, until it has some of its own.
            realm->hostUnforgeables.data[hostIndex(realm, desc.hostClass)] = parentUnforgeables(realm, desc);
        }
        if ((desc.flags & PrJsClassFlag_Global) != 0) {
            PR_ASSERT(realm->globalClassPrototype == nullptr);
            realm->globalClassPrototype = prototype;
            // The prototypes of a [Global] interface and of those that it inherits from
            // (webidl/#interface-prototype-object).
            for (JsObject* p = prototype; p != nullptr; p = p->proto)
                p->immutablePrototype = true;
        }
    }
    jsRequireArguments(constructor, desc.length);
    prJsObjectDefine(heap, static_cast<PrJsObject*>(realm->classConstructors), name, prJsObjectValue(constructor),
        PrJsAttribute_All);
    // The constructor takes the placeholder's place, unless script replaced or deleted the property.
    JsObject* placeholder = realm->classes.data[index].placeholder;
    realm->classes.data[index].placeholder = nullptr;
    if (placeholder != nullptr)
        replacePlaceholder(realm, classHolder(realm, desc), desc.name, placeholder, constructor);
    for (uint32_t k = 0; k < realm->classes.data[index].factories.count; ++k)
        makeFactory(realm, index, k, prototype);
    classMembers(realm, name, prototype, constructor, desc.members, desc.memberCount, context);
    bool iterable = (desc.flags & PrJsClassFlag_Iterable) != 0;
    if (iterable || ((desc.flags & PrJsClassFlag_PairIterable) == 0 && indexedWithLength(&desc))) {
        PR_ASSERT(prototype != nullptr);
        classIteration(realm, prototype, iterable);
    }
    if ((desc.flags & PrJsClassFlag_PairIterable) != 0) {
        PR_ASSERT(prototype != nullptr && desc.hostClass != nullptr);
        classPairIteration(realm, name, desc.hostClass, prototype);
    }
    // The extensions are taken first, as their members may make other classes.
    RawArray<JsClassExtension> extensions = realm->classes.data[index].extensions;
    realm->classes.data[index].extensions = {};
    for (uint32_t i = 0; i < extensions.count; ++i) {
        JsClassExtension& extension = extensions.data[i];
        classMembers(realm, name, prototype, constructor, extension.members, extension.count, extension.context);
        jsClassExtensionReset(&extension);
    }
    extensions.reset();
    prJsScopeEnd(heap, scope);
}

// A class's placeholder (JsClassRecord), which its holder's property has as its getter and its setter until the realm
// makes the class, or a legacy factory function's, until the realm makes it with its class (placeholderContext).
// Reading the property makes the class, and gives the constructor. Writing it does what OrdinarySet does with the
// writable data property that the constructor's property is (ecma262/#sec-ordinarysetwithowndescriptor): the holder's
// property takes the value, and a receiver that inherits it, or that stands for the holder, as a WindowProxy does, sets
// its own property's value, or defines one.
bool classPlaceholder(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    uint32_t index = placeholderIndex(context);
    uint32_t slot = placeholderSlot(context);
    if (prJsCallArgCount(call) == 0) {
        build(realm, index);
        const JsClassRecord& record = realm->classes.data[index];
        PrJsObject* constructor = prJsRealmClassConstructor(realm, recordName(record));
        if (slot != 0)
            constructor = static_cast<PrJsObject*>(record.factories.data[slot - 1].function);
        return prJsCallReturn(call, prJsObjectValue(constructor));
    }
    PrStringView name = placeholderName(realm, index, slot);
    PrJsObject* holder = classHolder(realm, realm->classes.data[index].desc);
    PrJsValue value = prJsCallArg(call, 0);
    JsObject* receiver = jsObjectOf(prJsCallThis(call));
    if (receiver == holder) {
        dropPlaceholder(realm, index, slot);
        prJsObjectDefine(prJsRealmHeap(realm), holder, name, value,
            PrJsAttribute_Writable | PrJsAttribute_Configurable);
        return true;
    }
    if (receiver == nullptr)
        return true;
    JsKey key = jsKeyName(jsNameFromText(realm->heap, name));
    JsDescriptor existing = {};
    if (!jsGetOwnProperty(realm, receiver, key, &existing))
        return false;
    if (existing.fields == 0)
        return jsCreateDataProperty(realm, receiver, key, value);
    if (existing.isAccessor() || !existing.writable)
        return true;
    bool done = false;
    return jsDefineOwnProperty(realm, receiver, key, {.fields = JsDescriptorField_Value, .value = value}, &done);
}

} // namespace

JsObject* PR_NULLABLE jsHostPrototypeMade(JsRealm* realm, const PrJsHostClass* hostClass) {
    PrJsRealm* api = static_cast<PrJsRealm*>(realm);
    uint32_t found = realm->classOfHost.find(uintptr_t(hostClass));
    if (found != kArrayMissing)
        build(api, realm->classOfHost.values.data[found]);
    return jsHostPrototype(realm, hostClass);
}

void jsClassExtensionReset(JsClassExtension* extension) {
    prMemoryFree(extension->members);
    prMemoryFree(extension->names);
    *extension = {};
}

bool jsClassIsPlaceholder(PrJsValue value) {
    JsObject* object = jsObjectOf(value);
    return object != nullptr && object->objectClass == JsObjectClass_Native &&
        jsAs<JsNativeObject>(object)->hostFn == classPlaceholder;
}

void jsClassBuildFor(PrJsValue placeholder) {
    const JsNativeObject* native = jsAs<JsNativeObject>(jsObjectOf(placeholder));
    build(static_cast<PrJsRealm*>(native->realm), placeholderIndex(native->nativeContext));
}

} // namespace pr_impl

using namespace pr_impl;

void prJsRealmDefineClass(PrJsRealm* realm, const PrJsClassDesc* desc, void* PR_NULLABLE context) {
    PR_ASSERT(desc->parent.data == nullptr || classIndex(realm, desc->parent) != kArrayMissing);
    uint32_t index = realm->classes.count;
    JsClassRecord record = {.desc = *desc, .context = context, .qualifiedName = prRawStringNull()};
    // An interface of a namespace goes by its qualified name.
    if (desc->namespaceObject != nullptr) {
        record.qualifiedName = prRawStringCopy(desc->namespaceName);
        prRawStringAppend(&record.qualifiedName, ".");
        prRawStringAppend(&record.qualifiedName, desc->name);
    }
    realm->classes.push(record);
    *realm->classNames.findOrInsert(classNameKey(realm, recordName(realm->classes.last())), 0) = index;
    if (desc->hostClass != nullptr)
        *realm->classOfHost.findOrInsert(uintptr_t(desc->hostClass), 0) = index;
    if ((desc->flags & PrJsClassFlag_SecureContext) == 0 || !realm->insecure) {
        PrJsHeap* heap = prJsRealmHeap(realm);
        uint32_t scope = prJsScopeBegin(heap);
        PrJsObject* placeholder = prJsObjectCreateFunction(realm, desc->name, 0, classPlaceholder,
            placeholderContext(index, 0));
        prJsObjectDefineAccessor(heap, classHolder(realm, *desc), desc->name, placeholder, placeholder,
            PrJsAttribute_Configurable);
        realm->classes.data[index].placeholder = placeholder;
        prJsScopeEnd(heap, scope);
    }
    // The global object's class is made at once, as the global object is its object.
    if ((desc->flags & PrJsClassFlag_Global) != 0)
        build(realm, index);
}

void prJsRealmExtendClass(PrJsRealm* realm, PrStringView name, const PrJsMember* members, uint32_t count,
        void* PR_NULLABLE context) {
    uint32_t index = classIndex(realm, name);
    PR_ASSERT(index != kArrayMissing);
    if (!realm->classes.data[index].built) {
        size_t text = 0;
        for (uint32_t i = 0; i < count; ++i)
            text += members[i].name.size;
        JsClassExtension extension = {
            .members = static_cast<PrJsMember*>(prMemoryAlloc(sizeof(PrJsMember) * (count != 0 ? count : 1))),
            .names = static_cast<char*>(prMemoryAlloc(text != 0 ? text : 1)),
            .count = count,
            .context = context,
        };
        size_t at = 0;
        for (uint32_t i = 0; i < count; ++i) {
            extension.members[i] = members[i];
            prMemCopy(extension.names + at, members[i].name.data, members[i].name.size);
            extension.members[i].name = {extension.names + at, members[i].name.size};
            at += members[i].name.size;
        }
        realm->classes.data[index].extensions.push(extension);
        return;
    }
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsObject* constructor = classObject(realm, realm->classConstructors, name);
    classMembers(realm, name, classObject(realm, realm->classPrototypes, name), constructor, members, count, context);
    prJsScopeEnd(heap, scope);
}

void prJsRealmDefineLegacyFactory(PrJsRealm* realm, PrStringView className, PrStringView name, uint32_t length,
        PrJsNativeFn fn, void* PR_NULLABLE context) {
    uint32_t index = classIndex(realm, className);
    PR_ASSERT(index != kArrayMissing && (realm->classes.data[index].desc.flags & PrJsClassFlag_NoPrototype) == 0);
    uint32_t k = realm->classes.data[index].factories.count;
    PR_ASSERT(k + 1 <= 0xffff);
    realm->classes.data[index].factories.push({
        .name = prRawStringCopy(name),
        .length = length,
        .fn = fn,
        .context = context,
    });
    const PrJsClassDesc& desc = realm->classes.data[index].desc;
    // A class that a realm that is not a secure context does not name has no factory there either.
    if ((desc.flags & PrJsClassFlag_SecureContext) != 0 && realm->insecure)
        return;
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t scope = prJsScopeBegin(heap);
    if (realm->classes.data[index].built) {
        makeFactory(realm, index, k,
            classObject(realm, realm->classPrototypes, recordName(realm->classes.data[index])));
        prJsObjectDefine(heap, classHolder(realm, realm->classes.data[index].desc), name,
            prJsObjectValue(static_cast<PrJsObject*>(realm->classes.data[index].factories.data[k].function)),
            PrJsAttribute_Writable | PrJsAttribute_Configurable);
    } else {
        PrJsObject* placeholder = prJsObjectCreateFunction(realm, name, 0, classPlaceholder, placeholderContext(index, k + 1));
        prJsObjectDefineAccessor(heap, classHolder(realm, realm->classes.data[index].desc), name, placeholder,
            placeholder, PrJsAttribute_Configurable);
        realm->classes.data[index].factories.data[k].placeholder = placeholder;
    }
    prJsScopeEnd(heap, scope);
}

PrJsObject* PR_NULLABLE prJsRealmClassConstructor(PrJsRealm* realm, PrStringView name) {
    uint32_t index = classIndex(realm, name);
    if (index == kArrayMissing)
        return nullptr;
    build(realm, index);
    return classObject(realm, realm->classConstructors, name);
}

PrJsObject* PR_NULLABLE prJsRealmClassPrototype(PrJsRealm* realm, PrStringView name) {
    uint32_t index = classIndex(realm, name);
    if (index == kArrayMissing)
        return nullptr;
    build(realm, index);
    return classObject(realm, realm->classPrototypes, name);
}

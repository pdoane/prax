// Host classes in a realm. A host class consists of a constructor, defined on the global object, and a prototype
// object. The realm's wrappers of the class's PrJsHostClass inherit from that prototype. The layout follows Web IDL's
// interface objects (webidl/#interface-object): the constructor and the prototype inherit from those of the parent
// class, and the prototype's @@toStringTag is the class name. The realm looks up classes by name for as long as it
// lives.
//
// A realm makes a class's objects when something first needs them, as most of a realm's classes go unused: when script
// reads the constructor's property, or asks for its descriptor, when the realm wraps a handle of the class or of one
// that extends it, or when the host looks the class up. Until then the property is a placeholder, which script cannot
// tell from the constructor's own, and which an assignment replaces as it would replace the constructor. So a class's
// description, its members and their names live as long as the realm, and the realm copies only the description itself.
// The realm copies the members of an extension, and their names.
//
// webidl - https://webidl.spec.whatwg.org/

#pragma once

#include "pr/base.h"
#include "pr/js.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Options for a class's layout. An Iterable class, a value iterable (webidl/#es-iterable), takes entries, keys, values,
// forEach and @@iterator from Array.prototype (ecma262/#sec-array.prototype), so its objects iterate over their indexed
// properties up to their length. A class that is not iterable takes only @@iterator, Array.prototype.values, if its
// host class gives indexed properties that its parent's does not, and it has a length
// (webidl/#define-the-iteration-methods). A PairIterable class has entries, keys, values, forEach and @@iterator as an
// interface with a pair iterator does (webidl/#es-iterable): they iterate over the pairs that its host class's pairFn
// gives, through iterators that inherit a prototype of the class's own, "<name> Iterator"
// (webidl/#es-iterator-prototype-object). A NoPrototype class has only a constructor, which throws when called and
// holds all of the class's members, none of which has the prototype as its only place. Web IDL's legacy callback
// interfaces, such as NodeFilter, have this layout. A Global class is the interface of the realm's global object
// (webidl/#Global), which holds the class's regular attributes and operations itself, those that its extensions add
// too, in place of its prototype. A realm has at most one. A SecureContext class is a [SecureContext] interface
// (webidl/#SecureContext): a realm that is not a secure context (PrJsRealmDesc) does not name its constructor, though
// its objects still inherit its prototype. An ErrorPrototype class, which has no parent, has a prototype that inherits
// %Error.prototype% in place of %Object.prototype%, as DOMException's does (webidl/#js-DOMException-specialness).
enum {
    PrJsClassFlag_Iterable = 1 << 0,
    PrJsClassFlag_NoPrototype = 1 << 1,
    PrJsClassFlag_PairIterable = 1 << 2,
    PrJsClassFlag_Global = 1 << 3,
    PrJsClassFlag_SecureContext = 1 << 4,
    PrJsClassFlag_ErrorPrototype = 1 << 5,
};
typedef uint8_t PrJsClassFlags;

// The description of a class. `parent` names the class that this one extends, and the realm must define the parent
// first. For a class with no parent, `parent` is the null view. If `constructor` is null, calling the constructor
// throws a TypeError.
typedef struct PrJsClassDesc {
    PrStringView name;
    PrStringView parent;
    const PrJsHostClass* PR_NULLABLE hostClass;
    PrJsNativeFn PR_NULLABLE constructor;
    uint32_t length;    // the number of arguments that the constructor requires
    const PrJsMember* PR_NULLABLE members;
    uint32_t memberCount;
    PrJsClassFlags flags;

    // The namespace object that holds the constructor in place of the global object, and the namespace's name, as
    // [LegacyNamespace] (webidl/#LegacyNamespace) places an interface. The class's qualified name,
    // "<namespace>.<name>", is then its prototype's @@toStringTag and the name that the realm finds it by. Null for an
    // interface of the global object.
    PrJsObject* PR_NULLABLE namespaceObject;
    PrStringView namespaceName;
} PrJsClassDesc;

// Defines the class in the realm. Its members' functions receive `context`.
void prJsRealmDefineClass(PrJsRealm* realm, const PrJsClassDesc* desc, void* PR_NULLABLE context);

// Adds members to a class that the realm has already defined, such as the members of a partial interface or of an
// interface mixin. The members' functions receive `context`.
void prJsRealmExtendClass(PrJsRealm* realm, PrStringView name, const PrJsMember* members, uint32_t count,
    void* PR_NULLABLE context);

// Defines a legacy factory function of the named class (webidl/#legacy-factory-functions), such as Image of
// HTMLImageElement: a constructor that the class's holder names `name`, whose `length` is the number of arguments that
// it requires and whose steps are `fn`, which receives `context`. Its prototype property is the class's prototype,
// which names the class's own constructor still. The realm makes it with the class.
void prJsRealmDefineLegacyFactory(PrJsRealm* realm, PrStringView className, PrStringView name, uint32_t length,
    PrJsNativeFn fn, void* PR_NULLABLE context);

// Return the constructor or the prototype object of the named class, which the realm makes if it has not, or null if
// the realm has no such class. A NoPrototype class (PrJsClassFlag_NoPrototype) has no prototype object.
PrJsObject* PR_NULLABLE prJsRealmClassConstructor(PrJsRealm* realm, PrStringView name);
PrJsObject* PR_NULLABLE prJsRealmClassPrototype(PrJsRealm* realm, PrStringView name);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

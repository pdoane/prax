// Base definitions: the annotations and macros that every header uses.

#pragma once

// The standard headers that the C API uses. The rest of the standard library is reached through core's own headers.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Nullability annotations for declarations. Between PR_ASSUME_NONNULL_BEGIN and PR_ASSUME_NONNULL_END, every pointer is
// non-null unless it carries PR_NULLABLE.
#if defined(__clang__)
#define PR_NULLABLE _Nullable
#define PR_NONNULL _Nonnull
#define PR_ASSUME_NONNULL_BEGIN _Pragma("clang assume_nonnull begin")
#define PR_ASSUME_NONNULL_END _Pragma("clang assume_nonnull end")
#else
#define PR_NULLABLE
#define PR_NONNULL
#define PR_ASSUME_NONNULL_BEGIN
#define PR_ASSUME_NONNULL_END
#endif

// The null pointer constant in code that compiles as C and as C++, such as a header's inline functions: nullptr in C++,
// where MSVC's NULL is the integer 0, and NULL in C.
#if defined(__cplusplus)
#define PR_NULL nullptr
#else
#define PR_NULL NULL
#endif

// Asks the compiler to unroll the loop that follows whole: a loop of a constant count over an array of vectors whose
// every index must be a constant for the array to live in registers. Clang honors it; MSVC has no such request.
#if defined(__clang__)
#define PR_UNROLL _Pragma("clang loop unroll(full)")
#else
#define PR_UNROLL
#endif

// Keeps a function out of line, as for a cold path.
#if defined(_MSC_VER) && !defined(__clang__)
#define PR_NOINLINE __declspec(noinline)
#else
#define PR_NOINLINE __attribute__((noinline))
#endif

// Marks a function as rarely called, such as one that reports a failure, so that the compiler keeps it and the paths
// that reach it out of the way.
#if defined(_MSC_VER) && !defined(__clang__)
#define PR_COLD
#else
#define PR_COLD __attribute__((cold))
#endif

// Marks a C++ member function's result as referring into its object, written after its qualifiers, so that the compiler
// warns where the result outlives a temporary object, as a view of a temporary string does.
#if defined(__cplusplus) && defined(__has_cpp_attribute)
#if __has_cpp_attribute(clang::lifetimebound)
#define PR_LIFETIMEBOUND [[clang::lifetimebound]]
#elif __has_cpp_attribute(msvc::lifetimebound)
#define PR_LIFETIMEBOUND [[msvc::lifetimebound]]
#endif
#endif
#if !defined(PR_LIFETIMEBOUND)
#define PR_LIFETIMEBOUND
#endif

// Checks the arguments of a function that formats as printf does, written after its declaration: `string` is the
// position of its format string and `first` of the first argument that the string formats, counting from 1.
#if defined(_MSC_VER) && !defined(__clang__)
#define PR_PRINTF_FORMAT(string, first)
#else
#define PR_PRINTF_FORMAT(string, first) __attribute__((format(printf, string, first)))
#endif

// Inlines a function, even in an unoptimized build.
#if defined(_MSC_VER) && !defined(__clang__)
#define PR_FORCE_INLINE __forceinline
#else
#define PR_FORCE_INLINE inline __attribute__((always_inline))
#endif

// Inlines a lambda into each call of it, written after its parameter list: `[&](int x) PR_FORCE_INLINE_LAMBDA { ... }`.
// A loop that calls one lambda from several places then costs what a loop with the body written out does.
#if defined(_MSC_VER) && !defined(__clang__)
#define PR_FORCE_INLINE_LAMBDA [[msvc::forceinline]]
#else
#define PR_FORCE_INLINE_LAMBDA __attribute__((always_inline))
#endif

// Requires the call of the `return` statement that it is written before to be compiled as a tail call, which reuses the
// caller's frame: `PR_MUSTTAIL return next(arguments);`. The caller and the callee have the same signature and calling
// convention. It is defined only where the compiler guarantees tail calls in every build, so code that depends on them
// tests `#if defined(PR_MUSTTAIL)`. WebAssembly has tail calls only with its tail-call feature.
#if defined(__has_attribute) && (!defined(__wasm__) || defined(__wasm_tail_call__))
#if __has_attribute(musttail)
#define PR_MUSTTAIL __attribute__((musttail))
#endif
#endif

// Gives a function a calling convention that preserves no registers across calls, so that a chain of tail calls keeps
// more of its state in registers. A function's pointer type carries it too: `T (PR_PRESERVE_NONE* fn)(...)`. Where the
// target has no such convention it is empty.
#if defined(__has_attribute) && (defined(__x86_64__) || defined(__aarch64__))
#if __has_attribute(preserve_none)
#define PR_PRESERVE_NONE __attribute__((preserve_none))
#endif
#endif
#if !defined(PR_PRESERVE_NONE)
#define PR_PRESERVE_NONE
#endif

// Declares a function of the C runtime that MSVC's runtime exports from its DLL, in a build that links the runtime
// dynamically, as the runtime's own headers declare it.
#if defined(_MSC_VER) && defined(_DLL)
#define PR_CRT_IMPORT __declspec(dllimport)
#else
#define PR_CRT_IMPORT
#endif

// Defined as 1 if the build instruments memory accesses with AddressSanitizer, and 0 otherwise.
#if defined(__SANITIZE_ADDRESS__)
#define PR_ADDRESS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PR_ADDRESS_SANITIZER 1
#endif
#endif
#if !defined(PR_ADDRESS_SANITIZER)
#define PR_ADDRESS_SANITIZER 0
#endif

// Defined as 1 if the build checks memory accesses with ThreadSanitizer, and 0 otherwise.
#if defined(__SANITIZE_THREAD__)
#define PR_THREAD_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define PR_THREAD_SANITIZER 1
#endif
#endif
#if !defined(PR_THREAD_SANITIZER)
#define PR_THREAD_SANITIZER 0
#endif

// Implicit padding is an error for records between PR_NO_PADDING_BEGIN and PR_NO_PADDING_END. Every byte of such a
// record is a named field, so hashing or comparing its bytes is meaningful. A nested record needs its own pair.
#if defined(_MSC_VER) && !defined(__clang__)
#define PR_NO_PADDING_BEGIN __pragma(warning(push)) __pragma(warning(error : 4820))
#define PR_NO_PADDING_END __pragma(warning(pop))
#elif defined(__clang__) || defined(__GNUC__)
#define PR_NO_PADDING_BEGIN                        \
    _Pragma("GCC diagnostic push")                 \
    _Pragma("GCC diagnostic error \"-Wpadded\"")
#define PR_NO_PADDING_END _Pragma("GCC diagnostic pop")
#else
#define PR_NO_PADDING_BEGIN
#define PR_NO_PADDING_END
#endif

// Declares padding whose size depends on the width of a pointer: `bytes64` bytes on a target of 64-bit pointers and
// `bytes32` on one of 32-bit pointers, each an integer literal below 8. It is a field declaration, written without a
// semicolon, and a count of zero declares nothing. The field is named for its line, so a record holds one per line.
#if UINTPTR_MAX == UINT32_MAX
#define PR_PAD(bytes64, bytes32) PR_PAD_BYTES(bytes32)
#else
#define PR_PAD(bytes64, bytes32) PR_PAD_BYTES(bytes64)
#endif
#define PR_PAD_BYTES(bytes) PR_PAD_JOIN(PR_PAD_BYTES_, bytes)
#define PR_PAD_JOIN(a, b) PR_PAD_JOIN_(a, b)
#define PR_PAD_JOIN_(a, b) a##b
#define PR_PAD_FIELD(bytes) uint8_t PR_PAD_NAME(_pad, __LINE__)[bytes];
#define PR_PAD_NAME(a, b) PR_PAD_NAME_(a, b)
#define PR_PAD_NAME_(a, b) a##b
#define PR_PAD_BYTES_0
#define PR_PAD_BYTES_1 PR_PAD_FIELD(1)
#define PR_PAD_BYTES_2 PR_PAD_FIELD(2)
#define PR_PAD_BYTES_3 PR_PAD_FIELD(3)
#define PR_PAD_BYTES_4 PR_PAD_FIELD(4)
#define PR_PAD_BYTES_5 PR_PAD_FIELD(5)
#define PR_PAD_BYTES_6 PR_PAD_FIELD(6)
#define PR_PAD_BYTES_7 PR_PAD_FIELD(7)

PR_ASSUME_NONNULL_BEGIN

// Fails compilation if `condition` is false, in C and C++.
#if defined(__cplusplus) || (defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L)
#define PR_STATIC_ASSERT(condition) static_assert(condition, #condition)
#else
#define PR_STATIC_ASSERT(condition) _Static_assert(condition, #condition)
#endif

// Audits the size of a record that is critical to memory or speed, such as one that a tree holds one of for each node,
// so that a change to its size shows in review. It fails compilation unless `type` is `bytes` bytes, an integer
// literal, on a target of 64-bit pointers, and checks nothing on others. The size is not a constraint: a change that
// grows or shrinks the record updates the literal.
#if UINTPTR_MAX == UINT64_MAX
#define PR_SIZE_AUDIT(type, bytes) PR_STATIC_ASSERT(sizeof(type) == bytes)
#else
#define PR_SIZE_AUDIT(type, bytes) PR_STATIC_ASSERT(sizeof(type) != 0)
#endif

// Declares a function that never returns, in C and C++: `PR_NORETURN void f(void);`.
#if defined(__cplusplus) || (defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L)
#define PR_NORETURN [[noreturn]]
#else
#define PR_NORETURN _Noreturn
#endif

// Spells a braced value of `type` in a header that C and C++ share: `PR_LITERAL(PrStringView){data, size}`.
#if defined(__cplusplus)
#define PR_LITERAL(type) type
#else
#define PR_LITERAL(type) (type)
#endif

// Casts the pointer `value` to `type`, in a header that C and C++ share.
#if defined(__cplusplus)
#define PR_POINTER_CAST(type, value) reinterpret_cast<type>(value)
#else
#define PR_POINTER_CAST(type, value) ((type)(value))
#endif

// Converts the arithmetic `value` to `type`, in a header that C and C++ share.
#if defined(__cplusplus)
#define PR_VALUE_CAST(type, value) static_cast<type>(value)
#else
#define PR_VALUE_CAST(type, value) ((type)(value))
#endif

// Gives `Type`, a structure of a header that C and C++ share, a defaulted == in C++, which compares its members in
// order, each with its own ==, and is placed among the members. It is a member, which C's linkage does not reach, as it
// would a friend in an extern "C" block. So C++ compares a value that a caller built by its members, and the bytes that
// its padding holds do not matter. Comparing a structure's bytes means the same only for a structure that has no
// padding (PR_NO_PADDING_BEGIN), and differs from == for floats: bytes tell -0 from 0, and equate a NaN with itself.
#if defined(__cplusplus)
#define PR_EQUALITY(Type) constexpr bool operator==(const Type&) const = default;
#else
#define PR_EQUALITY(Type)
#endif

// Declares a function defined in a header that C and C++ share. The function is inline, and in C++ it is usable in
// constant expressions. C compilers fold calls to such a function on constant arguments.
#if defined(__cplusplus)
#define PR_CONSTEXPR constexpr
#else
#define PR_CONSTEXPR static inline
#endif

// Declares a constant of a header that C and C++ share that an enum cannot hold, such as a float. In C++ it is usable
// in constant expressions.
#if defined(__cplusplus)
#define PR_CONSTANT constexpr
#else
#define PR_CONSTANT static const
#endif

// Defines the upcasts of a handle to an interface that it inherits from: pr<Derived>As<Name>, and
// pr<Derived>AsConst<Name> for a const handle. `Derived` and `Base` are type names without `Pr`, and `Name` is the web
// interface name of the base. PR_HANDLE_UPCAST(DomText, DomNode, Node) defines prDomTextAsNode. An upcast returns the
// same pointer, and null stays null.
#define PR_HANDLE_UPCAST(Derived, Base, Name)                                               \
    static inline Pr##Base* PR_NULLABLE pr##Derived##As##Name(Pr##Derived* PR_NULLABLE derived) { \
        return PR_POINTER_CAST(Pr##Base*, derived);                                         \
    }                                                                                       \
    static inline const Pr##Base* PR_NULLABLE pr##Derived##AsConst##Name(                   \
        const Pr##Derived* PR_NULLABLE derived) {                                           \
        return PR_POINTER_CAST(const Pr##Base*, derived);                                   \
    }

PR_ASSUME_NONNULL_END

// The C++ API is in namespace pr. The implementation, in pr_impl, names the C++ API without qualifying it, and code
// that takes pr_impl with a using-directive takes pr with it.
#if defined(__cplusplus)
namespace pr {}
namespace pr_impl {
using namespace pr;
}
#endif

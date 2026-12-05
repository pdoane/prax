# lib/js: the plan to replace QuickJS

A temporary plan for the worktree-js branch, which does not land on main. It records the decision to push lib/js forward,
and the gates it passes before it replaces QuickJS.

## Why

QuickJS frees an object when its last reference drops. A binding cannot know then whether script will reach the object's
DOM tree again, so it keeps a graph of JavaScript references that mirrors the DOM's ownership: wrappers for every
ancestor, groups that moves rejoin, pins while the engine holds a node, hidden references to documents. Notifications
keep the mirror current, and a missed one leaks or loses state. QuickJS knows nothing of wrappers, so each feature that
touches identity (weak keys, private names, prototype changes) needs a patch or a workaround.

lib/js decides liveness during a collection, from the DOM's state at that time. A wrapper's root is its tree's root, a
tree lives while script reaches any of its wrappers or something holds it for script (prDomNodeTreeHeld), and a DOM
object's reference to a node is an edge that the collector follows. Nothing mirrors the DOM, so nothing drifts. The same
heap can hold wasm GC objects, which QuickJS would put in a second heap.

The lib/dom slice (lib/dom/js) passes the DOM-only lifetime cases of the QuickJS binding, and the cases it adds.

## What it costs

- lib/dom must hold any node that pending work will give to script again. A miss frees state that script can still
  reach, where QuickJS's counts would keep it.
- A collection asks every wrapper for its root and whether it is held, until nothing changes. The work moves from each
  mutation to each collection.

## Gates, in order

1. Benchmark against QuickJS. A large gap without a credible fix stops the effort.
2. Port a lifetime case that crosses libraries: a CSSStyleSheet's rules and styles, or a window's new document.
3. A debug check of lib/dom's holds: re-wrapping a handle whose stateful wrapper was freed asserts.
4. Promises, async functions and the microtask queue, which real pages and the WPT harness need.
5. The whole of lib/dom on lib/js, and the WPT dom suite run against both engines.
6. Strings in WTF-8, the codebase's text model, before more bindings depend on UTF-16.
7. wasm GC types in the shared heap, with references both ways and a JS-wasm cycle that a collection frees.
8. lib/js becomes the default once it matches QuickJS on WPT and the benchmarks. QuickJS goes, and with it lib/dom's
   notifications for bindings (PrDomTreeCallback, the target's binding slot).

## Strings in WTF-8

A string holds its text as WTF-8, the form that the rest of the codebase reads and writes, so text crosses between
script and a host without conversion: a host reads a string's bytes in place, and a string made from host text copies
its bytes once. JavaScript indexes a string by UTF-16 code units, and WTF-8 is the encoding in which every sequence of
units has exactly one form, so the two stay interchangeable.

- **Representation.** A string's bytes follow its header, which also holds its size in bytes, its length in units, the
  hash of its bytes, and its name if it is interned. A string is ASCII exactly when its size equals its length, and
  then unit `i` is byte `i`.
- **Indexing.** A string that is not ASCII answers a unit's index through an index that it builds on first use: the byte
  offset of each 64th unit. A unit read decodes forward from the nearest entry. A unit can be either half of a
  surrogate pair whose code point takes four bytes, so a position in the text is a byte offset and which half.
- **Canonical form.** A surrogate pair is always its code point's four bytes, and only an unpaired surrogate takes three.
  An operation whose result could join a high surrogate to a low one (concatenation, building text) joins them, so
  equality and hashing compare bytes.
- **Order.** Relational comparison orders strings by UTF-16 units. Bytes order them by code point, which differs only
  where a code point above U+FFFF meets one in U+E000 to U+FFFF. Comparison compares bytes and settles the first
  difference by the two code points' first units.
- **Regular expressions.** lib/regex's ECMAScript matcher searches WTF-8, by code points for a pattern with the `u` or
  `v` flag. A pattern without either reads UTF-16 units, so it can match half of a pair: its positions are byte
  offsets, where the offset two bytes into a four-byte sequence, never a code point's boundary, lies between the
  pair's halves. lib/js converts positions to unit indices, and the UTF-16 search goes.
- **Host API.** A host reads a string as a view of its bytes, valid while the string lives, and makes a string from a
  view. Bindings take DOMString arguments as views, and USVString arguments replace unpaired surrogates as they read.

## Exit

If the benchmarks show a gap that the design cannot close, or a binding needs lifetimes that this model cannot state
cleanly, QuickJS stays. The lib/dom APIs that answer the collector's questions remain useful either way.

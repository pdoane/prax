# JavaScript

`lib/js` is the engine that runs script: ECMA-262, measured against test262 (`./dev.sh suite test262`). A host reaches
it through its C API (`pr/js.h`), and the web platform's bindings are written against that API (see
[dom.md](dom.md#javascript-bindings)).

## Liveness

A collection decides what lives, from the state of the heap and of its host at that time. A wrapper's root is its
handle's opaque root: a node's is its tree's root, so a tree lives while script reaches any of its wrappers or something
holds it for script (`prDomNodeTreeHeld`). A host object's reference to another is an edge that the collector follows.
Nothing mirrors a host's ownership in script references, so no notification keeps a mirror current, and a host's
changes need no notice. The same heap holds WebAssembly's GC objects, with references both ways.

- A host holds any object that pending work will give to script again. A miss frees state that script can still reach.
- A collection asks every wrapper for its root and whether it is held, until nothing changes. The cost is a
  collection's, not each mutation's.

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
  pair's halves. lib/js converts positions to unit indices.
- **Host API.** A host reads a string as a view of its bytes, valid while the string lives, and makes a string from a
  view. Bindings take DOMString arguments as views, and USVString arguments replace unpaired surrogates as they read.

## Limits

A heap bounds what script may take of its host (`PrJsHeapLimits`): the longest string that script makes, and the native
stack that its calls use together. Past either, script throws a RangeError rather than ending the process. A host
lowers them where memory or stack is scarce, and a test lowers them to reach them at once.

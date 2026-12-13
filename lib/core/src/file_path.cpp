// Paths, read from their text.

#include "pr/file_path.h"

#include "pr/ascii.h"
#include "pr/string_ops.h"

// Windows' paths have drive letters and backslashes. So may the web's, whose file system can be a Windows host's
// through Node.js.
#if defined(_WIN32) || defined(__EMSCRIPTEN__)
#define PR_PATH_WINDOWS 1
#endif

namespace pr_impl {

namespace {

// Returns true if `c` separates the parts of a path.
bool isSeparator(char c) {
#if defined(PR_PATH_WINDOWS)
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

// Returns the offset of the last separator of `path`, or its size if it has none.
size_t lastSeparator(PrStringView path) {
    for (size_t at = path.size; at-- > 0;) {
        if (isSeparator(path.data[at]))
            return at;
    }
    return path.size;
}

// Returns the length of the root that begins `path`, or zero if it is relative. A root is a separator, and on Windows
// also two separators, which begin a UNC path, or a drive letter and a colon with or without a separator after them.
size_t rootLength(PrStringView path) {
#if defined(PR_PATH_WINDOWS)
    if (path.size >= 2 && prAsciiIsLetter(path.data[0]) && path.data[1] == ':')
        return path.size >= 3 && isSeparator(path.data[2]) ? 3 : 2;
    if (path.size >= 2 && isSeparator(path.data[0]) && isSeparator(path.data[1]))
        return 2;
#endif
    if (path.size >= 1 && isSeparator(path.data[0]))
        return 1;
    return 0;
}

// Appends the root of `path`, whose length is `root`, with its separators written as slashes. A drive's root ends in a
// slash whether or not `path` has one there.
void appendRoot(PrTextBuffer* out, PrStringView path, size_t root) {
    for (size_t i = 0; i < root; ++i)
        prTextBufferAppendChar(out, isSeparator(path.data[i]) ? '/' : path.data[i]);
    if (root == 2 && path.data[1] == ':')
        prTextBufferAppendChar(out, '/');
}

// Appends the parts of `path` from `start` to `out`, normalized, after the root that `out` holds up to `rootEnd`.
void appendParts(PrTextBuffer* out, uint32_t rootEnd, PrStringView path, size_t start) {
    size_t at = start;
    while (at < path.size) {
        size_t end = at;
        while (end < path.size && !isSeparator(path.data[end]))
            ++end;
        PrStringView part = prStringSlice(path, at, end - at);
        at = end + 1;
        if (part.isEmpty() || part == ".")
            continue;
        if (part == "..") {
            // The last part goes, with the separator before it. At the root, there is none to remove.
            uint32_t cut = out->size;
            while (cut > rootEnd && out->data[cut - 1] != '/')
                --cut;
            out->size = cut > rootEnd ? cut - 1 : rootEnd;
            continue;
        }
        if (out->size > rootEnd)
            prTextBufferAppendChar(out, '/');
        prTextBufferAppend(out, part);
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrStringView prFilePathName(PrStringView path) {
    size_t separator = lastSeparator(path);
    if (separator == path.size)
        return path;
    return prStringSlice(path, separator + 1, path.size - separator - 1);
}

PrStringView prFilePathParent(PrStringView path) {
    size_t separator = lastSeparator(path);
    if (separator == path.size)
        return prStringSlice(path, 0, 0);
    size_t end = separator;
    while (end > 0 && isSeparator(path.data[end - 1]))
        --end;
    // A part directly under the root keeps the whole root, with its separator: "C:" alone is the drive's current
    // directory, not its root.
    size_t root = rootLength(path);
    return prStringSlice(path, 0, end < root ? root : end);
}

PrStringView prFilePathExtension(PrStringView path) {
    PrStringView name = prFilePathName(path);
    size_t dot = prStringFindLastByte(name, '.');
    if (dot == name.size || dot == 0)
        return prStringSlice(name, name.size, 0);
    return prStringFrom(name, dot);
}

bool prFilePathNameIsDevice(PrStringView name) {
    // Windows ignores an extension, and spaces before it or at the end.
    PrStringView stem = prStringHead(name, prStringFindByte(name, '.'));
    while (stem.size != 0 && stem.data[stem.size - 1] == ' ')
        stem = prStringHead(stem, stem.size - 1);
    if (stem.size == 3) {
        return prAsciiEqualsFold(stem, "CON") || prAsciiEqualsFold(stem, "PRN") || prAsciiEqualsFold(stem, "AUX") ||
            prAsciiEqualsFold(stem, "NUL");
    }
    if (stem.size == 4 && stem.data[3] >= '1' && stem.data[3] <= '9') {
        PrStringView prefix = prStringHead(stem, 3);
        return prAsciiEqualsFold(prefix, "COM") || prAsciiEqualsFold(prefix, "LPT");
    }
    return false;
}

void prFilePathAppend(PrTextBuffer* path, PrStringView part) {
    if (path->size != 0 && !isSeparator(path->data[path->size - 1]))
        prTextBufferAppendChar(path, '/');
    prTextBufferAppend(path, part);
}

size_t prFilePathRootSize(PrStringView path) {
    return rootLength(path);
}

bool prFilePathIsAbsolute(PrStringView path) {
    size_t root = rootLength(path);
#if defined(_WIN32)
    // On Windows, one separator is the root of the base's drive.
    return root > 1;
#else
    return root != 0;
#endif
}

bool prFilePathIsConfined(PrStringView path) {
    if (path.isEmpty())
        return false;
    size_t start = 0;
    for (size_t i = 0; i <= path.size; ++i) {
        if (i < path.size && path.data[i] == '\\')
            return false;
        if (i < path.size && path.data[i] != '/')
            continue;
        PrStringView part{path.data + start, i - start};
        if (part.isEmpty() || part == "." || part == "..")
            return false;
        start = i + 1;
    }
    return true;
}

PrRawString prFilePathAbsolute(PrStringView path, PrStringView base) {
    if (path.isEmpty())
        return prRawStringNull();
    size_t root = rootLength(path);
    PrTextBuffer out = {};
    if (prFilePathIsAbsolute(path)) {
        appendRoot(&out, path, root);
        appendParts(&out, out.size, path, root);
        return prTextBufferTake(&out);
    }
    if (!prFilePathIsAbsolute(base))
        return prRawStringNull();
    size_t baseRoot = rootLength(base);
    appendRoot(&out, base, baseRoot);
    uint32_t rootEnd = out.size;
    if (root == 0)
        appendParts(&out, rootEnd, base, baseRoot);
    appendParts(&out, rootEnd, path, root);
    return prTextBufferTake(&out);
}

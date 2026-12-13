#include "pr/file_path.h"
#include "pr/string.h"

#include "tools/harness/test.h"

namespace pr_impl {
namespace {

// Returns the absolute form of `path` under `base`, which prFilePathAbsolute makes.
String absolute(PrStringView path, PrStringView base) {
    return String::adopt(prFilePathAbsolute(path, base));
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a part that Windows keeps for a device names no file there") {
    CHECK(prFilePathNameIsDevice("CON"));
    CHECK(prFilePathNameIsDevice("nul"));
    CHECK(prFilePathNameIsDevice("Aux.txt"));
    CHECK(prFilePathNameIsDevice("PRN .log"));
    CHECK(prFilePathNameIsDevice("com1"));
    CHECK(prFilePathNameIsDevice("LPT9"));
    CHECK(prFilePathNameIsDevice("nul "));
    CHECK_FALSE(prFilePathNameIsDevice("COM0"));
    CHECK_FALSE(prFilePathNameIsDevice("COM10"));
    CHECK_FALSE(prFilePathNameIsDevice("console"));
    CHECK_FALSE(prFilePathNameIsDevice("xcon"));
    CHECK_FALSE(prFilePathNameIsDevice(""));
}

TEST_CASE("a path's parts are read from its text") {
    CHECK(prFilePathName("dir/sub/notes.txt") == "notes.txt");
    CHECK(prFilePathName("notes.txt") == "notes.txt");
    CHECK(prFilePathName("dir/") == "");
    CHECK(prFilePathParent("dir/sub/notes.txt") == "dir/sub");
    CHECK(prFilePathParent("dir//notes.txt") == "dir");
    CHECK(prFilePathParent("/notes.txt") == "/");
    CHECK(prFilePathParent("notes.txt") == "");
    CHECK(prFilePathExtension("dir.d/notes.txt") == ".txt");
    CHECK(prFilePathExtension("archive.tar.gz") == ".gz");
    CHECK(prFilePathExtension("dir.d/README") == "");
    CHECK(prFilePathExtension(".profile") == "");
#if defined(_WIN32) || defined(__EMSCRIPTEN__)
    CHECK(prFilePathName("C:\\dir\\notes.txt") == "notes.txt");
    CHECK(prFilePathParent("C:\\dir\\notes.txt") == "C:\\dir");
    CHECK(prFilePathParent("C:\\notes.txt") == "C:\\");
    CHECK(prFilePathParent("C:/notes.txt") == "C:/");
#endif
}

TEST_CASE("a part appends to a path after one separator") {
    PrTextBuffer path = {};
    prFilePathAppend(&path, "dir");
    prFilePathAppend(&path, "sub");
    CHECK(prTextBufferView(&path) == "dir/sub");
    prTextBufferAppend(&path, "/");
    prFilePathAppend(&path, "notes.txt");
    CHECK(prTextBufferView(&path) == "dir/sub/notes.txt");
    prTextBufferReset(&path);
}

TEST_CASE("a path's root is its leading separator, or on Windows a drive or the start of a UNC path") {
    CHECK(prFilePathRootSize("") == 0);
    CHECK(prFilePathRootSize("dir/notes.txt") == 0);
    CHECK(prFilePathRootSize("/notes.txt") == 1);
#if defined(_WIN32)
    CHECK(prFilePathRootSize("\\notes.txt") == 1);
    CHECK(prFilePathRootSize("C:\\dir") == 3);
    CHECK(prFilePathRootSize("c:notes.txt") == 2);
    CHECK(prFilePathRootSize("\\\\server\\share") == 2);
#endif
}

TEST_CASE("a path is absolute if it has a root of its own") {
    CHECK_FALSE(prFilePathIsAbsolute(""));
    CHECK_FALSE(prFilePathIsAbsolute("notes.txt"));
    CHECK_FALSE(prFilePathIsAbsolute("dir/notes.txt"));
#if defined(_WIN32)
    CHECK_FALSE(prFilePathIsAbsolute("/notes.txt"));
    CHECK(prFilePathIsAbsolute("C:\\dir\\notes.txt"));
    CHECK(prFilePathIsAbsolute("c:/notes.txt"));
    CHECK(prFilePathIsAbsolute("\\\\server\\share\\notes.txt"));
#else
    CHECK(prFilePathIsAbsolute("/notes.txt"));
#endif
}

TEST_CASE("an absolute path is normalized from its text, and a relative one is under the base directory") {
    // The root is "/", or on Windows the root of the base's drive.
#if defined(_WIN32)
    const PrStringView base = "C:/w/dir";
    const PrStringView root = "C:/";
#else
    const PrStringView base = "/w/dir";
    const PrStringView root = "/";
#endif
    CHECK(absolute("/a/b/../c/./d//e", base) == format("{}a/c/d/e", root));
    CHECK(absolute("/a/b/..", base) == format("{}a", root));
    CHECK(absolute("/../x", base) == format("{}x", root));
    PrRawString empty = prFilePathAbsolute("", base);
    CHECK(prRawStringIsNull(&empty));

    String expected = format("{}w/dir/notes.txt", root);
    CHECK(absolute("dir/../notes.txt", base) == expected);
    CHECK(absolute("./notes.txt", base) == expected);
    CHECK(absolute("notes.txt", format("{}w/x/../dir/", root)) == expected);

#if defined(_WIN32) || defined(__EMSCRIPTEN__)
    CHECK(absolute("C:\\a\\..\\b", base) == "C:/b");
    CHECK(absolute("C:", base) == "C:/");
    CHECK(absolute("\\\\server\\share\\x", base) == "//server/share/x");
#endif
    // A relative path is resolved only against an absolute base.
    PrRawString relative = prFilePathAbsolute("notes.txt", "dir/..");
    CHECK(prRawStringIsNull(&relative));
    PrRawString unbased = prFilePathAbsolute("notes.txt", "");
    CHECK(prRawStringIsNull(&unbased));

#if defined(_WIN32)
    // A lone separator is the root of the base's drive.
    CHECK(absolute("\\x", base) == "C:/x");
#endif
}

TEST_CASE("a path that could reach outside the directory it is read against is not confined") {
    CHECK(prFilePathIsConfined("fixtures/greeting.txt"));
    CHECK(prFilePathIsConfined("a"));
    CHECK(prFilePathIsConfined("a.b/c..d"));
    const char* const outside[] = {
        "",
        "/fixtures/greeting.txt",
        "fixtures//greeting.txt",
        "fixtures/greeting.txt/",
        "./fixtures/greeting.txt",
        "fixtures/./greeting.txt",
        "../fixtures/greeting.txt",
        "fixtures/../fixtures/greeting.txt",
        "fixtures\\greeting.txt",
        "..",
        ".",
    };
    for (const char* path : outside) {
        CAPTURE(path);
        CHECK(!prFilePathIsConfined(path));
    }
}

#include "pr/resource.h"

#include "tools/harness/harness_resources.h"

#include "tools/harness/test.h"

// The tests' resources are the files of lib/resource/tests/fixtures, under the name fixtures, and those of its nested
// directory under the program's own name.

namespace pr_impl {

using namespace harness;

namespace {

// Returns the bytes of `blob` as text.
PrStringView textOf(const PrBlob* blob) {
    PrByteView bytes = prBlobBytes(blob);
    return PrStringView{reinterpret_cast<const char*>(bytes.data), bytes.size};
}

} // namespace
} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a resource opens as a blob of the file that the build staged for it") {
    const PrBlob* blob = prResourcesOpen(programResources(), "fixtures/greeting.txt");
    REQUIRE(blob != nullptr);
    CHECK(textOf(blob) == "resource bytes\n");
    prBlobRelease(blob);
}

TEST_CASE("each file of a directory that is a resource is a resource under the directory's name") {
    const PrBlob* blob = prResourcesOpen(programResources(), "fixtures/nested/inner.txt");
    REQUIRE(blob != nullptr);
    CHECK(textOf(blob) == "nested\n");
    prBlobRelease(blob);
}

TEST_CASE("a program's resources may have the program's own name") {
    const PrBlob* blob = prResourcesOpen(programResources(), "resource_tests/inner.txt");
    REQUIRE(blob != nullptr);
    CHECK(textOf(blob) == "nested\n");
    prBlobRelease(blob);
}

TEST_CASE("an empty resource opens as a blob of no bytes") {
    const PrBlob* blob = prResourcesOpen(programResources(), "fixtures/empty.txt");
    REQUIRE(blob != nullptr);
    CHECK(prBlobBytes(blob).size == 0);
    prBlobRelease(blob);
}

TEST_CASE("a resource that the program does not have does not open") {
    CHECK(prResourcesOpen(programResources(), "fixtures/missing.txt") == nullptr);
}

TEST_CASE("a name that could reach outside the program's resources does not open") {
    const char* const outside[] = {
        "",
        "/fixtures/greeting.txt",
        "./fixtures/greeting.txt",
        "fixtures/../fixtures/greeting.txt",
        "fixtures\\greeting.txt",
    };
    for (const char* name : outside) {
        CAPTURE(name);
        CHECK(prResourcesOpen(programResources(), name) == nullptr);
    }
}

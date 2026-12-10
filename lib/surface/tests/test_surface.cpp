// Windows' headers define near and far to nothing (minwindef.h, for 16-bit pointers): a file that includes windows.h
// before pr/surface.h must still see every field of the session's description. The two macros are defined here as
// windows.h defines them, on every platform, so that the check runs everywhere.
#define near
#define far
#include "pr/surface.h"
#undef near
#undef far

#include "tools/harness/test.h"

#include <stddef.h>

TEST_CASE("a session's description keeps its depth range where windows.h defines near and far away") {
    PrSurfaceSessionDesc desc{};
    desc.nearDistance = 0.1f;
    desc.farDistance = 100.0f;
    CHECK(desc.nearDistance == 0.1f);
    CHECK(desc.farDistance == 100.0f);
    CHECK(offsetof(PrSurfaceSessionDesc, farDistance) == offsetof(PrSurfaceSessionDesc, nearDistance) + sizeof(float));
}

// The tests' doctest: doctest itself, and how its failures print core's text and bytes. Every test includes this header
// rather than doctest's own (lint.py, `test-include`), so that a failed check shows the values it compared.

#pragma once

#include "pr/array.h"
#include "pr/blob_ref.h"
#include "pr/byte_view.h"
#include "pr/raw_string.h"
#include "pr/string.h"
#include "pr/string_view.h"

#include "doctest/doctest.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

using namespace pr;

// Whether the tests that need the platform's GPU run. A machine without one, such as a hosted runner of CI, sets the
// environment variable PR_TEST_NO_GPU, and those tests skip: what stands in for the GPU there runs them too slowly to
// be worth it, and the CPU renderer's tests check most of what they draw. On the web, the tests run in a page whose
// WebGPU has an adapter, which is where the page tests run (pr_page_tests). They skip under Node.js, which has no GPU,
// and in a page without an adapter, such as headless Chrome's on a hosted runner. A test skips with
// doctest::skip(!gpuTests()), or a TEST_SUITE_BEGIN with that decorator for a file of them.
bool gpuTests();

// Turns on the validation of the GPU APIs that read it from the environment. It applies to the devices that the binary
// creates after the call. For Metal, it sets MTL_DEBUG_LAYER unless the environment already sets the variable. A device
// of any other API validates by its options (PrGpuDeviceOptions::validation). Metal's validation ends the process at
// the first error.
void gpuValidation();

// A word that is this test binary's own among those that run at once, for a file that must be where others' are.
String runTag();

// A folder of this test binary's own, in the system's temporary folder, as a path with forward slashes. Binaries that
// run at once each have their own, so that their files never collide. It is created on the first call, and removed with
// what it holds when the binary ends (tools/harness/test.cpp). The path is real, with no links in it, as the paths that
// programs report for their directories are.
String testFolder();

// Whether the platform can limit the process's writes to files (limitWrites). A test of what a failed write does skips
// with doctest::skip(!writeLimits()) where it cannot.
bool writeLimits();

// Makes every write that would take a file of this process past `bytes` bytes fail, as on a full disk, until
// endWriteLimit. Only where writeLimits().
void limitWrites(uint64_t bytes);

// Ends the limit of limitWrites.
void endWriteLimit();

} // namespace harness

namespace doctest {

// Text prints in quotes, as doctest prints a C string, and the null view prints as doctest prints a null C string.
template <>
struct StringMaker<PrStringView> {
    static String convert(const PrStringView& text) {
        if (text.isNull())
            return "{null string}";
        return String("\"") + String(text.data, String::size_type(text.size)) + "\"";
    }
};
template <>
struct StringMaker<PrRawString> {
    static String convert(const PrRawString& text) { return StringMaker<PrStringView>::convert(prRawStringView(&text)); }
};
template <>
struct StringMaker<pr::String> {
    static String convert(const pr::String& text) { return StringMaker<PrStringView>::convert(text.view()); }
};

// Bytes print in hexadecimal, as many as fit a line, and then how many there are.
template <>
struct StringMaker<PrByteView> {
    static String convert(const PrByteView& bytes) {
        constexpr size_t kShown = 32;
        constexpr char kDigits[] = "0123456789abcdef";
        if (bytes.isNull())
            return "{null bytes}";
        char text[kShown * 3 + 4];
        size_t used = 0;
        for (size_t i = 0; i < bytes.size && i < kShown; ++i) {
            if (i != 0)
                text[used++] = ' ';
            text[used++] = kDigits[bytes.data[i] >> 4];
            text[used++] = kDigits[bytes.data[i] & 15];
        }
        if (bytes.size > kShown) {
            text[used++] = ' ';
            text[used++] = '.';
            text[used++] = '.';
            text[used++] = '.';
        }
        String shown = String("{") + String(text, String::size_type(used)) + "}";
        return shown + " (" + toString(uint64_t(bytes.size)) + " bytes)";
    }
};

} // namespace doctest

PR_ASSUME_NONNULL_END

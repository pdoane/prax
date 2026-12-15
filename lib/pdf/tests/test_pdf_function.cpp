#include "pr/pdf.h"
#include "pr/pdf_file.h"
#include "pr/string.h"

#include "pdf/src/pdf_function.h"
#include "pdf/tests/pdf_document_fixture.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// A file whose object 5 is `function`, a dictionary, and whose objects from 6 up are `extra`'s.
template <typename Extra>
String withFunction(PrStringView function, Extra extra) {
    return onePage("", "<< >>", [&](Builder& b) {
        b.object(5, function);
        extra(b);
    });
}

String withFunction(PrStringView function) {
    return withFunction(function, [](Builder&) {});
}

// A file whose object 5 is a calculator function of `inputs` inputs and one output in [-10 10], of `program`.
String calculator(PrStringView program, uint32_t inputs = 1) {
    return onePage("", "<< >>", [&](Builder& b) {
        String dictionary("/FunctionType 4 /Domain [");
        for (uint32_t i = 0; i < inputs; ++i)
            dictionary.append(" 0 1");
        dictionary.append("] /Range [-10 10]");
        b.stream(5, dictionary, program);
    });
}

// The first output of `function` at `x`.
float at(const PdfFunction& function, float x, float y = 0) {
    float inputs[2] = {x, y};
    float outputs[kPdfFunctionMaxOutputs] = {};
    pdfFunctionEvaluate(function, inputs, outputs);
    return outputs[0];
}

// The output of a one-input calculator function of `program` at `x`.
float run(PrStringView program, float x = 0) {
    Loaded d(calculator(program));
    ScopedArena arena;
    const PdfFunction* function = pdfFunctionCreate(d.file, d.object(5), arena);
    REQUIRE(function != nullptr);
    return at(*function, x);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("pdf function: an exponential function interpolates C0 to C1 by the power of its input, within its domain") {
    Loaded d(withFunction("<< /FunctionType 2 /Domain [0 1] /C0 [0 1] /C1 [1 3] /N 2 >>"));
    ScopedArena arena;
    const PdfFunction* function = pdfFunctionCreate(d.file, d.object(5), arena);
    REQUIRE(function != nullptr);
    CHECK(pdfFunctionInputs(*function) == 1);
    CHECK(pdfFunctionOutputs(*function) == 2);
    float outputs[2] = {};
    float half = 0.5f;
    pdfFunctionEvaluate(*function, &half, outputs);
    CHECK(outputs[0] == doctest::Approx(0.25));
    CHECK(outputs[1] == doctest::Approx(1.5));
    // An input outside the domain is clipped to it.
    CHECK(at(*function, 2) == doctest::Approx(1));
    CHECK(at(*function, -1) == doctest::Approx(0));
}

TEST_CASE("pdf function: a sampled function interpolates its samples multilinearly, and maps them to its range") {
    // One input: two 8-bit samples, 0 and 255, which the range maps to 10 and 20.
    Loaded one(onePage("", "<< >>", [](Builder& b) {
        b.stream(5, "/FunctionType 0 /Domain [0 1] /Range [10 20] /Size [2] /BitsPerSample 8", literal("\x00\xff"));
    }));
    ScopedArena arena;
    const PdfFunction* line = pdfFunctionCreate(one.file, one.object(5), arena);
    REQUIRE(line != nullptr);
    CHECK(at(*line, 0) == doctest::Approx(10));
    CHECK(at(*line, 0.25f) == doctest::Approx(12.5));
    CHECK(at(*line, 1) == doctest::Approx(20));

    // Two inputs: a 2 by 2 grid of 4-bit samples, 0 and 15 on one diagonal and 15 and 0 on the other, first input
    // first.
    Loaded two(onePage("", "<< >>", [](Builder& b) {
        b.stream(5, "/FunctionType 0 /Domain [0 1 0 1] /Range [0 1] /Size [2 2] /BitsPerSample 4", literal("\x0f\xf0"));
    }));
    const PdfFunction* grid = pdfFunctionCreate(two.file, two.object(5), arena);
    REQUIRE(grid != nullptr);
    CHECK(pdfFunctionInputs(*grid) == 2);
    CHECK(at(*grid, 0, 0) == doctest::Approx(0));
    CHECK(at(*grid, 1, 0) == doctest::Approx(1));
    CHECK(at(*grid, 0, 1) == doctest::Approx(1));
    CHECK(at(*grid, 0.5f, 0.5f) == doctest::Approx(0.5));

    // Data shorter than its samples reads as zeros past its end.
    Loaded shortData(onePage("", "<< >>", [](Builder& b) {
        b.stream(5, "/FunctionType 0 /Domain [0 1] /Range [0 1] /Size [2] /BitsPerSample 8", literal("\xff"));
    }));
    const PdfFunction* cut = pdfFunctionCreate(shortData.file, shortData.object(5), arena);
    REQUIRE(cut != nullptr);
    CHECK(at(*cut, 0) == doctest::Approx(1));
    CHECK(at(*cut, 1) == doctest::Approx(0));
}

TEST_CASE("pdf function: a stitching function hands each subdomain to its function, encoded to that function's domain") {
    Loaded d(withFunction("<< /FunctionType 3 /Domain [0 1] /Functions [6 0 R 7 0 R] /Bounds [0.5] /Encode [0 1 1 0] >>",
        [](Builder& b) {
            b.object(6, "<< /FunctionType 2 /Domain [0 1] /C0 [0] /C1 [1] /N 1 >>");
            b.object(7, "<< /FunctionType 2 /Domain [0 1] /C0 [2] /C1 [3] /N 1 >>");
        }));
    ScopedArena arena;
    const PdfFunction* function = pdfFunctionCreate(d.file, d.object(5), arena);
    REQUIRE(function != nullptr);
    CHECK(at(*function, 0.25f) == doctest::Approx(0.5));
    // The second subdomain's encoding runs backwards: 0.5 is 1 and 1 is 0.
    CHECK(at(*function, 0.75f) == doctest::Approx(2.5));
    CHECK(at(*function, 1) == doctest::Approx(2));
}

TEST_CASE("pdf function: an array of one-output functions is one function of their outputs in order") {
    Loaded d(onePage("", "<< >>", [](Builder& b) {
        b.object(5, "[6 0 R 7 0 R]");
        b.object(6, "<< /FunctionType 2 /Domain [0 1] /C0 [0] /C1 [1] /N 1 >>");
        b.object(7, "<< /FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 1 >>");
    }));
    ScopedArena arena;
    const PdfFunction* function = pdfFunctionCreate(d.file, d.object(5), arena);
    REQUIRE(function != nullptr);
    CHECK(pdfFunctionOutputs(*function) == 2);
    float outputs[2] = {};
    float x = 0.25f;
    pdfFunctionEvaluate(*function, &x, outputs);
    CHECK(outputs[0] == doctest::Approx(0.25));
    CHECK(outputs[1] == doctest::Approx(0.75));
}

TEST_CASE("pdf function: a calculator function runs its program with PostScript's operators") {
    CHECK(run("{ 2 mul 1 add }", 0.5f) == doctest::Approx(2));
    CHECK(run("{ pop 7 2 idiv 7 2 mod add }") == doctest::Approx(4));
    CHECK(run("{ pop 2.5 cvi 1 bitshift }") == doctest::Approx(4));
    CHECK(run("{ pop 30 sin }") == doctest::Approx(0.5));
    CHECK(run("{ pop 1 1 atan 45 div }") == doctest::Approx(1));
    CHECK(run("{ pop -2.5 abs 2 exp 4 sqrt sub }") == doctest::Approx(4.25));
    CHECK(run("{ pop 1 2 3 3 1 roll pop pop }") == doctest::Approx(3));
    CHECK(run("{ pop 1 2 2 copy add add add }") == doctest::Approx(6));
    CHECK(run("{ pop 1 2 3 2 index exch pop exch pop exch pop }") == doctest::Approx(1));
    CHECK(run("{ pop -1.5 truncate -1.5 floor add -1.5 round sub -1.5 ceiling sub }") == doctest::Approx(-1));
    CHECK(run("{ pop 0 1 2 lt 3 4 gt or not { pop 5 } if }") == doctest::Approx(0));
    CHECK(run("{ pop 1 2 lt 3 4 gt xor { 5 } if }") == doctest::Approx(5));
}

TEST_CASE("pdf function: a calculator's if and ifelse run the procedure that their condition picks") {
    const char* program = "{ dup 0.5 gt { pop 1 } { 0.5 lt { -1 } { 0 } ifelse } ifelse }";
    CHECK(run(program, 0.75f) == doctest::Approx(1));
    CHECK(run(program, 0.25f) == doctest::Approx(-1));
    CHECK(run(program, 0.5f) == doctest::Approx(0));
}

TEST_CASE("pdf function: a calculator that fails gives the bottom of its range, and one that leaves extras its top") {
    // Dividing by zero, an operator of the wrong operand type and too few results fail.
    CHECK(run("{ 0 div }", 1) == doctest::Approx(-10));
    CHECK(run("{ pop true 1 add }") == doctest::Approx(-10));
    CHECK(run("{ pop }") == doctest::Approx(-10));
    // A program that leaves more values than outputs has the values on top as its outputs.
    CHECK(run("{ 7 }", 0.5f) == doctest::Approx(7));
    // Outputs are clipped to the range.
    CHECK(run("{ pop 99 }") == doctest::Approx(10));

    ScopedArena arena;
    // A program that does not parse is no function.
    Loaded unbalanced(calculator("{ 1 add"));
    CHECK(pdfFunctionCreate(unbalanced.file, unbalanced.object(5), arena) == nullptr);
    Loaded unknown(calculator("{ 1 frobnicate }"));
    CHECK(pdfFunctionCreate(unknown.file, unknown.object(5), arena) == nullptr);
    // Nor is one that nests its braces past 255 deep.
    String deep("{ ");
    for (uint32_t i = 0; i < 300; ++i)
        deep.append("true { ");
    for (uint32_t i = 0; i < 300; ++i)
        deep.append("} if ");
    deep.append("}");
    Loaded nested(calculator(deep));
    CHECK(pdfFunctionCreate(nested.file, nested.object(5), arena) == nullptr);
}

TEST_CASE("pdf function: a function without its required entries is damaged") {
    ScopedArena arena;
    Loaded noDomain(withFunction("<< /FunctionType 2 /C0 [0] /C1 [1] /N 1 >>"));
    CHECK(pdfFunctionCreate(noDomain.file, noDomain.object(5), arena) == nullptr);
    Loaded noType(withFunction("<< /Domain [0 1] >>"));
    CHECK(pdfFunctionCreate(noType.file, noType.object(5), arena) == nullptr);
    Loaded noBounds(withFunction("<< /FunctionType 3 /Domain [0 1] /Functions [6 0 R 6 0 R] /Encode [0 1 0 1] >>",
        [](Builder& b) { b.object(6, "<< /FunctionType 2 /Domain [0 1] /N 1 >>"); }));
    CHECK(pdfFunctionCreate(noBounds.file, noBounds.object(5), arena) == nullptr);
    // A stitching function that names itself loops, and is damaged rather than followed.
    Loaded loop(withFunction("<< /FunctionType 3 /Domain [0 1] /Functions [5 0 R] /Bounds [] /Encode [0 1] >>"));
    CHECK(pdfFunctionCreate(loop.file, loop.object(5), arena) == nullptr);
}

TEST_CASE("pdf function: a transfer is exact where the function's form allows, and samples it elsewhere") {
    ScopedArena arena;
    auto transferOf = [&](Loaded& d, uint32_t output = 0) {
        const PdfFunction* function = pdfFunctionCreate(d.file, d.object(5), arena);
        REQUIRE(function != nullptr);
        PrDrawTransfer transfer{};
        pdfFunctionTransfer(*function, output, arena, &transfer);
        return transfer;
    };

    // Exponential: Linear at an exponent of 1, and Gamma otherwise.
    Loaded linear(withFunction("<< /FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 1 >>"));
    PrDrawTransfer t = transferOf(linear);
    CHECK(t.kind == PrDrawTransferKind_Linear);
    CHECK(t.slope == doctest::Approx(-1));
    CHECK(t.intercept == doctest::Approx(1));
    Loaded gamma(withFunction("<< /FunctionType 2 /Domain [0 1] /C0 [0.2] /C1 [0.6] /N 2.2 >>"));
    t = transferOf(gamma);
    CHECK(t.kind == PrDrawTransferKind_Gamma);
    CHECK(t.amplitude == doctest::Approx(0.4));
    CHECK(t.exponent == doctest::Approx(2.2));
    CHECK(t.offset == doctest::Approx(0.2));

    // Sampled over [0, 1]: a Table of its samples, decoded.
    Loaded sampled(onePage("", "<< >>", [](Builder& b) {
        b.stream(5, "/FunctionType 0 /Domain [0 1] /Range [0 1] /Size [3] /BitsPerSample 8", literal("\xff\x00\xff"));
    }));
    t = transferOf(sampled);
    REQUIRE(t.kind == PrDrawTransferKind_Table);
    REQUIRE(t.valueCount == 3);
    CHECK(t.values[0] == doctest::Approx(1));
    CHECK(t.values[1] == doctest::Approx(0));
    CHECK(t.values[2] == doctest::Approx(1));

    // A function whose outputs the transfer would clamp, and any other, is sampled at each 8-bit value and clamped.
    Loaded beyond(withFunction("<< /FunctionType 2 /Domain [0 1] /C0 [-1] /C1 [2] /N 1 >>"));
    t = transferOf(beyond);
    REQUIRE(t.kind == PrDrawTransferKind_Table);
    REQUIRE(t.valueCount == kPdfFunctionTransferSamples);
    CHECK(t.values[0] == 0);
    CHECK(t.values[128] == doctest::Approx(-1 + 3 * 128 / 255.0));
    CHECK(t.values[255] == 1);
    Loaded program(calculator("{ dup mul }"));
    t = transferOf(program);
    REQUIRE(t.kind == PrDrawTransferKind_Table);
    REQUIRE(t.valueCount == kPdfFunctionTransferSamples);
    CHECK(t.values[51] == doctest::Approx(0.04));

    // An array of functions: the transfer of the output's own.
    Loaded array(onePage("", "<< >>", [](Builder& b) {
        b.object(5, "[<< /FunctionType 2 /Domain [0 1] /C0 [0] /C1 [1] /N 1 >> "
            "<< /FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 3 >>]");
    }));
    t = transferOf(array, 1);
    CHECK(t.kind == PrDrawTransferKind_Gamma);
    CHECK(t.exponent == doctest::Approx(3));
}

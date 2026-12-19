#include "pr/array.h"
#include "pr/float.h"
#include "pr/pdf.h"
#include "pr/pdf_content.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "pdf/tests/pdf_builder.h"

#include "tools/harness/test.h"

using namespace pr;

TEST_CASE("pdf content: each operator's name finds it") {
    for (uint32_t op = PrPdfOperator_None + 1; op < PrPdfOperator_Count; ++op) {
        PrStringView name = prPdfOperatorName(PrPdfOperator(op));
        CAPTURE(String(name));
        CHECK(prPdfOperatorFromName(name) == op);
    }
    CHECK(prPdfOperatorName(PrPdfOperator_BDC) == "BDC");
    CHECK(prPdfOperatorName(PrPdfOperator_TStar) == "T*");
    CHECK(prPdfOperatorName(PrPdfOperator_DoubleQuote) == "\"");
    CHECK(prPdfOperatorFromName("scn") == PrPdfOperator_scn);
    CHECK(prPdfOperatorFromName("obj") == PrPdfOperator_None);
    CHECK(prPdfOperatorFromName("") == PrPdfOperator_None);
    CHECK(prPdfOperatorFromName("TJ ") == PrPdfOperator_None);
}

TEST_CASE("pdf content: operands are separated only where tokens would run together, and an operator ends its line") {
    PrTextBuffer content{};
    const double transform[6] = {0.75, 0, 0, -0.75, 0, 792};
    for (double number : transform)
        prPdfContentWriteNumber(&content, number);
    prPdfContentWriteOperator(&content, PrPdfOperator_cm);
    prPdfContentWriteName(&content, "G0");
    prPdfContentWriteOperator(&content, PrPdfOperator_gs);
    // A text array: hexadecimal strings, with the adjustments between them.
    const uint8_t glyphs[4] = {0, 1, 0, 2};
    PrPdfValue first = prPdfValueFromString(PrByteView{glyphs, 2});
    PrPdfValue second = prPdfValueFromString(PrByteView{glyphs + 2, 2});
    first.flags = PrPdfValueFlag_Hex;
    second.flags = PrPdfValueFlag_Hex;
    PrPdfValue items[3] = {first, prPdfValueFromInteger(-20), second};
    PrPdfValue array = prPdfValueFromArray(items, 3);
    prPdfContentWriteValue(&content, &array);
    prPdfContentWriteOperator(&content, PrPdfOperator_TJ);
    // A property list: a dictionary after a name.
    prPdfContentWriteName(&content, "Span");
    PrPdfEntry entries[2] = {
        {"MCID", prPdfValueFromInteger(3)},
        {"ActualText", prPdfValueFromString(prStringBytes("fi"))},
    };
    PrPdfValue properties = prPdfValueFromEntries(entries, 2);
    prPdfContentWriteValue(&content, &properties);
    prPdfContentWriteOperator(&content, PrPdfOperator_BDC);
    prPdfContentWriteNumber(&content, -0.5);
    prPdfContentWriteNumber(&content, kPrF64Infinity);
    prPdfContentWriteOperator(&content, PrPdfOperator_Td);
    prPdfContentWriteOperator(&content, PrPdfOperator_EMC);
    CHECK(prTextBufferView(&content) ==
        "0.75 0 0 -0.75 0 792 cm\n/G0 gs\n[<0001>-20<0002>]TJ\n/Span<</MCID 3/ActualText(fi)>>BDC\n-0.5 0 Td\nEMC\n");
    prTextBufferReset(&content);
}

namespace pr_impl {

namespace {

// An operation as a test keeps it, past the reader's next read.
struct Read {
    PrPdfOperator op;
    bool damaged;
    String keyword;
    uint32_t operandCount;
    uint64_t offset;
    uint32_t imageEntries;
    String imageData;
};

// Reads every operation of `content`.
Array<Read> readAll(PrStringView content) {
    Array<Read> out;
    PrPdfContentReader* reader = prPdfContentReaderCreate(prStringBytes(content));
    PrPdfOperation op{};
    while (prPdfContentReaderNext(reader, &op)) {
        out.push(Read{
            .op = op.op,
            .damaged = op.damaged,
            .keyword = String(op.keyword),
            .operandCount = op.operandCount,
            .offset = op.offset,
            .imageEntries = op.op == PrPdfOperator_BI ? op.image.count : 0,
            .imageData = String(PrStringView{reinterpret_cast<const char*>(op.imageData.data), op.imageData.size}),
        });
    }
    prPdfContentReaderDestroy(reader);
    return out;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("pdf content: a reader reads each operation's operands and operator, and where its keyword starts") {
    PrPdfContentReader* reader = prPdfContentReaderCreate(prStringBytes("1 0 0 rg\n/F1 12 Tf [(a) -20 (b)] TJ"));
    PrPdfOperation op{};
    REQUIRE(prPdfContentReaderNext(reader, &op));
    CHECK(op.op == PrPdfOperator_rg);
    CHECK(op.offset == 6);
    REQUIRE(op.operandCount == 3);
    CHECK(op.operands[0].kind == PrPdfKind_Integer);
    CHECK(op.operands[0].integer == 1);
    REQUIRE(prPdfContentReaderNext(reader, &op));
    CHECK(op.op == PrPdfOperator_Tf);
    REQUIRE(op.operandCount == 2);
    CHECK(prPdfValueName(&op.operands[0]) == "F1");
    REQUIRE(prPdfContentReaderNext(reader, &op));
    CHECK(op.op == PrPdfOperator_TJ);
    REQUIRE(op.operandCount == 1);
    CHECK(op.operands[0].kind == PrPdfKind_Array);
    CHECK(op.operands[0].count == 3);
    CHECK_FALSE(op.damaged);
    CHECK_FALSE(prPdfContentReaderNext(reader, &op));
    prPdfContentReaderDestroy(reader);
}

TEST_CASE("pdf content: a keyword of no operator is read as None, and broken syntax is skipped and marked") {
    Array<Read> ops = readAll("1 frob 2 } w 3 4 ");
    REQUIRE(ops.count() == 2);
    CHECK(ops[0].op == PrPdfOperator_None);
    CHECK(ops[0].keyword == "frob");
    CHECK(ops[0].operandCount == 1);
    CHECK_FALSE(ops[0].damaged);
    // The brace begins no value: it is skipped, and the operation after it is marked. The operands that no operator
    // follows at the end are dropped.
    CHECK(ops[1].op == PrPdfOperator_w);
    CHECK(ops[1].operandCount == 1);
    CHECK(ops[1].damaged);
}

TEST_CASE("pdf content: an inline image is one operation of its dictionary and its data") {
    Array<Read> ops = readAll(literal("q BI /W 2 /H 1 /BPC 8 /CS /G ID \x00\xff\nEI Q"));
    REQUIRE(ops.count() == 3);
    CHECK(ops[1].op == PrPdfOperator_BI);
    CHECK(ops[1].operandCount == 0);
    CHECK(ops[1].imageEntries == 4);
    CHECK(ops[1].imageData == literal("\x00\xff"));
    CHECK(ops[2].op == PrPdfOperator_Q);

    // Unfiltered data ends after the bytes that the dictionary describes, though EI is among them.
    ops = readAll("BI /W 2 /H 1 /BPC 8 /CS /G ID EI EI Q");
    REQUIRE(ops.count() == 2);
    CHECK(ops[0].imageData == "EI");

    // /L gives the length of filtered data.
    ops = readAll("BI /W 1 /H 1 /CS /G /BPC 8 /F /AHx /L 6 ID 41 EI> EI Q");
    REQUIRE(ops.count() == 2);
    CHECK(ops[0].imageData == "41 EI>");

    // Other filtered data ends at the first EI that white space surrounds and that operators follow.
    ops = readAll("BI /W 1 /H 1 /CS /G /BPC 8 /F /AHx ID 4EI1> EI Q");
    REQUIRE(ops.count() == 2);
    CHECK(ops[0].imageData == "4EI1>");
    CHECK(ops[1].op == PrPdfOperator_Q);

    // Data that is empty ends at an EI that follows ID across one white space byte.
    ops = readAll("BI /W 27 /H 75 /BPC 1 /IM true ID\nEI Q");
    REQUIRE(ops.count() == 2);
    CHECK(ops[0].imageData == "");
    CHECK(ops[1].op == PrPdfOperator_Q);
}

TEST_CASE("pdf content: an inline image without EI runs to the end of the content") {
    Array<Read> ops = readAll("BI /W 1 /H 1 /CS /G /BPC 8 /F /AHx ID 00> Q");
    REQUIRE(ops.count() == 1);
    CHECK(ops[0].op == PrPdfOperator_BI);
    CHECK(ops[0].imageData == "00> Q");
    CHECK(ops[0].damaged);
}

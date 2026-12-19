#include "pr/arena.h"
#include "pr/float.h"
#include "pr/pdf.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "pdf/src/pdf_syntax.h"

#include "tools/harness/test.h"

extern "C" int prTestPdfCApi(void);

namespace pr_impl {

namespace {

using namespace pr;

// The whole of a literal, NUL bytes among it, but not the NUL that ends it.
template <size_t N>
PrStringView literal(const char (&text)[N]) {
    return PrStringView{text, N - 1};
}

// Values parsed from text, which live as long as it does.
struct Parsed {
    Arena arena{};
    PdfParser parser{};
    size_t damage = kPdfNowhere;    // where the last parse found the syntax broken

    ~Parsed() {
        pdfParserReset(parser);
        arena.reset();
    }

    // Parses the first value of `text`.
    PrPdfValue operator()(PrStringView text) {
        pdfParserBegin(parser, reinterpret_cast<const uint8_t*>(text.data), text.size, 0, &arena);
        PrPdfValue value = prPdfValueNull();
        CHECK(pdfParseValue(parser, &value));
        damage = parser.damage;
        return value;
    }
};

// The bytes of a string or a name.
String bytesOf(const PrPdfValue& value) {
    if (value.kind == PrPdfKind_Name)
        return String(prPdfValueName(&value));
    return String(prStringFromBytes(prPdfValueString(&value)));
}

// The syntax that a value writes.
String written(const PrPdfValue& value) {
    PrTextBuffer out{};
    prPdfValueWrite(&value, &out);
    String text(prTextBufferView(&out));
    prTextBufferReset(&out);
    return text;
}

// The text that the bytes of a text string decode to.
String decodedText(PrStringView bytes) {
    PrRawString out{};
    String text(prPdfTextDecode(prStringBytes(bytes), &out));
    prRawStringReset(&out);
    return text;
}

// The bytes of the text string that `text` encodes to.
String encodedText(PrStringView text) {
    PrRawString out = prPdfTextEncode(text);
    String bytes(prRawStringView(&out));
    prRawStringReset(&out);
    return bytes;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("pdf: the public headers compile as C") {
    CHECK(prTestPdfCApi() == 0);
}

TEST_CASE("pdf: numbers are integers, or reals if they have a period, with an optional sign") {
    Parsed parse;
    const char* const integers[] = {"123", "43445", "+17", "-98", "0"};
    const int64_t integerValues[] = {123, 43445, 17, -98, 0};
    for (uint32_t i = 0; i < 5; ++i) {
        PrPdfValue value = parse(integers[i]);
        CHECK(value.kind == PrPdfKind_Integer);
        CHECK(value.integer == integerValues[i]);
    }
    const char* const reals[] = {"34.5", "-3.62", "+123.6", "4.", "-.002", "0.0"};
    const double realValues[] = {34.5, -3.62, 123.6, 4.0, -0.002, 0.0};
    for (uint32_t i = 0; i < 6; ++i) {
        PrPdfValue value = parse(reals[i]);
        CHECK(value.kind == PrPdfKind_Real);
        CHECK(value.real == realValues[i]);
    }
    // An integer too large for 64 bits reads as a real. An exponent is not PDF's, so it ends the number's token at no
    // number at all.
    PrPdfValue large = parse("123456789012345678901234");
    CHECK(large.kind == PrPdfKind_Real);
    CHECK(large.real == 123456789012345678901234.0);
    pdfParserBegin(parse.parser, reinterpret_cast<const uint8_t*>("1e5"), 3, 0, &parse.arena);
    PrPdfValue exponent{};
    CHECK(!pdfParseValue(parse.parser, &exponent));
}

TEST_CASE("pdf: literal strings balance their parentheses and decode their escapes") {
    Parsed parse;
    CHECK(bytesOf(parse("(This is a string)")) == "This is a string");
    CHECK(bytesOf(parse("(Strings may contain balanced parentheses ( ) and special characters (*!&}^% and so on).)")) ==
        "Strings may contain balanced parentheses ( ) and special characters (*!&}^% and so on).");
    CHECK(bytesOf(parse("()")) == "");
    CHECK(bytesOf(parse("(\\n\\r\\t\\b\\f\\(\\)\\\\)")) == "\n\r\t\b\f()\\");
    // A backslash before an end-of-line marker continues the line, in each of the three forms.
    CHECK(bytesOf(parse("(These \\\ntwo strings \\\r\nare \\\rthe same.)")) == "These two strings are the same.");
    // An end-of-line marker that is not escaped reads as a line feed.
    CHECK(bytesOf(parse("(a\r\nb\rc\nd)")) == "a\nb\nc\nd");
    // One to three octal digits, of which a value past 255 keeps its low byte.
    CHECK(bytesOf(parse("(\\0053)")) == String(literal("\x05" "3")));
    CHECK(bytesOf(parse("(\\053\\53\\5)")) == String(literal("++\x05")));
    CHECK(bytesOf(parse("(\\400)")) == String(literal("\x00")));
    // A backslash before any other byte is ignored.
    CHECK(bytesOf(parse("(\\q)")) == "q");
    CHECK(parse.damage == kPdfNowhere);
    // The damage is where the string's bytes start.
    PrPdfValue unterminated = parse("(open (nested)");
    CHECK(bytesOf(unterminated) == "open (nested)");
    CHECK(parse.damage == 1);
}

TEST_CASE("pdf: hexadecimal strings ignore white space, and an odd last digit is followed by 0") {
    Parsed parse;
    PrPdfValue value = parse("<4E6F762073686D6F7A206B6120706F702E>");
    CHECK(bytesOf(value) == "Nov shmoz ka pop.");
    CHECK((value.flags & PrPdfValueFlag_Hex) != 0);
    CHECK(bytesOf(parse("<901FA3>")) == "\x90\x1F\xA3");
    CHECK(bytesOf(parse("<901FA>")) == "\x90\x1F\xA0");
    CHECK(bytesOf(parse("<90 1f\na3>")) == "\x90\x1F\xA3");
    CHECK(bytesOf(parse("<>")) == "");
    CHECK(parse.damage == kPdfNowhere);
    CHECK(bytesOf(parse("<41zz42>")) == "AB");
    CHECK(parse.damage == 1);
}

TEST_CASE("pdf: names decode #xx, and a number sign without two digits stands for itself") {
    Parsed parse;
    CHECK(bytesOf(parse("/Name1")) == "Name1");
    CHECK(bytesOf(parse("/A;Name_With-Various***Characters?")) == "A;Name_With-Various***Characters?");
    CHECK(bytesOf(parse("/1.2")) == "1.2");
    CHECK(bytesOf(parse("/.notdef")) == ".notdef");
    CHECK(bytesOf(parse("/Lime#20Green")) == "Lime Green");
    CHECK(bytesOf(parse("/paired#28#29parentheses")) == "paired()parentheses");
    CHECK(bytesOf(parse("/The_Key_of_F#23_Minor")) == "The_Key_of_F#_Minor");
    CHECK(bytesOf(parse("/A#42")) == "AB");
    CHECK(parse.damage == kPdfNowhere);
    PrPdfValue empty = parse("/ ");
    CHECK(empty.kind == PrPdfKind_Name);
    CHECK(empty.count == 0);
    CHECK(bytesOf(parse("/A#4")) == "A#4");
    CHECK(parse.damage == 1);
}

TEST_CASE("pdf: comments are white space, except inside a string") {
    Parsed parse;
    PrPdfValue array = parse("[abc% comment ( /%) blah blah blah\n123 (a % b)]");
    // A keyword other than true, false and null is no value, and is null in the array.
    REQUIRE(array.kind == PrPdfKind_Array);
    REQUIRE(array.count == 3);
    CHECK(array.items[0].kind == PrPdfKind_Null);
    CHECK(array.items[1].integer == 123);
    CHECK(bytesOf(array.items[2]) == "a % b");
    PrPdfValue dictionary = parse("<< /A 1 % the first\r/B 2 >>");
    CHECK(dictionary.count == 2);
    CHECK(prPdfValueNumber(prPdfDictionaryFind(&dictionary, "B")) == 2);
}

TEST_CASE("pdf: arrays and dictionaries nest, and two integers and R are a reference") {
    Parsed parse;
    PrPdfValue array = parse("[549 3.14 false (Ralph) /SomeName null true]");
    REQUIRE(array.count == 7);
    CHECK(array.items[0].kind == PrPdfKind_Integer);
    CHECK(array.items[1].kind == PrPdfKind_Real);
    CHECK(array.items[2].kind == PrPdfKind_Boolean);
    CHECK(!array.items[2].boolean);
    CHECK(array.items[3].kind == PrPdfKind_String);
    CHECK(prPdfValueIsName(&array.items[4], "SomeName"));
    CHECK(array.items[5].kind == PrPdfKind_Null);
    CHECK(array.items[6].boolean);

    PrPdfValue dictionary = parse("<< /Type /Example /Subtype /DictionaryExample /Version 0.01 /IntegerItem 12 "
        "/StringItem (a string) /Subdictionary << /Item1 0.4 /Item2 true /LastItem (not !) /VeryLastItem (OK) >> >>");
    REQUIRE(dictionary.kind == PrPdfKind_Dictionary);
    CHECK(dictionary.count == 6);
    const PrPdfValue* sub = prPdfDictionaryFind(&dictionary, "Subdictionary");
    REQUIRE(sub != nullptr);
    CHECK(sub->count == 4);
    CHECK(bytesOf(*prPdfDictionaryFind(sub, "VeryLastItem")) == "OK");

    PrPdfValue references = parse("[1 0 R 2 5 R 3 1 0 4 0 R]");
    // 3 1 0 is three integers, since no R follows.
    REQUIRE(references.count == 6);
    CHECK(references.items[0].kind == PrPdfKind_Reference);
    CHECK(references.items[1].reference.number == 2);
    CHECK(references.items[1].reference.generation == 5);
    CHECK(references.items[2].integer == 3);
    CHECK(references.items[3].integer == 1);
    CHECK(references.items[4].integer == 0);
    CHECK(references.items[5].reference.number == 4);
    CHECK(parse.damage == kPdfNowhere);
    // A reference whose numbers no object can have refers to no object, and is null.
    PrPdfValue nowhere = parse("[0 0 R -1 0 R 5 -2 R 6]");
    REQUIRE(nowhere.count == 4);
    CHECK(nowhere.items[0].kind == PrPdfKind_Null);
    CHECK(nowhere.items[1].kind == PrPdfKind_Null);
    CHECK(nowhere.items[2].kind == PrPdfKind_Null);
    CHECK(nowhere.items[3].integer == 6);
    CHECK(parse.damage == 1);
    // A dictionary needs no space between its tokens.
    PrPdfValue tight = parse("<</A[1 2]/B<</C(x)>>/D<41>>>");
    CHECK(tight.count == 3);
    CHECK(bytesOf(*prPdfDictionaryFind(&tight, "D")) == "A");
}

TEST_CASE("pdf: a damaged container keeps what parsed") {
    Parsed parse;
    // A key without a value has null, which is the same as no entry.
    PrPdfValue missing = parse("<< /A 1 /B >>");
    CHECK(missing.count == 2);
    CHECK(prPdfDictionaryFind(&missing, "B") == nullptr);
    CHECK(parse.damage != kPdfNowhere);
    // A key that is given twice keeps its last value.
    PrPdfValue twice = parse("<< /A 1 /A 2 >>");
    CHECK(twice.count == 1);
    CHECK(prPdfValueNumber(prPdfDictionaryFind(&twice, "A")) == 2);
    // A value where a key belongs is skipped.
    PrPdfValue junk = parse("<< /A 1 (junk) [2] /B 3 >>");
    CHECK(junk.count == 2);
    CHECK(prPdfValueNumber(prPdfDictionaryFind(&junk, "B")) == 3);
    // A token in an array that begins no value is null in its place, so that the items after it keep their indices.
    PrPdfValue stray = parse("[/1 !2 ) } /4]");
    REQUIRE(stray.count == 5);
    CHECK(prPdfValueIsName(&stray.items[0], "1"));
    CHECK(stray.items[1].kind == PrPdfKind_Null);
    CHECK(stray.items[2].kind == PrPdfKind_Null);
    CHECK(stray.items[3].kind == PrPdfKind_Null);
    CHECK(prPdfValueIsName(&stray.items[4], "4"));
    CHECK(parse.damage == 4);
    // A container that the object ends inside closes there.
    PrPdfValue open = parse("[1 2 endobj");
    CHECK(open.count == 2);
    PrPdfValue unclosed = parse("<< /A [1 >>");
    CHECK(unclosed.count == 1);
    CHECK(prPdfDictionaryFind(&unclosed, "A")->count == 1);
    // Nesting past the limit is null, and parsing goes on after it.
    String deep;
    for (uint32_t i = 0; i < kPdfMaxDepth + 10; ++i)
        deep.append("[");
    for (uint32_t i = 0; i < kPdfMaxDepth + 10; ++i)
        deep.append("]");
    PrPdfValue nested = parse(deep);
    CHECK(nested.kind == PrPdfKind_Array);
    CHECK(parse.damage != kPdfNowhere);
}

TEST_CASE("pdf: a value writes as syntax that parses back to it") {
    CHECK(written(prPdfValueFromInteger(-42)) == "-42");
    CHECK(written(prPdfValueFromInteger(INT64_MIN)) == "-9223372036854775808");
    CHECK(written(prPdfValueFromReal(0.5)) == "0.5");
    CHECK(written(prPdfValueFromReal(-0.002)) == "-0.002");
    CHECK(written(prPdfValueFromReal(1000000)) == "1000000.0");
    CHECK(written(prPdfValueFromReal(1e-7)) == "0.0000001");
    CHECK(written(prPdfValueFromReal(123.456)) == "123.456");
    CHECK(written(prPdfValueFromReal(kPrF64Infinity)) == "0.0");
    CHECK(written(prPdfValueFromName("Lime Green")) == "/Lime#20Green");
    CHECK(written(prPdfValueFromName("A/B#")) == "/A#2FB#23");
    const uint8_t bytes[] = {'a', '(', ')', '\\', '\r', '\n', 0};
    CHECK(written(prPdfValueFromString(PrByteView{bytes, sizeof(bytes)})) == String(literal("(a\\(\\)\\\\\\r\n\x00)")));
    PrPdfValue hex = prPdfValueFromString(PrByteView{bytes, 2});
    hex.flags = PrPdfValueFlag_Hex;
    CHECK(written(hex) == "<6128>");
    CHECK(written(prPdfValueFromReference(PrPdfReference{12, 1})) == "12 1 R");

    Parsed parse;
    const char* const sources[] = {
        "<< /Type /Page /Kids [1 0 R 2 0 R] /Rotate 90 /Scale -0.25 /Name (A \\(paren\\)) /Hex <00FF> /Empty [] >>",
        "[true false null /#20 () 1.5 -7]",
        "<< /Nested << /Deeper [[[1]]] >> >>",
    };
    for (const char* source : sources) {
        CAPTURE(source);
        PrPdfValue value = parse(source);
        PrPdfValue again = parse(written(value));
        CHECK(prPdfValueEquals(&value, &again));
    }
}

TEST_CASE("pdf: values compare in depth, and the order of a dictionary's entries does not matter") {
    Parsed parse;
    PrPdfValue a = parse("<< /A [1 2 (x)] /B 1 0 R >>");
    PrPdfValue b = parse("<< /B 1 0 R /A [1 2 <78>] >>");
    PrPdfValue c = parse("<< /B 1 0 R /A [1 2.0 (x)] >>");
    CHECK(prPdfValueEquals(&a, &b));
    CHECK(!prPdfValueEquals(&a, &c));
}

TEST_CASE("pdf: text strings decode from PDFDocEncoding, UTF-16BE and UTF-8, without their language codes") {
    CHECK(decodedText("Plain") == "Plain");
    CHECK(decodedText("caf\xE9 \x80") == "caf\xC3\xA9 \xE2\x80\xA2");
    CHECK(decodedText(literal("\xFE\xFF\x00" "A\xD8\x3D\xDE\x00")) == "A\xF0\x9F\x98\x80");
    CHECK(decodedText("\xEF\xBB\xBF\xC3\xA9t\xC3\xA9") == "\xC3\xA9t\xC3\xA9");
    // An escape, a language code and an escape mark the language of the text that follows.
    CHECK(decodedText(literal("\xFE\xFF\x00\x1B" "en\x00\x1B\x00H\x00i")) == "Hi");
    CHECK(decodedText("\xEF\xBB\xBF\x1B" "frCA\x1B" "Allo") == "Allo");
    // In PDFDocEncoding, the escape's byte is a diacritic.
    CHECK(decodedText("\x1B") == "\xCB\x99");
    // A lone surrogate decodes as U+FFFD.
    CHECK(decodedText(literal("\xFE\xFF\xD8\x00\x00" "A")) == "\xEF\xBF\xBD" "A");

    // ASCII decodes in place.
    const char ascii[] = "Title";
    PrRawString out{};
    PrStringView view = prPdfTextDecode(prStringBytes(ascii), &out);
    CHECK(view.data == ascii);
    CHECK(prRawStringIsNull(&out));
    prRawStringReset(&out);
}

TEST_CASE("pdf: text strings encode as PDFDocEncoding where it can, and as UTF-16BE otherwise") {
    CHECK(encodedText("Hello") == "Hello");
    CHECK(encodedText("\xE2\x82\xAC 5") == "\xA0 5");
    CHECK(encodedText("\xE4\xB8\xAD") == String(literal("\xFE\xFF\x4E\x2D")));
    CHECK(encodedText("\xF0\x9F\x98\x80") == String(literal("\xFE\xFF\xD8\x3D\xDE\x00")));
    // Text that would start with a byte order mark in PDFDocEncoding is UTF-16BE.
    CHECK(encodedText("\xC3\xBE\xC3\xBF") == String(literal("\xFE\xFF\x00\xFE\x00\xFF")));
    const char* const texts[] = {"Hello", "\xE2\x80\x9CQuote\xE2\x80\x9D", "\xE4\xB8\xAD\xE6\x96\x87", "\xC3\xBE\xC3\xBF"};
    for (const char* text : texts)
        CHECK(decodedText(encodedText(text)) == text);
}

TEST_CASE("pdf: a list of diagnostics keeps copies of their details") {
    PrPdfDiagnostics* diagnostics = prPdfDiagnosticsCreate();
    String detail("the detail");
    PrPdfDiagnostic diagnostic{
        .kind = PrPdfDiagnosticKind_StreamLength,
        .object = PrPdfReference{4, 0},
        .offset = 120,
        .detail = detail,
    };
    prPdfDiagnosticsAdd(diagnostics, &diagnostic);
    detail = "changed";
    REQUIRE(prPdfDiagnosticCount(diagnostics) == 1);
    PrPdfDiagnostic read = prPdfDiagnostic(diagnostics, 0);
    CHECK(read.detail == "the detail");
    CHECK(read.object.number == 4);
    CHECK(prPdfDiagnosticKindName(read.kind) == "stream-length");
    prPdfDiagnosticsClear(diagnostics);
    CHECK(prPdfDiagnosticCount(diagnostics) == 0);
    prPdfDiagnosticsDestroy(diagnostics);
}

TEST_CASE("pdf: a number is an integer if it is whole, and a real otherwise") {
    CHECK(written(prPdfValueFromNumber(792)) == "792");
    CHECK(prPdfValueFromNumber(-3).kind == PrPdfKind_Integer);
    CHECK(prPdfValueFromNumber(-0.0).integer == 0);
    CHECK(written(prPdfValueFromNumber(0.75)) == "0.75");
    CHECK(written(prPdfValueFromNumber(-12.5)) == "-12.5");
    // Past 2^53 a whole double may stand for several integers, and a number that is not finite is 0.
    CHECK(prPdfValueFromNumber(1e18).kind == PrPdfKind_Real);
    CHECK(written(prPdfValueFromNumber(kPrF64Infinity)) == "0");
}

TEST_CASE("pdf: a builder nests arrays and dictionaries, and copies the names and strings that it is given") {
    PrPdfBuilder* builder = prPdfBuilderCreate();
    String key("Key");
    String text("caf\xC3\xA9");
    prPdfBuilderBeginDictionary(builder);
    prPdfBuilderAddEntry(builder, "Type", prPdfValueFromName("Annot"));
    prPdfBuilderBeginArray(builder);
    prPdfBuilderAdd(builder, prPdfValueFromNumber(1));
    prPdfBuilderAdd(builder, prPdfValueFromNumber(2.5));
    prPdfBuilderBeginDictionary(builder);
    prPdfBuilderAddEntry(builder, "Inner", prPdfValueFromBoolean(true));
    prPdfBuilderAdd(builder, prPdfBuilderEnd(builder));
    prPdfBuilderAddEntry(builder, "Rect", prPdfBuilderEnd(builder));
    prPdfBuilderAddEntry(builder, key, prPdfBuilderCopyName(builder, text));
    prPdfBuilderAddEntry(builder, "Plain", prPdfBuilderEncodeText(builder, "Hello (world)"));
    prPdfBuilderAddEntry(builder, "Text", prPdfBuilderEncodeText(builder, text));
    prPdfBuilderAddEntry(builder, "Wide", prPdfBuilderEncodeText(builder, "\xE4\xB8\xAD"));
    prPdfBuilderAddEntry(builder, "Empty", prPdfBuilderCopyString(builder, PrByteView{}));
    PrPdfValue value = prPdfBuilderEnd(builder);
    key = "Changed";
    text = "changed";
    CHECK(written(value) ==
        "<< /Type /Annot /Rect [1 2.5 << /Inner true >>] /Key /caf#C3#A9 /Plain (Hello \\(world\\)) /Text <636166E9> "
        "/Wide <FEFF4E2D> /Empty () >>");
    prPdfBuilderClear(builder);
    // A cleared builder builds anew.
    prPdfBuilderBeginArray(builder);
    PrPdfValue empty = prPdfBuilderEnd(builder);
    CHECK(written(empty) == "[]");
    prPdfBuilderDestroy(builder);
}

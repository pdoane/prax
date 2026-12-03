#include "pr/base64.h"
#include "pr/print.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/structured_field.h"

#include "tools/harness/test.h"

extern "C" int prTestStructuredFieldCApi(void);

namespace pr_impl {

namespace {

using namespace pr;

// Appends `item` as RFC 9651 4.1 serializes it.
void appendBareItem(String& out, const PrStructuredFieldBareItem& item) {
    switch (item.type) {
        case PrStructuredFieldBareItemType_Integer:
            out.append(format("{}", item.integer));
            break;
        case PrStructuredFieldBareItemType_Decimal: {
            String text = format("{:.3f}", item.decimal);
            PrStringView digits = text;
            while (prStringEndsWith(digits, "0") && !prStringEndsWith(digits, ".0"))
                --digits.size;
            out.append(digits);
            break;
        }
        case PrStructuredFieldBareItemType_String:
            out.append("\"");
            for (char c : item.text) {
                if (c == '"' || c == '\\')
                    out.append("\\");
                out.append(PrStringView{&c, 1});
            }
            out.append("\"");
            break;
        case PrStructuredFieldBareItemType_Token:
            out.append(item.text);
            break;
        case PrStructuredFieldBareItemType_ByteSequence: {
            PrStringView bytes{reinterpret_cast<const char*>(item.bytes.data), item.bytes.size};
            char encoded[256];
            size_t size = prBase64Encode(bytes, encoded, sizeof(encoded));
            REQUIRE(size <= sizeof(encoded));
            out.append(format(":{}:", PrStringView{encoded, size}));
            break;
        }
        case PrStructuredFieldBareItemType_Boolean:
            out.append(item.boolean ? "?1" : "?0");
            break;
        case PrStructuredFieldBareItemType_Date:
            out.append(format("@{}", item.integer));
            break;
        case PrStructuredFieldBareItemType_DisplayString:
            out.append("%\"");
            for (char c : item.text) {
                uint8_t byte = uint8_t(c);
                if (byte == '%' || byte == '"' || byte < 0x20 || byte > 0x7e)
                    out.append(format("%{:02x}", byte));
                else
                    out.append(PrStringView{&c, 1});
            }
            out.append("\"");
            break;
    }
}

void appendParameters(String& out, const PrStructuredFieldParameter* PR_NULLABLE parameters, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        out.append(format(";{}", parameters[i].key));
        if (parameters[i].value.type != PrStructuredFieldBareItemType_Boolean || !parameters[i].value.boolean) {
            out.append("=");
            appendBareItem(out, parameters[i].value);
        }
    }
}

void appendItem(String& out, const PrStructuredFieldItem& item) {
    appendBareItem(out, item.value);
    appendParameters(out, item.parameters, item.parameterCount);
}

void appendMember(String& out, const PrStructuredFieldMember& member) {
    if (!member.innerList) {
        appendItem(out, member.item);
        return;
    }
    out.append("(");
    for (uint32_t i = 0; i < member.itemCount; ++i) {
        if (i != 0)
            out.append(" ");
        appendItem(out, member.items[i]);
    }
    out.append(")");
    appendParameters(out, member.parameters, member.parameterCount);
}

// Returns `text` parsed as `kind` and serialized, or "<failure>".
String parsed(PrStringView text, PrStructuredFieldKind kind = PrStructuredFieldKind_Item) {
    PrStructuredField* field = nullptr;
    if (prStructuredFieldCreate(text, kind, &field) != PrStatus_Ok)
        return "<failure>";
    String out;
    if (kind == PrStructuredFieldKind_Item) {
        appendItem(out, *prStructuredFieldItem(field));
    } else {
        uint32_t count = prStructuredFieldMemberCount(field);
        const PrStructuredFieldMember* members = prStructuredFieldMembers(field);
        for (uint32_t i = 0; i < count; ++i) {
            if (i != 0)
                out.append(", ");
            if (kind == PrStructuredFieldKind_Dictionary) {
                out.append(members[i].key);
                const PrStructuredFieldBareItem& value = members[i].item.value;
                if (!members[i].innerList && value.type == PrStructuredFieldBareItemType_Boolean && value.boolean) {
                    appendParameters(out, members[i].item.parameters, members[i].item.parameterCount);
                    continue;
                }
                out.append("=");
            }
            appendMember(out, members[i]);
        }
    }
    prStructuredFieldDestroy(field);
    return out;
}

String list(PrStringView text) {
    return parsed(text, PrStructuredFieldKind_List);
}

String dictionary(PrStringView text) {
    return parsed(text, PrStructuredFieldKind_Dictionary);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public header compiles as C") {
    CHECK(prTestStructuredFieldCApi() == 0);
}

TEST_CASE("an integer has at most 15 digits, and a sign") {
    CHECK(parsed("42") == "42");
    CHECK(parsed("-42") == "-42");
    CHECK(parsed("0042") == "42");
    CHECK(parsed("-0") == "0");
    CHECK(parsed("999999999999999") == "999999999999999");
    CHECK(parsed("-999999999999999") == "-999999999999999");
    CHECK(parsed("1000000000000000") == "<failure>");
    CHECK(parsed("-") == "<failure>");
    CHECK(parsed("- 1") == "<failure>");
    CHECK(parsed("1x") == "<failure>");
}

TEST_CASE("a decimal has at most 12 digits before its point and from 1 to 3 after") {
    CHECK(parsed("1.5") == "1.5");
    CHECK(parsed("-1.25") == "-1.25");
    CHECK(parsed("1.500") == "1.5");
    CHECK(parsed("123456789012.123") == "123456789012.123");
    CHECK(parsed("1234567890123.1") == "<failure>");
    CHECK(parsed("1.1234") == "<failure>");
    CHECK(parsed("1.") == "<failure>");
    CHECK(parsed("1.2.3") == "<failure>");
}

TEST_CASE("a string is printable ASCII, with only a quote and a backslash escaped") {
    CHECK(parsed("\"hello world\"") == "\"hello world\"");
    CHECK(parsed("\"\"") == "\"\"");
    CHECK(parsed("\"a \\\"b\\\" \\\\c\"") == "\"a \\\"b\\\" \\\\c\"");
    CHECK(parsed("\"a\\nb\"") == "<failure>");
    CHECK(parsed("\"a\tb\"") == "<failure>");
    CHECK(parsed("\"open") == "<failure>");
    CHECK(parsed("\"caf\xc3\xa9\"") == "<failure>");
}

TEST_CASE("a token starts with a letter or an asterisk, and may hold a colon and a slash") {
    CHECK(parsed("same-origin") == "same-origin");
    CHECK(parsed("*foo") == "*foo");
    CHECK(parsed("text/html") == "text/html");
    CHECK(parsed("a:b") == "a:b");
    CHECK(parsed("Foo") == "Foo");
    CHECK(parsed("_foo") == "<failure>");
    CHECK(parsed("foo bar") == "<failure>");
}

TEST_CASE("a byte sequence is base64 between colons, whose padding may be left out") {
    CHECK(parsed(":aGVsbG8=:") == ":aGVsbG8=:");
    CHECK(parsed(":aGVsbG8:") == ":aGVsbG8=:");
    CHECK(parsed("::") == "::");
    CHECK(parsed(":aGVs bG8=:") == "<failure>");
    CHECK(parsed(":aGVsbG8=") == "<failure>");
    CHECK(parsed(":a:") == "<failure>");
}

TEST_CASE("a boolean is ?1 or ?0") {
    CHECK(parsed("?1") == "?1");
    CHECK(parsed("?0") == "?0");
    CHECK(parsed("?2") == "<failure>");
    CHECK(parsed("?") == "<failure>");
}

TEST_CASE("a date is an integer of seconds after an at sign") {
    CHECK(parsed("@1659578233") == "@1659578233");
    CHECK(parsed("@-1") == "@-1");
    CHECK(parsed("@1.5") == "<failure>");
    CHECK(parsed("@") == "<failure>");
}

TEST_CASE("a display string is UTF-8, percent-encoded in lowercase hexadecimal") {
    PrStructuredField* field = nullptr;
    REQUIRE(prStructuredFieldCreate("%\"f%c3%bc%c3%bc\"", PrStructuredFieldKind_Item, &field) == PrStatus_Ok);
    CHECK(prStructuredFieldItem(field)->value.type == PrStructuredFieldBareItemType_DisplayString);
    CHECK(prStructuredFieldItem(field)->value.text == "f\xc3\xbc\xc3\xbc");
    prStructuredFieldDestroy(field);
    CHECK(parsed("%\"plain\"") == "%\"plain\"");
    CHECK(parsed("%\"f%C3%BC\"") == "<failure>");
    CHECK(parsed("%\"%c3\"") == "<failure>");
    CHECK(parsed("%\"%c\"") == "<failure>");
    CHECK(parsed("%plain") == "<failure>");
}

TEST_CASE("an item's parameters follow it, and a repeated key takes the last value in the first place") {
    CHECK(parsed("same-origin; report-to=\"endpoint\"") == "same-origin;report-to=\"endpoint\"");
    CHECK(parsed("1;a;b=?0") == "1;a;b=?0");
    CHECK(parsed("1;a=1;b=2;a=3") == "1;a=3;b=2");
    CHECK(parsed("1;A=1") == "<failure>");
    CHECK(parsed("1; a=1") == "1;a=1");
    CHECK(parsed("1 ;a=1") == "<failure>");
    CHECK(parsed("1;a=(1)") == "<failure>");

    PrStructuredField* field = nullptr;
    REQUIRE(prStructuredFieldCreate("t;report-to=\"x\";y", PrStructuredFieldKind_Item, &field) == PrStatus_Ok);
    const PrStructuredFieldItem* item = prStructuredFieldItem(field);
    const PrStructuredFieldParameter* reportTo =
        prStructuredFieldParameter(item->parameters, item->parameterCount, "report-to");
    REQUIRE(reportTo != nullptr);
    CHECK(reportTo->value.text == "x");
    CHECK(prStructuredFieldParameter(item->parameters, item->parameterCount, "z") == nullptr);
    prStructuredFieldDestroy(field);
}

TEST_CASE("an item field is one item, with spaces around it") {
    CHECK(parsed("  token  ") == "token");
    CHECK(parsed("a, b") == "<failure>");
    CHECK(parsed("") == "<failure>");
    CHECK(parsed("\ttoken") == "<failure>");
}

TEST_CASE("a list's members are items and inner lists, separated by commas") {
    CHECK(list("a, b,c") == "a, b, c");
    CHECK(list("") == "");
    CHECK(list("a,\tb") == "a, b");
    CHECK(list("(1 2);x, 3") == "(1 2);x, 3");
    CHECK(list("( 1  2 )") == "(1 2)");
    CHECK(list("()") == "()");
    CHECK(list("(a;p=1 b);q") == "(a;p=1 b);q");
    CHECK(list("a,") == "<failure>");
    CHECK(list(",a") == "<failure>");
    CHECK(list("a b") == "<failure>");
    CHECK(list("(1,2)") == "<failure>");
    CHECK(list("(1") == "<failure>");
}

TEST_CASE("a dictionary's members have keys, and a key without a value is true") {
    CHECK(dictionary("a=1, b=?1, c") == "a=1, b, c");
    CHECK(dictionary("a=(1 2), b;x=1") == "a=(1 2), b;x=1");
    CHECK(dictionary("a=1, b=2, a=3") == "a=3, b=2");
    CHECK(dictionary("a=?0") == "a=?0");
    CHECK(dictionary("A=1") == "<failure>");
    CHECK(dictionary("a=1,") == "<failure>");
    CHECK(dictionary("a=") == "<failure>");
}

TEST_CASE("a repeated key among many keys replaces the value at its first position") {
    String text;
    String expected;
    for (int i = 0; i < 20; ++i) {
        formatTo(text, "{}k{}={}", i == 0 ? "" : ", ", i, i);
        formatTo(expected, "{}k{}={}", i == 0 ? "" : ", ", i, i == 3 ? 99 : i == 17 ? 98 : i);
    }
    text.append(", k3=99, k17=98");
    CHECK(dictionary(text) == expected);
    String item("1");
    String parameters("1");
    for (int i = 0; i < 20; ++i) {
        formatTo(item, ";p{}={}", i, i);
        formatTo(parameters, ";p{}={}", i, i == 5 ? 7 : i);
    }
    item.append(";p5=7");
    CHECK(parsed(item) == parameters);
}

TEST_CASE("a field is ASCII") {
    CHECK(parsed("\"\xc3\xa9\"") == "<failure>");
    CHECK(list("a, \xc3\xa9") == "<failure>");
}

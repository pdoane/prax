#include "pr/mime.h"
#include "pr/string.h"

#include "tools/harness/test.h"

extern "C" int prTestMimeCApi(void);

namespace pr_impl {

namespace {

using namespace pr;

// Returns the value of the parameter `name` of the type that `text` parses as, or "<none>" if it has none.
String parameterOf(PrStringView text, PrStringView name) {
    PrMimeType* type = nullptr;
    PrStringView value{nullptr, 0};
    bool found = prMimeTypeCreate(text, &type) && prMimeTypeParameter(type, name, &value);
    String result = found ? String(value) : String("<none>");
    prMimeTypeDestroy(type);
    return result;
}

// Returns the serialized MIME type that `input` parses as, or "<failure>".
String parsed(PrStringView input) {
    PrMimeType* type = nullptr;
    if (!prMimeTypeCreate(input, &type))
        return "<failure>";
    String result = String::adopt(prMimeTypeSerialize(type));
    prMimeTypeDestroy(type);
    return result;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public header compiles as C") {
    CHECK(prTestMimeCApi() == 0);
}

TEST_CASE("the essence of a string is its text before a semicolon, in its case, without whitespace") {
    CHECK(prMimeTypeEssenceFromString("text/html") == "text/html");
    CHECK(prMimeTypeEssenceFromString(" Text/HTML ; charset=utf-8") == "Text/HTML");
    CHECK(prMimeTypeEssenceFromString("") == "");
}

TEST_CASE("a parsed type's essence is its lowercase type and subtype") {
    PrMimeType* type = nullptr;
    REQUIRE(prMimeTypeCreate(" Text/HTML ; Charset=UTF-8", &type));
    CHECK(prMimeTypeEssence(type) == "text/html");
    prMimeTypeDestroy(type);
    CHECK_FALSE(prMimeTypeCreate("text", &type));
    CHECK(type == nullptr);
}

TEST_CASE("setting a parameter replaces its value in place or appends it") {
    PrMimeType* type = nullptr;
    REQUIRE(prMimeTypeCreate("text/plain;a=1;charset=x;b=2", &type));
    prMimeTypeSetParameter(type, "CHARSET", "utf-8");
    CHECK(String::adopt(prMimeTypeSerialize(type)) == "text/plain;a=1;charset=utf-8;b=2");
    prMimeTypeSetParameter(type, "c", "a b");
    CHECK(String::adopt(prMimeTypeSerialize(type)) == "text/plain;a=1;charset=utf-8;b=2;c=\"a b\"");
    PrStringView value{nullptr, 0};
    CHECK(prMimeTypeParameter(type, "C", &value));
    CHECK(value == "a b");
    for (int i = 0; i < 100; ++i)
        prMimeTypeSetParameter(type, "charset", i % 2 == 0 ? "a" : "b");
    CHECK(String::adopt(prMimeTypeSerialize(type)) == "text/plain;a=1;charset=b;b=2;c=\"a b\"");
    prMimeTypeDestroy(type);
}

TEST_CASE("a parameter is the first of its name, unquoted, and only in a type that parses") {
    CHECK(parameterOf("text/html; charset=utf-8", "charset") == "utf-8");
    CHECK(parameterOf("text/html;CHARSET=\"utf-8\"", "charset") == "utf-8");
    CHECK(parameterOf("text/markdown; variant=\"GF\\M\"", "variant") == "GFM");
    // The first of a name wins, and an empty unquoted value is no value.
    CHECK(parameterOf("text/plain; charset=; charset=a; charset=b", "charset") == "a");
    CHECK(parameterOf("text/plain; charset", "charset") == "<none>");
    CHECK(parameterOf("text/plain; other=x", "charset") == "<none>");
    // A type without a subtype, or whose type is not a token, does not parse.
    CHECK(parameterOf("text; charset=utf-8", "charset") == "<none>");
    CHECK(parameterOf("te xt/plain; charset=utf-8", "charset") == "<none>");
}

TEST_CASE("an essence matches the JavaScript MIME types, and a type is XML by its essence or a +xml suffix") {
    CHECK(prMimeTypeIsJavaScript("text/javascript"));
    CHECK(prMimeTypeIsJavaScript("Application/X-JavaScript"));
    CHECK(!prMimeTypeIsJavaScript("text/javascript; charset=utf-8"));
    CHECK(!prMimeTypeIsJavaScript("module"));
    CHECK(prMimeTypeIsXml("application/xml"));
    CHECK(prMimeTypeIsXml("Text/XML; charset=utf-8"));
    CHECK(prMimeTypeIsXml("image/svg+xml"));
    CHECK(!prMimeTypeIsXml("text/html"));
}

TEST_CASE("a MIME type parses to its lowercase type, its first parameter of each name, and its values quoted as needed") {
    CHECK(parsed(" Text/HTML ; Charset=UTF-8 ") == "text/html;charset=UTF-8");
    CHECK(parsed("text/html;charset=gbk;charset=utf-8") == "text/html;charset=gbk");
    CHECK(parsed("text/html;CHARSET=gbk;charset=utf-8") == "text/html;charset=gbk");
    CHECK(parsed("text/html;x=\"a b\";y=\"tok\"") == "text/html;x=\"a b\";y=tok");
    CHECK(parsed("text/html;x=\"a\\\\\\\"b\"") == "text/html;x=\"a\\\\\\\"b\"");
    // An unterminated quoted value runs to the end, and what follows a closing quote up to a semicolon is dropped.
    CHECK(parsed("text/html;x=\", text/plain") == "text/html;x=\", text/plain\"");
    CHECK(parsed("text/html;x=\"a\"junk;y=b") == "text/html;x=a;y=b");
    // Parameters without a value, or whose name is not a token, are dropped.
    CHECK(parsed("text/html;x;y=;z=1;=2;a b=3") == "text/html;z=1");
    CHECK(parsed("text/html;x=\"\"") == "text/html;x=\"\"");
    CHECK(parsed("text/html;x=\x01") == "text/html");
    CHECK(parsed("text/html;x=caf\xc3\xa9") == "text/html;x=\"caf\xc3\xa9\"");
    // An unquoted value loses only its trailing whitespace.
    CHECK(parsed("text/html;charset= gbk") == "text/html;charset=\" gbk\"");
    CHECK(parsed("text/html;charset=gbk \t;x=1") == "text/html;charset=gbk;x=1");
    // A type and a subtype are tokens, and both are needed.
    CHECK(parsed("text") == "<failure>");
    CHECK(parsed("text/") == "<failure>");
    CHECK(parsed("/html") == "<failure>");
    CHECK(parsed("te xt/html") == "<failure>");
    CHECK(parsed("text/ht ml") == "<failure>");
    CHECK(parsed("text/ html") == "<failure>");
    CHECK(parsed("text/html ;x=1") == "text/html;x=1");
    CHECK(parsed("") == "<failure>");
}

TEST_CASE("a MIME type's charset parameter names its charset, where the type parses and the label is one") {
    CHECK(prMimeTypeCharsetFromString("text/html; charset=Shift_JIS") == PrCharset_ShiftJis);
    CHECK(prMimeTypeCharsetFromString("text/css;charset=\"utf-8\"; charset=latin1") == PrCharset_Utf8);
    CHECK(prMimeTypeCharsetFromString("text/plain; charset=nonsense") == PrCharset_None);
    CHECK(prMimeTypeCharsetFromString("text/plain") == PrCharset_None);
    CHECK(prMimeTypeCharsetFromString("text; charset=utf-8") == PrCharset_None);
}

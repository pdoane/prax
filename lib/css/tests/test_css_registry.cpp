#include "pr/string.h"
#include "pr/string_ops.h"

#include "css/src/css_parser.h"
#include "css/src/css_registry.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// A registry and the parser that reads its registrations.
struct Registry {
    CssParser parser;
    CssRegistry registry = {};

    Registry() { cssParserInit(&parser); }

    ~Registry() {
        cssRegistryReset(&registry);
        cssParserReset(&parser);
    }

    bool add(PrStringView name, PrStringView syntax, PrStringView initial, bool inherits = true) {
        return cssRegistryAdd(&registry, &parser, name, syntax, initial, inherits);
    }

    const CssRegistration* find(PrStringView name) { return cssRegistryFind(&registry, name, cssCustomHash(name)); }

    // The initial value that `syntax` computes `initial` to.
    String initial(PrStringView syntax, PrStringView initial) {
        if (!add("--p", syntax, initial))
            return "<invalid>";
        PrTextBuffer out{};
        CssStyleContext context{};
        bool found = cssRegistrationInitial(&parser, find("--p"), context, &out);
        String text(found ? prTextBufferView(&out) : PrStringView{"<none>"});
        prTextBufferReset(&out);
        return text;
    }

    // What `value` computes to for a registration of `syntax`, in a font of 10px with a line height of 20px under a
    // root of 16px and 32px.
    String compute(PrStringView syntax, PrStringView value, CssFontUnits deferred = 0, CssFontUnits* units = nullptr) {
        if (!add("--c", syntax, syntax == "*" ? PrStringView{} : firstInitial(syntax)))
            return "<bad syntax>";
        CssStyleContext context{};
        context.font = cssFontBases(10, 20);
        context.root = cssFontBases(16, 32);
        context.viewport.width = 1000;
        context.viewport.height = 500;
        PrTextBuffer out{};
        CssFontUnits read = 0;
        CssRegisteredValue result =
            cssRegistrationCompute(&parser, find("--c"), value, PrStringView{}, context, deferred, &read, &out);
        if (units != nullptr)
            *units = read;
        String text;
        if (result == CssRegisteredValue_Invalid)
            text = "<invalid>";
        else if (result == CssRegisteredValue_Deferred)
            text = "<deferred>";
        if (result != CssRegisteredValue_Invalid)
            text.append(prTextBufferView(&out));
        prTextBufferReset(&out);
        return text;
    }

    // Writes what `make` makes of the computed values `a` and `b` of a registration of `syntax`, or "<discrete>" if
    // they do not interpolate.
    template <typename Make>
    String combine(PrStringView syntax, PrStringView a, PrStringView b, Make make) {
        if (!add("--m", syntax, firstInitial(syntax)))
            return "<bad syntax>";
        const CssRegistration* registration = find("--m");
        CssSyntaxValue x{};
        CssSyntaxValue y{};
        CssSyntaxValue made{};
        bool combined = cssRegisteredParse(&parser, registration, a, &x) &&
            cssRegisteredParse(&parser, registration, b, &y) && make(x, y, CssInterpolationContext{}, &made);
        PrTextBuffer out{};
        if (combined)
            cssRegisteredWrite(made, &out);
        String text(combined ? prTextBufferView(&out) : PrStringView{"<discrete>"});
        prTextBufferReset(&out);
        cssSyntaxValueReset(&x);
        cssSyntaxValueReset(&y);
        cssSyntaxValueReset(&made);
        return text;
    }

    // `a` at `progress` of the way to `b`.
    String interpolate(PrStringView syntax, PrStringView a, PrStringView b, double progress) {
        return combine(syntax, a, b, [&](auto& x, auto& y, const auto& context, CssSyntaxValue* out) {
            return cssRegisteredInterpolate(x, y, progress, context, out);
        });
    }

    // `b` added to `a`.
    String sum(PrStringView syntax, PrStringView a, PrStringView b) {
        return combine(syntax, a, b, [&](auto& x, auto& y, const auto& context, CssSyntaxValue* out) {
            return cssRegisteredComposite(x, y, PrCssComposite_Add, context, out);
        });
    }

    // `b` accumulated onto `a` `times` times.
    String accumulate(PrStringView syntax, PrStringView a, PrStringView b, uint64_t times) {
        return combine(syntax, a, b, [&](auto& x, auto& y, const auto& context, CssSyntaxValue* out) {
            return cssRegisteredAccumulate(x, y, times, context, out);
        });
    }

    // An initial value that the first component of `syntax` accepts.
    static PrStringView firstInitial(PrStringView syntax) {
        if (prStringStartsWith(syntax, "<color>"))
            return "red";
        if (prStringStartsWith(syntax, "<length-percentage>") || prStringStartsWith(syntax, "<length>"))
            return "0px";
        if (prStringStartsWith(syntax, "<angle>"))
            return "0deg";
        if (prStringStartsWith(syntax, "<time>"))
            return "0s";
        if (prStringStartsWith(syntax, "<resolution>"))
            return "1dppx";
        if (prStringStartsWith(syntax, "<string>"))
            return "''";
        if (prStringStartsWith(syntax, "<url>"))
            return "url(a)";
        if (prStringStartsWith(syntax, "<transform-function>") || prStringStartsWith(syntax, "<transform-list>"))
            return "scale(1)";
        if (prStringStartsWith(syntax, "<custom-ident>"))
            return "a";
        if (prStringStartsWith(syntax, "<image>"))
            return "url(a)";
        return "0";
    }
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a registration needs a syntax string and, but for the universal syntax, a computationally independent "
        "initial value that the syntax accepts") {
    Registry r;
    CHECK(r.add("--a", "<length>", "10px"));
    CHECK(r.add("--b", "*", PrStringView{}));
    CHECK(r.add("--c", "*", ""));
    CHECK(r.add("--d", "foo | <color>#", "foo"));
    CHECK_FALSE(r.add("--e", "<length>", PrStringView{}));
    CHECK_FALSE(r.add("--f", "<length>", "10%"));
    CHECK_FALSE(r.add("--g", "<length>", "3em"));
    CHECK_FALSE(r.add("--h", "<length>", "var(--x)"));
    CHECK_FALSE(r.add("--i", "<number>", "random(1, 2)"));
    CHECK_FALSE(r.add("--j", "notasyntax |", "a"));
    CHECK_FALSE(r.add("--k", "<color>", "inherit"));
    CHECK(r.find("--a") != nullptr);
    CHECK(r.find("--e") == nullptr);
}

TEST_CASE("a later registration of a name replaces the earlier") {
    Registry r;
    CHECK(r.add("--a", "<length>", "1px", false));
    CHECK(r.add("--b", "<length>", "2px", true));
    CHECK(r.add("--c", "<length>", "3px", false));
    CHECK(r.add("--a", "<number>", "4", true));
    CHECK(r.registry.registrations.count == 3);
    REQUIRE(r.find("--a") != nullptr);
    CHECK(prRawStringView(&r.find("--a")->initial) == "4");
    CHECK(r.find("--a")->inherits);

    // A registry copies another's over its own.
    Registry over;
    CHECK(over.add("--c", "<color>", "blue", true));
    cssRegistryAddAll(&over.registry, &r.registry);
    CHECK(over.registry.registrations.count == 3);
    REQUIRE(over.find("--c") != nullptr);
    CHECK(prRawStringView(&over.find("--c")->initial) == "3px");
}

TEST_CASE("an initial value computes by its syntax, once, unless it is relative to the viewport") {
    Registry r;
    CHECK(r.initial("<length>", "1in") == "96px");
    CHECK(r.initial("<length-percentage>", "calc(10% + 1in)") == "calc(10% + 96px)");
    CHECK(r.initial("<angle>", "1turn") == "360deg");
    CHECK(r.initial("<time>", "1000ms") == "1s");
    CHECK(r.initial("<resolution>", "96dpi") == "1dppx");
    CHECK(r.initial("<number>", "calc(1 + 2)") == "3");
    CHECK(r.initial("<integer>", "calc(2.5)") == "3");
    CHECK(r.initial("<percentage>", "calc(10% * 2)") == "20%");
    CHECK(r.initial("<color>", "pink") == "rgb(255, 192, 203)");
    CHECK(r.initial("<color>", "currentcolor") == "currentcolor");
    CHECK(r.initial("<color>", "color-mix(in srgb, black, white)") == "color(srgb 0.5 0.5 0.5)");
    CHECK(r.initial("<color>", "color(from lime srgb g g g)") == "color(srgb 1 1 1)");
    CHECK(r.initial("<string>", "'foo bar'") == "\"foo bar\"");
    CHECK(r.initial("<custom-ident>", "Foo") == "Foo");
    CHECK(r.initial("<transform-function>", "translateX(1in)") == "translateX(96px)");
    CHECK(r.initial("<transform-list>", "scale(calc(2 + 1)) rotate(calc(1turn))") == "scale(3) rotate(360deg)");
    CHECK(r.initial("<length>+", "1in 2px") == "96px 2px");
    CHECK(r.initial("<length>#", "1in,2px") == "96px, 2px");
    CHECK(r.initial("<string>+ | <string>#", "'a', 'b'") == "\"a\", \"b\"");
    CHECK(r.initial("*", " foo(){} ") == "foo(){}");
    CHECK(r.initial("*", PrStringView{}) == "<none>");

    REQUIRE(r.add("--v", "<length>", "10vw"));
    CHECK(r.find("--v")->initialReadsViewport);
    CssStyleContext context{};
    context.viewport.width = 200;
    PrTextBuffer out{};
    CHECK(cssRegistrationInitial(&r.parser, r.find("--v"), context, &out));
    CHECK(prTextBufferView(&out) == "20px");
    prTextBufferReset(&out);
}

TEST_CASE("registered values interpolate and combine item by item as their syntax's types do, or not at all") {
    Registry r;
    CHECK(r.interpolate("<length>", "10px", "30px", 0.25) == "15px");
    CHECK(r.interpolate("<length-percentage>", "10px", "50%", 0.5) == "calc(25% + 5px)");
    CHECK(r.interpolate("<integer>", "1", "2", 0.5) == "2");
    CHECK(r.interpolate("<color>", "rgb(0, 0, 0)", "rgb(100, 100, 100)", 0.5) == "rgb(50, 50, 50)");
    CHECK(r.interpolate("<length>#", "0px, 10px", "10px, 30px", 0.5) == "5px, 20px");
    CHECK(r.interpolate("<length>+", "0px 10px", "10px 30px", 0.5) == "5px 20px");
    CHECK(r.interpolate("<transform-function>", "rotate(0deg)", "rotate(90deg)", 0.5) == "rotate(45deg)");
    // Lists of different lengths, values of different components and types that do not interpolate are discrete.
    CHECK(r.interpolate("<length>#", "0px", "10px, 30px", 0.5) == "<discrete>");
    CHECK(r.interpolate("<length> | <color>", "0px", "red", 0.5) == "<discrete>");
    CHECK(r.interpolate("<custom-ident>", "a", "b", 0.5) == "<discrete>");
    CHECK(r.interpolate("*", "1px", "2px", 0.5) == "<discrete>");

    CHECK(r.sum("<length>", "10px", "5px") == "15px");
    CHECK(r.sum("<length>#", "10px, 1px", "5px, 2px") == "15px, 3px");
    // A transform function that adds accumulates, and stays one function.
    CHECK(r.sum("<transform-function>", "rotate(10deg)", "rotate(20deg)") == "rotate(30deg)");
    CHECK(r.sum("<transform-list>", "rotate(10deg)", "scale(2)") == "rotate(10deg) scale(2)");
    CHECK(r.accumulate("<length>", "10px", "5px", 3) == "25px");
    CHECK(r.accumulate("<number>", "1", "0.5", 4) == "3");
    // A resolution is never negative, so what overshoots below zero stops there, and parses back as a resolution.
    CHECK(r.interpolate("<resolution>", "1dppx", "2dppx", -2) == "0dppx");
    CHECK(r.interpolate("<resolution>", "1dppx", "2dppx", 0.5) == "1.5dppx");
}

TEST_CASE("a registered value computes in its element's fonts, or waits for them") {
    Registry r;
    CHECK(r.compute("<length>", "2em") == "20px");
    CHECK(r.compute("<length>", "2lh") == "40px");
    CHECK(r.compute("<length>", "2rem") == "32px");
    CHECK(r.compute("<length>", "10vh") == "50px");
    CHECK(r.compute("<length>", "red") == "<invalid>");
    CHECK(r.compute("<length>", "inherit") == "<invalid>");
    CHECK(r.compute("<color> | <length>", "2em") == "20px");
    CHECK(r.compute("*", " 2em ") == "2em");

    CssFontUnits units = 0;
    CHECK(r.compute("<length>", "calc(2em + 1rem)", CssFontUnit_Element, &units) == "<deferred>calc(2em + 1rem)");
    CHECK(units == (CssFontUnit_Element | CssFontUnit_Root));
    CHECK(r.compute("<length>", "1rem", CssFontUnit_Element, &units) == "16px");
    CHECK(units == CssFontUnit_Root);
    CHECK(r.compute("<length>", "1lh", CssFontUnit_LineHeight, &units) == "<deferred>1lh");
    CHECK(units == CssFontUnit_LineHeight);
    CHECK(r.compute("*", "1em", CssFontUnit_Element, &units) == "1em");
    CHECK(units == 0);
}


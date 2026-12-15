#include "html/src/html_image.h"

#include "pr/ascii.h"
#include "pr/integer.h"
#include "pr/string_ops.h"

namespace pr_impl {
namespace {

// Returns a length of an SVG image's root in pixels, if the length is a number, bare or in px. Otherwise returns zero,
// since a percentage or a relative length resolves against the image's context.
uint32_t svgLength(PrStringView value) {
    value = prStringTrim(value);
    uint64_t whole = 0;
    size_t at = prU64ParsePrefix(value.data, value.size, &whole, 10);
    if (at == 0)
        return 0;
    if (at < value.size && value.data[at] == '.') {
        ++at;
        while (at < value.size && prAsciiIsDigit(value.data[at]))
            ++at;
    }
    PrStringView unit = prStringFrom(value, at);
    return unit.size == 0 || unit == "px" ? uint32_t(whole < UINT32_MAX ? whole : UINT32_MAX) : 0;
}

// Returns the offset in `text` just past the markup that begins at `at`, a comment, a processing instruction or a
// document type declaration of an XML prolog, or text.size if it does not end. A declaration's internal subset, in
// brackets, and its quoted literals may hold a '>' that does not end it.
size_t svgPrologEnd(PrStringView text, size_t at) {
    PrStringView rest = prStringFrom(text, at);
    if (prStringStartsWith(rest, "<!--")) {
        size_t end = prStringFind(prStringFrom(rest, 4), "-->");
        return end == rest.size - 4 ? text.size : at + 4 + end + 3;
    }
    if (prStringStartsWith(rest, "<?")) {
        size_t end = prStringFind(prStringFrom(rest, 2), "?>");
        return end == rest.size - 2 ? text.size : at + 2 + end + 2;
    }
    bool subset = false;
    char quote = 0;
    for (size_t i = 2; i < rest.size; ++i) {
        char c = rest.data[i];
        if (quote != 0) {
            if (c == quote)
                quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '[') {
            subset = true;
        } else if (c == ']') {
            subset = false;
        } else if (c == '>' && !subset) {
            return at + i + 1;
        }
    }
    return text.size;
}

// Reads the size of an SVG image from the width and height attributes of its root element, which follows the XML
// prolog: white space, comments, processing instructions and a document type declaration.
bool svgSize(PrStringView text, uint32_t* width, uint32_t* height) {
    size_t root = 0;
    for (;;) {
        while (root < text.size && prAsciiIsSpace(text.data[root]))
            ++root;
        if (root == text.size || text.data[root] != '<')
            return false;
        PrStringView rest = prStringFrom(text, root);
        if (!prStringStartsWith(rest, "<?") && !prStringStartsWith(rest, "<!"))
            break;
        root = svgPrologEnd(text, root);
    }
    PrStringView rest = prStringFrom(text, root);
    if (!prStringStartsWith(rest, "<svg") || rest.size == 4 || !(prAsciiIsSpace(rest.data[4]) || rest.data[4] == '>'))
        return false;
    *width = 0;
    *height = 0;
    size_t at = 4;
    while (at < rest.size && rest.data[at] != '>') {
        if (prAsciiIsSpace(rest.data[at]) || rest.data[at] == '/') {
            ++at;
            continue;
        }
        size_t name = at;
        while (at < rest.size && rest.data[at] != '=' && rest.data[at] != '>' && !prAsciiIsSpace(rest.data[at]))
            ++at;
        PrStringView attribute = prStringSlice(rest, name, at - name);
        while (at < rest.size && prAsciiIsSpace(rest.data[at]))
            ++at;
        if (at == rest.size || rest.data[at] != '=')
            continue;
        ++at;
        while (at < rest.size && prAsciiIsSpace(rest.data[at]))
            ++at;
        if (at == rest.size || (rest.data[at] != '"' && rest.data[at] != '\''))
            return true;
        char quote = rest.data[at++];
        size_t value = at;
        while (at < rest.size && rest.data[at] != quote)
            ++at;
        PrStringView content = prStringSlice(rest, value, at - value);
        ++at;
        if (attribute == "width")
            *width = svgLength(content);
        else if (attribute == "height")
            *height = svgLength(content);
    }
    return true;
}

} // namespace

bool htmlSvgImageSize(PrStringView bytes, uint32_t* width, uint32_t* height) {
    *width = 0;
    *height = 0;
    return svgSize(bytes, width, height);
}

bool htmlImageIsSvg(PrStringView bytes) {
    uint32_t width = 0;
    uint32_t height = 0;
    return svgSize(bytes, &width, &height);
}

} // namespace pr_impl

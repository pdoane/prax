#include "pr/array.h"
#include "pr/markdown.h"
#include "pr/markdown_html.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"

#include "tools/harness/test.h"

extern "C" int prTestMarkdownCApi(void);

namespace pr_impl {

namespace {

String blocksHtml(const PrMarkdown* document, uint32_t first, uint32_t count) {
    PrRawString out = prRawStringEmpty();
    prMarkdownAppendHtml(document, first, count, &out);
    return String::adopt(out);
}

// Returns the HTML of the whole document: its blocks', then its footnotes'.
String documentHtml(const PrMarkdown* document) {
    String html = blocksHtml(document, 0, prMarkdownBlockCount(document));
    PrRawString footnotes = prRawStringEmpty();
    prMarkdownAppendFootnotesHtml(document, &footnotes);
    html.append(prRawStringView(&footnotes));
    prRawStringReset(&footnotes);
    return html;
}

// GFM's extensions, whose HTML is the specifications'.
const PrMarkdownOptions* gfm() {
    static PrMarkdownOptions options = [] {
        PrMarkdownOptions gfmOptions = prMarkdownOptionsDefault();
        gfmOptions.extensions = PrMarkdownExtensionFlag_Gfm;
        return gfmOptions;
    }();
    return &options;
}

// Returns the HTML of `source` parsed whole with `options`, or with GFM's.
String html(PrStringView source, const PrMarkdownOptions* options = nullptr) {
    PrMarkdown* document = prMarkdownCreate(options != nullptr ? options : gfm());
    prMarkdownParse(document, source);
    String out = documentHtml(document);
    prMarkdownDestroy(document);
    return out;
}

// A client that keeps the HTML of each block and applies the document's changes to it.
struct Client {
    Array<String> blocks;
    Array<PrMarkdownChange> changes;

    void update(PrMarkdown* document) {
        changes.clear();
        PrMarkdownChange taken[2];
        uint32_t count = 0;
        while ((count = prMarkdownTakeChanges(document, taken, 2)) != 0) {
            for (uint32_t i = 0; i < count; ++i) {
                const PrMarkdownChange& change = taken[i];
                changes.push(change);
                blocks.erase(change.first, change.removedCount);
                for (uint32_t b = 0; b < change.insertedCount; ++b)
                    blocks.insert(change.first + b, blocksHtml(document, change.first + b, 1));
            }
        }
    }

    String joined() const {
        String out;
        for (const String& block : blocks)
            out.append(block);
        return out;
    }
};

bool hasChange(const Client& client, uint32_t first, uint32_t removed, uint32_t inserted) {
    for (const PrMarkdownChange& change : client.changes) {
        if (change.first == first && change.removedCount == removed && change.insertedCount == inserted)
            return true;
    }
    return false;
}

// Every extension, with raw HTML passed through.
PrMarkdownOptions everything() {
    PrMarkdownOptions options = prMarkdownOptionsDefault();
    options.extensions = PrMarkdownExtensionFlag_GitHub | PrMarkdownExtensionFlag_SmartPunctuation |
        PrMarkdownExtensionFlag_Highlight | PrMarkdownExtensionFlag_Scripts | PrMarkdownExtensionFlag_FrontMatter;
    return options;
}

// Returns true if parsing `source` a byte at a time gives the HTML of parsing it whole, both as a client's blocks and
// at the end.
bool streams(PrStringView source, const PrMarkdownOptions& options) {
    PrMarkdown* document = prMarkdownCreate(&options);
    Client client;
    for (size_t i = 0; i < source.size; ++i) {
        prMarkdownAppend(document, prStringSlice(source, i, 1));
        client.update(document);
    }
    prMarkdownEnd(document);
    client.update(document);
    PrRawString footnotes = prRawStringEmpty();
    prMarkdownAppendFootnotesHtml(document, &footnotes);
    String streamed = client.joined();
    streamed.append(prRawStringView(&footnotes));
    prRawStringReset(&footnotes);
    bool same = streamed == html(source, &options) && documentHtml(document) == streamed;
    prMarkdownDestroy(document);
    return same;
}

// The title of `source` parsed whole with `options`, or "(none)" if it has none.
String titleOf(PrStringView source, const PrMarkdownOptions& options) {
    PrMarkdown* document = prMarkdownCreate(&options);
    prMarkdownParse(document, source);
    PrRawString title = prRawStringEmpty();
    bool has = prMarkdownAppendTitle(document, &title);
    String out = has ? String(prRawStringView(&title)) : String("(none)");
    prRawStringReset(&title);
    prMarkdownDestroy(document);
    return out;
}

// The language of `source` parsed whole with `options`, or "(none)" if it declares none.
String languageOf(PrStringView source, const PrMarkdownOptions& options) {
    PrMarkdown* document = prMarkdownCreate(&options);
    prMarkdownParse(document, source);
    PrStringView language = prMarkdownLanguage(document);
    String out = language.data != nullptr ? String(language) : String("(none)");
    prMarkdownDestroy(document);
    return out;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public headers compile as C") {
    CHECK(prTestMarkdownCApi() == 0);
}

TEST_CASE("blocks and inlines write the HTML of the specification") {
    CHECK(html("# Title\n\nSome *emphasis* and **strong**.\n") ==
        "<h1>Title</h1>\n<p>Some <em>emphasis</em> and <strong>strong</strong>.</p>\n");
    CHECK(html("- a\n- b\n") == "<ul>\n<li>a</li>\n<li>b</li>\n</ul>\n");
    CHECK(html("[x]\n\n[x]: /u \"t\"\n") == "<p><a href=\"/u\" title=\"t\">x</a></p>\n");
}

TEST_CASE("a table that ends an item leaves its list tight") {
    CHECK(html("- a\n- b\n  | x |\n  | - |\n  | 1 |\n- c\n") ==
        "<ul>\n<li>a</li>\n<li>b\n<table>\n<thead>\n<tr>\n<th>x</th>\n</tr>\n</thead>\n<tbody>\n<tr>\n<td>1</td>\n"
        "</tr>\n</tbody>\n</table>\n</li>\n<li>c</li>\n</ul>\n");
    CHECK(html("- | x |\n  | - |\n- c\n") ==
        "<ul>\n<li>\n<table>\n<thead>\n<tr>\n<th>x</th>\n</tr>\n</thead>\n</table>\n</li>\n<li>c</li>\n</ul>\n");
}

TEST_CASE("blocks before the first open block are final, and later lines do not change them") {
    PrMarkdown* document = prMarkdownCreate(gfm());
    prMarkdownAppend(document, "# One\n\npara");
    CHECK(prMarkdownBlockCount(document) == 2);
    CHECK(prMarkdownFinalCount(document) == 1);

    // The paragraph is open until a line closes it, and a setext underline makes it a heading.
    prMarkdownAppend(document, "graph\n");
    CHECK(prMarkdownFinalCount(document) == 1);
    prMarkdownAppend(document, "===\n");
    CHECK(blocksHtml(document, 1, 1) == "<h1>paragraph</h1>\n");
    // The heading is final once a line after it closes it.
    CHECK(prMarkdownFinalCount(document) == 1);
    prMarkdownAppend(document, "\n- a\n");
    CHECK(prMarkdownFinalCount(document) == 2);
    CHECK(!prMarkdownIsEnded(document));
    prMarkdownEnd(document);
    CHECK(prMarkdownIsEnded(document));
    CHECK(prMarkdownFinalCount(document) == 3);
    prMarkdownDestroy(document);
}

TEST_CASE("a line that is not complete closes no block") {
    PrMarkdown* document = prMarkdownCreate(gfm());
    // "#" could become "#x", which continues the paragraph, so the paragraph stays open.
    prMarkdownAppend(document, "para\n#");
    CHECK(prMarkdownFinalCount(document) == 0);
    prMarkdownAppend(document, "x\n");
    CHECK(prMarkdownBlockCount(document) == 1);
    CHECK(blocksHtml(document, 0, 1) == "<p>para\n#x</p>\n");
    prMarkdownDestroy(document);
}

TEST_CASE("a CR at the end of a piece may be the first half of a CRLF") {
    PrMarkdown* document = prMarkdownCreate(gfm());
    prMarkdownAppend(document, "a\r");
    prMarkdownAppend(document, "\nb\r\n\r\n");
    prMarkdownEnd(document);
    CHECK(documentHtml(document) == "<p>a\nb</p>\n");
    prMarkdownDestroy(document);
}

TEST_CASE("changes replay onto a client's blocks, and final blocks are kept") {
    const char* source = "# Title\n\nFirst *para*.\n\n- one\n- two\n\n  three\n\n> quote\n\n```c\ncode\n```\n";
    PrMarkdown* document = prMarkdownCreate(gfm());
    Client client;
    PrStringView text = source;
    for (size_t i = 0; i < text.size; i += 3) {
        size_t size = text.size - i < 3 ? text.size - i : 3;
        uint32_t final = prMarkdownFinalCount(document);
        prMarkdownAppend(document, prStringSlice(text, i, size));
        client.update(document);
        // Only the blocks that were tentative are replaced.
        for (const PrMarkdownChange& change : client.changes)
            CHECK(change.first >= final);
    }
    prMarkdownEnd(document);
    client.update(document);
    CHECK(client.joined() == html(source));
    prMarkdownDestroy(document);
}

TEST_CASE("a list that becomes loose is rebuilt whole while it is open") {
    PrMarkdown* document = prMarkdownCreate(gfm());
    Client client;
    prMarkdownAppend(document, "- a\n- b\n");
    client.update(document);
    CHECK(client.joined() == "<ul>\n<li>a</li>\n<li>b</li>\n</ul>\n");
    prMarkdownAppend(document, "\n- c\n");
    client.update(document);
    CHECK(client.joined() == "<ul>\n<li>\n<p>a</p>\n</li>\n<li>\n<p>b</p>\n</li>\n<li>\n<p>c</p>\n</li>\n</ul>\n");
    prMarkdownDestroy(document);
}

TEST_CASE("a late definition resolves the references of final blocks, which are reported one by one") {
    PrMarkdown* document = prMarkdownCreate(gfm());
    Client client;
    prMarkdownAppend(document, "see [x]\n\nmiddle\n\nand [x]\n\n");
    client.update(document);
    CHECK(prMarkdownFinalCount(document) == 3);
    CHECK(client.joined() == "<p>see [x]</p>\n<p>middle</p>\n<p>and [x]</p>\n");

    prMarkdownAppend(document, "[x]: /u\n");
    client.update(document);
    CHECK(hasChange(client, 0, 1, 1));
    CHECK(hasChange(client, 2, 1, 1));
    CHECK(!hasChange(client, 1, 1, 1));
    CHECK(client.joined() == "<p>see <a href=\"/u\">x</a></p>\n<p>middle</p>\n<p>and <a href=\"/u\">x</a></p>\n");

    // A tentative definition that turns out not to be one, here the header row of a table, gives the references back.
    prMarkdownClear(document);
    client.blocks.clear();
    prMarkdownAppend(document, "[y]\n\n[y]: /v\n");
    client.update(document);
    CHECK(client.joined() == "<p><a href=\"/v\">y</a></p>\n");
    prMarkdownAppend(document, "|-|\n");
    client.update(document);
    CHECK(client.joined() == "<p>[y]</p>\n<table>\n<thead>\n<tr>\n<th>[y]: /v</th>\n</tr>\n</thead>\n</table>\n");
    prMarkdownDestroy(document);
}

TEST_CASE("a client that waits for final blocks sees each block once") {
    const char* source = "Para one\nstill one.\n\n## Two\n\n- a\n- b\n\n***\n";
    PrMarkdown* document = prMarkdownCreate(gfm());
    String written;
    uint32_t walked = 0;
    for (const char* c = source; *c != '\0'; ++c) {
        prMarkdownAppend(document, PrStringView{c, 1});
        uint32_t final = prMarkdownFinalCount(document);
        written.append(blocksHtml(document, walked, final - walked));
        walked = final;
    }
    prMarkdownEnd(document);
    written.append(blocksHtml(document, walked, prMarkdownFinalCount(document) - walked));
    CHECK(written == html(source));
    prMarkdownDestroy(document);
}

TEST_CASE("footnotes are numbered by their first reference, and their section reports its changes") {
    PrMarkdownOptions options = prMarkdownOptionsDefault();
    options.extensions |= PrMarkdownExtensionFlag_Footnotes;
    PrMarkdown* document = prMarkdownCreate(&options);
    prMarkdownAppend(document, "a[^b] c[^a] d[^b] e[^none]\n\n[^a]: A\n");
    CHECK(prMarkdownTakeFootnotesChanged(document));
    CHECK(!prMarkdownTakeFootnotesChanged(document));
    prMarkdownAppend(document, "\n[^b]: B\n");
    CHECK(prMarkdownTakeFootnotesChanged(document));
    prMarkdownEnd(document);
    String out = documentHtml(document);
    CHECK(prStringContains(out, "href=\"#fn-b\" id=\"fnref-b\" data-footnote-ref>1</a>"));
    CHECK(prStringContains(out, "href=\"#fn-a\" id=\"fnref-a\" data-footnote-ref>2</a>"));
    CHECK(prStringContains(out, "id=\"fnref-b-2\" data-footnote-ref>1</a>"));
    CHECK(prStringContains(out, "e[^none]"));
    CHECK(prStringFind(out, "<li id=\"fn-b\">") < prStringFind(out, "<li id=\"fn-a\">"));
    prMarkdownDestroy(document);
}

TEST_CASE("raw HTML passes, is filtered or is escaped, as the options say") {
    PrMarkdownOptions options = prMarkdownOptionsDefault();
    const char* source = "<div>\n<script>x</script>\n</div>\n\n*a* <b>b</b>\n";
    CHECK(html(source, &options) == "<div>\n<script>x</script>\n</div>\n<p><em>a</em> <b>b</b></p>\n");
    options.rawHtml = PrMarkdownRawHtml_Filter;
    CHECK(html(source, &options) == "<div>\n&lt;script>x&lt;/script>\n</div>\n<p><em>a</em> <b>b</b></p>\n");
    options.rawHtml = PrMarkdownRawHtml_Escape;
    CHECK(html(source, &options) ==
        "<p>&lt;div&gt;\n&lt;script&gt;x&lt;/script&gt;\n&lt;/div&gt;</p>\n<p><em>a</em> &lt;b&gt;b&lt;/b&gt;</p>\n");
}

TEST_CASE("safe destinations drop the schemes that run code or read files") {
    PrMarkdownOptions options = prMarkdownOptionsDefault();
    options.destinations = PrMarkdownDestinations_Safe;
    CHECK(html("[a](javascript:alert(1)) [b](https://x.y) ![c](data:image/png;base64,AA) [d](data:text/html,x)",
        &options) ==
        "<p><a href=\"\">a</a> <a href=\"https://x.y\">b</a> <img src=\"data:image/png;base64,AA\" alt=\"c\" /> "
        "<a href=\"\">d</a></p>\n");
}

TEST_CASE("HTML events carry tags, attributes and unescaped text") {
    PrMarkdown* document = prMarkdownCreate(gfm());
    prMarkdownParse(document, "[a & b](</x y> \"t\") <i>raw</i>\n\n---\n");
    Array<String> events;
    prMarkdownWriteHtml(document, 0, prMarkdownBlockCount(document), [](void* context, const PrMarkdownHtmlEvent* event) {
        String line;
        switch (event->kind) {
            case PrMarkdownHtmlEventKind_StartTag:
                line = format("<{}", event->name);
                for (uint32_t i = 0; i < event->attributeCount; ++i)
                    formatTo(line, " {}={}", event->attributes[i].name, event->attributes[i].value);
                line.append(event->selfClosing ? "/>" : ">");
                break;
            case PrMarkdownHtmlEventKind_EndTag:
                line = format("</{}>", event->name);
                break;
            case PrMarkdownHtmlEventKind_Text:
                line = format("text:{}", event->text);
                break;
            case PrMarkdownHtmlEventKind_Html:
                line = format("html:{}", event->text);
                break;
        }
        static_cast<Array<String>*>(context)->push(move(line));
    }, &events);
    const char* expectedLines[] = {
        "<p>", "<a href=/x%20y title=t>", "text:a & b", "</a>", "text: ", "html:<i>", "text:raw", "html:</i>", "</p>",
        "text:\n", "<hr/>", "text:\n",
    };
    Array<String> expected;
    for (const char* line : expectedLines)
        expected.push(line);
    CHECK(events == expected);
    prMarkdownDestroy(document);
}

TEST_CASE("an alert is a block quote whose first line is its kind's marker") {
    PrMarkdownOptions options = everything();
    CHECK(html("> [!NOTE]\n> Useful.\n", &options) ==
        "<div class=\"markdown-alert markdown-alert-note\">\n<p class=\"markdown-alert-title\">Note</p>\n"
        "<p>Useful.</p>\n</div>\n");
    CHECK(html("> [!caution]\n\n> [!TIP] text\n", &options) ==
        "<div class=\"markdown-alert markdown-alert-caution\">\n<p class=\"markdown-alert-title\">Caution</p>\n"
        "</div>\n<blockquote>\n<p>[!TIP] text</p>\n</blockquote>\n");
    CHECK(streams("> [!WARNING]\n> One\n>\n> Two\n\nAfter\n", options));
}

TEST_CASE("heading ids are slugs, numbered after the first heading that takes them") {
    PrMarkdownOptions options = everything();
    CHECK(html("# Hello, World!\n\n## Hello World\n\n### `Code` _and_ émphasis\n\n# Hello World\n", &options) ==
        "<h1 id=\"hello-world\">Hello, World!</h1>\n<h2 id=\"hello-world-1\">Hello World</h2>\n"
        "<h3 id=\"code-and-émphasis\"><code>Code</code> <em>and</em> émphasis</h3>\n"
        "<h1 id=\"hello-world-2\">Hello World</h1>\n");
    CHECK(streams("# A\n\nA\n=\n\n# A\n", options));
}

TEST_CASE("highlights, subscripts and superscripts pair runs of their characters") {
    PrMarkdownOptions options = everything();
    CHECK(html("==mark== H~2~O x^2^ ~~gone~~ ~one==\n", &options) ==
        "<p><mark>mark</mark> H<sub>2</sub>O x<sup>2</sup> <del>gone</del> ~one==</p>\n");
    PrMarkdownOptions plain = *gfm();
    CHECK(html("==mark== ~one~ x^2^\n", &plain) == "<p>==mark== <del>one</del> x^2^</p>\n");
}

TEST_CASE("math is TeX between dollar signs, written as MathML") {
    PrMarkdownOptions options = everything();
    CHECK(html("$x^2$ and $$\\sum_i i$$ and $`a<b`$\n\nbut $5 and $6.\n\n$ x $, \\$y\\$\n", &options) ==
        "<p><math display=\"inline\"><semantics><msup><mi>x</mi><mn>2</mn></msup>"
        "<annotation encoding=\"application/x-tex\">x^2</annotation></semantics></math> and "
        "<math display=\"block\"><semantics><mrow><munder><mo lspace=\"0em\">∑</mo><mi>i</mi></munder><mi>i</mi></mrow>"
        "<annotation encoding=\"application/x-tex\">\\sum_i i</annotation></semantics></math> and "
        "<math display=\"inline\"><semantics><mrow><mi>a</mi><mo>&lt;</mo><mi>b</mi></mrow>"
        "<annotation encoding=\"application/x-tex\">a&lt;b</annotation></semantics></math></p>\n"
        "<p>but $5 and $6.</p>\n<p>$ x $, $y$</p>\n");
    // Math in an image's description is its TeX.
    CHECK(html("![area $\\pi r^2$](c.png)\n", &options) == "<p><img src=\"c.png\" alt=\"area \\pi r^2\" /></p>\n");
    // A formula's definitions end with it.
    CHECK(html("$\\def\\a{1}\\a$ $\\a$\n", &options) == "<p><math display=\"inline\"><semantics><mn>1</mn>"
        "<annotation encoding=\"application/x-tex\">\\def\\a{1}\\a</annotation></semantics></math> "
        "<math display=\"inline\"><semantics><merror><mtext>\\a</mtext></merror>"
        "<annotation encoding=\"application/x-tex\">\\a</annotation></semantics></math></p>\n");
    CHECK(streams("Inline $a*b*c$ *emphasis*\n\n$$\nx\n$$\n", options));
}

TEST_CASE("a fenced code block of math is display math") {
    PrMarkdownOptions options = everything();
    CHECK(html("```math\nx^2\n\\\\ y\n```\n", &options) ==
        "<math display=\"block\"><semantics><mtable displaystyle=\"true\" rowspacing=\"0.3em\"><mtr><mtd><mspace heig"
        "ht=\"0.84em\" depth=\"0.36em\"></mspace><msup><mi>x</mi><mn>2</mn></msup></mtd></mtr><mtr><mtd><mspace heigh"
        "t=\"0.84em\" depth=\"0.36em\"></mspace><mi>y</mi></mtd></mtr></mtable><annotation encoding=\"application/x-t"
        "ex\">x^2\n\\\\ y</annotation></semantics></math>\n");
    CHECK(html("> ~~~ math extra\n> a<b\n> ~~~\n\ntext\n", &options) ==
        "<blockquote>\n<math display=\"block\"><semantics><mrow><mi>a</mi><mo>&lt;</mo><mi>b</mi></mrow><annotation"
        " encoding=\"application/x-tex\">a&lt;b</annotation></semantics></math>\n</blockquote>\n<p>text</p>\n");
    // Another language, and math without the extension, are code.
    CHECK(html("```mathematica\nx\n```\n", &options) == "<pre><code class=\"language-mathematica\">x\n</code></pre>\n");
    CHECK(html("```math\nx\n```\n", gfm()) == "<pre><code class=\"language-math\">x\n</code></pre>\n");
    // The walk gives the block's TeX as its child.
    PrMarkdown* document = prMarkdownCreate(&options);
    prMarkdownAppend(document, "```math\n\\alpha\n```\n");
    prMarkdownEnd(document);
    String walked;
    prMarkdownWalk(document, 0, 1, [](void* context, const PrMarkdownStep* step) {
        String* out = static_cast<String*>(context);
        if (step->kind == PrMarkdownStepKind_Enter && step->node == PrMarkdownNodeKind_MathBlock)
            out->append(step->display ? "[display " : "[");
        if (step->kind == PrMarkdownStepKind_Text)
            out->append(step->text);
        if (step->kind == PrMarkdownStepKind_Leave)
            out->append("]");
    }, &walked);
    CHECK(walked == "[display \\alpha]");
    prMarkdownDestroy(document);
    CHECK(streams("```math\na\n\nb\n```\n", options));
}

TEST_CASE("front matter is held as it is written, and keeps the blocks after its opening fence tentative") {
    PrMarkdownOptions options = everything();
    PrMarkdown* document = prMarkdownCreate(&options);
    prMarkdownAppend(document, "---\ntitle: x\n\n# Not yet\n\n");
    CHECK(prMarkdownFinalCount(document) == 0);
    prMarkdownAppend(document, "---\n# Body\n\nText\n");
    CHECK(prMarkdownFinalCount(document) == 2);
    String fields;
    prMarkdownWalk(document, 0, 1, [](void* context, const PrMarkdownStep* step) {
        if (step->kind == PrMarkdownStepKind_Text)
            static_cast<String*>(context)->append(step->text);
    }, &fields);
    CHECK(fields == "title: x\n\n# Not yet\n\n");
    prMarkdownEnd(document);
    CHECK(documentHtml(document) == "<h1 id=\"body\">Body</h1>\n<p>Text</p>\n");
    prMarkdownDestroy(document);

    CHECK(html("---\nno closing fence\n", &options) == "<hr />\n<p>no closing fence</p>\n");
    CHECK(streams("---\na: 1\n...\nBody\n", options));
}

TEST_CASE("a document's title is its front matter's, or else the text of its first level-1 heading") {
    PrMarkdownOptions options = everything();
    CHECK(titleOf("---\ntitle: Given\n---\n# Heading\n", options) == "Given");
    CHECK(titleOf("Intro\n\n## Second\n\n# First\n\n# Later\n", options) == "First");
    CHECK(titleOf("Setext\n======\n\n# Later\n", options) == "Setext");
    CHECK(titleOf("Text\n\n## Only a second level\n", options) == "(none)");
    CHECK(titleOf("", options) == "(none)");

    // The heading's text, without its markup.
    CHECK(titleOf("# A *b* **c** `d` [e](/u) ![f *g*](i.png) <span>h</span> &amp; i\\*\n", options) == "A b c d e f g h & i*");
    CHECK(titleOf("# Water: $H_2O$ ==hot==~sub~\n", options) == "Water: H_2O hotsub");
    CHECK(titleOf("Two\nlines\n===\n", options) == "Two lines");
    CHECK(titleOf("#   Spaced    out   \n", options) == "Spaced out");
    CHECK(titleOf("# Noted[^1]\n\n[^1]: The note.\n", options) == "Noted");
    CHECK(titleOf("# Unnoted[^x]\n", options) == "Unnoted[^x]");

    // Only a top-level heading titles the document.
    CHECK(titleOf("> # Quoted\n\n- # Listed\n", options) == "(none)");
    CHECK(titleOf("<h1>Raw</h1>\n", options) == "(none)");

    // Without the extension, a document's front matter is content.
    PrMarkdownOptions gfmOnly = *gfm();
    CHECK(titleOf("---\ntitle: Given\n---\n# Heading\n", gfmOnly) == "Heading");
    CHECK(languageOf("---\nlang: en\n---\n", gfmOnly) == "(none)");
}

TEST_CASE("front matter's title and lang are YAML scalars on their keys' lines") {
    PrMarkdownOptions options = everything();
    auto title = [&](const char* yaml) {
        String source("---\n");
        source.append(yaml);
        source.append("---\n# Heading\n");
        return titleOf(source.view(), options);
    };
    CHECK(title("title: Plain # a comment\n") == "Plain");
    CHECK(title("title: Plain#not a comment\n") == "Plain#not a comment");
    CHECK(title("title: 'It''s quoted' # a comment\n") == "It's quoted");
    CHECK(title("title: \"Esc\\\"aped\\t\\u00e9\\x41\"\n") == "Esc\"aped \xc3\xa9" "A");
    CHECK(title("title:   A long\n  title that\n\n  continues\nlang: en\n") == "A long title that continues");
    CHECK(title("title: Line\n# a comment ends it\n  not this\n") == "Line");
    CHECK(title("date: 2024\ntitle : Spaced key\n") == "Spaced key");
    CHECK(title("title: First\ntitle: Second\n") == "First");
    CHECK(title("titles: Not it\n") == "Heading");
    CHECK(title("meta:\n  title: Nested\n") == "Heading");
    CHECK(title("title: -dash\n") == "-dash");

    // What gives no title, so that the heading titles the document.
    CHECK(title("title:\n") == "Heading");
    CHECK(title("title: ''\n") == "Heading");
    CHECK(title("title: ~\n") == "Heading");
    CHECK(title("title: null\n") == "Heading");
    CHECK(title("title: |\n  Block\n") == "Heading");
    CHECK(title("title: [a, b]\n") == "Heading");
    CHECK(title("title: &anchor A\n") == "Heading");
    CHECK(title("title: !!str A\n") == "Heading");
    CHECK(title("title: \"unclosed\n  quote\"\n") == "Heading");
    CHECK(title("title: \"bad \\q escape\"\n") == "Heading");
    CHECK(title("title: 'trailing' text\n") == "Heading");
    CHECK(title("title:value\n") == "Heading");

    CHECK(languageOf("---\nlang: en-GB\n---\nText\n", options) == "en-GB");
    CHECK(languageOf("---\r\nlang: \"fr\"\r\n---\r\nText\r\n", options) == "fr");
    CHECK(languageOf("---\nlang: ''\n---\nText\n", options) == "(none)");
    CHECK(languageOf("---\ntitle: x\n---\nText\n", options) == "(none)");
    CHECK(languageOf("Text\n", options) == "(none)");
}

TEST_CASE("a document's title and language follow its source as it streams") {
    PrMarkdownOptions options = everything();
    PrMarkdown* document = prMarkdownCreate(&options);
    auto title = [&] {
        PrRawString out = prRawStringEmpty();
        String text = prMarkdownAppendTitle(document, &out) ? String(prRawStringView(&out)) : String("(none)");
        prRawStringReset(&out);
        return text;
    };
    prMarkdownAppend(document, "---\nlang: de\ntitle: Front\n\n# Not yet\n");
    CHECK(prMarkdownLanguage(document).data == nullptr);
    CHECK(title() == "Not yet");
    prMarkdownAppend(document, "...\n# Body");
    CHECK(String(prMarkdownLanguage(document)) == "de");
    CHECK(title() == "Front");
    prMarkdownEnd(document);
    CHECK(title() == "Front");

    prMarkdownClear(document);
    CHECK(prMarkdownLanguage(document).data == nullptr);
    prMarkdownAppend(document, "# Typ");
    CHECK(title() == "Typ");
    prMarkdownAppend(document, "ed\n\n# Second\n");
    CHECK(title() == "Typed");
    prMarkdownEnd(document);
    prMarkdownDestroy(document);
}

TEST_CASE("a last line waits for its line ending only if the ending can change what it shows") {
    PrMarkdown* document = prMarkdownCreate(gfm());
    struct Piece {
        const char* text;
        const char* html;
    };
    const Piece pieces[] = {
        {"Text\n\n[s", "<p>Text</p>\n"},                                        // a definition, perhaps
        {"pec]: /u\n", "<p>Text</p>\n"},
        {"- an it", "<p>Text</p>\n<ul>\n<li>an it</li>\n</ul>\n"},              // an item's text
        {"em\n\nPara", "<p>Text</p>\n<ul>\n<li>an item</li>\n</ul>\n<p>Para</p>\n"},
        {"\n--", "<p>Text</p>\n<ul>\n<li>an item</li>\n</ul>\n<p>Para</p>\n"},  // a setext underline, perhaps
        {"-\n", "<p>Text</p>\n<ul>\n<li>an item</li>\n</ul>\n<h2>Para</h2>\n"},
    };
    for (const Piece& piece : pieces) {
        prMarkdownAppend(document, piece.text);
        CHECK(blocksHtml(document, 0, prMarkdownBlockCount(document)) == piece.html);
    }
    prMarkdownDestroy(document);
}

TEST_CASE("an extended autolink is not found in code") {
    CHECK(html("`a@b.co` and a@b.co and `www.x.com`\n") ==
        "<p><code>a@b.co</code> and <a href=\"mailto:a@b.co\">a@b.co</a> and <code>www.x.com</code></p>\n");
}

TEST_CASE("every extension streams as it parses whole") {
    const char* source = "---\ntitle: t\n---\n# Answer\n\n> [!NOTE]\n> See [the docs][d] and the footnote.[^1]\n\n"
        "| a | b |\n|:--|--:|\n| ==x== | $y$ |\n\n- [x] done \"quoted\" -- dash...\n- [ ] H~2~O\n\n"
        "```python\nprint(1)\n```\n\n# Answer\n\n[^1]: A footnote.\n[d]: https://example.com\n";
    CHECK(streams(source, everything()));
}

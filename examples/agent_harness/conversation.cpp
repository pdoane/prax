#include "examples/agent_harness/conversation.h"

#include "pr/app_shell.h"
#include "pr/ascii.h"
#include "pr/callback.h"
#include "pr/count_of.h"
#include "pr/css.h"
#include "pr/css_view.h"
#include "pr/fetch_select.h"
#include "pr/file.h"
#include "pr/file_path.h"
#include "pr/float.h"
#include "pr/format.h"
#include "pr/hash.h"
#include "pr/html.h"
#include "pr/html_forms.h"
#include "pr/html_markdown.h"
#include "pr/http_select.h"
#include "pr/integer.h"
#include "pr/kit_theme.h"
#include "pr/layout_frame.h"
#include "pr/markdown.h"
#include "pr/mem.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/storage_memory.h"
#include "pr/string_ops.h"
#include "pr/time.h"
#include "pr/tls_select.h"
#include "pr/ui.h"

namespace harness {

namespace {

// The most of a tool's input or result, or of a record, that an open disclosure shows, in bytes.
constexpr size_t kShownBytes = 6000;

// The bytes that the cache of what the visuals fetch holds.
constexpr uint64_t kCacheBytes = 64 * 1024 * 1024;

// The tools whose calls the Claude app shows as what they make, rather than as calls.
constexpr const char* kPlanTool = "mcp__ccd_turn__update_plan";
constexpr const char* kWrapUpTool = "mcp__ccd_turn__wrap_up";
constexpr const char* kWidgetTool = "mcp__visualize__show_widget";
constexpr const char* kGuideTool = "mcp__visualize__read_me";
constexpr const char* kSendFileTool = "SendUserFile";

// The kinds of part of the conversation, which key them apart.
enum {
    PartKind_User,
    PartKind_Assistant,
    PartKind_Block,
    PartKind_Context,
    PartKind_Event,
    PartKind_Unsent,
};
typedef uint8_t PartKind;

// Returns the key of a part: its kind, the entry or reply that it is of, and the block that it shows, if it shows one.
uint64_t keyOf(PartKind kind, uint32_t entry, uint32_t block = kNone) {
    return (uint64_t(kind) << 60) | (uint64_t(entry & 0x0fffffffu) << 32) | block;
}

PartKind kindOf(uint64_t key) {
    return PartKind(key >> 60);
}

uint32_t entryOf(uint64_t key) {
    return uint32_t(key >> 32) & 0x0fffffffu;
}

uint32_t blockOf(uint64_t key) {
    return uint32_t(key);
}

// What a part's subtree is built from. A part is built again when the hash of its inputs changes (partSignature).
PR_NO_PADDING_BEGIN
struct PartInputs {
    uint64_t text;              // the hash of the text that the part shows (prHashString)
    uint64_t theme;             // the theme generation that a visual is styled for
    uint8_t part;               // the part's kind (PartKind)
    uint8_t block;              // a block's kind (BlockKind)
    bool result;                // a call has its result
    bool failed;                // the call's result is an error
    bool plan;                  // the call shows the plan
    bool answered;              // the user typed after the call
    bool events;                // the harness's records show
    uint8_t _pad[1];
};
PR_NO_PADDING_END

uint64_t partSignature(const PartInputs& inputs) {
    return prHashBytes(&inputs, sizeof inputs, 0);
}

// Returns the signature of a part of kind `part`, of a block of kind `block` if it is one, that shows `text`.
uint64_t textSignature(PartKind part, BlockKind block, PrStringView text) {
    return partSignature(PartInputs{.text = prHashString(text, 0), .part = part, .block = block});
}

// What a show is given. A show whose inputs hash the same as the last one's changes nothing.
PR_NO_PADDING_BEGIN
struct ShowInputs {
    uint64_t transcript;        // the address of the transcript
    uint64_t revision;          // its revision
    uint64_t theme;             // the theme generation
    uint64_t lastUnsent;        // the hash of the newest reply that the composer sent, or 0 for none
    uint32_t unsent;            // the number of replies that the composer sent
    bool events;                // the harness's records show
    uint8_t _pad[3];
};
PR_NO_PADDING_END

// Returns `text`, cut to `limit` bytes at the start of a character.
PrStringView clipped(PrStringView text, size_t limit) {
    if (text.size <= limit)
        return text;
    size_t size = limit;
    while (size != 0 && (uint8_t(text.data[size]) & 0xc0) == 0x80)
        --size;
    return PrStringView{text.data, size};
}

// Returns the string member `key` of the object at `object`, or the null view.
PrStringView stringIn(const PrJson* json, PrJsonValueIndex object, PrStringView key) {
    PrJsonValueIndex value = prJsonMember(json, object, key);
    return value != kPrJsonMissing ? prJsonString(json, value) : PrStringView{};
}

// Reads a call's input into `json`, and returns its root, or kPrJsonMissing if it is not JSON.
PrJsonValueIndex inputOf(PrJson* json, const Block& call) {
    return prJsonParse(json, call.input, nullptr) ? 0 : kPrJsonMissing;
}

// Returns how a call names its tool: an MCP tool by its server and its tool, as "visualize · show_widget", and any
// other tool by its name.
String toolLabel(PrStringView name) {
    if (!prStringStartsWith(name, "mcp__"))
        return String(name);
    PrStringView rest = prStringFrom(name, 5);
    size_t split = prStringFind(rest, "__");
    if (split == rest.size)
        return String(rest);
    return format("{} · {}", prStringSlice(rest, 0, split), prStringFrom(rest, split + 2));
}

// Returns the text that the user typed in `e`: its text that is not the harness's context, or nothing for a message
// that is not the user's.
String typedText(const Entry& e) {
    String typed;
    if (e.kind != EntryKind_User || e.meta || e.answers)
        return typed;
    for (const Block& block : e.blocks) {
        if (block.kind != BlockKind_Text || block.context)
            continue;
        if (!typed.isEmpty())
            typed.append("\n\n");
        typed.append(block.text);
    }
    return typed;
}

// Returns the result that answers `call`, or null while none has arrived.
const Block* resultOf(const Transcript& t, const Block& call) {
    if (call.result.entry == kNone)
        return nullptr;
    return &t.entries[call.result.entry].blocks[call.result.block];
}

// Applies a call that sets the plan to the plan's state: `items` replaces the plan, and `advance` completes the item in
// progress and starts the next that is pending.
template <typename Plan>
void applyPlan(PrJson* json, Array<Plan>* plan, const Block& call) {
    PrJsonValueIndex input = inputOf(json, call);
    PrJsonValueIndex items = prJsonMember(json, input, "items");
    if (prJsonKind(json, items) == PrJsonKind_Array) {
        plan->clear();
        for (PrJsonValueIndex at = prJsonFirst(json, items); at != kPrJsonMissing; at = prJsonAfter(json, items, at))
            plan->push(Plan{stringIn(json, at, "content"), stringIn(json, at, "status")});
    }
    if (prJsonKind(json, prJsonMember(json, input, "advance")) != PrJsonKind_True)
        return;
    for (Plan& item : *plan) {
        if (item.status == "in_progress")
            item.status = "completed";
    }
    for (Plan& item : *plan) {
        if (item.status == "pending") {
            item.status = "in_progress";
            break;
        }
    }
}

// The page that the conversation shows in: the theme's sheet, which setTheme fills, the conversation's own, and the
// column of its parts. A hyperlink opens in a new top-level browsing context, which the host opens in the user's
// browser, rather than replacing the conversation.
constexpr const char* kPage = R"html(<!DOCTYPE html><html><head><meta charset=utf-8><base target=_blank>
<style id=theme></style><style>
html, body { margin: 0; background: transparent; }
main { box-sizing: border-box; max-width: 820px; margin: 0 auto; padding: 16px; display: flex; flex-direction: column;
    gap: 16px; }
.meta { font: var(--kit-font-meta); letter-spacing: var(--kit-tracking-meta); color: var(--kit-text3); }
.faint { color: var(--kit-text4); }
.user { display: flex; flex-direction: column; align-items: flex-end; gap: 2px; }
.bubble { max-width: 80%; box-sizing: border-box; padding: 8px 12px; border-radius: 8px; background: var(--kit-bg3);
    white-space: pre-wrap; overflow-wrap: anywhere; }
.assistant { display: flex; flex-direction: column; gap: 8px; }
.part { display: flex; flex-direction: column; gap: 4px; }
summary { display: flex; align-items: center; gap: 6px; padding: 2px 4px; border-radius: 4px; list-style: none;
    cursor: default; user-select: none; }
summary:hover { background: var(--kit-bg2); }
summary::before { content: ""; flex: none; width: 5px; height: 5px; margin: 0 3px 0 1px;
    border-right: 1.5px solid var(--kit-text4); border-bottom: 1.5px solid var(--kit-text4); transform: rotate(-45deg); }
details[open] > summary::before { transform: rotate(45deg); }
details > :not(summary) { margin-top: 4px; }
.tool { font: var(--kit-font-strong); white-space: nowrap; }
.about { flex: 1; min-width: 0; overflow: hidden; white-space: nowrap; text-overflow: ellipsis; }
.about.mono { font: var(--kit-font-mono); color: var(--kit-text3); }
.about.small { font: var(--kit-font-body-small); color: var(--kit-text4); }
.badge { flex: none; font: var(--kit-font-meta); padding: 1px 6px; border-radius: 4px; background: var(--kit-bg3);
    color: var(--kit-text2); }
.badge.danger { color: var(--kit-danger); }
.running { flex: none; width: 6px; height: 6px; border-radius: 50%; background: var(--kit-text3); }
pre.block { box-sizing: border-box; margin: 0; padding: 6px 8px; border: 1px solid var(--kit-line1); border-radius: 6px;
    background: var(--kit-bg1); font: var(--kit-font-mono); color: var(--kit-text2); white-space: pre-wrap;
    overflow-wrap: anywhere; }
pre.block.error { color: var(--kit-danger); }
pre.block.primary { color: var(--kit-text1); }
.thought { font: var(--kit-font-body-italic); color: var(--kit-text3); white-space: pre-wrap; }
.card { border: 1px solid var(--kit-line1); border-radius: 8px; background: var(--kit-bg1); }
.plan { display: flex; flex-direction: column; gap: 2px; padding: 8px 12px; }
.plan label { display: flex; align-items: center; gap: 6px; color: var(--kit-text2); }
.plan .completed { color: var(--kit-text3); }
.plan .in_progress { color: var(--kit-accent); }
input[type=checkbox] { appearance: none; flex: none; width: 13px; height: 13px; margin: 0; border-radius: 3px;
    border: 1px solid var(--kit-line3); background: transparent; }
input[type=checkbox]:checked { border-color: var(--kit-accent); background: var(--kit-accent) url("data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 14 14'%3E%3Cpath d='M3 7.5l2.5 2.5L11 4.5' fill='none' stroke='white' stroke-width='2' stroke-linecap='round' stroke-linejoin='round'/%3E%3C/svg%3E") center / 100% no-repeat; }
.widget > .card { padding: 16px; }
.widget iframe { display: block; width: 100%; height: 0; border: 0; }
.wrapup { display: flex; flex-direction: column; gap: 8px; padding: 12px 14px; }
.recap { color: var(--kit-text3); white-space: pre-wrap; }
.ask { font: var(--kit-font-strong); }
.actions { display: flex; flex-wrap: wrap; gap: 6px; }
button { font: var(--kit-font-body-small); color: var(--kit-text1); background: var(--kit-bg3);
    border: 1px solid var(--kit-line3); border-radius: 4px; padding: 3px 10px; }
button:hover { background: var(--kit-bg4); }
.file { align-self: flex-start; display: flex; align-items: center; gap: 8px; padding: 6px 10px; border-radius: 6px;
    border: 1px solid var(--kit-line1); background: var(--kit-bg3); white-space: nowrap; }
.markdown { contain: content; }
</style></head><body><main id=column></main></body></html>)html";

// The style of a response's Markdown, which each response's shadow root adopts: a chat's message, in the theme's
// colors, which the custom properties of the page around it carry in.
constexpr const char* kMarkdownCss = R"css(
:host { display: block; }
.body { font: 13px/1.6 var(--kit-family-ui); color: var(--kit-text1); overflow-wrap: anywhere; }
p, ul, ol, pre, table, blockquote, hr { margin: 0 0 0.8em; }
h1, h2, h3, h4, h5, h6 { margin: 1.2em 0 0.5em; font-weight: 600; line-height: 1.3; }
h1 { font-size: 1.45em; } h2 { font-size: 1.25em; } h3 { font-size: 1.1em; } h4, h5, h6 { font-size: 1em; }
.body > :first-child { margin-top: 0; }
.body > :last-child { margin-bottom: 0; }
a { color: var(--kit-accent); }
ul, ol { padding-left: 1.6em; }
li > ul, li > ol { margin: 0; }
li > p { margin: 0; }
code { font-family: var(--kit-family-mono); font-size: 0.9em; background: var(--kit-bg3); padding: 0.1em 0.35em;
    border-radius: 4px; }
pre { background: var(--kit-bg1); border: 1px solid var(--kit-line1); border-radius: 6px; padding: 10px 12px;
    overflow-x: auto; line-height: 1.45; }
pre code { background: none; padding: 0; border-radius: 0; font-size: 12px; }
blockquote { border-left: 3px solid var(--kit-line3); padding-left: 12px; color: var(--kit-text2); }
table { border-collapse: collapse; }
th, td { border-bottom: 1px solid var(--kit-line1); padding: 6px 16px 6px 0; text-align: left; vertical-align: top; }
th { font-weight: 600; }
hr { border: 0; border-top: 1px solid var(--kit-line1); }
del { color: var(--kit-text3); }
li:has(> input[type=checkbox]) { list-style: none; }
ul:has(> li > input[type=checkbox]) { padding-left: 0.2em; }
input[type=checkbox] { appearance: none; display: inline-block; width: 13px; height: 13px; margin: 0 0.5em 0 0;
    border: 1px solid var(--kit-line3); border-radius: 3px; vertical-align: -2px; background: transparent; }
input[type=checkbox]:checked { border-color: var(--kit-accent); background: var(--kit-accent); }
li:has(> input[type=checkbox]:checked) { color: var(--kit-text3); text-decoration: line-through; }
img, svg { max-width: 100%; }
)css";

// What a visual loads with, ahead of its own code: the theme, the variables that the Claude app gives its visuals, and
// their classes; the root's data-mode, dark or light; and sendPrompt, which posts what the visual asks to the
// conversation.
constexpr const char* kWidgetCss = R"css(
:root { --text: var(--kit-text1); --secondary: var(--kit-text2); --muted: var(--kit-text3); --accent: var(--kit-accent);
    --text-primary: var(--kit-text1); --text-secondary: var(--kit-text2); --surface-1: var(--kit-bg2); --radius: 8px; }
html, body { margin: 0; background: transparent; }
body { font: 13px/1.6 var(--kit-family-ui); color: var(--kit-text1); }
.sr-only { position: absolute; width: 1px; height: 1px; overflow: hidden; clip-path: inset(50%); white-space: nowrap; }
svg { display: block; max-width: 100%; height: auto; }
svg text { font-family: var(--kit-family-ui); fill: var(--kit-text1); }
.th { font-size: 14px; font-weight: 600; }
.ts { font-size: 12px; fill: var(--kit-text2); }
.node > rect, .node > circle, .node > ellipse { fill: var(--fill); stroke: var(--stroke); }
.node > text { fill: var(--ink); }
.c-gray { --fill: #45443f; --stroke: #7a7870; --ink: #e8e6df; }
.c-purple { --fill: #3c3489; --stroke: #7f77dd; --ink: #eeedfe; }
.c-blue { --fill: #1f3b70; --stroke: #4a7fd8; --ink: #dbe7fb; }
.c-teal { --fill: #124f42; --stroke: #2e9b7f; --ink: #c8eedf; }
.c-green { --fill: #25502b; --stroke: #4e9a57; --ink: #dff2e2; }
.c-amber { --fill: #5a4410; --stroke: #c8952a; --ink: #faecc9; }
.c-red { --fill: #5c2222; --stroke: #d0574f; --ink: #fadbd8; }
)css";

constexpr const char* kWidgetScript =
    "<script>window.sendPrompt = text => parent.postMessage({type: 'prompt', text: String(text)}, '*');</script>";

// Prints what a visual's script logs, and the errors that it throws, to the standard error.
void printConsole(void* PR_NULLABLE, PrJsRealm*, PrHtmlJsConsoleLevel, uint32_t depth, PrStringView text) {
    printError("agent_harness: visual: {:{}}{}\n", "", depth * 2, text);
}

void printReport(void* PR_NULLABLE, PrJsRealm*, PrStringView text) {
    printError("agent_harness: visual: {}\n", text);
}

PrDomNode* nodeOf(PrDomElement* element) {
    return prDomElementAsNode(element);
}

// Gives `element` its class and its text, each unless it is empty.
PrDomElement* decorated(PrDomElement* element, PrStringView className, PrStringView text) {
    if (className.size != 0)
        prDomElementSetAttribute(element, "class", className);
    if (text.size != 0)
        prDomNodeSetTextContent(nodeOf(element), text);
    return element;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// The page

Conversation::Conversation() : display(prAppDisplayDefault()), preferences(prAppUserPreferencesDefault()),
        json(prJsonCreate()) {}

Conversation::~Conversation() {
    stop();
    prJsonDestroy(json);
}

void Conversation::start(PrClock* pageClock) {
    stop();
    clock = pageClock;
    agent = prDomAgentCreate(clock, nullptr);
    // A task that a fetch posts from the network's loop wakes the host to run it.
    prDomAgentSetWake(agent, [](void* PR_NULLABLE context) {
        Conversation* c = static_cast<Conversation*>(context);
        if (c->wake != nullptr)
            c->wake(c->hostContext);
    }, this);
    net = prNetCreate(PrNetBackend_Default, clock);
    tls = net != nullptr ? prTlsCreate(PrTlsBackend_Default, net) : nullptr;
    cache = prStorageMemoryCreate(kCacheBytes, PrStorageEviction_LeastRecentlyUsed, clock);
    if (net != nullptr) {
        PrHttpDesc httpDesc{.net = net, .tls = tls};
        http = prHttpCreate(PrHttpBackend_Default, &httpDesc);
        PrFetchNetworkDesc fetch{.net = net, .http = http, .cache = cache};
        network = prFetchNetworkCreate(PrFetchNetworkBackend_Default, &fetch);
    }
}

// The fetchers and HTTP are freed on the network's loop.
void Conversation::stop() {
    destroyPage();
    prDomAgentDestroy(agent);
    agent = nullptr;
    if (net != nullptr) {
        auto destroyOnLoop = [&] {
            prFetchNetworkDestroy(network);
            prHttpDestroy(http);
        };
        prNetPostBlocking(net, PR_SCOPED_CALLBACK(destroyOnLoop));
    }
    network = nullptr;
    http = nullptr;
    prTlsDestroy(tls);
    tls = nullptr;
    prNetDestroy(net);
    net = nullptr;
    prStorageDestroy(cache);
    cache = nullptr;
    clock = nullptr;
}

void Conversation::closePage() {
    destroyPage();
    font = nullptr;
    shaper = nullptr;
    renderer = nullptr;
}

void Conversation::openPage(PrTextFont* textFont, PrTextShaper* textShaper, PrDrawRenderer* PR_NULLABLE drawRenderer,
        PrLayoutCompositor* PR_NULLABLE windowCompositor) {
    destroyPage();
    font = textFont;
    shaper = textShaper;
    renderer = drawRenderer;
    compositor = windowCompositor;
    makePage();
}

void Conversation::setWindow(PrAppWindow* PR_NULLABLE to) {
    window = to;
    if (view != nullptr)
        prHtmlViewSetWindow(view, window);
}

void Conversation::setHost(ConversationWakeFn wakeFn, ConversationReplyFn replyFn, void* PR_NULLABLE context) {
    wake = wakeFn;
    reply = replyFn;
    hostContext = context;
}

void Conversation::makePage() {
    // The visuals see what a browser's pages see. They reach the conversation by postMessage alone.
    PrHtmlJsEngineDesc engineDesc{.clock = clock, .report = printReport, .console = printConsole};
    engine = prHtmlJsEngineCreate(&engineDesc);
    prHtmlJsEngineSetTimeZone(engine, timeZone);
    PrHtmlHost host = prHtmlHostDefault(nullptr);
    host.context = this;
    host.agent = agent;
    host.font = font;
    host.shaper = shaper;
    host.renderer = renderer;
    host.fetcher = network;
    // The page runs no script. Its iframes, the visuals, run theirs in the engine, as far as their sandbox allows.
    host.frame = frameHost;
    // A hyperlink opens in the user's browser. The host opens no page of its own, so window.open() returns null.
    host.openWindow = [](void* PR_NULLABLE context, PrHtmlPage*, const PrHtmlWindowOpening* opening) -> PrHtmlPage* {
        Conversation* c = static_cast<Conversation*>(context);
        if (c->window != nullptr)
            prAppOpenUrl(prAppWindowApp(c->window), prHtmlWindowOpeningUrl(opening));
        return nullptr;
    };
    page = prHtmlPageCreate(&host);
    prHtmlPageLoad(page, kPage, "about:conversation", nullptr);
    PrDomNode* root = prDomDocumentAsNode(document());
    column = prDomNodeGetElementById(root, "column");
    themeStyle = prDomNodeGetElementById(root, "theme");
    if (themeStyle != nullptr)
        prDomNodeSetTextContent(nodeOf(themeStyle), themeCss);
    prCssStyleSheetCreate(document(), nullptr, &markdownSheet);
    prCssStyleSheetReplaceSync(markdownSheet, kMarkdownCss);
    // The window hears each toggle of a disclosure as it captures it, and each click and message as it bubbles.
    PrDomEventTarget* target = prHtmlWindowAsEventTarget(prHtmlPageWindow(page));
    PrDomEventListener toggled{
        .invoke = [](void* PR_NULLABLE context, PrDomEvent* event) { static_cast<Conversation*>(context)->opened(event); },
        .context = this,
        .identity = 1,
    };
    PrDomAddEventListenerOptions capture = prDomAddEventListenerOptionsDefault(target, "toggle");
    capture.capture = true;
    prDomEventTargetAddEventListener(target, "toggle", &toggled, &capture);
    PrDomEventListener clickedListener{
        .invoke =
            [](void* PR_NULLABLE context, PrDomEvent* event) { static_cast<Conversation*>(context)->clicked(event); },
        .context = this,
        .identity = 2,
    };
    prDomEventTargetAddEventListener(target, "click", &clickedListener, nullptr);
    PrDomEventListener messagedListener{
        .invoke =
            [](void* PR_NULLABLE context, PrDomEvent* event) { static_cast<Conversation*>(context)->messaged(event); },
        .context = this,
        .identity = 3,
    };
    prDomEventTargetAddEventListener(target, "message", &messagedListener, nullptr);
    // The window's tree draws the canvas beneath the page, so the page draws none. In a window, the page fills the slot
    // that place makes, for the conversation's embed.
    if (compositor == nullptr) {
        PrLayoutCompositorDesc compositorDesc{.clock = clock, .canvasFilled = true};
        own = prLayoutCompositorCreate(&compositorDesc);
        compositor = own;
    }
    uint64_t embed = compositor != own ? uint64_t(uintptr_t(this)) : 0;
    PrHtmlViewDesc desc{.page = page, .compositor = compositor, .embed = embed};
    view = prHtmlViewCreate(&desc);
    prHtmlViewSetDisplay(view, &display);
    prHtmlViewSetUserPreferences(view, &preferences);
    prHtmlViewSetPointers(view, pointers);
    prHtmlViewSetWindow(view, window);
    shownKey = ~uint64_t(0);
    ++revision;
}

// An iframe of the page runs its scripts in the engine, as far as its sandbox allows.
void Conversation::frameHost(void* PR_NULLABLE context, PrHtmlPage* parent, PrHtmlHost* child) {
    nestedFrameHost(context, parent, child);
    *child = prHtmlJsEngineHost(static_cast<Conversation*>(context)->engine, child, true);
}

// Every iframe, at any depth, fetches through the conversation's network. A nested iframe needs no engine host from
// here, because the engine gives each nested iframe its own realm.
void Conversation::nestedFrameHost(void* PR_NULLABLE context, PrHtmlPage*, PrHtmlHost* child) {
    child->context = context;
    child->frame = nestedFrameHost;
    child->fetcher = static_cast<Conversation*>(context)->network;
}

// The engine goes before the page, since its scripts hold the visuals' documents, and with them the textures of their
// canvases on the renderer's device.
void Conversation::destroyPage() {
    prHtmlJsEngineDestroy(engine);
    engine = nullptr;
    for (const Item& item : items.values())
        prDomNodeRelease(nodeOf(item.element));
    items.clear();
    widgets.clear();
    prCssStyleSheetRelease(markdownSheet);
    markdownSheet = nullptr;
    prHtmlViewDestroy(view);
    prLayoutCompositorDestroy(own);
    prHtmlPageDestroy(page);
    view = nullptr;
    compositor = nullptr;
    own = nullptr;
    page = nullptr;
    column = nullptr;
    themeStyle = nullptr;
}

PrDomDocument* Conversation::document() {
    return prHtmlWindowDocument(prHtmlPageWindow(page));
}

void Conversation::setTheme(const PrKitTheme& theme) {
    // The theme is set at each frame, and is made into CSS only when its colors or its type change.
    if (themed && prMemEquals(&theme.palette, &palette, sizeof palette) && prMemEquals(theme.types, types, sizeof types))
        return;
    themed = true;
    palette = theme.palette;
    prMemCopy(types, theme.types, sizeof types);
    PrRawString css = prKitThemeCss(&theme);
    PrStringView text = prRawStringView(&css);
    bool changed = text != themeCss.view();
    if (changed)
        themeCss = text;
    prRawStringReset(&css);
    dark = prKitPaletteIsDark(&theme.palette);
    if (!changed)
        return;
    if (themeStyle != nullptr)
        prDomNodeSetTextContent(nodeOf(themeStyle), themeCss);
    ++themeGeneration;
    ++revision;
}

void Conversation::setDisplay(const PrAppDisplay& to, const PrAppUserPreferences& preferred, PrAppPointers has) {
    if (to.pixelRatio == display.pixelRatio && preferred.colorScheme == preferences.colorScheme && has == pointers)
        return;
    display = to;
    preferences = preferred;
    pointers = has;
    if (view != nullptr) {
        prHtmlViewSetDisplay(view, &display);
        prHtmlViewSetUserPreferences(view, &preferences);
        prHtmlViewSetPointers(view, pointers);
    }
    ++revision;
}

void Conversation::setTimeZone(PrTimeZone zone) {
    timeZone = zone;
    if (engine != nullptr)
        prHtmlJsEngineSetTimeZone(engine, zone);
}

PrLayoutNode Conversation::place(PrKit* kit, PrLayoutNode parent, PrUiKey key) {
    node = prLayoutTreeFrameReplaced(kit->tree, parent, prUiLayoutKey(kit->ui, parent, key), 0);
    PrKitPlace fill{.flex = PrKitFlex_Fill};
    prKitPlace(kit, node, fill);
    // The slot shows what the view commits for the conversation's embed. The page's viewport is the slot's box as the
    // last layout placed it, and the page commits what it shows now.
    PrLayoutContent content{.kind = PrLayoutContentKind_Embed, .embed = uint64_t(uintptr_t(this))};
    prLayoutTreeFrameSetContent(kit->tree, node, &content);
    if (view != nullptr) {
        PrRect box = prLayoutRectToPx(prLayoutNodeBounds(kit->tree, node, PrLayoutCoordinates_Viewport));
        if (box.right > box.left && box.bottom > box.top)
            prHtmlViewSetViewport(view, PrVec2{box.right - box.left, box.bottom - box.top});
        prHtmlViewFlush(view);
    }
    // The page takes the pointer over it, the wheel, and the keys once a press focuses it, Tab among them for its own
    // focus.
    prUiSetFlags(kit->ui, node, PrUiFlag_Pressable | PrUiFlag_Focusable | PrUiFlag_Wheel | PrUiFlag_TouchDrag);
    prUiKeyPressed(kit->ui, node, PrAppKey_Tab, 0);
    prUiKeyPressed(kit->ui, node, PrAppKey_Tab, PrAppModifierFlag_Shift);
    if (view != nullptr) {
        route(kit->ui);
        // The pointer shows what the page shows under it, as of the page's last hover.
        prUiSetCursor(kit->ui, node, prHtmlViewOutput(view).cursor);
    }
    return node;
}

void Conversation::runTasks() {
    bool ran = false;
    while (prDomAgentNextTaskDelay(agent) == 0 && prDomAgentRunTask(agent))
        ran = true;
    // The agent's tasks run while there is no page, and so no engine.
    if (engine != nullptr)
        prHtmlJsEngineCheckpoint(engine);
    if (!ran)
        return;
    // A task may have changed the page, or a visual, which may have changed its size.
    bool end = atEnd();
    fitWidgets();
    followEnd(end);
    ++revision;
}

double Conversation::nextTask() {
    return prDomAgentNextTaskDelay(agent);
}

float Conversation::measure(float width) {
    prHtmlViewSetViewport(view, PrVec2{width, 800});
    prHtmlViewPrepare(view);
    PrDomElement* root = prDomDocumentElement(document());
    return root != nullptr ? float(prCssElementScrollHeight(root)) : 0.0f;
}

void Conversation::paint(PrVec2 extent, PrDrawList* list) {
    prHtmlViewSetViewport(view, extent);
    prHtmlViewFlush(view);
    prLayoutCompositorPlay(compositor, 0, prAffine2Identity(), list);
}

void Conversation::scrollTo(double top) {
    PrDomElement* root = prDomDocumentElement(document());
    if (root == nullptr)
        return;
    PrCssScrollToOptions to{.hasTop = true, .top = top >= 0 ? top : double(prCssElementScrollHeight(root))};
    prHtmlWindowScroll(prHtmlPageWindow(page), &to);
    ++revision;
}

// ---------------------------------------------------------------------------------------------------------------------
// Input

// Sends the page the events that lib/ui routed to its node in this round, with their positions in px of the node.
void Conversation::route(PrUi* ui) {
    PrUiEvents events = prUiEvents(ui, node);
    for (uint32_t i = 0; i < events.count; ++i) {
        PrAppEvent event = events.events[i];
        PrVec2 at{};
        if (prAppEventPosition(&event, &at)) {
            PrVec2 local{};
            if (!prUiLocalPoint(ui, node, at, &local))
                continue;
            prAppEventSetPosition(&event, local);
        }
        prHtmlViewEvent(view, &event);
        ++revision;
    }
}

// A disclosure that opens fills its body, which a closed one does not build. The open ones stay open as the page
// changes.
void Conversation::opened(PrDomEvent* event) {
    PrDomElement* details = prDomElementQuery(prDomEventTarget(event));
    if (details == nullptr)
        return;
    PrStringView part = prDomElementGetAttribute(details, "data-part");
    if (part.data == nullptr)
        return;
    uint64_t key = 0;
    if (!prU64Parse(part.data, part.size, &key, 10))
        return;
    bool isOpen = prDomElementHasAttribute(details, "open");
    if (isOpen) {
        open.add(key);
        if (prDomNodeLastChild(nodeOf(details)) == prDomNodeFirstChild(nodeOf(details)))
            fill(key, details);
    } else {
        open.erase(key);
    }
    ++revision;
}

// A click on an answer that a turn's close offers replies with it.
void Conversation::clicked(PrDomEvent* event) {
    PrDomElement* target = prDomElementQuery(prDomEventTarget(event));
    if (target == nullptr || reply == nullptr)
        return;
    PrStringView answer = prDomElementGetAttribute(target, "data-reply");
    if (answer.data != nullptr)
        reply(hostContext, answer);
}

// A visual's sendPrompt posts {type: 'prompt', text}, which replies with the text.
void Conversation::messaged(PrDomEvent* event) {
    PrHtmlMessageEvent* message = prHtmlMessageEventQuery(event);
    PrRawString text{};
    if (message == nullptr || !prHtmlJsEngineMessageJson(engine, prHtmlMessageEventSerializedData(message), &text))
        return;
    if (prJsonParse(json, prRawStringView(&text), nullptr) && stringIn(json, 0, "type") == "prompt" && reply != nullptr)
        reply(hostContext, stringIn(json, 0, "text"));
    prRawStringReset(&text);
}

// ---------------------------------------------------------------------------------------------------------------------
// Building

PrDomElement* Conversation::make(PrStringView tag, PrStringView className, PrStringView text) {
    PrDomElement* element = nullptr;
    prDomElementCreate(document(), tag, nullptr, &element);
    return decorated(element, className, text);
}

PrDomElement* Conversation::add(PrDomNode* parent, PrStringView tag, PrStringView className, PrStringView text) {
    PrDomElement* element = nullptr;
    prDomNodeAppendElement(parent, tag, nullptr, &element);
    return decorated(element, className, text);
}

PrDomElement* Conversation::add(PrDomElement* parent, PrStringView tag, PrStringView className, PrStringView text) {
    return add(nodeOf(parent), tag, className, text);
}

// Places the part `key` at the cursor: the subtree that the conversation keeps for it if it was built from what
// `signature` says, or else a new one that `build` makes in its place.
template <typename Build>
PrDomElement* Conversation::put(Cursor& cursor, uint64_t key, uint64_t signature, Build build) {
    Item* item = items.get(key);
    if (item != nullptr && item->signature != signature) {
        forget(key);
        item = nullptr;
    }
    if (item == nullptr) {
        // The new subtree's reference is the conversation's.
        item = &items.set(key, Item{.element = build(), .signature = signature});
    }
    item->generation = generation;
    PrDomNode* element = nodeOf(item->element);
    if (element != cursor.next)
        prDomNodeInsertBefore(cursor.parent, element, cursor.next);
    cursor.next = prDomNodeNextSibling(element);
    return item->element;
}

// Removes the part `key` from the page, and lets go of its subtree.
void Conversation::forget(uint64_t key) {
    Item* item = items.get(key);
    if (item == nullptr)
        return;
    prDomNodeRemove(nodeOf(item->element));
    prDomNodeRelease(nodeOf(item->element));
    items.erase(key);
    widgets.erase(key);
}

// Makes a disclosure for the part `key`: a details element whose summary the caller fills, and whose body fill() makes
// once it opens. Writes the summary to `summary`.
PrDomElement* Conversation::disclosure(uint64_t key, PrStringView className, PrDomElement* PR_NULLABLE* PR_NONNULL summary) {
    PrDomElement* details = make("details", className);
    char part[24];
    prDomElementSetAttribute(details, "data-part", formatToBuffer(Span(part), "{}", key));
    *summary = add(details, "summary");
    if (open.contains(key)) {
        prDomElementSetAttribute(details, "open", "");
        fill(key, details);
    }
    return details;
}

void Conversation::preformatted(PrDomElement* parent, PrStringView text, PrStringView className) {
    PrStringView shown = clipped(text, kShownBytes);
    add(parent, "pre", className, shown);
    if (shown.size < text.size) {
        char more[64];
        add(parent, "div", "meta", formatToBuffer(Span(more), "{} more bytes", text.size - shown.size));
    }
}

// Fills the body of the disclosure of part `key`: a call's input and result, or one of the harness's records.
void Conversation::fill(uint64_t key, PrDomElement* details) {
    const Transcript& t = *model.transcript;
    uint32_t entry = entryOf(key);
    if (entry >= t.entries.count())
        return;
    const Entry& e = t.entries[entry];
    switch (kindOf(key)) {
        case PartKind_Block: {
            if (blockOf(key) >= e.blocks.count())
                return;
            const Block& block = e.blocks[blockOf(key)];
            preformatted(details, block.input, "block");
            if (const Block* result = resultOf(t, block))
                preformatted(details, result->text, result->error ? "block error" : "block primary");
            return;
        }
        case PartKind_Context:
            if (blockOf(key) < e.blocks.count())
                preformatted(details, e.blocks[blockOf(key)].text, "block");
            return;
        case PartKind_Event:
            for (const RecordRange& range : e.records)
                preformatted(details, t.record(range), "block");
            return;
        default:
            return;
    }
}

// Sets `text` as Markdown in a shadow root of `host`. Raw HTML shows as it is written, with GFM's disallowed tags
// escaped, and styles nothing outside the root. No script runs in the page, and a destination that can run code or read
// local files is dropped.
void Conversation::markdown(PrDomElement* host, PrStringView text) {
    PrDomShadowRootInit init = prDomShadowRootInitDefault(PrDomShadowRootMode_Open);
    PrDomShadowRoot* shadow = nullptr;
    if (prDomElementAttachShadow(host, &init, &shadow) != PrStatus_Ok)
        return;
    // Every response's root adopts the one Markdown sheet.
    prCssShadowRootSetAdoptedStyleSheets(shadow, &markdownSheet, 1);
    PrDomElement* body = add(prDomShadowRootAsNode(shadow), "div", "body");
    PrMarkdownOptions options = prMarkdownOptionsDefault();
    options.rawHtml = PrMarkdownRawHtml_Filter;
    options.destinations = PrMarkdownDestinations_Safe;
    prHtmlSetMarkdown(body, text, &options);
}

// Appends the iframe of a visual to `parent`: its code after the theme, sandboxed to scripts of an opaque origin of its
// own.
PrDomElement* Conversation::widget(PrDomElement* parent, PrStringView code) {
    PrDomElement* frame = add(parent, "iframe");
    String source = format("<!DOCTYPE html><html data-mode={}><meta charset=utf-8><style>{}{}</style>{}",
        dark ? "dark" : "light", themeCss, kWidgetCss, kWidgetScript);
    source.append(code);
    prDomElementSetAttribute(frame, "sandbox", "allow-scripts");
    prDomElementSetAttribute(frame, "title", "visual");
    prDomElementSetAttribute(frame, "srcdoc", source);
    return frame;
}

// Makes a call as what it makes, for the tools that the Claude app shows that way, or as a call that opens to its input
// and its result. Returns null for a call that shows nothing.
PrDomElement* Conversation::buildCall(uint32_t entry, uint32_t index) {
    const Transcript& t = *model.transcript;
    const Block& call = t.entries[entry].blocks[index];
    PrStringView name = call.name;
    uint64_t key = keyOf(PartKind_Block, entry, index);
    PrDomElement* part = make("div", "part");
    if (name == kPlanTool && plan.entry == entry && plan.block == index) {
        PrDomElement* card = add(part, "div", "card plan");
        for (const PlanItem& item : planItems) {
            PrDomElement* row = add(card, "label", item.status);
            PrDomElement* check = add(row, "input");
            prDomElementSetAttribute(check, "type", "checkbox");
            prDomElementSetAttribute(check, "disabled", "");
            if (item.status == "completed")
                prDomElementSetAttribute(check, "checked", "");
            add(row, "span", {}, item.content);
        }
        return part;
    }
    if (name == kWidgetTool) {
        PrJsonValueIndex input = inputOf(json, call);
        prDomElementSetAttribute(part, "class", "part widget");
        add(part, "div", "meta", stringIn(json, input, "title"));
        PrDomElement* card = add(part, "div", "card");
        widgets.set(key, widget(card, stringIn(json, input, "widget_code")));
        return part;
    }
    if (name == kWrapUpTool) {
        PrJsonValueIndex input = inputOf(json, call);
        PrDomElement* card = add(part, "div", "card wrapup");
        add(card, "div", "recap", stringIn(json, input, "recap"));
        PrStringView ask = stringIn(json, input, "ask");
        if (ask.size != 0)
            add(card, "div", "ask", ask);
        PrJsonValueIndex actions = prJsonMember(json, input, "actions");
        bool answered = (typed != kNone && typed > entry) || !model.unsent.isEmpty();
        if (answered || prJsonCount(json, actions) == 0)
            return part;
        PrDomElement* row = add(card, "div", "actions");
        for (PrJsonValueIndex at = prJsonFirst(json, actions); at != kPrJsonMissing; at = prJsonAfter(json, actions, at)) {
            PrStringView label = stringIn(json, at, "label");
            PrDomElement* button = add(row, "button", {}, label);
            prDomElementSetAttribute(button, "data-reply", label);
        }
        return part;
    }
    if (name == kSendFileTool) {
        PrJsonValueIndex input = inputOf(json, call);
        PrStringView caption = stringIn(json, input, "caption");
        if (caption.size != 0)
            add(part, "div", {}, caption);
        PrJsonValueIndex files = prJsonMember(json, input, "files");
        for (PrJsonValueIndex at = prJsonFirst(json, files); at != kPrJsonMissing; at = prJsonAfter(json, files, at)) {
            PrStringView file = prFilePathName(prJsonString(json, at));
            PrDomElement* card = add(part, "div", "file");
            // The file's type is its extension in capitals, without its dot.
            PrStringView extension = prFilePathExtension(file);
            String type;
            for (size_t i = extension.size != 0 ? 1 : 0; i < extension.size; ++i)
                type.append(prAsciiUpper(extension.data[i]));
            if (!type.isEmpty())
                add(card, "span", "badge", type);
            add(card, "span", {}, file);
        }
        return part;
    }
    if (!model.events && (name == kPlanTool || name == kGuideTool)) {
        prDomNodeRelease(nodeOf(part));
        return nullptr;
    }
    PrDomElement* summary = nullptr;
    PrDomElement* details = disclosure(key, {}, &summary);
    prDomNodeAppendChild(nodeOf(part), nodeOf(details));
    prDomNodeRelease(nodeOf(details));
    add(summary, "span", "tool", toolLabel(name));
    add(summary, "span", "about mono", call.summary);
    const Block* result = resultOf(t, call);
    if (result == nullptr)
        add(summary, "span", "running");
    else if (result->error)
        add(summary, "span", "badge danger", "error");
    return part;
}

// Places the blocks of an assistant's reply in its column, each keyed by its index, so that a block keeps its subtree
// as the blocks after it arrive.
void Conversation::showAssistant(PrDomElement* message, uint32_t entry) {
    const Transcript& t = *model.transcript;
    const Entry& e = t.entries[entry];
    Cursor cursor{nodeOf(message), prDomNodeFirstChild(nodeOf(message))};
    for (uint32_t i = 0; i < e.blocks.count(); ++i) {
        const Block& block = e.blocks[i];
        uint64_t key = keyOf(PartKind_Block, entry, i);
        switch (block.kind) {
            case BlockKind_Text:
                put(cursor, key, textSignature(PartKind_Block, BlockKind_Text, block.text), [&] {
                    PrDomElement* host = make("div", "markdown");
                    markdown(host, block.text);
                    return host;
                });
                break;
            case BlockKind_Thinking: {
                // Thinking shows as it is, in italics, as Claude Code shows it. Thinking whose text the model withheld
                // shows only while the harness's records do.
                if (block.text.isEmpty() && !model.events)
                    break;
                put(cursor, key, textSignature(PartKind_Block, BlockKind_Thinking, block.text), [&] {
                    if (block.text.isEmpty())
                        return make("div", "meta faint", "Thought");
                    return make("div", "thought", prStringTrim(block.text));
                });
                break;
            }
            case BlockKind_ToolUse: {
                const Block* result = resultOf(t, block);
                bool planShown = plan.entry == entry && plan.block == i;
                bool answered = (typed != kNone && typed > entry) || !model.unsent.isEmpty();
                // The text is the call's name and summary, and the plan that shows, which changes as later calls
                // advance it.
                uint64_t text = prHashString(block.summary, prHashString(block.name, 0));
                for (uint32_t p = 0; planShown && p < planItems.count(); ++p) {
                    text = prHashString(planItems[p].status, text);
                    text = prHashString(planItems[p].content, text);
                }
                uint64_t signature = partSignature(PartInputs{
                    .text = text,
                    .theme = block.name == kWidgetTool ? themeGeneration : 0,
                    .part = PartKind_Block,
                    .block = BlockKind_ToolUse,
                    .result = result != nullptr,
                    .failed = result != nullptr && result->error,
                    .plan = planShown,
                    .answered = answered,
                    .events = model.events,
                });
                Item* kept = items.get(key);
                if (kept != nullptr && kept->signature == signature) {
                    put(cursor, key, signature, [] { return static_cast<PrDomElement*>(nullptr); });
                    break;
                }
                // The part that is out of date goes before its replacement is built, which registers the replacement's
                // widget under the same key.
                forget(key);
                PrDomElement* built = buildCall(entry, i);
                if (built == nullptr)
                    break;
                put(cursor, key, signature, [&] { return built; });
                break;
            }
            case BlockKind_Image:
            case BlockKind_ToolResult:
            case BlockKind_Other: {
                PrStringView label = block.kind == BlockKind_Image ? block.text.view() : block.name.view();
                put(cursor, key, textSignature(PartKind_Block, block.kind, label), [&] {
                    PrDomElement* badge = make("div", "part");
                    add(badge, "span", "badge", label);
                    return badge;
                });
                break;
            }
            default:
                break;
        }
    }
}

// Places an entry of the conversation, or nothing for a user message that only answers tool calls, whose results show
// with their calls. While the harness's records show, the context in a user's message shows before what the user typed,
// and the harness's own records show as a line that opens to the record.
void Conversation::showEntry(Cursor& cursor, uint32_t entry) {
    const Transcript& t = *model.transcript;
    const Entry& e = t.entries[entry];
    String text = typedText(e);
    bool message = !text.isEmpty() || e.kind == EntryKind_Assistant;
    if (e.answers || (!message && !model.events))
        return;
    if (model.events && e.kind == EntryKind_User && !e.meta) {
        for (uint32_t i = 0; i < e.blocks.count(); ++i) {
            if (!e.blocks[i].context)
                continue;
            uint64_t key = keyOf(PartKind_Context, entry, i);
            put(cursor, key, textSignature(PartKind_Context, BlockKind_Text, e.blocks[i].text), [&] {
                PrStringView text = prStringTrim(e.blocks[i].text);
                size_t end = 1;
                while (end < text.size && text.data[end] != '>' && text.data[end] != ' ')
                    ++end;
                size_t inside = prStringFindByte(text, '>');
                PrStringView about = inside < text.size ? prStringTrim(prStringFrom(text, inside + 1)) : PrStringView{};
                about = prStringSlice(about, 0, prStringFindByte(about, '\n'));
                PrDomElement* summary = nullptr;
                PrDomElement* details = disclosure(key, "part", &summary);
                add(summary, "span", "meta", prStringSlice(text, 1, end - 1));
                add(summary, "span", "about small", clipped(about, 200));
                return details;
            });
        }
        if (text.isEmpty())
            return;
    }
    if (!message) {
        uint64_t key = keyOf(PartKind_Event, entry);
        PrStringView kind = !e.subtype.isEmpty() ? e.subtype.view() : e.meta ? PrStringView("context") : e.type.view();
        PrStringView about = e.summary;
        if (about.size == 0 && e.blocks.count() != 0)
            about = e.blocks[0].text;
        uint64_t shown = prHashString(about, prHashString(kind, 0));
        put(cursor, key, partSignature(PartInputs{.text = shown, .part = PartKind_Event}), [&] {
            PrDomElement* summary = nullptr;
            PrDomElement* details = disclosure(key, "part", &summary);
            add(summary, "span", "meta", kind);
            add(summary, "span", "about small", clipped(about, 200));
            return details;
        });
    } else if (e.kind == EntryKind_Assistant) {
        uint64_t signature = partSignature(PartInputs{.part = PartKind_Assistant});
        PrDomElement* turn = put(cursor, keyOf(PartKind_Assistant, entry), signature, [&] { return make("div", "assistant"); });
        showAssistant(turn, entry);
    } else {
        put(cursor, keyOf(PartKind_User, entry), textSignature(PartKind_User, BlockKind_Text, text), [&] {
            PrDomElement* line = make("div", "user");
            add(line, "div", "bubble", text);
            return line;
        });
    }
}

void Conversation::show(const ConversationModel& next) {
    if (page == nullptr || column == nullptr || next.transcript == nullptr)
        return;
    const Transcript& t = *next.transcript;
    // The plan as the newest of its calls has left it, and the newest entry that the user typed.
    ShowInputs inputs{
        .transcript = uint64_t(uintptr_t(&t)),
        .revision = t.revision,
        .theme = themeGeneration,
        .lastUnsent = next.unsent.isEmpty() ? 0 : prHashString(next.unsent.last(), 0),
        .unsent = next.unsent.count(),
        .events = next.events,
    };
    uint64_t key = prHashBytes(&inputs, sizeof inputs, 0);
    if (key == shownKey)
        return;
    shownKey = key;
    model = next;
    planItems.clear();
    plan = BlockRef{};
    typed = kNone;
    for (uint32_t entry : t.conversation) {
        const Entry& e = t.entries[entry];
        if (!typedText(e).isEmpty())
            typed = entry;
        for (uint32_t i = 0; i < e.blocks.count(); ++i) {
            if (e.blocks[i].kind == BlockKind_ToolUse && e.blocks[i].name == kPlanTool) {
                plan = BlockRef{entry, i};
                applyPlan(json, &planItems, e.blocks[i]);
            }
        }
    }

    bool end = atEnd();
    ++generation;
    Cursor cursor{nodeOf(column), prDomNodeFirstChild(nodeOf(column))};
    for (uint32_t entry : t.conversation)
        showEntry(cursor, entry);
    for (uint32_t i = 0; i < next.unsent.count(); ++i) {
        const String& text = next.unsent[i];
        put(cursor, keyOf(PartKind_Unsent, i), textSignature(PartKind_Unsent, BlockKind_Text, text), [&] {
            PrDomElement* line = make("div", "user");
            add(line, "div", "bubble", text);
            add(line, "div", "meta faint", "Not sent: the example runs no agent");
            return line;
        });
    }
    // The parts that this show did not place are gone, and so are their subtrees.
    Array<uint64_t> gone;
    for (uint32_t i = 0; i < items.count(); ++i) {
        if (items.values()[i].generation != generation)
            gone.push(items.keys()[i]);
    }
    for (uint64_t stale : gone)
        forget(stale);
    fitWidgets();
    followEnd(end);
    ++revision;
}

void Conversation::clear() {
    for (const Item& item : items.values()) {
        prDomNodeRemove(nodeOf(item.element));
        prDomNodeRelease(nodeOf(item.element));
    }
    items.clear();
    widgets.clear();
    open.clear();
    shownKey = ~uint64_t(0);
    if (page != nullptr) {
        PrCssScrollToOptions top{.hasLeft = true, .hasTop = true};
        prHtmlWindowScroll(prHtmlPageWindow(page), &top);
    }
    ++revision;
}

// Sizes each visual's iframe to its document's content, which the visual's own layout gives.
void Conversation::fitWidgets() {
    for (PrDomElement* frame : widgets.values()) {
        PrHtmlElement* container = prHtmlElementQuery(prDomElementAsEventTarget(frame));
        PrHtmlWindow* inner = container != nullptr ? prHtmlElementContentWindow(container) : nullptr;
        PrDomDocument* content = inner != nullptr ? prHtmlWindowDocument(inner) : nullptr;
        PrDomElement* root = content != nullptr ? prDomDocumentElement(content) : nullptr;
        if (root == nullptr)
            continue;
        uint32_t height = uint32_t(prF64Ceil(prCssElementGetBoundingClientRect(root).height));
        char style[32];
        PrStringView want = formatToBuffer(Span(style), "height: {}px", height);
        if (prDomElementGetAttribute(frame, "style") != want)
            prDomElementSetAttribute(frame, "style", want);
    }
}

bool Conversation::atEnd() {
    PrHtmlWindow* w = prHtmlPageWindow(page);
    PrDomElement* root = prDomDocumentElement(document());
    if (root == nullptr)
        return true;
    return prHtmlWindowScrollY(w) + prHtmlWindowInnerHeight(w) >= double(prCssElementScrollHeight(root)) - 2;
}

// Keeps the end of the conversation in view if it was in view before the page changed.
void Conversation::followEnd(bool wasAtEnd) {
    if (!wasAtEnd)
        return;
    scrollTo(-1);
}

} // namespace harness

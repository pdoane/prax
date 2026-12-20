// webkit_host: runs the system's WebKit, as Safari uses it, in a web view of lib/webview's WebKit backend, the same
// engine as the viewer's, so that tools/browsers/browsers.py can compare the engine with it and the probes and stills
// can capture it. The application is headless: no window of it is seen and it never takes focus.
//
// It loads the URL that it is given, over a data store that keeps nothing, so that no profile, tab or extension of the
// developer's Safari runs beside it. It runs until it is stopped. It prints the processes that WebKit runs the page in
// (`web <pid>`, `gpu <pid>` and `network <pid>`, for those that WebKit names), one per line as each starts, so that the
// runner counts their time on cores with the host's own. WebKit launches them as services, not as its children.
//
// With --screenshot, it instead writes the page as it is displayed to a PNG once the page has loaded and its fonts are
// ready, and exits. --size sets the viewport in CSS pixels, 1024x768 by default. --pixel-ratio sets the pixels per CSS
// pixel that WebKit renders at, in place of the display's, and the screenshot has that many pixels per CSS pixel.
//
// With --pdf, it instead prints the page to a PDF once the page has loaded and its fonts are ready, and exits. The
// paper has the size that the document's `@page` rule gives, read from its style sheets, or US Letter if no rule gives
// one, with no margins of the paper's own.
//
// With --keys, it instead runs the steps of a probe page (tools/browsers/probe.py) once the page has loaded and its
// fonts are ready: it calls the page's probeKey() for each step, presses the key or turns the wheel that the step names
// as a user's input (prWebViewSendInput), or waits for its pause, and once probeKey() returns null, prints the page's
// window.probeReport as JSON on one line, and exits. A key is named as KeyboardEvent.key names it, and is pressed at
// the key that types it on a US layout.
//
// --appearance dark shows the page for a user who prefers a dark color scheme, and --appearance light for one who
// prefers a light one, which is the default.
//
// Usage: webkit_host [--screenshot <png> | --pdf <pdf> | --keys] [--size WxH] [--pixel-ratio <pixels per px>]
//                    [--appearance light|dark] <url>

#include "pr/app.h"
#include "pr/app_select.h"
#include "pr/assert.h"
#include "pr/json.h"
#include "pr/string_ops.h"
#include "pr/webview.h"
#include "pr/webview_select.h"

#include "tools/harness/harness_png.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace harness;
using namespace pr;

namespace {

// How often the host looks for the processes that WebKit has started.
constexpr std::chrono::milliseconds kProcessPoll{5};

// Waits for the page's fonts, which load after the load event, and for two frames after them. Resolves to the device
// pixels per CSS pixel, and the size that the first `@page` rule without a selector gives in CSS px, or null.
constexpr const char* kReady = "(async () => {  await document.fonts.ready;"
    "  await new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r)));"
    "  for (const sheet of document.styleSheets)    for (const rule of sheet.cssRules)"
    "      if (rule instanceof CSSPageRule && rule.selectorText === '') {"
    "        const size = /^([\\d.]+)px ([\\d.]+)px$/.exec(rule.style.getPropertyValue('size'));"
    "        if (size) return [devicePixelRatio, parseFloat(size[1]), parseFloat(size[2])];      }"
    "  return [devicePixelRatio, 0, 0];})()";

struct Host {
    PrApp* app = nullptr;
    PrWebView* browser = nullptr;
    std::string url;

    // What the host does with the page: writes it to a PNG, prints it to a PDF, or runs its probe steps. With none of
    // them, it runs until stopped.
    std::string screenshot;         // where to write the page, or empty
    std::string pdf;                // where to print the page, or empty
    bool keys = false;

    PrUVec2 size{1024, 768};
    float pixelRatio = 0;
    PrAppUserPreferences preferences = prAppUserPreferencesDefault();

    // The process last printed for each role, and the thread that wakes the application to look again. WebKit may move
    // the page to another content process as its navigation commits, so the host looks until the page has loaded.
    int32_t named[3] = {};
    std::atomic<bool> polling{true};
    std::thread poller;
};

void stop(Host& h, int status) {
    prAppExit(h.app, status);
}

// Prints each process that WebKit runs the page in and that has not been printed for its role.
void nameProcesses(Host& h) {
    PrWebViewProcess processes[3];
    uint32_t count = prWebViewProcesses(h.browser, processes, 3);
    static const char* const kRoles[] = {"web", "gpu", "network"};
    for (uint32_t i = 0; i < count && i < 3; ++i) {
        PrWebViewProcessRole role = processes[i].role;
        if (role >= 3 || h.named[role] == processes[i].id)
            continue;
        h.named[role] = processes[i].id;
        std::printf("%s %d\n", kRoles[role], processes[i].id);
        std::fflush(stdout);
    }
}

void captured(void* context, PrStatus status, PrPixelView pixels) {
    Host& h = *static_cast<Host*>(context);
    bool ok = status == PrStatus_Ok;
    if (ok) {
        std::vector<uint8_t> rgba(size_t(pixels.extent.x) * pixels.extent.y * 4);
        harnessStraightRgba(pixels, rgba.data());
        ok =
            harnessWritePng(h.screenshot.c_str(), PrPixelView{rgba.data(), size_t(pixels.extent.x) * 4, pixels.extent});
    }
    if (!ok)
        std::fprintf(stderr, "webkit_host: no screenshot of %s\n", h.url.c_str());
    stop(h, ok ? 0 : 1);
}

void printed(void* context, PrStatus status) {
    Host& h = *static_cast<Host*>(context);
    if (status != PrStatus_Ok)
        std::fprintf(stderr, "webkit_host: the print of %s did not save\n", h.url.c_str());
    stop(h, status == PrStatus_Ok ? 0 : 1);
}

// Returns the key of UI Events name `name`: a named key, or else the printable key of its single ASCII character, or
// PrAppKey_Unknown.
PrAppKey keyNamed(PrStringView name) {
    for (uint32_t key = PrAppKey_Left; key <= PrAppKey_F20; ++key) {
        if (prAppKeyName(PrAppKey(key)) == name)
            return PrAppKey(key);
    }
    if (name.size == 1 && uint8_t(name.data[0]) < 128)
        return PrAppKey(prAsciiUpper(name.data[0]));
    return PrAppKey_Unknown;
}

// Returns the code of the key that types `key` on a US layout, or PrAppKeyCode_Unidentified.
PrAppKeyCode codeOf(PrAppKey key) {
    if (key >= 'A' && key <= 'Z')
        return PrAppKeyCode(PrAppKeyCode_KeyA + (key - 'A'));
    if (key >= '0' && key <= '9')
        return PrAppKeyCode(PrAppKeyCode_Digit0 + (key - '0'));
    struct Printable {
        char character;
        PrAppKeyCode code;
    };
    constexpr Printable kPrintable[] = {
        {' ', PrAppKeyCode_Space}, {'-', PrAppKeyCode_Minus}, {'=', PrAppKeyCode_Equal},
        {'[', PrAppKeyCode_BracketLeft}, {']', PrAppKeyCode_BracketRight}, {'\\', PrAppKeyCode_Backslash},
        {';', PrAppKeyCode_Semicolon}, {'\'', PrAppKeyCode_Quote}, {',', PrAppKeyCode_Comma},
        {'.', PrAppKeyCode_Period}, {'/', PrAppKeyCode_Slash}, {'`', PrAppKeyCode_Backquote},
    };
    for (const Printable& printable : kPrintable) {
        if (key == PrAppKey(printable.character))
            return printable.code;
    }
    // A named key's code has its name, as the arrows, the editing keys and the function keys do.
    PrStringView name = prAppKeyName(key);
    for (uint32_t code = 0; code < PrAppKeyCode_Count; ++code) {
        if (name.size != 0 && prAppKeyCodeName(PrAppKeyCode(code)) == name)
            return PrAppKeyCode(code);
    }
    return PrAppKeyCode_Unidentified;
}

void nextStep(Host& h);

void stepDone(void* context, PrStatus status, PrStringView json) {
    Host& h = *static_cast<Host*>(context);
    if (status != PrStatus_Ok) {
        std::fprintf(stderr, "webkit_host: a step of %s failed: %.*s\n", h.url.c_str(), int(json.size), json.data);
        stop(h, 1);
        return;
    }
    nextStep(h);
}

void inputDone(void* context, PrStatus) {
    nextStep(*static_cast<Host*>(context));
}

void reported(void* context, PrStatus status, PrStringView json) {
    Host& h = *static_cast<Host*>(context);
    if (status != PrStatus_Ok || json.size == 0) {
        std::fprintf(stderr, "webkit_host: %s reported nothing\n", h.url.c_str());
        stop(h, 1);
        return;
    }
    std::printf("%.*s\n", int(json.size), json.data);
    std::fflush(stdout);
    stop(h, 0);
}

// Carries out the step that the page's probeKey() returned, as JSON: a pause, a turn of the wheel, a key, or null for
// the end, which prints the page's report.
void step(void* context, PrStatus status, PrStringView text) {
    Host& h = *static_cast<Host*>(context);
    PrJson* json = prJsonCreate();
    if (status != PrStatus_Ok || !prJsonParse(json, text, nullptr)) {
        std::fprintf(stderr, "webkit_host: %s gave no step: %.*s\n", h.url.c_str(), int(text.size), text.data);
        prJsonDestroy(json);
        stop(h, 1);
        return;
    }
    auto number = [&](PrJsonValueIndex object, const char* name) {
        return prJsonNumber(json, prJsonMember(json, object, name), 0);
    };
    PrJsonValueIndex pause = prJsonMember(json, 0, "pause");
    PrJsonValueIndex wheel = prJsonMember(json, 0, "wheel");
    PrJsonValueIndex key = prJsonMember(json, 0, "key");
    PrStatus sent = PrStatus_Ok;
    if (prJsonKind(json, 0) == PrJsonKind_Null) {
        prWebViewEvaluate(h.browser, "window.probeReport", reported, &h);
    } else if (pause != kPrJsonMissing) {
        std::string wait = "new Promise(r => setTimeout(r, " + std::to_string(prJsonNumber(json, pause, 0)) + "))";
        prWebViewEvaluate(h.browser, wait, stepDone, &h);
    } else if (wheel != kPrJsonMissing) {
        PrAppEvent event{.kind = PrAppEventKind_Scroll};
        event.scroll = {
            .position = {float(number(wheel, "x")), float(number(wheel, "y"))},
            .delta = {float(number(wheel, "deltaX")), float(number(wheel, "deltaY"))},
            .unit = PrAppScrollUnit_Pixel,
        };
        sent = prWebViewSendInput(h.browser, &event, 1, inputDone, &h);
    } else {
        PrAppModifierFlags modifiers = 0;
        PrJsonValueIndex names = prJsonMember(json, 0, "modifiers");
        for (uint32_t i = 0; i < prJsonCount(json, names); ++i) {
            PrStringView name = prJsonString(json, prJsonElement(json, names, i));
            modifiers |= name == "Shift" ? PrAppModifierFlag_Shift : 0;
            modifiers |= name == "Control" ? PrAppModifierFlag_Control : 0;
            modifiers |= name == "Alt" ? PrAppModifierFlag_Alt : 0;
            modifiers |= name == "Meta" ? PrAppModifierFlag_Super : 0;
        }
        PrAppKey pressed = keyNamed(prJsonString(json, key));
        PrAppEvent events[2] = {};
        for (uint32_t i = 0; i < 2; ++i) {
            events[i].kind = i == 0 ? PrAppEventKind_KeyDown : PrAppEventKind_KeyUp;
            events[i].modifiers = modifiers;
            events[i].keyboard = {.key = pressed, .code = codeOf(pressed)};
        }
        sent = prWebViewSendInput(h.browser, events, 2, inputDone, &h);
    }
    std::string named(text.data != nullptr ? text.data : "", text.size);
    prJsonDestroy(json);
    if (sent != PrStatus_Ok) {
        std::fprintf(stderr, "webkit_host: the step %s is not input that WebKit takes\n", named.c_str());
        stop(h, 1);
    }
}

void nextStep(Host& h) {
    prWebViewEvaluate(h.browser, "window.probeKey()", step, &h);
}

void ready(void* context, PrStatus status, PrStringView json) {
    Host& h = *static_cast<Host*>(context);
    std::string text(json.data != nullptr ? json.data : "", json.size);
    double ratio = 0;
    double paperWidth = 0;
    double paperHeight = 0;
    if (status != PrStatus_Ok || std::sscanf(text.c_str(), "[%lf,%lf,%lf]", &ratio, &paperWidth, &paperHeight) != 3 ||
            !(ratio > 0)) {
        std::fprintf(stderr, "webkit_host: %s did not become ready: %s\n", h.url.c_str(), text.c_str());
        stop(h, 1);
        return;
    }
    if (h.keys) {
        nextStep(h);
        return;
    }
    if (!h.pdf.empty()) {
        PrVec2 paper{float(paperWidth), float(paperHeight)};
        if (prWebViewPrint(h.browser, h.pdf, paper, printed, &h) != PrStatus_Ok) {
            std::fprintf(stderr, "webkit_host: this browser does not print\n");
            stop(h, 1);
        }
        return;
    }
    PrUVec2 pixels{uint32_t(double(h.size.x) * ratio + 0.5), uint32_t(double(h.size.y) * ratio + 0.5)};
    prWebViewCapture(h.browser, PrRect{0, 0, float(h.size.x), float(h.size.y)}, pixels, captured, &h);
}

void loaded(void* context, PrStatus status) {
    Host& h = *static_cast<Host*>(context);
    nameProcesses(h);
    h.polling = false;
    if (h.screenshot.empty() && h.pdf.empty() && !h.keys)
        return;
    if (status != PrStatus_Ok) {
        std::fprintf(stderr, "webkit_host: %s did not load\n", h.url.c_str());
        stop(h, 1);
        return;
    }
    prWebViewEvaluate(h.browser, kReady, ready, &h);
}

int usage() {
    std::fprintf(stderr, "usage: webkit_host [--screenshot <png> | --pdf <pdf> | --keys] [--size WxH] "
        "[--pixel-ratio <pixels per px>] [--appearance light|dark] <url>\n");
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    Host h;
    // Every option but --keys takes a value, and the URL comes last.
    int i = 1;
    while (i < argc - 1) {
        const char* option = argv[i];
        if (std::strcmp(option, "--keys") == 0) {
            h.keys = true;
            ++i;
            continue;
        }
        const char* value = argv[i + 1];
        i += 2;
        if (std::strcmp(option, "--screenshot") == 0) {
            h.screenshot = value;
        } else if (std::strcmp(option, "--pdf") == 0) {
            h.pdf = value;
        } else if (std::strcmp(option, "--pixel-ratio") == 0) {
            if (std::sscanf(value, "%f", &h.pixelRatio) != 1 || !(h.pixelRatio > 0))
                return usage();
        } else if (std::strcmp(option, "--appearance") == 0) {
            if (std::strcmp(value, "dark") != 0 && std::strcmp(value, "light") != 0)
                return usage();
            h.preferences.colorScheme =
                std::strcmp(value, "dark") == 0 ? PrAppColorScheme_Dark : PrAppColorScheme_Light;
        } else if (std::strcmp(option, "--size") != 0 ||
                std::sscanf(value, "%ux%u", &h.size.x, &h.size.y) != 2 || h.size.x == 0 || h.size.y == 0) {
            return usage();
        }
    }
    if (i != argc - 1 || int(!h.screenshot.empty()) + int(!h.pdf.empty()) + int(h.keys) > 1)
        return usage();
    h.url = argv[argc - 1];
    PrAppOptions options{.headless = true};
    h.app = prAppCreate(PrAppBackend_Default, &options);
    return prAppRun(h.app, {
        .context = &h,
        .start = [](void* context, PrApp* app) {
            Host& h = *static_cast<Host*>(context);
            PrWebViewDesc desc{.viewport = h.size, .pixelRatio = h.pixelRatio, .preferences = &h.preferences};
            if (prWebViewCreate(PrWebViewBackend_WebKit, &desc, &h.browser) != PrStatus_Ok) {
                std::fprintf(stderr, "webkit_host: no browser\n");
                prAppExit(app, 1);
                return false;
            }
            // The processes start once the page begins to load, so the host looks for them until it has them all.
            h.poller = std::thread([&h, app] {
                while (h.polling) {
                    std::this_thread::sleep_for(kProcessPoll);
                    prAppWake(app);
                }
            });
            prWebViewLoad(h.browser, h.url, loaded, &h);
            return true;
        },
        .event = [](void* context, PrApp*, const PrAppEvent* event) {
            Host& h = *static_cast<Host*>(context);
            if (event->kind == PrAppEventKind_Wake && h.browser != nullptr && h.polling)
                nameProcesses(h);
        },
        .shutdown = [](void* context, PrApp*) {
            Host& h = *static_cast<Host*>(context);
            h.polling = false;
            if (h.poller.joinable())
                h.poller.join();
            prWebViewDestroy(h.browser);
            h.browser = nullptr;
        },
    });
}

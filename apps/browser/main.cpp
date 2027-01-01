// The browser example: a web browser in a window, with tabs, whose pages' scripts run, rendered through lib/layout and
// lib/draw, inside chrome built with Studio Kit.
//
// Usage: browser [--cache <directory>] [--default-charset <label>] [--stats] [<url | path | search>...]
//
// Each argument opens a tab, read as the address bar reads its text (addressResolve). With none, the browser opens a
// tab on the start page. The network is lib/net's sockets, with the platform's TLS, under lib/http and lib/fetch, and
// an HTTP cache on disk, where the platform keeps a user's caches or in the directory that --cache names, as pr_shell's
// --cache does. Local storage, the favorites and the history are on disk too, where the platform keeps a user's data.
// --default-charset reads the documents that name no charset in that one, in place of windows-1252. --stats prints a
// line of the frames' statistics once a second while the window renders: the frames rendered, the time that the
// window's thread and the GPU spent on each, the causes that asked for them, and the work that the renderer prepared
// for the last, with its layers by cause and its pipelines. The command Show Statistics shows the same figures on a
// panel over the page. Each navigation that the address bar or an argument starts prints how long it took to settle:
// until its document is complete and the last frame shows all of it.
//
// main() reads the arguments and runs the application, whose start composes the browser and whose shutdown frees it.
// Each tab is a page (pr/html_page.h), the navigable that loads each document, with its view (pr/html_view.h) and a
// compositor of its own. One script engine (pr/html_js.h) runs the scripts of every page, on the agent that runs their
// event loop. The chrome is a layout tree of its own, which lib/ui and Studio Kit build each frame (chrome.cpp). A
// frame presents the active tab's compositor, and renders the page's list into the page's box and the chrome's list
// over the window, in one pass.

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_select.h"
#include "pr/assert.h"
#include "pr/audio_select.h"
#include "pr/callback.h"
#include "pr/charset.h"
#include "pr/command.h"
#include "pr/compress_select.h"
#include "pr/count_of.h"
#include "pr/draw_list.h"
#include "pr/draw_select.h"
#include "pr/fetch_intercept.h"
#include "pr/fetch_select.h"
#include "pr/file.h"
#include "pr/file_select.h"
#include "pr/font_select.h"
#include "pr/gpu_select.h"
#include "pr/http_select.h"
#include "pr/image_select.h"
#include "pr/kit_theme.h"
#include "pr/layout_tree.h"
#include "pr/media_select.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/stdio.h"
#include "pr/storage_disk.h"
#include "pr/storage_memory.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/svg_glyph.h"
#include "pr/task_select.h"
#include "pr/text_buffer.h"
#include "pr/text_select.h"
#include "pr/tls_select.h"

#include "apps/browser/address.h"
#include "apps/browser/browser.h"
#include "apps/browser/commands.h"
#include "apps/browser/icons.h"

using namespace browser;
using namespace pr;

namespace {

// The most that the HTTP cache holds.
constexpr uint64_t kCacheBytes = uint64_t(256) << 20;

void printConsole(void*, PrJsRealm*, PrHtmlJsConsoleLevel, uint32_t depth, PrStringView text) {
    PrTextBuffer line = {};
    for (uint32_t i = 0; i < depth; ++i)
        prTextBufferAppend(&line, "  ");
    prTextBufferAppend(&line, text);
    prTextBufferAppendChar(&line, '\n');
    PrStringView view = prTextBufferView(&line);
    prStdioStreamWrite(PrStdioStream_Error, PrByteView{reinterpret_cast<const uint8_t*>(view.data), view.size});
    prTextBufferReset(&line);
}

// Returns the directory `name` under `root`, a directory that the platform names, which this releases, or the empty
// string if the platform names none.
String userDirectory(PrRawString root, const char* name) {
    String directory;
    if (!prRawStringIsEmpty(&root))
        directory = format("{}/Prax/Browser/{}", prRawStringView(&root), name);
    prRawStringReset(&root);
    return directory;
}

// ---------------------------------------------------------------------------------------------------------------------
// What every page shares

// Answers a navigation to one of the browser's pages with an empty document of the page's title, which the chrome draws
// the page over, and passes every other request on to the network. Only a navigation that the user starts, which has no
// origin, reaches a page, so that no document can show the user's history in its tab or in a frame.
void answerBrowserPage(void* PR_NULLABLE, PrFetchInterceptRequest* request) {
    const PrFetchRequestDesc& desc = request->desc;
    if (!addressIsBrowserPage(desc.url)) {
        prFetchInterceptRequestPass(request);
        return;
    }
    if (desc.url != kAddressHistory || desc.origin.data != nullptr || desc.mode != PrFetchMode_Navigate) {
        prFetchInterceptRequestFail(request, PrNetError_Blocked);
        return;
    }
    constexpr PrStringView kDocument = "<!DOCTYPE html><title>History</title>";
    PrFetchHeader type{"Content-Type", "text/html;charset=utf-8"};
    PrFetchInterceptResponse response{
        .status = 200,
        .type = PrFetchResponseType_Basic,
        .headers = &type,
        .headerCount = 1,
        .body =prStringBytes(kDocument),
    };
    prFetchInterceptRequestRespond(request, &response);
}

// Opens what the prints present with: the CPU renderer on a memory device, which is ready once it is created, and the
// cache of its images, whose arrivals wake the agent that runs the prints. Without them, nothing prints.
void openPrinting(Browser& b) {
    b.printDevice = prGpuDeviceCreate(PrGpuBackend_Memory, nullptr);
    if (b.printDevice == nullptr || !prGpuDeviceIsReady(b.printDevice) || prGpuDeviceIsLost(b.printDevice)) {
        printError("browser: no memory device to print with\n");
        return;
    }
    PrTextureCacheDesc textures = prTextureCacheDescDefault(b.printDevice);
    textures.tasks = b.workers;
    textures.arrived = [](void* PR_NULLABLE context) { prDomAgentWake(static_cast<PrDomAgent*>(context)); };
    textures.arrivedContext = b.agent;
    b.printTextures = prTextureCacheCreate(&textures);
    b.printGlyphs = prSvgGlyphDecoderCreate(b.images, b.compress, b.printTextures);
    PrDrawRendererOptions options = prDrawRendererOptionsDefault();
    options.glyphDecoder = b.printGlyphs;
    if (prDrawRendererCreate(PrDrawRendererBackend_Cpu, b.printDevice, &options, &b.printRenderer) != PrStatus_Ok)
        printError("browser: no CPU renderer to print with\n");
}

// Opens text, images, media, storage, the network, the agent and the script engine, what the prints present with, and
// reads the favorites and the history.
void openShared(Browser& b) {
    b.fonts = prFontSetCreate(nullptr);
    b.system = prFontSystemCreate(PrFontSystemBackend_Default, b.files);
    prFontSetSetSystem(b.fonts, b.system);
    b.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrTextFontDesc font{.set = b.fonts, .style = prFontStyleDefault()};
    b.font = prTextFontCreate(&font);
    b.compress = prCompressCodecSetCreateDefault();
    b.images = prImageCodecSetCreateDefault(b.compress);
    b.media = prMediaCodecCreate(PrMediaCodecBackend_Default);
    // Without an output device, pages play without sound.
    b.audioOutput = prAudioOutputCreate(PrAudioOutputBackend_Default, PrAudioFormat{48000, 2}, PrAudioUsage_Media, b.clock);
    if (b.audioOutput != nullptr)
        b.mixer = prAudioMixerCreate(b.audioOutput);
    b.io = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);

    // The cache, local storage, the favorites and the history are on disk where the platform keeps a user's, so that
    // they outlive the run.
    String directory = b.cacheDirectory;
    if (directory.isEmpty())
        directory = userDirectory(prFileLocationPath(b.files, PrFileLocation_Cache), "Cache");
    if (!directory.isEmpty()) {
        PrStorageDiskDesc disk{
            .directory = directory,
            .limitBytes = kCacheBytes,
            .pool = b.io,
            .fs = b.files,
            .clock = b.clock,
        };
        b.cacheOpened = prStorageDiskCreate(&disk, &b.cache);
    }
    if (b.cache == nullptr)
        b.cache = prStorageMemoryCreate(kCacheBytes, PrStorageEviction_LeastRecentlyUsed, b.clock);
    // A platform that names no data directory keeps local storage in memory.
    String localDirectory = userDirectory(prFileLocationPath(b.files, PrFileLocation_Data), "Local Storage");
    PrHtmlStorageProviderDesc local{
        .fs = b.files,
        .directory = localDirectory,
        .quotaBytes = kPrHtmlStorageQuotaBytes,
        .pool = b.io,
    };
    b.localStorage = prHtmlStorageProviderCreate(&local);
    PrHtmlStorageProviderDesc session{.quotaBytes = kPrHtmlStorageQuotaBytes};
    b.sessionStorage = prHtmlStorageProviderCreate(&session);
    b.favoritesPath = userDirectory(prFileLocationPath(b.files, PrFileLocation_Data), "Favorites.json");
    if (b.favoritesPath.isEmpty() || !favoritesLoad(b.files, b.favoritesPath, &b.favorites))
        b.favorites = favoritesDefault();
    b.historyPath = userDirectory(prFileLocationPath(b.files, PrFileLocation_Data), "History.json");
    if (!b.historyPath.isEmpty())
        historyLoad(b.files, b.historyPath, &b.history);
    for (const Visit& visit : b.history)
        b.visitedUrls.add(visit.url);

    b.net = prNetCreate(PrNetBackend_Default, b.clock);
    b.tls = prTlsCreate(PrTlsBackend_Default, b.net);
    PrHttpDesc http{.net = b.net, .tls = b.tls};
    b.http = prHttpCreate(PrHttpBackend_Default, &http);
    PrFetchNetworkDesc fetch{.net = b.net, .http = b.http, .fs = b.files, .compress = b.compress, .cache = b.cache};
    b.network = prFetchNetworkCreate(PrFetchNetworkBackend_Default, &fetch);
    PrFetchInterceptDesc pages{.net = b.net, .request = answerBrowserPage, .next = b.network};
    b.fetcher = prFetchInterceptCreate(&pages);

    uint32_t cores = prThreadHardwareCount();
    b.workers = cores > 1 ? prTaskPoolCreate(PrTaskPoolBackend_Default, cores - 1) : nullptr;
    PrDomAgentOptions agentOptions = prDomAgentOptionsDefault();
    agentOptions.restylePool = b.workers;
    b.agent = prDomAgentCreate(b.clock, &agentOptions);
    PrHtmlJsEngineDesc engine{.clock = b.clock, .console = printConsole};
    b.engine = prHtmlJsEngineCreate(&engine);
    openPrinting(b);
}

// Frees what the prints present with, once the prints are gone, and before the agent that the cache's arrivals wake.
// The renderer uses the glyph decoder, and the decoder uses the cache, so they are destroyed in that order, and the
// device last.
void closePrinting(Browser& b) {
    prDrawRendererDestroy(b.printRenderer);
    prDrawGlyphDecoderDestroy(b.printGlyphs);
    prTextureCacheDestroy(b.printTextures);
    prGpuDeviceDestroy(b.printDevice);
    b.printRenderer = nullptr;
    b.printGlyphs = nullptr;
    b.printTextures = nullptr;
    b.printDevice = nullptr;
}

// Frees what every page shares, once the pages and the engine are gone. The fetchers and HTTP run on the network's
// loop, and are freed there, after the cancels of the pages' fetches. The fetcher of the browser's pages goes before
// the fetcher that it passes requests to.
void closeShared(Browser& b) {
    closePrinting(b);
    prDomAgentDestroy(b.agent);
    auto destroyOnLoop = [&] {
        prFetchNetworkDestroy(b.fetcher);
        prFetchNetworkDestroy(b.network);
        prHttpDestroy(b.http);
    };
    prNetPostBlocking(b.net, PR_SCOPED_CALLBACK(destroyOnLoop));
    prTlsDestroy(b.tls);
    prNetDestroy(b.net);
    prStorageDestroy(b.cache);
    prHtmlStorageProviderDestroy(b.localStorage);
    prHtmlStorageProviderDestroy(b.sessionStorage);
    prTaskPoolDestroy(b.workers);
    prTaskPoolDestroy(b.io);
    prImageCodecSetDestroy(b.images);
    prMediaCodecDestroy(b.media);
    prAudioMixerDestroy(b.mixer);
    prAudioOutputDestroy(b.audioOutput);
    prCompressCodecSetDestroy(b.compress);
    prTextFontRelease(b.font);
    prTextShaperDestroy(b.shaper);
}

// ---------------------------------------------------------------------------------------------------------------------
// The chrome

// Makes the chrome's layout tree, which has a shaper of its own because the pages shape on other threads.
void openChrome(Browser& b) {
    b.chromeShaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc tree{.shaper = b.chromeShaper};
    b.tree = prLayoutTreeCreate(&tree);
    // The window's frames make the compositor's frames, on the pages' clock. A commit from any thread asks the window
    // for a frame.
    PrLayoutCompositorDesc compositor{
        .context = &b,
        .clock = b.clock,
        .present = [](void* PR_NULLABLE context, PrDrawList* list, PrColor16 canvas) {
            browserPresent(*static_cast<Browser*>(context), list, canvas);
        },
        .target = [](void* PR_NULLABLE context) { return browserTarget(*static_cast<Browser*>(context)); },
        .wantFrame =
            [](void* PR_NULLABLE context) { browserWantFrame(*static_cast<Browser*>(context), kFrameCompositorAsked); },
        .canvasFilled = true,
    };
    b.compositor = prLayoutCompositorCreate(&compositor);
    PrUiDesc ui{.tree = b.tree, .compositor = b.compositor};
    b.ui = prUiCreate(&ui);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Light, b.fonts);
    b.kit = prKitCreate(b.ui, &theme);
    b.tabStrip = prKitTabsCreate();
    b.icons = iconsCreate(b);
    commandsCreate(b);
}

void closeChrome(Browser& b) {
    commandsDestroy(b);
    prCacheDestroy(b.icons);
    prKitDestroy(b.kit);
    prKitTabsDestroy(b.tabStrip);
    b.tabStrip = nullptr;
    prUiDestroy(b.ui);
    prLayoutCompositorDestroy(b.compositor);
    prLayoutTreeDestroy(b.tree);
    prTextShaperDestroy(b.chromeShaper);
}

// Composes the browser: the file system, the pool, on which the device is created while the browser opens what its
// pages share, the registry of commands and the host that serves them over the browser's network, the chrome, and the
// window.
bool start(void* context, PrApp* app) {
    Browser& b = *static_cast<Browser*>(context);
    b.app = app;
    b.clock = prAppClock(app);
    b.files = prFileSystemCreate(PrFileBackend_Default);
    if (b.files == nullptr) {
        printError("browser: the build has no file system\n");
        prAppExit(app, 1);
        return false;
    }
    for (const String& argument : b.arguments) {
        String url = addressResolve(b.files, argument);
        if (!url.isEmpty())
            b.addresses.push(url);
    }
    b.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    PrGpuDeviceOptions device = prGpuDeviceOptionsDefault();
    device.pool = b.pool;
    // The window draws nothing until the device is ready, and asks for no frame. The end of the creation asks for one.
    device.ready = [](void* PR_NULLABLE context, PrGpuDevice*) {
        browserWantFrame(*static_cast<Browser*>(context), frameCauseBit(FrameCause_Window));
    };
    device.readyContext = &b;
    b.device = prGpuDeviceCreate(PrGpuBackend_Default, &device);
    openShared(b);
    b.commands = prCommandRegistryCreate();
    PrAppHostDesc host{
        .app = app,
        .clock = b.clock,
        .name = "browser",
        .commands = b.commands,
        .net = b.net,
        .files = b.files,
        .compress = b.compress,
    };
    b.host = prAppHostCreate(&host);
    openChrome(b);
    return browserOpen(b, app);
}

void appEvent(void* context, PrApp* app, const PrAppEvent* e) {
    Browser& b = *static_cast<Browser*>(context);
    if (!prAppHostEvent(b.host, e))
        browserEvent(b, app, e);
}

// Frees what start composed, in reverse. The device outlives what draws on it: the compositor's last frame and the
// pages' lists hold its host textures.
void shutdown(void* context, PrApp*) {
    Browser& b = *static_cast<Browser*>(context);
    // Without a file system, start opened nothing.
    if (b.files != nullptr) {
        browserClose(b);
        closeChrome(b);
        prAppHostDestroy(b.host);
        prCommandRegistryDestroy(b.commands);
        closeShared(b);
    }
    prGpuDeviceDestroy(b.device);
    prTaskPoolDestroy(b.pool);
    prFontSetDestroy(b.fonts);
    prFontSystemDestroy(b.system);
    prFileSystemDestroy(b.files);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    static Browser b;
    for (int at = 1; at < argc; ++at) {
        PrStringView argument = argv[at];
        if (argument == "--cache" && at + 1 < argc) {
            b.cacheDirectory = argv[++at];
        } else if (argument == "--default-charset" && at + 1 < argc) {
            b.defaultCharset = prCharsetFromLabel(argv[++at]);
            if (b.defaultCharset == PrCharset_None) {
                printError("browser: unknown charset {}\n", argv[at]);
                return 2;
            }
        } else if (argument == "--stats") {
            b.stats = true;
        } else if (prStringStartsWith(argument, "--")) {
            printError("usage: browser [--cache <directory>] [--default-charset <label>] [--stats] "
                "[<url | path | search>...]\n");
            return 2;
        } else {
            b.arguments.push(String(argument));
        }
    }
    // The chrome's menus and popups show in windows of their own, as a Desktop application's do.
    PrAppOptions options = prAppOptionsDefault();
    options.windowModel = PrAppWindowModel_Desktop;
    PrApp* app = prAppCreate(PrAppBackend_Default, &options);
    return prAppRun(app, PrAppHandler{.context = &b, .start = start, .event = appEvent, .shutdown = shutdown});
}

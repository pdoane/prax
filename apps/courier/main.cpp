// Courier: an email client.
//
// main() runs the platform application. Its callbacks create Courier's window and its rendering stack: the GPU device,
// a texture cache, the layout tree and compositor, the UI context and kit, and Courier's interface. Accounts and their
// mail live in a store in the user's data directory (pr/mail_store.h), which the interface reads and changes; their
// secrets, passwords or refresh tokens, live in the platform's credential store (apps/courier/account.h). Each account
// has a session on the network's loop, which runs on its own thread: a session that syncs the account's mail with its
// IMAP server, and a sender for its outgoing mail. Their events reach the window's thread through a queue that wakes
// the application.
//
// Usage: courier
//
// If the environment variable COURIER_TRACE names a directory, each connection's protocol traffic is logged to a file
// in it (apps/courier/trace.h).

#include "pr/app.h"
#include "pr/app_host.h"
#include "pr/app_select.h"
#include "pr/blob.h"
#include "pr/callback.h"
#include "pr/compress_select.h"
#include "pr/count_of.h"
#include "pr/credential.h"
#include "pr/credential_select.h"
#include "pr/dns.h"
#include "pr/dns_select.h"
#include "pr/draw_cpu.h"
#include "pr/draw_display.h"
#include "pr/draw_glyph.h"
#include "pr/draw_glyph_bitmap.h"
#include "pr/draw_glyph_svg.h"
#include "pr/draw_renderer.h"
#include "pr/draw_renderer_backend.h"
#include "pr/draw_select.h"
#include "pr/environment.h"
#include "pr/fetch.h"
#include "pr/fetch_select.h"
#include "pr/file.h"
#include "pr/file_select.h"
#include "pr/font_bundle.h"
#include "pr/font_select.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/http.h"
#include "pr/http_select.h"
#include "pr/image_select.h"
#include "pr/image_svg.h"
#include "pr/image_texture_source.h"
#include "pr/kit.h"
#include "pr/kit_theme.h"
#include "pr/kit_window.h"
#include "pr/layout_compositor.h"
#include "pr/layout_tree.h"
#include "pr/mail_session.h"
#include "pr/mail_store.h"
#include "pr/mutex.h"
#include "pr/net.h"
#include "pr/net_select.h"
#include "pr/oauth.h"
#include "pr/print.h"
#include "pr/random.h"
#include "pr/resource_select.h"
#include "pr/storage_disk.h"
#include "pr/string_ops.h"
#include "pr/task.h"
#include "pr/task_select.h"
#include "pr/text.h"
#include "pr/text_font.h"
#include "pr/text_select.h"
#include "pr/texture_cache.h"
#include "pr/texture_catalog.h"
#include "pr/time.h"
#include "pr/tls.h"
#include "pr/tls_select.h"
#include "pr/ui.h"

#include "apps/courier/account.h"
#include "apps/courier/courier.h"
#include "apps/courier/format.h"
#include "apps/courier/host.h"
#include "apps/courier/problems.h"
#include "apps/courier/reader.h"
#include "apps/courier/settings.h"
#include "apps/courier/trace.h"

using namespace courier;
using namespace pr;

namespace {

// The window's GPU rendering objects. They are created once the device is ready, and recreated on a new device if it is
// lost.
struct Gpu {
    PrGpuDevice* PR_NULLABLE device = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrDrawDisplay* PR_NULLABLE display = nullptr;
    PrDrawDisplayPresenter* PR_NULLABLE presenter = nullptr;
};

// The maximum disk size of the sender image cache.
constexpr uint64_t kSenderCacheBytes = 64ull << 20;

// Everything main composes: the store, the network with the host of the accounts' sessions, and the window with its
// rendering stack.
struct CourierApp {
    Courier courier;

    PrFileSystem* PR_NULLABLE files = nullptr;
    PrClock* PR_NULLABLE clock = nullptr;
    PrResources* PR_NULLABLE resources = nullptr;

    PrNet* PR_NULLABLE net = nullptr;
    PrTls* PR_NULLABLE tls = nullptr;
    PrHttp* PR_NULLABLE http = nullptr;           // for OAuth exchanges and the resolver, on the loop

    // For messages' remote content and sender images, on the loop: what strangers point at, which reaches only public
    // addresses, so that a message cannot reach the hosts of the user's own network.
    PrHttp* PR_NULLABLE publicHttp = nullptr;
    PrFetchNetwork* PR_NULLABLE remote = nullptr;

    // Sender images: the cache, and, on the loop, the lookups and the resolver they use.
    PrStorage* PR_NULLABLE senderCache = nullptr;
    PrMailSenderImages* PR_NULLABLE senderImages = nullptr;
    PrDnsResolver* PR_NULLABLE resolver = nullptr;

    // The renderer that rasterizes SVG logos for the SVG image codec.
    PrGpuDevice* PR_NULLABLE rasterDevice = nullptr;
    PrDrawRenderer* PR_NULLABLE rasterizer = nullptr;

    // The accounts' sessions, their secrets, the settings form's sign-in, and the reports to the window.
    Host host;
    PrCredentialStore* PR_NULLABLE credentials = nullptr;

    String traceDirectory;                           // where protocol traffic is logged, or empty for no logging
    String profile;                                  // the profile that the command line names, or empty to ask for one
    PrFileHandle* PR_NULLABLE profileHeld = nullptr; // the open profile's lock, which keeps others from opening it

    PrApp* app = nullptr;
    PrAppWindow* PR_NULLABLE window = nullptr;
    PrTaskPool* PR_NULLABLE pool = nullptr;
    PrCompressCodecSet* PR_NULLABLE compress = nullptr;
    PrImageCodecSet* PR_NULLABLE images = nullptr;
    PrTextureFormatSet* PR_NULLABLE imageFormats = nullptr;
    PrTextureCatalog* PR_NULLABLE senderTextures = nullptr;    // texture sources for sender images
    PrFontSet* PR_NULLABLE fonts = nullptr;
    PrFontSystem* PR_NULLABLE system = nullptr;
    PrTextShaper* shaper = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrLayoutPlayer* player = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    PrTextureCache* textures = nullptr;
    PrDrawGlyphDecoderSet* glyphs = nullptr;
    PrTextFont* PR_NULLABLE pageFont = nullptr;     // the default font for messages' HTML
    PrTextFont* PR_NULLABLE bodyFont = nullptr;     // the font for draft text
    HtmlReader* PR_NULLABLE htmlReader = nullptr;
    PrAppHost* PR_NULLABLE appHost = nullptr;      // the runtime that serves Courier's commands to automation
    Gpu gpu;
    PrVec2 extent{};
};

CourierApp& appOf(void* context) {
    return *static_cast<CourierApp*>(context);
}

void fail(CourierApp& r, PrStringView message) {
    printError("courier: {}\n", message);
    prAppExit(r.app, 1);
}

// ---------------------------------------------------------------------------------------------------------------------
// Connections

// Returns a new TLS stream to `host` at `port`, after running `prelude` if there is one, as for STARTTLS, or null on
// failure. If the app traces connections, the stream's `protocol` lines are logged under `name`. The prelude is the
// stream's, or is released if there is none.
PrNetStream* PR_NULLABLE connectTo(CourierApp& r, PrStringView host, uint16_t port, PrStringView name,
        TraceProtocol protocol, PrTlsPrelude prelude = {}) {
    if (r.tls == nullptr) {
        if (prelude.release != nullptr)
            prelude.release(prelude.context);
        return nullptr;
    }
    PrTlsSessionDesc tls{.host = host, .port = port, .prelude = prelude};
    PrTlsSession* session = nullptr;
    if (prTlsConnect(r.tls, &tls, &session) != PrStatus_Ok)
        return nullptr;
    return traceConnection(prTlsSessionAsStream(session), r.files, r.traceDirectory, name, protocol);
}

// ---------------------------------------------------------------------------------------------------------------------
// The window

void closeGpu(CourierApp& r) {
    if (r.textures != nullptr)
        prTextureCacheSetDevice(r.textures, nullptr);
    prDrawDisplayPresenterDestroy(r.gpu.presenter);
    prDrawDisplayDestroy(r.gpu.display);
    prDrawRendererDestroy(r.gpu.renderer);
    prGpuDeviceDestroy(r.gpu.device);
    r.gpu = Gpu{};
}

// Returns true if the window can render, creating the device, the renderer and the presenter as each becomes possible,
// and creating them again once the device is lost.
bool openGpu(CourierApp& r) {
    Gpu& gpu = r.gpu;
    if (gpu.device != nullptr && prGpuDeviceIsReady(gpu.device) && prGpuDeviceIsLost(gpu.device)) {
        if (gpu.presenter == nullptr) {
            fail(r, "no GPU device to render with");
            return false;
        }
        closeGpu(r);
    }
    if (gpu.device == nullptr) {
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.pool = r.pool;
        options.ready = [](void* PR_NULLABLE context, PrGpuDevice*) { prAppWake(static_cast<PrApp*>(context)); };
        options.readyContext = r.app;
        gpu.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
        if (gpu.device == nullptr) {
            fail(r, "no GPU device to render with");
            return false;
        }
    }
    if (!prGpuDeviceIsReady(gpu.device) || prGpuDeviceIsLost(gpu.device))
        return false;
    if (gpu.presenter != nullptr)
        return true;
    if (gpu.renderer == nullptr) {
        PrDrawRendererOptions options = prDrawRendererOptionsDefault();
        options.glyphDecoders = r.glyphs;
        PrStatus created = prDrawRendererCreateForDevice(gpu.device, &options, &gpu.renderer);
        if (created != PrStatus_Ok) {
            fail(r, "the GPU device has no renderer");
            return false;
        }
        gpu.display = prDrawDisplayCreate(gpu.device);
        prTextureCacheSetDevice(r.textures, gpu.device);
    }
    PrDrawDisplayPresenterDesc desc{
        .renderer = gpu.renderer,
        .display = gpu.display,
        .surface = prAppWindowSurface(r.window),
        .swapChain = {.intent = PrGpuSwapChainIntent_Sdr},
    };
    PrStatus status = prDrawDisplayPresenterCreate(&desc, &gpu.presenter);
    if (status == PrStatus_NotSupported)
        fail(r, "the GPU device cannot render to the window");
    return status == PrStatus_Ok;
}

void build(void* context, PrUi*, const PrUiRound*) {
    CourierApp& r = appOf(context);
    buildCourier(r.courier, prKitWindow(r.kit, {}).content, r.extent);
}

PrAppOutput frame(void* context, PrAppWindow*, const PrAppFrame* f) {
    CourierApp& r = appOf(context);
    if (!openGpu(r))
        return PrAppOutput{};
    prDrawDisplayPresenterWait(r.gpu.presenter);
    prTextureCacheSetTime(r.textures, f->time);
    prKitSetStudioPalette(r.kit, f->preferences.colorScheme);
    if (r.htmlReader != nullptr) {
        htmlReaderSetDisplay(r.htmlReader, f->display, f->preferences);
        if (htmlReaderRun(r.htmlReader))
            prUiRequestFrame(r.ui);
    }
    r.extent = f->extent;
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(f);
    prUiFrame(r.ui, &desc, build, &r);
    if (afterLayout(r.courier))
        prUiRequestFrame(r.ui);
    float ratio = f->display.pixelRatio;
    PrDrawPlay play{};
    PrColor16 canvas = prLayoutCompositorPlay(r.compositor, 0, prAffine2Scale(PrVec2{ratio, ratio}), r.player, &play);
    PrDrawDisplayPresentDesc present{
        .play = &play,
        .extent = prAppFrameTargetExtent(f),
        .clear = canvas,
        .display = f->display.color,
    };
    PrStatus presented = prDrawDisplayPresenterPresent(r.gpu.presenter, &present);
    prTextureCacheTrim(r.textures);
    PrAppOutput output = prUiOutput(r.ui);
    output.frameTime = prClockTimeEarliest(output.frameTime, prTextureCacheNextFrame(r.textures));
    // A frame whose pipelines compile shows the frame before, and the window asks for another.
    if (presented == PrStatus_Pending) {
        output.wantsFrame = true;
        output.settling = true;
    }
    return output;
}

bool open(void*, PrAppWindow* window, const PrAppFrame*) {
    prAppWindowRequestFrame(window);
    return true;
}

void event(void* context, PrAppWindow* window, const PrAppEvent* e) {
    CourierApp& r = appOf(context);
    // A draft that cannot be saved is not lost unless the user says so.
    if (e->kind == PrAppEventKind_CloseRequested) {
        if (closeRequested(r.courier))
            prAppStop(r.app);
        return;
    }
    prUiPushEvent(r.ui, kPrUiViewportMain, e);
    prAppWindowRequestFrame(window);
}

// Captures the window's next frame through its presenter, or answers with no pixels before it has one.
void capture(void* context, PrAppCapturedFn captured, void* capturedContext) {
    CourierApp& r = appOf(context);
    if (r.gpu.presenter != nullptr)
        prDrawDisplayPresenterRequestCapture(r.gpu.presenter, captured, capturedContext);
    else
        captured(capturedContext, PrPixelView{});
}

// ---------------------------------------------------------------------------------------------------------------------
// Senders' images

// Starts the sender image lookups on the loop, using the platform's resolver and the remote content's fetcher.
void startSenderImages(void* PR_NULLABLE context) {
    CourierApp& r = appOf(context);
    PrDnsResolverDesc resolverDesc{.net = r.net, .http = r.http};
    r.resolver = prDnsResolverCreate(PrDnsResolverBackend_Default, &resolverDesc);
    if (r.resolver == nullptr || r.senderCache == nullptr || r.remote == nullptr)
        return;
    PrMailSenderImagesDesc desc{
        .cache = r.senderCache,
        .resolver = r.resolver,
        .fetcher = r.remote,
        .changed = [](void* PR_NULLABLE context) {
            hostReport(appOf(context).host, Report{.kind = ReportKind_SenderImages});
        },
        .changedContext = &r,
        .progress = [](void* PR_NULLABLE context, uint32_t waiting, uint32_t running) {
            hostReport(appOf(context).host, Report{.kind = ReportKind_SenderProgress, .waiting = waiting, .running = running});
        },
        .progressContext = &r,
    };
    r.senderImages = prMailSenderImagesCreate(&desc);
}

// Stops the sender image lookups and the resolver they use, on the loop.
void stopSenderImages(void* PR_NULLABLE context) {
    CourierApp& r = appOf(context);
    prMailSenderImagesDestroy(r.senderImages);
    r.senderImages = nullptr;
    prDnsResolverDestroy(r.resolver);
    r.resolver = nullptr;
}

// Creates the image codecs: Prax's own, and the SVG codec, which draws logos with the CPU renderer on its own memory
// device.
void createImageCodecs(CourierApp& r) {
    if (r.compress == nullptr)
        return;
    PrImageCodec* codecs[kPrImageMaxDefaultCodecs + 1] = {};
    uint32_t count = 0;
    if (prImageCodecCreateDefaults(r.compress, codecs, &count) != PrStatus_Ok)
        return;
    r.rasterDevice = prGpuDeviceCreate(PrGpuBackend_Memory, nullptr);
    // The rasterizer draws its bands on the app's pool, which outlives it.
    PrDrawExecutor* cpu = nullptr;
    PrDrawCpuOptions threads{.pool = r.pool};
    if (r.rasterDevice != nullptr && prDrawCpuCreate(r.rasterDevice, &threads, &cpu) == PrStatus_Ok)
        prDrawRendererCreate(cpu, nullptr, &r.rasterizer);
    if (r.rasterizer != nullptr) {
        PrImageSvgDesc svg{.rasterizer = r.rasterizer};
        codecs[count++] = prImageSvgCreate(&svg);
    }
    r.images = prImageCodecSetCreate(codecs, count);
    // Sender images are shown as is, so their colors are treated as sRGB.
    PrTextureFormat* formats[] = {prImageTextureFormatCreate(r.images, PrImageTextureColor_Srgb)};
    r.imageFormats = prTextureFormatSetCreate(formats, 1);
    PrTextureCatalogDesc catalog = prTextureCatalogDescDefault(r.imageFormats);
    catalog.tasks = r.pool;
    catalog.opened = [](void* PR_NULLABLE context) { prAppWake(static_cast<PrApp*>(context)); };
    catalog.openedContext = r.app;
    r.senderTextures = prTextureCatalogCreate(&catalog);
}

// Opens the open profile's store, drops the mail of accounts that the profile no longer has, as one given up while the
// store was closed, reads the store and starts each account's session. The store that opens first, whether as the
// profile opens or on a later try, shows the first account's stored mail at once, while each account's session syncs
// it, or opens the settings on a new account if there is none; one that opens again keeps what was shown. Returns why
// it could not, or the empty string.
String openStore(CourierApp& r) {
    Courier& c = r.courier;
    PrStatus opened = prMailStoreOpen(r.files, storePathOf(c.profile), nullptr, &r.host.store);
    c.storeDamaged = opened == PrStatus_InvalidData;
    if (opened != PrStatus_Ok)
        return format("The mail at {} could not be opened: {}.", storePathOf(c.profile), prStatusName(opened));
    c.store = r.host.store;
    keepAccountsMail(c);
    readStore(c);
    for (const Account& account : c.profile.accounts)
        hostStartAccount(r.host, account.id);
    if (c.account == 0 && c.profile.accounts.isEmpty())
        editAccount(c, 0);
    else if (c.account == 0)
        showAccount(c, c.profile.accounts[0].id);
    return String();
}

// The repair of a store on the task pool, which reports to the window once it ends.
struct Repairing {
    CourierApp* r;
    String path;
};

void runRepair(void* context) {
    Repairing* repairing = static_cast<Repairing*>(context);
    Report repaired{.kind = ReportKind_Repaired};
    repaired.status = prMailStoreRepair(repairing->r->files, repairing->path, nullptr, &repaired.repair);
    hostReport(repairing->r->host, static_cast<Report&&>(repaired));
    delete repairing;
}

// Stops the accounts, closes the store, which Courier no longer reads (releaseStore), and repairs it on the task pool,
// which reports to applyRepair.
void repairStore(CourierApp& r) {
    Courier& c = r.courier;
    hostStopAccounts(r.host);
    prMailStoreClose(r.host.store);
    r.host.store = nullptr;
    c.store = nullptr;
    prTaskPoolPost(r.pool, runRepair, new Repairing{.r = &r, .path = storePathOf(c.profile)});
}

// Opens the profile `name`, creating it if there is none: reads its accounts and settings, opens its cache of senders'
// images, and opens its store (openStore). Returns why it could not, or the empty string.
String startProfile(CourierApp& r, PrStringView name) {
    Courier& c = r.courier;
    Profile profile;
    PrStatus status = openProfile(r.files, profilesDirectory(r.files), name, &r.profileHeld, &profile);
    // A profile that does not open is asked for again, with why.
    if (status != PrStatus_Ok) {
        String problem = format("The profile {} could not be opened: {}.", name, prStatusName(status));
        if (status == PrStatus_InvalidState)
            problem = format("The profile {} is open in another Courier.", name);
        askProfile(c, profileNames(r.files, profilesDirectory(r.files)), static_cast<String&&>(problem));
        return String();
    }
    c.profile = static_cast<Profile&&>(profile);
    c.profileOpen = true;
    // The cache of senders' images, which persists across runs, and the lookups that fill it.
    String senders = senderCachePathOf(c.profile);
    PrStorageDiskDesc cacheDesc{.directory = senders, .limitBytes = kSenderCacheBytes, .pool = r.pool, .fs = r.files};
    PrStatus cache = prStorageDiskCreate(&cacheDesc, &r.senderCache);
    if (cache != PrStatus_Ok) {
        reportProblem(c, 0, "Opening the cache of senders' images", format("{}: {}", senders, prStatusName(cache)),
            ProblemSource_Background);
    }
    c.senderCache = r.senderCache;
    prNetPostBlocking(r.net, startSenderImages, &r);
    return openStore(r);
}

bool start(void* context, PrApp* app) {
    CourierApp& r = appOf(context);
    r.app = app;
    // Shutdown resets the host whether or not start got far, so it is ready before anything that can fail. The Courier
    // keeps and forgets the accounts' secrets, signs in, and starts and stops accounts through it.
    r.host.courier = &r.courier;
    r.host.wake = [&r] { prAppWake(r.app); };
    r.host.connect = [&r](PrMailAccountId account, PrStringView address, PrMailSessionServer server,
            PrStringView host, uint16_t port, PrTlsPrelude prelude) {
        // Traced under the account's address and its id, which two accounts with one address do not share.
        bool imap = server == PrMailSessionServer_Imap;
        String name = format("{}-account{}-{}", address, account, imap ? "imap" : "smtp");
        return connectTo(r, host, port, name, imap ? TraceProtocol_Imap : TraceProtocol_Smtp, prelude);
    };
    hostInit(r.host);
    r.files = prFileSystemCreate(PrFileBackend_Default);
    if (r.files == nullptr) {
        printError("courier: the build has no file system\n");
        prAppExit(app, 1);
        return false;
    }
    r.clock = prAppClock(app);
    r.resources = prResourcesCreate(PrResourceBackend_Default);
    if (r.resources == nullptr) {
        printError("courier: the program has no resources\n");
        prAppExit(app, 1);
        return false;
    }
    PrRawString trace = prEnvironmentVariable("COURIER_TRACE");
    r.traceDirectory = prRawStringView(&trace);
    prRawStringReset(&trace);
    // Background work: sender image cache writes and message list listings, which may each run a while alongside the
    // other.
    r.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 2);
    PrTextureCacheDesc texturesDesc = prTextureCacheDescDefault(nullptr);
    texturesDesc.arrived = [](void* PR_NULLABLE context) { prAppWake(static_cast<PrApp*>(context)); };
    texturesDesc.arrivedContext = r.app;
    r.textures = prTextureCacheCreate(&texturesDesc);
    r.compress = prCompressCodecSetCreateDefault();
    createImageCodecs(r);
    r.fonts = prFontSetCreate(nullptr);
    const PrFontBundle bundles[] = {PrFontBundle_NotoMono, PrFontBundle_NerdFontSymbols};
    if (prFontBundleInstall(r.fonts, r.resources, bundles, uint32_t(countOf(bundles))) == 0) {
        printError("courier: the font bundles among its resources could not be installed\n");
        prAppExit(app, 1);
        return false;
    }
    r.system = prFontSystemCreate(PrFontSystemBackend_Default, r.files);
    prFontSetSetSystem(r.fonts, r.system);
    PrDrawGlyphDecoder* decoders[] = {
        prDrawGlyphSvgCreate(r.compress, r.textures),
        prDrawGlyphBitmapCreate(r.images, r.textures),
    };
    r.glyphs = prDrawGlyphDecoderSetCreate(decoders, 2);
    r.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc treeDesc{.shaper = r.shaper};
    r.tree = prLayoutTreeCreate(&treeDesc);
    PrLayoutCompositorDesc compositorDesc{.clock = r.clock, .canvasFilled = true};
    r.compositor = prLayoutCompositorCreate(&compositorDesc);
    r.player = prLayoutPlayerCreate();
    PrUiDesc uiDesc{.tree = r.tree, .compositor = r.compositor};
    r.ui = prUiCreate(&uiDesc);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, r.fonts);
    r.kit = prKitCreate(r.ui, &theme);
    prKitSetTextures(r.kit, r.textures);

    Courier& c = r.courier;
    c.kit = r.kit;
    c.ui = r.ui;
    c.app = r.app;
    c.clock = r.clock;
    c.quit = [&r] { prAppStop(r.app); };
    // Draft text uses the system sans-serif font.
    PrFontFamily bodyFamily{.generic = PrFontGeneric_SansSerif};
    PrFontStyle bodyStyle = prFontStyleDefault();
    bodyStyle.size = 13;
    PrTextFontDesc bodyFont{.set = r.fonts, .families = &bodyFamily, .familyCount = 1, .style = bodyStyle};
    r.bodyFont = prTextFontCreate(&bodyFont);
    c.bodyFont = r.bodyFont;
    openCourier(c);

    // A profile whose store does not open leaves the window to say why, and to try again.
    c.startProfile = [&r](PrStringView name) -> String { return startProfile(r, name); };
    c.openStore = [&r]() -> String { return openStore(r); };
    c.repairStore = [&r] { repairStore(r); };
    c.tryNow = [&r](PrMailAccountId account) { hostResumeAccount(r.host, account); };

    c.senderTextures = r.senderTextures;
    c.pool = r.pool;
    c.listingDone = [&r] {
        hostReport(r.host, Report{.kind = ReportKind_Listing});
    };
    c.lookUpSendersNow = [&r] {
        prNetPost(r.net, [](void* PR_NULLABLE context) {
            CourierApp& app = appOf(context);
            if (app.senderImages != nullptr)
                prMailSenderImagesRunBatch(app.senderImages);
        }, &r);
    };
    c.privacyChanged = [&r](Privacy privacy) {
        struct Allowed {
            CourierApp* r;
            PrMailSenderImageKindFlags kinds;
        };
        PrMailSenderImageKindFlags kinds = privacy.images;
        prNetPost(r.net, [](void* PR_NULLABLE context) {
            Allowed* allowed = static_cast<Allowed*>(context);
            if (allowed->r->senderImages != nullptr)
                prMailSenderImagesAllow(allowed->r->senderImages, allowed->kinds);
            delete allowed;
        }, new Allowed{.r = &r, .kinds = kinds});
    };
    c.wantSender = [&r](PrStringView address, Privacy privacy) {
        struct Wanted {
            CourierApp* r;
            String address;
            Privacy privacy;
        };
        prNetPost(r.net, [](void* PR_NULLABLE context) {
            Wanted* wanted = static_cast<Wanted*>(context);
            if (wanted->r->senderImages != nullptr) {
                prMailSenderImagesWant(wanted->r->senderImages, wanted->address, wanted->privacy.images);
            }
            delete wanted;
        }, new Wanted{.r = &r, .address = String(address), .privacy = privacy});
    };

    r.net = prNetCreate(PrNetBackend_Default, r.clock);
    r.tls = r.net != nullptr ? prTlsCreate(PrTlsBackend_Default, r.net) : nullptr;
    if (r.tls != nullptr) {
        PrHttpDesc http{.net = r.net, .tls = r.tls};
        r.http = prHttpCreate(PrHttpBackend_Default, &http);
        PrHttpDesc publicHttp{.net = r.net, .tls = r.tls, .publicOnly = true};
        r.publicHttp = prHttpCreate(PrHttpBackend_Default, &publicHttp);
    }
    if (r.publicHttp != nullptr) {
        // Remote content is not cached, so that no record remains of what was loaded.
        PrFetchNetworkDesc remote{.net = r.net, .http = r.publicHttp, .compress = r.compress};
        r.remote = prFetchNetworkCreate(PrFetchNetworkBackend_Default, &remote);
    }
    if (r.net == nullptr || r.tls == nullptr) {
        printError("courier: the build has no network or no TLS\n");
        prAppExit(app, 1);
        return false;
    }
    r.host.net = r.net;
    r.host.http = r.http;
    // A platform without a credential store keeps no secret, so each account says that it has none.
    r.credentials = prCredentialStoreCreate(PrCredentialBackend_Default, kCredentialService);
    r.host.credentials = r.credentials;
    // The application's host serves Courier's commands, and observes the window that follows it.
    PrAppHostDesc appHost{
        .app = app,
        .clock = r.clock,
        .name = "courier",
        .commands = c.commands,
        .net = r.net,
        .files = r.files,
        .compress = r.compress,
    };
    r.appHost = prAppHostCreate(&appHost);
    PrAppWindowDesc desc{
        .title = "Courier",
        .extent = {1280, 860},
        .handler = {.context = &r, .open = open, .frame = frame, .event = event},
    };
    if (prAppWindowCreate(r.app, &desc, &r.window) != PrStatus_Ok) {
        printError("courier: the window could not be created\n");
        prAppExit(app, 1);
        return false;
    }
    prAppWindowSetCapture(r.window, capture, &r);
    prUiSetWindow(r.ui, r.window);
    c.window = r.window;
    // Messages' HTML uses the system sans-serif font, at the size that mail is usually designed for.
    PrFontFamily sans{.generic = PrFontGeneric_SansSerif};
    PrFontStyle style = prFontStyleDefault();
    style.size = 14;
    PrTextFontDesc font{.set = r.fonts, .families = &sans, .familyCount = 1, .style = style};
    r.pageFont = prTextFontCreate(&font);
    r.htmlReader = htmlReaderCreate(HtmlReaderDesc{
        .app = r.app,
        .window = r.window,
        .clock = r.clock,
        .font = r.pageFont,
        .shaper = r.shaper,
        .compositor = r.compositor,
        .images = r.images,
        .textures = r.textures,
        .compress = r.compress,
        .remote = r.remote,
        .follow = [](void* PR_NULLABLE context, PrStringView url) { openLink(*static_cast<Courier*>(context), url); },
        .followContext = &c,
    });
    c.htmlReader = r.htmlReader;
    // The profile named on the command line opens at once. Otherwise the window asks which, or for a new one, even if
    // there is one or none, since the picker is where profiles are made.
    if (!r.profile.isEmpty())
        chooseProfile(c, r.profile);
    else
        askProfile(c, profileNames(r.files, profilesDirectory(r.files)), String());
    if (!c.storeFailure.isEmpty())
        printError("courier: {}\n", c.storeFailure);
    return true;
}

// Handles the application's events: Resume reconnects every session after the computer sleeps, LocaleChanged and
// TimeZoneChanged write dates, times and counts anew, and Wake, which any work off the window's thread that reports to
// it sends, applies the reports and requests a frame.
void appEvent(void* context, PrApp*, const PrAppEvent* e) {
    CourierApp& r = appOf(context);
    if (r.appHost != nullptr && prAppHostEvent(r.appHost, e))
        return;
    if (e->kind == PrAppEventKind_Resume) {
        hostResume(r.host);
        return;
    }
    if (e->kind == PrAppEventKind_LocaleChanged || e->kind == PrAppEventKind_TimeZoneChanged) {
        readLocale(r.courier);
        if (r.window != nullptr)
            prAppWindowRequestFrame(r.window);
        return;
    }
    if (e->kind == PrAppEventKind_QuitRequested) {
        if (!closeRequested(r.courier))
            prAppQuitCancel(r.app);
        return;
    }
    // Courier launched again, which runs one instance only: its window comes forward instead.
    if (e->kind == PrAppEventKind_Open) {
        if (r.window != nullptr)
            prAppWindowFocus(r.window);
        return;
    }
    if (e->kind != PrAppEventKind_Wake)
        return;
    hostTakeReports(r.host);
    if (r.window != nullptr)
        prAppWindowRequestFrame(r.window);
}

// Stops each session on the network's loop, then destroys what start created, each part before what it uses.
void shutdown(void* context, PrApp*) {
    CourierApp& r = appOf(context);
    hostStopAccounts(r.host);
    // The application's host serves the commands on the network's loop, both of which outlive it.
    prAppHostDestroy(r.appHost);
    r.appHost = nullptr;
    // Destroy the page before the interface that shows it, the compositor that presents it, and the network that loads
    // its remote content.
    r.courier.htmlReader = nullptr;
    htmlReaderDestroy(r.htmlReader);
    prTextFontRelease(r.pageFont);
    if (r.net != nullptr) {
        hostCancelSignIn(r.host);
        prNetPostBlocking(r.net, stopSenderImages, &r);
        auto destroyHttp = [&r] {
            prFetchNetworkDestroy(r.remote);
            r.remote = nullptr;
            prHttpDestroy(r.publicHttp);
            r.publicHttp = nullptr;
            prHttpDestroy(r.http);
            r.http = nullptr;
        };
        prNetPostBlocking(r.net, PR_SCOPED_CALLBACK(destroyHttp));
    }
    prTlsDestroy(r.tls);
    prNetDestroy(r.net);
    closeGpu(r);
    if (r.courier.commands != nullptr)
        closeCourier(r.courier);
    prMailStoreClose(r.host.store);
    r.host.store = nullptr;
    r.courier.senderCache = nullptr;
    applySenderImages(r.courier);
    prStorageDestroy(r.senderCache);
    // The profile's data is closed, so another Courier may open it.
    prFileHandleClose(r.profileHeld);
    prTextFontRelease(r.bodyFont);
    prKitDestroy(r.kit);
    prUiDestroy(r.ui);
    prAppWindowDestroy(r.window);
    r.window = nullptr;
    prLayoutPlayerDestroy(r.player);
    prLayoutCompositorDestroy(r.compositor);
    prLayoutTreeDestroy(r.tree);
    prTextShaperDestroy(r.shaper);
    prDrawGlyphDecoderSetDestroy(r.glyphs);
    prFontSetDestroy(r.fonts);
    prFontSystemDestroy(r.system);
    prTextureCacheDestroy(r.textures);
    prTextureCatalogDestroy(r.senderTextures);
    prTextureFormatSetDestroy(r.imageFormats);
    prImageCodecSetDestroy(r.images);
    prDrawRendererDestroy(r.rasterizer);
    prGpuDeviceDestroy(r.rasterDevice);
    prCompressCodecSetDestroy(r.compress);
    prTaskPoolDestroy(r.pool);
    prResourcesDestroy(r.resources);
    prFileSystemDestroy(r.files);
    // Reports come from the loop and the pool, which are both gone now.
    hostReset(r.host);
    prCredentialStoreDestroy(r.credentials);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    static CourierApp r;
    if (argc == 3 && PrStringView(argv[1]) == "--profile" && profileNameValid(argv[2])) {
        r.profile = argv[2];
    } else if (argc != 1) {
        printError("usage: courier [--profile <name>]\n");
        return 2;
    }
    // A launch that names no profile, or one already running, brings the running Courier's window forward. What keeps
    // two Courier processes off one profile's data is the profile's lock (openProfile), whatever their command lines.
    String instance = r.profile.isEmpty() ? String("Courier") : format("Courier-{}", r.profile);
    PrAppOptions options = prAppOptionsDefault();
    options.singleInstance = instance.view();
    PrApp* app = prAppCreate(PrAppBackend_Default, &options);
    if (app == nullptr) {
        printError("courier: the build has no platform application\n");
        return 1;
    }
    return prAppRun(app, PrAppHandler{.context = &r, .start = start, .event = appEvent, .shutdown = shutdown});
}

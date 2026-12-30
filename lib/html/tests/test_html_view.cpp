#include "pr/app_backend.h"
#include "pr/checksum.h"
#include "pr/compress_select.h"
#include "pr/css_presentation.h"
#include "pr/css_resize_observer.h"
#include "pr/css_view.h"
#include "pr/draw_cpu.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/html.h"
#include "pr/html_forms.h"
#include "pr/html_page.h"
#include "pr/html_pdf.h"
#include "pr/html_pointer.h"
#include "pr/html_semantics.h"
#include "pr/html_view.h"
#include "pr/image_select.h"
#include "pr/layout_compositor.h"
#include "pr/layout_page.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/mem.h"
#include "pr/pdf_outline.h"
#include "pr/semantic.h"
#include "pr/string_ops.h"
#include "pr/svg_element.h"
#include "pr/task_select.h"
#include "pr/text_builtin.h"
#include "pr/texture.h"
#include "pr/time.h"

#include "dom/src/dom_node.h"
#include "html/src/html_focus.h"
#include "html/src/html_image.h"
#include "html/src/html_page.h"
#include "html/tests/support/html_test_fetch.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_textures.h"
#include "tools/harness/test_files.h"
#include "tools/harness/texture_await.h"
#include "tools/harness/wait.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// Sets the headroom of the display that the view is shown on, in sRGB's gamut.
void setHeadroom(PrHtmlView* view, float headroom) {
    PrAppDisplay display = prAppDisplayDefault();
    display.color.headroom = headroom;
    prHtmlViewSetDisplay(view, &display);
}

// Verifies the presentation's incremental work, and reports the first difference if there is one.
bool verified(PrCssPresentation* presentation) {
    PrRawString report{};
    bool same = prCssPresentationVerify(presentation, &report);
    if (!same) {
        PrStringView what = prRawStringView(&report);
        MESSAGE(String(what));
    }
    prRawStringReset(&report);
    return same;
}

// Renders `list` onto 40 by 40 RGBA pixels.
Array<uint8_t> presentation(PrDrawList* list) {
    Array<uint8_t> drawn(size_t(40) * 40 * 4);
    PrDrawRenderer* cpu = harnessMemoryRenderer();
    PrPixels into{drawn.data(), 40 * 4, {40, 40}};
    prDrawRendererRenderPixels(cpu, list, into, PrPixelFormat_Rgba8);
    prDrawRendererDestroy(cpu);
    return drawn;
}

// Returns the red channel of a pixel of 40 by 40 RGBA pixels.
uint8_t redAt(const Array<uint8_t>& pixels, uint32_t x, uint32_t y) {
    return pixels[(y * 40 + x) * 4];
}

// Returns the color of a pixel of 40 by 40 RGBA pixels as 0xRRGGBB.
uint32_t rgbAt(const Array<uint8_t>& pixels, uint32_t x, uint32_t y) {
    const uint8_t* p = &pixels[(y * 40 + x) * 4];
    return uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | p[2];
}

// Returns the URL of an SVG image of `width` by `height` filled with `fill`, a color in hex without its #.
String squareImage(uint32_t width, uint32_t height, const char* fill) {
    return format("data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='{0}' height='{1}'%3E%3Crect "
        "width='{0}' height='{1}' fill='%23{2}'/%3E%3C/svg%3E", width, height, fill);
}

// Returns `png` with an eXIf chunk after its header chunk, which gives the EXIF orientation `orientation`.
Array<uint8_t> withOrientation(const Array<uint8_t>& png, uint8_t orientation) {
    // The chunk's type and a big-endian TIFF directory of one entry, the orientation tag.
    Array<uint8_t> typed({
        'e', 'X', 'I', 'f', 'M', 'M', 0, 42, 0, 0, 0, 8, 0, 1, 0x01, 0x12, 0, 3,
        0,   0,   0,   1,   0,   orientation, 0, 0, 0, 0, 0, 0,
    });
    uint32_t crc = prCrc32Update(0, typed);
    uint32_t length = typed.count() - 4;
    Array<uint8_t> chunk({uint8_t(length >> 24), uint8_t(length >> 16), uint8_t(length >> 8), uint8_t(length)});
    chunk.append(typed.span());
    const uint8_t crcBytes[] = {uint8_t(crc >> 24), uint8_t(crc >> 16), uint8_t(crc >> 8), uint8_t(crc)};
    chunk.append(Span(crcBytes));
    // The signature and the header chunk take 33 bytes.
    Array<uint8_t> out;
    out.append(png.span().slice(0, 33));
    out.append(chunk.span());
    out.append(png.span().from(33));
    return out;
}

// A page in a browsing context, presented by a view to a compositor without a thread of its own, over Tinos. The page's
// clock moves only when runNextTask steps it, so that no rendering update comes due while a test sets the page up.
struct Viewed {
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextBuiltinCreate();
    PrTextFont* defaultFont = nullptr;
    PrDrawRenderer* renderer = harnessMemoryRenderer();
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrHtmlPage* page = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrHtmlView* view = nullptr;
    double now = 0;                 // the page's clock, in milliseconds
    VariableClock clock{&now};
    uint32_t presented = 0;
    uint32_t wanted = 0;         // the times the compositor came to want a frame
    uint32_t frames = 0;         // the frames that the view committed
    PrHtmlViewFrameStats last{}; // the last of them
    Array<uint8_t> pixels;       // the last frame presented, 40 by 40

    // The link that the host reports visited, or null for none.
    const PrDomElement* PR_NULLABLE visited = nullptr;

    // The resource that answers fetches, and the fetcher that holds them for answer() to answer, if it holds them.
    const Array<uint8_t>* PR_NULLABLE resource = nullptr;
    TestFetcher fetcher{&clock};

    // If `images` is given, the host decodes images. If `resource` is given, the host answers every fetch with it,
    // including the fetches of frames. The host answers at once, or when answer() is called if `holds` is set. The page
    // loads at `url`.
    explicit Viewed(PrStringView html, PrImageCodecSet* PR_NULLABLE images = nullptr,
            const Array<uint8_t>* PR_NULLABLE resource = nullptr, bool holds = false,
            const char* url = "about:blank", PrTextureCache* PR_NULLABLE textures = nullptr, uint64_t embed = 0) :
            resource(resource) {
        String path = format("{}/Tinos-Regular.ttf", PR_FONTS_DIR);
        const PrFont* font = nullptr;
        REQUIRE(prFontCreate(openFile(path), 0, nullptr, &font) == PrStatus_Ok);
        PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
        prFontSetAdd(fonts, &descriptor, font);
        prFontRelease(font);
        prFontSetSetDefaultFamily(fonts, prFontFamilyFromName("Tinos"));
        PrTextFontDesc defaultFontDesc{.set = fonts, .style = prFontStyleDefault()};
        defaultFont = prTextFontCreate(&defaultFontDesc);
        PrHtmlHost host = prHtmlHostDefault(manualClock());
        host.context = this;
        host.clock = &clock;
        host.elementState =
                [](void* context, PrHtmlPage*, const PrDomElement* element, PrDomHostState wanted) -> PrDomHostState {
            bool visited = element == static_cast<Viewed*>(context)->visited;
            return visited ? PrDomHostState(wanted & PrDomHostState_Visited) : PrDomHostState(0);
        };
        host.font = defaultFont;
        host.shaper = shaper;
        host.images = images;
        host.renderer = renderer;
        host.compress = compress;
        host.textures = textures != nullptr ? textures : harnessMemoryTextures();
        if (resource != nullptr)
            host.fetcher = fetcher.fetcher;
        if (!holds)
            fetcher.answer = [this](PrFetchInterceptRequest* request) { respond(request); };
        page = prHtmlPageCreate(&host);
        REQUIRE(prHtmlPageLoad(page, html, url, nullptr) == PrStatus_Ok);
        if (!holds)
            fetcher.settle(prHtmlPageAgent(page));
        PrLayoutCompositorDesc compositorDesc{
            .context = this,
            .clock = &clock,
            .present = [](void* PR_NULLABLE context, PrDrawList* list, PrColor16) {
                Viewed* viewed = static_cast<Viewed*>(context);
                ++viewed->presented;
                viewed->pixels = presentation(list);
            },
            .target = [](void* PR_NULLABLE) { return prAffine2Identity(); },
            .wantFrame = [](void* PR_NULLABLE context) { ++static_cast<Viewed*>(context)->wanted; },
            .canvasFilled = true,
        };
        compositor = prLayoutCompositorCreate(&compositorDesc);
        PrHtmlViewDesc viewDesc{
            .page = page,
            .compositor = compositor,
            .embed = embed,
            .presented = [](void* PR_NULLABLE context, const PrHtmlViewFrameStats* frame) {
                Viewed* viewed = static_cast<Viewed*>(context);
                ++viewed->frames;
                viewed->last = *frame;
            },
            .presentedContext = this,
        };
        view = prHtmlViewCreate(&viewDesc);
    }

    ~Viewed() {
        prHtmlViewDestroy(view);
        prLayoutCompositorDestroy(compositor);
        prHtmlPageDestroy(page);
        prCompressCodecSetDestroy(compress);
        prDrawRendererDestroy(renderer);
        prTextFontRelease(defaultFont);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
    }

    PrDomDocument* document() { return prHtmlWindowDocument(prHtmlPageWindow(page)); }

    // Makes the user prefer reduced motion, so that keys and a wheel's notches scroll at once rather than smoothly, for
    // a test of where they scroll.
    void reduceMotion() {
        PrAppUserPreferences preferences = prAppUserPreferencesDefault();
        preferences.reducedMotion = true;
        prHtmlViewSetUserPreferences(view, &preferences);
        frame();
    }

    // Gives the view `event` as the platform does, at the time of the page's clock unless the event names its own.
    PrHtmlViewEventResult input(PrAppEvent event) {
        if (prClockTimeIsNone(event.time))
            event.time = clock.at(now);
        return prHtmlViewEvent(view, &event);
    }

    // Gives the view each of `events` (input).
    void send(Span<const PrAppEvent> events) {
        for (const PrAppEvent& event : events)
            input(event);
    }
    void send(const Array<PrAppEvent>& events) { send(events.span()); }

    // Steps the page's clock to the next task of its event loop, and runs the task. Returns false if there is none.
    bool runNextTask() {
        PrDomAgent* agent = prHtmlPageAgent(page);
        double delay = prDomAgentNextTaskDelay(agent);
        if (delay < 0)
            return false;
        now += delay;
        prDomAgentRunTask(agent);
        return true;
    }

    // Paints the view into 40 by 40 pixels, as the compositor's frame shows it now.
    Array<uint8_t> paint() {
        PrDrawList* list = prDrawListCreate();
        prHtmlViewFlush(view);
        prLayoutCompositorPlay(compositor, 0, prAffine2Identity(), list);
        Array<uint8_t> drawn = presentation(list);
        prDrawListRelease(list);
        return drawn;
    }

    // Answers `request` with the PNG image that is the resource.
    void respond(PrFetchInterceptRequest* request) {
        fetcher.respondTo(request, PrByteView(*resource), 200, "image/png");
    }

    // Answers the fetches held so far with the resource, and runs the tasks that the answers queue.
    void answer() {
        prNetNullRun(fetcher.net);
        Array<PrFetchInterceptRequest*> answering = fetcher.held;
        for (PrFetchInterceptRequest* request : answering)
            respond(request);
        fetcher.settle(prHtmlPageAgent(page));
    }

    // Answers the held fetch whose URL ends in `name` with `body`, of the content type `type`, and runs the tasks that
    // the answer queues.
    void answer(const String& name, const char* body, const char* type) {
        fetcher.waiting();
        if (!fetcher.respond(name, body, 200, type))
            FAIL("no fetch waits for " << name);
        fetcher.settle(prHtmlPageAgent(page));
    }

    PrDomElement* byId(const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document()), id);
        REQUIRE(element != nullptr);
        return element;
    }

    // Runs now the rendering update that the page's event loop would run next, if it would run one, which commits the
    // view's frame. Returns true if the view committed a frame.
    bool frame() {
        uint32_t before = frames;
        prHtmlViewFlush(view);
        return frames != before;
    }

    // Runs rendering updates until the page wants no other, for a page whose animations end.
    void settle() {
        for (uint32_t i = 0; i < 16 && prHtmlPageRendersNext(page); ++i)
            prHtmlViewFlush(view);
        CHECK_FALSE(prHtmlPageRendersNext(page));
    }

    bool matches(const char* id, const char* selector) {
        bool out = false;
        REQUIRE(prCssElementMatches(byId(id), selector, &out) == PrStatus_Ok);
        return out;
    }
};

// A page of inline SVG whose changes are checked against a full rebuild after each update.
struct ViewedSvg : Viewed {
    explicit ViewedSvg(const char* body) :
            Viewed(format("<style>body {{ margin: 0 }} svg {{ display: block }}</style>{}", body)) {
        update();
    }

    // The work of the frame that the last update committed, or none if it committed none.
    PrCssPresentationStats updated{};

    // Brings the view up to date, checks the presentation against a full recomputation, and returns the nodes of SVG
    // trees that the frame built.
    uint32_t update() {
        updated = frame() ? last.style : PrCssPresentationStats{};
        frame();
        CHECK(verified(prHtmlPagePresentation(page)));
        return updated.svgNodesBuilt;
    }

    void set(const char* id, const char* name, const char* value) { prDomElementSetAttribute(byId(id), name, value); }

    PrDomNode* node(const char* id) { return prDomElementAsNode(byId(id)); }

    // Runs the page's event loop for `milliseconds` of its clock, which runs its rendering updates, and brings the view
    // up to date.
    void run(double milliseconds) {
        for (double until = now + milliseconds; now < until && runNextTask();) {
        }
        update();
    }

    // Seeks the time of the svg element with `id` to `seconds`, and runs the page until its animations have sampled
    // there. An svg's time begins at its document's first rendering update, which takes a seek made before it.
    void seek(const char* id, float seconds) {
        prSvgSvgElementSetCurrentTime(prSvgElementQuery(prDomElementAsEventTarget(byId(id))), seconds);
        run(50);
    }
};

// Two svg elements whose text is set in the SVG fonts Used and Other, and a font that no text reads.
constexpr const char* kSvgFonts =
    "<svg width='100' height='100'><font id='used' horiz-adv-x='500'><font-face font-family='Used'/>"
    "<glyph id='glyph' unicode='a' d='M0 0h100v100z'/></font>"
    "<font id='unread' horiz-adv-x='500'><font-face id='unread-face' font-family='Unread'/>"
    "<glyph id='unread-glyph' unicode='a' d='M0 0h100v100z'/></font>"
    "<text id='used-text' y='10' font-family='Used'>a</text></svg>"
    "<svg width='100' height='100'><text y='10' font-family='Other'>a</text><rect width='1' height='1'/>"
    "<rect width='2' height='2'/><rect width='3' height='3'/><rect width='4' height='4'/></svg>";

// The types of the events heard, in order.
struct Heard {
    Array<String> types;
};

PrDomEventListener recorder(Heard* heard) {
    return PrDomEventListener{
        [](void* context, PrDomEvent* event) {
            PrStringView type = prDomEventType(event);
            static_cast<Heard*>(context)->types.emplace(type);
        },
        heard,
        0,
        nullptr,
        nullptr,
    };
}

// The events heard, each as its type, then for a keyboard event its key and legacy key code, and for a composition
// event its data. An event that the engine did not fire is marked untrusted.
struct HeardKeys {
    Array<String> events;
    bool cancelKeydown = false;
};

PrDomEventListener keyRecorder(HeardKeys* heard) {
    return PrDomEventListener{
        [](void* context, PrDomEvent* event) {
            HeardKeys* heardKeys = static_cast<HeardKeys*>(context);
            PrStringView type = prDomEventType(event);
            String line(type);
            if (PrDomKeyboardEvent* key = prDomKeyboardEventQuery(event)) {
                PrDomKeyboardEventInit members = prDomKeyboardEventMembers(key);
                formatTo(line, " {} {}", members.key, members.keyCode);
                if (members.isComposing)
                    line.append(" composing");
            }
            if (PrDomCompositionEvent* composition = prDomCompositionEventQuery(event)) {
                PrStringView data = prDomCompositionEventData(composition);
                formatTo(line, " {}", data);
            }
            if (!prDomEventIsTrusted(event))
                line.append(" untrusted");
            heardKeys->events.push(line);
            if (heardKeys->cancelKeydown && prStringStartsWith(line, "keydown"))
                prDomEventPreventDefault(event);
        },
        heard,
        0,
        nullptr,
        nullptr,
    };
}

// Listens on `target` for the keyboard's, the composition's and click events.
void listenForKeys(PrDomElement* target, PrDomEventListener* listener) {
    const char* const kTypes[] = {
        "keydown", "keypress", "keyup", "click", "compositionstart", "compositionupdate",
        "compositionend",
    };
    for (const char* type : kTypes)
        prDomEventTargetAddEventListener(prDomNodeAsEventTarget(prDomElementAsNode(target)), type, listener, nullptr);
}

// Listens on the element with the ID `id` for what an edit and a submission fire, and cancels each submission.
void listenForSubmission(Viewed& page, const char* id, PrDomEventListener* listener) {
    const char* const kTypes[] = {"input", "change", "click", "submit"};
    for (const char* type : kTypes) {
        prDomEventTargetAddEventListener(prDomNodeAsEventTarget(prDomElementAsNode(page.byId(id))), type, listener, nullptr);
    }
}

// Returns the events of pressing and releasing a key, with the text that it types between them.
Array<PrAppEvent> press(PrAppKey key, PrAppKeyCode code, const char* text, PrAppModifierFlags modifiers = 0) {
    PrAppEvent down{.kind = PrAppEventKind_KeyDown, .modifiers = modifiers, .keyboard = {.key = key, .code = code, .text = text}};
    PrAppEvent typed{.kind = PrAppEventKind_Text, .modifiers = modifiers, .input = {.text = text}};
    PrAppEvent up = down;
    up.kind = PrAppEventKind_KeyUp;
    if (text[0] == '\0')
        return Array<PrAppEvent>({down, up});
    return Array<PrAppEvent>({down, typed, up});
}

// Returns the ID of the element at a point of the page's viewport, its local name if it has none, or the empty string.
String hitAt(Viewed& page, double x, double y) {
    PrDomElement* element = prCssDocumentElementFromPoint(page.document(), x, y);
    if (element == nullptr)
        return "";
    PrStringView id = prDomElementGetAttribute(element, "id");
    PrStringView text = id.size != 0 ? id : prDomElementLocalName(element);
    return String(text);
}

// Sends a press and a release of the primary button at `point`.
void clickAt(Viewed& page, PrVec2 point) {
    PrAppEvent event{.kind = PrAppEventKind_PointerMove, .pointer = {.position = point}};
    page.input(event);
    page.frame();
    event.kind = PrAppEventKind_PointerDown;
    page.input(event);
    event.kind = PrAppEventKind_PointerUp;
    page.input(event);
}

// The wheel events heard, each as its target's id, its vertical delta, and whether it can be canceled. A listener
// cancels each one while `cancel` is set.
struct HeardWheels {
    Array<String> events;
    bool cancel = false;
};

PrDomEventListener wheelRecorder(HeardWheels* heard) {
    return PrDomEventListener{
        [](void* context, PrDomEvent* event) {
            HeardWheels* heardWheels = static_cast<HeardWheels*>(context);
            PrDomWheelEvent* wheel = prDomWheelEventQuery(event);
            REQUIRE(wheel != nullptr);
            PrDomElement* target = prDomElementQuery(prDomEventTarget(event));
            PrStringView id = target != nullptr ? prDomElementId(target) : PrStringView{};
            String line(id.data != nullptr ? id : PrStringView(""));
            formatTo(line, " {}", int(prDomWheelEventMembers(wheel).deltaY));
            line.append(prDomEventCancelable(event) ? " cancelable" : "");
            heardWheels->events.push(line);
            if (heardWheels->cancel)
                prDomEventPreventDefault(event);
        },
        heard,
        uint64_t(reinterpret_cast<uintptr_t>(heard)),
        nullptr,
        nullptr,
    };
}

// Returns a wheel's scroll by `pixels` down at `at`, at `time`.
PrAppEvent wheelAt(PrVec2 at, float pixels, PrClockTime time) {
    return PrAppEvent{.kind = PrAppEventKind_Scroll, .time = time, .scroll = {.position = at, .delta = PrVec2{0, pixels}}};
}

// The edits heard at a textarea, each as its type, input type, data and whether it is composing, and its value after
// it. A listener cancels each beforeinput while `cancel` is set.
struct HeardEdits {
    Array<String> events;
    bool cancel = false;
};

PrDomEventListener editRecorder(HeardEdits* heard) {
    return PrDomEventListener{
        [](void* context, PrDomEvent* event) {
            HeardEdits* heard = static_cast<HeardEdits*>(context);
            PrStringView type = prDomEventType(event);
            String line(type);
            if (PrDomInputEvent* input = prDomInputEventQuery(event)) {
                PrStringView kind = prDomInputEventInputType(input);
                PrStringView data = prDomInputEventData(input);
                formatTo(line, " {} [{}]", kind, data);
                if (prDomInputEventIsComposing(input))
                    line.append(" composing");
                if (heard->cancel && prDomEventCancelable(event))
                    prDomEventPreventDefault(event);
            }
            heard->events.push(line);
        },
        heard,
        0,
        nullptr,
        nullptr,
    };
}

String valueOf(PrDomElement* element) {
    PrDomEventTarget* target = prDomNodeAsEventTarget(prDomElementAsNode(element));
    PrRawString value = prHtmlTextAreaElementValue(prHtmlTextAreaElementQuery(target));
    String out(prRawStringView(&value));
    prRawStringReset(&value);
    return out;
}

// A textarea with focus and a recorder on its edits, and the caret at the end of its text.
struct EditedArea {
    Viewed page;
    PrDomElement* area;
    HeardEdits heard;
    PrDomEventListener listener;

    explicit EditedArea(PrStringView markup) : page(markup) {
        area = page.byId("t");
        listener = editRecorder(&heard);
        const char* const kTypes[] = {"beforeinput", "input", "compositionstart", "compositionupdate", "compositionend"};
        for (const char* type : kTypes)
            prDomEventTargetAddEventListener(prDomNodeAsEventTarget(prDomElementAsNode(area)), type, &listener, nullptr);
        prHtmlFocus(area, nullptr);
        uint32_t end = uint32_t(valueOf(area).count());
        prHtmlTextControlSetSelectionRange(area, end, end, PrDomSelectionDirection_None);
    }
};

// Appends the text of the subtree of `node` in `tree` to `out`.
void appendText(PrLayoutTree* tree, PrLayoutNode node, String& out) {
    if (prLayoutNodeKind(tree, node) == PrLayoutNodeKind_Text) {
        PrStringView text = prLayoutNodeText(tree, node);
        out.append(text);
        return;
    }
    for (PrLayoutNode child = prLayoutNodeFirstChild(tree, node); child != kPrLayoutNodeNone;
            child = prLayoutNodeNextSibling(tree, child))
        appendText(tree, child, out);
}

// Returns the text of each margin box of the page at `index` of a paged view, by PrLayoutMarginBox, and "-" for a box
// that the page does not generate.
Array<String> marginTexts(Viewed& v, uint32_t index) {
    PrLayoutTree* tree = prCssPresentationTree(prHtmlPagePresentation(v.page));
    PrLayoutNode boxes[PrLayoutMarginBox_Count];
    prLayoutTreePageMargins(tree, index, boxes);
    Array<String> texts;
    for (PrLayoutNode box : boxes) {
        String text = box != kPrLayoutNodeNone ? "" : "-";
        if (box != kPrLayoutNodeNone)
            appendText(tree, box, text);
        texts.push(text);
    }
    return texts;
}

// Returns the text of the margin box `which` of the page at `index`.
String marginText(Viewed& v, uint32_t index, PrLayoutMarginBox which) {
    return marginTexts(v, index)[which];
}

// Lays `v` out as pages over a US letter page, and returns the number of pages.
uint32_t paged(Viewed& v) {
    PrLayoutPageBox initial = prLayoutPageBoxDefault();
    prHtmlViewSetPaged(v.view, &initial, 0);
    return prHtmlViewPageCount(v.view);
}

// A host's frame for a page in an 800x600 viewport: an update that commits the last job's scene and starts the next,
// and a present.
void frameOf(Viewed& page) {
    prHtmlViewSetViewport(page.view, PrVec2{800, 600});
    page.frame();
    prLayoutCompositorFrame(page.compositor);
}

// A user's wheel down by `pixels` at `point`, which the compositor scrolls, shown in a frame.
void wheelDown(Viewed& page, PrVec2 point, float pixels) {
    prLayoutCompositorScrollAt(page.compositor, 0, prLayoutVecFromPx(point), prLayoutVecFromPx(PrVec2{0, pixels}),
        PrLayoutWheelPhase_Unknown, false, page.clock.at(page.now));
    frameOf(page);
}

// Records the events at each element of a page as type@id, and joins those of an input.
struct PointerLog {
    Array<String> log;
    bool cancelDown = false;
    const char* PR_NULLABLE cancel = nullptr;   // the type of the events to cancel
    bool innermost = false;                     // hears an event only at its target or nearest listener
    PrDomElement* capture = nullptr;

    static void record(void* context, PrDomEvent* event) {
        PointerLog& self = *static_cast<PointerLog*>(context);
        PrStringView type = prDomEventType(event);
        PrDomElement* element = prDomElementQuery(prDomEventCurrentTarget(event));
        PrStringView id = element != nullptr ? prDomElementGetAttribute(element, "id") : PrStringView{"?"};
        self.log.push(format("{}@{}", type, id));
        if ((type == "pointerdown" && self.cancelDown) || (self.cancel != nullptr && type == self.cancel))
            prDomEventPreventDefault(event);
        if (self.innermost)
            prDomEventStopPropagation(event);
        if (type == "pointerdown" && self.capture != nullptr) {
            PrDomPointerEvent* pointer = prDomPointerEventQuery(event);
            prHtmlElementSetPointerCapture(self.capture, prDomPointerEventMembers(pointer).pointerId);
        }
    }

    String take() {
        String joined;
        for (const String& entry : log) {
            joined.append(entry);
            joined.append(' ');
        }
        log.clear();
        return joined;
    }
};

// Returns a PDF of `pages` pages, each `width` by `height` points, whose content fills the page with red, and the lower
// half of the second page's with blue.
String redPdf(uint32_t pages, float width, float height) {
    String pdf = "%PDF-1.7\n";
    Array<uint32_t> offsets;
    auto object = [&](const String& body) {
        offsets.push(pdf.count());
        pdf.append(format("{} 0 obj\n{}\nendobj\n", offsets.count(), body));
    };
    String kids;
    for (uint32_t i = 0; i < pages; ++i)
        kids.append(format("{} 0 R ", 3 + 2 * i));
    object("<< /Type /Catalog /Pages 2 0 R >>");
    object(format("<< /Type /Pages /Kids [{}] /Count {} >>", kids, pages));
    for (uint32_t i = 0; i < pages; ++i) {
        object(format("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 {} {}] /Contents {} 0 R >>", width, height, 4 + 2 * i));
        String content = format("1 0 0 rg 0 0 {} {} re f", width, height);
        if (i == 1)
            content.append(format(" 0 0 1 rg 0 0 {} {} re f", width, height / 2));
        object(format("<< /Length {} >>\nstream\n{}\nendstream", content.count(), content));
    }
    uint32_t xref = pdf.count();
    pdf.append(format("xref\n0 {}\n0000000000 65535 f \n", offsets.count() + 1));
    for (uint32_t offset : offsets)
        pdf.append(format("{:010} 00000 n \n", offset));
    pdf.append(format("trailer\n<< /Size {} /Root 1 0 R >>\nstartxref\n{}\n%%EOF\n", offsets.count() + 1, xref));
    return pdf;
}

// The resource of a Viewed whose fetches wait for answer(name, body, type).
const Array<uint8_t> kHeld;

// Runs the page's event loop for `milliseconds` of its clock, which runs its rendering updates, and the updates of the
// view that follow them.
void runFor(Viewed& page, double milliseconds) {
    for (double until = page.now + milliseconds; page.now < until && page.runNextTask();)
        page.settle();
    page.settle();
}

// The document of the content navigable of the element with `id`.
PrDomDocument* contentDocument(Viewed& page, const char* id) {
    PrHtmlElement* element = prHtmlElementQuery(prDomElementAsEventTarget(page.byId(id)));
    REQUIRE(element != nullptr);
    PrHtmlWindow* window = prHtmlElementContentWindow(element);
    REQUIRE(window != nullptr);
    return prHtmlWindowDocument(window);
}

// Returns the embed element of the page at `index` of a PDF viewer's document.
PrDomElement* pdfPage(PrDomDocument* document, uint32_t index) {
    PrDomElement* body = prDomDocumentBody(document);
    REQUIRE(body != nullptr);
    PrDomElement* section = prDomNodeFirstElementChild(prDomElementAsNode(body));
    for (uint32_t i = 0; i < index && section != nullptr; ++i)
        section = prDomNodeNextElementSibling(prDomElementAsNode(section));
    REQUIRE(section != nullptr);
    PrDomElement* embed = prDomNodeFirstElementChild(prDomElementAsNode(section));
    REQUIRE(embed != nullptr);
    return embed;
}

// Returns the sections of a PDF viewer's document, which each hold a page.
uint32_t pdfPages(PrDomDocument* document) {
    PrDomElement* body = prDomDocumentBody(document);
    REQUIRE(body != nullptr);
    uint32_t count = 0;
    for (PrDomElement* child = prDomNodeFirstElementChild(prDomElementAsNode(body)); child != nullptr;
            child = prDomNodeNextElementSibling(prDomElementAsNode(child))) {
        if (prDomElementLocalName(child) == "section")
            ++count;
    }
    return count;
}

// The selection of a document's text.

// The first child of the element whose ID is `id`.
PrDomNode* firstChildOf(Viewed& page, const char* id) {
    PrDomNode* child = prDomNodeFirstChild(prDomElementAsNode(page.byId(id)));
    REQUIRE(child != nullptr);
    return child;
}

// The text of the selection of the page's document, as it renders.
String selectedText(Viewed& page) {
    PrRawString text = prCssSelectionToString(prDomDocumentSelection(page.document()));
    String out(prRawStringView(&text));
    prRawStringReset(&text);
    return out;
}

// The selection of a page's document that a test sets, with the range that the test holds for it.
struct Selecting {
    Viewed& page;
    PrDomRange* range = nullptr;

    explicit Selecting(Viewed& page) : page(page) {}
    ~Selecting() { prDomRangeRelease(range); }

    PrDomRange* fresh() {
        prDomRangeRelease(range);
        range = prDomRangeCreate(page.document());
        return range;
    }

    void select(PrDomNode* anchor, uint32_t anchorOffset, PrDomNode* focus, uint32_t focusOffset) {
        PrDomSelection* selection = prDomDocumentSelection(page.document());
        REQUIRE(prDomSelectionSetBaseAndExtent(selection, anchor, anchorOffset, focus, focusOffset, fresh()) ==
            PrStatus_Ok);
    }

    void selectChildren(const char* id) {
        PrDomSelection* selection = prDomDocumentSelection(page.document());
        REQUIRE(prDomSelectionSelectAllChildren(selection, prDomElementAsNode(page.byId(id)), fresh()) == PrStatus_Ok);
    }
};

// A user's input to a page's view: presses and drags of the primary button, keys, and a clipboard that holds text. One
// input is current at a time, whose application the window's answers.
struct Input {
    static inline Input* current = nullptr;

    Viewed& page;
    PrApp app{};
    PrAppWindow window{};
    String clipboard;

    explicit Input(Viewed& page) : page(page) {
        current = this;
        app.dataWriteFn = [](PrApp*, PrAppDataSource, const PrAppDataContent* content) -> PrStatus {
            current->clipboard = String(content->text);
            return PrStatus_Ok;
        };
        app.cancelFn = [](PrApp*, void* PR_NULLABLE) {};
        window.appFn = [](const PrAppWindow*) { return &current->app; };
        window.requestFrameFn = [](PrAppWindow*) {};
        prHtmlViewSetWindow(page.view, &window);
    }
    ~Input() {
        prHtmlViewSetWindow(page.view, nullptr);
        current = nullptr;
    }

    // Presses the primary button at `point` as press `clicks` of a sequence, moves it to `to`, and releases it there.
    void drag(PrVec2 point, PrVec2 to, uint32_t clicks = 1, PrAppModifierFlags modifiers = 0) {
        PrAppEvent event{.kind = PrAppEventKind_PointerMove, .modifiers = modifiers, .pointer = {.position = point}};
        page.input(event);
        page.frame();
        event.kind = PrAppEventKind_PointerDown;
        event.pointer.clicks = clicks;
        page.input(event);
        event.kind = PrAppEventKind_PointerMove;
        event.pointer.position = to;
        page.input(event);
        event.kind = PrAppEventKind_PointerUp;
        page.input(event);
    }

    void press(PrVec2 point, uint32_t clicks = 1, PrAppModifierFlags modifiers = 0) {
        drag(point, point, clicks, modifiers);
    }

    void key(PrAppKey key, PrAppModifierFlags modifiers = 0) {
        PrAppEvent event{.kind = PrAppEventKind_KeyDown, .modifiers = modifiers, .keyboard = {.key = key}};
        page.input(event);
        event.kind = PrAppEventKind_KeyUp;
        page.input(event);
    }
};

// The point of the viewport just after the caret at `offset` in the Text node `text`, half way down its line.
PrVec2 caretPoint(PrDomNode* text, uint32_t offset) {
    PrDomRect rect{};
    REQUIRE(prCssCaretPositionGetClientRect(PrCssCaretPosition{text, offset}, &rect));
    return PrVec2{float(rect.x + 0.5), float(rect.y + rect.height / 2)};
}

// The selectstart events heard, each as the kind of its target's node.
struct HeardStarts {
    Array<String> targets;
    bool cancel = false;
};

PrDomEventListener startRecorder(HeardStarts* heard) {
    return PrDomEventListener{
        [](void* context, PrDomEvent* event) {
            HeardStarts* starts = static_cast<HeardStarts*>(context);
            PrDomNode* target = prDomNodeQuery(prDomEventTarget(event));
            bool text = target != nullptr && prDomNodeType(target) == PrDomNodeType_Text;
            starts->targets.emplace(text ? "#text" : "node");
            if (starts->cancel)
                prDomEventPreventDefault(event);
        },
        heard,
        0,
        nullptr,
        nullptr,
    };
}

// The embed of the scene that a view presents.
constexpr uint64_t kPresented = 0;

// A 20px scroll container, lime for its first 30px and blue for the 90px below, whose timeline animates the box #m
// fixed below it, by `keyframes`.
String timelinePage(const char* keyframes) {
    return format("<style>body {{ margin: 0 }} #s {{ overflow: auto; height: 20px; scroll-timeline: --t }}"
        "#a {{ height: 30px; background: lime }} #b {{ height: 90px; background: blue }}"
        "@keyframes k {{ {} }} #m {{ position: fixed; top: 25px; left: 0; margin: 0; width: 20px; "
        "height: 10px; background: red; animation: k linear; animation-timeline: --t }}</style>"
        "<div id=s><p id=m></p><div id=a></div><div id=b></div></div><div style='height: 5000px'></div>",
        keyframes);
}

// Returns the 40 by 40 pixels of the compositor's frame now, which no rendering update runs before.
Array<uint8_t> composited(Viewed& page) {
    PrDrawList* list = prDrawListCreate();
    prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
    Array<uint8_t> drawn = presentation(list);
    prDrawListRelease(list);
    return drawn;
}

// Fingers on a page, whose events the elements of the page hear.
struct Fingers {
    Viewed& page;
    PointerLog log{};
    PrDomEventListener listener{PointerLog::record, &log, 1, nullptr, nullptr};

    explicit Fingers(Viewed& page) : page(page) {
        prHtmlViewFlush(page.view);
        log.innermost = true;
    }

    void hear(const char* id, Span<const char* const> types) {
        for (const char* type : types)
            prDomEventTargetAddEventListener(prDomElementAsEventTarget(page.byId(id)), type, &listener, nullptr);
    }

    // Sends a finger's event, and returns what the elements heard.
    String send(PrAppEventKind kind, float x, float y, uint32_t id = 7) {
        page.now += 10;
        PrAppPointerEvent pointer{.position = PrVec2{x, y}, .type = PrAppPointerType_Touch, .id = id};
        page.input(PrAppEvent{.kind = kind, .pointer = pointer});
        return log.take();
    }
    String down(float x, float y, uint32_t id = 7) { return send(PrAppEventKind_PointerDown, x, y, id); }
    String move(float x, float y, uint32_t id = 7) { return send(PrAppEventKind_PointerMove, x, y, id); }
    String up(float x, float y, uint32_t id = 7) { return send(PrAppEventKind_PointerUp, x, y, id); }

    // Drags a finger from one point to another, rests, and lifts it.
    void drag(PrVec2 from, PrVec2 to) {
        down(from.x, from.y);
        for (int i = 1; i <= 8; ++i)
            move(from.x + (to.x - from.x) * float(i) / 8, from.y + (to.y - from.y) * float(i) / 8);
        page.now += 200;
        up(to.x, to.y);
        page.frame();
    }

    PrVec2 scrolled(const char* id) {
        return PrVec2{float(prCssElementScrollLeft(page.byId(id))), float(prCssElementScrollTop(page.byId(id)))};
    }
};

const char* const kFingerTypes[] = {
    "pointerdown", "pointermove", "pointerup", "pointercancel", "touchstart", "touchmove", "touchend", "touchcancel",
    "mousemove", "mousedown", "mouseup", "click",
};

const char* const kScroller = "<style>body { margin: 0 } #s { width: 30px; height: 30px; overflow: scroll;"
    " scrollbar-width: none } #c { width: 300px; height: 300px }</style><div id=s><div id=c></div></div>";

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a change to an SVG font rebuilds only the text that reads its family") {
    ViewedSvg viewed(kSvgFonts);
    uint32_t nodes = viewed.update();
    CHECK(nodes == 0);

    // No text reads this family, whatever happens to its font.
    viewed.set("unread-glyph", "horiz-adv-x", "900");
    CHECK(viewed.update() == 0);
    viewed.set("unread-face", "unicode-range", "U+0061");
    CHECK(viewed.update() == 0);

    // The glyphs of the font that the first element's text reads, and not the second element, which has more nodes.
    viewed.set("glyph", "horiz-adv-x", "900");
    uint32_t used = viewed.update();
    CHECK(used != 0);
    CHECK(used < 6);

    // A face takes the name of a family that text looked for and did not find.
    viewed.set("unread-face", "font-family", "Other");
    uint32_t other = viewed.update();
    CHECK(other > used);

    // Removing the font takes it from the text that reads it.
    prDomNodeRemoveChild(prDomNodeParentNode(viewed.node("used")), viewed.node("used"));
    CHECK(viewed.update() != 0);
}

TEST_CASE("a view commits a frame at each rendering update that something changed for, and no other") {
    Viewed page("<style>body { margin: 0 } #a { height: 10px }</style><div id=a></div>");
    REQUIRE(page.frame());
    CHECK(page.last.laidOut);
    CHECK(page.last.layout.blocksLaidOut != 0);
    CHECK(page.last.documents == 1);
    // Nothing changed, so no rendering update runs.
    CHECK_FALSE(prHtmlPageRendersNext(page.page));
    CHECK_FALSE(page.frame());
    prLayoutCompositorFrame(page.compositor);
    CHECK(page.presented == 1);

    // A change brings a rendering update, which restyles what changed and commits its frame.
    prDomElementSetAttribute(page.byId("a"), "style", "height: 20px");
    CHECK(prHtmlPageRendersNext(page.page));
    REQUIRE(page.frame());
    CHECK(page.last.style.elementsStyled == 1);
}

TEST_CASE("a view settles once a frame shows its documents as they are, which an animation's time does not unsettle") {
    Viewed page("<style>body { margin: 0 } @keyframes grow { to { width: 30px } }"
        "#a { width: 10px; height: 10px; animation: grow 1s infinite }</style><div id=a></div><div id=b></div>");
    CHECK(prHtmlViewOutput(page.view).settling);
    REQUIRE(page.frame());
    CHECK_FALSE(prHtmlViewOutput(page.view).settling);
    // The animation renders at each update, and a frame that shows its time is settled.
    CHECK(prHtmlPageRendersNext(page.page));
    page.frame();
    CHECK_FALSE(prHtmlViewOutput(page.view).settling);
    // A change unsettles the view until the frame of the next rendering update shows it.
    prDomElementSetAttribute(page.byId("b"), "style", "height: 20px");
    CHECK(prHtmlViewOutput(page.view).settling);
    REQUIRE(page.frame());
    CHECK_FALSE(prHtmlViewOutput(page.view).settling);
}

TEST_CASE("a view of a render-blocked document settles once a frame shows the document") {
    Array<uint8_t> sheet;
    Viewed page("<link rel=stylesheet href=a.css><p>x", nullptr, &sheet, true, "https://example.test/");
    REQUIRE(prHtmlPageIsRenderBlocked(page.page));
    CHECK(prHtmlViewOutput(page.view).settling);
    page.answer("a.css", "p { color: red }", "text/css");
    CHECK(prHtmlViewOutput(page.view).settling);
    REQUIRE(page.frame());
    CHECK_FALSE(prHtmlViewOutput(page.view).settling);
}

TEST_CASE("a view's viewport is the window's media environment and the extent the document is laid out in") {
    Viewed page("<style>body { margin: 0 } #a { height: 10px } @media (max-width: 500px) { #a { height: 30px } }"
        "</style><div id=a></div>");
    page.frame();
    CHECK(prCssElementGetBoundingClientRect(page.byId("a")).height == 10.0);
    CHECK(prCssElementGetBoundingClientRect(page.byId("a")).width == 800.0);
    prHtmlViewSetViewport(page.view, PrVec2{400, 300});
    CHECK(page.frame());
    CHECK(prCssElementGetBoundingClientRect(page.byId("a")).height == 30.0);
    CHECK(prCssElementGetBoundingClientRect(page.byId("a")).width == 400.0);
}

TEST_CASE("a view embedded in a slot of another scene commits its document for the slot, at its zoom, and scrolls there") {
    Viewed page("<style>html { scrollbar-width: none } body { margin: 0; background: rgb(0, 255, 0) } div { height: "
        "100px }</style><div></div>",
        nullptr, nullptr, false, "about:blank", nullptr, 9);
    // The scene around the document: a slot of 20 by 20 px at the top left of 40 by 40, which shows embed 9.
    PrLayoutTreeDesc treeDesc{.targetPixelRatio = 1};
    PrLayoutTree* outer = prLayoutTreeCreate(&treeDesc);
    PrLayoutStyle plain = prLayoutStyleDefault();
    PrLayoutNode root = prLayoutNodeCreateElement(outer, kPrLayoutNodeNone, prLayoutStyleIntern(outer, &plain));
    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    box.width = prLayoutLengthPx(20);
    box.height = prLayoutLengthPx(20);
    PrLayoutStyle sized = prLayoutStyleDefault();
    sized.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(outer, &box);
    PrLayoutNode slot = prLayoutNodeCreateReplaced(outer, root, prLayoutStyleIntern(outer, &sized));
    PrLayoutContent content{.kind = PrLayoutContentKind_Embed, .embed = 9};
    prLayoutNodeSetContent(outer, slot, &content);
    PrLayoutViewport viewport{.root = root, .extent = prLayoutVecFromPx(PrVec2{40, 40})};
    prLayoutTreeLayout(outer, &viewport, nullptr, 0);
    const PrLayoutScene* scene = prLayoutTreeScene(outer);
    PrLayoutCommitScene committed{.scene = scene, .transform = prAffine2Identity()};
    PrLayoutCommit commit{.scenes = &committed, .sceneCount = 1};
    prLayoutCompositorCommit(page.compositor, &commit);
    // The document lays out in 10 by 10 CSS pixels at a zoom of 2, which fill the slot.
    prHtmlViewSetViewport(page.view, PrVec2{10, 10});
    prHtmlViewSetZoom(page.view, 2);
    PrDrawList* list = prDrawListCreate();
    prHtmlViewFlush(page.view);
    prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
    Array<uint8_t> drawn = presentation(list);
    prDrawListRelease(list);
    auto green = [&](uint32_t x, uint32_t y) { return drawn[(y * 40 + x) * 4 + 1]; };
    CHECK(green(15, 15) == 255);
    CHECK(green(25, 25) == 0);
    // A wheel at a point of the document scrolls it in the compositor, from its own scene.
    PrAppEvent event = wheelAt(PrVec2{5, 5}, 30, page.clock.at(1000));
    page.input(event);
    CHECK(prHtmlWindowScrollY(prHtmlPageWindow(page.page)) == 30.0);
    prLayoutSceneRelease(scene);
    prLayoutTreeDestroy(outer);
}

TEST_CASE("an inline box split by a block has its parts and its row as client rects, and bounds of those with area") {
    Viewed page("<style>body { margin: 0 } .w { width: 500px } b { display: inline-block; height: 1px }</style>"
        "<div class=w><span id=empty><b style='width: 100px'></b><div></div><b style='width: 200px'></b></span></div>"
        "<div class=w><span id=tall><b style='width: 100px'></b><div style='height: 100px'></div>"
        "<b style='width: 200px'></b></span></div><div class=w><span id=split>ab<div>c</div>d</span></div>"
        "<div class=w><span id=alone><div></div></span></div>");
    page.frame();
    // A row with no height widens no bounds; one with height does.
    CHECK(prCssElementGetBoundingClientRect(page.byId("empty")).width == 200.0);
    CHECK(prCssElementGetBoundingClientRect(page.byId("tall")).width == 500.0);
    // The part before the block, its row, and the part after, in content order. offsetTop is the first part's.
    PrDomRect rects[3]{};
    REQUIRE(prCssElementGetClientRects(page.byId("split"), rects, 3) == 3);
    CHECK(rects[1].width == 500.0);
    CHECK(rects[0].y < rects[1].y);
    CHECK(rects[1].y < rects[2].y);
    PrHtmlElement* split = prHtmlElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(page.byId("split"))));
    CHECK(double(prHtmlElementOffsetTop(split)) == rects[0].y);
    // A box that holds only a block has an empty part on a line before its row and after it
    // (CSS2/#anonymous-block-level). If no rect has any area, the bounds are those of the first.
    PrDomRect alone[3]{};
    REQUIRE(prCssElementGetClientRects(page.byId("alone"), alone, 3) == 3);
    CHECK(alone[0].width == 0.0);
    CHECK(alone[1].width == 500.0);
    CHECK(alone[2].width == 0.0);
    PrDomRect bounds = prCssElementGetBoundingClientRect(page.byId("alone"));
    CHECK(bounds.x == alone[0].x);
    CHECK(bounds.width == 0.0);
    CHECK(bounds.height == 0.0);
}

TEST_CASE("client rects and hit tests follow a projected box, cut where it passes behind the eye") {
    Viewed page("<style>body { margin: 0 } #p { perspective: 40px; width: 40px; height: 40px }"
        "#c { width: 40px; height: 40px; transform: rotateY(30deg) }#q { perspective: 10px; width: 40px; height: 40px }"
        "#d { width: 40px; height: 40px; transform: rotateY(45deg) }</style>"
        "<div id=p><div id=c></div></div><div id=q><div id=d></div></div>");
    page.frame();
    // At 30deg, the left edge comes toward the eye at w = 0.75 and the right edge goes away at w = 1.25.
    PrDomRect turned = prCssElementGetBoundingClientRect(page.byId("c"));
    CHECK(turned.x == doctest::Approx(20 - 17.3205 / 0.75).epsilon(0.01));
    CHECK(turned.x + turned.width == doctest::Approx(20 + 17.3205 / 1.25).epsilon(0.01));
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page.page));
    CHECK(prCssDocumentElementFromPoint(document, 30, 20) == page.byId("c"));
    CHECK(prCssDocumentElementFromPoint(document, 36, 20) == page.byId("p"));
    // At a perspective of 10px, the left part of the card is behind the eye. Its rect is cut there, and is finite.
    PrDomRect cut = prCssElementGetBoundingClientRect(page.byId("d"));
    CHECK(cut.x < -1000.0);
    CHECK(cut.x > -1e6);
    CHECK(cut.x + cut.width == doctest::Approx(20 + 14.1421 / 2.4142).epsilon(0.01));
}

TEST_CASE("the offsets a compositor scrolls to reach the document at the next rendering update") {
    Viewed page("<div style='height: 5000px'></div>");
    page.frame();
    CHECK(prLayoutCompositorScroll(page.compositor, 0, kPrLayoutNodeNone, prLayoutVecFromPx(PrVec2{0, 100})).y.raw ==
        prLayoutUnitFromPx(100).raw);
    CHECK(prHtmlWindowScrollY(prHtmlPageWindow(page.page)) == 0.0);
    CHECK(prHtmlPageRendersNext(page.page));
    page.frame();
    CHECK(prHtmlWindowScrollY(prHtmlPageWindow(page.page)) == 100.0);
}

TEST_CASE("a compositor's scroll of a document that a navigation has since replaced moves nothing") {
    Viewed page("<div style='height: 5000px'></div>");
    page.frame();
    prLayoutCompositorScroll(page.compositor, 0, kPrLayoutNodeNone, prLayoutVecFromPx(PrVec2{0, 100}));
    // The new document takes the window's place before the compositor's scroll reaches the old one, and is laid out, as
    // a script's read of its geometry lays it out.
    REQUIRE(prHtmlPageLoad(page.page, "<div id=d style='height: 5000px'></div>", "about:blank", nullptr) ==
        PrStatus_Ok);
    prCssElementGetBoundingClientRect(page.byId("d"));
    page.frame();
    CHECK(prHtmlWindowScrollY(prHtmlPageWindow(page.page)) == 0.0);
    // The new document's frame is the compositor's, which scrolls it from its own top.
    CHECK(prLayoutCompositorScroll(page.compositor, 0, kPrLayoutNodeNone, prLayoutVecFromPx(PrVec2{0, -50})).y.raw == 0);
}

TEST_CASE("the offsets a document scrolls itself to reach the compositor with the frame of the next rendering update") {
    Viewed page("<div style='height: 5000px'></div>");
    page.frame();
    PrHtmlWindow* window = prHtmlPageWindow(page.page);
    PrCssScrollToOptions to{.hasTop = true, .top = 100};
    prHtmlWindowScroll(window, &to);
    CHECK(page.frame());
    // The compositor shows the document at 100: scrolling back to the top moves it all the way.
    CHECK(prLayoutCompositorScroll(page.compositor, 0, kPrLayoutNodeNone, prLayoutVecFromPx(PrVec2{0, -150})).y.raw ==
        prLayoutUnitFromPx(-100).raw);
}

TEST_CASE("a view routes the pointer to the elements under it") {
    Viewed page("<style>body { margin: 0 } div { height: 50px }</style><div id=a></div><div id=b></div>");
    page.frame();
    Heard heard;
    PrDomEventListener listener = recorder(&heard);
    PrDomEventTarget* a = prDomNodeAsEventTarget(prDomElementAsNode(page.byId("a")));
    const char* const kTypes[] = {"mousedown", "mouseup", "click"};
    for (const char* type : kTypes)
        prDomEventTargetAddEventListener(a, type, &listener, nullptr);

    // A move hovers at the view's next update.
    PrAppEvent event{.kind = PrAppEventKind_PointerMove, .pointer = {.position = PrVec2{10, 10}}};
    CHECK(page.input(event) == PrHtmlViewEventResult_Handled);
    CHECK_FALSE(page.matches("a", ":hover"));
    page.frame();
    CHECK(page.matches("a", ":hover"));
    event.pointer.position = PrVec2{10, 60};
    page.input(event);
    page.frame();
    CHECK_FALSE(page.matches("a", ":hover"));
    CHECK(page.matches("b", ":hover"));

    // A press and a release over one element click it; a release over another does not.
    event.pointer.position = PrVec2{10, 10};
    event.kind = PrAppEventKind_PointerDown;
    page.input(event);
    CHECK(page.matches("a", ":active"));
    event.kind = PrAppEventKind_PointerUp;
    page.input(event);
    CHECK_FALSE(page.matches("a", ":active"));
    event.kind = PrAppEventKind_PointerDown;
    page.input(event);
    event.kind = PrAppEventKind_PointerUp;
    event.pointer.position = PrVec2{10, 60};
    page.input(event);
    CHECK(heard.types == Array<String>({"mousedown", "mouseup", "click", "mousedown"}));
}

TEST_CASE("a key fires keydown, a keypress for its text and keyup at the focused element, all trusted") {
    Viewed page("<div id=a tabindex=0></div>");
    HeardKeys heard;
    PrDomEventListener listener = keyRecorder(&heard);
    listenForKeys(page.byId("a"), &listener);
    prHtmlFocus(page.byId("a"), nullptr);
    page.send(press('A', PrAppKeyCode_KeyA, "a"));
    page.send(press('A', PrAppKeyCode_KeyA, "A", PrAppModifierFlag_Shift));
    CHECK(heard.events == Array<String>({
        "keydown a 65", "keypress a 97", "keyup a 65", "keydown A 65",
        "keypress A 65", "keyup A 65",
    }));

    // A shortcut types no text, and a canceled keydown drops the text of its key.
    heard.events.clear();
    page.send(press('A', PrAppKeyCode_KeyA, "a", PrAppModifierFlag_Control));
    heard.cancelKeydown = true;
    page.send(press('1', PrAppKeyCode_Digit1, "1"));
    CHECK(heard.events == Array<String>({"keydown a 65", "keyup a 65", "keydown 1 49", "keyup 1 49"}));
}

TEST_CASE("the first focusable element with autofocus is focused at the next rendering update, once") {
    Viewed page("<svg><rect id=plain autofocus width=10 height=10 /><rect id=rect autofocus tabindex=0 width=10 "
        "height=10 /></svg><input id=input autofocus>");
    PrDomNode* root = prDomDocumentAsNode(page.document());
    // The rendering update flushes the candidates, as the next frame of the window would.
    auto frame = [&] {
        page.frame();
        htmlFocusFlushAutofocus(page.document());
    };
    frame();
    // The rect without a tabindex is not focusable, and the input comes after the rect that is.
    CHECK(prHtmlActiveElement(root) == page.byId("rect"));
    // The candidates are flushed once. A later autofocus attribute focuses nothing.
    prHtmlBlur(page.byId("rect"));
    prDomElementSetAttribute(page.byId("input"), "autofocus", "");
    frame();
    CHECK(prHtmlActiveElement(root) != page.byId("input"));
}

TEST_CASE("typing in a textarea fires beforeinput and input around the edit") {
    EditedArea e("<textarea id=t>ab</textarea>");
    e.page.send(press('C', PrAppKeyCode_KeyC, "c"));
    CHECK(valueOf(e.area) == "abc");
    CHECK(e.heard.events == Array<String>({"beforeinput insertText [c]", "input insertText [c]"}));
    CHECK(prHtmlTextControlSelectionStart(e.area) == 3);
}

TEST_CASE("a canceled beforeinput leaves a textarea's value as it was") {
    EditedArea e("<textarea id=t>ab</textarea>");
    e.heard.cancel = true;
    e.page.send(press('C', PrAppKeyCode_KeyC, "c"));
    CHECK(valueOf(e.area) == "ab");
    CHECK(e.heard.events == Array<String>({"beforeinput insertText [c]"}));
}

TEST_CASE("Left and Right move as a right-to-left textarea shows its text") {
    const char* const kDirs[] = {"rtl", "auto"};
    for (const char* dir : kDirs) {
        String html = format("<meta charset=utf-8><textarea id=t dir={}>\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d</textarea>", dir);
        EditedArea e(html);
        CHECK(prHtmlTextControlSelectionStart(e.area) == 4);
        e.page.send(press(PrAppKey_Right, PrAppKeyCode_ArrowRight, ""));
        CHECK(prHtmlTextControlSelectionStart(e.area) == 3);
        e.page.send(press(PrAppKey_Left, PrAppKeyCode_ArrowLeft, ""));
        CHECK(prHtmlTextControlSelectionStart(e.area) == 4);
        e.page.send(press(PrAppKey_Home, PrAppKeyCode_Home, ""));
        CHECK(prHtmlTextControlSelectionStart(e.area) == 0);
    }
}

TEST_CASE("the arrows run through a textarea's text in order, whatever its direction shows") {
    EditedArea e("<meta charset=utf-8><textarea id=t>abc \xd7\x90\xd7\x91\xd7\x92 def</textarea>");
    prHtmlTextControlSetSelectionRange(e.area, 3, 3, PrDomSelectionDirection_None);
    for (uint32_t expected = 4; expected <= 8; ++expected) {
        e.page.send(press(PrAppKey_Right, PrAppKeyCode_ArrowRight, ""));
        CHECK(prHtmlTextControlSelectionStart(e.area) == expected);
    }
    e.page.send(press(PrAppKey_Left, PrAppKeyCode_ArrowLeft, ""));
    CHECK(prHtmlTextControlSelectionStart(e.area) == 7);
}

TEST_CASE("each paragraph of a textarea with dir=auto decides which way its arrows go") {
    EditedArea e("<meta charset=utf-8><textarea id=t dir=auto>abc\n\xd7\x90\xd7\x91\xd7\x92</textarea>");
    prHtmlTextControlSetSelectionRange(e.area, 5, 5, PrDomSelectionDirection_None);
    e.page.send(press(PrAppKey_Right, PrAppKeyCode_ArrowRight, ""));
    CHECK(prHtmlTextControlSelectionStart(e.area) == 4);
    prHtmlTextControlSetSelectionRange(e.area, 1, 1, PrDomSelectionDirection_None);
    e.page.send(press(PrAppKey_Right, PrAppKeyCode_ArrowRight, ""));
    CHECK(prHtmlTextControlSelectionStart(e.area) == 2);
}

TEST_CASE("a masked right-to-left input moves as it shows, and a word motion goes to its end") {
    EditedArea e("<input id=t type=password dir=rtl value=abc>");
    prHtmlTextControlSetSelectionRange(e.area, 3, 3, PrDomSelectionDirection_None);
    e.page.send(press(PrAppKey_Right, PrAppKeyCode_ArrowRight, ""));
    CHECK(prHtmlTextControlSelectionStart(e.area) == 2);
    Array<PrAppEvent> word = press(PrAppKey_Right, PrAppKeyCode_ArrowRight, "");
    for (PrAppEvent& event : word)
        event.modifiers = PrAppModifierFlag_Alt;
    e.page.send(word);
    CHECK(prHtmlTextControlSelectionStart(e.area) == 0);
}

TEST_CASE("a textarea under a transform keeps its column between lines") {
    EditedArea e("<textarea id=t style='transform: translateX(50px) rotate(10deg) scale(2)'>abc\ndef\nghi</textarea>");
    prHtmlTextControlSetSelectionRange(e.area, 1, 1, PrDomSelectionDirection_None);
    e.page.send(press(PrAppKey_Down, PrAppKeyCode_ArrowDown, ""));
    CHECK(prHtmlTextControlSelectionStart(e.area) == 5);
    e.page.send(press(PrAppKey_Down, PrAppKeyCode_ArrowDown, ""));
    CHECK(prHtmlTextControlSelectionStart(e.area) == 9);
}

TEST_CASE("the arrows follow the lines of a vertical textarea") {
    EditedArea e("<textarea id=t style='writing-mode: vertical-rl'>abc\ndef</textarea>");
    CHECK(prHtmlTextControlSelectionStart(e.area) == 7);
    e.page.send(press(PrAppKey_Up, PrAppKeyCode_ArrowUp, ""));
    CHECK(prHtmlTextControlSelectionStart(e.area) == 6);
    e.page.send(press(PrAppKey_Right, PrAppKeyCode_ArrowRight, ""));
    CHECK(prHtmlTextControlSelectionStart(e.area) == 2);
    e.page.send(press(PrAppKey_Left, PrAppKeyCode_ArrowLeft, ""));
    CHECK(prHtmlTextControlSelectionStart(e.area) == 6);
}

TEST_CASE("Backspace in a textarea takes one code point, and an emoji sequence whole") {
    EditedArea hebrew("<meta charset=utf-8><textarea id=t>\xd7\xa9\xd6\xb8</textarea>");
    hebrew.page.send(press(PrAppKey_Backspace, PrAppKeyCode_Backspace, ""));
    CHECK(valueOf(hebrew.area) == "\xd7\xa9");
    EditedArea latin("<meta charset=utf-8><textarea id=t>e\xcc\x81</textarea>");
    latin.page.send(press(PrAppKey_Backspace, PrAppKeyCode_Backspace, ""));
    CHECK(valueOf(latin.area) == "e");
    EditedArea emoji("<meta charset=utf-8><textarea id=t>\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x92\xbb</textarea>");
    emoji.page.send(press(PrAppKey_Backspace, PrAppKeyCode_Backspace, ""));
    CHECK(valueOf(emoji.area) == "");
}

TEST_CASE("keys move in a textarea by grapheme cluster, and Enter inserts a line break") {
    EditedArea e("<meta charset=utf-8><textarea id=t>ae\xcc\x81z</textarea>");
    e.page.send(press(PrAppKey_Left, PrAppKeyCode_ArrowLeft, ""));
    CHECK(prHtmlTextControlSelectionStart(e.area) == 3);
    e.page.send(press(PrAppKey_Backspace, PrAppKeyCode_Backspace, ""));
    CHECK(valueOf(e.area) == "aez");
    e.page.send(press(PrAppKey_Enter, PrAppKeyCode_Enter, ""));
    CHECK(valueOf(e.area) == "ae\nz");
    e.page.send(press(PrAppKey_Delete, PrAppKeyCode_Delete, ""));
    CHECK(valueOf(e.area) == "ae\n");
}

TEST_CASE("undo reverts a run of typing in a textarea, and setting the value empties the history") {
    EditedArea e("<textarea id=t>a</textarea>");
    e.page.send(press('B', PrAppKeyCode_KeyB, "b"));
    e.page.send(press('C', PrAppKeyCode_KeyC, "c"));
    CHECK(valueOf(e.area) == "abc");
    e.page.send(press('Z', PrAppKeyCode_KeyZ, "", PrAppModifierFlag_Super));
    CHECK(valueOf(e.area) == "a");
    e.page.send(press('Z', PrAppKeyCode_KeyZ, "", PrAppModifierFlag_Super | PrAppModifierFlag_Shift));
    CHECK(valueOf(e.area) == "abc");

    PrHtmlTextAreaElement* area = prHtmlTextAreaElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(e.area)));
    prHtmlTextAreaElementSetValue(area, "set");
    e.page.send(press('Z', PrAppKeyCode_KeyZ, "", PrAppModifierFlag_Super));
    CHECK(valueOf(e.area) == "set");
}

TEST_CASE("a composition marks its text in a textarea, and commits it once, ahead of compositionend") {
    EditedArea e("<textarea id=t>a</textarea>");
    PrAppEvent update{.kind = PrAppEventKind_CompositionUpdate, .input = {.text = "k"}};
    e.page.input(update);
    CHECK(valueOf(e.area) == "ak");
    update.input.text = "\xe3\x81\x8b";
    e.page.input(update);
    CHECK(valueOf(e.area) == "a\xe3\x81\x8b");
    PrAppEvent end{.kind = PrAppEventKind_CompositionEnd, .input = {.text = "\xe3\x81\x8b"}};
    e.page.input(end);
    PrAppEvent committed{.kind = PrAppEventKind_Text, .input = {.text = "\xe3\x81\x8b"}};
    e.page.input(committed);
    CHECK(valueOf(e.area) == "a\xe3\x81\x8b");
    CHECK(e.heard.events == Array<String>({
        "compositionstart",
        "compositionupdate",
        "beforeinput insertCompositionText [k] composing",
        "input insertCompositionText [k] composing",
        "compositionupdate",
        "beforeinput insertCompositionText [\xe3\x81\x8b] composing",
        "input insertCompositionText [\xe3\x81\x8b] composing",
        "beforeinput insertCompositionText [] composing",
        "input insertCompositionText [] composing",
        "beforeinput insertText [\xe3\x81\x8b]",
        "input insertText [\xe3\x81\x8b]",
        "compositionend",
    }));
    // Only the commit is a step of the history.
    e.page.send(press('Z', PrAppKeyCode_KeyZ, "", PrAppModifierFlag_Super));
    CHECK(valueOf(e.area) == "a");
}

TEST_CASE("a drag in a textarea extends its selection from the press") {
    EditedArea e("<style>body { margin: 0 }</style><textarea id=t cols=40>abcdefghij</textarea>");
    e.page.frame();
    clickAt(e.page, PrVec2{6, 8});
    uint32_t start = prHtmlTextControlSelectionStart(e.area);
    PrAppEvent event{.kind = PrAppEventKind_PointerDown, .pointer = {.position = PrVec2{6, 8}}};
    e.page.input(event);
    event.kind = PrAppEventKind_PointerMove;
    event.pointer.position = PrVec2{60, 8};
    e.page.input(event);
    e.page.frame();
    CHECK(prHtmlTextControlSelectionStart(e.area) == start);
    CHECK(prHtmlTextControlSelectionEnd(e.area) > start);
}

TEST_CASE("a text control's multi-click selects a word, a line, and the text") {
    EditedArea e("<style>body { margin: 0 }</style><textarea id=t cols=40>alpha beta\ngamma</textarea>");
    e.page.frame();
    const uint32_t kClickCounts[] = {2u, 3u, 4u};
    for (uint32_t clicks : kClickCounts) {
        CAPTURE(clicks);
        PrAppEvent event{.kind = PrAppEventKind_PointerDown, .pointer = {.position = PrVec2{10, 8}, .clicks = 1}};
        e.page.input(event);
        event.kind = PrAppEventKind_PointerUp;
        e.page.input(event);
        event.kind = PrAppEventKind_PointerDown;
        event.pointer.clicks = clicks;
        e.page.input(event);
        event.kind = PrAppEventKind_PointerUp;
        e.page.input(event);
        CHECK(prHtmlTextControlSelectionStart(e.area) == 0);
        CHECK(prHtmlTextControlSelectionEnd(e.area) == (clicks == 2 ? 5 : clicks == 3 ? 10 : 16));
    }
}

TEST_CASE("the keys of a text control move by line and by word, and delete by word") {
    EditedArea e("<style>body { margin: 0 }</style><textarea id=t cols=40 rows=3>one two\nthree</textarea>");
    e.page.frame();
    auto key = [&](PrAppKey k, PrAppModifierFlags modifiers = 0) {
        PrAppEvent event{.kind = PrAppEventKind_KeyDown, .modifiers = modifiers, .keyboard = {.key = k}};
        e.page.input(event);
        event.kind = PrAppEventKind_KeyUp;
        e.page.input(event);
    };
    prHtmlTextControlSetSelectionRange(e.area, 0, 0, PrDomSelectionDirection_None);
    key(PrAppKey_Down);
    CHECK(prHtmlTextControlSelectionStart(e.area) == 8);
    key(PrAppKey_Up);
    CHECK(prHtmlTextControlSelectionStart(e.area) == 0);
    key(PrAppKey_Right, PrAppModifierFlag_Alt);
    CHECK(prHtmlTextControlSelectionStart(e.area) == 3);
    key(PrAppKey_Right, PrAppModifierFlag_Alt | PrAppModifierFlag_Shift);
    CHECK(prHtmlTextControlSelectionStart(e.area) == 3);
    CHECK(prHtmlTextControlSelectionEnd(e.area) == 7);
    key(PrAppKey_End, PrAppModifierFlag_Control);
    CHECK(prHtmlTextControlSelectionStart(e.area) == 13);
    key(PrAppKey_Backspace, PrAppModifierFlag_Alt);
    CHECK(valueOf(e.area) == "one two\n");
}

TEST_CASE("a page renders until a selection that a press made is shown, with no caret to blink") {
    EditedArea e("<style>body { margin: 0 }</style><textarea id=t cols=40>alpha beta</textarea>");
    e.page.frame();
    const uint32_t kClickCounts[] = {1u, 2u};
    for (uint32_t clicks : kClickCounts) {
        PrAppEvent event{.kind = PrAppEventKind_PointerDown, .pointer = {.position = PrVec2{10, 8}, .clicks = clicks}};
        e.page.input(event);
        event.kind = PrAppEventKind_PointerUp;
        e.page.input(event);
    }
    CHECK(prHtmlTextControlSelectionEnd(e.area) > prHtmlTextControlSelectionStart(e.area));
    // The press is a change, which the next rendering update shows, and then nothing is left to show.
    CHECK(prHtmlPageRendersNext(e.page.page));
    CHECK(e.page.frame());
    CHECK_FALSE(prHtmlPageRendersNext(e.page.page));
    CHECK(prClockTimeIsNone(prHtmlViewOutput(e.page.view).frameTime));
}

TEST_CASE("typing keeps the caret in view") {
    EditedArea e("<style>body { margin: 0 }</style><input id=t style='width: 40px'>");
    e.page.frame();
    e.page.frame();
    CHECK(prCssElementScrollLeft(e.area) == 0);
    for (char c : String("a long value that overflows the field")) {
        char text[2] = {c, 0};
        e.page.send(press(PrAppKey(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c), PrAppKeyCode_KeyA, text));
        e.page.frame();
    }
    CHECK(prCssElementScrollLeft(e.area) > 0);
    // The caret stands at the end, within the rounding of the integer widths.
    CHECK(prCssElementScrollLeft(e.area) >= prCssElementScrollWidth(e.area) - prCssElementClientWidth(e.area) - 1);
}

TEST_CASE("a textarea scrolls to a caret that typing moves past its last line") {
    EditedArea e("<style>body { margin: 0 }</style><textarea id=t rows=2></textarea>");
    e.page.frame();
    e.page.frame();
    for (uint32_t i = 0; i < 8; ++i) {
        e.page.send(press(PrAppKey_Enter, PrAppKeyCode_Enter, ""));
        e.page.frame();
    }
    CHECK(prCssElementScrollTop(e.area) > 0);
}

TEST_CASE("a host that paints the document itself shows a selection at once, with no update and no pointer move") {
    EditedArea e("<style>body { margin: 0 }</style><textarea id=t cols=40>alpha beta</textarea>");
    e.page.frame();
    e.page.frame();
    PrCssPresentation* presentation = prHtmlPagePresentation(e.page.page);
    PrLayoutNode text = prCssPresentationFieldText(presentation, e.area);
    PrLayoutTree* tree = prCssPresentationTree(presentation);
    REQUIRE(text != kPrLayoutNodeNone);
    const uint32_t kClickCounts[] = {1u, 2u};
    for (uint32_t clicks : kClickCounts) {
        PrAppEvent event{.kind = PrAppEventKind_PointerDown, .pointer = {.position = PrVec2{10, 8}, .clicks = clicks}};
        e.page.input(event);
        event.kind = PrAppEventKind_PointerUp;
        e.page.input(event);
    }
    REQUIRE(prHtmlTextControlSelectionEnd(e.area) == 5);
    CHECK(prLayoutNodeHighlights(tree, text, nullptr, 0) == 0);
    PrDrawList* list = prDrawListCreate();
    prHtmlViewFlush(e.page.view);
    prLayoutCompositorPlay(e.page.compositor, 0, prAffine2Identity(), list);
    prDrawListRelease(list);
    CHECK(prLayoutNodeHighlights(tree, text, nullptr, 0) == 1);
    CHECK_FALSE(prHtmlPageRendersNext(e.page.page));
}

TEST_CASE("a caret asks for a frame when it next blinks, and comes into view as it moves") {
    EditedArea e("<style>body { margin: 0 }</style><input id=t style='width: 40px' value='a long value that overflows'>");
    // The caret blinks by the time of the frames that the host posts.
    prHtmlViewSetTime(e.page.view, e.page.clock.at(e.page.now));
    e.page.frame();
    CHECK(!prClockTimeIsNone(prHtmlViewOutput(e.page.view).frameTime));
    PrAppEvent event{.kind = PrAppEventKind_KeyDown, .keyboard = {.key = PrAppKey_End}};
    e.page.input(event);
    // The rendering update that shows the caret's move brings it into view.
    e.page.frame();
    CHECK(prCssElementScrollLeft(e.area) > 0);
    prHtmlTextControlSelect(e.area);
    e.page.frame();
    CHECK_FALSE(prHtmlPageRendersNext(e.page.page));
    CHECK(prClockTimeIsNone(prHtmlViewOutput(e.page.view).frameTime));
}

TEST_CASE("an empty control shows its placeholder, until it has a value") {
    EditedArea e("<textarea id=t placeholder='Say something'></textarea>");
    e.page.frame();
    PrCssPresentation* presentation = prHtmlPagePresentation(e.page.page);
    PrLayoutNode text = prCssPresentationFieldText(presentation, e.area);
    REQUIRE(text != kPrLayoutNodeNone);
    CHECK(prLayoutNodeText(prCssPresentationTree(presentation), text) == "Say something");
    e.page.send(press('H', PrAppKeyCode_KeyH, "h"));
    e.page.frame();
    text = prCssPresentationFieldText(presentation, e.area);
    CHECK(prLayoutNodeText(prCssPresentationTree(presentation), text) == "h");
}

TEST_CASE("a password field shows a mark for each code point, unless input-security is none") {
    EditedArea e("<meta charset=utf-8><input id=t type=password value='h\xc3\xa9y'>");
    e.page.frame();
    PrCssPresentation* presentation = prHtmlPagePresentation(e.page.page);
    PrLayoutNode text = prCssPresentationFieldText(presentation, e.area);
    REQUIRE(text != kPrLayoutNodeNone);
    CHECK(prLayoutNodeText(prCssPresentationTree(presentation), text) == "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2");
    CHECK(prCssPresentationFieldMasked(presentation, e.area));
    CHECK(prHtmlViewOutput(e.page.view).hasTextInput);
    EditedArea plain("<style>input { input-security: none }</style><input id=t type=password value=hey>");
    plain.page.frame();
    presentation = prHtmlPagePresentation(plain.page.page);
    text = prCssPresentationFieldText(presentation, plain.area);
    CHECK(prLayoutNodeText(prCssPresentationTree(presentation), text) == "hey");
}

TEST_CASE("::selection colors what a text control has selected") {
    EditedArea e("<style>textarea::selection { color: rgb(255, 0, 0); background-color: rgb(0, 0, 255) }</style>"
        "<textarea id=t>abc</textarea>");
    e.page.frame();
    PrColor16 color{};
    PrColor16 background{};
    prCssPresentationSelectionColors(prHtmlPagePresentation(e.page.page), e.area, &color, &background);
    PrColor red = prColorFromColor16(color);
    PrColor blue = prColorFromColor16(background);
    CHECK(red.r == doctest::Approx(1));
    CHECK(red.b == doctest::Approx(0));
    CHECK(blue.b == doctest::Approx(1));
    CHECK(blue.r == doctest::Approx(0));
}

TEST_CASE("::selection inherits through the highlights of the ancestors, with paired defaults") {
    // The colors of a selection, as 0xRRGGBB, or 0xff000000 for transparent.
    struct Colors {
        uint32_t color;
        uint32_t background;
        bool operator==(const Colors&) const = default;
    };
    auto colorsOf = [](Viewed& page, const char* id) {
        PrColor16 color{};
        PrColor16 background{};
        prCssPresentationSelectionColors(prHtmlPagePresentation(page.page), page.byId(id), &color, &background);
        auto rgb = [](PrColor16 c) {
            PrColor f = prColorFromColor16(c);
            auto channel = [](float v) { return uint32_t(v * 255 + 0.5f); };
            return f.a == 0 ? 0xff000000u : channel(f.r) << 16 | channel(f.g) << 8 | channel(f.b);
        };
        return Colors{rgb(color), rgb(background)};
    };
    SUBCASE("without a rule, the paired defaults: HighlightText on Highlight") {
        Viewed page("<p id=p>text</p>");
        page.settle();
        CHECK(colorsOf(page, "p") == Colors{0x000000, 0xb3d7ff});
    }
    SUBCASE("every property inherits from the parent's highlight, whether it inherits or not") {
        Viewed page("<style>div::selection { color: rgb(255, 0, 0); background-color: rgb(0, 0, 255) }"
            " em::selection { color: rgb(0, 255, 0) }</style><div><p><em id=em>text</em></p></div>");
        page.settle();
        CHECK(colorsOf(page, "em") == Colors{0x00ff00, 0x0000ff});
    }
    SUBCASE("an author's color drops the default background, and the root's color is currentcolor") {
        Viewed page("<style>p { color: rgb(0, 128, 0) } :root::selection { color: currentcolor }"
            " em::selection { background-color: rgb(0, 0, 255) }</style><p id=p>a <em id=em>b</em></p>");
        page.settle();
        CHECK(colorsOf(page, "p") == Colors{0x008000, 0xff000000});
        CHECK(colorsOf(page, "em") == Colors{0x008000, 0x0000ff});
    }
    SUBCASE("custom properties come from the originating element") {
        Viewed page("<style>p { --c: rgb(0, 0, 255) } p::selection { --c: red; background-color: var(--c) }"
            " em { --c: rgb(0, 255, 0) } em::selection { background-color: var(--c) }</style>"
            "<p id=p>a <em id=em>b</em></p>");
        page.settle();
        CHECK(colorsOf(page, "p").background == 0xff0000);
        CHECK(colorsOf(page, "em").background == 0x00ff00);
    }
}

TEST_CASE("cut, copy and paste use the clipboard, and fire events that can take them over") {
    // An application whose clipboard is a string, and whose reads wait until the test answers them.
    static String clipboard;
    static PrAppDataTextFn pending;
    static void* pendingContext;
    static PrApp app;
    app = PrApp{};
    app.dataReadFn = [](PrApp*, const PrAppDataRead* read) {
        pending = reinterpret_cast<PrAppDataTextFn>(read->done);
        pendingContext = read->context;
    };
    app.cancelFn = [](PrApp*, void* PR_NULLABLE context) {
        if (pendingContext == context)
            pending = nullptr;
    };
    app.dataWriteFn = [](PrApp*, PrAppDataSource, const PrAppDataContent* content) -> PrStatus {
        clipboard = String(content->text);
        return PrStatus_Ok;
    };
    PrAppWindow window{};
    window.appFn = [](const PrAppWindow*) -> PrApp* { return &app; };
    window.requestFrameFn = [](PrAppWindow*) {};
    auto answer = [](PrStringView text) {
        REQUIRE(pending != nullptr);
        PrAppDataTextFn done = pending;
        pending = nullptr;
        done(pendingContext, PrStatus_Ok, text);
    };
    EditedArea e("<textarea id=t>one two</textarea>");
    // The application's clock is the page's, as it is when its events reach the page.
    app.clock = &e.page.clock;
    auto runTasks = [&] { e.page.fetcher.settle(prHtmlPageAgent(e.page.page)); };
    prHtmlViewSetWindow(e.page.view, &window);
    e.page.frame();
    auto command = [&](PrAppKey key) {
        PrAppEvent event{.kind = PrAppEventKind_KeyDown, .modifiers = PrAppModifierFlag_Super, .keyboard = {.key = key}};
        e.page.input(event);
        event.kind = PrAppEventKind_KeyUp;
        e.page.input(event);
    };
    prHtmlTextControlSetSelectionRange(e.area, 0, 3, PrDomSelectionDirection_None);
    command('C');
    CHECK(clipboard == "one");
    CHECK(valueOf(e.area) == "one two");
    command('X');
    CHECK(clipboard == "one");
    CHECK(valueOf(e.area) == " two");
    prHtmlTextControlSetSelectionRange(e.area, 0, 0, PrDomSelectionDirection_None);
    command('V');
    CHECK(valueOf(e.area) == " two");
    // The answer reaches the document through the agent.
    answer("pasted");
    runTasks();
    CHECK(valueOf(e.area) == "pasted two");
    // A paste that the user chose from a menu inserts at the caret.
    PrAppEvent chosen{.kind = PrAppEventKind_Paste, .input = {.text = "!"}};
    e.page.input(chosen);
    CHECK(valueOf(e.area) == "pasted! two");

    // A listener takes over a copy by canceling it and setting the event's data, and refuses a paste by canceling it.
    PrDomEventListener takeOver{
        [](void*, PrDomEvent* event) {
            if (PrDomClipboardEvent* fired = prDomClipboardEventQuery(event))
                prDomDataTransferSetText(prDomClipboardEventClipboardData(fired), "theirs");
            prDomEventPreventDefault(event);
        },
        nullptr,
        0,
        nullptr,
        nullptr,
    };
    PrDomEventTarget* target = prDomNodeAsEventTarget(prDomElementAsNode(e.area));
    prDomEventTargetAddEventListener(target, "copy", &takeOver, nullptr);
    prDomEventTargetAddEventListener(target, "cut", &takeOver, nullptr);
    prDomEventTargetAddEventListener(target, "paste", &takeOver, nullptr);
    prHtmlTextControlSetSelectionRange(e.area, 0, 6, PrDomSelectionDirection_None);
    command('C');
    CHECK(clipboard == "theirs");
    command('X');
    CHECK(valueOf(e.area) == "pasted! two");
    command('V');
    answer("refused");
    runTasks();
    CHECK(valueOf(e.area) == "pasted! two");
    // The view cancels a read that is pending when it leaves the window.
    command('V');
    REQUIRE(pending != nullptr);
    prHtmlViewSetWindow(e.page.view, nullptr);
    CHECK(pending == nullptr);
}

TEST_CASE("a read-only textarea takes no text") {
    EditedArea e("<textarea id=t readonly>ab</textarea>");
    e.page.send(press('C', PrAppKeyCode_KeyC, "c"));
    CHECK(valueOf(e.area) == "ab");
}

TEST_CASE("a textarea shows its value, not its children, and the view reports where its caret stands") {
    EditedArea e("<style>body { margin: 0 }</style><textarea id=t rows=3>ab</textarea>");
    PrHtmlTextAreaElement* area = prHtmlTextAreaElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(e.area)));
    e.page.frame();
    prHtmlTextAreaElementSetValue(area, "changed");
    e.page.frame();
    PrCssPresentation* presentation = prHtmlPagePresentation(e.page.page);
    PrLayoutNode text = prCssPresentationFieldText(presentation, e.area);
    REQUIRE(text != kPrLayoutNodeNone);
    CHECK(prLayoutNodeText(prCssPresentationTree(presentation), text) == "changed");
    e.page.frame();
    PrRect rect{};
    PrAppOutput output = prHtmlViewOutput(e.page.view);
    CHECK(output.hasTextInput);
    rect = output.textInput;
    CHECK(rect.left > 0);
}

TEST_CASE("a view that showed a focused text control's caret goes on to show the document that replaces it") {
    // The navigation discards the presentation that showed the caret and marked the control as edited.
    EditedArea e("<textarea id=t>ab</textarea>");
    e.page.frame();
    REQUIRE(prHtmlViewOutput(e.page.view).hasTextInput);
    REQUIRE(prHtmlPageLoad(e.page.page, "<textarea id=t>cd</textarea>", "about:blank", nullptr) == PrStatus_Ok);
    e.page.frame();
    e.page.frame();
    CHECK(!prHtmlViewOutput(e.page.view).hasTextInput);
    prHtmlFocus(e.page.byId("t"), nullptr);
    e.page.frame();
    e.page.frame();
    CHECK(prHtmlViewOutput(e.page.view).hasTextInput);
}

TEST_CASE("without a focused element, keys go to the body") {
    Viewed page("<body id=body>");
    HeardKeys heard;
    PrDomEventListener listener = keyRecorder(&heard);
    listenForKeys(page.byId("body"), &listener);
    page.send(press(PrAppKey_Escape, PrAppKeyCode_Escape, ""));
    CHECK(heard.events == Array<String>({"keydown Escape 27", "keyup Escape 27"}));
}

TEST_CASE("Enter activates a focused button or link as it goes down, and Space as it is released") {
    Viewed page("<button id=b></button>");
    HeardKeys heard;
    PrDomEventListener listener = keyRecorder(&heard);
    listenForKeys(page.byId("b"), &listener);
    prHtmlFocus(page.byId("b"), nullptr);
    page.send(press(PrAppKey_Enter, PrAppKeyCode_Enter, ""));
    CHECK(heard.events == Array<String>({"keydown Enter 13", "keypress Enter 13", "click", "keyup Enter 13"}));

    heard.events.clear();
    Array<PrAppEvent> space = press(' ', PrAppKeyCode_Space, " ");
    page.send(space.span().slice(0, 2));
    CHECK(page.matches("b", ":active"));
    page.send(space.span().from(2));
    CHECK_FALSE(page.matches("b", ":active"));
    CHECK(heard.events == Array<String>({"keydown   32", "keypress   32", "keyup   32", "click"}));

    // A canceled keydown activates nothing.
    heard.events.clear();
    heard.cancelKeydown = true;
    page.send(press(PrAppKey_Enter, PrAppKeyCode_Enter, ""));
    page.send(press(' ', PrAppKeyCode_Space, " "));
    CHECK(heard.events == Array<String>({"keydown Enter 13", "keyup Enter 13", "keydown   32", "keyup   32"}));
}

TEST_CASE("Enter in a field commits its text and submits its form through the default button") {
    Array<String> heard;
    PrDomEventListener listener{
        [](void* context, PrDomEvent* event) {
            static_cast<Array<String>*>(context)->push(String(prDomEventType(event)));
            if (prDomEventType(event) == "submit")
                prDomEventPreventDefault(event);
        },
        &heard,
        0,
        nullptr,
        nullptr,
    };
    Array<PrAppEvent> enter = press(PrAppKey_Enter, PrAppKeyCode_Enter, "");
    SUBCASE("the default button is clicked, wherever it is in the form") {
        Viewed page("<form id=f><input id=a><input id=b><button type=button></button><input type=submit></form>");
        listenForSubmission(page, "f", &listener);
        prHtmlFocus(page.byId("a"), nullptr);
        page.send(press('x', PrAppKeyCode_KeyX, "x"));
        page.send(enter);
        CHECK(heard == Array<String>({"input", "change", "click", "submit"}));
        // The text is committed, so another Enter commits nothing.
        heard.clear();
        page.send(enter);
        CHECK(heard == Array<String>({"click", "submit"}));
    }
    SUBCASE("a form whose default button is disabled is not submitted") {
        Viewed page("<form id=f><input id=a><button disabled></button><button></button></form>");
        listenForSubmission(page, "f", &listener);
        prHtmlFocus(page.byId("a"), nullptr);
        page.send(enter);
        CHECK(heard.count() == 0);
    }
    SUBCASE("a form with no button is submitted from its only field") {
        Viewed page("<form id=f><input id=a><input type=checkbox></form>");
        listenForSubmission(page, "f", &listener);
        prHtmlFocus(page.byId("a"), nullptr);
        page.send(enter);
        CHECK(heard == Array<String>({"submit"}));
    }
    SUBCASE("a form with no button and two fields is not submitted") {
        Viewed page("<form id=f><input id=a><input type=password></form>");
        listenForSubmission(page, "f", &listener);
        prHtmlFocus(page.byId("a"), nullptr);
        page.send(enter);
        CHECK(heard.count() == 0);
    }
}

TEST_CASE("A field that the user edited fires change as it loses focus, and one that script wrote does not") {
    Viewed page("<div id=d><input id=a><input id=b></div>");
    Array<String> heard;
    PrDomEventListener listener{
        [](void* context, PrDomEvent* event) {
            static_cast<Array<String>*>(context)->push(String(prDomEventType(event)));
        },
        &heard,
        0,
        nullptr,
        nullptr,
    };
    listenForSubmission(page, "d", &listener);
    prHtmlFocus(page.byId("a"), nullptr);
    page.send(press('x', PrAppKeyCode_KeyX, "x"));
    prHtmlFocus(page.byId("b"), nullptr);
    CHECK(heard == Array<String>({"input", "change"}));

    heard.clear();
    prHtmlFocus(page.byId("a"), nullptr);
    prHtmlFocus(page.byId("b"), nullptr);
    CHECK(heard.count() == 0);
}

TEST_CASE("Text that comes with no key types into the focused field and fires no keypress") {
    Viewed page("<textarea id=a></textarea>");
    HeardKeys heard;
    PrDomEventListener listener = keyRecorder(&heard);
    listenForKeys(page.byId("a"), &listener);
    prHtmlFocus(page.byId("a"), nullptr);
    PrAppEvent text{.kind = PrAppEventKind_Text, .input = {.text = "hi"}};
    page.input(text);
    CHECK(valueOf(page.byId("a")) == "hi");
    CHECK(heard.events.count() == 0);
}

TEST_CASE("Enter and Space open and close a focused details element's summary, as they activate a button") {
    Viewed page("<details id=d><summary id=s>More</summary>Body</details>");
    prHtmlFocus(page.byId("s"), nullptr);
    page.send(press(PrAppKey_Enter, PrAppKeyCode_Enter, ""));
    CHECK(prDomElementHasAttribute(page.byId("d"), "open"));
    page.send(press(' ', PrAppKeyCode_Space, " "));
    CHECK_FALSE(prDomElementHasAttribute(page.byId("d"), "open"));
}

TEST_CASE("Tab past the last area leaves the document with the focus at the viewport, and the next Tab starts again") {
    Viewed page("<button id=a></button><button id=b tabindex=-1></button><button id=c></button>");
    page.frame();
    PrDomNode* document = prDomDocumentAsNode(page.document());
    PrAppEvent tab{.kind = PrAppEventKind_KeyDown, .keyboard = {.key = PrAppKey_Tab, .code = PrAppKeyCode_Tab}};
    CHECK(page.input(tab) == PrHtmlViewEventResult_Handled);
    CHECK(prHtmlActiveElement(document) == page.byId("a"));
    CHECK(page.matches("a", ":focus-visible"));
    CHECK(page.input(tab) == PrHtmlViewEventResult_Handled);
    CHECK(prHtmlActiveElement(document) == page.byId("c"));
    CHECK(page.input(tab) == PrHtmlViewEventResult_FocusLeft);
    CHECK(prHtmlActiveElement(document) == prDomDocumentBody(page.document()));
    CHECK(page.input(tab) == PrHtmlViewEventResult_Handled);
    CHECK(prHtmlActiveElement(document) == page.byId("a"));

    // Shift+Tab goes back, and past the first area leaves the document the other way.
    tab.modifiers = PrAppModifierFlag_Shift;
    CHECK(page.input(tab) == PrHtmlViewEventResult_FocusLeft);
    CHECK(page.input(tab) == PrHtmlViewEventResult_Handled);
    CHECK(prHtmlActiveElement(document) == page.byId("c"));
}

TEST_CASE("a dialog that shows focuses its autofocus delegate, or its first sequentially focusable area, or itself") {
    Viewed page("<button id=outer></button><dialog id=outer-dialog><dialog id=d tabindex=0><button disabled></button>"
        "<dialog><button autofocus></button></dialog><button id=minus tabindex=-1></button><button id=first></button>"
        "<div><span><button id=auto autofocus></button></span></div><button id=last></button></dialog></dialog>");
    page.frame();
    PrDomNode* document = prDomDocumentAsNode(page.document());
    auto dialog = [&](const char* id) { return prHtmlDialogElementQuery(prDomElementAsEventTarget(page.byId(id))); };
    prHtmlFocus(page.byId("outer"), nullptr);
    CHECK(prHtmlActiveElement(document) == page.byId("outer"));
    // A dialog with nothing within it that can take the focus takes it itself.
    REQUIRE(prHtmlDialogElementShowModal(dialog("outer-dialog")) == PrStatus_Ok);
    CHECK(prHtmlActiveElement(document) == page.byId("outer-dialog"));
    // The autofocus delegate goes first, past the areas before it and the one in a closed dialog.
    REQUIRE(prHtmlDialogElementShowModal(dialog("d")) == PrStatus_Ok);
    CHECK(prHtmlActiveElement(document) == page.byId("auto"));
    // Closing a modal dialog gives the focus back to where it was before the dialog showed.
    prHtmlDialogElementClose(dialog("d"), PrStringView{});
    CHECK(prHtmlActiveElement(document) == page.byId("outer-dialog"));
    // Without one, the first sequentially focusable area takes it, which an area of negative tabindex is not.
    prDomNodeRemove(prDomElementAsNode(page.byId("auto")));
    REQUIRE(prHtmlDialogElementShowModal(dialog("d")) == PrStatus_Ok);
    CHECK(prHtmlActiveElement(document) == page.byId("first"));
    prHtmlDialogElementClose(dialog("d"), PrStringView{});
    prHtmlDialogElementClose(dialog("outer-dialog"), PrStringView{});
    CHECK(prHtmlActiveElement(document) == page.byId("outer"));
}

TEST_CASE("Tab passes over a dialog without a tabindex unless it is an editing host") {
    Viewed page("<button id=a></button><dialog id=d open><button id=b></button></dialog>"
        "<dialog id=e tabindex=0 open></dialog><dialog id=f contenteditable open></dialog>");
    page.frame();
    PrDomNode* document = prDomDocumentAsNode(page.document());
    PrAppEvent tab{.kind = PrAppEventKind_KeyDown, .keyboard = {.key = PrAppKey_Tab, .code = PrAppKeyCode_Tab}};
    CHECK(page.input(tab) == PrHtmlViewEventResult_Handled);
    CHECK(prHtmlActiveElement(document) == page.byId("a"));
    CHECK(page.input(tab) == PrHtmlViewEventResult_Handled);
    CHECK(prHtmlActiveElement(document) == page.byId("b"));
    CHECK(page.input(tab) == PrHtmlViewEventResult_Handled);
    CHECK(prHtmlActiveElement(document) == page.byId("e"));
    CHECK(page.input(tab) == PrHtmlViewEventResult_Handled);
    CHECK(prHtmlActiveElement(document) == page.byId("f"));
}

TEST_CASE("a dialog gives the focus back as it closes, to an element that moved, and to none that was freed") {
    Viewed page("<input id=i><dialog id=d><button id=b></button></dialog><div id=other></div>");
    page.frame();
    PrDomNode* document = prDomDocumentAsNode(page.document());
    PrHtmlDialogElement* d = prHtmlDialogElementQuery(prDomElementAsEventTarget(page.byId("d")));
    PrDomElement* input = page.byId("i");
    prHtmlFocus(input, nullptr);
    // A dialog that is not modal gives the focus back only if it holds the focus.
    REQUIRE(prHtmlDialogElementShow(d) == PrStatus_Ok);
    CHECK(prHtmlActiveElement(document) == page.byId("b"));
    prDomNodeAppendChild(prDomElementAsNode(page.byId("other")), prDomElementAsNode(input));
    prHtmlDialogElementClose(d, PrStringView{});
    CHECK(prHtmlActiveElement(document) == input);
    REQUIRE(prHtmlDialogElementShow(d) == PrStatus_Ok);
    prHtmlFocus(input, nullptr);
    prHtmlDialogElementClose(d, PrStringView{});
    CHECK(prHtmlActiveElement(document) == input);
    // An element that was freed while the dialog showed is forgotten, and the focus fixup of the next rendering update
    // moves the focus from the closed dialog.
    REQUIRE(prHtmlDialogElementShowModal(d) == PrStatus_Ok);
    prDomNodeRemove(prDomElementAsNode(input));
    prHtmlDialogElementClose(d, PrStringView{});
    page.frame();
    CHECK(prHtmlActiveElement(document) == prDomDocumentBody(page.document()));
}

TEST_CASE("the focus moves to the viewport when a blur listener takes both elements out of the document") {
    Viewed page("<input id=a><input id=b><div id=c></div>");
    page.frame();
    struct Taker {
        Viewed* page;
        static void run(void* context, PrDomEvent*) {
            Viewed& page = *static_cast<Taker*>(context)->page;
            // The focusing steps bring the rendering up to date, which releases the presentation's hold on the elements
            // that left.
            prDomNodeRemove(prDomElementAsNode(page.byId("a")));
            prDomNodeRemove(prDomElementAsNode(page.byId("b")));
            prHtmlFocus(page.byId("c"), nullptr);
        }
    } taker{&page};
    PrDomNode* document = prDomDocumentAsNode(page.document());
    prHtmlFocus(page.byId("a"), nullptr);
    PrDomEventListener listener{Taker::run, &taker, 1, nullptr, nullptr};
    prDomEventTargetAddEventListener(prDomElementAsEventTarget(page.byId("a")), "blur", &listener, nullptr);
    prHtmlFocus(page.byId("b"), nullptr);
    CHECK(prDomNodeGetElementById(prDomDocumentAsNode(page.document()), "a") == nullptr);
    CHECK(prDomNodeGetElementById(prDomDocumentAsNode(page.document()), "b") == nullptr);
    CHECK(prHtmlActiveElement(document) == prDomDocumentBody(page.document()));
}

TEST_CASE("an inert dialog takes no focus as it shows, and a modal one leaves the focus at the viewport") {
    Viewed page("<input id=i><dialog id=d inert><input autofocus></dialog>");
    page.frame();
    PrDomNode* document = prDomDocumentAsNode(page.document());
    PrHtmlDialogElement* d = prHtmlDialogElementQuery(prDomElementAsEventTarget(page.byId("d")));
    prHtmlFocus(page.byId("i"), nullptr);
    REQUIRE(prHtmlDialogElementShow(d) == PrStatus_Ok);
    CHECK(prHtmlActiveElement(document) == page.byId("i"));
    prHtmlDialogElementClose(d, PrStringView{});
    REQUIRE(prHtmlDialogElementShowModal(d) == PrStatus_Ok);
    CHECK(prHtmlActiveElement(document) == prDomDocumentBody(page.document()));
}

TEST_CASE("a press focuses the nearest focusable ancestor, or the viewport, and shows focus only for typing") {
    Viewed page("<style>body { margin: 0 } div, input { display: block; height: 20px }</style>"
        "<div id=box tabindex=0><span id=inner>text</span></div><input id=field><div id=plain></div>");
    page.frame();
    PrDomNode* document = prDomDocumentAsNode(page.document());
    PrAppEvent down{.kind = PrAppEventKind_PointerDown, .pointer = {.position = PrVec2{5, 10}}};
    PrAppEvent up = down;
    up.kind = PrAppEventKind_PointerUp;
    const PrAppEvent clickBox[] = {down, up};
    page.send(clickBox);
    CHECK(prHtmlActiveElement(document) == page.byId("box"));
    CHECK_FALSE(page.matches("box", ":focus-visible"));

    // A key shows the focus that a press moved, and a modifier key alone does not.
    PrAppEvent shift{
        .kind = PrAppEventKind_KeyDown,
        .keyboard = {.key = PrAppKey_Shift, .code = PrAppKeyCode_ShiftLeft},
    };
    page.input(shift);
    CHECK_FALSE(page.matches("box", ":focus-visible"));
    page.send(press(PrAppKey_Escape, PrAppKeyCode_Escape, ""));
    CHECK(page.matches("box", ":focus-visible"));

    down.pointer.position = up.pointer.position = PrVec2{5, 30};
    const PrAppEvent clickField[] = {down, up};
    page.send(clickField);
    CHECK(prHtmlActiveElement(document) == page.byId("field"));
    CHECK(page.matches("field", ":focus-visible"));

    down.pointer.position = up.pointer.position = PrVec2{5, 50};
    const PrAppEvent clickBody[] = {down, up};
    page.send(clickBody);
    CHECK(prHtmlActiveElement(document) == prDomDocumentBody(page.document()));
}

TEST_CASE("the first autofocus candidate that is focusable takes the focus at the next rendering update, and shows it") {
    Viewed page("<input id=hidden autofocus hidden><input id=first autofocus><input id=second autofocus>");
    PrDomNode* document = prDomDocumentAsNode(page.document());
    // The rendering update runs at the next rendering opportunity, on the agent's clock.
    while (prHtmlActiveElement(document) == prDomDocumentBody(page.document()) && page.runNextTask()) {
    }
    CHECK(prHtmlActiveElement(document) == page.byId("first"));
    CHECK(page.matches("first", ":focus-visible"));
}

TEST_CASE("an autofocus candidate that becomes focusable before the rendering update is focused") {
    Viewed page("<textarea id=t autofocus disabled></textarea><select id=s autofocus></select>");
    prDomElementRemoveAttribute(page.byId("t"), "disabled");
    PrDomNode* document = prDomDocumentAsNode(page.document());
    while (prHtmlActiveElement(document) == prDomDocumentBody(page.document()) && page.runNextTask()) {
    }
    CHECK(prHtmlActiveElement(document) == page.byId("t"));
}

TEST_CASE("a text field is sized in characters by its size attribute, one line tall, and an author's width wins") {
    Viewed page("<style>input { border: 0; padding: 0; line-height: 20px }</style>"
        "<input id=plain><input id=five size=5><input id=one size=1><input id=wide style='width: 300px'>"
        "<input id=box type=checkbox><input id=sized size=5 style='field-sizing: content'>");
    auto rect = [&](const char* id) { return prCssElementGetBoundingClientRect(page.byId(id)); };
    double average = (rect("plain").width - rect("one").width) / 19;
    CHECK(average > 0);
    CHECK(rect("five").width == doctest::Approx(rect("one").width + 4 * average).epsilon(0.01));
    CHECK(rect("plain").height == doctest::Approx(20));
    CHECK(rect("wide").width == doctest::Approx(300));
    CHECK(rect("box").width != doctest::Approx(rect("plain").width));
    // A field sized by its content is not sized by its characters.
    CHECK(rect("sized").width < rect("one").width);

    // A change of the size attribute sizes the field again.
    prDomElementSetAttribute(page.byId("five"), "size", "1");
    CHECK(rect("five").width == doctest::Approx(rect("one").width));
}

TEST_CASE("an input that is a button is sized by its label, as a button of the same text is") {
    Viewed page("<input id=go type=button value=Go><button id=same>Go</button><input id=submit type=submit>"
        "<button id=named>Submit</button><input id=reset type=reset><input id=empty type=button>"
        "<input id=cut type=button value='a long label' style='width: 30px'>");
    auto rect = [&](const char* id) { return prCssElementGetBoundingClientRect(page.byId(id)); };
    CHECK(rect("go").width == doctest::Approx(rect("same").width));
    CHECK(rect("go").height == doctest::Approx(rect("same").height));
    CHECK(rect("submit").width == doctest::Approx(rect("named").width));
    CHECK(rect("reset").width < rect("submit").width);
    CHECK(rect("cut").width == doctest::Approx(30));
    // Padding and borders alone make an empty button's width, and its line its height.
    CHECK(rect("empty").width == doctest::Approx(16));
    CHECK(rect("empty").height == doctest::Approx(rect("go").height));

    // A change of the label or of the type sizes the button again.
    prDomElementSetAttribute(page.byId("go"), "value", "Submit");
    CHECK(rect("go").width == doctest::Approx(rect("named").width));
    double reset = rect("reset").width;
    prDomElementSetAttribute(page.byId("submit"), "type", "reset");
    CHECK(rect("submit").width == doctest::Approx(reset));
    prDomElementSetAttribute(page.byId("submit"), "type", "text");
    CHECK(rect("submit").width > 100);
}

TEST_CASE("a checkbox and a radio have a size in their native look alone, which an author's size replaces") {
    Viewed page("<input id=check type=checkbox><input id=radio type=radio><input id=none type=checkbox style='appearance: none'>"
        "<input id=wide type=checkbox style='width: 40px'><input id=gone type=radio style='width: 0; height: 0'>"
        "<div><input id=part type=checkbox style='height: 100%'></div>");
    auto rect = [&](const char* id) { return prCssElementGetBoundingClientRect(page.byId(id)); };
    const char* const sized[] = {"check", "radio", "part"};
    for (const char* id : sized) {
        CAPTURE(id);
        CHECK(rect(id).width == doctest::Approx(13));
        CHECK(rect(id).height == doctest::Approx(13));
    }
    CHECK(rect("none").width == doctest::Approx(0));
    CHECK(rect("wide").width == doctest::Approx(40));
    CHECK(rect("wide").height == doctest::Approx(13));
    CHECK(rect("gone").width == doctest::Approx(0));
    CHECK(rect("gone").height == doctest::Approx(0));

    // What draws them leaves an author's declarations as they are, and gives way to another type's look and back.
    prDomElementSetAttribute(page.byId("check"), "type", "text");
    CHECK(rect("check").width > 100);
    prDomElementSetAttribute(page.byId("check"), "type", "button");
    prDomElementSetAttribute(page.byId("check"), "value", "Go");
    CHECK(rect("check").width > 16);
    prDomElementSetAttribute(page.byId("check"), "type", "checkbox");
    CHECK(rect("check").width == doctest::Approx(13));
}

TEST_CASE("keys scroll the nearest scroll container that can move their way, and the viewport past it") {
    Viewed page("<style>body { margin: 0 } #s { overflow: auto; height: 100px } #s div { height: 300px }</style>"
        "<div id=s tabindex=0><div></div></div><div style='height: 5000px'></div>");
    page.frame();
    page.reduceMotion();
    PrHtmlWindow* window = prHtmlPageWindow(page.page);
    prHtmlFocus(page.byId("s"), nullptr);
    page.send(press(PrAppKey_Down, PrAppKeyCode_ArrowDown, ""));
    CHECK(prCssElementScrollTop(page.byId("s")) == 40.0);
    // End moves the container to its end, and once it is there, the viewport.
    page.send(press(PrAppKey_End, PrAppKeyCode_End, ""));
    CHECK(prCssElementScrollTop(page.byId("s")) == 200.0);
    CHECK(prHtmlWindowScrollY(window) == 0.0);
    page.send(press(PrAppKey_PageDown, PrAppKeyCode_PageDown, ""));
    CHECK(prHtmlWindowScrollY(window) == 600.0 - 40.0);
    // The compositor takes the offsets that the keys scrolled to with the next frame, and wants to show it.
    page.settle();
    prLayoutCompositorFrame(page.compositor);
    uint32_t wanted = page.wanted;
    page.send(press(PrAppKey_Up, PrAppKeyCode_ArrowUp, ""));
    CHECK(page.frame());
    CHECK(page.wanted == wanted + 1);
    CHECK(prCssElementScrollTop(page.byId("s")) == 160.0);
    CHECK(prLayoutCompositorScroll(page.compositor, 0, kPrLayoutNodeNone, prLayoutVecFromPx(PrVec2{0, -1000})).y.raw ==
        prLayoutUnitFromPx(-560).raw);
}

TEST_CASE("keys scroll from where the user last pressed, and stop where overscroll behavior contains them") {
    // A scroll container that cannot take focus, which the user presses in, and which contains what it cannot take.
    Viewed page("<style>body { margin: 0 } #s { overflow: auto; height: 100px; overscroll-behavior-y: contain }"
        "#s div { height: 300px }</style><div id=s><div></div></div><div style='height: 5000px'></div>");
    page.frame();
    page.reduceMotion();
    page.frame();
    PrHtmlWindow* window = prHtmlPageWindow(page.page);
    clickAt(page, PrVec2{10, 10});
    page.send(press(PrAppKey_Down, PrAppKeyCode_ArrowDown, ""));
    CHECK(prCssElementScrollTop(page.byId("s")) == 40.0);
    // At its end, the container keeps the keys from the viewport (css-overscroll-1/#overscroll-behavior-properties).
    page.send(press(PrAppKey_End, PrAppKeyCode_End, ""));
    page.send(press(PrAppKey_Down, PrAppKeyCode_ArrowDown, ""));
    CHECK(prCssElementScrollTop(page.byId("s")) == 200.0);
    CHECK(prHtmlWindowScrollY(window) == 0.0);
    // A press past the container moves where keys scroll from, to the page.
    clickAt(page, PrVec2{10, 300});
    page.send(press(PrAppKey_Down, PrAppKeyCode_ArrowDown, ""));
    CHECK(prHtmlWindowScrollY(window) == 40.0);
}

TEST_CASE("a key passes over the axis that a container's user cannot scroll, whatever its overscroll behavior there") {
    // Each scroller scrolls along one axis, and its overscroll behavior contains the other, which it ignores
    // (css-overscroll-1/#overscroll-behavior-properties).
    Viewed page("<style>#p { width: 200px; height: 200px; overflow: scroll }"
        "#p > div { width: 400px; height: 400px; display: flex } .s { width: 100px; height: 100px; flex-shrink: 0 }"
        ".c { width: 200px; height: 200px } #x { overflow-x: scroll; overflow-y: clip; overscroll-behavior-y: contain }"
        "#y { overflow-x: clip; overflow-y: scroll; overscroll-behavior-x: contain }</style>"
        "<div id=p><div><div id=x class=s><div class=c></div></div><div id=y class=s><div class=c></div></div></div></div>");
    page.frame();
    auto run = [&](double milliseconds) {
        for (double until = page.now + milliseconds; page.now < until && page.runNextTask();) {
        }
    };
    // Each press comes at the scroller's center, and the second while the first key's smooth scroll runs.
    clickAt(page, PrVec2{58, 58});
    page.send(press(PrAppKey_Down, PrAppKeyCode_ArrowDown, ""));
    run(50);
    CHECK(prCssElementScrollTop(page.byId("p")) > 0);
    clickAt(page, PrVec2{158, 58 - float(prCssElementScrollTop(page.byId("p")))});
    page.send(press(PrAppKey_Right, PrAppKeyCode_ArrowRight, ""));
    run(1000);
    CHECK(prCssElementScrollLeft(page.byId("p")) > 0);
}

TEST_CASE("the wheel fires at the element under the pointer and scrolls from its box unless a listener cancels it") {
    Viewed page("<style>body { margin: 0 } #s { overflow: auto; height: 100px } #s div { height: 300px }</style>"
        "<div id=s><div id=in></div></div><div style='height: 5000px'></div>");
    page.frame();
    page.reduceMotion();
    HeardWheels heard;
    PrDomEventListener listener = wheelRecorder(&heard);
    PrDomAddEventListenerOptions blocking{};
    PrDomEventTarget* s = prDomNodeAsEventTarget(prDomElementAsNode(page.byId("s")));
    prDomEventTargetAddEventListener(s, "wheel", &listener, &blocking);
    // The compositor learns of the listener from the next scene, and its wheels wait for the document.
    prHtmlViewFlush(page.view);

    // The deltas are in pixels, and a wheel's lines are 40 pixels each.
    PrAppEvent event = wheelAt(PrVec2{10, 10}, 30, page.clock.at(0));
    CHECK(page.input(event) == PrHtmlViewEventResult_Handled);
    CHECK(prCssElementScrollTop(page.byId("s")) == 30.0);
    event.scroll.unit = PrAppScrollUnit_Line;
    event.scroll.delta = PrVec2{0, 1};
    page.input(event);
    CHECK(prCssElementScrollTop(page.byId("s")) == 70.0);
    CHECK(heard.events == Array<String>({"in 30 cancelable", "in 40"}));

    // A listener that cancels the first wheel of a sequence keeps the scroll from happening, and may cancel the rest.
    heard.events.clear();
    heard.cancel = true;
    event = wheelAt(PrVec2{10, 20}, 30, page.clock.at(1000));
    CHECK(page.input(event) == PrHtmlViewEventResult_Canceled);
    event.time = page.clock.at(1100);
    CHECK(page.input(event) == PrHtmlViewEventResult_Canceled);
    CHECK(prCssElementScrollTop(page.byId("s")) == 70.0);
    CHECK(heard.events == Array<String>({"in 30 cancelable", "in 30 cancelable"}));
}

TEST_CASE("a wheel sequence keeps its first target, and a passive listener cannot cancel a wheel") {
    Viewed page("<style>body { margin: 0 } div { height: 50px }</style><div id=a></div><div id=b></div>"
        "<div style='height: 5000px'></div>");
    page.frame();
    HeardWheels heard;
    PrDomEventListener listener = wheelRecorder(&heard);
    // A listener on the window is passive unless it says otherwise.
    PrDomEventTarget* window = prHtmlWindowAsEventTarget(prHtmlPageWindow(page.page));
    prDomEventTargetAddEventListener(window, "wheel", &listener, nullptr);
    HeardWheels ignored;
    PrDomEventListener blocker = wheelRecorder(&ignored);
    PrDomAddEventListenerOptions blocking{};
    PrDomEventTarget* a = prDomNodeAsEventTarget(prDomElementAsNode(page.byId("a")));
    prDomEventTargetAddEventListener(a, "wheel", &blocker, &blocking);
    prHtmlViewFlush(page.view);

    // The sequence that starts over a keeps it as the document scrolls b under the pointer. Once no listener canceled
    // its first wheel, the rest of it cannot be canceled.
    const double kTimes[] = {0, 100, 200};
    for (double time : kTimes) {
        PrAppEvent event = wheelAt(PrVec2{10, 40}, 10, page.clock.at(time));
        page.input(event);
        page.frame();
    }
    CHECK(prHtmlWindowScrollY(prHtmlPageWindow(page.page)) == 30.0);
    CHECK(heard.events == Array<String>({"a 10 cancelable", "a 10", "a 10"}));

    // After a pause, the next sequence starts at what is under the pointer, whose listeners are passive.
    heard.events.clear();
    PrAppEvent event = wheelAt(PrVec2{10, 40}, -10, page.clock.at(200 + kPrLayoutWheelSequenceGap + 100));
    page.input(event);
    CHECK(heard.events == Array<String>({"b -10"}));
}

TEST_CASE("a wheel listener that can cancel puts its element's box, or the whole viewport, in the wheel region") {
    Viewed page("<style>body { margin: 0 } div { height: 50px }</style><div id=a></div><div id=b></div>");
    page.frame();
    HeardWheels heard;
    PrDomEventListener listener = wheelRecorder(&heard);
    PrDomEventTarget* a = prDomNodeAsEventTarget(prDomElementAsNode(page.byId("a")));
    // The clock stands still, so each query below is at another point, which starts a new sequence.
    CHECK_FALSE(prLayoutCompositorWheelBlocks(page.compositor, 0, prLayoutVecFromPx(PrVec2{10, 10}),
        PrLayoutWheelPhase_Unknown, page.clock.at(page.now)));
    PrDomAddEventListenerOptions passive{.passive = true};
    prDomEventTargetAddEventListener(a, "wheel", &listener, &passive);
    page.settle();
    CHECK_FALSE(prLayoutCompositorWheelBlocks(page.compositor, 0, prLayoutVecFromPx(PrVec2{10, 11}),
        PrLayoutWheelPhase_Unknown, page.clock.at(page.now)));
    HeardWheels other;
    PrDomEventListener blocker = wheelRecorder(&other);
    PrDomAddEventListenerOptions blocking{};
    prDomEventTargetAddEventListener(a, "wheel", &blocker, &blocking);
    page.settle();
    CHECK(prLayoutCompositorWheelBlocks(page.compositor, 0, prLayoutVecFromPx(PrVec2{10, 10}),
        PrLayoutWheelPhase_Unknown, page.clock.at(page.now)));
    CHECK_FALSE(prLayoutCompositorWheelBlocks(page.compositor, 0, prLayoutVecFromPx(PrVec2{10, 60}),
        PrLayoutWheelPhase_Unknown, page.clock.at(page.now)));
    PrDomEventListenerOptions capture = prDomEventListenerOptionsDefault();
    prDomEventTargetRemoveEventListener(a, "wheel", &blocker, &capture);
    page.settle();
    CHECK_FALSE(prLayoutCompositorWheelBlocks(page.compositor, 0, prLayoutVecFromPx(PrVec2{10, 11}),
        PrLayoutWheelPhase_Unknown, page.clock.at(page.now)));

    // A listener on the window that says it is not passive makes the wheel wait anywhere.
    PrDomEventTarget* window = prHtmlWindowAsEventTarget(prHtmlPageWindow(page.page));
    prDomEventTargetAddEventListener(window, "wheel", &blocker, &blocking);
    page.settle();
    CHECK(prLayoutCompositorWheelBlocks(page.compositor, 0, prLayoutVecFromPx(PrVec2{10, 60}),
        PrLayoutWheelPhase_Unknown, page.clock.at(page.now)));
}

// A page whose iframe, 30 by 20 at (10, 10) with no border, holds a document 100 pixels tall, `inner` sets its root's
// style. The view lays out the frame's document in the frame's content box.
struct ViewedFrame : Viewed {
    explicit ViewedFrame(const char* inner) :
            Viewed(format("<style>body {{ margin: 0; height: 2000px }} iframe {{ display: block; margin: 10px; "
                "border: 0; width: 30px; height: 20px }}</style><iframe id=f srcdoc=\"<style>html {{ {} }} "
                "body {{ margin: 0 }} div {{ height: 100px }}</style><div id=d></div>\"></iframe>", inner)) {
        frame();
    }

    PrHtmlWindow* frameWindow() {
        return prHtmlElementContentWindow(prHtmlElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(byId("f")))));
    }

    PrDomElement* inner(const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(prHtmlWindowDocument(frameWindow())), id);
        REQUIRE(element != nullptr);
        return element;
    }
};

TEST_CASE("the pointer reaches the elements of a frame's document, in that document's coordinates") {
    ViewedFrame page("");
    Array<String> heard;
    PrDomEventListener listener{
        [](void* context, PrDomEvent* event) {
            PrDomMouseEventInit mouse = prDomMouseEventMembers(prDomMouseEventQuery(event));
            PrStringView type = prDomEventType(event);
            static_cast<Array<String>*>(context)->push(
                format("{} {},{}", type, int(mouse.clientX), int(mouse.clientY)));
        },
        &heard,
        1,
        nullptr,
        nullptr,
    };
    PrDomEventTarget* d = prDomNodeAsEventTarget(prDomElementAsNode(page.inner("d")));
    prDomEventTargetAddEventListener(d, "mousedown", &listener, nullptr);
    PrAppEvent event{.kind = PrAppEventKind_PointerMove, .pointer = {.position = PrVec2{15, 20}}};
    page.input(event);
    page.frame();
    // The element under the pointer and the frame that holds its document both match :hover.
    bool hovered = false;
    REQUIRE(prCssElementMatches(page.inner("d"), ":hover", &hovered) == PrStatus_Ok);
    CHECK(hovered);
    CHECK(page.matches("f", ":hover"));
    event.kind = PrAppEventKind_PointerDown;
    page.input(event);
    CHECK(heard == Array<String>({"mousedown 5,10"}));
}

TEST_CASE("a mouse event records where it occurred: on the page, in its target's padding box, and in its layer") {
    // The container is positioned and scaled by 2 from its top left, which is 20 down the page. The target's border box
    // is 3 in from the container's left, with a border of 2.
    Viewed page("<style>body { margin: 0; height: 2000px }</style>"
        "<div id=c style='position: relative; margin-top: 20px; transform: scale(2); transform-origin: 0 0'>"
        "<div id=t style='width: 10px; height: 10px; border: 2px solid; margin-left: 3px'></div></div>");
    PrCssScrollToOptions scroll{.hasTop = true, .top = 10};
    prHtmlWindowScroll(prHtmlPageWindow(page.page), &scroll);
    page.frame();
    struct Heard {
        bool placed = false;
        PrDomMousePlace place{};
    } heard;
    PrDomEventListener listener{
        [](void* context, PrDomEvent* event) {
            Heard& h = *static_cast<Heard*>(context);
            // The offset and layer coordinates are unresolved until a listener asks for them.
            PrDomMousePlace unresolved{};
            REQUIRE(prDomMouseEventPlace(prDomMouseEventQuery(event), &unresolved));
            CHECK_FALSE(unresolved.resolved);
            CHECK(unresolved.offsetX == unresolved.pageX);
            prHtmlMouseEventResolvePlace(prDomMouseEventQuery(event));
            h.placed = prDomMouseEventPlace(prDomMouseEventQuery(event), &h.place);
        },
        &heard,
        1,
        nullptr,
        nullptr,
    };
    PrDomEventTarget* target = prDomNodeAsEventTarget(prDomElementAsNode(page.byId("t")));
    prDomEventTargetAddEventListener(target, "mousedown", &listener, nullptr);
    // The container's top left is at (0, 10) in the viewport. The press at (16, 20) is at (8, 5) in the container, (5,
    // 5) in the target's border box, and (3, 3) in its padding box.
    clickAt(page, PrVec2{16, 20});
    REQUIRE(heard.placed);
    CHECK(heard.place.pageX == 16.0);
    CHECK(heard.place.pageY == 30.0);
    CHECK(heard.place.offsetX == 3.0);
    CHECK(heard.place.offsetY == 3.0);
    CHECK(heard.place.layerX == 16.0);
    CHECK(heard.place.layerY == 10.0);

    // An event that script makes records no place.
    PrDomMouseEventInit init = prDomMouseEventInitDefault();
    init.ui.event.timeStamp = manualTime(0);
    PrDomMouseEvent* made = prDomMouseEventCreate("mousedown", &init);
    PrDomMousePlace place{};
    CHECK_FALSE(prDomMouseEventPlace(made, &place));
    prDomEventRelease(prDomMouseEventAsEvent(made));
}

TEST_CASE("the wheel scrolls a frame's document, then the page around it, unless the frame's root contains the scroll") {
    const bool kContains[] = {false, true};
    for (bool contain : kContains) {
        ViewedFrame page(contain ? "overscroll-behavior-y: contain" : "");
        PrHtmlWindow* window = prHtmlPageWindow(page.page);
        PrAppEvent event = wheelAt(PrVec2{15, 20}, 100, page.clock.at(0));
        page.input(event);
        // The frame's document scrolls as far as it can: 100 less its viewport's 20.
        CHECK(prHtmlWindowScrollY(page.frameWindow()) == 80.0);
        CHECK(prHtmlWindowScrollY(window) == (contain ? 0.0 : 20.0));
    }
}

TEST_CASE("a press in a frame's document on nothing that takes focus focuses the frame, and keys scroll its document") {
    ViewedFrame page("");
    page.reduceMotion();
    clickAt(page, PrVec2{20, 15});
    CHECK(prHtmlActiveElement(prDomDocumentAsNode(page.document())) == page.byId("f"));
    page.send(press(PrAppKey_Down, PrAppKeyCode_ArrowDown, ""));
    CHECK(prHtmlWindowScrollY(page.frameWindow()) == 40.0);
    CHECK(prHtmlWindowScrollY(prHtmlPageWindow(page.page)) == 0.0);
}

TEST_CASE("keys scroll the focused frame's document, then the page around it") {
    ViewedFrame page("");
    page.reduceMotion();
    prHtmlFocus(page.byId("f"), nullptr);
    for (uint32_t i = 0; i < 3; ++i)
        page.send(press(PrAppKey_Down, PrAppKeyCode_ArrowDown, ""));
    // Two lines of 40 take the frame's document to its end at 80, and the third scrolls the page.
    CHECK(prHtmlWindowScrollY(page.frameWindow()) == 80.0);
    CHECK(prHtmlWindowScrollY(prHtmlPageWindow(page.page)) == 40.0);
}

TEST_CASE("a composition fires its events, its keys report Process, and its committed text fires no keypress") {
    Viewed page("<div id=a tabindex=0></div>");
    HeardKeys heard;
    PrDomEventListener listener = keyRecorder(&heard);
    listenForKeys(page.byId("a"), &listener);
    prHtmlFocus(page.byId("a"), nullptr);
    Array<PrAppEvent> k = press('K', PrAppKeyCode_KeyK, "k");
    PrAppEvent update{.kind = PrAppEventKind_CompositionUpdate, .input = {.text = "k"}};
    PrAppEvent end{.kind = PrAppEventKind_CompositionEnd, .input = {.text = "\xe3\x81\x8b"}};
    PrAppEvent commit{.kind = PrAppEventKind_Text, .input = {.text = "\xe3\x81\x8b"}};
    const PrAppEvent composeK[] = {k[0], update, k[2]};
    page.send(composeK);
    Array<PrAppEvent> a = press('A', PrAppKeyCode_KeyA, "a");
    update.input.text = "\xe3\x81\x8b";
    const PrAppEvent composeA[] = {a[0], update, end, commit, a[2]};
    page.send(composeA);
    CHECK(heard.events == Array<String>({
        "keydown k 75", "compositionstart ", "compositionupdate k", "keyup k 75 composing",
        "keydown Process 229 composing", "compositionupdate \xe3\x81\x8b", "compositionend \xe3\x81\x8b",
        "keyup a 65",
    }));
}

TEST_CASE("the moves since the view's last update hover once, at the latest") {
    Viewed page("<style>body { margin: 0 } div { height: 50px }</style><div id=a></div><div id=b></div>");
    page.frame();
    PrAppEvent move{.kind = PrAppEventKind_PointerMove};
    const float kYs[] = {10.0f, 20.0f, 30.0f, 60.0f};
    for (float y : kYs) {
        move.pointer.position = PrVec2{10, y};
        page.input(move);
    }
    page.frame();
    CHECK_FALSE(page.matches("a", ":hover"));
    CHECK(page.matches("b", ":hover"));
}

TEST_CASE("a scroll the compositor made hovers what comes under a pointer that has not moved") {
    Viewed page("<style>body { margin: 0 } div { height: 50px }</style><div id=a></div><div id=b></div>"
        "<div style='height: 5000px'></div>");
    page.frame();
    PrAppEvent move{.kind = PrAppEventKind_PointerMove};
    move.pointer.position = PrVec2{10, 10};
    page.input(move);
    page.frame();
    CHECK(page.matches("a", ":hover"));
    prLayoutCompositorScroll(page.compositor, 0, kPrLayoutNodeNone, prLayoutVecFromPx(PrVec2{0, 50}));
    page.frame();
    page.frame();
    CHECK(page.matches("b", ":hover"));
}

TEST_CASE("a pointer's move fires mousemove, and its entry and exit the boundary events in order") {
    Viewed page("<style>body { margin: 0 } div { height: 50px } #inner { height: 20px }</style>"
        "<div id=outer><div id=inner></div></div><div id=other></div>");
    page.frame();
    Array<String> log;
    PrDomEventListener listener{
        [](void* context, PrDomEvent* event) {
            PrStringView type = prDomEventType(event);
            PrDomEventTarget* current = prDomEventCurrentTarget(event);
            PrDomElement* element = prDomElementQuery(current);
            PrStringView id = element != nullptr ? prDomElementGetAttribute(element, "id") : PrStringView{"?"};
            static_cast<Array<String>*>(context)->push(format("{}@{}", type, id));
        },
        &log,
        1,
        nullptr,
        nullptr,
    };
    const char* const kIds[] = {"outer", "inner", "other"};
    const char* const kTypes[] = {"mouseover", "mouseout", "mouseenter", "mouseleave", "mousemove"};
    for (const char* id : kIds) {
        for (const char* type : kTypes)
            prDomEventTargetAddEventListener(prDomElementAsEventTarget(page.byId(id)), type, &listener, nullptr);
    }
    auto moveTo = [&](float x, float y) {
        log.clear();
        PrAppEvent move{.kind = PrAppEventKind_PointerMove, .pointer = {.position = PrVec2{x, y}}};
        page.input(move);
        page.frame();
        String joined;
        for (const String& entry : log) {
            joined.append(entry);
            joined.append(' ');
        }
        return joined;
    };
    // mouseover bubbles from inner to outer, and mouseenter goes to each element entered, outermost first.
    CHECK(moveTo(10, 10) == "mouseover@inner mouseover@outer mouseenter@outer mouseenter@inner mousemove@inner "
        "mousemove@outer ");
    // A move within the element fires mousemove alone.
    CHECK(moveTo(12, 10) == "mousemove@inner mousemove@outer ");
    // Leaving inner for its parent leaves inner alone.
    CHECK(moveTo(10, 30) == "mouseout@inner mouseout@outer mouseleave@inner mouseover@outer mousemove@outer ");
    CHECK(moveTo(10, 70) == "mouseout@outer mouseleave@outer mouseover@other mouseenter@other mousemove@other ");
}

TEST_CASE("a pointer's events come before its mouse events, which a canceled pointerdown suppresses but not its click") {
    Viewed page("<style>body { margin: 0 } div { height: 50px }</style><div id=a></div><div id=b></div>");
    page.frame();
    PointerLog log;
    PrDomEventListener listener{PointerLog::record, &log, 1, nullptr, nullptr};
    const char* const kTypes[] = {
        "pointerover", "pointerenter", "pointermove", "pointerdown", "pointerup", "mouseover", "mouseenter",
        "mousemove", "mousedown", "mouseup", "click",
    };
    for (const char* type : kTypes)
        prDomEventTargetAddEventListener(prDomElementAsEventTarget(page.byId("a")), type, &listener, nullptr);
    auto send = [&](PrAppEventKind kind) {
        PrAppEvent event{.kind = kind, .pointer = {.position = PrVec2{10, 10}}};
        page.input(event);
        page.frame();
        return log.take();
    };
    CHECK(send(PrAppEventKind_PointerMove) ==
        "pointerover@a pointerenter@a mouseover@a mouseenter@a pointermove@a mousemove@a ");
    CHECK(send(PrAppEventKind_PointerDown) == "pointerdown@a mousedown@a ");
    CHECK(send(PrAppEventKind_PointerUp) == "pointerup@a mouseup@a click@a ");
    log.cancelDown = true;
    CHECK(send(PrAppEventKind_PointerDown) == "pointerdown@a ");
    CHECK(send(PrAppEventKind_PointerUp) == "pointerup@a click@a ");
    // The press's end lifts the suppression.
    log.cancelDown = false;
    CHECK(send(PrAppEventKind_PointerDown) == "pointerdown@a mousedown@a ");
}

TEST_CASE("a pointer captured in its pointerdown sends its events to the capture until its pointerup releases it") {
    Viewed page("<style>body { margin: 0 } div { height: 50px }</style><div id=a></div><div id=b></div>");
    page.frame();
    PointerLog log;
    log.capture = page.byId("a");
    PrDomEventListener listener{PointerLog::record, &log, 1, nullptr, nullptr};
    const char* const kTypes[] = {
        "pointerdown", "pointermove", "pointerup", "gotpointercapture", "lostpointercapture", "pointerover",
        "pointerout", "click",
    };
    const char* const kIds[] = {"a", "b"};
    for (const char* id : kIds) {
        for (const char* type : kTypes)
            prDomEventTargetAddEventListener(prDomElementAsEventTarget(page.byId(id)), type, &listener, nullptr);
    }
    auto send = [&](PrAppEventKind kind, float y) {
        PrAppEvent event{.kind = kind, .pointer = {.position = PrVec2{10, y}}};
        page.input(event);
        page.frame();
        return log.take();
    };
    send(PrAppEventKind_PointerMove, 10);
    CHECK(send(PrAppEventKind_PointerDown, 10) == "pointerdown@a ");
    // The next event puts the capture in force, and goes to it though the pointer is over b.
    CHECK(send(PrAppEventKind_PointerMove, 70) == "gotpointercapture@a pointermove@a ");
    CHECK(prHtmlElementHasPointerCapture(page.byId("a"), 1));
    // The pointerup is captured, and so is its click. Its end releases the capture, and the pointer enters b.
    CHECK(send(PrAppEventKind_PointerUp, 70) == "pointerup@a click@a lostpointercapture@a pointerout@a pointerover@b ");
    CHECK_FALSE(prHtmlElementHasPointerCapture(page.byId("a"), 1));
}

TEST_CASE("a captured press survives its listeners taking the element under the pointer out of the document") {
    Viewed page("<style>body { margin: 0 } div { height: 50px }</style><div id=a></div><div id=b></div>");
    page.frame();
    struct Taker {
        Viewed* page;
        PrDomElement* taken;
        static void run(void* context, PrDomEvent*) {
            Taker& self = *static_cast<Taker*>(context);
            // The focusing steps bring the rendering up to date, which releases the presentation's hold on the element
            // that left.
            prDomNodeRemove(prDomElementAsNode(self.taken));
            prHtmlFocus(self.page->byId("a"), nullptr);
        }
    } taker{&page, page.byId("b")};
    PrAppEvent down{.kind = PrAppEventKind_PointerDown, .pointer = {.position = PrVec2{10, 10}}};
    page.input(down);
    CHECK(prHtmlElementSetPointerCapture(page.byId("a"), 1) == PrStatus_Ok);
    page.frame();
    // A second button over b goes to a as a pointermove, whose listener takes b away.
    PrDomEventListener listener{Taker::run, &taker, 1, nullptr, nullptr};
    prDomEventTargetAddEventListener(prDomElementAsEventTarget(page.byId("a")), "pointermove", &listener, nullptr);
    PrAppEvent chord{.kind = PrAppEventKind_PointerDown, .pointer = {.position = PrVec2{10, 70}, .button = 1}};
    CHECK(page.input(chord) == PrHtmlViewEventResult_Handled);
    page.frame();
    CHECK(prDomNodeGetElementById(prDomDocumentAsNode(page.document()), "b") == nullptr);
}

TEST_CASE("an active pointer belongs to the top-level traversable, and stays active as it navigates") {
    Viewed page("<style>body { margin: 0 } div { height: 50px }</style><div id=a></div>");
    page.frame();
    PrAppEvent down{.kind = PrAppEventKind_PointerDown, .pointer = {.position = PrVec2{10, 10}}};
    page.input(down);
    page.frame();
    REQUIRE(prHtmlPageLoad(page.page, "<div id=b></div>", "https://example.test/next", nullptr) == PrStatus_Ok);
    page.frame();
    // The pointer is still active, with its button down, though its events went to the previous document, so the new
    // document's element takes no capture.
    CHECK(prHtmlElementSetPointerCapture(page.byId("b"), 1) == PrStatus_Ok);
    CHECK_FALSE(prHtmlElementHasPointerCapture(page.byId("b"), 1));
    PrAppEvent up{.kind = PrAppEventKind_PointerUp, .pointer = {.position = PrVec2{10, 10}}};
    page.input(up);
    page.frame();
    CHECK(prHtmlElementSetPointerCapture(page.byId("b"), 1) == PrStatus_Ok);
}

TEST_CASE("a pointer that moves after the document changes hovers at the next rendering update") {
    Viewed page("<style>body { margin: 0 } div { height: 50px }</style><div id=a></div><div id=b></div>");
    page.frame();
    prDomElementSetAttribute(page.byId("b"), "style", "height: 60px");
    PrAppEvent move{.kind = PrAppEventKind_PointerMove};
    move.pointer.position = PrVec2{10, 10};
    page.input(move);
    page.frame();
    CHECK(page.matches("a", ":hover"));
}

TEST_CASE("the cursor at the pointer is its element's, and auto shows the text cursor over selectable or editable text") {
    Viewed page("<style>body { margin: 0; font: 20px Tinos } div, input, button { display: block; height: 50px;"
        " width: 200px; margin: 0; padding: 0; border: 0 }</style>"
        "<div id=text>Words</div><div style='cursor: url(hand.png) 2 2, help'></div>"
        "<div><a href=x>Link</a></div><div style='user-select: none'><span>Fixed</span></div><input>"
        "<div style='writing-mode: vertical-rl'>Up</div>");
    prHtmlViewSetViewport(page.view, PrVec2{400, 400});
    page.frame();
    CHECK(prHtmlViewOutput(page.view).cursor == PrAppCursor_Arrow);
    auto cursorAt = [&](float x, float y) {
        PrAppEvent move{.kind = PrAppEventKind_PointerMove, .pointer = {.position = PrVec2{x, y}}};
        page.input(move);
        page.frame();
        return prHtmlViewOutput(page.view).cursor;
    };
    CHECK(cursorAt(5, 10) == PrAppCursor_Text);
    CHECK(cursorAt(150, 10) == PrAppCursor_Arrow);
    // The view shows no images, so it shows the keyword that ends the list.
    CHECK(cursorAt(5, 60) == PrAppCursor_Help);
    // The user agent's style sheet gives links the hand, and their text inherits it.
    CHECK(cursorAt(5, 110) == PrAppCursor_Hand);
    // The span's user-select is auto, which takes the none of its parent.
    CHECK(cursorAt(5, 160) == PrAppCursor_Arrow);
    CHECK(cursorAt(150, 210) == PrAppCursor_Text);
    // A vertical-rl block's first line is at its right edge.
    CHECK(cursorAt(190, 258) == PrAppCursor_VerticalText);

    // A new scene changes the cursor under a pointer that has not moved.
    cursorAt(150, 10);
    prDomElementSetAttribute(page.byId("text"), "style", "cursor: move");
    page.frame();
    CHECK(prHtmlViewOutput(page.view).cursor == PrAppCursor_Move);
}

TEST_CASE("the text of a widget other than a text control shows the arrow") {
    Viewed page("<style>body { margin: 0; font: 20px Tinos } button { display: block; width: 200px; height: 50px }"
        "</style><button>Press</button>");
    prHtmlViewSetViewport(page.view, PrVec2{400, 400});
    page.frame();
    PrAppEvent move{.kind = PrAppEventKind_PointerMove, .pointer = {.position = PrVec2{100, 25}}};
    page.input(move);
    page.frame();
    CHECK(prHtmlViewOutput(page.view).cursor == PrAppCursor_Arrow);
}

TEST_CASE("links restyle once the host says that what it knows of visited links changed") {
    Viewed page("<style>body { margin: 0 } a { display: block; width: 40px; height: 40px }"
        " :link { background-color: rgb(255, 0, 0) } :visited { background-color: rgb(0, 0, 255) }</style>"
        "<a id=a href=x></a>");
    page.frame();
    CHECK(rgbAt(page.paint(), 20, 20) == 0xff0000);
    page.visited = page.byId("a");
    prHtmlPageInvalidateHostStates(page.page, PrDomHostState_Visited);
    CHECK(rgbAt(page.paint(), 20, 20) == 0x0000ff);
    CHECK(verified(prHtmlPagePresentation(page.page)));
    page.visited = nullptr;
    prHtmlPageInvalidateHostStates(page.page, PrDomHostState_Visited);
    CHECK(rgbAt(page.paint(), 20, 20) == 0xff0000);
    CHECK(verified(prHtmlPagePresentation(page.page)));
}

TEST_CASE("an img is a replaced box, sized by its image and drawing it, as the host decodes it") {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    // A 4 by 2 red PNG.
    Array<uint8_t> red(4 * 2 * 4);
    for (uint32_t i = 0; i < red.count(); i += 4) {
        red[i] = 255;
        red[i + 3] = 255;
    }
    PrPixelView pixels{red.data(), 16, {4, 2}};
    size_t size = 0;
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
    Array<uint8_t> png(size);
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
    {
        Viewed page("<style>body { margin: 0 } img { display: block }</style><img id=i src=http://test/red.png>"
            "<img id=w src=http://test/red.png style='width: 40px'>", images, &png);
        PrDomAgent* agent = prHtmlPageAgent(page.page);
        page.fetcher.settle(agent);
        CHECK(prCssElementGetBoundingClientRect(page.byId("i")).width == 4.0);
        CHECK(prCssElementGetBoundingClientRect(page.byId("i")).height == 2.0);
        // A width alone keeps the image's ratio.
        CHECK(prCssElementGetBoundingClientRect(page.byId("w")).height == 20.0);

        PrDrawList* list = prDrawListCreate();
        prHtmlViewFlush(page.view);
        prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
        Array<uint8_t> drawn(size_t(40) * 40 * 4);
        PrDrawRenderer* cpu = harnessMemoryRenderer();
        PrPixels into{drawn.data(), 40 * 4, {40, 40}};
        REQUIRE(prDrawRendererRenderPixels(cpu, list, into, PrPixelFormat_Rgba8) == PrStatus_Ok);
        prDrawRendererDestroy(cpu);
        prDrawListRelease(list);
        auto at = [&](uint32_t x, uint32_t y) { return drawn.data() + (size_t(y) * 40 + x) * 4; };
        CHECK(at(30, 10)[0] == 255);
        CHECK(at(30, 10)[3] == 255);
        CHECK(at(30, 30)[3] == 0);
        CHECK(verified(prHtmlPagePresentation(page.page)));

        // An image that changes while the box stands changes what the box shows, and its size.
        prDomElementSetAttribute(page.byId("i"), "src", "");
        CHECK(page.frame());
        CHECK(prCssElementGetBoundingClientRect(page.byId("i")).width == 0.0);
        CHECK(verified(prHtmlPagePresentation(page.page)));
        prDomElementSetAttribute(page.byId("i"), "src", "http://test/red.png");
        page.fetcher.settle(agent);
        CHECK(page.frame());
        CHECK(prCssElementGetBoundingClientRect(page.byId("i")).width == 4.0);
        CHECK(verified(prHtmlPagePresentation(page.page)));
    }
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
}

TEST_CASE("the load event of an img fires after its decode finishes on the cache's task pool") {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    Array<uint8_t> red(4 * 2 * 4, 255);
    PrPixelView pixels{red.data(), 16, {4, 2}};
    size_t size = 0;
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
    Array<uint8_t> png(size);
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
    PrTaskPool* pool = prTaskPoolCreate(PrTaskPoolBackend_Builtin, 1);
    PrTextureCacheDesc desc = prTextureCacheDescDefault(harnessMemoryDevice());
    desc.tasks = pool;
    PrTextureCache* textures = prTextureCacheCreate(&desc);
    {
        Viewed page("<img id=i src=http://test/a.png>", images, &png, true, "about:blank", textures);
        // The load listener records how many textures the cache had realized as the event fired.
        struct Loaded {
            PrTextureCache* textures;
            int32_t realized = -1;
        } loaded{textures};
        PrDomEventListener listener{
            .invoke = [](void* PR_NULLABLE context, PrDomEvent*) {
                Loaded* l = static_cast<Loaded*>(context);
                PrTextureCacheInfo info = prTextureCacheInfo(l->textures);
                l->realized = int32_t(info.textures + info.slots);
            },
            .context = &loaded,
        };
        prDomEventTargetAddEventListener(prDomElementAsEventTarget(page.byId("i")), "load", &listener, nullptr);
        page.answer();
        // The decode finishes on the thread pool and posts the task that fires the event. A round with no task
        // therefore waits for that post.
        waitUntil([&] {
            if (!page.runNextTask())
                textureCacheSettle(textures);
            return loaded.realized >= 0;
        });
        CHECK(loaded.realized == 1);
        PrHtmlImageElement* image = prHtmlImageElementQuery(prDomElementAsEventTarget(page.byId("i")));
        REQUIRE(image != nullptr);
        CHECK(prHtmlImageElementState(image) == PrDomImageState_CompletelyAvailable);
        CHECK(prHtmlImageElementNaturalWidth(image) == 4);
    }
    prTextureCacheDestroy(textures);
    prTaskPoolDestroy(pool);
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
}

// An opaque white picture of 4 by 2 texels with a preview of 2 by 1. The preview reads at once. The picture's own read
// waits until the test completes it.
struct PreviewedPicture {
    PrTextureRead* PR_NULLABLE waiting = nullptr;
    const PrTextureSource* source = nullptr;

    PreviewedPicture() {
        const uint8_t white[2 * 4] = {255, 255, 255, 255, 255, 255, 255, 255};
        const PrTextureSource* preview =
            prTextureSourceCreateCopy(PrPixelView{white, 2 * 4, {2, 1}}, PrPixelFormat_Rgba8, PrTextureAlpha_None);
        PrTextureSourceDesc desc{
            .texture = prTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{4, 2}, PrTextureAlpha_None),
            .read = [](void* PR_NULLABLE context, PrTextureRead* read) {
                static_cast<PreviewedPicture*>(context)->waiting = read;
            },
            .previews = &preview,
            .previewCount = 1,
            .context = this,
        };
        source = prTextureSourceCreate(&desc);
        prTextureSourceRelease(preview);
    }

    ~PreviewedPicture() { prTextureSourceRelease(source); }

    // Completes the picture's read.
    void complete() {
        PrTextureRead* read = waiting;
        waiting = nullptr;
        prMemFill(prTextureReadStorage(read), 255, 4 * 2 * 4);
        prTextureReadComplete(read, PrStatus_Ok);
    }
};

TEST_CASE("decode() of an img stays pending while the cache has only a preview of the picture") {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    Array<uint8_t> red(4 * 2 * 4, 255);
    PrPixelView pixels{red.data(), 16, {4, 2}};
    size_t size = 0;
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
    Array<uint8_t> png(size);
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
    PrTextureCache* textures = harnessTextureCacheCreate(harnessMemoryDevice());
    {
        PreviewedPicture picture;
        Viewed page("<img id=i src=http://test/a.png>", images, &png, false, "about:blank", textures);
        page.fetcher.settle(prHtmlPageAgent(page.page));
        while (page.runNextTask()) {
        }
        PrDomElement* element = page.byId("i");
        PrHtmlImageElement* image = prHtmlImageElementQuery(prDomElementAsEventTarget(element));
        REQUIRE(image != nullptr);
        REQUIRE(prHtmlImageElementState(image) == PrDomImageState_CompletelyAvailable);
        // The element shows the picture in place of the PNG. The PNG has the same extent and no preview. The cache
        // holds the preview's texture, which is the state after an ask that shows few texels.
        prTextureSourceRetain(picture.source);
        prTextureSourceRelease(element->state->picture);
        element->state->picture = picture.source;
        PrTextureCacheAsk few = prTextureCacheAskEncoded(0);
        few.detail = 1;
        PrTextureView region{};
        REQUIRE(textureCacheView(textures, picture.source, few, &region) == PrTextureCacheState_Ready);
        struct Settled {
            bool settled = false;
            bool rejected = false;
        } settled;
        PrHtmlPromise promise{
            .context = &settled,
            .settle = [](void* PR_NULLABLE context, PrStringView rejection) {
                Settled* s = static_cast<Settled*>(context);
                s->settled = true;
                s->rejected = rejection.size != 0;
            },
            .release = [](void* PR_NULLABLE) {},
        };
        prHtmlImageElementDecode(image, &promise);
        // A decode that waits for a read requests no frame, so the page goes idle.
        while (page.runNextTask()) {
        }
        // The picture's read is under way, and an ask for the picture gets the preview. Neither a task nor a rendering
        // update settles the decode as done or failed.
        REQUIRE(picture.waiting != nullptr);
        CHECK(textureCacheView(textures, picture.source, prTextureCacheAskEncoded(0), &region) ==
            PrTextureCacheState_Partial);
        PrHtmlWindow* window = prHtmlPageWindow(page.page);
        htmlImagesShow(window);
        CHECK(!settled.settled);
        CHECK(prHtmlImageElementState(image) == PrDomImageState_CompletelyAvailable);
        // Once the picture's texture arrives, the page has work again, and its rendering update resolves the promise.
        picture.complete();
        while (page.runNextTask()) {
        }
        CHECK(settled.settled);
        CHECK(!settled.rejected);
        CHECK(textureCacheView(textures, picture.source, prTextureCacheAskEncoded(0), &region) ==
            PrTextureCacheState_Ready);
    }
    prTextureCacheDestroy(textures);
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
}

TEST_CASE("an img whose image fails to decode after its header is broken, fires an error event and rejects decode()") {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    // A 4 by 2 PNG whose header reads but whose pixels do not, because its compressed data is cut short.
    Array<uint8_t> red(4 * 2 * 4, 255);
    PrPixelView pixels{red.data(), 16, {4, 2}};
    size_t size = 0;
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
    Array<uint8_t> png(size);
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
    Array<uint8_t> cut;
    cut.append(PrByteView{png.data(), 33});
    const uint8_t garbage[24] = {0, 0, 0, 12, 'I', 'D', 'A', 'T', 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 0, 0, 0, 0};
    cut.append(PrByteView{garbage, sizeof(garbage)});
    {
        Viewed page("<style>body { margin: 0 } img { display: block }</style>"
            "<img id=i src=http://test/broken.png onerror=\"this.dataset.failed = 1\">", images, &cut);
        PrDomAgent* agent = prHtmlPageAgent(page.page);
        page.fetcher.settle(agent);
        page.frame();
        PrHtmlImageElement* image = prHtmlImageElementQuery(prDomElementAsEventTarget(page.byId("i")));
        REQUIRE(image != nullptr);
        // The request is broken (html/#img-error). It is complete, it has no natural size, and its box is empty.
        CHECK(prHtmlImageElementState(image) == PrDomImageState_Broken);
        CHECK(prHtmlImageElementComplete(image));
        CHECK(prHtmlImageElementNaturalWidth(image) == 0);
        CHECK(prCssElementGetBoundingClientRect(page.byId("i")).width == 0.0);
        // decode() of a broken request rejects with an EncodingError (html/#dom-img-decode).
        struct Settled {
            bool settled = false;
            bool rejected = false;
            bool released = false;
        } settled;
        PrHtmlPromise promise{
            .context = &settled,
            .settle = [](void* PR_NULLABLE context, PrStringView rejection) {
                Settled* s = static_cast<Settled*>(context);
                s->settled = true;
                s->rejected = rejection == "EncodingError";
            },
            .release = [](void* PR_NULLABLE context) { static_cast<Settled*>(context)->released = true; },
        };
        prHtmlImageElementDecode(image, &promise);
        // The promise settles in a task.
        CHECK(!settled.settled);
        while (page.runNextTask()) {
        }
        CHECK(settled.settled);
        CHECK(settled.rejected);
        CHECK(settled.released);
    }
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
}

TEST_CASE("an img's content takes the cap of its dynamic-range-limit and its image-rendering, as they change") {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    Array<uint8_t> red(4 * 2 * 4, 255);
    PrPixelView pixels{red.data(), 16, {4, 2}};
    size_t size = 0;
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
    Array<uint8_t> png(size);
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
    {
        Viewed page("<img id=i src=http://test/red.png style='dynamic-range-limit: standard'>", images, &png);
        PrDomAgent* agent = prHtmlPageAgent(page.page);
        page.fetcher.settle(agent);
        PrCssPresentation* presentation = prHtmlPagePresentation(page.page);
        auto limit = [&]() {
            page.frame();
            PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(page.byId("i")));
            PrLayoutContent content = prLayoutNodeContent(prCssPresentationTree(presentation), node);
            CHECK(content.kind == PrLayoutContentKind_Image);
            CHECK(verified(presentation));
            return content.limit;
        };
        setHeadroom(page.view, 4);
        CHECK(limit() == 1.0f);
        prDomElementSetAttribute(page.byId("i"), "style", "dynamic-range-limit: constrained");
        CHECK(limit() == 2.0f);
        prDomElementSetAttribute(page.byId("i"), "style", "");
        CHECK(limit() == 0.0f);
        // Half of no-limit is half the display's stops, so the cap follows the headroom.
        prDomElementSetAttribute(page.byId("i"), "style", "dynamic-range-limit: dynamic-range-limit-mix(standard 50%, no-limit 50%)");
        CHECK(limit() == doctest::Approx(2.0f));
        setHeadroom(page.view, 16);
        CHECK(limit() == doctest::Approx(4.0f));
        // image-rendering reaches the content in the same way.
        prDomElementSetAttribute(page.byId("i"), "style", "image-rendering: pixelated");
        limit();
        PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(page.byId("i")));
        PrLayoutContent content = prLayoutNodeContent(prCssPresentationTree(presentation), node);
        CHECK(content.rendering == PrLayoutImageRendering_Pixelated);
    }
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
}

TEST_CASE("an img is sized and drawn as its image's orientation displays it, unless image-orientation is none") {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    // Four by two pixels: a red column on the left, and blue elsewhere.
    Array<uint8_t> stored(4 * 2 * 4);
    for (uint32_t i = 0; i < 8; ++i) {
        bool red = i % 4 == 0;
        stored[i * 4] = red ? 255 : 0;
        stored[i * 4 + 2] = red ? 0 : 255;
        stored[i * 4 + 3] = 255;
    }
    PrPixelView pixels{stored.data(), 16, {4, 2}};
    size_t size = 0;
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
    Array<uint8_t> png(size);
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
    // A quarter turn clockwise displays it two by four, with the red row on top.
    Array<uint8_t> turned = withOrientation(png, 6);
    {
        Viewed page("<img id=i src=http://test/turned.png>", images, &turned);
        PrDomAgent* agent = prHtmlPageAgent(page.page);
        page.fetcher.settle(agent);
        PrCssPresentation* presentation = prHtmlPagePresentation(page.page);
        auto content = [&]() {
            page.frame();
            CHECK(verified(presentation));
            PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(page.byId("i")));
            return prLayoutNodeContent(prCssPresentationTree(presentation), node);
        };
        // The content is the stored image. It shows upright, as its orientation displays it.
        PrLayoutContent oriented = content();
        REQUIRE(oriented.kind == PrLayoutContentKind_Image);
        CHECK(oriented.upright);
        CHECK(prTextureSourceDesc(oriented.image)->extent.x == 4);
        CHECK(prTextureDescDisplayedExtent(prTextureSourceDesc(oriented.image)).x == 2);
        CHECK(prCssElementGetBoundingClientRect(page.byId("i")).width == 2.0);
        CHECK(prCssElementGetBoundingClientRect(page.byId("i")).height == 4.0);
        PrHtmlImageElement* img = prHtmlImageElementQuery(prDomElementAsEventTarget(page.byId("i")));
        REQUIRE(img != nullptr);
        CHECK(prHtmlImageElementNaturalWidth(img) == 2);

        prDomElementSetAttribute(page.byId("i"), "style", "image-orientation: none");
        PrLayoutContent unoriented = content();
        REQUIRE(unoriented.kind == PrLayoutContentKind_Image);
        CHECK(!unoriented.upright);
        CHECK(unoriented.image == oriented.image);
        CHECK(prCssElementGetBoundingClientRect(page.byId("i")).width == 4.0);
        CHECK(prCssElementGetBoundingClientRect(page.byId("i")).height == 2.0);

        prDomElementSetAttribute(page.byId("i"), "style", "");
        CHECK(content().image == oriented.image);
    }
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
}

TEST_CASE("a video without video data takes its poster's natural size, as displayed in the poster's orientation") {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    Array<uint8_t> stored(4 * 2 * 4, 255);
    PrPixelView pixels{stored.data(), 16, {4, 2}};
    size_t size = 0;
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
    Array<uint8_t> png(size);
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
    // A quarter turn clockwise displays the 4 by 2 poster as 2 by 4.
    Array<uint8_t> turned = withOrientation(png, 6);
    {
        Viewed page("<style>video { display: block }</style><video id=v poster=http://test/turned.png></video>", images, &turned);
        page.fetcher.settle(prHtmlPageAgent(page.page));
        page.frame();
        const DomElementState* state = page.byId("v")->state;
        REQUIRE(state != nullptr);
        REQUIRE(state->picture != nullptr);
        CHECK(prTextureSourceDesc(state->picture)->extent.x == 4);
        CHECK(state->naturalWidth == 2);
        CHECK(state->naturalHeight == 4);
        CHECK(prTextureSourceDesc(state->picture)->orientation ==
            (PrTextureOrientationFlag_Transpose | PrTextureOrientationFlag_FlipX));
        CHECK(prCssElementGetBoundingClientRect(page.byId("v")).width == 2.0);
        CHECK(prCssElementGetBoundingClientRect(page.byId("v")).height == 4.0);
    }
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
}

TEST_CASE("an img selects the source that matches, decodes and suits the display, and divides its size by its density") {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    Array<uint8_t> stored(4 * 2 * 4, 255);
    PrPixelView pixels{stored.data(), 16, {4, 2}};
    size_t size = 0;
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
    Array<uint8_t> png(size);
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
    {
        // A picture's source of a type that the codec does not decode is passed over for the next.
        Viewed page("<picture><source type=image/jxl srcset=http://test/a.jxl>"
            "<source srcset='http://test/one.png, http://test/two.png 2x'>"
            "<img id=p src=http://test/fallback.png></picture>"
            "<img id=w srcset='http://test/w400.png 400w, http://test/w800.png 800w'"
            " sizes='(max-width: 500px) 100vw, 50vw' src=http://test/src.png>", images, &png);
        auto image = [&](const char* id) {
            return prHtmlImageElementQuery(prDomElementAsEventTarget(page.byId(id)));
        };
        auto current = [&](const char* id) {
            PrStringView source = prHtmlImageElementCurrentSrc(image(id));
            return String(source);
        };
        CHECK(current("p") == "http://test/one.png");
        CHECK(prHtmlImageElementNaturalWidth(image("p")) == 4);
        // An 800px viewport sizes the image at half its width, which the 400w candidate fills at 1x.
        CHECK(current("w") == "http://test/w400.png");

        // At 2x, the 2x candidate is selected, and the image is half as large as its pixels.
        PrAppDisplay display = prAppDisplayDefault();
        display.pixelRatio = 2;
        prHtmlPageSetDisplay(page.page, &display);
        PrDomElement* source = prDomNodeFirstElementChild(prDomNodeParentNode(prDomElementAsNode(page.byId("p"))));
        source = prDomNodeNextElementSibling(prDomElementAsNode(source));
        prDomElementSetAttribute(source, "srcset", "http://test/one.png, http://test/two.png 2x");
        page.fetcher.settle(prHtmlPageAgent(page.page));
        CHECK(current("p") == "http://test/two.png");
        CHECK(prHtmlImageElementNaturalWidth(image("p")) == 2);
        CHECK(prHtmlImageElementNaturalHeight(image("p")) == 1);

        // A 400px viewport sizes the image at its whole width, which the 800w candidate fills at 2x.
        CHECK(prHtmlPageSetMediaFeature(page.page, PrCssDescriptor_MediaWidth, "400px"));
        prDomElementSetAttribute(page.byId("w"), "sizes", "(max-width: 500px) 100vw, 50vw");
        page.fetcher.settle(prHtmlPageAgent(page.page));
        CHECK(current("w") == "http://test/w800.png");
        CHECK(prHtmlImageElementNaturalWidth(image("w")) == 2);

        // Removing the source that the img selected passes over it, here to the img's own src.
        prDomNodeRemove(prDomElementAsNode(source));
        page.fetcher.settle(prHtmlPageAgent(page.page));
        CHECK(current("p") == "http://test/fallback.png");
        CHECK(prHtmlImageElementNaturalWidth(image("p")) == 4);
    }
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
}

TEST_CASE("a frame navigated to an image holds a media document whose img shows the image in its orientation") {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    Array<uint8_t> stored(4 * 2 * 4, 255);
    PrPixelView pixels{stored.data(), 16, {4, 2}};
    size_t size = 0;
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
    Array<uint8_t> png(size);
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
    Array<uint8_t> turned = withOrientation(png, 6);
    {
        // image-orientation does not inherit into the frame's document.
        Viewed page("<iframe id=f src=http://test/turned.png style='image-orientation: none'></iframe>", images, &turned);
        PrDomAgent* agent = prHtmlPageAgent(page.page);
        page.fetcher.settle(agent);
        PrHtmlElement* frame = prHtmlElementQuery(prDomElementAsEventTarget(page.byId("f")));
        REQUIRE(frame != nullptr);
        PrDomDocument* document = prHtmlWindowDocument(prHtmlElementContentWindow(frame));
        REQUIRE(document != nullptr);
        CHECK(!prDomDocumentQuirks(document));
        PrDomElement* body = prDomDocumentBody(document);
        REQUIRE(body != nullptr);
        PrDomElement* img = prDomNodeFirstElementChild(prDomElementAsNode(body));
        REQUIRE(img != nullptr);
        PrStringView source = prDomElementGetAttribute(img, "src");
        CHECK(source == "http://test/turned.png");
        PrHtmlImageElement* image = prHtmlImageElementQuery(prDomElementAsEventTarget(img));
        REQUIRE(image != nullptr);
        CHECK(prHtmlImageElementNaturalWidth(image) == 2);
        CHECK(prHtmlImageElementNaturalHeight(image) == 4);
    }
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
}

TEST_CASE("an object of an image type is replaced by its image, and shows its fallback content without one") {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    Array<uint8_t> red(4 * 2 * 4, 255);
    PrPixelView pixels{red.data(), 16, {4, 2}};
    size_t size = 0;
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
    Array<uint8_t> png(size);
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
    {
        Viewed page("<object id=o data=http://test/red.png><span id=f>fallback</span></object>", images, &png);
        PrDomAgent* agent = prHtmlPageAgent(page.page);
        PrCssPresentation* presentation = prHtmlPagePresentation(page.page);
        // Returns the kind of the object's box, and checks that a replaced box shows the image.
        auto kind = [&]() {
            page.fetcher.settle(agent);
            page.frame();
            CHECK(verified(presentation));
            PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(page.byId("o")));
            PrLayoutNodeKind found = prLayoutNodeKind(prCssPresentationTree(presentation), node);
            if (found == PrLayoutNodeKind_Replaced)
                CHECK(prLayoutNodeContent(prCssPresentationTree(presentation), node).kind == PrLayoutContentKind_Image);
            return found;
        };
        CHECK(kind() == PrLayoutNodeKind_Replaced);
        CHECK(prCssElementGetBoundingClientRect(page.byId("o")).width == 4.0);
        CHECK(prCssPresentationLayoutNode(presentation, prDomElementAsNode(page.byId("f"))) == kPrLayoutNodeNone);

        // Without data, the object represents its children.
        prDomElementSetAttribute(page.byId("o"), "data", "");
        CHECK(kind() == PrLayoutNodeKind_Element);
        CHECK(prCssPresentationLayoutNode(presentation, prDomElementAsNode(page.byId("f"))) != kPrLayoutNodeNone);

        prDomElementSetAttribute(page.byId("o"), "data", "http://test/red.png");
        CHECK(kind() == PrLayoutNodeKind_Replaced);
        CHECK(prCssPresentationLayoutNode(presentation, prDomElementAsNode(page.byId("f"))) == kPrLayoutNodeNone);
    }
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
}

TEST_CASE("an iframe, an embed and an object of a PDF show its pages in the PDF viewer, centered on gray") {
    // A page of 12 points is 16px, centered in the 40px frame inside the viewer's 12px gutter.
    const char* kCases[] = {
        "<iframe id=c src=http://test/a.pdf width=40 height=40></iframe>",
        "<embed id=c src=http://test/a.pdf width=40 height=40>",
        "<object id=c data=http://test/a.pdf width=40 height=40></object>",
    };
    String pdf = redPdf(1, 12, 12);
    for (const char* html : kCases) {
        CAPTURE(html);
        Viewed page(format("<style>body {{ margin: 0 }} iframe, embed, object {{ display: block; border: 0; "
            "width: 40px; height: 40px }}</style>{}", html), nullptr, &kHeld, true, "http://test/");
        page.answer("a.pdf", pdf.data(), "application/pdf");
        PrDomDocument* document = contentDocument(page, "c");
        CHECK(prDomDocumentContentType(document) == "text/html");
        CHECK(pdfPages(document) == 1);
        PrRawString title = prDomDocumentTitle(document);
        CHECK(prRawStringView(&title) == "a.pdf");
        prRawStringReset(&title);
        // The frame's viewer navigates as a top-level one does.
        PrHtmlPdfViewer* viewer = prHtmlWindowPdfViewer(prHtmlDocumentDefaultView(document));
        REQUIRE(viewer != nullptr);
        CHECK(prPdfDocumentPageCount(prHtmlPdfDocument(prHtmlPdfViewerPdf(viewer))) == 1);
        runFor(page, 100);
        Array<uint8_t> pixels = page.paint();
        CHECK(rgbAt(pixels, 20, 20) == 0xff0000);
        CHECK(rgbAt(pixels, 4, 20) == 0x525659);
        CHECK(rgbAt(pixels, 20, 4) == 0x525659);
    }
}

TEST_CASE("an embed shows what an object would, as an image or in its content navigable, and fires load for it") {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    Array<uint8_t> red(4 * 2 * 4, 255);
    PrPixelView pixels{red.data(), 16, {4, 2}};
    size_t size = 0;
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
    Array<uint8_t> png(size);
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
    String pdf = redPdf(1, 12, 12);
    {
        Viewed page("<embed id=h src=http://test/h.html><embed id=t src=http://test/t.txt>"
            "<embed id=i src=http://test/i.png><embed id=z src=http://test/z.zip>"
            "<embed id=b src=http://test/b.bin type=application/pdf><embed id=m src=http://test/m.html>"
            "<embed id=y src=http://test/y.html type=application/zip><embed id=n type=application/pdf>",
            images, &kHeld, true, "http://test/");
        PrCssPresentation* presentation = prHtmlPagePresentation(page.page);
        Heard heard[8];
        PrDomEventListener listeners[8];
        const char* ids[] = {"h", "t", "i", "z", "b", "m", "y", "n"};
        for (uint32_t k = 0; k < 8; ++k) {
            listeners[k] = recorder(&heard[k]);
            prDomEventTargetAddEventListener(prDomElementAsEventTarget(page.byId(ids[k])), "load", &listeners[k], nullptr);
        }
        runFor(page, 100);
        // An embed whose type attribute names a type that it would not show fetches nothing, and nor does one with only
        // a type.
        CHECK(page.fetcher.waiting() == 6);
        page.answer("h.html", "<p>HTML", "text/html");
        page.answer("t.txt", "text", "text/plain");
        REQUIRE(page.fetcher.respond("i.png", PrStringView{reinterpret_cast<const char*>(png.data()), png.count()},
            200, "image/png"));
        page.answer("z.zip", "PK", "application/zip");
        // The response's own type outweighs the type attribute's, which names no image.
        REQUIRE(page.fetcher.respond("b.bin", pdf.view(), 200, "application/octet-stream"));
        // A response that is not ok still shows.
        REQUIRE(page.fetcher.respond("m.html", "<p>Missing", 404, "text/html"));
        page.fetcher.settle(prHtmlPageAgent(page.page));
        runFor(page, 100);
        auto kind = [&](const char* id) {
            PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(page.byId(id)));
            return prLayoutNodeKind(prCssPresentationTree(presentation), node);
        };
        auto window = [&](const char* id) {
            return prHtmlElementContentWindow(prHtmlElementQuery(prDomElementAsEventTarget(page.byId(id))));
        };
        const char* navigated[] = {"h", "t", "m"};
        for (const char* id : navigated) {
            CAPTURE(id);
            CHECK(window(id) != nullptr);
            CHECK(kind(id) == PrLayoutNodeKind_Replaced);
        }
        CHECK(window("i") == nullptr);
        CHECK(kind("i") == PrLayoutNodeKind_Replaced);
        CHECK(prCssElementGetBoundingClientRect(page.byId("i")).width == 4.0);
        const char* nothing[] = {"z", "b", "y", "n"};
        for (const char* id : nothing) {
            CAPTURE(id);
            CHECK(window(id) == nullptr);
            CHECK(kind(id) != PrLayoutNodeKind_Replaced);
        }
        // What shows fires load once, and what does not fires nothing.
        uint32_t loads[] = {1, 1, 1, 0, 0, 1, 0, 0};
        for (uint32_t k = 0; k < 8; ++k) {
            CAPTURE(ids[k]);
            CHECK(heard[k].types.count() == loads[k]);
        }

        // An embed without a src or a type unloads its content.
        prDomElementRemoveAttribute(page.byId("h"), "src");
        prDomElementRemoveAttribute(page.byId("i"), "src");
        runFor(page, 100);
        CHECK(kind("h") != PrLayoutNodeKind_Replaced);
        CHECK(kind("i") != PrLayoutNodeKind_Replaced);
    }
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
}

TEST_CASE("an embed loads once it is rendered, and inside an object once the object shows its fallback content") {
    Viewed page("<embed id=h src=http://test/h.html style='display: none'>"
        "<object id=o data=http://test/o.zip><embed id=f src=http://test/f.html></object>",
        nullptr, &kHeld, true, "http://test/");
    runFor(page, 100);
    // Neither embed fetches: one is not rendered, and the other's object has yet to fall back.
    CHECK(page.fetcher.waiting() == 1);
    page.answer("o.zip", "PK", "application/zip");
    runFor(page, 100);
    page.answer("f.html", "<p>Fallback", "text/html");
    auto window = [&](const char* id) {
        return prHtmlElementContentWindow(prHtmlElementQuery(prDomElementAsEventTarget(page.byId(id))));
    };
    runFor(page, 100);
    CHECK(window("f") != nullptr);
    CHECK(window("h") == nullptr);

    prDomElementRemoveAttribute(page.byId("h"), "style");
    runFor(page, 100);
    page.answer("h.html", "<p>Shown", "text/html");
    runFor(page, 100);
    CHECK(window("h") != nullptr);
}

TEST_CASE("a navigation to a PDF shows the viewer's document of an opaque origin, which draws the pages near the view") {
    Viewed page("<p>before", nullptr, &kHeld, true, "http://test/");
    // The view is 40px tall, and wide enough for its scrollbar beside a page's width and its gutters.
    prHtmlViewSetViewport(page.view, PrVec2{64, 40});
    PrHtmlPage* viewerPage = page.page;
    String pdf = redPdf(12, 12, 12);
    PrHtmlResponseHeaders headers{.contentType = "application/pdf"};
    REQUIRE(prHtmlPageLoad(viewerPage, pdf.view(), "http://test/doc.pdf", &headers) == PrStatus_Ok);
    PrHtmlWindow* window = prHtmlPageWindow(viewerPage);
    PrDomDocument* document = prHtmlWindowDocument(window);
    CHECK(prDomDocumentContentType(document) == "text/html");
    PrRawString origin = prHtmlWindowOrigin(window);
    CHECK(prRawStringView(&origin) == "null");
    prRawStringReset(&origin);
    CHECK(pdfPages(document) == 12);
    runFor(page, 100);
    PrDomRect first = prCssElementGetBoundingClientRect(pdfPage(document, 0));
    CHECK(first.y == 12.0);
    CHECK(first.width == 16.0);
    CHECK(first.height == 16.0);
    CHECK(rgbAt(page.paint(), uint32_t(first.x + 8), 20) == 0xff0000);

    // Each page is 16px and 12px from the next, in a view 40px tall: the pages within a view's height of it have
    // painters, and those past them do not.
    PrCssPresentation* presentation = prHtmlPagePresentation(viewerPage);
    auto drawn = [&](uint32_t index) {
        PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(pdfPage(document, index)));
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        REQUIRE(prLayoutNodeKind(tree, node) == PrLayoutNodeKind_Replaced);
        return prLayoutNodeContent(tree, node).kind == PrLayoutContentKind_Painter;
    };
    CHECK(drawn(0));
    CHECK(drawn(1));
    CHECK_FALSE(drawn(11));

    // Scrolled to the end, the last pages are drawn, and the first are not.
    PrCssScrollToOptions end{.hasTop = true, .behavior = PrCssScrollBehavior_Instant, .top = 10000};
    prHtmlWindowScroll(window, &end);
    runFor(page, 100);
    CHECK_FALSE(drawn(0));
    CHECK(drawn(11));

    // The structure names each page as a region.
    PrSemanticTree* structure = prSemanticTreeCreate(nullptr);
    prHtmlSemanticsAppend(viewerPage, structure, kPrSemanticRoot, 0);
    PrRawString dump = prSemanticTreeDump(structure);
    CHECK(prStringContains(prRawStringView(&dump), "Page 12"));
    prRawStringReset(&dump);
    prSemanticTreeDestroy(structure);
}

TEST_CASE("a PDF viewer's semantics are its PDF's structure, each page where its embed shows it") {
    Viewed page("<p>before", nullptr, &kHeld, true, "http://test/");
    prHtmlViewSetViewport(page.view, PrVec2{400, 200});
    // Two tagged pages of 150 points: a heading and a paragraph on the first, a paragraph on the second.
    String first = "/H1 << /MCID 0 >> BDC BT /F 10 Tf 10 130 Td (Title) Tj ET EMC "
        "/P << /MCID 1 >> BDC BT /F 10 Tf 10 110 Td (Body) Tj ET EMC";
    String second = "/P << /MCID 0 >> BDC BT /F 10 Tf 10 130 Td (Later) Tj ET EMC";
    String pdf = format("%PDF-1.7\n1 0 obj\n<< /Type /Catalog /Pages 2 0 R /StructTreeRoot 6 0 R /Lang (en) >>\nendobj\n"
        "2 0 obj\n<< /Type /Pages /Kids [3 0 R 10 0 R] /Count 2 >>\nendobj\n"
        "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 150 150] /Contents 4 0 R "
        "/Resources << /Font << /F 5 0 R >> >> /StructParents 0 >>\nendobj\n"
        "4 0 obj\n<< /Length {} >>\nstream\n{}\nendstream\nendobj\n"
        "5 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Courier >>\nendobj\n"
        "6 0 obj\n<< /Type /StructTreeRoot /K [7 0 R 8 0 R 9 0 R] >>\nendobj\n"
        "7 0 obj\n<< /Type /StructElem /S /H1 /P 6 0 R /Pg 3 0 R /K 0 >>\nendobj\n"
        "8 0 obj\n<< /Type /StructElem /S /P /P 6 0 R /Pg 3 0 R /K 1 >>\nendobj\n"
        "9 0 obj\n<< /Type /StructElem /S /P /P 6 0 R /Pg 10 0 R /K 0 >>\nendobj\n"
        "10 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 150 150] /Contents 11 0 R "
        "/Resources << /Font << /F 5 0 R >> >> /StructParents 1 >>\nendobj\n"
        "11 0 obj\n<< /Length {} >>\nstream\n{}\nendstream\nendobj\n"
        "trailer\n<< /Root 1 0 R >>\n%%EOF\n", first.count(), first, second.count(), second);
    PrHtmlResponseHeaders headers{.contentType = "application/pdf"};
    REQUIRE(prHtmlPageLoad(page.page, pdf.view(), "http://test/doc.pdf", &headers) == PrStatus_Ok);
    runFor(page, 100);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page.page));
    PrDomRect box = prCssElementGetBoundingClientRect(pdfPage(document, 0));
    double scale = box.width / 150;

    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    prHtmlSemanticsAppend(page.page, tree, kPrSemanticRoot, PrHtmlSemanticsFlag_Bounds);
    // The first page shows, and is read; the second, below the view, is not.
    PrRawString out = prRawStringEmpty();
    PrSemanticWriteDesc desc{.root = kPrSemanticRoot, .flags = 0};
    prSemanticTreeWriteOutline(tree, &desc, &out);
    String outline(prRawStringView(&out));
    prRawStringReset(&out);
    CHECK(prStringStartsWith(outline.view(), "document\n  document "));
    CHECK(prStringContains(outline.view(), "\n    heading 1\n      \"Title\"\n    paragraph\n      \"Body\"\n    paragraph\n"));
    CHECK(!prStringContains(outline.view(), "Later"));
    // The heading shows where its text does on its page: 20 points from the page's top, at the page's scale.
    PrSemanticNode heading = kPrSemanticNodeNone;
    PrSemanticQuery query{.role = PrSemanticRole_Heading};
    REQUIRE(prSemanticTreeFind(tree, kPrSemanticRoot, &query, &heading) == 1);
    PrSemanticItem title = prSemanticTreeItem(tree, heading, 0);
    // The heading's line ends with it, which its text shows as a space.
    CHECK(title.text == "Title ");
    CHECK(title.bounds.left == doctest::Approx(box.x + 10 * scale).epsilon(0.01));
    CHECK(title.bounds.bottom > float(box.y + 10 * scale));
    CHECK(title.bounds.top < float(box.y + 25 * scale));
    // The document is the scope of the PDF's keys, and takes its language.
    PrSemanticNodeDesc scope = prSemanticTreeNodeDesc(tree, 1);
    CHECK(scope.scope);
    CHECK(scope.language == "en");
    CHECK(prSemanticTreeNodeAt(tree, 0, PrVec2{title.bounds.left + 1, title.bounds.top + 1}) == heading);
    prSemanticTreeDestroy(tree);
}

TEST_CASE("a PDF viewer scrolls to the page that its URL's fragment names") {
    Viewed page("<p>before", nullptr, &kHeld, true, "http://test/");
    prHtmlViewSetViewport(page.view, PrVec2{64, 40});
    String pdf = redPdf(6, 12, 12);
    PrHtmlResponseHeaders headers{.contentType = "application/pdf"};
    REQUIRE(prHtmlPageLoad(page.page, pdf.view(), "http://test/doc.pdf#zoom=50&page=3", &headers) == PrStatus_Ok);
    runFor(page, 100);
    PrHtmlWindow* window = prHtmlPageWindow(page.page);
    uint32_t x = uint32_t(prCssElementGetBoundingClientRect(pdfPage(prHtmlWindowDocument(window), 0)).x + 8);
    // The third page begins 12px below the top of the document and two pages and their gaps of 28px each, and shows at
    // the top of the view.
    CHECK(prHtmlWindowScrollY(window) == 68.0);
    CHECK(rgbAt(page.paint(), x, 4) == 0xff0000);

    // A fragment navigation to another page scrolls to it.
    CHECK(prHtmlWindowSetLocation(window, window, PrUrlComponent_Hash, "page=2", PrHtmlHistoryHandling_Push) ==
        PrStatus_Ok);
    runFor(page, 100);
    // The second page is blue in its lower half.
    CHECK(prHtmlWindowScrollY(window) == 40.0);
    CHECK(rgbAt(page.paint(), x, 14) == 0x0000ff);

    // A page past the last names none.
    CHECK(prHtmlWindowSetLocation(window, window, PrUrlComponent_Hash, "page=7", PrHtmlHistoryHandling_Push) ==
        PrStatus_Ok);
    runFor(page, 100);
    CHECK(prHtmlWindowScrollY(window) == 40.0);
}

TEST_CASE("a PDF viewer finds the page most in view as its document scrolls, and goes to a page") {
    Viewed page("<p>before", nullptr, &kHeld, true, "http://test/");
    CHECK(prHtmlWindowPdfViewer(prHtmlPageWindow(page.page)) == nullptr);
    // Each page is 16px and 12px from the next, in a view 40px tall: page i spans 12 + 28i to 28 + 28i.
    prHtmlViewSetViewport(page.view, PrVec2{64, 40});
    String pdf = redPdf(12, 12, 12);
    PrHtmlResponseHeaders headers{.contentType = "application/pdf"};
    REQUIRE(prHtmlPageLoad(page.page, pdf.view(), "http://test/doc.pdf", &headers) == PrStatus_Ok);
    runFor(page, 100);
    PrHtmlWindow* window = prHtmlPageWindow(page.page);
    PrHtmlPdfViewer* viewer = prHtmlWindowPdfViewer(window);
    REQUIRE(viewer != nullptr);
    CHECK(prPdfDocumentPageCount(prHtmlPdfDocument(prHtmlPdfViewerPdf(viewer))) == 12);
    CHECK(prHtmlPdfViewerCurrentPage(viewer) == 0);

    // At 100, the fourth page shows its last 12px, and the fifth shows whole, which makes it current.
    auto scrollTo = [&](double top) {
        PrCssScrollToOptions options{.hasTop = true, .behavior = PrCssScrollBehavior_Instant, .top = top};
        prHtmlWindowScroll(window, &options);
        runFor(page, 100);
    };
    scrollTo(100);
    CHECK(prHtmlPdfViewerCurrentPage(viewer) == 4);
    // At 116, the fifth page still shows whole, which keeps it current.
    scrollTo(116);
    CHECK(prHtmlPdfViewerCurrentPage(viewer) == 4);
    // At 130, the fifth shows 10px and the sixth all 16.
    scrollTo(130);
    CHECK(prHtmlPdfViewerCurrentPage(viewer) == 5);
    // At 165, the sixth shows its last 3px and the seventh shows whole.
    scrollTo(165);
    CHECK(prHtmlPdfViewerCurrentPage(viewer) == 6);

    // Going to a page shows its top at the top of the view, and makes it current.
    prHtmlPdfViewerGoToPage(viewer, 9);
    CHECK(prHtmlWindowScrollY(window) == 264.0);
    CHECK(prHtmlPdfViewerCurrentPage(viewer) == 9);
    runFor(page, 100);
    CHECK(prHtmlPdfViewerCurrentPage(viewer) == 9);
    // The last page cannot reach the top, since the document scrolls no further, and it stays current while it shows
    // whole.
    prHtmlPdfViewerGoToPage(viewer, 11);
    CHECK(prHtmlWindowScrollY(window) == 308.0);
    runFor(page, 100);
    CHECK(prHtmlPdfViewerCurrentPage(viewer) == 11);
    // A fragment that names a page makes it current too.
    CHECK(prHtmlWindowSetLocation(window, window, PrUrlComponent_Hash, "page=3", PrHtmlHistoryHandling_Push) ==
        PrStatus_Ok);
    runFor(page, 100);
    CHECK(prHtmlWindowScrollY(window) == 68.0);
    CHECK(prHtmlPdfViewerCurrentPage(viewer) == 2);
}

TEST_CASE("a PDF viewer goes to the destinations of its PDF's outline") {
    Viewed page("<p>before", nullptr, &kHeld, true, "http://test/");
    prHtmlViewSetViewport(page.view, PrVec2{64, 40});
    // Three pages of 12 points, shown at 16px: an item that fits the second page's width at 6 points from its top, and
    // one that goes to the third page and keeps the left and the top.
    String pdf = "%PDF-1.7\n1 0 obj\n<< /Type /Catalog /Pages 2 0 R /Outlines 6 0 R >>\nendobj\n"
        "2 0 obj\n<< /Type /Pages /Kids [3 0 R 4 0 R 5 0 R] /Count 3 /MediaBox [0 0 12 12] >>\nendobj\n"
        "3 0 obj\n<< /Type /Page /Parent 2 0 R >>\nendobj\n"
        "4 0 obj\n<< /Type /Page /Parent 2 0 R >>\nendobj\n"
        "5 0 obj\n<< /Type /Page /Parent 2 0 R >>\nendobj\n"
        "6 0 obj\n<< /Type /Outlines /First 7 0 R /Last 8 0 R /Count 2 >>\nendobj\n"
        "7 0 obj\n<< /Title (Second) /Parent 6 0 R /Next 8 0 R /Dest [4 0 R /FitH 6] >>\nendobj\n"
        "8 0 obj\n<< /Title (Third) /Parent 6 0 R /Prev 7 0 R /Dest [5 0 R /XYZ null null 0] >>\nendobj\n"
        "trailer\n<< /Root 1 0 R >>\n%%EOF\n";
    PrHtmlResponseHeaders headers{.contentType = "application/pdf"};
    REQUIRE(prHtmlPageLoad(page.page, pdf.view(), "http://test/doc.pdf", &headers) == PrStatus_Ok);
    runFor(page, 100);
    PrHtmlWindow* window = prHtmlPageWindow(page.page);
    PrHtmlPdfViewer* viewer = prHtmlWindowPdfViewer(window);
    REQUIRE(viewer != nullptr);
    const PrPdfDocument* document = prHtmlPdfDocument(prHtmlPdfViewerPdf(viewer));
    uint32_t count = 0;
    const PrPdfOutlineItem* items = prPdfDocumentOutline(document, &count);
    REQUIRE(count == 2);
    CHECK(items[0].title == "Second");
    // The second page starts at 40px, and 6 points below its top are 8px.
    prHtmlPdfViewerGoTo(viewer, &items[0].action.destination);
    CHECK(prHtmlWindowScrollY(window) == 48.0);
    CHECK(prHtmlPdfViewerCurrentPage(viewer) == 1);
    CHECK(prPdfDocumentOutlineItemAt(document, prHtmlPdfViewerCurrentPage(viewer)) == 0);
    // The third page's top, which the document scrolls only as far as it can toward.
    prHtmlPdfViewerGoTo(viewer, &items[1].action.destination);
    CHECK(prHtmlWindowScrollY(window) == 56.0);
    CHECK(prHtmlPdfViewerCurrentPage(viewer) == 2);
    CHECK(prPdfDocumentOutlineItemAt(document, 2) == 1);
}

TEST_CASE("a PDF keeps the recordings of the thumbnails asked for most recently, as many as it bounds them to") {
    Viewed page("<p>before", nullptr, &kHeld, true, "http://test/");
    prHtmlViewSetViewport(page.view, PrVec2{64, 40});
    uint32_t pages = kPrHtmlPdfThumbnails + 6;
    String pdf = redPdf(pages, 12, 12);
    PrHtmlResponseHeaders headers{.contentType = "application/pdf"};
    REQUIRE(prHtmlPageLoad(page.page, pdf.view(), "http://test/doc.pdf", &headers) == PrStatus_Ok);
    runFor(page, 100);
    PrHtmlPdfViewer* viewer = prHtmlWindowPdfViewer(prHtmlPageWindow(page.page));
    REQUIRE(viewer != nullptr);
    PrHtmlPdf* shown = prHtmlPdfViewerPdf(viewer);
    // A host holds the PDF for as long as it shows its thumbnails.
    prHtmlPdfRetain(shown);
    bool current = true;
    CHECK(prHtmlPdfThumbnail(shown, 0, &current) == nullptr);
    CHECK_FALSE(current);
    // A drawn thumbnail is current, and draws the page: red, the second's lower half blue.
    prHtmlPdfThumbnailDraw(shown, 1);
    PrDrawList* second = prHtmlPdfThumbnail(shown, 1, &current);
    REQUIRE(second != nullptr);
    CHECK(current);
    CHECK(prDrawListBounds(second).right == doctest::Approx(12));
    prDrawListRelease(second);

    // Past the bound, the thumbnail asked for least recently goes first: the first page's, and not the second's, which
    // was asked for again once the PDF kept as many as it bounds them to.
    for (uint32_t i = 0; i < pages; ++i) {
        prHtmlPdfThumbnailDraw(shown, i);
        if (i == kPrHtmlPdfThumbnails - 1) {
            prDrawListRelease(prHtmlPdfThumbnail(shown, 1, &current));
            CHECK(current);
        }
    }
    uint32_t kept = 0;
    for (uint32_t i = 0; i < pages; ++i) {
        PrDrawList* recording = prHtmlPdfThumbnail(shown, i, &current);
        kept += recording != nullptr ? 1 : 0;
        prDrawListRelease(recording);
    }
    CHECK(kept == kPrHtmlPdfThumbnails);
    CHECK(prHtmlPdfThumbnail(shown, 0, &current) == nullptr);
    second = prHtmlPdfThumbnail(shown, 1, &current);
    CHECK(second != nullptr);
    prDrawListRelease(second);

    // The PDF outlives its viewer's document for its host.
    PrHtmlResponseHeaders html{.contentType = "text/html"};
    REQUIRE(prHtmlPageLoad(page.page, "<p>after", "http://test/after.html", &html) == PrStatus_Ok);
    runFor(page, 100);
    CHECK(prHtmlWindowPdfViewer(prHtmlPageWindow(page.page)) == nullptr);
    second = prHtmlPdfThumbnail(shown, 1, &current);
    CHECK(second != nullptr);
    prDrawListRelease(second);
    prHtmlPdfRelease(shown);
}

TEST_CASE("a PDF viewer selects its pages' text with the pointer, highlights what it selects, and copies it") {
    // An application whose clipboard is a string.
    static String clipboard;
    static PrApp app;
    app = PrApp{};
    app.dataWriteFn = [](PrApp*, PrAppDataSource, const PrAppDataContent* content) -> PrStatus {
        clipboard = String(content->text);
        return PrStatus_Ok;
    };
    app.cancelFn = [](PrApp*, void* PR_NULLABLE) {};
    PrAppWindow window{};
    window.appFn = [](const PrAppWindow*) -> PrApp* { return &app; };
    window.requestFrameFn = [](PrAppWindow*) {};
    // A page of 150 points whose two lines of Courier, 6 points to the character, start at 10 points from its left.
    String content = "BT /F 10 Tf 10 130 Td (Hello world) Tj ET BT /F 10 Tf 10 118 Td (second line) Tj ET";
    String pdf = format("%PDF-1.7\n1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n"
        "2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n"
        "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 150 150] /Contents 4 0 R "
        "/Resources << /Font << /F 5 0 R >> >> >>\nendobj\n"
        "4 0 obj\n<< /Length {} >>\nstream\n{}\nendstream\nendobj\n"
        "5 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Courier >>\nendobj\n"
        "trailer\n<< /Root 1 0 R >>\n%%EOF\n", content.count(), content);
    Viewed page("<style>body { margin: 0 } iframe { display: block; border: 0; width: 300px; height: 300px }</style>"
        "<iframe id=c src=http://test/a.pdf></iframe>", nullptr, &kHeld, true, "http://test/");
    prHtmlViewSetWindow(page.view, &window);
    page.answer("a.pdf", pdf.data(), "application/pdf");
    runFor(page, 100);
    PrDomDocument* document = contentDocument(page, "c");
    PrDomRect box = prCssElementGetBoundingClientRect(pdfPage(document, 0));
    double scale = box.width / 150;
    // The point (x, y) of the page, in points from its top left, in the view.
    auto at = [&](double x, double y) { return PrVec2{float(box.x + x * scale), float(box.y + y * scale)}; };
    auto press = [&](PrVec2 point, uint32_t clicks, PrVec2 to) {
        PrAppEvent event{.kind = PrAppEventKind_PointerMove, .pointer = {.position = point}};
        page.input(event);
        page.frame();
        event.kind = PrAppEventKind_PointerDown;
        event.pointer.clicks = clicks;
        page.input(event);
        event.kind = PrAppEventKind_PointerMove;
        event.pointer.position = to;
        page.input(event);
        event.kind = PrAppEventKind_PointerUp;
        page.input(event);
    };
    auto command = [&](PrAppKey key) {
        PrAppEvent event{.kind = PrAppEventKind_KeyDown, .modifiers = PrAppModifierFlag_Super, .keyboard = {.key = key}};
        page.input(event);
        event.kind = PrAppEventKind_KeyUp;
        page.input(event);
    };

    // A double press selects the word under it, which a copy writes, and which shows highlighted. The highlight lies
    // above the o of world, which is no taller than an x.
    press(at(58, 17), 1, at(58, 17));
    press(at(58, 17), 2, at(58, 17));
    command('C');
    CHECK(clipboard == "world");
    runFor(page, 100);
    // The 40 by 40 pixels of the view from the point (40, 0) of the page.
    PrVec2 corner = at(40, 0);
    auto paint = [&] {
        PrDrawList* list = prDrawListCreate();
        prHtmlViewFlush(page.view);
        prLayoutCompositorPlay(page.compositor, 0, prAffine2Translate(PrVec2{-corner.x, -corner.y}), list);
        Array<uint8_t> drawn = presentation(list);
        prDrawListRelease(list);
        return drawn;
    };
    auto shown = [&](const Array<uint8_t>& pixels, PrVec2 point) {
        return rgbAt(pixels, uint32_t(point.x - corner.x), uint32_t(point.y - corner.y));
    };
    Array<uint8_t> pixels = paint();
    CHECK(shown(pixels, at(55, 14)) == 0xb3d7ff);
    CHECK(shown(pixels, at(42, 14)) == 0xffffff);

    // A drag selects from where it starts to where it ends, across the lines.
    press(at(10.5, 17), 1, at(46, 29));
    command('C');
    CHECK(clipboard == "Hello world\nsecond");

    // A press beside the page empties the selection, which copies nothing, and select-all selects the page's text.
    clipboard = String("kept");
    press(PrVec2{float(box.x - 5), float(box.y + 5)}, 1, PrVec2{float(box.x - 5), float(box.y + 5)});
    command('C');
    CHECK(clipboard == "kept");
    runFor(page, 100);
    CHECK(shown(paint(), at(55, 14)) == 0xffffff);
    command('A');
    command('C');
    CHECK(clipboard == "Hello world\nsecond line");
    prHtmlViewSetWindow(page.view, nullptr);
}

TEST_CASE("a PDF that does not read shows the viewer's error document") {
    Viewed page("<iframe id=c src=http://test/bad.pdf></iframe>", nullptr, &kHeld, true, "http://test/");
    page.answer("bad.pdf", "This is not a PDF.", "application/pdf");
    PrDomDocument* document = contentDocument(page, "c");
    CHECK(pdfPages(document) == 0);
    PrDomElement* body = prDomDocumentBody(document);
    REQUIRE(body != nullptr);
    PrRawString text = prDomNodeTextContent(prDomElementAsNode(body));
    CHECK(prStringContains(prRawStringView(&text), "cannot be shown"));
    prRawStringReset(&text);
}

TEST_CASE("a sandboxed document shows no PDF: its navigable shows an error, an object its fallback, an embed nothing") {
    Viewed page("<iframe id=c sandbox src=http://test/a.pdf></iframe>"
        "<iframe id=s sandbox=allow-same-origin srcdoc='<object id=o data=http://test/b.pdf>Fallback</object>"
        "<embed id=e src=http://test/b.pdf><object id=h data=http://test/h.html></object>'></iframe>",
        nullptr, &kHeld, true, "http://test/");
    String pdf = redPdf(1, 12, 12);
    page.answer("a.pdf", pdf.data(), "application/pdf");
    PrDomDocument* viewer = contentDocument(page, "c");
    CHECK(pdfPages(viewer) == 0);
    PrRawString text = prDomNodeTextContent(prDomElementAsNode(prDomDocumentBody(viewer)));
    CHECK(prStringContains(prRawStringView(&text), "sandboxed"));
    prRawStringReset(&text);

    runFor(page, 100);
    page.answer("b.pdf", pdf.data(), "application/pdf");
    page.answer("b.pdf", pdf.data(), "application/pdf");
    page.answer("h.html", "<p>HTML", "text/html");
    runFor(page, 100);
    PrDomNode* inner = prDomDocumentAsNode(contentDocument(page, "s"));
    auto window = [&](const char* id) {
        PrDomElement* element = prDomNodeGetElementById(inner, id);
        REQUIRE(element != nullptr);
        return prHtmlElementContentWindow(prHtmlElementQuery(prDomElementAsEventTarget(element)));
    };
    CHECK(window("o") == nullptr);
    CHECK(window("e") == nullptr);
    // A document of another type still shows.
    CHECK(window("h") != nullptr);
}

TEST_CASE("an embed whose src is not of a fetch scheme fetches nothing and fires no load") {
    Viewed page("<embed id=j src='javascript:\"foo\"'><embed id=n src=nonsense:x><embed id=f src=http://test/f>",
        nullptr, &kHeld, true, "http://test/");
    Heard heard;
    PrDomEventListener listener = recorder(&heard);
    const char* ids[] = {"j", "n", "f"};
    for (const char* id : ids)
        prDomEventTargetAddEventListener(prDomElementAsEventTarget(page.byId(id)), "load", &listener, nullptr);
    runFor(page, 100);
    // Only the embed of http fetches, and its network error fires load.
    REQUIRE(page.fetcher.waiting() == 1);
    page.fetcher.failTo(page.fetcher.held[0]);
    page.fetcher.settle(prHtmlPageAgent(page.page));
    runFor(page, 100);
    CHECK(heard.types.count() == 1);
}

TEST_CASE("an svg element in HTML is a replaced box that draws its content, again when its box is resized") {
    Viewed page("<style>body { margin: 0 } svg { display: block }</style>"
        "<svg id=s width=20 height=10 viewBox='0 0 20 10'><rect id=r width=10 height=10 fill=red /></svg>"
        "<div style='width: 30px'><svg id=p width=50% height=4></svg></div>");
    PrCssPresentation* presentation = prHtmlPagePresentation(page.page);
    auto drawn = [&]() {
        page.frame();
        // A resized box draws its svg again, which the next update records.
        page.frame();
        CHECK(verified(presentation));
        PrDrawList* list = prDrawListCreate();
        prHtmlViewFlush(page.view);
        prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
        Array<uint8_t> pixels = ::presentation(list);
        prDrawListRelease(list);
        return pixels;
    };
    Array<uint8_t> pixels = drawn();
    PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(page.byId("s")));
    CHECK(prLayoutNodeKind(prCssPresentationTree(presentation), node) == PrLayoutNodeKind_Replaced);
    CHECK(prCssElementGetBoundingClientRect(page.byId("s")).width == 20.0);
    CHECK(prCssElementGetBoundingClientRect(page.byId("s")).height == 10.0);
    // The width attribute is the CSS width, so a percentage is of the containing block.
    CHECK(prCssElementGetBoundingClientRect(page.byId("p")).width == 15.0);
    CHECK(redAt(pixels, 5, 5) == 255);
    CHECK(redAt(pixels, 15, 5) == 0);

    // The viewBox scales the content to the box that CSS gives the element.
    prDomElementSetAttribute(page.byId("s"), "style", "width: 40px; height: 20px");
    pixels = drawn();
    CHECK(redAt(pixels, 15, 15) == 255);
    CHECK(redAt(pixels, 25, 15) == 0);

    // A change within the svg element draws it again.
    prDomElementSetAttribute(page.byId("r"), "fill", "blue");
    pixels = drawn();
    CHECK(redAt(pixels, 15, 15) == 0);
}

TEST_CASE("a change within an svg element builds again only the nodes of its SVG tree that it reaches") {
    ViewedSvg page("<svg width=40 height=40><g id=g><rect id=a width=10 height=10 fill=red />"
        "<rect id=b x=20 width=10 height=10 fill=red /></g><g id=more></g></svg>");
    CHECK(rgbAt(page.paint(), 5, 5) == 0xff0000);

    // A shape's paint builds the shape alone.
    page.set("a", "fill", "blue");
    CHECK(page.update() == 1);
    CHECK(rgbAt(page.paint(), 5, 5) == 0x0000ff);
    CHECK(rgbAt(page.paint(), 25, 5) == 0xff0000);

    // A group's transform is read again in place, and its children are kept.
    page.set("g", "transform", "translate(0 20)");
    CHECK(page.update() == 0);
    CHECK(rgbAt(page.paint(), 5, 25) == 0x0000ff);
    CHECK(rgbAt(page.paint(), 5, 5) == 0);

    // A child that enters builds alone, and one that leaves builds nothing.
    prHtmlSetInnerHtml(page.node("more"), "<circle cx=35 cy=5 r=4 fill=lime />");
    CHECK(page.update() == 1);
    CHECK(rgbAt(page.paint(), 35, 5) == 0x00ff00);
    REQUIRE(prDomNodeRemoveChild(page.node("g"), page.node("b")) == PrStatus_Ok);
    CHECK(page.update() == 0);
    CHECK(rgbAt(page.paint(), 25, 25) == 0);

    // A shape that stops rendering leaves, and comes back in its place.
    page.set("a", "style", "display: none");
    CHECK(page.update() == 0);
    CHECK(rgbAt(page.paint(), 5, 25) == 0);
    page.set("a", "style", "");
    CHECK(page.update() == 1);
    CHECK(rgbAt(page.paint(), 5, 25) == 0x0000ff);

    // A rule that a class decides reaches the shapes whose styles it changes.
    prHtmlSetInnerHtml(page.node("more"), "<style>.on rect { fill: lime }</style>");
    page.update();
    page.set("g", "class", "on");
    CHECK(page.update() == 1);
    CHECK(rgbAt(page.paint(), 5, 25) == 0x00ff00);
}

TEST_CASE("an animated attribute that is not a CSS property draws again, in the element and its use instances") {
    ViewedSvg page("<svg id=s width=40 height=40><polygon id=p points='0,0 10,0 10,10 0,10' fill=blue>"
        "<set attributeName=points to='0,0 20,0 20,10 0,10' begin=1s fill=freeze /></polygon>"
        "<use href='#p' y=20 /></svg>");
    CHECK(rgbAt(page.paint(), 15, 5) == 0);
    CHECK(rgbAt(page.paint(), 15, 25) == 0);

    page.seek("s", 2);
    Array<uint8_t> pixels = page.paint();
    CHECK(rgbAt(pixels, 15, 5) == 0x0000ff);
    CHECK(rgbAt(pixels, 15, 25) == 0x0000ff);
}

TEST_CASE("an event at a use's instance begins the animations that listen at its original, its use and their ancestors") {
    ViewedSvg page("<svg id=s width=200 height=40><defs><rect id=r width=10 height=10 fill=red>"
        "<set attributeName=fill begin=mouseover end=mouseout to=blue /></rect></defs><g id=g><use id=u href='#r' /></g>"
        "<rect id=byUse x=20 width=10 height=10 fill=red><set attributeName=fill begin=u.mouseover to=blue /></rect>"
        "<rect id=byGroup x=40 width=10 height=10 fill=red><set attributeName=fill begin=g.mouseover to=blue />"
        "</rect></svg>");
    CHECK(rgbAt(page.paint(), 5, 5) == 0xff0000);
    // The move fires its events as the view updates, and the next rendering update samples the animations.
    auto moveTo = [&](PrVec2 point) {
        PrAppEvent move{.kind = PrAppEventKind_PointerMove, .pointer = {.position = point}};
        page.input(move);
        page.update();
        page.run(50);
    };
    moveTo(PrVec2{5, 5});
    Array<uint8_t> pixels = page.paint();
    CHECK(rgbAt(pixels, 5, 5) == 0x0000ff);
    CHECK(rgbAt(pixels, 25, 5) == 0x0000ff);
    CHECK(rgbAt(pixels, 45, 5) == 0x0000ff);

    // The pointer leaving the instance ends the animation at the original.
    moveTo(PrVec2{100, 30});
    CHECK(rgbAt(page.paint(), 5, 5) == 0xff0000);
}

TEST_CASE("an animation to inherit, sampled as its document loads before any style, reads the parent's once known") {
    ViewedSvg page("<svg id=s width=40 height=40><g fill=blue><rect width=10 height=10 fill=red>"
        "<animate attributeName=fill from=red to=inherit dur=2s fill=freeze /></rect></g></svg>");
    page.seek("s", 3);
    CHECK(rgbAt(page.paint(), 5, 5) == 0x0000ff);
}

TEST_CASE("an animated attribute of a resource draws again what the resource paints") {
    ViewedSvg page("<svg id=s width=40 height=40><clipPath id=c clipPathUnits=objectBoundingBox>"
        "<rect width=1 height=1 /><set attributeName=clipPathUnits to=userSpaceOnUse begin=1s /></clipPath>"
        "<rect width=10 height=10 fill=blue clip-path='url(#c)' /></svg>");
    CHECK(rgbAt(page.paint(), 5, 5) == 0x0000ff);

    // In user space, the clip path's rect is a pixel, which clips the shape away from where it was.
    page.seek("s", 2);
    CHECK(rgbAt(page.paint(), 5, 5) == 0);
}

TEST_CASE("a use instances what its animated href names, which an attributeName of xlink:href animates") {
    // HTML's parser declares no prefix, and xlink is XLink's.
    ViewedSvg page("<svg id=s width=40 height=40><defs><rect id=a width=10 height=10 fill=red />"
        "<rect id=b width=10 height=10 fill=blue /></defs><use xlink:href='#a'>"
        "<set attributeName=xlink:href to='#b' begin=1s dur=1s /></use></svg>");
    CHECK(rgbAt(page.paint(), 5, 5) == 0xff0000);

    page.seek("s", 1.5f);
    CHECK(rgbAt(page.paint(), 5, 5) == 0x0000ff);

    // Once the interval ends, the use instances its own href's element again.
    page.seek("s", 3);
    CHECK(rgbAt(page.paint(), 5, 5) == 0xff0000);
}

TEST_CASE("a foreignObject's content is laid out in its positioning rectangle and drawn there, as it changes") {
    ViewedSvg page("<svg width=40 height=40><rect width=40 height=10 fill=blue />"
        "<foreignObject id=f x=10 y=10 width=20 height=20><div id=d style='height: 10px; background: red'></div>"
        "<div style='position: absolute; right: 0; bottom: 0; width: 5px; height: 5px; background: lime'>"
        "</div></foreignObject></svg>");
    Array<uint8_t> pixels = page.paint();
    // The block fills the rectangle's width, and the absolutely positioned box sits in its bottom right corner.
    CHECK(rgbAt(pixels, 15, 15) == 0xff0000);
    CHECK(rgbAt(pixels, 29, 15) == 0xff0000);
    CHECK(rgbAt(pixels, 5, 15) == 0);
    CHECK(rgbAt(pixels, 15, 25) == 0);
    CHECK(rgbAt(pixels, 27, 27) == 0x00ff00);
    CHECK(rgbAt(pixels, 5, 5) == 0x0000ff);

    // A change to the content draws it again, and a change to the rectangle moves and lays it out again.
    page.set("d", "style", "height: 10px; background: blue");
    page.update();
    CHECK(rgbAt(page.paint(), 15, 15) == 0x0000ff);
    page.set("f", "x", "0");
    page.set("f", "width", "40");
    page.update();
    pixels = page.paint();
    CHECK(rgbAt(pixels, 5, 15) == 0x0000ff);
    CHECK(rgbAt(pixels, 37, 27) == 0x00ff00);

    // The foreignObject's transform and opacity are SVG's, and its margin places nothing.
    page.set("f", "transform", "translate(0 10)");
    page.set("f", "style", "margin: 10px");
    page.update();
    pixels = page.paint();
    CHECK(rgbAt(pixels, 5, 25) == 0x0000ff);
    CHECK(rgbAt(pixels, 5, 15) == 0);
}

TEST_CASE("the box of a foreignObject goes with the svg element around it") {
    ViewedSvg page("<svg id=s width=40 height=40><foreignObject id=f width=20 height=20><div id=d></div>"
        "</foreignObject></svg>");
    PrLayoutTree* tree = prCssPresentationTree(prHtmlPagePresentation(page.page));
    PrDomNode* foreign = page.node("f");
    PrDomNode* content = page.node("d");
    prDomNodeRetain(foreign);
    REQUIRE(prLayoutNodeFromKey(tree, uint64_t(uintptr_t(foreign))) != kPrLayoutNodeNone);
    // The foreignObject's box is a root of its own, outside the svg element's box, and no box presents a node that
    // left, whose address a later node may take.
    prDomNodeRemove(page.node("s"));
    page.update();
    CHECK(prLayoutNodeFromKey(tree, uint64_t(uintptr_t(foreign))) == kPrLayoutNodeNone);
    CHECK(prLayoutNodeFromKey(tree, uint64_t(uintptr_t(content))) == kPrLayoutNodeNone);
    prDomNodeRelease(foreign);
}

TEST_CASE("a foreignObject of zero width or height draws nothing, and an svg in one is drawn as its own") {
    ViewedSvg page("<svg width=40 height=40><foreignObject id=f x=0 y=0 width=0 height=20 style='overflow: visible'>"
        "<div style='width: 20px; height: 10px; background: red'></div></foreignObject>"
        "<foreignObject x=0 y=20 width=40 height=20><svg width=20 height=10>"
        "<rect width=20 height=10 fill=lime /></svg></foreignObject></svg>");
    Array<uint8_t> pixels = page.paint();
    CHECK(rgbAt(pixels, 5, 5) == 0);
    CHECK(rgbAt(pixels, 5, 25) == 0x00ff00);
    CHECK(rgbAt(pixels, 25, 25) == 0);
    page.set("f", "width", "20");
    page.update();
    CHECK(rgbAt(page.paint(), 5, 5) == 0xff0000);
}

TEST_CASE("the client rects of a foreignObject's content are on the page, through the SVG content's transforms") {
    ViewedSvg page("<div style='height: 5px'></div><svg width=40 height=40 viewBox='0 0 20 20'>"
        "<g transform='translate(2 3)'><foreignObject x=1 y=2 width=10 height=10>"
        "<div id=d style='margin-left: 1px; width: 4px; height: 3px'></div></foreignObject></g></svg>");
    // The div is at 1, 0 in the foreignObject, and at 4, 5 in the svg's user space. The viewBox doubles user space, and
    // the svg is 5px below the top of the page.
    PrDomRect rect = prCssElementGetBoundingClientRect(page.byId("d"));
    CHECK(rect.x == doctest::Approx(8));
    CHECK(rect.y == doctest::Approx(15));
    CHECK(rect.width == doctest::Approx(8));
    CHECK(rect.height == doctest::Approx(6));
}

TEST_CASE("a foreignObject clips its content to its rectangle unless its overflow is visible") {
    ViewedSvg page("<svg width=40 height=40><foreignObject id=f width=40 height=10>"
        "<div style='height: 10px'></div><div style='height: 10px; background: red'></div></foreignObject></svg>");
    CHECK(rgbAt(page.paint(), 5, 15) == 0);
    page.set("f", "style", "overflow: visible");
    page.update();
    CHECK(rgbAt(page.paint(), 5, 15) == 0xff0000);
}

TEST_CASE("a change outside every svg element builds no node of their SVG trees, nor looks at the svg elements") {
    ViewedSvg page("<div id=d></div><svg id=s width=40 height=40><rect width=10 height=10 fill=red /></svg>");
    page.set("d", "style", "height: 10px");
    CHECK(page.update() == 0);
    page.set("d", "style", "height: 20px");
    CHECK(page.update() == 0);
    CHECK(page.updated.svgsVisited == 0);
    // A change to one looks at them.
    page.set("s", "width", "30");
    page.update();
    CHECK(page.updated.svgsVisited != 0);
}

TEST_CASE("an SVG image element draws the image that it names once the image has loaded") {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    // A 4 by 2 red PNG.
    Array<uint8_t> red(4 * 2 * 4);
    for (uint32_t i = 0; i < red.count(); i += 4) {
        red[i] = 255;
        red[i + 3] = 255;
    }
    PrPixelView pixels{red.data(), 16, {4, 2}};
    size_t size = 0;
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
    Array<uint8_t> png(size);
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
    {
        Viewed page("<style>body { margin: 0 } svg { display: block }</style><svg width=40 height=40>"
            "<image id=i href=http://test/red.png width=40 height=40 /></svg>", images, &png, true);
        PrCssPresentation* presentation = prHtmlPagePresentation(page.page);
        page.frame();
        CHECK(rgbAt(page.paint(), 20, 20) == 0);
        CHECK(page.fetcher.waiting() == 1);

        // The load reaches the image's node, which draws the image in its ratio, centered by preserveAspectRatio.
        page.answer();
        page.frame();
        CHECK(verified(presentation));
        Array<uint8_t> drawn = page.paint();
        CHECK(rgbAt(drawn, 20, 20) == 0xff0000);
        CHECK(rgbAt(drawn, 20, 5) == 0);

        // The node built again takes the image that has loaded, and fetches nothing.
        prDomElementSetAttribute(page.byId("i"), "preserveAspectRatio", "none");
        page.frame();
        CHECK(verified(presentation));
        CHECK(rgbAt(page.paint(), 20, 5) == 0xff0000);
        CHECK(page.fetcher.waiting() == 0);
    }
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
}

TEST_CASE("font-variation-settings computes each axis once, at its last value, in the order of the tags") {
    Viewed page("<p id=p style=\"font-variation-settings: 'wght' 100, 'wdth' 200, 'wght' calc(100 + 200)\">text</p>"
        "<p id=q style='font-optical-sizing: none'>text</p>");
    page.frame();
    auto resolved = [&](const char* id, PrCssProperty property) {
        PrCssDeclarationName name = prCssDeclarationNameFromProperty(property);
        PrRawString read = prCssStyleDeclarationGetPropertyValue(
            prCssStylePropertiesAsCssStyleDeclaration(prCssElementComputedStyle(page.byId(id), "")), &name);
        String value(prRawStringView(&read));
        prRawStringReset(&read);
        return value;
    };
    CHECK(resolved("p", PrCssProperty_FontVariationSettings) == "\"wdth\" 200, \"wght\" 300");
    CHECK(resolved("q", PrCssProperty_FontOpticalSizing) == "none");
}

TEST_CASE("a transform's resolved matrix resolves its percentages against the box as laid out now") {
    Viewed page("<div id=d style='width: 100px; height: 10px; transform: translateX(50%)'></div>");
    page.frame();
    auto resolved = [&] {
        PrCssDeclarationName name = prCssDeclarationNameFromProperty(PrCssProperty_Transform);
        PrRawString read = prCssStyleDeclarationGetPropertyValue(
            prCssStylePropertiesAsCssStyleDeclaration(prCssElementComputedStyle(page.byId("d"), "")), &name);
        String value(prRawStringView(&read));
        prRawStringReset(&read);
        return value;
    };
    CHECK(resolved() == "matrix(1, 0, 0, 1, 50, 0)");
    // A change of the box's size since the last layout lays it out again before the matrix is read.
    prDomElementSetAttribute(page.byId("d"), "style", "width: 200px; height: 10px; transform: translateX(50%)");
    CHECK(resolved() == "matrix(1, 0, 0, 1, 100, 0)");
}

TEST_CASE("an imported sheet applies in the layer that it names, unless its supports() condition fails") {
    Array<uint8_t> none;
    Viewed page("<style>@import url(a.css); @import url(b.css) supports(not (display: block));"
        "@import url(c.css) layer(base);</style><p id=p>text</p><p id=q>text</p>",
        nullptr, &none, true, "https://example.test/page.html");
    page.answer("a.css", "#p { color: rgb(0, 0, 255) } #q { color: rgb(0, 128, 0) }", "text/css");
    page.answer("b.css", "#p { color: rgb(255, 0, 0) }", "text/css");
    page.answer("c.css", "#p { color: rgb(255, 255, 0) } #q { background-color: rgb(0, 0, 255) }", "text/css");
    page.frame();
    auto resolved = [&](const char* id, PrCssProperty property) {
        PrCssDeclarationName name = prCssDeclarationNameFromProperty(property);
        PrRawString read = prCssStyleDeclarationGetPropertyValue(
            prCssStylePropertiesAsCssStyleDeclaration(prCssElementComputedStyle(page.byId(id), "")), &name);
        String value(prRawStringView(&read));
        prRawStringReset(&read);
        return value;
    };
    // The unlayered import wins over the layered one. The import whose condition fails is fetched, and applies nothing.
    CHECK(resolved("p", PrCssProperty_Color) == "rgb(0, 0, 255)");
    CHECK(resolved("q", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolved("q", PrCssProperty_BackgroundColor) == "rgb(0, 0, 255)");
}

TEST_CASE("a sheet of another type than text/css applies only in quirks mode, and only from the document's origin") {
    auto color = [](Viewed& page, const char* id) {
        PrCssDeclarationName name = prCssDeclarationNameFromProperty(PrCssProperty_Color);
        PrRawString read = prCssStyleDeclarationGetPropertyValue(
            prCssStylePropertiesAsCssStyleDeclaration(prCssElementComputedStyle(page.byId(id), "")), &name);
        String value(prRawStringView(&read));
        prRawStringReset(&read);
        return value;
    };
    constexpr const char* kBody = "<link rel=stylesheet href=a.txt><link rel=stylesheet href=https://elsewhere.test/b.txt>"
        "<style>@import url(c.txt);</style><p id=p>text</p><p id=q>text</p><p id=r>text</p>";
    for (int pass = 0; pass < 2; ++pass) {
        bool quirks = pass == 0;
        CAPTURE(quirks);
        Array<uint8_t> none;
        Viewed page(format("{}{}", quirks ? "" : "<!doctype html>", kBody), nullptr, &none, true,
            "https://example.test/page.html");
        page.answer("a.txt", "#p { color: rgb(0, 0, 255) }", "text/plain");
        page.answer("b.txt", "#q { color: rgb(0, 0, 255) }", "text/plain");
        page.answer("c.txt", "#r { color: rgb(0, 0, 255) }", "text/plain");
        page.frame();
        CHECK((color(page, "p") == "rgb(0, 0, 255)") == quirks);
        CHECK(color(page, "q") == "rgb(0, 0, 0)");
        CHECK((color(page, "r") == "rgb(0, 0, 255)") == quirks);
    }
}

TEST_CASE("a use and a paint server of another document of the page's origin draw once the document loads") {
    Array<uint8_t> none;
    Viewed page("<style>body { margin: 0 } svg { display: block }</style><svg width=40 height=40>"
        "<use href=defs.svg#square /><use href=https://elsewhere.test/defs.svg#square y=20 />"
        "<rect x=20 width=20 height=40 fill='url(defs.svg#red) black' /></svg>",
        nullptr, &none, true, "https://example.test/page.html");
    PrCssPresentation* presentation = prHtmlPagePresentation(page.page);
    page.frame();
    // One fetch for both references to the same document, and none for another origin.
    REQUIRE(page.fetcher.waiting() == 1);
    CHECK(TestFetcher::urlOf(page.fetcher.held[0]) == "https://example.test/defs.svg");
    Array<uint8_t> before = page.paint();
    CHECK(rgbAt(before, 10, 10) == 0);
    CHECK(rgbAt(before, 30, 10) == 0);
    page.answer("defs.svg",
        "<svg xmlns='http://www.w3.org/2000/svg'><rect id='square' width='20' height='20' fill='#0000ff'/>"
            "<linearGradient id='red'><stop stop-color='#ff0000'/></linearGradient></svg>", "image/svg+xml");
    page.frame();
    CHECK(verified(presentation));
    Array<uint8_t> after = page.paint();
    CHECK(rgbAt(after, 10, 10) == 0x0000ff);
    CHECK(rgbAt(after, 10, 30) == 0);
    CHECK(rgbAt(after, 30, 10) == 0xff0000);
}

TEST_CASE("a gradient is built again when its stops change, and the shapes that it paints follow, in any svg element") {
    ViewedSvg page("<svg width=40 height=20><defs><linearGradient id=gr><stop id=s offset=0 stop-color=red />"
        "<stop offset=1 stop-color=red /></linearGradient></defs><rect width=40 height=20 fill=url(#gr) /></svg>"
        "<svg width=40 height=20><rect width=40 height=20 fill=url(#gr) /></svg>");
    CHECK(rgbAt(page.paint(), 20, 10) == 0xff0000);
    CHECK(rgbAt(page.paint(), 20, 30) == 0xff0000);
    page.set("s", "stop-color", "blue");
    CHECK(page.update() == 0);
    Array<uint8_t> pixels = page.paint();
    CHECK((rgbAt(pixels, 1, 10) & 0xff) > 200);
    CHECK((rgbAt(pixels, 1, 30) & 0xff) > 200);
}

TEST_CASE("a pattern is built again when its template's content or its own style changes, and its shapes follow") {
    ViewedSvg page("<svg width=40 height=20><defs><pattern id=t width=20 height=20 patternUnits=userSpaceOnUse>"
        "<rect id=c width=10 height=20 /></pattern><pattern id=h href=#t fill=red /></defs>"
        "<rect width=40 height=20 fill=url(#h) /></svg>");
    CHECK(rgbAt(page.paint(), 5, 10) == 0xff0000);
    CHECK(rgbAt(page.paint(), 15, 10) == 0);
    // The template's content is the pattern's shadow tree, whose clones inherit from the pattern.
    page.set("h", "fill", "blue");
    page.update();
    CHECK(rgbAt(page.paint(), 25, 10) == 0x0000ff);
    page.set("c", "width", "20");
    page.update();
    CHECK(rgbAt(page.paint(), 15, 10) == 0x0000ff);
}

TEST_CASE("a clipPath or a mask is built again when its content changes, and what it clips or masks follows") {
    ViewedSvg page("<svg width=40 height=20><defs><clipPath id=c><rect id=cr width=10 height=20 /></clipPath>"
        "<mask id=m maskUnits=userSpaceOnUse><rect id=mr x=20 width=10 height=20 fill=white /></mask>"
        "</defs><rect width=40 height=20 fill=blue clip-path=url(#c) />"
        "<rect id=masked width=40 height=20 fill=red mask=url(#m) /></svg>");
    CHECK(rgbAt(page.paint(), 5, 10) == 0x0000ff);
    CHECK(rgbAt(page.paint(), 15, 10) == 0);
    CHECK(rgbAt(page.paint(), 25, 10) == 0xff0000);
    page.set("cr", "width", "20");
    page.update();
    CHECK(rgbAt(page.paint(), 15, 10) == 0x0000ff);
    page.set("mr", "x", "30");
    page.update();
    CHECK(rgbAt(page.paint(), 25, 10) == 0);
    CHECK(rgbAt(page.paint(), 35, 10) == 0xff0000);
    // A style that changes the reference changes the node that holds it.
    page.set("masked", "style", "mask: none");
    page.update();
    CHECK(rgbAt(page.paint(), 25, 10) == 0xff0000);
}

TEST_CASE("a filter is built again when a primitive changes, and what it filters follows") {
    ViewedSvg page("<svg width=40 height=20><filter id=f filterUnits=userSpaceOnUse x=0 y=0 width=20 height=20>"
        "<feFlood id=flood flood-color=blue /></filter><rect id=r width=40 height=20 fill=red filter=url(#f) /></svg>");
    CHECK(rgbAt(page.paint(), 5, 10) == 0x0000ff);
    CHECK(rgbAt(page.paint(), 30, 10) == 0);
    page.set("flood", "flood-color", "lime");
    page.update();
    CHECK(rgbAt(page.paint(), 5, 10) == 0x00ff00);
    // A style that drops the filter changes the node that held it.
    page.set("r", "style", "filter: none");
    page.update();
    CHECK(rgbAt(page.paint(), 30, 10) == 0xff0000);
}

TEST_CASE("a filter inside an element that displays none still applies, with its primitives' styles") {
    ViewedSvg page("<div style='display: none'><svg><filter id=f><feFlood flood-color=blue /></filter></svg></div>"
        "<svg width=40 height=20><rect x=10 y=5 width=20 height=10 fill=red filter=url(#f) /></svg>");
    CHECK(rgbAt(page.paint(), 20, 10) == 0x0000ff);
}

TEST_CASE("a reference in a shadow tree names the element of its own tree first") {
    ViewedSvg page("<svg width=40 height=20><clipPath id=c><rect width=20 height=20 /></clipPath></svg>"
        "<div id=host></div>");
    PrDomShadowRootInit init = prDomShadowRootInitDefault(PrDomShadowRootMode_Open);
    PrDomShadowRoot* shadow = nullptr;
    REQUIRE(prDomElementAttachShadow(page.byId("host"), &init, &shadow) == PrStatus_Ok);
    prHtmlSetInnerHtml(prDomShadowRootAsNode(shadow),
        "<svg width=40 height=20><clipPath id=c><rect x=20 width=20 height=20 /></clipPath>"
            "<rect width=40 height=20 fill=blue clip-path=url(#c) /></svg>");
    page.update();
    CHECK(rgbAt(page.paint(), 30, 30) == 0x0000ff);
    CHECK(rgbAt(page.paint(), 10, 30) == 0);
}

TEST_CASE("an outermost svg element's clip path is its box's, which clips the content once") {
    ViewedSvg page("<svg width=40 height=20 clip-path=url(#c)><clipPath id=c><rect width=10 height=20 />"
        "</clipPath><rect width=40 height=20 fill=blue /></svg>");
    Array<uint8_t> pixels = page.paint();
    CHECK(rgbAt(pixels, 5, 10) == 0x0000ff);
    CHECK(rgbAt(pixels, 30, 10) == 0);
}

TEST_CASE("an HTML box's clip path, mask and filter may reference SVG resources, and follow changes to them") {
    ViewedSvg page("<svg width=0 height=0><clipPath id=c><rect id=r width=10 height=10 /></clipPath>"
        "<mask id=m><rect width=20 height=10 fill=white /></mask>"
        "<filter id=f><feFlood flood-color=red /></filter></svg>"
        "<div style='width: 30px; height: 10px; background: blue; clip-path: url(#c)'></div>"
        "<div style='width: 30px; height: 10px; background: blue; mask: url(#m)'></div>"
        "<div style='width: 30px; height: 10px; background: blue; filter: url(#f)'></div>");
    Array<uint8_t> pixels = page.paint();
    CHECK(rgbAt(pixels, 5, 5) == 0x0000ff);
    CHECK(rgbAt(pixels, 25, 5) == 0);
    CHECK(rgbAt(pixels, 15, 15) == 0x0000ff);
    CHECK(rgbAt(pixels, 25, 15) == 0);
    // The filter region reaches 10% past the box on each side.
    CHECK(rgbAt(pixels, 15, 25) == 0xff0000);
    CHECK(rgbAt(pixels, 32, 25) == 0xff0000);
    CHECK(rgbAt(pixels, 35, 25) == 0);
    page.set("r", "width", "30");
    page.update();
    CHECK(rgbAt(page.paint(), 25, 5) == 0x0000ff);
}

TEST_CASE("an HTML box's fill-box is its border box for mask-origin and its content box for mask-clip") {
    // Each box is 18 by 18, with its content box 6 by 6 at 6, 6, and its mask a square 9 by 9 at the corner of the box
    // of mask-origin. The second box is at 18, 0.
    ViewedSvg page("<style>div { float: left; width: 6px; height: 6px; padding: 6px; background: blue;"
        " mask: linear-gradient(black, black) no-repeat; mask-size: 9px 9px }</style>"
        "<div style='mask-origin: fill-box; mask-clip: no-clip'></div><div style='mask-clip: fill-box'></div>");
    Array<uint8_t> pixels = page.paint();
    CHECK(rgbAt(pixels, 2, 2) == 0x0000ff);
    CHECK(rgbAt(pixels, 11, 11) == 0);
    CHECK(rgbAt(pixels, 25, 8) == 0x0000ff);
    CHECK(rgbAt(pixels, 20, 2) == 0);
}

TEST_CASE("a mask's gradient layers keep their stops when its border's gradient has more") {
    // The border's stops come after the layers' among the presentation's scratch stops, which they grow. Its middle
    // masks the whole box with opaque black, which changes nothing, and the layer shows the box's left half.
    ViewedSvg page("<style>div { width: 20px; height: 20px; background: blue;"
        " mask-image: linear-gradient(to right, black 50%, transparent 50%); mask-border-source: linear-gradient(black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black, black);"
        " mask-border-slice: 0 fill }</style><div></div>");
    Array<uint8_t> pixels = page.paint();
    CHECK(rgbAt(pixels, 5, 10) == 0x0000ff);
    CHECK(rgbAt(pixels, 15, 10) == 0);
}

TEST_CASE("an HTML box's filter draws an feImage of an element, moved by the subregion's corner") {
    // The region runs from -4 to 36 across the box, so the image of the rect at 10 lands at 6.
    ViewedSvg page("<svg width=0 height=0><filter id=f x=-10% y=0 width=100% height=100%><feImage href=#g /></filter>"
        "<defs><g id=g><rect x=10 width=10 height=10 fill=lime /></g></defs></svg>"
        "<div style='width: 40px; height: 20px; filter: url(#f)'></div>");
    Array<uint8_t> pixels = page.paint();
    CHECK(rgbAt(pixels, 10, 5) == 0x00ff00);
    CHECK(rgbAt(pixels, 18, 5) == 0);
}

TEST_CASE("an ID that comes to name another element builds again what references it") {
    ViewedSvg page("<svg width=40 height=40><rect width=40 height=40 fill='url(#paint) blue' />"
        "<defs><linearGradient id=gr><stop offset=0 stop-color=red /><stop offset=1 stop-color=red />"
        "</linearGradient></defs></svg>");
    CHECK(rgbAt(page.paint(), 20, 20) == 0x0000ff);
    page.set("gr", "id", "paint");
    CHECK(page.update() == 1);
    CHECK(rgbAt(page.paint(), 20, 20) == 0xff0000);
    prDomElementRemoveAttribute(page.byId("paint"), "id");
    CHECK(page.update() == 1);
    CHECK(rgbAt(page.paint(), 20, 20) == 0x0000ff);
}

TEST_CASE("a change to what a use element references reaches its instance, and a change to the use builds it again") {
    ViewedSvg page("<svg width=40 height=40><defs><rect id=t width=10 height=10 fill=red /></defs><use id=u href=#t x=20 /></svg>");
    CHECK(rgbAt(page.paint(), 25, 5) == 0xff0000);
    // The instance of the rect takes the attribute in place, and only its node is built again.
    page.set("t", "fill", "blue");
    CHECK(page.update() == 1);
    CHECK(rgbAt(page.paint(), 25, 5) == 0x0000ff);
    page.set("u", "x", "0");
    CHECK(page.update() == 3);
    CHECK(rgbAt(page.paint(), 5, 5) == 0x0000ff);
    CHECK(rgbAt(page.paint(), 25, 5) == 0);
}

TEST_CASE("a use's instances inherit from the use, and match the document's rules within their own tree") {
    // The instance's fill is the use's, which it inherits. The rule with a combinator matches the original, which is in
    // the group, and not its instance, which is the shadow tree's root.
    ViewedSvg page("<style>#holder > rect { fill: red } use { fill: blue } .wide { width: 20px }</style>"
        "<svg width=40 height=40><defs><g id=holder><rect id=t class=wide height=10 /></g></defs><use href=#t x=0 y=20 /></svg>");
    Array<uint8_t> pixels = page.paint();
    CHECK(rgbAt(pixels, 5, 25) == 0x0000ff);
    CHECK(rgbAt(pixels, 15, 25) == 0x0000ff);
    CHECK(rgbAt(pixels, 25, 25) == 0);
}

TEST_CASE("a use's instance transitions when its original's class changes, and keeps transitioning through a removal") {
    ViewedSvg page("<style>#r { fill: rgb(0, 0, 0); transition: fill 1000ms linear } .on > #r { fill: rgb(0, 0, 255) }"
        "</style><svg width=40 height=40><defs><g id=g><rect id=r width=10 height=10 />"
        "<text id=gone>x</text></g></defs><use href=#g /></svg>");
    // The transition starts at the first frame after the change, at 0, and is halfway at 500.
    page.set("g", "class", "on");
    page.update();
    page.now = 500;
    page.update();
    uint32_t half = rgbAt(page.paint(), 5, 5) & 0xff;
    CHECK(half > 100);
    CHECK(half < 160);
    prDomNodeRemove(page.node("gone"));
    page.update();
    uint32_t after = rgbAt(page.paint(), 5, 5) & 0xff;
    CHECK(after > 100);
    CHECK(after < 160);
}

TEST_CASE("an instance of a symbol's child leaves and comes back with its original") {
    ViewedSvg page("<svg width=0 height=0><symbol id=s viewBox='0 0 20 20'><path id=d d='M0 0H20V20H0Z' fill=blue />"
        "</symbol></svg><svg width=20 height=20><use xlink:href=#s /></svg>");
    CHECK(rgbAt(page.paint(), 10, 10) == 0x0000ff);
    PrDomNode* path = page.node("d");
    PrDomNode* symbol = prDomNodeParentNode(path);
    prDomNodeRetain(path);
    prDomNodeRemove(path);
    page.update();
    CHECK(rgbAt(page.paint(), 10, 10) == 0);
    REQUIRE(prDomNodeAppendChild(symbol, path) == PrStatus_Ok);
    prDomNodeRelease(path);
    page.update();
    CHECK(rgbAt(page.paint(), 10, 10) == 0x0000ff);
}

TEST_CASE("text is laid out again when its characters change, and a switch chooses again when its children change") {
    ViewedSvg page("<svg width=40 height=40><text id=t y=20>Hi</text>"
        "<switch><rect id=x systemLanguage=fr width=40 height=10 fill=red />"
        "<rect y=30 width=40 height=10 fill=blue /></switch></svg>");
    prDomNodeSetTextContent(page.node("t"), "Hello");
    CHECK(page.update() == 1);
    CHECK(rgbAt(page.paint(), 20, 35) == 0x0000ff);
    page.set("x", "systemLanguage", "en");
    CHECK(page.update() == 2);
    CHECK(rgbAt(page.paint(), 20, 5) == 0xff0000);
    CHECK(rgbAt(page.paint(), 20, 35) == 0);
}

TEST_CASE("::first-line styles the first line of a block, and ::first-letter makes a box of its first letter") {
    Viewed page("<style>body { margin: 0; font: 10px/10px sans-serif } p { margin: 0; width: 200px }"
        ".big::first-line { font-size: 30px; line-height: 30px }"
        ".drop::first-letter { float: left; font-size: 30px; line-height: 30px }div.big p { color: red }</style>"
        "<p id=a>aa bb cc dd ee</p><p id=b>H<span id=e>ello</span></p><div id=c><p id=d>aa bb</p></div>");
    auto height = [&](const char* id) {
        page.frame();
        return prCssElementGetBoundingClientRect(page.byId(id)).height;
    };
    CHECK(height("a") == 10.0);
    // The first line takes its line height, and the others keep the block's.
    prDomElementSetAttribute(page.byId("a"), "class", "big");
    CHECK(height("a") == 30.0);
    prDomElementSetAttribute(page.byId("a"), "style", "width: 60px");
    CHECK(height("a") > 30.0);
    prDomElementSetAttribute(page.byId("a"), "class", "");
    prDomElementSetAttribute(page.byId("a"), "style", "");
    CHECK(height("a") == 10.0);
    // A floated first letter takes its own room, and the text after it moves over.
    CHECK(height("b") == 10.0);
    double before = prCssElementGetBoundingClientRect(page.byId("e")).x;
    prDomElementSetAttribute(page.byId("b"), "class", "drop");
    CHECK(height("b") == 10.0);
    CHECK(prCssElementGetBoundingClientRect(page.byId("e")).x > before + 5);
    // The first formatted line of a div is its first paragraph's.
    prDomElementSetAttribute(page.byId("c"), "class", "big");
    CHECK(height("d") == 30.0);
}

TEST_CASE("text is laid out again when its ::first-line or ::first-letter style changes, its own style unchanged") {
    ViewedSvg page("<svg width=40 height=40><style>.line::first-line { fill: rgb(0, 0, 255) }</style>"
        "<text id=t y=35 font-size=30 fill=black>II</text></svg>");
    auto blue = [](const Array<uint8_t>& pixels) {
        uint32_t count = 0;
        for (uint32_t y = 0; y < 40; ++y) {
            for (uint32_t x = 0; x < 40; ++x)
                count += rgbAt(pixels, x, y) == 0x0000ff ? 1 : 0;
        }
        return count;
    };
    CHECK(blue(page.paint()) == 0);
    page.set("t", "class", "line");
    CHECK(page.update() == 1);
    CHECK(blue(page.paint()) > 0);
    page.set("t", "class", "");
    CHECK(page.update() == 1);
    CHECK(blue(page.paint()) == 0);
}

TEST_CASE("an img of an SVG image is sized by its root's width and height and draws its content, decoded or not") {
    // No host decoder: the engine draws an SVG image itself.
    Viewed page("<style>body { margin: 0 } img { display: block }</style><img id=s src=\"data:image/svg+xml,<svg "
        "xmlns='http://www.w3.org/2000/svg' width='20' height='10'><rect width='20' height='10' "
        "fill='red'/></svg>\" style='width: 40px'>");
    PrDomAgent* agent = prHtmlPageAgent(page.page);
    page.fetcher.settle(agent);
    // A width alone keeps the image's ratio, and its content scales with the box.
    CHECK(prCssElementGetBoundingClientRect(page.byId("s")).width == 40.0);
    CHECK(prCssElementGetBoundingClientRect(page.byId("s")).height == 20.0);
    PrDrawList* list = prDrawListCreate();
    prHtmlViewFlush(page.view);
    prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
    Array<uint8_t> drawn = presentation(list);
    prDrawListRelease(list);
    CHECK(redAt(drawn, 35, 15) == 255);
    CHECK(drawn[(uint32_t(25) * 40 + 35) * 4 + 3] == 0);
    CHECK(verified(prHtmlPagePresentation(page.page)));
}

TEST_CASE("an SVG image's document prefers the color scheme of the element that shows it") {
    // The same image under a light and a dark color scheme, as an img and as a background, draws in each. The image's
    // markup is percent-encoded, as its </style> would otherwise end the page's style element.
    const char* image = "data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='20' height='20'%3E"
        "%3Cstyle%3Erect { fill: %23ff0000 } @media (prefers-color-scheme: dark) { rect { fill: %230000ff } }"
        "%3C/style%3E%3Crect width='20' height='20'/%3E%3C/svg%3E";
    String markup = format("<style>body {{ margin: 0 }} img, div > div {{ display: block; width: 10px; height: 10px }} "
        "div > div {{ background-image: url(\"{0}\") }}</style>"
        "<div style='color-scheme: light'><img src=\"{0}\"><div></div></div>"
        "<div style='color-scheme: dark'><img src=\"{0}\"><div></div></div>", image);
    Viewed page(markup);
    page.frame();
    Array<uint8_t> pixels = page.paint();
    CHECK(rgbAt(pixels, 5, 5) == 0xff0000);
    CHECK(rgbAt(pixels, 5, 15) == 0xff0000);
    CHECK(rgbAt(pixels, 5, 25) == 0x0000ff);
    CHECK(rgbAt(pixels, 5, 35) == 0x0000ff);
}

TEST_CASE("an SVG image that reads no color scheme has one variant for both") {
    const char* plain = "data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='20' height='20'%3E"
        "%3Crect width='20' height='20' fill='green'/%3E%3C/svg%3E";
    const char* scheme = "data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='20' height='20'%3E"
        "%3Crect width='20' height='20' style='color-scheme: light dark; fill: light-dark(green, blue)'/%3E%3C/svg%3E";
    Viewed page(format("<img id=plain src=\"{}\"><img id=scheme src=\"{}\">", plain, scheme));
    page.frame();
    auto same = [&](const char* id) {
        const DomImageVariants& variants = page.byId(id)->state->variants;
        REQUIRE(variants.painter != nullptr);
        PrLayoutPainter light = domImageVariantsPainter(variants, {.dark = false});
        PrLayoutPainter dark = domImageVariantsPainter(variants, {.dark = true});
        return light.context == dark.context;
    };
    CHECK(same("plain"));
    CHECK_FALSE(same("scheme"));
}

TEST_CASE("an SVG image's root follows a prolog whose comments, instructions and doctype hold markup") {
    uint32_t width = 0;
    uint32_t height = 0;
    // The comment holds an element, as WPT's object-fit SVGs do, and the doctype's internal subset holds a '>'.
    CHECK(htmlSvgImageSize("<?xml version='1.0'?>\n<!-- An <img> of <svg width='9'> -->\n<!DOCTYPE svg [ <!ENTITY a "
        "'>'> ]>\n<?style href='a>b'?><svg width='40' height='20'/>", &width, &height));
    CHECK(width == 40);
    CHECK(height == 20);
    CHECK(htmlImageIsSvg("<!DOCTYPE svg PUBLIC '-//W3C//DTD SVG 1.1//EN' 'a>b'><svg></svg>"));
    // A comment, instruction or declaration that does not end leaves no root.
    CHECK_FALSE(htmlImageIsSvg("<!-- <svg width='40'>"));
    CHECK_FALSE(htmlImageIsSvg("<?xml <svg>"));
    CHECK_FALSE(htmlImageIsSvg("<!DOCTYPE svg [ <svg> "));
    CHECK_FALSE(htmlImageIsSvg("<!-- a --><html></html>"));
}

TEST_CASE("an SVG image that reads its size is laid out at the size it is drawn at, as an img and a background") {
    // The image has no natural size and draws a rect of half its viewport. Layout places the img's content at 40 by 20,
    // and the background's tile at its box's 40 by 20, and the update that paints builds the image at that size before
    // it draws, so each rect is 20 by 10, not half of the default 300 by 150.
    const char* image = "data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg'%3E%3Crect width='50vw' "
        "height='50vh' fill='%2300ff00'/%3E%3C/svg%3E";
    String markup = format("<style>body {{ margin: 0 }} img, div {{ display: block; width: 40px; height: 20px }} "
        "div {{ background-image: url(\"{0}\") }}</style><img src=\"{0}\"><div></div>", image);
    Viewed page(markup);
    page.frame();
    Array<uint8_t> drawn = page.paint();
    CHECK(rgbAt(drawn, 5, 5) == 0x00ff00);
    CHECK(rgbAt(drawn, 30, 15) == 0);
    CHECK(rgbAt(drawn, 5, 25) == 0x00ff00);
    CHECK(rgbAt(drawn, 30, 35) == 0);
}

TEST_CASE("an SVG image's media queries read the user preferences of the page that shows it, as they change") {
    // The image and the background follow the page's preference for reduced motion, which its media query reads.
    const char* image = "data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='20' height='20'%3E"
        "%3Cstyle%3Erect { fill: %23ff0000 } @media (prefers-reduced-motion: reduce) { rect { fill: %2300ff00 } }"
        "%3C/style%3E%3Crect width='20' height='20'/%3E%3C/svg%3E";
    String markup = format("<style>body {{ margin: 0 }} img, div {{ display: block; width: 20px; height: 20px }} "
        "div {{ background-image: url(\"{0}\") }}</style><img src=\"{0}\"><div></div>", image);
    Viewed page(markup);
    page.frame();
    Array<uint8_t> before = page.paint();
    CHECK(rgbAt(before, 5, 5) == 0xff0000);
    CHECK(rgbAt(before, 5, 25) == 0xff0000);
    PrAppUserPreferences preferences = prAppUserPreferencesDefault();
    preferences.reducedMotion = true;
    prHtmlPageSetUserPreferences(page.page, &preferences);
    page.frame();
    Array<uint8_t> after = page.paint();
    CHECK(rgbAt(after, 5, 5) == 0x00ff00);
    CHECK(rgbAt(after, 5, 25) == 0x00ff00);
}

TEST_CASE("image-set() draws the option that the display's pixel ratio chooses, and again when the ratio changes") {
    // The options name their images directly, by a string, and through var(). At a ratio of 1, each box shows its 1x
    // image, which is red, and at 2 its 2x image, which is blue. A type that the browsing context does not decode
    // leaves its option out.
    String red = squareImage(10, 10, "ff0000");
    String blue = squareImage(10, 10, "0000ff");
    String markup = format("<style>body {{ margin: 0 }} div {{ height: 10px; background-size: 100% 100% }} "
        ":root {{ --red: url(\"{0}\"); --blue: url(\"{1}\") }} "
        "#u {{ background-image: image-set(url(\"{0}\") 1x, url(\"{1}\") 2x) }} "
        "#s {{ background-image: image-set(\"{1}\" 2dppx, \"{0}\" 96dpi) }} "
        "#v {{ background-image: image-set(var(--red) 1x, var(--blue) 2x) }} "
        "#t {{ background-image: image-set(url(\"{1}\") 1x type('image/unknown'), url(\"{0}\") 1x type('image/svg+xml')) }}"
        "</style><div id=u></div><div id=s></div><div id=v></div><div id=t></div>", red, blue);
    Viewed page(markup);
    page.frame();
    Array<uint8_t> at1 = page.paint();
    CHECK(rgbAt(at1, 5, 5) == 0xff0000);
    CHECK(rgbAt(at1, 5, 15) == 0xff0000);
    CHECK(rgbAt(at1, 5, 25) == 0xff0000);
    CHECK(rgbAt(at1, 5, 35) == 0xff0000);
    PrAppDisplay display = prAppDisplayDefault();
    display.pixelRatio = 2;
    prHtmlPageSetDisplay(page.page, &display);
    page.frame();
    Array<uint8_t> at2 = page.paint();
    CHECK(rgbAt(at2, 5, 2) == 0x0000ff);
    CHECK(rgbAt(at2, 5, 12) == 0x0000ff);
    CHECK(rgbAt(at2, 5, 22) == 0x0000ff);
    CHECK(rgbAt(at2, 5, 32) == 0xff0000);
}

TEST_CASE("image-set() gives a chosen raster image the option's resolution, which sizes it, and no resolution draws nothing") {
    // A 10 by 10 PNG at 0.5x is 20 by 20 px, and at 2x is 5 by 5. A vector image has no natural resolution, so a 10 by
    // 10 SVG image at 2x stays 10 by 10 (css-images-4/#the-image-resolution). An option of 0x, or of only types that
    // the browsing context does not decode, is an invalid image, and the layer draws nothing.
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    Array<uint8_t> red(10 * 10 * 4);
    for (uint32_t i = 0; i < red.count(); i += 4) {
        red[i] = 255;
        red[i + 3] = 255;
    }
    PrPixelView pixels{red.data(), 40, {10, 10}};
    size_t size = 0;
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
    Array<uint8_t> png(size);
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
    {
        String vector = squareImage(10, 10, "ff0000");
        String markup = format("<style>body {{ margin: 0 }} div {{ height: 10px; background-repeat: no-repeat }} "
            "#half {{ height: 20px; background-image: image-set(url(http://test/red.png) 0.5x) }} "
            "#two {{ background-image: image-set(url(http://test/red.png) 2x) }} "
            "#svg {{ background-image: image-set(url(\"{0}\") 2x) }} "
            "#zero, #none {{ position: absolute; left: 24px; width: 16px }} #zero {{ top: 20px }} #none {{ top: 30px }} "
            "#zero {{ background-image: image-set(url(http://test/red.png) 0x) }} "
            "#none {{ background-image: image-set(url(http://test/red.png) type('image/unknown')) }}"
            "</style><div id=half></div><div id=two></div><div id=svg></div><div id=zero></div><div id=none></div>",
            vector);
        Viewed page(markup, images, &png);
        page.frame();
        page.fetcher.settle(prHtmlPageAgent(page.page));
        page.frame();
        Array<uint8_t> drawn = page.paint();
        CHECK(rgbAt(drawn, 18, 18) == 0xff0000);
        CHECK(rgbAt(drawn, 22, 5) == 0);
        CHECK(rgbAt(drawn, 4, 24) == 0xff0000);
        CHECK(rgbAt(drawn, 6, 24) == 0);
        CHECK(rgbAt(drawn, 8, 34) == 0xff0000);
        CHECK(rgbAt(drawn, 12, 34) == 0);
        CHECK(rgbAt(drawn, 26, 24) == 0);
        CHECK(rgbAt(drawn, 26, 34) == 0);
    }
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
}

TEST_CASE("cross-fade() draws the average of its images and colors by their percentages, with var() arguments") {
    // Red and blue at 50% each, written directly and through var(), are purple. A color is a solid image, and an
    // omitted percentage takes what the others leave. Percentages that sum past 100% scale down to it, and those that
    // sum below leave the rest transparent.
    String red = squareImage(10, 10, "ff0000");
    String blue = squareImage(10, 10, "0000ff");
    String markup = format("<style>body {{ margin: 0 }} div {{ height: 8px; background-size: 100% 100% }} "
        ":root {{ --red: url(\"{0}\"); --blue: url(\"{1}\") }} "
        "#u {{ background-image: cross-fade(url(\"{1}\") 50%, url(\"{0}\")) }} "
        "#v {{ background-image: cross-fade(var(--blue) 50%, var(--red)) }} "
        "#c {{ background-image: cross-fade(url(\"{0}\") 25%, blue) }} "
        "#o {{ background-image: cross-fade(100% url(\"{0}\"), 100% url(\"{1}\")) }} "
        "#l {{ background-color: white; background-image: cross-fade(url(\"{1}\") 50%) }}"
        "</style><div id=u></div><div id=v></div><div id=c></div><div id=o></div><div id=l></div>", red, blue);
    Viewed page(markup);
    page.frame();
    Array<uint8_t> pixels = page.paint();
    auto near = [&](uint32_t y, uint32_t expected) {
        uint32_t got = rgbAt(pixels, 20, y);
        for (uint32_t shift = 0; shift <= 16; shift += 8) {
            int32_t a = int32_t((got >> shift) & 0xff);
            int32_t b = int32_t((expected >> shift) & 0xff);
            if (a - b > 2 || b - a > 2)
                return false;
        }
        return true;
    };
    CHECK(near(4, 0x800080));
    CHECK(near(12, 0x800080));
    CHECK(near(20, 0x4000bf));
    CHECK(near(28, 0x800080));
    CHECK(near(36, 0x8080ff));
}

TEST_CASE("cross-fade() reads registered custom properties: their initial values, and their animated values") {
    // #i reads the initial value of --stat, 25%, and #s sets --night to 50% itself. #m animates --night from 0% to
    // 100%, which is 50% halfway: purple, as #s draws it.
    String red = squareImage(10, 10, "ff0000");
    String blue = squareImage(10, 10, "0000ff");
    String markup = format("<style>body {{ margin: 0 }} div {{ height: 8px; background-size: 100% 100% }} "
        "@property --night {{ syntax: '<percentage>'; inherits: false; initial-value: 0% }} "
        "@property --stat {{ syntax: '<percentage>'; inherits: false; initial-value: 25% }} "
        "@keyframes k {{ from {{ --night: 0% }} to {{ --night: 100% }} }} "
        "#i {{ background-image: cross-fade(url(\"{1}\") var(--stat), url(\"{0}\")) }} "
        "#s {{ --night: 50%; background-image: cross-fade(url(\"{1}\") var(--night), url(\"{0}\")) }} "
        "#m {{ background-image: cross-fade(url(\"{1}\") var(--night), url(\"{0}\")); animation: k 1000ms linear }}"
        "</style><div id=i></div><div id=s></div><div id=m></div>", red, blue);
    Viewed page(markup);
    auto near = [&](const Array<uint8_t>& pixels, uint32_t y, uint32_t expected) {
        uint32_t got = rgbAt(pixels, 20, y);
        for (uint32_t shift = 0; shift <= 16; shift += 8) {
            int32_t a = int32_t((got >> shift) & 0xff);
            int32_t b = int32_t((expected >> shift) & 0xff);
            if (a - b > 2 || b - a > 2)
                return false;
        }
        return true;
    };
    page.frame();
    Array<uint8_t> start = page.paint();
    CHECK(near(start, 4, 0xbf0040));
    CHECK(near(start, 12, 0x800080));
    CHECK(near(start, 20, 0xff0000));
    // The frame made the animation ready, and it plays from its time.
    page.now += 500;
    page.frame();
    Array<uint8_t> half = page.paint();
    CHECK(near(half, 20, 0x800080));
}

TEST_CASE("cross-fade() masks as the average of its images, and a cross-fade() within one is an image of it") {
    // Black at 50% leaves half the mask, and half of that within a cross-fade() whose other half is black leaves three
    // quarters. The red boxes draw on a transparent canvas, so their red is their coverage.
    Viewed page("<style>body { margin: 0 } div { height: 20px; background: red } #half { mask-image: cross-fade(black 50%) } "
        "#nested { mask-image: cross-fade(cross-fade(black 50%) 50%, linear-gradient(black, black) 50%) }"
        "</style><div id=half></div><div id=nested></div>");
    page.frame();
    Array<uint8_t> pixels = page.paint();
    auto red = [&](uint32_t y) { return int32_t(redAt(pixels, 20, y)); };
    CHECK(red(10) >= 126);
    CHECK(red(10) <= 130);
    CHECK(red(30) >= 190);
    CHECK(red(30) <= 193);
}

TEST_CASE("cross-fade() has the average of its images' natural sizes, weighted by their percentages") {
    // 75% of 40 by 20 and 25% of 20 by 40 is 35 by 25. The colors have no size and take no part.
    String wide = squareImage(40, 20, "ff0000");
    String tall = squareImage(20, 40, "ff0000");
    String markup = format("<style>body {{ margin: 0 }} div {{ height: 40px; background-repeat: no-repeat; "
        "background-image: cross-fade(url(\"{0}\") 37.5%, url(\"{1}\") 12.5%, red) }}</style><div></div>", wide, tall);
    Viewed page(markup);
    page.frame();
    Array<uint8_t> pixels = page.paint();
    CHECK(rgbAt(pixels, 34, 24) == 0xff0000);
    CHECK(rgbAt(pixels, 36, 10) == 0);
    CHECK(rgbAt(pixels, 10, 26) == 0);
}

TEST_CASE("image() of a color is a solid image of no natural size, alone and within cross-fade()") {
    // A solid image fills the area that sizes it. Green at half and transparent at half is half-transparent green.
    Viewed page("<style>body { margin: 0 } div { height: 10px; background-repeat: no-repeat } "
        "#solid { background-image: image(rgb(0, 128, 0)) } "
        "#faded { background-color: white; background-image: cross-fade(image(rgb(0, 0, 255)) 50%, transparent) }"
        "</style><div id=solid></div><div id=faded></div>");
    page.frame();
    Array<uint8_t> pixels = page.paint();
    CHECK(rgbAt(pixels, 35, 5) == 0x008000);
    uint32_t faded = rgbAt(pixels, 35, 15);
    CHECK((faded >> 16) >= 126);
    CHECK((faded >> 16) <= 129);
    CHECK((faded & 0xff) == 0xff);
}

TEST_CASE("generated content and markers show image-set() and cross-fade() at their natural sizes, once they load") {
    // The PNG is 10 by 10 red, and loads after the first frame, which projects each pseudo-element again. Until then,
    // image-set() has no box, as a missing image has none. In ::before, image-set() at 0.5x makes it 20 by 20, and
    // cross-fade() of it alone at 100% is 10 by 10. A marker's image-set() at 2x is 5 by 5.
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    Array<uint8_t> red(10 * 10 * 4);
    for (uint32_t i = 0; i < red.count(); i += 4) {
        red[i] = 255;
        red[i + 3] = 255;
    }
    PrPixelView pixels{red.data(), 40, {10, 10}};
    size_t size = 0;
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
    Array<uint8_t> png(size);
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
    {
        Viewed page("<style>body { margin: 0; line-height: 0 } div, ul { margin: 0; padding: 0 } "
            "#fade::before { content: cross-fade(url(http://test/red.png) 100%) } "
            "#set::before { content: image-set(url(http://test/red.png) 0.5x) } "
            "li { list-style: image-set(url(http://test/red.png) 2x) inside; font-size: 0 }"
            "</style><div id=set></div><ul id=list><li></li></ul><div id=fade></div>", images, &png, true);
        page.frame();
        CHECK(prCssElementGetBoundingClientRect(page.byId("list")).y == 0.0);
        CHECK(verified(prHtmlPagePresentation(page.page)));
        page.answer();
        page.frame();
        CHECK(prCssElementGetBoundingClientRect(page.byId("list")).y == 20.0);
        Array<uint8_t> drawn = page.paint();
        CHECK(rgbAt(drawn, 18, 15) == 0xff0000);
        CHECK(rgbAt(drawn, 22, 15) == 0);
        CHECK(rgbAt(drawn, 2, 22) == 0xff0000);
        CHECK(rgbAt(drawn, 7, 22) == 0);
        CHECK(rgbAt(drawn, 5, 30) == 0xff0000);
        CHECK(rgbAt(drawn, 12, 30) == 0);
        CHECK(verified(prHtmlPagePresentation(page.page)));
    }
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
}

TEST_CASE("a mask border of image-set() slices its raster image in pixels, and its auto widths are their size in px") {
    // The PNG is 10 by 10: a transparent frame 2 pixels wide around opaque red. Sliced 2 in, at 2x, each auto width is
    // 1px, so the frame masks the outer px of the box and the middle shows from 1px in. At 1x, the frame masks 2px.
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    Array<uint8_t> framed(10 * 10 * 4);
    for (uint32_t y = 2; y < 8; ++y) {
        for (uint32_t x = 2; x < 8; ++x) {
            framed[(y * 10 + x) * 4] = 255;
            framed[(y * 10 + x) * 4 + 3] = 255;
        }
    }
    PrPixelView pixels{framed.data(), 40, {10, 10}};
    size_t size = 0;
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
    Array<uint8_t> png(size);
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
    {
        Viewed page("<style>body { margin: 0 } div { width: 20px; height: 20px; background: red; "
            "mask-border-slice: 2 fill } #two { mask-border-source: image-set(url(http://test/a.png) 2x) } "
            "#one { mask-border-source: url(http://test/a.png) }</style><div id=two></div><div id=one></div>",
            images, &png);
        page.frame();
        page.fetcher.settle(prHtmlPageAgent(page.page));
        page.frame();
        Array<uint8_t> drawn = page.paint();
        CHECK(rgbAt(drawn, 0, 10) == 0);
        CHECK(rgbAt(drawn, 1, 10) == 0xff0000);
        CHECK(rgbAt(drawn, 10, 10) == 0xff0000);
        CHECK(rgbAt(drawn, 1, 30) == 0);
        CHECK(rgbAt(drawn, 2, 30) == 0xff0000);
    }
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
}

TEST_CASE("a mask's layers and its border point at their images' stops once the border has resolved too") {
    // The border's cross-fade() of many gradients grows the scratch arrays that the layers' gradients were resolved
    // into. The layer masks the box's left half, and the border, sliced to nothing, masks nothing.
    String stops;
    for (uint32_t i = 0; i < 64; ++i)
        stops = format("{}, linear-gradient(black, rgb({}, 0, 0) 50%, black) 1%", stops, i);
    String markup = format("<style>body {{ margin: 0 }} div {{ width: 40px; height: 20px; background: red; "
        "mask-image: linear-gradient(to right, black 50%, transparent 50%), linear-gradient(transparent, transparent); "
        "mask-border-source: cross-fade(white{0}); mask-border-slice: 0 }}</style><div></div>", stops);
    Viewed page(markup);
    page.frame();
    Array<uint8_t> drawn = page.paint();
    CHECK(rgbAt(drawn, 10, 10) == 0xff0000);
    CHECK(rgbAt(drawn, 30, 10) == 0);
}

TEST_CASE("an SVG image sets its text in the fonts of the page that shows it") {
    Viewed page("<style>body { margin: 0 } img { display: block }</style><img src=\"data:image/svg+xml,<svg "
        "xmlns='http://www.w3.org/2000/svg' width='40' height='40'><text y='36' font-size='40' "
        "fill='red'>H</text></svg>\">");
    page.fetcher.settle(prHtmlPageAgent(page.page));
    PrDrawList* list = prDrawListCreate();
    prHtmlViewFlush(page.view);
    prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
    Array<uint8_t> drawn = presentation(list);
    prDrawListRelease(list);
    uint32_t painted = 0;
    for (uint32_t i = 0; i < drawn.count(); i += 4)
        painted += drawn[i + 3] != 0 ? 1 : 0;
    CHECK(painted > 100);
}

TEST_CASE("an SVG image without a width or a height draws at the size it is shown, as an img and as a background") {
    // No natural size: the image fills the box. A viewBox alone gives a ratio, which the viewBox's own
    // preserveAspectRatio fits into the box.
    const char* full = "data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg'><rect width='100%25' "
        "height='100%25' fill='red'/></svg>";
    const char* square = "data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 10 10'><rect "
        "width='10' height='10' fill='red'/></svg>";
    String html = format("<style>body {{ margin: 0 }} img, div {{ display: block; width: 40px; height: 10px }}"
        "</style><img src=\"{0}\"><img src=\"{1}\"><div style=\"background-image: url(&quot;{0}&quot;)\"></div>",
        full, square);
    Viewed page(html);
    PrDomAgent* agent = prHtmlPageAgent(page.page);
    page.fetcher.settle(agent);
    page.frame();
    PrDrawList* list = prDrawListCreate();
    prHtmlViewFlush(page.view);
    prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
    Array<uint8_t> drawn = presentation(list);
    prDrawListRelease(list);
    CHECK(rgbAt(drawn, 2, 5) == 0xff0000);
    CHECK(rgbAt(drawn, 37, 5) == 0xff0000);
    // The square is 10 by 10 in the middle of the 40 by 10 box.
    CHECK(rgbAt(drawn, 20, 15) == 0xff0000);
    CHECK(rgbAt(drawn, 5, 15) == 0);
    CHECK(rgbAt(drawn, 2, 25) == 0xff0000);
    CHECK(rgbAt(drawn, 37, 25) == 0xff0000);
    CHECK(verified(prHtmlPagePresentation(page.page)));
}

TEST_CASE("an SVG image's root background fills the image, as the background of its canvas") {
    Viewed page("<style>body { margin: 0 } img { display: block; width: 40px }</style><img src=\"data:image/svg+xml,"
        "<svg xmlns='http://www.w3.org/2000/svg' width='20' height='10' style='background: blue'><rect "
        "width='5' height='5' fill='red'/></svg>\">");
    PrDomAgent* agent = prHtmlPageAgent(page.page);
    page.fetcher.settle(agent);
    page.frame();
    PrDrawList* list = prDrawListCreate();
    prHtmlViewFlush(page.view);
    prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
    Array<uint8_t> drawn = presentation(list);
    prDrawListRelease(list);
    CHECK(rgbAt(drawn, 5, 5) == 0xff0000);
    CHECK(rgbAt(drawn, 30, 15) == 0x0000ff);
}

TEST_CASE("an iframe shows its document in its slot, laid out in a viewport of its content box") {
    Viewed page("<style>body { margin: 0 } iframe { display: block; border: 0; width: 40px; height: 20px }</style>"
        "<iframe id=f srcdoc=\"<style>html { background: rgb(255, 0, 0) } div { height: 5px }</style><div></div>\">"
        "</iframe>");
    // The rendering update sizes the iframe's viewport from its content box, then lays its document out there, and the
    // frame that it commits shows both.
    page.frame();
    PrDomElement* frame = page.byId("f");
    PrHtmlWindow* inner =
        prHtmlElementContentWindow(prHtmlElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(frame))));
    REQUIRE(inner != nullptr);
    CHECK(prHtmlWindowInnerWidth(inner) == 40);
    prLayoutCompositorFrame(page.compositor);
    REQUIRE(!page.pixels.isEmpty());
    CHECK(redAt(page.pixels, 10, 10) == 255);
    CHECK(redAt(page.pixels, 10, 30) == 0);

    // Recorded immediately, the document shows the same.
    PrDrawList* list = prDrawListCreate();
    prHtmlViewFlush(page.view);
    prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
    Array<uint8_t> painted = presentation(list);
    prDrawListRelease(list);
    CHECK(redAt(painted, 10, 10) == 255);
    CHECK(redAt(painted, 10, 30) == 0);
}

TEST_CASE("a frame whose browsing context an iframe replaces shows the new one, in the same slot") {
    Viewed page("<style>body { margin: 0 } iframe { display: block; border: 0; width: 40px; height: 20px }</style>"
        "<iframe id=f srcdoc=\"<style>html { background: rgb(255, 0, 0) }</style>\"></iframe>");
    page.frame();
    // The new document takes a browsing context of its own in the iframe, and a task destroys the old one, which the
    // view's next updates must not read.
    prDomElementSetAttribute(page.byId("f"), "srcdoc", "<style>html { background: rgb(0, 0, 255) }</style>");
    while (page.runNextTask()) {
    }
    PrAppEvent scroll{.kind = PrAppEventKind_Scroll};
    page.input(scroll);
    page.frame();
    // The new document is laid out in the iframe's content box.
    PrHtmlWindow* inner = prHtmlElementContentWindow(
        prHtmlElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(page.byId("f")))));
    REQUIRE(inner != nullptr);
    CHECK(prHtmlWindowInnerWidth(inner) == 40);
    prLayoutCompositorFrame(page.compositor);
    REQUIRE(!page.pixels.isEmpty());
    CHECK(redAt(page.pixels, 10, 10) == 0);
}

TEST_CASE("an iframe's document is laid out in its iframe's content box before its parent is shown, and keeps a scroll") {
    Viewed page("<style>body { margin: 0 } iframe { display: block; border: 0; width: 40px; height: 20px }</style>"
        "<iframe id=f srcdoc=\"<style>body { margin: 0 } div { height: 30px }</style><div></div>"
        "<div style='height: 20px; background: rgb(255, 0, 0)'></div><div></div>\"></iframe>");
    PrDomElement* frame = page.byId("f");
    PrHtmlWindow* inner =
        prHtmlElementContentWindow(prHtmlElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(frame))));
    REQUIRE(inner != nullptr);
    // No rendering update has sized the frame yet: a script's query reads the iframe's content box.
    CHECK(prHtmlWindowInnerWidth(inner) == 40);
    CHECK(prHtmlWindowInnerHeight(inner) == 20);
    // The document is 80px tall in a 20px viewport, so it scrolls to the red band, 30px down.
    PrCssScrollToOptions options{.hasTop = true, .top = 30};
    prHtmlWindowScroll(inner, &options);
    CHECK(prHtmlWindowScrollY(inner) == 30);
    PrDrawList* list = prDrawListCreate();
    prHtmlViewFlush(page.view);
    prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
    Array<uint8_t> painted = presentation(list);
    prDrawListRelease(list);
    CHECK(redAt(painted, 10, 10) == 255);
}

TEST_CASE("a rendering update runs each step for the frames of its tree in shadow-including tree order") {
    Viewed page("<iframe id=a srcdoc=a></iframe><div id=host></div><iframe id=c srcdoc=c></iframe>");
    // The frame in the shadow tree is made last, and comes before c in shadow-including tree order.
    PrDomShadowRoot* shadow = nullptr;
    PrDomShadowRootInit init = prDomShadowRootInitDefault(PrDomShadowRootMode_Open);
    REQUIRE(prDomElementAttachShadow(page.byId("host"), &init, &shadow) == PrStatus_Ok);
    PrDomElement* b = nullptr;
    REQUIRE(prDomElementCreate(page.document(), "iframe", nullptr, &b) == PrStatus_Ok);
    prDomElementSetAttribute(b, "srcdoc", "b");
    prDomNodeAppendChild(prDomShadowRootAsNode(shadow), prDomElementAsNode(b));
    for (uint32_t i = 0; i < 100 && page.runNextTask(); ++i) {
    }
    auto windowOf = [](PrDomElement* element) {
        PrHtmlWindow* window =
            prHtmlElementContentWindow(prHtmlElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(element))));
        REQUIRE(window != nullptr);
        return window;
    };
    struct Request {
        String* order;
        char name;
    };
    String order;
    Request requests[] = {{&order, 't'}, {&order, 'a'}, {&order, 'b'}, {&order, 'c'}};
    PrHtmlWindow* windows[] = {prHtmlPageWindow(page.page), windowOf(page.byId("a")), windowOf(b), windowOf(page.byId("c"))};
    // Requested in another order, the callbacks run in the order of the windows.
    const uint32_t kRequested[] = {3, 1, 2, 0};
    for (uint32_t i : kRequested) {
        PrHtmlFrameRequestCallback callback{
            .invoke = [](void* PR_NULLABLE context, double) {
                Request* request = static_cast<Request*>(context);
                request->order->append(PrStringView{&request->name, 1});
            },
            .context = &requests[i],
        };
        prHtmlWindowRequestAnimationFrame(windows[i], &callback);
    }
    REQUIRE(page.frame());
    CHECK(order == "tabc");
}

TEST_CASE("a view of a render-blocked document wants no rendering update until the document can render") {
    Array<uint8_t> sheet;
    Viewed page("<link rel=stylesheet href=a.css><p>x", nullptr, &sheet, true, "https://example.test/");
    REQUIRE(prHtmlPageIsRenderBlocked(page.page));
    // The view has not shown the document, but nothing that it could show waits for an update.
    CHECK_FALSE(prHtmlPageRendersNext(page.page));
    page.answer("a.css", "p { color: red }", "text/css");
    CHECK_FALSE(prHtmlPageIsRenderBlocked(page.page));
    CHECK(prHtmlPageRendersNext(page.page));
    CHECK(page.frame());
}

TEST_CASE("a rendering update runs every document's animation frame callbacks before any document's resize observers") {
    Viewed page("<div id=o></div><iframe id=a srcdoc=a></iframe>");
    for (uint32_t i = 0; i < 100 && page.runNextTask(); ++i) {
    }
    String order;
    PrCssResizeCallback observed{
        .invoke = [](void* PR_NULLABLE context, PrCssResizeObserver*, const PrCssResizeObserverEntry*, uint32_t) {
            static_cast<String*>(context)->append("R");
        },
        .context = &order,
    };
    PrCssResizeObserver* observer = prCssResizeObserverCreate(page.document(), &observed);
    prCssResizeObserverObserve(observer, page.byId("o"), PrCssResizeObserverBox_ContentBox);
    PrHtmlFrameRequestCallback top{
        .invoke = [](void* PR_NULLABLE context, double) { static_cast<String*>(context)->append("t"); },
        .context = &order,
    };
    PrHtmlFrameRequestCallback framed{
        .invoke = [](void* PR_NULLABLE context, double) { static_cast<String*>(context)->append("a"); },
        .context = &order,
    };
    prHtmlWindowRequestAnimationFrame(prHtmlPageWindow(page.page), &top);
    prHtmlWindowRequestAnimationFrame(
        prHtmlElementContentWindow(prHtmlElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(page.byId("a"))))), &framed);
    REQUIRE(page.frame());
    CHECK(order == "taR");
    prCssResizeObserverRelease(observer);
}

TEST_CASE("what the focus fix-up's events change is settled before the frame shows it") {
    // The input loses its box in a callback, so the update takes its focus, and its blur starts an animation that hides
    // the box, which the compositor plays once the frame makes it ready.
    Viewed page("<style>body { margin: 0 } @keyframes hide { from, to { opacity: 0 } }"
        "#b { position: fixed; top: 0; left: 0; width: 40px; height: 40px; background: rgb(255, 0, 0) }"
        "#b.gone { animation: hide 100s }</style><div id=b></div><input id=i>");
    page.frame();
    prHtmlFocus(page.byId("i"), nullptr);
    PrDomEventListener blurred{
        [](void* context, PrDomEvent*) { prDomElementSetAttribute(static_cast<PrDomElement*>(context), "class", "gone"); },
        page.byId("b"),
        0,
        nullptr,
        nullptr,
    };
    prDomEventTargetAddEventListener(prDomNodeAsEventTarget(prDomElementAsNode(page.byId("i"))), "blur", &blurred, nullptr);
    PrHtmlFrameRequestCallback hide{
        .invoke = [](void* PR_NULLABLE context, double) {
            prDomElementSetAttribute(static_cast<PrDomElement*>(context), "style", "display: none");
        },
        .context = page.byId("i"),
    };
    prHtmlWindowRequestAnimationFrame(prHtmlPageWindow(page.page), &hide);
    REQUIRE(page.frame());
    CHECK(prHtmlActiveElement(prDomDocumentAsNode(page.document())) != page.byId("i"));
    prLayoutCompositorFrame(page.compositor);
    CHECK(rgbAt(page.pixels, 20, 20) != 0xff0000);
}

TEST_CASE("a frame whose iframe a callback removes takes no further step of the update, and leaves the compositor") {
    Viewed page("<iframe id=a srcdoc=a></iframe>");
    for (uint32_t i = 0; i < 100 && page.runNextTask(); ++i) {
    }
    page.frame();
    PrDomElement* iframe = page.byId("a");
    PrHtmlWindow* framed =
        prHtmlElementContentWindow(prHtmlElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(iframe))));
    REQUIRE(framed != nullptr);
    String order;
    struct Removal {
        String* order;
        PrDomElement* iframe;
    } removal{&order, iframe};
    PrHtmlFrameRequestCallback top{
        .invoke = [](void* PR_NULLABLE context, double) {
            Removal* r = static_cast<Removal*>(context);
            r->order->append("t");
            prDomNodeRemove(prDomElementAsNode(r->iframe));
        },
        .context = &removal,
    };
    PrHtmlFrameRequestCallback child{
        .invoke = [](void* PR_NULLABLE context, double) { static_cast<String*>(context)->append("a"); },
        .context = &order,
    };
    prHtmlWindowRequestAnimationFrame(prHtmlPageWindow(page.page), &top);
    prHtmlWindowRequestAnimationFrame(framed, &child);
    REQUIRE(page.frame());
    CHECK(order == "t");
    CHECK(page.last.documents == 1);
}

TEST_CASE("a change that an animation frame callback reverts is never shown") {
    Viewed page("<style>body { margin: 0 } #d { width: 40px; height: 40px; background: rgb(0, 255, 0) }</style>"
        "<div id=d></div>");
    page.frame();
    prLayoutCompositorFrame(page.compositor);
    // A task turns the box red, and the next frame's callback turns it green again before the frame shows it.
    prDomElementSetAttribute(page.byId("d"), "style", "background: rgb(255, 0, 0)");
    PrHtmlFrameRequestCallback revert{
        .invoke = [](void* PR_NULLABLE context, double) {
            prDomElementRemoveAttribute(static_cast<PrDomElement*>(context), "style");
        },
        .context = page.byId("d"),
    };
    prHtmlWindowRequestAnimationFrame(prHtmlPageWindow(page.page), &revert);
    // The update commits once, after the callback, so no frame of the compositor can show the red.
    uint32_t frames = page.frames;
    REQUIRE(page.frame());
    CHECK(page.frames == frames + 1);
    prLayoutCompositorFrame(page.compositor);
    CHECK(rgbAt(page.pixels, 20, 20) == 0x00ff00);
}

TEST_CASE("a point of a frame's viewport maps to the view's viewport through the frame's content box") {
    ViewedFrame page("");
    PrVec2 at{};
    REQUIRE(prHtmlViewMapFromWindow(page.view, page.frameWindow(), PrVec2{5, 6}, &at));
    CHECK(at.x == 15.0f);
    CHECK(at.y == 16.0f);
    REQUIRE(prHtmlViewMapFromWindow(page.view, prHtmlPageWindow(page.page), PrVec2{5, 6}, &at));
    CHECK(at.x == 5.0f);
    // A frame that scrolls its parent moves with it.
    PrCssScrollToOptions to{.hasTop = true, .top = 4};
    prHtmlWindowScroll(prHtmlPageWindow(page.page), &to);
    REQUIRE(prHtmlViewMapFromWindow(page.view, page.frameWindow(), PrVec2{5, 6}, &at));
    CHECK(at.y == 12.0f);
}

TEST_CASE("a scroll-driven animation draws its timeline's start in the first frame, before its container scrolls") {
    // A bar that scroll() scales across from nothing, at the top of a scroll container whose content scrolls.
    Viewed page("<style>body { margin: 0 } #s { width: 40px; height: 40px; overflow: hidden }"
        "@keyframes grow { from { scale: 0 1 } to { scale: 1 1 } } #c { height: 100px }"
        "#b { height: 10px; transform-origin: left; background: rgb(255, 0, 0); animation: grow linear both;"
        " animation-timeline: scroll() }</style><div id=s><div id=b></div><div id=c></div></div>");
    PrDrawList* list = prDrawListCreate();
    prHtmlViewFlush(page.view);
    prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
    Array<uint8_t> drawn = presentation(list);
    prDrawListRelease(list);
    // At a scroll offset of zero the timeline is at 0%, which scales the bar to nothing.
    CHECK(redAt(drawn, 20, 5) == 0);
}

TEST_CASE("an iframe's document prefers the iframe's color scheme, and paints an opaque canvas where its own differs") {
    Viewed page("<style>body { margin: 0 } iframe { display: block; border: 0; width: 40px; height: 12px; margin-bottom: "
        "1px }</style><iframe style='color-scheme: light' srcdoc=\"<html style='color-scheme: dark'>\"></iframe>"
        "<iframe style='color-scheme: dark' srcdoc=\"<html style='color-scheme: dark'>\"></iframe>"
        "<iframe style='color-scheme: dark' srcdoc=\"<style>@media (prefers-color-scheme: dark) { html { "
        "background: rgb(0, 0, 255) } }</style>\"></iframe>");
    page.frame();
    PrDrawList* list = prDrawListCreate();
    // The page's own canvas is the light Canvas, which the host fills.
    prHtmlViewFlush(page.view);
    PrColor canvas = prColorFromColor16(prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list));
    CHECK(canvas.r == 1.0f);
    CHECK(canvas.a == 1.0f);
    Array<uint8_t> painted = presentation(list);
    prDrawListRelease(list);
    auto at = [&](uint32_t y, uint32_t channel) { return painted[(uint32_t(y) * 40 + 20) * 4 + channel]; };
    // A light iframe around a dark document: the dark Canvas, opaque.
    CHECK(at(6, 3) == 255);
    CHECK(at(6, 0) < 64);
    // A dark iframe around a dark document: a transparent canvas.
    CHECK(at(19, 3) == 0);
    // A dark iframe: its document prefers dark.
    CHECK(at(32, 2) == 255);
    CHECK(at(32, 0) == 0);
}

TEST_CASE("a compositor's frame shows the composited animations at the time of its clock") {
    Viewed page("<style>body { margin: 0 } div { width: 20px; height: 20px; background: rgb(255, 0, 0) }"
        "@keyframes move { from { transform: none } to { transform: translateX(20px) } }"
        "#m { animation: move 1000ms linear }</style><div id=m></div>");
    PrCssPresentation* dom = prHtmlPagePresentation(page.page);
    auto paintAt = [&](double time) {
        page.now = time;
        PrDrawList* list = prDrawListCreate();
        prHtmlViewFlush(page.view);
        prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
        Array<uint8_t> drawn = presentation(list);
        prDrawListRelease(list);
        return drawn;
    };
    Array<uint8_t> start = paintAt(0);
    CHECK(prCssPresentationTracks(dom, nullptr, 0) == 1);
    CHECK(redAt(start, 5, 10) == 255);
    CHECK(redAt(start, 35, 10) == 0);
    // Halfway, the box has moved by 10px, as a compositor's frame at that time shows it.
    Array<uint8_t> half = paintAt(500);
    CHECK(redAt(half, 5, 10) == 0);
    CHECK(redAt(half, 25, 10) == 255);
}

TEST_CASE("a compositor's frame shows a scroll-driven animation at the offset that it scrolled to, with no update") {
    // The document's time origin is past zero, which a scroll's timeline does not count from.
    Viewed page("<p>");
    page.now = 5000;
    REQUIRE(prHtmlPageLoad(page.page, "<style>body { margin: 0 } div { height: 1040px }"
        "@keyframes fade { from { opacity: 1 } to { opacity: 0 } }"
        "#m { position: fixed; top: 0; margin: 0; width: 20px; height: 20px; background: rgb(255, 0, 0); animation: fade linear; "
        "animation-timeline: scroll(root) }</style><div></div><p id=m></p>", "about:blank", nullptr) == PrStatus_Ok);
    prHtmlViewSetViewport(page.view, PrVec2{40, 40});
    // The rendering updates find the timeline active and make the animation ready.
    while (page.now < 5100 && page.runNextTask()) {
    }
    page.frame();
    auto paint = [&] {
        PrDrawList* list = prDrawListCreate();
        prHtmlViewFlush(page.view);
        prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
        Array<uint8_t> drawn = presentation(list);
        prDrawListRelease(list);
        return drawn;
    };
    CHECK(redAt(paint(), 5, 10) == 255);
    REQUIRE(prCssPresentationTracks(prHtmlPagePresentation(page.page), nullptr, 0) == 1);
    // The compositor scrolls halfway through the 1000px of the root's range, and its next frame shows the box half
    // faded, though the document has not updated.
    prLayoutCompositorScroll(page.compositor, 0, kPrLayoutNodeNone, prLayoutVecFromPx(PrVec2{0, 500}));
    uint8_t half = redAt(paint(), 5, 10);
    CHECK(half > 120);
    CHECK(half < 136);
    prLayoutCompositorScroll(page.compositor, 0, kPrLayoutNodeNone, prLayoutVecFromPx(PrVec2{0, 500}));
    CHECK(redAt(paint(), 5, 10) == 0);
    // The track moves only as the root scrolls, so the compositor wants no frame for it as the clock runs.
    page.now += 100;
    CHECK_FALSE(prLayoutCompositorWantsFrame(page.compositor));
}

TEST_CASE("a compositor hands the document the scrolls of a container whose offset drives what it does not animate") {
    // The container's timeline drives #m's color, which only the document computes, from red to blue over the
    // container's 100px range.
    Viewed page(timelinePage("from { background-color: rgb(255, 0, 0) } to { background-color: rgb(0, 0, 255) }"));
    page.reduceMotion();
    page.frame();
    PrLayoutNode container = prCssPresentationLayoutNode(prHtmlPagePresentation(page.page),
        prDomElementAsNode(page.byId("s")));
    CHECK(rgbAt(page.paint(), 5, 5) == 0x00ff00);
    CHECK(redAt(composited(page), 5, 30) == 255);

    // The compositor takes the scroll for the document, and its frames show the container where the document drew it,
    // with the color that drew it, until the next rendering update commits both.
    CHECK(prLayoutCompositorScroll(page.compositor, 0, container, prLayoutVecFromPx(PrVec2{0, 50})) ==
        prLayoutVecFromPx(PrVec2{0, 50}));
    Array<uint8_t> waiting = composited(page);
    CHECK(rgbAt(waiting, 5, 5) == 0x00ff00);
    CHECK(redAt(waiting, 5, 30) == 255);
    CHECK(prLayoutCompositorHasScrolls(page.compositor, &kPresented, 1));
    page.frame();
    CHECK(prCssElementScrollTop(page.byId("s")) == 50.0);
    Array<uint8_t> shown = composited(page);
    CHECK(rgbAt(shown, 5, 5) == 0x0000ff);
    CHECK(redAt(shown, 5, 30) > 120);
    CHECK(redAt(shown, 5, 30) < 136);

    // A wheel over the container does not wait for the document, which learns of the scroll at once.
    PrAppEvent event = wheelAt(PrVec2{5, 5}, -20, page.clock.at(0));
    CHECK(prHtmlViewEvent(page.view, &event) == PrHtmlViewEventResult_Handled);
    CHECK(prCssElementScrollTop(page.byId("s")) == 30.0);
    CHECK(redAt(composited(page), 5, 30) > 120);
    page.frame();
    shown = composited(page);
    CHECK(redAt(shown, 5, 30) > 171);
    CHECK(redAt(shown, 5, 30) < 187);

    // A paused animation stays where it is as the container scrolls, so the compositor scrolls the container.
    prDomElementSetAttribute(page.byId("m"), "style", "animation-play-state: paused");
    page.frame();
    prLayoutCompositorScroll(page.compositor, 0, container, prLayoutVecFromPx(PrVec2{0, -30}));
    CHECK(rgbAt(composited(page), 5, 5) == 0x00ff00);
}

TEST_CASE("a compositor scrolls a container whose timeline drives only what it animates itself") {
    Viewed page(timelinePage("from { opacity: 1 } to { opacity: 0 }"));
    page.frame();
    PrLayoutNode container = prCssPresentationLayoutNode(prHtmlPagePresentation(page.page),
        prDomElementAsNode(page.byId("s")));
    prLayoutCompositorScroll(page.compositor, 0, container, prLayoutVecFromPx(PrVec2{0, 50}));
    Array<uint8_t> shown = composited(page);
    CHECK(rgbAt(shown, 5, 5) == 0x0000ff);
    CHECK(redAt(shown, 5, 30) > 120);
    CHECK(redAt(shown, 5, 30) < 136);
}

TEST_CASE("a scroll-driven animation that the document finished plays again on the compositor as it scrolls back") {
    Viewed page("<p>");
    REQUIRE(prHtmlPageLoad(page.page, "<style>body { margin: 0 } div { height: 1040px }"
        "@keyframes fade { from { opacity: 1 } to { opacity: 0 } }"
        "p { position: fixed; top: 0; margin: 0; width: 10px; height: 20px; background: rgb(255, 0, 0); "
        "animation: fade linear; animation-timeline: scroll(root); animation-range: 0% 50% }"
        "#m { left: 0 } #f { left: 10px; animation-fill-mode: forwards }</style><div></div><p id=m></p><p id=f></p>",
        "about:blank", nullptr) == PrStatus_Ok);
    prHtmlViewSetViewport(page.view, PrVec2{40, 40});
    // Gives the document the compositor's offsets, and runs its rendering updates for a while.
    auto update = [&] {
        page.frame();
        for (double until = page.now + 100; page.now < until && page.runNextTask();) {
        }
        page.frame();
    };
    auto paint = [&] {
        PrDrawList* list = prDrawListCreate();
        prHtmlViewFlush(page.view);
        prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
        Array<uint8_t> drawn = presentation(list);
        prDrawListRelease(list);
        return drawn;
    };
    update();
    // Past the end of their range, at 750px of 1000px, both animations finish: #m shows its base and #f fills.
    prLayoutCompositorScroll(page.compositor, 0, kPrLayoutNodeNone, prLayoutVecFromPx(PrVec2{0, 750}));
    update();
    Array<uint8_t> past = paint();
    CHECK(redAt(past, 5, 10) == 255);
    CHECK(redAt(past, 15, 10) == 0);
    // A change elsewhere commits the scene with #f's track.
    prDomElementSetAttribute(page.byId("m"), "class", "changed");
    update();
    // Back at a quarter, halfway through their range, the compositor shows both half faded before the document updates,
    // and so do the document's styles after it.
    prLayoutCompositorScroll(page.compositor, 0, kPrLayoutNodeNone, prLayoutVecFromPx(PrVec2{0, -500}));
    Array<uint8_t> scrolled = composited(page);
    CHECK(redAt(scrolled, 5, 10) > 120);
    CHECK(redAt(scrolled, 5, 10) < 136);
    CHECK(redAt(scrolled, 15, 10) > 120);
    CHECK(redAt(scrolled, 15, 10) < 136);
    update();
    Array<uint8_t> back = paint();
    CHECK(redAt(back, 5, 10) > 120);
    CHECK(redAt(back, 5, 10) < 136);
    CHECK(redAt(back, 15, 10) > 120);
    CHECK(redAt(back, 15, 10) < 136);
}

TEST_CASE("a compositor's frame shows a composited animation of a document whose time origin is past zero") {
    Viewed page("<p>");
    // The document loads at 5s on the clock, which its timeline counts from, and the compositor reads the clock.
    page.now = 5000;
    REQUIRE(prHtmlPageLoad(page.page, "<style>body { margin: 0 } div { width: 20px; height: 20px; "
        "background: rgb(255, 0, 0) } @keyframes fade { from { opacity: 1 } to { opacity: 0 } }"
        "#m { animation: fade 1000ms linear }</style><div id=m></div>", "about:blank", nullptr) == PrStatus_Ok);
    auto paintAt = [&](double time) {
        page.now = time;
        page.frame();
        PrDrawList* list = prDrawListCreate();
        prHtmlViewFlush(page.view);
        prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
        Array<uint8_t> drawn = presentation(list);
        prDrawListRelease(list);
        return drawn;
    };
    paintAt(5000);
    CHECK(prCssPresentationTracks(prHtmlPagePresentation(page.page), nullptr, 0) == 1);
    // Halfway through, the box is half faded, as the compositor samples the animation at its clock's time.
    Array<uint8_t> half = paintAt(5500);
    CHECK(redAt(half, 5, 10) > 96);
    CHECK(redAt(half, 5, 10) < 160);
}

TEST_CASE("an important declaration overrides an animation of its property, composited or not") {
    Viewed page("<style>body { margin: 0 } div { width: 20px; height: 20px; background: rgb(255, 0, 0) }"
        "@keyframes move { from { transform: none; margin-left: 0 } to { transform: translateX(20px); margin-left: 20px } }"
        "#m { animation: move 1000ms linear; transform: none !important; margin-left: 0 !important }</style><div id=m></div>");
    // The animation starts at the first frame, and is halfway at 500.
    page.frame();
    page.now = 500;
    PrDrawList* list = prDrawListCreate();
    prHtmlViewFlush(page.view);
    prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
    Array<uint8_t> drawn = presentation(list);
    prDrawListRelease(list);
    CHECK(redAt(drawn, 5, 10) == 255);
    CHECK(redAt(drawn, 25, 10) == 0);
}

TEST_CASE("a view paints a composited 3D transform under its parent's perspective through the projection") {
    Viewed page("<style>body { margin: 0 } #p { perspective: 40px; width: 40px; height: 40px }"
        "#c { width: 40px; height: 40px; background: rgb(255, 0, 0) }"
        "@keyframes turn { from { transform: rotateY(0deg) } to { transform: rotateY(120deg) } }"
        "#c { animation: turn 1000ms linear }</style><div id=p><div id=c></div></div>");
    auto paintAt = [&](double time) {
        page.now = time;
        PrDrawList* list = prDrawListCreate();
        prHtmlViewFlush(page.view);
        prLayoutCompositorPlay(page.compositor, 0, prAffine2Identity(), list);
        Array<uint8_t> drawn = presentation(list);
        prDrawListRelease(list);
        return drawn;
    };
    Array<uint8_t> flat = paintAt(0);
    CHECK(redAt(flat, 2, 2) == 255);
    CHECK(redAt(flat, 37, 2) == 255);
    // At 30deg the near (left) edge grows past the box and the far (right) edge shrinks toward the center: the corner
    // at the far side's top is empty, and the near side still covers its middle.
    Array<uint8_t> turned = paintAt(250);
    CHECK(redAt(turned, 37, 1) == 0);
    CHECK(redAt(turned, 2, 20) == 255);
}

TEST_CASE("a page that the wheel scrolled keeps the reader's place as its window narrows and content grows above") {
    // Like most pages, it adapts its padding to the width, which changes values on the path to every anchor.
    String html = "<style>body { margin: 0; padding: 0 40px } p { margin: 0 0 16px }"
        "@media (max-width: 700px) { body { padding: 0 8px } }</style>";
    for (int i = 0; i < 80; ++i) {
        formatTo(html, "<p id=p{0}>Paragraph {0}", i);
        for (int j = 0; j < 4 + i % 7; ++j)
            html.append(" runs on with words that wrap at narrower widths");
        html.append("</p>");
    }
    Viewed page(html);
    PrHtmlWindow* window = prHtmlPageWindow(page.page);
    // Each frame of the host: the viewport at the window's size, an update that commits the last job's scene and starts
    // the next, and a present.
    auto frame = [&](PrVec2 extent) {
        prHtmlViewSetViewport(page.view, extent);
        page.frame();
        prLayoutCompositorFrame(page.compositor);
    };
    // The compositor's offset, which is what the window shows.
    auto shown = [&] {
        PrLayoutVec back = prLayoutCompositorScroll(page.compositor, 0, kPrLayoutNodeNone, prLayoutVecFromPx(PrVec2{0, -1e7f}));
        prLayoutCompositorScroll(page.compositor, 0, kPrLayoutNodeNone, PrLayoutVec{back.x, -back.y});
        return -double(prLayoutUnitToPx(back.y));
    };
    frame(PrVec2{800, 600});
    // The wheel scrolls to the middle of the page through the compositor.
    prLayoutCompositorScrollAt(page.compositor, 0, prLayoutVecFromPx(PrVec2{400, 300}), prLayoutVecFromPx(PrVec2{0, 2000}),
        PrLayoutWheelPhase_Unknown, false, page.clock.at(page.now));
    frame(PrVec2{800, 600});
    REQUIRE(prHtmlWindowScrollY(window) == 2000.0);
    PrDomElement* anchor = prCssDocumentElementFromPoint(page.document(), 60, 1);
    REQUIRE(anchor != nullptr);
    double top = prCssElementGetBoundingClientRect(anchor).y;

    // The window narrows a step each frame, as a user drags its edge, and the text above wraps onto more lines.
    for (float width = 780; width >= 500; width -= 20)
        frame(PrVec2{width, 600});
    CHECK(prHtmlWindowScrollY(window) > 2000.0);
    CHECK(prCssElementGetBoundingClientRect(anchor).y == doctest::Approx(top));
    CHECK(shown() == doctest::Approx(prHtmlWindowScrollY(window)));

    // Content grows above, as an image that loads would.
    double before = prHtmlWindowScrollY(window);
    prDomElementSetAttribute(page.byId("p2"), "style", "height: 900px");
    frame(PrVec2{500, 600});
    CHECK(prHtmlWindowScrollY(window) > before);
    CHECK(prCssElementGetBoundingClientRect(anchor).y == doctest::Approx(top));
    CHECK(shown() == doctest::Approx(prHtmlWindowScrollY(window)));
}

TEST_CASE("the wheel over a fixed box that cannot take it scrolls the page, the fixed box's containing block") {
    // A header fixed over the page, which clips what overflows it, so a user cannot scroll it
    // (css-overscroll-1/#scroll-chain).
    Viewed page("<style>body { margin: 0 } header { position: fixed; top: 0; left: 0; right: 0; height: 100px;"
        "overflow: hidden } header div { height: 300px }</style>"
        "<header><div></div></header><p style='height: 3000px'>Text</p>");
    frameOf(page);
    wheelDown(page, PrVec2{400, 50}, 500);
    CHECK(prHtmlWindowScrollY(prHtmlPageWindow(page.page)) == 500.0);
}

TEST_CASE("a gesture scrolls the container that its first scroll moved, and stops at that container's end") {
    Viewed page("<style>body { margin: 0 } #outer { overflow: auto; width: 180px; height: 80px } #outer > div {"
        "height: 240px } #inner { overflow: auto; width: 140px; height: 50px } #inner > div { height: 150px }</style>"
        "<div id=outer><div><div id=inner><div></div></div></div></div>");
    frameOf(page);
    // One gesture: the inner box takes it, to its end at 100, and the rest goes nowhere.
    wheelDown(page, PrVec2{50, 20}, 60);
    wheelDown(page, PrVec2{50, 20}, 60);
    wheelDown(page, PrVec2{50, 20}, 60);
    CHECK(prCssElementScrollTop(page.byId("inner")) == 100.0);
    CHECK(prCssElementScrollTop(page.byId("outer")) == 0.0);
    // The next gesture, after a pause, starts at the inner box's end, so it chains to the outer box, which it keeps.
    page.now += kPrLayoutWheelSequenceGap + 1;
    wheelDown(page, PrVec2{50, 20}, 30);
    CHECK(prCssElementScrollTop(page.byId("outer")) == 30.0);
    // A scroll at another point starts a new gesture too.
    wheelDown(page, PrVec2{60, 10}, -10);
    CHECK(prCssElementScrollTop(page.byId("inner")) == 90.0);
    CHECK(prCssElementScrollTop(page.byId("outer")) == 30.0);
}

TEST_CASE("a wheel sequence that the view scrolls keeps the container that it first moved, to that container's end") {
    Viewed page("<style>body { margin: 0 } #outer { overflow: auto; width: 180px; height: 80px } #outer > div {"
        "height: 240px } #inner { overflow: auto; width: 140px; height: 50px } #inner > div { height: 150px }</style>"
        "<div id=outer><div><div id=inner><div></div></div></div></div>");
    page.frame();
    // One sequence: the inner box takes it to its end at 100, and the rest goes nowhere.
    const double kTimes[] = {0, 50, 100};
    for (double time : kTimes) {
        PrAppEvent event = wheelAt(PrVec2{50, 20}, 60, page.clock.at(time));
        page.input(event);
    }
    CHECK(prCssElementScrollTop(page.byId("inner")) == 100.0);
    CHECK(prCssElementScrollTop(page.byId("outer")) == 0.0);
    // After a pause, the next sequence chains past the inner box at its end.
    PrAppEvent later = wheelAt(PrVec2{50, 20}, 30, page.clock.at(100 + kPrLayoutWheelSequenceGap + 100));
    page.input(later);
    CHECK(prCssElementScrollTop(page.byId("outer")) == 30.0);
}

TEST_CASE("a smooth scroll moves over the rendering updates, firing scroll at each and scrollend at its end") {
    Viewed page("<style>body { margin: 0 } .s { overflow: auto; width: 200px; height: 200px } .s > div { height: 3000px }"
        " #b { scroll-behavior: smooth }</style><div id=s class=s><div></div></div><div id=b class=s><div></div></div>");
    page.frame();
    // Runs the page's event loop for `milliseconds` of its clock, which runs its rendering updates.
    auto run = [&](double milliseconds) {
        for (double until = page.now + milliseconds; page.now < until && page.runNextTask();) {
        }
    };
    uint32_t scrolls = 0;
    uint32_t ends = 0;
    PrDomEventListener onScroll{
        [](void* context, PrDomEvent*) { ++*static_cast<uint32_t*>(context); },
        &scrolls,
        1,
        nullptr,
        nullptr,
    };
    PrDomEventListener onEnd{
        [](void* context, PrDomEvent*) { ++*static_cast<uint32_t*>(context); },
        &ends,
        1,
        nullptr,
        nullptr,
    };
    PrDomEventTarget* s = prDomNodeAsEventTarget(prDomElementAsNode(page.byId("s")));
    prDomEventTargetAddEventListener(s, "scroll", &onScroll, nullptr);
    prDomEventTargetAddEventListener(s, "scrollend", &onEnd, nullptr);
    PrCssScrollToOptions to{.hasTop = true, .behavior = PrCssScrollBehavior_Smooth, .top = 1000};
    prCssElementScroll(page.byId("s"), &to);
    CHECK(prCssElementScrollTop(page.byId("s")) == 0);
    run(100);
    double partway = prCssElementScrollTop(page.byId("s"));
    CHECK(partway > 0);
    CHECK(partway < 1000);
    CHECK(scrolls > 1);
    CHECK(ends == 0);
    run(1000);
    CHECK(prCssElementScrollTop(page.byId("s")) == 1000);
    CHECK(ends == 1);
    // A scroll that asks for auto moves as its box's scroll-behavior says.
    prCssElementSetScrollTop(page.byId("b"), 500);
    CHECK(prCssElementScrollTop(page.byId("b")) == 0);
    run(1000);
    CHECK(prCssElementScrollTop(page.byId("b")) == 500);
    // An instant scroll stops a smooth scroll that runs, where it puts the box.
    to.top = 0;
    prCssElementScroll(page.byId("s"), &to);
    run(50);
    PrCssScrollToOptions instant{.hasTop = true, .behavior = PrCssScrollBehavior_Instant, .top = 200};
    prCssElementScroll(page.byId("s"), &instant);
    CHECK(prCssElementScrollTop(page.byId("s")) == 200);
    run(1000);
    CHECK(prCssElementScrollTop(page.byId("s")) == 200);
}

TEST_CASE("keys and a wheel's notches scroll smoothly, and scrolls in quick succession add up") {
    Viewed page("<style>body { margin: 0 } #s { overflow: auto; height: 100px } #s div { height: 300px }</style>"
        "<div id=s tabindex=0><div></div></div>");
    page.frame();
    auto run = [&](double milliseconds) {
        for (double until = page.now + milliseconds; page.now < until && page.runNextTask();) {
        }
    };
    prHtmlFocus(page.byId("s"), nullptr);
    page.send(press(PrAppKey_Down, PrAppKeyCode_ArrowDown, ""));
    CHECK(prCssElementScrollTop(page.byId("s")) == 0);
    // A second press while the first scrolls goes on from where the first is heading.
    page.send(press(PrAppKey_Down, PrAppKeyCode_ArrowDown, ""));
    run(1000);
    CHECK(prCssElementScrollTop(page.byId("s")) == 80);
    // A wheel's notch is a line of 40 px, which the compositor moves smoothly, on its clock, which is the input's: its
    // frames step it, and the document takes its offsets. A trackpad's pixels move at once.
    prHtmlViewFlush(page.view);
    PrAppEvent event = wheelAt(PrVec2{10, 10}, 1, page.clock.at(page.now));
    event.scroll.unit = PrAppScrollUnit_Line;
    page.input(event);
    CHECK(prCssElementScrollTop(page.byId("s")) == 80);
    for (double until = page.now + 1000; page.now < until; page.now += 16) {
        prLayoutCompositorFrame(page.compositor);
        page.frame();
    }
    CHECK(prCssElementScrollTop(page.byId("s")) == 120);
    event = wheelAt(PrVec2{10, 10}, 30, page.clock.at(page.now + 1000));
    page.input(event);
    CHECK(prCssElementScrollTop(page.byId("s")) == 150);
}

TEST_CASE("a smooth scroll into view moves each scroll container to where an instant one would put it") {
    Viewed page("<style>body { margin: 0; height: 3000px } #outer { overflow: auto; width: 200px; height: 200px;"
        " margin-top: 1000px } #outer > div { height: 2000px; padding-top: 600px } #target { height: 50px }</style>"
        "<div id=outer><div><div id=target></div></div></div>");
    page.frame();
    // Runs the page's event loop for `milliseconds` of its clock, which runs its rendering updates.
    auto run = [&](double milliseconds) {
        for (double until = page.now + milliseconds; page.now < until && page.runNextTask();) {
        }
    };
    PrCssScrollIntoViewOptions options = prCssScrollIntoViewOptionsDefault();
    options.behavior = PrCssScrollBehavior_Smooth;
    prCssElementScrollIntoView(page.byId("target"), &options);
    // Nothing moves until the rendering updates move it.
    CHECK(prCssElementScrollTop(page.byId("outer")) == 0);
    CHECK(prHtmlWindowScrollY(prHtmlPageWindow(page.page)) == 0);
    run(2000);
    // The target's top meets the top of the outer box, whose top meets the top of the viewport.
    CHECK(prCssElementScrollTop(page.byId("outer")) == 600);
    CHECK(prHtmlWindowScrollY(prHtmlPageWindow(page.page)) == 1000);
}

TEST_CASE("a scrollbar's thumb drags its container's content, and a press on its track moves the thumb there") {
    Viewed page("<style>body { margin: 0 } #s { overflow-y: scroll; width: 200px; height: 200px } #s > div { height: "
        "1000px }</style><div id=s><div></div></div>");
    page.frame();
    uint32_t pressed = 0;
    PrDomEventListener listener{
        [](void* context, PrDomEvent*) { ++*static_cast<uint32_t*>(context); },
        &pressed,
        1,
        nullptr,
        nullptr,
    };
    prDomEventTargetAddEventListener(prDomNodeAsEventTarget(prDomElementAsNode(page.byId("s"))), "mousedown", &listener, nullptr);
    auto send = [&](PrAppEventKind kind, PrVec2 point) {
        PrAppEvent event{.kind = kind, .pointer = {.position = point}};
        page.input(event);
        page.frame();
    };
    // The vertical scrollbar runs down the right 15 px. Its track of 196 px past its insets holds a thumb of 200 / 1000
    // of it at its top, so a px of the thumb is 800 / 156.8 px of the scroll range.
    send(PrAppEventKind_PointerMove, PrVec2{192, 10});
    send(PrAppEventKind_PointerDown, PrVec2{192, 10});
    send(PrAppEventKind_PointerMove, PrVec2{192, 30});
    send(PrAppEventKind_PointerUp, PrVec2{192, 30});
    double dragged = prCssElementScrollTop(page.byId("s"));
    CHECK(dragged == doctest::Approx(20 * 800 / 156.8).epsilon(0.01));
    // Below the thumb, a press centers the thumb on the pointer, 2 px past the track's start and half the thumb's
    // length above the pointer, and the drag goes on from there.
    send(PrAppEventKind_PointerDown, PrVec2{192, 150});
    CHECK(prCssElementScrollTop(page.byId("s")) == doctest::Approx((150 - 19.6 - 2) * 800 / 156.8).epsilon(0.01));
    send(PrAppEventKind_PointerMove, PrVec2{192, 160});
    send(PrAppEventKind_PointerUp, PrVec2{192, 160});
    CHECK(prCssElementScrollTop(page.byId("s")) == doctest::Approx((160 - 19.6 - 2) * 800 / 156.8).epsilon(0.01));
    CHECK(pressed == 0);
    // A press on the content is the page's.
    send(PrAppEventKind_PointerDown, PrVec2{50, 50});
    CHECK(pressed == 1);
}

TEST_CASE("a trackpad's gestures keep their container through momentum and flicks in a row, until a pause") {
    Viewed page("<style>body { margin: 0 } #outer { overflow: auto; width: 180px; height: 80px } #outer > div {"
        "height: 240px } #inner { overflow: auto; width: 140px; height: 50px } #inner > div { height: 150px }</style>"
        "<div id=outer><div><div id=inner><div></div></div></div></div>");
    page.frame();
    auto scroll = [&](PrAppScrollPhase phase, float pixels, double time) {
        PrAppEvent event = wheelAt(PrVec2{50, 20}, pixels, page.clock.at(time));
        event.scroll.phase = phase;
        page.input(event);
    };
    // A flick: the fingers touch, move and lift, and the content coasts on, a wheel each frame.
    scroll(PrAppScrollPhase_Begin, 0, 0);
    scroll(PrAppScrollPhase_Change, 60, 10);
    scroll(PrAppScrollPhase_End, 0, 20);
    for (int i = 1; i <= 3; ++i)
        scroll(PrAppScrollPhase_Momentum, 10, 20 + i * 16);
    CHECK(prCssElementScrollTop(page.byId("inner")) == 90.0);
    // A flick that stops the coast keeps the inner box, and its coast goes on long after the inner box's end.
    scroll(PrAppScrollPhase_Begin, 0, 80);
    scroll(PrAppScrollPhase_Change, 5, 90);
    scroll(PrAppScrollPhase_End, 0, 100);
    for (int i = 1; i <= 20; ++i)
        scroll(PrAppScrollPhase_Momentum, 20, 100 + i * 16);
    CHECK(prCssElementScrollTop(page.byId("inner")) == 100.0);
    CHECK(prCssElementScrollTop(page.byId("outer")) == 0.0);
    // A coast that moves nothing keeps nothing: the next flick chains past the inner box at its end.
    scroll(PrAppScrollPhase_Begin, 0, 430);
    scroll(PrAppScrollPhase_Change, 30, 440);
    CHECK(prCssElementScrollTop(page.byId("outer")) == 30.0);
}

TEST_CASE("a wheel along the axis that a single-axis scroll container clips passes it by, whatever it contains") {
    // The inner box scrolls across and clips downward (css-overflow-3/#overflow-control), so a scroll down chains past
    // it to the outer box, though it contains overscroll
    // (css-overscroll-1/#scroll-chaining-and-boundary-default-actions).
    Viewed page("<style>body { margin: 0 } #outer { overflow: auto; width: 180px; height: 80px } #outer > div {"
        "height: 240px } #inner { overflow-x: auto; overflow-y: clip; overscroll-behavior: contain; width: 140px;"
        "height: 50px } #inner > div { width: 300px; height: 150px }</style>"
        "<div id=outer><div><div id=inner><div></div></div></div></div>");
    frameOf(page);
    wheelDown(page, PrVec2{50, 20}, 30);
    CHECK(prCssElementScrollTop(page.byId("inner")) == 0.0);
    CHECK(prCssElementScrollTop(page.byId("outer")) == 30.0);
}

TEST_CASE("the wheel scrolls from the topmost box that hit testing finds at the pointer") {
    // A scrollable backdrop behind the content, a scroll container whose parent takes no pointer, and text.
    Viewed page("<style>body { margin: 0 } #back { position: fixed; inset: 0; overflow: auto; z-index: -1 }"
        "#back div { height: 3000px } #none { pointer-events: none; height: 200px } #s { pointer-events: auto;"
        "overflow: auto; width: 200px; height: 100px } #s div { width: 100px; height: 300px }</style>"
        "<div id=back><div></div></div><div id=none><div id=s><div></div></div></div><p style='height: 3000px'>Text"
        "</p>");
    frameOf(page);
    PrHtmlWindow* window = prHtmlPageWindow(page.page);
    // Over the scroll container's content, and over its scrollport where its content does not reach.
    wheelDown(page, PrVec2{50, 50}, 30);
    CHECK(prCssElementScrollTop(page.byId("s")) == 30.0);
    wheelDown(page, PrVec2{150, 50}, 30);
    CHECK(prCssElementScrollTop(page.byId("s")) == 60.0);
    // Over the text, which the page paints over the backdrop below it (CSS2/#painting-order), the page scrolls.
    wheelDown(page, PrVec2{8, 224}, 100);
    CHECK(prHtmlWindowScrollY(window) == 100.0);
    CHECK(prCssElementScrollTop(page.byId("back")) == 0.0);
    // Where the page paints nothing over it, the wheel reaches the backdrop: a scroll starts in what paints at the
    // point, not in a box that paints nothing there.
    wheelDown(page, PrVec2{500, 300}, 100);
    CHECK(prHtmlWindowScrollY(window) == 100.0);
    CHECK(prCssElementScrollTop(page.byId("back")) == 100.0);
    CHECK(prCssElementScrollTop(page.byId("s")) == 60.0);
}

TEST_CASE("a user's scroll starts in the scene where hit testing the tree says it does") {
    // On pages whose boxes paint where they are, or lie within a scroll container's scrollport, the scroll container
    // that the scene finds at each point is the one around the topmost box that the tree's hit test finds there, or
    // that box if it is one.
    const char* pages[] = {
        // A backdrop that takes no pointer, behind the content, a fixed bar over it, and a header that cannot scroll.
        "<style>body { margin: 0 } .sky { position: fixed; inset: 0; overflow: hidden; z-index: -1;"
            "pointer-events: none } .sky div { position: absolute; top: 150vh; width: 400px; height: 400px;"
            "border-radius: 50% } .bar { position: fixed; top: 0; left: 0; right: 0; height: 40px; overflow: hidden }"
            ".bar div { height: 90px }</style><div class=sky><div></div></div><div class=bar><div>Bar</div></div>"
            "<p style='margin: 60px 20px; height: 3000px'>Text <span>in a span</span></p>",
        // Scroll containers: nested, rounded, one that takes no pointer with a child that does, and a box that escapes
        // its scroll container to its containing block.
        "<style>body { margin: 0; position: relative } .s { overflow: auto; height: 150px; width: 300px;"
            "margin: 10px } .s > div { height: 400px } .round { border-radius: 70px } .none { pointer-events: none }"
            ".none .s { pointer-events: auto; width: 120px; height: 80px } .out { position: absolute; left: 500px;"
            "top: 0; width: 200px; height: 100px; background: teal }</style>"
            "<div class=s><div><div class=s><div>Inner</div></div></div></div><div class='s round'><div></div></div>"
            "<div class='s none'><div><div class=s><div></div></div></div></div>"
            "<div class=s><div><div class=out></div></div></div><div style='height: 2000px'></div>",
        // Layers: a turned scroll container, a clip path around one, and one under opacity.
        "<style>body { margin: 0 } .s { overflow: auto; height: 150px; width: 250px } .s > div { height: 400px }"
            ".turn { transform: rotate(20deg); margin: 60px } .clip { clip-path: circle(80px); position: relative;"
            "width: 250px; height: 150px } .fade { opacity: 0.5; position: absolute; left: 450px; top: 300px }</style>"
            "<div class='s turn'><div></div></div><div class=clip><div class=s><div></div></div></div>"
            "<div class='s fade'><div></div></div><div style='height: 2000px'></div>",
        // Inline content and tables: an inline-block scroll container among text, and one in a cell.
        "<style>body { margin: 0; font: 20px/1 sans-serif } .s { overflow: auto; height: 60px; width: 150px;"
            "display: inline-block } .s span { display: block; height: 200px } td { padding: 10px }</style>"
            "<p>Words <span class=s><span>In</span></span> more words</p>"
            "<table border=1><tr><td>Cell<td><div class=s><span></span></div></table><div style='height: 2000px'></div>",
    };
    for (const char* html : pages) {
        CAPTURE(html);
        Viewed page(html);
        frameOf(page);
        PrLayoutTree* tree = prCssPresentationTree(prHtmlPagePresentation(page.page));
        auto check = [&] {
            const PrLayoutScene* scene = prLayoutTreeScene(tree);
            Array<PrLayoutSceneScroll> scrolls(prLayoutSceneScrolls(tree, scene, nullptr, 0));
            prLayoutSceneScrolls(tree, scene, scrolls.data(), scrolls.count());
            uint32_t inContainers = 0;
            for (float y = 3; y < 600; y += 17) {
                for (float x = 3; x < 800; x += 17) {
                    PrLayoutVec point = prLayoutVecFromPx(PrVec2{x, y});
                    PrLayoutNode hit = kPrLayoutNodeNone;
                    PrLayoutNode expected = kPrLayoutNodeNone;
                    if (prLayoutTreeHitTest(tree, point, &hit, 1) != 0) {
                        PrLayoutScrollInfo info{};
                        bool own = prLayoutNodeScrollInfo(tree, hit, &info) && info.scrollContainer;
                        expected = own ? hit : prLayoutNodeScrollContainer(tree, hit);
                    }
                    PrLayoutNode found = prLayoutSceneScrollerAt(scene, point, scrolls.data(), scrolls.count());
                    CAPTURE(x);
                    CAPTURE(y);
                    REQUIRE(found == expected);
                    inContainers += expected != kPrLayoutNodeNone ? 1 : 0;
                }
            }
            return inContainers;
        };
        CHECK(check() > 0);
        // Scrolled, the page and its first scroll container move what lies under each point.
        PrCssScrollToOptions down{.hasTop = true, .top = 70};
        prHtmlWindowScroll(prHtmlPageWindow(page.page), &down);
        PrDomElement* first = nullptr;
        REQUIRE(prCssNodeQuerySelector(prDomDocumentAsNode(page.document()), ".s", &first) == PrStatus_Ok);
        if (first != nullptr)
            prCssElementSetScrollTop(first, 45);
        frameOf(page);
        check();
    }
}

TEST_CASE("the wheel passes through a scroll container that takes no pointer to what lies beneath it") {
    // An overlay that a user could scroll, over the page, which lets the pointer through.
    Viewed page("<style>body { margin: 0 } #over { position: fixed; inset: 0; overflow: auto; pointer-events: none }"
        "#over div { height: 3000px }</style><div id=over><div></div></div><p style='height: 3000px'>Text</p>");
    frameOf(page);
    wheelDown(page, PrVec2{400, 300}, 200);
    CHECK(prHtmlWindowScrollY(prHtmlPageWindow(page.page)) == 200.0);
    CHECK(prCssElementScrollTop(page.byId("over")) == 0.0);
    // Once the overlay takes the pointer, which changes nothing it paints, the wheel scrolls it.
    prDomElementSetAttribute(page.byId("over"), "style", "pointer-events: auto");
    frameOf(page);
    page.now += kPrLayoutWheelSequenceGap + 1;
    wheelDown(page, PrVec2{400, 300}, 100);
    CHECK(prHtmlWindowScrollY(prHtmlPageWindow(page.page)) == 200.0);
    CHECK(prCssElementScrollTop(page.byId("over")) == 100.0);
}

TEST_CASE("SVG content is hit over a shape's fill or stroke as pointer-events says, or else the svg is") {
    ViewedSvg page("<svg id=s width=200 height=60><circle id=ring cx=30 cy=30 r=20 fill=none stroke=black stroke-width=6 />"
        "<circle id=all cx=90 cy=30 r=20 fill=none pointer-events=all />"
        "<rect id=hidden x=120 width=20 height=20 visibility=hidden />"
        "<rect id=painted x=120 y=30 width=20 height=20 visibility=hidden pointer-events=painted />"
        "<g pointer-events=none><rect id=none x=160 width=20 height=20 />"
        "<rect id=back x=160 y=30 width=20 height=20 pointer-events=auto /></g></svg>");
    CHECK(hitAt(page, 30, 30) == "s");
    CHECK(hitAt(page, 30, 11) == "ring");
    CHECK(hitAt(page, 90, 30) == "all");
    CHECK(hitAt(page, 130, 10) == "s");
    CHECK(hitAt(page, 130, 40) == "painted");
    CHECK(hitAt(page, 170, 10) == "s");
    CHECK(hitAt(page, 170, 40) == "back");
}

TEST_CASE("a hit follows transforms and viewports, and a viewport's overflow clips it") {
    ViewedSvg page("<svg id=s width=100 height=40>"
        "<g transform='translate(40 0)'><svg x=0 y=0 width=20 height=20 viewBox='0 0 10 10'>"
        "<rect id=inner width=5 height=5 /><rect id=outside x=12 width=5 height=5 /></svg></g>"
        "<rect id=turned x=0 y=0 width=10 height=10 transform='translate(10 20) rotate(45)' /></svg>");
    CHECK(hitAt(page, 42, 2) == "inner");
    CHECK(hitAt(page, 55, 15) == "s");
    CHECK(hitAt(page, 66, 2) == "s");
    CHECK(hitAt(page, 10, 26) == "turned");
    CHECK(hitAt(page, 14, 21) == "s");
}

TEST_CASE("a clip path clips where SVG content is hit, and a mask and a filter do not") {
    ViewedSvg page("<svg id=s width=200 height=40>"
        "<clipPath id=left clipPathUnits=objectBoundingBox><rect width=0.5 height=1 /></clipPath>"
        "<mask id=clear x=0 y=0 width=1 height=1 maskContentUnits=objectBoundingBox><rect width=0.5 height=1 fill=white /></mask>"
        "<filter id=shifted x=-1 y=-1 width=3 height=3><feOffset dx=40 /></filter>"
        "<rect id=clipped width=40 height=40 clip-path='url(#left)' />"
        "<rect id=masked x=50 width=40 height=40 mask='url(#clear)' />"
        "<rect id=filtered x=100 width=40 height=40 filter='url(#shifted)' />"
        "<rect id=shape x=150 width=40 height=40 style='clip-path: circle(10px at 20px 20px)' /></svg>");
    CHECK(hitAt(page, 10, 20) == "clipped");
    CHECK(hitAt(page, 30, 20) == "s");
    CHECK(hitAt(page, 80, 20) == "masked");
    CHECK(hitAt(page, 110, 20) == "filtered");
    CHECK(hitAt(page, 150, 20) == "s");
    CHECK(hitAt(page, 170, 20) == "shape");
    CHECK(hitAt(page, 152, 2) == "s");
}

TEST_CASE("a use element's clip path applies where it is hit after its x and y, and its client rect holds them") {
    // The clip is 0 to 40 in the space that x moves by 60, and so 120 to 200 once scaled: the instance, at 130 to 170,
    // is whole.
    ViewedSvg page("<svg id=s width=300 height=60><defs><rect id=r x=5 y=5 width=20 height=10 />"
        "<clipPath id=c><rect width=40 height=100 /></clipPath></defs>"
        "<use id=u href='#r' x=60 y=10 transform='scale(2 1)' clip-path='url(#c)' /></svg>");
    CHECK(hitAt(page, 135, 20) == "u");
    CHECK(hitAt(page, 165, 20) == "u");
    CHECK(hitAt(page, 30, 20) == "s");
    PrDomRect client = prCssElementGetBoundingClientRect(page.byId("u"));
    CHECK(client.x == doctest::Approx(130));
    CHECK(client.width == doctest::Approx(40));
}

TEST_CASE("text is hit by its characters' cells, the innermost element's, and markers are not hit") {
    ViewedSvg page("<svg id=s width=200 height=60><marker id=m markerWidth=20 markerHeight=20>"
        "<rect id=mark width=20 height=20 /></marker>"
        "<text id=t x=10 y=40 font-size=30>II<tspan id=span>II</tspan></text>"
        "<line id=line x1=150 y1=10 x2=190 y2=10 stroke=black marker-end='url(#m)' /></svg>");
    PrDomRect text = prCssElementGetBoundingClientRect(page.byId("t"));
    PrDomRect span = prCssElementGetBoundingClientRect(page.byId("span"));
    REQUIRE(span.width > 0);
    CHECK(span.x > text.x);
    CHECK(hitAt(page, text.x + 1, text.y + text.height / 2) == "t");
    CHECK(hitAt(page, span.x + span.width / 2, span.y + span.height / 2) == "span");
    CHECK(hitAt(page, 170, 10) == "line");
    CHECK(hitAt(page, 195, 20) == "s");
}

TEST_CASE("a foreignObject's content is hit in its rectangle, before the foreignObject") {
    ViewedSvg page("<svg id=s width=100 height=60><foreignObject id=f x=20 y=20 width=40 height=20>"
        "<div id=d style='height: 10px'></div></foreignObject></svg>");
    CHECK(hitAt(page, 30, 25) == "d");
    CHECK(hitAt(page, 30, 35) == "f");
    CHECK(hitAt(page, 10, 10) == "s");
}

TEST_CASE("an SVG element's client rect is its object bounding box, mapped through every transform") {
    ViewedSvg page("<div style='height: 10px'></div><svg width=100 height=60 viewBox='0 0 50 30' "
        "style='padding: 5px'><rect id=r x=5 y=5 width=10 height=10 stroke=black stroke-width=4 />"
        "<g id=g><rect x=20 y=5 width=5 height=5 /><rect x=30 y=20 width=5 height=5 /></g>"
        "<rect id=gone width=5 height=5 display=none /></svg>");
    PrDomRect r = prCssElementGetBoundingClientRect(page.byId("r"));
    CHECK(r.x == doctest::Approx(15));
    CHECK(r.y == doctest::Approx(25));
    CHECK(r.width == doctest::Approx(20));
    CHECK(r.height == doctest::Approx(20));
    PrDomRect g = prCssElementGetBoundingClientRect(page.byId("g"));
    CHECK(g.x == doctest::Approx(45));
    CHECK(g.width == doctest::Approx(30));
    CHECK(g.height == doctest::Approx(40));
    CHECK(prCssElementGetClientRects(page.byId("gone"), nullptr, 0) == 0);
}

TEST_CASE("an SVG element's client rect and hit test follow its svg element's box when a viewBox sizes the content") {
    ViewedSvg page("<div id=w style='width: 100px'><svg viewBox='0 0 10 10' style='width: 100%'>"
        "<rect id=r x=5 y=5 width=5 height=5 /></svg></div>");
    PrDomRect before = prCssElementGetBoundingClientRect(page.byId("r"));
    CHECK(before.x == doctest::Approx(50));
    CHECK(before.width == doctest::Approx(50));
    // The box doubles, and the viewBox scales the content with it, whose layout reads nothing of the box's size.
    page.set("w", "style", "width: 200px");
    page.update();
    PrDomRect after = prCssElementGetBoundingClientRect(page.byId("r"));
    CHECK(after.x == doctest::Approx(100));
    CHECK(after.width == doctest::Approx(100));
    CHECK(prCssDocumentElementFromPoint(page.document(), 150, 150) == page.byId("r"));
}

TEST_CASE("the pointer hovers and clicks SVG content, and a click on an SVG link follows its href") {
    ViewedSvg page("<svg width=100 height=40><a id=a href='#t'><rect id=r width=20 height=20 /></a>"
        "<rect id=other x=40 width=20 height=20 /></svg><p id=t>target</p>");
    Heard heard;
    PrDomEventListener listener = recorder(&heard);
    prDomEventTargetAddEventListener(prDomNodeAsEventTarget(page.node("other")), "click", &listener, nullptr);
    PrAppEvent move{.kind = PrAppEventKind_PointerMove, .pointer = {.position = PrVec2{10, 10}}};
    page.input(move);
    page.frame();
    CHECK(page.matches("r", ":hover"));
    CHECK(page.matches("a", ":hover"));
    CHECK(page.matches("a", ":link"));
    clickAt(page, PrVec2{50, 10});
    CHECK(heard.types == Array<String>({"click"}));
    CHECK_FALSE(page.matches("t", ":target"));
    clickAt(page, PrVec2{10, 10});
    CHECK(page.matches("t", ":target"));
}

TEST_CASE("an SVG a element inside another link is no link, and an XLink href makes one") {
    ViewedSvg page("<a href='#x'><svg width=10 height=10><a id=nested href='#y'><rect /></a></svg></a>"
        "<svg width=10 height=10><a id=xlink xlink:href='#y'><rect /></a><a id=none><rect /></a></svg>");
    CHECK_FALSE(page.matches("nested", ":link"));
    CHECK_FALSE(page.matches("nested", ":any-link"));
    CHECK(page.matches("xlink", ":link"));
    CHECK_FALSE(page.matches("none", ":any-link"));
}

TEST_CASE("an SVG a element inside a link is restyled as a link once the link loses its href") {
    ViewedSvg page("<style>svg a:link rect { fill: rgb(255, 0, 0) }</style><a id=outer href='#x'><svg width=10 "
        "height=10><a href='#y'><rect width=10 height=10 /></a></svg></a>");
    CHECK(rgbAt(page.paint(), 5, 5) == 0);
    prDomElementRemoveAttribute(page.byId("outer"), "href");
    page.update();
    CHECK(rgbAt(page.paint(), 5, 5) == 0xff0000);
}

TEST_CASE("an instance in a use element's shadow tree is hit, its events retarget to the use, and its original's "
        "listeners hear them") {
    ViewedSvg page("<svg width=100 height=40><defs><rect id=button width=20 height=20 /></defs>"
        "<use id=use href='#button' x=40 /></svg>");
    Heard original;
    PrDomEventListener originalListener = recorder(&original);
    prDomEventTargetAddEventListener(prDomNodeAsEventTarget(page.node("button")), "click", &originalListener, nullptr);
    PrDomEventTarget* target = nullptr;
    PrDomEventListener documentListener{
        [](void* context, PrDomEvent* event) {
            *static_cast<PrDomEventTarget**>(context) = prDomEventTarget(event);
        },
        &target,
        0,
        nullptr,
        nullptr,
    };
    prDomEventTargetAddEventListener(prDomNodeAsEventTarget(prDomDocumentAsNode(page.document())), "click",
        &documentListener, nullptr);
    CHECK(hitAt(page, 50, 10) == "use");
    clickAt(page, PrVec2{50, 10});
    CHECK(original.types == Array<String>({"click"}));
    CHECK(target == prDomNodeAsEventTarget(page.node("use")));
    clickAt(page, PrVec2{10, 10});
    CHECK(original.types.count() == 1);
}

TEST_CASE("an SVG image element fires load or error once what its href names has loaded, whether or not it renders") {
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    Array<uint8_t> red(4 * 4, 255);
    PrPixelView pixels{red.data(), 8, {2, 2}};
    size_t size = 0;
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, nullptr, 0, &size) == PrStatus_Ok);
    Array<uint8_t> png(size);
    REQUIRE(prImageCodecSetEncode(images, "image/png", pixels, png.data(), size, &size) == PrStatus_Ok);
    {
        Viewed page("<svg width=40 height=40><image id=found href=http://test/red.png width=40 height=40 />"
            "<image id=missing href=http://test/missing.png display=none /></svg>", images, &png, true);
        Heard found;
        Heard missing;
        PrDomEventListener foundListener = recorder(&found);
        PrDomEventListener missingListener = recorder(&missing);
        const char* const kTypes[] = {"load", "error"};
        for (const char* type : kTypes) {
            prDomEventTargetAddEventListener(prDomNodeAsEventTarget(prDomElementAsNode(page.byId("found"))), type,
                &foundListener, nullptr);
            prDomEventTargetAddEventListener(prDomNodeAsEventTarget(prDomElementAsNode(page.byId("missing"))), type,
                &missingListener, nullptr);
        }
        page.frame();
        REQUIRE(page.fetcher.waiting() == 2);
        Array<PrFetchInterceptRequest*> answering = page.fetcher.held;
        for (PrFetchInterceptRequest* request : answering) {
            if (prStringContains(TestFetcher::urlOf(request), "missing"))
                page.fetcher.respondTo(request, "", 404);
            else
                page.respond(request);
        }
        PrDomAgent* agent = prHtmlPageAgent(page.page);
        page.fetcher.settle(agent);
        CHECK(found.types == Array<String>({"load"}));
        CHECK(missing.types == Array<String>({"error"}));

        // A new href fires the event again. An href that names an image that has already loaded fires at once.
        prDomElementSetAttribute(page.byId("missing"), "href", "http://test/red.png");
        page.fetcher.settle(agent);
        CHECK(missing.types == Array<String>({"error", "load"}));
    }
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
}

TEST_CASE("pointer-events: none lets the pointer through a box to what lies beneath, and a descendant may take it") {
    Viewed page("<style>body { margin: 0 } div { position: absolute; width: 40px; height: 40px }</style>"
        "<div id=under></div><div id=over style='pointer-events: none'>"
        "<span id=taker style='pointer-events: auto'>x</span></div>");
    page.frame();
    CHECK(hitAt(page, 30, 30) == "under");
    PrDomRect taker = prCssElementGetBoundingClientRect(page.byId("taker"));
    CHECK(hitAt(page, taker.x + taker.width / 2, taker.y + taker.height / 2) == "taker");
}

TEST_CASE("an svg element that takes no pointer lets it through, and its content may take it back") {
    Viewed page("<style>body { margin: 0 } div { position: absolute; width: 40px; height: 40px }"
        "svg { position: absolute; display: block }</style><div id=under></div>"
        "<svg id=svg width=40 height=40 style='pointer-events: none'><rect id=none width=20 height=40 />"
        "<rect id=taker x=20 width=20 height=40 pointer-events=auto /></svg>"
        "<img id=img style='position: absolute; top: 50px; width: 10px; height: 10px; pointer-events: none'>");
    page.frame();
    CHECK(hitAt(page, 10, 20) == "under");
    CHECK(hitAt(page, 30, 20) == "taker");
    CHECK(hitAt(page, 5, 55) != "img");
}

TEST_CASE("a paged view prints the composited animations that a compositor shows on the screen") {
    // #a fades halfway as its scroller is halfway along, and #b halfway through its time.
    Viewed v(R"(<style>
        @page { size: 40px 40px; margin: 0 }
        html, body { margin: 0 }
        @keyframes fade { from { opacity: 1 } to { opacity: 0 } }
        #s { overflow: hidden; width: 40px; height: 20px; scroll-timeline: --t }
        #s div { height: 20px }
        #a, #b { width: 10px; height: 20px; background: rgb(255, 0, 0) }
        #a { animation: fade linear; animation-timeline: --t }
        #b { animation: fade 1000s linear -500s paused }
    </style><div id=s><div></div><div id=a></div><div></div></div><div id=b></div>)");
    prHtmlViewSetViewport(v.view, PrVec2{40, 40});
    v.frame();
    prCssElementSetScrollTop(v.byId("s"), 20);
    while (v.now < 100 && v.runNextTask()) {
    }
    v.frame();
    auto half = [](uint8_t red) { return red > 120 && red < 136; };
    auto screen = [&] {
        PrDrawList* list = prDrawListCreate();
        prHtmlViewFlush(v.view);
        prLayoutCompositorPlay(v.compositor, 0, prAffine2Identity(), list);
        Array<uint8_t> drawn = presentation(list);
        prDrawListRelease(list);
        return drawn;
    };
    REQUIRE(prCssPresentationTracks(prHtmlPagePresentation(v.page), nullptr, 0) == 2);
    Array<uint8_t> shown = screen();
    CHECK(half(redAt(shown, 5, 10)));
    CHECK(half(redAt(shown, 5, 30)));
    // A printed page has no compositor: the document's styles hold the effects, and its boxes are no layers for them.
    PrLayoutPageBox initial = prLayoutPageBoxDefault();
    prHtmlViewSetPaged(v.view, &initial, 0);
    REQUIRE(prHtmlViewPageCount(v.view) == 1);
    CHECK(prCssPresentationTracks(prHtmlPagePresentation(v.page), nullptr, 0) == 0);
    PrDrawList* list = prDrawListCreate();
    prHtmlViewPaintPage(v.view, 0, list);
    Array<uint8_t> printed = presentation(list);
    prDrawListRelease(list);
    // The page is white beneath them.
    CHECK(half(printed[(10 * 40 + 5) * 4 + 1]));
    CHECK(half(printed[(30 * 40 + 5) * 4 + 1]));
    // Back on the screen, the compositor shows them again.
    prHtmlViewSetPaged(v.view, nullptr, 0);
    v.frame();
    CHECK(prCssPresentationTracks(prHtmlPagePresentation(v.page), nullptr, 0) == 2);
    shown = screen();
    CHECK(half(redAt(shown, 5, 10)));
    CHECK(half(redAt(shown, 5, 30)));
}

TEST_CASE("a frame samples the timelines that its layout made stale once, however often it lays out after") {
    // #c grows its own scroller as the scroller passes halfway, which makes the timeline stale, and #p's width, out of
    // the scroller's flow, shows the timeline's progress. The frame settles again once its resize observers have run,
    // after the timeline took its time.
    Viewed v(R"(<style>
        body { margin: 0 }
        @keyframes grow { from { height: 1000px } to { height: 2000px } }
        @keyframes probe { from { width: 0 } to { width: 100px } }
        #s { overflow: hidden; width: 100px; height: 100px; scroll-timeline: --t }
        #c { height: 1000px; animation: grow steps(2, jump-none) both; animation-timeline: --t }
        #p { position: absolute; top: 200px; height: 1px; animation: probe linear both; animation-timeline: --t }
    </style><div id=s><div id=c></div><div id=p></div></div>)");
    v.frame();
    prCssElementSetScrollTop(v.byId("s"), 540);
    v.frame();
    v.frame();
    // At 60% of 900px #c is 2000px tall, whose layout puts 540px at 540 / 1900 of the new range, where #c steps back. A
    // second sample would take the 60% of the layout after that again.
    CHECK(prCssElementGetBoundingClientRect(v.byId("p")).width == doctest::Approx(100.0 * 540 / 1900).epsilon(0.001));
}

TEST_CASE("a paged view's pages give the timelines that their layout made stale their times from it") {
    // #s fills the viewport's height, which a page's area gives in print, where #s no longer scrolls and its timeline
    // is inactive, which leaves #b as its style places it.
    Viewed v(R"(<style>
        @page { size: 40px 40px; margin: 0 }
        body { margin: 0; print-color-adjust: exact }
        @keyframes move { from { translate: 0 } to { translate: 0 20px } }
        #s { overflow: hidden; width: 40px; height: 100vh; scroll-timeline: --t }
        #c { height: 40px }
        #b { position: absolute; top: 0; width: 10px; height: 10px; background: rgb(255, 0, 0); animation: move linear;
             animation-timeline: --t }
    </style><div id=s><div id=c></div><div id=b></div></div>)");
    prHtmlViewSetViewport(v.view, PrVec2{40, 20});
    v.frame();
    prCssElementSetScrollTop(v.byId("s"), 10);
    v.frame();
    // On the screen the timeline is halfway, which moves #b down by 10px.
    PrDrawList* screen = prDrawListCreate();
    prLayoutCompositorPlay(v.compositor, 0, prAffine2Identity(), screen);
    Array<uint8_t> shown = presentation(screen);
    prDrawListRelease(screen);
    CHECK(rgbAt(shown, 5, 5) != 0xff0000);
    CHECK(rgbAt(shown, 5, 15) == 0xff0000);
    PrLayoutPageBox initial = prLayoutPageBoxDefault();
    initial.extent = prLayoutVecFromPx(PrVec2{40, 40});
    prHtmlViewSetPaged(v.view, &initial, 0);
    REQUIRE(prHtmlViewPageCount(v.view) == 1);
    PrDrawList* list = prDrawListCreate();
    prHtmlViewPaintPage(v.view, 0, list);
    Array<uint8_t> printed = presentation(list);
    prDrawListRelease(list);
    CHECK(rgbAt(printed, 5, 5) == 0xff0000);
    CHECK(rgbAt(printed, 5, 15) != 0xff0000);
}

TEST_CASE("a paged view lays its document out in the page boxes that its @page rules give, and paints each page") {
    Viewed v(R"(<style>
        @page { size: 200px 300px; margin: 20px }
        @page :first { margin-top: 50px }
        @page wide { size: 400px 300px }
        html, body { margin: 0 }
        div { height: 100px; background: red }
        .after { break-before: page }
        .wide { page: wide }
    </style><div></div><div></div><div></div><div class=after></div><div class=wide></div>)");
    PrLayoutPageBox initial = prLayoutPageBoxDefault();
    prHtmlViewSetPaged(v.view, &initial, 0);
    // The first page's area is 230px tall and holds two blocks and the start of the third, the second's holds the rest
    // of the third, a forced break puts the fourth on the third page, and a block of another page name goes on a page
    // of that name.
    REQUIRE(prHtmlViewPageCount(v.view) == 4);
    PrLayoutPage first = prHtmlViewPage(v.view, 0);
    CHECK(prLayoutUnitToPx(first.box.extent.x) == 200);
    CHECK(prLayoutUnitToPx(first.box.margin[PrRectSide_Top]) == 50);
    CHECK(prLayoutUnitToPx(prHtmlViewPage(v.view, 1).box.margin[PrRectSide_Top]) == 20);
    PrLayoutPage wide = prHtmlViewPage(v.view, 3);
    CHECK(prLayoutUnitToPx(wide.box.extent.x) == 400);
    PrDrawList* list = prDrawListCreate();
    prHtmlViewPaintPage(v.view, 0, list);
    Array<uint8_t> drawn(size_t(200) * 300 * 4);
    PrDrawRenderer* cpu = harnessMemoryRenderer();
    PrPixels into{drawn.data(), 200 * 4, {200, 300}};
    prDrawRendererRenderPixels(cpu, list, into, PrPixelFormat_Rgba8);
    prDrawRendererDestroy(cpu);
    prDrawListRelease(list);
    // The blocks are red, and nothing fills the margins. The third block's fixed height breaks at the end of the first
    // page's area.
    auto rgba = [&](uint32_t x, uint32_t y) {
        const uint8_t* p = &drawn[(uint32_t(y) * 200 + x) * 4];
        return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
    };
    CHECK(rgba(100, 60) == 0xff0000ffu);
    CHECK(rgba(100, 240) == 0xff0000ffu);
    CHECK(rgba(100, 260) == 0xff0000ffu);
    CHECK(rgba(100, 290) == 0u);
    CHECK(rgba(10, 60) == 0u);
    prHtmlViewSetPaged(v.view, nullptr, 0);
    CHECK(prHtmlViewPageCount(v.view) == 0);
}

TEST_CASE("a paged view centers its pages across a viewport whose extent changes") {
    // The pages' boxes are the same in any viewport, so a new extent changes no style or box. Only the pages' places
    // change.
    Viewed v(R"(<style>@page { size: 200px 300px; margin: 0 }</style><p>text)");
    PrLayoutPageBox initial = prLayoutPageBoxDefault();
    prHtmlViewSetPaged(v.view, &initial, 0);
    prHtmlViewSetViewport(v.view, PrVec2{800, 600});
    REQUIRE(prHtmlViewPageCount(v.view) == 1);
    CHECK(prLayoutUnitToPx(prHtmlViewPage(v.view, 0).offset.x) == 300);
    prHtmlViewSetViewport(v.view, PrVec2{400, 600});
    REQUIRE(prHtmlViewPageCount(v.view) == 1);
    CHECK(prLayoutUnitToPx(prHtmlViewPage(v.view, 0).offset.x) == 100);
    prHtmlViewSetPaged(v.view, nullptr, 0);
}

TEST_CASE("an @page size with a length that does not resolve is auto, and keeps the initial page box's extent") {
    Viewed v(R"(<style>@page { size: calc(50px + 1em) 300px; margin: 0 }</style><p>text)");
    PrLayoutPageBox initial = prLayoutPageBoxDefault();
    prHtmlViewSetPaged(v.view, &initial, 0);
    REQUIRE(prHtmlViewPageCount(v.view) == 1);
    PrLayoutPageBox box = prHtmlViewPage(v.view, 0).box;
    CHECK(box.extent.x == initial.extent.x);
    CHECK(box.extent.y == initial.extent.y);
    prHtmlViewSetPaged(v.view, nullptr, 0);
}

TEST_CASE("@page's marks and bleed give a page's box its marks and its bleed, which is 6pt for crop marks by default") {
    struct Expected {
        const char* rule;
        PrLayoutPageMarkFlags marks;
        float bleed;                // px
    };
    const Expected cases[] = {
        {"", PrLayoutPageMarkFlag_None, 0},
        {"marks: crop", PrLayoutPageMarkFlag_Crop, 8},
        {"marks: cross", PrLayoutPageMarkFlag_Cross, 0},
        {"marks: cross crop", PrLayoutPageMarkFlag_All, 8},
        {"marks: none; bleed: 3pt", PrLayoutPageMarkFlag_None, 4},
        {"marks: crop; bleed: -6px", PrLayoutPageMarkFlag_Crop, -6},
        {"marks: crop; bleed: auto", PrLayoutPageMarkFlag_Crop, 8},
    };
    for (const Expected& expected : cases) {
        CAPTURE(expected.rule);
        String html = format("<style>@page {{ size: 100px 60px; {} }}</style>x", expected.rule);
        Viewed v(html);
        PrLayoutPageBox initial = prLayoutPageBoxDefault();
        prHtmlViewSetPaged(v.view, &initial, 0);
        REQUIRE(prHtmlViewPageCount(v.view) == 1);
        PrLayoutPageBox box = prHtmlViewPage(v.view, 0).box;
        CHECK(box.marks == expected.marks);
        CHECK(prLayoutUnitToPx(box.bleed) == expected.bleed);
    }
}

TEST_CASE("a paged view prints and previews each page on its sheet, with its marks and its content in the bleed area") {
    Viewed v(R"(<style>
        @page { size: 100px 60px; margin: 10px; bleed: 4px; marks: crop; background: blue }
        html, body { margin: 0 }
        div { margin-left: -20px; width: 30px; height: 20px; background: red }
    </style><div></div>)");
    PrLayoutPageBox initial = prLayoutPageBoxDefault();
    prHtmlViewSetPaged(v.view, &initial, 0);
    REQUIRE(prHtmlViewPageCount(v.view) == 1);
    // A crop mark starts 8 px from the page box, outside the 4 px bleed, runs 32 px, and the sheet ends 8 px past it.
    PrLayoutPageBox box = prHtmlViewPage(v.view, 0).box;
    PrLayoutPageSheet sheet = prLayoutPageBoxSheet(&box);
    REQUIRE(prLayoutVecToPx(sheet.extent) == PrVec2{196, 156});
    CHECK(prLayoutRectToPx(sheet.trim).left == 48);
    CHECK(prLayoutRectToPx(sheet.bleed).left == 44);
    // Returns the RGBA pixels of `list` drawn into `width` by `height` px.
    auto render = [](PrDrawList* list, uint32_t width, uint32_t height) {
        Array<uint8_t> drawn(size_t(width) * height * 4);
        PrDrawRenderer* cpu = harnessMemoryRenderer();
        PrPixels into{drawn.data(), size_t(width) * 4, {width, height}};
        prDrawRendererRenderPixels(cpu, list, into, PrPixelFormat_Rgba8);
        prDrawRendererDestroy(cpu);
        prDrawListRelease(list);
        return drawn;
    };
    // Returns the color of the pixel at `x`, `y` as 0xRRGGBBAA.
    auto rgba = [](const Array<uint8_t>& drawn, uint32_t width, uint32_t x, uint32_t y) {
        const uint8_t* p = &drawn[(uint32_t(y) * width + x) * 4];
        return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
    };
    PrDrawList* list = prDrawListCreate();
    prHtmlViewPaintPage(v.view, 0, list);
    Array<uint8_t> printed = render(list, 196, 156);
    // The block overflows the page box into the bleed area and is clipped at its edge, and the page's background fills
    // the rest of the bleed area. A crop mark extends the page box's left edge above it.
    CHECK(rgba(printed, 196, 46, 65) == 0xff0000ffu);
    CHECK(rgba(printed, 196, 40, 65) == 0u);
    CHECK(rgba(printed, 196, 46, 90) == 0x0000ffffu);
    CHECK((rgba(printed, 196, 47, 20) | rgba(printed, 196, 48, 20)) != 0u);
    CHECK(rgba(printed, 196, 48, 42) == 0u);
    // The preview shows the same sheet on white paper, with the page box at the page's offset, over the backdrop.
    list = prDrawListCreate();
    prHtmlViewFlush(v.view);
    prLayoutCompositorPlay(v.compositor, 0, prAffine2Identity(), list);
    Array<uint8_t> shown = render(list, 800, 600);
    PrVec2 offset = prLayoutVecToPx(prHtmlViewPage(v.view, 0).offset);
    uint32_t x = uint32_t(offset.x) - 48;
    uint32_t y = uint32_t(offset.y) - 48;
    REQUIRE(x + 200 <= 800);
    REQUIRE(y + 156 <= 600);
    CHECK(rgba(shown, 800, x + 46, y + 65) == 0xff0000ffu);
    CHECK(rgba(shown, 800, x + 40, y + 65) == 0xffffffffu);
    CHECK(rgba(shown, 800, x + 46, y + 90) == 0x0000ffffu);
    CHECK((rgba(shown, 800, x + 47, y + 20) & rgba(shown, 800, x + 48, y + 20)) != 0xffffffffu);
    CHECK(rgba(shown, 800, x + 196 + 2, y + 20) != 0xffffffffu);
}

TEST_CASE("a paged view's viewport units are of the first page's area, and its media queries see the paper") {
    // The first page's area is 280 by 180 px once the @page rules apply. The paper is portrait, so #b matches the query
    // in print, and the screen's 800 by 600 viewport is landscape.
    Viewed v(R"(<style>
        @page { size: 300px 200px; margin: 20px 30px }
        @page :first { margin: 10px }
        html, body { margin: 0 }
        #a { width: 50vw; height: 50vh }
        #b { height: 10px }
        @media (orientation: portrait) { #b { width: 10px } }
    </style><div id=a></div><div id=b></div>)");
    auto extent = [&](const char* id) {
        PrDomRect rect = prCssElementGetBoundingClientRect(v.byId(id));
        return format("{}x{}", int(rect.width), int(rect.height));
    };
    CHECK(extent("a") == "400x300");
    CHECK(extent("b") == "800x10");
    PrLayoutPageBox paper = prLayoutPageBoxDefault();
    paper.extent = PrLayoutVec{prLayoutUnitFromPx(200), prLayoutUnitFromPx(400)};
    prHtmlViewSetPaged(v.view, &paper, 0);
    REQUIRE(prHtmlViewPageCount(v.view) == 1);
    CHECK(extent("a") == "140x90");
    CHECK(extent("b") == "10x10");
    // The screen's viewport applies again once the view shows the screen.
    prHtmlViewSetPaged(v.view, nullptr, 0);
    CHECK(extent("a") == "400x300");
    CHECK(extent("b") == "800x10");
}

TEST_CASE("a paged view keeps the image buttons that show an image and those that show their alternative text") {
    const char* image = "data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='20' height='20'%3E"
        "%3Crect width='20' height='20'/%3E%3C/svg%3E";
    Viewed v(format("<input type=image src=\"{}\" alt=Shown><input type=image src=http://test/missing.png alt=Missing>", image));
    v.frame();
    PrLayoutPageBox paper = prLayoutPageBoxDefault();
    paper.extent = PrLayoutVec{prLayoutUnitFromPx(200), prLayoutUnitFromPx(400)};
    prHtmlViewSetPaged(v.view, &paper, 0);
    CHECK(prHtmlViewPageCount(v.view) == 1);
}

TEST_CASE("a paged view's first page takes the name of the root's start page value, which sizes viewport units") {
    Viewed v(R"(<style>
        @page { size: 300px 200px; margin: 0 }
        @page wide { size: 600px 200px }
        html, body { margin: 0 }
        #a { width: 10vw; height: 10px; page: wide }
    </style><div id=a></div>)");
    PrLayoutPageBox paper = prLayoutPageBoxDefault();
    prHtmlViewSetPaged(v.view, &paper, 0);
    REQUIRE(prHtmlViewPageCount(v.view) == 1);
    CHECK(prLayoutUnitToPx(prHtmlViewPage(v.view, 0).box.extent.x) == 600);
    CHECK(prCssElementGetBoundingClientRect(v.byId("a")).width == 60.0);
    prHtmlViewSetPaged(v.view, nullptr, 0);
}

TEST_CASE("a read of a custom property in a new viewport lays out the content that its restyle left to layout") {
    // The read restyles the document for the viewport that the view now has, which leaves the content of the container
    // to layout. The length that the property computes reads the viewport, and no container's size.
    Viewed v(R"(<style>
        @property --w { syntax: "<length>"; inherits: false; initial-value: 0px }
        html, body { margin: 0 }
        #c { container-type: inline-size; width: 50vw }
        #a { --w: 10vw }
    </style><div id=c><div id=a></div></div>)");
    v.frame();
    auto read = [&] {
        PrCssDeclarationName name = prCssDeclarationNameFromProperty(PrCssProperty_Count);
        name.author = prRawStringExternal("--w");
        PrRawString value = prCssStyleDeclarationGetPropertyValue(
            prCssStylePropertiesAsCssStyleDeclaration(prCssElementComputedStyle(v.byId("a"), "")), &name);
        String text(prRawStringView(&value));
        prRawStringReset(&value);
        return text;
    };
    CHECK(read() == "80px");
    prHtmlViewSetViewport(v.view, PrVec2{1000, 600});
    CHECK(read() == "100px");
}

TEST_CASE("a paged view's first page takes its name from content that a restyle left to layout") {
    // A custom property on the root, set as the paper changes, restyles every element for the new page area, and the
    // content of the container is left to layout, which lays it out in the first page's area that its page value names.
    Viewed v(R"(<style>
        @page { margin: 0 }
        @page wide { size: 600px 200px }
        html, body { margin: 0 }
        #c { container-type: inline-size }
        #a { width: 10vw; height: 10px; page: var(--p, auto) }
    </style><div id=c><div id=a></div></div>)");
    PrLayoutPageBox paper = prLayoutPageBoxDefault();
    paper.extent = prLayoutVecFromPx(PrVec2{300, 200});
    prHtmlViewSetPaged(v.view, &paper, 0);
    REQUIRE(prHtmlViewPageCount(v.view) == 1);
    CHECK(prLayoutUnitToPx(prHtmlViewPage(v.view, 0).box.extent.x) == 300);
    paper.extent = prLayoutVecFromPx(PrVec2{400, 200});
    prHtmlViewSetPaged(v.view, &paper, 0);
    prDomElementSetAttribute(prDomDocumentElement(v.document()), "style", "--p: wide");
    REQUIRE(prHtmlViewPageCount(v.view) == 1);
    CHECK(prLayoutUnitToPx(prHtmlViewPage(v.view, 0).box.extent.x) == 600);
    CHECK(prCssElementGetBoundingClientRect(v.byId("a")).width == 60.0);
    prHtmlViewSetPaged(v.view, nullptr, 0);
}

TEST_CASE("a paged view starts a page wherever the used page value changes between siblings") {
    // The body forces no break by its break values. The page value of the first block differs from the body's, and the
    // text after the second block is an anonymous block box of the body's page value, so each starts a page. The white
    // space between the blocks generates no box.
    Viewed v(R"(<style>
        @page { size: 200px 300px; margin: 20px }
        @page b { size: 400px 300px }
        html, body { margin: 0 }
    </style>
    <div style="page: b">a</div>
    <div><div style="page: b">b</div></div>
    text)");
    PrLayoutPageBox initial = prLayoutPageBoxDefault();
    prHtmlViewSetPaged(v.view, &initial, 0);
    REQUIRE(prHtmlViewPageCount(v.view) == 2);
    CHECK(prLayoutUnitToPx(prHtmlViewPage(v.view, 0).box.extent.x) == 400);
    CHECK(prLayoutUnitToPx(prHtmlViewPage(v.view, 1).box.extent.x) == 200);
    prHtmlViewSetPaged(v.view, nullptr, 0);
}

TEST_CASE("a paged view starts a titled sidebar's long list on the page where the sidebar starts") {
    // The markup of an Asciidoctor sidebar, whose title avoids a break after it. The page areas are 300 px tall: 150 px
    // of filler, the sidebar's 2 px border and 20 px title, and 30 items of 20 px fill two pages and a little of a
    // third.
    Viewed v(R"(<style>
        @page { size: 200px 300px; margin: 0 }
        html, body { margin: 0 }
        .filler { height: 150px }
        .sidebarblock { border: 1px solid }
        .title { height: 20px; break-after: avoid }
        ul, p { margin: 0 }
        p { height: 20px }
    </style><div class=filler></div><div class=sidebarblock><div class=content><div class=title></div>
        <div class=ulist><ul>)"
        "<li><p></p><li><p></p><li><p></p><li><p></p><li><p></p><li><p></p><li><p></p><li><p></p><li><p></p><li><p></p>"
        "<li><p></p><li><p></p><li><p></p><li><p></p><li><p></p><li><p></p><li><p></p><li><p></p><li><p></p><li><p></p>"
        "<li><p></p><li><p></p><li><p></p><li><p></p><li><p></p><li><p></p><li><p></p><li><p></p><li><p></p><li><p></p>"
        "</ul></div></div></div>");
    PrLayoutPageBox initial = prLayoutPageBoxDefault();
    prHtmlViewSetPaged(v.view, &initial, 0);
    CHECK(prHtmlViewPageCount(v.view) == 3);
    prHtmlViewSetPaged(v.view, nullptr, 0);
}

TEST_CASE("a paged view keeps a heading on the page of the content after it") {
    Viewed v(R"(<style>
        @page { size: 200px 300px; margin: 0 }
        html, body { margin: 0 }
        div { height: 220px }
        h2 { height: 40px; margin: 0; background: red }
        p { height: 100px; margin: 0; overflow: auto }
    </style><div></div><h2></h2><p></p>)");
    PrLayoutPageBox initial = prLayoutPageBoxDefault();
    prHtmlViewSetPaged(v.view, &initial, 0);
    REQUIRE(prHtmlViewPageCount(v.view) == 2);
    auto red = [&](uint32_t page, uint32_t y) {
        PrDrawList* list = prDrawListCreate();
        prHtmlViewPaintPage(v.view, page, list);
        Array<uint8_t> drawn(size_t(200) * 300 * 4);
        PrDrawRenderer* cpu = harnessMemoryRenderer();
        PrPixels into{drawn.data(), 200 * 4, {200, 300}};
        prDrawRendererRenderPixels(cpu, list, into, PrPixelFormat_Rgba8);
        prDrawRendererDestroy(cpu);
        prDrawListRelease(list);
        const uint8_t* p = &drawn[(uint32_t(y) * 200 + 100) * 4];
        return p[0] == 255 && p[1] == 0 && p[2] == 0;
    };
    // The heading would fit at the end of the first page, but the user agent's break-after: avoid-page moves it to the
    // second, with the paragraph after it, which does not fit on the first and, as a scroll container, cannot break.
    CHECK(!red(0, 240));
    CHECK(red(1, 20));
    prHtmlViewSetPaged(v.view, nullptr, 0);
}

TEST_CASE("a paged view draws the content of its pages' margin boxes, with the page and pages counters") {
    Viewed v(R"(<style>
        @page { size: 200px 300px; margin: 40px 20px;
            @bottom-center { content: "Page " counter(page) " of " counter(pages); font-size: 12px; color: blue }
            @top-right { content: counter(pages); color: blue } }
        @page :first { @top-right { content: none } }
        html, body { margin: 0 }
        div { height: 200px }
    </style><div></div><div></div><div></div>)");
    PrLayoutPageBox initial = prLayoutPageBoxDefault();
    prHtmlViewSetPaged(v.view, &initial, 0);
    REQUIRE(prHtmlViewPageCount(v.view) == 3);
    // Paints the page at `index`, and returns the number of its blue pixels in the rows from `top` to `bottom`, and the
    // columns that they span.
    auto blueIn = [&](uint32_t index, uint32_t top, uint32_t bottom, uint32_t* left, uint32_t* right) {
        PrDrawList* list = prDrawListCreate();
        prHtmlViewPaintPage(v.view, index, list);
        Array<uint8_t> drawn(size_t(200) * 300 * 4);
        PrDrawRenderer* cpu = harnessMemoryRenderer();
        PrPixels into{drawn.data(), 200 * 4, {200, 300}};
        prDrawRendererRenderPixels(cpu, list, into, PrPixelFormat_Rgba8);
        prDrawRendererDestroy(cpu);
        prDrawListRelease(list);
        uint32_t count = 0;
        *left = 200;
        *right = 0;
        for (uint32_t y = top; y < bottom; ++y) {
            for (uint32_t x = 0; x < 200; ++x) {
                const uint8_t* p = &drawn[(uint32_t(y) * 200 + x) * 4];
                if (p[3] != 0 && p[2] > p[0]) {
                    ++count;
                    *left = x < *left ? x : *left;
                    *right = x + 1 > *right ? x + 1 : *right;
                }
            }
        }
        return count;
    };
    uint32_t left = 0;
    uint32_t right = 0;
    // The first page's top right margin box has no content, and later pages' show the number of pages at the right of
    // the page area.
    CHECK(blueIn(0, 0, 40, &left, &right) == 0);
    CHECK(blueIn(1, 0, 40, &left, &right) > 0);
    CHECK(left > 150);
    CHECK(right <= 180);
    // The bottom margin holds the text, centered in the page area.
    CHECK(blueIn(1, 260, 300, &left, &right) > 0);
    CHECK(left > 20);
    CHECK(right < 180);
    CHECK(left + right > 180);
    CHECK(left + right < 220);
    prHtmlViewSetPaged(v.view, nullptr, 0);
}

TEST_CASE("a page's margin boxes show their strings and counters, and a box with no content is not generated") {
    Viewed v(R"(<style>
        @page { size: 200px 300px; margin: 40px 20px;
            @top-left { content: "Doc" }
            @top-right { content: counter(page, upper-roman) "/" counter(pages) }
            @bottom-center { content: normal }
            @left-middle { content: "" } }
        @page :left { counter-increment: page 2 }
        html, body { margin: 0 }
        div { height: 200px }
    </style><div></div><div></div><div></div>)");
    REQUIRE(paged(v) == 3);
    // A right page counts by one, and a left page by two, as its page context says.
    CHECK(marginText(v, 0, PrLayoutMarginBox_TopRight) == "I/3");
    CHECK(marginText(v, 1, PrLayoutMarginBox_TopRight) == "III/3");
    CHECK(marginText(v, 2, PrLayoutMarginBox_TopRight) == "IV/3");
    CHECK(marginText(v, 2, PrLayoutMarginBox_TopLeft) == "Doc");
    // Content normal computes to none, and generates no box. An empty string generates an empty box.
    CHECK(marginText(v, 0, PrLayoutMarginBox_BottomCenter) == "-");
    CHECK(marginText(v, 0, PrLayoutMarginBox_LeftMiddle).isEmpty());
    CHECK(marginText(v, 0, PrLayoutMarginBox_TopCenter) == "-");
    // Printing again keeps the boxes that are unchanged.
    PrLayoutTree* tree = prCssPresentationTree(prHtmlPagePresentation(v.page));
    PrLayoutNode before[PrLayoutMarginBox_Count];
    prLayoutTreePageMargins(tree, 1, before);
    REQUIRE(prHtmlViewPageCount(v.view) == 3);
    PrLayoutNode after[PrLayoutMarginBox_Count];
    prLayoutTreePageMargins(tree, 1, after);
    CHECK(before[PrLayoutMarginBox_TopRight] == after[PrLayoutMarginBox_TopRight]);
    prHtmlViewSetPaged(v.view, nullptr, 0);
    CHECK(prHtmlViewPageCount(v.view) == 0);
}

TEST_CASE("a margin box shows the document's counters as they are at the start of its page") {
    Viewed v(R"(<style>
        @page { size: 200px 300px; margin: 40px 20px; @top-center { content: "Section " counter(section) } }
        html, body { margin: 0 }
        h2 { counter-increment: section; height: 100px; margin: 0 }
        body { counter-reset: section 10 }
    </style><h2>A</h2><h2>B</h2><h2>C</h2><h2>D</h2><h2>E</h2>)");
    // Each page area holds two headings. The counter at the start of a page is the value before its first heading.
    REQUIRE(paged(v) == 3);
    CHECK(marginText(v, 0, PrLayoutMarginBox_TopCenter) == "Section 10");
    CHECK(marginText(v, 1, PrLayoutMarginBox_TopCenter) == "Section 12");
    CHECK(marginText(v, 2, PrLayoutMarginBox_TopCenter) == "Section 14");
    prHtmlViewSetPaged(v.view, nullptr, 0);
}

TEST_CASE("named strings take the assignment that first, start, last and first-except name on each page") {
    Viewed v(R"(<style>
        @page { size: 200px 300px; margin: 40px 20px;
            @top-left { content: string(title) }
            @top-center { content: string(title, start) }
            @top-right { content: string(title, last) }
            @bottom-left { content: string(title, first-except) } }
        html, body { margin: 0 }
        h1 { string-set: title content(); height: 50px; margin: 0; font-size: 10px }
        p { height: 100px; margin: 0 }
        .first { break-before: page }
    </style><h1>One</h1><h1>Two</h1><p class=first></p><h1 class=first>Three</h1>)");
    // Page one sets One and Two, page two sets none, and page three starts with Three.
    REQUIRE(paged(v) == 3);
    Array<String> one = marginTexts(v, 0);
    CHECK(one[PrLayoutMarginBox_TopLeft] == "One");
    CHECK(one[PrLayoutMarginBox_TopCenter] == "One");
    CHECK(one[PrLayoutMarginBox_TopRight] == "Two");
    CHECK(one[PrLayoutMarginBox_BottomLeft].isEmpty());
    Array<String> two = marginTexts(v, 1);
    CHECK(two[PrLayoutMarginBox_TopLeft] == "Two");
    CHECK(two[PrLayoutMarginBox_TopCenter] == "Two");
    CHECK(two[PrLayoutMarginBox_TopRight] == "Two");
    CHECK(two[PrLayoutMarginBox_BottomLeft] == "Two");
    Array<String> three = marginTexts(v, 2);
    CHECK(three[PrLayoutMarginBox_TopCenter] == "Three");
    CHECK(three[PrLayoutMarginBox_BottomLeft].isEmpty());
    prHtmlViewSetPaged(v.view, nullptr, 0);
}

TEST_CASE("a running element leaves the flow, and a copy of it shows in the margin boxes of its pages") {
    Viewed v(R"(<style>
        @page { size: 200px 300px; margin: 40px 20px; @top-center { content: element(header) } }
        html, body { margin: 0 }
        .header { position: running(header); font-size: 10px }
        .page { height: 100px; break-before: page }
    </style><div class=header>First <a href="https://example.com/">link</a></div><div class=page id=a>A</div>
        <div class=page>B</div><div class=page><div class=header>Second</div>C</div>)");
    REQUIRE(paged(v) == 3);
    CHECK(marginText(v, 0, PrLayoutMarginBox_TopCenter) == "First link");
    CHECK(marginText(v, 1, PrLayoutMarginBox_TopCenter) == "First link");
    CHECK(marginText(v, 2, PrLayoutMarginBox_TopCenter) == "Second");
    // The running element takes no room in the flow.
    CHECK(prCssElementGetBoundingClientRect(v.byId("a")).y == 40.0);
    // The structure makes a link of each copy of the link, and leaves the rest of the margin boxes as artifacts.
    PrSemanticTree* structure = prSemanticTreeCreate(nullptr);
    prHtmlSemanticsAppend(v.page, structure, kPrSemanticRoot, 0);
    PrRawString dump = prSemanticTreeDump(structure);
    String text(prRawStringView(&dump));
    size_t links = 0;
    for (PrStringView rest = text; prStringContains(rest, "Link");) {
        size_t at = prStringFind(rest, "Link");
        rest = prStringSlice(rest, at + 1, rest.size - at - 1);
        ++links;
    }
    CHECK(links == 2);
    CHECK(!prStringContains(text, "First"));
    prRawStringReset(&dump);
    prSemanticTreeDestroy(structure);
    prHtmlViewSetPaged(v.view, nullptr, 0);
}

TEST_CASE("a margin box shows an image that its content names, once the image loads") {
    Viewed v(R"(<style>
        @page { size: 200px 300px; margin: 40px 20px;
            @top-left { content: "A" url("data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='10' height='10'/>") } }
        html, body { margin: 0 }
    </style><div>A</div>)");
    REQUIRE(paged(v) == 1);
    PrLayoutTree* tree = prCssPresentationTree(prHtmlPagePresentation(v.page));
    auto replacedIn = [&]() {
        PrLayoutNode boxes[PrLayoutMarginBox_Count];
        prLayoutTreePageMargins(tree, 0, boxes);
        REQUIRE(boxes[PrLayoutMarginBox_TopLeft] != kPrLayoutNodeNone);
        uint32_t count = 0;
        for (PrLayoutNode child = prLayoutNodeFirstChild(tree, boxes[PrLayoutMarginBox_TopLeft]);
                child != kPrLayoutNodeNone; child = prLayoutNodeNextSibling(tree, child))
            count += prLayoutNodeKind(tree, child) == PrLayoutNodeKind_Replaced ? 1 : 0;
        return count;
    };
    // The image's fetch is answered in a task, and the next pass shows the image after the text.
    for (uint32_t i = 0; i < 4 && replacedIn() == 0; ++i) {
        v.frame();
        REQUIRE(prHtmlViewPageCount(v.view) == 1);
    }
    CHECK(replacedIn() == 1);
    CHECK(marginText(v, 0, PrLayoutMarginBox_TopLeft) == "A");
    prHtmlViewSetPaged(v.view, nullptr, 0);
}

TEST_CASE("a wheel scrolls in the compositor a scroll container that a transform moves, over its background") {
    // The container's background plays beneath its scrollport, and the wheel over it starts in the container.
    Viewed page("<style>#scroller { margin: 200px 0 0 200px; width: 50px; height: 50px; overflow: auto; "
        "scrollbar-width: none; transform: translate(-300%, -300%); background-color: red } #item { position: relative; "
        "top: 50px; left: 50px; width: 50px; height: 50px; background-color: green }</style>"
        "<div id=scroller><div id=item></div></div>");
    prHtmlViewSetViewport(page.view, PrVec2{800, 600});
    prHtmlViewFlush(page.view);
    PrAppEvent event{
        .kind = PrAppEventKind_Scroll,
        .time = page.clock.at(1000),
        .scroll = {.position = PrVec2{68, 60}, .delta = PrVec2{1000, 1000}},
    };
    page.input(event);
    CHECK(prCssElementScrollLeft(page.byId("scroller")) == 50);
    CHECK(prCssElementScrollTop(page.byId("scroller")) == 50);
}

TEST_CASE("a paged view lays out as pages each document that its page loads afterward") {
    Viewed page("<style>body { margin: 0 }</style>");
    PrLayoutPageBox paper = prLayoutPageBoxDefault();
    prHtmlViewSetPaged(page.view, &paper, 12);
    REQUIRE(prHtmlPageLoad(page.page, "<style>body { margin: 0 } div { height: 1500px }</style><div></div>",
        "https://example.org/next.html", nullptr) == PrStatus_Ok);
    page.frame();
    CHECK(prHtmlViewPageCount(page.view) == 2);
}

TEST_CASE("a click toggles a checkbox and checks a radio before its listeners, and a canceled click restores them") {
    Viewed v(R"(<style>body { margin: 0 } input { display: block; margin: 0; width: 20px; height: 20px }</style>
        <input id=box type=checkbox><input id=a type=radio name=r checked><input id=b type=radio name=r>)");
    prHtmlViewSetViewport(v.view, PrVec2{400, 300});
    v.settle();
    // The events heard, each as its type, its target's id and the target's checkedness. A click is canceled while
    // `cancelClicks` is set.
    struct HeardChecks {
        Array<String> events;
        bool cancelClicks = false;
    } heard;
    PrDomEventListener listener{
        [](void* context, PrDomEvent* event) {
            HeardChecks* checks = static_cast<HeardChecks*>(context);
            PrDomEventTarget* target = prDomEventTarget(event);
            PrHtmlInputElement* input = prHtmlInputElementQuery(target);
            PrStringView id = prDomElementGetAttribute(prDomElementQuery(target), "id");
            checks->events.push(format("{} {} {}", prDomEventType(event), id,
                input != nullptr && prHtmlInputElementChecked(input) ? "checked" : "unchecked"));
            if (checks->cancelClicks && prDomEventType(event) == "click")
                prDomEventPreventDefault(event);
        },
        &heard,
        0,
        nullptr,
        nullptr,
    };
    PrDomEventTarget* body = prDomNodeAsEventTarget(prDomElementAsNode(prDomDocumentBody(v.document())));
    const char* const types[] = {"click", "input", "change"};
    for (const char* type : types)
        prDomEventTargetAddEventListener(body, type, &listener, nullptr);
    auto checked = [&](const char* id) {
        return prHtmlInputElementChecked(prHtmlInputElementQuery(prDomElementAsEventTarget(v.byId(id))));
    };
    // The click's listeners see the new checkedness, and input and change follow.
    clickAt(v, PrVec2{10, 10});
    CHECK(heard.events == Array<String>({"click box checked", "input box checked", "change box checked"}));
    CHECK(checked("box"));
    heard.events.clear();
    clickAt(v, PrVec2{10, 50});
    CHECK(heard.events == Array<String>({"click b checked", "input b checked", "change b checked"}));
    CHECK(checked("b"));
    CHECK_FALSE(checked("a"));

    // A canceled click puts back what it changed, and fires neither input nor change.
    heard.events.clear();
    heard.cancelClicks = true;
    clickAt(v, PrVec2{10, 10});
    CHECK(heard.events == Array<String>({"click box unchecked"}));
    CHECK(checked("box"));
    clickAt(v, PrVec2{10, 30});
    CHECK(checked("b"));
    CHECK_FALSE(checked("a"));
}

TEST_CASE("a user's click on a disabled control changes nothing, and only what the control holds hears it") {
    Viewed v(R"(<style>body { margin: 0 } input, button { display: block; margin: 0; width: 20px; height: 20px }
        button { padding: 0; border: 0 } span { display: block; height: 20px }</style>
        <input id=box type=checkbox disabled><button id=go disabled><span id=label></span></button>)");
    prHtmlViewSetViewport(v.view, PrVec2{400, 300});
    v.settle();
    Array<String> heard;
    PrDomEventListener listener{
        [](void* context, PrDomEvent* event) {
            PrStringView id = prDomElementGetAttribute(prDomElementQuery(prDomEventCurrentTarget(event)), "id");
            static_cast<Array<String>*>(context)->push(format("{} {}", prDomEventType(event), id));
        },
        &heard,
        0,
        nullptr,
        nullptr,
    };
    PrDomElement* body = prDomDocumentBody(v.document());
    prDomElementSetAttribute(body, "id", "body");
    PrDomElement* const targets[] = {body, v.byId("box"), v.byId("go"), v.byId("label")};
    const char* const types[] = {"pointerdown", "mousedown", "mouseup", "click"};
    for (PrDomElement* target : targets) {
        for (const char* type : types)
            prDomEventTargetAddEventListener(prDomElementAsEventTarget(target), type, &listener, nullptr);
    }
    clickAt(v, PrVec2{10, 10});
    CHECK_FALSE(prHtmlInputElementChecked(prHtmlInputElementQuery(prDomElementAsEventTarget(v.byId("box")))));
    CHECK(heard == Array<String>({"pointerdown box", "pointerdown body"}));
    heard.clear();
    clickAt(v, PrVec2{10, 30});
    CHECK(heard == Array<String>({
        "pointerdown label", "pointerdown go", "pointerdown body", "mousedown label", "mouseup label",
        "click label",
    }));

    // Once it is enabled, the control hears the click.
    prDomElementRemoveAttribute(v.byId("box"), "disabled");
    clickAt(v, PrVec2{10, 10});
    CHECK(prHtmlInputElementChecked(prHtmlInputElementQuery(prDomElementAsEventTarget(v.byId("box")))));
}

TEST_CASE("a view's semantic tree has its controls' states, values, actions and bounds, which act as a user's input") {
    Viewed v(R"(<style>html, body { margin: 0 } input, button { display: block; margin: 0; height: 20px }</style>
        <input id=name value=Ada style="width: 100px"><input id=box type=checkbox><button id=go disabled>Go</button>)");
    prHtmlViewSetViewport(v.view, PrVec2{400, 300});
    v.settle();
    PrDomElement* name = v.byId("name");
    PrDomElement* box = v.byId("box");
    PrDomElement* go = v.byId("go");
    auto keyOf = [](PrDomElement* element) { return uint64_t(uintptr_t(prDomElementAsNode(element))); };
    auto nodeOf = [](PrSemanticTree* tree, uint64_t key) {
        for (PrSemanticNode node = 0; node < prSemanticTreeNodeCount(tree); ++node) {
            if (prSemanticTreeNodeDesc(tree, node).key == key)
                return prSemanticTreeNodeDesc(tree, node);
        }
        FAIL("no node has the key");
        return PrSemanticNodeDesc{};
    };
    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    prHtmlSemanticsAppend(v.page, tree, kPrSemanticRoot, PrHtmlSemanticsFlag_Bounds);
    PrSemanticNodeDesc field = nodeOf(tree, keyOf(name));
    CHECK(field.role == PrSemanticRole_Textbox);
    CHECK(field.value == "Ada");
    CHECK(field.states == PrSemanticStateFlag_Focusable);
    CHECK(field.actions == (PrSemanticActionFlag_SetValue | PrSemanticActionFlag_Focus));
    CHECK(field.bounds.top == 0);
    CHECK(field.bounds.bottom == 20);
    PrSemanticNodeDesc check = nodeOf(tree, keyOf(box));
    CHECK(check.role == PrSemanticRole_Checkbox);
    CHECK(check.states == (PrSemanticStateFlag_Focusable | PrSemanticStateFlag_Checkable));
    CHECK((check.actions & PrSemanticActionFlag_Press) != 0);
    PrSemanticNodeDesc button = nodeOf(tree, keyOf(go));
    CHECK((button.states & PrSemanticStateFlag_Disabled) != 0);
    CHECK(button.actions == 0);
    prSemanticTreeDestroy(tree);

    // The actions go through the view as the user's input does.
    PrHtmlInputElement* checkbox = prHtmlInputElementQuery(prDomElementAsEventTarget(box));
    REQUIRE(prHtmlSemanticsAct(v.page, v.view, keyOf(box), PrSemanticActionFlag_Press, "", v.clock.at(0)));
    v.settle();
    CHECK(prHtmlInputElementChecked(checkbox));
    REQUIRE(prHtmlSemanticsAct(v.page, v.view, keyOf(name), PrSemanticActionFlag_SetValue, "Grace", v.clock.at(0)));
    v.settle();
    PrRawString value = prHtmlInputElementValue(prHtmlInputElementQuery(prDomElementAsEventTarget(name)));
    CHECK(String(prRawStringView(&value)) == "Grace");
    prRawStringReset(&value);
    CHECK_FALSE(prHtmlSemanticsAct(v.page, v.view, keyOf(go), PrSemanticActionFlag_Press, "", v.clock.at(0)));
    CHECK_FALSE(prHtmlSemanticsAct(v.page, v.view, 12345, PrSemanticActionFlag_Press, "", v.clock.at(0)));
}

TEST_CASE("a paged view's semantic tree shows its content where its pages show it, its text and paragraphs too") {
    // Two pages 200 by 300 with margins of 20, 10 apart, centered across a viewport 400 wide and 200 tall, which the
    // wheel scrolls to the second page. Text directly in a div gathers into a paragraph of its own.
    Viewed v(R"(<style>@page { size: 200px 300px; margin: 20px } html, body, p, div { margin: 0 }
        p { height: 100px } div { height: 50px } #c { break-before: page }</style>
        <p id=a>A</p><p id=c>C</p><div id=g>Gathered</div>)");
    PrLayoutPageBox initial = prLayoutPageBoxDefault();
    prHtmlViewSetPaged(v.view, &initial, 10);
    prHtmlViewSetViewport(v.view, PrVec2{400, 200});
    REQUIRE(prHtmlViewPageCount(v.view) == 2);
    v.frame();
    prLayoutCompositorFrame(v.compositor);
    prLayoutCompositorScrollAt(v.compositor, 0, prLayoutVecFromPx(PrVec2{200, 100}), prLayoutVecFromPx(PrVec2{0, 300}),
        PrLayoutWheelPhase_Unknown, false, v.clock.at(v.now));
    v.frame();
    prLayoutCompositorFrame(v.compositor);
    prHtmlViewPageCount(v.view);
    REQUIRE(prHtmlWindowScrollY(prHtmlPageWindow(v.page)) == 300);

    PrSemanticTree* tree = prSemanticTreeCreate(nullptr);
    prHtmlSemanticsAppend(v.page, tree, kPrSemanticRoot, PrHtmlSemanticsFlag_Bounds);
    auto keyOf = [](PrDomNode* node) { return uint64_t(uintptr_t(node)); };
    auto textOf = [&](const char* id) { return keyOf(prDomNodeFirstChild(prDomElementAsNode(v.byId(id)))); };
    // Returns the node that holds the key, as a node of its own or among its items, and the key's bounds.
    auto find = [&](uint64_t key, PrRect* bounds) {
        for (PrSemanticNode node = 0; node < prSemanticTreeNodeCount(tree); ++node) {
            PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(tree, node);
            if (desc.key == key) {
                *bounds = desc.bounds;
                return node;
            }
            for (uint32_t i = 0; i < prSemanticTreeItemCount(tree, node); ++i) {
                PrSemanticItem item = prSemanticTreeItem(tree, node, i);
                if (item.node == kPrSemanticNodeNone && item.key == key) {
                    *bounds = item.bounds;
                    return node;
                }
            }
        }
        FAIL("no node holds the key");
        return kPrSemanticNodeNone;
    };
    // The second page's sheet is at 100, 310 of the viewport's content, its area 20 inside it, and the viewport shows
    // the content from 300 down: the paragraph on it is at 120, 30.
    PrRect c{};
    find(keyOf(prDomElementAsNode(v.byId("c"))), &c);
    CHECK(c.left == 120);
    CHECK(c.top == 30);
    CHECK(c.right == 280);
    CHECK(c.bottom == 130);
    // Its text shows where its own boxes do, on its line, not over the whole paragraph.
    PrRect text{};
    find(textOf("c"), &text);
    CHECK(text.left == 120);
    CHECK(text.top == 30);
    CHECK(text.right < 280);
    CHECK(text.bottom < 130);
    // The first page shows nowhere in the viewport.
    PrRect a{};
    find(keyOf(prDomElementAsNode(v.byId("a"))), &a);
    CHECK(prRectIsEmpty(a));
    // The paragraph that gathers the div's text shows where the text does.
    PrRect gathered{};
    PrSemanticNode paragraph = find(textOf("g"), &gathered);
    PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(tree, paragraph);
    CHECK(desc.role == PrSemanticRole_Paragraph);
    CHECK(desc.key == 0);
    CHECK(gathered.top == 130);
    CHECK(desc.bounds.left == gathered.left);
    CHECK(desc.bounds.top == gathered.top);
    CHECK(desc.bounds.right == gathered.right);
    CHECK(desc.bounds.bottom == gathered.bottom);
    // A point on the gathered text finds its paragraph.
    CHECK(prSemanticTreeNodeAt(tree, 0, PrVec2{gathered.left + 1, gathered.top + 1}) == paragraph);
    prSemanticTreeDestroy(tree);
    prHtmlViewSetPaged(v.view, nullptr, 0);
}

// ---------------------------------------------------------------------------------------------------------------------
// The selection of a document's text

TEST_CASE("a selection's text is its range's text as the page renders it") {
    Viewed page("<style>.b::before { content: 'PRE' } .n { user-select: none }</style>"
        "<p id=ws>  one   two  </p><p id=tt style='text-transform: uppercase'>abc</p><p id=gc class=b>x</p>"
        "<p id=br>a<br>b</p><p id=dn>a<span style='display: none'>HIDDEN</span>b</p>"
        "<p id=ib>a<span style='display: inline-block'>mid</span>b</p>"
        "<p id=us>alpha <span class=n>gamma</span> delta</p><p id=part>abc<b>def</b>ghi</p>"
        "<div id=none style='display: none'>gone</div>");
    page.settle();
    Selecting s(page);
    struct Case {
        const char* id;
        const char* text;
    };
    // Spaces collapse, text-transform applies, generated content and hidden text are left out, a br breaks the line, an
    // inline-block's text runs in its line, and text that user-select keeps from being selected is left out, though the
    // space before it stays, as in browsers.
    const Case kCases[] = {
        {"ws", "one two"}, {"tt", "ABC"}, {"gc", "x"}, {"br", "a\nb"}, {"dn", "ab"}, {"ib", "amidb"},
        {"us", "alpha  delta"}, {"none", ""},
    };
    for (const Case& c : kCases) {
        CAPTURE(c.id);
        s.selectChildren(c.id);
        CHECK(selectedText(page) == c.text);
    }
    // A range from inside one Text node to inside another holds the parts of each, and the text between.
    PrDomNode* part = prDomElementAsNode(page.byId("part"));
    s.select(prDomNodeFirstChild(part), 1, prDomNodeLastChild(part), 2);
    CHECK(selectedText(page) == "bcdefgh");
    // Backward, it holds the same text.
    s.select(prDomNodeLastChild(part), 2, prDomNodeFirstChild(part), 1);
    CHECK(selectedText(page) == "bcdefgh");
    // A collapsed selection holds none.
    s.select(prDomNodeFirstChild(part), 1, prDomNodeFirstChild(part), 1);
    CHECK(selectedText(page) == "");
}

TEST_CASE("a range's client rects are its text's boxes and its elements' border boxes, and a point finds a caret") {
    Viewed page("<style>body { margin: 0; font: 20px/20px Tinos } p { margin: 0 }</style><p id=p>hello world</p>"
        "<div id=d style='width: 10px; height: 10px'></div><input id=i value=field style='margin: 0; font: 20px Tinos'>");
    page.settle();
    PrDomNode* text = firstChildOf(page, "p");
    PrDomRange* range = prDomRangeCreate(page.document());
    REQUIRE(prDomRangeSetStart(range, text, 0) == PrStatus_Ok);
    REQUIRE(prDomRangeSetEnd(range, text, 5) == PrStatus_Ok);
    PrDomRect rects[4]{};
    // The part of the Text node is one box, on the first line.
    REQUIRE(prCssRangeGetClientRects(range, rects, 4) == 1);
    PrDomRect hello = rects[0];
    CHECK(hello.x == 0);
    CHECK(hello.width > 20);
    CHECK(hello.height > 15);
    CHECK(hello.y < 5);
    // The whole text is wider, and its bounds hold the part.
    REQUIRE(prDomRangeSetEnd(range, text, 11) == PrStatus_Ok);
    PrDomRect all = prCssRangeGetBoundingClientRect(range);
    CHECK(all.width > hello.width);
    CHECK(all.x == hello.x);
    // A collapsed range in text is a caret, at the end of the part before it.
    REQUIRE(prDomRangeSetStart(range, text, 5) == PrStatus_Ok);
    REQUIRE(prDomRangeSetEnd(range, text, 5) == PrStatus_Ok);
    REQUIRE(prCssRangeGetClientRects(range, rects, 4) == 1);
    CHECK(rects[0].width == 0);
    CHECK(rects[0].x == doctest::Approx(hello.x + hello.width));
    // A range that contains an element has the element's border box.
    REQUIRE(prDomRangeSelectNode(range, prDomElementAsNode(page.byId("d"))) == PrStatus_Ok);
    REQUIRE(prCssRangeGetClientRects(range, rects, 4) == 1);
    CHECK(rects[0].width == 10);
    CHECK(rects[0].height == 10);
    CHECK(rects[0].y == 20);
    prDomRangeRelease(range);

    // A point on the text finds the caret nearest it, whose rectangle is the collapsed range's.
    PrVec2 after = caretPoint(text, 3);
    PrCssCaretPosition caret{};
    REQUIRE(prCssDocumentCaretPositionFromPoint(page.document(), double(after.x), double(after.y), nullptr, 0, &caret));
    CHECK(caret.node == text);
    CHECK(caret.offset == 3);
    // A point on a text control finds the caret in its value.
    PrDomRect field = prCssElementGetBoundingClientRect(page.byId("i"));
    REQUIRE(prCssDocumentCaretPositionFromPoint(page.document(), field.x + 3, field.y + field.height / 2, nullptr, 0, &caret));
    CHECK(caret.node == prDomElementAsNode(page.byId("i")));
    CHECK(caret.offset == 0);
    // A point outside the viewport finds none.
    CHECK(!prCssDocumentCaretPositionFromPoint(page.document(), -1, 5, nullptr, 0, &caret));
}

TEST_CASE("a press, a drag, multi-clicks, Shift and the keys select a document's text, which a copy writes") {
    Viewed page("<style>body { margin: 0; font: 20px/20px Tinos } p { margin: 0 }</style>"
        "<p id=p>hello world</p><p id=q>second line</p>");
    page.settle();
    Input input(page);
    PrDomNode* p = firstChildOf(page, "p");
    PrDomNode* q = firstChildOf(page, "q");
    PrDomSelection* selection = prDomDocumentSelection(page.document());

    // A drag selects from the press to where it ends, either way.
    input.drag(caretPoint(p, 1), caretPoint(p, 4));
    CHECK(selectedText(page) == "ell");
    CHECK(prDomSelectionAnchorNode(selection) == p);
    CHECK(prDomSelectionAnchorOffset(selection) == 1);
    CHECK(prDomSelectionFocusOffset(selection) == 4);
    input.drag(caretPoint(p, 4), caretPoint(p, 1));
    CHECK(selectedText(page) == "ell");
    CHECK(prDomSelectionDirection(selection) == PrDomSelectionDirection_Backwards);
    // Across paragraphs, it holds the separation between them.
    input.drag(caretPoint(p, 6), caretPoint(q, 6));
    CHECK(selectedText(page) == "world\n\nsecond");

    // A press collapses the selection where it is.
    input.press(caretPoint(p, 2));
    CHECK(prDomSelectionType(selection) == PrDomSelectionType_Caret);
    CHECK(prDomSelectionFocusOffset(selection) == 2);

    // A double press selects the word, a triple press the paragraph, and a drag after a double press keeps words whole.
    input.press(caretPoint(p, 8));
    input.press(caretPoint(p, 8), 2);
    CHECK(selectedText(page) == "world");
    input.press(caretPoint(p, 8), 3);
    CHECK(selectedText(page) == "hello world");
    input.press(caretPoint(p, 2));
    input.drag(caretPoint(p, 2), caretPoint(p, 8), 2);
    CHECK(selectedText(page) == "hello world");

    // A press with Shift extends the selection from its anchor, and so do the arrows with Shift.
    input.press(caretPoint(p, 1));
    input.press(caretPoint(p, 4), 1, PrAppModifierFlag_Shift);
    CHECK(selectedText(page) == "ell");
    input.key(PrAppKey_Right, PrAppModifierFlag_Shift);
    CHECK(selectedText(page) == "ello");
    input.key(PrAppKey_Down, PrAppModifierFlag_Shift);
    CHECK(prDomSelectionAnchorOffset(selection) == 1);
    CHECK(prDomSelectionFocusNode(selection) == q);

    // Select-all selects the body's text, and a copy writes it.
    input.key(PrAppKey('A'), PrAppModifierFlag_Super);
    CHECK(selectedText(page) == "hello world\n\nsecond line");
    input.key(PrAppKey('C'), PrAppModifierFlag_Super);
    CHECK(input.clipboard == "hello world\n\nsecond line");
    input.drag(caretPoint(p, 6), caretPoint(p, 11));
    input.key(PrAppKey('C'), PrAppModifierFlag_Super);
    CHECK(input.clipboard == "world");
}

TEST_CASE("a selection's highlights follow its range as it grows, shrinks, moves and jumps, and as it ends") {
    Viewed page("<style>body { margin: 0; font: 20px/20px Tinos } p { margin: 0 }</style>"
        "<p id=a>alpha</p><p id=b>bravo</p><p id=c>charlie</p><p id=d>delta</p><p id=e>echo</p><p id=f>foxtrot</p>");
    page.settle();
    Selecting s(page);
    const char* ids[] = {"a", "b", "c", "d", "e", "f"};
    PrDomNode* texts[6];
    for (uint32_t i = 0; i < 6; ++i)
        texts[i] = firstChildOf(page, ids[i]);
    PrCssPresentation* presentation = prHtmlPagePresentation(page.page);
    PrLayoutTree* tree = prCssPresentationTree(presentation);
    // Returns the highlighted bytes of each text, as "from-to", or "" for none, joined by spaces.
    auto shown = [&]() {
        String out;
        for (uint32_t i = 0; i < 6; ++i) {
            PrLayoutNode node = prCssPresentationLayoutNode(presentation, texts[i]);
            PrLayoutHighlight highlight{};
            uint32_t count = prLayoutNodeHighlights(tree, node, &highlight, 1);
            String part = count == 0 ? String("") : format("{}-{}", highlight.start, highlight.end);
            out = format("{}{}{}", out, i == 0 ? "" : " ", part);
        }
        return out;
    };
    auto select = [&](uint32_t from, uint32_t fromOffset, uint32_t to, uint32_t toOffset) {
        s.select(texts[from], fromOffset, texts[to], toOffset);
        page.settle();
        return shown();
    };
    CHECK(select(1, 2, 2, 3) == " 2-5 0-3   ");
    // The end moves on, then back, then before the start's text ends.
    CHECK(select(1, 2, 4, 1) == " 2-5 0-7 0-5 0-1 ");
    CHECK(select(1, 2, 3, 2) == " 2-5 0-7 0-2  ");
    CHECK(select(1, 2, 1, 4) == " 2-4    ");
    // The start moves back, then on past where the range started.
    CHECK(select(0, 1, 3, 2) == "1-5 0-5 0-7 0-2  ");
    CHECK(select(2, 4, 3, 2) == "  4-7 0-2  ");
    // The range jumps past its old end, and back before its old start.
    CHECK(select(4, 1, 5, 3) == "    1-4 0-3");
    CHECK(select(0, 0, 1, 1) == "0-5 0-1    ");
    // Backward, the same.
    CHECK(select(3, 2, 1, 1) == " 1-5 0-7 0-2  ");
    // A collapsed selection highlights nothing.
    CHECK(select(2, 2, 2, 2) == "     ");
    CHECK(select(0, 2, 5, 7) == "2-5 0-5 0-7 0-5 0-4 0-7");
}

TEST_CASE("a drag off text selects to the text of the box under the pointer, not of a column beside it level with it") {
    // A navigation column out of flow on the left, with a line every 20px down to 200px, and the main column on the
    // right, whose paragraphs are 20px high and 30px apart, ending at 120px.
    Viewed page("<style>body { margin: 0; font: 20px/20px Tinos } p { margin: 0 }"
        "#nav { position: absolute; left: 0; top: 0; width: 100px } #main { margin-left: 150px; width: 200px }"
        "#main p { margin-bottom: 30px } #main p:last-child { margin-bottom: 0 }</style>"
        "<div id=nav><p>n1</p><p>n2</p><p>n3</p><p>n4</p><p>n5</p><p>n6</p><p>n7</p><p>n8</p><p>n9</p><p>n10</p></div>"
        "<div id=main><p id=a>alpha</p><p id=b>bravo</p><p id=c>charlie</p></div>");
    prHtmlViewSetViewport(page.view, PrVec2{400, 400});
    page.settle();
    Input input(page);
    PrDomNode* a = firstChildOf(page, "a");
    PrDomNode* b = firstChildOf(page, "b");
    PrDomNode* c = firstChildOf(page, "c");
    PrDomSelection* selection = prDomDocumentSelection(page.document());
    PrVec2 from = caretPoint(b, 2);
    auto focus = [&](PrVec2 to) {
        input.drag(from, to);
        page.frame();
        return prDomSelectionFocusNode(selection);
    };
    // Between two paragraphs, level with a line of the other column, the nearer paragraph.
    CHECK(focus(PrVec2{200, 32}) == a);
    CHECK(prDomSelectionFocusOffset(selection) == 5);
    CHECK(focus(PrVec2{152, 45}) == b);
    CHECK(prDomSelectionFocusOffset(selection) == 0);
    // Beside a line, in its paragraph's box, the line's end.
    CHECK(focus(PrVec2{340, 110}) == c);
    CHECK(prDomSelectionFocusOffset(selection) == 7);
    // In the margin between the columns, and below the main column's end, the main column's text, which is in flow.
    CHECK(focus(PrVec2{120, 60}) == b);
    CHECK(focus(PrVec2{200, 190}) == c);
    CHECK(prDomSelectionFocusOffset(selection) == 7);
    // Over the navigation column, its text.
    CHECK(focus(PrVec2{10, 190}) != c);
}

// Two columns side by side in flow: a navigation column on the left, with a line every 20px down to 200px, and the main
// column at 150px, whose paragraphs are 20px high and 30px apart, styled by `main`.
struct Columns {
    Viewed page;
    PrDomNode* a;
    PrDomNode* b;
    PrDomNode* c;

    explicit Columns(PrStringView main) : page(format("<style>body {{ margin: 0; font: 20px/20px Tinos }} p {{ margin: 0 }}"
            "#cols {{ display: flex; align-items: start }} #nav {{ width: 100px; margin-right: 50px }}"
            "#main {{ width: 200px; {} }} #main p {{ margin-bottom: 30px }} #main p:last-child {{ margin-bottom: 0 }}"
            "</style><div id=cols><div id=nav><p>n1</p><p>n2</p><p>n3</p><p>n4</p><p>n5</p><p>n6</p><p>n7</p>"
            "<p>n8</p><p>n9</p><p>n10</p></div><div id=main><p id=a>alpha</p><p id=b>bravo</p><p id=c>charlie</p>"
            "</div></div>", main)) {
        prHtmlViewSetViewport(page.view, PrVec2{800, 600});
        page.settle();
        a = firstChildOf(page, "a");
        b = firstChildOf(page, "b");
        c = firstChildOf(page, "c");
    }

    // Returns the position of the text of the columns nearest `point`, in layout coordinates.
    PrLayoutTextPosition nearestLaid(PrVec2 point) {
        PrCssPresentation* presentation = prHtmlPagePresentation(page.page);
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        PrLayoutNode root = prCssPresentationLayoutNode(presentation, prDomElementAsNode(page.byId("cols")));
        PrLayoutTextPosition position{};
        REQUIRE(prLayoutTextPositionFromPoint(tree, root, prLayoutVecFromPx(point), PrLayoutCoordinates_Layout, nullptr,
            &position));
        return position;
    }

    // Returns the DOM node of `position`'s text.
    PrDomNode* PR_NULLABLE domOf(PrLayoutTextPosition position) {
        return prCssPresentationNode(prHtmlPagePresentation(page.page), position.node);
    }
};

TEST_CASE("in layout coordinates, the text nearest a point is in the box laid out under it, though a transform moves it") {
    Columns cols("transform: translate(300px, 200px) rotate(10deg)");
    // Between two paragraphs, level with a line of the other column, the nearer paragraph's end.
    PrLayoutTextPosition position = cols.nearestLaid(PrVec2{200, 32});
    CHECK(cols.domOf(position) == cols.a);
    CHECK(position.offset == 5);
    position = cols.nearestLaid(PrVec2{200, 82});
    CHECK(cols.domOf(position) == cols.b);
    CHECK(position.offset == 5);
}

TEST_CASE("in layout coordinates, the text nearest a point is that of the scroll container whose content lies there") {
    Columns cols("overflow: auto; height: 60px");
    prCssElementSetScrollTop(cols.page.byId("main"), 40);
    cols.page.settle();
    REQUIRE(prCssElementScrollTop(cols.page.byId("main")) == 40.0);
    // In layout coordinates, the content of a scroll container is where it lies before any scroll, below the
    // container's box here.
    PrLayoutTextPosition position = cols.nearestLaid(PrVec2{200, 82});
    CHECK(cols.domOf(position) == cols.b);
    CHECK(position.offset == 5);
    position = cols.nearestLaid(PrVec2{200, 98});
    CHECK(cols.domOf(position) == cols.c);
    CHECK(position.offset == 7);
}

TEST_CASE("a drag off text in a scrolled or transformed column selects to that column's text, not its neighbor's") {
    SUBCASE("scrolled") {
        Columns cols("overflow: auto; height: 60px");
        prCssElementSetScrollTop(cols.page.byId("main"), 40);
        cols.page.settle();
        Input input(cols.page);
        // The paragraphs show at -40, 10 and 60px; between the second and the third, level with a line of the other
        // column, the second's end.
        input.drag(caretPoint(cols.b, 2), PrVec2{200, 42});
        PrDomSelection* selection = prDomDocumentSelection(cols.page.document());
        CHECK(prDomSelectionFocusNode(selection) == cols.b);
        CHECK(prDomSelectionFocusOffset(selection) == 5);
    }
    SUBCASE("transformed") {
        Columns cols("transform: translateY(300px)");
        Input input(cols.page);
        // The paragraphs show at 300, 350 and 400px.
        input.drag(caretPoint(cols.b, 2), PrVec2{200, 382});
        PrDomSelection* selection = prDomDocumentSelection(cols.page.document());
        CHECK(prDomSelectionFocusNode(selection) == cols.b);
        CHECK(prDomSelectionFocusOffset(selection) == 5);
    }
}

TEST_CASE("the arrows with Shift move a selection's focus between the lines of a scrolled or transformed column") {
    auto check = [](Columns& cols) {
        Input input(cols.page);
        input.press(caretPoint(cols.b, 2));
        input.key(PrAppKey_Up, PrAppModifierFlag_Shift);
        PrDomSelection* selection = prDomDocumentSelection(cols.page.document());
        CHECK(prDomSelectionAnchorNode(selection) == cols.b);
        CHECK(prDomSelectionFocusNode(selection) == cols.a);
        CHECK(prDomSelectionFocusOffset(selection) == 2);
        input.key(PrAppKey_Down, PrAppModifierFlag_Shift);
        input.key(PrAppKey_Down, PrAppModifierFlag_Shift);
        CHECK(prDomSelectionFocusNode(selection) == cols.c);
        CHECK(prDomSelectionFocusOffset(selection) == 2);
    };
    SUBCASE("scrolled") {
        Columns cols("overflow: auto; height: 60px");
        prCssElementSetScrollTop(cols.page.byId("main"), 40);
        cols.page.settle();
        check(cols);
    }
    SUBCASE("transformed") {
        Columns cols("transform: translate(300px, 200px)");
        check(cols);
    }
}

TEST_CASE("a drag's moves between two updates extend the selection once, to the last, before the input after them") {
    Viewed page("<style>body { margin: 0; font: 20px/20px Tinos } p { margin: 0 }</style>"
        "<p id=p>hello world</p><p id=q>second line</p>");
    page.settle();
    Input input(page);
    PrDomNode* p = firstChildOf(page, "p");
    PrDomNode* q = firstChildOf(page, "q");
    PrDomSelection* selection = prDomDocumentSelection(page.document());
    uint32_t changes = 0;
    PrDomEventListener counter{[](void* context, PrDomEvent*) { ++*static_cast<uint32_t*>(context); }, &changes};
    prDomEventTargetAddEventListener(prDomNodeAsEventTarget(prDomDocumentAsNode(page.document())), "selectionchange",
        &counter, nullptr);
    // Runs the tasks that are due, which fire selectionchange.
    auto run = [&] {
        for (double until = page.now + 1; page.now < until && page.runNextTask();)
            page.settle();
        page.settle();
    };
    auto send = [&](PrAppEventKind kind, PrVec2 point) {
        PrAppEvent event{.kind = kind, .pointer = {.position = point, .clicks = 1}};
        page.input(event);
    };
    send(PrAppEventKind_PointerMove, caretPoint(p, 1));
    send(PrAppEventKind_PointerDown, caretPoint(p, 1));
    page.frame();
    run();
    changes = 0;

    // The moves wait for the update, which drags once, to where the pointer is.
    send(PrAppEventKind_PointerMove, caretPoint(p, 3));
    send(PrAppEventKind_PointerMove, caretPoint(q, 2));
    send(PrAppEventKind_PointerMove, caretPoint(p, 4));
    CHECK(prDomSelectionIsCollapsed(selection));
    page.frame();
    run();
    CHECK(selectedText(page) == "ell");
    CHECK(changes == 1);

    // Input other than a move sees the selection that the moves before it made.
    send(PrAppEventKind_PointerMove, caretPoint(p, 6));
    send(PrAppEventKind_PointerUp, caretPoint(p, 6));
    CHECK(selectedText(page) == "ello ");
    prDomEventTargetRemoveEventListener(prDomNodeAsEventTarget(prDomDocumentAsNode(page.document())), "selectionchange",
        &counter, nullptr);
}

TEST_CASE("a press selects as user-select, links and text controls allow, after a selectstart that can cancel it") {
    Viewed page("<style>body { margin: 0; font: 20px/20px Tinos } p { margin: 0 } .n { user-select: none }</style>"
        "<p id=p>hello world</p><p id=n class=n>gray text</p><p><a id=a href=#x>link text</a></p>"
        "<div id=box>before <input id=i value=field style='font: 20px Tinos'></div>"
        "<p id=b><button>button</button></p>");
    page.settle();
    Input input(page);
    HeardStarts heard;
    PrDomEventListener listener = startRecorder(&heard);
    prDomEventTargetAddEventListener(prDomNodeAsEventTarget(prDomDocumentAsNode(page.document())), "selectstart",
        &listener, nullptr);
    PrDomNode* p = firstChildOf(page, "p");
    PrDomSelection* selection = prDomDocumentSelection(page.document());

    // A listener that cancels selectstart keeps the selection as it was.
    heard.cancel = true;
    input.drag(caretPoint(p, 1), caretPoint(p, 4));
    CHECK(prDomSelectionType(selection) == PrDomSelectionType_None);
    REQUIRE(heard.targets.count() == 1);
    CHECK(heard.targets[0] == "#text");
    // Otherwise the press selects, firing selectstart at the Text node where the new selection starts, and the drag
    // continues what the press started.
    heard.cancel = false;
    heard.targets.clear();
    input.drag(caretPoint(p, 1), caretPoint(p, 4));
    CHECK(selectedText(page) == "ell");
    CHECK(heard.targets.count() == 1);
    // A press while the selection holds text fires none.
    input.press(caretPoint(p, 2));
    CHECK(heard.targets.count() == 1);

    // A press on text that user-select keeps from being selected, on a link, or on a button leaves the selection alone.
    input.drag(caretPoint(p, 1), caretPoint(p, 4));
    PrDomNode* gray = firstChildOf(page, "n");
    input.drag(caretPoint(gray, 1), caretPoint(gray, 4));
    CHECK(selectedText(page) == "ell");
    PrDomNode* link = firstChildOf(page, "a");
    input.drag(caretPoint(link, 1), caretPoint(link, 4));
    CHECK(selectedText(page) == "ell");
    PrDomNode* buttonNode = prDomNodeFirstChild(prDomElementAsNode(page.byId("b")));
    PrDomRect button = prCssElementGetBoundingClientRect(prDomElementQuery(prDomNodeAsEventTarget(buttonNode)));
    input.press(PrVec2{float(button.x + 3), float(button.y + button.height / 2)});
    CHECK(selectedText(page) == "ell");

    // A press in a text control selects in the control, and collapses the document's selection before it.
    PrDomRect field = prCssElementGetBoundingClientRect(page.byId("i"));
    float middle = float(field.y + field.height / 2);
    input.drag(PrVec2{float(field.x + 3), middle}, PrVec2{float(field.x + field.width - 3), middle});
    CHECK(prDomSelectionType(selection) == PrDomSelectionType_Caret);
    CHECK(prDomSelectionAnchorNode(selection) == prDomElementAsNode(page.byId("box")));
    CHECK(prDomSelectionAnchorOffset(selection) == 1);
    CHECK(prHtmlTextControlSelectionEnd(page.byId("i")) > prHtmlTextControlSelectionStart(page.byId("i")));
}

TEST_CASE("the selection of a document's text is painted in the ::selection colors") {
    Viewed page("<style>body { margin: 0; font: 40px/40px Tinos } p { margin: 0 }"
        " ::selection { color: rgb(255, 0, 0); background-color: rgb(0, 0, 255) }</style><p id=p>M M</p>");
    page.settle();
    Input input(page);
    PrDomNode* p = firstChildOf(page, "p");
    // A point in the space, where only the background shows.
    PrVec2 before = caretPoint(p, 1);
    PrVec2 after = caretPoint(p, 2);
    uint32_t x = uint32_t((before.x + after.x) / 2);
    uint32_t y = uint32_t(before.y);
    CHECK(rgbAt(page.paint(), x, y) != 0x0000ff);
    input.drag(caretPoint(p, 0), caretPoint(p, 3));
    page.settle();
    CHECK(rgbAt(page.paint(), x, y) == 0x0000ff);
    // A press that collapses the selection takes the highlight away.
    input.press(caretPoint(p, 0));
    page.settle();
    CHECK(rgbAt(page.paint(), x, y) != 0x0000ff);
}

TEST_CASE("a finger's tap fires its pointer and touch events, and then the mouse's and the click") {
    Viewed page("<style>body { margin: 0 } div { height: 50px }</style><div id=a></div>");
    Fingers fingers(page);
    fingers.hear("a", Span(kFingerTypes));
    CHECK(fingers.down(10, 10) == "pointerdown@a touchstart@a ");
    CHECK(fingers.move(12, 10) == "pointermove@a touchmove@a ");
    CHECK(fingers.up(12, 10) == "pointerup@a touchend@a mousemove@a mousedown@a mouseup@a click@a ");
    // The mouse stays where the tap put it.
    CHECK(page.matches("a", ":hover"));
    // A finger that moved away does not tap, and neither do two together.
    fingers.down(10, 10);
    fingers.move(10, 30);
    CHECK(fingers.up(10, 10) == "pointerup@a touchend@a ");
    fingers.down(10, 10);
    fingers.down(30, 10, 8);
    CHECK(fingers.up(10, 10) == "pointerup@a touchend@a ");
    CHECK(fingers.up(30, 10, 8) == "pointerup@a touchend@a ");
}

TEST_CASE("a canceled touch does not tap, and a canceled pointerdown takes only the mouse events") {
    Viewed page("<style>body { margin: 0 } div { height: 50px }</style><div id=a></div>");
    Fingers fingers(page);
    fingers.hear("a", Span(kFingerTypes));
    fingers.log.cancel = "touchstart";
    fingers.down(10, 10);
    CHECK(fingers.up(10, 10) == "pointerup@a touchend@a ");
    fingers.log.cancel = "touchend";
    fingers.down(10, 10);
    CHECK(fingers.up(10, 10) == "pointerup@a touchend@a ");
    fingers.log.cancel = "pointerdown";
    fingers.down(10, 10);
    CHECK(fingers.up(10, 10) == "pointerup@a touchend@a click@a ");
}

TEST_CASE("a finger's drag scrolls, which cancels its pointer and leaves the page its touches") {
    Viewed page(kScroller);
    Fingers fingers(page);
    fingers.hear("s", Span(kFingerTypes));
    CHECK(fingers.down(20, 25) == "pointerdown@s touchstart@s ");
    CHECK(fingers.move(20, 21) == "pointermove@s touchmove@s ");
    CHECK(fingers.move(20, 5) == "pointermove@s touchmove@s pointercancel@s ");
    CHECK(fingers.move(20, 0) == "touchmove@s ");
    page.now += 200;
    CHECK(fingers.up(20, 0) == "touchend@s ");
    page.frame();
    CHECK(fingers.scrolled("s").x == 0);
    CHECK(fingers.scrolled("s").y == 25 - prAppPanOptionsDefault().slop);
    CHECK_FALSE(prHtmlPageRendersNext(page.page));
}

TEST_CASE("a flicked page coasts to rest, and a finger that stops it does not tap") {
    Viewed page(kScroller);
    Fingers fingers(page);
    auto flick = [&] {
        fingers.down(20, 25);
        fingers.move(20, 10);
        fingers.move(20, 5);
        fingers.up(20, 5);
        page.frame();
    };
    flick();
    float lifted = fingers.scrolled("s").y;
    CHECK(prHtmlPageRendersNext(page.page));
    page.now += 50;
    page.frame();
    float coasted = fingers.scrolled("s").y;
    CHECK(coasted > lifted);
    fingers.hear("s", Span(kFingerTypes));
    CHECK(fingers.down(20, 20) == "pointerdown@s touchstart@s ");
    page.now += 50;
    page.frame();
    CHECK(fingers.up(20, 20) == "pointerup@s touchend@s ");
    page.frame();
    CHECK(fingers.scrolled("s").y == coasted);
}

TEST_CASE("a page that cancels its touches keeps them from scrolling") {
    const char* const kCanceled[] = {"touchstart", "touchmove"};
    for (const char* type : kCanceled) {
        CAPTURE(type);
        Viewed page(kScroller);
        Fingers fingers(page);
        fingers.hear("s", Span(kFingerTypes));
        fingers.log.cancel = type;
        fingers.drag(PrVec2{20, 25}, PrVec2{20, 0});
        CHECK(fingers.scrolled("s").y == 0);
    }
}

TEST_CASE("touch-action keeps a finger from scrolling, through each element out to the one that scrolls") {
    struct Case {
        const char* scroller;
        const char* content;
        PrVec2 scrolled;        // along each axis, whether a drag along it scrolls
    };
    const Case kCases[] = {
        {"auto", "auto", {1, 1}},        {"auto", "none", {0, 0}},      {"none", "auto", {0, 0}},
        {"pan-x", "auto", {1, 0}},       {"pan-x", "pan-x", {1, 0}},    {"pan-x", "pan-y", {0, 0}},
        {"manipulation", "auto", {1, 1}}, {"auto", "pan-down", {0, 1}}, {"auto", "pan-up pan-right", {1, 0}},
    };
    for (const Case& c : kCases) {
        CAPTURE(c.scroller);
        CAPTURE(c.content);
        String html = format("{}<style>#s {{ touch-action: {} }} #c {{ touch-action: {} }}</style>", kScroller,
            c.scroller, c.content);
        Viewed page(html);
        Fingers fingers(page);
        fingers.drag(PrVec2{25, 25}, PrVec2{25, 0});
        fingers.drag(PrVec2{25, 25}, PrVec2{0, 25});
        PrVec2 scrolled = fingers.scrolled("s");
        CHECK((scrolled.x > 0) == (c.scrolled.x > 0));
        CHECK((scrolled.y > 0) == (c.scrolled.y > 0));
    }
}

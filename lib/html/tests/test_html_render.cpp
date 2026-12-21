#include "pr/array.h"
#include "pr/atomic.h"
#include "pr/css.h"
#include "pr/css_animations.h"
#include "pr/css_intersection_observer.h"
#include "pr/css_presentation.h"
#include "pr/css_resize_observer.h"
#include "pr/css_view.h"
#include "pr/draw_picture.h"
#include "pr/float.h"
#include "pr/html.h"
#include "pr/html_page.h"
#include "pr/html_view.h"
#include "pr/layout_animation.h"
#include "pr/layout_query.h"
#include "pr/layout_scene.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/locale.h"
#include "pr/span.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/task_backend.h"
#include "pr/text_builtin.h"

#include "css/src/css_presentation.h"
#include "dom/src/dom_node.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// Sets the headroom of the display that the context shows its document on, in sRGB's gamut.
void setHeadroom(PrHtmlPage* page, float headroom) {
    PrAppDisplay display = prAppDisplayDefault();
    display.color.headroom = headroom;
    prHtmlPageSetDisplay(page, &display);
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

// A host's pool `threads` wide, which runs each loop's indices in turn on the caller's thread, and records the loops
// that it ran and the widest of them, which is the number of threads that the loop divided its work among.
struct HostPool : PrTaskPool {
    uint32_t threads;
    uint32_t loops = 0;
    uint32_t widest = 0;

    explicit HostPool(uint32_t count) : PrTaskPool{}, threads(count) {
        widthFn = [](const PrTaskPool* base) -> uint32_t { return static_cast<const HostPool*>(base)->threads; };
        runFn = [](PrTaskPool* base, uint32_t count, uint32_t wide, PrTaskFn fn, void* PR_NULLABLE context) {
            HostPool* pool = static_cast<HostPool*>(base);
            ++pool->loops;
            pool->widest = wide > pool->widest ? wide : pool->widest;
            for (uint32_t i = 0; i < count; ++i)
                fn(context, i, i % wide);
        };
        startFn = [](PrTaskPool* base, uint32_t count, uint32_t wide, PrTaskFn fn, void* PR_NULLABLE context,
                PrTaskJobFn done, void* PR_NULLABLE doneContext) {
            HostPool* pool = static_cast<HostPool*>(base);
            ++pool->loops;
            pool->widest = wide > pool->widest ? wide : pool->widest;
            for (uint32_t i = 0; i < count; ++i)
                fn(context, i, i % wide);
            done(doneContext);
        };
        postFn = [](PrTaskPool*, PrTaskJobFn fn, void* PR_NULLABLE context) { fn(context); };
    }
};

// Returns agent options whose restyles share their work with `pool`.
PrDomAgentOptions withPool(HostPool& pool) {
    PrDomAgentOptions options = prDomAgentOptionsDefault();
    options.restylePool = &pool;
    return options;
}

// Returns the pixels of a length that is in pixels, and NaN for any other length.
float px(PrLayoutLength length) {
    return prLayoutWordKind(length.bits) == PrLayoutWordKind_Px ? prLayoutUnitToPx(prLayoutWordPxValue(length.bits)) : kPrF32Nan;
}

const PrFont* load(const char* name) {
    String path = format("{}/{}", PR_FONTS_DIR, name);
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(path), 0, nullptr, &font) == PrStatus_Ok);
    return font;
}

// A document rendered over Tinos for serif text and Arimo for sans-serif, as an update lays it out.
struct Page {
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextBuiltinCreate();
    PrTextFont* defaultFont = nullptr;
    PrDomAgent* agent = nullptr;
    PrDomDocument* document = nullptr;
    PrCssPresentation* presentation = nullptr;
    PrCssPresentationStats loaded{};  // the work counts of the first update, which lays the document out
    PrCssPresentationStats updated{}; // the work counts of the last update that update() ran

    // `sheets` follow HTML's user agent sheets.
    explicit Page(PrStringView html, PrVec2 viewport = PrVec2{800, 600},
            PrDomAgentOptions agentOptions = prDomAgentOptionsDefault(), Span<const PrCssUserAgentSheet> sheets = {}) {
        const char* files[] = {"Tinos-Regular.ttf", "Arimo-Regular.ttf", "Ahem.ttf"};
        for (const char* file : files) {
            const PrFont* font = load(file);
            PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
            prFontSetAdd(fonts, &descriptor, font);
            prFontRelease(font);
        }
        prFontSetSetGeneric(fonts, PrFontGeneric_Serif, "Tinos");
        prFontSetSetGeneric(fonts, PrFontGeneric_SansSerif, "Arimo");
        prFontSetSetDefaultFamily(fonts, prFontFamilyFromName("Tinos"));
        PrTextFontDesc defaultFontDesc{.set = fonts, .style = prFontStyleDefault()};
        defaultFont = prTextFontCreate(&defaultFontDesc);
        document = prHtmlDomParserParseFromString(nullptr, html, PrHtmlDomParserSupportedType_TextHtml);
        agent = prDomAgentCreate(manualClock(), &agentOptions);
        // The document stands for a window's, whose clock the events that the engine fires for it, such as focus
        // events, read.
        document->clock = prDomAgentClock(agent);
        uint32_t htmlCount = 0;
        const PrCssUserAgentSheet* htmlSheets = prHtmlUserAgentSheets(&htmlCount);
        Array<PrCssUserAgentSheet> all;
        all.append(htmlSheets, htmlCount);
        all.append(sheets);
        PrCssPresentationDesc renderDesc{
            .document = document,
            .font = defaultFont,
            .shaper = shaper,
            .agent = agent,
            .userAgentSheets = all.data(),
            .userAgentSheetCount = all.count(),
        };
        presentation = prCssPresentationCreate(&renderDesc);
        prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(viewport));
        loaded = prCssPresentationStats(presentation);
        prCssPresentationSettle(presentation);
    }

    ~Page() {
        prCssPresentationDestroy(presentation);
        prDomDocumentRelease(document);
        prDomAgentDestroy(agent);
        prTextFontRelease(defaultFont);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
    }

    // Returns the layout node that presents the element with `id`.
    PrLayoutNode node(const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document), id);
        REQUIRE(element != nullptr);
        return prCssPresentationLayoutNode(presentation, prDomElementAsNode(element));
    }

    PrRect bounds(const char* id) {
        return prLayoutRectToPx(prLayoutNodeBounds(prCssPresentationTree(presentation), node(id),
            PrLayoutCoordinates_Viewport));
    }

    PrLayoutStyle style(const char* id) {
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        return prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, node(id)));
    }

    PrLayoutBoxStyle box(const char* id) {
        return prLayoutBoxStyleRecord(prCssPresentationTree(presentation), style(id).groups[PrLayoutGroup_Box]);
    }
    PrLayoutFontStyle font(const char* id) {
        return prLayoutFontStyleRecord(prCssPresentationTree(presentation), style(id).groups[PrLayoutGroup_Font]);
    }
    PrLayoutFlexStyle flex(const char* id) {
        return prLayoutFlexStyleRecord(prCssPresentationTree(presentation), style(id).groups[PrLayoutGroup_Flex]);
    }
    PrLayoutGridStyle grid(const char* id) {
        return prLayoutGridStyleRecord(prCssPresentationTree(presentation), style(id).groups[PrLayoutGroup_Grid]);
    }
    // Returns the text font of the font group of the element `id`, or the tree's default if the element names none.
    PrTextFont* textFont(const char* id) {
        PrTextFont* PR_NULLABLE named = font(id).font;
        return named != nullptr ? named : prLayoutTreeDefaultFont(prCssPresentationTree(presentation));
    }
    PrFontStyle fontStyle(const char* id) { return prTextFontStyle(textFont(id)); }
    PrLocale locale(const char* id) { return prTextFontLocale(textFont(id)); }
    PrLayoutColorStyle color(const char* id) {
        return prLayoutColorStyleRecord(prCssPresentationTree(presentation), style(id).groups[PrLayoutGroup_Color]);
    }
    PrLayoutDecorationStyle decoration(const char* id) {
        PrLayoutGroupIndex decoration = style(id).groups[PrLayoutGroup_Decoration];
        return prLayoutDecorationStyleRecord(prCssPresentationTree(presentation), decoration);
    }
    PrLayoutEffectStyle effects(const char* id) {
        return prLayoutEffectStyleRecord(prCssPresentationTree(presentation), style(id).groups[PrLayoutGroup_Effect]);
    }
    PrLayoutTableStyle table(const char* id) {
        return prLayoutTableStyleRecord(prCssPresentationTree(presentation), style(id).groups[PrLayoutGroup_Table]);
    }
    PrLayoutCompositingStyle compositing(const char* id) {
        return prLayoutCompositingStyleRecord(prCssPresentationTree(presentation),
            style(id).groups[PrLayoutGroup_Compositing]);
    }
};

bool sameColor(PrColor a, PrColor b) {
    auto near = [](float x, float y) { return x - y < 0.01f && y - x < 0.01f; };
    return near(a.r, b.r) && near(a.g, b.g) && near(a.b, b.b) && near(a.a, b.a);
}
bool sameColor(PrColor16 a, PrColor b) {
    return sameColor(prColorFromColor16(a), b);
}

PrDomElement* byId(Page& page, const char* id) {
    PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(page.document), id);
    REQUIRE(element != nullptr);
    return element;
}

// Updates the presentation as a frame does, which settles it: the animations pending before it are ready, at the
// frame's time. Returns the work counts of the update before the settle. A case about incremental work checks it
// against a full recomputation (verified); the WPT suites' --verify runs check every page's.
PrCssPresentationStats update(Page& page) {
    prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    page.updated = prCssPresentationStats(page.presentation);
    prCssPresentationSettle(page.presentation);
    return page.updated;
}

// Updates the presentation as update() does, in a viewport `width` wide, which restyles in it the elements whose styles
// read the viewport, and leaves to layout the content of the size query containers that a change restyles whole.
PrCssPresentationStats resize(Page& page, float width) {
    prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{width, 600}));
    page.updated = prCssPresentationStats(page.presentation);
    prCssPresentationSettle(page.presentation);
    return page.updated;
}

// Returns the resolved value of `property` of the element with `id`, or of its pseudo-element that `pseudoElement`
// names, as a script reads it.
String resolved(Page& page, const char* id, PrCssProperty property, const char* pseudoElement = "") {
    PrCssDeclarationName name = prCssDeclarationNameFromProperty(property);
    PrCssStyleProperties* computed = prCssElementComputedStyle(byId(page, id), pseudoElement);
    PrRawString read = prCssStyleDeclarationGetPropertyValue(prCssStylePropertiesAsCssStyleDeclaration(computed), &name);
    String value = String::adopt(read);
    return value;
}

// Returns the computed value of the custom property `text` of the element with `id`, as a script reads it.
String custom(Page& page, const char* id, const char* text) {
    PrCssStyleDeclaration* computed = prCssStylePropertiesAsCssStyleDeclaration(prCssElementComputedStyle(byId(page, id), ""));
    PrCssDeclarationName name{};
    REQUIRE(prCssStyleDeclarationNameFromText(computed, text, &name));
    String value = String::adopt(prCssStyleDeclarationGetPropertyValue(computed, &name));
    prCssDeclarationNameReset(&name);
    return value;
}

// Moves the presentation's time to `time`, updates and paints it, and checks the result against one from scratch.
// Returns what painting recorded again.
PrLayoutTreeStats frame(Page& page, double time) {
    prCssPresentationSetTime(page.presentation, time);
    update(page);
    prDrawPictureRelease(prLayoutTreePaint(prCssPresentationTree(page.presentation)));
    CHECK(verified(page.presentation));
    return prLayoutTreeStats(prCssPresentationTree(page.presentation));
}

// A host whose clock moves only when the test steps it.
struct SteppedClock {
    double now = 0;
    VariableClock reading{&now};   // the clock whose time is `now`
};

// Runs the tasks that are due, including the rendering updates among them.
void runDue(PrHtmlPage* page) {
    PrDomAgent* agent = prHtmlPageAgent(page);
    while (prDomAgentNextTaskDelay(agent) == 0 && prDomAgentRunTask(agent)) {
    }
}

// The transition and animation events that reach a document, each as its type and elapsed time in milliseconds.
struct AnimationEventLog {
    String log;
    PrDomEventListener listener;

    explicit AnimationEventLog(PrDomDocument* document) : listener{
        [](void* data, PrDomEvent* event) {
            String* log = static_cast<String*>(data);
            log->append(prDomEventType(event));
            if (PrCssTransitionEvent* transition = prCssTransitionEventQuery(event))
                formatTo(*log, "@{}", int(prCssTransitionEventElapsedTime(transition) * 1000));
            if (PrCssAnimationEvent* animation = prCssAnimationEventQuery(event))
                formatTo(*log, "@{}", int(prCssAnimationEventElapsedTime(animation) * 1000));
            log->append(" ");
        },
            &log,
            1,
            nullptr,
            nullptr,
    } {
        PrDomEventTarget* target = prDomNodeAsEventTarget(prDomDocumentAsNode(document));
        const char* const types[] = {
            "transitionrun", "transitionstart", "transitionend", "transitioncancel",
            "animationstart", "animationiteration", "animationend", "animationcancel",
        };
        for (const char* type : types)
            prDomEventTargetAddEventListener(target, type, &listener, nullptr);
    }
    AnimationEventLog(const AnimationEventLog&) = delete;
    AnimationEventLog& operator=(const AnimationEventLog&) = delete;
};

// What a page with a long CSS animation observes as a host steps its clock until the page is idle: each animation
// event, with its elapsed time and the timeline's time at which it fires, the timeline's time that a timer reads, and
// the frames that ran.
struct Observed {
    Array<String> events;
    double timerSaw = -1;
    uint32_t frames = 0;
    PrCssTimeline* PR_NULLABLE timeline = nullptr;
};

Observed observeAnimation(PrHtmlAnimationFrames frames) {
    Page fonts("");
    struct Host {
        SteppedClock clock;
        Observed seen;
    } stepped;
    SteppedClock& clock = stepped.clock;
    Observed& seen = stepped.seen;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &stepped;
    host.clock = &stepped.clock.reading;
    host.rendered = [](void* PR_NULLABLE c, PrHtmlPage*) { ++static_cast<Host*>(c)->seen.frames; };
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    host.animationFrames = frames;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(page, "<style>@keyframes grow { to { width: 300px } }"
        "#a { width: 100px; animation: grow 10s linear 500ms 2 }</style><div id=a></div>", "about:blank", nullptr) ==
        PrStatus_Ok);
    PrHtmlWindow* window = prHtmlPageWindow(page);
    PrDomDocument* document = prHtmlWindowDocument(window);
    PrDomElement* a = prDomNodeGetElementById(prDomDocumentAsNode(document), "a");
    REQUIRE(a != nullptr);
    seen.timeline = prCssDocumentTimeline(document);
    PrDomEventListener record{
        [](void* PR_NULLABLE c, PrDomEvent* event) {
            Observed* o = static_cast<Observed*>(c);
            PrStringView type = prDomEventType(event);
            double time = prCssTimelineCurrentTime(o->timeline);
            o->events.push(format("{} {:.3f} at {:.1f}", type,
                prCssAnimationEventElapsedTime(prCssAnimationEventQuery(event)), time));
        },
        &seen,
        1,
        nullptr,
        nullptr,
    };
    const char* const types[] = {"animationstart", "animationiteration", "animationend"};
    for (const char* type : types)
        prDomEventTargetAddEventListener(prDomNodeAsEventTarget(prDomElementAsNode(a)), type, &record, nullptr);
    PrHtmlTimerHandler timer{
        [](void* PR_NULLABLE c) {
            Observed* o = static_cast<Observed*>(c);
            o->timerSaw = prCssTimelineCurrentTime(o->timeline);
        },
        &seen,
        nullptr,
        nullptr,
    };
    prHtmlWindowSetTimeout(window, &timer, 12345, false);
    PrDomAgent* agent = prHtmlPageAgent(page);
    for (uint32_t step = 0; step < 100000 && !prDomAgentIsIdle(agent); ++step) {
        double delay = prDomAgentNextTaskDelay(agent);
        if (delay < 0)
            break;
        clock.now += delay;
        prDomAgentRunTask(agent);
    }
    seen.timeline = nullptr;
    prHtmlPageDestroy(page);
    return seen;
}

// Returns the boxes under `node`, joined by `separator`: the text of each text box, and the boxes under each other box
// in brackets, joined by nothing.
String boxesUnder(PrLayoutTree* tree, PrLayoutNode node, const char* separator) {
    String out("");
    for (PrLayoutNode c = prLayoutNodeFirstChild(tree, node); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(tree, c)) {
        if (c != prLayoutNodeFirstChild(tree, node))
            out.append(separator);
        if (prLayoutNodeKind(tree, c) == PrLayoutNodeKind_Text)
            out.append(prLayoutNodeText(tree, c));
        else
            formatTo(out, "[{}]", boxesUnder(tree, c, ""));
    }
    return out;
}

// Returns the boxes under the box of the element with `id`, joined by spaces (boxesUnder).
String childBoxes(Page& page, const char* id) {
    return boxesUnder(prCssPresentationTree(page.presentation), page.node(id), " ");
}

// Attaches an open shadow root to the element with `id`, holding `markup`.
PrDomShadowRoot* attachShadow(Page& page, const char* id, const char* markup) {
    PrDomShadowRootInit init = prDomShadowRootInitDefault(PrDomShadowRootMode_Open);
    PrDomShadowRoot* shadow = nullptr;
    REQUIRE(prDomElementAttachShadow(byId(page, id), &init, &shadow) == PrStatus_Ok);
    prHtmlSetInnerHtml(prDomShadowRootAsNode(shadow), markup);
    return shadow;
}

// Returns the element of the shadow tree that `selector` finds.
PrDomElement* inShadow(PrDomShadowRoot* shadow, const char* selector) {
    PrDomElement* element = nullptr;
    REQUIRE(prCssNodeQuerySelector(prDomShadowRootAsNode(shadow), selector, &element) == PrStatus_Ok);
    REQUIRE(element != nullptr);
    return element;
}

// Returns the resolved value of `property` of `element`, or of its pseudo-element `pseudoElement`, as script reads it.
String resolvedOf(PrDomElement* element, PrCssProperty property, const char* pseudoElement = "") {
    PrCssDeclarationName name = prCssDeclarationNameFromProperty(property);
    PrRawString read = prCssStyleDeclarationGetPropertyValue(
        prCssStylePropertiesAsCssStyleDeclaration(prCssElementComputedStyle(element, pseudoElement)), &name);
    String value = String::adopt(read);
    return value;
}

// Returns the used appearance of the element with `id`, or of its ::before.
CssAppearance usedAppearance(Page& page, const char* id, bool before = false) {
    const CssPresentation* presentation = page.presentation;
    const PrDomNode* node = byId(page, id);
    if (before) {
        uint32_t at = cssPresentationNodeEntry(presentation, node);
        REQUIRE(at != kHashMissing);
        node = presentation->entries.data[at].pseudos[kBeforePseudo];
        REQUIRE(node != nullptr);
    }
    uint32_t at = cssPresentationNodeEntry(presentation, node);
    REQUIRE(at != kHashMissing);
    return presentation->entries.data[at].style->appearance;
}

// Returns the commands that `html` paints at 100ms and at 1100ms, as text. The page runs in a browsing context on a
// clock that the test steps, and is painted through a view, as a host shows it. The commands that a page paints at two
// times, as text.
struct Painted {
    String first;
    String second;
};

Painted paintedAtTwoTimes(const char* html) {
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(page, html, "about:blank", nullptr) == PrStatus_Ok);
    PrDomAgent* agent = prHtmlPageAgent(page);
    // Returns the commands painted once the clock reaches `time`, as text.
    auto paintedAt = [&](double time) {
        for (uint32_t step = 0; step < 10000; ++step) {
            double delay = prDomAgentNextTaskDelay(agent);
            if (delay < 0 || clock.now + delay > time)
                break;
            clock.now += delay;
            prDomAgentRunTask(agent);
        }
        clock.now = time;
        runDue(page);
        PrLayoutCompositorDesc compositorDesc{.context = &clock, .clock = &clock.reading};
        PrLayoutCompositor* compositor = prLayoutCompositorCreate(&compositorDesc);
        PrHtmlViewDesc desc{.page = page, .compositor = compositor};
        PrHtmlView* view = prHtmlViewCreate(&desc);
        prHtmlViewSetViewport(view, PrVec2{800, 600});
        PrLayoutPlayer* player = prLayoutPlayerCreate();
        PrDrawPlay play{};
        prHtmlViewFlush(view);
        prLayoutCompositorPlay(compositor, 0, prAffine2Identity(), player, &play);
        prHtmlViewDestroy(view);
        prLayoutCompositorDestroy(compositor);
        const PrDrawPicture* picture = prDrawPlayPicture(&play);
        String text = String::adopt(prDrawPictureDump(picture));
        prDrawPictureRelease(picture);
        prLayoutPlayerDestroy(player);
        return text;
    };
    String start = paintedAt(100);
    String later = paintedAt(1100);
    prHtmlPageDestroy(page);
    return Painted{.first = move(start), .second = move(later)};
}

// Makes a script's animation of `target`'s property `name` from `start` to `end` over `duration`, on the document's
// timeline, or of its pseudo-element that `pseudoElement` names.
PrCssAnimation* animate(Page& page, PrDomElement* target, const char* name, const char* start, const char* end,
        double duration, PrCssFillMode fill, const char* pseudoElement = "") {
    const PrCssKeyframeProperty from[] = {{name, start}};
    const PrCssKeyframeProperty to[] = {{name, end}};
    const PrCssKeyframe frames[] = {
        {
            .offset = kPrF64Nan,
            .computedOffset = kPrF64Nan,
            .range = PrCssKeyword_Normal,
            .rangeOffset = 0,
            .easing = PrStringView{},
            .composite = PrCssComposite_Auto,
            .properties = from,
            .propertyCount = 1,
        },
        {
            .offset = kPrF64Nan,
            .computedOffset = kPrF64Nan,
            .range = PrCssKeyword_Normal,
            .rangeOffset = 0,
            .easing = PrStringView{},
            .composite = PrCssComposite_Auto,
            .properties = to,
            .propertyCount = 1,
        },
    };
    PrCssEffectTiming timing = prCssEffectTimingDefault();
    timing.duration = duration;
    timing.fill = fill;
    PrCssKeyframeEffect* effect = nullptr;
    PrStringView pseudo = *pseudoElement != 0 ? PrStringView{pseudoElement} : PrStringView{};
    REQUIRE(prCssKeyframeEffectCreate(page.document, target, pseudo, frames, 2, &timing, &effect) == PrStatus_Ok);
    PrCssAnimation* animation = prCssAnimationCreate(page.document, effect, prCssDocumentTimeline(page.document));
    prCssKeyframeEffectRelease(effect);
    return animation;
}

// Plays a script's animation of `target` over 10 s whose keyframes both hold `properties`, which it gives in order.
PrCssAnimation* holdProperties(Page& page, PrDomElement* target, Span<const PrCssKeyframeProperty> properties) {
    const PrCssKeyframe keyframe{
        .offset = kPrF64Nan,
        .computedOffset = kPrF64Nan,
        .range = PrCssKeyword_Normal,
        .rangeOffset = 0,
        .easing = PrStringView{},
        .composite = PrCssComposite_Auto,
        .properties = properties.data(),
        .propertyCount = properties.count(),
    };
    const PrCssKeyframe frames[] = {keyframe, keyframe};
    PrCssEffectTiming timing = prCssEffectTimingDefault();
    timing.duration = 10000;
    PrCssKeyframeEffect* effect = nullptr;
    REQUIRE(prCssKeyframeEffectCreate(page.document, target, PrStringView{}, frames, 2, &timing, &effect) ==
        PrStatus_Ok);
    PrCssAnimation* animation = prCssAnimationCreate(page.document, effect, prCssDocumentTimeline(page.document));
    prCssKeyframeEffectRelease(effect);
    REQUIRE(prCssAnimationPlay(animation) == PrStatus_Ok);
    return animation;
}

// Returns the box of the ::backdrop of the element with `id`, or kPrLayoutNodeNone.
PrLayoutNode backdropBox(Page& page, const char* id) {
    const PrCssPresentation* presentation = page.presentation;
    uint32_t at = cssPresentationNodeEntry(presentation, prDomElementAsNode(byId(page, id)));
    const CssPresentationPseudo* pseudo = at != kHashMissing ? presentation->entries.data[at].pseudos[kBackdropPseudo] : nullptr;
    uint32_t own = pseudo != nullptr ? cssPresentationNodeEntry(presentation, pseudo) : kHashMissing;
    return own != kHashMissing ? presentation->entries.data[own].layoutNode : PrLayoutNode(kPrLayoutNodeNone);
}

// Returns true if the document's top layer holds the element, pending removal or not.
bool topLayerHolds(PrDomDocument* document, const PrDomElement* element) {
    uint32_t count = 0;
    PrDomElement* const* layer = prDomDocumentTopLayer(document, &count);
    return Span(layer, count).contains(element);
}

bool topLayerHolds(Page& page, const char* id) {
    return topLayerHolds(page.document, byId(page, id));
}

// Makes a script's animation of `target`'s width from 10px to 110px over `duration`, on the document's timeline.
PrCssAnimation* animateWidth(Page& page, PrDomElement* target, double duration, PrCssFillMode fill) {
    return animate(page, target, "width", "10px", "110px", duration, fill);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a stretch size reaches layout, and fills the containing block less the margins") {
    Page page("<style>body { margin: 0 } #a { width: stretch; margin-left: 30px; height: 10px }</style><div id=a></div>");
    CHECK(page.box("a").width.bits == prLayoutLengthStretch().bits);
    CHECK(page.bounds("a").left == 30.0f);
    CHECK(page.bounds("a").right == 800.0f);
}

TEST_CASE("size containment applies to captions and replaced elements, but not to tables or their internal boxes") {
    Page page("<style>.c { contain: size }</style><div id=d class=c></div><div id=t class=c style='display: table'>"
        "</div><table><caption id=cap class=c>x</caption><tr><td id=cell class=c>y</td></tr></table>"
        "<iframe id=cv class=c style='display: table'></iframe>");
    CHECK(page.box("d").containBlock == 1);
    CHECK(page.box("t").containBlock == 0);
    CHECK(page.box("t").containInline == 0);
    CHECK(page.box("cap").containBlock == 1);
    CHECK(page.box("cell").containBlock == 0);
    CHECK(page.box("cv").containBlock == 1);
    CHECK(page.box("cv").containInline == 1);
}

TEST_CASE("a rendering update remembers the size of a box whose contain-intrinsic-size asks for it") {
    // A box holding a block 30px wide and 50px tall, whose contain-intrinsic-size is auto 1px in either axis.
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(page, "<!doctype html><div id=p><div id=t style='width: max-content'>"
        "<div style='width: 30px; height: 50px'></div></div></div>", "about:blank", nullptr) == PrStatus_Ok);
    PrHtmlWindow* window = prHtmlPageWindow(page);
    PrDomDocument* document = prHtmlWindowDocument(window);
    PrDomElement* parent = prDomNodeGetElementById(prDomDocumentAsNode(document), "p");
    PrDomElement* target = prDomNodeGetElementById(prDomDocumentAsNode(document), "t");
    REQUIRE(target != nullptr);
    PrHtmlFrameRequestCallback frame{};
    frame.invoke = [](void* PR_NULLABLE, double) {};
    auto render = [&] {
        prHtmlWindowRequestAnimationFrame(window, &frame);
        clock.now += 20;
        runDue(page);
    };
    auto style = [&](const char* value) { prDomElementSetAttribute(target, "style", value); };
    auto check = [&](double width, double height) {
        PrDomRect rect = prCssElementGetBoundingClientRect(target);
        CHECK(rect.width == width);
        CHECK(rect.height == height);
    };

    SUBCASE("before a rendering update records it, and after, through a frame without a box") {
        style("width: max-content; contain-intrinsic-size: auto 1px; content-visibility: hidden; ");
        check(1, 1);
        style("width: max-content; contain-intrinsic-size: auto 1px; ");
        render();
        style("width: max-content; contain-intrinsic-size: auto 1px; display: none");
        render();
        style("width: max-content; contain-intrinsic-size: auto 1px; content-visibility: hidden; ");
        check(30, 50);
    }
    SUBCASE("size containment records the size that it gives the box") {
        style("width: max-content; contain-intrinsic-size: auto 1px; contain: size");
        render();
        style("width: max-content; contain-intrinsic-size: auto 1px; content-visibility: hidden; ");
        check(1, 1);
    }
    SUBCASE("only in an axis whose contain-intrinsic-size asks for it") {
        style("width: max-content; contain-intrinsic-width: auto 1px");
        render();
        style("width: max-content; contain-intrinsic-size: auto 1px; content-visibility: hidden; ");
        check(30, 1);
    }
    SUBCASE("in logical axes") {
        style("width: max-content; contain-intrinsic-size: auto 1px; ");
        render();
        style("width: max-content; contain-intrinsic-size: auto 1px; content-visibility: hidden; writing-mode: vertical-lr");
        check(50, 30);
    }
    SUBCASE("a box whose style does not ask for it forgets it at once, but no style without a box does") {
        style("width: max-content; contain-intrinsic-size: auto 1px; ");
        render();
        style("width: max-content; contain-intrinsic-size: 1px; display: none; content-visibility: hidden; ");
        render();
        style("width: max-content; contain-intrinsic-size: auto 1px; content-visibility: hidden; ");
        check(30, 50);
        style("width: max-content; contain-intrinsic-size: 1px; content-visibility: hidden; ");
        check(1, 1);
        style("width: max-content; contain-intrinsic-size: auto 1px; content-visibility: hidden; ");
        check(1, 1);
    }
    SUBCASE("an inline box that is not atomic neither records nor forgets it") {
        style("width: max-content; contain-intrinsic-size: auto 1px; ");
        render();
        style("width: max-content; display: inline; contain-intrinsic-size: 1px");
        render();
        style("width: max-content; contain-intrinsic-size: auto 1px; content-visibility: hidden; ");
        check(30, 50);
    }
    SUBCASE("an element of display contents, which has no box, neither records nor forgets it") {
        // The element's text takes the element's own style.
        style("width: max-content; contain-intrinsic-size: auto 1px; ");
        render();
        PrDomNode* text = prDomTextAsNode(prDomTextCreate(document, "x"));
        prDomNodeAppendChild(prDomElementAsNode(target), text);
        style("width: max-content; display: contents; contain-intrinsic-size: 1px");
        render();
        prDomNodeRemove(text);
        prDomNodeRelease(text);
        style("width: max-content; contain-intrinsic-size: auto 1px; content-visibility: hidden; ");
        check(30, 50);
    }
    SUBCASE("a box that fragments sums its content box across its fragments, less the edges that it keeps") {
        prDomElementSetAttribute(parent, "style", "columns: 2; column-gap: 0; width: 200px; height: 40px");
        style("width: max-content; contain-intrinsic-size: auto 1px; padding: 5px 0; border: 2px solid");
        render();
        prDomElementSetAttribute(parent, "style", "");
        style("width: max-content; contain-intrinsic-size: auto 1px; content-visibility: hidden; padding: 5px 0; border: 2px solid");
        check(30 + 4, 50 + 14);
    }
    SUBCASE("a disconnected element forgets it at the next rendering update, unless it is connected by then") {
        // The test holds the element, as a script would.
        prDomNodeRetain(prDomElementAsNode(target));
        style("width: max-content; contain-intrinsic-size: auto 1px; ");
        render();
        style("width: max-content; contain-intrinsic-size: auto 1px; content-visibility: hidden; ");
        prDomNodeRemove(prDomElementAsNode(target));
        prDomNodeAppendChild(prDomElementAsNode(parent), prDomElementAsNode(target));
        check(30, 50);
        prDomNodeRemove(prDomElementAsNode(target));
        render();
        prDomNodeAppendChild(prDomElementAsNode(parent), prDomElementAsNode(target));
        check(1, 1);
        prDomNodeRelease(prDomElementAsNode(target));
    }
    prHtmlPageDestroy(page);
}

TEST_CASE("the user agent sheet styles HTML's elements") {
    Page page("<body id=b><h1 id=h>Title</h1><p id=p>Text</p><span id=s>x</span></body>");
    CHECK(page.box("b").display == PrLayoutDisplay_Block);
    CHECK(page.box("s").display == PrLayoutDisplay_Inline);
    CHECK(px(page.box("b").margin[PrRectSide_Left]) == 8.0f);
    CHECK(page.fontStyle("h").size == 32.0f);
    CHECK(page.fontStyle("h").weight == 700.0f);
    // 0.67em of 32px is 21.44px, which a length holds as 1372/64.
    CHECK(px(page.box("h").margin[PrRectSide_Top]) == 21.4375f);
    CHECK(px(page.box("p").margin[PrRectSide_Top]) == 16.0f);
    // The body's margin, with the heading's margin collapsing through it, in layout's units: 21.44px truncates to
    // 1372/64.
    CHECK(page.bounds("h").left == 8.0f);
    CHECK(page.bounds("h").top == 21.4375f);
}

TEST_CASE("author rules apply in order of specificity, importance and appearance") {
    Page page("<style>#a { width: 10px } .c { width: 20px } div { width: 30px }"
        ".i { width: 40px !important } #i { width: 50px }div.late { height: 1px } div.late { height: 2px }</style>"
        "<div id=a class=c></div><div id=i class=i></div><div id=late class=late></div>"
        "<div id=inline style='width: 60px' class=c></div>");
    CHECK(px(page.box("a").width) == 10.0f);
    CHECK(px(page.box("i").width) == 40.0f);
    CHECK(px(page.box("late").height) == 2.0f);
    CHECK(px(page.box("inline").width) == 60.0f);
}

TEST_CASE("a rule whose subject requires its parent's features through `&` matches where they are, and follows them") {
    // The rule index files a nested rule under the features that `&` requires: one parent selector's, or each of
    // several parent selectors'. An element carrying more than one of them matches the rule once.
    Page page("<style>.a { &.b { width: 10px } &[data-x] { height: 10px } }"
        ".p, .q { &.r { width: 20px } & + span { width: 30px } }"
        ".outer .mid { .leaf { width: 40px } } :is(.m, div).z { min-width: 5px }</style>"
        "<div class=a><div class='a b' id=ab></div><div class=a data-x id=ax></div><div class=b id=b></div></div>"
        "<div class='p q r' id=pqr></div><span id=after></span><div class='q r' id=qr></div><div class=r id=r></div>"
        "<div class=outer><div class=mid><div class=leaf id=in></div></div></div>"
        "<div class=mid><div class=leaf id=out></div></div><div class='m z' id=mz></div><p class=z id=pz></p>");
    CHECK(verified(page.presentation));
    CHECK(px(page.box("ab").width) == 10.0f);
    CHECK(px(page.box("ax").height) == 10.0f);
    CHECK(px(page.box("b").width) != 10.0f);
    CHECK(px(page.box("pqr").width) == 20.0f);
    CHECK(px(page.box("qr").width) == 20.0f);
    CHECK(px(page.box("r").width) != 20.0f);
    CHECK(px(page.box("in").width) == 40.0f);
    CHECK(px(page.box("out").width) != 40.0f);
    CHECK(px(page.box("mz").minWidth) == 5.0f);
    CHECK(px(page.box("pz").minWidth) != 5.0f);

    // The features that `&` requires restyle the elements that carry them, and the ancestors' those below them.
    prDomElementSetAttribute(byId(page, "b"), "class", "a b");
    prDomElementSetAttribute(byId(page, "r"), "class", "p r");
    prDomElementSetAttribute(prDomNodeParentElement(prDomElementAsNode(byId(page, "out"))), "class", "mid outer");
    update(page);
    CHECK(verified(page.presentation));
    CHECK(px(page.box("b").width) == 10.0f);
    CHECK(px(page.box("r").width) == 20.0f);
    CHECK(px(page.box("out").width) != 40.0f);
}

TEST_CASE("a nested style rule matches relative to its parent's selectors, with their greatest specificity") {
    // css-nesting-1/#nest-selector: `&` is :is() of the parent's selectors. `#none` matches nothing, and still gives
    // the nested selectors the specificity of an ID, which beats the later `.a .b.b`.
    Page page("<style>#none, .a { .b { width: 10px } &.c { width: 20px } > .d { width: 30px }"
        "@supports (width: 0) { .e { width: 40px } } } .a .b.b { width: 50px } .a .d { height: 1px }"
        ".a { .f { .g { width: 60px } } }</style>"
        "<div class=a id=a><div class=b id=b></div><div><div class=d id=deep></div></div><div class=d id=d></div>"
        "<div class=e id=e></div><div class=f><div class=g id=g></div></div></div>"
        "<div class='a c' id=c></div><div class=b id=outside></div>");
    CHECK(px(page.box("b").width) == 10.0f);
    CHECK(px(page.box("c").width) == 20.0f);
    CHECK(px(page.box("d").width) == 30.0f);
    CHECK(px(page.box("deep").width) != 30.0f);
    CHECK(px(page.box("e").width) == 40.0f);
    CHECK(px(page.box("g").width) == 60.0f);
    CHECK(px(page.box("outside").width) != 10.0f);
}

TEST_CASE("declarations among nested rules apply in their place, with the selectors of the rule around them") {
    // css-nesting-1/#nested-declarations-rule: they keep the parent's selectors, each with its own specificity, and a
    // pseudo-element's.
    Page page("<style>.a { width: 10px; & { width: 20px } width: 30px; @supports (width: 0) { height: 5px } }"
        "#none, .p::before { content: 'x'; @supports (width: 0) { width: 7px } }</style>"
        "<div class=a id=a></div><div class=p id=p></div>");
    CHECK(px(page.box("a").width) == 30.0f);
    CHECK(px(page.box("a").height) == 5.0f);
    CHECK(resolved(page, "p", PrCssProperty_Width, "::before") == "7px");
    CHECK(px(page.box("p").width) != 7.0f);
}

TEST_CASE("an `&` stands for none of its parent's selectors that are invalid where it is written") {
    // A pseudo-element's selector is not valid in :is(), and adds no specificity there, so `div` (0, 0, 1) is later and
    // wins. A :has() is not valid inside :has() (csswg-drafts#9600).
    Page page("<style>*, ::before { & * { width: 10px } } div { width: 20px }li:has(b) { :has(> &) { height: 5px } }</style>"
        "<div id=a></div><ul id=list><li><b>x</b></li></ul>");
    CHECK(px(page.box("a").width) == 20.0f);
    CHECK(px(page.box("list").height) != 5.0f);
}

TEST_CASE("revert-rule rolls a property back to its winner as if the rule were not there") {
    // css-cascade-5/#revert-rule-keyword: the rule's own earlier declaration and its important declarations go too. A
    // nested rule, the parent's own declarations after it and a revert-layer each count as a rule of their own.
    Page page("<style>#a { width: 10px } #a { width: 1px; width: revert-rule }"
        "#b { width: revert-rule !important; height: 1px } #b { width: 20px; height: 2px }"
        "#c { width: 30px; & { width: 3px; width: revert-rule } } #d { width: 40px; .x {} width: 4px; width: revert-rule }"
        "#e { --v: 5px; --w: 50px } #e { --v: revert-rule } #e { --v: revert-rule; --w: revert-rule; width: var(--w) }"
        "#f { --u: revert-rule }"
        "@layer one, two; @layer one { #g { width: 60px } } @layer two { #g { width: revert-rule } #g { width: revert-layer } }"
        "#g { width: 6px } #g { width: revert-layer } #g { width: revert-rule }"
        "#h { width: 10px } #h { inline-size: 5px } #h { width: 3px; width: revert-rule }"
        "#i { inline-size: 5px } #i { width: 10px } #i { inline-size: 3px; inline-size: revert-rule }</style>"
        "<div id=a></div><div id=b></div><div id=c></div><div id=d></div><div id=e></div><div id=f></div>"
        "<div id=g></div><div id=h></div><div id=i></div>");
    CHECK(px(page.box("a").width) == 10.0f);
    CHECK(px(page.box("b").width) == 20.0f);
    CHECK(px(page.box("b").height) == 2.0f);
    CHECK(px(page.box("c").width) == 30.0f);
    CHECK(px(page.box("d").width) == 40.0f);
    CHECK(custom(page, "e", "--v") == "5px");
    CHECK(px(page.box("e").width) == 50.0f);
    // With no winner before it, a custom property has no cascaded value.
    CHECK(custom(page, "f", "--u").isEmpty());
    // The unlayered revert-layer rolls back to layer two, whose revert-layer rolls back to layer one's 60px, and the
    // last rule's revert-rule takes that.
    CHECK(px(page.box("g").width) == 60.0f);
    // The winner that a revert-rule restores keeps its place against its flow-relative or physical counterpart.
    CHECK(px(page.box("h").width) == 5.0f);
    CHECK(px(page.box("i").width) == 10.0f);
}

TEST_CASE("a substitution that gives revert, revert-layer or revert-rule rolls back as if it were declared") {
    // css-values-5/#resolve-property: the value is determined as if the keyword were its specified value all along, for
    // a longhand, a shorthand's longhands and a custom property, whatever substitution function gives it.
    Page page("<style>#a { width: 10px } #a { width: 1px; width: var(--none, revert-rule) }"
        "@layer one { #b { width: 20px } } @layer two { #b { width: var(--none, revert-layer) } }"
        "#c { margin-top: 3px } #c { margin-top: var(--none, revert) }"
        "#d { width: 40px } #d { width: attr(data-w type(<length>), revert-rule) }"
        "#e { margin-left: 5px; margin-top: 7px } #e { margin: var(--none, revert-rule) }"
        "#f { --v: 6px } #f { --v: var(--none, revert-rule); width: var(--v) }"
        "@layer one { #g { --w: 7px } } @layer two { #g { --w: revert-layer } } #g { width: var(--w) }"
        "#h { width: 8px } #h { width: var(--none, revert-rule) } #h { width: var(--none, revert-rule) }"
        "#i { width: 9px } #i { width: if(style(--x: 1): 1px; else: revert-rule) }"
        "#j { width: 11px } #j { width: ident(revert- rule) }"
        "#k { --u: 12px } #k { --u: attr(data-u type(*)) } #k { width: var(--u) }"
        "#l { margin-top: 13px } #l { margin-top: attr(data-l type(*)) }</style>"
        "<div id=a></div><div id=b></div><p id=c></p><div id=d></div><div id=e></div><div id=f></div>"
        "<div id=g></div><div id=h></div><div id=i></div><div id=j></div><div id=k data-u=revert-rule></div>"
        "<p id=l data-l=revert-layer></p>");
    CHECK(px(page.box("a").width) == 10.0f);
    CHECK(px(page.box("b").width) == 20.0f);
    // An author revert rolls back to the user agent's margin, where an invalid value would take none.
    CHECK(resolved(page, "c", PrCssProperty_MarginTop) == "16px");
    CHECK(px(page.box("d").width) == 40.0f);
    CHECK(resolved(page, "e", PrCssProperty_MarginLeft) == "5px");
    CHECK(resolved(page, "e", PrCssProperty_MarginTop) == "7px");
    CHECK(custom(page, "f", "--v") == "6px");
    CHECK(px(page.box("f").width) == 6.0f);
    CHECK(custom(page, "g", "--w") == "7px");
    CHECK(px(page.box("g").width) == 7.0f);
    // The last rule's revert-rule rolls back to the middle rule's, whose own substitution rolls back past it.
    CHECK(px(page.box("h").width) == 8.0f);
    CHECK(px(page.box("i").width) == 9.0f);
    CHECK(px(page.box("j").width) == 11.0f);
    CHECK(custom(page, "k", "--u") == "12px");
    CHECK(px(page.box("k").width) == 12.0f);
    // An attribute's value may be a CSS-wide keyword. Unlayered, revert-layer rolls back past every author rule.
    CHECK(resolved(page, "l", PrCssProperty_MarginTop) == "16px");
}

TEST_CASE("a rollback replays the cascade without what it rolls back from") {
    // css-cascade-5/#default: each rollback keeps what the earlier ones left out, at either importance, and a
    // declaration keeps its order against its physical or flow-relative counterpart.
    Page page("<style>#a { margin-left: 5px } #a { margin-inline-start: 7px } #a { margin-left: var(--n, revert-rule) }"
        "#a { margin-left: revert-rule }"
        "#b { width: 5px !important } #b { width: var(--n, revert-rule) !important } #b { width: revert-rule !important }"
        "#c { width: var(--n, revert-rule) } #c { width: revert-rule }rect { fill: revert-layer }"
        "#d { width: 15px } #e { width: 22px !important } #e { width: 3px }"
        ".m { width: 30px } .m { width: attr(data-w type(*)) }</style>"
        "<div id=a></div><div id=b></div><table id=c width=50></table><svg><rect id=r fill='var(--n, revert-rule)' /></svg>"
        "<div id=d style='width: var(--n, revert-rule)'></div>"
        "<div id=e style='width: var(--n, revert-layer) !important'></div>"
        "<div class=m id=m data-w=revert-rule></div><div class=m id=n data-w=40px></div>");
    CHECK(resolved(page, "a", PrCssProperty_MarginLeft) == "7px");
    CHECK(px(page.box("b").width) == 5.0f);
    // The rule's rollback reaches the hint before the first author rule.
    CHECK(resolved(page, "c", PrCssProperty_Width) == "50px");
    // The author's revert-layer rolls back to the hint, whose revert-rule rolls back past it to the default.
    CHECK(resolved(page, "r", PrCssProperty_Fill) == "rgb(0, 0, 0)");
    CHECK(px(page.box("d").width) == 15.0f);
    // An important revert-layer in the style attribute keeps the author's important declarations.
    CHECK(px(page.box("e").width) == 22.0f);
    // Two elements that match the same rules roll back by their own attributes.
    CHECK(px(page.box("m").width) == 30.0f);
    CHECK(px(page.box("n").width) == 40.0f);
}

TEST_CASE("a revert-layer rolls back within the layers of its encapsulation context") {
    // css-cascade-5/#cascade-context: each tree's rules have layers of their own, so a shadow tree's rules are in none
    // of the document's layers.
    Page page("<style>@layer a { #h { width: 30px } } #h { width: revert-layer } #g { width: revert-layer }</style>"
        "<div id=h></div><div id=g></div>");
    attachShadow(page, "h", "<style>:host { height: 1px }</style>");
    attachShadow(page, "g", "<style>:host { width: 20px }</style>");
    update(page);
    CHECK(px(page.box("h").width) == 30.0f);
    CHECK(px(page.box("g").width) == 20.0f);
}

TEST_CASE("a custom property that rolls back is animated by the importance of its winner") {
    // css-cascade-5/#importance: an animation applies over a normal declaration, which an important one that rolls back
    // to it does not change. A keyword that a keyframe's substitution gives acts as a declared one.
    Page page("<style>@property --len { syntax: '<length>'; inherits: false; initial-value: 0px }"
        "@keyframes g { from { --len: 10px } to { --len: 30px } }@keyframes m { from, to { --v: var(--n, revert-layer) } }"
        "#a { --len: 1px; animation: g 10s -5s linear paused } #a { --len: revert-rule !important }"
        "#b { --v: 5px; animation: m 10s -5s linear paused }</style><div id=a></div><div id=b></div>");
    CHECK(custom(page, "a", "--len") == "20px");
    CHECK(custom(page, "b", "--v") == "5px");
}

TEST_CASE("a substitution rolls back in the context that its value computes in") {
    // css-values-5/#resolve-property: an if() that a font-relative registered value decides, and a shorthand that
    // substitutes it, read the element's font. A rollback from attr() keeps no taint of the value it replaced.
    Page page("<style>@property --l { syntax: '<length>'; inherits: false; initial-value: 0px }"
        "#a { width: 10px } #a { font-size: 20px; --l: 1em; width: if(style(--l: 20px): revert-rule; else: 5px) }"
        "#b { font-size: 20px; --l: 1em; --c: if(style(--l: 20px): 5px; else: 1px); margin: var(--c, revert-rule) }"
        "#k { --u: url(a.png) } #k { --u: attr(data-u type(*)) } #k { background-image: var(--u) }</style>"
        "<div id=a></div><div id=b></div><div id=k data-u=revert-rule></div>");
    CHECK(px(page.box("a").width) == 10.0f);
    CHECK(resolved(page, "b", PrCssProperty_MarginLeft) == "5px");
    CHECK(prStringContains(resolved(page, "k", PrCssProperty_BackgroundImage), "a.png"));
}

TEST_CASE("a nested @layer statement declares no layers") {
    // css-nesting-1/#nested-group-rules: only a block nests.
    Page page("<style>.a { @layer one, two; } @layer two, one; @layer one { .a { width: 10px } }"
        "@layer two { .a { width: 20px } }</style><div class=a id=a></div>");
    CHECK(px(page.box("a").width) == 10.0f);
}

TEST_CASE("a scoped rule matches subjects at and below a root, above its limits") {
    // css-cascade-6/#scope-limits: the subject must be in scope, and the rest of the selector is not bound by it. Rules
    // in a group rule in the @scope are scoped too.
    Page page("<style>@scope (.root) to (.limit) { .x { width: 10px } :scope { height: 5px }"
        "main :scope .y { width: 20px } @supports (width: 0) { .z { width: 30px } } }</style>"
        "<main><div class=root id=root><p class=x id=in></p><div class=limit id=limit><p class=x id=below></p></div>"
        "<p class=y id=y></p><p class=z id=z></p></div><p class=x id=out></p></main>");
    CHECK(px(page.box("in").width) == 10.0f);
    CHECK(px(page.box("root").height) == 5.0f);
    CHECK(px(page.box("y").width) == 20.0f);
    CHECK(px(page.box("z").width) == 30.0f);
    CHECK(px(page.box("below").width) != 10.0f);
    CHECK(px(page.box("limit").width) != 10.0f);
    CHECK(px(page.box("out").width) != 10.0f);
}

TEST_CASE("of two scoped declarations of the same specificity, the nearer root wins over order") {
    // css-cascade-6/#cascade-proximity: proximity comes after specificity and before order of appearance. An implied
    // :scope adds no specificity, so `.x` beats the scoped `p` whatever their roots.
    Page page("<style>@scope (.a) { p { width: 10px } } @scope (.b) { p { width: 20px } }"
        "@scope (.a) { .x { height: 1px } } @scope (.b) { p { height: 2px } }</style>"
        "<div class=b><div class=a><p id=p class=x></p></div></div><div class=a><div class=b><p id=q></p></div></div>");
    CHECK(px(page.box("p").width) == 10.0f);
    CHECK(px(page.box("q").width) == 20.0f);
    CHECK(px(page.box("p").height) == 1.0f);
}

TEST_CASE("declarations directly in @scope match its root with no specificity") {
    // css-cascade-6/#scoped-declarations: they are :where(:scope), so a later type selector wins over them.
    Page page("<style>@scope (.a) { width: 10px; height: 10px } div { height: 20px }</style><div class=a id=a></div>");
    CHECK(px(page.box("a").width) == 10.0f);
    CHECK(px(page.box("a").height) == 20.0f);
}

TEST_CASE("a nested @scope finds its roots inside the outer scope, and `&` in its start is the parent rule") {
    // css-cascade-6/#scope-scope and css-nesting-1/#nesting-at-scope. In the scoped rules, `&` is :where(:scope).
    Page page("<style>@scope (.outer) { @scope (:scope > .inner) { .x { width: 10px } } }"
        ".card { @scope (& > .body) to (& .stop) { .x { height: 5px } & { min-width: 1px } } }</style>"
        "<div class=outer><div class=inner><p class=x id=a></p></div><div><div class=inner><p class=x id=b></p>"
        "</div></div></div><div class=inner><p class=x id=c></p></div>"
        "<div class=card><div class=body id=body><p class=x id=d></p><div class=stop><p class=x id=e></p></div></div>"
        "</div>");
    CHECK(px(page.box("a").width) == 10.0f);
    CHECK(px(page.box("b").width) != 10.0f);
    CHECK(px(page.box("c").width) != 10.0f);
    CHECK(px(page.box("d").height) == 5.0f);
    CHECK(px(page.box("e").height) != 5.0f);
    CHECK(resolvedOf(byId(page, "body"), PrCssProperty_MinWidth) == "1px");
}

TEST_CASE("a nested @scope's root is a root in each outer scope that holds it") {
    // The limit ends the outer scope rooted at #b before #p, and not the one rooted at #a, which still holds #p.
    Page page("<style>@scope (.o) to (:scope > * > .lim) { @scope (.i) { p { width: 10px } } }</style>"
        "<div class=o><div class=o><div class=i><div class=lim><p id=p></p></div></div></div></div>");
    CHECK(px(page.box("p").width) == 10.0f);
}

TEST_CASE("an @scope with no start is rooted at the parent of its style element") {
    Page page("<div id=r><style>@scope { p { width: 10px } :scope { height: 5px } }</style><p id=in></p></div>"
        "<p id=out></p>");
    CHECK(px(page.box("in").width) == 10.0f);
    CHECK(px(page.box("r").height) == 5.0f);
    CHECK(px(page.box("out").width) != 10.0f);
}

TEST_CASE("a scoped selector's ancestors include its scope's roots, through the outer rules, and their ancestors") {
    // The roots' features filter the elements that the rule tests, which must still find each element under a root.
    Page page("<style>@scope (#o .root) { @scope (> .inner) { .x em { color: green } } }"
        "@scope (.root) to (.stop) { + p, > .y { color: blue } }</style>"
        "<div id=o><div class=root><div class=inner><p class=x><em id=yes>e</em></p></div><p class=y id=y></p></div>"
        "<div class=inner><p class=x><em id=noroot>e</em></p></div></div>"
        "<div class=root><div class=inner><p class=x><em id=noouter>e</em></p></div></div>"
        "<div id=late><div id=lr><div class=inner><p class=x><em id=gains>e</em></p></div></div></div>");
    CHECK(verified(page.presentation));
    CHECK(resolved(page, "yes", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolved(page, "noroot", PrCssProperty_Color) == "rgb(0, 0, 0)");
    CHECK(resolved(page, "noouter", PrCssProperty_Color) == "rgb(0, 0, 0)");
    CHECK(resolved(page, "y", PrCssProperty_Color) == "rgb(0, 0, 255)");
    CHECK(resolved(page, "gains", PrCssProperty_Color) == "rgb(0, 0, 0)");
    // A root and an outer rule's root that the elements' ancestors gain, and lose.
    PrDomElement* o = byId(page, "o");
    PrDomElement* late = byId(page, "late");
    prDomElementSetAttribute(byId(page, "lr"), "class", "root");
    prDomElementSetAttribute(o, "id", "");
    prDomElementSetAttribute(late, "id", "o");
    update(page);
    CHECK(resolved(page, "gains", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolved(page, "yes", PrCssProperty_Color) == "rgb(0, 0, 0)");
}

TEST_CASE("an @scope rooted at the document holds its top element, and :scope matches no element there") {
    // css-cascade-6/#scope-limits: a sheet with no owner node is rooted at the document, a virtual root
    // (selectors-4/#the-scope-pseudo) that is the parent of the root element.
    Page page("<html id=h><body id=bd><div id=a><p id=b></p></div>");
    PrCssStyleSheet* sheet = nullptr;
    REQUIRE(prCssStyleSheetCreate(page.document, nullptr, &sheet) == PrStatus_Ok);
    REQUIRE(prCssStyleSheetReplaceSync(sheet, "@scope { html { min-height: 1px } > html > body > #a { width: 10px }"
        " :scope { height: 5px } & { min-width: 3px } :scope > body { width: 7px }"
        " @scope { #b { width: 20px } } }") == PrStatus_Ok);
    REQUIRE(prCssDocumentSetAdoptedStyleSheets(page.document, &sheet, 1) == PrStatus_Ok);
    frame(page, 0);
    CHECK(px(page.box("h").minHeight) == 1.0f);
    CHECK(px(page.box("a").width) == 10.0f);
    CHECK(px(page.box("h").height) != 5.0f);
    CHECK(px(page.box("h").minWidth) != 3.0f);
    CHECK(px(page.box("bd").width) != 7.0f);
    CHECK(px(page.box("b").width) == 20.0f);
    prCssStyleSheetRelease(sheet);
}

TEST_CASE("a document scoping root matches :is() and :where() of :scope, and only above its own top element") {
    // selectors-4/#featureless: a logical combination matches the featureless root if its argument can. A use element's
    // instance has no parent element either, but the document is not its parent.
    Page page("<html id=h><body id=bd><svg><defs><g id=t class=g></g></defs><use id=u href='#t'/></svg>");
    PrCssStyleSheet* sheet = nullptr;
    REQUIRE(prCssStyleSheetCreate(page.document, nullptr, &sheet) == PrStatus_Ok);
    REQUIRE(prCssStyleSheetReplaceSync(sheet, "@scope { :where(:scope) > html { min-height: 1px }"
        " :is(:scope) body { width: 7px } :is(:root, .g:not(defs > *)) { min-width: 3px } }") == PrStatus_Ok);
    REQUIRE(prCssDocumentSetAdoptedStyleSheets(page.document, &sheet, 1) == PrStatus_Ok);
    frame(page, 0);
    CHECK(px(page.box("h").minHeight) == 1.0f);
    CHECK(px(page.box("bd").width) == 7.0f);
    CHECK(px(page.box("h").minWidth) == 3.0f);
    // The instance follows the root element in the walk, which must not lend it the root element's match.
    PrDomShadowRoot* instances = prDomElementHostedShadowRoot(byId(page, "u"));
    REQUIRE(instances != nullptr);
    CHECK(resolvedOf(inShadow(instances, "g"), PrCssProperty_MinWidth) == "auto");
    prCssStyleSheetRelease(sheet);
}

TEST_CASE("a pseudo-element's rules style it, under its originating element's features, and it inherits from it") {
    Page page("<style>#a { color: rgb(255, 0, 0); width: 10px; list-style-type: square }"
        "#a::before { content: 'x'; width: 20px }div.c::after { content: counter(n) ' ' }"
        "section > div::marker { color: rgb(0, 0, 255) }#a:before { font-size: 30px }"
        "#a::before::marker { content: 'm' }#a::before:hover { width: 40px }</style>"
        "<section><div id=a class=c></div></section><div id=b></div>");
    CHECK(resolved(page, "a", PrCssProperty_Width) == "10px");
    CHECK(resolved(page, "a", PrCssProperty_Content) == "normal");
    CHECK(resolved(page, "a", PrCssProperty_Width, "::before") == "20px");
    CHECK(resolved(page, "a", PrCssProperty_Content, "::before") == "\"x\"");
    CHECK(resolved(page, "a", PrCssProperty_FontSize, ":before") == "30px");
    CHECK(resolved(page, "a", PrCssProperty_Color, "::before") == "rgb(255, 0, 0)");
    CHECK(resolved(page, "a", PrCssProperty_ListStyleType, "::before") == "square");
    CHECK(resolved(page, "a", PrCssProperty_Content, "::after") == "counter(n) \" \"");
    CHECK(resolved(page, "a", PrCssProperty_Color, "::marker") == "rgb(0, 0, 255)");
    CHECK(resolved(page, "b", PrCssProperty_Color, "::marker") == "rgb(0, 0, 0)");
    // On ::before and ::after, content: normal computes to none. On ::marker it stays normal.
    CHECK(resolved(page, "b", PrCssProperty_Content, "::before") == "none");
    CHECK(resolved(page, "b", PrCssProperty_Content, "::marker") == "normal");
    // A marker of a ::before inherits from the ::before.
    CHECK(resolved(page, "a", PrCssProperty_FontSize, "::before::marker") == "30px");
    CHECK(resolved(page, "a", PrCssProperty_Content, "::before::marker") == "\"m\"");
    // An argument without a colon names the element, and so does a pseudo-element that the cascade does not style.
    CHECK(resolved(page, "a", PrCssProperty_Width, "before") == "10px");
    CHECK(resolved(page, "a", PrCssProperty_Width, "::selection") == "10px");
    // An argument that is not a pseudo-element gives an empty style.
    CHECK(resolved(page, "a", PrCssProperty_Width, ":hover").isEmpty());
    CHECK(resolved(page, "a", PrCssProperty_Width, "::nonsense").isEmpty());
    CHECK(resolved(page, "a", PrCssProperty_Width, "::part(x)").isEmpty());
}

TEST_CASE("a computed style gives the element's custom properties, read one at a time and listed after the longhands") {
    Page page("<style>#a { --fill: rgba(0,0,0,0.48); --blur: 20px; --ref: var(--blur) 1px }#b { --own: x }</style>"
        "<div id=a><div id=b></div></div>");
    CHECK(custom(page, "a", "--fill") == "rgba(0,0,0,0.48)");
    CHECK(custom(page, "a", "--ref") == "20px 1px");
    // Custom properties inherit.
    CHECK(custom(page, "b", "--blur") == "20px");
    CHECK(custom(page, "b", "--own") == "x");
    CHECK(custom(page, "a", "--own").isEmpty());
    PrRawString text = prCssStyleDeclarationCssText(
        prCssStylePropertiesAsCssStyleDeclaration(prCssElementComputedStyle(byId(page, "b"), "")));
    String listed = String::adopt(text);
    CHECK(prStringContains(listed, "--own: x;"));
    CHECK(prStringFind(listed, "--blur: 20px;") > prStringFind(listed, "width:"));
}

TEST_CASE("::first-line and ::first-letter take their rules, and the first letter inherits from the first line") {
    Page page("<style>#a { color: rgb(255, 0, 0); font-size: 10px; width: 10px }"
        "#a::first-line { color: rgb(0, 0, 255); font-size: 20px; direction: rtl; writing-mode: vertical-rl }"
        "#a::first-letter { font-weight: 700 }</style><p id=a>text</p><p id=b>text</p>");
    CHECK(resolved(page, "a", PrCssProperty_Color, "::first-line") == "rgb(0, 0, 255)");
    CHECK(resolved(page, "a", PrCssProperty_FontSize, "::first-line") == "20px");
    // A property that does not inherit takes its initial value.
    CHECK(resolved(page, "a", PrCssProperty_Width, "::first-line") == "auto");
    // writing-mode and direction never apply to ::first-line, which takes them from its element.
    CHECK(resolved(page, "a", PrCssProperty_Direction, "::first-line") == "ltr");
    CHECK(resolved(page, "a", PrCssProperty_WritingMode, "::first-line") == "horizontal-tb");
    CHECK(resolved(page, "a", PrCssProperty_Color, "::first-letter") == "rgb(0, 0, 255)");
    CHECK(resolved(page, "a", PrCssProperty_FontSize, "::first-letter") == "20px");
    CHECK(resolved(page, "a", PrCssProperty_FontWeight, "::first-letter") == "700");
    CHECK(resolved(page, "b", PrCssProperty_FontWeight, "::first-letter") == "400");
}

TEST_CASE("a first letter taken from a ::before's content is a box before the rest of that content") {
    Page page("<!doctype html><style>p::before { content: 'xyz' } p::first-letter { font-weight: 700 }</style>"
        "<p id=a>a</p>");
    CHECK(verified(page.presentation));
    prDomElementSetAttribute(prDomNodeGetElementById(prDomDocumentAsNode(page.document), "a"), "style", "font-size: 20px");
    prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(verified(page.presentation));
}

TEST_CASE("a closed details element shows only its first summary, and opening it shows the rest") {
    Page page("<!doctype html><details id=d>text <span id=s>span</span><summary id=a>first</summary>"
        "<summary id=b>second</summary></details>");
    CHECK(verified(page.presentation));
    CHECK(page.node("a") != kPrLayoutNodeNone);
    CHECK(page.node("b") == kPrLayoutNodeNone);
    CHECK(page.node("s") == kPrLayoutNodeNone);
    PrDomElement* details = byId(page, "d");
    prDomElementSetAttribute(details, "open", "");
    update(page);
    CHECK(verified(page.presentation));
    CHECK(page.node("b") != kPrLayoutNodeNone);
    CHECK(page.node("s") != kPrLayoutNodeNone);
    prDomElementRemoveAttribute(details, "open");
    update(page);
    CHECK(verified(page.presentation));
    CHECK(page.node("s") == kPrLayoutNodeNone);
    // A summary moved before the first becomes the one that shows.
    prDomNodeInsertBefore(prDomElementAsNode(details), prDomElementAsNode(byId(page, "b")),
        prDomElementAsNode(byId(page, "a")));
    update(page);
    CHECK(verified(page.presentation));
    CHECK(page.node("a") == kPrLayoutNodeNone);
    CHECK(page.node("b") != kPrLayoutNodeNone);
}

TEST_CASE("::first-line and ::first-letter ignore the properties that do not apply to them") {
    Page page("<style>#a::first-line, #a::first-letter { margin-top: 5px; position: absolute; order: 2; opacity: 0.5 }"
        "</style><p id=a>text</p>");
    CHECK(resolved(page, "a", PrCssProperty_Opacity, "::first-line") == "0.5");
    CHECK(resolved(page, "a", PrCssProperty_MarginTop, "::first-line") == "0px");
    CHECK(resolved(page, "a", PrCssProperty_Position, "::first-line") == "static");
    CHECK(resolved(page, "a", PrCssProperty_MarginTop, "::first-letter") == "5px");
    CHECK(resolved(page, "a", PrCssProperty_Position, "::first-letter") == "static");
    CHECK(resolved(page, "a", PrCssProperty_Order, "::first-letter") == "0");
}

TEST_CASE("::before and ::after boxes take their content, first and last among the element's children") {
    Page page("<!doctype html><style>.g::before { content: 'B' attr(id) } .g::after { content: \"A\" / 'alt' }"
        ".n::before { content: none } .d::after { display: none }"
        "img::before, br::before { content: 'x' } .contents { display: contents }</style>"
        "<p id=p class=g>text</p><p id=n class='g n d'>t</p><img class=g id=i>"
        "<div id=outer><span class='g contents' id=c>in</span></div><div id=plain>y</div>");
    CHECK(childBoxes(page, "p") == "[Bp] text [A]");
    CHECK(childBoxes(page, "n") == "t");
    CHECK(childBoxes(page, "plain") == "y");
    // The boxes of the pseudo-elements of an element of display contents are its parent's children.
    CHECK(childBoxes(page, "outer") == "[Bc] in [A]");
    // A point on a pseudo-element's box hits its originating element.
    PrRect p = page.bounds("p");
    PrDomNode* hit = prCssPresentationHitTest(page.presentation, prLayoutVecFromPx(PrVec2{p.left + 1, p.top + 1}));
    CHECK(hit == prDomElementAsNode(byId(page, "p")));
    // A change of class, of display or of an attribute that content reads changes the boxes.
    prDomElementSetAttribute(byId(page, "plain"), "class", "g");
    update(page);
    CHECK(childBoxes(page, "plain") == "[Bplain] y [A]");
    prDomElementSetAttribute(byId(page, "plain"), "id", "q");
    update(page);
    CHECK(childBoxes(page, "q") == "[Bq] y [A]");
    prDomElementSetAttribute(byId(page, "q"), "class", "g d");
    update(page);
    CHECK(childBoxes(page, "q") == "[Bq] y");
    prDomNodeRemove(prDomElementAsNode(byId(page, "q")));
    update(page);
}

TEST_CASE("a list item's inside marker is the first of its boxes, and shows its list-item counter") {
    Page page("<!doctype html><style>.in { list-style-position: inside } .gone { display: none }</style>"
        "<ol class=in><li id=a>x</li><li id=b value=5>y<p id=p>z</p></li><li id=hidden class=gone></li>"
        "<li id=c>z</li></ol><ol class=in reversed><li id=r1>a</li><li id=r2>b</li><li id=r3>c</li></ol>"
        "<ul><li id=outside>t</li><li id=disc class=in>u</li></ul><ol class=in type=i start=3><li id=roman>v</li></ol>"
        "<ol class=in><li>x</li><li>y</li><ol><li>n</li></ol><li id=afterNested>z</li></ol>");
    CHECK(childBoxes(page, "a") == "[1. ] x");
    CHECK(childBoxes(page, "b") == "[5. ] y [z]");
    // An element with no box increments no counter.
    CHECK(childBoxes(page, "c") == "[6. ] z");
    CHECK(childBoxes(page, "r1") == "[3. ] a");
    CHECK(childBoxes(page, "r3") == "[1. ] c");
    CHECK(childBoxes(page, "disc") == "[\xE2\x80\xA2 ] u");
    CHECK(childBoxes(page, "roman") == "[iii. ] v");
    // A list-item counter that a list resets is the list's alone, so the items after a list nested directly in a list
    // continue the outer list.
    CHECK(childBoxes(page, "afterNested") == "[3. ] z");
    // An outside marker's box is the first of the item's boxes too, and layout places it outside the item's content.
    CHECK(childBoxes(page, "outside") == "[\xE2\x80\xA2 ] t");
    CHECK(resolved(page, "a", PrCssProperty_Content, "::marker") == "normal");
    // A point on an outside marker, left of its item's content, hits the item.
    PrRect item = page.bounds("outside");
    PrDomNode* hit = prCssPresentationHitTest(page.presentation, prLayoutVecFromPx(PrVec2{item.left - 4, item.top + 4}));
    CHECK(hit == prDomElementAsNode(byId(page, "outside")));
    // A marker that moves inside its item takes its place on the item's line, and one that moves out leaves it.
    prDomElementSetAttribute(byId(page, "outside"), "class", "in");
    update(page);
    CHECK(prCssPresentationHitTest(page.presentation, prLayoutVecFromPx(PrVec2{item.left - 4, item.top + 4})) !=
        prDomElementAsNode(byId(page, "outside")));
    prDomElementSetAttribute(byId(page, "disc"), "class", "");
    update(page);
    PrRect disc = page.bounds("disc");
    CHECK(prCssPresentationHitTest(page.presentation, prLayoutVecFromPx(PrVec2{disc.left - 4, disc.top + 4})) ==
        prDomElementAsNode(byId(page, "disc")));
}

TEST_CASE("a ::before or ::after that is a list item increments list-item, and has a marker of its own") {
    Page page("<!doctype html><style>li { list-style-position: inside }.b::before, .a::after { display: list-item; content: 'B' }"
        ".b::before::marker { content: counter(list-item) ':' }</style>"
        "<ol><li id=one class=b>x</li><li id=two class=a>y</li><li id=three>z</li></ol>");
    // The first item is 1, its ::before 2, the second item 3 and its ::after 4.
    CHECK(childBoxes(page, "one") == "[1. ] [[2:]B] x");
    CHECK(childBoxes(page, "two") == "[3. ] y [[4. ]B]");
    CHECK(childBoxes(page, "three") == "[5. ] z");
    // A ::before that stops being a list item loses its marker, and stops counting.
    prDomElementSetAttribute(byId(page, "one"), "class", "");
    update(page);
    CHECK(childBoxes(page, "two") == "[2. ] y [[3. ]B]");
    prDomElementSetAttribute(byId(page, "three"), "class", "b");
    update(page);
    CHECK(childBoxes(page, "three") == "[4. ] [[5:]B] z");
}

TEST_CASE("the counter pass walks only what follows the last pass when the changes all follow it") {
    Page page("<!doctype html><style>li { list-style-position: inside } ol ol { counter-reset: none }</style>"
        "<body><ol id=list><li>a</li><li>b<ol id=inner><li id=deep>c</li></ol></li></ol></body>");
    CHECK(childBoxes(page, "deep") == "[3. ] c");
    auto append = [&](const char* parent, const char* id) {
        PrDomElement* item = nullptr;
        REQUIRE(prDomElementCreate(page.document, "li", nullptr, &item) == PrStatus_Ok);
        prDomElementSetAttribute(item, "id", id);
        prDomNodeAppendChild(prDomElementAsNode(byId(page, parent)), prDomElementAsNode(item));
    };
    // Items appended to the deepest list, and then to the outer one, continue the numbering, and the pass walks the new
    // items and the ends of what holds them.
    append("inner", "d");
    PrCssPresentationStats stats = update(page);
    CHECK(childBoxes(page, "d") == "[4. ]");
    CHECK(stats.counterSteps < 10);
    append("list", "e");
    append("list", "f");
    stats = update(page);
    CHECK(childBoxes(page, "e") == "[5. ]");
    CHECK(childBoxes(page, "f") == "[6. ]");
    CHECK(stats.counterSteps < 12);
    // An item inserted before the others numbers them all again.
    PrDomElement* first = nullptr;
    REQUIRE(prDomElementCreate(page.document, "li", nullptr, &first) == PrStatus_Ok);
    PrDomNode* list = prDomElementAsNode(byId(page, "list"));
    REQUIRE(prDomNodeInsertBefore(list, prDomElementAsNode(first), prDomNodeFirstChild(list)) == PrStatus_Ok);
    stats = update(page);
    CHECK(childBoxes(page, "f") == "[7. ]");
    CHECK(stats.counterSteps > 20);
    // A reversed list counts every item, so an item appended to it numbers the others again.
    prDomElementSetAttribute(byId(page, "list"), "reversed", "");
    update(page);
    CHECK(childBoxes(page, "f") == "[1. ]");
    append("list", "g");
    update(page);
    CHECK(childBoxes(page, "f") == "[2. ]");
    CHECK(childBoxes(page, "g") == "[1. ]");
}

TEST_CASE("open-quote and close-quote insert the marks of the quote depth, which steps in tree order") {
    Page page("<!doctype html><p id=p><q id=a>a <q id=b>b <q id=c>c</q></q></q> <q id=d>d</q></p>"
        "<p style='quotes: \"<\" \">\" \"(\" \")\"'><q id=e>e <q id=f>f <q id=g>g</q></q></q></p>"
        "<p style='quotes: none'><q id=h>h</q></p>");
    CHECK(childBoxes(page, "a") == "[“] a  [[‘]b [[‘]c[’]][’]] [”]");
    CHECK(childBoxes(page, "d") == "[“] d [”]");
    // Past the last pair, the last pair repeats.
    CHECK(childBoxes(page, "g") == "[(] g [)]");
    CHECK(childBoxes(page, "e") == "[<] e  [[(]f [[(]g[)]][)]] [>]");
    // quotes: none inserts no marks, and still steps the depth.
    CHECK(childBoxes(page, "h") == "[] h []");
    CHECK(verified(page.presentation));
}

TEST_CASE("a closing quote at depth 0 inserts nothing, and the no- quotes step the depth without marks") {
    Page page("<!doctype html><style>.c::after { content: close-quote 'x' } .n::before { content: no-open-quote }"
        ".m::after { content: no-close-quote } span::before { content: open-quote }</style>"
        "<div id=a class=c>a</div><div id=b class=n></div><span id=c>c</span><div id=d class=m></div><span id=e>e</span>");
    CHECK(childBoxes(page, "a") == "a [x]");
    // After no-open-quote, the open quote is at depth 1, and after no-close-quote at depth 1 again.
    CHECK(childBoxes(page, "c") == "[‘] c");
    CHECK(childBoxes(page, "e") == "[‘] e");
    CHECK(verified(page.presentation));
}

TEST_CASE("quotes: auto takes the marks of the language of the q's parent, which a change of language reaches") {
    Page page("<!doctype html><html lang=en><p id=p><q id=a>a <q id=b lang=ja>b <q id=c lang=fr>c</q></q></q></p>"
        "<p lang=fr-XX><q id=d>d</q></p><p lang=zz><q id=e>e</q></p></html>");
    // b is in Japanese inside English text, so it takes English marks, and c takes Japanese ones.
    CHECK(childBoxes(page, "b") == "[‘] b  [[『]c[』]] [’]");
    // A region that the registry does not list leaves the language, and an unknown language takes CLDR's root marks.
    CHECK(childBoxes(page, "d") == "[«] d [»]");
    CHECK(childBoxes(page, "e") == "[“] e [”]");
    prDomElementSetAttribute(prDomNodeGetElementById(prDomDocumentAsNode(page.document), "p"), "lang", "de");
    prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(childBoxes(page, "a") == "[„] a  [[‚]b [[『]c[』]][‘]] [“]");
    CHECK(verified(page.presentation));
}

TEST_CASE("quotes: match-parent takes its parent's quotes, or the marks of its parent's language for auto") {
    Page page("<!doctype html><html lang=en><div lang=fr style='quotes: match-parent'><p lang=de><q id=a>a</q></p></div>"
        "<div style='quotes: \"[\" \"]\"'><q id=b style='quotes: match-parent'>b</q></div></html>");
    // The div declares match-parent, so it and what inherits from it quote in its parent's language.
    CHECK(childBoxes(page, "a") == "[“] a [”]");
    CHECK(childBoxes(page, "b") == "[[] b []]");
    CHECK(verified(page.presentation));
}

TEST_CASE("an open quote added before others, or a change of quotes, gives the later quotes their new marks") {
    Page page("<!doctype html><style>.o::before { content: open-quote }</style>"
        "<p id=p><span id=s></span><q id=a>a</q></p>");
    auto update = [&]() { prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{800, 600})); };
    auto element = [&](const char* id) { return prDomNodeGetElementById(prDomDocumentAsNode(page.document), id); };
    CHECK(childBoxes(page, "a") == "[“] a [”]");
    // An open quote that nothing closes leaves the depth at 1 for the q after it.
    prDomElementSetAttribute(element("s"), "class", "o");
    update();
    CHECK(childBoxes(page, "a") == "[‘] a [’]");
    CHECK(verified(page.presentation));
    prDomElementSetAttribute(element("p"), "style", "quotes: '<' '>' '(' ')'");
    update();
    CHECK(childBoxes(page, "a") == "[(] a [)]");
    CHECK(verified(page.presentation));
    prDomElementRemoveAttribute(element("s"), "class");
    update();
    CHECK(childBoxes(page, "a") == "[<] a [>]");
    CHECK(verified(page.presentation));
}

TEST_CASE("a gradient marker image is a replaced box of 0.4em square that paints the gradient, followed by a space") {
    Page page("<!doctype html><ul style='font-size: 20px; list-style: inside linear-gradient(red, blue)'>"
        "<li id=a>a</li></ul><ul style='list-style: outside radial-gradient(red, blue)'><li id=b>b</li></ul>");
    CHECK(childBoxes(page, "a") == "[[] ] a");
    CHECK(childBoxes(page, "b") == "[[] ] b");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    PrLayoutNode image = prLayoutNodeFirstChild(tree, prLayoutNodeFirstChild(tree, page.node("a")));
    REQUIRE(prLayoutNodeKind(tree, image) == PrLayoutNodeKind_Replaced);
    PrLayoutNaturalSize natural = prLayoutNodeNaturalSize(tree, image);
    CHECK(prLayoutUnitToPx(natural.width) == doctest::Approx(8.0f).epsilon(0.01));
    CHECK(prLayoutUnitToPx(natural.height) == doctest::Approx(8.0f).epsilon(0.01));
    PrLayoutStyle record = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, image));
    PrLayoutDecorationStyle decoration = prLayoutDecorationStyleRecord(tree, record.groups[PrLayoutGroup_Decoration]);
    REQUIRE(prLayoutBackgroundLayerCount(tree, decoration.backgroundLayers) == 1);
    CHECK(prLayoutBackgroundLayer(tree, decoration.backgroundLayers, 0).kind == PrLayoutImageKind_Gradient);
}

TEST_CASE("a filter() marker image and a filter() in a content list are replaced boxes that paint the filtered image") {
    Page page("<!doctype html><ul style='list-style: inside filter(linear-gradient(red, blue), invert(1))'>"
        "<li id=a>a</li></ul><p id=b>b</p><style>#b::before { content: 'x' filter(linear-gradient(red, blue), sepia(1)) }</style>");
    CHECK(childBoxes(page, "a") == "[[] ] a");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    auto layerOf = [&](PrLayoutNode image) {
        PrLayoutStyle record = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, image));
        PrLayoutDecorationStyle decoration =
            prLayoutDecorationStyleRecord(tree, record.groups[PrLayoutGroup_Decoration]);
        REQUIRE(prLayoutBackgroundLayerCount(tree, decoration.backgroundLayers) == 1);
        return prLayoutBackgroundLayer(tree, decoration.backgroundLayers, 0);
    };
    PrLayoutNode marker = prLayoutNodeFirstChild(tree, prLayoutNodeFirstChild(tree, page.node("a")));
    REQUIRE(prLayoutNodeKind(tree, marker) == PrLayoutNodeKind_Replaced);
    PrLayoutBackgroundLayer a = layerOf(marker);
    CHECK(a.kind == PrLayoutImageKind_Gradient);
    REQUIRE(a.filterCount == 1);
    CHECK(a.filters[0].kind == PrLayoutFilterKind_Invert);
    PrLayoutNode before = prLayoutNodeFirstChild(tree, page.node("b"));
    PrLayoutNode image = prLayoutNodeNextSibling(tree, prLayoutNodeFirstChild(tree, before));
    REQUIRE(prLayoutNodeKind(tree, image) == PrLayoutNodeKind_Replaced);
    CHECK(layerOf(image).filters[0].kind == PrLayoutFilterKind_Sepia);
    CHECK(verified(page.presentation));
}

TEST_CASE("a document's @counter-style rules define counter styles, resolved by extends, in place of predefined ones") {
    Page page("<!doctype html><style>li { list-style-position: inside }"
        "@counter-style stars { system: cyclic; symbols: '*' '+'; suffix: ' ' }"
        "@counter-style corners { system: fixed; symbols: \u25f0 \u25f3; suffix: ' ' }"
        "@counter-style paren { system: extends decimal; prefix: '('; suffix: ') '; pad: 3 '0' }"
        "@counter-style lower-roman { system: cyclic; symbols: X; suffix: '' }"
        "@counter-style decimal { system: cyclic; symbols: D }@counter-style few { system: alphabetic; symbols: a }"
        "@counter-style loop-a { system: extends loop-b } @counter-style loop-b { system: extends loop-a }"
        "@counter-style small { system: fixed 1; symbols: one two; fallback: stars }"
        "@counter-style neg { system: extends decimal; negative: '(' ')'; suffix: '' }</style>"
        "<ol style='list-style-type: stars'><li id=s1>a</li><li id=s2>b</li><li id=s3>c</li></ol>"
        "<ol style='list-style-type: corners'><li>a</li><li id=c2>b</li></ol>"
        "<ol style='list-style-type: paren'><li id=p>a</li></ol>"
        "<ol style='list-style-type: LOWER-ROMAN'><li id=r>a</li></ol>"
        "<ol style='list-style-type: decimal'><li id=d>a</li></ol><ol style='list-style-type: few'><li id=f>a</li></ol>"
        "<ol style='list-style-type: loop-a'><li id=l>a</li></ol>"
        "<ol style='list-style-type: small'><li>a</li><li>b</li><li id=fb>c</li></ol>"
        "<ol style='list-style-type: neg' start=-2><li id=n>a</li></ol><div id=late></div>");
    CHECK(childBoxes(page, "s1") == "[* ] a");
    CHECK(childBoxes(page, "s3") == "[* ] c");
    // A symbol may be an ident of any code point above ASCII.
    CHECK(childBoxes(page, "c2") == "[\u25f3 ] b");
    CHECK(childBoxes(page, "p") == "[(001) ] a");
    // A rule takes the place of a predefined style, whose name matches ASCII case-insensitively.
    CHECK(childBoxes(page, "r") == "[X] a");
    // No rule may define decimal, a rule with too few symbols for its system defines no style, and a cycle of extends
    // extends decimal.
    CHECK(childBoxes(page, "d") == "[1. ] a");
    CHECK(childBoxes(page, "f") == "[1. ] a");
    CHECK(childBoxes(page, "l") == "[1. ] a");
    // A value outside a fixed style's symbols uses its fallback, a document's style, inside the list's own suffix.
    CHECK(childBoxes(page, "fb") == "[*. ] c");
    CHECK(childBoxes(page, "n") == "[(2)] a");
    // A rule added later numbers the markers again.
    PrDomElement* style = nullptr;
    REQUIRE(prDomElementCreate(page.document, "style", nullptr, &style) == PrStatus_Ok);
    prDomNodeSetTextContent(prDomElementAsNode(style), PR_SV("@counter-style stars { system: cyclic; symbols: '#' }"));
    prDomNodeAppendChild(prDomElementAsNode(byId(page, "late")), prDomElementAsNode(style));
    update(page);
    CHECK(childBoxes(page, "s1") == "[#. ] a");
    CHECK(childBoxes(page, "fb") == "[#. ] c");
    // A rule that a script changes numbers the markers again, whether its change copied it or kept its address.
    PrCssRuleList* rules = prCssStyleSheetCssRules(prCssElementSheet(style));
    PrCssCounterStyleRule* stars = prCssCounterStyleRuleQuery(prCssRuleListRuleAt(rules, 0));
    prCssCounterStyleRuleSetSymbols(stars, "'%'");
    update(page);
    CHECK(childBoxes(page, "s1") == "[%. ] a");
    CHECK(childBoxes(page, "fb") == "[%. ] c");
    prCssCounterStyleRuleSetSymbols(stars, "'&'");
    update(page);
    CHECK(childBoxes(page, "s1") == "[&. ] a");
    CHECK(childBoxes(page, "fb") == "[&. ] c");
}

TEST_CASE("a counter style's name finds the @counter-style rules of its declaration's tree, then of its host's tree") {
    Page page("<!doctype html><style>li { list-style-position: inside }"
        "@counter-style mark { system: cyclic; symbols: A; suffix: ' ' }"
        "@counter-style outer { system: cyclic; symbols: O; suffix: ' ' }"
        "@counter-style base { system: fixed; symbols: B; suffix: ' '; fallback: mark }</style>"
        "<ol style='list-style-type: mark'><li id=doc>a</li></ol><div id=h></div>");
    PrDomShadowRoot* shadow = attachShadow(page, "h", "<style>li { list-style-position: inside }"
        "@counter-style mark { system: cyclic; symbols: S; suffix: ' ' }"
        "@counter-style wrap { system: extends outer; prefix: '<' }"
        "@counter-style lower-roman { system: cyclic; symbols: R; suffix: ' ' } @counter-style ext { system: extends base }"
        "#m { list-style-type: mark } #o { list-style-type: outer } #w { list-style-type: wrap }"
        "#r { list-style-type: lower-roman } #c::before { content: counter(x, mark) }</style>"
        "<ol id=m><li id=m1>a</li></ol><ol id=o><li id=o1>b</li></ol><ol id=w><li id=w1>c</li></ol>"
        "<ol id=r><li id=r1>d</li></ol><ol><li id=s style='list-style-type: mark'>e</li></ol><p id=c>f</p>"
        "<ol style='list-style-type: ext'><li>g</li><li id=e2>h</li></ol>");
    update(page);
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    auto boxes = [&](const char* selector) {
        PrDomNode* node = prDomElementAsNode(inShadow(shadow, selector));
        return boxesUnder(tree, prCssPresentationLayoutNode(page.presentation, node), " ");
    };
    CHECK(childBoxes(page, "doc") == "[A ] a");
    // The shadow tree's style of a name takes the place of the document's, and of a predefined one, in its tree.
    CHECK(boxes("#m1") == "[S ] a");
    CHECK(boxes("#r1") == "[R ] d");
    // A name that the tree does not define finds the host's tree's style, as does the extends of its own style.
    CHECK(boxes("#o1") == "[O ] b");
    CHECK(boxes("#w1") == "[<O ] c");
    // An element's own declarations are in its tree, and so is the counter style of a counter().
    CHECK(boxes("#s") == "[S ] e");
    CHECK(boxes("#c") == "[S] f");
    // A fallback that a style takes from the one that it extends is found where that one's rule names it.
    CHECK(boxes("#e2") == "[A ] h");
    // The tree that a value's names reference is no part of its serialization.
    CHECK(resolvedOf(inShadow(shadow, "#m"), PrCssProperty_ListStyleType) == "mark");
    CHECK(resolvedOf(inShadow(shadow, "#m1"), PrCssProperty_ListStyleType) == "mark");
    CHECK(resolvedOf(inShadow(shadow, "#m1"), PrCssProperty_ListStyle) == "inside mark");
}

TEST_CASE("trees whose sheets share their text each find the names that their declarations reference") {
    Page page("<!doctype html><style>@counter-style mark { system: cyclic; symbols: D; suffix: ' ' }</style>"
        "<div id=x></div><div id=y></div>");
    PrDomShadowRoot* x = attachShadow(page, "x", "<style>li { list-style-position: inside; list-style-type: mark }</style>"
        "<style>@counter-style mark { system: cyclic; symbols: S; suffix: ' ' }</style><ol><li id=i>a</li></ol>");
    PrDomShadowRoot* y = attachShadow(page, "y", "<style>li { list-style-position: inside; list-style-type: mark }</style>"
        "<ol><li id=i>a</li></ol>");
    update(page);
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    auto boxes = [&](PrDomShadowRoot* shadow) {
        PrDomNode* node = prDomElementAsNode(inShadow(shadow, "#i"));
        return boxesUnder(tree, prCssPresentationLayoutNode(page.presentation, node), " ");
    };
    CHECK(boxes(x) == "[S ] a");
    CHECK(boxes(y) == "[D ] a");
}

TEST_CASE("an animation's name finds the @keyframes of its declaration's tree, then of its host's tree") {
    Page page("<!doctype html><style>@keyframes outer { from, to { opacity: 0.1 } }"
        "@keyframes inner { from, to { opacity: 0.9 } }"
        "#doc { animation: inner 10s paused } #light { animation: only 10s paused }</style>"
        "<div id=doc></div><div id=light></div><div id=h></div>");
    PrDomShadowRoot* shadow = attachShadow(page, "h", "<style>@keyframes inner { from, to { opacity: 0.2 } }"
        "@keyframes only { from, to { opacity: 0.3 } } #a { animation: inner 10s paused }"
        "#b { animation: outer 10s paused } :host { animation: only 10s paused }</style><div id=a></div><div id=b></div>");
    update(page);
    CHECK(resolved(page, "doc", PrCssProperty_Opacity) == "0.9");
    CHECK(resolvedOf(inShadow(shadow, "#a"), PrCssProperty_Opacity) == "0.2");
    CHECK(resolvedOf(inShadow(shadow, "#a"), PrCssProperty_AnimationName) == "inner");
    // A name that the tree does not define finds the host's tree's keyframes.
    CHECK(resolvedOf(inShadow(shadow, "#b"), PrCssProperty_Opacity) == "0.1");
    // A shadow tree's keyframes animate what its rules style, its host included, and nothing outside it.
    CHECK(resolved(page, "h", PrCssProperty_Opacity) == "0.3");
    CHECK(resolved(page, "light", PrCssProperty_Opacity) == "1");
}

TEST_CASE("a @counter-style descriptor's calculation resolves its lengths against the initial font") {
    Page page("<!doctype html><style>li { list-style-position: inside }"
        "@counter-style a { system: extends upper-roman; pad: calc(3 + sign(100em - 1px)) '*' }"
        "@counter-style b { system: fixed calc(1 + sign(100em - 1px)); symbols: g h }"
        "@counter-style c { system: additive; additive-symbols: calc(2 + sign(100em - 1px)) c, 2 b, 1 a }"
        "</style><ol style='list-style-type: a'><li id=a></li></ol>"
        "<ol style='list-style-type: b'><li id=b1></li><li id=b2></li></ol>"
        "<ol style='list-style-type: c' start=3><li id=c></li></ol>");
    CHECK(childBoxes(page, "a") == "[***I. ]");
    CHECK(childBoxes(page, "b1") == "[1. ]");
    CHECK(childBoxes(page, "b2") == "[g. ]");
    CHECK(childBoxes(page, "c") == "[c. ]");
}

TEST_CASE("a @counter-style descriptor's calculation computes as an <integer>: rounded, clamped and NaN censored") {
    // A tie rounds toward positive infinity, a weight below its range's 0 is clamped to it, and NaN is 0. A calculation
    // relative to the viewport, which a rule has none of, leaves its descriptor out.
    Page page("<!doctype html><style>li { list-style-position: inside }"
        "@counter-style a { system: additive; additive-symbols: 1 I, calc(-1) X; range: infinite infinite }"
        "@counter-style b { system: extends upper-roman; range: calc(-2.5) 5 }"
        "@counter-style c { system: extends decimal; pad: calc(NaN) '*' }"
        "@counter-style d { system: extends decimal; pad: calc(3 + sign(1vw)) '*' }"
        "@counter-style e { system: extends upper-roman; pad: calc(infinity) '*' }"
        "</style><ol style='list-style-type: a' start=-1><li id=a1></li><li id=a2></li></ol>"
        "<ol style='list-style-type: b' start=-3><li id=b1></li><li id=b2></li></ol>"
        "<ol style='list-style-type: c'><li id=c></li></ol><ol style='list-style-type: d'><li id=d></li></ol>"
        "<ol style='list-style-type: e'><li id=e></li></ol>");
    CHECK(childBoxes(page, "a1") == "[-I. ]");
    CHECK(childBoxes(page, "a2") == "[X. ]");
    CHECK(childBoxes(page, "b1") == "[-3. ]");
    CHECK(childBoxes(page, "b2") == "[-II. ]");
    CHECK(childBoxes(page, "c") == "[1. ]");
    CHECK(childBoxes(page, "d") == "[1. ]");
    // A pad past the longest representation leaves the counter to its fallback.
    CHECK(childBoxes(page, "e") == "[1. ]");
}

TEST_CASE("a reversed list starts from the items whose increments reach its counter, outside style containment") {
    // The items in a subtree with style containment increment a counter of their own
    // (css-contain-2/#containment-style).
    Page page("<!doctype html><style>li { list-style-position: inside }</style>"
        "<ol reversed><li id=a>A</li><li>B</li><div style='contain: style'><li id=x>X</li><li id=y>Y</li></div>"
        "<li id=c>C</li><li id=d>D</li></ol>");
    CHECK(childBoxes(page, "a") == "[4. ] A");
    CHECK(childBoxes(page, "x") == "[1. ] X");
    CHECK(childBoxes(page, "y") == "[2. ] Y");
    CHECK(childBoxes(page, "c") == "[2. ] C");
    CHECK(childBoxes(page, "d") == "[1. ] D");
}

TEST_CASE("the counter pass numbers the items again as items come and go and as their counters change") {
    Page page("<!doctype html><style>li { list-style-position: inside }</style>"
        "<ol id=list><li id=a>a</li><li id=b>b</li></ol>");
    CHECK(childBoxes(page, "b") == "[2. ] b");
    PrDomElement* item = nullptr;
    REQUIRE(prDomElementCreate(page.document, "li", nullptr, &item) == PrStatus_Ok);
    prDomElementSetAttribute(item, "id", "first");
    PrDomNode* list = prDomElementAsNode(byId(page, "list"));
    REQUIRE(prDomNodeInsertBefore(list, prDomElementAsNode(item), prDomElementAsNode(byId(page, "a"))) == PrStatus_Ok);
    update(page);
    CHECK(childBoxes(page, "first") == "[1. ]");
    CHECK(childBoxes(page, "b") == "[3. ] b");
    prDomElementSetAttribute(byId(page, "a"), "value", "10");
    update(page);
    CHECK(childBoxes(page, "b") == "[11. ] b");
    prDomElementSetAttribute(byId(page, "a"), "style", "display: none");
    update(page);
    CHECK(childBoxes(page, "b") == "[2. ] b");
    prDomNodeRemove(prDomElementAsNode(byId(page, "first")));
    update(page);
    CHECK(childBoxes(page, "b") == "[1. ] b");
    prDomElementSetAttribute(byId(page, "list"), "style", "list-style-type: upper-alpha");
    update(page);
    CHECK(childBoxes(page, "b") == "[A. ] b");
}

TEST_CASE("counter() and counters() in content read the counters in the pseudo-element's scope") {
    Page page("<!doctype html><style>section { counter-reset: s } h2 { counter-increment: s }"
        "h2::before { content: counters(s, '.') ': ' counter(s, lower-roman) }"
        "p::after { content: '[' counter(none-yet) ']' }li::marker { content: 'Item ' counter(list-item) ' of ' }"
        "</style><section><h2 id=one>A</h2><div><section><h2 id=inner>B</h2><h2 id=inner2>C</h2></section></div>"
        "<h2 id=two>D</h2><section><h2 id=sibling>E</h2></section><h2 id=after>F</h2></section><p id=p>x</p>"
        "<ol><li id=item style='list-style-position: inside'>y</li></ol>");
    CHECK(childBoxes(page, "one") == "[1: i] A");
    CHECK(childBoxes(page, "inner") == "[1.1: i] B");
    CHECK(childBoxes(page, "inner2") == "[1.2: ii] C");
    CHECK(childBoxes(page, "two") == "[2: ii] D");
    // The scope of a counter includes the following siblings of the element that instantiates it.
    CHECK(childBoxes(page, "sibling") == "[2.1: i] E");
    CHECK(childBoxes(page, "after") == "[2.2: ii] F");
    // A counter that no node instantiated is instantiated where it is read.
    CHECK(childBoxes(page, "p") == "x [[0]]");
    CHECK(childBoxes(page, "item") == "[Item 1 of ] y");
}

TEST_CASE("attr() substitutes an attribute as a string, a number, a dimension or a syntax, or its fallback") {
    Page page("<!doctype html><style>#a { width: attr(data-w px); height: attr(data-missing px, 7px); content: attr(data-s) }"
        "#a::before { content: attr(data-s) ' ' attr(data-missing) }"
        "#b { width: attr(data-w type(<length>), 3px); background-image: url(attr(data-s)) }"
        "#b::after { content: attr(DATA-S raw-string) }"
        "</style><div id=a data-w=12 data-s='x\"y'></div><div id=b data-w=5em data-s=z></div>");
    CHECK(resolved(page, "a", PrCssProperty_Width) == "12px");
    CHECK(resolved(page, "a", PrCssProperty_Height) == "7px");
    CHECK(resolved(page, "a", PrCssProperty_Content) == "\"x\\\"y\"");
    CHECK(resolved(page, "a", PrCssProperty_Content, "::before") == "\"x\\\"y\" \" \" \"\"");
    CHECK(resolved(page, "b", PrCssProperty_Width) == "80px");
    CHECK(resolved(page, "b", PrCssProperty_Content, "::after") == "\"z\"");
    // A change to the attribute restyles the element.
    prDomElementSetAttribute(byId(page, "a"), "data-w", "20");
    CHECK(update(page).elementsStyled == 1);
    CHECK(resolved(page, "a", PrCssProperty_Width) == "20px");
}

TEST_CASE("attr() of a type substitutes the functions in its attribute's value, guarding the attribute") {
    Page page("<!doctype html><style>div { --c: attr(data-c type(*)) }#a { width: attr(data-a type(<length>), 3px) }"
        "#b { width: attr(data-a type(<length>), 3px) }"
        "#c { width: attr(data-a type(<length>), 3px); --p: attr(data-a type(*), 1px); height: var(--p) }"
        "#d { --x: attr(data-a type(*), 2px); height: var(--x) }#e { width: attr(data-a type(<length>)) }</style>"
        // The value of data-a substitutes an attr() of data-b, which is in em.
        "<div id=a data-a='attr(data-b em)' data-b=2></div>"
        // An attribute that reads itself is a cycle, which takes the fallback of the outermost attr().
        "<div id=b data-a='attr(data-b type(<length>), 5px)' data-b='attr(data-a type(<length>), 6px)'></div>"
        // So does one that reads itself through a bare attr(), which substitutes nothing.
        "<div id=c data-a='attr(data-b type(*), 5px)' data-b='attr(data-a)'></div>"
        // One that reads the custom property that reads it is a cycle of that property, which makes it invalid.
        "<div id=d data-a='var(--x)'></div>"
        // A custom property that reads another attribute in turn is substituted on its own.
        "<div id=e data-a='var(--c)' data-c='attr(data-d px)' data-d=4></div>");
    CHECK(resolved(page, "a", PrCssProperty_Width) == "32px");
    CHECK(resolved(page, "b", PrCssProperty_Width) == "3px");
    CHECK(resolved(page, "c", PrCssProperty_Width) == "3px");
    CHECK(resolved(page, "c", PrCssProperty_Height) == "1px");
    CHECK(resolved(page, "d", PrCssProperty_Height) == "0px");
    CHECK(resolved(page, "e", PrCssProperty_Width) == "4px");
    // A change to an attribute that a substituted value reads restyles the element.
    prDomElementSetAttribute(byId(page, "a"), "data-b", "3");
    CHECK(update(page).elementsStyled == 1);
    CHECK(resolved(page, "a", PrCssProperty_Width) == "48px");
    prDomElementSetAttribute(byId(page, "e"), "data-d", "9");
    update(page);
    CHECK(resolved(page, "e", PrCssProperty_Width) == "9px");
}

TEST_CASE("an attr() whose type a function gives restyles on a change to an attribute that it substitutes") {
    Page page("<!doctype html><style>#a { --t: type(<length>); width: attr(data-a var(--t)) }</style>"
        "<div id=a data-a='attr(data-b px)' data-b=2></div>");
    CHECK(resolved(page, "a", PrCssProperty_Width) == "2px");
    prDomElementSetAttribute(byId(page, "a"), "data-b", "7");
    CHECK(update(page).elementsStyled == 1);
    CHECK(resolved(page, "a", PrCssProperty_Width) == "7px");
}

TEST_CASE("a list's type, start, reversed and value attributes map to its list style and counters") {
    Page page("<!doctype html><ol id=a type=a start=10><li id=v value=' 7x' type=I></li></ol>"
        "<ol id=r reversed start=20></ol><ol id=n reversed></ol><ol id=o type=CIRCLE></ol>"
        "<ul id=u type=SQUARE><li id=nested></li><ul><li id=deep><ul id=third></ul></li></ul></ul>");
    CHECK(resolved(page, "a", PrCssProperty_ListStyleType) == "lower-alpha");
    CHECK(resolved(page, "a", PrCssProperty_CounterReset) == "list-item 9");
    CHECK(resolved(page, "v", PrCssProperty_ListStyleType) == "upper-roman");
    CHECK(resolved(page, "v", PrCssProperty_CounterSet) == "list-item 7");
    CHECK(resolved(page, "r", PrCssProperty_CounterReset) == "reversed(list-item) 21");
    CHECK(resolved(page, "n", PrCssProperty_CounterReset) == "reversed(list-item)");
    // An ol's type is compared exactly, and a ul's ASCII case-insensitively.
    CHECK(resolved(page, "o", PrCssProperty_ListStyleType) == "decimal");
    CHECK(resolved(page, "u", PrCssProperty_ListStyleType) == "square");
    CHECK(resolved(page, "nested", PrCssProperty_ListStyleType) == "square");
    CHECK(resolved(page, "deep", PrCssProperty_ListStyleType) == "circle");
    CHECK(resolved(page, "third", PrCssProperty_ListStyleType) == "square");
    CHECK(resolved(page, "v", PrCssProperty_ListStylePosition) == "outside");
    prDomElementSetAttribute(byId(page, "v"), "value", "3");
    update(page);
    CHECK(resolved(page, "v", PrCssProperty_CounterSet) == "list-item 3");
}

TEST_CASE("in quirks mode, a list item's marker is inside unless a list holds the item") {
    Page page("<li id=loose></li><ul><li id=held></li></ul>");
    CHECK(resolved(page, "loose", PrCssProperty_ListStylePosition) == "inside");
    CHECK(resolved(page, "held", PrCssProperty_ListStylePosition) == "outside");
}

TEST_CASE("the user agent's rules for quirks mode apply in quirks mode alone") {
    const char* body = "<b><form id=f></form><table id=t></table><textarea id=a></textarea>"
        "<input id=i><input id=m type=image></b>";
    Page quirks(body);
    CHECK(resolved(quirks, "f", PrCssProperty_MarginBottom) == "16px");
    CHECK(resolved(quirks, "t", PrCssProperty_FontWeight) == "400");
    CHECK(resolved(quirks, "a", PrCssProperty_BoxSizing) == "border-box");
    CHECK(resolved(quirks, "i", PrCssProperty_BoxSizing) == "border-box");
    CHECK(resolved(quirks, "m", PrCssProperty_BoxSizing) == "content-box");
    Page standard(format("<!doctype html>{}", body));
    CHECK(resolved(standard, "f", PrCssProperty_MarginBottom) == "0px");
    CHECK(resolved(standard, "t", PrCssProperty_FontWeight) == "700");
    CHECK(resolved(standard, "a", PrCssProperty_BoxSizing) == "content-box");
}

TEST_CASE("the rules of presentational hints precede every author rule, whatever their specificity") {
    Page page("<!doctype html><style>p { text-align: right }</style>"
        "<p id=a align=center></p><h1 id=b align=center></h1><td><br id=c clear=all></td>");
    CHECK(resolved(page, "a", PrCssProperty_TextAlign) == "right");
    CHECK(resolved(page, "b", PrCssProperty_TextAlign) == "center");
    CHECK(resolved(page, "c", PrCssProperty_Clear) == "both");
    prDomElementSetAttribute(byId(page, "b"), "align", "left");
    update(page);
    CHECK(resolved(page, "b", PrCssProperty_TextAlign) == "left");
}

TEST_CASE("a table's border attribute styles its cells unless it is equivalent to zero") {
    Page page("<!doctype html><table id=t border><tr><td id=c></table>"
        "<table id=z border=0><tr><td id=d></table><table id=e border=x><tr><td id=f></table>");
    CHECK(resolved(page, "t", PrCssProperty_BorderTopStyle) == "outset");
    CHECK(resolved(page, "t", PrCssProperty_BorderTopWidth) == "1px");
    CHECK(resolved(page, "c", PrCssProperty_BorderTopStyle) == "inset");
    CHECK(resolved(page, "z", PrCssProperty_BorderTopStyle) == "none");
    CHECK(resolved(page, "d", PrCssProperty_BorderTopStyle) == "none");
    CHECK(resolved(page, "e", PrCssProperty_BorderTopWidth) == "1px");
    CHECK(resolved(page, "f", PrCssProperty_BorderTopStyle) == "inset");
    prDomElementSetAttribute(byId(page, "t"), "border", "0");
    update(page);
    CHECK(resolved(page, "c", PrCssProperty_BorderTopStyle) == "none");
}

TEST_CASE("will-change makes the containing block and the stacking context that the properties it names would") {
    Page page("<!doctype html><style>body { margin: 0 }</style>"
        "<div id=t style='will-change: transform; margin-left: 50px; height: 10px'>"
        "<div id=f style='position: fixed; left: 0; width: 5px; height: 5px'></div></div>"
        "<div id=o style='will-change: opacity'></div><div id=n style='will-change: scroll-position'></div>");
    CHECK(page.bounds("f").left == 50.0f);
    CHECK(page.box("t").transformed);
    CHECK(page.effects("o").layer);
    CHECK(!page.box("n").transformed);
    CHECK(!page.effects("n").layer);
}

TEST_CASE("will-change makes a stacking context and a containing block for each property that would, with no layer") {
    Page page("<!doctype html><style>body { margin: 0 } div { height: 10px }"
        ".c { position: absolute; left: 0; top: 0; width: 5px; height: 5px }</style>"
        "<div id=p style='will-change: position; margin-left: 50px'>"
        "<div id=pa class=c></div><div id=pf class=c style='position: fixed'></div></div>"
        "<div id=c style='will-change: contain; margin-left: 60px'>"
        "<div id=ca class=c></div><div id=cf class=c style='position: fixed'></div></div>"
        "<div id=i style='will-change: isolation'></div><div id=z style='will-change: z-index'></div>"
        "<div id=zs style='will-change: z-index; z-index: 3'></div>"
        "<div id=o style='will-change: offset-path'></div><div id=v style='will-change: view-transition-name'></div>");
    // position makes a stacking context, and holds the absolutely positioned boxes in it but not the fixed ones.
    CHECK(page.box("p").stacks);
    CHECK(page.box("p").holds == PrLayoutHeldBoxes_Absolute);
    CHECK(page.bounds("pa").left == 50.0f);
    CHECK(page.bounds("pf").left == 0.0f);
    // contain makes one, and holds every box out of flow in it, as layout and paint containment do. Layout decides
    // where they apply, so the box paints whole without a record that says it stacks.
    CHECK(!page.box("c").stacks);
    CHECK(page.box("c").holds == PrLayoutHeldBoxes_All);
    CHECK(prLayoutNodeStackingAncestor(prCssPresentationTree(page.presentation), page.node("c")) == page.node("c"));
    CHECK(page.bounds("ca").left == 60.0f);
    CHECK(page.bounds("cf").left == 60.0f);
    CHECK(page.box("i").stacks);
    CHECK(page.box("i").holds == PrLayoutHeldBoxes_None);
    // z-index makes a box at auto a box at level 0, and leaves a box's own level.
    CHECK(page.box("z").zIndexed);
    CHECK(page.effects("z").zIndex == 0);
    CHECK(!page.box("z").stacks);
    CHECK(page.effects("zs").zIndex == 3);
    // offset-path acts as a transform, and view-transition-name makes a backdrop root.
    CHECK(page.box("o").transformed);
    CHECK(page.compositing("v").backdropRoot);
    // None of them gives the box a layer of its own.
    const char* const unlayered[] = {"p", "c", "i", "z"};
    for (const char* id : unlayered)
        CHECK(!page.effects(id).layer);
}

TEST_CASE("will-change names a property in any case, and a shorthand names its longhands") {
    Page page("<!doctype html><div id=u style='will-change: TRANSFORM'></div>"
        "<div id=o style='will-change: offset'></div><div id=m style='will-change: mask'></div>"
        "<div id=s style='will-change: transform-style'></div><div id=x style='will-change: unknown-prop'></div>");
    CHECK(page.box("u").transformed);
    CHECK(page.box("o").transformed);
    CHECK(page.compositing("m").backdropRoot);
    // preserve-3d makes a containing block for all descendants and a stacking context.
    CHECK(page.box("s").transformed);
    CHECK(page.box("s").stacks);
    CHECK(!page.box("x").transformed);
    CHECK(!page.box("x").stacks);
}

TEST_CASE("a view transition name makes a stacking context and a backdrop root") {
    Page page("<!doctype html><div id=n style='view-transition-name: card'></div><div id=a></div>"
        "<div id=x style='view-transition-name: none'></div>");
    CHECK(page.compositing("n").backdropRoot);
    CHECK(!page.compositing("a").backdropRoot);
    CHECK(!page.compositing("x").backdropRoot);
}

TEST_CASE("presentational hints map the legacy attributes of each element") {
    Page page("<!doctype html><font id=f size=+2 face=Arimo color=red>x</font><div id=d align=middle></div>"
        "<hr id=h noshade size=4 align=left><img id=i border=2 hspace=3 width=40 height=20>"
        "<canvas id=c width=4 height=2></canvas><textarea id=t wrap=off></textarea><pre id=p wrap></pre>"
        "<caption id=cap align=bottom></caption>");
    CHECK(resolved(page, "f", PrCssProperty_FontSize) == "24px");
    CHECK(resolved(page, "f", PrCssProperty_FontFamily) == "Arimo");
    CHECK(resolved(page, "f", PrCssProperty_Color) == "rgb(255, 0, 0)");
    CHECK(resolved(page, "d", PrCssProperty_TextAlign) == "center");
    CHECK(resolved(page, "h", PrCssProperty_BorderTopStyle) == "solid");
    CHECK(resolved(page, "h", PrCssProperty_BorderTopWidth) == "2px");
    CHECK(resolved(page, "h", PrCssProperty_MarginLeft) == "0px");
    CHECK(resolved(page, "i", PrCssProperty_BorderLeftWidth) == "2px");
    CHECK(resolved(page, "i", PrCssProperty_BorderLeftStyle) == "solid");
    CHECK(resolved(page, "i", PrCssProperty_MarginLeft) == "3px");
    CHECK(resolved(page, "i", PrCssProperty_AspectRatio) == "auto 40 / 20");
    CHECK(resolved(page, "c", PrCssProperty_AspectRatio) == "auto 4 / 2");
    CHECK(resolved(page, "t", PrCssProperty_WhiteSpaceCollapse) == "preserve");
    CHECK(resolved(page, "p", PrCssProperty_TextWrapMode) == "wrap");
}

TEST_CASE("a table's attributes style its cells, which share their style") {
    Page page("<!doctype html><table id=t rules=cols cellpadding=5><tr><td id=a>1<td id=b>2</table>");
    CHECK(resolved(page, "a", PrCssProperty_PaddingTop) == "5px");
    CHECK(resolved(page, "a", PrCssProperty_BorderLeftStyle) == "solid");
    CHECK(resolved(page, "a", PrCssProperty_BorderTopStyle) == "none");
    CHECK(resolved(page, "t", PrCssProperty_BorderTopStyle) == "hidden");
    prDomElementSetAttribute(byId(page, "t"), "cellpadding", "7");
    update(page);
    CHECK(resolved(page, "b", PrCssProperty_PaddingLeft) == "7px");
    prDomElementSetAttribute(byId(page, "t"), "rules", "all");
    update(page);
    CHECK(resolved(page, "b", PrCssProperty_BorderTopStyle) == "solid");
}

TEST_CASE("a body's link colors style the document's links") {
    Page page("<!doctype html><body link=green><a id=a href=#x>x</a><a id=n>y</a>");
    CHECK(resolved(page, "a", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolved(page, "n", PrCssProperty_Color) != "rgb(0, 128, 0)");
    prDomElementSetAttribute(prDomDocumentBody(page.document), "link", "red");
    update(page);
    CHECK(resolved(page, "a", PrCssProperty_Color) == "rgb(255, 0, 0)");
}

TEST_CASE("only the engine's own sheets name its private pseudo-classes") {
    Page page("<!doctype html><style>:-pr-list-box, #s:not(:-pr-list-box) { color: red }</style>"
        "<select id=s></select><select id=l size=3></select>");
    // The author's rule is dropped whole, and the user agent's rules tell a drop-down box from a list box.
    CHECK(resolved(page, "s", PrCssProperty_Color) != "rgb(255, 0, 0)");
    CHECK(resolved(page, "l", PrCssProperty_Color) != "rgb(255, 0, 0)");
    CHECK(resolved(page, "s", PrCssProperty_Display) == "inline-block");
    CHECK(resolved(page, "l", PrCssProperty_Display) == "inline");
    prDomElementSetAttribute(byId(page, "l"), "size", "1");
    update(page);
    CHECK(resolved(page, "l", PrCssProperty_Display) == "inline-block");
}

TEST_CASE("appearance computes to its keyword, which -webkit-appearance sets too") {
    Page page("<!doctype html><input id=i><meter id=m></meter><progress id=p></progress><div id=d></div>"
        "<input id=h type=hidden><input id=w style='-webkit-appearance: none'><input id=c style='appearance: checkbox'>");
    CHECK(resolved(page, "i", PrCssProperty_Appearance) == "auto");
    CHECK(resolved(page, "m", PrCssProperty_Appearance) == "auto");
    CHECK(resolved(page, "p", PrCssProperty_Appearance) == "auto");
    CHECK(resolved(page, "d", PrCssProperty_Appearance) == "none");
    CHECK(resolved(page, "h", PrCssProperty_Appearance) == "none");
    CHECK(resolved(page, "w", PrCssProperty_Appearance) == "none");
    CHECK(resolved(page, "c", PrCssProperty_Appearance) == "checkbox");
    // A legacy name alias reads the property that it is an alias of.
    CHECK(resolved(page, "i", PrCssProperty_WebkitAppearance) == "auto");
}

TEST_CASE("the used appearance follows appearance, the kind of widget, and the author's devolving declarations") {
    Page page("<!doctype html><style>.bg { background-color: red } .logical { border-inline-start-color: red }"
        ".reverted { background-color: red } .reverted { background-color: revert }"
        ".none { appearance: none } .base { appearance: base } .select { appearance: base-select }</style>"
        "<input id=text><input id=none class=none><input id=bg class=bg><input id=logical class=logical>"
        "<input id=reverted class=reverted><input id=inline style='border-top-width: 0'>"
        "<input id=check type=checkbox class=bg><input id=range type=range class=none>"
        "<meter id=meter class=base></meter><select id=select class=select></select>"
        "<button id=button class=select></button><input id=compat style='appearance: textfield'>"
        "<div id=div style='appearance: auto'></div>"
        "<div class=none><input id=inherit style='appearance: inherit'></div>");
    update(page);
    CHECK(usedAppearance(page, "text") == CssAppearance_Native);
    CHECK(usedAppearance(page, "none") == CssAppearance_Primitive);
    CHECK(usedAppearance(page, "bg") == CssAppearance_Primitive);
    CHECK(usedAppearance(page, "logical") == CssAppearance_Primitive);
    CHECK(usedAppearance(page, "reverted") == CssAppearance_Native);
    CHECK(usedAppearance(page, "inline") == CssAppearance_Primitive);
    // A checkbox is non-devolvable, and keeps its native appearance under an author's background.
    CHECK(usedAppearance(page, "check") == CssAppearance_Native);
    CHECK(usedAppearance(page, "range") == CssAppearance_Primitive);
    CHECK(usedAppearance(page, "meter") == CssAppearance_Base);
    CHECK(usedAppearance(page, "select") == CssAppearance_Base);
    CHECK(usedAppearance(page, "button") == CssAppearance_Native);
    CHECK(usedAppearance(page, "compat") == CssAppearance_Native);
    CHECK(usedAppearance(page, "div") == CssAppearance_None);
    CHECK(usedAppearance(page, "inherit") == CssAppearance_Primitive);
    // A change of type changes the kind of widget.
    prDomElementSetAttribute(byId(page, "bg"), "type", "radio");
    update(page);
    CHECK(usedAppearance(page, "bg") == CssAppearance_Native);
}

TEST_CASE("a sheet for one appearance styles the widgets rendered with it, in its place in the cascade") {
    const PrCssUserAgentSheet sheets[] = {
        {
            .source = "input { margin-left: 7px } div, .a::before { color: rgb(0, 128, 0) }",
            .appearance = PrCssSheetAppearance_Native,
        },
        {.source = "input { margin-left: 9px }", .appearance = PrCssSheetAppearance_Base},
    };
    Page page("<!doctype html><style>.pad { margin-left: 5px } .none { appearance: none } .base { appearance: base }"
        ".bg { background-color: red } .a::before { content: 'x' }</style>"
        "<input id=native><input id=pad class=pad><input id=none class=none><input id=base class=base>"
        "<input id=bg class=bg><div id=div style='appearance: auto'></div>"
        "<button id=button class=a></button><div id=plain class=a></div>",
        PrVec2{800, 600}, prDomAgentOptionsDefault(), Span(sheets));
    CHECK(resolved(page, "native", PrCssProperty_MarginLeft) == "7px");
    CHECK(resolved(page, "pad", PrCssProperty_MarginLeft) == "5px");
    CHECK(resolved(page, "none", PrCssProperty_MarginLeft) == "0px");
    CHECK(resolved(page, "base", PrCssProperty_MarginLeft) == "9px");
    CHECK(resolved(page, "bg", PrCssProperty_MarginLeft) == "0px");
    CHECK(resolved(page, "div", PrCssProperty_Color) != "rgb(0, 128, 0)");
    // A pseudo-element follows the used appearance of the element that originates it.
    CHECK(resolved(page, "button", PrCssProperty_Color, "::before") == "rgb(0, 128, 0)");
    CHECK(resolved(page, "plain", PrCssProperty_Color, "::before") != "rgb(0, 128, 0)");
    // A change of appearance restyles the element as any property does.
    prDomElementSetAttribute(byId(page, "none"), "class", "");
    update(page);
    CHECK(resolved(page, "none", PrCssProperty_MarginLeft) == "7px");
}

TEST_CASE("controls take a font of 10pt") {
    Page page("<!doctype html><input id=i><button id=b>x</button><select id=s></select><textarea id=t></textarea><p id=p>");
    // 10pt is 13.333px, which a length holds as 853/64.
    const char* const ids[] = {"i", "b", "s", "t"};
    for (const char* id : ids)
        CHECK(page.fontStyle(id).size == 13.328125f);
    CHECK(page.fontStyle("p").size == 16.0f);
}

TEST_CASE("a textarea's text, its default value, has no box of its own, which a full recomputation agrees with") {
    // The ::field-content shows the value (CssPseudo_FieldContent).
    Page page("<textarea id=t>default</textarea>");
    PrDomNode* text = prDomNodeFirstChild(prDomElementAsNode(byId(page, "t")));
    REQUIRE(text != nullptr);
    CHECK(prCssPresentationLayoutNode(page.presentation, text) == kPrLayoutNodeNone);
    CHECK(verified(page.presentation));
}

TEST_CASE("a control rendered with its base appearance takes its colors and font from the page") {
    Page page("<!doctype html><style>body { color: rgb(0, 128, 0); font-size: 20px } .base { appearance: base }"
        "</style><input id=text class=base><button id=button class=base>x</button><input id=native>");
    const char* const ids[] = {"text", "button"};
    for (const char* id : ids) {
        CHECK(resolved(page, id, PrCssProperty_Color) == "rgb(0, 128, 0)");
        CHECK(resolved(page, id, PrCssProperty_FontSize) == "20px");
        CHECK(resolved(page, id, PrCssProperty_BoxSizing) == "border-box");
        CHECK(resolved(page, id, PrCssProperty_BackgroundColor) == "rgba(0, 0, 0, 0)");
        CHECK(resolved(page, id, PrCssProperty_BorderTopColor) == "rgb(0, 128, 0)");
    }
    CHECK(resolved(page, "native", PrCssProperty_BorderTopWidth) == "1px");
    CHECK(resolved(page, "native", PrCssProperty_FontSize) != "20px");
}

TEST_CASE("light-dark() resolves to the color that the scheme chooses, written as that color is") {
    Page page("<!doctype html><div id=legacy style='background-color: light-dark(transparent, red)'></div>"
        "<div id=modern style='background-color: light-dark(color(srgb 1 0 0), red)'></div>");
    CHECK(resolved(page, "legacy", PrCssProperty_BackgroundColor) == "rgba(0, 0, 0, 0)");
    CHECK(resolved(page, "modern", PrCssProperty_BackgroundColor) == "color(srgb 1 0 0)");
}

TEST_CASE("pseudo-elements that match the same entries share a style only under the same appearance") {
    Page page("<!doctype html><style>.a::before { content: 'x' }</style>"
        "<div id=d class=a></div><button id=b class=a></button><div id=e class=a></div>");
    update(page);
    CHECK(usedAppearance(page, "d", true) == CssAppearance_None);
    CHECK(usedAppearance(page, "b", true) == CssAppearance_Native);
    CHECK(usedAppearance(page, "e", true) == CssAppearance_None);
}

TEST_CASE("a body's margin attributes map to its margins, which are otherwise 8px") {
    Page page("<!doctype html><body id=b marginheight=3 leftmargin=5 marginwidth=x>");
    CHECK(resolved(page, "b", PrCssProperty_MarginTop) == "3px");
    CHECK(resolved(page, "b", PrCssProperty_MarginBottom) == "3px");
    // marginwidth is present, so it decides, and it fails to parse.
    CHECK(resolved(page, "b", PrCssProperty_MarginLeft) == "8px");
    CHECK(resolved(page, "b", PrCssProperty_MarginRight) == "8px");
}

TEST_CASE("the user agent's rules for HTML documents apply to an HTML document") {
    Page page("<!doctype html><table><tr><form id=f></form></tr></table>");
    CHECK(resolved(page, "f", PrCssProperty_Display) == "none");
}

TEST_CASE("a change to a feature that a pseudo-element's selector reads restyles its originating element") {
    Page page("<style>.on::before { content: 'x' }</style><div id=a></div>");
    CHECK(resolved(page, "a", PrCssProperty_Content, "::before") == "none");
    prDomElementSetAttribute(byId(page, "a"), "class", "on");
    CHECK(update(page).elementsStyled == 1);
    CHECK(resolved(page, "a", PrCssProperty_Content, "::before") == "\"x\"");
}

TEST_CASE("inherited properties inherit, and relative values compute against the parent") {
    Page page("<style>#outer { color: rgb(255, 0, 0); font-size: 20px; line-height: 1.5 }"
        "#inner { font-size: 2em; padding-left: 1em; border-color: currentcolor }</style>"
        "<div id=outer><div id=inner>text</div></div>");
    CHECK(sameColor(page.color("inner").color, PrColor{1, 0, 0, 1}));
    CHECK(page.fontStyle("inner").size == 40.0f);
    CHECK(page.font("inner").lineHeight.bits == prLayoutLineHeightNumber(1.5f).bits);
    CHECK(px(page.box("inner").padding[PrRectSide_Left]) == 40.0f);
    CHECK(sameColor(page.decoration("inner").borderColor[PrRectSide_Top], PrColor{1, 0, 0, 1}));
}

TEST_CASE("custom properties substitute into values") {
    Page page("<style>:root { --w: 25px; --c: blue }#a { width: var(--w); background-color: var(--c) }"
        "#b { width: var(--missing, 7px) }#c { --w: 3px; width: calc(var(--w) * 2) }</style>"
        "<div id=a></div><div id=b></div><div id=c></div>");
    CHECK(px(page.box("a").width) == 25.0f);
    CHECK(sameColor(page.decoration("a").background, PrColor{0, 0, 1, 1}));
    CHECK(px(page.box("b").width) == 7.0f);
    CHECK(px(page.box("c").width) == 6.0f);
}

TEST_CASE("an if() substitutes the value of its first true branch, testing custom properties, support and logic") {
    Page page("<style>@property --len { syntax: '<length>'; inherits: false; initial-value: 0px }"
        "#outer { --kind: wide; font-size: 20px }#a { --n: 3; width: if(style(--n: 2): 1px; style(--n > 2): 2px; else: 3px) }"
        "#b { margin: if(style(--kind: inherit): 1px 2px; else: 0) }"
        "#c { font-size: 10px; --len: 2em; --t: if(style(--len: 20px): yes; else: no);"
        " --q: if(style(--len: 2em): yes; else: no); --r: if(style(0 < --len < 1in): yes; else: no) }"
        "#d { --s: if(supports(display: grid) and (not supports(display: nonsense)): yes; else: no);"
        " --u: if(not unknown(): yes; else: no); --w: if(style(--missing): yes)}"
        "#e { --self: if(style(--self): a; else: b); --v: if(style(not (--n: var(--missing))):  yes ;);"
        " --x: if(style(--n) 1px); --y: if(style(--self): a; else: b) }"
        "</style><div id=outer><div id=a></div><div id=b></div><div id=c></div><div id=d></div><div id=e></div></div>");
    CHECK(px(page.box("a").width) == 2.0f);
    // A shorthand's value is substituted whole, and `inherit` names the parent's value of the queried property.
    CHECK(resolved(page, "b", PrCssProperty_MarginTop) == "1px");
    CHECK(resolved(page, "b", PrCssProperty_MarginRight) == "2px");
    // A registered property's value is computed, in the element's font, before it is compared, and so is the query's.
    CHECK(custom(page, "c", "--t") == "yes");
    CHECK(custom(page, "c", "--q") == "yes");
    CHECK(custom(page, "c", "--r") == "yes");
    CHECK(custom(page, "d", "--s") == "yes");
    // A test that is not known is unknown, and so is its negation, which is not true.
    CHECK(custom(page, "d", "--u") == "no");
    CHECK(custom(page, "d", "--w") == "");
    // A condition that reads the property it is in is a cycle, which makes the property invalid. A property that reads
    // it is outside the cycle and finds the guaranteed-invalid value. A reference that has no value only makes the
    // feature that holds it false. The value keeps the whitespace before the semicolon.
    CHECK(custom(page, "e", "--self") == "");
    CHECK(custom(page, "e", "--y") == "b");
    CHECK(custom(page, "e", "--v") == "yes ");
    // Arguments that are not an <if-args> make the value invalid.
    CHECK(custom(page, "e", "--x") == "");
}

TEST_CASE("an if() condition reads what its value reads: the element's font, its parent and the values' traits") {
    Page page("<style>body { --g: 0 } .p1 { --x: 1 } .p2 { --x: 3 } #outer { font-size: 20px }"
        ".c { --x: 1; background-color: if(style(--x: inherit): green; else: red) }"
        "#font { font-size: 10px; --len: 15px; line-height: if(style(--len > 1em): 50px; else: 5px) }"
        "#text { --s: \")\"; --t: if(style(--s: \")\"): yes; else: no); --x: \"b\" } #text::before { content: \"what if(\" var(--x) }"
        "#space { --n: 1    2; --w: if(style(--n: 1 2): yes; else: no) }"
        "#taint { --n: attr(data-n type(<number>)); background-image: if(style(--n: 42): url(a.png); else: none) }"
        "#plain { --n: 42; background-image: if(style(--n: 42): url(a.png); else: none) }"
        "</style><div class=p1><div class=c id=c1></div></div><div class=p2><div class=c id=c2></div></div>"
        "<div id=outer><div id=font></div></div><div id=text></div><div id=space></div>"
        "<div id=taint data-n=42></div><div id=plain></div>");
    // Elements whose custom properties are the same compute a condition that reads their parents' apart.
    CHECK(resolved(page, "c1", PrCssProperty_BackgroundColor) == "rgb(0, 128, 0)");
    CHECK(resolved(page, "c2", PrCssProperty_BackgroundColor) == "rgb(255, 0, 0)");
    // A condition of the text group measures the element's own font, as the group's values do.
    CHECK(resolved(page, "font", PrCssProperty_LineHeight) == "50px");
    // The parentheses and the names in a string are not a function's.
    CHECK(custom(page, "text", "--t") == "yes");
    CHECK(resolved(page, "text", PrCssProperty_Content, "::before") == "\"what if(\" \"b\"");
    // An unregistered value compares as tokens, whatever whitespace separates them.
    CHECK(custom(page, "space", "--w") == "yes");
    // A condition that reads a value made from an attribute taints the if(), whose URL is then invalid.
    CHECK(resolved(page, "taint", PrCssProperty_BackgroundImage) == "none");
    CHECK(resolved(page, "plain", PrCssProperty_BackgroundImage) != "none");

    Page root("<html id=root><style>@property --vw { syntax: '<length>'; initial-value: 0px; inherits: false }"
        ":root { font-size: 10px; --len: 15px; --c: if(style(--len > 1rem): yes; else: no); --vw: 100vw;"
        " overflow: if(style(--vw > 1px): scroll; else: hidden) }</style></html>");
    // The root's root-relative lengths are of its own font, which its custom properties wait for.
    CHECK(custom(root, "root", "--c") == "yes");
    // The root's overflow decides the room of the viewport's scrollbars, so reading the viewport through a custom
    // property is a cycle, which makes it invalid.
    CHECK(resolved(root, "root", PrCssProperty_OverflowX) == "visible");
}

TEST_CASE("a random function's base value is shared by what its cache name shares, and kept as the element restyles") {
    Page page("<style>@property --n { syntax: '<number>'; inherits: false; initial-value: 0 }"
        ".own { rotate: random(0deg, 1000000000deg); --n: random(0, 1000000000) }"
        ".shared { rotate: random(--k, 0deg, 1000000000deg); --n: random(--k, 0, 1000000000) }"
        ".scoped { rotate: random(--k element-scoped, 0deg, 1000000000deg) }</style>"
        "<div id=a class=own></div><div id=b class=own></div><div id=c class=shared></div><div id=d class=shared></div>"
        "<div id=e class=scoped></div><div id=f class=scoped></div>");
    String a = resolved(page, "a", PrCssProperty_Rotate);
    // Elements that match the same rules still take their own values.
    CHECK(a != resolved(page, "b", PrCssProperty_Rotate));
    CHECK(resolved(page, "e", PrCssProperty_Rotate) != resolved(page, "f", PrCssProperty_Rotate));
    // A name of the author's own is shared by the elements, but not by the properties, whose ranges differ.
    CHECK(resolved(page, "c", PrCssProperty_Rotate) == resolved(page, "d", PrCssProperty_Rotate));
    CHECK(custom(page, "c", "--n") == custom(page, "d", "--n"));
    CHECK(custom(page, "a", "--n") != custom(page, "b", "--n"));
    prDomElementSetAttribute(byId(page, "a"), "title", "restyled");
    update(page);
    CHECK(resolved(page, "a", PrCssProperty_Rotate) == a);
    CHECK(verified(page.presentation));
}

TEST_CASE("sibling-index() and sibling-count() count the element's siblings, and restyle it as they change") {
    Page page("<style>@property --n { syntax: '<integer>'; inherits: false; initial-value: 0 }"
        ".c { width: calc(10px * sibling-index()); height: calc(sibling-count() * 1px); z-index: sibling-index();"
        " position: relative; order: sibling-count(); color: rgb(calc(sibling-index() * 50) 0 0);"
        " --n: calc(sibling-index() * 2); --u: sibling-index(); padding-left: calc(var(--u) * 1px);"
        " view-transition-name: ident(\"x\" sibling-index());"
        " rotate: random(fixed 0.5, 0deg, calc(sibling-index() * 20deg)) }</style>"
        "<div id=list><p id=first></p><div id=a class=c></div><div id=b class=c></div>"
        "<div id=s style='width: calc(sibling-index() * 3px)'></div></div>");
    // Elements that match the same rules take their own counts, which are integers wherever a number goes.
    CHECK(resolved(page, "a", PrCssProperty_Width) == "20px");
    CHECK(resolved(page, "b", PrCssProperty_Width) == "30px");
    CHECK(resolved(page, "a", PrCssProperty_Height) == "4px");
    CHECK(resolved(page, "a", PrCssProperty_ZIndex) == "2");
    CHECK(resolved(page, "b", PrCssProperty_Order) == "4");
    CHECK(resolved(page, "b", PrCssProperty_Color) == "rgb(150, 0, 0)");
    CHECK(resolved(page, "s", PrCssProperty_Width) == "12px");
    // A registered property computes its count. An unregistered one keeps the function, which counts where it is
    // substituted.
    CHECK(custom(page, "a", "--n") == "4");
    CHECK(custom(page, "a", "--u") == "sibling-index()");
    CHECK(resolved(page, "b", PrCssProperty_PaddingLeft) == "3px");
    CHECK(resolved(page, "b", PrCssProperty_ViewTransitionName) == "x3");
    CHECK(resolved(page, "b", PrCssProperty_Rotate) == "30deg");

    // Removing a preceding sibling lowers the index of those after it, and the count of all of them.
    prDomNodeRemove(prDomElementAsNode(byId(page, "first")));
    update(page);
    CHECK(resolved(page, "a", PrCssProperty_Width) == "10px");
    CHECK(resolved(page, "a", PrCssProperty_Height) == "3px");
    CHECK(custom(page, "b", "--n") == "4");
    CHECK(resolved(page, "b", PrCssProperty_Rotate) == "20deg");
    CHECK(resolved(page, "s", PrCssProperty_Width) == "9px");
    // An element inserted after them changes only the count.
    PrDomElement* last = nullptr;
    REQUIRE(prDomElementCreate(page.document, "i", nullptr, &last) == PrStatus_Ok);
    prDomNodeAppendChild(prDomElementAsNode(byId(page, "list")), prDomElementAsNode(last));
    update(page);
    CHECK(resolved(page, "a", PrCssProperty_Width) == "10px");
    CHECK(resolved(page, "a", PrCssProperty_Height) == "4px");
    CHECK(verified(page.presentation));
}

TEST_CASE("a keyframe's tree-counting function counts its target's siblings, and recomputes as they change") {
    Page page("<style>@keyframes w { from { width: calc(10px * sibling-index()) } to { width: 0px } }"
        "@keyframes h { from { height: calc(var(--h) * sibling-count()) } to { height: 0px } }"
        "#a { animation: w 10s 0s linear paused, h 10s 0s linear paused; --h: 3px }"
        "#b::before { content: ''; display: block; animation: w 10s 0s linear paused }</style>"
        "<div id=list><p id=first></p><div id=a></div><div id=b></div></div>");
    CHECK(resolved(page, "a", PrCssProperty_Width) == "20px");
    CHECK(resolved(page, "a", PrCssProperty_Height) == "9px");
    // A pseudo-element's keyframes count its originating element's siblings.
    CHECK(resolved(page, "b", PrCssProperty_Width, "::before") == "30px");
    // Only the keyframes read the siblings, and a change to them still restyles their targets.
    prDomNodeRemove(prDomElementAsNode(byId(page, "first")));
    update(page);
    CHECK(resolved(page, "a", PrCssProperty_Width) == "10px");
    CHECK(resolved(page, "a", PrCssProperty_Height) == "6px");
    CHECK(resolved(page, "b", PrCssProperty_Width, "::before") == "20px");
    CHECK(verified(page.presentation));
}

TEST_CASE("a tree-counting function counts the siblings in the tree of the element that a shadow tree's style styles") {
    Page page("<div><p></p><p></p><div id=host><span id=light class=s></span></div></div>");
    PrDomShadowRoot* shadow = attachShadow(page, "host", "<style>:host { width: calc(sibling-index() * 1px) }"
        "::slotted(.s) { width: calc(sibling-count() * 5px) } p { width: calc(sibling-index() * 7px) }</style>"
        "<p></p><p id=inner></p><slot></slot>");
    update(page);
    // The host is the third of its siblings and the slotted element the only one of its own. The shadow tree's element
    // is the third of the shadow root's elements, its style among them.
    CHECK(resolved(page, "host", PrCssProperty_Width) == "3px");
    CHECK(resolved(page, "light", PrCssProperty_Width) == "5px");
    CHECK(resolvedOf(inShadow(shadow, "#inner"), PrCssProperty_Width) == "21px");
}

TEST_CASE("a supports condition tests a declaration that reads the element as one of a style rule") {
    Page page("<style>#a { width: 1px } @supports (width: calc(sibling-index() * 1px)) { #a { width: 2px } }"
        "@supports (height: random(1px, 2px)) { #a { height: 3px } }</style><div id=a></div>");
    CHECK(resolved(page, "a", PrCssProperty_Width) == "2px");
    CHECK(resolved(page, "a", PrCssProperty_Height) == "3px");
}

TEST_CASE("a random-item() substitutes one of its options, which an element-free key shares between elements") {
    Page page("<style>.p { --w: random-item(--k, a, b, c, d, e, f, g, h); --s: random-item(--k, {x, y}, {x, y});"
        " --e: random-item(fixed 0, , x); --f: [var(--e, fallback)]; margin-left: 3px; margin-left: random-item(--k);"
        " margin-right: 1px random-item(fixed 0, , 2px); --g: random-item(foo, a, b); --h: random-item(--a --b, a, b) }"
        "</style><div id=a class=p></div><div id=b class=p></div>");
    CHECK_FALSE(custom(page, "a", "--w").isEmpty());
    CHECK(custom(page, "a", "--w") == custom(page, "b", "--w"));
    // An option in a block is its contents.
    CHECK(custom(page, "a", "--s") == "x, y");
    // An empty option substitutes nothing, which is a value, so a reference to it takes no fallback. No option at all
    // is invalid at parse time.
    CHECK(custom(page, "a", "--f") == "[]");
    CHECK(resolved(page, "a", PrCssProperty_MarginRight) == "1px");
    CHECK(resolved(page, "a", PrCssProperty_MarginLeft) == "3px");
    // An ident of the key other than one <dashed-ident> must be a <random-ua-ident>.
    CHECK(custom(page, "a", "--g") == "");
    CHECK(custom(page, "a", "--h") == "");
}

TEST_CASE("the longhands of a shorthand that a random-item() picked for its element are not shared with others") {
    Page page("<style>.k { border: random-item(auto, 1px solid red, 5px dashed blue) }"
        ".f { font: random-item(auto, 10px/20px serif, 30px/40px serif) }</style>"
        "<div class='k f' id=a></div><div class='k f' id=b></div>"
        "<div class='k f' id=c></div><div class='k f' id=d></div>"
        "<div class='k f' id=e></div><div class='k f' id=f></div>"
        "<div class='k f' id=g></div><div class='k f' id=h></div>"
        "<div class='k f' id=i></div><div class='k f' id=j></div>"
        "<div class='k f' id=k></div><div class='k f' id=l></div>"
        "<div class='k f' id=m></div><div class='k f' id=n></div>"
        "<div class='k f' id=o></div><div class='k f' id=p></div>");
    const char* ids[] = {"a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m", "n", "o", "p"};
    bool sizes[2] = {};
    for (const char* id : ids) {
        CAPTURE(id);
        String width = resolved(page, id, PrCssProperty_BorderTopWidth);
        String style = resolved(page, id, PrCssProperty_BorderTopStyle);
        CHECK((width == "1px") == (style == "solid"));
        String size = resolved(page, id, PrCssProperty_FontSize);
        String height = resolved(page, id, PrCssProperty_LineHeight);
        CHECK((size == "10px") == (height == "20px"));
        sizes[size == "10px"] = true;
    }
    // Sixteen elements that all pick the same option are a chance of one in 2^15.
    CHECK(sizes[0]);
    CHECK(sizes[1]);
}

TEST_CASE("the random functions of an if() condition and of a keyframe take base values for the element") {
    Page page("<style>#a { --t: if(style(random(1, 10) < random(11, 30)): yes; else: no) }"
        "@keyframes w { to { font-weight: random(300, 100) } }"
        "#b { font-weight: 100; animation: w 10s -5s linear paused }</style><div id=a></div><div id=b></div>");
    CHECK(custom(page, "a", "--t") == "yes");
    // The keyframe's maximum is less than its minimum, and so is its minimum.
    CHECK(resolved(page, "b", PrCssProperty_FontWeight) == "200");
}

TEST_CASE("a font size's percentages resolve anywhere in a calculation, random() and min() included") {
    Page page("<style>#p { font-size: 30px }#a { font-size: random(30%, 10%) }#b { font-size: min(30%, 100px) }"
        "#c { font-size: 10px; line-height: min(150%, 100px) }</style>"
        "<div id=p><div id=a></div><div id=b></div><div id=c></div></div>");
    CHECK(resolved(page, "a", PrCssProperty_FontSize) == "9px");
    CHECK(resolved(page, "b", PrCssProperty_FontSize) == "9px");
    CHECK(resolved(page, "c", PrCssProperty_LineHeight) == "15px");
}

TEST_CASE("a random function's fixed base computes to a number in its range, and its percentages are kept") {
    Page page("<div style='width: 200px'><div id=a style='translate: random(fixed random(-2, -1), 10%, 100%)'></div>"
        "<div id=b style='width: random(fixed 0.5, 10%, 30%)'></div>"
        "<div id=c style='width: random(fixed 0.5, 10%, 30%, 15px)'></div></div>");
    CHECK(resolved(page, "a", PrCssProperty_Translate) == "random(fixed 0, 10%, 100%)");
    // Layout resolves the percentages.
    CHECK(resolved(page, "b", PrCssProperty_Width) == "40px");
    CHECK(resolved(page, "c", PrCssProperty_Width) == "35px");
}

TEST_CASE("a calculation computes to the number it resolves to, an <integer> rounded, and a dimension to its unit") {
    Page page("<div id=a style='rotate: calc(1) 0 0 400grad; column-count: calc(2.5); scale: 200% calc(3) 50%;"
        " transition-duration: 500ms; flex-grow: calc(infinity)'></div>"
        "<div id=b style='color: rgb(from blue max(51, 10) max(g + 51, g) max(b, b))'></div>"
        "<div style='display: flex; width: 100px'><div id=c style='flex: calc(infinity) 0 0px'></div>"
        "<div style='flex: 1 0 0px'></div></div>"
        "<div id=d style='order: calc(infinity); flex-grow: calc(NaN); z-index: calc(-infinity)'></div>"
        "<div id=e style='order: calc(NaN); scale: calc(50% * sibling-index())'></div>"
        "<div id=f style='font-size: 20px; transition-delay: calc(1s * sign(1em - 16px)), calc(-infinity * 1s);"
        " flex-grow: calc(infinity)'></div>");
    CHECK(resolved(page, "a", PrCssProperty_Rotate) == "x 360deg");
    CHECK(resolved(page, "a", PrCssProperty_ColumnCount) == "3");
    // Each of scale's factors is a number, a percentage its fraction.
    CHECK(resolved(page, "a", PrCssProperty_Scale) == "2 3 0.5");
    CHECK(resolved(page, "a", PrCssProperty_TransitionDuration) == "0.5s");
    // A math function over a relative color's components resolves with them.
    CHECK(resolved(page, "b", PrCssProperty_Color) == "color(srgb 0.2 0.2 1)");
    // An infinite flex factor takes all the space.
    CHECK(resolved(page, "c", PrCssProperty_Width) == "100px");
    // An integer is clamped to the range of 32 bits, and NaN is censored to 0.
    CHECK(resolved(page, "d", PrCssProperty_Order) == "2147483647");
    CHECK(resolved(page, "d", PrCssProperty_ZIndex) == "-2147483648");
    CHECK(resolved(page, "d", PrCssProperty_FlexGrow) == "0");
    CHECK(resolved(page, "e", PrCssProperty_Order) == "0");
    // A factor that counts the element's siblings is a number too.
    CHECK(resolved(page, "e", PrCssProperty_Scale) == "2.5");
    // A time computes to seconds, its lengths resolved, and an infinity to the largest finite value.
    CHECK(resolved(page, "f", PrCssProperty_TransitionDelay) == "1s, -3.4028234663852886e+38s");
    CHECK(resolved(page, "f", PrCssProperty_FlexGrow) == "3.4028234663852886e+38");
}

TEST_CASE("a flex factor past a float's range, written or summed by an animation, takes all the space") {
    Page page("<style>@keyframes k { from, to { flex-grow: calc(infinity) } }"
        ".l { display: flex; width: 100px } .l > div { height: 5px }"
        "#b { flex: calc(infinity) 0 0px; animation: k 10s paused; animation-composition: add }</style>"
        "<div class=l><div id=a style='flex: 1e39 0 0px'></div><div style='flex: 1 0 0px'></div></div>"
        "<div class=l><div id=b></div><div style='flex: 1 0 0px'></div></div>");
    CHECK(resolved(page, "a", PrCssProperty_Width) == "100px");
    CHECK(resolved(page, "b", PrCssProperty_Width) == "100px");
}

TEST_CASE("a substitution's value is its own tokens, which the tokens beside it do not join") {
    Page page("<div id=a style='--a: a; --b: b; --n: 1; --u: px; --c: var(--a)var(--b);"
        " --d: if(style(--a): x)if(style(--a): y); --e: var(--a) var(--b); --f: var(--a)/**/var(--b); --g: x var(--a)c;"
        " margin-left: var(--n)var(--u); margin-right: var(--n)px'></div>");
    CHECK(custom(page, "a", "--c") == "a/**/b");
    CHECK(custom(page, "a", "--d") == "x/**/y");
    CHECK(custom(page, "a", "--e") == "a b");
    CHECK(custom(page, "a", "--f") == "a/**/b");
    CHECK(custom(page, "a", "--g") == "x a/**/c");
    // A number and an identifier stay two tokens, which no length is, so the declarations are invalid at computed-value
    // time.
    CHECK(resolved(page, "a", PrCssProperty_MarginLeft) == "0px");
    CHECK(resolved(page, "a", PrCssProperty_MarginRight) == "0px");

    // An identifier may end in the whitespace of a hex escape, which another token beside it still joins.
    Page escapes("<style>#b { --esc: a\\31 ; --b: b; --h: var(--esc)var(--b); --bs: \\\n; --k: var(--bs)b;"
        " --l: var(--bs)/ }</style><div id=b></div>");
    CHECK(custom(escapes, "b", "--h") == "a\\31 /**/b");
    // A backslash that was a delim stays one before a newline, where any other character would make an escape of it.
    CHECK(custom(escapes, "b", "--k") == "\\\nb");
    CHECK(custom(escapes, "b", "--l") == "\\\n/");

    // An attribute's value ends what it parses as, as a declared value does: an escape it ends in is U+FFFD, and a
    // string it ends in closes.
    Page attributes("<style>#c { --h: attr(data-x type(*))b; --s: attr(data-s type(*))b }</style>"
        "<div id=c data-x='a\\' data-s='\"a\\'></div>");
    CHECK(custom(attributes, "c", "--h") == "a\uFFFD/**/b");
    CHECK(custom(attributes, "c", "--s") == "\"a\"b");

    // A value that ends in a delim backslash keeps it a delim, which no <custom-ident> is.
    Page delim("<style>@property --r { syntax: '<custom-ident>'; inherits: false; initial-value: init }"
        "#d { --bs: \\\n; --r: var(--bs) }</style><div id=d></div>");
    CHECK(custom(delim, "d", "--bs") == "\\\n");
    CHECK(custom(delim, "d", "--r") == "init");
}

TEST_CASE("env() substitutes the variable that the user agent defines, or its fallback") {
    Page page("<style>div { background-color: green }</style>"
        "<div id=a style='margin-top: env(safe-area-inset-top); margin-left: calc(10px + env(keyboard-inset-left));"
        " --scale: env(preferred-text-scale)'></div>"
        "<div id=b style='margin-top: env(unknown, 3px); margin-left: env(safe-area-inset-top 0, 4px);"
        " background-color: env(unknown)'></div>"
        "<div id=c style='--x: env(unknown, /* a */ 10px /* b */); --y: [env(unknown, {})]; --z: [env(unknown, {a, b})];"
        " --w: var(--none, /**/ 1px); --h: [#env(x) @var(--n)]'></div>"
        "<div id=d style='margin-top: 5px; margin-top: env(safe-area-inset-top ()); --i: env(test -1)'></div>");
    CHECK(resolved(page, "a", PrCssProperty_MarginTop) == "0px");
    CHECK(resolved(page, "a", PrCssProperty_MarginLeft) == "10px");
    CHECK(custom(page, "a", "--scale") == "1");
    // A variable that the user agent does not define, or indices of one that is not indexed, take the fallback. With
    // none, the declaration is invalid at computed-value time.
    CHECK(resolved(page, "b", PrCssProperty_MarginTop) == "3px");
    CHECK(resolved(page, "b", PrCssProperty_MarginLeft) == "4px");
    CHECK(resolved(page, "b", PrCssProperty_BackgroundColor) == "rgba(0, 0, 0, 0)");
    // A fallback is an argument: its tokens without the comments around them, and the contents of braces around it.
    CHECK(custom(page, "c", "--x") == "10px");
    CHECK(custom(page, "c", "--y") == "[]");
    CHECK(custom(page, "c", "--z") == "[a, b]");
    CHECK(custom(page, "c", "--w") == "1px");
    // A hash or an at-keyword is no function, though a function's name and a parenthesis follow its first character.
    CHECK(custom(page, "c", "--h") == "[#env(x) @var(--n)]");
    // Arguments other than an identifier and its non-negative indices are invalid when parsed.
    CHECK(resolved(page, "d", PrCssProperty_MarginTop) == "5px");
    CHECK(custom(page, "d", "--i") == "");

    // The name is the identifier's value, after the first argument substitutes. What substitutes to anything but an
    // identifier and its indices is invalid at computed-value time, whatever the fallback.
    Page names("<div id=a style='--n: safe-area-inset-top; --i: 0; --bad: 1px;"
        " margin-top: env(safe\\-area-inset-top, 5px); margin-left: env(/**/safe-area-inset-top/**/, 6px);"
        " margin-right: env(var(--n), 7px); margin-bottom: env(var(--n) var(--i), 8px);"
        " padding-top: 9px; padding-top: env(var(--bad), 10px)'></div>");
    CHECK(resolved(names, "a", PrCssProperty_MarginTop) == "0px");
    CHECK(resolved(names, "a", PrCssProperty_MarginLeft) == "0px");
    CHECK(resolved(names, "a", PrCssProperty_MarginRight) == "0px");
    CHECK(resolved(names, "a", PrCssProperty_MarginBottom) == "8px");
    CHECK(resolved(names, "a", PrCssProperty_PaddingTop) == "0px");
}

TEST_CASE("ident() substitutes the identifier that its arguments join to") {
    Page page("<div id=a data-name=myname style='--part: \"name\"; view-transition-name: ident(\"my\" var(--part) 3)'>"
        "</div><div id=b style='view-transition-name: ident(3 \"x\" calc(1 + 2))'></div>"
        "<div id=c style='view-transition-name: ident(5px)'></div>"
        "<div id=f style='view-transition-name: ident(\"x\" random(30, 10))'></div>"
        "<div id=g style='color: green; color: var(ident(\"x\"), red)'></div>"
        "<div id=d style='--myname: 10px; width: var(ident(\"--\" \"myname\"))'></div>"
        "<div id=e data-name=myname style='--myname: url(\"a.png\"); background-image: "
        "var(ident(\"--\" attr(data-name type(*))))'></div>");
    CHECK(resolved(page, "a", PrCssProperty_ViewTransitionName) == "myname3");
    // An identifier that cannot be written bare is escaped.
    CHECK(resolved(page, "b", PrCssProperty_ViewTransitionName) == "\\33 x3");
    // An argument that is not a string, an integer or an identifier makes it invalid at computed-value time.
    CHECK(resolved(page, "c", PrCssProperty_ViewTransitionName) == "none");
    // A random function in an integer takes its value during substitution.
    CHECK(resolved(page, "f", PrCssProperty_ViewTransitionName) == "x30");
    // A var() may name its custom property with one. One that is not a custom property's name names none, and the var()
    // takes its fallback.
    CHECK(resolved(page, "d", PrCssProperty_Width) == "10px");
    CHECK(resolved(page, "g", PrCssProperty_Color) == "rgb(255, 0, 0)");
    // Built from an attribute, it taints the value that it names, whose URL is then invalid.
    CHECK(resolved(page, "e", PrCssProperty_BackgroundImage) == "none");
}

TEST_CASE("a calculation over a function that resolves later is not simplified without it") {
    // anchor-size() has no anchor on an element that is not absolutely positioned, which makes width invalid at
    // computed-value time rather than taking the other arguments.
    Page page("<div style='width: 400px'><div id=a style='width: 50px; width: max(0px, anchor-size(width), 100px)'>"
        "</div></div>");
    CHECK(resolved(page, "a", PrCssProperty_Width) == "400px");
}

TEST_CASE("an empty custom property substitutes as nothing, declared or inherited, and is not missing") {
    // A value of utility classes is a run of references, most of them to properties declared empty.
    Page page("<style>* { --e: ; }#own { --w: 5px; width: calc(var(--w) var(--e) * 2) }"
        "#outer { --f: ; }#inherited { width: calc(3px var(--f) + 4px) }#fallback { width: var(--e, 9px) 20px }"
        "</style><div id=own></div><div id=outer><div id=inherited></div></div><div id=fallback></div>");
    CHECK(px(page.box("own").width) == 10.0f);
    CHECK(px(page.box("inherited").width) == 7.0f);
    // An empty value is no fallback's occasion: `20px` alone is the width.
    CHECK(px(page.box("fallback").width) == 20.0f);
}

TEST_CASE("custom properties layer over the root's, and hide, inherit and override them") {
    // The root declares many properties, so its descendants' sets layer over it rather than copy it.
    String html = "<style>:root {";
    for (int i = 0; i < 100; ++i)
        formatTo(html, " --r{}: {}px;", i, i);
    html.append(" --w: 10px }#outer { --a: 4px; --w: 20px }#hide { --w: initial; width: var(--w, 1px) }"
        "#cycle { --w: var(--w); width: var(--w, 2px) }#inherit { --w: inherit; width: var(--w) }"
        "#inner { --b: calc(var(--a) + var(--r5)); width: var(--b) }"
        "#deep { --c: 1px; width: calc(var(--w) + var(--a) + var(--c) + var(--r99)) }#root-only { width: var(--w) }"
        "</style><div id=root-only></div><div id=outer><div id=hide></div><div id=cycle></div><div id=inherit></div>"
        "<div id=inner><div id=deep></div></div></div>");
    Page page(html);
    CHECK(px(page.box("root-only").width) == 10.0f);
    CHECK(px(page.box("hide").width) == 1.0f);
    CHECK(px(page.box("cycle").width) == 2.0f);
    CHECK(px(page.box("inherit").width) == 20.0f);
    CHECK(px(page.box("inner").width) == 9.0f);
    CHECK(px(page.box("deep").width) == 124.0f);
    CHECK(verified(page.presentation));

    // Changing a property on the root restyles the elements that inherit it, through every layer.
    PrDomElement* root = prDomDocumentElement(page.document);
    prDomElementSetAttribute(root, "style", "--w: 30px; --r99: 1px");
    prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(px(page.box("root-only").width) == 30.0f);
    CHECK(px(page.box("inherit").width) == 20.0f);
    CHECK(px(page.box("deep").width) == 26.0f);
    CHECK(verified(page.presentation));
}

TEST_CASE("a registered custom property computes by its syntax, starts from its initial value and may not inherit") {
    Page page("<style>@property --len { syntax: '<length>'; inherits: false; initial-value: 4px }"
        "@property --col { syntax: '<color>'; inherits: true; initial-value: red }"
        ":root { --ref: var(--col) }#outer { font-size: 10px; --len: 2em; --col: lime; width: var(--len) }#inner { width: var(--len) }"
        "#bad { --len: red; width: var(--len) }#cycle { --len: 3em; font-size: var(--len); --fallback: var(--len, 1px) }"
        "</style><div id=outer><div id=inner><div id=deep></div></div><div id=bad></div><div id=cycle></div></div><div id=plain></div>");
    CHECK(custom(page, "outer", "--len") == "20px");
    CHECK(custom(page, "outer", "--col") == "rgb(0, 255, 0)");
    CHECK(px(page.box("outer").width) == 20.0f);
    // A property that does not inherit starts from its initial value in each child. One that does inherits.
    CHECK(custom(page, "inner", "--len") == "4px");
    CHECK(px(page.box("inner").width) == 4.0f);
    CHECK(custom(page, "deep", "--len") == "4px");
    CHECK(custom(page, "inner", "--col") == "rgb(0, 255, 0)");
    CHECK(custom(page, "plain", "--col") == "rgb(255, 0, 0)");
    // The root reads the initial value of a property that it does not declare.
    CHECK(custom(page, "inner", "--ref") == "rgb(255, 0, 0)");
    // A value that the syntax does not accept is invalid at computed-value time, and the property is unset.
    CHECK(custom(page, "bad", "--len") == "4px");
    CHECK(px(page.box("bad").width) == 4.0f);
    // font-size and a property relative to it form a cycle, which invalidates both: font-size inherits, and the
    // property takes its initial value.
    CHECK(custom(page, "cycle", "--len") == "4px");
    CHECK(page.fontStyle("cycle").size == 10.0f);
    CHECK(custom(page, "cycle", "--fallback") == "4px");
    CHECK(verified(page.presentation));

    // A registration from script restyles the document, and wins over a rule of the same name.
    PrCssPropertyDefinition definition = prCssPropertyDefinitionDefault();
    definition.name = "--len";
    definition.syntax = "<length>";
    definition.inherits = true;
    definition.initialValue = "1px";
    REQUIRE(prCssDocumentRegisterProperty(page.document, &definition) == PrStatus_Ok);
    update(page);
    CHECK(custom(page, "inner", "--len") == "20px");
    CHECK(px(page.box("inner").width) == 20.0f);
    CHECK(custom(page, "plain", "--len") == "1px");
    CHECK(verified(page.presentation));
}

TEST_CASE("an animation of a custom property interpolates by its syntax, and what refers to it follows") {
    Page page("<style>@property --len { syntax: '<length>'; inherits: true; initial-value: 0px }"
        "@property --list { syntax: '<transform-list>'; inherits: false; initial-value: scale(1) }"
        "@keyframes grow { from { --len: 10px; --list: translateX(100px) scale(2) } to { --len: 30px; --list: rotate(180deg) } }"
        "@keyframes word { from { --word: a } to { --word: b } }@keyframes follow { to { --len: 50px; width: var(--len) } }"
        "#a { animation: grow 10s -5s linear paused, word 10s -6s linear paused; width: var(--len) }"
        "#b { width: var(--len) }#c { --len: 10px; width: 10px; animation: follow 10s -5s linear paused }"
        "@keyframes spin { from { transform: translateX(100px) scale(2) } to { transform: rotate(180deg) } }"
        "#d { animation: spin 10s -5s linear paused }</style>"
        "<div id=a><div id=b></div></div><div id=c></div><div id=d></div>");

    CHECK(custom(page, "a", "--len") == "20px");
    CHECK(px(page.box("a").width) == 20.0f);
    // A child inherits the value that the animation gives.
    CHECK(custom(page, "b", "--len") == "20px");
    CHECK(px(page.box("b").width) == 20.0f);
    // Transform lists that do not pair function by function interpolate as matrices, as transform's do: a 2D matrix
    // takes its angle of zero as a whole turn, so half a turn from it goes through three quarters.
    CHECK(custom(page, "a", "--list") == "matrix(0, -1.5, 1.5, 0, 50, 0)");
    CHECK(resolved(page, "d", PrCssProperty_Transform) == "matrix(0, -1.5, 1.5, 0, 50, 0)");
    // A custom property without a registration switches halfway.
    CHECK(custom(page, "a", "--word") == "b");
    // A keyframe's reference reads the value that the animation gives: width goes halfway from 10px to --len's 30px.
    CHECK(custom(page, "c", "--len") == "30px");
    CHECK(px(page.box("c").width) == 20.0f);
    CHECK(verified(page.presentation));
}

TEST_CASE("a color that an animation adds keeps its range until it interpolates, and is clamped as it is used") {
    Page page("<style>@property --c { syntax: '<color>'; inherits: false; initial-value: black }"
        "@keyframes add { from { --c: rgb(100, 100, 100); color: rgb(100, 100, 100) } to { --c: black; color: black } }"
        "#a { --c: rgb(200, 200, 200); color: rgb(200, 200, 200); animation: add 10s -5s linear paused;"
        " animation-composition: add }#b { color: rgb(300, 0, 0) }"
        "@keyframes red { from, to { color: red } }#c { color: red; animation: red 10s paused; animation-composition: add }"
        "</style><div id=a></div><div id=b></div><div id=c></div>");
    // From rgb(300, 300, 300), past the range, halfway to rgb(200, 200, 200).
    CHECK(custom(page, "a", "--c") == "rgb(250, 250, 250)");
    CHECK(resolved(page, "a", PrCssProperty_Color) == "rgb(250, 250, 250)");
    // A color that a style sheet writes is clamped, and so is one that an animation's sum leaves past the range.
    CHECK(resolved(page, "b", PrCssProperty_Color) == "rgb(255, 0, 0)");
    CHECK(resolved(page, "c", PrCssProperty_Color) == "rgb(255, 0, 0)");
}

TEST_CASE("contrast-color() computes to a legacy color, and interpolates with one in sRGB") {
    Page page("<style>@property --c { syntax: '<color>'; inherits: false; initial-value: contrast-color(white) }"
        "@keyframes c { to { --c: white; color: white } }"
        "#a { color: contrast-color(white) }#b { animation: c 10s -5s linear paused; color: contrast-color(white) }"
        "</style><div id=a></div><div id=b></div>");
    CHECK(resolved(page, "a", PrCssProperty_Color) == "rgb(0, 0, 0)");
    CHECK(custom(page, "a", "--c") == "rgb(0, 0, 0)");
    // Halfway between black and white, in sRGB, as two legacy colors interpolate.
    CHECK(custom(page, "b", "--c") == "rgb(128, 128, 128)");
    CHECK(resolved(page, "b", PrCssProperty_Color) == "rgb(128, 128, 128)");
}

TEST_CASE("light-dark() is a legacy color in the color schemes where its color for the scheme is") {
    const char* style = "<style>@keyframes w { to { color: white } }"
        "div { color: light-dark(black, color(srgb 0 0 0)); box-shadow: 0 0 light-dark(black, color(srgb 0 0 0)) }"
        "#b { animation: w 10s -5s linear paused }</style><div id=a></div><div id=b></div>";
    Page light(style);
    CHECK(resolved(light, "a", PrCssProperty_Color) == "rgb(0, 0, 0)");
    CHECK(resolved(light, "a", PrCssProperty_BoxShadow) == "rgb(0, 0, 0) 0px 0px 0px 0px");
    CHECK(resolved(light, "b", PrCssProperty_Color) == "rgb(128, 128, 128)");
    Page dark(format("<meta name=color-scheme content=dark>{}", style));
    CHECK(resolved(dark, "a", PrCssProperty_Color) == "color(srgb 0 0 0)");
    CHECK(resolved(dark, "a", PrCssProperty_BoxShadow) == "color(srgb 0 0 0) 0px 0px 0px 0px");
    CHECK(resolved(dark, "b", PrCssProperty_Color) != "rgb(128, 128, 128)");
}

TEST_CASE("an animation of opacity and a custom property is not composited, so what refers to the property follows") {
    Page page("<style>@property --x { syntax: '<length>'; inherits: true; initial-value: 0px }"
        "@keyframes fade { from { opacity: 0; --x: 0px } to { opacity: 1; --x: 100px } }"
        "#a { animation: fade 1s linear }#b { width: var(--x) }</style><div id=a><div id=b></div></div>");
    frame(page, 0);
    frame(page, 250);
    CHECK(px(page.box("b").width) == 25.0f);
    frame(page, 500);
    CHECK(px(page.box("b").width) == 50.0f);
    CHECK(verified(page.presentation));
}

TEST_CASE("a script's animation of a custom property is replaced, and commits its value") {
    Page page("<style>@property --x { syntax: '<length>'; inherits: false; initial-value: 0px }"
        "#a { width: var(--x) }</style><div id=a></div>");
    frame(page, 0);
    PrCssAnimation* first = animate(page, byId(page, "a"), "--x", "0px", "10px", 500, PrCssFillMode_Forwards);
    PrCssAnimation* later = animate(page, byId(page, "a"), "--x", "20px", "40px", 1000, PrCssFillMode_Forwards);
    REQUIRE(prCssAnimationPlay(first) == PrStatus_Ok);
    REQUIRE(prCssAnimationPlay(later) == PrStatus_Ok);
    frame(page, 100);
    frame(page, 2000);
    // The later animation fills the property, so the earlier is removed once both finish.
    CHECK(prCssAnimationReplaceState(first) == PrCssReplaceState_Removed);
    CHECK(prCssAnimationReplaceState(later) == PrCssReplaceState_Active);
    CHECK(custom(page, "a", "--x") == "40px");
    // Committed, the value is the element's own.
    REQUIRE(prCssAnimationCommitStyles(later) == PrStatus_Ok);
    prCssAnimationCancel(later);
    frame(page, 2000);
    CHECK(custom(page, "a", "--x") == "40px");
    CHECK(px(page.box("a").width) == 40.0f);
    prCssAnimationRelease(first);
    prCssAnimationRelease(later);
}

TEST_CASE("a restyle while an animation runs starts no transition of what the animation animates") {
    Page page("<style>@property --angle { syntax: '<angle>'; inherits: false; initial-value: 0deg }"
        "@keyframes spin { to { --angle: 360deg; width: 100px } }"
        "#a { width: 0px; transition: all 1s linear; animation: spin 10s linear }"
        "#a.on { background-color: red }</style><div id=a></div>");
    frame(page, 0);
    frame(page, 2500);
    CHECK(custom(page, "a", "--angle") == "90deg");
    CHECK(px(page.box("a").width) == 25.0f);
    prDomElementSetAttribute(byId(page, "a"), "class", "on");
    frame(page, 2500);
    frame(page, 3000);
    // Both follow the animation, which no transition from where the restyle found them covers.
    CHECK(custom(page, "a", "--angle") == "108deg");
    CHECK(px(page.box("a").width) == 30.0f);
    CHECK(verified(page.presentation));
}

TEST_CASE("a sizing keyword transitions as interpolate-size allows when it starts, whatever it allows later") {
    Page page("<style>#p { width: 200px } #a { width: 0px; height: 10px; transition: width 10s linear }"
        "#a.open { width: auto; interpolate-size: allow-keywords }#a.open.later { interpolate-size: numeric-only }"
        "#b { width: 0px; height: 10px; transition: width 10s linear }"
        "#b.open { width: auto }</style><div id=p><div id=a></div><div id=b></div></div>");
    frame(page, 0);
    prDomElementSetAttribute(byId(page, "a"), "class", "open");
    prDomElementSetAttribute(byId(page, "b"), "class", "open");
    frame(page, 0);
    frame(page, 2500);
    CHECK(resolved(page, "a", PrCssProperty_Width) == "50px");
    // Without allow-keywords, auto does not interpolate with a length, and no transition starts.
    CHECK(resolved(page, "b", PrCssProperty_Width) == "200px");
    prDomElementSetAttribute(byId(page, "a"), "class", "open later");
    frame(page, 5000);
    CHECK(resolved(page, "a", PrCssProperty_Width) == "100px");
    CHECK(verified(page.presentation));
}

TEST_CASE("the relative URLs of @keyframes resolve against their style sheet's URL, as its declarations' do") {
    Page page("<base href='http://example.com/'><style>@keyframes inline { from, to { background-image: url(c.png) } }"
        "#c { animation: inline 1s paused }</style><div id=a></div><div id=b></div><div id=c></div>");
    PrCssStyleSheetInit init = prCssStyleSheetInitDefault();
    init.baseUrl = "http://example.com/css/";
    PrCssStyleSheet* sheet = nullptr;
    REQUIRE(prCssStyleSheetCreate(page.document, &init, &sheet) == PrStatus_Ok);
    REQUIRE(prCssStyleSheetReplaceSync(sheet, "@property --image { syntax: '<url>'; inherits: false; "
        "initial-value: url(http://example.com/none.png) }"
        "@keyframes k { from, to { background-image: url(a.png); --image: url(b.png); mask-image: var(--mask) } }"
        "#a { --mask: url(m.png); animation: k 1s paused }"
        "#b { background-image: url(a.png); --image: url(b.png); mask-image: url(m.png) }") == PrStatus_Ok);
    REQUIRE(prCssDocumentSetAdoptedStyleSheets(page.document, &sheet, 1) == PrStatus_Ok);
    frame(page, 0);
    const char* ids[] = {"a", "b"};
    for (const char* id : ids) {
        CHECK(resolved(page, id, PrCssProperty_BackgroundImage) == R"(url("http://example.com/css/a.png"))");
        CHECK(custom(page, id, "--image") == R"(url("http://example.com/css/b.png"))");
        // A value that a reference gives resolves where the reference is written.
        CHECK(resolved(page, id, PrCssProperty_MaskImage) == R"(url("http://example.com/css/m.png"))");
    }
    // A sheet given as text resolves against the document's base URL.
    CHECK(resolved(page, "c", PrCssProperty_BackgroundImage) == R"(url("http://example.com/c.png"))");
    prCssStyleSheetRelease(sheet);
}

TEST_CASE("a calculation of times computes to seconds, and delays an animation as the time does") {
    Page page("<style>@keyframes grow { from { width: 0px } to { width: 100px } }"
        "#a { --at: 30; animation: grow 100s linear paused; animation-delay: calc(var(--at) * -1s) }</style>"
        "<div id=a></div>");
    CHECK(resolved(page, "a", PrCssProperty_AnimationDelay) == "-30s");
    CHECK(px(page.box("a").width) == 30.0f);
}

TEST_CASE("a registered <resolution> is never negative: a negative one is invalid, and a calculation clamps") {
    Page page("<style>@property --r { syntax: '<resolution>'; inherits: false; initial-value: 2x }"
        "#a { --r: -1x }#b { --r: calc(-1x) }#c { --r: calc(96dpi) }</style><div id=a></div><div id=b></div>"
        "<div id=c></div>");
    CHECK(custom(page, "a", "--r") == "2dppx");
    CHECK(custom(page, "b", "--r") == "0dppx");
    CHECK(custom(page, "c", "--r") == "1dppx");
}

TEST_CASE("an empty initial-value is the initial value of a universal registration, and no other's") {
    Page page("<style>@property --any { syntax: '*'; initial-value: ; inherits: false }"
        "@property --len { syntax: '<length>'; initial-value: ; inherits: false }"
        "#a { --pair: var(--any) green; --fallback: var(--any, red); background-color: var(--pair) }"
        "#b { --len: 3px }</style><div id=a></div><div id=b></div>");
    // The value is empty, which a substitution reads as nothing, and not the guaranteed-invalid value.
    CHECK(custom(page, "a", "--fallback") == "");
    CHECK(resolved(page, "a", PrCssProperty_BackgroundColor) == "rgb(0, 128, 0)");
    // A <length> may not be empty, so the rule registers nothing and --len is an ordinary custom property.
    CHECK(custom(page, "b", "--len") == "3px");
    CHECK(custom(page, "a", "--len") == "");
}

TEST_CASE("a change to a registered custom property transitions, and what refers to it follows frame by frame") {
    Page page("<style>@property --len { syntax: '<length>'; inherits: false; initial-value: 0px }"
        "#a { transition: --len 1s linear; --len: 10px; width: var(--len) }#a.on { --len: 30px }"
        "#b { transition: all 1s linear allow-discrete; --word: a }#b.on { --word: b }</style>"
        "<div id=a></div><div id=b></div>");
    frame(page, 0);
    prDomElementSetAttribute(byId(page, "a"), "class", "on");
    prDomElementSetAttribute(byId(page, "b"), "class", "on");
    frame(page, 0);
    frame(page, 250);
    CHECK(custom(page, "a", "--len") == "15px");
    CHECK(px(page.box("a").width) == 15.0f);
    CHECK(custom(page, "b", "--word") == "a");
    CHECK(verified(page.presentation));
    frame(page, 750);
    CHECK(custom(page, "a", "--len") == "25px");
    CHECK(custom(page, "b", "--word") == "b");
    frame(page, 1000);
    CHECK(px(page.box("a").width) == 30.0f);
    CHECK_FALSE(prCssPresentationIsAnimating(page.presentation));
    CHECK(verified(page.presentation));
}

TEST_CASE("the width and height attributes of an image map to its width and height, under author rules") {
    Page page("<style>#ruled { width: 7px }</style>"
        "<img id=sized width=40 height='25.5'><img id=percent width='50%'><img id=ruled width=40>"
        "<div id=plain width=40></div>");
    CHECK(px(page.box("sized").width) == 40.0f);
    CHECK(px(page.box("sized").height) == 25.5f);
    CHECK(prLayoutWordKind(page.box("percent").width.bits) == PrLayoutWordKind_Percent);
    CHECK(px(page.box("ruled").width) == 7.0f);
    CHECK(prLayoutWordKind(page.box("plain").width.bits) != PrLayoutWordKind_Px);

    // Changing a mapped attribute restyles the element.
    PrDomElement* sized = prDomNodeGetElementById(prDomDocumentAsNode(page.document), "sized");
    prDomElementSetAttribute(sized, "width", "60");
    prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(prCssPresentationStats(page.presentation).elementsStyled == 1);
    CHECK(px(page.box("sized").width) == 60.0f);
    prDomElementRemoveAttribute(sized, "height");
    prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(prLayoutWordKind(page.box("sized").height.bits) != PrLayoutWordKind_Px);
    CHECK(verified(page.presentation));
}

TEST_CASE("invalidation reaches custom states, xml:lang, an input's type and the text that decides direction") {
    Page page("<style>#host:has(:state(--on)) { width: 1px }:lang(en) > #lang { width: 2px }"
        "input:checked + #after { width: 3px }#auto:dir(rtl) + #ruled { width: 4px }</style>"
        "<div id=host><x-custom id=custom></x-custom></div><div id=outer><div id=lang></div></div>"
        "<input id=input type=checkbox checked><div id=after></div>"
        "<div id=auto dir=auto><span id=text>abc</span></div><div id=ruled></div>");
    auto element = [&](const char* id) {
        return prDomNodeGetElementById(prDomDocumentAsNode(page.document), id);
    };
    auto update = [&]() { prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{800, 600})); };
    CHECK(px(page.box("after").width) == 3.0f);

    prDomElementSetCustomState(element("custom"), "--on", true);
    update();
    CHECK(px(page.box("host").width) == 1.0f);
    CHECK(verified(page.presentation));

    REQUIRE(prDomElementSetAttributeNs(element("outer"), "http://www.w3.org/XML/1998/namespace", "xml:lang", "en") ==
        PrStatus_Ok);
    update();
    CHECK(px(page.box("lang").width) == 2.0f);
    CHECK(verified(page.presentation));

    prDomElementSetAttribute(element("input"), "type", "text");
    update();
    CHECK(px(page.box("after").width) != 3.0f);
    CHECK(verified(page.presentation));

    prDomNodeSetTextContent(prDomElementAsNode(element("text")), "\xd7\xa2\xd7\x91\xd7\xa8\xd7\x99\xd7\xaa");
    update();
    CHECK(px(page.box("ruled").width) == 4.0f);
    CHECK(verified(page.presentation));
    // Text that keeps the direction restyles nothing that reads it, and text that changes it does.
    prDomNodeSetTextContent(prDomElementAsNode(element("text")), "\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d");
    update();
    CHECK(prCssPresentationStats(page.presentation).elementsStyled == 0);
    CHECK(verified(page.presentation));
    prDomNodeSetTextContent(prDomElementAsNode(element("text")), "abc");
    update();
    CHECK(px(page.box("ruled").width) != 4.0f);
    CHECK(verified(page.presentation));
}

TEST_CASE("an element's locale is that of the tag it declares, or its parent's, and a change restyles its subtree") {
    Page page("<html id=root lang=ja><div id=a></div><div id=b lang=en-GB><span id=c>text</span></div>"
        "<div id=d lang=''></div><div id=e lang='not a tag'></div>");
    auto element = [&](const char* id) {
        return prDomNodeGetElementById(prDomDocumentAsNode(page.document), id);
    };
    auto update = [&]() { prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{800, 600})); };
    CHECK(page.locale("a") == prLocaleFromTag("ja"));
    CHECK(page.locale("c") == prLocaleFromTag("en-GB"));
    // An empty tag is an unknown language, and so is one that does not resolve.
    CHECK(page.locale("d") == 0);
    CHECK(page.locale("e") == 0);

    // No selector reads the language, and still a change of it reaches the subtree.
    prDomElementSetAttribute(element("root"), "lang", "zh-TW");
    update();
    CHECK(page.locale("a") == prLocaleFromTag("zh-Hant"));
    CHECK(page.locale("c") == prLocaleFromTag("en-GB"));
    CHECK(verified(page.presentation));

    prDomElementRemoveAttribute(element("b"), "lang");
    update();
    CHECK(page.locale("c") == prLocaleFromTag("zh-TW"));
    CHECK(verified(page.presentation));

    // xml:lang is the language over lang.
    prDomElementSetAttribute(element("b"), "lang", "fr");
    REQUIRE(prDomElementSetAttributeNs(element("b"), "http://www.w3.org/XML/1998/namespace", "xml:lang", "ko") ==
        PrStatus_Ok);
    update();
    CHECK(page.locale("c") == prLocaleFromTag("ko"));
    CHECK(verified(page.presentation));
}

TEST_CASE("a document's default language is its content-language pragma's, or else its Content-Language header's") {
    Page page("");
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.font = page.defaultFont;
    host.shaper = page.shaper;
    PrHtmlPage* htmlPage = prHtmlPageCreate(&host);
    // The locale of the element `a` of `source`, loaded with `language` as its Content-Language header, and whether the
    // element matches :lang(ko).
    struct Answer {
        PrLocale locale;
        bool korean;
    };
    auto answer = [&]() {
        PrCssPresentation* presentation = prHtmlPagePresentation(htmlPage);
        prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
        PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(htmlPage));
        PrDomElement* a = prDomNodeGetElementById(prDomDocumentAsNode(document), "a");
        REQUIRE(a != nullptr);
        PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(a));
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        PrLayoutStyle style = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, node));
        PrLayoutFontStyle font = prLayoutFontStyleRecord(tree, style.groups[PrLayoutGroup_Font]);
        PrLayoutBoxStyle box = prLayoutBoxStyleRecord(tree, style.groups[PrLayoutGroup_Box]);
        CHECK(verified(presentation));
        PrTextFont* text = font.font != nullptr ? font.font : prLayoutTreeDefaultFont(tree);
        return Answer{prTextFontLocale(text), px(box.width) == 1.0f};
    };
    auto load = [&](const char* source, const char* language) {
        String text = format("<style>#a:lang(ko) {{ width: 1px }}</style>{}", source);
        PrHtmlResponseHeaders headers{};
        headers.contentLanguage = language != nullptr ? language : PrStringView{nullptr, 0};
        REQUIRE(prHtmlPageLoad(htmlPage, text, "about:blank", &headers) == PrStatus_Ok);
        return answer();
    };
    PrLocale ko = prLocaleFromTag("ko");
    PrLocale ja = prLocaleFromTag("ja");

    // The header's first language, if several are given.
    Answer header = load("<div id=a></div>", "ko, ja");
    CHECK(header.locale == ko);
    CHECK(header.korean);
    CHECK(load("<div id=a></div>", nullptr).locale == 0);
    // The pragma takes precedence over the header, and the element's own language over both.
    CHECK(load("<meta http-equiv=Content-Language content=' ko other'><div id=a></div>", "ja").locale == ko);
    CHECK(load("<meta http-equiv=content-language content=ko><div id=a lang=ja></div>", "zh").locale == ja);
    // A pragma of several languages sets none, and an empty lang stops the walk at unknown.
    CHECK(load("<meta http-equiv=content-language content='ko,zh'><div id=a></div>", "ja").locale == ja);
    Answer empty = load("<html lang=''><meta http-equiv=content-language content=ko><div id=a></div>", nullptr);
    CHECK(empty.locale == 0);
    CHECK(!empty.korean);

    // A pragma inserted later restyles the document.
    load("<div id=a></div>", "ja");
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(htmlPage));
    PrDomElement* meta = nullptr;
    REQUIRE(prDomElementCreate(document, "meta", nullptr, &meta) == PrStatus_Ok);
    prDomElementSetAttribute(meta, "http-equiv", "content-language");
    prDomElementSetAttribute(meta, "content", "ko");
    REQUIRE(prDomNodeAppendChild(prDomElementAsNode(prDomDocumentHead(document)), prDomElementAsNode(meta)) ==
        PrStatus_Ok);
    prDomNodeRelease(prDomElementAsNode(meta));
    Answer inserted = answer();
    CHECK(inserted.locale == ko);
    CHECK(inserted.korean);
    prHtmlPageDestroy(htmlPage);
}

TEST_CASE("an element with display none generates no box") {
    Page page("<style>#gone { display: none }</style><div id=gone><div id=child></div></div><div id=there></div>");
    CHECK(page.node("gone") == kPrLayoutNodeNone);
    CHECK(page.node("child") == kPrLayoutNodeNone);
    CHECK(page.node("there") != kPrLayoutNodeNone);
}

TEST_CASE("a border width is zero where the side has no border style") {
    Page page("<style>#a { border-width: 5px } #b { border: 5px solid }</style><div id=a></div><div id=b></div>");
    CHECK(prLayoutUnitToPx(page.box("a").border[PrRectSide_Top]) == 0.0f);
    CHECK(prLayoutUnitToPx(page.box("b").border[PrRectSide_Top]) == 5.0f);
    CHECK(page.decoration("b").borderStyle[PrRectSide_Top] == PrDrawBorderStyle_Solid);
}

TEST_CASE("the body's background is the canvas's when the root has none") {
    Page page("<html id=r><body id=b style='background-color: green'></body></html>");
    CHECK(sameColor(page.decoration("r").background, PrColor{0, 128.0f / 255, 0, 1}));
    CHECK(prColorFromColor16(page.decoration("b").background).a == 0.0f);
}

TEST_CASE("the canvas loses the body's background with the body") {
    Page page("<html id=r><body id=b style='background: red'></body></html>");
    CHECK(sameColor(page.decoration("r").background, PrColor{1, 0, 0, 1}));
    PrDomElement* body = prDomDocumentBody(page.document);
    prDomNodeRemove(prDomElementAsNode(body));
    prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(prColorFromColor16(page.decoration("r").background).a == 0.0f);
    CHECK(verified(page.presentation));
}

TEST_CASE("the body's overflow is the viewport's when the root's is visible") {
    Page page("<body id=b style='overflow: hidden; height: 50px'><div style='height: 900px'></div></body>");
    CHECK(page.box("b").overflowY == PrLayoutOverflow_Visible);
    PrLayoutScrollInfo info{};
    REQUIRE(prLayoutNodeScrollInfo(prCssPresentationTree(page.presentation), kPrLayoutNodeNone, &info));
    CHECK(info.userAxes == 0);
    CHECK(prLayoutScrollRangeToPx(info.range).bottom > 0.0f);
    Page scrolling("<html style='overflow: scroll'><body id=b style='overflow: hidden'></body></html>");
    CHECK(scrolling.box("b").overflowY == PrLayoutOverflow_Hidden);
}

TEST_CASE("an element with no border style takes no room for a border") {
    Page page("<style>body{margin:0}</style><div id=d><span id=s>x</span></div>");
    CHECK(prLayoutUnitToPx(page.box("s").border[PrRectSide_Left]) == 0.0f);
    CHECK(prLayoutUnitToPx(page.box("d").border[PrRectSide_Top]) == 0.0f);
    CHECK(double(page.bounds("d").left) == doctest::Approx(0.0));
}

TEST_CASE("line-height is of the element's own font size, a calculation computes, and the resolved value is a length") {
    Page page("<style>body { font: 20px/40px Arimo }</style><div id=pct style='font-size: 40px; line-height: 150%'>x</div>"
        "<div id=em style='font-size: 40px; line-height: 1.5em'>x</div>"
        "<div id=short style='font: 40px/150% Arimo'>x</div><div id=mixed style='line-height: calc(10% + 30px)'>x</div>"
        "<div id=num style='line-height: calc(1.5 * 2)'>x<div id=child style='font-size: 10px'>x</div></div>"
        "<div id=neg style='line-height: calc(10px - 1em)'>x</div>"
        "<div id=two style='line-height: 2'>x</div><div id=zero style='line-height: 0'>x</div>"
        "<div id=normal style='line-height: normal'>x</div>");
    CHECK(resolved(page, "pct", PrCssProperty_LineHeight) == "60px");
    CHECK(resolved(page, "em", PrCssProperty_LineHeight) == "60px");
    CHECK(resolved(page, "short", PrCssProperty_LineHeight) == "60px");
    CHECK(resolved(page, "mixed", PrCssProperty_LineHeight) == "32px");
    CHECK(page.font("num").lineHeight.bits == prLayoutLineHeightNumber(3).bits);
    CHECK(resolved(page, "num", PrCssProperty_LineHeight) == "60px");
    CHECK(resolved(page, "child", PrCssProperty_LineHeight) == "30px");
    CHECK(resolved(page, "neg", PrCssProperty_LineHeight) == "0px");
    CHECK(resolved(page, "two", PrCssProperty_LineHeight) == "40px");
    CHECK(resolved(page, "zero", PrCssProperty_LineHeight) == "0px");
    CHECK(resolved(page, "normal", PrCssProperty_LineHeight) == "normal");
    CHECK(verified(page.presentation));
}

TEST_CASE("a calculation computes clamped to the range of the value it stands for") {
    // padding takes <length-percentage [0,∞]>, and font-weight <number [1,1000]>. A grid line takes an integer that is
    // either negative or positive, so a calculation keeps the value it resolves to there.
    Page page("<style>body { font: 16px Arimo } #grid { display: grid }</style>"
        "<div id=pad style='padding-left: calc(10px - 1em); padding-right: calc(-5%)'>x</div>"
        "<div id=weight style='font-weight: calc(2000)'>x</div>"
        "<div id=grid><div id=line style='grid-column: calc(3 - sign(1em))'>x</div></div>");
    CHECK(resolved(page, "pad", PrCssProperty_PaddingLeft) == "0px");
    CHECK(resolved(page, "pad", PrCssProperty_PaddingRight) == "0px");
    CHECK(resolved(page, "weight", PrCssProperty_FontWeight) == "1000");
    CHECK(resolved(page, "line", PrCssProperty_GridColumnStart) == "2");
    CHECK(verified(page.presentation));
}

TEST_CASE("a calculation of lengths computes to the number or percentage that it resolves to") {
    Page page("<style>body { font: 16px Arimo }</style>"
        "<div id=adjust style='font-size-adjust: calc(sign(20px - 1em) * 0.5)'>x</div>"
        "<div id=mix style='font-palette: palette-mix(in srgb, dark calc(10% * sign(1em - 1px)), light)'>x</div>"
        "<div id=index style='z-index: calc(2.6)'>x</div>");
    CHECK(resolved(page, "adjust", PrCssProperty_FontSizeAdjust) == "0.5");
    CHECK(resolved(page, "mix", PrCssProperty_FontPalette) == "palette-mix(in srgb, dark 10%, light 90%)");
    CHECK(resolved(page, "index", PrCssProperty_ZIndex) == "3");
    CHECK(verified(page.presentation));
}

TEST_CASE("font-size-adjust sets the used font size of text, and leaves the computed font size alone") {
    Page page("<div id=zero style='font: 20px Arimo; font-size-adjust: 0'>x</div>"
        "<div id=none style='font: 20px Arimo'>x</div>");
    CHECK(prTextFontStyle(page.textFont("zero")).size == 0);
    CHECK(prTextFontStyle(page.textFont("none")).size == 20);
    CHECK(resolved(page, "zero", PrCssProperty_FontSize) == "20px");
}

TEST_CASE("a computed url() is absolute, and a url of a fragment alone stays local") {
    Page page("<base href='http://example.com/dir/'><div id=image style='background-image: url(a.png)'>x</div>"
        "<div id=local style='clip-path: url(#c)'>x</div>");
    CHECK(resolved(page, "image", PrCssProperty_BackgroundImage) == R"(url("http://example.com/dir/a.png"))");
    CHECK(resolved(page, "local", PrCssProperty_ClipPath) == R"(url("#c"))");
}

TEST_CASE("an image computes its colors, its gradient's position and its resolutions, and only an image's colors") {
    Page page("<base href='http://example.com/'><style>div { color: green; font-size: 10px }"
        "#a { background-image: radial-gradient(circle at right 2em bottom 10%, red 10%, currentcolor) }"
        "#b { background-image: conic-gradient(at 50% 50%, red, blue) }"
        "#c { background-image: image-set('a.png' 192dpi, linear-gradient(lime, color-mix(in srgb, red, blue)) 1x) }"
        "#d { background-image: cross-fade(url(a.png) 30%, white) }#e { content: counter(red, red) }"
        "#f { shape-outside: linear-gradient(red, blue) }#g { shape-outside: circle(at right 10px top 0px) }"
        "#h { background-image: conic-gradient(from 0.5turn at calc(25% + 25%) 50%, red 0grad 50%, blue) }"
        "#i { background-image: radial-gradient(calc(10px - 2em) 5px in hsl, red, blue) }"
        "#j { cursor: image-set('a.png' 96dpi), auto }</style>"
        "<div id=a></div><div id=b></div><div id=c></div><div id=d></div><div id=e></div><div id=f></div>"
        "<div id=g></div><div id=h></div><div id=i></div><div id=j></div>");
    CHECK(resolved(page, "a", PrCssProperty_BackgroundImage) ==
        "radial-gradient(circle at calc(100% - 20px) 90%, rgb(255, 0, 0) 10%, currentcolor)");
    // A position at the center is the default, which the computed value omits.
    CHECK(resolved(page, "b", PrCssProperty_BackgroundImage) == "conic-gradient(rgb(255, 0, 0), rgb(0, 0, 255))");
    CHECK(resolved(page, "c", PrCssProperty_BackgroundImage) == R"(image-set(url("http://example.com/a.png") 2dppx, )"
        "linear-gradient(rgb(0, 255, 0), color(srgb 0.5 0 0.5)) 1dppx)");
    CHECK(resolved(page, "d", PrCssProperty_BackgroundImage) ==
        R"(cross-fade(url("http://example.com/a.png") 30%, rgb(255, 255, 255)))");
    // An identifier that names a color is one only where an image takes a color.
    CHECK(resolved(page, "e", PrCssProperty_Content) == "counter(red, red)");
    // shape-outside takes an image, or a basic shape, which computes as a shape does.
    CHECK(resolved(page, "f", PrCssProperty_ShapeOutside) == "linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255))");
    CHECK(resolved(page, "g", PrCssProperty_ShapeOutside) == "circle(at calc(100% - 10px) 0px)");
    // An angle is in degrees, a stop with two positions is two stops, and a calculated center is still the center.
    CHECK(resolved(page, "h", PrCssProperty_BackgroundImage) ==
        "conic-gradient(from 180deg, rgb(255, 0, 0) 0deg, rgb(255, 0, 0) 50%, rgb(0, 0, 255))");
    // A radial gradient's size is not negative.
    CHECK(resolved(page, "i", PrCssProperty_BackgroundImage) ==
        "radial-gradient(0px 5px in hsl, rgb(255, 0, 0), rgb(0, 0, 255))");
    CHECK(resolved(page, "j", PrCssProperty_Cursor) == R"(image-set(url("http://example.com/a.png") 1dppx), auto)");
}

TEST_CASE("font-variant and white-space serialize from their longhands in a computed style") {
    Page page("<div id=caps style='font-variant: small-caps'>x</div><div id=pre style='white-space: pre'>x</div>");
    CHECK(resolved(page, "caps", PrCssProperty_FontVariant) == "small-caps");
    CHECK(resolved(page, "pre", PrCssProperty_WhiteSpace) == "pre");
}

TEST_CASE("the text properties measure font-relative lengths in the element's own font, not its parent's") {
    // Ahem's advances, x-height and cap height are 1em, 0.8em and 0.8em. The parent's font is Tinos, whose are
    // narrower.
    Page page("<div style='font: 20px Tinos'><div id=a style='font: 10px Ahem; text-indent: 5ch; letter-spacing: 1ch; "
        "word-spacing: 1ex; line-height: 2cap'>x</div></div>");
    PrLayoutFontStyle a = page.font("a");
    CHECK(a.textIndent.bits == prLayoutLengthPx(50).bits);
    CHECK(a.letterSpacing == 10);
    CHECK(a.wordSpacing == 8);
    CHECK(resolved(page, "a", PrCssProperty_LineHeight) == "16px");
}

TEST_CASE("lh and rlh are of the computed line height, the parent's in font-size and line-height, and zero is one") {
    Page page("<style>html { font: 16px/25px Arimo } body { font: 20px/40px Arimo }</style>"
        "<div style='line-height: 30px'><div id=px style='height: 2lh'></div>"
        "<div id=lhlh style='line-height: 2lh; height: 1lh'></div></div>"
        "<div style='line-height: 1.5'><div id=own style='font-size: 40px; height: 1lh'></div></div>"
        "<div style='font-size: 10px; line-height: 3'><div id=fs style='font-size: 1lh'>x</div></div>"
        "<div style='line-height: 0'><div id=zero style='height: 1lh'></div>"
        "<div id=sum style='height: calc(1lh + 10px)'></div><div id=zfs style='font-size: 1lh'>x</div></div>"
        "<div id=rlh style='height: 2rlh'></div>");
    CHECK(resolved(page, "px", PrCssProperty_Height) == "60px");
    CHECK(resolved(page, "lhlh", PrCssProperty_LineHeight) == "60px");
    CHECK(resolved(page, "lhlh", PrCssProperty_Height) == "60px");
    CHECK(resolved(page, "own", PrCssProperty_Height) == "60px");
    CHECK(resolved(page, "fs", PrCssProperty_FontSize) == "30px");
    CHECK(resolved(page, "zero", PrCssProperty_Height) == "0px");
    CHECK(resolved(page, "sum", PrCssProperty_Height) == "10px");
    CHECK(resolved(page, "zfs", PrCssProperty_FontSize) == "0px");
    CHECK(resolved(page, "rlh", PrCssProperty_Height) == "50px");
    // The root's line height reaches every rlh, in the same way that its font size reaches every rem.
    prDomElementSetAttribute(prDomDocumentElement(page.document), "style", "line-height: 10px");
    update(page);
    CHECK(resolved(page, "rlh", PrCssProperty_Height) == "20px");
    // A line height of zero, and back, recomputes the lengths in lh.
    prDomElementSetAttribute(byId(page, "zero"), "style", "height: 1lh; line-height: 5px");
    update(page);
    CHECK(resolved(page, "zero", PrCssProperty_Height) == "5px");
}

TEST_CASE("the root's own rem and rlh are of its font size and line height past them, and of the initial font in them") {
    Page page("<style>@keyframes indent { from, to { text-indent: 2rem } }"
        "html { font-size: calc(1rem + 24px); line-height: 2rlh; text-indent: 1rem }"
        "html.moving { font-size: 30px; animation: indent 1s paused }</style>"
        "<div id=child></div><div id=rlh style='text-indent: 1rlh'></div>");
    PrDomElement* root = prDomDocumentElement(page.document);
    prDomElementSetAttribute(root, "id", "root");
    update(page);
    // The initial font's 16px and its normal line height, 1.2em, in font-size and line-height.
    CHECK(resolved(page, "root", PrCssProperty_FontSize) == "40px");
    CHECK(resolved(page, "root", PrCssProperty_LineHeight) == "38.4px");
    // The root's own, past them, and inherited as computed.
    CHECK(resolved(page, "root", PrCssProperty_TextIndent) == "40px");
    CHECK(resolved(page, "child", PrCssProperty_TextIndent) == "40px");
    CHECK(resolved(page, "rlh", PrCssProperty_TextIndent) == "38.4px");
    // A keyframe's, alike, of the font size it changes to.
    prDomElementSetAttribute(root, "class", "moving");
    update(page);
    CHECK(resolved(page, "root", PrCssProperty_TextIndent) == "60px");
}

TEST_CASE("text-align is a shorthand of text-align-all and text-align-last, and match-parent reads the parent") {
    Page page("<style>.rtl { direction: rtl; text-align-all: start; text-align-last: center }</style>"
        "<div id=reset style='text-align-last: right; text-align: center'></div>"
        "<div id=all style='text-align: justify-all'></div>"
        "<div class=rtl><div id=match style='direction: ltr; text-align: match-parent'></div>"
        "<div id=last style='direction: ltr; text-align-last: match-parent'></div></div>"
        "<div style='text-align: center'><div id=center style='text-align: match-parent'></div></div>"
        "<div style='direction: rtl; text-align-last: end'><div id=end style='text-align-last: match-parent'>"
        "</div></div>");
    CHECK(resolved(page, "reset", PrCssProperty_TextAlignLast) == "auto");
    CHECK(resolved(page, "reset", PrCssProperty_TextAlign) == "center");
    CHECK(resolved(page, "all", PrCssProperty_TextAlignAll) == "justify");
    CHECK(resolved(page, "all", PrCssProperty_TextAlign) == "justify-all");
    CHECK(resolved(page, "match", PrCssProperty_TextAlignAll) == "right");
    CHECK(resolved(page, "match", PrCssProperty_TextAlignLast) == "center");
    CHECK(resolved(page, "last", PrCssProperty_TextAlignLast) == "center");
    CHECK(resolved(page, "center", PrCssProperty_TextAlignAll) == "center");
    CHECK(resolved(page, "end", PrCssProperty_TextAlignLast) == "left");
    CHECK(page.font("match").textAlign == PrLayoutTextAlign_Right);
    CHECK(page.font("all").textAlignLast == PrLayoutTextAlign_Justify);
    // The root's match-parent is start, for each longhand.
    Page root("<html id=r style='text-align-all: center; text-align-last: match-parent'><body></body></html>");
    CHECK(resolved(root, "r", PrCssProperty_TextAlignLast) == "start");
    CHECK(verified(page.presentation));
}

TEST_CASE("the root's used writing mode and direction are the body's, the principal writing mode") {
    Page page("<html id=r style='writing-mode: horizontal-tb'><body id=b style='writing-mode: vertical-rl; "
        "direction: rtl'><p id=p>x</p></body></html>");
    CHECK(page.font("r").writingMode == PrLayoutWritingMode_VerticalRl);
    CHECK(page.font("r").direction == PrTextDirection_Rtl);
    CHECK(page.font("b").writingMode == PrLayoutWritingMode_VerticalRl);
    // The root's computed values are its own, which its children would inherit.
    CHECK(resolved(page, "r", PrCssProperty_WritingMode) == "horizontal-tb");
    CHECK(verified(page.presentation));
}

TEST_CASE("containment on the root or the body keeps the body's writing mode and overflow from the root") {
    const char* const ons[] = {"r", "b"};
    for (const char* on : ons) {
        CAPTURE(on);
        String markup = format("<html id=r{}><body id=b style='writing-mode: vertical-rl; overflow: hidden{}><p>x</p></body></html>",
            on[0] == 'r' ? " style='contain: layout'" : "", on[0] == 'b' ? "; contain: paint'" : "'");
        Page page(markup);
        CHECK(page.font("r").writingMode == PrLayoutWritingMode_HorizontalTb);
        CHECK(page.box("b").overflowX == PrLayoutOverflow_Hidden);
        CHECK(verified(page.presentation));
    }
    // content-visibility and container-type contain too.
    Page visibility("<html id=r><body id=b style='writing-mode: vertical-rl; content-visibility: auto'></body></html>");
    CHECK(visibility.font("r").writingMode == PrLayoutWritingMode_HorizontalTb);
    Page container("<html id=r><body id=b style='writing-mode: vertical-rl; container-type: size'></body></html>");
    CHECK(container.font("r").writingMode == PrLayoutWritingMode_HorizontalTb);
}

TEST_CASE("paint containment reaches layout as itself, which clips, and leaves overflow as computed") {
    Page page("<div id=d style='contain: paint'></div><div id=s style='contain: strict; overflow-y: scroll'></div>");
    CHECK(page.box("d").containPaint);
    CHECK(page.box("d").overflowX == PrLayoutOverflow_Visible);
    CHECK(page.box("d").overflowY == PrLayoutOverflow_Visible);
    CHECK(page.box("s").containPaint);
    CHECK(page.box("s").containLayout);
    CHECK(page.box("s").overflowY == PrLayoutOverflow_Scroll);
}

TEST_CASE("writing-mode, text-orientation, dominant-baseline and unicode-bidi reach layout") {
    Page page("<div id=s style='writing-mode: sideways-lr'></div>"
        "<div id=u style='writing-mode: vertical-lr; text-orientation: upright; dominant-baseline: central'>"
        "</div><span id=o style='unicode-bidi: bidi-override'></span>");
    CHECK(page.font("s").writingMode == PrLayoutWritingMode_SidewaysLr);
    CHECK(page.font("u").textOrientation == PrLayoutTextOrientation_Upright);
    CHECK(page.font("u").dominantBaseline == PrLayoutDominantBaseline_Central);
    CHECK(page.box("o").unicodeBidi == PrTextBidi_BidiOverride);
}

TEST_CASE("text-wrap-style reaches layout, inherited, avoid-short-last-line as pretty and stable as auto") {
    Page page("<div id=b style='text-wrap: balance'><span id=in></span></div>"
        "<div id=p style='text-wrap-style: pretty'></div><div id=a style='text-wrap-style: avoid-short-last-line'></div>"
        "<div id=s style='text-wrap: stable'></div><div id=d></div>");
    CHECK(page.font("b").textWrapStyle == PrLayoutTextWrapStyle_Balance);
    CHECK(page.font("b").textWrapMode == PrLayoutTextWrapMode_Wrap);
    CHECK(page.font("in").textWrapStyle == PrLayoutTextWrapStyle_Balance);
    CHECK(page.font("p").textWrapStyle == PrLayoutTextWrapStyle_Pretty);
    CHECK(page.font("a").textWrapStyle == PrLayoutTextWrapStyle_Pretty);
    CHECK(page.font("s").textWrapStyle == PrLayoutTextWrapStyle_Auto);
    CHECK(page.font("d").textWrapStyle == PrLayoutTextWrapStyle_Auto);
}

TEST_CASE("text-align: match-parent takes each parent's direction, among elements that match the same rules") {
    // Both lists have the same text group, and differ only in direction, in the font group.
    Page page("<style>.rtl { direction: rtl }</style><ol><li id=a>x</li><li id=b>x</li></ol>"
        "<ul class=rtl><li id=c>x</li><li id=d>x</li></ul>");
    CHECK(page.font("a").textAlign == PrLayoutTextAlign_Left);
    CHECK(page.font("b").textAlign == PrLayoutTextAlign_Left);
    CHECK(page.font("c").textAlign == PrLayoutTextAlign_Right);
    CHECK(page.font("d").textAlign == PrLayoutTextAlign_Right);
}

TEST_CASE("line-clamp sets continue, max-lines and block-ellipsis, which reach layout") {
    Page page("<div id=a style='line-clamp: 3'></div><div id=b style='line-clamp: 2 auto \"--\"'></div>"
        "<div id=c style='line-clamp: none'></div><div id=d style='continue: discard; max-lines: 4'></div>"
        "<div id=e style='-webkit-line-clamp: 2'></div><div id=f></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    PrLayoutBoxStyle a = page.box("a");
    CHECK(a.continueMode == PrLayoutContinue_Collapse);
    CHECK(a.maxLines == 3);
    CHECK(a.maxLinesAuto == 0);
    CHECK(prLayoutStringText(tree, page.font("a").blockEllipsis) == "\u2026");
    PrLayoutBoxStyle b = page.box("b");
    CHECK(b.maxLines == 2);
    CHECK(b.maxLinesAuto == 1);
    CHECK(prLayoutStringText(tree, page.font("b").blockEllipsis) == "--");
    CHECK(page.box("c").continueMode == PrLayoutContinue_Normal);
    CHECK(page.font("c").blockEllipsis == kPrLayoutStringNone);
    CHECK(page.box("d").continueMode == PrLayoutContinue_Discard);
    CHECK(page.box("d").maxLines == 4);
    // -webkit-legacy clamps only a legacy box.
    CHECK(page.box("e").continueMode == PrLayoutContinue_Normal);
    CHECK(page.box("f").continueMode == PrLayoutContinue_Normal);
}

TEST_CASE("line-clamp shows the lines before the clamp point, which size the box") {
    Page page("<div id=a style='width: 50px; font: 10px/10px Ahem; line-clamp: 2'>aa bb cc dd ee ff</div>"
        "<div id=b style='width: 50px; font: 10px/10px Ahem'>aa bb cc dd ee ff</div>");
    CHECK(prRectHeight(page.bounds("a")) == 20);
    CHECK(prRectHeight(page.bounds("b")) == 30);
}

TEST_CASE("a vertical legacy box with -webkit-line-clamp is a flow root that clamps its lines") {
    Page page("<div id=a style='display: -webkit-box; -webkit-box-orient: vertical; -webkit-line-clamp: 2; "
        "width: 50px; font: 10px/10px Ahem'>aa bb cc dd ee ff</div>"
        "<span id=b style='display: -webkit-inline-box; -webkit-box-orient: vertical; -webkit-line-clamp: 1'></span>"
        "<div id=c style='display: -webkit-box; -webkit-line-clamp: 2'></div>"
        "<div id=d style='display: -webkit-box; -webkit-box-orient: block-axis; -webkit-line-clamp: 2'></div>");
    CHECK(page.box("a").display == PrLayoutDisplay_FlowRoot);
    CHECK(page.box("a").continueMode == PrLayoutContinue_Collapse);
    CHECK(prRectHeight(page.bounds("a")) == 20);
    CHECK(page.box("b").display == PrLayoutDisplay_InlineBlock);
    // A horizontal legacy box does not clamp.
    CHECK(page.box("c").display == PrLayoutDisplay_Flex);
    CHECK(page.box("c").continueMode == PrLayoutContinue_Normal);
    // The block axis is vertical in a horizontal writing mode.
    CHECK(page.box("d").display == PrLayoutDisplay_FlowRoot);
}

TEST_CASE("a parent that becomes or stops being a legacy box restyles its children as its items") {
    Page page("<div id=box style='display: flex'><div id=item style='-webkit-box-flex: 3'>x</div></div>");
    CHECK(page.flex("item").grow == 0);
    prDomElementSetAttribute(byId(page, "box"), "style", "display: -webkit-box");
    prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(verified(page.presentation));
    CHECK(page.flex("item").grow == 3);
    CHECK(page.box("item").minWidth.bits == prLayoutLengthPx(0).bits);
    prDomElementSetAttribute(byId(page, "box"), "style", "display: flex");
    prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(verified(page.presentation));
    CHECK(page.flex("item").grow == 0);
    CHECK(page.box("item").minWidth.bits == prLayoutLengthAuto().bits);
}

TEST_CASE("a legacy box lays out as a flex container that its -webkit-box properties describe") {
    Page page("<div id=box style='display: -webkit-box; -webkit-box-orient: vertical; -webkit-box-direction: reverse; "
        "-webkit-box-pack: justify; -webkit-box-align: center; flex-direction: row; flex-wrap: wrap; gap: 5px'>"
        "<div id=item style='-webkit-box-flex: 2; -webkit-box-ordinal-group: 3; flex: 1 1 10px; order: 7'></div>"
        "</div><span id=inline style='display: -webkit-inline-box'></span><div id=plain style='flex: 1 1 10px'></div>");
    PrLayoutFlexStyle box = page.flex("box");
    CHECK(page.box("box").display == PrLayoutDisplay_Flex);
    CHECK(box.direction == PrLayoutFlexDirection_ColumnReverse);
    CHECK(box.wrap == PrLayoutFlexWrap_NoWrap);
    CHECK(box.justifyContent == PrLayoutAlignment_SpaceBetween);
    CHECK(box.alignItems == PrLayoutAlignment_Center);
    CHECK(box.rowGap.bits == prLayoutLengthNormal().bits);
    PrLayoutFlexStyle item = page.flex("item");
    CHECK(item.grow == 2);
    CHECK(item.shrink == 2);
    CHECK(item.basis.bits == prLayoutLengthAuto().bits);
    CHECK(item.order == 3);
    // An item has no automatic minimum size.
    CHECK(page.box("item").minWidth.bits == prLayoutLengthPx(0).bits);
    CHECK(page.box("item").minHeight.bits == prLayoutLengthPx(0).bits);
    CHECK(page.box("inline").display == PrLayoutDisplay_InlineFlex);
    CHECK(page.flex("plain").grow == 1);
    // A fieldset lays a legacy box out as flow, whose children are not its items: they keep their own display and flex
    // properties.
    Page fieldset("<fieldset id=f style='display: -webkit-box'><div id=c style='height: 10px'></div>"
        "<span id=s style='-webkit-box-flex: 2'>x</span></fieldset>");
    CHECK(fieldset.box("f").display == PrLayoutDisplay_Block);
    CHECK(prRectWidth(fieldset.bounds("c")) > 700);
    CHECK(fieldset.box("s").display == PrLayoutDisplay_Inline);
    CHECK(fieldset.flex("s").grow == 0);
    CHECK(page.box("plain").minWidth.bits == prLayoutLengthAuto().bits);
}

TEST_CASE("the hyphenation properties reach layout, inherited, with their limits clamped") {
    Page page("<div id=a style='hyphens: auto; hyphenate-limit-chars: 6 2 3; hyphenate-limit-lines: 2; "
        "hyphenate-limit-last: always; hyphenate-limit-zone: 8px; hyphenate-character: \"=\"'><span id=in></span></div>"
        "<div id=b style='hyphens: none; hyphenate-limit-chars: 5 2; hyphenate-limit-last: column; "
        "hyphenate-limit-zone: 10%'></div><div id=c style='hyphenate-limit-chars: auto 0 300'></div><div id=d></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    PrLayoutFontStyle a = page.font("a");
    CHECK(a.hyphens == PrTextHyphens_Auto);
    CHECK(a.hyphenLimits.word == 6);
    CHECK(a.hyphenLimits.before == 2);
    CHECK(a.hyphenLimits.after == 3);
    CHECK(a.hyphenateLimitLines == 2);
    CHECK(a.hyphenateLimitLast == PrLayoutHyphenateLast_Always);
    CHECK(a.hyphenateLimitZone.bits == prLayoutLengthPx(8).bits);
    CHECK(prLayoutStringText(tree, a.hyphenateCharacter) == "=");
    CHECK(page.font("in").hyphens == PrTextHyphens_Auto);
    CHECK(page.font("in").hyphenateCharacter == a.hyphenateCharacter);
    PrLayoutFontStyle b = page.font("b");
    CHECK(b.hyphens == PrTextHyphens_None);
    CHECK(b.hyphenLimits.after == 2);
    CHECK(b.hyphenateLimitLast == PrLayoutHyphenateLast_Column);
    CHECK(b.hyphenateLimitZone.bits == prLayoutLengthPercent(10).bits);
    PrLayoutFontStyle c = page.font("c");
    CHECK(c.hyphenLimits.word == 0);
    CHECK(c.hyphenLimits.before == 1);
    CHECK(c.hyphenLimits.after == 255);
    // The initial values: manual hyphens, no limits, and the font's hyphen.
    PrLayoutFontStyle d = page.font("d");
    CHECK(d.hyphens == PrTextHyphens_Manual);
    CHECK(d.hyphenLimits.word == 0);
    CHECK(d.hyphenateLimitLines == 255);
    CHECK(d.hyphenateLimitLast == PrLayoutHyphenateLast_None);
    CHECK(d.hyphenateLimitZone.bits == prLayoutLengthPx(0).bits);
    CHECK(d.hyphenateCharacter == kPrLayoutStringNone);
}

TEST_CASE("text whose hyphens are auto breaks its lines at the opportunities of its language, as its limits allow") {
    // Every Ahem glyph, the hyphen too, is an em square, 10px here, and a line is 10px high. `hyphenation` hyphenates
    // as hy-phen-ation in English.
    auto height = [](const char* style, const char* text) {
        String html("<div id=d lang=en style='font: 10px/10px Ahem; ");
        html.append(style);
        html.append("'>");
        html.append(text);
        html.append("</div>");
        Page page(html);
        PrRect bounds = page.bounds("d");
        return int(bounds.bottom - bounds.top + 0.5f);
    };
    // `hyphen-` fills a line of 7, and `ation` takes the next.
    CHECK(height("width: 70px; hyphens: auto", "hyphenation") == 20);
    CHECK(height("width: 70px", "hyphenation") == 10);
    CHECK(height("width: 70px; hyphens: auto; hyphenate-limit-chars: 12", "hyphenation") == 10);
    // A hyphen of two characters leaves room for `hy==` and `phen==`.
    CHECK(height("width: 70px; hyphens: auto; hyphenate-character: \"==\"", "hyphenation") == 30);
    // In a line of 6, `hy-` and `phen-`, or with an empty hyphenate character, which shows nothing, `hyphen`.
    CHECK(height("width: 60px; hyphens: auto", "hyphenation") == 30);
    CHECK(height("width: 60px; hyphens: auto; hyphenate-character: \"\"", "hyphenation") == 20);
    // In a line of 9: `hyphen-`, `ation hy-`, `phenation`. With a line in a row at most, the second ends at the space.
    CHECK(height("width: 90px; hyphens: auto", "hyphenation hyphenation") == 30);
    CHECK(height("width: 90px; hyphens: auto; hyphenate-limit-lines: 1", "hyphenation hyphenation") == 40);
    // `a hyphen-` leaves `ation` for the last line. The last full line may not end in a hyphen, so `a` ends it, and
    // `hyphenation`, which fits on no line, hyphenates still.
    CHECK(height("width: 90px; hyphens: auto", "a hyphenation") == 20);
    CHECK(height("width: 90px; hyphens: auto; hyphenate-limit-last: always", "a hyphenation") == 30);
    // `a` leaves 80px of the line unfilled, which a zone of 81px holds and one of 70px does not.
    CHECK(height("width: 90px; hyphens: auto; hyphenate-limit-zone: 90%", "a hyphenation") == 30);
    CHECK(height("width: 90px; hyphens: auto; hyphenate-limit-zone: 70px", "a hyphenation") == 20);
    // The min-content width breaks at each opportunity: `phen-` and `ation` are the widest pieces.
    CHECK(height("width: min-content; hyphens: auto", "hyphenation") == 30);
}

TEST_CASE("glyph-orientation-vertical is a shorthand of text-orientation") {
    // Its angles and numbers are values, not keywords: 0.0 is 0, and 100grad is 90deg.
    Page page("<div id=a style='glyph-orientation-vertical: 0deg'></div><div id=b style='glyph-orientation-vertical: 90'></div>"
        "<div id=c style='text-orientation: upright; glyph-orientation-vertical: auto'></div>"
        "<div id=d style='glyph-orientation-vertical: 45deg'></div><div id=e style='glyph-orientation-vertical: 0.0'></div>"
        "<div id=f style='glyph-orientation-vertical: 100grad'></div><div id=g style='glyph-orientation-vertical: 0px'></div>");
    CHECK(resolved(page, "a", PrCssProperty_TextOrientation) == "upright");
    CHECK(resolved(page, "a", PrCssProperty_GlyphOrientationVertical) == "0deg");
    CHECK(resolved(page, "b", PrCssProperty_TextOrientation) == "sideways");
    CHECK(resolved(page, "b", PrCssProperty_GlyphOrientationVertical) == "90deg");
    CHECK(resolved(page, "c", PrCssProperty_TextOrientation) == "mixed");
    CHECK(resolved(page, "d", PrCssProperty_TextOrientation) == "mixed");
    CHECK(resolved(page, "e", PrCssProperty_TextOrientation) == "upright");
    CHECK(resolved(page, "f", PrCssProperty_TextOrientation) == "sideways");
    CHECK(resolved(page, "g", PrCssProperty_TextOrientation) == "mixed");
}

TEST_CASE("the user agent sheet isolates blocks, bdi and dir, overrides bdo, and sets pre dir=auto as plaintext") {
    Page page("<div id=d></div><p id=p></p><span id=s></span><bdi id=i></bdi><span id=dir dir=rtl></span>"
        "<bdo id=o dir=rtl></bdo><pre id=pre dir=auto></pre><pre id=plain></pre>");
    CHECK(page.box("d").unicodeBidi == PrTextBidi_Isolate);
    CHECK(page.box("p").unicodeBidi == PrTextBidi_Isolate);
    CHECK(page.box("s").unicodeBidi == PrTextBidi_Normal);
    CHECK(page.box("i").unicodeBidi == PrTextBidi_Isolate);
    CHECK(page.box("dir").unicodeBidi == PrTextBidi_Isolate);
    CHECK(page.box("o").unicodeBidi == PrTextBidi_IsolateOverride);
    CHECK(page.box("pre").unicodeBidi == PrTextBidi_Plaintext);
    CHECK(page.box("plain").unicodeBidi == PrTextBidi_Isolate);
}

TEST_CASE("scrollLeft and scrollTop are below zero from a right or bottom scroll origin") {
    Page page("<style>.s { width: 100px; height: 50px; overflow: scroll } .w { width: 300px; height: 10px }"
        " .t { width: 10px; height: 300px }</style><div id=rtl class=s style='direction: rtl'><div class=w></div></div>"
        "<div id=vrl class=s style='writing-mode: vertical-rl'><div class=w></div></div>"
        "<div id=up class=s style='writing-mode: vertical-rl; direction: rtl'><div class=t></div></div>");
    const char* const ids[] = {"rtl", "vrl"};
    for (const char* id : ids) {
        CAPTURE(id);
        PrDomElement* element = byId(page, id);
        CHECK(prCssElementScrollLeft(element) == 0);
        CHECK(prCssElementScrollWidth(element) == 300);
        prCssElementSetScrollLeft(element, -1e6);
        CHECK(prCssElementScrollLeft(element) == -200);
        prCssElementSetScrollLeft(element, 50);
        CHECK(prCssElementScrollLeft(element) == 0);
    }
    PrDomElement* up = byId(page, "up");
    CHECK(prCssElementScrollHeight(up) == 300);
    prCssElementSetScrollTop(up, -1e6);
    CHECK(prCssElementScrollTop(up) == -250);
    CHECK(verified(page.presentation));
}

TEST_CASE("scrollWidth and scrollHeight are a box's scrolling area, whether or not it scrolls") {
    Page page("<style>body { margin: 0 } .w { width: 90px; border: 10px solid } .i { margin: -10px; width: 100px;"
        " height: 100px } .c { width: 100px; height: 101px } .k { width: 200px; height: 201px }"
        " .t { height: 200px; overflow: hidden; font-size: 100px } .t div { height: 200px } .t p { height: 1px }"
        "</style><div id=visible class=w><div class=i></div></div>"
        "<div id=hidden class=w style='overflow: hidden'><div class=i></div></div>"
        "<div id=clip class=c style='overflow: clip'><div class=k></div></div>"
        "<div id=scroller class=t><div><div></div><p></p></div></div>");
    // A child that reaches the padding box's far edges adds nothing, and a scroll container's own border is not
    // scrolled to.
    const char* const ids[] = {"visible", "hidden"};
    for (const char* id : ids) {
        CAPTURE(id);
        CHECK(prCssElementScrollWidth(byId(page, id)) == 90);
        CHECK(prCssElementScrollHeight(byId(page, id)) == 90);
    }
    // A box that clips reports what it clips.
    CHECK(prCssElementScrollWidth(byId(page, "clip")) == 200);
    CHECK(prCssElementScrollHeight(byId(page, "clip")) == 201);
    // A paragraph past the end of the box that holds it is scrolled to, but not its block-end margin, as in browsers:
    // 200 of filler, 100 of margin and 1 of paragraph.
    CHECK(prCssElementScrollHeight(byId(page, "scroller")) == 301);
    CHECK(verified(page.presentation));
}

TEST_CASE("elements that match the same rules under the same inherited style take one computed style") {
    Page page("<style>.card { color: green; --gap: 4px } .card p { margin-top: var(--gap) }</style>"
        "<div id=a class=card><p id=pa>a</p></div><div id=b class=card><p id=pb>b</p></div>");
    CHECK(verified(page.presentation));
    // The second card and its paragraph reuse the styles computed for the first card and its paragraph.
    CHECK(page.loaded.elementsStyledCached >= 2);
    CHECK(resolved(page, "pb", PrCssProperty_MarginTop) == "4px");
    CHECK(resolved(page, "pb", PrCssProperty_Color) == "rgb(0, 128, 0)");

    // A class toggled back and forth takes the style it had.
    prDomElementSetAttribute(byId(page, "b"), "class", "other");
    update(page);
    CHECK(resolved(page, "pb", PrCssProperty_MarginTop) == "16px");
    prDomElementSetAttribute(byId(page, "b"), "class", "card");
    CHECK(update(page).elementsStyledCached == 2);
    CHECK(resolved(page, "pb", PrCssProperty_MarginTop) == "4px");
}

TEST_CASE("an element restyled from the same inputs keeps its style, however many styles came between") {
    // The root declares custom properties, which are costly to compute again. Hundreds of distinct styles follow it,
    // more than the matched properties cache holds.
    String markup = "<style>:root { --a: 1px; --b: 2px } :root[data-mode=dark] { --b: 3px } p { margin-top: var(--a) }";
    for (uint32_t i = 0; i < 400; ++i)
        formatTo(markup, ".c{} {{ padding-top: {}px }}", i, i);
    markup.append("</style>");
    for (uint32_t i = 0; i < 400; ++i)
        formatTo(markup, "<p class=c{}>p</p>", i);
    markup.append("<p id=last>p</p>");
    Page page(markup);
    CHECK(verified(page.presentation));
    // An attribute that a selector reads, set to a value that it does not match, restyles the root alone, which takes
    // the style it had.
    PrDomElement* root = prDomDocumentElement(page.document);
    prDomElementSetAttribute(root, "data-mode", "light");
    PrCssPresentationStats stats = update(page);
    CHECK(stats.elementsStyled == 1);
    CHECK(stats.elementsStyledCached == 1);
    CHECK(resolved(page, "last", PrCssProperty_MarginTop) == "1px");
    CHECK(verified(page.presentation));
    // A change to what it declares computes it again.
    prDomElementSetAttribute(root, "style", "--a: 7px");
    update(page);
    CHECK(resolved(page, "last", PrCssProperty_MarginTop) == "7px");
    CHECK(verified(page.presentation));
}

TEST_CASE("a kept style is not taken where what it was computed from differs") {
    Page page("<style>.big { font-size: 20px; --gap: 1px } .c { margin-top: 1em; padding-top: var(--gap, 3px) }</style>"
        "<div id=a class=big><p id=pa class=c>a</p></div><div id=b><p id=pb class=c>b</p></div>"
        "<p id=s class=c style='color: red'>s</p><p id=t class=c>t</p>");
    CHECK(verified(page.presentation));
    // Under a parent of another font size and other custom properties.
    CHECK(resolved(page, "pa", PrCssProperty_MarginTop) == "20px");
    CHECK(resolved(page, "pb", PrCssProperty_MarginTop) == "16px");
    CHECK(resolved(page, "pa", PrCssProperty_PaddingTop) == "1px");
    CHECK(resolved(page, "pb", PrCssProperty_PaddingTop) == "3px");
    // With declarations of its own, which change in place.
    CHECK(resolved(page, "s", PrCssProperty_Color) == "rgb(255, 0, 0)");
    CHECK(resolved(page, "t", PrCssProperty_Color) == "rgb(0, 0, 0)");
    prDomElementSetAttribute(byId(page, "s"), "style", "color: blue");
    update(page);
    CHECK(resolved(page, "s", PrCssProperty_Color) == "rgb(0, 0, 255)");
}

TEST_CASE("a change to a rule's declarations reaches the elements whose styles were kept") {
    Page page("<style>.c { color: green }</style><p id=a class=c>a</p><p id=b class=c>b</p>");
    CHECK(verified(page.presentation));
    PrCssStyleSheet* sheet = prCssStyleSheetListStyleSheetAt(prCssDocumentStyleSheets(page.document), 0);
    REQUIRE(sheet != nullptr);
    PrCssRule* rule = prCssRuleListRuleAt(prCssStyleSheetCssRules(sheet), 0);
    PrCssDeclarationName color = prCssDeclarationNameFromProperty(PrCssProperty_Color);
    prCssStyleDeclarationSetProperty(prCssStylePropertiesAsCssStyleDeclaration(
        prCssStyleRuleStyle(prCssStyleRuleQuery(rule))), &color, "blue", false);
    update(page);
    CHECK(resolved(page, "a", PrCssProperty_Color) == "rgb(0, 0, 255)");
    CHECK(resolved(page, "b", PrCssProperty_Color) == "rgb(0, 0, 255)");
}

TEST_CASE("a change only its parent's style makes restyles an element from what it matched, and one of its own matches") {
    Page page("<style>:root { --c: red } p { color: var(--c) } .x p { margin-top: 3px } .x p.y { margin-top: 5px }"
        "</style><div class=x><p id=p>p</p><p id=q>q</p></div>");
    CHECK(verified(page.presentation));
    PrDomElement* root = prDomDocumentElement(page.document);
    prDomElementSetAttribute(root, "style", "--c: blue");
    update(page);
    CHECK(resolved(page, "p", PrCssProperty_Color) == "rgb(0, 0, 255)");
    CHECK(resolved(page, "p", PrCssProperty_MarginTop) == "3px");
    // The same update restyles one paragraph for its parent and for its own class.
    prDomElementSetAttribute(root, "style", "--c: green");
    prDomElementSetAttribute(byId(page, "q"), "class", "y");
    update(page);
    CHECK(resolved(page, "p", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolved(page, "q", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolved(page, "p", PrCssProperty_MarginTop) == "3px");
    CHECK(resolved(page, "q", PrCssProperty_MarginTop) == "5px");
    // A class on an ancestor that changes what its descendants match.
    prDomElementSetAttribute(root, "style", "--c: blue");
    prDomElementSetAttribute(prDomNodeParentElement(prDomElementAsNode(byId(page, "p"))), "class", "");
    update(page);
    CHECK(resolved(page, "p", PrCssProperty_MarginTop) == "16px");
    CHECK(resolved(page, "q", PrCssProperty_Color) == "rgb(0, 0, 255)");
}

TEST_CASE("a selector's ancestors are matched through their ids, classes and types, and only those that carry them") {
    Page page("<style>#r .a > section.b em { color: green } .x span { color: blue } .y + div em { color: red }</style>"
        "<div id=r><div class=a><section class=b><p><em id=yes>e</em></p></section></div>"
        "<div class=a><div class=b><em id=type>e</em></div></div><section class=b><em id=child>e</em></section></div>"
        "<div id=other class=a><section class=b><em id=root>e</em></section></div>"
        "<div id=late><span id=s>s</span></div><p class=y></p><div><em id=sibling>e</em></div>");
    CHECK(verified(page.presentation));
    CHECK(resolved(page, "yes", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolved(page, "type", PrCssProperty_Color) == "rgb(0, 0, 0)");
    CHECK(resolved(page, "child", PrCssProperty_Color) == "rgb(0, 0, 0)");
    CHECK(resolved(page, "root", PrCssProperty_Color) == "rgb(0, 0, 0)");
    // A sibling combinator leaves the ancestors beyond it to the match.
    CHECK(resolved(page, "sibling", PrCssProperty_Color) == "rgb(255, 0, 0)");
    // An ancestor that gains a class.
    CHECK(resolved(page, "s", PrCssProperty_Color) == "rgb(0, 0, 0)");
    prDomElementSetAttribute(byId(page, "late"), "class", "x");
    update(page);
    CHECK(resolved(page, "s", PrCssProperty_Color) == "rgb(0, 0, 255)");
}

TEST_CASE("flow-root and inline-block reach layout in their legacy and two-keyword forms, with used sizes") {
    Page page("<style>body { margin: 0 } #fr { display: flow-root } #fr2 { display: block flow-root }"
        "#ib { display: inline-block; width: 30px; height: 10px } #ib2 { display: inline flow-root }</style>"
        "<div id=fr><p>x</p></div><div id=fr2></div><span id=ib></span><span id=ib2>x</span><span id=s>x</span>");
    CHECK(page.box("fr").display == PrLayoutDisplay_FlowRoot);
    CHECK(page.box("fr2").display == PrLayoutDisplay_FlowRoot);
    CHECK(page.box("ib").display == PrLayoutDisplay_InlineBlock);
    CHECK(page.box("ib2").display == PrLayoutDisplay_InlineBlock);
    CHECK(resolved(page, "fr2", PrCssProperty_Display) == "flow-root");
    CHECK(resolved(page, "ib2", PrCssProperty_Display) == "inline-block");
    // The flow-root holds its paragraph's margins: 16px above and below a line.
    CHECK(page.bounds("fr").top == 0.0f);
    CHECK(resolved(page, "fr", PrCssProperty_Width) == "800px");
    CHECK(page.bounds("fr").bottom - page.bounds("fr").top > 32.0f);
    CHECK(resolved(page, "ib", PrCssProperty_Width) == "30px");
    CHECK(resolved(page, "ib", PrCssProperty_Height) == "10px");
    // An inline box's sizes are its computed values.
    CHECK(resolved(page, "s", PrCssProperty_Width) == "auto");
    CHECK(verified(page.presentation));
}

TEST_CASE("resolved sizes take the padding layout resolved against the containing block, through inline wrappers") {
    // The containing block is 200px wide inside its own padding and border, which percentages do not read, and the
    // inline wrappers around each box are no containing blocks: 10% is 20px on every side, and 5% is 10px.
    Page page("<style>body { margin: 0 } #cb { width: 200px; padding: 0 30px; border-left: 7px solid }"
        "#ib, #img { width: 20px; height: 10px; padding: 10% 5% }"
        "#bb { display: inline-block; box-sizing: border-box; width: 60px; height: 50px; padding: 10% }"
        "#ib { display: inline-block }</style>"
        "<div id=cb><span><span id=ib></span></span><span><img id=img></span><span><span id=bb></span></span></div>");
    CHECK(page.bounds("ib").right - page.bounds("ib").left == 40.0f);
    CHECK(page.bounds("ib").bottom - page.bounds("ib").top == 50.0f);
    const char* const ids[] = {"ib", "img"};
    for (const char* id : ids) {
        CAPTURE(id);
        CHECK(resolved(page, id, PrCssProperty_Width) == "20px");
        CHECK(resolved(page, id, PrCssProperty_Height) == "10px");
    }
    CHECK(resolved(page, "bb", PrCssProperty_Width) == "60px");
    CHECK(resolved(page, "bb", PrCssProperty_Height) == "50px");
    CHECK(verified(page.presentation));
}

TEST_CASE("a flow-relative property computes onto its physical counterpart by the element's own writing mode") {
    Page page("<div id=ltr style='margin-inline-start: 1px; margin-inline-end: 2px; margin-block-start: 3px'>x</div>"
        "<div id=rtl style='direction: rtl; margin-inline-start: 1px; padding-inline-end: 4px'>x</div>"
        "<div id=vrl style='writing-mode: vertical-rl; margin-block-start: 5px; inset-inline-start: 6px;"
        " position: relative'>x</div><div id=vlr style='writing-mode: vertical-lr; direction: rtl; margin-block-end: 7px;"
        " margin-inline-start: 8px'>x</div><div id=slr style='writing-mode: sideways-lr; margin-inline-start: 9px'>x</div>"
        "<div id=sizes style='writing-mode: vertical-rl; inline-size: 40px; block-size: 30px;"
        " min-inline-size: 10px; max-block-size: 50px'>x</div>");
    CHECK(resolved(page, "ltr", PrCssProperty_MarginLeft) == "1px");
    CHECK(resolved(page, "ltr", PrCssProperty_MarginRight) == "2px");
    CHECK(resolved(page, "ltr", PrCssProperty_MarginTop) == "3px");
    CHECK(resolved(page, "rtl", PrCssProperty_MarginRight) == "1px");
    CHECK(resolved(page, "rtl", PrCssProperty_PaddingLeft) == "4px");
    // vertical-rl's block-start is its right, and its inline-start its top.
    CHECK(resolved(page, "vrl", PrCssProperty_MarginRight) == "5px");
    CHECK(resolved(page, "vrl", PrCssProperty_Top) == "6px");
    // vertical-lr's block-end is its right, and in rtl its inline-start is its bottom.
    CHECK(resolved(page, "vlr", PrCssProperty_MarginRight) == "7px");
    CHECK(resolved(page, "vlr", PrCssProperty_MarginBottom) == "8px");
    // sideways-lr's lines read from the bottom.
    CHECK(resolved(page, "slr", PrCssProperty_MarginBottom) == "9px");
    CHECK(resolved(page, "sizes", PrCssProperty_Height) == "40px");
    CHECK(resolved(page, "sizes", PrCssProperty_Width) == "30px");
    CHECK(resolved(page, "sizes", PrCssProperty_MinHeight) == "10px");
    CHECK(resolved(page, "sizes", PrCssProperty_MaxWidth) == "50px");
    // A flow-relative property's value, as a script reads it, is the value of its physical counterpart.
    CHECK(resolved(page, "rtl", PrCssProperty_MarginInlineStart) == "1px");
    CHECK(resolved(page, "sizes", PrCssProperty_InlineSize) == "40px");
    // Layout receives the physical values.
    CHECK(page.box("rtl").padding[PrRectSide_Left].bits == prLayoutLengthPx(4).bits);
    CHECK(page.box("vrl").margin[PrRectSide_Right].bits == prLayoutLengthPx(5).bits);
    CHECK(page.box("sizes").height.bits == prLayoutLengthPx(40).bits);
    CHECK(verified(page.presentation));
}

TEST_CASE("a flow-relative declaration and its physical counterpart cascade together, the later winning") {
    Page page("<style>#sheet { margin-left: 5px } #sheet { margin-inline-start: 7px }"
        "#important { margin-inline-start: 7px !important }</style>"
        "<div id=logical style='margin-left: 5px; margin-inline-start: 7px'>x</div>"
        "<div id=physical style='margin-inline-start: 7px; margin-left: 5px'>x</div><div id=sheet>x</div>"
        "<div id=important style='margin-left: 5px'>x</div><div id=shorthand style='margin: 1px; margin-inline: 2px 3px'>x</div>"
        "<div id=custom style='--m: 4px; margin-inline: var(--m) 6px'>x</div>");
    CHECK(resolved(page, "logical", PrCssProperty_MarginLeft) == "7px");
    CHECK(resolved(page, "physical", PrCssProperty_MarginLeft) == "5px");
    CHECK(resolved(page, "sheet", PrCssProperty_MarginLeft) == "7px");
    CHECK(resolved(page, "important", PrCssProperty_MarginLeft) == "7px");
    CHECK(resolved(page, "shorthand", PrCssProperty_MarginLeft) == "2px");
    CHECK(resolved(page, "shorthand", PrCssProperty_MarginRight) == "3px");
    CHECK(resolved(page, "shorthand", PrCssProperty_MarginTop) == "1px");
    CHECK(resolved(page, "custom", PrCssProperty_MarginLeft) == "4px");
    CHECK(resolved(page, "custom", PrCssProperty_MarginRight) == "6px");
    CHECK(verified(page.presentation));
}

TEST_CASE("a flow-relative property inherits its parent's physical counterpart's value") {
    // csswg-drafts#3029: the child's inline-start is its left, so it inherits the parent's margin-left, though the
    // parent's own inline-start is its right.
    Page page("<div id=parent style='direction: rtl; margin-left: 11px; margin-right: 22px'>"
        "<div id=child style='direction: ltr; margin-inline-start: inherit'>x</div></div>");
    CHECK(resolved(page, "child", PrCssProperty_MarginLeft) == "11px");
    CHECK(resolved(page, "child", PrCssProperty_MarginRight) == "0px");
    CHECK(verified(page.presentation));
}

TEST_CASE("a border with no style keeps its computed width, which a child inherits, and its used width is 0") {
    Page page("<style>#p { border-width: 20px; border-style: none } #c { border-style: solid; border-width: inherit }"
        "#m { border-style: solid }</style><div id=p><div id=c></div></div><div id=m></div>");
    CHECK(prLayoutUnitToPx(page.box("p").border[PrRectSide_Top]) == 0.0f);
    CHECK(prLayoutUnitToPx(page.box("c").border[PrRectSide_Top]) == 20.0f);
    CHECK(resolved(page, "p", PrCssProperty_BorderTopWidth) == "0px");
    CHECK(resolved(page, "c", PrCssProperty_BorderTopWidth) == "20px");
    // A style with no width uses the initial medium width.
    CHECK(prLayoutUnitToPx(page.box("m").border[PrRectSide_Left]) == 3.0f);
    CHECK(resolved(page, "m", PrCssProperty_BorderLeftWidth) == "3px");
}

TEST_CASE("z-index computes to auto or an integer, clamped into 32 bits, and projects as a bit and its integer") {
    Page page("<div id=auto></div><div id=one style='z-index: 1'></div><div id=neg style='z-index: -7'></div>"
        "<div id=huge style='z-index: 99999999999'></div><div id=low style='z-index: -99999999999'></div>"
        "<div id=calc style='z-index: calc(5 / 2)'></div><div id=tie style='z-index: calc(-5 / 2)'></div>");
    CHECK(resolved(page, "auto", PrCssProperty_ZIndex) == "auto");
    CHECK(resolved(page, "one", PrCssProperty_ZIndex) == "1");
    CHECK(resolved(page, "neg", PrCssProperty_ZIndex) == "-7");
    CHECK(resolved(page, "huge", PrCssProperty_ZIndex) == "2147483647");
    CHECK(resolved(page, "low", PrCssProperty_ZIndex) == "-2147483648");
    // A calculation rounds to the nearest integer, with a tie rounding toward positive infinity.
    CHECK(resolved(page, "calc", PrCssProperty_ZIndex) == "3");
    CHECK(resolved(page, "tie", PrCssProperty_ZIndex) == "-2");
    CHECK(page.box("auto").zIndexed == 0);
    CHECK(page.box("one").zIndexed == 1);
    CHECK(page.effects("one").zIndex == 1);
    CHECK(page.effects("neg").zIndex == -7);
    CHECK(page.effects("huge").zIndex == INT32_MAX);
    CHECK(page.effects("low").zIndex == INT32_MIN);
}

TEST_CASE("border widths resolve snapped to whole target pixels, and one under a target pixel is one") {
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    Page page("");
    host.font = page.defaultFont;
    host.shaper = page.shaper;
    PrHtmlPage* htmlPage = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(htmlPage, "<style>div { border-style: solid }</style><div id=hair style='border-width:"
        " 0.1px'></div><div id=part style='border-width: 1.7px'></div><div id=m>"
        "</div><div id=o style='outline-offset: -0.1px'></div>", "about:blank", nullptr) == PrStatus_Ok);
    PrCssPresentation* presentation = prHtmlPagePresentation(htmlPage);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(htmlPage));
    auto width = [&](const char* id, PrCssProperty property) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document), id);
        REQUIRE(element != nullptr);
        PrCssDeclarationName name = prCssDeclarationNameFromProperty(property);
        PrRawString read = prCssStyleDeclarationGetPropertyValue(
            prCssStylePropertiesAsCssStyleDeclaration(prCssElementComputedStyle(element, PrStringView{})), &name);
        String value = String::adopt(read);
        return value;
    };
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(width("hair", PrCssProperty_BorderTopWidth) == "1px");
    CHECK(width("part", PrCssProperty_BorderTopWidth) == "1px");
    CHECK(width("m", PrCssProperty_BorderTopWidth) == "3px");
    // An outline's offset snaps as its width does, its sign kept (w3c/csswg-drafts#12906).
    CHECK(width("o", PrCssProperty_OutlineOffset) == "-1px");
    PrAppDisplay display = prAppDisplayDefault();
    display.pixelRatio = 2;
    prHtmlPageSetDisplay(htmlPage, &display);
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(width("hair", PrCssProperty_BorderTopWidth) == "0.5px");
    CHECK(width("part", PrCssProperty_BorderTopWidth) == "1.5px");
    CHECK(width("m", PrCssProperty_BorderTopWidth) == "3px");
    // The initial medium snaps at a target pixel ratio that is not whole.
    display.pixelRatio = 1.5f;
    prHtmlPageSetDisplay(htmlPage, &display);
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(width("m", PrCssProperty_BorderTopWidth) == "2.666667px");
    prHtmlPageDestroy(htmlPage);
}

TEST_CASE("color-hdr() resolves for the display's headroom, which projects again only the styles that read it") {
    Page page("");
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.font = page.defaultFont;
    host.shaper = page.shaper;
    PrHtmlPage* htmlPage = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(htmlPage, "<div id=hdr style='background: color-hdr(color(rec2100-linear 1 1 1) 0, "
        "color(rec2100-linear 4 4 4) 2)'></div><div id=sdr style='background: red'></div>", "about:blank", nullptr) ==
        PrStatus_Ok);
    PrCssPresentation* presentation = prHtmlPagePresentation(htmlPage);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(htmlPage));
    auto background = [&](const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document), id);
        REQUIRE(element != nullptr);
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(element));
        PrLayoutStyle record = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, node));
        PrLayoutDecorationStyle decoration =
            prLayoutDecorationStyleRecord(tree, record.groups[PrLayoutGroup_Decoration]);
        return prColorFromColor16(decoration.background);
    };
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    // SDR shows the first color, two stops of headroom the second, and one stop their mean in absolute luminance.
    CHECK(background("hdr").g == doctest::Approx(1.0f).epsilon(0.01));
    // Only the element whose record read the headroom is visited again.
    setHeadroom(htmlPage, 4);
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(prCssPresentationStats(presentation).elementsStyled == 1);
    float encodedFour = 1.055f * prF32Pow(4.0f, 1 / 2.4f) - 0.055f;
    CHECK(background("hdr").g == doctest::Approx(encodedFour).epsilon(0.01));
    setHeadroom(htmlPage, 2);
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    float encodedTwo = 1.055f * prF32Pow(2.0f, 1 / 2.4f) - 0.055f;
    CHECK(background("hdr").g == doctest::Approx(encodedTwo).epsilon(0.01));
    CHECK(sameColor(background("sdr"), PrColor{1, 0, 0, 1}));
    CHECK(verified(presentation));
    // A document that reads no headroom does no work when it changes.
    REQUIRE(prHtmlPageLoad(htmlPage, "<div style='background: red'></div>", "about:blank", nullptr) == PrStatus_Ok);
    presentation = prHtmlPagePresentation(htmlPage);
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    setHeadroom(htmlPage, 8);
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(prCssPresentationStats(presentation).elementsStyled == 0);
    prHtmlPageDestroy(htmlPage);
}

TEST_CASE("an inherited currentcolor and an animated color resolve for the display's headroom, as it changes") {
    Page page("");
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.font = page.defaultFont;
    host.shaper = page.shaper;
    PrHtmlPage* htmlPage = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(htmlPage, "<style>@keyframes glow { from, to { color: color-hdr(color(rec2100-linear 1 1 "
        "1) 0, color(rec2100-linear 4 4 4) 2) } }</style><div style='color: color-hdr(color(rec2100-linear 1 1 1) 0, "
        "color(rec2100-linear 4 4 4) 2)'><div id=inherits style='color: currentcolor'>"
        "</div></div><div id=animated style='animation: glow 100s'></div>", "about:blank", nullptr) == PrStatus_Ok);
    PrCssPresentation* presentation = prHtmlPagePresentation(htmlPage);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(htmlPage));
    auto color = [&](const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document), id);
        REQUIRE(element != nullptr);
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(element));
        PrLayoutStyle record = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, node));
        return prColorFromColor16(prLayoutColorStyleRecord(tree, record.groups[PrLayoutGroup_Color]).color);
    };
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(color("inherits").g == doctest::Approx(1.0f).epsilon(0.01));
    CHECK(color("animated").g == doctest::Approx(1.0f).epsilon(0.01));
    setHeadroom(htmlPage, 4);
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    float encodedFour = 1.055f * prF32Pow(4.0f, 1 / 2.4f) - 0.055f;
    CHECK(color("inherits").g == doctest::Approx(encodedFour).epsilon(0.01));
    CHECK(color("animated").g == doctest::Approx(encodedFour).epsilon(0.01));
    CHECK(verified(presentation));
    prHtmlPageDestroy(htmlPage);
}

TEST_CASE("a keyframe value substitutes the target's custom properties, for a longhand and for a shorthand") {
    Page page("");
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.font = page.defaultFont;
    host.shaper = page.shaper;
    PrHtmlPage* htmlPage = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(htmlPage, "<style>@keyframes vars { from, to { color: var(--c); margin: var(--m) } }"
        "@keyframes missing { from, to { color: var(--none) } }"
        "div { --c: rgb(0, 255, 0); --m: 7px; color: rgb(255, 0, 0) }</style>"
        "<div id=animated style='animation: vars 100s'></div><div id=missing style='animation: missing 100s'></div>",
        "about:blank", nullptr) == PrStatus_Ok);
    PrCssPresentation* presentation = prHtmlPagePresentation(htmlPage);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(htmlPage));
    PrLayoutTree* tree = prCssPresentationTree(presentation);
    auto record = [&](const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document), id);
        REQUIRE(element != nullptr);
        PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(element));
        return prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, node));
    };
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    auto color = [&](const char* id) {
        return prColorFromColor16(prLayoutColorStyleRecord(tree, record(id).groups[PrLayoutGroup_Color]).color);
    };
    PrColor animated = color("animated");
    CHECK(animated.r == doctest::Approx(0.0f));
    CHECK(animated.g == doctest::Approx(1.0f));
    PrLayoutBoxStyle box = prLayoutBoxStyleRecord(tree, record("animated").groups[PrLayoutGroup_Box]);
    CHECK(box.margin[PrRectSide_Left].bits == prLayoutLengthPx(7).bits);
    CHECK(box.margin[PrRectSide_Bottom].bits == prLayoutLengthPx(7).bits);
    // A reference to no custom property is invalid at computed-value time, and the keyframe's value computes as unset.
    // color inherits, so the element takes its parent's black over its own red.
    PrColor missing = color("missing");
    CHECK(missing.r == doctest::Approx(0.0f));
    CHECK(missing.g == doctest::Approx(0.0f));
    CHECK(verified(presentation));
    prHtmlPageDestroy(htmlPage);
}

TEST_CASE("the color-gamut and dynamic-range media features describe the display, and a wider one matches narrower") {
    Page page("");
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.font = page.defaultFont;
    host.shaper = page.shaper;
    PrHtmlPage* htmlPage = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(htmlPage, "<style>div { width: 1px }@media (color-gamut: srgb) { #srgb { width: 2px } }"
        "@media (color-gamut: p3) { #p3 { width: 2px } }@media (color-gamut: rec2020) { #rec2020 { width: 2px } }"
        "@media (dynamic-range: standard) { #standard { width: 2px } }@media (dynamic-range: high) { #high { width: 2px } }</style>"
        "<div id=srgb></div><div id=p3></div><div id=rec2020></div>"
        "<div id=standard></div><div id=high></div>", "about:blank", nullptr) == PrStatus_Ok);
    PrCssPresentation* presentation = prHtmlPagePresentation(htmlPage);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(htmlPage));
    // Returns true if the query that the element's id names matches.
    auto matches = [&](const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document), id);
        REQUIRE(element != nullptr);
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(element));
        PrRect bounds = prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
        return bounds.right - bounds.left == 2.0f;
    };
    auto show = [&](float headroom, PrColorSpace gamut) {
        PrAppDisplay display = prAppDisplayDefault();
        display.color.headroom = headroom;
        display.color.gamut = gamut;
        prHtmlPageSetDisplay(htmlPage, &display);
        prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    };
    show(1, PrColorSpace_Srgb);
    CHECK(matches("srgb"));
    CHECK_FALSE(matches("p3"));
    CHECK_FALSE(matches("rec2020"));
    CHECK(matches("standard"));
    CHECK_FALSE(matches("high"));
    show(4, PrColorSpace_DisplayP3);
    CHECK(matches("srgb"));
    CHECK(matches("p3"));
    CHECK_FALSE(matches("rec2020"));
    CHECK(matches("standard"));
    CHECK(matches("high"));
    show(4, PrColorSpace_Rec2020);
    CHECK(matches("rec2020"));
    CHECK(matches("p3"));
    // The same display again changes nothing.
    show(4, PrColorSpace_Rec2020);
    CHECK(prCssPresentationStats(presentation).elementsStyled == 0);
    CHECK(verified(presentation));
    prHtmlPageDestroy(htmlPage);
}

TEST_CASE("an if() tests the media environment, and a change to the environment restyles what tested it") {
    Page page("");
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.font = page.defaultFont;
    host.shaper = page.shaper;
    PrHtmlPage* htmlPage = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(htmlPage, "<style>#a { width: if(media(width < 500px): 1px; else: 2px) }"
        "#b { --narrow: if(media((width < 500px) or (height < 100px)): yes; else: no); width: if(style(--narrow: yes): 3px;"
        " else: 4px) }</style><div id=a></div><div id=b></div>", "about:blank", nullptr) == PrStatus_Ok);
    PrCssPresentation* presentation = prHtmlPagePresentation(htmlPage);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(htmlPage));
    auto width = [&](const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document), id);
        REQUIRE(element != nullptr);
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(element));
        PrRect bounds = prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
        return bounds.right - bounds.left;
    };
    auto resize = [&](float x, float y) {
        prHtmlPageSetViewport(htmlPage, PrVec2{x, y});
        prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{x, y}));
    };
    resize(800, 600);
    CHECK(width("a") == 2.0f);
    CHECK(width("b") == 4.0f);
    resize(400, 600);
    CHECK(width("a") == 1.0f);
    CHECK(width("b") == 3.0f);
    resize(800, 50);
    CHECK(width("a") == 2.0f);
    CHECK(width("b") == 3.0f);
    CHECK(verified(presentation));
    prHtmlPageDestroy(htmlPage);
}

TEST_CASE("the used color scheme follows the user's preference where an element allows both, and the page's schemes") {
    Page page("");
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.font = page.defaultFont;
    host.shaper = page.shaper;
    PrHtmlPage* htmlPage = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(htmlPage, "<style>div { background: light-dark(rgb(255, 0, 0), rgb(0, 0, 255)) }</style>"
        "<div id=both style='color-scheme: light dark'></div><div id=light style='color-scheme: light'></div>"
        "<div id=dark style='color-scheme: dark'></div><div id=normal></div>"
        "<div id=unknown style='color-scheme: sepia'></div>", "about:blank", nullptr) == PrStatus_Ok);
    PrCssPresentation* presentation = prHtmlPagePresentation(htmlPage);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(htmlPage));
    // Returns true if the element's background resolved for a dark scheme.
    auto dark = [&](const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document), id);
        REQUIRE(element != nullptr);
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(element));
        PrLayoutStyle record = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, node));
        PrLayoutGroupIndex decoration = record.groups[PrLayoutGroup_Decoration];
        return prColorFromColor16(prLayoutDecorationStyleRecord(tree, decoration).background).b == 1.0f;
    };
    auto prefer = [&](PrAppColorScheme scheme) {
        PrAppUserPreferences preferences{.colorScheme = scheme};
        prHtmlPageSetUserPreferences(htmlPage, &preferences);
        prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    };
    prefer(PrAppColorScheme_Light);
    CHECK_FALSE(dark("both"));
    CHECK_FALSE(dark("light"));
    CHECK(dark("dark"));
    CHECK_FALSE(dark("normal"));
    CHECK(sameColor(prColorFromColor16(prLayoutTreeCanvasColor(prCssPresentationTree(presentation))), PrColor{1, 1, 1, 1}));
    // A dark preference reaches only the element that allows both schemes, which alone projects again.
    CHECK_FALSE(dark("unknown"));
    prefer(PrAppColorScheme_Dark);
    CHECK(prCssPresentationStats(presentation).elementsStyled == 1);
    CHECK(dark("both"));
    CHECK_FALSE(dark("light"));
    CHECK_FALSE(dark("normal"));
    CHECK(verified(presentation));

    // The page's supported schemes apply where color-scheme is normal, and the canvas follows the root's scheme.
    REQUIRE(prHtmlPageLoad(htmlPage, "<meta name=color-scheme content='light dark'>"
        "<style>div { background: light-dark(rgb(255, 0, 0), rgb(0, 0, 255)) }</style>"
        "<div id=normal></div><div id=light style='color-scheme: light'></div>"
        "<div id=unknown style='color-scheme: sepia'></div>", "about:blank", nullptr) == PrStatus_Ok);
    presentation = prHtmlPagePresentation(htmlPage);
    document = prHtmlWindowDocument(prHtmlPageWindow(htmlPage));
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(dark("normal"));
    CHECK_FALSE(dark("light"));
    // A scheme that the engine does not know gives the default, light, not the page's schemes.
    CHECK_FALSE(dark("unknown"));
    PrColor canvas = prColorFromColor16(prLayoutTreeCanvasColor(prCssPresentationTree(presentation)));
    CHECK(canvas.r < 0.2f);
    CHECK(canvas.a == 1.0f);
    prefer(PrAppColorScheme_Light);
    CHECK_FALSE(dark("normal"));
    CHECK(sameColor(prColorFromColor16(prLayoutTreeCanvasColor(prCssPresentationTree(presentation))), PrColor{1, 1, 1, 1}));
    // A meta that changes its schemes reaches every box.
    PrDomElement* meta = prDomNodeFirstElementChild(prDomElementAsNode(prDomDocumentHead(document)));
    REQUIRE(meta != nullptr);
    prDomElementSetAttribute(meta, "content", "dark");
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(dark("normal"));
    CHECK(verified(presentation));
    // A content that is not a valid color-scheme value is passed over for the next meta, which may be in the body.
    prDomElementSetAttribute(meta, "content", "light,dark");
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK_FALSE(dark("normal"));
    PrDomElement* later = nullptr;
    REQUIRE(prDomElementCreate(document, "meta", nullptr, &later) == PrStatus_Ok);
    prDomElementSetAttribute(later, "name", "color-scheme");
    prDomElementSetAttribute(later, "content", "dark");
    REQUIRE(prDomNodeAppendChild(prDomElementAsNode(prDomDocumentBody(document)), prDomElementAsNode(later)) ==
        PrStatus_Ok);
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(dark("normal"));
    CHECK(verified(presentation));
    prDomNodeRemove(prDomElementAsNode(later));
    prDomNodeRelease(prDomElementAsNode(later));
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK_FALSE(dark("normal"));
    prHtmlPageDestroy(htmlPage);
}

TEST_CASE("a frame's document sees its parent's display and user preferences, before and after they change") {
    Page page("");
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.font = page.defaultFont;
    host.shaper = page.shaper;
    PrHtmlPage* htmlPage = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(htmlPage, "<iframe id=early srcdoc='x'></iframe>", "about:blank", nullptr) == PrStatus_Ok);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(htmlPage));
    // Returns true if the query matches in the window of the iframe whose id is `id`.
    auto matches = [&](const char* id, const char* query) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document), id);
        REQUIRE(element != nullptr);
        PrHtmlWindow* window = prHtmlElementContentWindow(
            prHtmlElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(element))));
        REQUIRE(window != nullptr);
        PrCssMediaQueryList* list = prHtmlWindowMatchMedia(window, query);
        bool matched = prCssMediaQueryListMatches(list);
        prCssMediaQueryListRelease(list);
        return matched;
    };
    CHECK(matches("early", "(resolution: 1dppx)"));
    CHECK(matches("early", "(dynamic-range: standard) and (not (dynamic-range: high))"));

    PrAppDisplay display{
        .pixelRatio = 2,
        .color = {.headroom = 4, .potentialHeadroom = 8, .gamut = PrColorSpace_DisplayP3},
    };
    prHtmlPageSetDisplay(htmlPage, &display);
    PrAppUserPreferences preferences{
        .colorScheme = PrAppColorScheme_Dark,
        .contrast = PrAppContrast_More,
        .reducedMotion = true,
        .reducedTransparency = true,
    };
    prHtmlPageSetUserPreferences(htmlPage, &preferences);
    const char* const shared[] = {
        "(resolution: 2dppx)", "(dynamic-range: high)", "(color-gamut: p3)",
        "(prefers-contrast: more)", "(prefers-reduced-motion: reduce)",
        "(prefers-reduced-transparency: reduce)",
    };
    for (const char* query : shared) {
        CAPTURE(query);
        CHECK(matches("early", query));
    }
    // A frame keeps the color scheme that its iframe element gives it, which a view carries over from the iframe.
    CHECK(matches("early", "(prefers-color-scheme: light)"));

    // A frame attached after the change sees the same.
    PrDomElement* late = nullptr;
    REQUIRE(prDomElementCreate(document, "iframe", nullptr, &late) == PrStatus_Ok);
    prDomElementSetAttribute(late, "id", "late");
    prDomElementSetAttribute(late, "srcdoc", "x");
    prDomNodeAppendChild(prDomElementAsNode(prDomDocumentBody(document)), prDomElementAsNode(late));
    for (const char* query : shared) {
        CAPTURE(query);
        CHECK(matches("late", query));
    }
    prDomNodeRelease(prDomElementAsNode(late));
    prHtmlPageDestroy(htmlPage);
}

TEST_CASE("dynamic-range-limit caps an element's colors, and a mix follows the display's headroom") {
    Page page("");
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.font = page.defaultFont;
    host.shaper = page.shaper;
    PrHtmlPage* htmlPage = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(htmlPage, "<style>div { background: color(rec2100-linear 4 4 4) }</style>"
        "<div id=standard style='dynamic-range-limit: standard'></div>"
        "<div id=constrained style='dynamic-range-limit: constrained'></div><div id=open></div>"
        "<div id=mix style='dynamic-range-limit: dynamic-range-limit-mix(standard 50%,"
        " no-limit 50%)'></div>", "about:blank", nullptr) == PrStatus_Ok);
    PrCssPresentation* presentation = prHtmlPagePresentation(htmlPage);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(htmlPage));
    auto decoration = [&](const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document), id);
        REQUIRE(element != nullptr);
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(element));
        PrLayoutStyle record = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, node));
        return prLayoutDecorationStyleRecord(tree, record.groups[PrLayoutGroup_Decoration]);
    };
    auto encoded = [](float linear) { return 1.055f * prF32Pow(linear, 1 / 2.4f) - 0.055f; };
    setHeadroom(htmlPage, 4);
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(prColorFromColor16(decoration("standard").background).g == doctest::Approx(1.0f).epsilon(0.01));
    CHECK(prColorFromColor16(decoration("constrained").background).g == doctest::Approx(encoded(2)).epsilon(0.01));
    CHECK(prColorFromColor16(decoration("open").background).g == doctest::Approx(encoded(4)).epsilon(0.01));
    // Half of no-limit is half the display's two stops.
    CHECK(prColorFromColor16(decoration("mix").background).g == doctest::Approx(encoded(2)).epsilon(0.01));
    setHeadroom(htmlPage, 16);
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(prColorFromColor16(decoration("mix").background).g == doctest::Approx(encoded(4)).epsilon(0.01));
    CHECK(verified(presentation));
    prHtmlPageDestroy(htmlPage);
}

TEST_CASE("a br breaks its line whatever its own white space, and what it holds has no boxes") {
    Page page("<style>div { width: 400px; line-height: 20px }</style><div id=d>a<br id=b style='white-space: normal'>b"
        "</div><pre id=p style='margin: 0; line-height: 20px'>a\n  b</pre>");
    CHECK(double(page.bounds("d").bottom - page.bounds("d").top) == doctest::Approx(40.0));
    CHECK(double(page.bounds("p").bottom - page.bounds("p").top) == doctest::Approx(40.0));
    CHECK(resolved(page, "p", PrCssProperty_WhiteSpaceCollapse) == "preserve");
    CHECK(resolved(page, "p", PrCssProperty_TextWrapMode) == "nowrap");
    // A script may give a br children, which render nothing: its box is a line break.
    PrDomElement* br = byId(page, "b");
    prDomNodeAppendChild(prDomElementAsNode(br), prDomTextAsNode(prDomTextCreate(page.document, "x")));
    update(page);
    CHECK(double(page.bounds("d").bottom - page.bounds("d").top) == doctest::Approx(40.0));
    CHECK(prLayoutNodeKind(prCssPresentationTree(page.presentation), page.node("b")) == PrLayoutNodeKind_LineBreak);
    CHECK(prLayoutNodeFirstChild(prCssPresentationTree(page.presentation), page.node("b")) == kPrLayoutNodeNone);

    // display: contents removes a br's box entirely, in the same way as none, including its line feed
    // (css-display-3/#unbox-html).
    Page contents("<div id=d style='width: 400px; line-height: 20px'>a<br id=b style='display: contents'>b</div>");
    CHECK(contents.node("b") == kPrLayoutNodeNone);
    CHECK(double(contents.bounds("d").bottom - contents.bounds("d").top) == doctest::Approx(20.0));
}

TEST_CASE("a br's own font and alignment take no part in its line, but its clear does") {
    // A br of a larger font, or of taller lines, leaves its line as tall as the text around it. Alone in a block, the
    // br gives the block the strut's height.
    Page page("<style>body { margin: 0; font: 5px/1 Arimo } div { width: 200px }</style>"
        "<div id=fs>XXX<br style='font-size: 25px'>XX</div><div id=lh>XXX<br style='line-height: 5'>XX</div>"
        "<div id=only><br style='font-size: 40px'></div>"
        "<div id=va style='font: 20px/40px Arimo'>a<br style='vertical-align: 30px'>b</div>"
        "<div id=span>XXX<span style='font-size: 25px'><br></span>XX</div>");
    auto height = [&](const char* id) { return double(page.bounds(id).bottom - page.bounds(id).top); };
    CHECK(height("fs") == doctest::Approx(10.0));
    CHECK(height("lh") == doctest::Approx(10.0));
    CHECK(height("only") == doctest::Approx(5.0));
    CHECK(height("va") == doctest::Approx(80.0));
    // A span around the br is an inline box of its own, which does make the line taller.
    CHECK(height("span") == doctest::Approx(30.0));

    // Clearing puts the line after it below the float, and at the end of the content its block ends there too.
    Page clears("<style>body { margin: 0; font: 20px/40px Arimo } .f { float: left; width: 10px; height: 60px }"
        "</style><div id=c><span class=f></span>a<br style='clear: left'>b</div>"
        "<div id=e><span class=f></span>a<br style='clear: left'></div>");
    CHECK(double(clears.bounds("c").bottom - clears.bounds("c").top) == doctest::Approx(100.0));
    CHECK(double(clears.bounds("e").bottom - clears.bounds("e").top) == doctest::Approx(60.0));
    CHECK(verified(clears.presentation));
}

TEST_CASE("the root's display is blockified, and its block box fills the viewport") {
    struct Case {
        const char* display;
        const char* computed;
        const char* width;
    };
    // A table shrinks to fit its content even as the root (css-tables-3/#layout-principles). Its width is the body's
    // margins around an x.
    const Case cases[] = {
        Case{"inline", "block", "800px"}, Case{"inline-block", "block", "800px"},
        Case{"inline flow-root", "block", "800px"}, Case{"inline-table", "table", "24px"},
        Case{"inline list-item", "list-item", "800px"}, Case{"initial", "block", "800px"},
        Case{"inherit", "block", "800px"},
    };
    for (Case c : cases) {
        CAPTURE(c.display);
        Page page(format("<html id=r style='display: {}'><body>x</body></html>", c.display));
        CHECK(resolved(page, "r", PrCssProperty_Display) == c.computed);
        CHECK(!prLayoutDisplayIsInlineLevel(page.box("r").display));
        CHECK(resolved(page, "r", PrCssProperty_Width) == c.width);
        CHECK(verified(page.presentation));
    }
}

TEST_CASE("float and clear reach layout, and a floated element's display is blockified") {
    Page page("<style>body { margin: 0; width: 200px } .f { width: 60px; height: 20px }</style>"
        "<span id=l class=f style='float: left'></span><div id=r class=f style='float: right'></div>"
        "<div id=s class=f style='float: inline-start'></div><div id=e class=f style='float: inline-end'></div>"
        "<div id=a class=f style='float: left; position: absolute'></div>"
        "<div id=c style='clear: both; height: 5px'></div><div id=cs style='clear: inline-start'></div>"
        "<span id=i style='float: left; display: inline-block'></span>"
        "<span id=n style='float: inherit'><span id=inherit style='float: inherit; display: inherit'></span></span>");
    CHECK(page.box("l").floating == PrLayoutFloat_Left);
    CHECK(page.box("r").floating == PrLayoutFloat_Right);
    CHECK(page.box("s").floating == PrLayoutFloat_InlineStart);
    CHECK(page.box("e").floating == PrLayoutFloat_InlineEnd);
    CHECK(page.box("a").floating == PrLayoutFloat_None);
    CHECK(page.box("c").clear == PrLayoutClear_Both);
    CHECK(page.box("cs").clear == PrLayoutClear_InlineStart);
    CHECK(resolved(page, "l", PrCssProperty_Display) == "block");
    CHECK(resolved(page, "i", PrCssProperty_Display) == "block");
    CHECK(resolved(page, "l", PrCssProperty_Float) == "left");
    CHECK(resolved(page, "n", PrCssProperty_Display) == "inline");
    CHECK(page.box("l").display == PrLayoutDisplay_Block);
    // The left float is at the left, the right one at the right, and the cleared block below both rows of floats.
    CHECK(page.bounds("l").left == 0.0f);
    CHECK(page.bounds("r").right == 200.0f);
    CHECK(page.bounds("c").top >= 20.0f);
    CHECK(resolved(page, "l", PrCssProperty_Width) == "60px");
    CHECK(verified(page.presentation));
}

TEST_CASE("a sticky element sticks as its scroll container scrolls, where it is measured, hit and scrolled to") {
    Page page("<style>body { margin: 0 } #s { overflow: auto; height: 100px } "
        "#h { position: sticky; top: 10px; height: 20px }</style>"
        "<div id=s><div style='height: 50px'></div><div id=h></div><div style='height: 500px'></div></div>");
    PrHtmlElement* header = prHtmlElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(byId(page, "h"))));
    CHECK(prCssElementGetBoundingClientRect(byId(page, "h")).y == 50.0);
    prCssElementSetScrollTop(byId(page, "s"), 100);
    // It stays 10px below the scrollport's top, and offsetTop measures it there, in its scroll container's content.
    CHECK(prCssElementGetBoundingClientRect(byId(page, "h")).y == 10.0);
    CHECK(prHtmlElementOffsetTop(header) == 110);
    CHECK(prCssDocumentElementFromPoint(page.document, 5, 15) == byId(page, "h"));
    // Scrolled into view, its place in flow comes to the top.
    PrCssScrollIntoViewOptions options = prCssScrollIntoViewOptionsDefault();
    prCssElementScrollIntoView(byId(page, "h"), &options);
    CHECK(prCssElementScrollTop(byId(page, "s")) == 50.0);
}

TEST_CASE("absolute and fixed positions reach layout, blockified, their float none, keeping whether they were inline") {
    Page page("<style>body { margin: 0 } .a { position: absolute }</style>"
        "<span id=a class=a>a</span><span id=ib class=a style='display: inline-block'>b</span>"
        "<div id=d class=a></div><div id=x style='position: fixed'></div><div id=f class=a style='float: left'>"
        "</div><div id=s style='position: sticky'></div><div id=r style='position: relative'></div>"
        "<span id=t style='transform: translateX(0)'>t</span><div id=n></div>");
    CHECK(page.box("a").position == PrLayoutPosition_Absolute);
    CHECK(page.box("x").position == PrLayoutPosition_Fixed);
    CHECK(page.box("s").position == PrLayoutPosition_Sticky);
    CHECK(page.box("r").position == PrLayoutPosition_Relative);
    CHECK(page.box("n").position == PrLayoutPosition_Static);
    CHECK(resolved(page, "a", PrCssProperty_Display) == "block");
    CHECK(resolved(page, "ib", PrCssProperty_Display) == "block");
    CHECK(resolved(page, "f", PrCssProperty_Float) == "none");
    CHECK(page.box("a").display == PrLayoutDisplay_Block);
    CHECK(page.box("a").staticInline == 1);
    CHECK(page.box("ib").staticInline == 1);
    CHECK(page.box("d").staticInline == 0);
    CHECK(page.box("x").staticInline == 0);
    // Layout records whether a box has a transform, whether or not it maps to the identity. Compositing receives its
    // matrix.
    CHECK(page.box("t").transformed == 1);
    CHECK(page.box("n").transformed == 0);
    // An absolute span turned from inline to block moves its static position to the next line, absolute throughout.
    prDomElementSetAttribute(byId(page, "a"), "style", "display: block");
    update(page);
    CHECK(page.box("a").staticInline == 0);
    CHECK(verified(page.presentation));
}

TEST_CASE("a container length is relative to its query container's content box, or to the small viewport without one") {
    // css-conditional-5/#container-lengths: each axis has the nearest ancestor that is a size query container in it.
    Page page("<style>body { margin: 0 }</style><div id=a style='width: 10cqw; height: calc(100cqh / 3);"
        " margin-left: 5cqi; margin-right: auto; padding-top: 10cqb; min-width: 1cqmin; max-width: 50cqmax'>a</div>"
        "<div style='container-type: inline-size; width: 200px; padding: 5px'>"
        "<div id=b style='width: 50cqw; margin-left: 10cqh'>b</div></div>");
    PrLayoutBoxStyle a = page.box("a");
    CHECK(px(a.width) == 80);
    CHECK(px(a.height) == 200);
    CHECK(px(a.margin[PrRectSide_Left]) == 40);
    CHECK(a.margin[PrRectSide_Right].bits == prLayoutLengthAuto().bits);
    CHECK(px(a.padding[PrRectSide_Top]) == 60);
    CHECK(px(a.minWidth) == 6);
    CHECK(px(a.maxWidth) == 400);
    // The container is one in its inline axis alone, so a height-relative length passes it by.
    CHECK(page.bounds("b").left == 65);
    CHECK(page.bounds("b").right == 165);
    CHECK(verified(page.presentation));
}

TEST_CASE("only a box that clips takes its overflow clip margin into its box group") {
    // overflow-clip-margin has an effect only on a box whose overflow clips or that has paint containment
    // (css-overflow-4/#overflow-clip-margin, css-contain-2/#containment-paint). Any other box keeps the default edge.
    Page page("<div id=v style='overflow-clip-margin: content-box 10px'>v</div>"
        "<div id=c style='overflow: clip; overflow-clip-margin: content-box 10px'>c</div>"
        "<div id=p style='contain: paint; overflow-clip-margin: border-box 5px'>p</div>");
    PrLayoutBoxStyle v = page.box("v");
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        CHECK(v.clipBox[side] == PrLayoutVisualBox_PaddingBox);
        CHECK(prLayoutUnitToPx(v.clipMargin[side]) == 0);
    }
    PrLayoutBoxStyle c = page.box("c");
    PrLayoutBoxStyle p = page.box("p");
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        CHECK(c.clipBox[side] == PrLayoutVisualBox_ContentBox);
        CHECK(prLayoutUnitToPx(c.clipMargin[side]) == 10);
        CHECK(p.clipBox[side] == PrLayoutVisualBox_BorderBox);
        CHECK(prLayoutUnitToPx(p.clipMargin[side]) == 5);
    }
    CHECK(verified(page.presentation));
}

TEST_CASE("a container length in a style() query is relative to the query containers of the style container") {
    // The value that the query names computes as the container's own value of the property would
    // (css-conditional-5/#style-container), so 10cqw is a tenth of #outer's 200px, not of the small viewport's 800px.
    Page page("<style>body { margin: 0 } @property --x { syntax: '<length>'; inherits: false; initial-value: 0px }"
        " #outer { container-type: inline-size; width: 200px } #c { container-name: c; --x: 20px }"
        " @container c style(--x: 10cqw) { #in { width: 5px } }</style>"
        "<div id=outer><div id=c><div id=in>in</div></div></div>");
    CHECK(px(page.box("in").width) == 5);
    CHECK(verified(page.presentation));
}

TEST_CASE("a gap in container lengths is relative to the small viewport without a query container") {
    Page page("<div id=c style='display: grid; column-gap: 10cqw; row-gap: calc(100cqh / 3)'><p>a</p><p>b</p></div>"
        "<div id=d style='display: flex; gap: calc(1px + 2%)'></div>");
    PrLayoutFlexStyle c = page.flex("c");
    CHECK(px(c.columnGap) == 80);
    CHECK(px(c.rowGap) == 200);
    PrLayoutFlexStyle d = page.flex("d");
    CHECK(prLayoutWordKind(d.columnGap.bits) == PrLayoutWordKind_Compound);
    CHECK(verified(page.presentation));
}

TEST_CASE("a column width that layout does not hold, such as a content-based one, is auto") {
    Page page("<div id=a style='column-width: min-content'><p>a</p></div>"
        "<div id=b style='columns: max-content 2'><p>a</p></div><div id=c style='column-width: 10px'><p>a</p></div>");
    CHECK(page.table("a").fragmentation.columnWidth.bits == prLayoutLengthAuto().bits);
    CHECK(page.table("b").fragmentation.columnWidth.bits == prLayoutLengthAuto().bits);
    CHECK(page.table("b").fragmentation.columnCount == 2);
    CHECK(px(page.table("c").fragmentation.columnWidth) == 10);
    CHECK(verified(page.presentation));
}

TEST_CASE("a margin that layout cannot hold is zero, and an auto margin stays auto") {
    // A calculation with anchor-size() computes to itself, and layout calculations cannot hold it.
    Page page("<style>body { margin: 0 }</style><div style='anchor-name: --x; width: 40px'></div>"
        "<div id=a style='width: 100px; position-anchor: --x; margin-left: calc(anchor-size(width) + 1px);"
        " margin-right: auto'>a</div>"
        "<div style='display: flex'><div id=b style='margin-left: calc(anchor-size(width) + 1px)'>b</div></div>");
    PrLayoutBoxStyle a = page.box("a");
    CHECK(px(a.margin[PrRectSide_Left]) == 0);
    CHECK(a.margin[PrRectSide_Right].bits == prLayoutLengthAuto().bits);
    CHECK(page.bounds("a").left == 0);
    CHECK(page.bounds("b").left == 0);
    CHECK(verified(page.presentation));
}

TEST_CASE("a line height and a perspective in container lengths are relative to their query container") {
    Page page("<div style='container-type: inline-size; width: 200px'><p id=a style='line-height: 10cqw'>a</p>"
        "<div id=b style='perspective: 10cqw'><div style='transform: rotateY(30deg)'>b</div></div></div>");
    CHECK(page.font("a").lineHeight.bits != prLayoutLineHeightNormal().bits);
    CHECK(page.effects("b").perspective == 20);
    CHECK(page.box("b").transformed == 1);
    CHECK(verified(page.presentation));
}

TEST_CASE("a shadow's container length is relative to the small viewport without a query container") {
    Page page("<div id=a style='box-shadow: 10cqw 20px blue'></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    PrLayoutShadowIndex shadows = page.decoration("a").shadows;
    REQUIRE(prLayoutShadowCount(tree, shadows) == 1);
    PrLayoutShadow shadow = prLayoutShadowAt(tree, shadows, 0);
    CHECK(shadow.offset.x == 80);
    CHECK(shadow.offset.y == 20);
    CHECK(verified(page.presentation));
}

TEST_CASE("positions, radii, fit-content() limits and hints that layout cannot hold take their initial values") {
    // background-position and object-position are 0% and 50% initially, a radius 0, and a hint is left out.
    Page page("<style>div { width: 100px; height: 100px } #g { display: grid; width: 400px; height: auto }</style>"
        "<div id=a style='background: linear-gradient(red, calc(progress(50%, 0px, 200px) * 10px + 1%), blue);"
        " background-position: calc(progress(50%, 0px, 200px) * 10px + 1%) 5px;"
        " border-radius: calc(progress(50%, 0px, 200px) * 10px + 1%)'></div>"
        "<img id=i style='object-position: calc(progress(50%, 0px, 200px) * 10px + 1%) 5px'>"
        "<div id=g style='grid-template-columns: fit-content(calc(progress(50%, 0px, 200px) * 10px + 1%)) 1fr'>"
        "<span id=s>aaaa bbbb cccc</span><span>x</span></div>"
        "<div id=h style='display: grid; width: 400px; height: auto; grid-template-columns: auto 1fr'>"
        "<span id=t>aaaa bbbb cccc</span><span>x</span></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    PrLayoutDecorationStyle a = page.decoration("a");
    PrLayoutBackgroundLayer layer = prLayoutBackgroundLayer(tree, a.backgroundLayers, 0);
    CHECK(layer.positionX.bits == prLayoutLengthPercent(0).bits);
    CHECK(px(layer.positionY) == 5);
    CHECK(layer.gradient.stopCount == 2);
    for (PrLayoutLength radius : a.radii)
        CHECK(radius.bits == prLayoutLengthPx(0).bits);
    CHECK(page.decoration("i").objectPositionX.bits == prLayoutLengthPercent(50).bits);
    // A fit-content() track whose limit layout cannot hold is auto.
    CHECK(page.bounds("s").right - page.bounds("s").left == page.bounds("t").right - page.bounds("t").left);
    CHECK(verified(page.presentation));
}

TEST_CASE("flex containers and the flex longhands reach layout, and flex items are blockified") {
    Page page("<style>body { margin: 0; font: 20px/20px Arimo } span { width: 50px }</style>"
        "<div id=c style='display: flex; flex-direction: column-reverse; flex-wrap: wrap; row-gap: 5px; "
        "justify-content: safe center; align-items: last baseline; align-content: space-evenly'>"
        "<span id=i style='flex: 2 0 10px; order: 3; align-self: flex-end'>a</span><span id=j>b</span>"
        "<div style='display: contents'><span id=k style='display: inline-block'>c</span></div></div>"
        "<span id=n style='display: inline-flex; flex-basis: content'><b id=b>d</b></span>");
    CHECK(page.box("c").display == PrLayoutDisplay_Flex);
    CHECK(page.box("n").display == PrLayoutDisplay_InlineFlex);
    PrLayoutFlexStyle c = page.flex("c");
    CHECK(c.direction == PrLayoutFlexDirection_ColumnReverse);
    CHECK(c.wrap == PrLayoutFlexWrap_Wrap);
    CHECK(c.rowGap.bits == prLayoutLengthPx(5).bits);
    CHECK(c.columnGap.bits == prLayoutLengthNormal().bits);
    CHECK(c.justifyContent == (PrLayoutAlignment_Center | PrLayoutAlignmentFlag_Safe));
    CHECK(c.alignItems == PrLayoutAlignment_LastBaseline);
    CHECK(c.alignContent == PrLayoutAlignment_SpaceEvenly);
    PrLayoutFlexStyle i = page.flex("i");
    CHECK(i.grow == 2.0f);
    CHECK(i.shrink == 0.0f);
    CHECK(i.basis.bits == prLayoutLengthPx(10).bits);
    CHECK(i.order == 3);
    CHECK(i.alignSelf == PrLayoutAlignment_FlexEnd);
    CHECK(page.flex("j").alignSelf == PrLayoutAlignment_Auto);
    CHECK(page.flex("n").basis.bits == prLayoutLengthContent().bits);
    // Each item's display is blockified, through an element of display contents too, and nothing else's.
    CHECK(resolved(page, "i", PrCssProperty_Display) == "block");
    CHECK(resolved(page, "j", PrCssProperty_Display) == "block");
    CHECK(resolved(page, "k", PrCssProperty_Display) == "block");
    CHECK(resolved(page, "b", PrCssProperty_Display) == "block");
    CHECK(resolved(page, "n", PrCssProperty_Display) == "inline-flex");
    CHECK(page.box("j").display == PrLayoutDisplay_Block);
    CHECK(verified(page.presentation));

    // With the container turned into a block, its children are inline again; and then back.
    prDomElementSetAttribute(byId(page, "c"), "style", "display: block");
    update(page);
    CHECK(resolved(page, "j", PrCssProperty_Display) == "inline");
    CHECK(resolved(page, "k", PrCssProperty_Display) == "inline-block");
    CHECK(page.box("j").display == PrLayoutDisplay_Inline);
    CHECK(verified(page.presentation));
    prDomElementSetAttribute(byId(page, "c"), "style", "display: flex");
    update(page);
    CHECK(resolved(page, "j", PrCssProperty_Display) == "block");
    CHECK(resolved(page, "k", PrCssProperty_Display) == "block");
    CHECK(verified(page.presentation));
}

TEST_CASE("grid containers and the grid longhands reach layout, and the track lists resolve to their used sizes") {
    Page page("<style>body { margin: 0; font: 20px/20px Arimo }</style>"
        "<div id=c style='display: grid; width: 300px; grid-template-columns: [a] 100px repeat(2, [b] 1fr); "
        "grid-auto-rows: 30px; grid-auto-flow: column dense; column-gap: 10px'>"
        "<i id=i style='grid-column: b 2 / span 1; grid-row: 2'></i><i id=j></i></div>"
        "<span id=n style='display: inline-grid'></span>");
    CHECK(page.box("c").display == PrLayoutDisplay_Grid);
    CHECK(page.box("n").display == PrLayoutDisplay_InlineGrid);
    PrLayoutGridStyle c = page.grid("c");
    CHECK(c.autoFlow == (PrLayoutGridAutoFlowFlag_Column | PrLayoutGridAutoFlowFlag_Dense));
    CHECK(c.templateColumns != kPrLayoutGridTracksNone);
    PrLayoutGridStyle i = page.grid("i");
    CHECK(i.columnStart.kind == PrLayoutGridLineKind_Line);
    CHECK(i.columnStart.integer == 2);
    CHECK(i.columnEnd.kind == PrLayoutGridLineKind_Span);
    CHECK(i.rowStart.integer == 2);
    // The repetition by a count is expanded, with its names merged at the lines between repetitions. The rows are
    // implicit, two of them, at their auto size.
    CHECK(resolved(page, "c", PrCssProperty_GridTemplateColumns) == "[a] 100px [b] 90px [b] 90px");
    CHECK(resolved(page, "c", PrCssProperty_GridTemplateRows) == "30px 30px");
    // An element that is not a grid container resolves to its computed value.
    CHECK(resolved(page, "i", PrCssProperty_GridTemplateColumns) == "none");
    CHECK(resolved(page, "n", PrCssProperty_GridTemplateRows) == "none");
    CHECK(verified(page.presentation));
}

TEST_CASE("grid-template-areas folds its strings, and strings that form no template are invalid") {
    Page page("<div id=a style='grid-template-areas: \"a   a ...\" \"b b  .\"'></div>"
        "<div id=b style='grid-template-areas: \"a b\" \"b a\"'></div><div id=c style='grid-template-areas: \"a\" \"b c\"'></div>"
        "<div id=d style='grid-template-areas: \"a !\"'></div>");
    CHECK(resolved(page, "a", PrCssProperty_GridTemplateAreas) == "\"a a .\" \"b b .\"");
    CHECK(resolved(page, "b", PrCssProperty_GridTemplateAreas) == "none");
    CHECK(resolved(page, "c", PrCssProperty_GridTemplateAreas) == "none");
    CHECK(resolved(page, "d", PrCssProperty_GridTemplateAreas) == "none");
}

TEST_CASE("percentage margins and padding resolve to their used lengths") {
    Page page("<style>body { margin: 0 }</style>"
        "<div style='width: 200px'><div id=a style='padding-left: 10%; margin-top: 25%; margin-left: auto'>"
        "</div></div><span id=s style='padding-left: 10%'></span>");
    CHECK(resolved(page, "a", PrCssProperty_PaddingLeft) == "20px");
    CHECK(resolved(page, "a", PrCssProperty_MarginTop) == "50px");
    CHECK(resolved(page, "a", PrCssProperty_MarginLeft) == "auto");
    // An inline box has no single box whose containing block the percentage resolved against.
    CHECK(resolved(page, "s", PrCssProperty_PaddingLeft) == "10%");
}

TEST_CASE("an element of display contents gives its parent's box its children's boxes") {
    Page page("<style>body { margin: 0 } i { width: 10px; height: 10px } .w { width: 20px }</style>"
        "<div id=c style='display: flex'><i id=a></i><div id=w style='display: contents'><i id=b class=w></i>"
        "t<span id=s>x</span><i id=d></i></div><i id=e></i></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    auto count = [&](PrLayoutNode box) {
        uint32_t n = 0;
        for (PrLayoutNode c = prLayoutNodeFirstChild(tree, box); c != kPrLayoutNodeNone;
                c = prLayoutNodeNextSibling(tree, c))
            ++n;
        return n;
    };
    // The wrapper has no box, and its children are the container's items, in order between A and E. Its text is an
    // anonymous item of its own.
    CHECK(page.node("w") == kPrLayoutNodeNone);
    CHECK(count(page.node("c")) == 6);
    CHECK(prLayoutNodeParent(tree, page.node("b")) == page.node("c"));
    CHECK(page.bounds("a").left == 0.0f);
    CHECK(page.bounds("b").left == 10.0f);
    CHECK(page.bounds("s").left > 30.0f);
    CHECK(page.bounds("d").left == page.bounds("s").right);
    CHECK(page.bounds("e").left == page.bounds("d").right);
    CHECK(verified(page.presentation));

    // A box of its own holds its children as one item; display: contents again gives them back.
    prDomElementSetAttribute(byId(page, "w"), "style", "display: block");
    update(page);
    CHECK(page.node("w") != kPrLayoutNodeNone);
    CHECK(count(page.node("c")) == 3);
    CHECK(prLayoutNodeParent(tree, page.node("b")) == page.node("w"));
    CHECK(page.bounds("w").left == 10.0f);
    CHECK(verified(page.presentation));
    prDomElementSetAttribute(byId(page, "w"), "style", "display: contents");
    update(page);
    CHECK(page.node("w") == kPrLayoutNodeNone);
    CHECK(count(page.node("c")) == 6);
    CHECK(verified(page.presentation));

    // A child added to the wrapper is an item of the container.
    PrDomElement* added = nullptr;
    REQUIRE(prDomElementCreate(page.document, "i", nullptr, &added) == PrStatus_Ok);
    prDomElementSetAttribute(added, "id", "f");
    prDomNodeAppendChild(prDomElementAsNode(byId(page, "w")), prDomElementAsNode(added));
    update(page);
    CHECK(count(page.node("c")) == 7);
    CHECK(page.bounds("e").left == page.bounds("f").right);
    CHECK(verified(page.presentation));

    // The wrapper leaves, and its children's boxes with it.
    prDomNodeRemove(prDomElementAsNode(byId(page, "w")));
    update(page);
    CHECK(count(page.node("c")) == 2);
    CHECK(page.bounds("e").left == 10.0f);
    CHECK(verified(page.presentation));
}

TEST_CASE("text in an element of display contents inherits from it") {
    Page page("<style>body { margin: 0; font: 20px/20px Arimo } .w { display: contents; white-space: pre; "
        "font-size: 40px; line-height: 40px }</style><div id=c><div id=w class=w>a\nb</div></div>");
    // The text is the container's, set in the wrapper's record: two lines of 40px.
    CHECK(page.node("w") == kPrLayoutNodeNone);
    CHECK(double(page.bounds("c").bottom) == doctest::Approx(80.0));
    CHECK(verified(page.presentation));
    // The wrapper's record changes, and its text's with it: 30px lines of 40px text on the container's 20px strut reach
    // 32px. A box of its own takes its text, on its own strut.
    prDomElementSetAttribute(byId(page, "w"), "style", "line-height: 30px");
    update(page);
    CHECK(double(page.bounds("c").bottom) == doctest::Approx(64.0));
    CHECK(verified(page.presentation));
    prDomElementSetAttribute(byId(page, "w"), "style", "display: block; line-height: 30px");
    update(page);
    CHECK(page.node("w") != kPrLayoutNodeNone);
    CHECK(double(page.bounds("c").bottom) == doctest::Approx(60.0));
    CHECK(verified(page.presentation));
}

TEST_CASE("offsetParent is the nearest containing block of a box out of flow's kind, or of absolute boxes") {
    Page page("<style>body { margin: 0 } .a { position: absolute }</style>"
        "<div id=ops style='position: relative; padding-top: 5px'><div style='margin-top: 10px'>"
        "<i id=opa class=a style='top: 20px'></i></div></div>"
        "<div id=tr style='transform: translateX(0)'><div id=rel style='position: relative; margin-top: 10px'>"
        "<i id=held style='position: fixed; top: 20px'></i></div></div><i id=free style='position: fixed'></i>"
        "<div>x<span id=opis style='position: relative; padding-left: 10px'>yy<i id=opi class=a style='left: 0'>"
        "</i></span></div>");
    auto html = [&](const char* id) {
        return prHtmlElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(byId(page, id))));
    };
    CHECK(prHtmlElementOffsetParent(html("opa")) == byId(page, "ops"));
    CHECK(prHtmlElementOffsetTop(html("opa")) == 20);
    // A fixed box's offset parent is the nearest containing block of fixed boxes, past the positioned boxes in between.
    CHECK(prHtmlElementOffsetParent(html("held")) == byId(page, "tr"));
    CHECK(prHtmlElementOffsetTop(html("held")) == 20);
    CHECK(prHtmlElementOffsetParent(html("free")) == nullptr);
    CHECK(prHtmlElementOffsetParent(html("opi")) == byId(page, "opis"));
    CHECK(prHtmlElementOffsetLeft(html("opi")) == 0);
    CHECK(verified(page.presentation));
}

TEST_CASE("a float that inherits its display is restyled when its parent's display alone changes") {
    // The float is explicit, so that only the display's inheritance makes the child depend on its parent.
    Page page("<div id=p style='display: block'><div id=c style='float: left; display: inherit'></div></div>");
    CHECK(resolved(page, "c", PrCssProperty_Display) == "block");
    prDomElementSetAttribute(byId(page, "p"), "style", "display: flow-root");
    update(page);
    CHECK(resolved(page, "c", PrCssProperty_Display) == "flow-root");
    prDomElementSetAttribute(byId(page, "p"), "style", "display: inline-block");
    update(page);
    CHECK(resolved(page, "c", PrCssProperty_Display) == "block");
    CHECK(verified(page.presentation));
}

TEST_CASE("the overflow pair computes together: visible beside a scrolling value becomes auto, and clip stays") {
    struct Case {
        const char* x;
        const char* y;
        const char* computedX;
        const char* computedY;
    };
    const Case cases[] = {
        Case{"visible", "hidden", "auto", "hidden"}, Case{"clip", "scroll", "clip", "scroll"},
        Case{"auto", "visible", "auto", "auto"}, Case{"clip", "visible", "clip", "visible"},
        Case{"visible", "clip", "visible", "clip"}, Case{"hidden", "clip", "hidden", "clip"},
        Case{"inherit", "visible", "scroll", "auto"},
    };
    for (Case c : cases) {
        CAPTURE(c.x);
        CAPTURE(c.y);
        Page page(format("<div style='overflow-x: scroll; overflow-y: hidden'><div id=e style='overflow-x: {}; overflow-y: {}'>"
            "</div></div>", c.x, c.y));
        CHECK(resolved(page, "e", PrCssProperty_OverflowX) == c.computedX);
        CHECK(resolved(page, "e", PrCssProperty_OverflowY) == c.computedY);
        CHECK(verified(page.presentation));
    }
}

TEST_CASE("a scroll container with visible in one axis clips both, and is hit in neither past its edge") {
    const char* const axises[] = {"overflow-y", "overflow-x"};
    for (const char* axis : axises) {
        CAPTURE(axis);
        Page page(format("<style>body {{ margin: 0 }}</style><div id=p style='width: 20px; height: 20px; {}: hidden'>"
            "<div id=c style='width: 40px; height: 40px'></div></div>", axis));
        PrLayoutTree* tree = prCssPresentationTree(page.presentation);
        PrLayoutNode hit = kPrLayoutNodeNone;
        prLayoutTreeHitTest(tree, prLayoutVecFromPx(PrVec2{30, 10}), &hit, 1);
        CHECK(hit != page.node("c"));
        prLayoutTreeHitTest(tree, prLayoutVecFromPx(PrVec2{10, 30}), &hit, 1);
        CHECK(hit != page.node("c"));
        prLayoutTreeHitTest(tree, prLayoutVecFromPx(PrVec2{10, 10}), &hit, 1);
        CHECK(hit == page.node("c"));
        CHECK(verified(page.presentation));
    }
}

TEST_CASE("overflow clip clips without making a scroll container or a formatting context") {
    Page page("<style>body { margin: 0 } p { margin: 20px 0 }</style>"
        "<div id=clip style='overflow: clip; height: 50px'><p id=p>x</p><div style='height: 200px'></div></div>"
        "<div id=hidden style='overflow: hidden; height: 50px'><p id=q>x</p></div>");
    CHECK(page.box("clip").overflowY == PrLayoutOverflow_Clip);
    // Its child's margin collapses through it, as through a block whose overflow is visible.
    CHECK(page.bounds("clip").top == 20.0f);
    CHECK(page.bounds("p").top == 20.0f);
    PrLayoutScrollInfo info{};
    REQUIRE(prLayoutNodeScrollInfo(prCssPresentationTree(page.presentation), page.node("clip"), &info));
    CHECK(!info.scrollContainer);
    REQUIRE(prLayoutNodeScrollInfo(prCssPresentationTree(page.presentation), page.node("hidden"), &info));
    CHECK(info.scrollContainer);
    CHECK(verified(page.presentation));
}

TEST_CASE("an update restyles what changed, and keeps the rest") {
    Page page("<style>.x { color: red } .wide { width: 50px } .gone { display: none }</style>"
        "<div id=outer><div id=a>a</div><div id=b>b</div><p id=c>c</p></div>");
    CHECK(verified(page.presentation));

    // Nothing changed.
    CHECK(update(page).elementsStyled == 0);

    // A class on a leaf restyles the leaf alone.
    prDomElementSetAttribute(byId(page, "a"), "class", "x");
    CHECK(update(page).elementsStyled == 1);
    CHECK(prLayoutTreeStats(prCssPresentationTree(page.presentation)).blocksLaidOut == 0);

    // An attribute that no selector reads restyles nothing.
    prDomElementSetAttribute(byId(page, "a"), "data-anything", "1");
    CHECK(update(page).elementsStyled == 0);

    // An inherited value restyles the children that take it; a value that does not inherit restyles none.
    prDomElementSetAttribute(byId(page, "outer"), "style", "color: blue");
    CHECK(update(page).elementsStyled == 4);
    prDomElementSetAttribute(byId(page, "outer"), "style", "color: blue; background-color: green");
    CHECK(update(page).elementsStyled == 1);

    // A size lays out the box and its ancestors, and keeps its siblings.
    prDomElementSetAttribute(byId(page, "b"), "class", "wide");
    PrCssPresentationStats stats = update(page);
    CHECK(stats.elementsStyled == 1);
    CHECK(prLayoutTreeStats(prCssPresentationTree(page.presentation)).blocksReused == 2);

    // Text changes no style.
    prDomNodeSetTextContent(prDomElementAsNode(byId(page, "c")), "more text");
    CHECK(update(page).elementsStyled == 0);

    // A new element is styled and given a box; a removed one's box is erased.
    PrDomElement* added = nullptr;
    REQUIRE(prDomElementCreate(page.document, "div", nullptr, &added) == PrStatus_Ok);
    prDomNodeAppendChild(prDomElementAsNode(byId(page, "outer")), prDomElementAsNode(added));
    stats = update(page);
    CHECK(stats.elementsStyled == 1);
    CHECK(stats.boxesCreated == 1);
    prDomNodeRemoveChild(prDomElementAsNode(byId(page, "outer")), prDomElementAsNode(byId(page, "a")));
    stats = update(page);
    CHECK(stats.elementsStyled == 0);
    CHECK(stats.boxesErased == 1);

    // display: none erases a box, with the boxes of its subtree, and removing it creates them again.
    prDomElementSetAttribute(byId(page, "b"), "class", "gone");
    stats = update(page);
    CHECK(stats.boxesErased == 1);
    prDomElementSetAttribute(byId(page, "b"), "class", "");
    stats = update(page);
    CHECK(stats.boxesCreated == 2);
}

TEST_CASE("a change to the root's font size restyles what reads rem, whichever size it changes from") {
    // #r's parent computes the same values whatever the root's size, so only rem reaches #r.
    Page page("<style>html { font-size: 2rem } #fixed { font-size: 10px } #r { padding-left: 1rem }</style>"
        "<div id=fixed><div id=r>text</div></div>");
    // rem in the root's own font-size is relative to the initial size.
    CHECK(px(page.box("r").padding[PrRectSide_Left]) == 32.0f);
    PrDomElement* root = prDomDocumentElement(page.document);
    prDomElementSetAttribute(root, "style", "font-size: 20px");
    update(page);
    CHECK(px(page.box("r").padding[PrRectSide_Left]) == 20.0f);
    prDomElementSetAttribute(root, "style", "font-size: 16px");
    update(page);
    CHECK(px(page.box("r").padding[PrRectSide_Left]) == 16.0f);
    // The root's rem stays relative to the initial size as the root's size changes.
    prDomElementRemoveAttribute(root, "style");
    update(page);
    CHECK(px(page.box("r").padding[PrRectSide_Left]) == 32.0f);
}

TEST_CASE("a rule inserted, removed or edited restyles the elements its selectors file under") {
    Page page("<style>.x { color: red }</style><style id=own></style>"
        "<div id=a class=card><span id=s>s</span><p>p</p></div><div id=b><span>t</span></div><em>e</em>");
    PrCssStyleSheetList* sheets = prCssDocumentStyleSheets(page.document);
    REQUIRE(prCssStyleSheetListLength(sheets) == 2);
    PrCssStyleSheet* own = prCssStyleSheetListStyleSheetAt(sheets, 1);
    CHECK(update(page).elementsStyled == 0);

    // A rule whose subjects are spans restyles the two spans, and so does its removal.
    REQUIRE(prCssStyleSheetInsertRule(own, ".card span { color: rgb(0, 120, 0) }", 0, nullptr) == PrStatus_Ok);
    CHECK(update(page).elementsStyled == 2);
    REQUIRE(prCssStyleSheetDeleteRule(own, 0) == PrStatus_Ok);
    CHECK(update(page).elementsStyled == 2);

    // A rule in a @media rule restyles by its own selectors; an edit of a rule's declarations restyles what it matches.
    REQUIRE(prCssStyleSheetInsertRule(own, "@media all { #b { width: 10px } }", 0, nullptr) == PrStatus_Ok);
    CHECK(update(page).elementsStyled == 1);
    REQUIRE(prCssStyleSheetInsertRule(own, "em { color: blue }", 0, nullptr) == PrStatus_Ok);
    CHECK(update(page).elementsStyled == 1);
    PrCssStyleRule* rule = prCssStyleRuleQuery(prCssRuleListRuleAt(prCssStyleSheetCssRules(own), 0));
    REQUIRE(rule != nullptr);
    PrCssDeclarationName color = prCssDeclarationNameFromProperty(PrCssProperty_Color);
    prCssStyleDeclarationSetProperty(prCssStylePropertiesAsCssStyleDeclaration(prCssStyleRuleStyle(rule)), &color,
        "green", false);
    CHECK(update(page).elementsStyled == 1);

    // A rule that a selector with no feature can match restyles every element.
    REQUIRE(prCssStyleSheetInsertRule(own, ":first-child { color: blue }", 0, nullptr) == PrStatus_Ok);
    CHECK(update(page).elementsStyled == 11);
}

TEST_CASE("a nested rule inserted or removed restyles what its resolved selectors file under") {
    Page page("<style id=own>.card { }</style><div id=a class=card><span>s</span></div><div><span>t</span></div>");
    PrCssStyleSheet* own = prCssStyleSheetListStyleSheetAt(prCssDocumentStyleSheets(page.document), 0);
    PrCssGroupingRule* card = prCssGroupingRuleQuery(prCssRuleListRuleAt(prCssStyleSheetCssRules(own), 0));
    REQUIRE(card != nullptr);
    CHECK(update(page).elementsStyled == 0);

    // A nested style rule restyles by its own subjects, both spans.
    REQUIRE(prCssGroupingRuleInsertRule(card, "span { width: 10px }", 0, nullptr) == PrStatus_Ok);
    CHECK(update(page).elementsStyled == 2);
    REQUIRE(prCssGroupingRuleDeleteRule(card, 0) == PrStatus_Ok);
    CHECK(update(page).elementsStyled == 2);

    // A group rule's declarations style what the style rule around it styles, which the group rule does not name.
    REQUIRE(prCssGroupingRuleInsertRule(card, "@supports (width: 0) { width: 10px }", 0, nullptr) == PrStatus_Ok);
    update(page);
    CHECK(px(page.box("a").width) == 10.0f);
    REQUIRE(prCssGroupingRuleDeleteRule(card, 0) == PrStatus_Ok);
    update(page);
    CHECK(px(page.box("a").width) != 10.0f);
}

TEST_CASE("selectors that combine elements restyle what a change reaches") {
    Page page("<style>.on .inner { color: red } .on + p { color: blue } li:first-child { color: green }</style>"
        "<div id=d><span class=inner id=i>x</span></div><p id=p>p</p><ul id=u><li id=l1>1</li></ul>");
    // A class on an ancestor restyles its descendants, and on a sibling its later siblings.
    prDomElementSetAttribute(byId(page, "d"), "class", "on");
    update(page);
    CHECK(prColorFromColor16(page.color("i").color).r == 1.0f);
    CHECK(prColorFromColor16(page.color("p").color).b == 1.0f);
    // A child added before another changes which is first.
    PrDomElement* first = nullptr;
    REQUIRE(prDomElementCreate(page.document, "li", nullptr, &first) == PrStatus_Ok);
    prDomNodeInsertBefore(prDomElementAsNode(byId(page, "u")), prDomElementAsNode(first), prDomElementAsNode(byId(page, "l1")));
    update(page);
    CHECK(prColorFromColor16(page.color("l1").color).g == 0.0f);
}

TEST_CASE("a change to what makes an element a scope's root or limit restyles its subtree") {
    // The scope's roots and limits decide the scopes of the elements at and below them.
    Page page("<style>@scope (.root) to (.stop) { p { width: 10px } }</style>"
        "<div id=d><section id=s><p id=p></p></section></div>");
    CHECK(px(page.box("p").width) != 10.0f);
    prDomElementSetAttribute(byId(page, "d"), "class", "root");
    update(page);
    CHECK(px(page.box("p").width) == 10.0f);
    prDomElementSetAttribute(byId(page, "s"), "class", "stop");
    update(page);
    CHECK(px(page.box("p").width) != 10.0f);
}

TEST_CASE("a change to the siblings that make an element a scope's root restyles its subtree") {
    Page page("<style>@scope (section:first-child) { p { width: 10px } }</style>"
        "<div id=d><section id=s><p id=p></p></section></div>");
    CHECK(px(page.box("p").width) == 10.0f);
    PrDomElement* before = nullptr;
    REQUIRE(prDomElementCreate(page.document, "div", nullptr, &before) == PrStatus_Ok);
    prDomNodeInsertBefore(prDomElementAsNode(byId(page, "d")), prDomElementAsNode(before), prDomElementAsNode(byId(page, "s")));
    update(page);
    CHECK(px(page.box("p").width) != 10.0f);
}

TEST_CASE("a computed style that one presentation filled is filled again by a later presentation of its document") {
    Page page("<div></div>");
    PrDomDocument* other = prHtmlDomParserParseFromString(nullptr, "<div id=a style='--a: 1'></div>",
        PrHtmlDomParserSupportedType_TextHtml);
    PrDomElement* a = prDomNodeGetElementById(prDomDocumentAsNode(other), "a");
    uint32_t sheetCount = 0;
    const PrCssUserAgentSheet* sheets = prHtmlUserAgentSheets(&sheetCount);
    PrCssPresentationDesc desc{
        .document = other,
        .font = page.defaultFont,
        .shaper = page.shaper,
        .agent = page.agent,
        .userAgentSheets = sheets,
        .userAgentSheetCount = sheetCount,
    };
    const PrCssStyleDeclaration* computed = prCssStylePropertiesAsCssStyleDeclaration(prCssElementComputedStyle(a, ""));
    PrCssPresentation* first = prCssPresentationCreate(&desc);
    uint32_t before = prCssStyleDeclarationLength(computed);
    prCssPresentationDestroy(first);
    // The next presentation may take the address of the first, and has made as many updates when the style is read.
    prDomElementSetAttribute(a, "style", "--a: 1; --b: 2");
    PrCssPresentation* second = prCssPresentationCreate(&desc);
    CHECK(prCssStyleDeclarationLength(computed) == before + 1);
    prCssPresentationDestroy(second);
    prDomDocumentRelease(other);
}

TEST_CASE("a hit passes through a replaced element that takes no pointer to the box beneath it") {
    // The topmost box is the image's, which takes no pointer, so the hit is the link that holds it, as apple.com's
    // navigation draws its labels.
    Page page("<!doctype html><style>body { margin: 0 } a { display: block; width: 40px; height: 20px }"
        "svg { pointer-events: none; display: block }</style>"
        "<a id=a href=#><svg width=40 height=20><rect width=40 height=20 /></svg></a>");
    CHECK(prCssPresentationHitTest(page.presentation, prLayoutVecFromPx(PrVec2{5, 5})) == prDomElementAsNode(byId(page, "a")));
}

TEST_CASE("queries between a removal and the next update answer no node that left the document") {
    Page page("<style>body { margin: 0 } div { height: 20px }</style><div id=a></div><div id=b></div>");
    PrDomNode* a = prDomElementAsNode(byId(page, "a"));
    CHECK(prCssPresentationHitTest(page.presentation, prLayoutVecFromPx(PrVec2{5, 5})) == a);
    // The test's reference keeps the removed node alive to be asked about.
    prDomNodeRetain(a);
    prDomNodeRemoveChild(prDomNodeParentNode(a), a);
    // The tree is as the last update laid it out, but the node that it presents is gone.
    CHECK(prCssPresentationHitTest(page.presentation, prLayoutVecFromPx(PrVec2{5, 5})) != a);
    CHECK(prCssPresentationLayoutNode(page.presentation, a) == kPrLayoutNodeNone);
    update(page);
    PrDomNode* hit = prCssPresentationHitTest(page.presentation, prLayoutVecFromPx(PrVec2{5, 5}));
    CHECK(hit == prDomElementAsNode(byId(page, "b")));
    prDomNodeRelease(a);
}

TEST_CASE("a child added restyles a sibling's subtree only where a selector reads the sibling's place from below it") {
    Page page("<style>.s:last-child { background-color: blue } .t:last-child p { color: red }</style>"
        "<div id=a><div class=s id=s1><p>1</p><p>2</p><p>3</p></div></div>"
        "<div id=b><div class=t id=t1><p id=p1>1</p><p>2</p><p>3</p></div></div>");
    CHECK(prColorFromColor16(page.color("p1").color).r > 0.0f);

    // The section that was last is restyled, but not its paragraphs, which no selector reaches through the section's
    // position.
    PrDomElement* added = nullptr;
    REQUIRE(prDomElementCreate(page.document, "div", nullptr, &added) == PrStatus_Ok);
    prDomElementSetAttribute(added, "class", "s");
    prDomNodeAppendChild(prDomElementAsNode(byId(page, "a")), prDomElementAsNode(added));
    CHECK(update(page).elementsStyled == 2);

    // The paragraphs of the section that was last are restyled, because a selector reaches them through the section's
    // position.
    REQUIRE(prDomElementCreate(page.document, "div", nullptr, &added) == PrStatus_Ok);
    prDomElementSetAttribute(added, "class", "t");
    prDomNodeAppendChild(prDomElementAsNode(byId(page, "b")), prDomElementAsNode(added));
    CHECK(update(page).elementsStyled == 5);
    CHECK(prColorFromColor16(page.color("p1").color).r == 0.0f);
}

TEST_CASE("a child added restyles its siblings only where a selector read their places") {
    Page page("<style>li:last-child { color: green } .c { --a: 1 } .c.z { background-color: blue } p:empty { color: red }"
        "h1 + p { color: red } h2 ~ i { color: blue } b:nth-last-child(3) { color: green }</style><p id=e></p>"
        "<div id=s><p id=s1>1</p><p id=s2>2</p></div><div id=t><i id=t1>1</i><i id=t2>2</i></div>"
        "<div id=n><b id=n1>1</b><b id=n2>2</b></div><div id=d><span>a</span><span>b</span><span>c</span></div>"
        "<ul id=u><li id=l1>1</li><li id=l2>2</li></ul><div id=c class=c><b>x</b><b>y</b></div>");
    PrDomElement* added = nullptr;
    REQUIRE(prDomElementCreate(page.document, "span", nullptr, &added) == PrStatus_Ok);
    prDomNodeAppendChild(prDomElementAsNode(byId(page, "d")), prDomElementAsNode(added));
    CHECK(update(page).elementsStyled == 1);

    // The list's last child changes: the child added and the one that was last are restyled, and not the first.
    REQUIRE(prDomElementCreate(page.document, "li", nullptr, &added) == PrStatus_Ok);
    prDomElementSetAttribute(added, "id", "l3");
    prDomNodeAppendChild(prDomElementAsNode(byId(page, "u")), prDomElementAsNode(added));
    CHECK(update(page).elementsStyled == 2);
    CHECK(prColorFromColor16(page.color("l2").color).g == 0.0f);
    CHECK(prColorFromColor16(page.color("l3").color).g > 0.0f);
    prDomNodeRemove(prDomElementAsNode(added));
    CHECK(update(page).elementsStyled == 1);
    CHECK(prColorFromColor16(page.color("l2").color).g > 0.0f);

    // A lone `+` restyles the element after the change, and `~` and :nth-last-child() every element after or before.
    PrDomElement* heading = nullptr;
    REQUIRE(prDomElementCreate(page.document, "h1", nullptr, &heading) == PrStatus_Ok);
    prDomNodeInsertBefore(prDomElementAsNode(byId(page, "s")), prDomElementAsNode(heading),
        prDomElementAsNode(byId(page, "s1")));
    CHECK(update(page).elementsStyled == 2);
    CHECK(prColorFromColor16(page.color("s1").color).r > 0.0f);
    CHECK(prColorFromColor16(page.color("s2").color).r == 0.0f);
    REQUIRE(prDomElementCreate(page.document, "h2", nullptr, &heading) == PrStatus_Ok);
    prDomNodeInsertBefore(prDomElementAsNode(byId(page, "t")), prDomElementAsNode(heading),
        prDomElementAsNode(byId(page, "t1")));
    CHECK(update(page).elementsStyled == 3);
    CHECK(prColorFromColor16(page.color("t2").color).b > 0.0f);
    REQUIRE(prDomElementCreate(page.document, "b", nullptr, &added) == PrStatus_Ok);
    prDomNodeAppendChild(prDomElementAsNode(byId(page, "n")), prDomElementAsNode(added));
    CHECK(update(page).elementsStyled == 3);
    CHECK(prColorFromColor16(page.color("n1").color).g > 0.0f);
    CHECK(prColorFromColor16(page.color("n2").color).g == 0.0f);

    // A child of an element that :empty tested restyles the element.
    prDomNodeSetTextContent(prDomElementAsNode(byId(page, "e")), "x");
    CHECK(update(page).elementsStyled == 1);
    CHECK(prColorFromColor16(page.color("e").color).r == 0.0f);

    // Custom properties computed again to the same values restyle no descendant.
    prDomElementSetAttribute(byId(page, "c"), "class", "c z");
    CHECK(update(page).elementsStyled == 1);
}

TEST_CASE("a new viewport restyles only where a style reads it, and new media only where a query answers otherwise") {
    Page page("<style>p { margin: 1em }</style><p>a</p><p>b</p>");
    prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{700, 600}));
    CHECK(prCssPresentationStats(page.presentation).elementsStyled == 0);
    Page units("<style>p { width: 10vw }</style><p id=p>a</p>");
    prHtmlPresentationUpdate(units.presentation, prLayoutVecFromPx(PrVec2{700, 600}));
    CHECK(prCssPresentationStats(units.presentation).elementsStyled == 5);
    CHECK(units.bounds("p").right - units.bounds("p").left == 70.0f);

    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.font = page.defaultFont;
    host.shaper = page.shaper;
    PrHtmlPage* htmlPage = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(htmlPage, "<style>@media (min-width: 500px) { p { color: red } }</style><p>a</p>",
        "about:blank", nullptr) == PrStatus_Ok);
    PrCssPresentation* presentation = prHtmlPagePresentation(htmlPage);
    prHtmlPageSetMediaFeature(htmlPage, PrCssDescriptor_MediaWidth, "800px");
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    prHtmlPageSetMediaFeature(htmlPage, PrCssDescriptor_MediaWidth, "700px");
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(prCssPresentationStats(presentation).elementsStyled == 0);
    prHtmlPageSetMediaFeature(htmlPage, PrCssDescriptor_MediaWidth, "400px");
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(prCssPresentationStats(presentation).elementsStyled > 0);
    prHtmlPageDestroy(htmlPage);
}

TEST_CASE("a change restyles the elements whose selectors read the feature that changed") {
    Page page("<style>.on .inner { color: red } .on > b { color: blue } .lead ~ p { color: green }"
        "#key { width: 5px } #key[data-x] { width: 6px } .menu:hover .item { color: red }"
        ".self { color: blue } li:nth-child(odd of .pick) { color: red }</style>"
        "<div id=d><span class=inner id=i>x</span><span>y</span><b id=b>z</b><i><span class=inner>w</span></i>"
        "</div><p id=p1>p</p><p id=p2>p</p><p id=p3>p</p>"
        "<div id=m class=menu><span class=item id=item>a</span><span>b</span></div>"
        "<ul id=u><li id=l1>1</li><li id=l2>2</li><li id=l3>3</li></ul>");

    // A class on an ancestor restyles the descendants that its selectors name, and not the ancestor or the rest.
    prDomElementSetAttribute(byId(page, "d"), "class", "on");
    CHECK(update(page).elementsStyled == 3);
    CHECK(prColorFromColor16(page.color("i").color).r == 1.0f);
    CHECK(prColorFromColor16(page.color("b").color).b == 1.0f);
    // The same classes in another order change nothing, and a class that no selector reads restyles nothing.
    prDomElementSetAttribute(byId(page, "d"), "class", " on  unread ");
    CHECK(update(page).elementsStyled == 0);
    // A class of the subject restyles the element alone.
    prDomElementSetAttribute(byId(page, "p2"), "class", "self");
    CHECK(update(page).elementsStyled == 1);

    // A class left of a sibling combinator restyles the later siblings, with their subtrees: two paragraphs, the menu
    // and the list.
    prDomElementSetAttribute(byId(page, "p1"), "class", "lead");
    CHECK(update(page).elementsStyled == 9);
    CHECK(prColorFromColor16(page.color("p3").color).g > 0.0f);

    // An ID and an attribute that the selectors name restyle the element.
    prDomElementSetAttribute(byId(page, "p3"), "id", "key");
    CHECK(update(page).elementsStyled == 1);
    CHECK(px(page.box("key").width) == 5.0f);
    prDomElementSetAttribute(byId(page, "key"), "data-x", "");
    CHECK(update(page).elementsStyled == 1);
    CHECK(px(page.box("key").width) == 6.0f);

    // A state restyles the descendants that its selectors name.
    prHtmlDocumentSetHover(page.document, byId(page, "m"));
    CHECK(update(page).elementsStyled == 1);
    CHECK(prColorFromColor16(page.color("item").color).r == 1.0f);
    prHtmlDocumentSetHover(page.document, nullptr);
    CHECK(update(page).elementsStyled == 1);
    // A state changes what the compound reads only on an element that carries the compound's feature.
    prHtmlDocumentSetHover(page.document, byId(page, "d"));
    CHECK(update(page).elementsStyled == 0);
    prHtmlDocumentSetHover(page.document, nullptr);
    CHECK(update(page).elementsStyled == 0);

    // A class in an `of` selector changes which siblings count.
    prDomElementSetAttribute(byId(page, "l2"), "class", "pick");
    update(page);
    CHECK(prColorFromColor16(page.color("l2").color).r == 1.0f);
    prDomElementSetAttribute(byId(page, "l1"), "class", "pick");
    update(page);
    CHECK(prColorFromColor16(page.color("l1").color).r == 1.0f);
    CHECK(prColorFromColor16(page.color("l2").color).r == 0.0f);
}

TEST_CASE("a restyle of whole subtrees divides its work among a pool's threads, and gives the styles one thread does") {
    String html = "<style>.row:nth-child(odd) { color: blue } .row .cell { padding-left: 2px }"
        ".dark * { color: white; background-color: black } :root { --gap: 3px }"
        ".cell { margin-top: var(--gap) } :disabled { color: gray } input:default { width: 3px }"
        "</style><form id=f></form><div id=top>";
    for (uint32_t row = 0; row < 100; ++row) {
        // States that the selectors read, one of which looks up the form by ID.
        html.append("<div class=row><input type=submit form=f>");
        for (uint32_t cell = 0; cell < 8; ++cell)
            formatTo(html, "<span class=cell style='width: {}px'>x</span>", cell);
        html.append("</div>");
    }
    html.append("</div>");
    HostPool pool(4);
    Page parallel(html, PrVec2{800, 600}, withPool(pool));
    Page serial(html);
    PrCssPresentationStats stats = parallel.loaded;
    CHECK(pool.widest > 1);
    CHECK(stats.elementsStyledAhead > 900);
    CHECK(serial.loaded.elementsStyledAhead == 0);
    CHECK(verified(parallel.presentation));
    CHECK(stats.elementsStyled == serial.loaded.elementsStyled);

    // A class on an ancestor that restyles its whole subtree: the rows, their inputs and their cells.
    Page* const pages[] = {&parallel, &serial};
    PrCssPresentationStats changed[2];
    for (uint32_t i = 0; i < 2; ++i) {
        prDomElementSetAttribute(byId(*pages[i], "top"), "class", "dark");
        changed[i] = update(*pages[i]);
        CHECK(changed[i].elementsStyled == 1000);
    }
    CHECK(changed[0].elementsStyledAhead == 1000);
    CHECK(verified(parallel.presentation));
}

TEST_CASE("a parallel restyle under an element with a running transition inherits what the transition presents") {
    // The threads compute each style under its parent's style from the cascade, which a running transition is not part
    // of.
    String html = "<style>.x { color: black; transition: color 1s linear } .x.on { color: red }"
        " .dark * { padding-left: 1px }</style><div id=top><div id=a class=x>";
    for (uint32_t i = 0; i < 600; ++i)
        html.append("<span>x</span>");
    html.append("</div></div>");
    HostPool pool(4);
    Page page(html, PrVec2{800, 600}, withPool(pool));
    prCssPresentationSetTime(page.presentation, 0);
    update(page);
    prDomElementSetAttribute(byId(page, "a"), "class", "x on");
    update(page);
    prCssPresentationSetTime(page.presentation, 500);
    update(page);
    prDomElementSetAttribute(byId(page, "top"), "class", "dark");
    uint32_t loops = pool.loops;
    PrCssPresentationStats stats = update(page);
    CHECK(pool.loops > loops);
    CHECK(stats.elementsStyledAhead > 0);
    CHECK(verified(page.presentation));
}

TEST_CASE("a parallel restyle under an element with a running transition restyles its grandchildren under it too") {
    // Each child's style computed ahead is dropped, since its parent presents the transition. A child with a style
    // attribute keeps no other reference to the style, and the walk computes the child's style again, perhaps at the
    // address that the dropped one had. The grandchildren computed ahead under the dropped style are dropped too.
    String html = "<style>.x { font-size: 10px; transition: font-size 1s linear } .x.on { font-size: 20px }"
        " .dark * { padding-left: 1px }</style><div id=top><div id=a class=x>";
    for (uint32_t i = 0; i < 300; ++i)
        html.append("<span style='margin-left: 1px'><b>x</b></span>");
    html.append("</div></div>");
    HostPool pool(4);
    Page page(html, PrVec2{800, 600}, withPool(pool));
    prCssPresentationSetTime(page.presentation, 0);
    update(page);
    prDomElementSetAttribute(byId(page, "a"), "class", "x on");
    update(page);
    prCssPresentationSetTime(page.presentation, 500);
    update(page);
    prDomElementSetAttribute(byId(page, "top"), "class", "dark");
    uint32_t loops = pool.loops;
    PrCssPresentationStats stats = update(page);
    CHECK(pool.loops > loops);
    CHECK(stats.elementsStyledAhead > 0);
    CHECK(verified(page.presentation));
}

TEST_CASE("a transition repaints, relayouts or composites as its property says, frame by frame") {
    Page page("<style>body { margin: 0 } div { height: 10px; transition: all 1s linear }"
        "#paint { background-color: rgb(255, 0, 0) } #paint.on { background-color: rgb(0, 0, 255) }"
        "#size { width: 100px } #size.on { width: 200px }#fade { opacity: 0.8 } #fade.on { opacity: 0.2 }</style>"
        "<div id=paint></div><div id=size></div><div id=fade>text</div>");
    frame(page, 0);

    // A background color repaints its box's stacking context, and lays out nothing.
    prDomElementSetAttribute(byId(page, "paint"), "class", "on");
    frame(page, 0);
    CHECK(prCssPresentationIsAnimating(page.presentation));
    PrLayoutTreeStats stats = frame(page, 500);
    CHECK(page.updated.elementsStyled == 0);
    CHECK(page.updated.elementsAnimated == 1);
    CHECK(stats.blocksLaidOut == 0);
    CHECK(stats.layersRecorded == 1);
    CHECK(prColorFromColor16(page.decoration("paint").background).r == doctest::Approx(0.5).epsilon(0.01));
    frame(page, 1000);
    CHECK(prColorFromColor16(page.decoration("paint").background).b == 1.0f);
    CHECK_FALSE(prCssPresentationIsAnimating(page.presentation));

    // A width lays out the box and its parent.
    prDomElementSetAttribute(byId(page, "size"), "class", "on");
    frame(page, 1000);
    stats = frame(page, 1250);
    CHECK(stats.blocksLaidOut >= 1);
    CHECK(px(page.box("size").width) == doctest::Approx(125));

    // Opacity is composited: the box is a layer that keeps its base opacity, and a compositor runs the transition's
    // track. Its frames style, lay out and record nothing.
    frame(page, 2000);
    prDomElementSetAttribute(byId(page, "fade"), "class", "on");
    frame(page, 2000);
    prCssPresentationSetTime(page.presentation, 2500);
    CHECK_FALSE(prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{800, 600})));
    prCssPresentationSettle(page.presentation);
    PrLayoutEffectStyle effects = page.effects("fade");
    CHECK(effects.layer);
    CHECK(effects.opacity == doctest::Approx(0.2));
    PrLayoutTrack track{};
    REQUIRE(prCssPresentationTracks(page.presentation, &track, 1) == 1);
    CHECK(track.node == page.node("fade"));
    float opacity = 0;
    PrMatrix4 matrix = prMatrix4Identity();
    REQUIRE(prLayoutTrackSample(&track, 2500, false, PrVec2{0, 0}, &opacity, &matrix));
    CHECK(double(opacity) == doctest::Approx(0.5));
    // A script reads the value that the compositor shows.
    PrCssDeclarationName name = prCssDeclarationNameFromProperty(PrCssProperty_Opacity);
    PrCssStyleDeclaration* computed =
        prCssStylePropertiesAsCssStyleDeclaration(prCssElementComputedStyle(byId(page, "fade"), PrStringView{}));
    PrRawString read = prCssStyleDeclarationGetPropertyValue(computed, &name);
    CHECK(prRawStringView(&read) == "0.5");
    prRawStringReset(&read);
    // A change midway transitions back from the current value, in the half of the duration that the reversed transition
    // had run (css-transitions-1/#reversing).
    prDomElementSetAttribute(byId(page, "fade"), "class", "");
    frame(page, 2500);
    REQUIRE(prCssPresentationTracks(page.presentation, &track, 1) == 1);
    REQUIRE(prLayoutTrackSample(&track, 2750, false, PrVec2{0, 0}, &opacity, &matrix));
    CHECK(double(opacity) == doctest::Approx(0.65));
    // Once it ends, the box is no longer a layer.
    frame(page, 4000);
    CHECK(prCssPresentationTracks(page.presentation, nullptr, 0) == 0);
    effects = page.effects("fade");
    CHECK_FALSE(effects.layer);
    CHECK(effects.opacity == doctest::Approx(0.8));
}

TEST_CASE("a script's animation starts at the frame that renders it, and plays, pauses and finishes") {
    Page page("<style>#a { height: 5px }</style><div id=a></div>");
    frame(page, 0);
    PrCssAnimation* animation = animateWidth(page, byId(page, "a"), 1000, PrCssFillMode_None);
    REQUIRE(prCssAnimationPlay(animation) == PrStatus_Ok);
    // Until a frame runs the play task, the animation is pending at its start, with no start time.
    CHECK(prCssAnimationPending(animation));
    CHECK(prF64IsNan(prCssAnimationStartTime(animation)));
    CHECK(prCssAnimationCurrentTime(animation) == 0);
    frame(page, 100);
    CHECK_FALSE(prCssAnimationPending(animation));
    CHECK(prCssAnimationStartTime(animation) == 100);
    frame(page, 600);
    CHECK(px(page.box("a").width) == doctest::Approx(60));
    CHECK(prCssAnimationPlayState(animation) == PrCssPlayState_Running);

    // A pause holds the time at which the frame runs its task.
    REQUIRE(prCssAnimationPause(animation) == PrStatus_Ok);
    CHECK(prCssAnimationPlayState(animation) == PrCssPlayState_Paused);
    frame(page, 700);
    CHECK(prCssAnimationCurrentTime(animation) == 600);
    frame(page, 900);
    CHECK(px(page.box("a").width) == doctest::Approx(70));

    // Finishing seeks to the end, which without a fill shows the base value.
    REQUIRE(prCssAnimationFinish(animation) == PrStatus_Ok);
    CHECK(prCssAnimationPlayState(animation) == PrCssPlayState_Finished);
    CHECK(prCssAnimationCurrentTime(animation) == 1000);
    frame(page, 1000);
    CHECK(page.box("a").width.bits == prLayoutLengthAuto().bits);
    prCssAnimationRelease(animation);
}

TEST_CASE("an animation plays backwards once reversed, and refuses to finish an infinite effect") {
    Page page("<style>#a { height: 5px }</style><div id=a></div>");
    frame(page, 0);
    PrCssAnimation* animation = animateWidth(page, byId(page, "a"), 1000, PrCssFillMode_Both);
    REQUIRE(prCssAnimationPlay(animation) == PrStatus_Ok);
    frame(page, 0);
    frame(page, 400);
    REQUIRE(prCssAnimationReverse(animation) == PrStatus_Ok);
    frame(page, 400);
    frame(page, 500);
    CHECK(prCssAnimationPlaybackRate(animation) == -1);
    CHECK(prCssAnimationCurrentTime(animation) == 300);
    CHECK(px(page.box("a").width) == doctest::Approx(40));

    PrCssEffectTiming timing = prCssEffectTimingDefault();
    timing.iterations = kPrF64Infinity;
    REQUIRE(prCssKeyframeEffectUpdateTiming(prCssAnimationEffect(animation), &timing, PrCssTimingMember_Iterations) ==
        PrStatus_Ok);
    prCssAnimationSetPlaybackRate(animation, 1);
    CHECK(prCssAnimationFinish(animation) == PrStatus_InvalidState);
    prCssAnimationRelease(animation);
}

TEST_CASE("keyframes are refused out of order, and those without offsets are spaced between the others") {
    Page page("<div id=a></div>");
    const PrCssKeyframeProperty width[] = {{"width", "10px"}};
    PrCssKeyframe frames[] = {
        {
            .offset = 0.5,
            .computedOffset = kPrF64Nan,
            .range = PrCssKeyword_Normal,
            .rangeOffset = 0,
            .easing = PrStringView{},
            .composite = PrCssComposite_Auto,
            .properties = width,
            .propertyCount = 1,
        },
        {
            .offset = 0.25,
            .computedOffset = kPrF64Nan,
            .range = PrCssKeyword_Normal,
            .rangeOffset = 0,
            .easing = PrStringView{},
            .composite = PrCssComposite_Auto,
            .properties = width,
            .propertyCount = 1,
        },
    };
    PrCssEffectTiming timing = prCssEffectTimingDefault();
    PrCssKeyframeEffect* effect = nullptr;
    CHECK(prCssKeyframeEffectCreate(page.document, byId(page, "a"), PrStringView{}, frames, 2, &timing, &effect) ==
        PrStatus_InvalidData);
    CHECK(effect == nullptr);
    frames[1].offset = kPrF64Nan;
    frames[1].easing = "bounce";
    CHECK(prCssKeyframeEffectCreate(page.document, byId(page, "a"), PrStringView{}, frames, 2, &timing, &effect) ==
        PrStatus_InvalidData);
    CHECK(prCssKeyframeEffectCreate(page.document, byId(page, "a"), "before", frames, 1, &timing, &effect) ==
        PrStatus_Syntax);

    // The first keyframe is at 0 unless it says otherwise, and the last at 1, with those between spaced evenly.
    PrCssKeyframe spaced[] = {
        {
            .offset = kPrF64Nan,
            .computedOffset = kPrF64Nan,
            .range = PrCssKeyword_Normal,
            .rangeOffset = 0,
            .easing = PrStringView{},
            .composite = PrCssComposite_Auto,
            .properties = width,
            .propertyCount = 1,
        },
        {
            .offset = kPrF64Nan,
            .computedOffset = kPrF64Nan,
            .range = PrCssKeyword_Normal,
            .rangeOffset = 0,
            .easing = "ease-in",
            .composite = PrCssComposite_Add,
            .properties = width,
            .propertyCount = 1,
        },
        {
            .offset = kPrF64Nan,
            .computedOffset = kPrF64Nan,
            .range = PrCssKeyword_Normal,
            .rangeOffset = 0,
            .easing = PrStringView{},
            .composite = PrCssComposite_Auto,
            .properties = width,
            .propertyCount = 1,
        },
        {
            .offset = 0.9,
            .computedOffset = kPrF64Nan,
            .range = PrCssKeyword_Normal,
            .rangeOffset = 0,
            .easing = PrStringView{},
            .composite = PrCssComposite_Auto,
            .properties = width,
            .propertyCount = 1,
        },
        {
            .offset = kPrF64Nan,
            .computedOffset = kPrF64Nan,
            .range = PrCssKeyword_Normal,
            .rangeOffset = 0,
            .easing = PrStringView{},
            .composite = PrCssComposite_Auto,
            .properties = width,
            .propertyCount = 1,
        },
    };
    REQUIRE(prCssKeyframeEffectCreate(page.document, byId(page, "a"), "::before", spaced, 5, &timing, &effect) ==
        PrStatus_Ok);
    CHECK(prCssKeyframeEffectPseudoElement(effect) == "::before");
    PrCssKeyframeList* read = prCssKeyframeListCreate();
    prCssKeyframeEffectKeyframes(effect, read);
    REQUIRE(prCssKeyframeListCount(read) == 5);
    const double offsets[] = {0, 0.3, 0.6, 0.9, 1};
    for (uint32_t i = 0; i < 5; ++i) {
        CAPTURE(i);
        CHECK(prCssKeyframeListFrame(read, i).computedOffset == doctest::Approx(offsets[i]));
        CHECK(prCssKeyframeListFrame(read, i).propertyCount == 1);
    }
    PrCssComputedKeyframe second = prCssKeyframeListFrame(read, 1);
    CHECK(prF64IsNan(second.offset));
    CHECK(second.easing == "ease-in");
    CHECK(second.composite == PrCssComposite_Add);
    PrStringView name = {};
    PrStringView value = {};
    prCssKeyframeListProperty(read, 2, 0, &name, &value);
    CHECK(name == "width");
    CHECK(value == "10px");
    prCssKeyframeListDestroy(read);
    prCssKeyframeEffectRelease(effect);
}

TEST_CASE("a document's animations are its CSS animations, then the animations of scripts, in composite order") {
    Page page("<style>@keyframes grow { to { width: 110px } } #a { height: 5px; animation: grow 1s linear }</style>"
        "<div id=a></div>");
    frame(page, 0);
    PrCssAnimation* script = animateWidth(page, byId(page, "a"), 1000, PrCssFillMode_None);
    REQUIRE(prCssAnimationPlay(script) == PrStatus_Ok);
    PrCssAnimation* found[4] = {};
    REQUIRE(prCssDocumentAnimations(page.document, nullptr, true, found, 4) == 2);
    CHECK(prCssAnimationKind(found[0]) == PrCssAnimationKind_Css);
    CHECK(prCssAnimationName(found[0]) == "grow");
    CHECK(found[1] == script);
    for (PrCssAnimation* animation : found)
        prCssAnimationRelease(animation);
    // A script's animation that fills over the same property as an earlier one replaces it once both are finished.
    PrCssAnimation* later = animateWidth(page, byId(page, "a"), 500, PrCssFillMode_Forwards);
    PrCssEffectTiming fills = prCssEffectTimingDefault();
    fills.fill = PrCssFillMode_Forwards;
    prCssKeyframeEffectUpdateTiming(prCssAnimationEffect(script), &fills, PrCssTimingMember_Fill);
    REQUIRE(prCssAnimationPlay(later) == PrStatus_Ok);
    frame(page, 100);
    frame(page, 2000);
    CHECK(prCssAnimationReplaceState(script) == PrCssReplaceState_Removed);
    CHECK(prCssAnimationReplaceState(later) == PrCssReplaceState_Active);
    prCssAnimationRelease(script);
    prCssAnimationRelease(later);
}

TEST_CASE("a document that no presentation shows has an inactive timeline, which never readies an animation") {
    PrDomDocument* document =
        prHtmlDomParserParseFromString(nullptr, "<div id=a></div>", PrHtmlDomParserSupportedType_TextHtml);
    PrCssTimeline* timeline = prCssDocumentTimeline(document);
    CHECK(prF64IsNan(prCssTimelineCurrentTime(timeline)));
    PrCssEffectTiming timing = prCssEffectTimingDefault();
    timing.duration = 1000;
    PrCssKeyframeEffect* effect = nullptr;
    PrDomElement* a = prDomNodeGetElementById(prDomDocumentAsNode(document), "a");
    REQUIRE(prCssKeyframeEffectCreate(document, a, PrStringView{}, nullptr, 0, &timing, &effect) == PrStatus_Ok);
    PrCssAnimation* animation = prCssAnimationCreate(document, effect, timeline);
    REQUIRE(prCssAnimationPlay(animation) == PrStatus_Ok);
    CHECK(prCssAnimationPending(animation));
    CHECK_FALSE(prCssAnimationRunning(animation));
    CHECK(prCssAnimationReverse(animation) == PrStatus_InvalidState);
    prCssAnimationRelease(animation);
    prCssKeyframeEffectRelease(effect);
    prDomNodeRelease(prDomDocumentAsNode(document));
}

TEST_CASE("a CSS animation runs its keyframes, iterations and direction") {
    Page page("<style>@keyframes grow { from { width: 10px } 50% { width: 60px } to { width: 110px } }"
        "#a { height: 5px; animation: grow 1s linear 2 alternate } #b { width: 7px }</style><div id=a></div><div id=b></div>");
    CHECK(prCssPresentationIsAnimating(page.presentation));
    frame(page, 250);
    CHECK(px(page.box("a").width) == doctest::Approx(35));
    frame(page, 1250);
    CHECK(px(page.box("a").width) == doctest::Approx(85));
    // After its iterations it shows the base value, which is auto.
    frame(page, 2500);
    CHECK(page.box("a").width.bits == prLayoutLengthAuto().bits);
    CHECK_FALSE(prCssPresentationIsAnimating(page.presentation));
    // Naming the animation on another element starts it there, at the time at which it is named.
    prDomElementSetAttribute(byId(page, "b"), "style", "animation: grow 2s linear forwards");
    frame(page, 3000);
    frame(page, 3500);
    CHECK(px(page.box("b").width) == doctest::Approx(35));
    frame(page, 6000);
    CHECK(px(page.box("b").width) == doctest::Approx(110));
}

TEST_CASE("an animation acts as will-change on the properties it animates while it is current or in effect") {
    // Before its delay ends the animation of scale and of position is current, so the box is transformed and stacks as
    // if will-change named them. Once it ends without a fill, neither applies. Filling forwards, both stay.
    Page page("<style>@keyframes k { from, to { scale: 1; position: static } }"
        "#a { animation: k 1s 1s } #b { animation: k 1s forwards }</style><div id=a></div><div id=b></div>");
    frame(page, 500);
    CHECK(page.box("a").transformed);
    CHECK(page.box("a").stacks);
    CHECK(page.box("a").holds == PrLayoutHeldBoxes_Absolute);
    frame(page, 1500);
    CHECK(page.box("a").transformed);
    frame(page, 2500);
    CHECK_FALSE(page.box("a").transformed);
    CHECK_FALSE(page.box("a").stacks);
    CHECK(page.box("a").holds == PrLayoutHeldBoxes_None);
    CHECK(page.box("b").transformed);
    CHECK(page.box("b").stacks);
}

TEST_CASE("a keyframe of initial, inherit or unset takes the value that the keyword gives in a declaration") {
    Page page("<style>@keyframes k { from { width: inherit; padding-left: initial; margin-left: unset } "
        "to { width: 110px; padding-left: 40px; margin-left: 40px } }"
        "#p { width: 50px } #a { padding-left: 20px; margin-left: 20px; animation: k 1s linear }</style>"
        "<div id=p><div id=a></div></div>");
    frame(page, 250);
    PrLayoutBoxStyle box = page.box("a");
    CHECK(px(box.width) == doctest::Approx(65));
    CHECK(px(box.padding[PrRectSide_Left]) == doctest::Approx(10));
    // margin-left is not inherited, so unset is its initial value.
    CHECK(px(box.margin[PrRectSide_Left]) == doctest::Approx(10));
    // The inherited keyframe follows the parent's value, although width does not inherit.
    prDomElementSetAttribute(byId(page, "p"), "style", "width: 10px");
    frame(page, 500);
    CHECK(px(page.box("a").width) == doctest::Approx(60));
}

TEST_CASE("a keyframe that adds or accumulates is composited onto the underlying value before interpolating") {
    Page page("<style>@keyframes k { from { width: 100px; animation-composition: replace } to { width: 200px } "
        "to { scale: 2 } }#a { width: 100px; scale: 3; animation: k 1s linear; animation-composition: add }"
        "#b { scale: 3; animation: k 1s linear; animation-composition: accumulate }</style><div id=a></div><div id=b></div>");
    frame(page, 250);
    // From 100px, which replaces, to 100px plus 200px.
    CHECK(px(page.box("a").width) == doctest::Approx(150));
    // A scale that adds multiplies, and one that accumulates adds its factors less one.
    CHECK(double(page.effects("a").transform.matrix.m[0][0]) == doctest::Approx(3 + (6 - 3) * 0.25));
    CHECK(double(page.effects("b").transform.matrix.m[0][0]) == doctest::Approx(3 + (4 - 3) * 0.25));
}

TEST_CASE("revert in a keyframe takes the user agent's value, and revert-layer the element's base value") {
    Page page("<style>@keyframes r { from, to { margin-top: 0px } 50% { margin-top: revert } }"
        "@keyframes l { from, to { width: 0px } 50% { width: revert-layer } }"
        "#r { margin-top: 0px; animation: r 1s linear } #l { width: 100px; animation: l 1s linear }</style>"
        "<h1 id=r></h1><h1 id=ref></h1><div id=l></div>");
    frame(page, 500);
    CHECK(resolved(page, "r", PrCssProperty_MarginTop) == resolved(page, "ref", PrCssProperty_MarginTop));
    CHECK(resolved(page, "r", PrCssProperty_MarginTop) != "0px");
    CHECK(resolved(page, "l", PrCssProperty_Width) == "100px");
    frame(page, 750);
    CHECK(resolved(page, "l", PrCssProperty_Width) == "50px");
}

TEST_CASE("path data interpolates argument by argument between paths of the same commands") {
    Page page("<style>@keyframes rise { from { d: path('M 20 50 L 80 50') } to { d: path('M 20 50 L 80 10') } }"
        "@keyframes mixed { from { d: path('m 10 20 l 40 50 z l 40 60') } to { d: path('M 210 220 L 170 190 Z L 90 120') } }"
        "@keyframes sweep { from { d: path('M 0 0 A 5 5 0 0 0 10 0') } to { d: path('M 0 0 A 5 5 0 0 1 10 0') } }"
        "@keyframes close { from { d: path('M 0 0 L 10 0') } to { d: path('M 0 0 L 10 0 Z') } }"
        "@keyframes down { from { d: path('M 0 10') } to { d: path('M 0 -10') } }"
        "@keyframes add { from { d: path('M 1 2 L 3 4'); animation-composition: add } "
        "to { d: path('M 1 2 L 3 4'); animation-composition: add } }path { animation: 1s linear }</style>"
        "<svg><path id=rise style='animation-name: rise'/><path id=mixed style='animation-name: mixed'/>"
        "<path id=sweep style='animation-name: sweep'/><path id=close style='animation-name: close'/>"
        "<path id=add d='M 10 20 L 30 40' style='animation-name: add'/><path id=down style='animation-name: down'/></svg>");
    frame(page, 250);
    CHECK(resolved(page, "rise", PrCssProperty_D) == "path(\"M 20 50 L 80 40\")");
    // Paths interpolate in absolute coordinates, whether their commands are relative or not.
    CHECK(resolved(page, "mixed", PrCssProperty_D) == "path(\"M 60 70 L 80 100 Z L 60 90\")");
    // A flag above zero is set.
    CHECK(resolved(page, "sweep", PrCssProperty_D) == "path(\"M 0 0 A 5 5 0 0 1 10 0\")");
    // Paths of other commands switch halfway.
    CHECK(resolved(page, "close", PrCssProperty_D) == "path(\"M 0 0 L 10 0\")");
    // A keyframe that adds sums its arguments with the underlying path's.
    CHECK(resolved(page, "add", PrCssProperty_D) == "path(\"M 11 22 L 33 44\")");
    frame(page, 750);
    CHECK(resolved(page, "close", PrCssProperty_D) == "path(\"M 0 0 L 10 0 Z\")");
    // Path data has no range: a coordinate passes below zero, whatever the property's numbers allow.
    CHECK(resolved(page, "down", PrCssProperty_D) == "path(\"M 0 -5\")");
}

TEST_CASE("filter lists interpolate function by function, padding the shorter list with initial values") {
    Page page("<style>@keyframes pad { from { filter: blur(10px) } to { filter: blur(20px) sepia(1) } }"
        "@keyframes grow { from { filter: none } to { filter: opacity(0.5) drop-shadow(red 10px 0px) } }"
        "@keyframes other { from { filter: blur(10px) } to { filter: sepia(1) } }"
        "@keyframes add { to { filter: sepia(1); animation-composition: add } }"
        "@keyframes acc { from, to { filter: blur(4px); animation-composition: accumulate } }div { animation: 1s linear }"
        "#pad { animation-name: pad } #grow { animation-name: grow } #other { animation-name: other }"
        "#add { filter: blur(4px); animation-name: add } #acc { filter: blur(6px); animation-name: acc }"
        "</style><div id=pad></div><div id=grow></div><div id=other></div><div id=add></div><div id=acc></div>");
    frame(page, 250);
    CHECK(resolved(page, "pad", PrCssProperty_Filter) == "blur(12.5px) sepia(0.25)");
    // none stands for the initial values of the other list's functions. A shadow's initial color is transparent.
    CHECK(resolved(page, "grow", PrCssProperty_Filter) == "opacity(0.875) drop-shadow(rgba(255, 0, 0, 0.25) 2.5px 0px 0px)");
    // Lists of other functions switch halfway.
    CHECK(resolved(page, "other", PrCssProperty_Filter) == "blur(10px)");
    // Addition appends the keyframe's list to the underlying list. Accumulation sums functions of the same name.
    CHECK(resolved(page, "add", PrCssProperty_Filter) == "blur(4px) sepia(0.25)");
    CHECK(resolved(page, "acc", PrCssProperty_Filter) == "blur(10px)");
}

TEST_CASE("filter() images of one input interpolate by their filter lists, and other images switch halfway") {
    Page page("<style>@keyframes gray { from { background-image: filter(linear-gradient(red, blue), grayscale(0)), "
        "none } to { background-image: filter(linear-gradient(red, blue), grayscale(1)), none } }"
        "@keyframes other { from { background-image: filter(linear-gradient(red, blue), grayscale(0)) } "
        "to { background-image: filter(linear-gradient(red, lime), grayscale(1)) } }"
        "@keyframes mask { from { mask-image: filter(url(a.png), blur(0px)) } to { mask-image: filter(url(a.png), blur(8px)) } }"
        "div { animation: 1s linear } #gray { animation-name: gray } #other { animation-name: other }"
        "#mask { animation-name: mask }</style><div id=gray></div><div id=other></div><div id=mask></div>");
    frame(page, 250);
    CHECK(resolved(page, "gray", PrCssProperty_BackgroundImage) == "filter(linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255)), grayscale(0.25)), none");
    CHECK(resolved(page, "other", PrCssProperty_BackgroundImage) == "filter(linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255)), grayscale(0))");
    CHECK(resolved(page, "mask", PrCssProperty_MaskImage) == "filter(url(\"a.png\"), blur(2px))");
}

TEST_CASE("cross-fade()s of the same images interpolate their percentages, and other pairs of images switch halfway") {
    // A percentage that only one side gives takes the share that the other side's omitted one would.
    Page page("<style>@keyframes fade { from { background-image: cross-fade(url(a.png) 20%, url(b.png)) } "
        "to { background-image: cross-fade(url(a.png) 60%, url(b.png)) } }"
        "@keyframes share { from { background-image: cross-fade(url(a.png), url(b.png) 80%) } "
        "to { background-image: cross-fade(url(a.png) 60%, url(b.png) 40%) } }"
        "@keyframes other { from { background-image: cross-fade(url(a.png) 20%, url(b.png)) } "
        "to { background-image: cross-fade(url(c.png) 60%, url(b.png)) } }"
        "@keyframes plain { from { background-image: url(a.png) } to { background-image: url(b.png) } }"
        "div { animation: 1s linear } #fade { animation-name: fade } #share { animation-name: share }"
        "#other { animation-name: other } #plain { animation-name: plain }</style>"
        "<div id=fade></div><div id=share></div><div id=other></div><div id=plain></div>");
    frame(page, 250);
    CHECK(resolved(page, "fade", PrCssProperty_BackgroundImage) == R"(cross-fade(url("a.png") 30%, url("b.png")))");
    CHECK(resolved(page, "share", PrCssProperty_BackgroundImage) == R"(cross-fade(url("a.png") 30%, url("b.png") 70%))");
    CHECK(resolved(page, "other", PrCssProperty_BackgroundImage) == R"(cross-fade(url("a.png") 20%, url("b.png")))");
    CHECK(resolved(page, "plain", PrCssProperty_BackgroundImage) == R"(url("a.png"))");
}

TEST_CASE("basic shapes interpolate where their kinds agree, and clip interpolates each edge") {
    Page page("<style>@keyframes circle { from { clip-path: circle(10px at 0px 0px) } to { clip-path: circle(50px at 100% 40px) } }"
        "@keyframes inset { from { clip-path: inset(0px) } to { clip-path: xywh(10px 20px 50% 40px) } }"
        "@keyframes box { from { clip-path: circle(10px) } to { clip-path: circle(10px) padding-box } }"
        "@keyframes rect { from { clip: rect(0px, 100px, 50px, 0px) } to { clip: rect(20px, 140px, 90px, 40px) } }"
        "div { position: absolute; animation: 1s linear }"
        "#circle { animation-name: circle } #inset { animation-name: inset } #box { animation-name: box }"
        "#rect { animation-name: rect }</style>"
        "<div id=circle></div><div id=inset></div><div id=box></div><div id=rect></div>");
    frame(page, 250);
    CHECK(resolved(page, "circle", PrCssProperty_ClipPath) == "circle(20px at 25% 10px)");
    CHECK(resolved(page, "inset", PrCssProperty_ClipPath) == "inset(5px calc(12.5% - 2.5px) calc(25% - 15px) 2.5px)");
    // Shapes in other reference boxes switch halfway.
    CHECK(resolved(page, "box", PrCssProperty_ClipPath) == "circle(10px)");
    CHECK(resolved(page, "rect", PrCssProperty_Clip) == "rect(5px 110px 60px 10px)");
}

TEST_CASE("xywh() and rect() compute to inset(), and a shadow's current color to the element's color") {
    Page page("<div id=xywh style='clip-path: xywh(10px 20px 30% 40px round 5px)'></div>"
        "<div id=rect style='clip-path: rect(10px auto 30px 5px)'></div>"
        "<div id=shadow style='color: blue; filter: drop-shadow(1px 2px)'></div>");
    CHECK(resolved(page, "xywh", PrCssProperty_ClipPath) == "inset(20px calc(70% - 10px) calc(100% - 60px) 10px round 5px)");
    CHECK(resolved(page, "rect", PrCssProperty_ClipPath) == "inset(10px 0% calc(100% - 30px) 5px)");
    CHECK(resolved(page, "shadow", PrCssProperty_Filter) == "drop-shadow(rgb(0, 0, 255) 1px 2px 0px)");
}

TEST_CASE("the filter attribute takes lengths and angles without units, as SVG numbers") {
    Page page("<svg><rect id=shadow filter='drop-shadow(4 5 6) blur(2)' /><rect id=turn filter='hue-rotate(90)' />"
        "<rect id=css filter='blur(2px)' /></svg>");
    CHECK(resolved(page, "shadow", PrCssProperty_Filter) == "drop-shadow(rgb(0, 0, 0) 4px 5px 6px) blur(2px)");
    CHECK(resolved(page, "turn", PrCssProperty_Filter) == "hue-rotate(90deg)");
    CHECK(resolved(page, "css", PrCssProperty_Filter) == "blur(2px)");
}

TEST_CASE("a mask border's slices, widths and outsets interpolate side by side, and keep fill") {
    Page page("<style>@keyframes k { from { mask-border-slice: 10 fill; mask-border-width: 2px } "
        "to { mask-border-slice: 20 30 fill; mask-border-width: 6px 10px 2px } }"
        "#a { animation: k 1s linear }</style><div id=a></div>");
    frame(page, 250);
    CHECK(resolved(page, "a", PrCssProperty_MaskBorderSlice) == "12.5 15 fill");
    CHECK(resolved(page, "a", PrCssProperty_MaskBorderWidth) == "3px 4px 2px");
}

TEST_CASE("values that omit repetitions combine with them written out, and omit those that a parse would") {
    // css-text-4/#propdef-hyphenate-limit-chars: a missing third value is the second, and a missing second is auto. `4
    // 2` is `4 2 2`, which interpolates with `8 4 6` to `6 3 4`. `4 2 4` and `8 4 2` give `6 3 3`, which omits its
    // third value as a parse does.
    Page page("<style>@keyframes k { from { hyphenate-limit-chars: 4 2 4 } to { hyphenate-limit-chars: 8 4 2 } }"
        "@keyframes short { from { hyphenate-limit-chars: 4 2 } to { hyphenate-limit-chars: 8 4 6 } }"
        "@keyframes add { from { hyphenate-limit-chars: 0 0 1 } to { hyphenate-limit-chars: 2 2 3 } }"
        "#a { animation: k 1s linear } #b { animation: short 1s linear }"
        "#c { hyphenate-limit-chars: 1 2 1; animation: add 1s linear; animation-composition: add }</style>"
        "<div id=a></div><div id=b></div><div id=c></div>");
    frame(page, 500);
    CHECK(resolved(page, "a", PrCssProperty_HyphenateLimitChars) == "6 3");
    CHECK(resolved(page, "b", PrCssProperty_HyphenateLimitChars) == "6 3 4");
    // Each keyframe adds to `1 2 1`: `1 2 2`, which a parse would write `1 2`, and `3 4 4`. Halfway is `2 3 3`.
    CHECK(resolved(page, "c", PrCssProperty_HyphenateLimitChars) == "2 3");
}

TEST_CASE("lists of a repeatable list repeat to a common length before they add or interpolate") {
    Page page("<style>@keyframes k { from { background-size: 60px 60px, 260px 260px; animation-composition: add } "
        "to { background-size: 160px 160px; animation-composition: add } }"
        "@keyframes w { from { background-size: 10px 10px } to { background-size: 20px 20px, 0px 0px } }"
        "@keyframes n { from { background-size: 100px 150px; animation-composition: add } "
        "to { background-size: 200px 250px } }div { background-image: url(), url() }"
        "#a { background-size: 40px 40px; animation: k 1s linear }#b { animation: w 1s linear }"
        "#c { background-size: auto, contain; animation: n 1s linear }</style><div id=a></div><div id=b></div><div id=c></div>");
    frame(page, 0);
    // The underlying value and the last keyframe repeat to two items each.
    CHECK(resolved(page, "a", PrCssProperty_BackgroundSize) == "100px 100px, 300px 300px");
    // An item that does not add leaves the keyframe's value as it is written.
    CHECK(resolved(page, "c", PrCssProperty_BackgroundSize) == "100px 150px");
    frame(page, 500);
    CHECK(resolved(page, "a", PrCssProperty_BackgroundSize) == "150px 150px, 250px 250px");
    CHECK(resolved(page, "b", PrCssProperty_BackgroundSize) == "15px 15px, 5px 5px");
}

TEST_CASE("pseudo-elements run transitions and CSS animations as elements do") {
    Page page("<style>@keyframes blue { from { color: rgb(0, 0, 0) } to { color: rgb(0, 0, 255) } }"
        "@keyframes gone { from, to { content: none } } @keyframes fade { to { opacity: 0 } }"
        "#a::before { content: 'B'; display: inline-block; width: 10px; transition: width 1s linear }"
        "#a.on::before { width: 110px } #a.none::before { content: none }"
        "#a::after { content: 'A' } #a.gone::after { animation: gone 1s }"
        "#a.fade::after { animation: fade 1s linear } li::marker { animation: blue 1s linear }</style>"
        "<div id=a>t</div><ul><li id=li>i</li></ul>");
    frame(page, 0);
    CHECK(resolved(page, "li", PrCssProperty_Color, "::marker") == "rgb(0, 0, 0)");
    prDomElementSetAttribute(byId(page, "a"), "class", "on");
    frame(page, 0);
    frame(page, 250);
    CHECK(resolved(page, "a", PrCssProperty_Width, "::before") == "35px");
    CHECK(resolved(page, "li", PrCssProperty_Color, "::marker") == "rgb(0, 0, 64)");
    frame(page, 500);
    CHECK(resolved(page, "a", PrCssProperty_Width, "::before") == "60px");

    // An animation that takes the box away keeps the pseudo-element, which has its box again once the animation ends.
    prDomElementSetAttribute(byId(page, "a"), "class", "on gone");
    frame(page, 500);
    CHECK(childBoxes(page, "a") == "[B] t");
    frame(page, 1600);
    CHECK(childBoxes(page, "a") == "[B] t [A]");

    // A composited animation of a pseudo-element runs on a track of its box.
    prDomElementSetAttribute(byId(page, "a"), "class", "on fade");
    frame(page, 1600);
    PrLayoutTrack track{};
    REQUIRE(prCssPresentationTracks(page.presentation, &track, 1) == 1);
    CHECK(track.node != page.node("a"));
    CHECK(prLayoutNodeParent(prCssPresentationTree(page.presentation), track.node) == page.node("a"));
    frame(page, 2100);
    CHECK(resolved(page, "a", PrCssProperty_Opacity, "::after") == "0.5");

    // A pseudo-element that stops generating a box drops its animations.
    prDomElementSetAttribute(byId(page, "a"), "class", "none");
    frame(page, 2100);
    CHECK(childBoxes(page, "a") == "t [A]");
    frame(page, 3000);
    CHECK_FALSE(prCssPresentationIsAnimating(page.presentation));
}

TEST_CASE("a host that steps its own clock runs transitions frame by frame") {
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(page, "<style>#a { width: 100px; transition: width 1s linear }"
        "#a.wide { width: 300px }</style><div id=a></div>", "about:blank", nullptr) == PrStatus_Ok);
    PrCssPresentation* presentation = prHtmlPagePresentation(page);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page));
    PrDomElement* a = prDomNodeGetElementById(prDomDocumentAsNode(document), "a");
    REQUIRE(a != nullptr);
    auto width = [&] {
        prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(a));
        PrLayoutStyle style = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, node));
        return px(prLayoutBoxStyleRecord(tree, style.groups[PrLayoutGroup_Box]).width);
    };
    // The first rendering update reveals the document; then nothing is due.
    clock.now = 20;
    runDue(page);
    CHECK(width() == 100.0f);
    CHECK(prDomAgentNextTaskDelay(prHtmlPageAgent(page)) == -1);

    // A change starts a transition, which wants a frame at each rendering opportunity until it ends. The frame that
    // first renders it starts it.
    prDomElementSetAttribute(a, "class", "wide");
    CHECK(width() == 100.0f);
    CHECK(prDomAgentNextTaskDelay(prHtmlPageAgent(page)) >= 0);
    clock.now = 40;
    runDue(page);
    clock.now = 540;
    runDue(page);
    CHECK(width() == doctest::Approx(200).epsilon(0.01));
    clock.now = 1100;
    runDue(page);
    CHECK(width() == 300.0f);
    CHECK(prDomAgentNextTaskDelay(prHtmlPageAgent(page)) == -1);
    prHtmlPageDestroy(page);
}

TEST_CASE("the rendering update removes a closed dialog from the top layer once its transition out ends") {
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    // A closed dialog's display is none, which it transitions with its overlay to stay rendered.
    REQUIRE(prHtmlPageLoad(page, "<style>dialog { transition: overlay 1s step-end, display 1s step-end;"
        " transition-behavior: allow-discrete }</style><dialog id=d></dialog><dialog id=e style=transition:none>"
        "</dialog>", "about:blank", nullptr) == PrStatus_Ok);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page));
    PrDomElement* d = prDomNodeGetElementById(prDomDocumentAsNode(document), "d");
    PrDomElement* e = prDomNodeGetElementById(prDomDocumentAsNode(document), "e");
    REQUIRE(d != nullptr);
    REQUIRE(e != nullptr);
    clock.now = 20;
    runDue(page);
    REQUIRE(prHtmlDialogElementShowModal(prHtmlDialogElementQuery(prDomElementAsEventTarget(d))) == PrStatus_Ok);
    REQUIRE(prHtmlDialogElementShowModal(prHtmlDialogElementQuery(prDomElementAsEventTarget(e))) == PrStatus_Ok);
    clock.now = 40;
    runDue(page);
    clock.now = 1100;
    runDue(page);
    prHtmlDialogElementClose(prHtmlDialogElementQuery(prDomElementAsEventTarget(d)), PrStringView{});
    prHtmlDialogElementClose(prHtmlDialogElementQuery(prDomElementAsEventTarget(e)), PrStringView{});
    // The dialog without a transition leaves at the end of the next rendering update; the other stays while its overlay
    // is auto.
    clock.now = 1120;
    runDue(page);
    CHECK(!topLayerHolds(document, e));
    CHECK(topLayerHolds(document, d));
    clock.now = 1600;
    runDue(page);
    CHECK(topLayerHolds(document, d));
    clock.now = 2200;
    runDue(page);
    CHECK(!topLayerHolds(document, d));
    prHtmlPageDestroy(page);
}

TEST_CASE("a box-shadow transition moves offsets past zero and blends the shadow's colors") {
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(page, "<style>#a { box-shadow: black 15px 10px 5px 6px; transition: box-shadow 1s linear }"
        "#a.moved { box-shadow: orange -15px -10px 25px -4px }</style><div id=a></div>", "about:blank", nullptr) ==
        PrStatus_Ok);
    PrCssPresentation* presentation = prHtmlPagePresentation(page);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page));
    PrDomElement* a = prDomNodeGetElementById(prDomDocumentAsNode(document), "a");
    REQUIRE(a != nullptr);
    auto shadow = [&] {
        prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(a));
        PrLayoutStyle style = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, node));
        PrLayoutGroupIndex group = style.groups[PrLayoutGroup_Decoration];
        PrLayoutDecorationStyle decoration = prLayoutDecorationStyleRecord(tree, group);
        REQUIRE(prLayoutShadowCount(tree, decoration.shadows) == 1);
        return prLayoutShadowAt(tree, decoration.shadows, 0);
    };
    clock.now = 20;
    runDue(page);
    // The frame that first renders the transition starts it.
    prDomElementSetAttribute(a, "class", "moved");
    shadow();
    clock.now = 40;
    runDue(page);
    clock.now = 790;
    runDue(page);
    // Three quarters of the way: the offsets and the spread have crossed zero, and the colors blend in sRGB.
    PrLayoutShadow at = shadow();
    CHECK(at.offset.x == doctest::Approx(-7.5).epsilon(0.01));
    CHECK(at.offset.y == doctest::Approx(-5).epsilon(0.01));
    CHECK(at.blur == doctest::Approx(20).epsilon(0.01));
    CHECK(at.spread == doctest::Approx(-1.5).epsilon(0.01));
    CHECK(sameColor(prColorFromColor16(at.color), PrColor{0.75f, 165.0f / 255 * 0.75f, 0, 1}));
    prHtmlPageDestroy(page);
}

TEST_CASE("a host that observes its animations through events alone runs the frames they are seen in") {
    Observed all = observeAnimation(PrHtmlAnimationFrames_All);
    Observed observed = observeAnimation(PrHtmlAnimationFrames_Observed);
    auto joined = [](const Observed& o) {
        String text("");
        for (const String& event : o.events)
            formatTo(text, "{}; ", event);
        return text;
    };
    REQUIRE(all.events.count() == 3);
    CHECK(joined(observed) == joined(all));
    CHECK(observed.timerSaw == all.timerSaw);
    CHECK(all.timerSaw > 12000);
    // Every frame of 20 seconds of animation, compared with the frames at its events, the timer, and the frames before
    // them.
    CHECK(all.frames > 1000);
    CHECK(observed.frames < 20);
}

TEST_CASE("an animation event ahead wakes a frame at its time, though nothing animates until then") {
    // An SVG animation that begins later, as an event's begin with a delay does, is all that wants a frame, in either
    // mode of a host. The frames between run nothing.
    const PrHtmlAnimationFrames kModes[] = {PrHtmlAnimationFrames_All, PrHtmlAnimationFrames_Observed};
    for (PrHtmlAnimationFrames frames : kModes) {
        CAPTURE(int(frames));
        Page fonts("");
        struct Host {
            SteppedClock clock;
            uint32_t frames = 0;
        } stepped;
        PrHtmlHost host = prHtmlHostDefault(manualClock());
        host.context = &stepped;
        host.clock = &stepped.clock.reading;
        host.rendered = [](void* PR_NULLABLE c, PrHtmlPage*) { ++static_cast<Host*>(c)->frames; };
        host.font = fonts.defaultFont;
        host.shaper = fonts.shaper;
        host.animationFrames = frames;
        PrHtmlPage* page = prHtmlPageCreate(&host);
        REQUIRE(prHtmlPageLoad(page, "<svg><rect id=r width=10 height=10 fill=blue>"
            "<set attributeName=fill to=lime begin=2s fill=freeze /></rect></svg>", "about:blank", nullptr) ==
            PrStatus_Ok);
        PrDomElement* rect = prDomNodeGetElementById(prDomDocumentAsNode(prHtmlWindowDocument(prHtmlPageWindow(page))), "r");
        REQUIRE(rect != nullptr);
        PrDomAgent* agent = prHtmlPageAgent(page);
        auto fill = [&] {
            PrCssDeclarationName name = prCssDeclarationNameFromProperty(PrCssProperty_Fill);
            PrCssStyleProperties* computed = prCssElementComputedStyle(rect, "");
            PrRawString read =
                prCssStyleDeclarationGetPropertyValue(prCssStylePropertiesAsCssStyleDeclaration(computed), &name);
            String value(prRawStringView(&read));
            prRawStringReset(&read);
            return value;
        };
        for (uint32_t step = 0; step < 10000 && stepped.clock.now < 3000; ++step) {
            double delay = prDomAgentNextTaskDelay(agent);
            if (delay < 0)
                break;
            stepped.clock.now += delay;
            prDomAgentRunTask(agent);
        }
        CHECK(stepped.clock.now >= 2000);
        CHECK(fill() == "rgb(0, 255, 0)");
        CHECK(stepped.frames < 20);
        prHtmlPageDestroy(page);
    }
}

TEST_CASE("a click on a link to a fragment scrolls to the element it names, which matches :target") {
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(page, "<!doctype html><style>body { margin: 0 } div { height: 1000px }</style>"
        "<a id=link href='#x'>x</a><a id=held href='#y'>y</a><div></div>"
        "<p id=x>x</p><div></div><a name=y>y</a><div></div>", "about:blank", nullptr) == PrStatus_Ok);
    PrHtmlWindow* window = prHtmlPageWindow(page);
    PrDomDocument* document = prHtmlWindowDocument(window);
    auto byId = [&](const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document), id);
        REQUIRE(element != nullptr);
        return element;
    };
    auto click = [&](PrDomElement* element, PrDomEventKind kind) {
        PrDomMouseEventInit init = prDomMouseEventInitDefault();
        init.ui.event.timeStamp = manualTime(0);
        init.ui.event.bubbles = true;
        init.ui.event.cancelable = true;
        PrDomEvent* event;
        if (kind == PrDomEventKind_Mouse)
            event = prDomMouseEventAsEvent(prDomMouseEventCreate("click", &init));
        else
            event = prDomEventCreate("click", &init.ui.event);
        prDomEventTargetDispatchEvent(prDomNodeAsEventTarget(prDomElementAsNode(element)), event, nullptr);
        prDomEventRelease(event);
    };
    auto target = [&](PrDomElement* element) {
        bool matches = false;
        REQUIRE(prCssElementMatches(element, ":target", &matches) == PrStatus_Ok);
        return matches;
    };
    clock.now = 20;
    runDue(page);

    // A click that is not a MouseEvent activates nothing.
    click(byId("link"), PrDomEventKind_Event);
    CHECK(prHtmlWindowScrollY(window) == 0.0);

    // The link's fragment names an element by its ID, which scrolls to the top of the viewport and becomes the target.
    click(byId("link"), PrDomEventKind_Mouse);
    double scrolled = prHtmlWindowScrollY(window);
    CHECK(scrolled > 1000.0);
    CHECK(prCssElementGetBoundingClientRect(byId("x")).y == 0.0);
    CHECK(target(byId("x")));
    PrRawString hash = prHtmlWindowLocation(window, PrUrlComponent_Hash);
    CHECK(prRawStringView(&hash) == "#x");
    prRawStringReset(&hash);

    // A click that a listener cancels follows nothing.
    PrDomEventListener cancel{
        [](void* PR_NULLABLE, PrDomEvent* event) { prDomEventPreventDefault(event); },
        nullptr,
        1,
        nullptr,
        nullptr,
    };
    PrDomEventTarget* held = prDomNodeAsEventTarget(prDomElementAsNode(byId("held")));
    prDomEventTargetAddEventListener(held, "click", &cancel, nullptr);
    click(byId("held"), PrDomEventKind_Mouse);
    CHECK(prHtmlWindowScrollY(window) == scrolled);
    prDomEventTargetRemoveEventListener(held, "click", &cancel, nullptr);

    // A fragment can name an a element by its name, and the top of the document.
    click(byId("held"), PrDomEventKind_Mouse);
    CHECK(prHtmlWindowScrollY(window) > 2000.0);
    CHECK_FALSE(target(byId("x")));
    CHECK(prHtmlWindowSetLocation(window, window, PrUrlComponent_Hash, "top", PrHtmlHistoryHandling_Push) ==
        PrStatus_Ok);
    CHECK(prHtmlWindowScrollY(window) == 0.0);
    prHtmlPageDestroy(page);
}

TEST_CASE("geometry reads lay out what changed, and a scroll's events fire at the next rendering update") {
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(page, "<!doctype html><style>body { margin: 8px } div { height: 50px }"
        "#s { height: 100px; overflow: auto; border: 2px solid }#t { transform: translate(10px, 0); position: relative; top: 5px }"
        "</style><div id=a></div><div id=s><div></div><div></div><div id=in>"
        "</div></div><div id=t></div><div id=end style='height: 1000px'></div>", "about:blank", nullptr) ==
        PrStatus_Ok);
    PrHtmlWindow* window = prHtmlPageWindow(page);
    PrDomDocument* document = prHtmlWindowDocument(window);
    auto byId = [&](const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document), id);
        REQUIRE(element != nullptr);
        return element;
    };
    auto html = [&](const char* id) {
        return prHtmlElementQuery(prDomNodeAsEventTarget(prDomElementAsNode(byId(id))));
    };
    clock.now = 20;
    runDue(page);

    // A read lays out first, so it sees a change made since the last update.
    prDomElementSetAttribute(byId("a"), "style", "height: 30px");
    PrDomRect a = prCssElementGetBoundingClientRect(byId("a"));
    CHECK(a.x == 8.0);
    CHECK(a.height == 30.0);
    CHECK(prHtmlElementOffsetTop(html("s")) == 38);
    CHECK(prCssElementClientTop(byId("s")) == 2);
    CHECK(prCssElementClientHeight(byId("s")) == 100);
    CHECK(prCssElementScrollHeight(byId("s")) == 150);
    // A transform moves the box as painted, and not as laid out.
    CHECK(prCssElementGetBoundingClientRect(byId("t")).x == 18.0);
    CHECK(prHtmlElementOffsetLeft(html("t")) == 8);
    CHECK(prHtmlElementOffsetTop(html("t")) == 147);

    // A scroll moves the content at once, within its range, and its events wait for the rendering update.
    struct Heard {
        uint32_t scrolls = 0;
        uint32_t ends = 0;
    } heard;
    PrDomEventListener scrolls{
        [](void* PR_NULLABLE c, PrDomEvent*) { ++static_cast<Heard*>(c)->scrolls; },
        &heard,
        1,
        nullptr,
        nullptr,
    };
    PrDomEventListener ends{
        [](void* PR_NULLABLE c, PrDomEvent*) { ++static_cast<Heard*>(c)->ends; },
        &heard,
        2,
        nullptr,
        nullptr,
    };
    PrDomEventTarget* scroller = prDomNodeAsEventTarget(prDomElementAsNode(byId("s")));
    prDomEventTargetAddEventListener(scroller, "scroll", &scrolls, nullptr);
    prDomEventTargetAddEventListener(scroller, "scrollend", &ends, nullptr);
    prCssElementSetScrollTop(byId("s"), 1000);
    CHECK(prCssElementScrollTop(byId("s")) == 50.0);
    CHECK(prCssElementGetBoundingClientRect(byId("in")).y == 90.0);
    PrCssScrollToOptions by{.hasTop = true, .top = -10};
    prCssElementScrollBy(byId("s"), &by);
    CHECK(heard.scrolls == 0);
    CHECK_FALSE(prDomAgentIsIdle(prHtmlPageAgent(page)));
    clock.now = 40;
    runDue(page);
    CHECK(heard.scrolls == 1);
    CHECK(heard.ends == 1);
    CHECK(prDomAgentIsIdle(prHtmlPageAgent(page)));

    // The root element's scrolling is the viewport's, which the window measures too.
    PrDomElement* root = prCssDocumentScrollingElement(document);
    CHECK(root == prDomDocumentElement(document));
    // A query lays the document out at the page's layout extent. The window's scroll and the host's set the same
    // offset.
    PrCssPresentation* presentation = prHtmlPagePresentation(page);
    prHtmlPageSetViewport(page, PrVec2{200, 100});
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{200, 100}));
    PrCssScrollToOptions to{.hasTop = true, .top = 50};
    prHtmlWindowScroll(window, &to);
    CHECK(prHtmlWindowScrollY(window) == 50.0);
    prCssPresentationSetScroll(presentation, kPrLayoutNodeNone, prLayoutScrollVecFromPx(PrDVec2{0, 100}));
    CHECK(prHtmlWindowScrollY(window) == 100.0);
    CHECK(prCssElementScrollTop(root) == 100.0);
    CHECK(prCssElementGetBoundingClientRect(byId("a")).y == -92.0);
    CHECK(prCssDocumentElementFromPoint(document, 20, 10) == byId("in"));
    CHECK(prCssDocumentElementFromPoint(document, 20, 60) == byId("t"));

    // Scrolling into view puts the element at the start of each container around it.
    PrCssScrollIntoViewOptions start = prCssScrollIntoViewOptionsDefault();
    prCssElementScrollIntoView(byId("in"), &start);
    CHECK(prCssElementGetBoundingClientRect(byId("in")).y == 0.0);
    CHECK(prCssElementScrollTop(byId("s")) == 50.0);
    prHtmlPageDestroy(page);
}

TEST_CASE("a resize observer reports the boxes that changed, deeper ones in the same frame and the rest in the next") {
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(page, "<!doctype html><div id=a style='width: 100px; height: 50px; padding: 5px 7px; border: 3px "
        "solid'><div id=in style='width: 50%; height: 10px'></div></div>"
        "<div id=b style='writing-mode: vertical-rl; width: 20px; height: 40px'></div>"
        "<span id=c>text</span>", "about:blank", nullptr) == PrStatus_Ok);
    PrHtmlWindow* window = prHtmlPageWindow(page);
    PrDomDocument* document = prHtmlWindowDocument(window);
    auto byId = [&](const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document), id);
        REQUIRE(element != nullptr);
        return element;
    };
    // Each call's entries, and the box that the first call widens.
    struct Observed {
        Array<Array<PrCssResizeObserverEntry>> calls;
        PrDomElement* PR_NULLABLE widen = nullptr;
        uint32_t errors = 0;
    } observed;
    observed.widen = byId("a");
    PrCssResizeCallback callback{};
    callback.context = &observed;
    callback.invoke = [](void* PR_NULLABLE context, PrCssResizeObserver*, const PrCssResizeObserverEntry* entries,
            uint32_t count) {
        Observed& o = *static_cast<Observed*>(context);
        o.calls.emplace().append(entries, count);
        if (o.widen != nullptr) {
            prDomElementSetAttribute(o.widen, "style", "width: 200px; height: 50px; padding: 5px 7px; border: 3px solid");
            o.widen = nullptr;
        }
    };
    PrDomEventListener errors{
        [](void* PR_NULLABLE c, PrDomEvent*) { ++static_cast<Observed*>(c)->errors; },
        &observed,
        1,
        nullptr,
        nullptr,
    };
    prDomEventTargetAddEventListener(prHtmlWindowAsEventTarget(window), "error", &errors, nullptr);
    PrCssResizeObserver* observer = prCssResizeObserverCreate(document, &callback);
    prCssResizeObserverObserve(observer, byId("a"), PrCssResizeObserverBox_ContentBox);
    prCssResizeObserverObserve(observer, byId("in"), PrCssResizeObserverBox_ContentBox);
    prCssResizeObserverObserve(observer, byId("b"), PrCssResizeObserverBox_BorderBox);
    prCssResizeObserverObserve(observer, byId("c"), PrCssResizeObserverBox_ContentBox);
    CHECK_FALSE(prDomAgentIsIdle(prHtmlPageAgent(page)));
    clock.now = 20;
    runDue(page);

    // The first frame reports every box, a box without one at zero. The box inside the one that the call widens is
    // deeper, and is reported again in the same frame. The widened box is not, and its loop error is reported instead.
    REQUIRE(observed.calls.count() == 2);
    REQUIRE(observed.calls[0].count() == 4);
    const PrCssResizeObserverEntry& a = observed.calls[0][0];
    CHECK(a.target == byId("a"));
    CHECK(a.contentRect.x == 7.0);
    CHECK(a.contentRect.y == 5.0);
    CHECK(a.contentRect.width == 100.0);
    CHECK(a.contentRect.height == 50.0);
    CHECK(a.contentBoxSize.inlineSize == 100.0);
    CHECK(a.contentBoxSize.blockSize == 50.0);
    CHECK(a.borderBoxSize.inlineSize == 120.0);
    CHECK(a.borderBoxSize.blockSize == 66.0);
    CHECK(a.devicePixelContentBoxSize.inlineSize == 100.0);
    CHECK(observed.calls[0][1].contentBoxSize.inlineSize == 50.0);
    // A vertical writing mode's inline axis is vertical.
    CHECK(observed.calls[0][2].borderBoxSize.inlineSize == 40.0);
    CHECK(observed.calls[0][2].borderBoxSize.blockSize == 20.0);
    CHECK(observed.calls[0][3].borderBoxSize.inlineSize == 0.0);
    REQUIRE(observed.calls[1].count() == 1);
    CHECK(observed.calls[1][0].target == byId("in"));
    CHECK(observed.calls[1][0].contentBoxSize.inlineSize == 100.0);
    CHECK(observed.errors == 1);

    // The next frame reports the box that was skipped.
    clock.now = 40;
    runDue(page);
    REQUIRE(observed.calls.count() == 3);
    REQUIRE(observed.calls[2].count() == 1);
    CHECK(observed.calls[2][0].target == byId("a"));
    CHECK(observed.calls[2][0].contentBoxSize.inlineSize == 200.0);
    CHECK(prDomAgentIsIdle(prHtmlPageAgent(page)));

    // A box that is no longer observed is not reported.
    prCssResizeObserverUnobserve(observer, byId("a"));
    prDomElementSetAttribute(byId("a"), "style", "width: 300px; height: 50px");
    clock.now = 60;
    runDue(page);
    REQUIRE(observed.calls.count() == 4);
    REQUIRE(observed.calls[3].count() == 1);
    CHECK(observed.calls[3][0].target == byId("in"));
    CHECK(observed.calls[3][0].contentBoxSize.inlineSize == 150.0);
    CHECK(observed.errors == 1);
    prCssResizeObserverDisconnect(observer);
    prCssResizeObserverRelease(observer);
    prDomEventTargetRemoveEventListener(prHtmlWindowAsEventTarget(window), "error", &errors, nullptr);
    prHtmlPageDestroy(page);
}

TEST_CASE("an intersection observer reports a target's crossings of its thresholds in a task after the update") {
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(page, "<!doctype html><style>body { margin: 0 }</style>"
        "<div style='height: 650px'></div><div id=t style='width: 100px; height: 100px'></div>"
        "<div style='height: 2000px'></div>", "about:blank", nullptr) == PrStatus_Ok);
    PrHtmlWindow* window = prHtmlPageWindow(page);
    PrDomDocument* document = prHtmlWindowDocument(window);
    PrDomElement* target = prDomNodeGetElementById(prDomDocumentAsNode(document), "t");
    REQUIRE(target != nullptr);
    // The entries of each call.
    Array<Array<PrCssIntersectionObserverEntry>> calls;
    PrCssIntersectionCallback callback{};
    callback.context = &calls;
    callback.invoke = [](void* PR_NULLABLE context, PrCssIntersectionObserver* observer) {
        Array<Array<PrCssIntersectionObserverEntry>>& delivered =
            *static_cast<Array<Array<PrCssIntersectionObserverEntry>>*>(context);
        delivered.emplace();
        PrCssIntersectionObserverEntry entry{};
        while (prCssIntersectionObserverTakeRecords(observer, &entry, 1) != 0) {
            delivered.last().push(entry);
            prDomNodeRelease(prDomElementAsNode(entry.target));
        }
    };
    const double thresholds[] = {0.5, 0};
    PrCssIntersectionObserverInit init = prCssIntersectionObserverInitDefault();
    init.thresholds = thresholds;
    init.thresholdCount = 2;
    PrCssIntersectionObserver* observer = nullptr;
    REQUIRE(prCssIntersectionObserverCreate(document, &init, &callback, &observer) == PrStatus_Ok);
    uint32_t count = 0;
    const double* sorted = prCssIntersectionObserverThresholds(observer, &count);
    REQUIRE(count == 2);
    CHECK(sorted[0] == 0.0);
    CHECK(sorted[1] == 0.5);
    PrRawString margin = prCssIntersectionObserverRootMargin(observer);
    CHECK(prRawStringView(&margin) == "0px 0px 0px 0px");
    prRawStringReset(&margin);
    prCssIntersectionObserverObserve(observer, target);
    CHECK_FALSE(prDomAgentIsIdle(prHtmlPageAgent(page)));
    clock.now = 20;
    runDue(page);

    // The first update reports the target below the viewport, which does not intersect it.
    REQUIRE(calls.count() == 1);
    REQUIRE(calls[0].count() == 1);
    const PrCssIntersectionObserverEntry& below = calls[0][0];
    CHECK_FALSE(below.isIntersecting);
    CHECK(below.intersectionRatio == 0.0);
    CHECK(below.boundingClientRect.y == 650.0);
    CHECK(below.rootBounds.height == 600.0);

    // A scroll that shows half of the target crosses both thresholds at once, which one entry reports.
    PrCssScrollToOptions half{.hasTop = true, .top = 100};
    prCssElementScroll(prDomDocumentElement(document), &half);
    clock.now = 40;
    runDue(page);
    REQUIRE(calls.count() == 2);
    REQUIRE(calls[1].count() == 1);
    CHECK(calls[1][0].isIntersecting);
    CHECK(calls[1][0].intersectionRatio == 0.5);
    CHECK(calls[1][0].intersectionRect.height == 50.0);

    // A scroll within the same thresholds reports nothing.
    PrCssScrollToOptions more{.hasTop = true, .top = 120};
    prCssElementScroll(prDomDocumentElement(document), &more);
    clock.now = 60;
    runDue(page);
    CHECK(calls.count() == 2);

    // A target observed once the page is idle keeps it from idling until its first update is delivered.
    REQUIRE(prDomAgentIsIdle(prHtmlPageAgent(page)));
    PrCssIntersectionObserver* later = nullptr;
    REQUIRE(prCssIntersectionObserverCreate(document, &init, &callback, &later) == PrStatus_Ok);
    prCssIntersectionObserverObserve(later, target);
    CHECK_FALSE(prDomAgentIsIdle(prHtmlPageAgent(page)));
    clock.now = 80;
    runDue(page);
    REQUIRE(calls.count() == 3);
    REQUIRE(calls[2].count() == 1);
    CHECK(calls[2][0].isIntersecting);
    CHECK(prDomAgentIsIdle(prHtmlPageAgent(page)));
    prCssIntersectionObserverDisconnect(later);
    prCssIntersectionObserverRelease(later);
    prCssIntersectionObserverDisconnect(observer);
    prCssIntersectionObserverRelease(observer);
    prHtmlPageDestroy(page);
}

TEST_CASE("an intersection observer sees a change that a host laid out before the next rendering update") {
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    // The target reaches the viewport only through its container's overflow clip margin.
    REQUIRE(prHtmlPageLoad(page, "<!doctype html><style>body { margin: 0 } #c { width: 100px; height: 100px; "
        "overflow: clip; overflow-clip-margin: 50px } #t { position: relative; top: -200px; left: -200px; "
        "width: 1000px; height: 1000px }</style><div style='height: 610px'></div><div id=c><div id=t></div></div>",
        "about:blank", nullptr) == PrStatus_Ok);
    PrHtmlWindow* window = prHtmlPageWindow(page);
    PrDomDocument* document = prHtmlWindowDocument(window);
    PrDomElement* container = prDomNodeGetElementById(prDomDocumentAsNode(document), "c");
    PrDomElement* target = prDomNodeGetElementById(prDomDocumentAsNode(document), "t");
    REQUIRE(container != nullptr);
    REQUIRE(target != nullptr);
    using Entries = Array<PrCssIntersectionObserverEntry>;
    Entries entries;
    PrCssIntersectionCallback callback{};
    callback.context = &entries;
    callback.invoke = [](void* PR_NULLABLE context, PrCssIntersectionObserver* observer) {
        Entries& delivered = *static_cast<Entries*>(context);
        PrCssIntersectionObserverEntry entry{};
        while (prCssIntersectionObserverTakeRecords(observer, &entry, 1) != 0) {
            delivered.push(entry);
            prDomNodeRelease(prDomElementAsNode(entry.target));
        }
    };
    PrCssIntersectionObserverInit init = prCssIntersectionObserverInitDefault();
    PrCssIntersectionObserver* observer = nullptr;
    REQUIRE(prCssIntersectionObserverCreate(document, &init, &callback, &observer) == PrStatus_Ok);
    prCssIntersectionObserverObserve(observer, target);
    clock.now = 20;
    runDue(page);

    // The target shows within the clip edge, 50px past the container's padding box on each side.
    REQUIRE(entries.count() == 1);
    CHECK(entries[0].isIntersecting);
    CHECK(entries[0].intersectionRect.x == 0.0);
    CHECK(entries[0].intersectionRect.width == 150.0);
    CHECK(entries[0].intersectionRect.y == 560.0);
    CHECK(entries[0].intersectionRect.height == 40.0);

    // A change that the host lays out before the next opportunity, as it does to start the fetches that the change
    // needs, still runs a rendering update, which reports the target clipped out of the viewport.
    REQUIRE(prDomAgentIsIdle(prHtmlPageAgent(page)));
    REQUIRE(prDomElementSetAttribute(container, "style", "overflow-clip-margin: 0px") == PrStatus_Ok);
    prHtmlPresentationUpdate(prHtmlPagePresentation(page), prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK_FALSE(prDomAgentIsIdle(prHtmlPageAgent(page)));
    clock.now = 40;
    runDue(page);
    REQUIRE(entries.count() == 2);
    CHECK_FALSE(entries[1].isIntersecting);
    CHECK(prDomAgentIsIdle(prHtmlPageAgent(page)));
    prCssIntersectionObserverDisconnect(observer);
    prCssIntersectionObserverRelease(observer);
    prHtmlPageDestroy(page);
}

TEST_CASE("an intersection observer's root that clips without scrolling bounds the intersection by its content clip") {
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(page, "<!doctype html><style>body { margin: 0 } #r { width: 100px; height: 100px; "
        "padding: 10px; border: 5px solid; overflow: clip } #t { width: 1000px; height: 1000px }</style>"
        "<div id=r><div id=t></div></div>", "about:blank", nullptr) == PrStatus_Ok);
    PrHtmlWindow* window = prHtmlPageWindow(page);
    PrDomDocument* document = prHtmlWindowDocument(window);
    PrDomElement* root = prDomNodeGetElementById(prDomDocumentAsNode(document), "r");
    PrDomElement* target = prDomNodeGetElementById(prDomDocumentAsNode(document), "t");
    REQUIRE(root != nullptr);
    REQUIRE(target != nullptr);
    using Entries = Array<PrCssIntersectionObserverEntry>;
    Entries entries;
    PrCssIntersectionCallback callback{};
    callback.context = &entries;
    callback.invoke = [](void* PR_NULLABLE context, PrCssIntersectionObserver* observer) {
        Entries& delivered = *static_cast<Entries*>(context);
        PrCssIntersectionObserverEntry entry{};
        while (prCssIntersectionObserverTakeRecords(observer, &entry, 1) != 0) {
            delivered.push(entry);
            prDomNodeRelease(prDomElementAsNode(entry.target));
        }
    };
    PrCssIntersectionObserverInit init = prCssIntersectionObserverInitDefault();
    init.root = prDomElementAsNode(root);
    PrCssIntersectionObserver* observer = nullptr;
    REQUIRE(prCssIntersectionObserverCreate(document, &init, &callback, &observer) == PrStatus_Ok);
    prCssIntersectionObserverObserve(observer, target);
    clock.now = 20;
    runDue(page);

    // The root's padding box, inside its border, bounds both the root and the intersection.
    REQUIRE(entries.count() == 1);
    CHECK(entries[0].isIntersecting);
    CHECK(entries[0].rootBounds.x == 5.0);
    CHECK(entries[0].rootBounds.width == 120.0);
    CHECK(entries[0].intersectionRect.x == 15.0);
    CHECK(entries[0].intersectionRect.width == 110.0);
    prCssIntersectionObserverDisconnect(observer);
    prCssIntersectionObserverRelease(observer);
    prHtmlPageDestroy(page);
}

TEST_CASE("an idle period before a requested frame leaves no more than a frame interval") {
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(page, "<!doctype html>", "about:blank", nullptr) == PrStatus_Ok);
    PrHtmlWindow* window = prHtmlPageWindow(page);
    PrHtmlFrameRequestCallback frame{};
    frame.invoke = [](void* PR_NULLABLE, double) {};
    prHtmlWindowRequestAnimationFrame(window, &frame);
    // A frame at 50 ms is one whose time plus the frame interval rounds up, past the interval from it.
    clock.now = 50;
    runDue(page);
    prHtmlWindowRequestAnimationFrame(window, &frame);
    struct Idle {
        PrHtmlWindow* window;
        double remaining = -1;
    } idle{window};
    PrHtmlIdleRequestCallback callback{};
    callback.context = &idle;
    callback.invoke = [](void* PR_NULLABLE context, PrClockTime deadline, bool) {
        Idle* idle = static_cast<Idle*>(context);
        idle->remaining = prHtmlWindowIdleTimeRemaining(idle->window, deadline);
    };
    prHtmlWindowRequestIdleCallback(window, &callback, 0);
    runDue(page);
    CHECK(idle.remaining > 0);
    CHECK(idle.remaining <= 1000.0 / 60);
    prHtmlPageDestroy(page);
}

TEST_CASE("an infinite animation keeps its page from idling until it starts") {
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(page, "<style>@keyframes k { to { opacity: 0 } }"
        "#a { animation: k 1s linear infinite 100ms }</style><div id=a></div>", "about:blank", nullptr) == PrStatus_Ok);
    clock.now = 20;
    runDue(page);
    CHECK_FALSE(prDomAgentIsIdle(prHtmlPageAgent(page)));
    clock.now = 200;
    runDue(page);
    CHECK(prDomAgentIsIdle(prHtmlPageAgent(page)));
    prHtmlPageDestroy(page);
}

TEST_CASE("transforms compute in 3D, with the individual transforms, percentages and the reference box") {
    Page page("<style>body { margin: 0 } div { width: 100px; height: 50px }</style>"
        "<div id=p style='transform: translate(50%, 10px)'></div>"
        "<div id=i style='translate: 10px 20px; rotate: 90deg; scale: 2; transform: translateX(5px)'></div>"
        "<div id=r style='rotate: y 60deg'></div>"
        "<div id=z style='transform: perspective(100px) translateZ(10px); transform-origin: 0 0 5px;"
        " transform-box: content-box'></div><div id=q style='transform: translate(50%) perspective(100px)'></div><div id=n></div>");
    // A percentage is a fraction of the reference box, which painting applies.
    PrLayoutEffectStyle p = page.effects("p");
    CHECK(double(p.transform.perWidth[0]) == doctest::Approx(0.5));
    CHECK(double(p.transform.matrix.m[1][3]) == doctest::Approx(10));
    // The individual transforms apply before transform, in the order translate, rotate, scale.
    PrLayoutTransform individual = page.effects("i").transform;
    PrMatrix4 i = prLayoutTransformResolve(&individual, PrVec2{100, 50});
    CHECK(double(i.m[0][3]) == doctest::Approx(10));
    CHECK(double(i.m[1][3]) == doctest::Approx(30));
    CHECK(double(i.m[1][0]) == doctest::Approx(2));
    CHECK(page.box("i").transformed == 1);
    CHECK(page.box("r").transformed == 1);
    CHECK(page.box("n").transformed == 0);
    PrMatrix4 r = page.effects("r").transform.matrix;
    CHECK(double(r.m[0][0]) == doctest::Approx(0.5));
    CHECK(double(r.m[2][0]) == doctest::Approx(-0.866).epsilon(0.001));
    PrLayoutEffectStyle z = page.effects("z");
    CHECK(double(z.transform.matrix.m[3][2]) == doctest::Approx(-0.01));
    CHECK(double(z.originZ) == doctest::Approx(5));
    CHECK(z.transformBox == PrLayoutTransformBox_ContentBox);
    CHECK(page.effects("n").transformBox == PrLayoutTransformBox_ViewBox);
    // A percentage to the left of a perspective counts as zero.
    CHECK(double(page.effects("q").transform.perWidth[0]) == 0);
}

TEST_CASE("perspective, its origin and backface-visibility project onto the effects group") {
    Page page("<style>body { margin: 0 } div { width: 200px; height: 100px }</style>"
        "<div id=p style='perspective: 50px; perspective-origin: right 20% bottom 10px'></div>"
        "<div id=z style='perspective: 0; perspective-origin: top; backface-visibility: hidden;"
        " transform: rotateY(10deg)'></div><div id=b style='backface-visibility: hidden'></div>"
        "<div id=t style='transform-origin: bottom'></div><div id=n></div>");
    // A perspective makes a containing block for all descendants, as a transform does.
    CHECK(page.box("p").transformed == 1);
    CHECK(page.box("n").transformed == 0);
    PrLayoutEffectStyle p = page.effects("p");
    CHECK(double(p.perspective) == doctest::Approx(50));
    // An offset from the far edge is 100% less the offset.
    CHECK(p.perspectiveOriginX.bits == prLayoutLengthPercent(80).bits);
    CHECK(!p.backfaceHidden);
    // A perspective below 1px renders as 1px.
    PrLayoutEffectStyle z = page.effects("z");
    CHECK(double(z.perspective) == doctest::Approx(1));
    CHECK(z.perspectiveOriginX.bits == prLayoutLengthPercent(50).bits);
    CHECK(z.perspectiveOriginY.bits == prLayoutLengthPercent(0).bits);
    CHECK(z.backfaceHidden);
    // A box that no transform turns cannot show its back, and keeps the default group.
    CHECK(!page.effects("b").backfaceHidden);
    PrLayoutEffectStyle n = page.effects("n");
    CHECK(double(n.perspective) == 0);
    CHECK(n.perspectiveOriginX.bits == prLayoutLengthPercent(50).bits);
    // The resolved values of the origins are pixels from the reference box's top left.
    CHECK(resolved(page, "p", PrCssProperty_PerspectiveOrigin) == "160px 90px");
    CHECK(resolved(page, "n", PrCssProperty_PerspectiveOrigin) == "100px 50px");
    CHECK(resolved(page, "z", PrCssProperty_Perspective) == "0px");
    CHECK(resolved(page, "z", PrCssProperty_BackfaceVisibility) == "hidden");
    CHECK(resolved(page, "t", PrCssProperty_TransformOrigin) == "100px 100px");
}

TEST_CASE("a composited transform keeps the individual transforms before it") {
    Page page("<style>#m { width: 100px; height: 50px; translate: 10px; transition: transform 1s linear }"
        "#m.on { transform: translateX(50%) }</style><div id=m></div>");
    frame(page, 0);
    prDomElementSetAttribute(byId(page, "m"), "class", "on");
    frame(page, 0);
    PrLayoutTrack track{};
    REQUIRE(prCssPresentationTracks(page.presentation, &track, 1) == 1);
    float opacity = 1;
    PrMatrix4 matrix = prMatrix4Identity();
    REQUIRE(prLayoutTrackSample(&track, 500, false, PrVec2{100, 50}, &opacity, &matrix));
    CHECK(double(matrix.m[0][3]) == doctest::Approx(35));
}

TEST_CASE("a composited animation on a view timeline is a track on its scroll, which starts at its range once ready") {
    Page page("<style>#s { height: 100px; overflow: auto } #s > div { height: 200px } #s > #t { height: 50px; "
        "animation: fade linear; animation-timeline: view(); animation-range: contain }"
        "@keyframes fade { from { opacity: 0 } to { opacity: 1 } }</style>"
        "<div id=s><div></div><div id=t></div><div></div></div>");
    frame(page, 0);
    // The animation is still to be made ready, as the timeline was inactive until the frame laid it out. Its track
    // starts where its play will once the next frame renders it: at the start of its range, contain, which is a third
    // of the way through cover.
    prCssPresentationSetTime(page.presentation, 16);
    PrLayoutTrack track{};
    REQUIRE(prCssPresentationTracks(page.presentation, &track, 1) == 1);
    CHECK(track.scrolled);
    CHECK(track.scroll.container != kPrLayoutNodeNone);
    CHECK(track.scroll.vertical);
    CHECK_FALSE(track.scroll.flipped);
    // Cover runs from the subject's top at the scrollport's bottom, 100px, to its bottom at the top, 250px.
    CHECK(track.scroll.start == doctest::Approx(100));
    CHECK(track.scroll.end == doctest::Approx(250));
    CHECK(track.scroll.limit == doctest::Approx(350));
    CHECK(track.playback.startTime == doctest::Approx(100.0 / 3));
    CHECK(prF64IsNan(track.playback.holdTime));
    // The effect fills the contain range, a third of cover.
    CHECK(track.timing.duration == doctest::Approx(100.0 / 3));
}

TEST_CASE("transitions and animations fire their events at the rendering updates where their phases change") {
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(page, "<style>#t { width: 10px; transition: width 100ms linear 50ms }"
        "#t.wide { width: 20px } @keyframes k { to { opacity: 0 } }"
        "#a { animation: k 100ms linear 2 }</style><div id=t></div><div id=a></div>", "about:blank", nullptr) ==
        PrStatus_Ok);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page));
    AnimationEventLog events(document);
    String& log = events.log;
    PrDomElement* t = prDomNodeGetElementById(prDomDocumentAsNode(document), "t");

    // A rendering update computes the styles that start the animation and, once its class changes, the transition. Each
    // sends its events from the following update.
    clock.now = 20;
    runDue(page);
    CHECK(log.isEmpty());
    prDomElementSetAttribute(t, "class", "wide");
    clock.now = 40;
    runDue(page);
    CHECK(log == "animationstart@0 ");
    log.clear();
    clock.now = 60;
    runDue(page);
    CHECK(log == "transitionrun@0 ");
    log.clear();
    clock.now = 100;
    runDue(page);
    CHECK(log == "transitionstart@0 ");
    log.clear();
    clock.now = 140;
    runDue(page);
    CHECK(log == "animationiteration@100 ");
    log.clear();
    clock.now = 200;
    runDue(page);
    CHECK(log == "transitionend@100 ");
    log.clear();
    clock.now = 240;
    runDue(page);
    CHECK(log == "animationend@200 ");

    // A transition whose property stops transitioning before it ends is canceled.
    log.clear();
    prDomElementSetAttribute(t, "class", "");
    clock.now = 260;
    runDue(page);
    clock.now = 280;
    runDue(page);
    CHECK(log == "transitionrun@0 ");
    log.clear();
    prDomElementSetAttribute(t, "style", "transition: none");
    clock.now = 300;
    runDue(page);
    clock.now = 320;
    runDue(page);
    CHECK(log == "transitioncancel@0 ");
    prHtmlPageDestroy(page);
}

TEST_CASE("a style that a container query gives only during an update's layout fires no transition events") {
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(page, "<style>.c { container-type: size; height: 50px }"
        "#outer { width: 100px; color: rgb(0, 128, 0) } @container (min-width: 200px) { #inner { color: red } }"
        "@container (min-width: 400px) { #t { color: rgb(0, 128, 0) } } #t { transition: color 100ms step-start }"
        "</style><div id=outer class=c><div id=inner class=c><div id=t></div></div></div>", "about:blank", nullptr) ==
        PrStatus_Ok);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page));
    AnimationEventLog events(document);
    clock.now = 20;
    runDue(page);
    // #t is red only between the two containers' layouts. Its before-change style is its style before the update.
    PrDomNode* root = prDomDocumentAsNode(document);
    prDomElementSetAttribute(prDomNodeGetElementById(root, "outer"), "style", "width: 200px");
    prDomElementSetAttribute(prDomNodeGetElementById(root, "inner"), "style", "width: 400px");
    const double times[] = {40, 60, 200};
    for (double now : times) {
        clock.now = now;
        runDue(page);
    }
    CHECK(events.log.isEmpty());
    prHtmlPageDestroy(page);
}

TEST_CASE("an SVG document lays out its root svg element, a replaced box, as the root of its layout") {
    Page fonts("");
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlResponseHeaders svg = {.contentType = "image/svg+xml"};
    const char* source = "<svg xmlns='http://www.w3.org/2000/svg'><rect width='10' height='10'/></svg>";
    PrHtmlPage* whole = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(whole, source, "about:blank", &svg) == PrStatus_Ok);
    PrCssPresentation* presentation = prHtmlPagePresentation(whole);
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(verified(presentation));
    prHtmlPageDestroy(whole);

    PrHtmlPage* streamed = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageBeginLoad(streamed, "about:blank", &svg) == PrStatus_Ok);
    prHtmlPageAppendLoad(streamed, source);
    prHtmlPageEndLoad(streamed);
    runDue(streamed);
    presentation = prHtmlPagePresentation(streamed);
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(verified(presentation));
    prHtmlPageDestroy(streamed);
}

TEST_CASE("a document streamed in pieces renders as it arrives, once its head is past") {
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    // The response names its charset, so the parse starts with the first piece instead of waiting for the bytes that
    // the prescan reads.
    PrHtmlResponseHeaders utf8 = {.contentType = "text/html; charset=utf-8"};
    REQUIRE(prHtmlPageBeginLoad(page, "about:blank", &utf8) == PrStatus_Ok);
    PrCssPresentation* presentation = prHtmlPagePresentation(page);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page));

    // The head may yet add a sheet, so the document waits to render.
    prHtmlPageAppendLoad(page, "<!doctype html><html><head><style>p { margin: 0; height: 10px }");
    runDue(page);
    CHECK(prHtmlPageIsRenderBlocked(page));
    clock.now = 100;
    CHECK(prDomAgentNextTaskDelay(prHtmlPageAgent(page)) == -1);
    prHtmlPageAppendLoad(page, "</style></head><body><p id=first>one</p>");
    runDue(page);
    CHECK_FALSE(prHtmlPageIsRenderBlocked(page));
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    PrDomElement* first = prDomNodeGetElementById(prDomDocumentAsNode(document), "first");
    CHECK(prCssPresentationLayoutNode(presentation, prDomElementAsNode(first)) != kPrLayoutNodeNone);

    // A large piece parses a slice per task, and each update styles what the slices added.
    String many;
    for (uint32_t i = 0; i < 2000; ++i)
        many.append("<p>paragraph</p>");
    prHtmlPageAppendLoad(page, many);
    CHECK(prDomAgentRunTask(prHtmlPageAgent(page)));
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    uint32_t styled = prCssPresentationStats(presentation).elementsStyled;
    CHECK(styled > 100);
    CHECK(styled < 2000);
    CHECK(prDomAgentNextTaskDelay(prHtmlPageAgent(page)) == 0);
    runDue(page);
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(prCssPresentationStats(presentation).elementsStyled == 2000 - styled);
    CHECK(verified(presentation));

    // The end of the source stops the parse, and the document completes.
    prHtmlPageEndLoad(page);
    runDue(page);
    CHECK(prHtmlDocumentReadyState(document) == PrHtmlDocumentReadyState_Complete);
    prHtmlPageDestroy(page);
}

TEST_CASE("text that a streamed load appends to a text node reaches the presentation") {
    Page fonts("");
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    // The response names its charset, so that the parse does not wait for the first kilobyte that the prescan reads.
    PrHtmlResponseHeaders headers{};
    headers.contentType = "text/html; charset=utf-8";
    REQUIRE(prHtmlPageBeginLoad(page, "about:blank", &headers) == PrStatus_Ok);
    PrCssPresentation* presentation = prHtmlPagePresentation(page);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page));

    // Each piece ends inside the paragraph's text, so the parser appends each later piece to the text node that the
    // first made, and the presentation lays out between the pieces.
    PrStringView source = "<!doctype html><body><p id=t>The page is complete</p>";
    for (size_t at = 0; at < source.size; at += 3) {
        prHtmlPageAppendLoad(page, prStringSlice(source, at, at + 3 < source.size ? 3 : source.size - at));
        runDue(page);
        prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    }
    PrDomElement* t = prDomNodeGetElementById(prDomDocumentAsNode(document), "t");
    REQUIRE(t != nullptr);
    PrLayoutNode box = prCssPresentationLayoutNode(presentation, prDomElementAsNode(t));
    REQUIRE(box != kPrLayoutNodeNone);
    CHECK(boxesUnder(prCssPresentationTree(presentation), box, " ") == "The page is complete");
    CHECK(verified(presentation));
    prHtmlPageEndLoad(page);
    runDue(page);
    prHtmlPageDestroy(page);
}

TEST_CASE("a load's rendering updates restyle on one thread, and a change once the load is in divides its subtrees among a pool's threads") {
    Page fonts("");
    HostPool pool(4);
    PrDomAgentOptions options = withPool(pool);
    PrDomAgent* agent = prDomAgentCreate(manualClock(), &options);
    // The clock stands still, so that no rendering update comes due and restyles what the test measures.
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    host.agent = agent;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    // The response names its charset, so the parse starts with the first piece instead of waiting for the bytes that
    // the prescan reads.
    PrHtmlResponseHeaders utf8 = {.contentType = "text/html; charset=utf-8"};
    REQUIRE(prHtmlPageBeginLoad(page, "about:blank", &utf8) == PrStatus_Ok);
    PrCssPresentation* presentation = prHtmlPagePresentation(page);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page));
    String many = "<!doctype html><html><head><style>.dark * { color: white }</style></head><body>";
    for (uint32_t i = 0; i < 2000; ++i)
        many.append("<p>paragraph</p>");
    prHtmlPageAppendLoad(page, many);
    runDue(page);
    prHtmlPageSetViewport(page, PrVec2{800, 600});
    prCssPresentationSettle(presentation);

    // A sheet that arrives as the document loads restyles every element. The rendering update's restyle is the load's
    // background work, on this thread alone.
    prHtmlPageAppendLoad(page, "<style>p { margin: 0 }</style><p>last</p>");
    runDue(page);
    prCssPresentationSettle(presentation);
    CHECK(prCssPresentationStats(presentation).elementsStyled > 2000);
    CHECK(prCssPresentationStats(presentation).elementsStyledAhead == 0);
    CHECK(pool.loops == 0);

    // A read waits for its restyle, which goes wide even as the document loads.
    prHtmlPageAppendLoad(page, "<style>p { margin: 1px }</style>");
    runDue(page);
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(prCssPresentationStats(presentation).elementsStyledAhead > 2000);
    uint32_t loops = pool.loops;
    CHECK(loops != 0);

    // Once the document is in, a rendering update's restyle of a whole subtree goes wide.
    prHtmlPageEndLoad(page);
    runDue(page);
    REQUIRE(prHtmlDocumentReadyState(document) == PrHtmlDocumentReadyState_Complete);
    prCssPresentationSettle(presentation);
    PrDomElement* body = prDomDocumentBody(document);
    REQUIRE(body != nullptr);
    prDomElementSetAttribute(body, "class", "dark");
    prCssPresentationSettle(presentation);
    CHECK(prCssPresentationStats(presentation).elementsStyledAhead > 2000);
    CHECK(pool.loops > loops);
    CHECK(pool.widest > 1);
    CHECK(verified(presentation));
    prHtmlPageDestroy(page);
    prDomAgentDestroy(agent);
}

TEST_CASE("without a pool, a restyle runs on the agent's thread alone, whatever number of threads it asks for") {
    String html = "<style>.dark * { color: white }</style><div id=top>";
    for (uint32_t i = 0; i < 2000; ++i)
        html.append("<span>x</span>");
    html.append("</div>");
    PrDomAgentOptions options = prDomAgentOptionsDefault();
    options.restyleThreads = 4;
    Page page(html, PrVec2{800, 600}, options);
    prDomElementSetAttribute(byId(page, "top"), "class", "dark");
    PrCssPresentationStats stats = update(page);
    CHECK(stats.elementsStyled == 2000);
    CHECK(stats.elementsStyledAhead == 0);
}

TEST_CASE("a restyle divides its work among no more threads than the agent asks for, nor than its pool has") {
    String html = "<style>.dark * { color: white }</style><div id=top>";
    for (uint32_t i = 0; i < 2000; ++i)
        html.append("<span>x</span>");
    html.append("</div>");
    HostPool wide(8);
    PrDomAgentOptions options = withPool(wide);
    options.restyleThreads = 2;
    Page limited(html, PrVec2{800, 600}, options);
    HostPool narrow(3);
    Page pooled(html, PrVec2{800, 600}, withPool(narrow));
    Page* const pages[] = {&limited, &pooled};
    for (Page* page : pages) {
        prDomElementSetAttribute(byId(*page, "top"), "class", "dark");
        CHECK(update(*page).elementsStyledAhead == 2000);
    }
    CHECK(wide.widest == 2);
    CHECK(narrow.widest == 3);
}

TEST_CASE("a change under a :has() anchor restyles the anchor, not the document") {
    Page page("<style>.card { color: rgb(0, 0, 0) } .card:has(.flag) { color: rgb(255, 0, 0) }"
        ".row:has(+ .picked) { width: 10px }</style>"
        "<div class=card id=a><p><span id=s>x</span></p></div><div class=card id=b><p>y</p></div>"
        "<div class=row id=r1></div><div class=row id=r2></div><div id=other><p>z</p></div>");
    // A class deep in an anchor restyles the anchor, and what inherits its color.
    prDomElementSetAttribute(byId(page, "s"), "class", "flag");
    PrCssPresentationStats stats = update(page);
    CHECK(stats.elementsStyled == 3);
    CHECK(prColorFromColor16(page.color("a").color).r == 1.0f);
    CHECK(prColorFromColor16(page.color("b").color).r == 0.0f);
    // An element added under an anchor, and taken away again.
    PrDomElement* added = nullptr;
    REQUIRE(prDomElementCreate(page.document, "i", nullptr, &added) == PrStatus_Ok);
    prDomElementSetAttribute(added, "class", "flag");
    prDomNodeAppendChild(prDomElementAsNode(byId(page, "b")), prDomElementAsNode(added));
    update(page);
    CHECK(prColorFromColor16(page.color("b").color).r == 1.0f);
    prDomNodeRemove(prDomElementAsNode(added));
    update(page);
    CHECK(prColorFromColor16(page.color("b").color).r == 0.0f);
    // An argument that reaches siblings anchors at the earlier sibling.
    prDomElementSetAttribute(byId(page, "r2"), "class", "row picked");
    stats = update(page);
    CHECK(px(page.box("r1").width) == 10.0f);
    CHECK(stats.elementsStyled <= 3);
}

TEST_CASE("a width of min() over a percentage resolves against each containing block") {
    Page page("<div style='width: 300px'><div id=a style='width: min(50%, 100px); height: 1px'></div></div>"
        "<div style='width: 150px'><div id=b style='width: calc(50% + 10px); height: 1px'></div></div>"
        "<div style='width: 150px'><div id=c style='width: clamp(10px, 50%, 200px); height: 1px'></div></div>");
    CHECK(page.bounds("a").right - page.bounds("a").left == 100.0f);
    CHECK(page.bounds("b").right - page.bounds("b").left == 85.0f);
    CHECK(page.bounds("c").right - page.bounds("c").left == 75.0f);
}

TEST_CASE("visibility: collapse projects as a box that collapses, and as hidden for painting") {
    Page page("<div id=c style='visibility: collapse'><span id=inherits></span></div><div id=h style='visibility: "
        "hidden'></div><div id=v></div>");
    CHECK(page.box("c").collapsed == 1);
    CHECK(page.box("inherits").collapsed == 1);
    CHECK(page.box("h").collapsed == 0);
    CHECK(page.box("v").collapsed == 0);
    CHECK(page.color("c").visibility == PrLayoutVisibility_Hidden);
}

TEST_CASE("aspect-ratio projects as a ratio of width over height, with whether auto was given with it") {
    Page page("<div id=a style='aspect-ratio: 16 / 9'></div><div id=b style='aspect-ratio: 2 auto'></div><div id=c "
        "style='aspect-ratio: auto'></div><div id=d style='aspect-ratio: 0 / 1'></div><div id=e></div>");
    CHECK(page.box("a").aspectRatio == doctest::Approx(16.0 / 9.0));
    CHECK(page.box("a").aspectRatioAuto == 0);
    CHECK(page.box("b").aspectRatio == 2.0f);
    CHECK(page.box("b").aspectRatioAuto == 1);
    CHECK(page.box("c").aspectRatio == 0.0f);
    // A degenerate ratio is auto.
    CHECK(page.box("d").aspectRatio == 0.0f);
    CHECK(page.box("d").aspectRatioAuto == 0);
    CHECK(page.box("e").aspectRatio == 0.0f);
}

TEST_CASE("a button is a semi-replaced element, a flow root or inline-block by button layout") {
    Page page("<button id=a style='all: unset; display: block'></button><button id=b style='all: unset'></button>"
        "<button id=c style='display: flex'></button><div id=d></div>");
    CHECK(page.box("a").display == PrLayoutDisplay_FlowRoot);
    CHECK(page.box("a").width.bits == prLayoutLengthAuto().bits);
    CHECK(page.box("b").display == PrLayoutDisplay_InlineBlock);
    CHECK(page.box("c").display == PrLayoutDisplay_Flex);
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    CHECK(prLayoutNodeKind(tree, page.node("a")) == PrLayoutNodeKind_SemiReplaced);
    CHECK(prLayoutNodeKind(tree, page.node("c")) == PrLayoutNodeKind_SemiReplaced);
    CHECK(prLayoutNodeKind(tree, page.node("d")) == PrLayoutNodeKind_Element);
}

TEST_CASE("justify-self and justify-items project onto the alignment fields") {
    Page page("<div id=p style='justify-items: legacy center'><div id=a style='justify-self: safe end'></div>"
        "<div id=b></div></div>");
    CHECK(page.flex("a").justifySelf == (PrLayoutAlignment_End | PrLayoutAlignmentFlag_Safe));
    CHECK(page.flex("p").justifyItems == (PrLayoutAlignment_Center | PrLayoutAlignmentFlag_Legacy));
    CHECK(page.flex("b").justifySelf == PrLayoutAlignment_Auto);
}

TEST_CASE("a block-level button is as wide as its content, and its ratio sizes it from its minimum height") {
    // A button's auto inline size is its fit-content size, so in a stretched flex item its block size transfers from
    // the width its min-height gives it, not from the item's.
    Page page("<div style='display: flex'><div id=item><div style='height: 50px; width: 100px'></div><button id=b "
        "style='all: unset; display: block; height: 100%; aspect-ratio: 1; min-height: 50px'></button></div></div>"
        "<button id=w style='all: unset; display: block'><span style='display: inline-block; width: 40px; "
        "height: 10px'></span></button>");
    CHECK(page.bounds("item").bottom - page.bounds("item").top == 100.0f);
    CHECK(page.bounds("b").right - page.bounds("b").left == 100.0f);
    CHECK(page.bounds("w").right - page.bounds("w").left == 40.0f);
}

TEST_CASE("object-fit projects onto the decoration group") {
    Page page("<img id=a style='object-fit: contain'><img id=b style='object-fit: scale-down'><img id=c "
        "style='object-fit: cover'><img id=d>");
    CHECK(page.decoration("a").objectFit == PrLayoutObjectFit_Contain);
    CHECK(page.decoration("b").objectFit == PrLayoutObjectFit_ScaleDown);
    CHECK(page.decoration("c").objectFit == PrLayoutObjectFit_Cover);
    CHECK(page.decoration("d").objectFit == PrLayoutObjectFit_Fill);
}

TEST_CASE("background layers project in order, each taking its item of every background list property") {
    Page page("<div id=a style='background: linear-gradient(90deg, red, blue) 10px 20% / 30px auto no-repeat "
        "content-box padding-box, conic-gradient(from 90deg at 0 0, white 0 25%, black 0 50%) repeat-x, "
        "lime'></div><div id=b style='background-image: radial-gradient(circle 10px at right, red, blue)'></div><div id=c></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    PrLayoutDecorationStyle a = page.decoration("a");
    CHECK(sameColor(a.background, PrColor{0, 1, 0, 1}));
    // The final layer, which sets the color, has no image, and keeps its place.
    REQUIRE(prLayoutBackgroundLayerCount(tree, a.backgroundLayers) == 3);
    CHECK(prLayoutBackgroundLayer(tree, a.backgroundLayers, 2).kind == PrLayoutImageKind_None);
    PrLayoutBackgroundLayer top = prLayoutBackgroundLayer(tree, a.backgroundLayers, 0);
    CHECK(top.kind == PrLayoutImageKind_Gradient);
    CHECK(top.gradient.kind == PrLayoutGradientKind_Linear);
    CHECK(top.gradient.angle == 90.0f);
    // Legacy colors interpolate in sRGB.
    CHECK(top.gradient.space == PrColorSpace_Srgb);
    CHECK(top.gradient.stopCount == 2);
    CHECK(sameColor(top.gradient.stops[1].color, PrColor{0, 0, 1, 1}));
    CHECK(top.positionX.bits == prLayoutLengthPx(10).bits);
    CHECK(top.positionY.bits == prLayoutLengthPercent(20).bits);
    CHECK(top.sizeX.bits == prLayoutLengthPx(30).bits);
    CHECK(top.sizeY.bits == prLayoutLengthAuto().bits);
    CHECK(top.repeatX == PrLayoutBackgroundRepeat_NoRepeat);
    CHECK(top.repeatY == PrLayoutBackgroundRepeat_NoRepeat);
    CHECK(top.origin == PrLayoutVisualBox_ContentBox);
    CHECK(top.clip == PrLayoutBackgroundClip_PaddingBox);
    PrLayoutBackgroundLayer bottom = prLayoutBackgroundLayer(tree, a.backgroundLayers, 1);
    CHECK(bottom.gradient.kind == PrLayoutGradientKind_Conic);
    CHECK(bottom.gradient.angle == 90.0f);
    CHECK(bottom.gradient.centerX.bits == prLayoutLengthPx(0).bits);
    CHECK(bottom.gradient.stopCount == 4);
    CHECK(bottom.gradient.stops[1].position.bits == prLayoutLengthPercent(25).bits);
    CHECK(bottom.repeatX == PrLayoutBackgroundRepeat_Repeat);
    CHECK(bottom.repeatY == PrLayoutBackgroundRepeat_NoRepeat);
    // The color takes the bottom layer's clip.
    CHECK(a.backgroundClip == PrLayoutBackgroundClip_BorderBox);

    PrLayoutBackgroundLayer radial = prLayoutBackgroundLayer(tree, page.decoration("b").backgroundLayers, 0);
    CHECK(radial.gradient.kind == PrLayoutGradientKind_Radial);
    CHECK(radial.gradient.shape == PrLayoutRadialShape_Circle);
    CHECK(radial.gradient.extent == PrLayoutRadialExtent_Radii);
    CHECK(radial.gradient.radiusX.bits == prLayoutLengthPx(10).bits);
    CHECK(radial.gradient.centerX.bits == prLayoutLengthPercent(100).bits);
    CHECK(page.decoration("c").backgroundLayers == kPrLayoutBackgroundNone);
}

TEST_CASE("background-blend-mode gives each layer its blend mode, repeating its list over the layers") {
    Page page("<div id=a style='background-image: linear-gradient(red, red), linear-gradient(blue, blue), "
        "linear-gradient(lime, lime); background-blend-mode: multiply, plus-lighter'></div>"
        "<div id=b style='background-image: linear-gradient(red, red)'></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    PrLayoutBackgroundIndex a = page.decoration("a").backgroundLayers;
    REQUIRE(prLayoutBackgroundLayerCount(tree, a) == 3);
    CHECK(prLayoutBackgroundLayer(tree, a, 0).blendMode == PrDrawBlendMode_Multiply);
    // plus-lighter is an operator, and the list repeats for the third layer.
    CHECK(prLayoutBackgroundLayer(tree, a, 1).blendMode == PrDrawBlendMode_Normal);
    CHECK(prLayoutBackgroundLayer(tree, a, 1).composite == PrDrawComposite_PlusLighter);
    CHECK(prLayoutBackgroundLayer(tree, a, 2).blendMode == PrDrawBlendMode_Multiply);
    PrLayoutBackgroundLayer b = prLayoutBackgroundLayer(tree, page.decoration("b").backgroundLayers, 0);
    CHECK(b.blendMode == PrDrawBlendMode_Normal);
    CHECK(b.composite == PrDrawComposite_SourceOver);
}

TEST_CASE("filter() images project as their input filtered by the lists of each filter() around it, innermost first") {
    Page page("<div id=a style='background-image: filter(filter(linear-gradient(red, blue), sepia(1)), "
        "invert(1) blur(2px))'></div>"
        "<div id=b style='background-image: filter(linear-gradient(red, blue), url(#missing) invert(1))'></div>"
        "<div id=c style='background-image: filter(url(missing.png), invert(1))'></div>"
        "<div id=d style='background-image: filter(linear-gradient(red, blue), grayscale() drop-shadow(1px 2px))'></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    PrLayoutBackgroundLayer a = prLayoutBackgroundLayer(tree, page.decoration("a").backgroundLayers, 0);
    CHECK(a.kind == PrLayoutImageKind_Gradient);
    REQUIRE(a.filterCount == 3);
    CHECK(a.filters[0].kind == PrLayoutFilterKind_Sepia);
    CHECK(a.filters[1].kind == PrLayoutFilterKind_Invert);
    CHECK(a.filters[2].kind == PrLayoutFilterKind_Blur);
    CHECK(a.filters[2].amount == 2.0f);
    // A URL that names no filter element leaves the list filtering nothing.
    PrLayoutBackgroundLayer b = prLayoutBackgroundLayer(tree, page.decoration("b").backgroundLayers, 0);
    CHECK(b.kind == PrLayoutImageKind_Gradient);
    CHECK(b.filterCount == 0);
    // An input that cannot be displayed draws nothing.
    PrLayoutBackgroundLayer c = prLayoutBackgroundLayer(tree, page.decoration("c").backgroundLayers, 0);
    CHECK(c.kind == PrLayoutImageKind_None);
    // The list computes as the filter property's does: omitted arguments take their defaults.
    CHECK(resolved(page, "d", PrCssProperty_BackgroundImage) ==
        "filter(linear-gradient(rgb(255, 0, 0), rgb(0, 0, 255)), grayscale(1) drop-shadow(currentcolor 1px 2px 0px))");
}

TEST_CASE("light-dark() of images picks the image or none of the element's used color scheme") {
    Page page("");
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.font = page.defaultFont;
    host.shaper = page.shaper;
    PrHtmlPage* htmlPage = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(htmlPage, "<style>div { background-image: light-dark(linear-gradient(red, blue), none), "
        "light-dark(none, radial-gradient(red, blue)) }</style><div id=light style='color-scheme: light'></div>"
        "<div id=dark style='color-scheme: dark'></div>"
        "<div id=both style='color-scheme: light dark'></div>", "about:blank", nullptr) == PrStatus_Ok);
    PrCssPresentation* presentation = prHtmlPagePresentation(htmlPage);
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(htmlPage));
    // The kinds of an element's two layers.
    struct Kinds {
        PrLayoutImageKind first;
        PrLayoutImageKind second;
        bool operator==(const Kinds&) const = default;
    };
    // Returns the kinds of the element's two layers.
    auto kinds = [&](const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(document), id);
        REQUIRE(element != nullptr);
        PrLayoutTree* tree = prCssPresentationTree(presentation);
        PrLayoutNode node = prCssPresentationLayoutNode(presentation, prDomElementAsNode(element));
        PrLayoutStyle record = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, node));
        PrLayoutBackgroundIndex layers =
            prLayoutDecorationStyleRecord(tree, record.groups[PrLayoutGroup_Decoration]).backgroundLayers;
        REQUIRE(prLayoutBackgroundLayerCount(tree, layers) == 2);
        return Kinds{prLayoutBackgroundLayer(tree, layers, 0).kind, prLayoutBackgroundLayer(tree, layers, 1).kind};
    };
    auto prefer = [&](PrAppColorScheme scheme) {
        PrAppUserPreferences preferences{.colorScheme = scheme};
        prHtmlPageSetUserPreferences(htmlPage, &preferences);
        prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    };
    const Kinds lightKinds{PrLayoutImageKind_Gradient, PrLayoutImageKind_None};
    const Kinds darkKinds{PrLayoutImageKind_None, PrLayoutImageKind_Gradient};
    prefer(PrAppColorScheme_Light);
    CHECK(kinds("light") == lightKinds);
    CHECK(kinds("dark") == darkKinds);
    CHECK(kinds("both") == lightKinds);
    // The preference reaches the element that allows both schemes, which alone projects again.
    prefer(PrAppColorScheme_Dark);
    CHECK(prCssPresentationStats(presentation).elementsStyled == 1);
    CHECK(kinds("both") == darkKinds);
    CHECK(kinds("light") == lightKinds);
    CHECK(verified(presentation));
    prHtmlPageDestroy(htmlPage);
}

TEST_CASE("a gradient interpolates in Oklab unless its colors are all legacy, and a missing component takes its neighbor's") {
    Page page("<div id=a style='background-image: linear-gradient(red, color(srgb 0 0 1))'></div>"
        "<div id=b style='background-image: linear-gradient(in oklch longer hue, red, blue)'></div>"
        "<div id=c style='background-image: linear-gradient(in srgb, color(srgb 1 0 0), "
        "color(srgb none 0.5 0.5), color(srgb 0 0 1))'></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    CHECK(prLayoutBackgroundLayer(tree, page.decoration("a").backgroundLayers, 0).gradient.space == PrColorSpace_Oklab);
    PrLayoutGradient b = prLayoutBackgroundLayer(tree, page.decoration("b").backgroundLayers, 0).gradient;
    CHECK(b.space == PrColorSpace_Oklch);
    CHECK(b.hueMethod == PrColorHueMethod_Longer);
    // The middle stop's red is 1 toward the first stop, and 0 toward the last: two stops at one position.
    PrLayoutGradient c = prLayoutBackgroundLayer(tree, page.decoration("c").backgroundLayers, 0).gradient;
    REQUIRE(c.stopCount == 4);
    CHECK(sameColor(c.stops[1].color, PrColor{1, 0.5f, 0.5f, 1}));
    CHECK(c.stops[2].position.bits == prLayoutLengthNone().bits);
    CHECK(sameColor(c.stops[2].color, PrColor{0, 0.5f, 0.5f, 1}));
}

TEST_CASE("a gradient's stop keeps a hue that it states in the interpolation space, even where it is powerless") {
    Page page("<div id=a style='background-image: linear-gradient(in hsl, hsl(30 0% 100%), blue)'></div>"
        "<div id=b style='background-image: linear-gradient(in oklch, hsl(30 0% 100%), blue)'></div>"
        "<div id=c style='background-image: linear-gradient(in hsl, red, white)'></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    PrLayoutGradient a = prLayoutBackgroundLayer(tree, page.decoration("a").backgroundLayers, 0).gradient;
    REQUIRE(a.stopCount == 2);
    CHECK(a.stops[0].hasHue);
    CHECK(a.stops[0].hue == 30.0f);
    CHECK(a.stops[1].hasHue);
    CHECK(a.stops[1].hue == doctest::Approx(240));
    // A conversion to another space makes a powerless hue missing, so it takes the hue of the stop that it mixes with.
    PrLayoutGradient b = prLayoutBackgroundLayer(tree, page.decoration("b").backgroundLayers, 0).gradient;
    REQUIRE(b.stopCount == 2);
    CHECK(b.stops[0].hasHue);
    CHECK(b.stops[0].hue == b.stops[1].hue);
    // White converted to HSL is within rounding of full lightness, which leaves its hue powerless.
    PrLayoutGradient c = prLayoutBackgroundLayer(tree, page.decoration("c").backgroundLayers, 0).gradient;
    REQUIRE(c.stopCount == 2);
    CHECK(c.stops[1].hue == c.stops[0].hue);
}

TEST_CASE("the root takes the body's background layers when its own background is empty") {
    Page page("<body id=body style='background: linear-gradient(red, blue)'>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    PrDomElement* root = prDomDocumentElement(page.document);
    PrLayoutNode rootNode = prCssPresentationLayoutNode(page.presentation, prDomElementAsNode(root));
    PrLayoutStyle rootStyle = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, rootNode));
    PrLayoutDecorationStyle rootDecoration =
        prLayoutDecorationStyleRecord(tree, rootStyle.groups[PrLayoutGroup_Decoration]);
    CHECK(prLayoutBackgroundLayerCount(tree, rootDecoration.backgroundLayers) == 1);
    CHECK(page.decoration("body").backgroundLayers == kPrLayoutBackgroundNone);
}

TEST_CASE("system colors and light-dark() resolve in the element's color scheme") {
    Page page("<div id=light style='background: Canvas; color: light-dark(red, blue)'></div>"
        "<div id=dark style='color-scheme: dark; background: Canvas; color: light-dark(red, blue)'></div>"
        "<div id=both style='color-scheme: light dark; background: CanvasText'></div>"
        "<div id=accent style='accent-color: rgb(255 128 0); background: AccentColor; "
        "border: solid ThreeDDarkShadow'></div><mark id=mark>x</mark>");
    CHECK(sameColor(page.decoration("light").background, PrColor{1, 1, 1, 1}));
    CHECK(sameColor(page.color("light").color, PrColor{1, 0, 0, 1}));
    CHECK(sameColor(page.color("dark").color, PrColor{0, 0, 1, 1}));
    CHECK(prFloat16ToFloat(page.decoration("dark").background.r) < 0.2f);
    // With both schemes, the user's preference, which is light, decides.
    CHECK(sameColor(page.decoration("both").background, PrColor{0, 0, 0, 1}));
    CHECK(sameColor(page.decoration("accent").background, PrColor{1, 0.5f, 0, 1}));
    // A deprecated system color stands for the one it computes to.
    CHECK(sameColor(page.decoration("accent").borderColor[PrRectSide_Top], PrColor{0.463f, 0.463f, 0.463f, 1}));
    CHECK(sameColor(page.decoration("mark").background, PrColor{1, 1, 0, 1}));
}

TEST_CASE("color functions resolve: color-mix(), relative colors, contrast-color() and device-cmyk()") {
    Page page("<div id=mix style='background: color-mix(in srgb, red, blue)'></div>"
        "<div id=share style='background: color-mix(in srgb, red 20%, blue 20%)'></div>"
        "<div id=three style='background: color-mix(in srgb, red, lime, blue)'></div>"
        "<div id=relative style='background: rgb(from red r 255 b / calc(alpha / 2))'></div>"
        "<div id=hue style='background: hsl(from red calc(h + 120) s l)'></div>"
        "<div id=contrast style='background: contrast-color(navy)'></div>"
        "<div id=cmyk style='background: device-cmyk(0 0.5 1 0)'></div><div id=none style='background: rgb(0 0 255 / none)'></div>"
        "<div id=parent style='color: rgb(0 0 255)'><div id=child style='border: solid; border-color: "
        "color-mix(in srgb, currentcolor, white)'></div></div>");
    CHECK(sameColor(page.decoration("mix").background, PrColor{0.5f, 0, 0.5f, 1}));
    // Percentages that sum below 100% scale the alpha.
    CHECK(sameColor(page.decoration("share").background, PrColor{0.5f, 0, 0.5f, 0.4f}));
    CHECK(sameColor(page.decoration("three").background, PrColor{1.0f / 3, 1.0f / 3, 1.0f / 3, 1}));
    CHECK(sameColor(page.decoration("relative").background, PrColor{1, 1, 0, 0.5f}));
    CHECK(sameColor(page.decoration("hue").background, PrColor{0, 1, 0, 1}));
    CHECK(sameColor(page.decoration("contrast").background, PrColor{1, 1, 1, 1}));
    CHECK(sameColor(page.decoration("cmyk").background, PrColor{1, 0.5f, 0, 1}));
    // A missing alpha draws as zero.
    CHECK(prFloat16ToFloat(page.decoration("none").background.a) == 0.0f);
    // currentcolor outside the color property resolves where it is used.
    CHECK(sameColor(page.decoration("child").borderColor[PrRectSide_Top], PrColor{0.5f, 0.5f, 1, 1}));
}

TEST_CASE("outline and background-clip project onto the decoration group, an outline of style none with no width") {
    Page page("<div id=a style='outline: 3px dashed blue; outline-offset: 2px; background-clip: content-box'></div>"
        "<div id=b style='outline-style: auto; outline-width: 1px; outline-offset: -0.1px'></div><div id=c "
        "style='outline-width: 4px'></div>");
    CHECK(page.decoration("a").outlineStyle == PrDrawBorderStyle_Dashed);
    CHECK(page.decoration("a").outlineWidth.raw == prLayoutUnitFromPx(3).raw);
    CHECK(page.decoration("a").outlineOffset.raw == prLayoutUnitFromPx(2).raw);
    CHECK(sameColor(page.decoration("a").outlineColor, PrColor{0, 0, 1, 1}));
    CHECK(page.decoration("a").backgroundClip == PrLayoutBackgroundClip_ContentBox);
    CHECK(page.decoration("b").outlineStyle == PrDrawBorderStyle_Solid);
    // The offset computes unsnapped, and layout snaps it as a border width, as it does the outline's width.
    CHECK(page.decoration("b").outlineOffset.raw == prLayoutUnitFromPx(-0.1f).raw);
    CHECK(page.decoration("c").outlineStyle == PrDrawBorderStyle_None);
    CHECK(page.decoration("c").outlineWidth.raw == 0);
    CHECK(page.decoration("c").backgroundClip == PrLayoutBackgroundClip_BorderBox);
}

TEST_CASE("box-shadow projects onto the decoration group as a list of shadows from the top one down") {
    Page page("<div id=a style='color: lime; box-shadow: 1px 2px 3px 4px red, inset 0 0 5px'></div>"
        "<div id=b style='box-shadow: none'></div><div id=c style='box-shadow: blue -1px 1px -3px'></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    PrLayoutShadowIndex a = page.decoration("a").shadows;
    REQUIRE(prLayoutShadowCount(tree, a) == 2);
    PrLayoutShadow top = prLayoutShadowAt(tree, a, 0);
    CHECK(top.offset.x == 1);
    CHECK(top.offset.y == 2);
    CHECK(top.blur == 3);
    CHECK(top.spread == 4);
    CHECK(!top.inset);
    CHECK(sameColor(top.color, PrColor{1, 0, 0, 1}));
    PrLayoutShadow inner = prLayoutShadowAt(tree, a, 1);
    CHECK(inner.inset);
    CHECK(inner.blur == 5);
    // A shadow that names no color takes the current color.
    CHECK(sameColor(inner.color, PrColor{0, 1, 0, 1}));
    CHECK(page.decoration("b").shadows == kPrLayoutShadowNone);
    // A negative blur radius is invalid and drops the declaration.
    CHECK(page.decoration("c").shadows == kPrLayoutShadowNone);
}

TEST_CASE("anonymous boxes, replaced tables, fixed row backgrounds, stretch bases and br roots lay out and paint") {
    auto paint = [](Page& page) {
        prDrawPictureRelease(prLayoutTreePaint(prCssPresentationTree(page.presentation)));
    };
    // An anonymous table inside a line, with a box out of flow in an anonymous row, paints its anonymous boxes as
    // visible.
    Page anonymous("<div>a<span style='display: table-cell'>b<div id=c style='position: absolute'>c</div></span>d</div>");
    CHECK(anonymous.bounds("c").right > anonymous.bounds("c").left);
    paint(anonymous);
    // A replaced element that displays as a table is laid out and painted as a replaced box.
    Page replaced("<img id=a style='display: table; width: 20px; height: 10px; border-radius: 2px'>");
    CHECK(replaced.box("a").display == PrLayoutDisplay_Table);
    paint(replaced);
    // A row's fixed background, painted in its cells, closes each clip in the list that opened it.
    Page track("<table><tr id=a style='background: linear-gradient(red, blue) fixed'><td>x</td></tr></table>");
    CHECK(track.box("a").display == PrLayoutDisplay_TableRow);
    paint(track);
    // A stretch basis reaches layout as stretch, which fills the container's main size.
    Page stretch("<div style='display: flex'><div id=a style='flex: 0 1 stretch'>x</div></div>");
    CHECK(stretch.flex("a").basis.bits == prLayoutLengthStretch().bits);
    // A br that is the document's element lays out as an element, as the viewport's root.
    Page root("<p>a</p>");
    PrDomNode* document = prDomDocumentAsNode(root.document);
    PrDomElement* html = prDomDocumentElement(root.document);
    REQUIRE(prDomNodeRemoveChild(document, prDomElementAsNode(html)) == PrStatus_Ok);
    PrDomElement* br = nullptr;
    REQUIRE(prDomElementCreate(root.document, "br", nullptr, &br) == PrStatus_Ok);
    REQUIRE(prDomNodeAppendChild(document, prDomElementAsNode(br)) == PrStatus_Ok);
    prHtmlPresentationUpdate(root.presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    PrLayoutTree* tree = prCssPresentationTree(root.presentation);
    CHECK(prLayoutNodeKind(tree, prCssPresentationLayoutNode(root.presentation, prDomElementAsNode(br))) ==
        PrLayoutNodeKind_Element);
}

TEST_CASE("box-shadow's longhands make a shadow of each offset, and their other lists repeat to the offsets' length") {
    Page page("<div id=a style='box-shadow-offset: 2px, none, 1px 3px; box-shadow-color: red, blue; "
        "box-shadow-position: inset'></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    PrLayoutShadowIndex a = page.decoration("a").shadows;
    REQUIRE(prLayoutShadowCount(tree, a) == 2);
    // A single offset length is both offsets.
    PrLayoutShadow first = prLayoutShadowAt(tree, a, 0);
    CHECK(first.offset.x == 2);
    CHECK(first.offset.y == 2);
    CHECK(first.inset);
    CHECK(sameColor(first.color, PrColor{1, 0, 0, 1}));
    // The offset of none makes no shadow, and the color list repeats from its start for the third offset.
    PrLayoutShadow second = prLayoutShadowAt(tree, a, 1);
    CHECK(second.offset.x == 1);
    CHECK(second.offset.y == 3);
    CHECK(second.inset);
    CHECK(sameColor(second.color, PrColor{1, 0, 0, 1}));
}

TEST_CASE("a calculation that folds into a length inside a function leaves the function's computed value whole") {
    Page page("<!doctype html><style>#t { font-size: 40px }</style><div id=t></div>");
    prDomElementSetAttribute(byId(page, "t"), "style",
        "background-image: radial-gradient(circle calc(-0.5em + 10px) at calc(-1em + 10px) calc(-2em + 10px), red, blue)");
    update(page);
    String value = resolved(page, "t", PrCssProperty_BackgroundImage);
    CHECK(prStringContains(value, "at -30px -70px, "));
    CHECK(prStringEndsWith(value, ")"));
}

TEST_CASE("an element that loses its box before its children's boxes are made gives them none, and gives them boxes "
        "again once it has a box") {
    // A query restyles the page before its first update, which queues the boxes of the div's text.
    Page page("<!doctype html><div id=div>hello world</div>");
    prCssPresentationDestroy(page.presentation);
    uint32_t sheetCount = 0;
    const PrCssUserAgentSheet* sheets = prHtmlUserAgentSheets(&sheetCount);
    PrCssPresentationDesc desc{
        .document = page.document,
        .font = page.defaultFont,
        .shaper = page.shaper,
        .agent = page.agent,
        .userAgentSheets = sheets,
        .userAgentSheetCount = sheetCount,
    };
    page.presentation = prCssPresentationCreate(&desc);
    prDomElementSetAttribute(byId(page, "div"), "hidden", "until-found");
    resolved(page, "div", PrCssProperty_Display);
    prDomElementSetAttribute(byId(page, "div"), "hidden", "");
    update(page);
    prDomElementRemoveAttribute(byId(page, "div"), "hidden");
    update(page);
    CHECK(prLayoutNodeFirstChild(prCssPresentationTree(page.presentation), page.node("div")) != kPrLayoutNodeNone);
}

TEST_CASE("an attribute that changes while its element is out of the document gives the element its hints again") {
    Page page("<!doctype html><svg><g id=g><rect id=r width=50 height=10 /></g></svg>");
    update(page);
    CHECK(resolved(page, "r", PrCssProperty_Width) == "50px");
    PrDomElement* rect = byId(page, "r");
    PrDomNode* group = prDomElementAsNode(byId(page, "g"));
    prDomNodeRetain(prDomElementAsNode(rect));
    REQUIRE(prDomNodeRemoveChild(group, prDomElementAsNode(rect)) == PrStatus_Ok);
    prDomElementSetAttribute(rect, "width", "100");
    REQUIRE(prDomNodeAppendChild(group, prDomElementAsNode(rect)) == PrStatus_Ok);
    prDomNodeRelease(prDomElementAsNode(rect));
    update(page);
    CHECK(resolved(page, "r", PrCssProperty_Width) == "100px");
    CHECK(verified(page.presentation));
}

TEST_CASE("a CSS animation in a marker's content moves the marker frame by frame") {
    Painted painted = paintedAtTwoTimes("<!doctype html><style>.turn { animation: turn 4s linear infinite }"
        " @keyframes turn { to { transform: rotate(90deg) } }</style>"
        "<svg width=0 height=0><marker id=m viewBox='-10 -10 20 20' markerWidth=20 markerHeight=20"
        " markerUnits=userSpaceOnUse><rect id=r class=turn x=-6 y=-6 width=12 height=12 /></marker></svg>"
        "<svg width=160 height=60><path d='M 20 30 H 140' stroke=black marker-start='url(#m)' /></svg>");
    CHECK(painted.first != painted.second);
}

TEST_CASE("a CSS animation of an instance's transform in a use element's shadow tree moves it frame by frame") {
    // An instance root's parent is the use's shadow root, but in the flat tree it is the use: SVG content, which no
    // compositor runs, so the presentation applies the animation.
    Painted painted = paintedAtTwoTimes("<!doctype html><style>.move { animation: move 4s linear infinite }"
        " @keyframes move { to { transform: translateX(80px) } }</style>"
        "<svg width=160 height=60><defs><rect id=r class=move x=20 y=20 width=20 height=20 /></defs><use href='#r' /></svg>");
    CHECK(painted.first != painted.second);
}

TEST_CASE("a host shows its shadow tree, a slot its assigned nodes, and a child that no slot takes has no box") {
    Page page("<div id=host><span id=named slot=x>a</span><span id=plain>b</span></div>");
    PrDomShadowRoot* shadow = attachShadow(page, "host", "<p id=inner>i</p><slot name=x></slot>");
    update(page);
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    PrLayoutNode inner = prCssPresentationLayoutNode(page.presentation, prDomElementAsNode(inShadow(shadow, "#inner")));
    CHECK(prLayoutNodeFirstChild(tree, page.node("host")) == inner);
    CHECK(prLayoutNodeParent(tree, page.node("named")) == page.node("host"));
    CHECK(page.node("plain") == kPrLayoutNodeNone);

    // Naming a slot that the tree lacks takes the element's box away, and adding that slot gives it back. A default
    // slot takes the child that names none.
    prDomElementSetAttribute(byId(page, "named"), "slot", "y");
    update(page);
    CHECK(page.node("named") == kPrLayoutNodeNone);
    prHtmlSetInnerHtml(prDomShadowRootAsNode(shadow), "<slot name=y></slot><slot></slot>");
    update(page);
    CHECK(page.node("named") != kPrLayoutNodeNone);
    CHECK(page.node("plain") != kPrLayoutNodeNone);
}

TEST_CASE("a slot shows its children while nothing is assigned to it, and a slotted element inherits from its slot") {
    Page page("<div id=host style='color: red'><span id=light slot=x>a</span></div>");
    PrDomShadowRoot* shadow =
        attachShadow(page, "host", "<style>slot { color: rgb(0, 128, 0) }</style><slot><em id=fallback>f</em></slot>"
            "<slot name=x></slot>");
    update(page);
    CHECK(resolvedOf(byId(page, "light"), PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(prCssPresentationLayoutNode(page.presentation, prDomElementAsNode(inShadow(shadow,
        "#fallback"))) != kPrLayoutNodeNone);
    // Assigning a node to the slot replaces its fallback content.
    prDomElementSetAttribute(byId(page, "light"), "slot", "");
    update(page);
    CHECK(prCssPresentationLayoutNode(page.presentation, prDomElementAsNode(inShadow(shadow,
        "#fallback"))) == kPrLayoutNodeNone);
    CHECK(page.node("light") != kPrLayoutNodeNone);
}

TEST_CASE("a tree's rules match its own elements, its host through :host and its slotted elements through ::slotted") {
    Page page("<style>p { width: 1px } #host { width: 10px } #host { height: 1px }</style>"
        "<div id=host class=on><span id=light class=s></span></div><p id=outer></p>");
    PrDomShadowRoot* shadow = attachShadow(page, "host", "<style>p { width: 2px } :host { width: 20px; height: 5px !important }"
        ":host(.on) p { height: 3px } ::slotted(.s) { display: block; width: 4px }"
        "</style><p id=inner></p><slot></slot>");
    update(page);
    CHECK(px(page.box("outer").width) == 1.0f);
    PrDomElement* inner = inShadow(shadow, "#inner");
    CHECK(resolvedOf(inner, PrCssProperty_Width) == "2px");
    CHECK(resolvedOf(inner, PrCssProperty_Height) == "3px");
    // The host's own normal rule wins over its :host rule, and the :host rule's important declaration wins
    // (css-cascade-5/#cascade-context).
    CHECK(px(page.box("host").width) == 10.0f);
    CHECK(resolvedOf(byId(page, "host"), PrCssProperty_Height) == "5px");
    CHECK(resolvedOf(byId(page, "light"), PrCssProperty_Width) == "4px");
    // A change to the host's class reaches the shadow tree's elements through :host().
    prDomElementSetAttribute(byId(page, "host"), "class", "");
    update(page);
    CHECK(resolvedOf(inner, PrCssProperty_Height) != "3px");
}

TEST_CASE("::part() styles a part of a shadow tree in the context of the tree around the host that exports it") {
    Page page("<style>#host::part(label) { color: rgb(0, 128, 0); background-color: rgb(0, 128, 0) }"
        "#host.on::part(label) { outline-color: rgb(0, 0, 255) } x-a::part(fwd) { color: rgb(1, 2, 3) }</style>"
        "<x-a id=host></x-a>");
    PrDomShadowRoot* shadow = attachShadow(page, "host", "<style>span { color: red; background-color: red !important }"
        ":host::part(label) { border-top-color: rgb(0, 0, 255) }</style>"
        "<span id=label part='label other' style='color: blue'></span><x-b id=inner exportparts='in: fwd'></x-b>");
    PrDomElement* label = inShadow(shadow, "#label");
    update(page);
    // The outer context's normal declaration wins over the inner context's and over the style attribute, and the inner
    // context's important declaration wins over it (css-cascade-5/#cascade-context).
    CHECK(resolvedOf(label, PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolvedOf(label, PrCssProperty_BackgroundColor) == "rgb(255, 0, 0)");
    // The shadow tree's own rules reach its parts through :host::part().
    CHECK(resolvedOf(label, PrCssProperty_BorderTopColor) == "rgb(0, 0, 255)");

    // A change to the host's class, or to the part's names, restyles the part.
    CHECK(resolvedOf(label, PrCssProperty_OutlineColor) != "rgb(0, 0, 255)");
    prDomElementSetAttribute(byId(page, "host"), "class", "on");
    CHECK(resolvedOf(label, PrCssProperty_OutlineColor) == "rgb(0, 0, 255)");
    prDomElementSetAttribute(label, "part", "other");
    CHECK(resolvedOf(label, PrCssProperty_Color) == "rgb(0, 0, 255)");
    prDomElementSetAttribute(label, "part", "label");
    CHECK(resolvedOf(label, PrCssProperty_Color) == "rgb(0, 128, 0)");

    // A host forwards the parts of its own shadow tree under the names its exportparts gives them, and a change to the
    // attribute restyles them.
    PrDomShadowRootInit init = prDomShadowRootInitDefault(PrDomShadowRootMode_Open);
    PrDomShadowRoot* innerShadow = nullptr;
    REQUIRE(prDomElementAttachShadow(inShadow(shadow, "#inner"), &init, &innerShadow) == PrStatus_Ok);
    prHtmlSetInnerHtml(prDomShadowRootAsNode(innerShadow), "<i id=deep part=in></i>");
    PrDomElement* deep = inShadow(innerShadow, "#deep");
    CHECK(resolvedOf(deep, PrCssProperty_Color) == "rgb(1, 2, 3)");
    prDomElementSetAttribute(inShadow(shadow, "#inner"), "exportparts", "in: other");
    CHECK(resolvedOf(deep, PrCssProperty_Color) != "rgb(1, 2, 3)");
}

TEST_CASE("::part() reaches the pseudo-elements of a part: ::before generates a box, and ::first-line styles its line") {
    Page page("<style>#host::part(mark)::before { content: 'x'; color: rgb(0, 128, 0) }"
        "#host::part(lead)::first-line { color: rgb(0, 0, 255) }</style><div id=host></div>");
    PrDomShadowRoot* shadow = attachShadow(page, "host", "<span id=mark part=mark></span><span id=late></span>"
        "<div id=lead part=lead>line</div>");
    update(page);
    auto generates = [&](PrDomElement* element) {
        uint32_t at = cssPresentationNodeEntry(page.presentation, prDomElementAsNode(element));
        REQUIRE(at != kHashMissing);
        return page.presentation->entries.data[at].pseudos[kBeforePseudo] != nullptr;
    };
    CHECK(generates(inShadow(shadow, "#mark")));
    CHECK(resolvedOf(inShadow(shadow, "#mark"), PrCssProperty_Color, "::before") == "rgb(0, 128, 0)");
    CHECK(resolvedOf(inShadow(shadow, "#lead"), PrCssProperty_Color, "::first-line") == "rgb(0, 0, 255)");
    // An element that becomes a part generates the part's ::before.
    CHECK_FALSE(generates(inShadow(shadow, "#late")));
    prDomElementSetAttribute(inShadow(shadow, "#late"), "part", "mark");
    update(page);
    CHECK(generates(inShadow(shadow, "#late")));
}

TEST_CASE("a part restyles when an element that the selector before its ::part() reads changes") {
    Page page("<style>.on > #host::part(label) { color: rgb(0, 128, 0) }</style><div id=outer><div id=host></div></div>");
    PrDomShadowRoot* shadow = attachShadow(page, "host", "<span id=label part=label></span>");
    update(page);
    PrDomElement* label = inShadow(shadow, "#label");
    CHECK(resolvedOf(label, PrCssProperty_Color) == "rgb(0, 0, 0)");
    prDomElementSetAttribute(byId(page, "outer"), "class", "on");
    CHECK(resolvedOf(label, PrCssProperty_Color) == "rgb(0, 128, 0)");
}

TEST_CASE("a part's style attribute is in its own tree's context, between the contexts around it and the one inside it") {
    // The part is a host too. Its own shadow tree's :host is the innermost context, whose important declaration wins
    // over the style attribute's; the style attribute's important declaration wins over the outer ::part()'s.
    Page page("<style>#outer::part(p) { color: rgb(255, 0, 0) !important; background-color: rgb(255, 0, 0) !important"
        "; outline-color: rgb(0, 0, 255) }</style><div id=outer></div>");
    PrDomShadowRoot* shadow = attachShadow(page, "outer", "<div id=p part=p style='color: rgb(0, 128, 0) !important;"
        " background-color: rgb(1, 2, 3) !important; outline-color: rgb(255, 0, 0)'></div>");
    PrDomElement* part = inShadow(shadow, "#p");
    PrDomShadowRootInit init = prDomShadowRootInitDefault(PrDomShadowRootMode_Open);
    PrDomShadowRoot* inner = nullptr;
    REQUIRE(prDomElementAttachShadow(part, &init, &inner) == PrStatus_Ok);
    prHtmlSetInnerHtml(prDomShadowRootAsNode(inner), "<style>:host { color: rgb(0, 0, 255) !important }</style>");
    update(page);
    CHECK(resolvedOf(part, PrCssProperty_Color) == "rgb(0, 0, 255)");
    CHECK(resolvedOf(part, PrCssProperty_BackgroundColor) == "rgb(1, 2, 3)");
    // The outer context's normal declaration wins over the style attribute's.
    CHECK(resolvedOf(part, PrCssProperty_OutlineColor) == "rgb(0, 0, 255)");
}

TEST_CASE("a ::part() rule in @scope matches the host that originates the ::part() against the scope") {
    // An @scope rule without a prelude is scoped to the parent of its style element (css-cascade-6/#scope-limits): here
    // the host, whose parts `:scope::part()` reaches. The other host is outside that scope.
    Page page("<x-a id=in><style>@scope { :scope::part(label) { color: rgb(0, 128, 0) } }</style></x-a>"
        "<x-a id=out></x-a>");
    PrDomShadowRoot* inside = attachShadow(page, "in", "<span id=label part=label></span>");
    PrDomShadowRoot* outside = attachShadow(page, "out", "<span id=label part=label></span>");
    update(page);
    CHECK(resolvedOf(inShadow(inside, "#label"), PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolvedOf(inShadow(outside, "#label"), PrCssProperty_Color) == "rgb(0, 0, 0)");
}

TEST_CASE("a ::part() rule in @scope in the host's shadow tree matches the host as the scope's root") {
    Page page("<div id=explicit></div><div id=implicit></div>");
    PrDomShadowRoot* explicitShadow = attachShadow(page, "explicit",
        "<style>@scope (:host) { :scope::part(label) { color: rgb(0, 128, 0) } }</style><span id=label part=label></span>");
    PrDomShadowRoot* implicitShadow = attachShadow(page, "implicit",
        "<style>@scope { :scope::part(label) { color: rgb(0, 128, 0) } }</style><span id=label part=label></span>");
    update(page);
    CHECK(resolvedOf(inShadow(explicitShadow, "#label"), PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolvedOf(inShadow(implicitShadow, "#label"), PrCssProperty_Color) == "rgb(0, 128, 0)");
}

TEST_CASE("a host's style attribute is in its own tree's context, which :host's important declarations win over") {
    // The style attribute's normal declarations win over the shadow tree's :host rules, and lose to their important
    // ones, as the host's own rules do; its important declarations win over the host's own
    // (css-cascade-5/#cascade-sort).
    Page page("<style>#host { background-color: rgb(255, 0, 0) !important }</style><div id=host style='color: rgb(0, 128,"
        " 0); outline-color: rgb(255, 0, 0) !important; background-color: rgb(0, 128, 0) !important'></div>");
    attachShadow(page, "host",
        "<style>:host { color: rgb(255, 0, 0); outline-color: rgb(0, 0, 255) !important }</style>");
    update(page);
    PrDomElement* host = byId(page, "host");
    CHECK(resolvedOf(host, PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolvedOf(host, PrCssProperty_OutlineColor) == "rgb(0, 0, 255)");
    CHECK(resolvedOf(host, PrCssProperty_BackgroundColor) == "rgb(0, 128, 0)");
}

TEST_CASE("a sheet's default namespace does not keep :host from matching its featureless host, but :host(*) obeys it") {
    Page page("<div id=bare></div><div id=argument></div>");
    attachShadow(page, "bare", "<style>@namespace url(http://www.w3.org/2000/svg); :host { width: 20px }</style>");
    attachShadow(page, "argument", "<style>@namespace url(http://www.w3.org/2000/svg); :host(*) { width: 20px }</style>");
    update(page);
    CHECK(resolvedOf(byId(page, "bare"), PrCssProperty_Width) == "20px");
    CHECK(resolvedOf(byId(page, "argument"), PrCssProperty_Width) != "20px");
}

TEST_CASE("a :host rule's nested rules match through its featureless host, as :is(:host) does") {
    // selectors-4/#featureless: the host matches :is() and :where() of :host, and nothing else of them.
    Page page("<div id=host class=x></div>");
    PrDomShadowRoot* shadow = attachShadow(page, "host", "<style>:host { .n { width: 10px } &::before { content: 'a';"
        " width: 20px } } :is(.x) .n { height: 5px } :where(:host) .n { min-width: 1px }</style><p class=n></p>");
    update(page);
    PrDomElement* inner = inShadow(shadow, ".n");
    CHECK(resolvedOf(inner, PrCssProperty_Width) == "10px");
    CHECK(resolvedOf(inner, PrCssProperty_Height) != "5px");
    CHECK(resolvedOf(inner, PrCssProperty_MinWidth) == "1px");
    CHECK(resolved(page, "host", PrCssProperty_Width, "::before") == "20px");
}

TEST_CASE("a shadow tree's @scope can be rooted at its featureless host") {
    // css-cascade-6/#scope-effects: :scope matches the host where it is the root, and nothing else matches it. An
    // @scope with no start in a style element at the top of the tree is rooted at the host
    // (css-cascade-6/#scope-limits).
    Page page("<div id=host class=x></div><div id=other></div>");
    PrDomShadowRoot* shadow = attachShadow(page, "host", "<style>@scope (:host) { :scope { width: 10px } .n { width: 20px }"
        " .x { height: 5px } } @scope { :scope { min-width: 1px } > .n { min-height: 2px } }</style><p class=n></p>");
    update(page);
    CHECK(resolvedOf(byId(page, "host"), PrCssProperty_Width) == "10px");
    CHECK(resolvedOf(byId(page, "host"), PrCssProperty_Height) != "5px");
    CHECK(resolvedOf(byId(page, "host"), PrCssProperty_MinWidth) == "1px");
    PrDomElement* inner = inShadow(shadow, ".n");
    CHECK(resolvedOf(inner, PrCssProperty_Width) == "20px");
    CHECK(resolvedOf(inner, PrCssProperty_MinHeight) == "2px");
    CHECK(resolvedOf(byId(page, "other"), PrCssProperty_Width) != "10px");
}

TEST_CASE("a sheet's default namespace does not keep a :host rule's `&` from matching its featureless host") {
    Page page("<div id=host></div>");
    attachShadow(page, "host", "<style>@namespace url(http://www.w3.org/2000/svg); :host { & { width: 20px } }</style>");
    update(page);
    CHECK(resolvedOf(byId(page, "host"), PrCssProperty_Width) == "20px");
}

TEST_CASE("an inherited group whose declarations restate its initial values is the initial group") {
    using namespace pr_impl;
    Page page("<style>.reset { font: 12px serif } .tabular { font-variant-numeric: tabular-nums }"
        ".normal { font-kerning: auto; font-variant-caps: initial }</style>"
        "<p id=a class=reset>a</p><p id=b class=tabular>b</p><p id=c class=normal>c</p>");
    auto group = [&](const char* id) {
        PrDomElement* element = prDomNodeGetElementById(prDomDocumentAsNode(page.document), id);
        const CssComputedStyle* style = cssPresentationStyle(page.presentation, element);
        REQUIRE(style != nullptr);
        return style->groups[CssStyleGroup_Typography];
    };
    CHECK(group("a") == group("c"));
    CHECK(group("b") != group("a"));
}

TEST_CASE("under a legacy justify-items, a child's plain legacy is the parent's, as legacy and its position") {
    using namespace pr_impl;
    Page page("<style>@keyframes k { from, to { justify-items: legacy } } #animated { animation: k 1s paused }"
        "#declares { align-items: start }</style>"
        "<div style='justify-items: center legacy'><p id=plain></p><p id=declares></p><p id=animated></p></div>"
        "<div style='justify-items: legacy right'><p id=right></p></div>");
    frame(page, 0);
    // However the parent's value was written, the child's is legacy and the position.
    CHECK(resolvedOf(byId(page, "plain"), PrCssProperty_JustifyItems) == "legacy center");
    CHECK(resolvedOf(byId(page, "declares"), PrCssProperty_JustifyItems) == "legacy center");
    CHECK(resolvedOf(byId(page, "right"), PrCssProperty_JustifyItems) == "legacy right");
    // A keyframe's plain legacy computes as a declaration's does.
    CHECK(resolvedOf(byId(page, "animated"), PrCssProperty_JustifyItems) == "legacy center");
    // A child that declares nothing of the group shares the table's group for the parent's position, which it does not
    // build.
    auto flex = [&](const char* id) {
        const CssComputedStyle* style = cssPresentationStyle(page.presentation, byId(page, id));
        REQUIRE(style != nullptr);
        return style->groups[CssStyleGroup_Flex];
    };
    CHECK(flex("plain") == page.presentation->styles.legacyFlex[CssLegacyItems_Center]);
    CHECK(flex("right") == page.presentation->styles.legacyFlex[CssLegacyItems_Right]);
}

TEST_CASE("ex, cap, ch and ic measure the element's font, and their root forms the root's") {
    // Ahem's x-height and cap height are 0.8em, and every glyph is an em square. It has no water ideograph, and no face
    // of the page has one, so ic is an em.
    Page page("<html style='font: 10px Ahem'><body style='font: 20px Tinos'>"
        "<div id=a style='font: 20px Ahem; width: 2ex; height: 3cap'></div>"
        "<div id=b style='font: 20px Ahem; width: 3ch; height: 1ic'></div><div id=c style='width: 1rch; height: 2rex'></div>"
        "<div id=d style='font: 20px Ahem; writing-mode: vertical-rl; text-orientation: upright; width: 1ch; "
        "height: 1ch'></div><div id=e style='width: 2ex'></div>");
    auto size = [&](const char* id) {
        PrRect r = page.bounds(id);
        return PrVec2{r.right - r.left, r.bottom - r.top};
    };
    CHECK(size("a").x == 32);
    CHECK(size("a").y == 48);
    CHECK(size("b").x == 60);
    CHECK(size("b").y == 20);
    CHECK(size("c").x == 10);
    CHECK(size("c").y == 16);
    CHECK(size("d").x == 20);
    CHECK(size("d").y == 20);
    // Tinos measures its own x-height, which is not half its em.
    CHECK(size("e").x > 15);
    CHECK(size("e").x < 25);
    CHECK(size("e").x != 20);
}

TEST_CASE("a positioned inline box in a multi-column container, holding boxes out of flow, paints") {
    Page page(R"(<style>
        section { width: 300px; height: 100px; border: blue 1px solid }
        .columns { column-width: 100px; column-fill: auto; height: 100px }
        inline-block { display: inline-block }
        .cb { position: relative }
        abs { position: absolute; background: purple; width: 100px; height: 50px }
        abs.p0 { top: 0; left: 0; background: blue }
    </style><section>123 <span class="cb">456<br><inline-block>7 <abs></abs><abs class="p0"></abs></inline-block>
    </span></section><section class="columns">123 <span class="cb">456<br><inline-block>7 <abs></abs>
    <abs class="p0"></abs></inline-block></span></section>)");
    frame(page, 0);
}

TEST_CASE("letter-spacing and word-spacing add their lengths after each character and each space") {
    // Every Ahem glyph is an em square.
    Page page("<div style='font: 10px Ahem'><span id=a style='letter-spacing: 2px'>abc</span><br>"
        "<span id=b style='word-spacing: 50%'>a b</span><br><span id=c style='letter-spacing: 0.5em'>ab</span><br>"
        "<span id=d style='letter-spacing: normal; word-spacing: normal'>a b</span></div>");
    auto width = [&](const char* id) {
        PrRect r = page.bounds(id);
        return r.right - r.left;
    };
    CHECK(width("a") == 36);
    CHECK(width("b") == 35);
    CHECK(width("c") == 30);
    CHECK(width("d") == 30);
}

TEST_CASE("plain legacy justify-items computes to the parent's legacy value, and otherwise to normal") {
    Page page("<div id=c style='justify-items: legacy center'><div id=a><div id=b style='justify-items: legacy'>"
        "<div id=x></div></div><div id=n style='justify-items: normal'><div id=y></div></div>"
        "<div id=i style='justify-items: initial'></div><div id=u style='justify-items: unset'></div>"
        "<div style='display: contents'><div id=z></div></div></div></div><div id=o><div id=p></div></div>");
    CHECK(resolved(page, "a", PrCssProperty_JustifyItems) == "legacy center");
    CHECK(resolved(page, "b", PrCssProperty_JustifyItems) == "legacy center");
    CHECK(resolved(page, "x", PrCssProperty_JustifyItems) == "legacy center");
    CHECK(resolved(page, "i", PrCssProperty_JustifyItems) == "legacy center");
    CHECK(resolved(page, "u", PrCssProperty_JustifyItems) == "legacy center");
    CHECK(resolved(page, "z", PrCssProperty_JustifyItems) == "legacy center");
    // An element with a value of its own passes nothing on, and without a legacy ancestor plain legacy is normal.
    CHECK(resolved(page, "y", PrCssProperty_JustifyItems) == "normal");
    CHECK(resolved(page, "o", PrCssProperty_JustifyItems) == "normal");
    CHECK(resolved(page, "p", PrCssProperty_JustifyItems) == "normal");
    CHECK(page.flex("x").justifyItems == (PrLayoutAlignment_Center | PrLayoutAlignmentFlag_Legacy));
    CHECK(page.flex("p").justifyItems == PrLayoutAlignment_Normal);
}

TEST_CASE("a legacy justify-items reaches the boxes under it as the elements between change and move") {
    Page page("<body style='margin: 0; width: 200px'><center id=c><div id=m><div><div id=a style='width: 40px'>a</div>"
        "</div></div></center><div id=plain><div id=moved><div id=b style='width: 40px'>b</div></div></div>"
        "<center><div id=g style='display: grid; grid-template-columns: 200px'><div id=i style='width: 40px'>i</div>"
        "</div></center></body>");
    CHECK(page.bounds("a").left == 80.0f);
    CHECK(page.bounds("b").left == 0.0f);
    // A grid container passes the legacy value to its items.
    CHECK(page.bounds("i").left == 80.0f);
    // An element between that sets its own value stops it, and passes it on again once it no longer does.
    prDomElementSetAttribute(byId(page, "m"), "style", "justify-items: normal");
    update(page);
    CHECK(page.bounds("a").left == 0.0f);
    CHECK(verified(page.presentation));
    prDomElementSetAttribute(byId(page, "m"), "style", "");
    update(page);
    CHECK(page.bounds("a").left == 80.0f);
    CHECK(verified(page.presentation));
    // A subtree moved under the center element is centered, though nothing in it changed.
    REQUIRE(prDomNodeAppendChild(prDomElementAsNode(byId(page, "c")), prDomElementAsNode(byId(page, "moved"))) ==
        PrStatus_Ok);
    update(page);
    CHECK(page.bounds("b").left == 80.0f);
    CHECK(verified(page.presentation));
}

TEST_CASE("an align attribute of a cell or a div, and a center element, place their block-level descendants") {
    // The ways mail centers its content: a table in a center-aligned cell, a box in divs under such a cell, and a
    // paragraph in a center element. A right-aligned div places its boxes at its right. An element with its own
    // justify-items stops a legacy one, and a paragraph's align attribute aligns only its text.
    Page page("<body style='margin: 0; width: 400px'><table width=400 cellspacing=0 cellpadding=0><tr><td align=center>"
        "<table id=t width=200><tr><td>x</td></tr></table></td></tr></table>"
        "<div align=center><div><div id=d style='width: 100px'>y</div></div></div>"
        "<center><p id=p style='width: 100px'>z</p><div id=w>w</div></center>"
        "<div align=right><div id=r style='width: 100px'>r</div></div>"
        "<div align=center><div style='justify-items: normal'><div id=n style='width: 100px'>n</div></div></div>"
        "<p align=center><span id=s style='display: block; width: 100px'>s</span></p>"
        "<div align=justify><div id=j style='width: 100px'>j</div></div>"
        "<center><div align=justify><div id=k style='width: 100px'>k</div></div></center></body>");
    CHECK(page.bounds("t").left == 100.0f);
    CHECK(page.bounds("d").left == 150.0f);
    CHECK(page.bounds("p").left == 150.0f);
    // A box with auto width still fills its space: the alignment positions boxes without sizing them.
    CHECK(page.bounds("w").left == 0.0f);
    CHECK(page.bounds("w").right == 400.0f);
    CHECK(page.bounds("r").left == 300.0f);
    CHECK(page.bounds("n").left == 0.0f);
    CHECK(page.bounds("s").left == 0.0f);
    CHECK(page.bounds("j").left == 0.0f);
    // A justified element places its descendants at the left, even inside a centered one.
    CHECK(page.bounds("k").left == 0.0f);
}

// --- Container queries ---

TEST_CASE("a box that a container's content erases as layout styles it leaves no sticky box behind") {
    Page page("<style>.container { min-width: 30px; container-type: inline-size }"
        ".scroller { overflow: scroll; width: 100px; height: 100px }@container (width = 100px) { .scroller { display: none } }"
        ".float { float: left }</style><div style='display: flow-root; width: 100px'>"
        "<div class=float style='width: 50px; height: 50px'></div>"
        "<div class=float style='width: 100px; height: 50px'></div>"
        "<div class=container id=c><div class=scroller id=s><div style='position: sticky; top: 0'></div></div></div>"
        "</div>");
    CHECK(verified(page.presentation));
}

TEST_CASE("a script reads the style that its container's size gives, after a change to the container and the rules") {
    Page page("<style>.horizontal { width: 100px; height: 200px; container-type: size }</style>"
        "<div id=container><div id=target>Test</div></div>");
    // Each round adds the container's class and a rule, reads, and takes both away, as a script that tests one query
    // after another does.
    auto round = [&](const char* query) {
        CHECK(custom(page, "target", "--applied") == "");
        prDomElementSetAttribute(byId(page, "container"), "class", "horizontal");
        PrDomElement* style = nullptr;
        REQUIRE(prDomElementCreate(page.document, "style", nullptr, &style) == PrStatus_Ok);
        String text = format("@container {} {{ #target {{ --applied:true }} }}", query);
        prDomNodeSetTextContent(prDomElementAsNode(style), text.view());
        prDomNodeAppendChild(prDomElementAsNode(prDomDocumentHead(page.document)), prDomElementAsNode(style));
        String applied = custom(page, "target", "--applied");
        prDomElementSetAttribute(byId(page, "container"), "class", "");
        prDomNodeRemove(prDomElementAsNode(style));
        return applied;
    };
    CHECK(round("(width < 100px)") == "");
    CHECK(round("(width >= 100px)") == "true");
    CHECK(round("(height >= 200px)") == "true");
}

TEST_CASE("a replaced element that becomes a size query container, and then a multicol container, lays out") {
    Page page("<span style='column-count: 1'><table></table></span><video id=video></video><input id=input>");
    prDomElementSetAttribute(byId(page, "video"), "style", "container-type: inline-size");
    update(page);
    prDomElementSetAttribute(byId(page, "video"), "style", "container-type: inline-size; column-count: 1");
    prDomElementSetAttribute(byId(page, "input"), "type", "button");
    update(page);
    CHECK(verified(page.presentation));
}

TEST_CASE("a container length follows its query container's size, and passes by a container that has no box for it") {
    Page page("<style>body { margin: 0 } #g, #p { container-type: size } #g { width: 300px; height: 250px }"
        " #p { width: 200px; height: 150px } #t { width: 10cqw; height: 10cqh }</style>"
        "<div id=g><div id=p><div id=t></div></div></div>");
    CHECK(resolved(page, "t", PrCssProperty_Width) == "20px");
    CHECK(resolved(page, "t", PrCssProperty_Height) == "15px");
    // A new size of the container restyles the content that read it, in the same update.
    prDomElementSetAttribute(byId(page, "p"), "style", "width: 100px");
    update(page);
    CHECK(px(page.box("t").width) == 10);
    CHECK(verified(page.presentation));
    // A table, an inline box and no box at all take no size containment, so the lengths pass to the next container.
    // Each starts from the container that layout gave a size.
    const char* displays[] = {"table", "inline", "contents", "none"};
    for (const char* display : displays) {
        prDomElementSetAttribute(byId(page, "p"), "style", "");
        CHECK(resolved(page, "t", PrCssProperty_Width) == "20px");
        String style = format("display: {}", display);
        prDomElementSetAttribute(byId(page, "p"), "style", style.view());
        CHECK(resolved(page, "t", PrCssProperty_Width) == "30px");
        CHECK(resolved(page, "t", PrCssProperty_Height) == "25px");
        update(page);
        CHECK(verified(page.presentation));
    }
    // A container that stops being one and is one again before the next layout, which finds its box as it last laid it
    // out, is given its size again.
    prDomElementSetAttribute(byId(page, "p"), "style", "");
    CHECK(resolved(page, "t", PrCssProperty_Width) == "20px");
    prDomElementSetAttribute(byId(page, "p"), "style", "container-type: normal");
    // A read of a style that read no container's size restyles the document, and lays nothing out.
    CHECK(resolved(page, "g", PrCssProperty_Width) == "300px");
    prDomElementSetAttribute(byId(page, "p"), "style", "");
    CHECK(resolved(page, "t", PrCssProperty_Width) == "20px");
    // A container in its inline axis alone is passed by in its block axis.
    prDomElementSetAttribute(byId(page, "p"), "style", "container-type: inline-size; writing-mode: vertical-lr");
    CHECK(resolved(page, "t", PrCssProperty_Width) == "30px");
    CHECK(resolved(page, "t", PrCssProperty_Height) == "15px");
    prDomElementSetAttribute(byId(page, "p"), "style", "");
    CHECK(resolved(page, "t", PrCssProperty_Width) == "20px");
    update(page);
    CHECK(px(page.box("t").width) == 20);
    CHECK(verified(page.presentation));
}

TEST_CASE("a container's own pseudo-element follows the container's size") {
    Page page("<style>body { margin: 0 } #c { container-type: inline-size; width: 200px }"
        " #c::before { content: ''; display: block; width: 50cqw; height: 1px }</style><div id=c></div>");
    CHECK(resolved(page, "c", PrCssProperty_Width, "::before") == "100px");
    prDomElementSetAttribute(byId(page, "c"), "style", "width: 400px");
    update(page);
    CHECK(resolved(page, "c", PrCssProperty_Width, "::before") == "200px");
    CHECK(verified(page.presentation));
}

TEST_CASE("a restyle of a size query container's whole content leaves it to layout, which styles it once") {
    // A new viewport restyles every element. The content of #o and of #i, which reads their sizes, is styled as layout
    // gives each container its size, and not before at the size that it had.
    Page page("<style>body { margin: 0 } #o { container-type: inline-size; width: 50vw } p { width: 10cqw }"
        " @container (width > 300px) { p { color: green } } #i { container-type: inline-size; width: 50% }</style>"
        "<div id=o><p id=a>a</p><p>b</p><div id=i><p id=n>n</p></div></div>");
    // The load styles every element of the content, and layout styles again the four that read the containers' sizes.
    CHECK(page.loaded.elementsStyled == 13);
    CHECK(px(page.box("a").width) == 40);
    CHECK(sameColor(page.color("a").color, PrColor{0, 0.5f, 0, 1}));
    CHECK(px(page.box("n").width) == 20);
    CHECK(sameColor(page.color("n").color, PrColor{0, 0, 0, 1}));
    prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{1400, 600}));
    // html, head, style, body, #o, its three children, and #n: each once.
    CHECK(prCssPresentationStats(page.presentation).elementsStyled == 9);
    CHECK(px(page.box("a").width) == 70);
    CHECK(px(page.box("n").width) == 35);
    CHECK(sameColor(page.color("n").color, PrColor{0, 0.5f, 0, 1}));
    CHECK(verified(page.presentation));
}

TEST_CASE("a container whose box a restyle makes as it leaves the content to layout gets its children's boxes") {
    // A custom property on the root restyles every element, and in a new viewport the content of each container is left
    // to layout as its box is made: the text of one whose box was erased before, and the boxes of the children of one
    // that had display contents.
    Page page("<style>#h { container-type: inline-size; display: var(--h, block) }"
        " #d { container-type: inline-size; display: var(--d, contents) }</style>"
        "<div id=h>hello <b id=hb>x</b></div><div id=d>there <b id=db>y</b></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    PrDomElement* root = prDomDocumentElement(page.document);
    prDomElementSetAttribute(root, "style", "--h: none");
    update(page);
    CHECK(page.node("h") == kPrLayoutNodeNone);
    prDomElementSetAttribute(root, "style", "--d: block");
    resize(page, 900);
    CHECK(verified(page.presentation));
    CHECK(prLayoutNodeFirstChild(tree, page.node("h")) != kPrLayoutNodeNone);
    CHECK(prLayoutNodeFirstChild(tree, page.node("d")) != kPrLayoutNodeNone);
    CHECK(page.node("db") != kPrLayoutNodeNone);
}

TEST_CASE("svg content that layout's restyle of a container's content changes is drawn as the update lays it out") {
    // A custom property on the root restyles every element, and the content of the container, the svg's with it, is
    // styled as layout lays the container out, after the svg content was brought up to date for the restyle.
    Page fonts("");
    SteppedClock clock;
    PrHtmlHost host = prHtmlHostDefault(manualClock());
    host.context = &clock;
    host.clock = &clock.reading;
    host.font = fonts.defaultFont;
    host.shaper = fonts.shaper;
    PrHtmlPage* page = prHtmlPageCreate(&host);
    REQUIRE(prHtmlPageLoad(page, "<!doctype html><style>:root { --c: rgb(0, 0, 255) }</style>"
        "<div style='container-type: inline-size'><svg width=20 height=20><rect width=20 height=20"
        " style='fill: var(--c)' /></svg></div>", "about:blank", nullptr) == PrStatus_Ok);
    runDue(page);
    PrLayoutCompositorDesc compositorDesc{.clock = &clock.reading};
    PrLayoutCompositor* compositor = prLayoutCompositorCreate(&compositorDesc);
    PrHtmlViewDesc desc{.page = page, .compositor = compositor};
    PrHtmlView* view = prHtmlViewCreate(&desc);
    prHtmlViewSetViewport(view, PrVec2{800, 600});
    auto painted = [&] {
        PrLayoutPlayer* player = prLayoutPlayerCreate();
        PrDrawPlay play{};
        prHtmlViewFlush(view);
        prLayoutCompositorPlay(compositor, 0, prAffine2Identity(), player, &play);
        const PrDrawPicture* picture = prDrawPlayPicture(&play);
        String text = String::adopt(prDrawPictureDump(picture));
        prDrawPictureRelease(picture);
        prLayoutPlayerDestroy(player);
        return text;
    };
    painted();
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page));
    prDomElementSetAttribute(prDomDocumentElement(document), "style", "--c: rgb(0, 255, 0)");
    // One update, in a new viewport, leaves the svg content nothing to take.
    PrCssPresentation* presentation = prHtmlPagePresentation(page);
    prHtmlViewSetViewport(view, PrVec2{900, 600});
    prHtmlPresentationUpdate(presentation, prLayoutVecFromPx(PrVec2{900, 600}));
    CHECK(presentation->svgNotes.count == 0);
    String green = painted();
    prDomElementSetAttribute(prDomDocumentElement(document), "style", "--c: rgb(0, 0, 255)");
    String wideBlue = painted();
    CHECK(green != wideBlue);
    prDomElementSetAttribute(prDomDocumentElement(document), "style", "--c: rgb(0, 255, 0)");
    CHECK(painted() == green);
    prHtmlViewDestroy(view);
    prLayoutCompositorDestroy(compositor);
    prHtmlPageDestroy(page);
}

TEST_CASE("an animation finds the timeline that layout's restyle of a container's content declares, in that update") {
    // #a, outside the container, is styled before the content of the container, whose #s declares the timeline in the
    // scope of an element that holds both.
    Page page("<style>@keyframes fade { to { opacity: 0 } } #o { timeline-scope: --t } #c { container-type: inline-size }"
        " #s { overflow: hidden; height: 20px; scroll-timeline-name: var(--n, --none) } #s div { height: 40px }"
        " #a { animation: fade linear; animation-timeline: --t }</style>"
        "<div id=o><div id=a></div><div id=c><div id=s><div></div></div></div></div>");
    PrCssAnimation* found[1] = {};
    REQUIRE(prCssDocumentAnimations(page.document, byId(page, "a"), false, found, 1) == 1);
    CHECK(prCssAnimationTimeline(found[0]) == nullptr);
    // The update presents the animation on the timeline, with no restyle after it.
    prDomElementSetAttribute(prDomDocumentElement(page.document), "style", "--n: --t");
    prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{900, 600}));
    CHECK(prCssAnimationTimeline(found[0]) != nullptr);
    prCssAnimationRelease(found[0]);
    CHECK(verified(page.presentation));
}

TEST_CASE("content that a restyle leaves to layout is styled though layout does not lay it out") {
    // Layout lays out no box that a table column group holds. It lays out a foreignObject's box as SVG places it.
    Page page("<style>.c { container-type: size; width: 100px; height: 100px } p { padding-left: 1rem }</style>"
        "<div style='display: table-column-group'><div class=c><p id=g>g</p></div></div>"
        "<svg><foreignObject width=200 height=200><div class=c><p id=f>f</p></div></foreignObject></svg>");
    CHECK(verified(page.presentation));
    prDomElementSetAttribute(prDomDocumentElement(page.document), "style", "font-size: 20px");
    resize(page, 900);
    CHECK(resolved(page, "g", PrCssProperty_PaddingLeft) == "20px");
    CHECK(resolved(page, "f", PrCssProperty_PaddingLeft) == "20px");
    CHECK(verified(page.presentation));
}

TEST_CASE("a parallel restyle computes ahead none of the content that it leaves to layout, which layout's does") {
    String html = "<style>#c { container-type: inline-size; width: 50vw } p { width: 10cqw }</style>";
    for (uint32_t i = 0; i < 600; ++i)
        html.append("<div></div>");
    html.append("<div id=c>");
    for (uint32_t i = 0; i < 600; ++i)
        html.append("<p></p>");
    html.append("</div>");
    HostPool pool(4);
    Page page(html, PrVec2{800, 600}, withPool(pool));
    prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{1000, 600}));
    PrCssPresentationStats stats = prCssPresentationStats(page.presentation);
    // Every element is styled once, and all but the root ahead: the content by layout's restyle alone.
    CHECK(stats.elementsStyled == 1205);
    CHECK(stats.elementsStyledAhead == 1204);
    CHECK(verified(page.presentation));
}

TEST_CASE("a parallel restyle that leaves a new container's content to layout takes what it computed ahead after it") {
    // The prefetch computes the content of a container that the inserted subtree holds, which it could not foresee, and
    // the walk then takes the styles of the elements after the container.
    HostPool pool(4);
    Page page("<style>.c { container-type: inline-size }</style><div id=top></div>", PrVec2{800, 600}, withPool(pool));
    PrDomElement* subtree = nullptr;
    REQUIRE(prDomElementCreate(page.document, "div", nullptr, &subtree) == PrStatus_Ok);
    PrDomElement* container = nullptr;
    REQUIRE(prDomNodeAppendElement(prDomElementAsNode(subtree), "div", nullptr, &container) == PrStatus_Ok);
    prDomElementSetAttribute(container, "class", "c");
    PrDomElement* child = nullptr;
    for (uint32_t i = 0; i < 600; ++i)
        REQUIRE(prDomNodeAppendElement(prDomElementAsNode(container), "p", nullptr, &child) == PrStatus_Ok);
    for (uint32_t i = 0; i < 600; ++i)
        REQUIRE(prDomNodeAppendElement(prDomElementAsNode(subtree), "span", nullptr, &child) == PrStatus_Ok);
    prDomNodeAppendChild(prDomElementAsNode(byId(page, "top")), prDomElementAsNode(subtree));
    // An insertion in a new viewport leaves the content of the container to layout.
    PrCssPresentationStats stats = resize(page, 900);
    // Each element is styled once, and all but the new subtree's root ahead: the spans and the container from what the
    // walk computed ahead, and the content from what layout's restyle computed ahead again.
    CHECK(stats.elementsStyled == 1202);
    CHECK(stats.elementsStyledAhead == 1201);
    CHECK(verified(page.presentation));
}

TEST_CASE("layout's restyle of a size query container's content styles each element once, ::before and all") {
    // An element with pseudo-elements but no ::backdrop is no element of the top layer, which waits for the layout.
    Page page("<style>.c { container-type: inline-size; width: 50% } p::before { content: 'x' }"
        " @container (width > 420px) { p { color: green } }</style><div class=c><p id=a>a</p><p>b</p><p>c</p></div>");
    PrCssPresentationStats stats = resize(page, 900);
    CHECK(stats.elementsStyled == 3);
    CHECK(resolved(page, "a", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(verified(page.presentation));
}

TEST_CASE("a restyle leaves to layout the content of the size query containers whose content layout lays out") {
    // Layout lays out the content of a button, a text control and a select, and that of no replaced element, whose
    // content the restyle then styles.
    Page page("<style>.c { container-type: inline-size; width: 200px } p, option { padding-left: 1rem }</style>"
        "<button class=c><p id=b>b</p></button><textarea class=c>x</textarea>"
        "<select class=c><option id=o>o</option></select><video class=c><p id=v>v</p></video>");
    prDomElementSetAttribute(prDomDocumentElement(page.document), "style", "font-size: 20px");
    resize(page, 900);
    CHECK(resolved(page, "b", PrCssProperty_PaddingLeft) == "20px");
    CHECK(resolved(page, "o", PrCssProperty_PaddingLeft) == "20px");
    CHECK(resolved(page, "v", PrCssProperty_PaddingLeft) == "20px");
    CHECK(verified(page.presentation));
}

TEST_CASE("an element that found no query container finds one that its ancestor becomes") {
    Page page("<style>body { margin: 0 } #c { width: 200px } #l { width: 50cqw }"
        " @container (min-width: 1px) { #q { color: green } } @container card { #n { color: green } }</style>"
        "<div id=c><p id=l>l</p><p id=q>q</p><p id=n>n</p></div>");
    CHECK(resolved(page, "l", PrCssProperty_Width) == "400px");
    prDomElementSetAttribute(byId(page, "c"), "style", "container: card / inline-size");
    CHECK(resolved(page, "l", PrCssProperty_Width) == "100px");
    CHECK(resolved(page, "q", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolved(page, "n", PrCssProperty_Color) == "rgb(0, 128, 0)");
    update(page);
    CHECK(verified(page.presentation));
    prDomElementSetAttribute(byId(page, "c"), "style", "container: other / inline-size");
    CHECK(resolved(page, "n", PrCssProperty_Color) == "rgb(0, 0, 0)");
    update(page);
    CHECK(verified(page.presentation));
}

TEST_CASE("a container query's viewport-relative length follows the viewport") {
    Page page("<style>#c { width: 500px; container-type: inline-size } @container (width > 50vw) { #p { color: red } }"
        "</style><div id=c><p id=p>p</p></div>", PrVec2{1200, 600});
    CHECK(resolved(page, "p", PrCssProperty_Color) == "rgb(0, 0, 0)");
    prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{800, 600}));
    CHECK(resolved(page, "p", PrCssProperty_Color) == "rgb(255, 0, 0)");
}

TEST_CASE("a size query's custom properties are substituted against its container, and follow it") {
    Page page("<style>#c { container-type: inline-size; width: 200px; font-size: 10px; --q: 100px }"
        " @container (width > var(--q)) { #a { color: green } }"
        " @container (var(--q) < width) and (width < calc(var(--q) * 3)) { #b { color: green } }"
        " @container (width > var(--missing, 15em)) { #f { color: green } }"
        " @container (width > var(--missing)) { #u { color: green } }"
        " @container not (width > var(--word)) { #w { color: green } } @media (width > var(--q)) { #m { color: red } }</style>"
        "<div id=c><div style='--q: 900px; --word: wide'><p id=a>a</p><p id=b>b</p><p id=f>f</p><p id=u>u</p>"
        "<p id=w>w</p><p id=m>m</p></div></div>");
    // The container's own value is read, not the reader's, and its own font resolves the length.
    CHECK(resolved(page, "a", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolved(page, "b", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolved(page, "f", PrCssProperty_Color) == "rgb(0, 128, 0)");
    // A reference to nothing, or a value that is no length after substitution, is unknown, as is its negation.
    CHECK(resolved(page, "u", PrCssProperty_Color) == "rgb(0, 0, 0)");
    CHECK(resolved(page, "w", PrCssProperty_Color) == "rgb(0, 0, 0)");
    // A media query has no element to substitute against.
    CHECK(resolved(page, "m", PrCssProperty_Color) == "rgb(0, 0, 0)");
    prDomElementSetAttribute(byId(page, "c"), "style", "--q: 300px");
    CHECK(resolved(page, "a", PrCssProperty_Color) == "rgb(0, 0, 0)");
    CHECK(resolved(page, "b", PrCssProperty_Color) == "rgb(0, 0, 0)");
    update(page);
    CHECK(verified(page.presentation));
}

TEST_CASE("a size query's attr() reads its container's attribute, whose change restyles the query's readers") {
    Page page("<style>#c { container-type: inline-size; width: 200px }"
        " @container (width > attr(data-q px, 0px)) { #a { color: green } }</style>"
        "<div id=c data-q=100><div><p id=a>a</p></div></div>");
    CHECK(resolved(page, "a", PrCssProperty_Color) == "rgb(0, 128, 0)");
    prDomElementSetAttribute(byId(page, "c"), "data-q", "300");
    CHECK(resolved(page, "a", PrCssProperty_Color) == "rgb(0, 0, 0)");
    update(page);
    CHECK(verified(page.presentation));
}

TEST_CASE("a size query's tree-counting functions count its container's siblings, and follow them") {
    Page page("<style>.c { container-type: inline-size; width: 120px }"
        " @container (width > calc(sibling-index() * 50px)) { p { color: green } }</style>"
        "<div id=s><div class=c id=c1><div><p id=a>a</p></div></div><div class=c id=c2><div><p id=b>b</p></div></div>"
        "<div class=c id=c3><div><p id=d>d</p></div></div></div>");
    CHECK(resolved(page, "a", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolved(page, "b", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolved(page, "d", PrCssProperty_Color) == "rgb(0, 0, 0)");
    // A sibling inserted before the containers moves each one on.
    PrDomElement* first = nullptr;
    REQUIRE(prDomElementCreate(page.document, "div", nullptr, &first) == PrStatus_Ok);
    prDomNodeInsertBefore(prDomElementAsNode(byId(page, "s")), prDomElementAsNode(first), prDomElementAsNode(byId(page, "c1")));
    CHECK(resolved(page, "a", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolved(page, "b", PrCssProperty_Color) == "rgb(0, 0, 0)");
    prDomNodeRemove(prDomElementAsNode(first));
    CHECK(resolved(page, "b", PrCssProperty_Color) == "rgb(0, 128, 0)");
    update(page);
    CHECK(verified(page.presentation));
}

TEST_CASE("a layout's restyle of a container applies the first letters in it, and the update the others after") {
    Page page("<style>.c { container-type: inline-size } #o::first-letter, #p::first-letter { color: blue }"
        "@container (min-width: 400px) { #a::first-letter, #b::first-letter, #k::first-letter, #q::first-letter,"
        "#h { color: green } }</style>"
        "<div id=a class=c style='width: 400px'><div id=ta class=c style='width: 300px'>AB</div></div>"
        "<div id=b class=c style='width: 300px'><div id=tb class=c style='width: 300px'>AB</div></div>"
        "<div id=o><div id=to>XY</div><div id=k class=c style='width: 400px'><div id=h>AB</div></div></div>"
        "<div id=p><div id=pc class=c style='width: 400px'><div id=q>AB</div></div></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    // The color of the box of the letter that starts the box of `id`.
    auto letterColor = [&](const char* id) {
        PrLayoutNode letter = prLayoutNodeFirstChild(tree, page.node(id));
        PrLayoutStyle record = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, letter));
        PrColor color = prColorFromColor16(prLayoutColorStyleRecord(tree, record.groups[PrLayoutGroup_Color]).color);
        return int(color.r * 255.0f + 0.5f) << 16 | int(color.g * 255.0f + 0.5f) << 8 | int(color.b * 255.0f + 0.5f);
    };
    // One update, painted, and nothing after it.
    auto paint = [&] {
        prHtmlPresentationUpdate(page.presentation, prLayoutVecFromPx(PrVec2{800, 600}));
        prDrawPictureRelease(prLayoutTreePaint(tree));
    };
    paint();
    // Each container's letter is its own, and the layout of one keeps the other's.
    CHECK(childBoxes(page, "ta") == "[A] B");
    CHECK(childBoxes(page, "tb") == "[A] B");
    CHECK(letterColor("ta") == 0x008000);
    CHECK(letterColor("tb") == 0x000000);
    // An element's first line ends before a container, whose change keeps the element's letter, laid out before the
    // container. The container's own letter is applied as its content is.
    CHECK(childBoxes(page, "to") == "[X] Y");
    CHECK(letterColor("to") == 0x0000ff);
    CHECK(childBoxes(page, "h") == "[A] B");
    CHECK(letterColor("h") == 0x008000);
    // The first letter of an element around a container is in the container, as the letter of an element in it is,
    // which a change of the container's size restyles.
    CHECK(childBoxes(page, "q") == "[A] B");
    CHECK(letterColor("q") == 0x008000);
    CHECK(verified(page.presentation));
    prDomElementSetAttribute(byId(page, "pc"), "style", "width: 300px");
    paint();
    CHECK(childBoxes(page, "q") == "[A] B");
    CHECK(letterColor("q") == 0x0000ff);
    CHECK(verified(page.presentation));
}

TEST_CASE("a pseudo-element that a container query takes away only during an update's layout keeps its animation") {
    Page page("<style>.c { height: 50px } #outer { container: outer / size; width: 100px }"
        "#inner { container: inner / size; width: 100px } @keyframes grow { to { width: 100px } }"
        "#t::before { content: 'p'; display: inline-block; width: 0px; animation: grow 10s linear }"
        "@container outer (min-width: 200px) { #t::before { content: none } }"
        "@container inner (min-width: 400px) { #t::before { content: 'p' } }</style>"
        "<div id=outer class=c><div id=inner class=c><div id=t>t</div></div></div>");
    frame(page, 0);
    frame(page, 1000);
    CHECK(resolved(page, "t", PrCssProperty_Width, "::before") == "10px");
    // The ::before is none only between the two containers' layouts, so its animation runs on.
    prDomElementSetAttribute(byId(page, "outer"), "style", "width: 200px");
    prDomElementSetAttribute(byId(page, "inner"), "style", "width: 400px");
    frame(page, 2000);
    CHECK(resolved(page, "t", PrCssProperty_Width, "::before") == "20px");
    // A ::before that the update ends without loses its animation, which starts over once it is generated again.
    prDomElementSetAttribute(byId(page, "inner"), "style", "width: 100px");
    frame(page, 3000);
    CHECK(childBoxes(page, "t") == "t");
    prDomElementSetAttribute(byId(page, "inner"), "style", "width: 400px");
    frame(page, 4000);
    frame(page, 5000);
    CHECK(resolved(page, "t", PrCssProperty_Width, "::before") == "10px");
    CHECK(verified(page.presentation));
}

TEST_CASE("an update whose container queries change during its layout is one style change event for transitions") {
    Page page("<style>.c { container-type: size; height: 50px } #outer { width: 100px; color: rgb(0, 128, 0) }"
        "@container (min-width: 200px) { #inner { color: rgb(255, 0, 0) } }"
        "@container (min-width: 400px) { #target, #inner::before, #added { color: rgb(0, 128, 0) } }"
        "#target, #inner::before, #added { transition: color 1s linear } #inner::before { content: 'b' }"
        "#target::after { content: 'a'; display: list-item }</style>"
        "<div id=outer class=c><div id=inner class=c><div id=target>t</div></div></div>");
    frame(page, 0);
    CHECK(resolved(page, "target", PrCssProperty_Color) == "rgb(0, 128, 0)");
    // The marker of #target's ::after, a pseudo-element of a pseudo-element, holds its styles as the others do.
    CHECK(resolved(page, "target", PrCssProperty_Display, "::after") == "list-item");

    // #target, and the container's pseudo-element, are red only between the two containers' layouts, which is not a
    // style that they had at the end of an update. Their styles before the update are their before-change styles, the
    // same as their last, and nothing transitions.
    prDomElementSetAttribute(byId(page, "outer"), "style", "width: 200px");
    prDomElementSetAttribute(byId(page, "inner"), "style", "width: 400px");
    frame(page, 0);
    CHECK(resolved(page, "inner", PrCssProperty_Color) == "rgb(255, 0, 0)");
    CHECK(resolved(page, "target", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolved(page, "inner", PrCssProperty_Color, "::before") == "rgb(0, 128, 0)");
    CHECK_FALSE(prCssPresentationIsAnimating(page.presentation));

    // A style that a container query gives in one update and changes in the next transitions from the first.
    prDomElementSetAttribute(byId(page, "inner"), "style", "width: 100px");
    frame(page, 0);
    frame(page, 250);
    CHECK(resolved(page, "target", PrCssProperty_Color) == "rgb(64, 96, 0)");
    CHECK(resolved(page, "inner", PrCssProperty_Color, "::before") == "rgb(64, 96, 0)");

    // An element that the update styles first has no before-change style, and starts no transition however many times
    // the update's layout restyles it.
    frame(page, 2000);
    PrDomElement* added = nullptr;
    REQUIRE(prDomElementCreate(page.document, "div", nullptr, &added) == PrStatus_Ok);
    prDomElementSetAttribute(added, "id", "added");
    prDomNodeAppendChild(prDomElementAsNode(byId(page, "inner")), prDomElementAsNode(added));
    prDomElementSetAttribute(byId(page, "inner"), "style", "width: 400px");
    frame(page, 2000);
    CHECK(resolved(page, "added", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolved(page, "target", PrCssProperty_Color) == "rgb(255, 0, 0)");
    frame(page, 2250);
    CHECK(resolved(page, "added", PrCssProperty_Color) == "rgb(0, 128, 0)");
    CHECK(resolved(page, "target", PrCssProperty_Color) == "rgb(191, 32, 0)");
    CHECK(verified(page.presentation));
}

TEST_CASE("a container that becomes inline as an ancestor's change restyles its subtree forgets its size") {
    Page page("<style>#p { --x: 1 } #a { container-type: size; width: 500px; height: 100px }"
        " @container (width > 100px) { #d { color: red } }</style><div id=p><div id=a><div id=d>d</div></div></div>");
    CHECK(resolved(page, "d", PrCssProperty_Color) == "rgb(255, 0, 0)");
    prDomElementSetAttribute(byId(page, "p"), "style", "--x: 2");
    prDomElementSetAttribute(byId(page, "a"), "style", "display: inline");
    update(page);
    CHECK(resolved(page, "d", PrCssProperty_Color) == "rgb(0, 0, 0)");
    CHECK(verified(page.presentation));
}

TEST_CASE("an element in the top layer is a root, out of every ancestor's clip and containing block") {
    Page page("<style>body { margin: 0 } #clip { overflow: hidden; position: relative; transform: translateX(100px);"
        " width: 10px; height: 10px } #t { width: 50px; height: 40px; top: 20px; left: 30px; display: contents }"
        " #t::backdrop { background: green }</style><div id=clip><div id=t><span>x</span></div></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    CHECK(prDomElementAddToTopLayer(byId(page, "t")) == PrStatus_Ok);
    update(page);
    CHECK(verified(page.presentation));
    // Its position computes to absolute, and display: contents to block (css-position-4/#top-styling).
    CHECK(resolved(page, "t", PrCssProperty_Position) == "absolute");
    CHECK(resolved(page, "t", PrCssProperty_Display) == "block");
    CHECK(resolved(page, "t", PrCssProperty_Overlay) == "auto");
    CHECK(prLayoutNodeParent(tree, page.node("t")) == kPrLayoutNodeNone);
    // The initial containing block holds it.
    CHECK(page.bounds("t").left == 30.0f);
    CHECK(page.bounds("t").top == 20.0f);
    CHECK(page.bounds("t").right == 80.0f);
    // Its ::backdrop is a root too, fixed and covering the viewport.
    PrLayoutNode backdrop = backdropBox(page, "t");
    REQUIRE(backdrop != kPrLayoutNodeNone);
    CHECK(prLayoutNodeParent(tree, backdrop) == kPrLayoutNodeNone);
    PrLayoutStyle record = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, backdrop));
    CHECK(prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]).position == PrLayoutPosition_Fixed);
    PrRect covered = prLayoutRectToPx(prLayoutNodeBounds(tree, backdrop, PrLayoutCoordinates_Viewport));
    CHECK(covered.left == 0.0f);
    CHECK(covered.top == 0.0f);
    CHECK(covered.right == 800.0f);
    CHECK(covered.bottom == 600.0f);
    // Leaving the top layer puts it back in its parent's box, as display: contents, and takes its ::backdrop away.
    CHECK(prDomElementRemoveFromTopLayer(byId(page, "t")) == PrStatus_Ok);
    update(page);
    CHECK(verified(page.presentation));
    CHECK(resolved(page, "t", PrCssProperty_Overlay) == "none");
    CHECK(page.node("t") == kPrLayoutNodeNone);
    CHECK(backdropBox(page, "t") == kPrLayoutNodeNone);
    CHECK(!prLayoutNodeIsValid(tree, backdrop));
}

TEST_CASE("an author's overlay applies to no element, and no animation of overlay does") {
    Page page("<style>@keyframes a { from { overlay: auto } to { overlay: auto } } #a { overlay: auto !important }"
        " #b { animation: a 10s } #t { overlay: none !important }</style><div id=a></div><div id=b></div>"
        "<div id=t></div>");
    prCssPresentationSetTime(page.presentation, 0);
    CHECK(prDomElementAddToTopLayer(byId(page, "t")) == PrStatus_Ok);
    prCssPresentationSetTime(page.presentation, 1000);
    update(page);
    CHECK(verified(page.presentation));
    CHECK(resolved(page, "a", PrCssProperty_Overlay) == "none");
    CHECK(resolved(page, "b", PrCssProperty_Overlay) == "none");
    CHECK(resolved(page, "t", PrCssProperty_Overlay) == "auto");
    CHECK(prLayoutNodeParent(prCssPresentationTree(page.presentation), page.node("t")) == kPrLayoutNodeNone);
}

TEST_CASE("a keyframe that reverts rolls back to a style that the top layer still decides") {
    Page page("<style>@keyframes k { from, to { position: revert } } #t { position: relative; animation: k 10s }"
        "</style><div id=t></div>");
    frame(page, 0);
    CHECK(resolved(page, "t", PrCssProperty_Position) == "static");
    CHECK(prDomElementAddToTopLayer(byId(page, "t")) == PrStatus_Ok);
    frame(page, 10);
    CHECK(verified(page.presentation));
    CHECK(resolved(page, "t", PrCssProperty_Position) == "absolute");
}

TEST_CASE("an element in the top layer that leaves the document takes its root with it") {
    Page page("<style>body { margin: 0 } #t { width: 50px; height: 40px; top: 20px; left: 30px }</style>"
        "<div id=parent><div id=t></div></div>");
    PrDomElement* t = byId(page, "t");
    CHECK(prDomElementAddToTopLayer(t) == PrStatus_Ok);
    update(page);
    CHECK(prCssDocumentElementFromPoint(page.document, 40, 30) == t);
    // The element is disconnected by the time it leaves the top layer, and the roots are laid out again without it.
    prDomNodeRetain(prDomElementAsNode(t));
    prDomNodeRemoveChild(prDomElementAsNode(byId(page, "parent")), prDomElementAsNode(t));
    update(page);
    CHECK(verified(page.presentation));
    CHECK(!prDomElementInTopLayer(t));
    CHECK(prCssDocumentElementFromPoint(page.document, 40, 30) != t);
    prDomNodeRelease(prDomElementAsNode(t));
}

TEST_CASE("the boxes of the top layer paint above every other box of the root's, in the order of the top layer") {
    Page page("<style>body { margin: 0 } div { position: absolute; width: 10px; height: 10px; top: 0; left: 0 }"
        " #z { z-index: 2147483647 }</style><div id=a></div><div id=b></div><div id=z></div>");
    CHECK(prDomElementAddToTopLayer(byId(page, "b")) == PrStatus_Ok);
    CHECK(prDomElementAddToTopLayer(byId(page, "a")) == PrStatus_Ok);
    update(page);
    CHECK(verified(page.presentation));
    PrDomElement* found[3]{};
    uint32_t count = prCssDocumentElementsFromPoint(page.document, 5, 5, found, 3);
    REQUIRE(count >= 3);
    CHECK(found[0] == byId(page, "a"));
    CHECK(found[1] == byId(page, "b"));
    CHECK(found[2] == byId(page, "z"));
    // An element added again moves to the top.
    CHECK(prDomElementRemoveFromTopLayer(byId(page, "b")) == PrStatus_Ok);
    CHECK(prDomElementAddToTopLayer(byId(page, "b")) == PrStatus_Ok);
    update(page);
    CHECK(verified(page.presentation));
    count = prCssDocumentElementsFromPoint(page.document, 5, 5, found, 3);
    REQUIRE(count >= 2);
    CHECK(found[0] == byId(page, "b"));
    CHECK(found[1] == byId(page, "a"));
}

TEST_CASE("a property that is not animatable neither animates nor transitions, whatever its style group") {
    Page page("<style>@keyframes k { from { will-change: transform; contain: paint; direction: rtl; opacity: 0 } }"
        " #a { width: 10px; height: 10px; animation: k 10s linear }"
        " #t { width: 10px; height: 10px; transition: all 1s linear allow-discrete }"
        " #t.c { will-change: transform; contain: paint; scroll-behavior: smooth; container-type: size; opacity: 0 }"
        "</style><div id=a></div><div id=t></div>");
    frame(page, 0);
    CHECK(resolved(page, "a", PrCssProperty_Opacity) == "0");
    CHECK(resolved(page, "a", PrCssProperty_WillChange) == "auto");
    CHECK(resolved(page, "a", PrCssProperty_Contain) == "none");
    CHECK(resolved(page, "a", PrCssProperty_Direction) == "ltr");
    prDomElementSetAttribute(byId(page, "t"), "class", "c");
    frame(page, 0);
    frame(page, 100);
    // A discrete transition would keep the old values to its midpoint.
    CHECK(resolved(page, "t", PrCssProperty_Opacity) == "0.9");
    CHECK(resolved(page, "t", PrCssProperty_WillChange) == "transform");
    CHECK(resolved(page, "t", PrCssProperty_Contain) == "paint");
    CHECK(resolved(page, "t", PrCssProperty_ScrollBehavior) == "smooth");
    CHECK(resolved(page, "t", PrCssProperty_ContainerType) == "size");
}

TEST_CASE("a transition of display to none keeps the element rendered while its other transitions run") {
    Page page("<style>#t { width: 100px; height: 100px; opacity: 1; transition: opacity 1s linear, display 1s;"
        " transition-behavior: allow-discrete } #t.gone { display: none; opacity: 0 }"
        " #u { transition: opacity 1s linear } #u.gone { display: none; opacity: 0 }</style>"
        "<div id=t></div><div id=u></div>");
    frame(page, 0);
    prDomElementSetAttribute(byId(page, "t"), "class", "gone");
    prDomElementSetAttribute(byId(page, "u"), "class", "gone");
    frame(page, 0);
    // Without a transition of display, the other element stops rendering at once.
    CHECK(page.node("u") == kPrLayoutNodeNone);
    frame(page, 500);
    CHECK(page.node("t") != kPrLayoutNodeNone);
    CHECK(resolved(page, "t", PrCssProperty_Display) == "block");
    CHECK(resolved(page, "t", PrCssProperty_Opacity) == "0.5");
    // Shown again before it ends, the element reverses its transitions from where they are.
    prDomElementSetAttribute(byId(page, "t"), "class", "");
    frame(page, 500);
    frame(page, 750);
    CHECK(resolved(page, "t", PrCssProperty_Opacity) == "0.75");
    prDomElementSetAttribute(byId(page, "t"), "class", "gone");
    frame(page, 1000);
    frame(page, 2100);
    CHECK(page.node("t") == kPrLayoutNodeNone);
    CHECK(!prCssPresentationIsAnimating(page.presentation));
}

TEST_CASE("a CSS animation runs on while a transition of display carries its element to none, and stops after") {
    Page page("<style>@keyframes w { from { width: 0 } to { width: 100px } } #t { height: 10px; animation: w 10s linear;"
        " transition: display 1s allow-discrete } #t.gone { display: none }</style><div id=t></div>");
    frame(page, 0);
    prDomElementSetAttribute(byId(page, "t"), "class", "gone");
    frame(page, 500);
    CHECK(resolved(page, "t", PrCssProperty_Width) == "5px");
    CHECK(page.node("t") != kPrLayoutNodeNone);
    frame(page, 1600);
    CHECK(verified(page.presentation));
    CHECK(page.node("t") == kPrLayoutNodeNone);
    // Shown again, the element starts its animation over, which ended as it stopped rendering.
    prDomElementSetAttribute(byId(page, "t"), "class", "");
    frame(page, 2000);
    frame(page, 3000);
    CHECK(resolved(page, "t", PrCssProperty_Width) == "10px");
}

TEST_CASE("animated display, position, float and overflow compute as declared ones do, by each other") {
    Page page("<style>@keyframes inline { to { display: inline } } @keyframes unfloat { to { float: none } }"
        " @keyframes out { to { position: absolute; float: left } } @keyframes visible { to { overflow-x: visible } }"
        " #a { position: absolute; animation: inline 10s step-start } #b { display: inline; float: left;"
        " animation: unfloat 10s step-start } #c { animation: out 10s step-start }"
        " #o { overflow: hidden; animation: visible 10s step-start }</style>"
        "<div id=a></div><span id=b></span><span id=c></span><div id=o></div>");
    frame(page, 0);
    frame(page, 10);
    CHECK(verified(page.presentation));
    // An absolutely positioned box's display is blockified, a box that stops floating is not, and one that becomes
    // absolutely positioned is, and floats no more.
    CHECK(resolved(page, "a", PrCssProperty_Display) == "block");
    CHECK(resolved(page, "b", PrCssProperty_Float) == "none");
    CHECK(resolved(page, "b", PrCssProperty_Display) == "inline");
    CHECK(resolved(page, "c", PrCssProperty_Position) == "absolute");
    CHECK(resolved(page, "c", PrCssProperty_Float) == "none");
    CHECK(resolved(page, "c", PrCssProperty_Display) == "block");
    // Visible beside hidden computes to auto.
    CHECK(resolved(page, "o", PrCssProperty_OverflowX) == "auto");
    // Once the animations end, each box is as it was declared.
    frame(page, 20000);
    CHECK(resolved(page, "b", PrCssProperty_Float) == "left");
    CHECK(resolved(page, "b", PrCssProperty_Display) == "block");
    CHECK(resolved(page, "c", PrCssProperty_Display) == "inline");
    CHECK(resolved(page, "o", PrCssProperty_OverflowX) == "hidden");
}

TEST_CASE("revert-layer rolls an animated value back to the author origin, and the style attribute's back past both") {
    // The animation origin is a layer of its own for revert-layer, so #a's keyframe rolls back to its style attribute.
    // An important revert-layer of a style attribute rolls back the element-attached declarations and the animation
    // origin together (css-cascade-5/#revert-layer), so #b takes its rule's grid.
    Page page("<style>@keyframes back { to { display: revert-layer } } @keyframes flex { to { display: flex } }"
        " #a { display: block; animation: back 10s step-start } #b { display: grid; animation: flex 10s step-start }"
        "</style><span id=a style='display: inline-block'></span><span id=b style='display: revert-layer !important'>"
        "</span>");
    frame(page, 0);
    frame(page, 10);
    CHECK(verified(page.presentation));
    CHECK(resolved(page, "a", PrCssProperty_Display) == "inline-block");
    CHECK(resolved(page, "b", PrCssProperty_Display) == "grid");
}

TEST_CASE("an absolutely positioned box takes its static position from the display that its animations leave it") {
    // A box that animates to display block is block-level, below the line, and one that animates its float alone keeps
    // its declared inline display, and its place on the line.
    Page page("<style>body { margin: 0 } .b { display: inline-block; width: 30px; height: 20px }"
        " @keyframes block { to { display: block } } @keyframes right { to { float: right } }"
        " span.t { position: absolute; display: inline; width: 10px; height: 10px }"
        " #a { animation: block 10s step-start } #f { animation: right 10s step-start }</style>"
        "<div><span class=b></span><span id=a class=t></span></div><div><span class=b></span><span id=f class=t></span></div>");
    frame(page, 0);
    frame(page, 10);
    CHECK(verified(page.presentation));
    CHECK(page.bounds("a").left == 0);
    CHECK(page.bounds("a").top > 0);
    CHECK(resolved(page, "f", PrCssProperty_Float) == "none");
    CHECK(page.bounds("f").left == 30);
}

TEST_CASE("the animated box values of a pseudo-element, and those that substitute animated custom properties, adjust") {
    Page page("<style>@keyframes inline { to { display: inline } } @keyframes f { from { --f: left } to { --f: none } }"
        " @keyframes float { to { float: var(--f, right) } }"
        " #q::before { content: ''; position: absolute; animation: inline 10s step-start }"
        " #v { display: inline; animation: f 10s linear, float 10s step-start }</style><div id=q></div><span id=v></span>");
    frame(page, 0);
    frame(page, 10);
    CHECK(verified(page.presentation));
    CHECK(resolved(page, "q", PrCssProperty_Display, "::before") == "block");
    CHECK(resolved(page, "v", PrCssProperty_Float) == "left");
    CHECK(resolved(page, "v", PrCssProperty_Display) == "block");
    // The float takes the custom property that the other animation gives it in the same frame, and its display then is
    // not blockified.
    frame(page, 6000);
    CHECK(verified(page.presentation));
    CHECK(resolved(page, "v", PrCssProperty_Float) == "none");
    CHECK(resolved(page, "v", PrCssProperty_Display) == "inline");
}

TEST_CASE("flow-relative properties of keyframes animate the physical ones that the target's writing mode maps them to") {
    Page page("<style>@keyframes start { to { margin-inline-start: 40px } } @keyframes block { to { block-size: 30px } }"
        " @keyframes later { to { block-size: 10px; height: 20px } } @keyframes earlier { to { height: 20px;"
        " block-size: 10px } } #a, #r { animation: start 10s step-start } #r { direction: rtl }"
        " #v, #c { animation: block 10s step-start } #v { writing-mode: vertical-rl }"
        " #o { animation: later 10s step-start } #p { animation: earlier 10s step-start }</style>"
        "<div id=a></div><div id=r></div><div id=v></div><div id=c></div><div id=o></div><div id=p></div>");
    frame(page, 0);
    frame(page, 10);
    CHECK(resolved(page, "a", PrCssProperty_MarginLeft) == "40px");
    CHECK(resolved(page, "r", PrCssProperty_MarginRight) == "40px");
    CHECK(resolved(page, "r", PrCssProperty_MarginLeft) == "0px");
    CHECK(resolved(page, "v", PrCssProperty_Width) == "30px");
    CHECK(resolved(page, "c", PrCssProperty_Height) == "30px");
    // Of a keyframe's declarations that map to one property, the last wins.
    CHECK(resolved(page, "o", PrCssProperty_Height) == "20px");
    CHECK(resolved(page, "p", PrCssProperty_Height) == "10px");
    // A change of the writing mode maps the keyframes again.
    prDomElementSetAttribute(byId(page, "c"), "style", "writing-mode: vertical-rl; height: 5px");
    frame(page, 20);
    CHECK(resolved(page, "c", PrCssProperty_Width) == "30px");
    CHECK(resolved(page, "c", PrCssProperty_Height) == "5px");
}

TEST_CASE("a script keyframe's longhands win over its shorthands, and its physical properties over flow-relative ones") {
    Page page("<div id=a></div>");
    PrDomElement* target = byId(page, "a");
    struct Case {
        PrCssKeyframeProperty first;
        PrCssKeyframeProperty second;
        const char* left;
        const char* right;
    };
    const Case cases[] = {
        {{"margin-inline", "100px"}, {"margin-left", "200px"}, "200px", "100px"},
        {{"margin-inline-start", "100px"}, {"margin", "200px"}, "100px", "200px"},
        {{"margin-inline", "100px"}, {"margin", "200px"}, "200px", "200px"},
        {{"margin-inline", "100px"}, {"margin", "var(--m, 200px)"}, "200px", "200px"},
    };
    for (const Case& c : cases) {
        for (int order = 0; order < 2; ++order) {
            CAPTURE(c.first.name);
            CAPTURE(c.second.name);
            CAPTURE(order);
            const PrCssKeyframeProperty properties[] = {order == 0 ? c.first : c.second, order == 0 ? c.second : c.first};
            PrCssAnimation* animation = holdProperties(page, target, properties);
            frame(page, 0);
            CHECK(resolved(page, "a", PrCssProperty_MarginLeft) == c.left);
            CHECK(resolved(page, "a", PrCssProperty_MarginRight) == c.right);
            prCssAnimationCancel(animation);
            prCssAnimationRelease(animation);
        }
    }
}

TEST_CASE("of two shorthands of a script keyframe that set the same longhands, the one whose IDL name sorts first wins") {
    Page page("<div id=a></div>");
    // WebkitLineClamp sorts before lineClamp.
    for (int order = 0; order < 2; ++order) {
        CAPTURE(order);
        const PrCssKeyframeProperty clamp{"line-clamp", "3"};
        const PrCssKeyframeProperty webkit{"-webkit-line-clamp", "2"};
        const PrCssKeyframeProperty properties[] = {order == 0 ? clamp : webkit, order == 0 ? webkit : clamp};
        PrCssAnimation* animation = holdProperties(page, byId(page, "a"), properties);
        frame(page, 0);
        CHECK(resolved(page, "a", PrCssProperty_MaxLines) == "2");
        prCssAnimationCancel(animation);
        prCssAnimationRelease(animation);
    }
}

TEST_CASE("transition-property names the physical property that a flow-relative one maps to in the after-change style") {
    Page page("<style>div { transition-duration: 10s; transition-delay: -5s; transition-timing-function: linear }"
        "</style><div id=b style='height: 0px; width: 0px; block-size: 0px'></div>"
        "<div id=i style='direction: rtl; margin-inline-start: 0px'></div>"
        "<div id=n style='width: 0px; height: 0px'></div><div id=p style='margin-left: 200px'></div>");
    frame(page, 0);
    prDomElementSetAttribute(byId(page, "b"), "style",
        "height: 0px; width: 0px; block-size: 100px; transition-property: block-size");
    prDomElementSetAttribute(byId(page, "i"), "style",
        "direction: rtl; margin-inline-start: 100px; transition-property: margin-inline-start");
    prDomElementSetAttribute(byId(page, "n"), "style",
        "width: 0px; height: 200px; block-size: 100px; transition-property: block-size, height");
    prDomElementSetAttribute(byId(page, "p"), "style",
        "margin-left: 200px; margin-inline-start: 100px; transition-property: margin-inline-start");
    frame(page, 10);
    CHECK(resolved(page, "b", PrCssProperty_Height) == "50px");
    CHECK(resolved(page, "i", PrCssProperty_MarginRight) == "50px");
    CHECK(resolved(page, "n", PrCssProperty_Height) == "50px");
    CHECK(resolved(page, "p", PrCssProperty_MarginLeft) == "150px");
    // A change of the writing mode or the direction transitions what the names map to then, and cancels the transitions
    // of what they no longer name.
    prDomElementSetAttribute(byId(page, "b"), "style",
        "height: 0px; width: 0px; block-size: 100px; transition-property: block-size; writing-mode: vertical-rl");
    prDomElementSetAttribute(byId(page, "n"), "style",
        "width: 0px; height: 200px; block-size: 100px; transition-property: block-size, height; "
            "writing-mode: vertical-rl");
    prDomElementSetAttribute(byId(page, "p"), "style",
        "margin-left: 200px; margin-inline-start: 100px; transition-property: margin-inline-start; direction: rtl");
    frame(page, 10);
    CHECK(resolved(page, "b", PrCssProperty_Width) == "50px");
    CHECK(resolved(page, "b", PrCssProperty_Height) == "0px");
    // The height that block-size gave is 200px now, to which a new transition runs from 50px.
    CHECK(resolved(page, "n", PrCssProperty_Width) == "50px");
    CHECK(resolved(page, "n", PrCssProperty_Height) == "125px");
    CHECK(resolved(page, "p", PrCssProperty_MarginLeft) == "200px");
    CHECK(resolved(page, "p", PrCssProperty_MarginRight) == "50px");
}

TEST_CASE("a property that a change of the writing mode leaves unanimated transitions from its animated value") {
    Page page("<style>@keyframes a { to { margin-inline-start: 40px } } #d { transition: margin-left 10s linear;"
        " animation: a 100s step-start }</style><div id=d></div>");
    frame(page, 0);
    frame(page, 10);
    CHECK(resolved(page, "d", PrCssProperty_MarginLeft) == "40px");
    prDomElementSetAttribute(byId(page, "d"), "style", "direction: rtl");
    frame(page, 20);
    frame(page, 5020);
    CHECK(resolved(page, "d", PrCssProperty_MarginLeft) == "20px");
    CHECK(resolved(page, "d", PrCssProperty_MarginRight) == "40px");
}

TEST_CASE("an animated appearance decides the user agent's rules that apply, as a declared one does") {
    Page page("<style>@keyframes base { to { appearance: base } } #a { animation: base 10s step-start }"
        " #d { appearance: base }</style><button id=a></button><button id=d></button>");
    frame(page, 0);
    frame(page, 10);
    CHECK(verified(page.presentation));
    CHECK(resolved(page, "a", PrCssProperty_Appearance) == "base");
    CHECK(resolved(page, "a", PrCssProperty_BorderTopStyle) == resolved(page, "d", PrCssProperty_BorderTopStyle));
    CHECK(resolved(page, "a", PrCssProperty_BackgroundColor) == resolved(page, "d", PrCssProperty_BackgroundColor));
    frame(page, 20000);
    CHECK(resolved(page, "a", PrCssProperty_Appearance) == "auto");
}

TEST_CASE("the lengths relative to an animated font and line height, declared or animated, follow them") {
    Page page("<style>@keyframes size { to { font-size: 40px } } @keyframes height { to { line-height: 30px } }"
        " @keyframes pad { to { padding-left: 2em } } @keyframes depth { to { math-depth: 2 } }"
        " #e { font-size: 10px; width: 2em; animation: size 10s step-start, pad 10s step-start }"
        " #l { line-height: 10px; height: 2lh; animation: height 10s step-start }"
        " #m { font-size: math; animation: depth 10s step-start } #n { font-size: math; math-depth: 2 }</style>"
        "<div id=e></div><div id=l></div><div><div id=m></div><div id=n></div></div>");
    frame(page, 0);
    frame(page, 10);
    CHECK(verified(page.presentation));
    CHECK(resolved(page, "e", PrCssProperty_Width) == "80px");
    CHECK(resolved(page, "e", PrCssProperty_PaddingLeft) == "80px");
    CHECK(resolved(page, "l", PrCssProperty_Height) == "60px");
    CHECK(resolved(page, "m", PrCssProperty_FontSize) == resolved(page, "n", PrCssProperty_FontSize));
    // Once the animations end, the lengths are relative to the declared font and line height again.
    frame(page, 20000);
    CHECK(verified(page.presentation));
    CHECK(resolved(page, "e", PrCssProperty_Width) == "20px");
    CHECK(resolved(page, "l", PrCssProperty_Height) == "20px");
    CHECK(resolved(page, "m", PrCssProperty_FontSize) != resolved(page, "n", PrCssProperty_FontSize));
}

TEST_CASE("an animated font size computes once, and the keyframes relative to it compute for it in turn") {
    Page page("<style>@keyframes g { to { font-size: 30px } } @keyframes add { to { font-size: 10px } }"
        " @keyframes f { to { font-size: 40px; line-height: 2em; padding-top: 1lh } }"
        " @keyframes big { to { font-size: 40px } } @keyframes lh { to { line-height: 150% } }"
        " @keyframes rem { to { height: 10rem } } html { font-size: 10px; width: 10rem; animation: big 10s step-start,"
        " rem 10s step-start } #e { font-size: 10px; width: 2em; animation: g 10s linear }"
        " #c { font-size: 10px; animation: add 10s linear, add 10s linear; animation-composition: add }"
        " #f { font-size: 10px; line-height: 20px; animation: f 10s linear }"
        " #p { font-size: 10px; line-height: 150%; animation: big 10s step-start }"
        " #k { font-size: 10px; animation: big 10s step-start, lh 10s step-start }"
        "</style><html id=r><div id=e></div><div id=c></div><div id=f></div><div id=p></div><div id=k></div>");
    frame(page, 0);
    frame(page, 5000);
    CHECK(verified(page.presentation));
    CHECK(resolved(page, "e", PrCssProperty_FontSize) == "20px");
    CHECK(resolved(page, "e", PrCssProperty_Width) == "40px");
    CHECK(resolved(page, "c", PrCssProperty_FontSize) == "20px");
    // The line height computes for the font size, and the padding for the line height.
    CHECK(resolved(page, "f", PrCssProperty_FontSize) == "25px");
    CHECK(resolved(page, "f", PrCssProperty_LineHeight) == "35px");
    CHECK(resolved(page, "f", PrCssProperty_PaddingTop) == "17.5px");
    CHECK(resolved(page, "p", PrCssProperty_LineHeight) == "60px");
    CHECK(resolved(page, "k", PrCssProperty_LineHeight) == "60px");
    // The root's lengths relative to the root's font are relative to its own.
    CHECK(resolved(page, "r", PrCssProperty_Width) == "400px");
    CHECK(resolved(page, "r", PrCssProperty_Height) == "400px");
}

TEST_CASE("an animated position and display of an element rendered in the top layer compute as the top layer says") {
    Page page("<style>@keyframes k { to { position: static; display: contents } } #t { display: block; width: 10px;"
        " height: 10px; animation: k 10s step-start }</style><div id=t></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    frame(page, 0);
    CHECK(prDomElementAddToTopLayer(byId(page, "t")) == PrStatus_Ok);
    frame(page, 10);
    CHECK(verified(page.presentation));
    CHECK(resolved(page, "t", PrCssProperty_Position) == "absolute");
    CHECK(resolved(page, "t", PrCssProperty_Display) == "block");
    CHECK(page.node("t") != kPrLayoutNodeNone);
    CHECK(prLayoutNodeParent(tree, page.node("t")) == kPrLayoutNodeNone);
}

TEST_CASE("an element renders in the top layer as its overlay after its transitions says, from the frame it changes") {
    Page page("<style>body { margin: 0 } #t { display: block; width: 100px; height: 100px; transition: overlay 60s"
        " step-end; transition-behavior: allow-discrete }</style><div id=x></div><div id=t></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    frame(page, 0);
    // A transition in holds the overlay at none, so the element renders where it is, styled as it is.
    CHECK(prDomElementAddToTopLayer(byId(page, "t")) == PrStatus_Ok);
    frame(page, 10);
    CHECK(resolved(page, "t", PrCssProperty_Overlay) == "none");
    CHECK(resolved(page, "t", PrCssProperty_Position) == "static");
    CHECK(prLayoutNodeParent(tree, page.node("t")) != kPrLayoutNodeNone);
    CHECK(backdropBox(page, "t") == kPrLayoutNodeNone);
    // The frame in which the overlay flips renders the element and its ::backdrop in the top layer together.
    frame(page, 70000);
    CHECK(verified(page.presentation));
    CHECK(resolved(page, "t", PrCssProperty_Overlay) == "auto");
    CHECK(resolved(page, "t", PrCssProperty_Position) == "absolute");
    CHECK(prLayoutNodeParent(tree, page.node("t")) == kPrLayoutNodeNone);
    CHECK(backdropBox(page, "t") != kPrLayoutNodeNone);
    // A transition out holds the overlay at auto: the element pending removal stays rendered there, and processing the
    // removals keeps it until the transition ends.
    CHECK(prDomElementRequestTopLayerRemoval(byId(page, "t")) == PrStatus_Ok);
    frame(page, 70010);
    CHECK(!prDomElementInTopLayer(byId(page, "t")));
    CHECK(resolved(page, "t", PrCssProperty_Overlay) == "auto");
    CHECK(prLayoutNodeParent(tree, page.node("t")) == kPrLayoutNodeNone);
    cssPresentationProcessTopLayerRemovals(page.presentation);
    CHECK(topLayerHolds(page, "t"));
    CHECK(backdropBox(page, "t") != kPrLayoutNodeNone);
    frame(page, 140000);
    CHECK(verified(page.presentation));
    CHECK(resolved(page, "t", PrCssProperty_Overlay) == "none");
    CHECK(resolved(page, "t", PrCssProperty_Position) == "static");
    CHECK(prLayoutNodeParent(tree, page.node("t")) != kPrLayoutNodeNone);
    CHECK(backdropBox(page, "t") == kPrLayoutNodeNone);
    cssPresentationProcessTopLayerRemovals(page.presentation);
    CHECK(!topLayerHolds(page, "t"));
    frame(page, 140010);
}

TEST_CASE("an element pending removal from the top layer without a transition renders where it is at once") {
    Page page("<style>body { margin: 0 } #t { width: 100px; height: 100px }</style><div id=t></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    CHECK(prDomElementAddToTopLayer(byId(page, "t")) == PrStatus_Ok);
    frame(page, 0);
    CHECK(prLayoutNodeParent(tree, page.node("t")) == kPrLayoutNodeNone);
    CHECK(prDomElementRequestTopLayerRemoval(byId(page, "t")) == PrStatus_Ok);
    frame(page, 10);
    CHECK(topLayerHolds(page, "t"));
    CHECK(resolved(page, "t", PrCssProperty_Position) == "static");
    CHECK(prLayoutNodeParent(tree, page.node("t")) != kPrLayoutNodeNone);
    CHECK(backdropBox(page, "t") == kPrLayoutNodeNone);
    cssPresentationProcessTopLayerRemovals(page.presentation);
    CHECK(!topLayerHolds(page, "t"));
    frame(page, 20);
}

TEST_CASE("an element in the top layer renders only where its parent's box would hold it") {
    Page page("<style>body { margin: 0 } #t { width: 50px; height: 50px }</style>"
        "<div id=p><div id=q><div id=t></div></div></div>");
    PrLayoutTree* tree = prCssPresentationTree(page.presentation);
    CHECK(prDomElementAddToTopLayer(byId(page, "t")) == PrStatus_Ok);
    frame(page, 0);
    CHECK(page.node("t") != kPrLayoutNodeNone);
    PrLayoutNode backdrop = backdropBox(page, "t");
    CHECK(backdrop != kPrLayoutNodeNone);
    // An ancestor of display none renders neither the element nor its ::backdrop (css-position-4/#top-styling), though
    // their boxes are not among the ancestor's.
    prDomElementSetAttribute(byId(page, "p"), "style", "display: none");
    frame(page, 10);
    CHECK(page.node("t") == kPrLayoutNodeNone);
    CHECK(backdropBox(page, "t") == kPrLayoutNodeNone);
    CHECK(!prLayoutNodeIsValid(tree, backdrop));
    CHECK(resolved(page, "t", PrCssProperty_Position) == "absolute");
    prDomElementSetAttribute(byId(page, "p"), "style", "");
    frame(page, 20);
    CHECK(page.node("t") != kPrLayoutNodeNone);
    CHECK(prLayoutNodeParent(tree, page.node("t")) == kPrLayoutNodeNone);
    CHECK(backdropBox(page, "t") != kPrLayoutNodeNone);
    // An ancestor of display contents has no box, and its parent's box would hold the element.
    prDomElementSetAttribute(byId(page, "q"), "style", "display: contents");
    frame(page, 25);
    CHECK(verified(page.presentation));
    CHECK(page.node("q") == kPrLayoutNodeNone);
    CHECK(prLayoutNodeParent(tree, page.node("t")) == kPrLayoutNodeNone);
    CHECK(backdropBox(page, "t") != kPrLayoutNodeNone);
    // A table column renders nothing of its content, which the top layer does not take out of it.
    prDomElementSetAttribute(byId(page, "q"), "style", "display: table-column");
    frame(page, 30);
    CHECK(prLayoutNodeParent(tree, page.node("t")) == page.node("q"));
    CHECK(backdropBox(page, "t") == kPrLayoutNodeNone);
    CHECK(resolved(page, "t", PrCssProperty_Position) == "static");
}

TEST_CASE("a ::backdrop's content generates its box and none of its own") {
    Page page("<style>#t::backdrop { content: 'text' }</style><div id=t></div>");
    CHECK(prDomElementAddToTopLayer(byId(page, "t")) == PrStatus_Ok);
    frame(page, 0);
    PrLayoutNode backdrop = backdropBox(page, "t");
    REQUIRE(backdrop != kPrLayoutNodeNone);
    CHECK(prLayoutNodeFirstChild(prCssPresentationTree(page.presentation), backdrop) == kPrLayoutNodeNone);
}

TEST_CASE("a ::backdrop whose style queries its element's size is styled at the size that the layout gives it") {
    Page page("<style>html { overflow: hidden } #t { container-type: size; width: 100px; height: 100px }"
        " #t::backdrop { background: red } @container (width > 1px) { #t::backdrop { display: none } }</style>"
        "<div id=t></div>");
    CHECK(prDomElementAddToTopLayer(byId(page, "t")) == PrStatus_Ok);
    frame(page, 0);
    CHECK(backdropBox(page, "t") == kPrLayoutNodeNone);
    // The size changes as the layout gives it, which styles the ::backdrop again and lays it out once more.
    prDomElementSetAttribute(byId(page, "t"), "style", "width: 0; height: 0");
    frame(page, 10);
    CHECK(backdropBox(page, "t") != kPrLayoutNodeNone);
    prDomElementSetAttribute(byId(page, "t"), "style", "");
    frame(page, 20);
    CHECK(backdropBox(page, "t") == kPrLayoutNodeNone);
}

TEST_CASE("an element of the top layer in a size query container's content is styled after the layout reaches it") {
    Page page("<style>#c { container-type: size; width: 100px; height: 100px } #t { width: 10px; height: 10px }"
        " @container (width > 50px) { #t { display: none } }</style><div id=c><div id=t></div></div>");
    CHECK(prDomElementAddToTopLayer(byId(page, "t")) == PrStatus_Ok);
    frame(page, 0);
    CHECK(page.node("t") == kPrLayoutNodeNone);
    CHECK(backdropBox(page, "t") == kPrLayoutNodeNone);
    prDomElementSetAttribute(byId(page, "c"), "style", "width: 20px");
    frame(page, 10);
    CHECK(page.node("t") != kPrLayoutNodeNone);
    CHECK(backdropBox(page, "t") != kPrLayoutNodeNone);
    prDomElementSetAttribute(byId(page, "c"), "style", "");
    frame(page, 20);
    CHECK(page.node("t") == kPrLayoutNodeNone);
    CHECK(backdropBox(page, "t") == kPrLayoutNodeNone);
}

TEST_CASE("an animation of a ::backdrop shows in its box") {
    Page page("<style>#t::backdrop { opacity: 1 }</style><div id=t></div>");
    PrDomElement* t = byId(page, "t");
    CHECK(prDomElementAddToTopLayer(t) == PrStatus_Ok);
    frame(page, 0);
    PrCssAnimation* animation = animate(page, t, "opacity", "0", "1", 1000, PrCssFillMode_None, "::backdrop");
    prCssAnimationPlay(animation);
    frame(page, 0);
    frame(page, 500);
    CHECK(resolved(page, "t", PrCssProperty_Opacity, "::backdrop") == "0.5");
    prCssAnimationRelease(animation);
}

TEST_CASE("a modal dialog makes the rest of its document inert, to hit tests and to interaction") {
    Page page("<style>body { margin: 0 } #b { width: 100px; height: 100px } dialog { margin: 0; padding: 0;"
        " border: 0; inset: auto; top: 200px; left: 200px; width: 50px; height: 50px }"
        " .bare::backdrop { display: none }</style><div id=b></div><dialog id=d><span id=s>x</span></dialog>");
    PrDomElement* b = byId(page, "b");
    PrDomElement* d = byId(page, "d");
    PrHtmlDialogElement* dialog = prHtmlDialogElementQuery(prDomElementAsEventTarget(d));
    REQUIRE(dialog != nullptr);
    frame(page, 0);
    CHECK(prCssDocumentElementFromPoint(page.document, 10, 10) == b);
    REQUIRE(prHtmlDialogElementShowModal(dialog) == PrStatus_Ok);
    frame(page, 10);
    // The dialog's ::backdrop covers the viewport, and a hit on it is a hit on the dialog.
    CHECK(prCssDocumentElementFromPoint(page.document, 10, 10) == d);
    CHECK(prCssDocumentElementFromPoint(page.document, 202, 205) == byId(page, "s"));
    CHECK(!cssPresentationIsInteractive(page.presentation, b));
    CHECK(cssPresentationIsInteractive(page.presentation, d));
    // Without one, the boxes outside the dialog hit as if their pointer-events were none, and the point finds only the
    // root element, which cssom-view-1/#dom-document-elementsfrompoint gives last whatever is hit.
    prDomElementSetAttribute(d, "class", "bare");
    frame(page, 20);
    PrDomElement* found[4]{};
    uint32_t count = prCssDocumentElementsFromPoint(page.document, 10, 10, found, 4);
    CHECK(count == 1);
    CHECK(found[0] == prDomDocumentElement(page.document));
    prHtmlDialogElementClose(dialog, PrStringView{});
    frame(page, 30);
    cssPresentationProcessTopLayerRemovals(page.presentation);
    frame(page, 40);
    CHECK(prCssDocumentElementFromPoint(page.document, 10, 10) == b);
    CHECK(cssPresentationIsInteractive(page.presentation, b));
}

TEST_CASE("closing the topmost modal dialog makes the one beneath it block the rest of the document") {
    Page page("<style>body { margin: 0 } dialog { margin: 0; padding: 0; border: 0; inset: 0; width: 100px;"
        " height: 100px } #e { left: 200px } dialog::backdrop { display: none }</style><div id=b></div>"
        "<dialog id=d></dialog><dialog id=e></dialog>");
    PrHtmlDialogElement* d = prHtmlDialogElementQuery(prDomElementAsEventTarget(byId(page, "d")));
    PrHtmlDialogElement* e = prHtmlDialogElementQuery(prDomElementAsEventTarget(byId(page, "e")));
    REQUIRE(prHtmlDialogElementShowModal(d) == PrStatus_Ok);
    REQUIRE(prHtmlDialogElementShowModal(e) == PrStatus_Ok);
    frame(page, 0);
    // The topmost modal dialog blocks the one beneath it.
    CHECK(prCssDocumentElementFromPoint(page.document, 250, 50) == byId(page, "e"));
    CHECK(prCssDocumentElementFromPoint(page.document, 50, 50) != byId(page, "d"));
    CHECK(!cssPresentationIsInteractive(page.presentation, byId(page, "d")));
    prHtmlDialogElementClose(e, PrStringView{});
    frame(page, 10);
    CHECK(prCssDocumentElementFromPoint(page.document, 50, 50) == byId(page, "d"));
    CHECK(cssPresentationIsInteractive(page.presentation, byId(page, "d")));
    CHECK(!cssPresentationIsInteractive(page.presentation, byId(page, "b")));
}

TEST_CASE("a modal dialog is in the top layer while it is open, and a dialog that closes leaves it once not rendered") {
    Page page("<dialog id=d>d</dialog><dialog id=e>e</dialog>");
    PrHtmlDialogElement* d = prHtmlDialogElementQuery(prDomElementAsEventTarget(byId(page, "d")));
    PrHtmlDialogElement* e = prHtmlDialogElementQuery(prDomElementAsEventTarget(byId(page, "e")));
    REQUIRE(prHtmlDialogElementShowModal(d) == PrStatus_Ok);
    REQUIRE(prHtmlDialogElementShowModal(e) == PrStatus_Ok);
    CHECK(prDomElementInTopLayer(byId(page, "d")));
    bool modal = false;
    CHECK(prCssElementMatches(byId(page, "d"), ":modal", &modal) == PrStatus_Ok);
    CHECK(modal);
    frame(page, 0);
    // The dialog that closes is pending removal, and is no longer modal.
    prHtmlDialogElementClose(d, PrStringView{});
    CHECK(!prDomElementInTopLayer(byId(page, "d")));
    CHECK(topLayerHolds(page, "d"));
    CHECK(prCssElementMatches(byId(page, "d"), ":modal", &modal) == PrStatus_Ok);
    CHECK(!modal);
    // Shown again before the removals are processed, it moves to the top.
    REQUIRE(prHtmlDialogElementShowModal(d) == PrStatus_Ok);
    uint32_t count = 0;
    PrDomElement* const* layer = prDomDocumentTopLayer(page.document, &count);
    REQUIRE(count == 2);
    CHECK(layer[0] == byId(page, "e"));
    CHECK(layer[1] == byId(page, "d"));
    prHtmlDialogElementClose(d, PrStringView{});
    frame(page, 10);
    cssPresentationProcessTopLayerRemovals(page.presentation);
    CHECK(!topLayerHolds(page, "d"));
    CHECK(topLayerHolds(page, "e"));
    frame(page, 20);
}

TEST_CASE("a calc-size() size is what its calculation makes of what its basis gives") {
    // The content is 30px wide and 20px tall. `size` is measured in the box that box-sizing names, and the result is
    // measured there too.
    Page page("<style>body { margin: 0; width: 400px } .c > div { width: 30px; height: 20px } .p { padding: 5px }</style>"
        "<div id=h class=c style='height: calc-size(auto, size * 2)'><div></div></div>"
        "<div id=b class='c p' style='box-sizing: border-box; height: calc-size(auto, size * 2)'><div></div></div>"
        "<div id=w class=c style='width: calc-size(stretch, size / 2 - 10%)'><div></div></div>"
        "<div id=m class=c style='width: calc-size(min-content, size + 7px)'><div></div></div>"
        "<div id=a class=c style='width: calc-size(any, 25%)'><div></div></div>"
        "<div id=n class=c style='width: calc-size(calc-size(50%, size / 2), size + 1px)'><div></div></div>"
        "<div id=l class=c style='width: 300px; max-width: calc-size(max-content, size * 3)'><div></div></div>"
        "<div id=fit style='width: fit-content'><div id=f class=c style='width: calc-size(auto, size * 2)'><div></div></div>"
        "</div>");
    auto width = [&](const char* id) { PrRect r = page.bounds(id); return r.right - r.left; };
    auto height = [&](const char* id) { PrRect r = page.bounds(id); return r.bottom - r.top; };
    CHECK(height("h") == 40.0f);
    // The border box is 30px tall, so it is 60px.
    CHECK(height("b") == 60.0f);
    CHECK(width("w") == 160.0f);
    CHECK(width("m") == 37.0f);
    CHECK(width("a") == 100.0f);
    // A nested basis gives its own basis, 100%, and its calculation is the size: 400 / 2 / 2 + 1.
    CHECK(width("n") == 101.0f);
    CHECK(width("l") == 90.0f);
    // A container's fit-content size takes the calculation of its child's contribution, twice 30px. The child's auto
    // width then fills that, and doubles it.
    CHECK(width("fit") == 60.0f);
    CHECK(width("f") == 120.0f);
}

TEST_CASE("a calc-size() limit and automatic minimum make their size of what their keyword gives") {
    Page page("<style>body { margin: 0 } .c > div { width: 150px }</style>"
        "<div id=r class=c style='aspect-ratio: 1/2; height: 100px; min-width: calc-size(auto, size - 50px)'>"
        "<div></div></div><div style='display: flex; width: 0; height: 100px'>"
        "<div id=x class=c style='min-width: calc-size(auto, size + 20px)'><div></div></div></div>");
    auto width = [&](const char* id) { PrRect r = page.bounds(id); return r.right - r.left; };
    // The ratio gives 50px, and the automatic minimum is the min-content size, 150px, less 50px.
    CHECK(width("r") == 100.0f);
    // A flex item's automatic minimum is its content size suggestion, 150px, plus 20px.
    CHECK(width("x") == 170.0f);
}

TEST_CASE("a flex basis of stretch fills the container, and one based on auto takes the preferred size's") {
    Page page("<style>body { margin: 0 } .f { display: flex; width: 500px } .f > div > div { width: 30px }</style>"
        "<div class=f><div id=s style='flex: 0 1 stretch; margin-right: 20px'><div></div></div></div>"
        "<div class=f><div id=a style='flex: none; flex-basis: calc-size(auto, size + 14px); "
        "width: calc-size(fit-content, size * 2)'><div></div></div></div>");
    auto width = [&](const char* id) { PrRect r = page.bounds(id); return r.right - r.left; };
    CHECK(width("s") == 480.0f);
    // The width gives twice the 30px content, and the basis adds 14px to that.
    CHECK(width("a") == 74.0f);
}

TEST_CASE("a column flex container's calc-size() height is the size its items flex in, not the one that breaks lines") {
    // The available main space is indefinite, so both items share one line. The container's height is then 100px, and
    // the items shrink into it.
    Page page("<style>body { margin: 0 } #f { display: flex; flex-direction: column; flex-wrap: wrap; width: 100px; "
        "height: calc-size(auto, min(size, 100px)) } #f > div { width: 100px; height: 60px }</style>"
        "<div id=f><div id=a></div><div id=b></div></div>");
    PrRect f = page.bounds("f");
    PrRect a = page.bounds("a");
    PrRect b = page.bounds("b");
    CHECK(f.bottom - f.top == 100.0f);
    CHECK(a.bottom - a.top == 50.0f);
    CHECK(b.left == 0.0f);
    CHECK(b.top == 50.0f);
}

TEST_CASE("a grid item's calc-size() size makes its size of the stretched or content size its basis gives") {
    Page page("<style>body { margin: 0; width: 400px } .k { width: 30px; height: 20px }</style>"
        "<div style='display: grid; height: 120px'><div id=a style='width: calc-size(auto, size / 2); "
        "height: calc-size(auto, size * 2)'><div class=k></div></div></div>"
        "<div style='display: grid'><div id=c style='width: calc-size(max-content, size * 2)'><div class=k></div>"
        "</div></div>"
        "<div style='display: grid; grid-template-columns: min-content'><div id=t style='width: calc-size(auto, "
        "size + 10px)'><div class=k></div></div></div>");
    auto size = [&](const char* id) {
        PrRect r = page.bounds(id);
        return PrVec2{r.right - r.left, r.bottom - r.top};
    };
    CHECK(size("a") == PrVec2{200, 240});
    CHECK(size("c") == PrVec2{60, 20});
    // The track is the item's min-content contribution, 40px, and the item stretches to it before adding 10px.
    CHECK(size("t") == PrVec2{50, 20});
}

TEST_CASE("a calc-size() minimum based on auto makes its size of zero, or of the automatic minimum where there is one") {
    // A block's automatic minimum is zero. An item of a flex row's is its content size, 30px.
    Page page("<style>body { margin: 0; width: 400px } .k { width: 30px; height: 20px }</style>"
        "<div id=b style='width: 0; min-width: calc-size(auto, size + 6px)'><div class=k></div></div>"
        "<div style='display: flex; width: 0'><div id=f style='flex: 0 0 0; min-width: calc-size(auto, max(10px, 50px - "
        "size))'><div class=k></div></div></div>"
        "<div style='display: flex; width: 0'><div id=o style='flex: 0 0 0; overflow: hidden; "
        "min-width: calc-size(auto, size + 30px)'><div class=k></div></div></div>"
        "<div id=cw style='width: min-content'><div id=c style='width: 0; min-width: calc-size(auto, size + 12px)'></div></div>");
    auto width = [&](const char* id) { PrRect r = page.bounds(id); return r.right - r.left; };
    CHECK(width("b") == 6.0f);
    // max(10px, 50px - 30px): the calculation is of the content size, not of zero.
    CHECK(width("f") == 20.0f);
    // A scroll container's automatic minimum is zero.
    CHECK(width("o") == 30.0f);
    // The minimum floors the box's contribution to its container's min-content size.
    CHECK(width("cw") == 12.0f);
}

TEST_CASE("a flex item's calc-size() cross size makes its size of the line it stretches to, and of its ratio's") {
    Page page("<style>body { margin: 0; width: 400px } .f { display: flex; height: 200px }</style>"
        "<div class=f><div id=s style='width: 10px; height: calc-size(auto, size / 2)'></div></div>"
        "<div class=f style='align-items: start'><div id=r style='width: 60px; aspect-ratio: 2; "
        "height: calc-size(auto, size + 4px)'></div></div>");
    auto height = [&](const char* id) { PrRect r = page.bounds(id); return r.bottom - r.top; };
    CHECK(height("s") == 100.0f);
    // The ratio gives 30px from the width.
    CHECK(height("r") == 34.0f);
}

TEST_CASE("a calc-size() calculation rounds size by its strategy, and a ratio's minimum floors what it makes") {
    Page page("<style>body { margin: 0; width: 400px } .k { width: 100px; height: 30px }</style>"
        "<div id=u style='height: calc-size(auto, round(up, size, 20px))'><div class=k></div></div>"
        "<div id=r style='aspect-ratio: 1; height: 50px; width: calc-size(auto, size / 2)'><div class=k></div></div>");
    PrRect u = page.bounds("u");
    PrRect r = page.bounds("r");
    CHECK(u.bottom - u.top == 40.0f);
    // The ratio gives 50px, which the calculation makes 25px, which the min-content size floors at 100px.
    CHECK(r.right - r.left == 100.0f);
}

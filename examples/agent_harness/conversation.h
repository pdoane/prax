// The conversation that the window shows: one HTML page, which the harness builds and updates from C through the DOM.
// The page runs no script. Each visual that the model made is a sandboxed iframe with an opaque origin, whose scripts
// an engine runs, and which reaches the page only through postMessage. Each response's Markdown is in its own shadow
// root, so that its HTML cannot style the page.
//
// The page fills a replaced node of the window's tree as its viewport, and scrolls itself. It is styled with the kit's
// theme (prKitThemeCss).

#pragma once

#include "pr/app.h"
#include "pr/array.h"
#include "pr/clock.h"
#include "pr/css.h"
#include "pr/dom.h"
#include "pr/draw_renderer.h"
#include "pr/fetch.h"
#include "pr/html_js.h"
#include "pr/html_page.h"
#include "pr/html_view.h"
#include "pr/http.h"
#include "pr/json.h"
#include "pr/kit.h"
#include "pr/kit_theme.h"
#include "pr/layout_tree.h"
#include "pr/map.h"
#include "pr/net.h"
#include "pr/set.h"
#include "pr/span.h"
#include "pr/storage.h"
#include "pr/string.h"
#include "pr/string_view.h"
#include "pr/text.h"
#include "pr/text_font.h"
#include "pr/time_zone.h"
#include "pr/time_zones.h"
#include "pr/tls.h"
#include "pr/ui.h"

#include "examples/agent_harness/transcript.h"

#include <stdint.h>

PR_ASSUME_NONNULL_BEGIN

namespace harness {

using namespace pr;

// What the conversation shows. The harness owns each member, and keeps it alive while the conversation shows it.
struct ConversationModel {
    const Transcript* transcript = nullptr;
    bool events = false;                        // the harness's records show
    Span<const String> unsent;                  // replies that the user sent, which go no further; valid during show
};

// Called on any thread when the page has a task to run, which the host runs at its next frame (runTasks).
typedef void (*ConversationWakeFn)(void* PR_NULLABLE context);

// Called with a reply from the page: an answer that a turn's wrap-up offers, or a visual's sendPrompt.
typedef void (*ConversationReplyFn)(void* PR_NULLABLE context, PrStringView text);

// The page of the conversation, its visuals' script engine, and the network that the visuals fetch from.
struct Conversation {
    Conversation();
    ~Conversation();
    Conversation(const Conversation&) = delete;
    Conversation& operator=(const Conversation&) = delete;

    // Makes the agent that runs the page and the network that its visuals fetch from, both on `clock`, which outlives
    // the next stop. The conversation's other calls are made between start and stop.
    void start(PrClock* clock);

    // Frees the page, the agent and the network, which the next start makes again.
    void stop();

    // Makes the page, with `font` and `shaper` for its text and `renderer` for its visuals' canvases, which read their
    // pixels back drawn by `rasterizer` in memory (PrHtmlHost::rasterizer). If `compositor` is not null, it is the
    // window's compositor, and the page commits to it in the slot that place makes. If it is null, the page presents
    // through a compositor of its own, whose frames paint draws. Each must outlive the page, which lasts until
    // closePage, the next openPage, or the conversation's destruction.
    void openPage(PrTextFont* font, PrTextShaper* shaper, PrDrawRenderer* PR_NULLABLE renderer,
        PrDrawRenderer* PR_NULLABLE rasterizer, PrLayoutCompositor* PR_NULLABLE compositor);

    // Frees the page, and with it what the page holds of the font, the shaper, the renderer and the compositor, such as
    // the textures of its visuals' canvases on the renderer's device. The conversation shows nothing until the next
    // openPage.
    void closePage();

    // Sets the window whose clipboard the page copies to, or none.
    void setWindow(PrAppWindow* PR_NULLABLE window);

    // Sets what wakes the host for the page's tasks, and what receives the conversation's replies.
    void setHost(ConversationWakeFn wake, ConversationReplyFn reply, void* PR_NULLABLE context);

    // Sets the theme that styles the page. The page restyles in place, and the visuals reload.
    void setTheme(const PrKitTheme& theme);

    // Sets the display and the preferences that the page shows for.
    void setDisplay(const PrAppDisplay& display, const PrAppUserPreferences& preferences);

    // Sets the local time zone of the visuals' dates, as the system's zone changes: UTC until the host sets one.
    void setTimeZone(PrTimeZone zone);

    // Updates the page to `model`, rebuilding only the parts that changed. A page scrolled to its end stays there as
    // the conversation grows.
    void show(const ConversationModel& model);

    // Empties the page and scrolls it to the top, for another transcript.
    void clear();

    // Creates the replaced node `key` under `parent` that the page shows in, filling `parent`, and sends the page the
    // input that lib/ui routes to the node: the pointer over it or held by a press in it, the wheel over it, and the
    // keys while it has the focus.
    PrLayoutNode place(PrKit* kit, PrLayoutNode parent, PrUiKey key);

    // Runs the page's tasks that are due, and the microtasks that they queue.
    void runTasks();

    // Returns the milliseconds until a task of the page is due, zero if one is, or -1 if there is none.
    double nextTask();

    // Lays the page out at `width` px wide and returns how tall its content is, for a host that measures it.
    float measure(float width);

    // Returns the play of the page, made by `player`, as a viewport of `extent` px shows it, for a host that renders it
    // offscreen. What it names stays alive as long as the player's plays do (prLayoutScenePlay).
    PrDrawPlay paint(PrVec2 extent, PrLayoutPlayer* player);

    // Scrolls the page to `top` px, or to its end if `top` is negative.
    void scrollTo(double top);

    // The number of DOM subtrees that the page keeps for the parts of the conversation.
    uint32_t itemCount() const { return items.count(); }

private:
    // A part of the conversation: the subtree that shows it, which the conversation holds a reference to, the hash of
    // the inputs that it was built from, and the last show that kept it.
    struct Item {
        PrDomElement* element;
        uint64_t signature;
        uint64_t generation;
    };

    // Where the next child of a parent goes, as show() places the parent's children in order.
    struct Cursor {
        PrDomNode* parent;
        PrDomNode* PR_NULLABLE next;
    };

    void makePage();
    void destroyPage();
    PrDomDocument* document();
    PrDomElement* make(PrStringView tag, PrStringView className = {}, PrStringView text = {});
    PrDomElement* add(PrDomNode* parent, PrStringView tag, PrStringView className = {}, PrStringView text = {});
    PrDomElement* add(PrDomElement* parent, PrStringView tag, PrStringView className = {}, PrStringView text = {});
    template <typename Build>
    PrDomElement* put(Cursor& cursor, uint64_t key, uint64_t signature, Build build);
    void forget(uint64_t key);
    PrDomElement* disclosure(uint64_t key, PrStringView className, PrDomElement* PR_NULLABLE* PR_NONNULL summary);
    void fill(uint64_t key, PrDomElement* details);
    void preformatted(PrDomElement* parent, PrStringView text, PrStringView className);
    void markdown(PrDomElement* host, PrStringView text);
    PrDomElement* widget(PrDomElement* parent, PrStringView code);
    static void frameHost(void* PR_NULLABLE context, PrHtmlPage* parent, PrHtmlHost* child);
    static void nestedFrameHost(void* PR_NULLABLE context, PrHtmlPage* parent, PrHtmlHost* child);
    void showEntry(Cursor& cursor, uint32_t entry);
    void showAssistant(PrDomElement* message, uint32_t entry);
    PrDomElement* buildCall(uint32_t entry, uint32_t index);
    void route(PrUi* ui);
    void opened(PrDomEvent* event);
    void clicked(PrDomEvent* event);
    void messaged(PrDomEvent* event);
    void fitWidgets();
    void followEnd(bool wasAtEnd);
    bool atEnd();

    // The clock and the agent, from start until stop.
    PrClock* PR_NULLABLE clock = nullptr;
    PrDomAgent* PR_NULLABLE agent = nullptr;

    // The engine that runs the visuals' scripts, which exists while the page does, and the local time zone of their
    // dates.
    PrHtmlJsEngine* PR_NULLABLE engine = nullptr;
    PrTimeZone timeZone = PrTimeZone_UTC;

    // The network that the visuals fetch from, and the services over it, from start until stop.
    PrNet* PR_NULLABLE net = nullptr;
    PrTls* PR_NULLABLE tls = nullptr;
    PrHttp* PR_NULLABLE http = nullptr;
    PrStorage* PR_NULLABLE cache = nullptr;
    PrFetchNetwork* PR_NULLABLE network = nullptr;

    PrTextFont* PR_NULLABLE font = nullptr;
    PrTextShaper* PR_NULLABLE shaper = nullptr;
    PrDrawRenderer* PR_NULLABLE renderer = nullptr;
    PrDrawRenderer* PR_NULLABLE rasterizer = nullptr;
    PrAppWindow* PR_NULLABLE window = nullptr;
    PrAppDisplay display;
    PrAppUserPreferences preferences;
    ConversationWakeFn PR_NULLABLE wake = nullptr;
    ConversationReplyFn PR_NULLABLE reply = nullptr;
    void* PR_NULLABLE hostContext = nullptr;

    PrHtmlPage* PR_NULLABLE page = nullptr;
    PrHtmlView* PR_NULLABLE view = nullptr;
    PrLayoutCompositor* PR_NULLABLE compositor = nullptr; // presents the view's scenes, the window's or `own`
    PrLayoutCompositor* PR_NULLABLE own = nullptr;        // the compositor of a page that no window shows
    uint64_t embed = 0;                                   // the page's embed in a window's compositor, which no other
                                                          // conversation has had
    PrDomElement* PR_NULLABLE column = nullptr;           // the element that holds the conversation's parts
    PrDomElement* PR_NULLABLE themeStyle = nullptr;       // the style element of the theme
    PrCssStyleSheet* PR_NULLABLE markdownSheet = nullptr; // the sheet that every response's shadow root adopts
    String themeCss;                                      // the theme as CSS, which the visuals load with too
    bool dark = true;                                     // the theme's palette is dark
    bool themed = false;                                  // a theme was set, whose colors and type follow
    PrKitPalette palette{};
    PrKitType types[PrKitTextRole_Count]{};
    uint64_t themeGeneration = 0;                   // changes with the theme, which the visuals are built in
    uint64_t revision = 0;                          // changes each time that the page may draw something else

    // An item of the plan of a turn: what it is, and whether it is pending, in progress or completed.
    struct PlanItem {
        String content;
        String status;
    };

    ConversationModel model;
    Array<PlanItem> planItems;            // the plan as its calls up to the newest have left it
    BlockRef plan;                        // the newest call that sets the plan, which shows the plan
    uint32_t typed = kNone;               // the newest entry of the conversation that the user typed
    uint64_t shownKey = ~uint64_t(0);     // what the last show was given, which show() skips the work of if it is the
                                          // same
    Map<uint64_t, Item> items;            // the parts of the conversation, by key
    uint64_t generation = 0;              // the number of shows that changed the page
    Set<uint64_t> open;                   // the disclosures that are open, by key
    Map<uint64_t, PrDomElement*> widgets; // the iframes of the visuals, which size to their documents, by part
    PrJson* json;                         // a call's input, and a visual's message

    PrLayoutNode node = kPrLayoutNodeNone; // the node of the window's tree that last showed the page
};

} // namespace harness

PR_ASSUME_NONNULL_END

// The view that embed/'s hosts share, as a class of the page's JavaScript, through Emscripten's Embind.

#include "embed/embed_view.h"

#include <emscripten/bind.h>
#include <emscripten/val.h>
#include <string>
#include <vector>

namespace {

class View {
public:
    explicit View(emscripten::val wake) : wake(wake), view(embedViewCreate(call, this)) {}
    ~View() {
        embedViewDestroy(view);
    }
    View(const View&) = delete;
    View& operator=(const View&) = delete;

    void addFont(emscripten::val bytes) {
        std::vector<uint8_t> font = emscripten::convertJSArrayToNumberVector<uint8_t>(bytes);
        embedViewAddFont(view, font.data(), font.size());
    }

    bool frame(std::string canvas, float width, float height, float pixelRatio) {
        // The swap chain keeps the surface's handle, so the canvas's ID lives as long as the view.
        if (id != canvas) {
            embedViewReleaseSurface(view);
            id = canvas;
        }
        PrSurface surface{.kind = PrSurfaceKind_HtmlElement, .handle = id.data()};
        return embedViewFrame(view, surface, PrVec2{width, height}, pixelRatio);
    }

    // `type` and `pointer` are the names that a PointerEvent has for its type and for its kind of pointer.
    void pointer(std::string type, std::string pointer, uint32_t identifier, float x, float y) {
        PrAppEventKind kind = PrAppEventKind_PointerMove;
        if (type == "pointerdown")
            kind = PrAppEventKind_PointerDown;
        else if (type == "pointerup")
            kind = PrAppEventKind_PointerUp;
        else if (type == "pointercancel")
            kind = PrAppEventKind_PointerCancel;
        else if (type == "pointerleave")
            kind = PrAppEventKind_PointerLeave;
        PrAppPointerType device = PrAppPointerType_Mouse;
        if (pointer == "touch")
            device = PrAppPointerType_Touch;
        else if (pointer == "pen")
            device = PrAppPointerType_Pen;
        embedViewPointer(view, kind, device, identifier, PrVec2{x, y});
    }

    uint32_t count() const {
        return embedViewCount(view);
    }
    void setCount(uint32_t count) {
        embedViewSetCount(view, count);
    }

private:
    static void call(void* context) {
        static_cast<View*>(context)->wake();
    }

    emscripten::val wake;
    std::string id;
    EmbedView* view;
};

} // namespace

EMSCRIPTEN_BINDINGS(embed_view) {
    emscripten::class_<View> view("EmbedView");
    view.constructor<emscripten::val>();
    view.function("addFont", &View::addFont);
    view.function("frame", &View::frame);
    view.function("pointer", &View::pointer);
    view.property("count", &View::count, &View::setCount);
}

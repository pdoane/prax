#include "pr/forma_carousel.h"

#include "pr/forma_button.h"
#include "pr/format.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// The part of a slide that a drag moves the strip past before it settles on the next slide, unless it flicks the strip.
constexpr float kThrow = 0.2f;

// A slide that a carousel provides to the queries after it, under its index.
struct CarouselSlide {
    PrLayoutNode node;
};

// Returns `index` moved `by` slides, within the places that a carousel of `count` slides, `perView` at once, stops at,
// or around them if it loops.
uint32_t stepSlide(uint32_t index, int32_t by, uint32_t stops, bool loop) {
    int64_t to = int64_t(index) + by;
    if (loop)
        return uint32_t((to % int64_t(stops) + int64_t(stops)) % int64_t(stops));
    to = to < 0 ? 0 : to;
    return uint32_t(to < int64_t(stops) ? to : int64_t(stops) - 1);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaCarousel(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCarousel carousel) {
    PR_ASSERT(carousel.count > 0);
    UiBuilder ui(builder);
    PrUi* context = ui.ui();
    const PrFormaTokens& t = formaTokens(ui, parent);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    uint32_t perView = carousel.perView > 0 ? carousel.perView : 1;
    perView = perView < carousel.count ? perView : carousel.count;
    uint32_t stops = carousel.count - perView + 1;
    bool across = !carousel.vertical;
    bool rtl = ui.nodeDirection(parent) == PrTextDirection_Rtl;
    uint32_t& index = *carousel.index;
    index = index < stops ? index : stops - 1;

    UiElement e = ui.div(parent, carousel.key).relative().flexCol().gap(s.gap * 1.5f).w(uiFull()).minW(0);
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Group, .name = carousel.name});
    UiElement row = ui.div(e).relative().flex().itemsCenter().gap(s.gap);
    if (carousel.vertical) {
        e.hFull().minH(0);
        row.flexCol().flex1().minH(0);
    }

    // The buttons either side of the strip, and the arrows along it, move it by a slide.
    PrFormaButtonStyle round{.variant = PrFormaButtonVariant_Secondary, .size = PrFormaSize_Small};
    PrIconKind start = PrIconKind(rtl ? PrIconKind_ChevronRight : PrIconKind_ChevronLeft);
    PrIconKind end = PrIconKind(rtl ? PrIconKind_ChevronLeft : PrIconKind_ChevronRight);
    PrFormaButton before{
        .key = 1,
        .label = "Previous slide",
        .icon = across ? start : PrIconKind(PrIconKind_ChevronUp),
        .iconOnly = true,
        .disabled = !carousel.loop && index == 0,
    };
    PrFormaButton after{
        .key = 3,
        .label = "Next slide",
        .icon = across ? end : PrIconKind(PrIconKind_ChevronDown),
        .iconOnly = true,
        .disabled = !carousel.loop && index + 1 >= stops,
    };
    PrLayoutNode previous = prFormaButton(builder, row.node(), before, round);
    UiElement viewport =
        ui.div(row, 2).relative().flex1().selfStretch().minW(0).minH(0).overflowHidden().rounded(s.radiusLarge);
    PrLayoutNode next = prFormaButton(builder, row.node(), after, round);
    int32_t by = 0;
    if (prUiActivated(context, previous))
        by -= 1;
    if (prUiActivated(context, next))
        by += 1;
    PrAppKey forward = PrAppKey(across ? (rtl ? PrAppKey_Left : PrAppKey_Right) : PrAppKey_Down);
    PrAppKey back = PrAppKey(across ? (rtl ? PrAppKey_Right : PrAppKey_Left) : PrAppKey_Up);
    if (prUiKeyPressed(context, e.node(), forward, 0))
        by += 1;
    if (prUiKeyPressed(context, e.node(), back, 0))
        by -= 1;

    // A drag moves the strip with the pointer, and settles on the nearest slide, or on the next past a short throw or
    // at a flick.
    PrVec2 extent{};
    prUiExtent(context, viewport.node(), PrUiAxisFlag_Both, &extent);
    float length = across ? extent.x : extent.y;
    float slide = perView > 0 ? length / float(perView) : 0;
    viewport.pressable().touchDrags(across ? PrUiFlag_TouchDragX : PrUiFlag_TouchDragY).cursor(PrAppCursor_Grab);
    float offset = 0;
    PrUiDrag drag{};
    bool dragging = prUiDrag(context, viewport.node(), 0, 4, &drag) && drag.moved && !drag.cancelled;
    if (dragging) {
        float moved = across ? drag.position.x - drag.origin.x : drag.position.y - drag.origin.y;
        moved = across && rtl ? -moved : moved;
        offset = moved;
        viewport.cursor(PrAppCursor_Grabbing);
        if (drag.released && slide > 0) {
            float slides = -moved / slide;
            int32_t whole = int32_t(slides);
            float rest = slides - float(whole);
            // The speed at which the pointer throws the strip toward later slides.
            float speed = across ? drag.velocity.x : drag.velocity.y;
            speed = across && rtl ? speed : -speed;
            if (rest > kThrow || (rest > 0 && speed > kFormaFling))
                whole += 1;
            else if (rest < -kThrow || (rest < 0 && speed < -kFormaFling))
                whole -= 1;
            by += whole;
            offset = 0;
        }
    }
    if (by != 0)
        index = stepSlide(index, by, stops, carousel.loop);

    // The strip, placed by the first slide that it shows, and the slides along it.
    float at = -float(index) * slide + offset;
    UiElement strip = ui.div(viewport).flex().sizeFull();
    if (carousel.vertical)
        strip.flexCol();
    if (across)
        strip.translateX(rtl ? -at : at);
    else
        strip.translateY(at);
    if (!dragging || drag.released)
        strip.transitionTransform().duration(300);
    for (uint32_t i = 0; i < carousel.count; ++i) {
        UiElement node = ui.div(strip, i + 1).shrink0().flexCol().minW(0).minH(0);
        if (across)
            node.w(slide > 0 ? UiLength(slide) : uiPct(100.0f / float(perView))).hFull();
        else
            node.h(slide > 0 ? UiLength(slide) : uiPct(100.0f / float(perView))).wFull();
        char name[32];
        node.semantics(PrSemanticNodeDesc{
            .role = PrSemanticRole_Group,
            .name = formatToBuffer(Span<char>(name), "{} of {}", i + 1, carousel.count),
        });
        ui.provide<CarouselSlide>(e.node(), i) = CarouselSlide{.node = node.node()};
    }

    // A dot for each place that the carousel stops at, the one that it shows lit and current.
    if (carousel.dots && stops > 1) {
        UiElement dots = ui.div(e).flex().justifyCenter().gap(6);
        for (uint32_t i = 0; i < stops; ++i) {
            bool lit = i == index;
            UiElement dot = ui.div(dots, i + 1).h(8).w(lit ? 20 : 8).roundedFull().cursorPointer().pressable()
                .transitionAll().bg(lit ? c.accent : formaOver(formaFade(c.text, 0.2f), c.surface));
            char name[32];
            dot.semantics(PrSemanticNodeDesc{
                .role = PrSemanticRole_Button,
                .current = PrSemanticCurrent(lit ? PrSemanticCurrent_True : PrSemanticCurrent_None),
                .actions = PrSemanticActionFlag_Press,
                .name = formatToBuffer(Span<char>(name), "Slide {}", i + 1),
            });
            if (prUiActivated(context, dot.node()))
                index = i;
        }
    }
    return e.node();
}

PrLayoutNode prFormaCarouselSlide(PrUiBuilder* builder, PrLayoutNode carousel, uint32_t index) {
    UiBuilder ui(builder);
    PrLayoutNode provider = kPrLayoutNodeNone;
    const CarouselSlide* slide = ui.context<CarouselSlide>(carousel, index, &provider);
    PR_ASSERT(slide != nullptr && provider == carousel);
    return slide->node;
}

#include "pr/forma_pagination.h"

#include "pr/format.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// What a button of a pagination shows: a page's number, the previous or the next page, or an ellipsis.
enum {
    Cell_Page,
    Cell_Previous,
    Cell_Next,
    Cell_Gap,
};
typedef uint8_t Cell;

// Creates a button of a pagination under `row` for `cell`, keyed by `key`, which goes to `target` as it is activated,
// unless it is disabled. A page's button shows the page's number, outlined while it is `current`.
void cell(UiBuilder& ui, PrLayoutNode row, const PrFormaTokens& t, Cell kind, PrUiKey key, uint32_t target,
        bool current, bool disabled, uint32_t* page) {
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement e = ui.div(row, key).flex().itemsCenter().justifyCenter().gap(s.gap * 0.5f).h(s.control).minW(s.control)
        .rounded(s.radius).whitespaceNowrap();
    if (kind == Cell_Gap) {
        formaIcon(ui, e.node(), PrIconKind_More, s.icon).textColor(c.textMuted);
        return;
    }
    e.medium().cursorPointer().transitionColors().pressable().focusable().disabled(disabled);
    bool off = e.isDisabled();
    bool hovered = !off && e.hovered();
    if (kind != Cell_Page)
        e.px(s.padding * 0.6f);
    if (current)
        e.border(1).borderColor(c.border).bg(hovered ? formaOver(c.hover, c.surface) : c.surface).shadowXs();
    else if (hovered)
        e.bg(c.hover);
    formaFocusRing(e, t, e.focusVisible());
    if (off)
        e.opacity(0.5f).cursorNotAllowed();
    if (!off && prUiActivated(ui.ui(), e.node()))
        *page = target;

    char number[16];
    char named[32];
    PrStringView name;
    if (kind == Cell_Previous) {
        formaChevron(ui, e.node(), FormaChevron_Start, s.icon);
        ui.div(e).text("Previous");
        name = "Previous page";
    } else if (kind == Cell_Next) {
        ui.div(e).text("Next");
        formaChevron(ui, e.node(), FormaChevron_End, s.icon);
        name = "Next page";
    } else {
        e.text(formatToBuffer(Span<char>(number), "{}", target + 1));
        name = formatToBuffer(Span<char>(named), "Page {}", target + 1);
    }
    e.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_Button,
        .current = PrSemanticCurrent(current ? PrSemanticCurrent_Page : PrSemanticCurrent_None),
        .actions = PrSemanticActionFlags(off ? 0 : PrSemanticActionFlag_Press),
        .name = name,
    });
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaPagination(PrUiBuilder* builder, PrLayoutNode parent, PrFormaPagination pagination) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, parent);
    uint32_t count = pagination.count;
    uint32_t& page = *pagination.page;
    if (count > 0 && page >= count)
        page = count - 1;
    UiElement nav = ui.div(parent, pagination.key).flex().flexWrap().itemsCenter().gap(t.sizes.gap * 0.5f);
    nav.semantics(PrSemanticNodeDesc{
        .role = PrSemanticRole_Navigation,
        .name = pagination.name.size > 0 ? pagination.name : PrStringView("Pagination"),
    });
    uint32_t current = page;
    // The keys of the pages are their numbers, after those of the previous and the next page and of the two gaps.
    constexpr PrUiKey kPrevious = 1;
    constexpr PrUiKey kNext = 2;
    constexpr PrUiKey kFirstGap = 3;
    constexpr PrUiKey kLastGap = 4;
    constexpr PrUiKey kPages = 5;
    cell(ui, nav.node(), t, Cell_Previous, kPrevious, current - 1, false, current == 0, &page);
    // The pages that show: the first and the last, and those beside the current one. A gap of one page shows that page
    // rather than an ellipsis, which would take as much room.
    uint32_t low = current > 1 ? current - 1 : 0;
    uint32_t high = current + 2 < count ? current + 1 : count - 1;
    if (low <= 2)
        low = 0;
    if (high + 3 >= count)
        high = count - 1;
    if (count > 0) {
        if (low > 0) {
            cell(ui, nav.node(), t, Cell_Page, kPages, 0, current == 0, false, &page);
            cell(ui, nav.node(), t, Cell_Gap, kFirstGap, 0, false, false, &page);
        }
        for (uint32_t i = low; i <= high; ++i)
            cell(ui, nav.node(), t, Cell_Page, kPages + i, i, current == i, false, &page);
        if (high + 1 < count) {
            cell(ui, nav.node(), t, Cell_Gap, kLastGap, 0, false, false, &page);
            cell(ui, nav.node(), t, Cell_Page, kPages + count - 1, count - 1, current == count - 1, false, &page);
        }
    }
    cell(ui, nav.node(), t, Cell_Next, kNext, current + 1, false, current + 1 >= count, &page);
    return nav.node();
}

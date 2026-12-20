#include "pr/forma_title_bar.h"

#include "pr/ui.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// The width of a window button that the program draws, in px. Windows' own caption buttons are this wide at every
// height.
constexpr float kButtonWidth = 46;

// The size of a window button's glyph, in px.
constexpr float kButtonGlyph = 10;

// The space above and below the content of a bar that is taller than the window's.
constexpr float kContentMargin = 4;

// Creates one of the window's buttons, which the system acts on (PrAppTitleBarRegionKind), and describes to a reader.
// The program sees only the pointer over it, which shows the button's hover.
void windowButton(UiBuilder& ui, UiElement& band, const PrFormaColors& c, PrIconKind icon, PrAppTitleBarRegionKind kind) {
    UiElement button = ui.div(band).flex().itemsCenter().justifyCenter().selfStretch().w(kButtonWidth).shrink0()
        .textColor(c.textMuted).pressable().hideSemantics();
    if (kind == PrAppTitleBarRegionKind_Close)
        button.hoverBg(c.danger).hoverText(c.onDanger);
    else
        button.hoverBg(c.hover).hoverText(c.text);
    formaIcon(ui, button.node(), icon, kButtonGlyph);
    prUiTitleBarRegion(ui.ui(), button.node(), kind);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaTitleBar(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTitleBar titleBar) {
    UiBuilder ui(builder);
    const PrFormaColors& c = formaTokens(ui, parent).colors;
    const PrAppTitleBar& bar = titleBar.bar;
    UiElement band = ui.div(parent, titleBar.key).flexRow().itemsCenter().shrink0().minH(bar.height).ps(bar.leading)
        .pe(bar.trailing).bg(c.sunken).borderB(1).borderColor(c.border);
    UiElement content = ui.div(band).flex1().minW(0).flexRow().itemsCenter().gap(8).px(12).py(kContentMargin);
    if (bar.height <= 0)
        return content.node();
    prUiTitleBarRegion(ui.ui(), band.node(), PrAppTitleBarRegionKind_Drag);
    if ((bar.flags & PrAppTitleBarFlag_ProgramButtons) != 0) {
        PrIconKind maximize = titleBar.maximized ? PrIconKind_WindowRestore : PrIconKind_WindowMaximize;
        windowButton(ui, band, c, PrIconKind_WindowMinimize, PrAppTitleBarRegionKind_Minimize);
        windowButton(ui, band, c, maximize, PrAppTitleBarRegionKind_Maximize);
        windowButton(ui, band, c, PrIconKind_Close, PrAppTitleBarRegionKind_Close);
    }
    return content.node();
}

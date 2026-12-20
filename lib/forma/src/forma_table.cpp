#include "pr/forma_table.h"

#include "pr/layout_query.h"
#include "pr/raw_array.h"

#include "forma/src/forma.h"

namespace pr_impl {

namespace {

// What a table that scrolls keeps between rounds: what the round created that the next one measures, and for one that
// virtualizes, the share of its width that each column takes, once it samples them from the rows that it lays out by
// their content.
struct TableKeep {
    RawArray<float> shares;         // by column, once sampled
    RawArray<PrLayoutNode> heads;   // the header cells of the round, in order
    PrLayoutNode header;            // the header of the round, which sticks at the top
    PrLayoutNode footer;            // the footer of the round, which sticks at the bottom
    PrUiVirtualList* list;          // the body's rows in the round, or null
    uint32_t count;                 // the rows of the body in the round
    uint32_t created;               // the rows of the body that the round created
    uint32_t sampledCount;          // the rows of the body when the shares were sampled
    bool virtualized;               // the body creates only the rows near what the table shows
    bool sampledAll;                // the sample saw every row of the body
    bool sampled;                   // the shares hold
    bool laidOut;                   // the round lays out the columns by their content
};

// The key under which a table that scrolls keeps its state on its scroll container.
constexpr char kTableKeepOwner = 0;

// Releases what a table that scrolls keeps, as its scroll container goes.
void destroyKeep(void* state) {
    TableKeep& keep = *static_cast<TableKeep*>(state);
    keep.shares.reset();
    keep.heads.reset();
}

// What a table provides to its parts in a round: for a table that scrolls, its scroll container, what it keeps and
// about how tall its rows are.
struct TableFrame {
    PrLayoutNode scroller;
    TableKeep* PR_NULLABLE keep;
    float rowSize;
};

// Returns the frame of `table`.
TableFrame& frameOf(UiBuilder& ui, PrLayoutNode table) {
    PrLayoutNode provider = kPrLayoutNodeNone;
    TableFrame* frame = ui.context<TableFrame>(table, 0, &provider);
    PR_ASSERT(frame != nullptr && provider == table);
    return *frame;
}

// Returns the extent of `node` along Y at the last layout, or 0.
float heightOf(PrLayoutTree* tree, PrLayoutNode node) {
    if (node == kPrLayoutNodeNone)
        return 0;
    PrRect box = prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Layout));
    return box.bottom - box.top;
}

// Takes the share of the table's width that each column took in the last layout, once one laid the columns out by their
// content: the header cells' widths over their sum. A sample holds until the columns change, or until a body that the
// sample saw all of changes its count, as rows arrive.
void sampleColumns(PrLayoutTree* tree, TableKeep& keep) {
    if (!keep.virtualized) {
        keep.sampled = false;
        return;
    }
    if (keep.sampled && (keep.heads.count != keep.shares.count || (keep.sampledAll && keep.count != keep.sampledCount)))
        keep.sampled = false;
    if (keep.sampled || !keep.laidOut || keep.heads.count == 0)
        return;
    keep.shares.clear();
    float sum = 0;
    for (uint32_t i = 0; i < keep.heads.count; ++i) {
        PrRect box = prLayoutRectToPx(prLayoutNodeBounds(tree, keep.heads.data[i], PrLayoutCoordinates_Layout));
        keep.shares.push(box.right - box.left);
        sum += box.right - box.left;
    }
    if (sum <= 0)
        return;
    for (uint32_t i = 0; i < keep.shares.count; ++i)
        keep.shares.data[i] /= sum;
    keep.sampled = true;
    keep.sampledCount = keep.count;
    keep.sampledAll = keep.created >= keep.count;
}

// Takes the count of the body's rows once the build has asked for its window, and lays the columns out by their content
// again in another round, once the build has created a header of other columns than those sampled.
void checkColumns(void* context, PrUi* ui) {
    TableKeep& keep = *static_cast<TableKeep*>(context);
    keep.count = keep.list != nullptr ? prLayoutVirtualListCount(prUiVirtualListSizes(keep.list)) : 0;
    if (!keep.sampled || keep.heads.count == keep.shares.count)
        return;
    keep.sampled = false;
    prUiRequestRound(ui, PrUiRoundTiming_ThisFrame);
}

// The part of a table that a row group is, which styles its rows.
enum {
    Part_Header,
    Part_Body,
    Part_Footer,
};
typedef uint8_t Part;

// Creates a row group of `table` for `part`. The header and the footer of a table that scrolls stick to its edges.
PrLayoutNode rowGroup(UiBuilder& ui, PrLayoutNode table, Part part) {
    const PrFormaTokens& t = formaTokens(ui, table);
    TableKeep* keep = frameOf(ui, table).keep;
    UiElement e = ui.div(table);
    if (part == Part_Header)
        e.tableHeaderGroup();
    else if (part == Part_Body)
        e.tableRowGroup();
    else
        e.tableFooterGroup().bg(formaOver(t.colors.hover, t.colors.surface)).medium();
    if (keep != nullptr && part == Part_Header) {
        e.sticky().top(0).bg(t.colors.surface);
        keep->header = e.node();
    } else if (keep != nullptr && part == Part_Footer) {
        e.sticky().bottom(0);
        keep->footer = e.node();
    }
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_RowGroup});
    return e.node();
}

// Aligns the content of a cell to `align`'s side of its column.
void alignCell(UiElement& e, PrFormaAlign align) {
    if (align == PrFormaAlign_Center)
        e.textCenter();
    else if (align == PrFormaAlign_End)
        e.textEnd();
    else
        e.textStart();
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrLayoutNode prFormaTable(PrUiBuilder* builder, PrLayoutNode parent, PrFormaTable table) {
    UiBuilder ui(builder);
    if (!table.scrolls && !table.virtualized) {
        UiElement e = ui.div(parent, table.key).table().borderCollapse().w(uiFull());
        e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Table, .name = table.name});
        ui.provide<TableFrame>(e.node()) = TableFrame{.scroller = kPrLayoutNodeNone};
        return e.node();
    }

    // A table that scrolls lies in a scroll container, whose scroll padding keeps what a reveal shows clear of the
    // header and the footer. The keys that scroll reach it while it scrolls, and so reach the rows that a table that
    // virtualizes has not created.
    UiElement scroller = ui.div(parent, table.key).w(uiFull()).h(uiFull()).overflowAuto();
    formaScrollFocus(ui, scroller, formaTokens(ui, parent), PrUiAxisFlag_X | PrUiAxisFlag_Y);
    TableKeep& keep = *static_cast<TableKeep*>(
        prUiStateWithDestroy(ui.ui(), scroller.node(), &kTableKeepOwner, 0, sizeof(TableKeep), destroyKeep));
    PrLayoutTree* tree = ui.tree();
    keep.virtualized = table.virtualized;
    sampleColumns(tree, keep);
    scroller.scrollP(heightOf(tree, keep.header), PrUiSideFlag_Top);
    scroller.scrollP(heightOf(tree, keep.footer), PrUiSideFlag_Bottom);
    keep.heads.clear();
    keep.header = kPrLayoutNodeNone;
    keep.footer = kPrLayoutNodeNone;
    keep.list = nullptr;
    keep.created = 0;
    keep.laidOut = !keep.sampled;
    UiElement e = ui.div(scroller).table().borderCollapse().w(uiFull());
    if (keep.sampled)
        e.tableFixed();
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Table, .name = table.name});
    ui.provide<TableFrame>(e.node()) = TableFrame{.scroller = scroller.node(), .keep = &keep, .rowSize = table.rowSize};
    prUiDefer(ui.ui(), checkColumns, &keep);
    return e.node();
}

PrLayoutNode prFormaTableHeader(PrUiBuilder* builder, PrLayoutNode table) {
    UiBuilder ui(builder);
    return rowGroup(ui, table, Part_Header);
}

PrLayoutNode prFormaTableBody(PrUiBuilder* builder, PrLayoutNode table) {
    UiBuilder ui(builder);
    PrLayoutNode body = rowGroup(ui, table, Part_Body);
    const TableFrame& frame = frameOf(ui, table);
    if (frame.keep == nullptr || !frame.keep->virtualized)
        return body;
    // A row is about a line of text tall, with its cell's padding and its rule.
    const PrFormaSizes& s = formaTokens(ui, table).sizes;
    float size = frame.rowSize > 0 ? frame.rowSize : s.textSize * 1.5f + s.padding * 1.2f + 1;
    frame.keep->list = formaProvideRows(ui, {.container = frame.scroller, .parent = body, .size = size});
    return body;
}

PrLayoutNode prFormaTableFooter(PrUiBuilder* builder, PrLayoutNode table) {
    UiBuilder ui(builder);
    return rowGroup(ui, table, Part_Footer);
}

PrLayoutNode prFormaTableRow(PrUiBuilder* builder, PrLayoutNode group, PrFormaTableRow row) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, group);
    const PrFormaColors& c = t.colors;
    // A row of the body of a table that virtualizes is one of its list's items.
    PrLayoutNode node = formaRow(ui, group, row.key, row.index);
    TableFrame* table = ui.context<TableFrame>(group);
    if (formaRowsOf(ui, group) != nullptr && table != nullptr && table->keep != nullptr)
        ++table->keep->created;
    UiElement e = UiElement(&ui, node).tableRow().borderB(1).borderColor(c.border).transitionColors();
    if (row.selected)
        e.bg(formaFade(c.accent, t.dark ? 0.16f : 0.08f));
    else if (e.hovered())
        e.bg(formaFade(c.hover, 0.5f));
    PrSemanticStateFlags states = 0;
    if (row.selectable || row.selected)
        states |= PrSemanticStateFlag_Selectable;
    if (row.selected)
        states |= PrSemanticStateFlag_Selected;
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Row, .states = states});
    return e.node();
}

PrLayoutNode prFormaTableHead(PrUiBuilder* builder, PrLayoutNode row, PrFormaTableHead head) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, row);
    const PrFormaSizes& s = t.sizes;
    const PrFormaColors& c = t.colors;
    UiElement e = ui.div(row, head.key).tableCell().alignMiddle().h(s.control).px(s.padding * 0.75f).medium()
        .whitespaceNowrap().textColor(c.textMuted);
    alignCell(e, head.align);
    // The header cells of a table that virtualizes take their columns' shares of its width, once it sampled them.
    PrLayoutNode provider = kPrLayoutNodeNone;
    TableFrame* frame = ui.context<TableFrame>(row, 0, &provider);
    if (frame != nullptr && frame->keep != nullptr) {
        TableKeep& keep = *frame->keep;
        if (keep.sampled && keep.heads.count < keep.shares.count)
            e.w(uiPct(keep.shares.data[keep.heads.count] * 100));
        keep.heads.push(e.node());
    }
    PrSemanticSort sort = PrSemanticSort_None;
    if (head.sort == PrFormaSort_Ascending)
        sort = PrSemanticSort_Ascending;
    else if (head.sort == PrFormaSort_Descending)
        sort = PrSemanticSort_Descending;
    PrSemanticNodeDesc semantics{
        .role = PrSemanticRole_ColumnHeader,
        .name = head.label,
        .headerScope = PrSemanticScope_Column,
        .sort = sort,
    };
    if (!head.sortable) {
        if (head.label.size > 0)
            e.text(head.label);
        e.semantics(semantics);
        return e.node();
    }
    // A column that sorts is headed by a button, whose label and order lie together at the column's side.
    e.cursorPointer().pressable().focusable().rounded(s.radius * 0.5f).transitionColors();
    if (e.hovered() || head.sort != PrFormaSort_None)
        e.textColor(c.text);
    formaFocusRing(e, t, e.focusVisible());
    UiElement label = ui.div(e).inlineFlex().itemsCenter().gap(s.gap * 0.5f);
    ui.div(label).text(head.label);
    if (head.sort != PrFormaSort_None) {
        FormaChevron way = head.sort == PrFormaSort_Ascending ? FormaChevron_Up : FormaChevron_Down;
        formaChevron(ui, label.node(), way, s.icon * 0.875f);
    }
    semantics.actions = PrSemanticActionFlag_Press;
    e.semantics(semantics);
    return e.node();
}

PrLayoutNode prFormaTableCell(PrUiBuilder* builder, PrLayoutNode row, PrFormaTableCell cell) {
    UiBuilder ui(builder);
    const PrFormaTokens& t = formaTokens(ui, row);
    const PrFormaSizes& s = t.sizes;
    UiElement e = ui.div(row, cell.key).tableCell().alignMiddle().px(s.padding * 0.75f).py(s.padding * 0.6f);
    if (cell.span > 1)
        e.cellSpan(cell.span);
    alignCell(e, cell.align);
    if (cell.numeric)
        e.tabularNums();
    if (cell.text.size > 0)
        e.text(cell.text);
    e.semantics(PrSemanticNodeDesc{.role = PrSemanticRole_Cell});
    return e.node();
}

// The PDF writer's structure: the join of the pages' marks to the semantic tree, as the structure tree, its parent
// tree, the links' annotations and the outline (ISO 32000-2, 14.7 and 12.3.3), in the forms that PDF/UA-2 requires (ISO
// 14289-2).

#include "draw_writer/backends/pdf/src/draw_writer_pdf_structure.h"

#include "pr/float.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/semantic.h"
#include "pr/string_ops.h"

#include "draw_writer/backends/pdf/src/draw_writer_pdf_output.h"

namespace pr_impl {

namespace {

// The structure namespaces (ISO 32000-2, 14.7.4).
constexpr PrStringView kNamespace1 = "http://iso.org/pdf/ssn";
constexpr PrStringView kNamespace2 = "http://iso.org/pdf2/ssn";

// Returns true if a child of the node is a list, or a quotation that holds one, which is written as a block quotation.
bool holdsList(const PdfWriter& p, PrSemanticNode node) {
    uint32_t count = prSemanticTreeItemCount(p.semantics, node);
    for (uint32_t i = 0; i < count; ++i) {
        PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
        if (item.node == kPrSemanticNodeNone)
            continue;
        PrSemanticNodeDesc child = prSemanticTreeNodeDesc(p.semantics, item.node);
        PrSemanticStructure type = prSemanticNodeStructure(&child);
        if (type == PrSemanticStructure_L || (type == PrSemanticStructure_Quote && holdsList(p, item.node)))
            return true;
    }
    return false;
}

// Returns the alternative text of a node of `type`: its name, for the types whose content a reader replaces with it, a
// figure's, a formula's or a link's, and empty for the others.
PrStringView altOf(const PrSemanticNodeDesc& desc, PrSemanticStructure type) {
    bool replaced = type == PrSemanticStructure_Figure || type == PrSemanticStructure_Formula ||
        type == PrSemanticStructure_Link;
    return replaced ? desc.name : PrStringView{};
}

// A link's annotation, and the page that it is on.
struct LinkAnnotation {
    PrPdfReference object;
    uint32_t page;
};

// The objects that the document's structure becomes, and how each node is written, which planStructure decides before
// any element is written.
struct PdfStructure {
    // By node: the node whose element holds its content, which is the node itself, or the form field that it lies
    // within (planStructure). Only a node that holds itself has an element of its own.
    RawArray<PrSemanticNode> holders;
    RawArray<PrPdfReference> elements;    // by node: the structure element of its holder
    RawArray<uint32_t> firstMark;         // by node: the first mark of its content, by mark, or kHashMissing
    RawArray<PrPdfReference> parents;     // by mark: the element that holds it, or kPdfNoObject
    RawArray<LinkAnnotation> annotations; // the annotations of the links, in order

    // By key in the parent tree: the element of the link whose annotation has the key, or kPdfNoObject for a stream's
    // key. Keys past its end are streams' keys.
    RawArray<PrPdfReference> annotationParents;

    // The marks of each key, chained in the order that they were drawn, so that a walk over a key's marks costs the
    // number of its marks.
    RawArray<uint32_t> keyFirstMark;      // by key: its first mark, or kHashMissing
    RawArray<uint32_t> nextMark;          // by mark: the next mark of its key, or kHashMissing

    RawArray<bool> headed;                // by node: true if it is a header cell that a cell names, which has an ID

    // The grids of the tables (planTable): by node, the rows and columns that a cell spans as written, or zero for a
    // node that is no cell of a table's row, and the empty cells that a row ends with.
    RawArray<uint32_t> rowSpans;
    RawArray<uint32_t> columnSpans;
    RawArray<uint32_t> padding;

    // True if the content gives what PDF/UA requires of it that only its producer knows (planStructure): every figure
    // and formula has alternate or replacement text, and every table at most one caption, at its start or its end.
    bool accessible;
};

// Returns the ID of the element of a header cell (ISO 32000-2, Table 355), which a cell's Headers names: h and its
// node's number, ten digits wide, so that IDs sort as their nodes do, as the ID tree's names must.
PrPdfValue headerId(PrPdfBuilder* values, PrSemanticNode node) {
    uint8_t digits[11] = {'h'};
    for (uint32_t i = 10, n = node; i > 0; --i, n /= 10)
        digits[i] = uint8_t('0' + n % 10);
    return prPdfBuilderCopyString(values, PrByteView{digits, sizeof(digits)});
}

// Chains the marks of each key, in the order that they were drawn. Every mark's key is one of the structure's keys,
// since only those open marked-content sequences.
void chainMarks(const PdfWriter& p, PdfStructure& s) {
    s.keyFirstMark.resize(p.keys.count);
    for (uint32_t k = 0; k < p.keys.count; ++k)
        s.keyFirstMark.data[k] = kHashMissing;
    s.nextMark.resize(p.marks.count);
    for (uint32_t i = p.marks.count; i-- > 0;) {
        uint32_t k = p.keyIndex.find(p.marks.data[i].key, [&](uint32_t at) { return p.keys.data[at]; });
        s.nextMark.data[i] = s.keyFirstMark.data[k];
        s.keyFirstMark.data[k] = i;
    }
}

// Returns the first mark of `key`, or kHashMissing.
uint32_t firstMarkOf(const PdfWriter& p, const PdfStructure& s, uint64_t key) {
    uint32_t k = p.keyIndex.find(key, [&](uint32_t at) { return p.keys.data[at]; });
    return k != kHashMissing ? s.keyFirstMark.data[k] : kHashMissing;
}

// Calls `fn` with each mark of `key`, in the order that they were drawn.
template <typename Fn>
void eachMark(const PdfWriter& p, const PdfStructure& s, uint64_t key, Fn fn) {
    for (uint32_t i = firstMarkOf(p, s, key); i != kHashMissing; i = s.nextMark.data[i])
        fn(i);
}

// Calls `fn` with each mark of the content of `node` and its descendants, in reading order.
template <typename Fn>
void eachContentMark(const PdfWriter& p, const PdfStructure& s, PrSemanticNode node, Fn fn) {
    uint32_t count = prSemanticTreeItemCount(p.semantics, node);
    for (uint32_t i = 0; i < count; ++i) {
        PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
        if (item.node != kPrSemanticNodeNone)
            eachContentMark(p, s, item.node, fn);
        else
            eachMark(p, s, item.key, fn);
    }
}

// Returns the first mark of the content of `node` and its descendants, in reading order, or kHashMissing. Finds the
// first marks of the descendants on the way, so that finding every node's first mark visits each node once.
uint32_t findFirstMark(const PdfWriter& p, PdfStructure& s, PrSemanticNode node) {
    uint32_t count = prSemanticTreeItemCount(p.semantics, node);
    uint32_t first = kHashMissing;
    for (uint32_t i = 0; i < count; ++i) {
        PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
        uint32_t mark;
        if (item.node != kPrSemanticNodeNone)
            mark = findFirstMark(p, s, item.node);
        else
            mark = firstMarkOf(p, s, item.key);
        if (first == kHashMissing)
            first = mark;
    }
    s.firstMark.data[node] = first;
    return first;
}

bool isCell(PrSemanticStructure type) {
    return type == PrSemanticStructure_TH || type == PrSemanticStructure_TD;
}

bool isRowGroup(PrSemanticStructure type) {
    return type == PrSemanticStructure_THead || type == PrSemanticStructure_TBody || type == PrSemanticStructure_TFoot;
}

// Places the cells of a table on its grid, as a table model of rows and spans does: the rows of each row group in
// order, rows outside any group forming a group of their own, and each cell in the first slot of its row that no cell
// covers, spanning its columns and its rows, which end with its row group. PDF/UA requires a table to be regular (ISO
// 14289-2, 8.2.5.26), so the columns of a cell end before a slot of its row that a cell above it covers, which they
// would otherwise overlap, and each row ends with an empty cell for each slot of the table's columns that it leaves
// free. Writes the spans and the padding to `s`.
void planTable(const PdfWriter& p, PdfStructure& s, PrSemanticNode table) {
    // The rows by group, a group ending where `groupEnds` says.
    RawArray<PrSemanticNode> rows;
    RawArray<uint32_t> groupEnds;
    uint32_t count = prSemanticTreeItemCount(p.semantics, table);
    for (uint32_t i = 0; i < count; ++i) {
        PrSemanticItem item = prSemanticTreeItem(p.semantics, table, i);
        if (item.node == kPrSemanticNodeNone)
            continue;
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(p.semantics, item.node);
        PrSemanticStructure type = prSemanticNodeStructure(&desc);
        if (type == PrSemanticStructure_TR) {
            rows.push(item.node);
            continue;
        }
        if (!isRowGroup(type))
            continue;
        if (rows.count != 0 && (groupEnds.count == 0 || groupEnds.data[groupEnds.count - 1] != rows.count))
            groupEnds.push(rows.count);
        uint32_t groupRows = prSemanticTreeItemCount(p.semantics, item.node);
        for (uint32_t k = 0; k < groupRows; ++k) {
            PrSemanticItem row = prSemanticTreeItem(p.semantics, item.node, k);
            if (row.node == kPrSemanticNodeNone)
                continue;
            PrSemanticNodeDesc rowDesc = prSemanticTreeNodeDesc(p.semantics, row.node);
            if (prSemanticNodeStructure(&rowDesc) == PrSemanticStructure_TR)
                rows.push(row.node);
        }
        groupEnds.push(rows.count);
    }
    if (groupEnds.count == 0 || groupEnds.data[groupEnds.count - 1] != rows.count)
        groupEnds.push(rows.count);
    // The grid's slots that cells cover, by row and then by column, `width` columns to a row.
    RawArray<uint8_t> slots;
    uint32_t width = 0;
    uint32_t tableWidth = 0; // the columns that cells cover
    auto covered = [&](uint32_t row, uint32_t column) {
        return column < width && slots.data[row * width + column] != 0;
    };
    auto cover = [&](uint32_t row, uint32_t column) {
        if (column >= width) {
            uint32_t wider = max(column + 1, width * 2);
            RawArray<uint8_t> grown;
            grown.resizeZeroed(rows.count * wider);
            for (uint32_t r = 0; r < rows.count && width != 0; ++r)
                prMemCopy(grown.data + r * wider, slots.data + r * width, width);
            slots.reset();
            slots = grown;
            width = wider;
        }
        slots.data[row * width + column] = 1;
    };
    uint32_t groupStart = 0;
    for (uint32_t group = 0; group < groupEnds.count; ++group) {
        uint32_t groupEnd = groupEnds.data[group];
        for (uint32_t r = groupStart; r < groupEnd; ++r) {
            uint32_t column = 0;
            uint32_t cells = prSemanticTreeItemCount(p.semantics, rows.data[r]);
            for (uint32_t i = 0; i < cells; ++i) {
                PrSemanticItem item = prSemanticTreeItem(p.semantics, rows.data[r], i);
                if (item.node == kPrSemanticNodeNone)
                    continue;
                PrSemanticNodeDesc cell = prSemanticTreeNodeDesc(p.semantics, item.node);
                if (!isCell(prSemanticNodeStructure(&cell)))
                    continue;
                while (covered(r, column))
                    ++column;
                uint32_t columns = 1;
                while (columns < max(cell.columnSpan, 1u) && !covered(r, column + columns))
                    ++columns;
                uint32_t spanned = min(max(cell.rowSpan, 1u), groupEnd - r);
                for (uint32_t k = r; k < r + spanned; ++k) {
                    for (uint32_t x = column; x < column + columns; ++x)
                        cover(k, x);
                }
                tableWidth = max(tableWidth, column + columns);
                s.rowSpans.data[item.node] = spanned;
                s.columnSpans.data[item.node] = columns;
                column += columns;
            }
        }
        groupStart = groupEnd;
    }
    for (uint32_t r = 0; r < rows.count; ++r) {
        uint32_t free = tableWidth;
        for (uint32_t x = 0; x < tableWidth; ++x)
            free -= covered(r, x) ? 1 : 0;
        s.padding.data[rows.data[r]] = free;
    }
    slots.reset();
    rows.reset();
    groupEnds.reset();
}

// Returns true if the list is a description list: its items are terms and definitions, whose labels and bodies a reader
// takes for terms and definitions in a list whose numbering is Description (ISO 32000-2, Table 382).
bool isDescriptionList(const PdfWriter& p, PrSemanticNode list) {
    uint32_t count = prSemanticTreeItemCount(p.semantics, list);
    for (uint32_t i = 0; i < count; ++i) {
        PrSemanticItem item = prSemanticTreeItem(p.semantics, list, i);
        if (item.node == kPrSemanticNodeNone)
            continue;
        PrSemanticRole role = prSemanticTreeNodeDesc(p.semantics, item.node).role;
        if (role == PrSemanticRole_Term || role == PrSemanticRole_Definition)
            return true;
        uint32_t parts = prSemanticTreeItemCount(p.semantics, item.node);
        for (uint32_t k = 0; k < parts; ++k) {
            PrSemanticItem part = prSemanticTreeItem(p.semantics, item.node, k);
            if (part.node == kPrSemanticNodeNone)
                continue;
            PrSemanticRole partRole = prSemanticTreeNodeDesc(p.semantics, part.node).role;
            if (partRole == PrSemanticRole_Term || partRole == PrSemanticRole_Definition)
                return true;
        }
    }
    return false;
}

// Decides how each node below `node` is written, `holder` being the node whose element holds the content of `node`. A
// form field's element holds the content of the nodes within it, since a Form element holds no other structure element
// that its content could be in (ISO/TS 32005, Table 5): a non-interactive field is the content that shows it, with the
// attributes that say what it is (ISO 32000-2, 14.8.5.6). Plans each table's grid, and finds whether the content is
// accessible.
void planNode(const PdfWriter& p, PdfStructure& s, PrSemanticNode node, PrSemanticNode holder) {
    s.holders.data[node] = holder;
    PrSemanticNodeDesc desc = pdfWrittenDesc(p, node);
    PrSemanticStructure type = prSemanticNodeStructure(&desc);
    if (holder == node) {
        bool replaced = type == PrSemanticStructure_Figure || type == PrSemanticStructure_Formula;
        if (replaced && desc.name.size == 0 && desc.actualText.size == 0)
            s.accessible = false;
        if (type == PrSemanticStructure_Table)
            planTable(p, s, node);
    }
    PrSemanticNode within = holder != node || type == PrSemanticStructure_Form ? holder : kPrSemanticNodeNone;
    uint32_t count = prSemanticTreeItemCount(p.semantics, node);
    uint32_t captions = 0;
    uint32_t caption = 0;
    uint32_t children = 0;
    for (uint32_t i = 0; i < count; ++i) {
        PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
        if (item.node == kPrSemanticNodeNone)
            continue;
        PrSemanticNodeDesc child = prSemanticTreeNodeDesc(p.semantics, item.node);
        if (prSemanticNodeStructure(&child) == PrSemanticStructure_Caption) {
            ++captions;
            caption = children;
        }
        ++children;
        planNode(p, s, item.node, within != kPrSemanticNodeNone ? within : item.node);
    }
    // A caption is the first or the last child of what it captions, and a table has one at most (ISO 14289-2, 8.2.5.27,
    // and ISO/TS 32005, Table 5).
    bool captioned = captions == 0 || (captions == 1 && (caption == 0 || caption + 1 == children));
    if (holder == node && type == PrSemanticStructure_Table && !captioned)
        s.accessible = false;
}

// Returns a destination at the top left of the mark (ISO 32000-2, 12.3.2.2) whose first element is `target`: the mark's
// page, or for a structure destination (12.3.2.3), the structure element that holds the mark.
PrPdfValue destination(PdfWriter& p, uint32_t mark, PrPdfReference target) {
    const PdfMark& m = p.marks.data[mark];
    PrRect r = pdfPageRect(p.pages.data[m.page], m.bounds);
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginArray(values);
    prPdfBuilderAdd(values, prPdfValueFromReference(target));
    prPdfBuilderAdd(values, prPdfValueFromName("XYZ"));
    prPdfBuilderAdd(values, pdfNumber(double(r.left)));
    prPdfBuilderAdd(values, pdfNumber(double(r.bottom)));
    prPdfBuilderAdd(values, prPdfValueNull());
    return prPdfBuilderEnd(values);
}

// Returns a go-to action to the top left of the mark (ISO 32000-2, 12.6.4.2): to the mark's page (D), and to the
// structure element that holds it (SD), as PDF/UA requires of every destination within the document (ISO 14289-2, 8.8).
// A reader that knows no structure destinations goes to the page.
PrPdfValue goToMark(PdfWriter& p, const PdfStructure& s, uint32_t mark) {
    PrPdfBuilder* values = p.values;
    uint32_t node = pdfNodeOfKey(p, p.marks.data[mark].key);
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Action"));
    prPdfBuilderAddEntry(values, "S", prPdfValueFromName("GoTo"));
    prPdfBuilderAddEntry(values, "D", destination(p, mark, p.pages.data[p.marks.data[mark].page].object));
    prPdfBuilderAddEntry(values, "SD", destination(p, mark, s.elements.data[node]));
    return prPdfBuilderEnd(values);
}

// Returns a destination at `point` of the page `index`, in px from its top left, a coordinate of which is NaN to keep
// the reader's (ISO 32000-2, 12.3.2.2).
PrPdfValue pageDestination(PdfWriter& p, uint32_t index, PrVec2 point) {
    const PdfWrittenPage& page = p.pages.data[index];
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginArray(values);
    prPdfBuilderAdd(values, prPdfValueFromReference(page.object));
    prPdfBuilderAdd(values, prPdfValueFromName("XYZ"));
    prPdfBuilderAdd(values, prF32IsNan(point.x) ? prPdfValueNull() : pdfNumber(double(point.x) * kPdfPointsPerPx));
    double top = (double(page.extent.y) - double(point.y)) * kPdfPointsPerPx;
    prPdfBuilderAdd(values, prF32IsNan(point.y) ? prPdfValueNull() : pdfNumber(top));
    prPdfBuilderAdd(values, prPdfValueNull());
    return prPdfBuilderEnd(values);
}

// Writes the link annotations of a Link node, one for each page that its content falls on, and appends them to
// `s.annotations`.
void writeLinkAnnotations(PdfWriter& p, PdfStructure& s, PrSemanticNode node) {
    PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(p.semantics, node);
    PrSemanticStructure type = prSemanticNodeStructure(&desc);
    PrStringView alt = altOf(desc, type);
    // A destination on a page is on one of the pages written, which a paged tree's pages are, numbered from 1.
    uint32_t target = desc.destination.key != 0 ? firstMarkOf(p, s, desc.destination.key) : kHashMissing;
    uint32_t to = desc.destination.page;
    uint32_t targetPage = to != kPrSemanticPageNone && to <= p.pages.count ? to - 1 : kHashMissing;
    if (desc.uri.size == 0 && target == kHashMissing && targetPage == kHashMissing)
        return;
    // The link's marks with bounds, in reading order. Each annotation takes the marks of one page, the page of the
    // first mark left, so the annotations follow the link's first content on each page.
    RawArray<uint32_t> marks;
    eachContentMark(p, s, node, [&](uint32_t mark) {
        if (!prRectIsEmpty(p.marks.data[mark].bounds))
            marks.push(mark);
    });
    RawArray<PrRect> rects;
    PrPdfBuilder* values = p.values;
    while (marks.count != 0) {
        uint32_t page = p.marks.data[marks.data[0]].page;
        rects.clear();
        uint32_t kept = 0;
        for (uint32_t i = 0; i < marks.count; ++i) {
            const PdfMark& m = p.marks.data[marks.data[i]];
            if (m.page == page)
                rects.push(pdfPageRect(p.pages.data[page], m.bounds));
            else
                marks.data[kept++] = marks.data[i];
        }
        marks.count = kept;
        PrRect all = rects.data[0];
        for (uint32_t i = 1; i < rects.count; ++i)
            all = prRectUnion(all, rects.data[i]);
        PrPdfReference annotation = prPdfWriterReserve(p.file);
        uint32_t key = p.nextStructParents++;
        static const double kNoBorder[3] = {0, 0, 0};
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Annot"));
        prPdfBuilderAddEntry(values, "Subtype", prPdfValueFromName("Link"));
        prPdfBuilderAddEntry(values, "Rect", pdfRect(values, all));
        prPdfBuilderBeginArray(values);
        for (uint32_t i = 0; i < rects.count; ++i) {
            const PrRect& r = rects.data[i];
            const float quad[8] = {r.left, r.bottom, r.right, r.bottom, r.right, r.top, r.left, r.top};
            for (float v : quad)
                prPdfBuilderAdd(values, pdfNumber(double(v)));
        }
        prPdfBuilderAddEntry(values, "QuadPoints", prPdfBuilderEnd(values));
        prPdfBuilderAddEntry(values, "Border", pdfNumbers(values, kNoBorder));
        prPdfBuilderAddEntry(values, "F", prPdfValueFromInteger(4));
        prPdfBuilderAddEntry(values, "P", prPdfValueFromReference(p.pages.data[page].object));
        prPdfBuilderAddEntry(values, "StructParent", prPdfValueFromInteger(key));
        PrStringView contents = alt.size != 0 ? alt : desc.uri.size != 0 ? desc.uri : desc.title;
        prPdfBuilderAddEntry(values, "Contents", prPdfBuilderEncodeText(values, contents));
        if (desc.uri.size != 0) {
            prPdfBuilderBeginDictionary(values);
            prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Action"));
            prPdfBuilderAddEntry(values, "S", prPdfValueFromName("URI"));
            prPdfBuilderAddEntry(values, "URI", prPdfBuilderCopyString(values, prStringBytes(desc.uri)));
            prPdfBuilderAddEntry(values, "A", prPdfBuilderEnd(values));
        } else if (target != kHashMissing) {
            prPdfBuilderAddEntry(values, "A", goToMark(p, s, target));
        } else {
            prPdfBuilderAddEntry(values, "Dest", pageDestination(p, targetPage, desc.destination.point));
        }
        pdfWriteDictionary(p, annotation);
        p.pages.data[page].annotations.push(annotation);
        s.annotations.push(LinkAnnotation{annotation, page});
        while (s.annotationParents.count <= key)
            s.annotationParents.push(kPdfNoObject);
        s.annotationParents.data[key] = s.elements.data[node];
    }
    rects.reset();
    marks.reset();
}

// Adds the PrintField attributes of a form field (ISO 32000-2, 14.8.5.6) to the dictionary that the builder has open:
// the kind of field that its role is, whether it is checked, and its name, which the field's content need not show.
void addPrintField(PrPdfBuilder* values, const PrSemanticNodeDesc& desc) {
    PrStringView role;
    switch (desc.role) {
        case PrSemanticRole_Radio:
        case PrSemanticRole_MenuItemRadio: role = "rb"; break;
        case PrSemanticRole_Checkbox:
        case PrSemanticRole_MenuItemCheckbox:
        case PrSemanticRole_Switch: role = "cb"; break;
        case PrSemanticRole_Button: role = "pb"; break;
        case PrSemanticRole_Textbox:
        case PrSemanticRole_Searchbox:
        case PrSemanticRole_Combobox:
        case PrSemanticRole_SpinButton: role = "tv"; break;
        case PrSemanticRole_Listbox: role = "lb"; break;
        default: break;
    }
    bool checkable = (desc.states & PrSemanticStateFlag_Checkable) != 0;
    if (role.size == 0 && !checkable && desc.name.size == 0)
        return;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "O", prPdfValueFromName("PrintField"));
    if (role.size != 0)
        prPdfBuilderAddEntry(values, "Role", prPdfValueFromName(role));
    if (checkable) {
        PrStringView checked = "off";
        if ((desc.states & PrSemanticStateFlag_Mixed) != 0)
            checked = "neutral";
        else if ((desc.states & PrSemanticStateFlag_Checked) != 0)
            checked = "on";
        prPdfBuilderAddEntry(values, "Checked", prPdfValueFromName(checked));
    }
    if (desc.name.size != 0)
        prPdfBuilderAddEntry(values, "Desc", prPdfBuilderEncodeText(values, desc.name));
    prPdfBuilderAddEntry(values, "A", prPdfBuilderEnd(values));
}

// A run of a list's children, [start, end) by index, that are neither items nor its caption, and the item and its body
// that the writer makes to hold them.
struct StrayRun {
    uint32_t start;
    uint32_t end;
    PrPdfReference item;
    PrPdfReference body;
};

// Appends the runs of the list's children that are neither items nor captions, nor lists, whose content shows or that
// are structure, each with the item and body reserved to hold it.
void strayRuns(PdfWriter& p, const PdfStructure& s, PrSemanticNode list, RawArray<StrayRun>& out) {
    uint32_t count = prSemanticTreeItemCount(p.semantics, list);
    uint32_t start = kHashMissing;
    bool shows = false;
    for (uint32_t i = 0; i <= count; ++i) {
        bool strays = false;
        if (i < count) {
            PrSemanticItem item = prSemanticTreeItem(p.semantics, list, i);
            if (item.node == kPrSemanticNodeNone) {
                strays = true;
                shows = shows || firstMarkOf(p, s, item.key) != kHashMissing;
            } else {
                PrSemanticNodeDesc child = pdfWrittenDesc(p, item.node);
                PrSemanticStructure type = prSemanticNodeStructure(&child);
                strays = type != PrSemanticStructure_LI && type != PrSemanticStructure_Caption &&
                    type != PrSemanticStructure_L;
                shows = shows || strays;
            }
        }
        if (strays && start == kHashMissing)
            start = i;
        if (!strays && start != kHashMissing) {
            if (shows) {
                out.push(StrayRun{
                    .start = start,
                    .end = i,
                    .item = prPdfWriterReserve(p.file),
                    .body = prPdfWriterReserve(p.file),
                });
            }
            start = kHashMissing;
            shows = false;
        }
    }
}

// Writes the structure element of `node`, and before it the elements of its descendants and the annotations of its
// links. A form field's element holds the content of its descendants, which have no elements (planNode).
void writeElement(PdfWriter& p, PdfStructure& s, PrSemanticNode node, PrPdfReference parent) {
    PrSemanticNodeDesc desc = pdfWrittenDesc(p, node);
    PrSemanticStructure type = prSemanticNodeStructure(&desc);
    PrStringView alt = altOf(desc, type);
    bool field = type == PrSemanticStructure_Form;
    uint32_t count = prSemanticTreeItemCount(p.semantics, node);
    PrPdfReference element = s.elements.data[node];
    PrPdfBuilder* values = p.values;
    // A list holds items and a caption (ISO/TS 32005, Table 5). Each run of a list's children that are neither, its own
    // content among them, is written as the body of an item of its own, as a reader that walks the list's items finds
    // it (strayRuns).
    RawArray<StrayRun> stray;
    if (type == PrSemanticStructure_L)
        strayRuns(p, s, node, stray);
    for (uint32_t i = 0, run = 0; i < count && !field; ++i) {
        PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
        while (run < stray.count && stray.data[run].end <= i)
            ++run;
        bool held = run < stray.count && stray.data[run].start <= i;
        if (item.node != kPrSemanticNodeNone)
            writeElement(p, s, item.node, held ? stray.data[run].body : element);
    }
    auto addMark = [&](uint32_t mark, PrPdfReference owner, uint32_t ownerPage) {
        const PdfMark& m = p.marks.data[mark];
        s.parents.data[mark] = owner;
        if (m.stream.number == kPrPdfObjectNone && m.page == ownerPage) {
            prPdfBuilderAdd(values, prPdfValueFromInteger(m.mcid));
            return;
        }
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("MCR"));
        prPdfBuilderAddEntry(values, "Pg", prPdfValueFromReference(p.pages.data[m.page].object));
        if (m.stream.number != kPrPdfObjectNone)
            prPdfBuilderAddEntry(values, "Stm", prPdfValueFromReference(m.stream));
        prPdfBuilderAddEntry(values, "MCID", prPdfValueFromInteger(m.mcid));
        prPdfBuilderAdd(values, prPdfBuilderEnd(values));
    };
    for (uint32_t r = 0; r < stray.count; ++r) {
        const StrayRun& run = stray.data[r];
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("StructElem"));
        prPdfBuilderAddEntry(values, "S", prPdfValueFromName("LI"));
        prPdfBuilderAddEntry(values, "NS", prPdfValueFromReference(p.namespaceObject));
        prPdfBuilderAddEntry(values, "P", prPdfValueFromReference(element));
        prPdfBuilderBeginArray(values);
        prPdfBuilderAdd(values, prPdfValueFromReference(run.body));
        prPdfBuilderAddEntry(values, "K", prPdfBuilderEnd(values));
        pdfWriteDictionary(p, run.item);
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("StructElem"));
        prPdfBuilderAddEntry(values, "S", prPdfValueFromName("LBody"));
        prPdfBuilderAddEntry(values, "NS", prPdfValueFromReference(p.namespaceObject));
        prPdfBuilderAddEntry(values, "P", prPdfValueFromReference(run.item));
        prPdfBuilderBeginArray(values);
        for (uint32_t i = run.start; i < run.end; ++i) {
            PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
            if (item.node != kPrSemanticNodeNone)
                prPdfBuilderAdd(values, prPdfValueFromReference(s.elements.data[item.node]));
            else
                eachMark(p, s, item.key, [&](uint32_t mark) { addMark(mark, run.body, kHashMissing); });
        }
        prPdfBuilderAddEntry(values, "K", prPdfBuilderEnd(values));
        pdfWriteDictionary(p, run.body);
    }
    uint32_t firstAnnotation = s.annotations.count;
    if (type == PrSemanticStructure_Link)
        writeLinkAnnotations(p, s, node);
    // The empty cells that end a row of a regular table (planTable).
    RawArray<PrPdfReference> padding;
    if (type == PrSemanticStructure_TR) {
        for (uint32_t i = 0; i < s.padding.data[node]; ++i) {
            PrPdfReference cell = prPdfWriterReserve(p.file);
            prPdfBuilderBeginDictionary(values);
            prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("StructElem"));
            prPdfBuilderAddEntry(values, "S", prPdfValueFromName("TD"));
            prPdfBuilderAddEntry(values, "NS", prPdfValueFromReference(p.namespaceObject));
            prPdfBuilderAddEntry(values, "P", prPdfValueFromReference(element));
            pdfWriteDictionary(p, cell);
            padding.push(cell);
        }
    }
    // The page of the element's first content, which /Pg names.
    uint32_t page = s.firstMark.data[node] != kHashMissing ? p.marks.data[s.firstMark.data[node]].page : kHashMissing;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("StructElem"));
    prPdfBuilderAddEntry(values, "S", prPdfValueFromName(prSemanticNodeStructureName(&desc)));
    if (!prSemanticStructureIsLegacy(type))
        prPdfBuilderAddEntry(values, "NS", prPdfValueFromReference(p.namespaceObject));
    prPdfBuilderAddEntry(values, "P", prPdfValueFromReference(parent));
    if (page != kHashMissing)
        prPdfBuilderAddEntry(values, "Pg", prPdfValueFromReference(p.pages.data[page].object));
    if (alt.size != 0)
        prPdfBuilderAddEntry(values, "Alt", prPdfBuilderEncodeText(values, alt));
    if (desc.actualText.size != 0)
        prPdfBuilderAddEntry(values, "ActualText", prPdfBuilderEncodeText(values, desc.actualText));
    if (desc.expansion.size != 0)
        prPdfBuilderAddEntry(values, "E", prPdfBuilderEncodeText(values, desc.expansion));
    if (desc.language.size != 0)
        prPdfBuilderAddEntry(values, "Lang", prPdfBuilderEncodeText(values, desc.language));
    if (desc.title.size != 0)
        prPdfBuilderAddEntry(values, "T", prPdfBuilderEncodeText(values, desc.title));
    if (s.headed.data[node])
        prPdfBuilderAddEntry(values, "ID", headerId(values, node));
    if (type == PrSemanticStructure_Table && desc.description.size != 0) {
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "O", prPdfValueFromName("Table"));
        prPdfBuilderAddEntry(values, "Summary", prPdfBuilderEncodeText(values, desc.description));
        prPdfBuilderAddEntry(values, "A", prPdfBuilderEnd(values));
    }
    if (type == PrSemanticStructure_L && isDescriptionList(p, node)) {
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "O", prPdfValueFromName("List"));
        prPdfBuilderAddEntry(values, "ListNumbering", prPdfValueFromName("Description"));
        prPdfBuilderAddEntry(values, "A", prPdfBuilderEnd(values));
    }
    if (field)
        addPrintField(values, desc);
    // The header cells that have elements of their own, which a cell's Headers can name.
    uint32_t headerCount = 0;
    const PrSemanticNode* headers = prSemanticTreeNodeHeaders(p.semantics, node, &headerCount);
    uint32_t namedHeaders = 0;
    for (uint32_t i = 0; i < headerCount; ++i)
        namedHeaders += s.headed.data[headers[i]] ? 1 : 0;
    // A cell of a table's row spans what its table's grid gives it, and another cell what its producer gave it.
    bool cell = isCell(type);
    if (cell && s.columnSpans.data[node] != 0) {
        desc.rowSpan = s.rowSpans.data[node];
        desc.columnSpan = s.columnSpans.data[node];
    }
    bool spans = desc.rowSpan > 1 || desc.columnSpan > 1;
    if (cell && (desc.headerScope != PrSemanticScope_None || spans || namedHeaders != 0)) {
        constexpr PrStringView kScopes[] = {"", "Row", "Column", "Both"};
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "O", prPdfValueFromName("Table"));
        if (type == PrSemanticStructure_TH && desc.headerScope != PrSemanticScope_None)
            prPdfBuilderAddEntry(values, "Scope", prPdfValueFromName(kScopes[desc.headerScope]));
        if (desc.rowSpan > 1)
            prPdfBuilderAddEntry(values, "RowSpan", prPdfValueFromInteger(desc.rowSpan));
        if (desc.columnSpan > 1)
            prPdfBuilderAddEntry(values, "ColSpan", prPdfValueFromInteger(desc.columnSpan));
        if (namedHeaders != 0) {
            prPdfBuilderBeginArray(values);
            for (uint32_t i = 0; i < headerCount; ++i) {
                if (s.headed.data[headers[i]])
                    prPdfBuilderAdd(values, headerId(values, headers[i]));
            }
            prPdfBuilderAddEntry(values, "Headers", prPdfBuilderEnd(values));
        }
        prPdfBuilderAddEntry(values, "A", prPdfBuilderEnd(values));
    }
    // The kids: the elements of the node's children, and the marked-content sequences of its keys, in order, each run
    // of a list's stray children as its item, or a field's content in reading order, then the annotations of its links,
    // then the cells that pad a row.
    auto addOwnMark = [&](uint32_t mark) { addMark(mark, element, page); };
    prPdfBuilderBeginArray(values);
    if (field) {
        eachContentMark(p, s, node, addOwnMark);
    } else {
        for (uint32_t i = 0, run = 0; i < count; ++i) {
            if (run < stray.count && stray.data[run].start == i) {
                prPdfBuilderAdd(values, prPdfValueFromReference(stray.data[run].item));
                i = stray.data[run++].end - 1;
                continue;
            }
            PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
            if (item.node != kPrSemanticNodeNone)
                prPdfBuilderAdd(values, prPdfValueFromReference(s.elements.data[item.node]));
            else
                eachMark(p, s, item.key, addOwnMark);
        }
    }
    for (uint32_t i = firstAnnotation; i < s.annotations.count; ++i) {
        const LinkAnnotation& annotation = s.annotations.data[i];
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("OBJR"));
        prPdfBuilderAddEntry(values, "Obj", prPdfValueFromReference(annotation.object));
        prPdfBuilderAddEntry(values, "Pg", prPdfValueFromReference(p.pages.data[annotation.page].object));
        prPdfBuilderAdd(values, prPdfBuilderEnd(values));
    }
    for (uint32_t i = 0; i < padding.count; ++i)
        prPdfBuilderAdd(values, prPdfValueFromReference(padding.data[i]));
    prPdfBuilderAddEntry(values, "K", prPdfBuilderEnd(values));
    pdfWriteDictionary(p, element);
    padding.reset();
    stray.reset();
}

// Returns the level of a heading, of the H or Hn type, which is 2 for one without a level (wai-aria-1.2/#heading), or
// zero for a node that is no heading.
uint32_t headingLevel(const PrSemanticNodeDesc& desc) {
    PrSemanticStructure type = prSemanticNodeStructure(&desc);
    if (type != PrSemanticStructure_H && type != PrSemanticStructure_Hn)
        return 0;
    return desc.level != 0 ? desc.level : 2;
}

// Appends the headings below `node` that have content, in reading order: the tree's own order, depth first.
void collectHeadings(const PdfWriter& p, const PdfStructure& s, PrSemanticNode node, RawArray<uint32_t>& headings,
        RawArray<uint32_t>& levels) {
    uint32_t count = prSemanticTreeItemCount(p.semantics, node);
    for (uint32_t i = 0; i < count; ++i) {
        PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
        if (item.node == kPrSemanticNodeNone)
            continue;
        uint32_t level = headingLevel(prSemanticTreeNodeDesc(p.semantics, item.node));
        if (level != 0 && s.firstMark.data[item.node] != kHashMissing) {
            headings.push(item.node);
            levels.push(level);
        }
        collectHeadings(p, s, item.node, headings, levels);
    }
}

// Writes the outline of the headings, nested by level (ISO 32000-2, 12.3.3). Returns the outline's object, or
// kPdfNoObject if the document has no headings.
PrPdfReference writeOutline(PdfWriter& p, const PdfStructure& s) {
    // The headings in reading order, with their levels.
    RawArray<uint32_t> headings;
    RawArray<uint32_t> levels;
    collectHeadings(p, s, kPrSemanticRoot, headings, levels);
    if (headings.count == 0) {
        headings.reset();
        levels.reset();
        return kPdfNoObject;
    }
    PrPdfReference root = prPdfWriterReserve(p.file);
    RawArray<PrPdfReference> objects;
    for (uint32_t i = 0; i < headings.count; ++i)
        objects.push(prPdfWriterReserve(p.file));
    // Each item's parent is the nearest earlier heading of a lower level, which is on the stack of open items when the
    // item is reached. Siblings and children are chained as they are found, and the root's are at index `rootItem`.
    uint32_t rootItem = headings.count;
    RawArray<uint32_t> parents;             // by item: its parent item, or kHashMissing for the root
    RawArray<uint32_t> previous;            // by item: its previous sibling, or kHashMissing
    RawArray<uint32_t> next;                // by item: its next sibling, or kHashMissing
    RawArray<uint32_t> firstChild;          // by item: its first child, or kHashMissing
    RawArray<uint32_t> lastChild;           // by item: its last child, or kHashMissing
    RawArray<uint32_t> childCount;          // by item
    RawArray<uint32_t> open;                // the items that a later item may be a child of, deepest last
    for (uint32_t i = 0; i <= headings.count; ++i) {
        firstChild.push(kHashMissing);
        lastChild.push(kHashMissing);
        childCount.push(0);
    }
    for (uint32_t i = 0; i < headings.count; ++i) {
        while (open.count != 0 && levels.data[open.last()] >= levels.data[i])
            open.pop();
        uint32_t parent = open.count != 0 ? open.last() : kHashMissing;
        uint32_t holder = parent != kHashMissing ? parent : rootItem;
        parents.push(parent);
        previous.push(lastChild.data[holder]);
        next.push(kHashMissing);
        if (lastChild.data[holder] != kHashMissing)
            next.data[lastChild.data[holder]] = i;
        else
            firstChild.data[holder] = i;
        lastChild.data[holder] = i;
        childCount.data[holder] += 1;
        open.push(i);
    }
    PrPdfBuilder* values = p.values;
    for (uint32_t i = 0; i < headings.count; ++i) {
        PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(p.semantics, headings.data[i]);
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderAddEntry(values, "Title", prPdfBuilderEncodeText(values, desc.title));
        PrPdfReference parent = parents.data[i] == kHashMissing ? root : objects.data[parents.data[i]];
        prPdfBuilderAddEntry(values, "Parent", prPdfValueFromReference(parent));
        if (previous.data[i] != kHashMissing)
            prPdfBuilderAddEntry(values, "Prev", prPdfValueFromReference(objects.data[previous.data[i]]));
        if (next.data[i] != kHashMissing)
            prPdfBuilderAddEntry(values, "Next", prPdfValueFromReference(objects.data[next.data[i]]));
        if (childCount.data[i] != 0) {
            prPdfBuilderAddEntry(values, "First", prPdfValueFromReference(objects.data[firstChild.data[i]]));
            prPdfBuilderAddEntry(values, "Last", prPdfValueFromReference(objects.data[lastChild.data[i]]));
            prPdfBuilderAddEntry(values, "Count", prPdfValueFromInteger(childCount.data[i]));
        }
        prPdfBuilderAddEntry(values, "A", goToMark(p, s, s.firstMark.data[headings.data[i]]));
        pdfWriteDictionary(p, objects.data[i]);
    }
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Outlines"));
    prPdfBuilderAddEntry(values, "First", prPdfValueFromReference(objects.data[firstChild.data[rootItem]]));
    prPdfBuilderAddEntry(values, "Last", prPdfValueFromReference(objects.data[lastChild.data[rootItem]]));
    prPdfBuilderAddEntry(values, "Count", prPdfValueFromInteger(childCount.data[rootItem]));
    pdfWriteDictionary(p, root);
    headings.reset();
    levels.reset();
    objects.reset();
    parents.reset();
    previous.reset();
    next.reset();
    firstChild.reset();
    lastChild.reset();
    childCount.reset();
    open.reset();
    return root;
}

// Writes the namespaces of the structure types (ISO 32000-2, 14.7.4): PDF 2.0's, which every element that is not of PDF
// 1.7's alone names, and PDF 1.7's, which PDF 2.0's types that PDF 1.7 lacks map to.
void writeNamespaces(PdfWriter& p) {
    PrPdfBuilder* values = p.values;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Namespace"));
    prPdfBuilderAddEntry(values, "NS", prPdfValueFromString(prStringBytes(kNamespace1)));
    pdfWriteDictionary(p, p.legacyNamespace);
    // The types of PDF 2.0 that PDF 1.7 lacks map to the nearest of PDF 1.7's (ISO 32000-2, 14.8.6), for a reader that
    // knows only those.
    struct Mapped {
        PrStringView from;
        PrStringView to;
    };
    static const Mapped kMapped[] = {
        {"DocumentFragment", "Div"}, {"Aside", "Div"}, {"Title", "P"}, {"FENote", "Note"}, {"Sub", "Span"},
        {"Em", "Span"}, {"Strong", "Span"},
    };
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("Namespace"));
    prPdfBuilderAddEntry(values, "NS", prPdfValueFromString(prStringBytes(kNamespace2)));
    prPdfBuilderBeginDictionary(values);
    for (const Mapped& m : kMapped) {
        prPdfBuilderBeginArray(values);
        prPdfBuilderAdd(values, prPdfValueFromName(m.to));
        prPdfBuilderAdd(values, prPdfValueFromReference(p.legacyNamespace));
        prPdfBuilderAddEntry(values, m.from, prPdfBuilderEnd(values));
    }
    prPdfBuilderAddEntry(values, "RoleMapNS", prPdfBuilderEnd(values));
    pdfWriteDictionary(p, p.namespaceObject);
}

} // namespace

void pdfIndexKeys(PdfWriter& p) {
    p.keys.clear();
    p.keyNodes.clear();
    p.keyIndex.clear();
    if (p.semantics == nullptr)
        return;
    for (uint32_t node = 0; node < prSemanticTreeNodeCount(p.semantics); ++node) {
        uint32_t count = prSemanticTreeItemCount(p.semantics, node);
        for (uint32_t i = 0; i < count; ++i) {
            PrSemanticItem item = prSemanticTreeItem(p.semantics, node, i);
            uint64_t key = item.key;
            if (item.node != kPrSemanticNodeNone ||
                    p.keyIndex.find(key, [&](uint32_t at) { return p.keys.data[at]; }) != kHashMissing)
                continue;
            p.keyIndex.insert(key, p.keys.count);
            p.keys.push(key);
            p.keyNodes.push(node);
        }
    }
}

uint32_t pdfNodeOfKey(const PdfWriter& p, uint64_t key) {
    uint32_t found = p.keyIndex.find(key, [&](uint32_t at) { return p.keys.data[at]; });
    return found != kHashMissing ? p.keyNodes.data[found] : kPrSemanticNodeNone;
}

bool pdfKeyTagged(const PdfWriter& p, uint64_t key) {
    return pdfNodeOfKey(p, key) != kPrSemanticNodeNone;
}

PrSemanticNodeDesc pdfWrittenDesc(const PdfWriter& p, PrSemanticNode node) {
    PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(p.semantics, node);
    PrSemanticStructure type = prSemanticNodeStructure(&desc);
    if (type == PrSemanticStructure_H)
        desc.structure = PrSemanticStructure_Hn;
    else if (type == PrSemanticStructure_Note)
        desc.structure = PrSemanticStructure_FENote;
    else if (type == PrSemanticStructure_Quote && holdsList(p, node))
        desc.structure = PrSemanticStructure_BlockQuote;
    return desc;
}

PrPdfReference pdfWriteStructure(PdfWriter& p, PrPdfReference* outline) {
    PdfStructure s{.accessible = true};
    uint32_t nodes = prSemanticTreeNodeCount(p.semantics);
    PrPdfReference root = prPdfWriterReserve(p.file);
    s.holders.resize(nodes);
    s.rowSpans.resizeZeroed(nodes);
    s.columnSpans.resizeZeroed(nodes);
    s.padding.resizeZeroed(nodes);
    planNode(p, s, kPrSemanticRoot, kPrSemanticRoot);
    p.accessible = s.accessible;
    // Each node that holds its content has an element, and the others share their holders' elements.
    s.elements.resize(nodes);
    for (uint32_t i = 0; i < nodes; ++i)
        s.elements.data[i] = s.holders.data[i] == i ? prPdfWriterReserve(p.file) : kPdfNoObject;
    for (uint32_t i = 0; i < nodes; ++i)
        s.elements.data[i] = s.elements.data[s.holders.data[i]];
    s.parents.resize(p.marks.count);
    for (uint32_t i = 0; i < p.marks.count; ++i)
        s.parents.data[i] = kPdfNoObject;
    chainMarks(p, s);
    s.firstMark.resize(nodes);
    for (uint32_t i = 0; i < nodes; ++i)
        s.firstMark.data[i] = kHashMissing;
    findFirstMark(p, s, kPrSemanticRoot);
    // The header cells that cells name, which have IDs.
    s.headed.resize(nodes);
    for (uint32_t i = 0; i < nodes; ++i)
        s.headed.data[i] = false;
    bool identified = false;
    for (uint32_t node = 0; node < nodes; ++node) {
        uint32_t count = 0;
        const PrSemanticNode* headers = prSemanticTreeNodeHeaders(p.semantics, node, &count);
        if (s.holders.data[node] != node)
            continue;
        for (uint32_t i = 0; i < count; ++i) {
            if (s.holders.data[headers[i]] == headers[i]) {
                s.headed.data[headers[i]] = true;
                identified = true;
            }
        }
    }
    p.namespaceObject = prPdfWriterReserve(p.file);
    p.legacyNamespace = prPdfWriterReserve(p.file);
    writeNamespaces(p);
    writeElement(p, s, kPrSemanticRoot, root);
    // The parent tree: for each stream, its elements by marked-content id, and for each annotation, its element.
    PrPdfBuilder* values = p.values;
    const PrPdfValue namespaces[2] = {
        prPdfValueFromReference(p.namespaceObject),
        prPdfValueFromReference(p.legacyNamespace),
    };
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderAddEntry(values, "Type", prPdfValueFromName("StructTreeRoot"));
    prPdfBuilderAddEntry(values, "K", prPdfValueFromReference(s.elements.data[kPrSemanticRoot]));
    prPdfBuilderAddEntry(values, "Namespaces", prPdfValueFromArray(namespaces, 2));
    // The ID tree (ISO 32000-2, 14.7.2), a name tree of one node whose names sort as their nodes do.
    if (identified) {
        prPdfBuilderBeginDictionary(values);
        prPdfBuilderBeginArray(values);
        for (uint32_t node = 0; node < nodes; ++node) {
            if (!s.headed.data[node])
                continue;
            prPdfBuilderAdd(values, headerId(values, node));
            prPdfBuilderAdd(values, prPdfValueFromReference(s.elements.data[node]));
        }
        prPdfBuilderAddEntry(values, "Names", prPdfBuilderEnd(values));
        prPdfBuilderAddEntry(values, "IDTree", prPdfBuilderEnd(values));
    }
    // The marks by their key in the parent tree, in the order that they were drawn.
    RawArray<uint32_t> keyStart;
    RawArray<uint32_t> byKey;
    keyStart.resize(p.nextStructParents + 1);
    for (uint32_t key = 0; key <= p.nextStructParents; ++key)
        keyStart.data[key] = 0;
    for (uint32_t m = 0; m < p.marks.count; ++m)
        keyStart.data[p.marks.data[m].structParents + 1] += 1;
    for (uint32_t key = 0; key < p.nextStructParents; ++key)
        keyStart.data[key + 1] += keyStart.data[key];
    byKey.resize(p.marks.count);
    for (uint32_t m = 0; m < p.marks.count; ++m)
        byKey.data[keyStart.data[p.marks.data[m].structParents]++] = m;
    prPdfBuilderBeginDictionary(values);
    prPdfBuilderBeginArray(values);
    for (uint32_t key = 0; key < p.nextStructParents; ++key) {
        prPdfBuilderAdd(values, prPdfValueFromInteger(key));
        PrPdfReference link = key < s.annotationParents.count ? s.annotationParents.data[key] : kPdfNoObject;
        if (link.number != kPrPdfObjectNone) {
            prPdfBuilderAdd(values, prPdfValueFromReference(link));
            continue;
        }
        prPdfBuilderBeginArray(values);
        uint32_t next = 0;
        // The counting above left each key's start at the start of the next key's marks.
        for (uint32_t at = key != 0 ? keyStart.data[key - 1] : 0; at < keyStart.data[key]; ++at) {
            uint32_t m = byKey.data[at];
            const PdfMark& mark = p.marks.data[m];
            for (; next < mark.mcid; ++next)
                prPdfBuilderAdd(values, prPdfValueNull());
            PrPdfReference parent = s.parents.data[m];
            prPdfBuilderAdd(values,
                parent.number != kPrPdfObjectNone ? prPdfValueFromReference(parent) : prPdfValueNull());
            ++next;
        }
        prPdfBuilderAdd(values, prPdfBuilderEnd(values));
    }
    prPdfBuilderAddEntry(values, "Nums", prPdfBuilderEnd(values));
    prPdfBuilderAddEntry(values, "ParentTree", prPdfBuilderEnd(values));
    prPdfBuilderAddEntry(values, "ParentTreeNextKey", prPdfValueFromInteger(p.nextStructParents));
    pdfWriteDictionary(p, root);
    *outline = writeOutline(p, s);
    s.holders.reset();
    s.elements.reset();
    s.firstMark.reset();
    s.headed.reset();
    s.rowSpans.reset();
    s.columnSpans.reset();
    s.padding.reset();
    s.parents.reset();
    s.annotations.reset();
    s.annotationParents.reset();
    s.keyFirstMark.reset();
    s.nextMark.reset();
    keyStart.reset();
    byKey.reset();
    return root;
}

} // namespace pr_impl

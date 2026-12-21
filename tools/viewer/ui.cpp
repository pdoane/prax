// The viewer's controls in Studio Kit, in a layout tree of their own, which renders over the documents' renders: the
// sidebar, which holds what the panes share, and each pane's strip and the panel that it opens, which hold the pane's
// own.

#include "tools/viewer/ui.h"

#include "pr/app_application.h"
#include "pr/app_display.h"
#include "pr/draw_display.h"
#include "pr/draw_picture.h"
#include "pr/draw_select.h"
#include "pr/font_bundle.h"
#include "pr/font_set.h"
#include "pr/kit.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_choice.h"
#include "pr/kit_collection.h"
#include "pr/kit_input.h"
#include "pr/kit_menu.h"
#include "pr/kit_panel.h"
#include "pr/kit_text.h"
#include "pr/kit_theme.h"
#include "pr/layout_query.h"
#include "pr/layout_scene.h"
#include "pr/layout_tree.h"
#include "pr/text.h"
#include "pr/text_select.h"
#include "pr/ui.h"

#include "tools/harness/harness_resources.h"
#include "tools/viewer/document_tree.h"
#include "tools/viewer/zoom.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace viewer {

using namespace harness;

// The width of the sidebar, in logical pixels.
constexpr float kPanel = 300;

// The height of a pane's strip, the least width of its panel, and the gap between the comparison's panes, in logical
// pixels.
constexpr float kStrip = 32;
constexpr float kPaneDialog = 320;
constexpr float kGap = 8;

// The height of the list of documents, as a share of the window's, and of its rows, in logical pixels.
constexpr float kTreeShare = 0.45f;
constexpr float kTreeRow = 22;

// The width of the panel beside the pane in the semantic view, which lists the tree, in logical pixels.
constexpr float kSemanticPanel = 440;

// A render of a document that the frame shows under the controls.
struct ShownImage {
    PrGpuTexture texture;
    PrRect clip;
    PrRect destination;
    bool nearest;
};

// A highlight over the renders, in logical pixels.
struct Highlight {
    PrRect clip;
    PrRect rect;
};

struct Ui {
    PrGpuDevice* device = nullptr;
    PrFontSet* fonts = nullptr;
    PrTextShaper* shaper = nullptr;
    PrLayoutTree* layout = nullptr;
    PrLayoutCompositor* compositor = nullptr;   // presents the controls' tree
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    PrDrawRenderer* renderer = nullptr;
    PrDrawFrame* frame = nullptr;
    PrDrawDisplay* display = nullptr;
    PrDrawRecorder* recorder = nullptr;
    const PrDrawPicture* PR_NULLABLE picture = nullptr;  // the picture that `frame` last prepared
    PrLayoutPlayer* player = nullptr;                    // plays the compositor's frames of the controls
    bool prepared = false;                               // `frame` holds the last prepare's plan
    std::vector<ShownImage> images;
    std::vector<Highlight> highlights;
    float pixelRatio = 1;
    PrAppColorScheme scheme = PrAppColorScheme_Light;

    // The nodes of the last round: the sidebar, the list of documents, which holds the keyboard unless something else
    // does, and the filter over it; each pane's strip's trigger, which opens its panel, and the box that its render
    // shows in; and the nodes of the documents' area that the pointer passes through to the documents.
    PrLayoutNode sidebar = kPrLayoutNodeNone;
    PrLayoutNode treeView = kPrLayoutNodeNone;
    PrLayoutNode filterField = kPrLayoutNodeNone;
    PrLayoutNode triggers[2] = {};
    PrLayoutNode bodies[2] = {};
    std::vector<PrLayoutNode> documents;
    bool panelOpen = false;         // a pane's panel is open

    // Each pane's semantic tree as the semantic view lists it: its rows and their selection, the outline's reveals that
    // the list scrolled to, the list's node, and whether it lists the tree in this round.
    std::vector<PrKitTreeItem> treeItems[2];
    PrKitSelection treeSelections[2] = {};
    uint64_t revealed[2] = {};
    PrLayoutNode treeLists[2] = {};
    bool treesShown[2] = {};
    uint64_t paneKeys[2] = {};      // the keys of the panes' documents in the controls' semantic tree, or zero
    PrVec2 pointer{};
    bool pressed = false;           // a press that landed on the controls is held

    // The shown collection's documents as a tree, created when the collection is first shown, the collection that the
    // tree holds, and the filter typed over it.
    std::unique_ptr<DocumentTree> tree = nullptr;
    uint32_t treeCollection = 0;
    std::string filter;
    std::vector<PrKitTreeItem> items;   // the tree's rows, as the view takes them

    // The row that the keys move from, and the document that the row last followed.
    PrKitSelection selection{};
    uint32_t cursorDocument = 0;
};

namespace {

// What a round of the controls reads and changes.
struct Round {
    Ui* ui;
    const std::vector<RendererConfig>* configs;
    const Document* document;   // the shown document
    const Resolved* pipelines;  // the panes' pipelines, as they show the document
    const Figures* figures;
    const PaneTree* trees;      // what the panes' panels list of their documents' trees
    Choices* choices;
    float height;
    bool pageKeys;
};

// Returns the row of the tree's node, or the first row if it is not listed.
uint32_t rowOf(const DocumentTree& tree, uint32_t node) {
    const std::vector<TreeRow>& rows = tree.rows();
    for (size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].node == node)
            return uint32_t(i);
    }
    return 0;
}

// Returns text that printf formats.
std::string format(const char* text, ...) PR_PRINTF_FORMAT(1, 2);

std::string format(const char* text, ...) {
    char buffer[256];
    va_list args;
    va_start(args, text);
    std::vsnprintf(buffer, sizeof buffer, text, args);
    va_end(args);
    return buffer;
}

void label(PrKit* kit, PrLayoutNode parent, const std::string& text, PrKitTone tone = PrKitTone_Auto) {
    prKitLabel(kit, parent, {.text = text}, {.role = PrKitTextRole_BodySmall, .tone = tone, .wrap = PrKitWrap_Wrap});
}

// Creates a select of `count` options under `parent`, which `name` names and `chosen` marks. Calls `choose` with the
// index of an option that is activated.
template <typename Name, typename Choose>
void select(PrKit* kit, PrLayoutNode parent, const std::string& shown, uint32_t count, uint32_t chosen, Name name,
        Choose choose) {
    PrLayoutNode node = prKitSelect(kit, parent, {.label = shown}, {.size = PrKitControlSize_Sm});
    PrLayoutNode menu = prKitSelectMenu(kit, node);
    if (menu == kPrLayoutNodeNone)
        return;
    for (uint32_t i = 0; i < count; ++i) {
        std::string text = name(i);
        if (text.empty())
            continue;
        PrKitMenuItem item{.text = text, .checked = i == chosen};
        if (prKitActivated(kit, prKitMenuItem(kit, menu, item, {})))
            choose(i);
    }
}

// Creates a labeled row of the panel, and returns the node that its control goes under.
PrLayoutNode row(PrKit* kit, PrLayoutNode parent, PrStringView name) {
    return prKitInspectorRow(kit, parent, {.label = name}, {});
}

// Creates a row of small buttons, and returns the row.
PrLayoutNode buttonRow(PrKit* kit, PrLayoutNode parent) {
    PrKitBoxStyle style{.direction = PrKitDirection_Row, .align = PrKitAlign_Center, .gap = kPrKitSpace2};
    return prKitBox(kit, parent, {}, style);
}

bool button(PrKit* kit, PrLayoutNode parent, PrStringView text) {
    return prKitActivated(kit, prKitButton(kit, parent, {.text = text}, {.size = PrKitControlSize_Sm}));
}

// Creates the filter and the tree of the collection's documents. A document whose row the keys or a click select is
// shown, and a row's disclosure opens and closes it. The tree shows the chosen document whenever something else chose
// it.
void documentTree(const Round& r, PrLayoutNode parent, const Collection& collection) {
    Ui& ui = *r.ui;
    PrKit* kit = ui.kit;
    Choices& choices = *r.choices;
    DocumentTree& tree = *ui.tree;
    PrLayoutNode field = prKitTextField(kit, parent, {.text = ui.filter, .placeholder = "filter"},
        {.size = PrKitControlSize_Sm});
    ui.filterField = field;
    PrStringView typed{};
    if (prKitTextChanged(kit, field, &typed)) {
        ui.filter.assign(typed.data, typed.size);
        tree.filter(ui.filter);
    }
    bool reveal = choices.documentChanged || ui.cursorDocument != choices.document;
    if (reveal) {
        tree.reveal(choices.document);
        ui.cursorDocument = choices.document;
    }
    uint32_t lead = reveal ? rowOf(tree, tree.nodeOf(choices.document)) : ui.selection.lead;
    const std::vector<TreeRow>& rows = tree.rows();
    if (reveal)
        ui.selection = PrKitSelection{lead, lead};

    ui.items.resize(rows.size());
    for (size_t i = 0; i < rows.size(); ++i) {
        const DocumentTree::Node& node = tree.nodes()[rows[i].node];
        ui.items[i] = PrKitTreeItem{.depth = rows[i].depth, .hasChildren = node.document < 0, .open = node.expanded};
    }
    PrKitTreeView content{.count = uint32_t(rows.size()), .selection = &ui.selection, .items = ui.items.data()};
    float treeHeight = r.height * kTreeShare;
    PrKitListViewStyle style{.rowHeight = kTreeRow, .place = {.height = prKitPx(treeHeight), .flex = PrKitFlex_Fixed}};
    PrLayoutNode view = prKitTreeView(kit, parent, content, style);
    ui.treeView = view;
    if (r.pageKeys && prUiIsFocusWithin(ui.ui, view))
        prUiSetFocus(ui.ui, kPrLayoutNodeNone);
    else if (!r.pageKeys && prUiIsFocused(ui.ui, kPrLayoutNodeNone))
        prUiSetFocus(ui.ui, view);

    auto rowAt = [&](uint32_t i) {
        const DocumentTree::Node& node = tree.nodes()[rows[i].node];
        PrLayoutNode shown =
            prKitTreeRow(kit, view, {.index = i, .item = rows[i].node + 1, .selected = i == ui.selection.lead});
        if (node.document < 0) {
            std::string text = format("%s  (%u)", node.name.c_str(), node.matches);
            prKitRowLabel(kit, shown, {.text = text}, PrKitTone_Auto);
        } else {
            prKitRowLabel(kit, shown, {.text = node.name}, PrKitTone_Auto);
        }
        return shown;
    };
    PrKitRowWindow window = prKitListWindow(kit, view);
    uint32_t end = std::min(window.first + window.count, uint32_t(rows.size()));
    for (uint32_t i = window.first; i < end; ++i)
        rowAt(i);
    // A row that something else chose may lie outside the window, so the view scrolls by its place in the list, with
    // the row in the middle of the view. The next round's window holds it.
    if (reveal) {
        float offset = std::max(float(lead) * kTreeRow - treeHeight / 2, 0.0f);
        prLayoutNodeSetScroll(ui.layout, view, prLayoutScrollVecFromPx(PrDVec2{0, double(offset)}));
    }

    PrKitSelectionEdit edit{};
    if (prKitSelectionEdited(kit, view, &edit) && edit.first < rows.size()) {
        int32_t document = tree.nodes()[rows[edit.first].node].document;
        ui.selection = PrKitSelection{edit.first, edit.first};
        if (document >= 0) {
            choices.document = uint32_t(document);
            ui.cursorDocument = choices.document;
        }
    }
    PrKitTreeFold fold{};
    if (prKitFolded(kit, view, &fold) && fold.row < rows.size())
        tree.setExpanded(rows[fold.row].node, fold.open);

    if (!ui.filter.empty())
        label(kit, parent, format("%u of %zu documents", tree.matching(), collection.documents().size()),
            PrKitTone_Faint);
    else
        label(kit, parent, format("%zu documents", collection.documents().size()), PrKitTone_Faint);
}

// Creates a segment of a segmented control, and returns true if it is activated.
bool segment(PrKit* kit, PrLayoutNode control, PrStringView name, bool selected) {
    return prKitActivated(kit, prKitSegment(kit, control, {.label = name, .selected = selected}));
}

// Creates the control of the media that a pane renders a page for.
void mediaControl(const Round& r, PrLayoutNode parent, PaneChoice& pane) {
    PrKit* kit = r.ui->kit;
    PrLayoutNode media = prKitSegmented(kit, row(kit, parent, "Media"), {}, {.size = PrKitControlSize_Sm});
    if (segment(kit, media, "Screen", pane.media == Media_Screen))
        pane.media = Media_Screen;
    if (segment(kit, media, "Print", pane.media == Media_Print))
        pane.media = Media_Print;
}

// Creates a select of the stages that a pane may choose, by name, which `name` labels and `chosen` names.
template <typename Stage, typename Choose>
void stageSelect(PrKit* kit, PrLayoutNode parent, PrStringView name, const std::vector<Stage>& offered,
        const std::string& chosen, Choose choose) {
    uint32_t index = 0;
    for (uint32_t i = 0; i < uint32_t(offered.size()); ++i) {
        if (offered[i].name == chosen)
            index = i;
    }
    select(kit, row(kit, parent, name), chosen, uint32_t(offered.size()), index,
        [&](uint32_t i) { return offered[i].name; }, [&](uint32_t i) { choose(offered[i].name); });
}

// Creates the controls of a pane's panel: its pipeline's stages, the input where the document has several, each among
// those that the stage before it offers, then where Prax renders, the family of renderers and its variants if it has
// several, where Prax sets text, the shaper and the hinting, and where a page renders or converts for a media, the
// media.
void pipelineControls(const Round& r, PrLayoutNode parent, PaneChoice& pane, const Resolved& pipeline) {
    PrKit* kit = r.ui->kit;
    const Document& document = *r.document;
    const std::vector<RendererConfig>& configs = *r.configs;
    std::vector<std::string> inputs = inputsOf(document);
    if (inputs.size() > 1) {
        select(kit, row(kit, parent, "Input"), inputs[pipeline.input], uint32_t(inputs.size()), pipeline.input,
            [&](uint32_t i) { return inputs[i]; }, [&](uint32_t i) { pane.pipeline.input = inputs[i]; });
    }
    Format format = document.inputs[pipeline.input].source.format;
    stageSelect(kit, parent, "Converter", convertersOf(format), pipeline.converter.name,
        [&](const std::string& chosen) { pane.pipeline.converter = chosen; });
    stageSelect(kit, parent, "Renderer", renderersOf(format, pipeline.converter), pipeline.renderer.name,
        [&](const std::string& chosen) { pane.pipeline.renderer = chosen; });
    if (pipeline.renderer.kind == RendererKind_Prax) {
        const RendererConfig& current = configs[pane.config];
        select(kit, row(kit, parent, "Family"), current.familyName, uint32_t(configs.size()), pane.config, [&](uint32_t b) {
            bool first = b == 0 || configs[b - 1].family != configs[b].family;
            return first ? std::string(configs[b].familyName) : std::string();
        }, [&](uint32_t b) { chooseFamily(pane, configs, configs[b].family); });
        if (nextInFamily(configs, pane.config) != pane.config) {
            select(kit, row(kit, parent, "Variant"), configs[pane.config].name, uint32_t(configs.size()),
                pane.config, [&](uint32_t b) {
                    if (configs[b].family != configs[pane.config].family)
                        return std::string();
                    return std::string(configs[b].name);
                }, [&](uint32_t b) { pane.config = b; });
        }
    }
    if (setsText(pipeline)) {
        const PrBackendInterface* shapers = prTextShaperSelectInterface();
        select(kit, row(kit, parent, "Shaper"), std::string(prBackendName(shapers, pane.text.shaper).data),
            PrTextShaperBackend_Count, pane.text.shaper, [shapers](uint32_t s) {
                return prBackendIsBuilt(shapers, s) ? std::string(prBackendName(shapers, s).data) : std::string();
            }, [&](uint32_t s) { pane.text.shaper = PrTextShaperBackend(s); });
        select(kit, row(kit, parent, "Hinting"), std::string(prFontHintingName(pane.text.hinting).data),
            PrFontHinting_Count, pane.text.hinting,
            [](uint32_t h) { return std::string(prFontHintingName(PrFontHinting(h)).data); },
            [&](uint32_t h) { pane.text.hinting = PrFontHinting(h); });
    }
    if (mediaApplies(pipeline, document))
        mediaControl(r, parent, pane);
}

// Returns the figures of a render in a few words, as a pane's strip shows them.
std::string shortFigures(const Rendered& r) {
    if (r.converting)
        return "converting...";
    if (r.status != PrStatus_Ok) {
        PrStringView status = prStatusName(r.status);
        return format("failed, %.*s", int(status.size), status.data);
    }
    if (r.fps > 0)
        return format("%.1f FPS", r.fps);
    if (r.captured)
        return format("%.2f ms a capture", r.ms);
    return format("%.2f ms", r.ms);
}

// Creates the figures of a render, in full, as a pane's panel shows them.
void renderedText(PrKit* kit, PrLayoutNode parent, const Rendered& r) {
    const char* paced = r.backToBack ? "back to back" : "paced";
    if (r.converting) {
        label(kit, parent, "converting...", PrKitTone_Faint);
        return;
    }
    if (r.status != PrStatus_Ok) {
        PrStringView status = prStatusName(r.status);
        label(kit, parent, format("failed, %.*s", int(status.size), status.data), PrKitTone_Danger);
        return;
    }
    if (!r.captured)
        label(kit, parent, format("%.1f KiB picture, %ux%u", double(r.bytes) / 1024, r.width, r.height));
    if (r.captured && r.fps > 0)
        label(kit, parent, format("%.1f FPS", r.fps));
    else if (r.captured)
        label(kit, parent, format("%.2f ms a capture", r.ms));
    else if (r.fps > 0)
        label(kit, parent, format("%.1f FPS %s, %.2f ms", r.fps, paced, r.ms));
    else
        label(kit, parent, format("%.2f ms %s", r.ms, paced));
    if (!r.captured && r.onGpu)
        label(kit, parent, format("record %.2f, renderer %.2f, GPU %.2f", r.recordMs, r.rendererMs, r.gpuMs),
            PrKitTone_Muted);
    else if (!r.captured)
        label(kit, parent, format("record %.2f, renderer %.2f", r.recordMs, r.rendererMs), PrKitTone_Muted);
    if (r.time >= 0 && r.frame >= 0)
        label(kit, parent, format("at %.3f s, frame %.3f", r.time, r.frame), PrKitTone_Muted);
    else if (r.time >= 0)
        label(kit, parent, format("at %.3f s", r.time), PrKitTone_Muted);
    else if (r.frame >= 0)
        label(kit, parent, format("at frame %.3f", r.frame), PrKitTone_Muted);
}

// Creates what the semantic view lists of pane `index`'s document's semantic tree: the outline of its nodes, which open
// and close and select, filling the panel's height and scrolled to a node that the pointer over the pane revealed, then
// the selected node in full, or why there is no tree.
void semanticsControls(const Round& r, PrLayoutNode parent, uint32_t index) {
    Ui& ui = *r.ui;
    PrKit* kit = ui.kit;
    ui.treesShown[index] = true;
    const PaneTree& pane = r.trees[index];
    if (pane.outline == nullptr || pane.outline->tree() == nullptr) {
        label(kit, parent, pane.absent.empty() ? std::string("no semantic tree yet") : pane.absent, PrKitTone_Muted);
        return;
    }
    SemanticOutline& outline = *pane.outline;
    const PrSemanticTree* tree = outline.tree();
    const std::vector<TreeRow>& rows = outline.rows();
    std::vector<PrKitTreeItem>& items = ui.treeItems[index];
    items.resize(rows.size());
    for (size_t i = 0; i < rows.size(); ++i) {
        PrSemanticNode node = rows[i].node;
        items[i] = PrKitTreeItem{
            .depth = rows[i].depth,
            .hasChildren = outline.hasChildren(node),
            .open = outline.isOpen(node),
        };
    }
    PrKitSelection& selection = ui.treeSelections[index];
    int32_t selectedRow = outline.rowOf(outline.selected());
    bool reveal = ui.revealed[index] != outline.reveals();
    ui.revealed[index] = outline.reveals();
    if (selectedRow >= 0)
        selection = PrKitSelection{uint32_t(selectedRow), uint32_t(selectedRow)};
    else
        selection = PrKitSelection{kPrKitRowNone, kPrKitRowNone};
    PrKitTreeView content{.key = 1, .count = uint32_t(rows.size()), .selection = &selection, .items = items.data()};
    PrKitListViewStyle style{
        .rowHeight = kTreeRow,
        .place = {.width = prKitFill(), .height = prKitFill(), .flex = PrKitFlex_Fill},
    };
    // The list's height at the last layout, which a reveal centers the row in.
    float height = 0;
    if (ui.treeLists[index] != kPrLayoutNodeNone && prLayoutNodeIsValid(ui.layout, ui.treeLists[index]))
        height = prRectHeight(
            prLayoutRectToPx(prLayoutNodeBounds(ui.layout, ui.treeLists[index], PrLayoutCoordinates_Viewport)));
    PrLayoutNode view = prKitTreeView(kit, parent, content, style);
    ui.treeLists[index] = view;
    PrKitRowWindow window = prKitListWindow(kit, view);
    uint32_t end = std::min(window.first + window.count, uint32_t(rows.size()));
    for (uint32_t i = window.first; i < end; ++i) {
        PrSemanticNode node = rows[i].node;
        PrLayoutNode row =
            prKitTreeRow(kit, view, {.index = i, .item = node + 1, .selected = node == outline.selected()});
        prKitRowLabel(kit, row, {.text = semanticLabel(tree, node)}, PrKitTone_Auto);
    }
    // A node that the pointer revealed may lie outside the window, so the view scrolls by its place in the list, with
    // the row in the middle of the view.
    if (reveal && selectedRow >= 0) {
        float offset = std::max(float(selectedRow) * kTreeRow - height / 2, 0.0f);
        prLayoutNodeSetScroll(ui.layout, view, prLayoutScrollVecFromPx(PrDVec2{0, double(offset)}));
    }
    PrKitSelectionEdit edit{};
    if (prKitSelectionEdited(kit, view, &edit) && edit.first < rows.size())
        outline.select(rows[edit.first].node, false);
    PrKitTreeFold fold{};
    if (prKitFolded(kit, view, &fold) && fold.row < rows.size())
        outline.setOpen(rows[fold.row].node, fold.open);

    prKitDivider(kit, parent, {});
    PrSemanticNode selected = outline.selected();
    if (selected == kPrSemanticNodeNone) {
        label(kit, parent, "point at the document, or choose a node", PrKitTone_Faint);
        return;
    }
    PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(tree, selected);
    label(kit, parent, semanticLabel(tree, selected));
    if (desc.description.size != 0)
        label(kit, parent, std::string(desc.description.data, desc.description.size), PrKitTone_Muted);
    std::string actions;
    for (uint32_t bit = 0; bit < 16; ++bit) {
        PrStringView name = prSemanticActionName(PrSemanticActionFlags(desc.actions & (1u << bit)));
        if (name.size != 0)
            actions += (actions.empty() ? "" : " ") + std::string(name.data, name.size);
    }
    if (!actions.empty())
        label(kit, parent, "[" + actions + "]", PrKitTone_Muted);
    // A node without bounds of its own, as a PDF's element, shows where its content does.
    PrRect b = prRectIsEmpty(desc.bounds) ? prSemanticTreeNodeExtent(tree, selected, kPrSemanticPageNone) : desc.bounds;
    if (prRectIsEmpty(b))
        label(kit, parent, "shows nowhere in the viewport", PrKitTone_Faint);
    else
        label(kit, parent, format("at %.1f, %.1f, %.1f by %.1f px of the viewport", double(b.left), double(b.top),
            double(prRectWidth(b)), double(prRectHeight(b))), PrKitTone_Faint);
}

// Creates the strip at the top of pane `index`: the name of its pipeline, which opens the pane's panel, and the figures
// of its render. The panel holds the pane's pipeline and its renderers' settings, then its figures in full. In a flip,
// the strip of the pane that shows says so. The strip takes `flex` along its parent.
void paneStrip(const Round& r, PrLayoutNode parent, uint32_t index, PrKitFlex flex) {
    Ui& ui = *r.ui;
    PrKit* kit = ui.kit;
    Choices& c = *r.choices;
    PaneChoice& pane = c.panes[index];
    const Resolved& pipeline = r.pipelines[index];
    const Rendered& figures = r.figures->panes[index];
    PrKitPanelStyle style{
        .box = {
            .direction = PrKitDirection_Row,
            .align = PrKitAlign_Center,
            .gap = kPrKitSpace3,
            .padding = prKitEdgesXY(kPrKitSpace1, kPrKitSpace3),
            .place = {.width = prKitFill(), .height = prKitPx(kStrip), .flex = flex},
        },
        .background = PrKitBackground_Panel,
        .rules = PrKitRuleFlag_Bottom,
    };
    PrLayoutNode strip = prKitPanel(kit, parent, {.key = index + 1}, style);
    std::string name = pipelineName(*r.document, pipeline);
    if (paneMedia(pane, pipeline, *r.document) == Media_Print)
        name += " (print)";
    PrLayoutNode trigger = prKitSelect(kit, strip, {.key = 1, .label = name}, {.size = PrKitControlSize_Sm});
    if (c.view == View_Compare && c.look == Look_Flip && c.showingSecond == (index == 1))
        label(kit, strip, "shown", PrKitTone_Accent);
    prKitSpacer(kit, strip, {});
    PrKitTone tone = figures.status != PrStatus_Ok ? PrKitTone(PrKitTone_Danger) : PrKitTone(PrKitTone_Muted);
    prKitLabel(kit, strip, {.text = shortFigures(figures)},
        {.role = PrKitTextRole_BodySmall, .tone = tone, .wrap = PrKitWrap_Nowrap});
    ui.triggers[index] = trigger;
    PrLayoutNode popover = prKitPopover(kit, trigger, {}, {.offset = PrVec2{0, 2}, .minWidth = kPaneDialog});
    if (popover == kPrLayoutNodeNone)
        return;
    ui.panelOpen = true;
    PrKitBoxStyle content{.gap = kPrKitSpace2, .padding = prKitEdgesXY(kPrKitSpace3, kPrKitSpace4)};
    PrLayoutNode box = prKitBox(kit, popover, {}, content);
    pipelineControls(r, box, pane, pipeline);
    prKitDivider(kit, box, {});
    label(kit, box, paneName(pane, pipeline, *r.document, *r.configs), PrKitTone_Muted);
    renderedText(kit, box, figures);
}

// Says in pane `index`'s body why its document does not show, if it failed: the reason that its render gives, or its
// status.
void paneFailure(const Round& r, PrLayoutNode body, uint32_t index) {
    const Rendered& figures = r.figures->panes[index];
    if (figures.status == PrStatus_Ok || figures.converting)
        return;
    PrKit* kit = r.ui->kit;
    PrLayoutNode center = prKitBox(kit, body, {.key = 4}, {
        .justify = PrKitJustify_Center,
        .align = PrKitAlign_Center,
        .padding = prKitEdgesXY(kPrKitSpace4, kPrKitSpace4),
        .place = {.width = prKitFill(), .height = prKitFill(), .flex = PrKitFlex_Fill},
    });
    std::string text = figures.reason;
    if (text.empty()) {
        PrStringView status = prStatusName(figures.status);
        text = format("Failed, %.*s.", int(status.size), status.data);
    }
    prKitLabel(kit, center, {.text = text}, {
        .role = PrKitTextRole_Body,
        .tone = PrKitTone_Danger,
        .wrap = PrKitWrap_Wrap,
    });
}

// Declares the box that pane `index`'s document shows in as a document, named for the pane and its pipeline, so that
// the window's semantic tree holds the document's tree below it.
void paneSemantics(const Round& r, PrLayoutNode body, uint32_t index) {
    std::string name = std::string(index == 0 ? "First pane: " : "Second pane: ") +
        pipelineName(*r.document, r.pipelines[index]);
    PrSemanticNodeDesc desc = prSemanticNodeDescDefault(PrSemanticRole_Document);
    desc.name = name;
    prUiSetSemantics(r.ui->ui, body, &desc);
    r.ui->paneKeys[index] = uint64_t(body);
}

// Creates the documents' area: each shown pane's strip over the box that its render shows in. Side by side, the panes
// are beside each other, a gap apart. In the semantic view, the first pane is beside a panel docked at the area's
// right, which lists its document's semantic tree. Otherwise, the strips of the panes are beside each other over one
// box, which the shown pane or the difference fills.
void documentArea(const Round& r, PrLayoutNode parent) {
    Ui& ui = *r.ui;
    PrKit* kit = ui.kit;
    const Choices& c = *r.choices;
    bool compare = c.view == View_Compare;
    uint32_t count = compare ? 2 : 1;
    PrKitPlace fill{.width = prKitFill(), .height = prKitFill(), .flex = PrKitFlex_Fill};
    ui.triggers[0] = ui.triggers[1] = kPrLayoutNodeNone;
    ui.paneKeys[0] = ui.paneKeys[1] = 0;
    ui.documents.clear();
    PrLayoutNode area = prKitBox(kit, parent, {}, {.gap = kPrKitSpace2, .place = fill});
    ui.documents.push_back(area);
    if (c.view == View_Semantic) {
        PrLayoutNode beside = prKitBox(kit, area, {}, {.direction = PrKitDirection_Row, .gap = kGap, .place = fill});
        ui.documents.push_back(beside);
        PrLayoutNode column = prKitBox(kit, beside, {.key = 1}, {.gap = kPrKitSpace2, .place = fill});
        paneStrip(r, column, 0, PrKitFlex_Fixed);
        ui.bodies[0] = ui.bodies[1] = prKitBox(kit, column, {.key = 3}, {.place = fill});
        ui.documents.push_back(column);
        ui.documents.push_back(ui.bodies[0]);
        paneFailure(r, ui.bodies[0], 0);
        paneSemantics(r, ui.bodies[0], 0);
        PrKitPanelStyle docked{
            .box = {
                .gap = kPrKitSpace2,
                .padding = prKitEdgesXY(kPrKitSpace3, kPrKitSpace3),
                .place = {.width = prKitPx(kSemanticPanel), .height = prKitFill(), .flex = PrKitFlex_Fixed},
            },
            .background = PrKitBackground_Panel,
            .rules = PrKitRuleFlag_Left,
        };
        PrLayoutNode tree = prKitPanel(kit, beside, {.key = 2}, docked);
        semanticsControls(r, tree, 0);
        return;
    }
    if (compare && c.look == Look_SideBySide) {
        PrLayoutNode beside = prKitBox(kit, area, {}, {.direction = PrKitDirection_Row, .gap = kGap, .place = fill});
        ui.documents.push_back(beside);
        for (uint32_t i = 0; i < count; ++i) {
            PrLayoutNode column = prKitBox(kit, beside, {.key = i + 1}, {.gap = kPrKitSpace2, .place = fill});
            paneStrip(r, column, i, PrKitFlex_Fixed);
            ui.bodies[i] = prKitBox(kit, column, {.key = 3}, {.place = fill});
            ui.documents.push_back(column);
            ui.documents.push_back(ui.bodies[i]);
            paneFailure(r, ui.bodies[i], i);
            paneSemantics(r, ui.bodies[i], i);
        }
        return;
    }
    PrKitPlace across{.width = prKitFill(), .flex = PrKitFlex_Fixed};
    PrLayoutNode strips = prKitBox(kit, area, {}, {.direction = PrKitDirection_Row, .gap = kGap, .place = across});
    for (uint32_t i = 0; i < count; ++i)
        paneStrip(r, strips, i, PrKitFlex_Fill);
    ui.bodies[0] = ui.bodies[1] = prKitBox(kit, area, {}, {.place = fill});
    ui.documents.push_back(ui.bodies[0]);
    if (!compare || c.look == Look_Flip) {
        paneFailure(r, ui.bodies[0], compare && c.showingSecond ? 1 : 0);
        paneSemantics(r, ui.bodies[0], compare && c.showingSecond ? 1 : 0);
    }
}

// Creates the sidebar's view controls: one render or two, how two compare, the zoom, and the clock.
void viewControls(const Round& r, PrLayoutNode parent) {
    PrKit* kit = r.ui->kit;
    Choices& c = *r.choices;
    PrKitChoiceStyle small{.size = PrKitControlSize_Sm};
    PrLayoutNode view = prKitSegmented(kit, parent, {}, small);
    if (segment(kit, view, "Single", c.view == View_Single))
        c.view = View_Single;
    if (segment(kit, view, "Compare", c.view == View_Compare))
        c.view = View_Compare;
    if (segment(kit, view, "Semantic", c.view == View_Semantic))
        c.view = View_Semantic;
    if (c.view == View_Compare) {
        PrLayoutNode look = prKitSegmented(kit, parent, {}, small);
        if (segment(kit, look, "Side by side", c.look == Look_SideBySide))
            c.look = Look_SideBySide;
        if (segment(kit, look, "Flip", c.look == Look_Flip))
            c.look = Look_Flip;
        if (segment(kit, look, "Difference", c.look == Look_Difference))
            c.look = Look_Difference;
        if (c.look == Look_Flip)
            prKitCheckbox(kit, parent, {.value = &c.showingSecond, .label = "Showing the second"}, small);
    }
    // The zoom commands, as the keys give them.
    PrLayoutNode zoom = buttonRow(kit, parent);
    if (button(kit, zoom, "-"))
        c.zoom = zoomOut(c.zoom);
    label(kit, zoom, format("%.0f%%", double(c.zoom) * 100));
    if (button(kit, zoom, "+"))
        c.zoom = zoomIn(c.zoom);
    if (button(kit, zoom, "Actual size"))
        c.zoom = 1;
    if (button(kit, zoom, "Fit width"))
        c.fitWidth = true;
    prKitCheckbox(kit, parent, {.value = &c.backToBack, .label = "Render back to back"}, small);
    // The clock pauses and steps. Rendering continues either way.
    PrLayoutNode clock = buttonRow(kit, parent);
    if (button(kit, clock, c.playing ? "Pause" : "Play"))
        c.playing = !c.playing;
    if (button(kit, clock, "<")) {
        c.playing = false;
        c.time = std::fmax(c.time - kFrame, 0.0);
    }
    if (button(kit, clock, ">")) {
        c.playing = false;
        c.time += kFrame;
    }
    if (button(kit, clock, "0")) {
        c.playing = false;
        c.time = 0;
    }
    label(kit, clock, format("%.3f s", c.time));
}

// Creates the sidebar's figures of the comparison, and what the keys do.
void figureControls(const Round& r, PrLayoutNode parent) {
    PrKit* kit = r.ui->kit;
    const Choices& c = *r.choices;
    const Figures& figures = *r.figures;
    label(kit, parent, format("window %.1f FPS presented", figures.presented), PrKitTone_Muted);
    if (c.view == View_Compare) {
        if (figures.playing) {
            label(kit, parent, "comparing needs the clock paused: space", PrKitTone_Warning);
        } else if (figures.comparing) {
            label(kit, parent, "comparing...", PrKitTone_Faint);
        } else if (figures.compared) {
            const ImageDifference& d = figures.difference;
            label(kit, parent, format("changed %.3f%%, of content %.3f%%", d.changedRatio * 100, d.contentChangedRatio * 100));
            label(kit, parent, format("mean error %.3f", d.mae));
        }
        prKitDivider(kit, parent, {});
    }
    for (const char* line : {"arrows  tree     [ ]  document", "1-9  renderer    V  variant     T  shaper     P  print",
        "C  compare     F  flip     D  difference     X  swap", "A  semantic tree",
                "Cmd + -  zoom     Cmd 0  actual size", "space  play     , .  frame     Home  start", "Q  quit"})
        label(kit, parent, line, PrKitTone_Faint);
    label(kit, parent, format("B  back to back     H  HDR%s", c.hdr ? " (on)" : ""), PrKitTone_Faint);
}

// Builds a round: the sidebar at the window's left, which holds what the panes share, and the documents' area, where
// each pane's strip and panel hold what is the pane's own.
void build(void* context, PrUi*, const PrUiRound*) {
    const Round& r = *static_cast<const Round*>(context);
    Ui& ui = *r.ui;
    PrKit* kit = ui.kit;
    Choices& choices = *r.choices;
    PrKitBoxStyle shell{
        .direction = PrKitDirection_Row,
        .gap = kGap,
        .padding = prKitEdgesXY(0, 0),
        .place = {.width = prKitFill(), .height = prKitFill()},
    };
    PrLayoutNode root = prKitBox(kit, kPrLayoutNodeNone, {}, shell);
    PrKitPanelStyle panelStyle{
        .box = {
            .overflow = PrKitOverflow_ScrollY,
            .gap = kPrKitSpace3,
            .padding = prKitEdgesXY(kPrKitSpace4, kPrKitSpace4),
            .place = {.width = prKitPx(kPanel), .height = prKitFill(), .flex = PrKitFlex_Fixed},
        },
        .background = PrKitBackground_Panel,
        .rules = PrKitRuleFlag_Right,
    };
    PrLayoutNode panel = prKitPanel(kit, root, {}, panelStyle);
    ui.sidebar = panel;

    const std::vector<Collection>& collections = allCollections();
    select(kit, panel, collections[choices.collection].name, uint32_t(collections.size()), choices.collection,
        [&](uint32_t c) { return collections[c].name; }, [&](uint32_t c) {
            choices.collection = c;
            choices.document = 0;
            // The panes open on the collection's pipelines, and the engine renders and converts the collection's pages
            // for its media, until a pane chooses others.
            for (uint32_t i = 0; i < 2; ++i) {
                choices.panes[i].pipeline = collections[c].panes[i];
                choices.panes[i].media = collections[c].media;
            }
        });
    const Collection& collection = collections[choices.collection];
    if (ui.tree == nullptr || ui.treeCollection != choices.collection) {
        ui.tree = std::make_unique<DocumentTree>(collection.documents());
        ui.tree->filter(ui.filter);
        ui.treeCollection = choices.collection;
        // A new tree shows the chosen document.
        choices.documentChanged = true;
    }
    documentTree(r, panel, collection);
    choices.documentChanged = false;
    label(ui.kit, panel, collection.documents()[choices.document].description, PrKitTone_Muted);
    prKitDivider(kit, panel, {});
    viewControls(r, panel);
    prKitDivider(kit, panel, {});
    figureControls(r, panel);

    ui.panelOpen = false;
    documentArea(r, root);
}

// Returns true if something of the controls lies at `point`, rather than the documents' area.
bool overControls(const Ui& ui, PrVec2 point) {
    PrLayoutNode top = prUiNodeAt(ui.ui, kPrUiViewportMain, point);
    if (top == kPrLayoutNodeNone)
        return false;
    return std::find(ui.documents.begin(), ui.documents.end(), top) == ui.documents.end();
}

// Returns true if the keyboard is with something that takes every key: the filter, a pane's open panel, or what floats
// over the window, as an open menu. A control of the sidebar or a strip, as a select whose menu is closed, leaves the
// keys to the viewer.
bool holdsKeys(const Ui& ui) {
    PrLayoutNode focus = prUiFocus(ui.ui);
    if (focus == kPrLayoutNodeNone || focus == ui.treeView)
        return false;
    if (focus == ui.filterField || ui.panelOpen)
        return true;
    bool inSidebar = prUiIsFocusWithin(ui.ui, ui.sidebar);
    bool inStrip = std::find(ui.triggers, ui.triggers + 2, focus) != ui.triggers + 2;
    return !inSidebar && !inStrip;
}

} // namespace

void chooseFamily(PaneChoice& pane, const std::vector<RendererConfig>& configs, uint32_t family) {
    pane.shown[configs[pane.config].family] = pane.config;
    pane.config = pane.shown[family];
}

std::string paneName(const PaneChoice& pane, const Resolved& pipeline, const Document& document,
        const std::vector<RendererConfig>& configs) {
    std::string name = pipelineName(document, pipeline);
    if (paneMedia(pane, pipeline, document) == Media_Print)
        name += " (print)";
    if (pipeline.renderer.kind == RendererKind_Prax)
        name += std::string(", ") + configs[pane.config].name;
    if (setsText(pipeline)) {
        name += std::string(", ") + prBackendName(prTextShaperSelectInterface(), pane.text.shaper).data + ", " +
            prFontHintingName(pane.text.hinting).data;
    }
    return name;
}

bool mediaApplies(const Resolved& pipeline, const Document& document) {
    bool prax = pipeline.converter.kind == ConverterKind_Prax ||
        (pipeline.converter.kind == ConverterKind_None && pipeline.renderer.kind == RendererKind_Prax);
    return prax && hasMedia(document.inputs[pipeline.input].source.format);
}

Media paneMedia(const PaneChoice& pane, const Resolved& pipeline, const Document& document) {
    return mediaApplies(pipeline, document) ? pane.media : Media_Screen;
}

bool setsText(const Resolved& pipeline) {
    return pipeline.renderer.kind == RendererKind_Prax || pipeline.converter.kind == ConverterKind_Prax;
}

Ui* uiCreate(const PrApp* app, PrGpuDevice* device, PrAppWindow* window) {
    Ui* ui = new Ui{};
    ui->device = device;
    ui->fonts = prFontSetCreate(nullptr);
    PrFontBundle bundle = PrFontBundle_Complete;
    prFontBundleInstall(ui->fonts, programResources(), &bundle, 1);
    ui->shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc tree{.shaper = ui->shaper};
    ui->layout = prLayoutTreeCreate(&tree);
    // The controls' frames record the compositor's frames, on the app's clock, which the frames' times are on.
    PrLayoutCompositorDesc compositor{.clock = prAppClock(app), .canvasFilled = true};
    ui->compositor = prLayoutCompositorCreate(&compositor);
    PrUiDesc uiDesc{.tree = ui->layout, .compositor = ui->compositor};
    ui->ui = prUiCreate(&uiDesc);
    prUiSetWindow(ui->ui, window);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Light, ui->fonts);
    ui->kit = prKitCreate(ui->ui, &theme);
    prDrawRendererCreateForDevice(device, nullptr, &ui->renderer);
    ui->frame = prDrawFrameCreate(ui->renderer);
    ui->recorder = prDrawRecorderCreate();
    ui->player = prLayoutPlayerCreate();
    // The viewer is a Desktop application, whose panels and menus show in windows of their own, which present with the
    // controls' renderer.
    ui->display = prDrawDisplayCreate(device);
    prUiSetRenderer(ui->ui, ui->renderer, ui->display);
    return ui;
}

void uiDestroy(Ui* ui) {
    if (ui == nullptr)
        return;
    // The portals' windows close with the context, before the renderer and the display that they present with.
    prKitDestroy(ui->kit);
    prUiDestroy(ui->ui);
    prLayoutPlayerDestroy(ui->player);
    prDrawFrameDestroy(ui->frame);
    prDrawPictureRelease(ui->picture);
    prDrawRecorderDestroy(ui->recorder);
    prDrawDisplayDestroy(ui->display);
    prDrawRendererDestroy(ui->renderer);
    prLayoutCompositorDestroy(ui->compositor);
    prLayoutTreeDestroy(ui->layout);
    prTextShaperDestroy(ui->shaper);
    prFontSetDestroy(ui->fonts);
    delete ui;
}

bool uiEvent(Ui* ui, const PrAppEvent& event) {
    switch (event.kind) {
        case PrAppEventKind_PointerMove:
        case PrAppEventKind_PointerDown:
        case PrAppEventKind_PointerUp: {
            ui->pointer = event.pointer.position;
            bool over = overControls(*ui, event.pointer.position);
            bool taken = over || ui->pressed;
            if (event.kind == PrAppEventKind_PointerDown)
                ui->pressed = over;
            else if (event.kind == PrAppEventKind_PointerUp)
                ui->pressed = false;
            // The controls see every move, so that their hover follows the pointer out of them, and every press, so
            // that a press elsewhere closes their menus.
            prUiPushEvent(ui->ui, kPrUiViewportMain, &event);
            return taken;
        }
        case PrAppEventKind_Scroll:
            if (!overControls(*ui, ui->pointer))
                return false;
            prUiPushEvent(ui->ui, kPrUiViewportMain, &event);
            return true;
        case PrAppEventKind_KeyDown:
        case PrAppEventKind_KeyUp: {
            if (holdsKeys(*ui)) {
                prUiPushEvent(ui->ui, kPrUiViewportMain, &event);
                return true;
            }
            // The tree takes the arrow and page keys. The rest are the viewer's.
            bool moves = event.keyboard.key == PrAppKey_Up || event.keyboard.key == PrAppKey_Down ||
                event.keyboard.key == PrAppKey_Left ||
                event.keyboard.key == PrAppKey_Right || event.keyboard.key == PrAppKey_PageUp ||
                event.keyboard.key == PrAppKey_PageDown;
            if (moves)
                prUiPushEvent(ui->ui, kPrUiViewportMain, &event);
            return moves;
        }
        case PrAppEventKind_Text:
        case PrAppEventKind_CompositionUpdate:
        case PrAppEventKind_CompositionEnd:
            if (!holdsKeys(*ui))
                return false;
            prUiPushEvent(ui->ui, kPrUiViewportMain, &event);
            return true;
        case PrAppEventKind_Paste:
            prUiPushEvent(ui->ui, kPrUiViewportMain, &event);
            return true;
        default:
            return false;
    }
}

PaneAreas uiLayout(Ui* ui, const PrAppFrame* frame, bool pageKeys, const std::vector<RendererConfig>& configs,
        const Resolved (&pipelines)[2], const Figures& figures, const PaneTree (&trees)[2], Choices& choices) {
    if (frame->preferences.colorScheme != ui->scheme) {
        ui->scheme = frame->preferences.colorScheme;
        PrKitThemeVariant variant =
            ui->scheme == PrAppColorScheme_Dark ? PrKitThemeVariant_Dark : PrKitThemeVariant_Light;
        PrKitTheme theme = prKitThemeStudio(variant, ui->fonts);
        prKitSetTheme(ui->kit, &theme);
    }
    const Document& document = allCollections()[choices.collection].documents()[choices.document];
    Round round{ui, &configs, &document, pipelines, &figures, trees, &choices, frame->extent.y, pageKeys};
    ui->treesShown[0] = ui->treesShown[1] = false;
    PrUiFrameDesc desc = prUiFrameDescFromAppFrame(frame);
    prUiFrame(ui->ui, &desc, build, &round);
    ui->pixelRatio = frame->display.pixelRatio;
    ui->images.clear();
    ui->highlights.clear();
    PaneAreas areas;
    for (uint32_t i = 0; i < 2; ++i) {
        areas.panes[i] = prLayoutRectToPx(prLayoutNodeBounds(ui->layout, ui->bodies[i], PrLayoutCoordinates_Viewport));
        areas.trees[i] = ui->treesShown[i];
        areas.keys[i] = ui->paneKeys[i];
    }
    return areas;
}

void uiSemanticAppend(Ui* ui, PrSemanticTree* tree, PrSemanticNode parent) {
    prUiSemanticAppend(ui->ui, kPrUiViewportMain, tree, parent);
}

bool uiSemanticAct(Ui* ui, uint64_t key, PrSemanticActionFlags action, PrStringView value) {
    return prUiSemanticAct(ui->ui, key, action, value);
}

PrAppOutput uiOutput(const Ui* ui) {
    return prUiOutput(ui->ui);
}

void uiImage(Ui* ui, PrGpuTexture texture, PrRect clip, PrRect destination, bool nearest) {
    ui->images.push_back(ShownImage{texture, clip, destination, nearest});
}

void uiHighlight(Ui* ui, PrRect clip, PrRect rect) {
    ui->highlights.push_back(Highlight{clip, rect});
}

void uiPrepare(Ui* ui, PrGpuCommands* commands, PrUVec2 extent, PrPixelFormat format) {
    PrDrawRecorder* recorder = ui->recorder;
    prDrawRecorderBegin(recorder);
    double ratio = double(ui->pixelRatio);
    prDrawPushTransform(recorder, PrDrawTransform{.affine = PrDAffine2{ratio, 0, 0, ratio, 0, 0}});
    // The renders go first, so that a menu that opens over them covers them.
    for (const ShownImage& image : ui->images) {
        PrUVec2 size = prGpuTextureExtent(ui->device, image.texture);
        PrRect all{0, 0, float(size.x), float(size.y)};
        // The picture holds the texture that wraps the render, which animates as the render is drawn again.
        PrTextureView view = prTextureViewWhole(ui->device, image.texture, PrTextureAlpha_Premultiplied);
        PrTexture* texture = prTextureCreate(ui->device, &view, PrTextureFlag_Animates);
        PrDrawSource source = prDrawSourceTexture(texture, all, 0);
        PrDrawSampling sampling = image.nearest ? PrDrawSampling_Nearest : PrDrawSampling_Linear;
        prDrawPushClip(recorder, PrDrawClip{.geometry = prDrawGeometryRect(image.clip), .edges = PrDrawEdges_Aliased});
        PrDrawBrush brush = prDrawBrushImage(source, image.destination, sampling);
        prDrawShape(recorder, prDrawGeometryRect(image.destination), PrDrawPaint{.brush = &brush});
        prDrawPop(recorder);
        prTextureRelease(texture);
    }
    // A highlight tints what it covers and outlines it, in the accent of the controls.
    for (const Highlight& highlight : ui->highlights) {
        PrDrawClip clip{.geometry = prDrawGeometryRect(highlight.clip), .edges = PrDrawEdges_Aliased};
        prDrawPushClip(recorder, clip);
        prDrawShape(recorder, prDrawGeometryRect(highlight.rect), PrDrawPaint{.color = PR_COLOR16(0.2f, 0.5f, 1, 0.18f)});
        PrDrawStroke stroke = prDrawStrokeDefault();
        stroke.shape.width = 2 / ui->pixelRatio;
        stroke.align = PrDrawStrokeAlign_Inside;
        prDrawShape(recorder, prDrawGeometryRect(highlight.rect),
            PrDrawPaint{.color = PR_COLOR16(0.2f, 0.5f, 1, 1), .stroke = &stroke});
        prDrawPop(recorder);
    }
    prDrawPop(recorder);
    // Draws the controls' scene, which the frame committed, over the renders at the display's pixel ratio.
    PrDrawPlay controls{};
    prLayoutCompositorPlay(ui->compositor, 0, prAffine2Scale(PrVec2{ui->pixelRatio, ui->pixelRatio}), ui->player,
        &controls);
    if (controls.picture != nullptr)
        prDrawEmbed(recorder, controls.picture, PrDVec2{0, 0});
    // The frame names the picture that it last prepared until it prepares again.
    const PrDrawPicture* last = ui->picture;
    ui->picture = prDrawRecorderFinish(recorder);
    PrDrawTarget target{.extent = extent, .format = format, .commands = commands};
    PrDrawPlay play{.picture = ui->picture};
    ui->prepared = prDrawFramePrepare(ui->frame, &play, &target) == PrStatus_Ok;
    prDrawPictureRelease(last);
}

void uiEncode(Ui* ui, PrGpuPass* pass) {
    if (ui->prepared)
        prDrawFrameRender(ui->frame, pass, PrIVec2{0, 0});
}

} // namespace viewer

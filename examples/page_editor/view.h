// The page editor's window: a menu bar and a toolbar, the page's elements as a tree, the page itself on a canvas, and
// an inspector of the selected node, with the command palette over them. Every change that a person makes in it runs
// one of the editor's commands (editor.h), and each command has a way in: the menus hold the commands that take no
// arguments, and the panels' controls run the others.

#pragma once

#include "pr/array.h"
#include "pr/base.h"
#include "pr/geom.h"
#include "pr/kit.h"
#include "pr/kit_collection.h"
#include "pr/string.h"

#include "examples/page_editor/editor.h"

#include <stdint.h>

PR_ASSUME_NONNULL_BEGIN

namespace page_editor {

using namespace pr;

// What the window keeps between rounds.
struct ViewState {
    // The box that the page fills, which shows the page's view by its embed (PrHtmlViewDesc::embed), and where the last
    // layout placed it, in the window's px.
    PrLayoutNode canvas = kPrLayoutNodeNone;
    PrRect canvasBounds{};

    // The tree's rows, by the ids of their nodes, and its cursor.
    Array<PrKitTreeItem> rows;
    Array<uint64_t> rowIds;
    PrKitSelection cursor{};

    // The inspector's field that a person is typing in, by its key, and its text, which runs the field's command as
    // Enter is pressed or focus leaves the field. Selecting another node drops it.
    uint64_t draftKey = 0;
    String draftText;
    uint64_t draftNode = 0;

    // The fields of the inspector's rows that add an attribute or a style property, and insert markup.
    String newName;
    String newValue;
    String newProperty;
    String newPropertyValue;
    String markup;

    String paletteQuery;                    // what the command palette's search holds
};

// Declares a round of the window under `parent`, whose page box embeds the content `embed`.
void viewBuild(PrKit* kit, PrLayoutNode parent, PageEditor& editor, ViewState& view, uint64_t embed);

// Selects the element of the page under `point`, in the window's px, as a press on the canvas does.
void viewSelectAt(PageEditor& editor, const ViewState& view, PrVec2 point);

} // namespace page_editor

PR_ASSUME_NONNULL_END

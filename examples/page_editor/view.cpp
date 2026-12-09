// The page editor's window (view.h).

#include "examples/page_editor/view.h"

#include "pr/count_of.h"
#include "pr/css.h"
#include "pr/css_view.h"
#include "pr/format.h"
#include "pr/json.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_command.h"
#include "pr/kit_input.h"
#include "pr/kit_menu.h"
#include "pr/kit_panel.h"
#include "pr/kit_text.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/raw_string.h"
#include "pr/ui.h"
#include "pr/ui_records.h"

namespace page_editor {

namespace {

// The style properties that the inspector shows, as the element's style attribute declares them.
constexpr PrStringView kStyleProperties[] = {
    "color", "background-color", "font-size", "font-weight", "text-align", "display", "width", "height", "margin",
    "padding", "border", "border-radius",
};

// The arguments of a command, as one JSON object.
struct Args {
    PrJsonWriter* writer = prJsonWriterCreate();
    Args() { prJsonWriterBeginObject(writer); }
    Args(const Args&) = delete;
    Args& operator=(const Args&) = delete;
    ~Args() { prJsonWriterDestroy(writer); }
    Args& id(PrStringView key, uint64_t value) {
        prJsonWriterKey(writer, key);
        prJsonWriterNumber(writer, double(value));
        return *this;
    }
    Args& text(PrStringView key, PrStringView value) {
        prJsonWriterKey(writer, key);
        prJsonWriterString(writer, value);
        return *this;
    }
    PrStringView done() {
        prJsonWriterEndObject(writer);
        return prJsonWriterText(writer);
    }
};

bool isBlank(PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        if (text.data[i] != ' ' && text.data[i] != '\n' && text.data[i] != '\t' && text.data[i] != '\r')
            return false;
    }
    return true;
}

PrStringView textData(PrDomNode* node) {
    if (prDomNodeType(node) != PrDomNodeType_Text)
        return {};
    PrDomCharacterData* text = prDomCharacterDataQuery(prDomNodeAsEventTarget(node));
    return text != nullptr ? prDomCharacterDataData(text) : PrStringView{};
}

// Returns true if the tree shows the node: an element, or a text that is not only white space.
bool shown(PrDomNode* node) {
    if (documentElement(node) != nullptr)
        return true;
    return prDomNodeType(node) == PrDomNodeType_Text && !isBlank(textData(node));
}

bool hasShownChildren(PrDomNode* node) {
    for (PrDomNode* child = prDomNodeFirstChild(node); child != nullptr; child = prDomNodeNextSibling(child)) {
        if (shown(child))
            return true;
    }
    return false;
}

// Appends the rows of `node` and, if it is open, of what is shown under it.
void addRows(PageEditor& editor, ViewState& view, PrDomNode* node, uint32_t depth) {
    uint64_t id = documentId(editor.doc, node);
    bool children = hasShownChildren(node);
    bool open = !editor.closed.contains(id);
    view.rows.push(PrKitTreeItem{.depth = depth, .hasChildren = children, .open = open});
    view.rowIds.push(id);
    if (!children || !open)
        return;
    for (PrDomNode* child = prDomNodeFirstChild(node); child != nullptr; child = prDomNodeNextSibling(child)) {
        if (shown(child))
            addRows(editor, view, child, depth + 1);
    }
}

// Returns how a row shows its node: an element's name, id and classes, or a text in quotes.
String rowLabel(PrDomNode* node) {
    PrDomElement* element = documentElement(node);
    if (element == nullptr) {
        PrStringView text = textData(node);
        String label("\"");
        label.append(text.size > 40 ? PrStringView{text.data, 40} : text);
        label.append(text.size > 40 ? "...\"" : "\"");
        return label;
    }
    String label(documentTagName(node));
    PrStringView id = prDomElementGetAttribute(element, "id");
    if (id.size != 0)
        formatTo(label, "#{}", id);
    PrStringView classes = prDomElementGetAttribute(element, "class");
    if (classes.size != 0)
        formatTo(label, ".{}", classes);
    return label;
}

// A box that outlines what is selected on the canvas, at `rect` in the canvas's px.
PR_NO_PADDING_BEGIN
struct OutlineBox {
    static constexpr PrLayoutGroup kKind = PrLayoutGroup_Box;
    PrRect rect;

    void make(const ViewState&, PrLayoutBoxStyle& box) const {
        box.display = PrLayoutDisplay_Block;
        box.position = PrLayoutPosition_Absolute;
        box.inset[PrRectSide_Left] = prLayoutLengthPx(rect.left);
        box.inset[PrRectSide_Top] = prLayoutLengthPx(rect.top);
        box.width = prLayoutLengthPx(rect.right - rect.left);
        box.height = prLayoutLengthPx(rect.bottom - rect.top);
        for (uint32_t side = 0; side < PrRectSide_Count; ++side)
            box.border[side] = prLayoutUnitFromPx(2);
    }
};

struct OutlineColors {
    static constexpr PrLayoutGroup kKind = PrLayoutGroup_Decoration;
    PrColor color;

    void make(const ViewState&, PrLayoutDecorationStyle& decoration) const {
        for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
            decoration.borderColor[side] = prColor16FromColor(color);
            decoration.borderStyle[side] = PrDrawBorderStyle_Solid;
        }
    }
};
PR_NO_PADDING_END

// A text field of the inspector whose `value` a person edits as a draft, which runs `commit` as Enter is pressed or
// focus leaves the field.
template <typename Commit>
void draftField(PrKit* kit, PrLayoutNode parent, ViewState& view, uint64_t key, PrStringView value, Commit commit) {
    PrUi* ui = kit->ui;
    bool drafting = view.draftKey == key;
    PrLayoutNode field = prKitTextField(kit, parent, {.key = key, .text = drafting ? view.draftText.view() : value}, {});
    PrStringView changed{};
    if (prKitTextChanged(kit, field, &changed)) {
        view.draftKey = key;
        view.draftText = String(changed);
        drafting = true;
    }
    bool enter = prUiKeyPressed(ui, field, PrAppKey_Enter, 0);
    if (drafting && (enter || !prUiIsFocused(ui, field))) {
        String text = move(view.draftText);
        view.draftKey = 0;
        if (!(text == value))
            commit(text.view());
    }
}

// Declares the menu bar, whose items are the commands that take no arguments.
void buildMenus(PrKit* kit, PrLayoutNode parent, PageEditor& editor) {
    Array<EditorMenu> menus = editorMenus();
    PrLayoutNode bar = prKitMenuBar(kit, parent, {});
    for (const EditorMenu& menu : menus) {
        PrLayoutNode title = prKitMenuBarItem(kit, bar, {.text = menu.title});
        PrLayoutNode popover = prKitPopover(kit, title, {}, {});
        if (popover == kPrLayoutNodeNone)
            continue;
        PrLayoutNode list = prKitMenu(kit, popover, {}, {.minWidth = 220});
        for (PrStringView id : menu.items) {
            if (id.size == 0)
                prKitMenuSeparator(kit, list, {});
            else
                prKitRegistryMenuItem(kit, list, editor.commands, editor.keymap, id, {});
        }
    }
}

void buildToolbar(PrKit* kit, PrLayoutNode parent, PageEditor& editor) {
    PrKitBoxStyle row{
        .direction = PrKitDirection_Row,
        .align = PrKitAlign_Center,
        .gap = 6,
        .padding = prKitEdgesXY(6, 10),
    };
    PrLayoutNode bar = prKitBox(kit, parent, {}, row);
    PageDocument& doc = editor.doc;
    PrKitButton undo{.text = "Undo", .icon = PrIconKind_Undo, .disabled = !prUndoHistoryCanUndo(doc.history)};
    if (prKitActivated(kit, prKitButton(kit, bar, undo, {})))
        editorRun(editor, "edit.undo", "");
    PrKitButton redo{.text = "Redo", .icon = PrIconKind_Redo, .disabled = !prUndoHistoryCanRedo(doc.history)};
    if (prKitActivated(kit, prKitButton(kit, bar, redo, {})))
        editorRun(editor, "edit.redo", "");
    PrKitButton save{.text = "Save"};
    if (prKitActivated(kit, prKitButton(kit, bar, save, {.variant = PrKitButtonVariant_Primary})))
        editorRun(editor, "file.save", "");
    String title = doc.path.isEmpty() ? String("Untitled") : String(doc.path);
    if (documentEdited(doc))
        title.append(" (edited)");
    prKitLabel(kit, bar, {.text = title}, {.role = PrKitTextRole_Body, .wrap = PrKitWrap_Clip});
    prKitSpacer(kit, bar, {});
    prKitLabel(kit, bar, {.text = editor.status}, {.role = PrKitTextRole_Meta, .tone = PrKitTone_Muted});
}

void buildTree(PrKit* kit, PrLayoutNode parent, PageEditor& editor, ViewState& view) {
    PrKitPanelStyle panelStyle{.box = {.place = {.width = prKitPx(280), .flex = PrKitFlex_Fixed}}};
    PrLayoutNode panel = prKitPanel(kit, parent, {}, panelStyle);
    prKitPanelHeader(kit, panel, {.title = "Elements"});
    view.rows.clear();
    view.rowIds.clear();
    PrDomElement* root = prDomDocumentElement(documentDom(editor.doc));
    if (root != nullptr)
        addRows(editor, view, prDomElementAsNode(root), 0);
    for (uint32_t i = 0; i < view.rowIds.count(); ++i) {
        if (view.rowIds[i] == editor.selected)
            view.cursor = PrKitSelection{.anchor = i, .lead = i};
    }
    PrKitTreeView content{
        .count = view.rows.count(),
        .selection = &view.cursor,
        .items = view.rows.data(),
        .dragKind = 0x7061676531,
    };
    PrLayoutNode tree = prKitTreeView(kit, panel, content, {.place = {.flex = PrKitFlex_Fill}});
    PrKitRowWindow window = prKitListWindow(kit, tree);
    for (uint32_t i = window.first; i < window.first + window.count && i < view.rowIds.count(); ++i) {
        uint64_t id = view.rowIds[i];
        PrDomNode* node = documentNode(editor.doc, id);
        PrLayoutNode row = prKitTreeRow(kit, tree, {.index = i, .item = id, .selected = editor.selected == id});
        prKitRowLabel(kit, row, {.text = rowLabel(node)}, PrKitTone_Primary);
    }
    PrKitTreeFold fold{};
    if (prKitFolded(kit, tree, &fold) && fold.row < view.rowIds.count()) {
        if (fold.open)
            editor.closed.erase(view.rowIds[fold.row]);
        else
            editor.closed.set(view.rowIds[fold.row], true);
    }
    PrKitSelectionEdit edit{};
    if (prKitSelectionEdited(kit, tree, &edit) && view.cursor.lead < view.rowIds.count())
        editorRun(editor, "page.select", Args().id("node", view.rowIds[view.cursor.lead]).done());
    // A row dropped on another moves its node before it, after it, or into it.
    PrKitTreeDrop drop{};
    if (prKitRowDropped(kit, tree, &drop) && drop.row < view.rowIds.count()) {
        PrDomNode* target = documentNode(editor.doc, view.rowIds[drop.row]);
        PrDomNode* parentNode = target != nullptr ? prDomNodeParentNode(target) : nullptr;
        Args args;
        args.id("node", drop.item);
        if (drop.zone == PrKitDropZone_Inside || parentNode == nullptr) {
            args.id("parent", view.rowIds[drop.row]);
        } else {
            args.id("parent", documentId(editor.doc, parentNode));
            PrDomNode* before = drop.zone == PrKitDropZone_Before ? target : prDomNodeNextSibling(target);
            if (before != nullptr)
                args.id("before", documentId(editor.doc, before));
        }
        editorRun(editor, "page.move", args.done());
    }
}

void buildCanvas(PrKit* kit, PrLayoutNode parent, PageEditor& editor, ViewState& view, uint64_t embed) {
    PrUi* ui = kit->ui;
    PrLayoutTree* tree = prUiTree(ui);
    PrLayoutNode area = prKitStack(kit, parent, {}, {.place = {.flex = PrKitFlex_Fill}});
    view.canvas = prLayoutTreeFrameReplaced(tree, area, prUiLayoutKey(ui, area, 0x70616765), 0);
    prKitPlace(kit, view.canvas, {.flex = PrKitFlex_Fill});
    PrLayoutContent content{.kind = PrLayoutContentKind_Embed, .embed = embed};
    prLayoutTreeFrameSetContent(tree, view.canvas, &content);
    PrSemanticNodeDesc document = prSemanticNodeDescDefault(PrSemanticRole_Document);
    document.name = "Page";
    prUiSetSemantics(ui, view.canvas, &document);
    // The selected node is outlined where the page shows it, a text where its element shows.
    PrDomNode* selected = documentNode(editor.doc, editor.selected);
    if (selected != nullptr && documentElement(selected) == nullptr)
        selected = prDomNodeParentNode(selected);
    PrDomElement* element = selected != nullptr ? documentElement(selected) : nullptr;
    if (element == nullptr || !prDomNodeIsConnected(selected))
        return;
    PrDomRect box = prCssElementGetBoundingClientRect(element);
    PrLayoutNode layer = prKitLayer(kit, area, {}, {});
    PrRect rect{float(box.x) - 1, float(box.y) - 1, float(box.x + box.width) + 1, float(box.y + box.height) + 1};
    PrLayoutStyleIndex style =
        uiStyle(ui, view, OutlineBox{.rect = rect}, OutlineColors{.color = kit->theme.palette.accent});
    prLayoutTreeFrameElement(tree, layer, 1, style);
}

void buildInspector(PrKit* kit, PrLayoutNode parent, PageEditor& editor, ViewState& view) {
    PrKitPanelStyle panelStyle{
        .box = {.gap = 6, .padding = prKitEdgesAll(10), .place = {.width = prKitPx(340), .flex = PrKitFlex_Fixed}},
    };
    PrLayoutNode panel = prKitPanel(kit, parent, {}, panelStyle);
    uint64_t id = editor.selected;
    PrDomNode* node = documentNode(editor.doc, id);
    if (view.draftNode != id) {
        view.draftKey = 0;
        view.draftNode = id;
    }
    if (node == nullptr) {
        prKitPanelHeader(kit, panel, {.title = "Inspector", .meta = "Nothing selected"});
        return;
    }
    PrDomElement* element = documentElement(node);
    prKitPanelHeader(kit, panel, {
        .title = element != nullptr ? documentTagName(node) : PrStringView{"text"},
        .meta = format("#{}", id),
    });
    uint64_t key = id << 8;

    // The text: a text node's, or an element's whose children are no elements.
    bool textOnly = element == nullptr || !hasShownChildren(node) || (prDomNodeFirstChild(node) != nullptr &&
        prDomNodeNextSibling(prDomNodeFirstChild(node)) == nullptr && documentElement(prDomNodeFirstChild(node)) == nullptr);
    if (textOnly) {
        String text = String::adopt(prDomNodeTextContent(node));
        PrLayoutNode row = prKitInspectorRow(kit, panel, {.key = key + 1, .label = "Text"}, {});
        draftField(kit, row, view, key + 1, text, [&](PrStringView value) {
            editorRun(editor, "page.setText", Args().id("node", id).text("text", value).done());
        });
    }
    if (element == nullptr)
        return;

    PrLayoutNode attributesGroup = prKitInspectorGroup(kit, panel, {.key = key + 12, .name = "Attributes"});
    if (attributesGroup != kPrLayoutNodeNone) {
        for (uint32_t i = 0; i < prDomElementAttributeCount(element); ++i) {
            PrDomAttr* attr = prDomElementAttributeAt(element, i);
            String name = String::adopt(prDomAttrName(attr));
            if (name == "style")
                continue;
            String value(prDomAttrValue(attr));
            uint64_t field = key + 16 + i;
            PrLayoutNode row = prKitInspectorRow(kit, attributesGroup, {.key = field, .label = name}, {.mono = true});
            draftField(kit, row, view, field, value, [&](PrStringView text) {
                editorRun(editor, "page.setAttribute",
                    Args().id("node", id).text("name", name).text("value", text).done());
            });
            PrKitButton remove{.key = field + 64, .icon = PrIconKind_Close};
            if (prKitActivated(kit, prKitButton(kit, row, remove, {.variant = PrKitButtonVariant_Ghost})))
                editorRun(editor, "page.setAttribute", Args().id("node", id).text("name", name).done());
        }
        PrLayoutNode add = prKitBox(kit, attributesGroup, {}, {.direction = PrKitDirection_Row, .gap = 6});
        PrLayoutNode nameField = prKitTextField(kit, add, {.key = key + 2, .text = view.newName, .placeholder = "name"}, {});
        PrStringView changed{};
        if (prKitTextChanged(kit, nameField, &changed))
            view.newName = String(changed);
        PrLayoutNode valueField = prKitTextField(kit, add, {.key = key + 3, .text = view.newValue, .placeholder = "value"}, {});
        if (prKitTextChanged(kit, valueField, &changed))
            view.newValue = String(changed);
        if (prKitActivated(kit,
                prKitButton(kit, add, {.key = key + 4, .text = "Add", .disabled = view.newName.isEmpty()}, {})) &&
                editorRun(editor, "page.setAttribute",
                    Args().id("node", id).text("name", view.newName).text("value", view.newValue).done())) {
            view.newName.clear();
            view.newValue.clear();
        }
    }

    PrLayoutNode styleGroup = prKitInspectorGroup(kit, panel, {.key = key + 13, .name = "Style"});
    if (styleGroup != kPrLayoutNodeNone) {
        PrStringView changed{};
        PrCssStyleDeclaration* style = prCssStylePropertiesAsCssStyleDeclaration(prCssElementStyle(element));
        for (uint32_t i = 0; i < countOf(kStyleProperties); ++i) {
            PrStringView property = kStyleProperties[i];
            PrCssDeclarationName name{};
            String value;
            if (prCssStyleDeclarationNameFromText(style, property, &name)) {
                value = String::adopt(prCssStyleDeclarationGetPropertyValue(style, &name));
                prRawStringReset(&name.author);
            }
            uint64_t field = key + 128 + i;
            PrLayoutNode row = prKitInspectorRow(kit, styleGroup, {.key = field, .label = property}, {.mono = true});
            draftField(kit, row, view, field, value, [&](PrStringView text) {
                editorRun(editor, "page.setStyle",
                    Args().id("node", id).text("property", property).text("value", text).done());
            });
        }

        // Any other property of the style.
        PrLayoutNode addStyle = prKitBox(kit, styleGroup, {}, {.direction = PrKitDirection_Row, .gap = 6});
        PrLayoutNode propertyField =
            prKitTextField(kit, addStyle, {.key = key + 9, .text = view.newProperty, .placeholder = "property"}, {});
        if (prKitTextChanged(kit, propertyField, &changed))
            view.newProperty = String(changed);
        PrLayoutNode propertyValueField =
            prKitTextField(kit, addStyle, {.key = key + 10, .text = view.newPropertyValue, .placeholder = "value"}, {});
        if (prKitTextChanged(kit, propertyValueField, &changed))
            view.newPropertyValue = String(changed);
        PrKitButton setStyle{.key = key + 11, .text = "Set", .disabled = view.newProperty.isEmpty()};
        Args styleArgs;
        styleArgs.id("node", id).text("property", view.newProperty).text("value", view.newPropertyValue);
        if (prKitActivated(kit, prKitButton(kit, addStyle, setStyle, {})) &&
                editorRun(editor, "page.setStyle", styleArgs.done())) {
            view.newProperty.clear();
            view.newPropertyValue.clear();
        }
    }

    PrLayoutNode markupGroup = prKitInspectorGroup(kit, panel, {.key = key + 14, .name = "Custom HTML"});
    if (markupGroup != kPrLayoutNodeNone) {
        PrStringView changed{};
        PrLayoutNode markupField =
            prKitTextField(kit, markupGroup, {.key = key + 5, .text = view.markup, .placeholder = "<p>Markup</p>"}, {});
        if (prKitTextChanged(kit, markupField, &changed))
            view.markup = String(changed);
        PrLayoutNode actions = prKitBox(kit, markupGroup, {}, {.direction = PrKitDirection_Row, .gap = 6});
        bool empty = view.markup.isEmpty();
        if (prKitActivated(kit, prKitButton(kit, actions, {.key = key + 6, .text = "Inside", .disabled = empty}, {})) &&
                editorRun(editor, "page.insert", Args().id("parent", id).text("html", view.markup).done()))
            view.markup.clear();
        PrDomNode* parentNode = prDomNodeParentNode(node);
        PrDomNode* next = prDomNodeNextSibling(node);
        bool canAfter = !empty && parentNode != nullptr && documentElement(parentNode) != nullptr;
        if (prKitActivated(kit, prKitButton(kit, actions, {.key = key + 7, .text = "After", .disabled = !canAfter}, {}))) {
            Args args;
            args.id("parent", documentId(editor.doc, parentNode)).text("html", view.markup);
            if (next != nullptr)
                args.id("before", documentId(editor.doc, next));
            if (editorRun(editor, "page.insert", args.done()))
                view.markup.clear();
        }
    }

    // The node itself goes, with what it holds.
    PrLayoutNode end = prKitBox(kit, panel, {}, {.direction = PrKitDirection_Row});
    prKitSpacer(kit, end, {});
    PrKitButton remove{.key = key + 8, .text = "Delete", .icon = PrIconKind_Trash};
    if (prKitActivated(kit, prKitButton(kit, end, remove, {.variant = PrKitButtonVariant_Danger})))
        editorRun(editor, "page.delete", "");
}

} // namespace

void viewBuild(PrKit* kit, PrLayoutNode parent, PageEditor& editor, ViewState& view, uint64_t embed) {
    PrLayoutNode column =
        prKitBox(kit, parent, {}, {.direction = PrKitDirection_Column, .place = {.flex = PrKitFlex_Fill}});
    buildMenus(kit, column, editor);
    buildToolbar(kit, column, editor);
    PrLayoutNode row = prKitBox(kit, column, {}, {.direction = PrKitDirection_Row, .place = {.flex = PrKitFlex_Fill}});
    buildTree(kit, row, editor, view);
    buildCanvas(kit, row, editor, view, embed);
    buildInspector(kit, row, editor, view);
    // The command palette, over everything, lists every command that runs without arguments.
    if (editor.paletteRequested) {
        prKitSetOpen(kit, column, true);
        editor.paletteRequested = false;
    }
    PrLayoutNode palette = prKitRegistryPalette(kit, column, editor.commands, editor.keymap, view.paletteQuery);
    PrStringView query{};
    if (palette == kPrLayoutNodeNone)
        view.paletteQuery.clear();
    else if (prKitTextChanged(kit, palette, &query))
        view.paletteQuery = String(query);
}

void viewSelectAt(PageEditor& editor, const ViewState& view, PrVec2 point) {
    PrDomDocument* document = documentDom(editor.doc);
    PrDomElement* hit = prCssDocumentElementFromPoint(document, double(point.x - view.canvasBounds.left),
        double(point.y - view.canvasBounds.top));
    if (hit != nullptr)
        editorRun(editor, "page.select", Args().id("node", documentId(editor.doc, prDomElementAsNode(hit))).done());
}

} // namespace page_editor

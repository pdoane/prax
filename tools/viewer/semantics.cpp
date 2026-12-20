#include "tools/viewer/semantics.h"

#include "pr/hash.h"

#include <utility>

namespace viewer {

namespace {

// The most characters of a node's text that its label shows.
constexpr size_t kLabelText = 48;

// Returns `text` with each run of white space as one space, and without white space at its ends.
std::string collapsed(std::string_view text) {
    std::string out;
    bool space = false;
    for (char c : text) {
        if (c == ' ' || c == '\n' || c == '\t' || c == '\r') {
            space = !out.empty();
            continue;
        }
        if (space)
            out += ' ';
        space = false;
        out += c;
    }
    return out;
}

// Returns `text` cut to at most kLabelText bytes, at the start of a UTF-8 character, with an ellipsis if it was cut.
std::string shortened(std::string text) {
    if (text.size() <= kLabelText)
        return text;
    size_t end = kLabelText;
    while (end > 0 && (uint8_t(text[end]) & 0xc0) == 0x80)
        --end;
    text.resize(end);
    return text + "…";
}

std::string_view view(PrStringView text) {
    return std::string_view(text.data, text.size);
}

} // namespace

std::string semanticLabel(const PrSemanticTree* tree, PrSemanticNode node) {
    PrSemanticNodeDesc desc = prSemanticTreeNodeDesc(tree, node);
    std::string label(view(prSemanticRoleName(desc.role)));
    if (desc.level != 0)
        label += " " + std::to_string(desc.level);
    if (desc.name.size != 0)
        label += " \"" + shortened(collapsed(view(desc.name))) + "\"";
    if (desc.value.size != 0)
        label += " = " + shortened(collapsed(view(desc.value)));
    std::string states;
    for (uint32_t bit = 0; bit < 32; ++bit) {
        PrStringView name = prSemanticStateName(desc.states & (1u << bit));
        if (name.size == 0)
            continue;
        states += states.empty() ? "" : " ";
        states += view(name);
    }
    if (!states.empty())
        label += " {" + states + "}";
    if (desc.name.size == 0) {
        std::string text;
        uint32_t count = prSemanticTreeItemCount(tree, node);
        for (uint32_t i = 0; i < count && text.size() <= kLabelText; ++i) {
            PrSemanticItem item = prSemanticTreeItem(tree, node, i);
            if (item.node == kPrSemanticNodeNone)
                text += view(item.text);
        }
        text = collapsed(text);
        if (!text.empty())
            label += " \"" + shortened(std::move(text)) + "\"";
    }
    return label;
}

void SemanticOutline::show(SourceSemantics semantics) {
    bool same = semantics.tree != nullptr && semantics.tree == semantics_.tree && semantics.owned == nullptr &&
        prSemanticTreeRevision(semantics.tree) == revision_;
    semantics_ = std::move(semantics);
    if (same)
        return;
    revision_ = semantics_.tree != nullptr ? prSemanticTreeRevision(semantics_.tree) : 0;
    const PrSemanticTree* tree = semantics_.tree;
    ids_.clear();
    childNodes_.clear();
    selected_ = kPrSemanticNodeNone;
    if (tree == nullptr) {
        rows_.clear();
        return;
    }
    // A node's parent comes before it, so its identity is known when the node's is made.
    uint32_t count = prSemanticTreeNodeCount(tree);
    ids_.assign(count, 0);
    childNodes_.assign(count, 0);
    ids_[kPrSemanticRoot] = 1;
    for (PrSemanticNode node = 0; node < count; ++node) {
        uint32_t items = prSemanticTreeItemCount(tree, node);
        for (uint32_t i = 0; i < items; ++i) {
            PrSemanticItem item = prSemanticTreeItem(tree, node, i);
            if (item.node == kPrSemanticNodeNone)
                continue;
            childNodes_[node] = 1;
            uint64_t key = prSemanticTreeNodeDesc(tree, item.node).key;
            ids_[item.node] = key != 0 ? key : prHashMixKeys(ids_[node], i + 1);
        }
    }
    if (!opened_) {
        open_.insert(ids_[kPrSemanticRoot]);
        uint32_t items = prSemanticTreeItemCount(tree, kPrSemanticRoot);
        for (uint32_t i = 0; i < items; ++i) {
            PrSemanticItem item = prSemanticTreeItem(tree, kPrSemanticRoot, i);
            if (item.node != kPrSemanticNodeNone)
                open_.insert(ids_[item.node]);
        }
        opened_ = true;
    }
    for (PrSemanticNode node = 0; node < count && selectedId_ != 0; ++node) {
        if (ids_[node] == selectedId_)
            selected_ = node;
    }
    relist();
}

void SemanticOutline::clear() {
    show(SourceSemantics{});
    open_.clear();
    opened_ = false;
    selectedId_ = 0;
}

bool SemanticOutline::hasChildren(PrSemanticNode node) const {
    return node < childNodes_.size() && childNodes_[node] != 0;
}

bool SemanticOutline::isOpen(PrSemanticNode node) const {
    return node < ids_.size() && open_.count(identity(node)) != 0;
}

void SemanticOutline::setOpen(PrSemanticNode node, bool open) {
    if (node >= ids_.size())
        return;
    if (open)
        open_.insert(identity(node));
    else
        open_.erase(identity(node));
    relist();
}

int32_t SemanticOutline::rowOf(PrSemanticNode node) const {
    for (size_t i = 0; i < rows_.size(); ++i) {
        if (rows_[i].node == node)
            return int32_t(i);
    }
    return -1;
}

void SemanticOutline::select(PrSemanticNode node, bool reveal) {
    if (semantics_.tree == nullptr || node >= ids_.size()) {
        selected_ = kPrSemanticNodeNone;
        selectedId_ = 0;
        return;
    }
    selected_ = node;
    selectedId_ = identity(node);
    if (!reveal)
        return;
    for (PrSemanticNode above = prSemanticTreeNodeParent(semantics_.tree, node); above != kPrSemanticNodeNone;
            above = prSemanticTreeNodeParent(semantics_.tree, above))
        open_.insert(identity(above));
    relist();
    ++reveals_;
}

PrSemanticNode SemanticOutline::selectAt(PrVec2 point) {
    PrSemanticNode node = semantics_.nodeAt(point);
    // The root is the whole document, which no row lists.
    if (node == kPrSemanticRoot)
        node = kPrSemanticNodeNone;
    if (node != selected_)
        select(node, true);
    return node;
}

void SemanticOutline::relist() {
    rows_.clear();
    if (semantics_.tree != nullptr)
        list(kPrSemanticRoot, 0);
}

void SemanticOutline::list(PrSemanticNode node, uint32_t depth) {
    if (node != kPrSemanticRoot && !isOpen(node))
        return;
    uint32_t items = prSemanticTreeItemCount(semantics_.tree, node);
    for (uint32_t i = 0; i < items; ++i) {
        PrSemanticItem item = prSemanticTreeItem(semantics_.tree, node, i);
        if (item.node == kPrSemanticNodeNone)
            continue;
        rows_.push_back(TreeRow{item.node, depth});
        list(item.node, depth + 1);
    }
}

} // namespace viewer

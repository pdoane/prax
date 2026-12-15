// A pane's document's semantic tree as the semantic view lists it: an outline of the tree's nodes, which open and
// close, with one node selected, which the pane highlights. The outline keeps which nodes are open and which is
// selected across new trees of the same document, as its page changes, by the keys of the nodes, which are the
// document's nodes.

#pragma once

#include "pr/semantic.h"

#include "tools/viewer/document_tree.h"
#include "tools/viewer/documents.h"

#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

PR_ASSUME_NONNULL_BEGIN

namespace viewer {

// Returns how a row of the outline describes a node: its role and level, its name in quotes, = and its value, and its
// states in braces, then, for a node that its content does not name, the start of the text of its own keys in quotes.
std::string semanticLabel(const PrSemanticTree* tree, PrSemanticNode node);

// The outline of a pane's document's semantic tree, as the semantic view lists it.
class SemanticOutline {
public:
    // Shows `semantics`, or no tree if it has none, keeping the nodes that were open and the node that was selected in
    // the tree before, where the new tree has them. The first tree shown opens its root's children. A shared tree that
    // has not changed since it was last shown keeps its rows, and takes the new placement of its pages.
    void show(SourceSemantics semantics);

    // Shows no tree, and forgets which nodes were open and which was selected, as for another document.
    void clear();

    // Returns the tree, or null if none is shown, and where it shows.
    const PrSemanticTree* PR_NULLABLE tree() const { return semantics_.tree; }
    const SourceSemantics& semantics() const { return semantics_; }

    // Returns the rows listed: the root's children, and each node whose parent is open and listed. A row's node is a
    // node of the tree, and its depth is under the root's children.
    const std::vector<TreeRow>& rows() const { return rows_; }

    // Returns true if a node has children that are nodes, and if it is open.
    bool hasChildren(PrSemanticNode node) const;
    bool isOpen(PrSemanticNode node) const;

    // Opens or closes a node.
    void setOpen(PrSemanticNode node, bool open);

    // Returns the row of a node, or -1 if it is not listed.
    int32_t rowOf(PrSemanticNode node) const;

    // Returns the selected node, or kPrSemanticNodeNone.
    PrSemanticNode selected() const { return selected_; }

    // Selects a node, or none. With `reveal`, opens the node's ancestors, so that it is listed, and counts a reveal
    // (reveals), so that the list scrolls to it.
    void select(PrSemanticNode node, bool reveal);

    // Selects the deepest node that shows at `point` of the viewport, and reveals it (SourceSemantics::nodeAt). Returns
    // the node, or kPrSemanticNodeNone, which selects nothing.
    PrSemanticNode selectAt(PrVec2 point);

    // Returns the number of reveals, which changes when a selection asks the list to scroll to it.
    uint64_t reveals() const { return reveals_; }

private:
    uint64_t identity(PrSemanticNode node) const { return ids_[node]; }
    void relist();
    void list(PrSemanticNode node, uint32_t depth);

    SourceSemantics semantics_;
    uint64_t revision_ = 0;                 // of the tree that the rows list
    std::vector<uint64_t> ids_;             // by node: its key, or for a node without one, its place under its parent
    std::vector<uint8_t> childNodes_;       // by node: true if it has children that are nodes
    std::unordered_set<uint64_t> open_;     // the identities of the open nodes
    bool opened_ = false;                   // a tree has been shown since the last clear
    PrSemanticNode selected_ = kPrSemanticNodeNone;
    uint64_t selectedId_ = 0;
    uint64_t reveals_ = 0;
    std::vector<TreeRow> rows_;
};

} // namespace viewer

PR_ASSUME_NONNULL_END

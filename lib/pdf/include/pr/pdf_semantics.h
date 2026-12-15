// The semantics of a PDF (pdf-aam-1.0): a paged semantic tree (pr/semantic.h) of what the document means, which
// accessibility and automation read, and which a viewer that embeds the document's pages places where they show.
//
// pdf-aam - https://www.w3.org/TR/pdf-aam-1.0/
//
// The tree's root is the document, named by its title: the dc:title of its XMP metadata (ISO 32000-2, 14.3.2), as
// PDF/UA names a document, or else its information dictionary's Title; and in its language, its Document element's Lang
// or else the catalog's.
//
// A tagged PDF's tree is its structure tree (ISO 32000-2, 14.7 and 14.8), read from the tree's dictionaries alone, so
// that the structure is there at once, however many pages the document has. A structure tree root that holds one
// Document element holds the document itself, which the tree's root is; any other Document is a generic node. Each
// element's type is resolved to a standard type through the role map of its namespace (14.7.4; 14.7.2's RoleMap for PDF
// 1.7's), and maps to a role as pdf-aam maps it; an element of a type that maps to none keeps its own name of its type
// with a generic role. Artifacts are left out, and so is the structure below a Private element, whose content it holds
// itself. An element's attributes give what a reader needs beyond its content: its Alt its name, its ActualText its
// replacement text, its E its expansion, its Lang its language, its T its title; a table's Summary its description; a
// cell's Scope, RowSpan, ColSpan and Headers; a list's ListNumbering, which makes a description list of labels and
// bodies; and the bounding box of its layout attributes its bounds. A heading of a level, Hn, has its level, and H the
// level that its nesting in sections gives. A link leads where its annotations do: to a URI, or within the document to
// a page and a position on it, or a named destination resolved to one, keeping the name. A form field's widget gives
// its role, its name and its state. The document's outline follows the content, as a navigation of links to the
// outline's destinations.
//
// A sequence of marked content is a key of the tree (prPdfMarkKey) on its page, which the structure places in reading
// order, the same order that the text's geometry reads a tagged page in (pr/pdf_text.h). Its text and its bounds are
// the text's: they fill in when the tree reads the page (prSemanticTreeReadPage), which interprets the page's content
// once for the text and the tree. An annotation is a key of its own, (its object << 32) | 0xffffffff, whose bounds are
// its rectangle, known before its page is read.
//
// An untagged PDF's tree is its pages: a region for each page, named by its number, which holds a paragraph for each of
// the page's blocks of text, and a link for each of its link annotations, as the page is read. Each line of a block is
// a key, the node of the text's geometry that is the line.
//
// Bounds and positions are in the page's space (prPdfPageTransform), the page's px of the tree. The tree numbers pages
// from 1, so that its page n is the document's page of index n - 1.

#pragma once

#include "pr/base.h"
#include "pr/pdf_text.h"
#include "pr/semantic.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The semantics of a document, whose pages its text reads. One thread at a time uses it, and the text outlives it.
typedef struct PrPdfSemantics PrPdfSemantics;

// Creates the semantics of the document of `text`: its tree, with its structure and none of its pages read.
PrPdfSemantics* prPdfSemanticsCreate(PrPdfText* text);
void prPdfSemanticsDestroy(PrPdfSemantics* PR_NULLABLE semantics);

// Returns the tree, which reads its pages through the document's text as they are asked for, and is valid while the
// semantics is.
PrSemanticTree* prPdfSemanticsTree(PrPdfSemantics* semantics);

// Returns true if the tree is the document's structure tree, false if the document is not tagged and the tree is its
// pages.
bool prPdfSemanticsTagged(const PrPdfSemantics* semantics);

// The key of the annotation that is object `object`.
static inline uint64_t prPdfAnnotationKey(uint32_t object) {
    return ((uint64_t)object << 32) | 0xffffffffu;
}

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

// The PDF writer's structure: the join of the pages' marks to the semantic tree, as the structure tree, its parent
// tree, the links' annotations and the outline (ISO 32000-2, 14.7 and 12.3.3).

#pragma once

#include "pr/semantic.h"

#include "draw_writer/backends/pdf/src/draw_writer_pdf_writer.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Collects the keys that the structure names, and the node of each.
void pdfIndexKeys(PdfWriter& p);

// Returns the structure's node for `key`, or kPrSemanticNodeNone, and whether the structure names `key`.
uint32_t pdfNodeOfKey(const PdfWriter& p, uint64_t key);
bool pdfKeyTagged(const PdfWriter& p, uint64_t key);

// Returns the node as the writer writes it: of its own structure type, except the two that PDF/UA-2 does not allow (ISO
// 14289-2, 8.2.5.12 and 8.2.5.14). H is written as the Hn of the level that its producer gave it, and PDF 1.7's Note as
// PDF 2.0's FENote, which replaced it, both of which readers take for the same roles. An inline quotation that holds a
// list, which ISO/TS 32005 lets block-level structure hold and not a Quote (Table 5), is written as a block quotation.
PrSemanticNodeDesc pdfWrittenDesc(const PdfWriter& p, PrSemanticNode node);

// Writes the structure tree, its parent tree, the links' annotations and the outline, and decides whether the structure
// gives what PDF/UA requires of its producer (PdfWriter::accessible). Returns the structure tree root's object, and the
// outline's through `outline`, or kPdfNoObject for none.
PrPdfReference pdfWriteStructure(PdfWriter& p, PrPdfReference* outline);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

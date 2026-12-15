// PDF content streams (ISO 32000-2, 7.8.2 and 8.2): the operators that end their operations, and the syntax of their
// operations, read and written. A content stream is a sequence of operations, each its operands followed by its
// operator, and its operands are values of the same syntax as a file's objects (pr/pdf.h). The reader lexes a stream
// into the same tokens, and finds each operator by its name.

#pragma once

#include "pr/base.h"
#include "pr/pdf.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Operators

// The operators of content streams (ISO 32000-2, Table A.1), and None for a keyword that is no operator. They are in
// the byte order of their names, so that a name finds its operator by a binary search. An asterisk in a name is Star,
// and a quotation mark is Quote.
enum {
    PrPdfOperator_None,
    PrPdfOperator_DoubleQuote,      // ": set the spacing, move to the next line and show text
    PrPdfOperator_Quote,            // ': move to the next line and show text
    PrPdfOperator_B,                // fill and stroke the path, nonzero winding
    PrPdfOperator_BStar,            // fill and stroke the path, even-odd
    PrPdfOperator_BDC,              // begin a marked-content sequence with a property list
    PrPdfOperator_BI,               // begin an inline image
    PrPdfOperator_BMC,              // begin a marked-content sequence
    PrPdfOperator_BT,               // begin a text object
    PrPdfOperator_BX,               // begin a compatibility section
    PrPdfOperator_CS,               // set the stroking color space
    PrPdfOperator_DP,               // a marked-content point with a property list
    PrPdfOperator_Do,               // paint an external object
    PrPdfOperator_EI,               // end an inline image
    PrPdfOperator_EMC,              // end a marked-content sequence
    PrPdfOperator_ET,               // end a text object
    PrPdfOperator_EX,               // end a compatibility section
    PrPdfOperator_F,                // fill the path, nonzero winding, as f
    PrPdfOperator_G,                // set the stroking gray
    PrPdfOperator_ID,               // begin an inline image's data
    PrPdfOperator_J,                // set the line cap
    PrPdfOperator_K,                // set the stroking CMYK color
    PrPdfOperator_M,                // set the miter limit
    PrPdfOperator_MP,               // a marked-content point
    PrPdfOperator_Q,                // restore the graphics state
    PrPdfOperator_RG,               // set the stroking RGB color
    PrPdfOperator_S,                // stroke the path
    PrPdfOperator_SC,               // set the stroking color
    PrPdfOperator_SCN,              // set the stroking color, a pattern's among them
    PrPdfOperator_TStar,            // move to the start of the next line
    PrPdfOperator_TD,               // move the text position and set the leading
    PrPdfOperator_TJ,               // show text, with each glyph's position adjusted
    PrPdfOperator_TL,               // set the leading
    PrPdfOperator_Tc,               // set the character spacing
    PrPdfOperator_Td,               // move the text position
    PrPdfOperator_Tf,               // set the font and its size
    PrPdfOperator_Tj,               // show text
    PrPdfOperator_Tm,               // set the text matrix and the text line matrix
    PrPdfOperator_Tr,               // set the text rendering mode
    PrPdfOperator_Ts,               // set the text rise
    PrPdfOperator_Tw,               // set the word spacing
    PrPdfOperator_Tz,               // set the horizontal scaling
    PrPdfOperator_W,                // clip to the path, nonzero winding
    PrPdfOperator_WStar,            // clip to the path, even-odd
    PrPdfOperator_b,                // close, fill and stroke the path, nonzero winding
    PrPdfOperator_bStar,            // close, fill and stroke the path, even-odd
    PrPdfOperator_c,                // append a cubic Bézier curve
    PrPdfOperator_cm,               // concatenate a matrix to the current transformation matrix
    PrPdfOperator_cs,               // set the nonstroking color space
    PrPdfOperator_d,                // set the line dash pattern
    PrPdfOperator_d0,               // set a Type 3 glyph's width
    PrPdfOperator_d1,               // set a Type 3 glyph's width and bounding box
    PrPdfOperator_f,                // fill the path, nonzero winding
    PrPdfOperator_fStar,            // fill the path, even-odd
    PrPdfOperator_g,                // set the nonstroking gray
    PrPdfOperator_gs,               // set parameters from a graphics state parameter dictionary
    PrPdfOperator_h,                // close the subpath
    PrPdfOperator_i,                // set the flatness tolerance
    PrPdfOperator_j,                // set the line join
    PrPdfOperator_k,                // set the nonstroking CMYK color
    PrPdfOperator_l,                // append a line
    PrPdfOperator_m,                // begin a subpath
    PrPdfOperator_n,                // end the path without filling or stroking it
    PrPdfOperator_q,                // save the graphics state
    PrPdfOperator_re,               // append a rectangle
    PrPdfOperator_rg,               // set the nonstroking RGB color
    PrPdfOperator_ri,               // set the color rendering intent
    PrPdfOperator_s,                // close and stroke the path
    PrPdfOperator_sc,               // set the nonstroking color
    PrPdfOperator_scn,              // set the nonstroking color, a pattern's among them
    PrPdfOperator_sh,               // paint a shading
    PrPdfOperator_v,                // append a cubic Bézier curve whose first control is the current point
    PrPdfOperator_w,                // set the line width
    PrPdfOperator_y,                // append a cubic Bézier curve whose second control is its end
    PrPdfOperator_Count,
};
typedef uint8_t PrPdfOperator;

// Returns the name of `op`, as a content stream spells it, or the null view for PrPdfOperator_None.
PrStringView prPdfOperatorName(PrPdfOperator op);

// Returns the operator that `name` names, or PrPdfOperator_None.
PrPdfOperator prPdfOperatorFromName(PrStringView name);

// ---------------------------------------------------------------------------------------------------------------------
// Reading

// Reads the operations of content, one at a time. A reader is used by one thread at a time.
typedef struct PrPdfContentReader PrPdfContentReader;

// One operation. Its operands, its keyword and an inline image's dictionary are valid until the next read.
//
// An inline image (ISO 32000-2, 8.9.7) is one operation, BI, whose operands are empty: its dictionary holds the entries
// between BI and ID as they are written, abbreviations included, and its data is the bytes between ID and EI.
typedef struct PrPdfOperation {
    PrPdfOperator op;                       // None for a keyword that names no operator
    bool damaged;                           // the syntax broke since the operation before, and was recovered
    PrStringView keyword;                   // the operator as written
    const PrPdfValue* PR_NULLABLE operands;
    uint32_t operandCount;
    uint64_t offset;                        // where the keyword starts in the content
    PrPdfValue image;                       // BI: the inline image's dictionary
    PrByteView imageData;                   // BI: the inline image's data
} PrPdfOperation;

// Creates a reader of `content`, which must outlive it.
PrPdfContentReader* prPdfContentReaderCreate(PrByteView content);

// Frees the reader.
void prPdfContentReaderDestroy(PrPdfContentReader* PR_NULLABLE reader);

// Reads the next operation into `*out`. Returns false at the end of the content, where operands that no operator
// follows are dropped.
//
// Damaged syntax is recovered and marked on the operation that follows it: a token that begins no value is skipped, and
// an inline image without EI runs to the end of the content. An inline image's data ends where its /L or /Length says.
// Without either, data that no filter encodes ends after the bytes that its dictionary describes, and any other data
// ends at the first EI that white space surrounds and that the content's syntax follows.
bool prPdfContentReaderNext(PrPdfContentReader* reader, PrPdfOperation* out);

// ---------------------------------------------------------------------------------------------------------------------
// Writing

// Append an operation to the content stream `content`: each of its operands, then its operator. A token is separated
// from the one before it only where the two would otherwise read as one, so that an operand that starts with a
// delimiter follows what precedes it directly. An operator ends its line.

// Appends a number: an integer if it is whole, and otherwise the shortest decimal that reads back as it, as
// prPdfValueFromNumber chooses. A number that is not finite is 0.
void prPdfContentWriteNumber(PrTextBuffer* content, double number);

// Appends a name, as prPdfValueWrite writes it.
void prPdfContentWriteName(PrTextBuffer* content, PrStringView name);

// Appends `value`, which is not a stream and holds none, as prPdfValueWrite writes it but separated as tokens of a
// content stream are.
void prPdfContentWriteValue(PrTextBuffer* content, const PrPdfValue* value);

// Appends `op`, which is not None, and a line feed.
void prPdfContentWriteOperator(PrTextBuffer* content, PrPdfOperator op);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END

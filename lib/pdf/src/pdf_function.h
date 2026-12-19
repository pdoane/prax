// PDF functions (ISO 32000-2, 7.10): sampled, exponential interpolation, stitching and PostScript calculator functions,
// parsed once into an arena and evaluated many times.

#pragma once

#include "pr/arena.h"
#include "pr/base.h"
#include "pr/draw_filter.h"
#include "pr/pdf.h"
#include "pr/pdf_file.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The most inputs and outputs that a function has. A function with more is damaged.
constexpr uint32_t kPdfFunctionMaxInputs = 8;
constexpr uint32_t kPdfFunctionMaxOutputs = 32;

// A function, as pdf_function.cpp defines it.
struct PdfFunction;

// Parses the function that `value` is, or an array of functions of one input and one output each, whose outputs are the
// array's function's outputs in order, as a shading's /Function may be (8.7.4.5). Its storage is `arena`, which must
// outlive it. Returns null for a value that is no function, or a function that is damaged: one whose entries are
// missing or inconsistent, or whose program does not parse. A sampled function whose data is short reads zeros past its
// end.
const PdfFunction* PR_NULLABLE pdfFunctionCreate(PrPdfFile* file, const PrPdfValue& value, Arena& arena);

// The numbers of inputs and outputs of `function`.
uint32_t pdfFunctionInputs(const PdfFunction& function);
uint32_t pdfFunctionOutputs(const PdfFunction& function);

// Evaluates `function` at `inputs`, one for each of its inputs, which are clipped to its domain, and writes one value
// for each of its outputs to `outputs`, clipped to its range. A PostScript calculator program that fails as it runs, as
// by overflowing its stack or dividing by zero, or that leaves too few numbers, writes the bottom of its range. One
// that leaves more values than outputs, an error (7.10.5.3), gives the values on top.
void pdfFunctionEvaluate(const PdfFunction& function, const float* inputs, float* outputs);

// The number of samples of a function that a transfer of draw filters is sampled at, where it cannot map the function
// exactly: one at each value of an 8-bit component, at which the transfer is then exact.
constexpr uint32_t kPdfFunctionTransferSamples = 256;

// Writes the transfer of a draw filter's channel (PrDrawTransfer) that maps a value in [0, 1] as output `output` of
// `function`, of one input, maps it, clamped to [0, 1], as transfer functions are (10.5, 11.6.5.1). The transfer is
// exact where the function's form allows: an exponential function within its domain and range is Linear or Gamma, and a
// sampled function over [0, 1] whose samples lie within its range is a Table of its samples. Any other function is a
// Table of kPdfFunctionTransferSamples samples. The table's values live in `arena`.
void pdfFunctionTransfer(const PdfFunction& function, uint32_t output, Arena& arena, PrDrawTransfer* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END

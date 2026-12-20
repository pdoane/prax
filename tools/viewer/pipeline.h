// The stages of a pane's pipeline, and what a document offers at each: one of its inputs (Input); a converter that the
// input's format allows; and a renderer that the converter's output format allows (documents.h).
//
// Prax converts every format that it draws into PDF or SVG, by drawing it into a draw writer (convert), and the
// system's browser prints the formats that it prints into a PDF. Prax renders every format. The system's browser shows
// HTML, SVG, PDF and images, and the Lottie players play an animation in it. What a stage offers depends only on the
// format that it takes, so a document's inputs of a format offer alike. Each input, converter and renderer has a name
// that is unique among those that a stage offers, by which a pane chooses it.

#pragma once

#include "tools/viewer/documents.h"

#include <string>
#include <string_view>
#include <vector>

PR_ASSUME_NONNULL_BEGIN

namespace viewer {

// What turns a stage into a file of another format.
enum {
    ConverterKind_None,           // nothing: the stage is the input itself
    ConverterKind_Prax,           // Prax draws the input into a draw writer
    ConverterKind_Browser,        // the system's browser prints the input's page
};
typedef uint8_t ConverterKind;

// A converter, as a stage offers it.
struct Converter {
    ConverterKind kind = ConverterKind_None;
    std::string name = "None";          // "None", "Prax → PDF", "Prax → PDF/A", "Prax → SVG" or "Browser → PDF"
    Format output = Format_Html;        // the format of the file that it writes; for None, the input's format
    bool archival = false;              // Prax writes the file for archiving (PrDrawWriterOptions::archival)
};

// What draws a stage.
enum {
    RendererKind_Prax,            // the engine, in the pane's configuration of its renderers
    RendererKind_Browser,         // the system's browser
    RendererKind_Player,          // a Lottie player in the browser
};
typedef uint8_t RendererKind;

// A renderer, as a stage offers it.
struct Renderer {
    RendererKind kind = RendererKind_Prax;
    std::string name = "Prax";                  // "Prax", "Browser", "lottie-web", "Skottie" or "dotLottie"
    const char* PR_NULLABLE player = nullptr;   // Player: its page in tools/suite/lottie
};

// A pipeline as a pane shows it for a document: each stage one that the document offers.
struct Resolved {
    uint32_t input = 0;                 // the index of the document's input
    Converter converter;
    Renderer renderer;
};

// Returns the names of the document's inputs, in order.
std::vector<std::string> inputsOf(const Document& document);

// Returns the converters that an input of `format` offers, None first: Prax's into PDF and into SVG for every format,
// and the browser's into PDF for a format that it prints, HTML and SVG.
std::vector<Converter> convertersOf(Format format);

// Returns the renderers that an input of `format` converted by `converter` offers, Prax first: the system's browser for
// a format that it shows (browserShows), and the Lottie players that are fetched for an animation.
std::vector<Renderer> renderersOf(Format format, const Converter& converter);

// Returns true if `name` names the stage called `offered`: they are the same as file names (fileNameOf).
bool names(std::string_view name, const std::string& offered);

// Returns the pipeline that a pane shows for the document: each stage of `wanted` that the document offers, or else the
// stage of `fallback`, the pipeline that the collection opens the pane with, or else the first that it offers. Each
// stage is chosen among those that the stages before it offer.
Resolved resolve(const Document& document, const Pipeline& wanted, const Pipeline& fallback);

// Returns the URL that the system's browser loads for a renderer that renders in it, `stage` being what it renders: the
// browser's page of the stage (browserUrl), or a player's page that plays the animation. Prax has none.
std::string rendererUrl(const Renderer& renderer, const Source& stage);

// Returns the pipeline's name, as the panes show it: its stages, such as "Prax → PDF → Prax", with the name of its
// input first where the document has more than one, as "PDFium pages → Prax".
std::string pipelineName(const Document& document, const Resolved& pipeline);

// Reads a pipeline as the command line names it: its stages by name (fileNameOf), separated by slashes, as
// `[input/][converter/]renderer`, such as `prax-pdf/prax`, `reference/prax` or `browser-pdf/prax`. The input is the
// name of one of the document's inputs, and the converter one of `none`, `prax-pdf`, `prax-svg` and `browser-pdf`, so
// that two stages are an input and a renderer unless the first is a converter. An input left out is the document's
// first, and a converter left out is None. Returns false for text of no stages or of more than three, or of three whose
// second is not a converter.
bool parsePipeline(std::string_view text, Pipeline* out);

} // namespace viewer

PR_ASSUME_NONNULL_END

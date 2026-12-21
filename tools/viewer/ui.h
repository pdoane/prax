// The viewer's controls, in Studio Kit. The sidebar beside the documents holds what the panes share: the collection,
// the list of documents and the document's description, the view and how a comparison looks, the zoom, the clock and
// the comparison's figures. Each pane holds its own: a strip at its top shows its pipeline's name and its figures, and
// the name opens the pane's panel, anchored to the strip, which chooses the pane's pipeline and its renderers' settings
// and shows its figures in full. The panel closes on Escape and on a press outside it. The semantic view docks a panel
// beside the first pane that lists the semantic tree of its document, whose selected node the pane highlights, and
// which the pointer over the pane selects.

#pragma once

#include "pr/app.h"
#include "pr/geom.h"
#include "pr/gpu.h"
#include "pr/pixels.h"
#include "pr/status.h"

#include "tools/harness/compare.h"
#include "tools/harness/draw_renderers.h"
#include "tools/viewer/documents.h"
#include "tools/viewer/pipeline.h"
#include "tools/viewer/semantics.h"

#include <string>
#include <vector>

PR_ASSUME_NONNULL_BEGIN

namespace viewer {

using namespace harness;

// What the documents' area shows: the first pane alone, both panes compared, or the first pane beside its document's
// semantic tree, which the pointer over the pane selects in and whose selection the pane highlights.
enum { View_Single, View_Compare, View_Semantic };
typedef uint8_t View;

// The clock's rate in frames per second, and one step of the clock in seconds.
constexpr double kFrameRate = 60;
constexpr double kFrame = 1.0 / kFrameRate;

// How the comparison view shows its two renders.
enum { Look_SideBySide, Look_Flip, Look_Difference };
typedef uint8_t Look;

// What a pane shows: a pipeline, and how Prax takes part in it.
struct PaneChoice {
    // The pipeline as chosen, by name, which shows as what the shown document offers (resolve).
    Pipeline pipeline;

    // Prax's renderer configuration, where Prax renders, and the text renderers and the media where Prax renders or
    // converts, so that a pane loads its own copy of what it shows. The media applies to a page (paneMedia).
    uint32_t config = 0;
    TextBackends text{};
    Media media = Media_Screen;

    // For each family of renderers, the renderer that the pane last showed from it.
    std::vector<uint32_t> shown;
};

// What the viewer shows. The controls and the keys change it.
struct Choices {
    uint32_t collection = 0;
    uint32_t document = 0;

    // The panes, which are alike. The single and semantic views show the first. Comparison shows the first on the left
    // and the second on the right, or flips between them, or shows their difference. The keys that choose Prax's
    // renderers choose the first's.
    PaneChoice panes[2];

    View view = View_Single;
    Look look = Look_SideBySide;
    bool showingSecond = false;     // Flip: true if the second pane shows

    // The page zoom: logical pixels per CSS pixel, which the zoom commands alone change. 1 is the actual size.
    float zoom = 1;
    bool fitWidth = false;          // true once asked to zoom the first pane's document to the pane's width

    PrVec2 scroll{0, 0};            // how far the panes' documents are scrolled, in CSS pixels
    bool documentChanged = false;   // true if a key moved to another document, so that the list scrolls to it
    double time = 0;                // seconds on the clock that the document draws at
    bool playing = true;            // true if the document's clock runs

    // True if the panes render back to back, as fast as the device allows, to measure. Otherwise, the display paces
    // them, one render for each refresh.
    bool backToBack = false;

    // True if the viewer presents in half floats, so that colors past SDR white and past sRGB's gamut show on a display
    // that can show them.
    bool hdr = false;
};

// The figures of one render of a document.
struct Rendered {
    uint64_t bytes = 0;         // of the picture that the document recorded
    double recordMs = 0;        // recording the document into the picture
    uint32_t width = 0;         // target pixels
    uint32_t height = 0;

    // The whole frame on its source's thread: recording, rendering and completion on the GPU.
    double ms = 0;

    double rendererMs = 0;      // the part of `ms` the renderer spent on the CPU: preparing and encoding, or rendering
    double gpuMs = 0;           // the part of `ms` that the GPU spent executing
    bool onGpu = false;         // true if the renderer renders on the GPU

    // How the render ended: PrStatus_Ok, or the status of the render, or of the load or conversion before it, that
    // failed, and why, which the pane says in place of the document, or empty to say no more than the status.
    PrStatus status = PrStatus_Ok;
    std::string reason;
    bool converting = false;    // true while the conversion before the render runs, so that nothing renders yet

    // The frames per second of the source that the window presents: the new renders of a pane that the viewer's frames
    // take, as of the browser's captures while the clock stands, or while the browser's page plays live, the rate that
    // the page reports, or else that of its rendering updates. Zero once the source has not changed for a second.
    double fps = 0;

    // The time that the render shows, in seconds, and the document's frame at that time. Each is negative if unknown,
    // as for a page that plays on its own.
    double time = 0;
    double frame = -1;

    // Set for the system's browser rather than a renderer: `ms` is a capture's round trip, and there is no recording,
    // renderer or GPU time.
    bool captured = false;

    // True if the render was one of renders back to back, false if the display paced it. Paced renders find the device
    // idle between them, at lower clocks, so their times are longer than those of renders back to back.
    bool backToBack = false;
};

// The figures that the controls show: each pane's and, in comparison, how the panes differ.
struct Figures {
    Rendered panes[2];
    bool compared = false;      // true if the difference is of the renders shown
    bool comparing = false;     // true while a difference of the shown renders is being computed
    bool playing = false;       // true if the clock runs, so that the renders are not compared
    ImageDifference difference{};

    // The frames per second that the window presents, each of which shows the panes' latest renders.
    double presented = 0;
};

// The controls and what they draw with.
struct Ui;

// Shows the family's renderer in the pane, in the configuration that the pane last showed, and remembers the current
// family's configuration.
void chooseFamily(PaneChoice& pane, const std::vector<RendererConfig>& configs, uint32_t family);

// Returns the pane's name: its pipeline (pipelineName), with Prax's configuration where Prax renders, and "(print)"
// where a page renders or converts for print media.
std::string paneName(const PaneChoice& pane, const Resolved& pipeline, const Document& document,
    const std::vector<RendererConfig>& configs);

// Returns true if the pane's choice of media applies to its pipeline: Prax renders the input itself, or converts it,
// and the input is a page with a media (hasMedia). The browser and its prints have their own.
bool mediaApplies(const Resolved& pipeline, const Document& document);

// Returns the media that the pane's pipeline renders or converts the document's page for: the pane's choice where it
// applies (mediaApplies), and otherwise the screen.
Media paneMedia(const PaneChoice& pane, const Resolved& pipeline, const Document& document);

// Returns true if Prax sets the text of the pane's pipeline: it renders, or it converts.
bool setsText(const Resolved& pipeline);

// Creates controls drawn on the device, a device of prGpuDeviceCreate, which renders them into the frame over the
// documents, in `window`, a window of `app`, whose clipboard they use. They run on the app's clock (prAppClock).
Ui* uiCreate(const PrApp* app, PrGpuDevice* device, PrAppWindow* window);

// Destroys the controls.
void uiDestroy(Ui* ui);

// Passes an input to the controls. Returns true if they take it, so that nothing else acts on it. The pointer is theirs
// over them and while a press on them is held. The keys are theirs while the filter, a pane's panel or a menu has
// focus, and the keys that move in the list of documents are always theirs. A page that holds the keyboard is sent its
// keys without passing them here.
bool uiEvent(Ui* ui, const PrAppEvent& event);

// Where the panes' documents show, in logical pixels, under their strips. Side by side, each pane has its own
// rectangle; otherwise both are the one rectangle that the shown pane, or the difference, fills.
//
// `trees` is true for a pane whose semantic tree the semantic view lists, which the pane keeps current. `keys` are the
// keys of the nodes of the controls' semantic tree that stand for the panes' documents, or zero for a pane that shows
// none.
struct PaneAreas {
    PrRect panes[2] = {};
    bool trees[2] = {};
    uint64_t keys[2] = {};
};

// What the semantic view lists of a pane's document's semantic tree: the outline of the tree, or, while the outline
// shows none, why the pane has none.
struct PaneTree {
    SemanticOutline* PR_NULLABLE outline = nullptr;
    std::string absent;
};

// Lays out the controls for the frame, and applies what they changed to `choices`. `pageKeys` is true while a page
// holds the keyboard, so that the controls give up focus. `pipelines` are the panes' pipelines as they show the shown
// document, and `trees` what their panels list of their documents' trees. Returns where the panes' documents show.
PaneAreas uiLayout(Ui* ui, const PrAppFrame* frame, bool pageKeys, const std::vector<RendererConfig>& configs,
    const Resolved (&pipelines)[2], const Figures& figures, const PaneTree (&trees)[2], Choices& choices);

// Appends the controls' semantic tree, with bounds in the window's logical pixels, to the children of `parent`
// (prUiSemanticAppend), and has the node of the controls that `key` names do `action` (prUiSemanticAct).
void uiSemanticAppend(Ui* ui, PrSemanticTree* tree, PrSemanticNode parent);
bool uiSemanticAct(Ui* ui, uint64_t key, PrSemanticActionFlags action, PrStringView value);

// The cursor that the controls show at the pointer.
PrAppOutput uiOutput(const Ui* ui);

// Draws the texture into the frame at `destination`, clipped to `clip`, under the controls laid out last. Both
// rectangles are in logical pixels. If `nearest` is true, the texture is sampled by nearest texel, and zoomed pixels
// show as squares. The device scales the texture as it draws the frame. The texture is in the accesses of shader reads
// while the frame draws it.
void uiImage(Ui* ui, PrGpuTexture texture, PrRect clip, PrRect destination, bool nearest);

// Draws a highlight of `rect` into the frame, clipped to `clip`, over the textures and under the controls, as the node
// of a document's semantic tree that the semantic view selected shows. Both rectangles are in logical pixels.
void uiHighlight(Ui* ui, PrRect clip, PrRect rect);

// Prepares the images and controls of the frame's layout, for a frame of `extent` target pixels in `format`. This comes
// before the pass that uiEncode draws in.
void uiPrepare(Ui* ui, PrGpuCommands* commands, PrUVec2 extent, PrPixelFormat format);

// Draws what uiPrepare prepared into `pass`, which is open over the frame.
void uiEncode(Ui* ui, PrGpuPass* pass);

} // namespace viewer

PR_ASSUME_NONNULL_END

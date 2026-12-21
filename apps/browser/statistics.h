// The frames' statistics: what made the window render each frame, and the figures that the statistics panel and --stats
// show, as a table of rows.

#pragma once

#include "pr/array.h"
#include "pr/base.h"
#include "pr/draw_renderer.h"
#include "pr/kit.h"
#include "pr/string.h"

#include <stdint.h>

PR_ASSUME_NONNULL_BEGIN

namespace browser {

using namespace pr;

// What asked the window for a frame. A frame that several causes asked for counts under each of them.
enum {
    FrameCause_Input,           // an event of the window's input
    FrameCause_Commit,          // the page committed a scene, or removed an embedded one
    FrameCause_Scroll,          // the page's scroll offsets changed
    FrameCause_Animation,       // a composited animation ran, or the page asked for its next frame
    FrameCause_Image,           // an image arrived, or the next picture of an image that plays was due
    FrameCause_Chrome,          // the chrome asked for another frame, or its tabs changed
    FrameCause_Tab,             // the page's thread published what changed of a tab, such as its title
    FrameCause_Window,          // the window's extent, its display or the user's preferences changed
    FrameCause_Statistics,      // the statistics' refresh once a second
    FrameCause_Other,           // none of these: the window ran the frame for a reason of its own
    FrameCause_Count,
};
typedef uint8_t FrameCause;

// A set of causes, one bit for each FrameCause.
typedef uint32_t FrameCauses;

// Returns the bit of `cause` in a set of causes.
inline FrameCauses frameCauseBit(FrameCause cause) {
    return FrameCauses(1) << cause;
}

// The averages of the frames' figures over a second.
struct FrameAverages {
    double framesPerSecond = 0;

    // Milliseconds per rendered frame on the window's thread: in its frames, those that skipped included, and handling
    // its input between them. Both delay the frames, which the thread runs in turn.
    double cpu = 0;
    double events = 0;

    double wait = 0;                // milliseconds per frame waiting for the swap chain before the frame
    double gpu = 0;                 // milliseconds per frame on the GPU
};

// The figures that the statistics show, as one second ended.
struct FrameFigures {
    // The number of frames that the window's frame handler ran until then, and of those that rendered. The handler runs
    // a frame that renders nothing if the frame would show what the window shows.
    uint64_t handled = 0;
    uint64_t rendered = 0;

    FrameAverages averages;         // over the frames that the window rendered
    double longestEvent = 0;        // milliseconds that the window's thread took to handle one event, the most

    // The frames of the second by each cause that asked for them, whether they rendered or not, and those that the
    // window skipped because nothing that they draw had changed.
    uint32_t causes[FrameCause_Count] = {};     // by FrameCause
    uint32_t skipped = 0;

    // The work that the renderer prepared for the second's last frame of the page, or of the chrome if no page showed,
    // and the pixels of the target that it drew into.
    PrDrawStats draw{};
    uint64_t pixels = 0;
};

// A row of a part of the statistics: a short label and its values, each formatted with its unit.
struct StatsRow {
    String label;
    Array<String> values;
};

// A part of the statistics: a heading, the headers of its columns of values, which may be empty, and its rows. A row
// whose counts are zero is left out.
struct StatsPart {
    String heading;
    Array<String> columns;
    Array<StatsRow> rows;
};

// Returns the name of a frame's cause in lowercase, such as "input".
PrStringView frameCauseName(FrameCause cause);

// Returns the parts of the statistics of `figures`, in the order that they show: the frame, the frames by cause, the
// layers by cause and the pipelines. A part with no rows is left out.
Array<StatsPart> statsParts(const FrameFigures& figures);

// Returns the parts as one line of `part.label=value` pairs, with the values of a row joined by a slash, such as
// `layers.opacity=7/0.05×`. The labels' spaces become hyphens.
String statsLine(const Array<StatsPart>& parts);

// Creates the statistics panel under `parent`: an opaque panel that shows each part as a table under its heading.
// Labels are in the left column, and each value column is right-aligned under its header, in monospaced digits.
PrLayoutNode statsPanel(PrKit* kit, PrLayoutNode parent, const Array<StatsPart>& parts);

} // namespace browser

PR_ASSUME_NONNULL_END

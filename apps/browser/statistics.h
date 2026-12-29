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

// The averages of the frames' figures over a second, each over what it counts.
struct FrameAverages {
    double framesPerSecond = 0;

    // Milliseconds per rendered frame on the window's thread: its own work, waiting for the display, and submitting its
    // commands, which a backend that presents within the window's display transaction waits in
    // (PrDrawDisplayPresentTimes). The waits are the display's pace, and the work is what the thread can make faster.
    double cpu = 0;
    double wait = 0;
    double submit = 0;

    double gpu = 0;                 // milliseconds per rendered frame on the GPU
    double skipped = 0;             // milliseconds per skipped frame on the window's thread
    double events = 0;              // milliseconds per event of the window's input on its thread

    // Milliseconds per timed frame that the GPU spent on the renderer's prepare, by what the work was for, over the
    // frames whose prepare the device timed (FrameFigures::timed).
    PrDrawGpuTimes prepare{};
};

// A kind of work that the program's threads did over a second, as its profiling's scopes of one name recorded it
// (pr/perf.h): how many ran, and the milliseconds that they took in all and the longest took.
struct WorkFigure {
    String name;
    uint32_t count = 0;
    double total = 0;
    double longest = 0;
};

// The figures that the statistics show, as one second ended.
struct FrameFigures {
    // The number of frames that the window's frame handler ran until then, and of those that rendered. The handler runs
    // a frame that renders nothing if the frame would show what the window shows.
    uint64_t handled = 0;
    uint64_t rendered = 0;

    FrameAverages averages;
    double longestFrame = 0;        // milliseconds that the window's thread took for one rendered frame, the most
    double longestEvent = 0;        // milliseconds that the window's thread took to handle one event, the most

    uint32_t timed = 0;             // the rendered frames whose prepare the device timed (PrDrawGpuTimes)

    // The frames of the second by each cause that asked for them, whether they rendered or not, and those that the
    // window skipped because nothing that they draw had changed.
    uint32_t causes[FrameCause_Count] = {};     // by FrameCause
    uint32_t skipped = 0;

    // The work that the renderer prepared for the second's last frame of the page, or of the chrome if no page showed,
    // and the pixels of the target that it drew into.
    PrDrawStats draw{};
    uint64_t pixels = 0;

    // The work of every thread, by name, in a build that profiles (PR_PERF), or none.
    Array<WorkFigure> work;
};

// A row of a part of the statistics: a short label and its values, each formatted with its unit. A value that was not
// measured, or that counts nothing, is empty.
struct StatsRow {
    String label;
    Array<String> values;
};

// The column of the panel that a part shows in: the time that frames take, and what they hold.
enum {
    StatsSide_Time,
    StatsSide_Content,
};
typedef uint8_t StatsSide;

// A part of the statistics: a heading, the headers of its columns of values, which may be empty, and its rows. A part
// of fixed rows has them whatever their values, so that its rows keep their places from one second to the next. A part
// whose rows depend on what ran, such as the work, comes last in its side.
struct StatsPart {
    String heading;
    StatsSide side = StatsSide_Time;
    Array<String> columns;
    Array<StatsRow> rows;
};

// Returns the name of a frame's cause in lowercase, such as "input".
PrStringView frameCauseName(FrameCause cause);

// Returns the parts of the statistics of `figures`, in the order that they show. The time side: the window thread's
// time and the GPU's per frame, the GPU's time by what it drew, and the work of the threads by name. The content side:
// the frames by cause, what the renderer drew, and its pipelines. The work and the pipelines are the parts whose rows
// depend on what ran, and a part of them with no rows is left out.
Array<StatsPart> statsParts(const FrameFigures& figures);

// Returns the parts as one line of `part.label=value` pairs, with the values of a row joined by a slash, such as
// `gpu.backdrop=0.85/30/0.07×`. The labels' spaces become hyphens. Empty values are left out, and so are rows with
// none.
String statsLine(const Array<StatsPart>& parts);

// Creates the statistics panel under `parent`: an opaque panel of two sides, each a stack of its parts' tables under
// their headings. Labels are in the left column, and each value column is right-aligned under its header, in monospaced
// digits, at least wide enough for the values that it usually shows, so that the tables keep their shape as the values
// change. An empty value shows as a dash.
PrLayoutNode statsPanel(PrKit* kit, PrLayoutNode parent, const Array<StatsPart>& parts);

} // namespace browser

PR_ASSUME_NONNULL_END

# Rendering

This document describes how a document reaches the screen: the forces that the design answers to, the threads and what
each one owns, and how a change, a synchronous read and a load move through the stages. Each stage's own document has
the details: the cascade and the presentation in [css.md](css.md), the event loop in [html.md](html.md), trees, painting
and compositing in [layout.md](layout.md), and which thread reads the DOM in [dom.md](dom.md).

## Forces

1. **No frame contradicts the document.** A frame shows the document as one rendering update left it: its styles,
   layout, scroll offsets and animations settled together, and every document of a browsing context's tree as of the
   same update. A frame that showed one step and not the next, even for one frame, would be a wrong frame.
2. **Mutation is the common case.** Pages change classes, attributes, inline style and subtrees all the time. Every
   stage caches what it computed and recomputes only what a change reaches, so the cost of a change depends on what it
   reaches, not on what the document holds.
3. **Two clients, one set of engines.** The web (DOM, cascade, boxes) and an immediate-mode UI (a tree declared each
   frame) share the layout, text and drawing engines. What the web owes its specs (specified values that round-trip,
   computed values that serialize, the CSSOM) stays in `lib/css` and `lib/dom` and costs the other client nothing.
   `lib/layout` knows nothing of the DOM.
4. **Synchronous reads exist.** `getComputedStyle`, `offsetWidth`, `getBoundingClientRect`, `scrollTop` and
   `elementFromPoint` answer as of script's last write, so a read pays for what that write needs and no more.
5. **Power before throughput.** Threads exist so that script gets time, the UI stays responsive and content loads in
   the background, not to spread work across every core. Work goes wide only while someone waits for it, as for a
   synchronous read or a change that the user made, and background work such as a load uses no more threads than its
   roles need. Splitting work across threads has to pay for its own structure first, and is judged on energy as well
   as time.

## Threads and their roles

- **The page's thread** belongs to its agent (`PrDomAgent`). It parses, runs script, owns the DOM and CSSOM, and runs
  the rendering updates: style, layout and recording. Script and rendering take turns on it, so a synchronous read
  reads the presentation directly, with no other thread to wait for, and a rendering update sees the document that the
  last task left. The cascade reads the DOM directly, with no mirror of it.
- **One rendering update per top-level browsing context.** The event loop runs a single rendering update for a
  top-level window and every iframe in its tree, which run none of their own. It runs each step for every document
  before the next step, in the iframes' tree order, so a parent's layout sizes each iframe's viewport before the iframe
  lays out in the same update. Every frame of an agent shares its thread and its pool.
- **Settling.** Before it records, an update settles each document: it lays out, samples the timelines that layout
  made stale, once per update, makes the animations that wait for their first frame ready at the update's time, and
  lays out again what that changed. It settles again after the ResizeObserver callbacks, and after the focus fix-up,
  whose events run script, in every document. No script runs after that, so what a frame shows is what the document
  says at that time.
- **One commit per update.** A host presents a top-level browsing context through a view (`pr/html_view.h`), the
  update's first and last steps. At the update's start it takes the offsets that the compositor scrolled to and the
  pointer's hover; at its end it records every document's scene and commits them to the compositor in one commit, with
  the document's own scroll offsets and the embeds that left the tree, so the compositor never shows the documents of
  two updates together.
- **The compositor** plays the last frame committed to it, scrolls it as a user does, and runs the animations of
  opacity and transform, on its own thread or in a host's frame, without the page's thread. It keeps scrolling and
  animating while a long task or update holds the page's thread.
- **Going wide.** A restyle of whole subtrees divides them among the agent's pool while the page's thread waits, if
  someone is waiting for the restyle: a synchronous read, the user's input, or a rendering update after all of the
  document's content has been taken in. The restyles of a load's rendering updates stay on the page's thread.

Style and layout run on the page's thread, between tasks. The alternative, a layout thread that lays out the last
update's styles while the page's thread runs the next task, overlaps layout with script, but each synchronous read then
waits for the layout thread, and what layout drives, such as its observers and the animations on its timelines,
settles a frame late, which shows a frame that contradicts the document. The compositor's thread already keeps
scrolling responsive while the page's thread is busy, which is what the overlap was for.

## A change, a read, a load

- **A change** marks what it reaches, as the rule set's invalidations say. The next rendering update restyles the
  marked elements and whatever their changes reach, and queues the boxes that changed. An element restyled only
  because its parent's style changed keeps the rules that it matched last, which the invalidations say still hold, and
  matches no selectors. The presentation's check against a full recomputation matches every element. The update lays
  out the boxes that changed and their ancestors, reusing every fragment it can, and records again only the recordings
  whose fragments or inputs changed. A change to a paint-only value lays out nothing, and a change to a layer's effects
  records nothing.
- **A style read** restyles what is pending and answers without laying out, except for the used sizes that a layout
  decides. **A geometry read** brings the layout tree up to date and finds the node's boxes where layout placed them, at
  a cost proportional to the node's depth.
- **A load** displays progressively. Its source streams in, and the parser runs in tasks, one slice at a time, so the
  event loop reaches rendering updates between them. Sheets in the head hold back the first rendering until they load.
  A sheet that arrives later restyles what its rules reach. New content needs its own style and little else, and
  appended content reuses every earlier fragment.

## The display and the user's preferences

What a display shows and what its user chose are two values from core: `PrAppDisplay` (pixel ratio, headroom, potential
headroom, gamut) and `PrAppUserPreferences` (color scheme, contrast, reduced motion, reduced transparency). A platform
fills both into each `PrAppFrame`, and each consumer takes them whole, so that a property added to either reaches every
layer with no change to an application:

- **Presenting:** the application's last pass over a half-float render maps its colors for the display's headroom and
  gamut ([draw.md](draw.md#color)).
- **Pages:** `prHtmlViewSetDisplay` and `prHtmlViewSetUserPreferences`, which set the target pixel ratio that a page's
  layout snaps to, and the media features that describe them (`resolution`, which reports the ratio in dppx,
  `color-gamut`, `dynamic-range`, the `prefers-*` features), which a page's styles and colors read. A
  browsing context gives both to its frames when they attach and whenever they change. A frame's preferred color scheme
  is its iframe element's instead.
- **Immediate-mode UI:** `PrUiFrameDesc::display` and `preferences`. The UI lays its tree out at the display's pixel
  ratio, and a widget reads both (`prUiDisplay`), as the kit's color picker reads the gamut.

A host that shows content in a different form from the display, such as an 8-bit swap chain on a wide-gamut display,
passes the display that the content is shown in. A host that changes that form, as when it turns HDR on, shows the
content in the new form only once the content has rendered for it: a presentation made for one form and shown in another
clips or misplaces its colors.

## Checking it

Each stage that caches work is checked in three ways.

- **Correctness.** `prCssPresentationVerify` and `prLayoutTreeVerify` recompute every stage from scratch and compare the
  result with the cache: computed styles, which nodes generate boxes, the boxes' records, the layout, the cached
  recordings and the geometry queries. On failure they report the first difference and the element or node where it
  occurs.
- **Bounded work.** The layout tree records which kinds of input changed since its last layout and its last paint:
  layout inputs (layout groups, text, children, natural sizes, the viewport), paint inputs (paint groups, replaced
  content, whether a box has a layer), and effects. The same verify calls fail if a layout did work although no layout
  input changed, or a paint recorded although no layout or paint input changed. So a paint-only change that lays out,
  or an effects-only change that records, is caught wherever it happens, not only where a test expects it.
- **Wasted work.** The work counters (`prCssPresentationStats`, `prLayoutTreeStats`) count what an update did, and what
  it did to no effect: elements restyled whose style did not change, and boxes recorded again in a paint-only update
  although nothing that they paint changed. A test asserts what a change costs, and a benchmark reports the waste.

The checks run on more than hand-written tests. `pr_shell --verify` checks a page's presentation after every rendering
update, and `tools/suite/wpt/wpt.py --verify` runs every page of a suite that way, which turns the mutations that WPT's
scripts make into checks of invalidation and caching. `frame_bench --verify` checks every case that it measures, on a
page of the default size and on a page twenty times larger. A benchmark run leaves the check out, so that it costs the
run nothing.

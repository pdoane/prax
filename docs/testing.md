# Testing

Each runner's docstring (`tools/suite/wpt/wpt.py`, `tools/suite/css_parsing.py`, `tools/suite/html_tokens.py`,
`tools/suite/html_tree.py`, `tools/suite/markdown/markdown_spec.py`, `tools/suite/markdown/markdown_dom.py`,
`tools/suite/reftest.py`, `tools/suite/esctest.py`, `tools/suite/unicode.py`, `tools/suite/pdf_objects.py`)
documents its selection, counting and exclusions.

## Kinds of testing

Each kind of testing is a command of its own, set apart by what it checks against and by whether it gates a change:

| command | checks the engine against | gates every change |
| --- | --- | --- |
| `./dev.sh test` | the assertions of its unit tests, which are fast | yes |
| `./dev.sh stress` | the assertions of tests too slow for the fast loop | no |
| `./dev.sh suite` | a body of cases: a standard's tests, our own pages, or what another implementation recorded | no |
| `./dev.sh bench` | its own speed, over time | no |
| `./dev.sh compare` | other implementations, in speed and in what each produces | no |

The unit tests are fast, and the stress tests are the slow ones. A unit test is bounded by what it checks, never by how
long its machine takes: a check that walks every point at which a fault can come, every byte of an input, many random
seeds, or a span of time, or that reads what the build does not fetch, as a whole corpus, is a stress test, and the unit
tests keep a small, fixed sample of it. A suite reports what passes, and its cases may be judged by a person, as our own
pages are.

## Running

`./dev.sh test` is the fast loop: lint, build and unit tests on the host. `./dev.sh test web` runs every test of the
WebAssembly build: its unit tests under Node.js, then its page tests in headless Chrome. `./dev.sh ci` checks every
target that the machine builds: the host in its default and debug builds, and on macOS, the web and the devices of iOS,
tvOS and visionOS, whose tests are built and not run. The default and debug builds check the assertions, and the release
build, which benchmarks measure, does not. The unit tests read only what the build fetches (`cmake/test_data.cmake`).

A unit test is a test case. The build lists its test programs in `tests.json` (`pr_add_test`), most of them doctest
binaries, and `./dev.sh` runs them several at once, the slowest first, with each binary running all of its cases in one
process (`tools/build/unit_tests.py`). Each program's output prints whole as it ends, so that programs never interleave,
and the run ends with the count of cases and the name of each case that failed. Each failure's whole output is also in
`tests.log` in the build directory. doctest's options choose cases in every binary, as in `./dev.sh test -tc="*flood*"`,
or in one module's, as in `./dev.sh test terminal -tc="*flood*"`. A case that runs longer than a minute is named by its
binary's watchdog, which ends the binary (`PR_TEST_CASE_TIMEOUT`, `tools/harness/test_main.cpp`). A test writes its files
in `harness::testFolder()`, its binary's own, so that runs at once never share them.

Run the suites of the areas that a change touches:

| area | suites |
| --- | --- |
| CSS | `css-parsing`, `wpt css` |
| node tree, events and input | `wpt dom` |
| HTML, focus | `html-tokens`, `html-tree`, `wpt html` |
| MathML | `wpt mathml` |
| Markdown | `commonmark`, `gfm`, `markdown-dom` |
| URL | `url-parsing`, `wpt url` |
| JavaScript (`lib/js`) | `test262` |
| terminals (`lib/vterm`) | `esctest` |
| Unicode's algorithms (`lib/unicode`): bidi, normalization, segmentation, IDNA | `unicode` |
| shell, runner, anything every page uses | `wpt`, and `./dev.sh stress wpt-runner` |
| font bundles | `font-coverage` |
| the text shaper (`lib/text`'s built-in backend) | `harfbuzz`, and `./dev.sh stress text` |
| image decoders | `bmpsuite`, `pillow`, `qoi`, `exr`, `avif`, `jbig2`, `jpeg2000` |
| AV1 and HEIF (`lib/av1`, `lib/heif`, `lib/isobmff`) | `av1`, `avif` |
| PDF files (`lib/pdf`): cross-reference data, objects, recovery, filters | `pdf-objects` |
| PDF writing (`lib/draw`'s PDF backend), tagging (`lib/html`, `lib/layout`'s semantics) | `pdf-conformance` |
| PDF pages (`lib/pdf`'s document layer): the interpreter, color, images, shadings, patterns, transparency | `pdfium`, `pdfjs` |
| SVG, Lottie rendering | `resvg`, `lottie-web`, `skottie`, `rlottie`, `lottie-ios` |
| the build, a library's public headers or its links | `./dev.sh package` |
| invalidation, caching, rendering cost | `wpt` with `--verify`, `pages-invalidation` and `pages-frames` |

Corpus revisions are pinned in `tools/fetch/checkouts.py`. A case's key is `<file>:<index>`. `--shaper` and `--hinting`
run a suite with another of lib/text's shapers or a hinting of lib/font's default hinter, as pr_shell, the reftest
harness and the viewer take them, and leave the scoreboard alone. `--write` keeps each render, its reference and their
difference, in `tools/suite/reftest.py` and `tools/suite/wpt/wpt.py` alike.

`./dev.sh suite <name> --ab` runs a suite against a base commit as well, with every harness that the suite uses built
from the base, and lists the cases that pass more or fewer tests than there. Every runner writes its cases' outcomes
with `--json` and compares them with another run's with `--against` (`tools/suite/corpus.py`), which is all the A/B asks
of it.

## Stress tests

`./dev.sh stress [debug|asan] [name] [args...]` runs a stress test, or every one that need not be named, and passes or
fails as a unit test does (`tools/stress/registry.py`). Run those of the areas that a change touches:

| area | stress test |
| --- | --- |
| paths: tessellation, sparse rasterization, combination | `path` |
| decoders of compressed streams and images, given damaged input | `zstd`, `brotli`, `lzfse`, `webp`, `av1` and `image` (AVIF), and under `asan` |
| fonts' tables, cut short | `font`, and under `asan` |
| lib/storage's database: random batches, power losses and damage, processes killed | `storage` |
| lib/mail's engine: a fault at every command and every write of its store | `mail` |
| Courier: the server cutting or refusing each command | `courier_mail` |
| roots and write barriers of lib/js | `gc test262`, or `gc wpt` with its areas |
| the WPT runner (`tools/suite/wpt`), against pr_shell, WPT's checkout and its server | `wpt-runner` |

A module's stress test is doctest's cases in `stress_<module>[_<topic>].cpp`, beside the module's unit tests, which
`pr_module_stress` builds as `<module>_stress` and the unit tests do not run; what the two share is a fixture beside
them, as a unit test's is. Its cases make or find their own inputs, in the module's `tests/fixtures`. A case that runs
for a time goes on for `--minutes M`, and one that draws from seeds prints the seed of a failure, which `--seed S` runs
again (`tools/harness/stress.h`). A tool's stress test is a unittest module, `stress_<topic>.py`, beside the tool's
tests, whose arguments go to unittest. lib/font's readers are compared with FreeType's by `./dev.sh compare font`.

## A suite's data

What the engine decides about a suite's cases, and the suite's scores, are the suite's data, in `suites/<suite>/`
(`corpus.Data`), apart from the code that runs it in `tools/`. Every suite keeps the same files:

| file | holds |
| --- | --- |
| `errata.txt` | the cases in which the engine is right and the reference is wrong, each with the reason |
| `cut.txt` | the cases that test what the engine has decided not to build, such as a player's own extension |
| `deferred.txt` | the cases that wait on what the engine will build |
| `skip.txt` | the cases that we choose not to run, such as a JIT's benchmark or a case whose result varies for a reason that the engine does not control |
| `scoreboard.md` | what a plain run of the default build passes, which the run writes |
| `fuzzy.txt` | tolerances that override a case's own, in a suite whose cases state them |
| `render.txt` | the fonts and settings that a suite renders with (`tools/suite/suite_render.h`) |

A list that would be empty is absent. The lists share one form: each entry lists its cases, one per line, and then the
reason, indented (`corpus.read_errata`). A key names a case, or a file for every case of the file. A plain run leaves
out the cut, deferred and skipped cases, and `--match` runs them like any other. Commit the scoreboard with the change
that alters it. Its diff is the report.

## Errata

Every runner shares `tools/suite/corpus.py`. An errata entry records a case in which the engine is right and the corpus
is wrong. A run fails on a recorded case that starts passing or an entry that names no case. A suite that the engine
passes whole fails on an unrecorded failure too; a suite that the engine is still building toward, as `wpt`,
`test262`, `esctest` and the render corpora are, counts its failures in its scoreboard instead.
Errata never excuse a failure of the engine's own, such as a feature that it has yet to build.

A disagreement between the corpus and the specification is not settled by either one alone. It is decided as
[behavior.md](behavior.md) describes: the browsers are measured (`./dev.sh probe`), the drafts and the issues are
read, and the judgement follows. The decision is made before an entry is written, and the entry records what the
sources say and why the corpus loses. If the corpus wins, the engine follows it, and a code comment says so. A plan
that meets such a case records the measurements and the decision.

## WPT

`tools/suite/wpt/wpt.py` runs pages in `pr_shell` with WPT's `testharness.js`, on a virtual clock that advances only
when a page waits, so its timers and animations take no time. A page stops once the harness reports. Every page runs
against the engine as it is. Nothing stands in for what the engine lacks, so a page that uses an entry point that the
engine does not define fails as it would in an engine without it, and its tests count. The vendor's files in
`tools/suite/wpt/` are the reporter (`report.js`) and a `testdriver-vendor.js` that turns testdriver's clicks, keys and
action sequences into a host's input (`PrAppEvent`), which the shell dispatches through the page's view as tasks. Each
other action of testdriver fails at once, as it does in a browser whose vendor lacks it.

`--verify` checks the engine's incremental rendering as the pages run (`pr_shell --verify`). After every rendering
update, each page's presentation is compared with a full recomputation, and its work is compared with the inputs that
changed (docs/rendering.md). The pages that fail a check are listed after the results, which the checks do not change.
In this way, a suite whose pages script mutations tests invalidation, beyond what its own assertions check.

A plain run excludes five kinds of page. The pages that `WAITS` finds would stall instead of failing on what the engine
lacks. The pages whose WEB_FEATURES.yml names a feature that `tools/suite/wpt/web_features.txt` does not build are
excluded. The pages that `suites/wpt/deferred.txt` lists wait on what the engine will build. The pages that
`suites/wpt/cut.txt` lists test what the engine has decided not to build. The pages that `suites/wpt/skip.txt` lists
are pages that we choose not to run: they cost more than they test, or their result varies for a reason that the engine
does not control. `wpt` is one suite, whose areas, as `css` or `dom`, are families of specs that a run names to take
them alone, as `./dev.sh suite wpt css`. The scoreboard has a table for each area, with its total, so that each area's
progress is followed apart. A plain run of the default build, with or without `--verify`, writes a row for each module,
and a run of some areas or modules rewrites their rows and keeps the others.

## Real pages

The captured pages under `third_party/pages` are rolled by each machine (`./dev.sh pages roll`), so they have no data in
`suites/` and no scoreboard, and the suites that check them, `pages-invalidation` and `pages-frames`, run once a roll
has captured them. The runner of `pages-invalidation`, `tools/pages/invalidation.py`, runs the invalidation harness
(`tools/pages/invalidation.cpp`) over those pages, which `tools/pages/pages.py` captures whole, with everything each
page loads. The harness loads each page without its scripts and changes elements spread through it: it toggles their
classes, sets an attribute, removes and reinserts them, replaces their text, and inserts a float into them and removes
it. Then it resizes the viewport and back. After each change it checks the presentation against a full recomputation and
counts what the change cost, by kind of change, together with the work that was wasted: elements restyled to the same
style, and boxes painted again although nothing that they paint changed. A page fails if a check fails. The counts show
where invalidation is coarse on real pages and real CSS, and the `page-changes` benchmark (docs/performance.md) records
them.

The suite `pages-frames` (`tools/pages/frames.py`) renders frames of each captured page with each renderer, CPU and
GPU, in pr_shell on a virtual clock, so that nothing the page animates moves between the frames. The second frame
paints the page again and renders it with the same renderer and frame (`pr_shell --render-again`), and so reuses
everything that the first left behind: what layout recorded, the planner's chunks and retained surfaces, and the caches
of the renderer and its executor. Then the page scrolls down by half the viewport for each of eight frames, as a
browser's compositor scrolls between paints, and each frame renders with that renderer and with a new one, a fresh plan
(`pr_shell --scroll-frames`). A page and a renderer make two cases: `<page>:<renderer>` fails if the second frame's
pixels are not the first's, and `<page>:<renderer>:scrolled` if a scrolled frame's pixels differ from its fresh plan's
by more than a level, which the rounding of coordinates that a scroll moves makes; `--keep DIR` keeps the frames of
each failing case.

A capture is the local copy of what its page loads, so a host answers each captured resource as it answers a local
one (`PageHost::addCapture`): as from the request's own origin, with no CORS check, whatever the request's mode. A URL
that the capture left out, as one that its server refused, fails as a network error, so a captured page never reaches
the network. `tools/pages/pages.py local` captures pages that are files, such as the Prince samples
(`./dev.sh fetch prince_samples`): each loads at its file: URL, and its capture holds only what other origins serve.

The Prince samples are only those that we are licensed to use. yeslogic/prince-samples provides a sample without
license information for evaluating Prince alone, so the fetch takes only the directories whose README licenses both
the HTML and Prince's PDF of it (`tools/fetch/checkouts.py`). The captured fonts, style sheets and images belong to
their owners under their own terms. They are a local copy for testing, fetched into third_party, never committed and
never redistributed.

A failure is a defect wherever it lies, and is cut down to a test before it is fixed:

- `invalidation --element N <capture> <page>` makes only the changes of the Nth chosen element, and prints which
  element that is. Its report names the first check that failed. A style check names the property and both values.
- `python3 -m tools.pages.reduce --element N <capture> <page> <out>` cuts down the page's elements, its sheets' rules
  and their declarations, and its attributes, as long as that check still fails at that element. What remains is usually
  a few elements and a few rules, with the command that reproduces the failure, and these become a unit test that fails
  without the fix. `--match TEXT` names the element by its class, its name or an attribute instead.
- A failure that does not cut down depends on the page's size. For example, the restyle divides work among threads
  only above a certain number of elements.

## Reftests

`tools/suite/reftest.cpp` renders with the cpu backend and reports both WPT's measure and ThorVG's
(`tools/harness/compare.h`). WPT's reftests run in every area of `wpt`. `pr_shell --screenshot` captures an HTML or
XHTML page once it is ready, as WPT captures one, and the harness renders SVG documents itself and compares the two. A
page is ready by WPT's reftest protocol, which a script in the page runs on its own events: its fonts are ready, it has
rendered two frames, and its root has no `reftest-wait`, which a page that has it is sent `TestRendered` to remove
(`PageHost::setCaptureWait`). Nothing waits for a page's timers or animations to run out, as no browser does.
The WPT runner fetches the checkout's pages from WPT's own server, wptserve, with its headers, substitutions and
handlers, as wptrunner serves them to a browser (`tools/suite/wpt/wpt_serve.py`). pr_shell knows nothing of WPT: the
runner hands it the options that a browser under wptrunner is started with, host rules that point WPT's hosts at the
loopback (`--resolve`), WPT's CA (`--ca`), wptrunner's wait for a screenshot (`--capture-wait`) and Ahem (`--font`), and
the URLs of the pages. The viewer reaches the server the same way when `./dev.sh viewer` runs it around one. Any other
page, such as Prax's, loads at its file: URL. Pages have WPT's Ahem font installed, and the `Standard14` font bundle
(`pr/font_bundle.h`), whose generic families have the metrics of Times, Helvetica and Courier.
The `font-coverage` suite checks that the bundles cover each language's exemplar characters. Ahem, whether
installed or loaded by `@font-face`, is drawn without antialiasing, as reftests built on it expect (`prFontIsAliased`).
A page's `@font-face` faces load when its text asks for them in a rendering update, and `document.fonts.ready` waits for
them, so a page is ready with its fonts loaded. The end of a load lays the document out, and the faces that its text asks
for then delay its load event, so a test that measures at load measures them. A reftest passes if it matches any of its
match references and none of its mismatch references. A print reftest (web-platform-tests docs, "Print Reftests") and
its references are printed (`pr_shell --print`). They start from the page box that WPT's protocol gives a document, 5 by
3 inches with half-inch margins, which the runner hands the shell (`--page-size`, `--page-margin`). Each page that the
test's `reftest-pages` metas select is rendered as an image of its own, and compared with the reference's page in the
same place. Two documents with different numbers of pages differ.

`tools/suite/reftest.py` runs the suites whose references are images. resvg's tests are each compared with the PNG
beside them. Each Lottie corpus is compared with the player that it was written for: lottie-web's tests with
lottie-web's SVG renderer, Skottie's with Skottie, rlottie's with rlottie, and lottie-ios's samples with the snapshots
that lottie-ios's own tests took. An erratum of a Lottie suite therefore says that one player is wrong, as decided from
After Effects, the players and the specification. The comparison finds the cases to look at, and a person decides them
in the viewer (`tools/viewer`), which shows the engine beside each suite's reference: another player, or the
snapshots that a player took, which are inputs of the animation's document beside its JSON.

`pdfium` is PDFium's pixel tests (`testing/resources/pixel`), each page of each a case keyed `<file>:<page>`. Most are
templates, `.in` files that PDFium's fixup script turns into PDF files by filling in their offsets and lengths, and the
runner does the same into the build directory. A page renders at a pixel to the point over white, and is compared with
the reference of PDFium's own rasterizer, AGG, composited over white as PDFium shows it. The tests of XFA forms are left
out. A case whose page draws what lib/pdf does not draw yet, such as text, an annotation or a mesh shading, is a
failure in the scoreboard until it draws. An erratum argues from ISO 32000-2 that PDFium's reference is wrong. The
viewer's PDFium collection shows each file, from the same expansion, beside PDFium's images of its pages, an input of
the same document, or the system's browser.

`pdfjs` is pdf.js's reftests, each page of each entry of its manifest a case keyed `<id>:<page>`, against pdf.js's own
image of it. pdf.js commits no images of its tests, so `./dev.sh compare pdfjs` draws them, as the pdf comparison
records qpdf's readings for pdf-objects: as pdf.js's reftest driver draws them, with pdf.js's library built from the
pinned checkout, in Chrome without a window, at a pixel to the point over white as the pdfium suite renders. It writes
them as lossless WebP into `third_party/pdfjs-references/<commit>`, once for each pdf.js that the checkout pins, with a
pin of the browser that drew them, and the suite runs from that capture, without pdf.js's build or the browser. The
suite takes the tests whose image is the page as drawn, leaves out those that depend on what lib/pdf is not given, such
as form values set through pdf.js's API or XFA forms, and draws at most an entry's first five pages, which bounds the
capture (`tools/suite/reftest.py`). An encrypted file is drawn with the password that its entry gives, and an entry
that pdf.js draws for print is drawn for print, with the annotations that print, as pdf.js draws it. The viewer's
pdf.js collection shows each entry beside pdf.js's images of its pages.

`./dev.sh probe <page> --screenshot <directory>` captures a page in the browsers and in the engine, side by side.
`--viewport 600x800` lays out a page of `suites/prax` as the suite is meant to be read.

Math has two visual suites, which set formulas beside images of TeX's setting of them, and `./dev.sh fetch mathfonts
eyeasme` checks out both. Mozilla's MathML torture test in MathFonts names its scripts and fonts from the root, so it
is probed with a root (`./dev.sh probe third_party/MathFonts/mozilla_mathml_test/index.html --root third_party --query
fontFamily=NewComputerModern`). The other is eyeasme.com's MathML browser test
(`third_party/eyeasme/MathML_browser_test.html`). `lib/tex/tests/mathematics.md` is a sample of real mathematics in
TeX, which pr_shell renders through lib/markdown. The viewer's MathML collection holds all three. It lists the torture
test once for each of MathFonts' math fonts, loaded from a server of `third_party` that `./dev.sh viewer` runs beside
it, and each of eyeasme's formulas as a document whose inputs are the formula and the images of TeX's and Firefox's
settings of it.

## Our pages (`suites/prax`)

The pages walk through all of CSS, CSS 2 and every module, and SVG 2 chapter by chapter, one page per section, for a
person to read. Each page shows what the specification describes, and where Chrome, Safari and Firefox draw something
else. The pages cover what is drawn, not parsing or serialization, which WPT covers. They present the specification's
content, not the engine's choices, which its unit tests record.
[suites/prax/README.md](../suites/prax/README.md) holds the suite's rules and decisions, and the modules that
it covers. `./dev.sh lint` checks the pages' indexes, eyebrows and citations against webref
(`tools/suite/prax/suite.py`), `./dev.sh author stills` captures them in the browsers beside the engine, and `./dev.sh
prax fit` lists the pages that do not fit their 600 by 800 viewport.

## Examples and apps

The examples under `examples/` and the apps under `apps/` are applications over the public headers. Each one's `main()`
composes everything that runs it, and what lives as long as its application, such as its file system and its resources,
it creates when the application starts and destroys when it shuts down. The files that each is packaged with, such as
its font bundles, are its resources (`pr/resource.h`), which its build stages with it on every platform. An example
shows what a library does. An app is for daily use, and keeps its model in a library of its own, which its unit tests
link. A test of what a person does in a window runs the window in its own process ([automation.md](automation.md)). CI
builds every example and app, and runs their tests. Each is also checked by running it. `./dev.sh example <name>
[args...]` builds an example and runs it, and `./dev.sh app <name> [args...]` an app. With a simulator build before the
name, `ios-sim`, `tvos-sim` or `visionos-sim`, each is built as an application bundle for that simulator, installed on a
simulator device of the platform and launched there, with its output streamed back, and `--screenshot <png>` captures
the device's screen after a few seconds instead. With `ios`, each runs the same way on a connected iPhone or iPad.

### Running on an iOS device

A device runs only what a development certificate signs, under a provisioning profile that lists the device. The build
signs a bundle ad hoc, as the simulator requires, and `./dev.sh example ios` signs it again for the device, with the
newest profile that Xcode keeps for the developer's team that lists the device and covers the bundle's identifier,
`org.prax.<name>`. Xcode's team profile, whose identifier is a wildcard, covers every example and app. A device is
made ready once:

1. Connect it to the Mac, unlock it, and trust the Mac.
2. In Xcode, sign in to the developer's account (Settings, Accounts), and open the device in Window, Devices and
   Simulators, which pairs it and prepares it for development.
3. On the device, turn on Developer Mode (Settings, Privacy & Security), which restarts it.
4. Register the device with the team, which regenerates the team's profile to list it: build any iOS application
   project of Xcode's, such as a new one from its template, for the device, with automatic signing for the team.

`PR_IOS_DEVICE` chooses among several connected devices, by name or UDID.

`./dev.sh package` checks the libraries as a consumer takes them. It builds them with the build's defaults and installs
them, then builds `tools/package`, a program over their public headers, against the installed package and against the
source tree as FetchContent adds it, and runs each.

- `draw_gallery` draws animated scenes with `lib/draw` alone, and shows a frame of HDR through the display shader
  (`pr/draw_display.h`).
- `draw_features` shows a captioned drawing of each feature of `lib/draw`'s pictures, and the workloads that `./dev.sh
  bench draw` measures, from a library of drawings that the benchmark links.
- `studio_gallery` shows every widget of Studio Kit, live.
- `editor` is a level editor of Studio Kit's widgets and a HUD library of its own, composed in one tree.
- `perspective` stands Kit panels in 3D over a background that it draws with its own pipeline, as a 3D engine would.
- `incremental` renders Markdown and HTML as they arrive in pieces.

The environment chooses the backends of an example or an app, never its arguments: `PR_BACKEND_GPU=vulkan` chooses
lib/gpu's Vulkan device, as each selector reads `PR_BACKEND_<NAME>` (`pr/backend.h`), and lib/draw's renderer is the
one that the device runs. On the web, the page's query sets
the variables, and `./dev.sh example web` passes the ones that are set where it runs.

The apps:

- `browser` shows a web page in a window, and navigates from it, as a browser's threads do.
- `scribe` is Studio's text editor in a window.
- `merge` compares two files, or merges two files that each changed a base, in Scribe's window, as Git's difftool and
  mergetool and Perforce's P4DIFF and P4MERGE run it.
- `terminal` runs the user's shell, or a program, in tabs of terminals in a window.
- `alchemy` generates images with a ComfyUI server.

The tools that measure and compare the engine are under `tools/`: the viewer (`./dev.sh viewer`, whose header
comment in tools/viewer/viewer.cpp describes it), and the benchmarks that `./dev.sh bench` runs. Prax beside other
implementations, such as `lib/zstd` each way against the reference library, is `./dev.sh compare` (`compare/README.md`),
which fails on a difference; what it records for Prax's suites, such as the exr suite's digests, they check without it.

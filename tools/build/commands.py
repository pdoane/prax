"""`./dev.sh build`, `test`, `ci`, `example`, `app` and `clean`: the builds, the unit tests, the examples and the
apps."""

import os
import shutil
import subprocess
import sys
import time

from tools import dev
from tools.build import android
from tools.build import build as builds
from tools.build import emsdk
from tools.build import unit_tests as unit_runner
from tools.fetch import checkouts
from tools.gen import generate
from tools.lint import commands as lint

USAGE = {
    "build": """\
./dev.sh build [debug|release|asan|tsan|languages] [web|node_js|android|PLATFORM|PLATFORM-sim]
               [--lean]
               [--configure | --keep-going]
               [--target NAME]...
    configure and build a configuration for a platform, the host's by default. The default configuration is optimized,
    with debug symbols and assertions (pr/assert.h), and without link-time optimization. `debug` builds without the
    optimizer. `release` adds link-time optimization and checks no assertions, and is what benchmarks measure. `asan` is Debug with the address and undefined behavior sanitizers, and
    `tsan` is Debug with the thread sanitizer. `languages` is the default configuration with the locale data of
    English and Spanish alone (PR_INTL_LANGUAGES). `web` compiles to WebAssembly with Emscripten, which it fetches into
    third_party/emsdk, for pages and for Node.js, so `node_js` builds the same. `android` compiles for 64-bit Arm devices with
    the NDK, which it fetches into third_party/android. A PLATFORM of UIKit's, ios, tvos or
    visionos, compiles for that platform's devices with Xcode's SDK, on macOS, and PLATFORM-sim, as ios-sim, for its
    simulator. Each of these is in the default configuration or `debug`, as in ./dev.sh build debug web. --lean builds the lean form, for a machine that only tests: no tools,
    one font bundle, and ccache where it is installed (tools/build/build.py). --configure configures and builds nothing, which fetches everything that the build and its
    tests read. --keep-going builds past a failure and reports every error. --target builds only the targets named, and
    what they need""",
    "test": """\
./dev.sh test [debug|asan|tsan|languages] [node_js|web|android|PLATFORM-sim] [module] [args...]
    the unit tests and the tools' tests against that build's harnesses, with lint beside them, or one module's doctest
    binary with args, as in ./dev.sh test dom -ts="*keyword*" --success, from that build, which builds only that binary.
    With doctest's options and no module, as in ./dev.sh test -tc="*flood*", every binary runs the cases that the
    options choose (tools/build/unit_tests.py). `node_js` runs the web build's unit tests under Node.js, and `web` its
    page tests (pr_page_tests) in headless Chrome, and neither runs the tools' tests, whose harnesses are the host's. `android` runs the
    unit tests on the device that PR_ANDROID_DEVICE names by its serial number, or else on the first that adb reaches,
    and nor does it. A
    module's page tests are named <module>_page, as in ./dev.sh test web draw_page. PLATFORM-sim, as ios-sim, runs the
    unit tests on a
    simulator device of the platform, the one that PR_SIMULATOR_DEVICE names or else the booted one or the first
    available, and not the tools' tests""",
    "ci": """\
./dev.sh ci [--configure | --key] [default|debug|asan]... [macos|windows|linux|node_js|web|android|PLATFORM|PLATFORM-sim]...
    whether the tree is in a good state on this machine: lint beside each configuration of each platform named, each run
    past the failures of the others, and then a table of their outcomes, as in ./dev.sh ci debug ios. With no
    configuration named, they are the default and debug, and with no platform named, every platform that the machine
    checks: its own, and on macOS Node.js, the web and the devices of iOS, tvOS and visionOS too, and a simulator only
    when it is named. Each runs the build's unit tests, with the tools' tests on the host's platform, except the web,
    which runs the page tests, and the builds for devices, Android's among them, whose tests are built and not run. `asan` is the host's
    alone. Each build is its lean form, which fetches only what its tests read (./dev.sh build --lean), and builds past
    a compile error, so that it reports every error (./dev.sh build --keep-going). --configure configures each build and
    fetches what lint reads, and builds and runs nothing: everything that the run fetches, which CI caches before it
    runs (.github/workflows/ci.yml). In CI, where third_party then holds what the run fetched and nothing else, it fails
    past a budget (FETCH_BUDGET). --key prints a hash of what decides what the run fetches, which changes when that
    does, as CI's cache of third_party is keyed
./dev.sh ci --generate | --generated-key
    run each generator, with its default arguments, into the cache of their runs (tools/gen/generate.py), which every
    configuration of every platform copies its tables from alike, so that CI runs them once for all of its jobs; or
    print a hash of those runs' keys, which changes when one of them does, as CI's cache of them is keyed""",
    "example": """./dev.sh example [debug|release|asan|tsan] [web|ios|android|PLATFORM-sim] <name> [args...]
./dev.sh example [debug] web|ios|android|PLATFORM-sim <name> --screenshot <png> [--seconds S] [--viewport WxH[@SCALE]]
                 [args...]
    build an example under examples, and only what it needs, and run it with the arguments as ./dev.sh run does. A
    configuration builds it in that configuration's build instead of the default build. web, ios, android and PLATFORM-sim
    accept debug and no other configuration. `web` builds it for the web, serves the checkout, and opens its page in the system's browser, with
    the arguments and the PR_ environment variables in the page's query, until interrupted. --screenshot instead
    captures the page in headless Chrome after it has run for S seconds (4 by default), and prints what the page logged.
    The page is 960x720 CSS pixels, unless --viewport gives its size and its pixels per CSS pixel: 960x640@2 matches a
    native window of 960x640 on a display of two pixels per CSS pixel. PLATFORM-sim, as ios-sim, builds its bundle for
    the platform's simulator, installs it on a simulator device of the platform, chosen as ./dev.sh test chooses it, and
    launches it there, streaming its output until it exits or is interrupted. `ios` does the same on a connected iPhone
    or iPad, the one that PR_IOS_DEVICE names or else the first, after signing the bundle with a provisioning profile of
    the developer's team that lists the device. `android` packages it, installs it on the device that ./dev.sh test
    android runs on, which must be awake and unlocked, and launches it there. --screenshot instead captures the device's screen after S seconds and
    terminates the example""",
    "run": """./dev.sh run [debug|release|asan|tsan] [--detach] [--replace] <name> [args...]
    build an example or an app, and the prax CLI, in the configuration named, and run the application under prax run
    (tools/prax), which keeps its log and its exit, and turns on its automation, whose commands prax tools and prax call
    then reach by the application's name. Without --detach, it prints the application's output until the application
    ends, and an interrupt ends the application too. With --detach, it returns once the application listens. --replace
    stops the workspace's running session of the application first""",
    "app": """./dev.sh app [debug|release|asan|tsan] [ios|android|PLATFORM-sim] <name> [args...]
./dev.sh app [debug] ios|android|PLATFORM-sim <name> --screenshot <png> [--seconds S] [args...]
    build an app under apps, and only what it needs, in the configuration named, as ./dev.sh example does, and run it
    with the arguments as ./dev.sh run does, or with `ios`, `android` or PLATFORM-sim launch it on a device or a simulator
    device as ./dev.sh example does""",
    "clean": """\
./dev.sh clean
    delete the build directories""",
}

# The modules whose tests connect to the servers of a peer that runs them (tools/harness/net_peer.py).
NETWORK_MODULES = ("net", "tls_network", "http", "dns", "fetch_network", "websocket", "alchemy_comfy")

# The seconds that a unit test may run before it fails as stalled, for a test that sets no limit of its own. A unit
# test takes well under a second, so a stall fails at once rather than holding the run.
TEST_TIMEOUT = 60


def build(argv):
    dev.usage(argv, USAGE["build"])
    mode, _ = builds.take_mode(argv)
    targets = []
    keep_going = False
    lean = False
    configure_only = False
    arguments = iter(argv)
    for argument in arguments:
        if argument == "--keep-going":
            keep_going = True
        elif argument == "--lean":
            lean = True
        elif argument == "--configure":
            configure_only = True
        elif argument == "--target":
            targets.append(next(arguments, None) or dev.fail("--target names a target"))
        else:
            dev.usage(argv, USAGE["build"], 1)
    if configure_only and (keep_going or targets):
        dev.usage(argv, USAGE["build"], 1)
    builds.build(mode, targets, keep_going, lean, configure_only)


def unit_tests(mode=None, lean=False, keep_going=False, platform=None, args=()):
    """Builds and runs every unit test of the build that `mode` names, or with `lean` its lean form, then the tools'
    tests against its harnesses, with doctest's options `args`. On the web (`platform`), the tests are the build's page
    tests instead. With `keep_going`, the build reports every error (builds.build)."""
    chosen = builds.build(mode, lean=lean, keep_going=keep_going)
    if platform == "web":
        for name in sorted(os.listdir(chosen.directory)):
            if name.endswith("_page_tests.html"):
                run_page_tests(os.path.join(chosen.directory, name), list(args))
        return
    # The tools' tests drive the host's harnesses, and run beside the build's own, which their options do not choose.
    extra = [] if chosen.web or chosen.runner() or args else lint.tools_tests(chosen.environment())
    if not unit_runner.run(chosen.directory, os.cpu_count() or 4, TEST_TIMEOUT, list(args), chosen.slowdown,
                           extra=extra):
        sys.exit(1)


def test(argv):
    dev.usage(argv, USAGE["test"])
    mode, platform = builds.take_mode(argv, ("debug", "asan", "tsan", "languages"),
                                      (*builds.WEB_PLATFORMS, "android", *builds.SIMULATOR_PLATFORMS))
    if not argv:
        # The whole run lints beside the build.
        lint.beside(lambda: unit_tests(mode, platform=platform))
        return
    if argv[0].startswith("-"):
        # doctest's options choose the cases of every binary.
        unit_tests(mode, platform=platform, args=argv)
        return
    # One module's tests build only their binary, <module>_tests, or on the web their page.
    module, args = argv[0], argv[1:]
    chosen = builds.build(mode, [module + "_tests"])
    ending = "_tests.html" if platform == "web" else "_tests.js" if chosen.web else "_tests"
    binary = os.path.join(chosen.directory, module + ending)
    if platform != "web":
        binary = dev.executable(chosen.directory, module + "_tests", chosen.web, chosen.uikit)
    if not os.path.exists(binary):
        names = sorted(name[:-len(ending)] for name in os.listdir(chosen.directory) if name.endswith(ending))
        dev.fail("no unit tests named %s; one of: %s" % (module, " ".join(names)))
    if platform == "web":
        run_page_tests(binary, args)
        return
    # A binary for a simulator or for Android runs on a device, through its runner, and a network module's binary runs
    # with its peer's servers, which the device reaches on the host. The binary runs with the environment that the
    # build gives its test (tests.json), as a run of every module's tests does.
    command = [*chosen.runner(), binary]
    tests = unit_runner.load(os.path.join(chosen.directory, "tests.json"), [])
    environment = next((test["environment"] for test in tests if test["name"] == module + "_tests"), {})
    if chosen.web:
        dev.run([emsdk.node(chosen.directory), binary, *args], env=environment)
    elif module in NETWORK_MODULES:
        dev.python("tools.harness.net_peer", *command, *args, env=environment)
    else:
        dev.run([*command, *args], env=environment)


# The configurations that ./dev.sh ci checks, and those it checks when none is named. The debug build checks the
# assertions, which the default build compiles out.
CI_CONFIGURATIONS = ("default", "debug", "asan", "languages")
CI_DEFAULT_CONFIGURATIONS = ("default", "debug")

# The names of the platforms in the run's steps.
PLATFORM_NAMES = {
    "macos": "macOS", "windows": "Windows", "linux": "Linux", "android": "Android", "node_js": "Node.js", "web": "web",
    **{name: platform.system for name, platform in builds.UIKIT_PLATFORMS.items()},
    **{name + "-sim": platform.system + " simulator" for name, platform in builds.UIKIT_PLATFORMS.items()},
}

# The platforms other than the host's that ./dev.sh ci checks on macOS when none is named: Node.js, the web and the
# devices of UIKit's platforms. A simulator's tests run on a simulator device, which a run checks only when it names the
# platform.
CI_DEFAULT_CROSS_PLATFORMS = (*builds.WEB_PLATFORMS, *builds.UIKIT_PLATFORMS)


def ci(argv):
    dev.usage(argv, USAGE["ci"])
    if argv == ["--generate"]:
        for name in sorted(generate.GENERATORS):
            generate.entry(name, ())
        return
    if argv == ["--generated-key"]:
        print(generated_key())
        return
    configure_only = argv[:1] == ["--configure"]
    key = argv[:1] == ["--key"]
    if configure_only or key:
        argv = argv[1:]
    configurations = []
    while argv[:1] and argv[0] in CI_CONFIGURATIONS:
        configurations.append(argv.pop(0))
    platforms = []
    while argv[:1] and argv[0] in builds.PLATFORMS:
        platforms.append(argv.pop(0))
    if argv:
        dev.usage(argv, USAGE["ci"], 1)
    host = builds.host_platform()
    for platform in platforms:
        if platform != host and platform not in builds.CROSS_PLATFORMS:
            dev.fail("%s builds on %s alone" % (platform, PLATFORM_NAMES[platform]))
    # Emscripten's SDK is two gigabytes, which a check of the web's build on one platform is enough to fetch.
    named = bool(platforms)
    platforms = platforms or [host] + (list(CI_DEFAULT_CROSS_PLATFORMS) if dev.darwin() else [])
    # Each step's name, its build, and its work, for each platform and configuration that has a build.
    steps = []
    for platform in platforms:
        for configuration in configurations or CI_DEFAULT_CONFIGURATIONS:
            built = builds.mode_name(configuration, platform)
            if built is None:
                if named:
                    dev.fail("there is no %s build for %s" % (configuration, platform))
                continue
            name = PLATFORM_NAMES[platform] + ("" if configuration == "default" else " " + configuration)
            if platform == "android" or platform in builds.UIKIT_PLATFORMS:
                # The tests of a build for a platform's devices are built and not run.
                steps.append((name + " (build)", built,
                              lambda built=built: builds.build(built, lean=True, keep_going=True)))
            else:
                steps.append((name, built, lambda built=built, platform=platform: unit_tests(
                    built, lean=True, keep_going=True, platform=platform)))
    if key:
        print(fetch_key(any(builds.MODES[built].web for _, built, _ in steps)))
        return
    if configure_only:
        lint.sources()
        for _, built, _ in steps:
            builds.build(built, lean=True, configure_only=True)
        check_budget()
        return
    linting = lint.Background()
    outcomes = []
    for name, _, work in steps:
        print("\nci: %s" % name, flush=True)
        start = time.monotonic()
        status = lint.attempt(work)
        outcomes.append((name, status, "%.0fs" % (time.monotonic() - start)))
    outcomes.append(("lint", linting.finish(), ""))
    print("\nci:")
    width = max(len(name) for name, _, _ in outcomes)
    for name, status, took in outcomes:
        print("    %s  %s  %s" % (name.ljust(width), "ok    " if status == 0 else "FAILED", took))
    sys.exit(1 if any(status for _, status, _ in outcomes) else 0)


# The most that third_party may hold in CI, in megabytes, where it holds what ./dev.sh ci fetched and nothing else: what
# its lean builds, their tests and lint read. A run that holds more fails, so that what a change adds to every run is a
# deliberate act: the budget moves with it. A developer's third_party holds what every command fetched, and is not
# checked. The toolchains that a build compiles with are fetched too, and are not what the budget bounds.
FETCH_BUDGET = 400
TOOLCHAINS = ("emsdk", "android")

# The cache of the generators' runs, which third_party holds and CI restores beside what the run fetched: it is the
# generators' output, and not what the budget bounds.
GENERATED = os.path.relpath(generate.CACHE, checkouts.THIRD_PARTY)

# The number of the largest entries of third_party that a run past the budget lists.
LISTED_ENTRIES = 10


# The files that pin what a lean build fetches and choose which of it it fetches.
FETCH_FILES = ("cmake/dependencies.cmake", "cmake/dependencies_tree_sitter.cmake", "cmake/slang.cmake",
               "cmake/test_data.cmake", "cmake/lean.cmake", "lib/font_bundle/font_bundle.cmake")


def fetch_key(web):
    """Returns a hash of what decides what ./dev.sh ci fetches: the files that pin and choose what its lean builds
    fetch, the pins of lint's checkouts, and with `web`, the version of Emscripten's SDK."""
    import hashlib

    digest = hashlib.sha256()
    for name in FETCH_FILES:
        with open(os.path.join(dev.ROOT, name), "rb") as f:
            digest.update(name.encode() + b"\0" + f.read() + b"\0")
    for name in lint.SOURCES:
        for part in checkouts.CHECKOUTS[name]():
            digest.update(repr(sorted(vars(part).items())).encode() + b"\0")
    if web:
        digest.update(emsdk.VERSION.encode())
    return digest.hexdigest()[:24]


def generated_key():
    """Returns a hash of the keys of the generators' runs with their default arguments, which ./dev.sh ci --generate
    runs."""
    import hashlib

    digest = hashlib.sha256()
    for name in sorted(generate.GENERATORS):
        digest.update(("%s %s\0" % (name, generate.key(name, ()))).encode())
    return digest.hexdigest()[:24]


def size(path):
    """Returns the bytes of the files under `path`, without following links."""
    return sum(os.path.getsize(os.path.join(directory, name)) for directory, _, names in os.walk(path)
               for name in names if not os.path.islink(os.path.join(directory, name)))


def sizes():
    """Returns what third_party holds, as {name: bytes}: each download of the builds (downloads/<name>), and each
    checkout."""
    found = {}
    if not os.path.isdir(checkouts.THIRD_PARTY):
        return found
    for entry in sorted(os.listdir(checkouts.THIRD_PARTY)):
        path = os.path.join(checkouts.THIRD_PARTY, entry)
        if entry == "downloads" and os.path.isdir(path):
            for name in sorted(os.listdir(path)):
                found["downloads/" + name] = size(os.path.join(path, name))
        elif os.path.isdir(path):
            found[entry] = size(path)
    return found


def check_budget():
    """Fails the run under GitHub Actions if third_party holds more than FETCH_BUDGET beside its toolchains
    (TOOLCHAINS), listing its largest entries (LISTED_ENTRIES)."""
    if os.environ.get("GITHUB_ACTIONS") != "true":
        return
    megabytes = lambda size: size / 1e6
    held = {name: size for name, size in sizes().items() if name not in TOOLCHAINS and name != GENERATED}
    budgeted = sum(held.values())
    if megabytes(budgeted) <= FETCH_BUDGET:
        return
    largest = sorted(held.items(), key=lambda entry: -entry[1])[:LISTED_ENTRIES]
    print("\nthird_party's largest entries beside its toolchains:", flush=True)
    for name, size in largest:
        print("    %7.1f MB  %s" % (megabytes(size), name), flush=True)
    dev.fail("third_party holds %.0f MB beside its toolchains (%s), past the budget of %d MB (FETCH_BUDGET in "
             "tools/build/commands.py)" % (megabytes(budgeted), ", ".join(TOOLCHAINS), FETCH_BUDGET))


def application_names(folder):
    """The applications under `folder`, examples or apps, each a directory whose name is its target's."""
    root = os.path.join(dev.ROOT, folder)
    return sorted(name for name in os.listdir(root) if os.path.isdir(os.path.join(root, name)))


def capture_options(args, usage, viewport=None):
    """Takes --screenshot and --seconds from the front of `args`, and --viewport too if `viewport` is a list, which
    takes the viewport's width, height and scale. Returns the screenshot's path or None, the seconds, and the arguments
    that follow them."""
    screenshot = None
    seconds = 4.0
    options = ["--screenshot", "--seconds"] + (["--viewport"] if viewport is not None else [])
    while args[:1] and args[0] in options:
        if len(args) < 2:
            dev.usage([], usage, 1)
        if args[0] == "--screenshot":
            screenshot = os.path.abspath(args[1])
        elif args[0] == "--seconds":
            seconds = float(args[1])
        else:
            size, _, scale = args[1].partition("@")
            width, _, height = size.partition("x")
            if not width.isdigit() or not height.isdigit():
                dev.usage([], usage, 1)
            viewport[:] = [int(width), int(height), float(scale or 1)]
        args = args[2:]
    return screenshot, seconds, args


def run_application(folder, usage, argv, modes):
    """Builds and runs the application under `folder`, examples or apps, that `argv` names, after a configuration of the
    build if it names one, and a platform if it names one of `modes`, with the arguments that follow. Returns the name
    in MODES of the build, with the application's name and the arguments, if the caller runs that build itself, or
    None."""
    dev.usage(argv, usage, None if argv else 1)
    configuration = argv.pop(0) if argv[0] in builds.CONFIGURATIONS else None
    dev.usage(argv, usage, None if argv else 1)
    platform = argv.pop(0) if argv[0] in modes else None
    dev.usage(argv, usage, None if argv else 1)
    mode = builds.mode_name(configuration, platform)
    if mode is None:
        dev.fail("there is no %s build for %s on %s" % (configuration, platform, builds.host_platform()))
    names = application_names(folder)
    if argv[0] not in names:
        dev.fail("no %s named %s; one of: %s" % (folder[:-1], argv[0], " ".join(names)))
    name, args = argv[0], argv[1:]
    if name in builds.EXAMPLE_CHECKOUTS:
        checkouts.fetch(*builds.EXAMPLE_CHECKOUTS[name])
    if platform is None:
        run_supervised(mode, name, args)
        return None
    if platform == "android":
        screenshot, seconds, args = capture_options(args, usage)
        chosen = builds.build(mode, targets=[name])
        status = android.launch(os.path.join(chosen.directory, name + ".apk"), args, screenshot, seconds)
        if status != 0:
            sys.exit(status)
        return None
    if platform == "ios" or platform in builds.SIMULATOR_PLATFORMS:
        from tools.build import device, simulator

        screenshot, seconds, args = capture_options(args, usage)
        chosen = builds.build(mode, targets=[name])
        bundle = os.path.join(chosen.directory, name + ".app")
        if platform == "ios":
            status = device.launch(bundle, args, screenshot, seconds)
        else:
            status = simulator.launch(chosen.platform, bundle, args, screenshot, seconds)
        if status != 0:
            sys.exit(status)
        return None
    return mode, name, args


def run_supervised(mode, name, args, options=()):
    """Builds the application `name` and the prax CLI in the build of `mode`, and runs the application under prax run
    with `options` (tools/prax/prax.cpp), exiting with its status if it fails."""
    chosen = builds.build(mode, targets=[name, "prax"])
    prax = dev.executable(chosen.directory, "prax")
    status = subprocess.call([prax, "run", *options, dev.executable(chosen.directory, name), *args])
    if status != 0:
        sys.exit(status)


def run(argv):
    usage = USAGE["run"]
    dev.usage(argv, usage, None if argv else 1)
    configuration = argv.pop(0) if argv[0] in builds.CONFIGURATIONS else None
    options = []
    while argv[:1] and argv[0] in ("--detach", "--replace"):
        options.append(argv.pop(0))
    dev.usage(argv, usage, None if argv else 1)
    mode = builds.mode_name(configuration, None)
    if mode is None:
        dev.fail("there is no %s build on %s" % (configuration, builds.host_platform()))
    names = application_names("examples") + application_names("apps")
    if argv[0] not in names:
        dev.fail("no example or app named %s; one of: %s" % (argv[0], " ".join(sorted(names))))
    name, args = argv[0], argv[1:]
    if name in builds.EXAMPLE_CHECKOUTS:
        checkouts.fetch(*builds.EXAMPLE_CHECKOUTS[name])
    run_supervised(mode, name, args, options)


def app(argv):
    run_application("apps", USAGE["app"], argv, ("ios", "android", *builds.SIMULATOR_PLATFORMS))


def example(argv):
    chosen = run_application("examples", USAGE["example"], argv, ("web", "ios", "android", *builds.SIMULATOR_PLATFORMS))
    if chosen is None:
        return
    mode, name, args = chosen
    viewport = [960, 720, 1]
    screenshot, seconds, args = capture_options(args, USAGE["example"], viewport)
    chosen = builds.build(mode, targets=[name])
    page = os.path.join(chosen.directory, name + ".html")
    if screenshot:
        capture_page(page, args, screenshot, seconds, tuple(viewport))
    else:
        serve_page(page, args)


def page_url(server, page, args):
    """The URL of `page` on the server. Its query passes `args` to the program, and with them every environment variable
    whose name begins with PR_, so that the page chooses the backends that a native run would (examples/shell.html)."""
    from urllib.parse import urlencode

    from tools.browsers import browsers

    url = "http://127.0.0.1:%d%s" % (server.server_address[1], browsers.url_of(page))
    query = [(name, value) for name, value in sorted(os.environ.items()) if name.startswith("PR_")]
    query += [("arg", a) for a in args]
    return url + ("?" + urlencode(query) if query else "")


def serve_page(page, args):
    """Serves the checkout, which holds the build, and opens `page` in the system's browser until interrupted."""
    import time
    import webbrowser

    from tools.browsers import browsers

    server = browsers.Server()
    url = page_url(server, page, args)
    print("serving %s until interrupted" % url, flush=True)
    webbrowser.open(url)
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        server.shutdown()


class ChromePage:
    """A page of headless Chrome at 960x720, or at `viewport`, a width, a height and the pixels of each CSS pixel,
    driven through the DevTools protocol, so that the page's animation frames and media run as they do in a window. It
    keeps the messages that the page logs. Use it in a `with` statement, which serves the checkout and stops Chrome at
    the end."""

    def __init__(self, viewport=(960, 720, 1)):
        self.viewport = viewport

    def __enter__(self):
        import json
        import tempfile
        import time
        import urllib.request

        from tools.browsers import browsers, probe, websocket

        chrome = browsers.BROWSERS["chrome"]
        if not chrome.installed(None):
            dev.fail("this needs Chrome, which is not installed")
        self.server = browsers.Server()
        self.logged = []
        self.serial = 0
        self.profile = tempfile.TemporaryDirectory()
        port = probe.free_port()
        self.process = browsers.start([chrome.path(None), "--headless=new",
                                       "--window-size=%d,%d" % self.viewport[:2],
                                       "--hide-scrollbars", "--autoplay-policy=no-user-gesture-required",
                                       "--remote-debugging-port=%d" % port] +
                                      browsers.chrome_arguments(self.profile.name) + ["about:blank"])
        try:
            target = None
            deadline = time.monotonic() + 30
            while target is None:
                try:
                    with urllib.request.urlopen("http://127.0.0.1:%d/json/list" % port, timeout=1) as response:
                        pages = [t for t in json.loads(response.read()) if t["type"] == "page"]
                        target = pages[0]["webSocketDebuggerUrl"] if pages else None
                except OSError:
                    pass
                if target is None:
                    if time.monotonic() > deadline:
                        dev.fail("Chrome offered no page")
                    time.sleep(0.1)
            self.connection = websocket.connect(target, 1)
            self.call("Runtime.enable")
            self.call("Page.enable")
            self.call("Emulation.setDeviceMetricsOverride",
                      {"width": self.viewport[0], "height": self.viewport[1],
                       "deviceScaleFactor": self.viewport[2], "mobile": False})
        except BaseException:
            self.__exit__(None, None, None)
            raise
        return self

    def __exit__(self, *_):
        from tools.browsers import browsers

        connection = getattr(self, "connection", None)
        if connection is not None:
            connection.close()
        browsers.stop(self.process)
        self.profile.cleanup()
        self.server.shutdown()

    def message(self):
        """Returns the next message from Chrome, or None if none arrives within a second. A message of the console, and
        an exception that the page did not catch, is kept in `logged`."""
        import json
        import socket

        try:
            answer = json.loads(self.connection.receive())
        except (socket.timeout, TimeoutError):
            return None
        if answer.get("method") == "Runtime.consoleAPICalled":
            self.logged.append(" ".join(str(argument.get("value", argument.get("description", "")))
                                        for argument in answer["params"]["args"]))
        elif answer.get("method") == "Runtime.exceptionThrown":
            details = answer["params"]["exceptionDetails"]
            exception = details.get("exception", {})
            self.logged.append("uncaught: " + exception.get("description", details.get("text", "")))
        return answer

    def call(self, method, parameters=None):
        """Calls a method and returns its result."""
        import json

        self.serial += 1
        self.connection.send(json.dumps({"id": self.serial, "method": method, "params": parameters or {}}))
        while True:
            answer = self.message()
            if answer is not None and answer.get("id") == self.serial:
                if "error" in answer:
                    dev.fail("%s: %s" % (method, answer["error"]))
                return answer["result"]

    def open(self, page, args):
        """Navigates to `page`, built under the checkout, with `args` in its query."""
        self.call("Page.navigate", {"url": page_url(self.server, page, args)})


def capture_page(page, args, png, seconds, viewport=(960, 720, 1)):
    """Captures `page` in headless Chrome at `viewport` (ChromePage) into `png` once it has run for `seconds`, in real
    time, and prints the messages that the page logged."""
    import base64
    import time

    with ChromePage(viewport) as chrome:
        chrome.open(page, args)
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            chrome.message()
        shot = chrome.call("Page.captureScreenshot", {"format": "png"})
        with open(png, "wb") as f:
            f.write(base64.b64decode(shot["data"]))
    for line in chrome.logged:
        print(line)
    print("wrote %s" % png)


# The seconds that a page's tests may run before they fail as stalled.
PAGE_TEST_TIMEOUT = 300


def run_page_tests(page, args):
    """Runs the page tests of `page` (pr_page_tests) in headless Chrome, prints what they logged, and fails if they
    fail."""
    import time

    print("page tests: %s" % os.path.basename(page), flush=True)
    status = None
    with ChromePage() as chrome:
        chrome.open(page, args)
        deadline = time.monotonic() + PAGE_TEST_TIMEOUT
        printed = 0
        while status is None and time.monotonic() < deadline:
            chrome.message()
            for line in chrome.logged[printed:]:
                if line.startswith("pr-page-tests-exit "):
                    status = line.split()[1]
                else:
                    print(line, flush=True)
            printed = len(chrome.logged)
    if status is None:
        dev.fail("%s stalled for %d seconds" % (os.path.basename(page), PAGE_TEST_TIMEOUT))
    if status != "0":
        dev.fail("%s failed with status %s" % (os.path.basename(page), status))


def clean(argv):
    dev.usage(argv, USAGE["clean"])
    for chosen in builds.MODES.values():
        shutil.rmtree(chosen.directory, ignore_errors=True)
        shutil.rmtree(chosen.lean().directory, ignore_errors=True)
    for directory in (builds.AB, builds.PACKAGE):
        shutil.rmtree(directory, ignore_errors=True)

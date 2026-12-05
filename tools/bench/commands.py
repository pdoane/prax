"""`./dev.sh bench` and `profile`: the benchmarks (registry.py), their A/B comparisons, and where a harness spends its
time."""

import os
import re
import subprocess
import sys

from tools import dev
from tools.bench import browser
from tools.bench import perf
from tools.bench import registry
from tools.bench import terminals as terminal_apps
from tools.build import ab
from tools.build import build as builds
from tools.fetch import checkouts

USAGE = {
    "bench": """\
./dev.sh bench list
    what each benchmark measures, and whether browsers run it
./dev.sh bench ab [name...] [--base REF | --base-dir DIR] [--runs N] [--all] [--threshold PERCENT] [args...]
    what a change does: the benchmarks named, or every one, on the harnesses of the base and of the working tree,
    compared on instructions. The base is REF, which is HEAD with changes in the tree and HEAD^ without, or the sources
    in DIR: a worktree, or a copy of the tree made before the change, for a base that is not a commit. Prints the
    measures that changed past their runs' spread, two runs a side by default (--runs), and the measures whose runs
    disagree; --all prints every measure
./dev.sh bench [name...] [args...]
    the benchmarks named, or every one, run once on the working tree's harnesses, and their measures, the other
    engines' beside the engine's where a benchmark runs them. Nothing is recorded. Other arguments go to the
    benchmarks' runs, as in --renderer cpu for draw
./dev.sh bench browser [name...] [--browser NAME]... [--timeout S] [--serve] [--engine NAME]
    the benchmarks that browsers run, or those named, timed in pr_shell and in every browser installed, or those
    named, side by side, and each browser's time as a multiple of the engine's. Nothing is recorded. --serve serves one
    benchmark's page to open by hand. --engine runs pr_shell on that script engine, as --engine does for a scripted
    benchmark's run
./dev.sh bench kept [name...] [--count N] [--engine NAME]
    what N runs of each case of those benchmarks keep, which must stay flat as N grows
./dev.sh bench terminals [workload...] [--terminal NAME]... [--runs N]
    macOS: the terminals benchmark's workloads, or those whose names start with a workload named, in the Prax terminal
    app and in every terminal application installed, or those named, end to end, one terminal at a time in one
    session each: the throughput of each workload or the cost of a second of a paced one, and the CPU time, energy,
    GPU time and peak memory of the terminal's processes, as medians of N runs (2) after a warm-up, and each
    terminal's memory at idle and after its scrollback fills. Only this command runs it. Nothing is recorded""",
    "profile": """\
./dev.sh profile [--optimized] [--base REF] [--seconds N] [--under NAME] [--rows N] <harness> [args...]
./dev.sh profile [--optimized] [--base REF] [--seconds N] [--under NAME] [--rows N] [--engine NAME] bench <name> <case>
./dev.sh profile --gpu [--seconds N] <harness> [args...]
    where a harness of the default build spends its time, by function and by the innermost inlined line, or with
    --optimized, of the profile build: the code of the release build that the benchmarks measure, whose link-time
    optimization inlines across libraries, with line tables (tools/bench/profile.py, macOS), and with --base, the same harness of REF beside it, as shares of each side's
    samples. A frame_bench case or the invalidation harness's --element narrows it. `bench` runs one case of a scripted
    benchmark, as in ./dev.sh profile bench layout "cards style", over and over in pr_shell, on the script engine that --engine names. --gpu records the
    harness's work on the GPU instead (tools/bench/gpu_profile.py, macOS): each encoder's time on each stage, the code
    size of the shaders that it compiled, and the registers that their pipelines spilled, as in ./dev.sh profile --gpu
    draw_bench --collection work terminal""",
    "disasm": """\
./dev.sh disasm [default|debug|release|asan|tsan] <target> <name>
    the machine code of each function of a target of the build whose demangled name contains NAME, as in
    ./dev.sh disasm asan js_tests opCall: builds the target in that build (the default build if none is named), and
    prints each function's instructions, as the platform's objdump disassembles them""",
}


# The options whose value may also be a benchmark's name, as the script engine js is.
VALUED = ("--engine",)


def split(args):
    """Returns the benchmarks that `args` name, and the rest of the arguments. An option's value is no name."""
    names, rest = [], []
    for i, arg in enumerate(args):
        valued = i > 0 and args[i - 1] in VALUED
        (names if arg in registry.BY_NAME and not valued else rest).append(arg)
    return names, rest


def fetch(names):
    """Fetches what the benchmarks read. The real pages are taken only if there are none, so that a run stays quick and
    needs no network."""
    for checkout in sorted({name for bench in registry.named(names) for name in bench.fetch}):
        checkouts.fetch(checkout, pages_args=("--if-empty",))


def harnesses(names):
    """The build's targets that the benchmarks run."""
    return sorted({target for bench in registry.named(names) for target in bench.harnesses})


def build(targets):
    """Builds the `targets` of the release build, such as the benchmarks' harnesses."""
    builds.configure(dev.ROOT, builds.RELEASE, "Release")
    present = builds.build_targets(builds.RELEASE)
    missing = [target for target in targets if target not in present]
    if missing:
        dev.fail("the build has no %s, which tools/bench/CMakeLists.txt builds only where its tools are installed"
                 % ", ".join(missing))
    dev.run(["cmake", "--build", builds.RELEASE] + [part for target in targets for part in ("--target", target)])


def power():
    """Says if the machine runs on battery, which caps the clocks. That moves the times and cycles that a run reports,
    not its instructions."""
    if not dev.darwin():
        return
    listing = subprocess.run(["pmset", "-g", "ps"], capture_output=True, text=True).stdout
    source = re.search(r"Now drawing from '(.*)'", listing)
    if source and source.group(1) != "AC Power":
        print("power: %s -- the clocks are capped, which moves times and cycles, not instructions" % source.group(1))


def run(args):
    """Runs the benchmarks once on the release build's harnesses and prints their measures. Arguments that are not a
    benchmark's name go to the benchmarks' runners."""
    names, rest = split(args)
    # The checkouts first, because the build has a benchmark's harness only where they are there.
    fetch(names)
    build(harnesses(names))
    power()
    sys.exit(0 if perf.run(names, builds.RELEASE, rest) else 1)


def compare(args):
    """A/B: runs the benchmarks on the base's harnesses and on the working tree's, and reports what changed."""
    ref = directory = None
    runs = 2
    threshold = perf.THRESHOLD
    everything = False
    rest = []
    arguments = iter(args)
    for argument in arguments:
        if argument in ("--base", "--base-dir", "--runs", "--threshold"):
            value = next(arguments, None) or dev.fail(argument + " takes a value")
            if argument == "--base":
                ref = value
            elif argument == "--base-dir":
                directory = value
            elif argument == "--runs":
                runs = max(1, int(value))
            else:
                threshold = float(value)
        elif argument == "--all":
            everything = True
        else:
            rest.append(argument)
    names, rest = split(rest)
    fetch(names)
    build(harnesses(names))
    base = ab.Base(ref, directory)
    base_bin, absent = base.harnesses(harnesses(names), builds.MODES["release"])
    # A benchmark whose harness the base's build does not have, such as one that a later commit added, has nothing to
    # compare with.
    compared = []
    for bench in registry.named(names):
        lacking = [target for target in bench.harnesses if target in absent]
        if lacking:
            print("%s: not compared, because the base's build has no %s" % (bench.name, ", ".join(lacking)), flush=True)
        else:
            compared.append(bench.name)
    if not compared:
        dev.fail("no benchmark has a harness in both builds")
    power()
    perf.ab(compared, base_bin, base.label, builds.RELEASE, runs, threshold, everything, rest)


def scripted(command, args):
    """The scripted benchmarks in pr_shell and in browsers (browser), or what their cases keep (kept), on the release
    build."""
    names, rest = split(args)
    benches = perf.scripted_named(names)
    names = [bench.name for bench in benches]
    # The system's WebKit runs in a window of the build's own.
    build(harnesses(names) + (["webkit_host"] if command == "browser" and dev.darwin() else []))
    power()
    fetch(names)
    options = {"--browser": [], "--timeout": 300, "--serve": False, "--count": 100, "--engine": None}
    arguments = iter(rest)
    for argument in arguments:
        if argument == "--serve":
            options[argument] = True
        elif argument == "--browser":
            options[argument].append(next(arguments, None) or dev.fail("--browser names a browser"))
        elif argument == "--engine":
            options[argument] = next(arguments, None) or dev.fail("--engine names a script engine")
        elif argument in ("--timeout", "--count"):
            options[argument] = int(next(arguments, None) or dev.fail(argument + " takes a number"))
        else:
            dev.usage([], USAGE["bench"], 1)
    if command == "browser":
        sys.exit(browser.main(benches, options["--browser"], builds.RELEASE, options["--timeout"],
                               options["--serve"], options["--engine"]))
    perf.kept(benches, builds.RELEASE, options["--count"], options["--engine"])


def terminals(args):
    """The terminal applications end to end, on the release build's terminal app."""
    if not dev.darwin():
        print("terminals: the terminals benchmark runs on macOS only; skipped")
        return
    names = []
    workloads = []
    runs = terminal_apps.RUNS
    arguments = iter(args)
    for argument in arguments:
        if argument in ("--terminal", "--runs"):
            value = next(arguments, None) or dev.fail(argument + " takes a value")
            if argument == "--terminal":
                names.append(value)
            else:
                runs = max(1, int(value))
        elif argument.startswith("--"):
            dev.usage([], USAGE["bench"], 1)
        else:
            workloads.append(argument)
    build(["terminal", "terminal_feed"])
    power()
    sys.exit(terminal_apps.main(names, workloads, runs, builds.RELEASE,
                                dev.executable(builds.RELEASE, "terminal_feed")))


def bench(argv):
    dev.usage(argv, USAGE["bench"])
    if argv[:1] == ["list"]:
        print(registry.table())
    elif argv[:1] == ["ab"]:
        compare(argv[1:])
    elif argv[:1] == ["terminals"]:
        terminals(argv[1:])
    elif argv[:1] in (["browser"], ["kept"]):
        scripted(argv[0], argv[1:])
    else:
        run(argv)


def disasm(argv):
    """Prints the machine code of the functions of a built target whose names contain a name."""
    dev.usage(argv, USAGE["disasm"])
    name = "default"
    if argv[:1] and argv[0] in builds.MODES:
        name, argv = argv[0], argv[1:]
    if len(argv) != 2:
        dev.usage(argv, USAGE["disasm"], 1)
    target, wanted = argv
    chosen = builds.build(name, [target])
    binary = dev.executable(chosen.directory, target)
    command = ["objdump", "--disassemble", "--demangle", "--no-show-raw-insn", binary]
    if dev.darwin():
        command = ["xcrun"] + command
    listing = dev.output(command)
    # A function's listing begins with a line "<address> <name>:" and ends at a blank line.
    printing = False
    found = 0
    for line in listing.splitlines():
        header = re.match(r"^[0-9a-f]+ <(.*)>:$", line)
        if header:
            printing = wanted in header.group(1)
            found += printing
        elif not line.strip():
            printing = False
        if printing:
            print(line)
    if found == 0:
        dev.fail("%s has no function whose name contains %s" % (target, wanted))


def profile(argv):
    dev.usage(argv, USAGE["profile"])
    ref = None
    gpu = False
    options = []
    engine = None
    mode = builds.MODES["default"]
    while argv[:1] in (["--base"], ["--seconds"], ["--under"], ["--rows"], ["--gpu"], ["--engine"], ["--optimized"]):
        if argv[0] in ("--gpu", "--optimized"):
            gpu = gpu or argv[0] == "--gpu"
            if argv[0] == "--optimized":
                mode = builds.MODES["profile"]
            argv = argv[1:]
            continue
        if len(argv) < 2:
            dev.usage(argv, USAGE["profile"], 1)
        if argv[0] == "--base":
            ref = argv[1]
        elif argv[0] == "--engine":
            engine = argv[1]
        else:
            options += argv[:2]
        argv = argv[2:]
    if not argv:
        dev.usage(argv, USAGE["profile"], 1)
    harness, args = argv[0], argv[1:]
    # The build's debug information names the lines that a harness spends its time in.
    builds.configure(dev.ROOT, mode.directory, mode.build_type, mode.flags, entries=mode.cache_entries())
    if harness == "bench":
        if len(args) != 2:
            dev.usage(argv, USAGE["profile"], 1)
        fetch([args[0]])
        args = perf.case_args(args[0], args[1], mode.directory, engine=engine)
        harness = "pr_shell"
    dev.run(["cmake", "--build", mode.directory, "--target", harness])
    if gpu:
        if ref or any(option in options for option in ("--under", "--rows")):
            dev.usage(argv, USAGE["profile"], 1)
        dev.python("tools.bench.gpu_profile", "--binary", dev.executable(mode.directory, harness), *options, "--", *args)
        return
    base_binary = []
    if ref:
        base = ab.Base(ref)
        directory = os.path.join(builds.AB, "profile")
        base.compile(directory, mode, [harness], log=os.path.join(builds.AB, "profile.log"))
        base_binary = ["--base-binary", dev.executable(directory, harness)]
    dev.python("tools.bench.profile", "--binary", dev.executable(mode.directory, harness), *base_binary, *options,
               "--", *args)

"""`./dev.sh bench` and `profile`: the benchmarks (registry.py), their A/B comparisons, and where a harness spends its
time."""

import os
import re
import shutil
import subprocess
import sys

from tools import dev
from tools.bench import perf
from tools.bench import registry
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
./dev.sh bench kept [name...] [--count N]
    what N runs of each case of those benchmarks keep, which must stay flat as N grows""",
    "profile": """\
./dev.sh profile [--base REF] [--seconds N] [--under NAME] [--rows N] <harness> [args...]
./dev.sh profile [--base REF] [--seconds N] [--under NAME] [--rows N] bench <name> <case>
./dev.sh profile --gpu [--seconds N] <harness> [args...]
    where a harness of the profile build spends its time, by function and by the innermost inlined line: the code of
    the release build that the benchmarks measure, whose link-time optimization inlines across libraries, with line
    tables (tools/bench/profile.py, macOS and Windows), and with --base, the same harness of REF beside it, as shares of each side's
    samples. A frame_bench case or the invalidation harness's --element narrows it. `bench` runs one case of a scripted
    benchmark, as in ./dev.sh profile bench layout "cards style", over and over in pr_shell. --gpu records the
    harness's work on the GPU instead (tools/bench/gpu_profile.py, macOS): each encoder's time on each stage, the code
    size of the shaders that it compiled, and the registers that their pipelines spilled, as in ./dev.sh profile --gpu
    draw_bench --collection work terminal""",
    "disasm": """\
./dev.sh disasm [default|debug|release|asan|tsan] <target> <name>
    the machine code of each function of a target of the build whose demangled name contains NAME, as in
    ./dev.sh disasm asan js_tests opCall: builds the target in that build (the default build if none is named), and
    prints each function's instructions, as the platform's objdump disassembles them""",
}


def split(args):
    """Returns the benchmarks that `args` name, and the rest of the arguments."""
    names, rest = [], []
    for arg in args:
        (names if arg in registry.BY_NAME else rest).append(arg)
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


def asks_help(args):
    """Prints the usage and exits if `args`, the arguments of a subcommand that builds before it runs, ask for help
    anywhere among them, before anything is built."""
    for argument in args:
        if argument in ("-h", "--help"):
            dev.usage([argument], USAGE["bench"])


def compare(args):
    """A/B: runs the benchmarks on the base's harnesses and on the working tree's, and reports what changed."""
    ref = directory = None
    runs = 2
    threshold = perf.THRESHOLD
    everything = False
    rest = []
    asks_help(args)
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


def kept(args):
    """What the cases of the scripted benchmarks keep, on the release build."""
    asks_help(args)
    names, rest = split(args)
    benches = perf.scripted_named(names)
    names = [bench.name for bench in benches]
    build(harnesses(names))
    power()
    fetch(names)
    count = 100
    arguments = iter(rest)
    for argument in arguments:
        if argument == "--count":
            count = int(next(arguments, None) or dev.fail(argument + " takes a number"))
        else:
            dev.usage([], USAGE["bench"], 1)
    perf.kept(benches, builds.RELEASE, count)


def bench(argv):
    dev.usage(argv, USAGE["bench"])
    if argv[:1] == ["list"]:
        print(registry.table())
    elif argv[:1] == ["ab"]:
        compare(argv[1:])
    elif argv[:1] == ["kept"]:
        kept(argv[1:])
    else:
        run(argv)


def llvm_tool(name):
    """Returns the path of one of LLVM's tools, from the path or LLVM's installer's directory."""
    found = shutil.which(name) or os.path.join(builds.CLANG_CL_DIRECTORIES[0], name + ".exe")
    if not os.path.exists(found):
        dev.fail("%s is required (LLVM's installer: winget install LLVM.LLVM)" % name)
    return found


def disasm_windows(binary, wanted):
    """Prints the machine code of the functions of a Windows program whose names contain `wanted`: its PDB names each
    function's section, offset and size, which LLVM's pdbutil reads, and llvm-objdump disassembles each range. A
    function inlined whole into another has no code of its own; the function that it inlined into names it."""
    pdb = os.path.splitext(binary)[0] + ".pdb"
    if not os.path.exists(pdb):
        dev.fail("%s has no PDB; the profile build's programs have one" % binary)
    sections = {}
    for line in dev.output([llvm_tool("llvm-objdump"), "--section-headers", binary]).splitlines():
        match = re.match(r"\s*(\d+)\s+\S+\s+[0-9a-f]+\s+([0-9a-f]+)\s", line)
        if match:
            sections[int(match.group(1)) + 1] = int(match.group(2), 16)
    symbols = dev.output([llvm_tool("llvm-pdbutil"), "dump", "--symbols", pdb]).splitlines()
    found = 0
    for index, line in enumerate(symbols):
        match = re.search(r"S_[GL]PROC32 \[size = \d+\] `(.*)`$", line)
        if not match or wanted not in match.group(1) or index + 1 >= len(symbols):
            continue
        where = re.search(r"addr = (\d+):(\d+), code size = (\d+)", symbols[index + 1])
        if not where:
            continue
        start = sections[int(where.group(1))] + int(where.group(2))
        found += 1
        print("%s:" % match.group(1))
        listing = dev.output([llvm_tool("llvm-objdump"), "--disassemble", "--no-show-raw-insn", "--no-leading-addr",
                              "--start-address=%#x" % start, "--stop-address=%#x" % (start + int(where.group(3))),
                              binary])
        print("\n".join(line for line in listing.splitlines()[4:] if line.strip()))
        print()
    if found == 0:
        dev.fail("%s has no function whose name contains %s" % (binary, wanted))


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
    if dev.WINDOWS:
        disasm_windows(binary, wanted)
        return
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
    mode = builds.MODES["profile"]
    while argv[:1] in (["--base"], ["--seconds"], ["--under"], ["--rows"], ["--gpu"]):
        if argv[0] == "--gpu":
            gpu = True
            argv = argv[1:]
            continue
        if len(argv) < 2:
            dev.usage(argv, USAGE["profile"], 1)
        if argv[0] == "--base":
            ref = argv[1]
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
        args = perf.case_args(args[0], args[1], mode.directory)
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

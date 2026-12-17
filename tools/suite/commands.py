"""`./dev.sh suite`: the suites (registry.py), and their A/B runs against a base."""

import hashlib
import os
import sys
import time

from tools import dev
from tools.build import ab
from tools.build import build as builds
from tools.fetch import checkouts
from tools.suite import registry

USAGE = {
    "suite": """\
./dev.sh suite list
    each suite, in a line, and whether it is checked out
./dev.sh suite [debug|asan] [name] [args...]
    one suite, or every suite that is checked out, past any that fails. Extra arguments go to that suite's runner.
    A whole run, with no arguments, keeps each case's outcome in the build's suites/<name>.json, and the whole run
    before it in suites/<name>.previous.json, so that what changed a scoreboard can be found with --against
    --match <glob> narrows the run to the cases that the glob names and prints their answers whole. Given more than
    once, the run takes the cases that any of the globs names. `debug` and `asan` run that build's harnesses
./dev.sh suite <name> --ab [--base REF | --base-dir DIR] [args...]
    a suite's run, with each case that passes more or fewer tests than at the base: REF, which is HEAD with changes in
    the tree and HEAD^ without, or the sources in DIR. A commit's harnesses are built once, and its results are kept
    by commit, so a base commit runs once
Each run says how long it took, and an A/B run how long the base's run took, when the base runs.""",
}


def run(suite, args, env, cwd=dev.ROOT, check=True, out=None, label=None):
    """Runs the suite's runner with `args`, from `cwd`, with the harnesses of the build that `env` names, and then says
    how long the run took, as `label` names it, the suite's name by default."""
    command = [sys.executable, "-m", suite.runner[0], *suite.runner[1:], *args]
    started = time.monotonic()
    try:
        return dev.run(command, cwd=cwd, env=env, check=check, stdout=out, stderr=out)
    finally:
        print("--- %s took %.0f s" % (label or suite.name, time.monotonic() - started), flush=True)


def whole_run(suite, mode):
    """Returns the arguments of a whole run of the suite, the run that writes its scoreboard: none, or for a runner that
    writes outcomes, --json with where they are kept. The outcomes of the whole run before move aside, rather than
    being overwritten, so that the two can be compared."""
    if not suite.outcomes:
        return []
    kept = os.path.join(mode.directory, "suites", suite.name + ".json")
    os.makedirs(os.path.dirname(kept), exist_ok=True)
    if os.path.exists(kept):
        os.replace(kept, os.path.join(mode.directory, "suites", suite.name + ".previous.json"))
    return ["--json", kept]


def compare(suite, args, mode):
    """The working tree's run of the suite on the build `mode`, with each case that passes more or fewer tests than the
    base's. The base runs with every harness of the suite built from the base as `mode` is, assertions and all, and
    with the base's runner. A base commit's results are kept by commit, build and selection, which a run's other
    arguments may narrow, so the base runs once."""
    ref = directory = None
    rest = []
    arguments = iter(args)
    for argument in arguments:
        if argument == "--base":
            ref = next(arguments, None) or dev.fail("--base names a commit")
        elif argument == "--base-dir":
            directory = next(arguments, None) or dev.fail("--base-dir names a directory")
        else:
            rest.append(argument)
    base = ab.Base(ref, directory)
    selection = hashlib.sha1(" ".join(rest).encode()).hexdigest()[:12]
    results = os.path.join(builds.AB, "suites", mode.name, base.sha or "directory",
                           "%s-%s.json" % (suite.name, selection))
    if base.directory or not os.path.exists(results):
        harnesses, absent = base.harnesses(suite.harnesses, mode)
        if absent:
            dev.fail("the base's build has no %s, which the suite runs" % ", ".join(absent))
        runner = base.runner()
        os.makedirs(os.path.dirname(results), exist_ok=True)
        print("--- %s at %s%s" % (suite.name, base.label, "" if base.directory else ", once for this commit"),
              flush=True)
        # A run fails while the base fails cases, which the comparison is for. Its output is kept beside its results,
        # so that a base whose results look wrong can be read.
        partial = results + ".partial"
        with open(results + ".log", "w") as log:
            run(suite, ["--json", partial, *rest], dict(mode.environment(), PR_BUILD=harnesses), cwd=runner,
                check=False, out=log, label="%s at %s" % (suite.name, base.label))
        if not os.path.exists(partial):
            with open(results + ".log") as log:
                print("".join(log.readlines()[-20:]), end="")
            dev.fail("the base's run of %s wrote no results" % suite.name)
        os.replace(partial, results)
    run(suite, ["--against", results, *rest], mode.environment())


def gc_stress(name, args, mode):
    """Runs the suite `name` plainly, writing its outcomes beside the build, then runs it again with a collection at
    every safepoint, and reports the cases that lose tests or change status between the two (./dev.sh stress gc). A
    difference points to a value that nothing roots, a wrapper that dies with work pending, or, in a build with
    assertions, a missing write barrier. Timeouts are ignored, because collecting at every safepoint slows every case.
    Returns true if the second run passed."""
    suite = registry.named(name)
    if suite.unsupported:
        dev.fail("%s does not run on this platform: %s" % (suite.name, suite.unsupported))
    checkouts.fetch(*suite.checkouts)
    mode = builds.build(mode.name, suite.harnesses)
    selection = hashlib.sha1(" ".join(args).encode()).hexdigest()[:12]
    plain = os.path.join(mode.directory, "stress", "%s-%s.json" % (suite.name, selection))
    os.makedirs(os.path.dirname(plain), exist_ok=True)
    with open(plain + ".log", "w") as log:
        run(suite, ["--json", plain, *args], mode.environment(), check=False, out=log,
            label="%s, plain" % suite.name)
    if not os.path.exists(plain):
        dev.fail("the plain run of %s wrote no results; its log is %s" % (suite.name, plain + ".log"))
    return run(suite, ["--gc-stress", "--against", plain, "--ignore-timeouts", *args], mode.environment(), check=False,
               label="%s, under stress" % suite.name) == 0


def listing():
    """Prints each suite and its summary, and marks those that are not checked out or do not run here."""
    width = max(len(each.name) for each in registry.SUITES)
    for each in registry.SUITES:
        checked_out = all(os.path.exists(os.path.join(dev.ROOT, "third_party", path)) for path in each.corpus)
        note = " (not on this platform)" if each.unsupported else "" if checked_out else " (not checked out)"
        print("%s  %s%s" % (each.name.ljust(width), each.summary, note))


def suite(argv):
    dev.usage(argv, USAGE["suite"])
    if argv[:1] == ["list"]:
        listing()
        return
    mode = builds.build(argv.pop(0) if argv[:1] in (["debug"], ["asan"]) else None)
    env = mode.environment()
    if not argv:
        # Every suite runs, whichever fail, and the run fails after them if any did.
        failed = []
        for each in registry.SUITES:
            if each.unsupported:
                print("--- %s: not run on this platform: %s" % (each.name, each.unsupported), flush=True)
                continue
            if not each.ready(env["PR_BUILD"]):
                print("--- %s: not checked out or not built; ./dev.sh suite %s fetches and runs it"
                      % (each.name, each.name), flush=True)
                continue
            print("--- " + each.name, flush=True)
            if run(each, whole_run(each, mode), env, check=False) != 0:
                failed.append(each.name)
        if failed:
            dev.fail("failed: " + " ".join(failed))
        return
    chosen = registry.named(argv[0])
    if chosen.unsupported:
        dev.fail("%s does not run on this platform: %s" % (chosen.name, chosen.unsupported))
    args = argv[1:]
    checkouts.fetch(*chosen.checkouts)
    if "--ab" in args:
        compare(chosen, [arg for arg in args if arg != "--ab"], mode)
    else:
        run(chosen, args or whole_run(chosen, mode), env)

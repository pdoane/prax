"""The stress tests: the slow tests, which ./dev.sh test, the fast loop, does not run.

A stress test passes or fails, as a unit test does, and is one because it is slow: it walks every point at which a fault
can come, inputs made at random or damaged at every byte, or runs as long as its caller asks, or it reads what the unit
tests do not fetch, as a whole corpus. A module's stress test is doctest's cases in stress_<module>[_<topic>].cpp,
beside the module's unit tests, which pr_module_stress builds as <module>_stress and the unit tests do not run. A tool's
stress test is a unittest module, stress_<topic>.py, beside the tool's tests. `./dev.sh stress <name>` builds what a
test runs, fetches what it reads, and runs it.
"""

import argparse
import sys

from tools import dev
from tools.fetch import checkouts as fetched


class Stress:
    """A stress test. `harnesses` are the build's targets that it runs, and `run(mode, args)` its runner, given the
    build and the arguments after its name, which returns true if it passed. A test that is `named` runs only when it is
    named, as one that needs an argument does."""

    def __init__(self, name, summary, harnesses, run, named=False):
        self.name = name
        self.summary = summary
        self.harnesses = harnesses
        self.run = run
        self.named = named


def module(name, summary, others=()):
    """The stress test of the module `name`: its program, <name>_stress, and the build's `others` that it starts. Its
    runner takes --minutes M, which each case that runs for a time goes on for, and --seed S, the one seed that a case
    that draws from seeds runs (tools/harness/stress.h); the other arguments go to doctest, as -tc names cases."""
    program = name + "_stress"

    def run(mode, args):
        parser = argparse.ArgumentParser(prog="./dev.sh stress " + name)
        parser.add_argument("--minutes", type=float)
        parser.add_argument("--seed", type=int)
        known, rest = parser.parse_known_args(args)
        environment = {}
        if known.minutes is not None:
            environment["PR_STRESS_MINUTES"] = str(known.minutes)
        if known.seed is not None:
            environment["PR_STRESS_SEED"] = str(known.seed)
        return dev.run([dev.executable(mode.directory, program), *rest], env=environment, check=False) == 0

    return Stress(name, summary, (program, *others), run)


def tool(name, summary, module, checkouts, harnesses):
    """The stress test of a tool: the unittest module `module`, which reads the `checkouts` (tools/fetch/checkouts.py)
    and drives the build's `harnesses`. Its arguments go to unittest, as -k names tests."""

    def run(mode, args):
        fetched.fetch(*checkouts)
        return dev.run([sys.executable, "-m", module, *args], env=mode.environment(), check=False) == 0

    return Stress(name, summary, harnesses, run)


def gc(mode, args):
    """Runs a suite plainly and with lib/js collecting at every safepoint, and reports the cases that differ."""
    from tools.suite import commands
    if not args:
        dev.fail("./dev.sh stress gc names a suite whose runner collects at every safepoint: test262 or wpt")
    return commands.gc_stress(args[0], args[1:], mode)


STRESSES = [
    module("path", "fills and combinations over random shapes"),
    module("zstd", "the decoder over streams with each byte flipped and each prefix"),
    module("brotli", "the decoder over streams with each byte flipped and each prefix"),
    module("lzfse", "the decoder over streams with each byte flipped and each prefix"),
    module("webp", "the decoder over files with each byte flipped and each prefix"),
    module("av1", "the decoder over aomenc's bitstreams with each byte flipped and each prefix"),
    module("image", "the AVIF codec over files of each structure with each byte flipped and each prefix"),
    module("font", "a math font's MATH table cut to every length"),
    module("text", "Prax's own shaper beside HarfBuzz over random text in each script that it shapes"),
    module("storage", "the database through random batches, a power loss or damage at every write, and processes "
           "killed at random", others=("storage_worker",)),
    module("mail", "the engine through each scenario with a fault at every command and every write of its store"),
    module("courier_mail", "Courier with the server cutting or refusing each command that it receives"),
    tool("wpt-runner", "the WPT runner's tests that drive pr_shell against WPT's checkout and its server",
         "tools.suite.wpt.stress_runner", ("wpt", "webfeatures"), ("pr_shell", "reftest")),
    Stress("gc", "a suite run plainly and with lib/js collecting at every safepoint, and the cases that differ",
           (), gc, named=True),
]

BY_NAME = {stress.name: stress for stress in STRESSES}

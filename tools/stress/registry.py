"""The stress tests: what each runs, and the harnesses that it needs.

A stress test checks the engine's own invariants over more than a unit test may hold: every point at which a fault can
come, inputs made at random or damaged at every byte, or runs as long as their caller asks. It passes or fails, as a
unit test does. `./dev.sh stress <name>` builds its harnesses and runs it.
"""

from tools import dev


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


def harness(name):
    """The runner of a test that is one harness, given the arguments after the test's name."""
    def run(mode, args):
        return dev.run([dev.executable(mode.directory, name), *args], check=False) == 0
    return run


def gc(mode, args):
    """Runs a suite plainly and with lib/js collecting at every safepoint, and reports the cases that differ."""
    from tools.suite import commands
    if not args:
        dev.fail("./dev.sh stress gc names a suite whose runner collects at every safepoint: test262 or a WPT suite")
    return commands.gc_stress(args[0], args[1:], mode)


STRESSES = [
    Stress("paths", "lib/path's fills and combinations over random shapes; --seeds N or --minutes M",
           ("path_stress",), harness("path_stress")),
    Stress("decoders", "the decoders' fixtures with each byte flipped and each prefix, and a font's cut tables",
           ("decoder_stress",), harness("decoder_stress")),
    Stress("gc", "a suite run plainly and with lib/js collecting at every safepoint, and the cases that differ",
           (), gc, named=True),
]

BY_NAME = {stress.name: stress for stress in STRESSES}

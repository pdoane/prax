"""`./dev.sh stress`: the stress tests (registry.py)."""

import sys

from tools import dev
from tools.build import build as builds
from tools.stress import registry

USAGE = {
    "stress": """\
./dev.sh stress [debug|asan] [name] [args...]
./dev.sh stress list
    the slow tests, which ./dev.sh test does not run: every point at which a fault can come, inputs made at random or
    damaged at every byte, runs as long as asked, or tests that read a whole corpus (tools/stress/registry.py). With no name, every test runs
    that need not be named, past any that fails. Extra arguments go to the test named. `debug` and `asan` run that
    build's harnesses. `list` names the tests""",
}


def stress(argv):
    dev.usage(argv, USAGE["stress"])
    if argv[:1] == ["list"]:
        width = max(len(each.name) for each in registry.STRESSES)
        for each in registry.STRESSES:
            print("%s  %s%s" % (each.name.ljust(width), each.summary, " (when named)" if each.named else ""))
        return
    name = argv.pop(0) if argv[:1] in (["debug"], ["asan"]) else None
    if argv and argv[0] not in registry.BY_NAME:
        dev.fail("no stress test named %s; one of: %s" % (argv[0], " ".join(registry.BY_NAME)))
    chosen = [registry.BY_NAME[argv[0]]] if argv else [each for each in registry.STRESSES if not each.named]
    # A test whose harnesses are another command's, as gc's are its suite's, builds them itself.
    targets = [target for each in chosen for target in each.harnesses]
    mode = builds.build(name, targets, configure_only=not targets)
    failed = []
    for each in chosen:
        print("--- " + each.name, flush=True)
        if not each.run(mode, argv[1:]):
            failed.append(each.name)
    if failed:
        dev.fail("failed: " + " ".join(failed))

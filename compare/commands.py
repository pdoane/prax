"""`./dev.sh compare`: Prax beside other implementations, by domain (compare/registry.py)."""

import sys

from compare import build, registry
from tools import dev

USAGE = {
    "compare": """\
./dev.sh compare [--instructions] [domain] [args...]
./dev.sh compare list
./dev.sh compare --build
    Prax beside other implementations of what it does, in speed and in what each produces (compare/README.md): builds
    and installs Prax as a consumer takes it, builds the domain's programs against the installed package, and runs them.
    With no domain, every domain runs that need not be named. Engines compare on cycles, which suit a machine that
    runs nothing else, or with --instructions on instructions, which suit a busy one (compare/speed.py). `list` names
    the domains. --build builds every domain's programs and runs only the checks of the domains that have one, which
    read nothing but the tree, as the scheduled check of CI does""",
}


def compare(argv):
    dev.usage(argv, USAGE["compare"])
    measure = "cycles"
    if argv[:1] == ["--instructions"]:
        measure = "instructions"
        argv = argv[1:]
    if argv[:1] == ["list"]:
        width = max(len(domain.name) for domain in registry.DOMAINS)
        for domain in registry.DOMAINS:
            print("%s  %s%s" % (domain.name.ljust(width), domain.summary, " (when named)" if domain.named else ""))
        return
    if argv[:1] == ["--build"]:
        build.build([target for domain in registry.DOMAINS for target in domain.targets],
                    [target for domain in registry.DOMAINS for target in domain.prax])
        ok = True
        for domain in registry.DOMAINS:
            if domain.check is not None:
                print("=== %s check" % domain.name)
                ok = domain.check() and ok
        if not ok:
            sys.exit(1)
        return
    if argv and argv[0] not in registry.BY_NAME:
        dev.fail("no domain named %s; one of: %s" % (argv[0], " ".join(registry.BY_NAME)))
    domains = [registry.BY_NAME[argv[0]]] if argv else [domain for domain in registry.DOMAINS if not domain.named]
    from tools.fetch import checkouts
    # The captured pages roll forward only when asked (./dev.sh pages roll), so a comparison takes them only if there
    # are none, as a benchmark does.
    for name in sorted({name for domain in domains for name in domain.fetch}):
        checkouts.fetch(name, pages_args=("--if-empty",))
    build.build([target for domain in domains for target in domain.targets],
                [target for domain in domains for target in domain.prax])
    ok = True
    for domain in domains:
        print("=== %s" % domain.name)
        ok = domain.run(argv[1:] if argv else [], measure) and ok
    if not ok:
        sys.exit(1)

"""The domains whose one program measures each engine on its own cases: lib/core's number conversions and format
strings beside the C++ standard library's, and lib/wasm's interpreter beside wasm3's."""

import argparse

from compare import build, speed


def runner(program, domain):
    """Returns the runner of the domain `domain`, which runs `program` over the cases that its arguments name."""

    def run(argv, measure):
        parser = argparse.ArgumentParser(prog="./dev.sh compare " + domain)
        parser.add_argument("cases", nargs="*", help="cases by the start of the name; every case by default")
        args = parser.parse_args(argv)
        return speed.table([build.program(program), *args.cases], program, measure)

    return run

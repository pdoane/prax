"""The vterm domain: lib/vterm beside libvterm, on the workloads of Prax's vterm benchmark, whose harness compare/vterm
builds with libvterm; and the check that the adapters of both hold the same text after the same input
(vterm/vterm_libvterm_check.cpp)."""

import argparse

from compare import agreement, build, speed


def run(argv, measure):
    parser = argparse.ArgumentParser(prog="./dev.sh compare vterm")
    parser.add_argument("workloads", nargs="*", help="workloads by the start of the name; every workload by default")
    args = parser.parse_args(argv)
    timed = speed.table([build.program("vterm_compare"), *args.workloads], "vterm_compare", measure)
    text = agreement.whole(build.program("vterm_libvterm_check"), "the adapters' text")
    return text and timed

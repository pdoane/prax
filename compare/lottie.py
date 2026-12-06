"""The lottie domain: rlottie's renders of its own examples, which are the references of Prax's rlottie suite
(tools/suite/reftest.py). The suite compares lib/lottie with them; this captures those that are missing, for the
version of rlottie that the corpus records, so the suite builds and runs without rlottie.
"""

import argparse
import os

from compare import build
from tools.suite import reftest


def run(argv, measure):
    parser = argparse.ArgumentParser(prog="./dev.sh compare lottie")
    parser.add_argument("--jobs", type=int, default=os.cpu_count(), help="how many harnesses capture at once")
    args = parser.parse_args(argv)
    cases = reftest.player_cases("rlottie", reftest.PLAYERS["rlottie"])
    reftest.capture_missing("rlottie", cases, args.jobs, build.program("rlottie_reference"), reftest.rlottie_frame)
    missing = [case for case in cases if not os.path.exists(case.reference)]
    print("lottie: %d of rlottie's %d references captured" % (len(cases) - len(missing), len(cases)))
    return not missing

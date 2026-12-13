"""The font domain: lib/font's readers beside FreeType's (font/font_compare.cpp), over the test fonts of Prax's default
build (cmake/test_data.cmake).

Each check that applies to a font is a case, `<check>/<font>`, as the program lists them: its character map, its
variation sequences, its design advances and its outlines. A case that differs fails unless the errata record why
lib/font is right (font/errata.txt).
"""

import argparse
import concurrent.futures
import json
import os
import subprocess

from compare import build, errata
from tools.build import build as builds

CHECKS = ("cmap", "sequences", "advances", "outlines")


def run(argv, measure):
    ap = argparse.ArgumentParser(prog="./dev.sh compare font", description=__doc__.split("\n")[0])
    ap.add_argument("--match", help="only the cases whose key holds this text")
    args = ap.parse_args(argv)
    # The default build links the test fonts into its directory when it is configured.
    fonts = os.path.join(builds.build(None, configure_only=True).directory, "test_data", "fonts")
    program = build.program("font_compare")
    names = sorted(name for name in os.listdir(fonts) if name.endswith((".ttf", ".otf")))

    def checks_of(name):
        done = subprocess.run([program, "--checks", os.path.join(fonts, name)], stdout=subprocess.PIPE, check=True)
        return [(check, name) for check in done.stdout.decode("utf-8").split()]

    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        cases = [case for listed in pool.map(checks_of, names) for case in listed]
    cases = sorted((case for case in cases if case[0] in CHECKS), key=lambda case: (CHECKS.index(case[0]), case[1]))
    if args.match:
        cases = [case for case in cases if args.match in "%s/%s" % case]

    def compared(case):
        check, name = case
        done = subprocess.run([program, check, os.path.join(fonts, name)], stdout=subprocess.PIPE, check=True)
        return json.loads(done.stdout.decode("utf-8").splitlines()[0])

    account = errata.Account("font", "font")
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        for (check, name), answer in zip(cases, pool.map(compared, cases)):
            account.add("%s/%s" % (check, name), answer["ok"], answer.get("detail", ""))
    return account.report()

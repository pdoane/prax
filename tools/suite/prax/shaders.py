#!/usr/bin/env python3
"""Runs the check of each shader set that breaks a rule of lib/render's, which must fail and say what it breaks.

The sets are lib/render's tests' (lib/render/CMakeLists.txt), and the configured build lists each with the command that
runs its check in the suite's manifest, `<build>/suites/prax-shaders.jsonl`. A case is a set, and passes if its check
fails and its output holds each text that the set expects (lib/render/tests/test_render_shaders.cmake).

The run fails on a case that fails without an entry in the errata, a recorded case that passes, or an entry that names
no case.
"""

import concurrent.futures
import json
import os
import subprocess
import sys

from tools.suite import corpus

MANIFEST = os.path.join(corpus.BUILD, "suites", "prax-shaders.jsonl")


def run(command):
    """Runs a set's check, and returns its answer."""
    done = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    output = done.stdout.decode("utf-8", "replace").strip().splitlines()
    return {"ok": done.returncode == 0, "detail": output[-1] if done.returncode != 0 and output else ""}


def main():
    args = corpus.arguments("", MANIFEST).parse_args()
    if not os.path.exists(args.tests):
        sys.exit("no manifest at %s; configure the build" % corpus.shown_path(args.tests))
    with open(args.tests) as f:
        sets = [json.loads(line) for line in f if line.strip()]
    data = corpus.Data("prax-shaders")
    cases = []
    for entry in sets:
        case = corpus.Check(entry["name"], entry["command"])
        cases.append(case)
    parts = [("sets", cases)]
    if args.list:
        return corpus.listing(parts)

    def answer(_, chosen):
        with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
            return list(pool.map(lambda case: run(case.words), chosen))

    def show(_, got, cut):
        detail = got["detail"]
        return [detail[:cut] + "..." if cut is not None and len(detail) > cut else detail] if detail else []

    width = max(len(case.key) for case in cases)
    return corpus.compare(parts, args, data, width, answer, lambda case, got: got["ok"], show)


if __name__ == "__main__":
    sys.exit(main())

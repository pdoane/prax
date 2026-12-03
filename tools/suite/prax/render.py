#!/usr/bin/env python3
"""Runs the render checks of lib/render and the libraries over it on the GPU (suites/prax-render).

The checks are doctest cases in the harnesses that tools/suite/render builds: render_checks for lib/render, its frame
renderers and the path tracer, model_checks for lib/model and its USD, and features_checks for the render_features
example's pages. Each judges what it drew by itself (tools/suite/render/tests/render_check.h), on the default GPU
backend at both binding tiers; PR_BACKEND_GPU chooses another backend (pr/gpu_select.h). A case is a check, keyed
`<file>:<n>`: its source file without `check_` and the place of the check in it, counted from 0. A part of the suite is
a file. Each check runs in a process of its own, the checks that took longest the last time first, whose times the
build keeps (prax-render-times.json). The checks share the GPU, so a few run at once: PR_RENDER_CHECKS, 3 by default.

The run fails on a case that fails without an entry in the errata, a recorded case that passes, or an entry that names
no case.
"""

import concurrent.futures
import json
import os
import subprocess
import sys
import time
import xml.etree.ElementTree as ElementTree

from tools.suite import corpus

HARNESSES = ("render_checks", "model_checks", "features_checks")
TIMES = os.path.join(corpus.BUILD, "prax-render-times.json")


class RenderCheck(corpus.Check):
    """A check: the harness that holds it and its name, which doctest selects it by."""

    def __init__(self, key, harness, name):
        super().__init__(key, ())
        self.harness = harness
        self.name = name
        self.label = name


def doctest_xml(command):
    """Runs a harness with doctest's XML reporter, and returns its exit status and the cases of its report that ended,
    by name, as their elements. A harness that crashes leaves its report unfinished, so a case that did not end is
    missing."""
    done = subprocess.run(command + ["--reporters=xml", "--no-version"], stdout=subprocess.PIPE,
                          stderr=subprocess.DEVNULL)
    text = done.stdout.decode("utf-8", "replace")
    ended = {}
    # The report is cut at the last case that ended when the harness crashed: each case is parsed on its own.
    start = 0
    while True:
        at = text.find("<TestCase ", start)
        if at < 0:
            break
        close = text.find("</TestCase>", at)
        tag_end = text.find(">", at)
        if text[tag_end - 1] == "/":
            element = ElementTree.fromstring(text[at:tag_end + 1])
            start = tag_end + 1
        elif close < 0:
            break
        else:
            element = ElementTree.fromstring(text[at:close + len("</TestCase>")])
            start = close
        ended[element.get("name")] = element
    return done.returncode, ended


def listed(binary):
    """Returns the checks of a harness, as (file, line, name), in the order of their files and lines."""
    _, cases = doctest_xml([binary, "--list-test-cases"])
    found = [(os.path.basename(e.get("filename")), int(e.get("line")), name) for name, e in cases.items()]
    return sorted(found)


def answer_of(element, status):
    """Returns a check's answer from its element of the report, or from the harness's exit status if it has none."""
    if element is None:
        return {"ok": False, "detail": "the harness ended before the check did (exit %d)" % status}
    results = element.find("OverallResultsAsserts")
    if results is not None and results.get("test_case_success") == "true":
        return {"ok": True, "detail": ""}
    for expression in element.iter("Expression"):
        if expression.get("success") == "false":
            original = (expression.findtext("Original") or "").strip()
            expanded = (expression.findtext("Expanded") or "").strip()
            infos = "; ".join((info.text or "").strip() for info in expression.iter("Info"))
            where = "%s:%s" % (os.path.basename(expression.get("filename") or ""), expression.get("line"))
            detail = "%s: %s" % (where, original)
            if expanded and expanded != original:
                detail += " (%s)" % expanded
            return {"ok": False, "detail": detail + (" [%s]" % infos if infos else "")}
    message = element.find("Message")
    text = (message.findtext("Text") or "").strip() if message is not None else ""
    return {"ok": False, "detail": text or "the check failed"}


def escaped(name):
    """Returns a check's name as a doctest filter matches it alone: its commas and wildcards escaped."""
    return "".join("\\" + c if c in ",*?[]\\" else c for c in name)


def main():
    args = corpus.arguments("", "").parse_args()
    for harness in HARNESSES:
        corpus.require(corpus.binary(harness), "prax-render")
    data = corpus.Data("prax-render")
    parts = []
    for harness in HARNESSES:
        files = {}
        for file, _, name in listed(corpus.binary(harness)):
            files.setdefault(file, []).append(name)
        for file, names in files.items():
            part = file[:-len(".cpp")]
            part = part[len("check_"):] if part.startswith("check_") else part
            parts.append((part, [RenderCheck("%s:%d" % (part, i), harness, name) for i, name in enumerate(names)]))
    if args.list:
        return corpus.listing(parts)

    try:
        with open(TIMES) as f:
            times = json.load(f)
    except (OSError, ValueError):
        times = {}

    def run(case):
        began = time.monotonic()
        status, ended = doctest_xml([corpus.binary(case.harness), "--test-case=" + escaped(case.name)])
        times[case.key] = time.monotonic() - began
        return answer_of(ended.get(case.name), status)

    def answer(_, chosen):
        order = sorted(chosen, key=lambda case: -times.get(case.key, 0))
        workers = int(os.environ.get("PR_RENDER_CHECKS", "3"))
        with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
            got = dict(zip((case.key for case in order), pool.map(run, order)))
        with open(TIMES, "w") as f:
            json.dump(times, f, indent=1, sort_keys=True)
        return [got[case.key] for case in chosen]

    def show(_, got, cut):
        detail = got["detail"]
        return [detail[:cut] + "..." if cut is not None and len(detail) > cut else detail] if detail else []

    # Every chosen check is answered in one batch, so that the longest of all start first.
    chosen = [case for _, cases in parts for case in cases if data.runs(case.key, args.match)]
    got = dict(zip((case.key for case in chosen), answer(None, chosen))) if chosen else {}
    width = max(len(case.key) for _, cases in parts for case in cases)
    return corpus.compare(parts, args, data, width, lambda _, batch: [got[case.key] for case in batch],
                          lambda case, answer_: answer_["ok"], show)


if __name__ == "__main__":
    sys.exit(main())

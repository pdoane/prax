#!/usr/bin/env python3
"""Runs lib/intl's calendars (pr/intl_calendar.h) against ICU's dates, as the intl comparison recorded them
(./dev.sh compare intl, compare/intl.py).

A part of the suite is a calendar that lib/intl computes. Its cases are the Gregorian years of its range, keyed
<calendar>:<year>, each agreeing where the calendar's date of every day of the year is ICU's, and <calendar>:eras, which
agrees where each of lib/intl's eras of the calendar is one of ICU's eras throughout, and no two are the same one. The
intl_calendars harness and the record each hold a line for each year, of the days on which the
date does not follow from the day before's, so the lines are compared whole.

The calendars that ICU computes over the Julian calendar before the Gregorian reform of 1582, as lib/intl does not,
are compared from 1583, and the Japanese calendar from the first whole year of Meiji, its first era: ICU has the eras
before it, which CLDR no longer does.
"""

import os
import subprocess
import sys

from tools.suite import corpus

# The calendars, with the first year that each is compared from, and the last year of every calendar.
CALENDARS = {
    "buddhist": 1583, "coptic": -500, "ethioaa": -500, "ethiopic": -500, "gregory": -500, "hebrew": -500,
    "indian": -500, "islamic-civil": -500, "islamic-tbla": -500, "iso8601": -500, "japanese": 1869, "persian": -500,
    "roc": 1583,
}
LAST_YEAR = 2600

# The record: a file of each calendar, <calendar>.txt, of the lines that the harness writes.
RECORD = os.path.join(corpus.ROOT, "third_party", "intl-references", "calendars")


def parse(text):
    """Returns the lines of `text`, by their year."""
    out = {}
    for line in text.splitlines():
        year, runs = line.split("|", 1)
        out[int(year)] = [run.split(",") for run in runs.split(";") if run]
    return out


def compare_calendar(binary, calendar):
    """Returns each case of a calendar with whether it agrees, and what differs where it does not."""
    command = [binary, calendar, str(CALENDARS[calendar]), str(LAST_YEAR)]
    done = subprocess.run(command, stdout=subprocess.PIPE)
    if done.returncode != 0:
        sys.exit("%s exited %d" % (" ".join(command), done.returncode))
    ours = parse(done.stdout.decode("utf-8"))
    with open(os.path.join(RECORD, calendar + ".txt"), encoding="utf-8") as f:
        theirs = parse(f.read())
    results = {}
    # The era that each of lib/intl's eras is, and the eras of ICU that it has been.
    eras = {}
    for year in range(CALENDARS[calendar], LAST_YEAR + 1):
        a, b = ours.get(year, []), theirs.get(year, [])
        for run, other in zip(a, b):
            eras.setdefault(run[1], set()).add(other[1])
        same = [[r[0]] + r[2:] for r in a] == [[r[0]] + r[2:] for r in b]
        detail = "" if same else "lib/intl %s, ICU %s" % (";".join(",".join(r) for r in a)[:160],
                                                          ";".join(",".join(r) for r in b)[:160])
        results["%s:%d" % (calendar, year)] = (same, detail)
    names = [name for found in eras.values() for name in found]
    paired = all(len(found) == 1 for found in eras.values()) and len(names) == len(set(names))
    detail = "" if paired else ", ".join("%s: %s" % (era, "/".join(sorted(found))) for era, found in eras.items())
    if calendar != "iso8601":
        results["%s:eras" % calendar] = (paired, detail)
    return results


def main():
    args = corpus.arguments(corpus.binary("intl_calendars"), RECORD).parse_args()
    data = corpus.Data("intl-calendars")
    corpus.require(args.binary, "intl-calendars")
    parts = []
    for calendar in CALENDARS:
        keys = ["%s:%d" % (calendar, year) for year in range(CALENDARS[calendar], LAST_YEAR + 1)]
        # ICU writes no era of the ISO 8601 calendar, whose eras there are none to pair with.
        if calendar != "iso8601":
            keys.append("%s:eras" % calendar)
        cases = [corpus.Check(key, []) for key in keys]
        if any(data.runs(case.key, args.match) for case in cases):
            parts.append((calendar, cases))
    if args.list:
        for calendar, cases in parts:
            print("%s  %d cases" % (calendar.ljust(14), len(cases)))
        return 0
    missing = [calendar for calendar, _ in parts if not os.path.exists(os.path.join(RECORD, calendar + ".txt"))]
    if missing:
        sys.exit("ICU's dates of %s are not recorded; ./dev.sh compare intl records them" % ", ".join(missing))
    results = {}

    def answer(calendar, batch):
        if calendar not in results:
            results[calendar] = compare_calendar(args.binary, calendar)
        return [{"ok": results[calendar][case.key][0], "detail": results[calendar][case.key][1]} for case in batch]

    def show(case, got, cut):
        detail = got["detail"]
        return (detail if cut is None or len(detail) <= cut else detail[:cut] + "...",) if detail else ()

    width = max(len(case.key) for _, cases in parts for case in cases)
    return corpus.compare(parts, args, data, width, answer, lambda case, got: got["ok"], show)


if __name__ == "__main__":
    sys.exit(main())

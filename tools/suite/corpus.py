"""Code that every conformance runner shares.

A runner reads its own corpus and compares its own result shapes, but the mechanism around that is shared. A case has
a key, and `--match` runs the subset whose keys match. A harness answers a batch of framed cases with one line of JSON
for each case. The corpus, the comparison and the lines that tell how a case differs belong to the runner that owns the
corpus. Everything else that a run reports, the same in every suite, belongs to its Results: each case's line, the
errata's account, the rows and the scoreboard, the outcomes that --json writes and --against compares, and what is to
be looked at. What the engine decides about the cases, and the scores, are the suite's data (Data).
"""

import argparse
import collections
import concurrent.futures
import fnmatch
import json
import math
import os
import subprocess
import sys

import tools
from tools import dev

ROOT = tools.ROOT

# The build that the harnesses come from: the default build, unless PR_BUILD names another, as dev.sh does for Debug and
# the sanitizer build. PR_SLOWDOWN is how many times longer that build's harnesses take than the default build's, and
# scales a runner's deadlines.
DEFAULT = dev.build_directory("build")
BUILD = os.environ.get("PR_BUILD", DEFAULT)
SLOWDOWN = float(os.environ.get("PR_SLOWDOWN", "1"))


# The suffix of an executable's file name.
EXECUTABLE = ".exe" if os.name == "nt" else ""


def shown_path(path):
    """Returns `path` as a run shows it: relative to the checkout, or absolute where no relative path reaches it, as
    on another drive."""
    try:
        return os.path.relpath(path, ROOT)
    except ValueError:
        return os.path.abspath(path)


def binary(name, build=BUILD):
    """Returns the path of the harness `name` in `build`, the build that the runners use by default."""
    return os.path.join(build, name + EXECUTABLE)

# The help for `--match`, which is the same in every runner.
MATCH_HELP = ("run only the cases whose key matches this glob, as tests16:* or template:43; a glob "
              "without an index runs the files or directories it names, as css-syntax. Given more than once, the "
              "run takes the cases that any of the globs names")

# The number of cases that a run not narrowed by `--match` prints under "to look at".
SHOWN = 20


def read_fuzzy_overrides(path):
    """Returns the fuzzy overrides that a file records, for each case by key, or none if there is no file. An entry is
    its overrides, one per line, each a case's key and a fuzzy meta's content (web-platform-tests docs, "Fuzzy
    Matching"), then its reason on indented lines. The entries are sorted by their first line, and a case has one
    override for each reference that it keys, as metas do."""
    overrides = {}
    if not os.path.exists(path):
        return overrides
    heads = []
    pending = 0
    reasoned = False
    with open(path, encoding="utf-8") as f:
        for number, line in enumerate(f, 1):
            line = line.rstrip()
            if not line or line.startswith("#"):
                continue
            if line[0].isspace():
                if pending == 0:
                    sys.exit("%s:%d: a sentence with no override before it" % (path, number))
                reasoned = True
                continue
            if reasoned:
                pending = 0
                reasoned = False
            if pending == 0:
                if heads and line < heads[-1]:
                    sys.exit("%s:%d: an entry out of order; they are sorted by their first line" % (path, number))
                heads.append(line)
            pending += 1
            fields = line.split()
            if len(fields) != 2:
                sys.exit("%s:%d: an override is a test and a fuzzy meta's content" % (path, number))
            overrides.setdefault(fields[0], []).append(fields[1])
    if pending and not reasoned:
        sys.exit("%s: an override with no sentence after it" % path)
    return overrides


def fuzzy_content_ranges(content):
    """Returns the ranges that a fuzzy meta's content gives, without any reference's URL that keys it, as
    ((lowest, highest) largest channel difference, (fewest, most) differing pixels). A range's values may be named, or
    given in that order."""
    named = {}
    positional = []
    for part in content.split(";"):
        name, _, value = part.rpartition("=")
        low, _, high = value.strip().partition("-")
        bounds = (int(low), int(high or low))
        if name.strip():
            named[name.strip()] = bounds
        else:
            positional.append(bounds)
    ranges = [named[n] if n in named else positional.pop(0) for n in ("maxDifference", "totalPixels")]
    return (ranges[0], ranges[1])


def fuzzy_shift(content):
    """Returns how far, in pixels, an override's content lets the drawing move before a pixel differs: its `shift`,
    which is 0 or 1 and 0 if absent. An override with a shift is judged by the harness's shifted measure, which compares
    each pixel with the other image's pixels within that distance. WPT's metas have no shift."""
    for part in content.split(";"):
        name, _, value = part.partition("=")
        if name.strip() == "shift":
            shift = int(value)
            if shift not in (0, 1):
                sys.exit("a fuzzy override's shift is 0 or 1, not %d" % shift)
            return shift
    return 0


def within_fuzzy(allowed, difference, pixels):
    """Returns true if a reference's difference from the test is within the fuzzy ranges `allowed`, as wptrunner judges
    it: no difference at all, a range that starts at zero for a measure that is zero, or both measures in range."""
    (low, high), (fewest, most) = allowed
    if allowed == ((0, 0), (0, 0)):
        return difference == 0 and pixels == 0
    return ((pixels == 0 and fewest == 0) or (difference == 0 and low == 0)
            or (low <= difference <= high and fewest <= pixels <= most))


def read_errata(path):
    """Returns the cases that an errata file records, each key with the sentence that settles it, or none if there is no
    file. An entry is its keys, one per line at the start of the line, then its sentence on indented lines. A key is a
    file, or a file and its indices, as in `page.html:0,3-5`. The entries are sorted by their first line, so that each
    case has one place, and none is recorded twice."""
    errata = {}
    if not os.path.exists(path):
        return errata
    keys = []
    reason = []
    heads = []

    def close():
        for key in keys:
            if key in errata:
                sys.exit("%s: %s is recorded twice" % (path, key))
            errata[key] = " ".join(reason)
        keys.clear()
        reason.clear()

    with open(path, encoding="utf-8") as f:
        for number, line in enumerate(f, 1):
            line = line.rstrip()
            if not line or line.startswith("#"):
                continue
            if line[0].isspace():
                if not keys:
                    sys.exit("%s:%d: a sentence with no case before it" % (path, number))
                reason.append(line.strip())
                continue
            if reason:
                close()
            if not keys:
                if heads and line < heads[-1]:
                    sys.exit("%s:%d: an entry out of order; they are sorted by their first line"
                             % (path, number))
                heads.append(line)
            name, _, indices = line.partition(":")
            if not indices:
                keys.append(name)
                continue
            for part in indices.split(","):
                first, _, last = part.partition("-")
                keys += ["%s:%d" % (name, index)
                         for index in range(int(first), int(last or first) + 1)]
    if keys and not reason:
        sys.exit("%s: a case with no sentence after it" % path)
    close()
    return errata


# The suites' data, a directory for each suite.
SUITES = os.path.join(ROOT, "suites")

# The scoreboard that a plain run writes into a suite's data.
SCOREBOARD = "scoreboard.md"
# The row of a scoreboard's table that covers the run as a whole.
TOTAL = "total"


def pass_rate(passed, count):
    """Returns `passed` as a percentage of `count`, rounded down to a tenth, as a scoreboard records it. A part with
    nothing to pass passes in full."""
    return math.floor(100.0 * passed / count * 10) / 10 if count else 100.0


def table(header, rows):
    """Returns the lines of a scoreboard table with `header` and `rows`, which are tuples of cells as text. The cells
    are padded so that the columns line up: the first column to the left, as names, and the others to the right, as
    counts."""
    cells = [header] + list(rows)
    widths = [max(len(row[i]) for row in cells) for i in range(len(header))]
    lines = []
    for i, row in enumerate(cells):
        lines.append("| %s | %s |" % (row[0].ljust(widths[0]),
                                      " | ".join(row[j].rjust(widths[j]) for j in range(1, len(header)))))
        if i == 0:
            lines.append("|%s|%s|" % ("-" * (widths[0] + 2),
                                      "|".join("-" * (widths[j] + 1) + ":" for j in range(1, len(header)))))
    return lines


# A row of a scoreboard: a part of the suite, its tests that count of its tests, its files that ran to their end or that
# the errata excuse of its files, in a suite whose tests come in files that run whole, and the section of the
# scoreboard that it is in, if the suite has sections.
Row = collections.namedtuple("Row", "name counted tests finished files section", defaults=("",))


def total_of(rows, section=""):
    """Returns the Row that sums `rows`, in `section`."""
    return Row(TOTAL, sum(r.counted for r in rows), sum(r.tests for r in rows), sum(r.finished for r in rows),
               sum(r.files for r in rows), section)


def sections(rows):
    """Returns `rows` by section, as (section, rows), the sections in order of name and the rows in their order. A suite
    without sections has one, named ""."""
    out = {}
    for row in rows:
        out.setdefault(row.section, []).append(row)
    return sorted(out.items())


def fraction(text):
    """Returns the two numbers of a scoreboard's cell, "done/count"."""
    done, _, count = text.partition("/")
    return int(done), int(count)


def counted(count, noun):
    """Returns `count` with `noun`, plural unless it is one."""
    return "%d %s%s" % (count, noun, "" if count == 1 else "s")


def file_of(key):
    """Returns the file that a case's key names: the key without its index."""
    return key.rsplit(":", 1)[0]


class Data:
    """A suite's data, in suites/<name>: what the engine decides about the suite's cases, and the suite's scores.

    - errata.txt: the cases in which the engine is right and the reference is wrong, each with the reason.
    - cut.txt: the cases that test what the engine has decided not to build. The reason starts with what is cut.
    - deferred.txt: the cases that wait on what the engine will build. The reason starts with what they need.
    - skip.txt: the cases that we choose not to run. A case may cost more than it tests, such as a benchmark of a JIT
      that takes the interpreter past the deadline, or its result may vary for a reason that the engine does not
      control. The reason says which.
    - scoreboard.md: what a plain run of the default build passes. The run writes it, and its diff is what a change did.
    - fuzzy.txt and render.txt, in a suite that compares renders: the fuzzy ranges that judge a case in place of the
      suite's own limits, each with why the engine's render differs from the reference and why that is not an error
      (read_fuzzy_overrides), and the fonts and settings that the suite renders with.
    - timing.txt: the cases that we expect to pass but whose result depends on timing, each with why. A run that takes
      such a case's result on more than one try counts the best of them (Results.case), where a case that is not listed
      and whose tries differ fails the run.

    The errata, cut, deferred, skip and timing lists are in the errata's form (read_errata), and a list that would be
    empty is absent. A key of a list names a case, or a file, which covers every case of the file. A plain run leaves
    out the cut, deferred and skipped cases, and a run narrowed by --match runs them as any other."""

    def __init__(self, name):
        self.name = name
        self.directory = os.path.join(SUITES, name)
        self.errata = read_errata(self.path("errata.txt"))
        self.cut = read_errata(self.path("cut.txt"))
        self.deferred = read_errata(self.path("deferred.txt"))
        self.skip = read_errata(self.path("skip.txt"))
        self.timing = read_errata(self.path("timing.txt"))
        self.fuzzy = read_fuzzy_overrides(self.path("fuzzy.txt"))

    def path(self, name):
        """Returns the path of one of the suite's files."""
        return os.path.join(self.directory, name)

    def optional(self, name):
        """Returns the path of one of the suite's files, or None if the suite has no such file."""
        path = self.path(name)
        return path if os.path.exists(path) else None

    def recorded(self, key):
        """Returns the errata's reason for the case, or None if the errata do not record it."""
        return self.errata.get(key, self.errata.get(file_of(key)))

    def left_out(self, key):
        """Returns why a plain run leaves the case out, as ("cut", "deferred" or "skip", reason), or None if it runs."""
        for kind, entries in (("cut", self.cut), ("deferred", self.deferred), ("skip", self.skip)):
            reason = entries.get(key, entries.get(file_of(key)))
            if reason is not None:
                return kind, reason
        return None

    def runs(self, key, match):
        """Returns true if a run narrowed by `match`, or a plain run if it is None, runs the case."""
        return selected(key, match) and (match is not None or self.left_out(key) is None)

    def stale(self, keys):
        """Returns each entry of the lists that names neither a case of `keys` nor the file of one, with its list."""
        files = {file_of(key) for key in keys}
        return [(name, key) for name, entries in (("errata", self.errata), ("cut", self.cut),
                                                  ("deferred", self.deferred), ("skip", self.skip),
                                                  ("timing", self.timing),
                                                  ("fuzzy", self.fuzzy))
                for key in sorted(entries) if key not in keys and key not in files]

    def read_scoreboard(self):
        """Returns the rows of the scoreboard without its total, or none if there is none (write_scoreboard)."""
        if not os.path.exists(self.path(SCOREBOARD)):
            return []
        rows = []
        section = ""
        with open(self.path(SCOREBOARD), encoding="utf-8") as f:
            for line in f:
                if line.startswith("## "):
                    section = line[3:].strip()
                cells = [cell.strip() for cell in line.strip().strip("|").split("|")]
                if not line.startswith("|") or not cells[-1].endswith("%") or cells[0].startswith("**"):
                    continue
                counted, tests = fraction(cells[-2])
                finished, files = fraction(cells[1]) if len(cells) == 4 else (counted, tests)
                rows.append(Row(cells[0], counted, tests, finished, files, section))
        return rows

    def write_scoreboard(self, rows, notes=(), files=False, covers=None):
        """Writes the scoreboard: a row for each part of the suite, from `rows`, and their total, each with its tests
        that count and its pass rate. A suite whose rows name sections, as WPT's areas, has a table for each section,
        with its own total. A suite whose tests come in `files` that run whole, as WPT's pages, gives each row its files
        that ran to their end or that the errata excuse too. A run that took some of the suite's parts whole gives
        `covers`, which says whether it took a part: the rows of the parts that it did not take are kept from the
        scoreboard. `notes` are lines that follow the tables, for what the run counts apart from its parts."""
        rows = list(rows)
        if covers is not None:
            rows += [row for row in self.read_scoreboard() if not covers(row.name)]
            rows.sort(key=lambda row: (row.section, row.name))

        def cells(name, row):
            counts = ["%d/%d" % (row.finished, row.files)] if files else []
            return (name, *counts, "%d/%d" % (row.counted, row.tests), "%.1f%%" % pass_rate(row.counted, row.tests))

        lines = ["# %s scoreboard" % self.name, ""]
        header = ("Part", "Files", "Tests", "Passing") if files else ("Part", "Tests", "Passing")
        for section, some in sections(rows):
            lines += ["## " + section, ""] if section else []
            lines += table(header, [cells(row.name, row) for row in some] + [cells("**%s**" % TOTAL, total_of(some))])
            lines += [""] if section else []
        if lines[-1] == "":
            lines.pop()
        if notes:
            lines += ["", *notes]
        os.makedirs(self.directory, exist_ok=True)
        with open(self.path(SCOREBOARD), "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(lines) + "\n")


def writes_scoreboard(args):
    """Returns true if the run is a plain run of the default build's harness, which writes the suite's scoreboard. A
    diagnostic run, which a runner marks with `diagnostic`, as test262's --gc-stress is, does not."""
    harness = getattr(args, "binary", None)
    return (args.match is None and not text_backends(args) and BUILD == DEFAULT and
            (harness is None or os.path.dirname(os.path.abspath(harness)) == os.path.abspath(DEFAULT)) and
            not getattr(args, "diagnostic", False))


def outcome_arguments(ap):
    """Adds the options of a run's outcomes, which every runner takes: writing them, and comparing them with another
    run's (outcomes)."""
    ap.add_argument("--json", metavar="FILE", help="write each case's outcome, for another run's --against")
    ap.add_argument("--against", metavar="FILE",
                    help="list each case that passes more or fewer tests than in another run's --json")
    ap.add_argument("--ignore-timeouts", action="store_true",
                    help="with --against, leave out each case that timed out in this run, as a slower run's do")


def arguments(binary, tests):
    """Returns a parser for the options that every runner takes, with the harness and the corpus that it reads by
    default."""
    ap = argparse.ArgumentParser()
    outcome_arguments(ap)
    ap.add_argument("--binary", default=binary, help="the harness the cases run through")
    ap.add_argument("--tests", default=tests, help="the corpus")
    ap.add_argument("--match", metavar="GLOB", action="append", help=MATCH_HELP)
    ap.add_argument("--verbose", action="store_true", help="print every case, and each entry that excuses one")
    ap.add_argument("--failures", action="store_true", help="print every case that fails, and how")
    ap.add_argument("--list", action="store_true", help="count the corpus and run nothing")
    ap.add_argument("--shaper", choices=["default", "harfbuzz", "kb", "coretext", "builtin"],
                    help="the shaper the harness sets text with, lib/text's default unless named; a run with one "
                         "leaves the scoreboard alone")
    ap.add_argument("--hinting", choices=["none", "light", "full"],
                    help="how the harness hints fonts with lib/font's default hinter, not at all unless named; a run "
                         "with one leaves the scoreboard alone")
    return ap


def text_backends(args):
    """Returns the options that hand a harness the run's text backends (pr/text.h's shapers and pr/font.h's hintings),
    if it names any."""
    options = []
    for name in ("shaper", "hinting"):
        if getattr(args, name, None):
            options += ["--" + name, getattr(args, name)]
    return options


def names(name, pattern):
    """Returns true if `pattern` matches the file `name` or a directory that holds it."""
    parts = name.replace(os.sep, "/").split("/")
    return any(fnmatch.fnmatch("/".join(parts[:i]), pattern) for i in range(1, len(parts) + 1))


def selected(key, match):
    """Returns true if `match` selects `key`. `match` is the run's list of patterns, or None to select every case. A
    pattern without an index selects every case in the files that it names."""
    if match is None:
        return True
    return any(names(key.rsplit(":", 1)[0], pattern) if ":" not in pattern else fnmatch.fnmatch(key, pattern)
               for pattern in match)


def holds(name, match):
    """Returns true if the file `name` can hold a selected case: if, for some pattern in `match`, the part before its
    index names the file or a directory that holds it."""
    return match is None or any(names(name, pattern.split(":", 1)[0]) for pattern in match)


def described(match):
    """Returns `match` joined into one string for an error message."""
    return ", ".join(match or [])


def clip(match):
    """Returns the length at which a printed answer is cut, or None. A run narrowed to a few cases prints them whole,
    because reading them is the reason for narrowing it."""
    return None if match else 160


def require(binary, suite):
    """Stops the run if the harness is not built."""
    if not os.path.exists(binary):
        sys.exit("no harness at %s; run ./dev.sh suite %s" % (binary, suite))


def listing(files, detail=None):
    """Prints the output of `--list`: the number of cases in each of `files`, a list of (name, cases), and their total.
    `detail` adds the runner's own counts to a file's line."""
    width = max(len(name) for name, _ in files)
    for name, cases in files:
        extra = ", " + detail(cases) if detail else ""
        print("%s  %5d tests%s" % (name.ljust(width), len(cases), extra))
    print("\n%d tests" % sum(len(cases) for _, cases in files))
    return 0


def frame(data, *fields):
    """Returns one case as a harness reads it: the byte count and `fields` on one line, then the bytes."""
    return b" ".join((b"%d" % len(data),) + fields) + b"\n" + data


def answers(command, framed, count):
    """Returns the harness's answer to each of the `count` cases in `framed`, as parsed JSON."""
    done = subprocess.run(command, input=framed, stdout=subprocess.PIPE)
    if done.returncode != 0:
        sys.exit("%s exited %d" % (" ".join(command), done.returncode))

    # A line ends at a line feed alone: JSON may hold U+2028 or U+2029, which splitlines() also breaks at.
    lines = done.stdout.decode("utf-8", "replace").removesuffix("\n").split("\n")
    if len(lines) != count:
        sys.exit("%s answered %d of %d cases" % (" ".join(command), len(lines), count))
    return [json.loads(line) for line in lines]


def answers_past_crashes(command, frames):
    """Returns the harness's answer to each case of `frames`, a list of framed cases (frame), as answers does, past any
    case that the harness crashes on: such a case is answered {"status": "crash"}, and the harness runs again on the
    cases after it. The harness answers each case as it finishes it, so what it answered before it crashed holds."""
    out = []
    while len(out) < len(frames):
        done = subprocess.run(command, input=b"".join(frames[len(out):]), stdout=subprocess.PIPE)
        text = done.stdout.decode("utf-8", "replace")
        # A line ends at a line feed alone, as answers reads them, and a line that the crash cut short is no answer.
        out += [json.loads(line) for line in text.split("\n")[:-1]]
        if done.returncode == 0 and len(out) < len(frames):
            sys.exit("%s answered %d of %d cases" % (" ".join(command), len(out), len(frames)))
        if len(out) < len(frames):
            out.append({"status": "crash"})
    return out


def outcomes(args, passed, statuses=None):
    """Writes the run's outcomes, if --json asks: `passed`, the number of tests that each case passed by its key, and
    `statuses`, if the runner gives them, how each case ended, by its key, such as OK, or TIMEOUT for a file whose
    harness never finished. A case is one test, unless the runner counts the tests of a file as WPT does. Each case is
    written as its number, or as {"passed": number, "status": status} where it has a status. If --against names
    another run's outcomes, prints each case that passes more or fewer tests than there, and how many tests the run
    gained and lost, then each case whose status changed, which a case can do without its passes changing. The two runs
    are taken to have selected the same cases."""
    statuses = statuses or {}
    if args.against and getattr(args, "ignore_timeouts", False):
        timed_out = {key for key, status in statuses.items() if status == "TIMEOUT"}
        passed = {key: count for key, count in passed.items() if key not in timed_out}
        statuses = {key: status for key, status in statuses.items() if key not in timed_out}
    if args.json:
        written = {key: {"passed": count, "status": statuses[key]} if key in statuses else count
                   for key, count in passed.items()}
        with open(args.json, "w", encoding="utf-8", newline="\n") as f:
            json.dump(written, f, indent=1, sort_keys=True)
            f.write("\n")
    if not args.against:
        return
    with open(args.against, encoding="utf-8") as f:
        base = json.load(f)
    base_passed = {key: value["passed"] if isinstance(value, dict) else value for key, value in base.items()}
    base_statuses = {key: value["status"] for key, value in base.items() if isinstance(value, dict)}
    changed = []
    keys = set(base_passed) | set(passed)
    if getattr(args, "ignore_timeouts", False):
        keys = {key for key in keys if key in passed or key not in timed_out}
    for key in sorted(keys):
        was, now = base_passed.get(key), passed.get(key)
        if was != now:
            changed.append((key, was, now))
    lost = [c for c in changed if (c[2] or 0) < (c[1] or 0)]
    gained = [c for c in changed if (c[2] or 0) > (c[1] or 0)]
    moved = [c for c in changed if c not in lost and c not in gained]
    # A base that recorded no statuses, as a runner from before statuses writes, compares by passes alone.
    restatused = [(key, base_statuses[key], statuses[key]) for key in sorted(set(base_statuses) & set(statuses))
                  if base_statuses[key] != statuses[key]]
    print("\nAgainst %s: %d case(s) lost %d test(s), %d case(s) gained %d test(s), %d case(s) changed status"
          % (shown_path(args.against), len(lost), sum((w or 0) - (n or 0) for _, w, n in lost),
             len(gained), sum((n or 0) - (w or 0) for _, w, n in gained), len(restatused)))
    for title, rows in (("lost", lost), ("gained", gained), ("moved", moved), ("status", restatused)):
        for key, was, now in rows:
            print("  %-7s %s  %s -> %s" % (title, key, "-" if was is None else was, "-" if now is None else now))


class Check:
    """A case that a harness checks by the words that it is given, and answers with a line of JSON, {"ok": <bool>,
    "detail": <text>}, whose detail says what went wrong when the check fails (check_cases)."""

    def __init__(self, key, words):
        self.key = key
        self.label = ""
        self.words = list(words)


def check_cases(args, data, parts, batch=1):
    """Runs the checks of `parts`, a list of (name, checks), through the harness `args.binary`, `batch` checks to a run
    of it and as many runs at once as the machine has cores, and returns the run's exit status (compare)."""
    width = max(len(case.key) for _, cases in parts for case in cases)

    def answer(_, chosen):
        def run(start):
            some = chosen[start:start + batch]
            return answers([args.binary] + [word for case in some for word in case.words], b"", len(some))

        with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
            return [got for part in pool.map(run, range(0, len(chosen), batch)) for got in part]

    def show(_, got, cut):
        detail = got["detail"] if got else ""
        if cut is not None and len(detail) > cut:
            detail = detail[:cut] + "..."
        return [detail] if detail else []

    return compare(parts, args, data, width, answer, lambda case, got: got["ok"], show)


# What starts each line that a harness writes on stderr to say that the system's time decided some of a run, as a
# deadline on the system's clock does (tools/shell/page_host.cpp). A runner runs such a case again, with fewer at once,
# and its Results compare the tries (Results.case).
TIMING = "timing: "


def timing_of(stderr):
    """Returns what a harness's stderr says of the system's time deciding the run, a line for each time, without the
    prefix (TIMING)."""
    return [line[len(TIMING):] for line in (stderr or "").splitlines() if line.startswith(TIMING)]


# How a case's run ended, whatever it passed: it ran to its end, which is OK, or the reason that it did not, in a word,
# as TIMEOUT, CRASH or ERROR, as the runner's harness tells it.
OK = "OK"


def case_line(key, passed, count, status=OK, detail="", width=0):
    """Returns the line that reports a case, the same in every suite: its key, the tests that it passed of its tests,
    and how it ended, followed by what went wrong. A case that ran to its end is PASS, or FAIL if it failed a test, and
    any other case is its status."""
    word = status if status != OK else "FAIL" if passed < count else "PASS"
    return ("%s  %3d/%-3d  %s%s" % (key.ljust(width), passed, count, word, ": " + detail if detail else "")).rstrip()


class Results:
    """The cases of a run, as every runner reports them. The runner owns its corpus, its harness and what agreeing
    means, and gives each case to the run's results (case): its key, the tests that it passed of its tests, which are
    one unless the runner counts a file's tests as WPT does, its status, and what went wrong, in a line and in lines
    below it. A suite whose tests come in `files` that run whole, as WPT's pages, gives a file as a case, and counts
    each part's files that ran to their end as well as its tests. The results keep the rest, the same for every suite:

    - The errata's account. An entry for a case, or for its file, excuses each test that the case fails, and the tests
      that pass or are excused count. A case that passes despite its entry, and an entry that names no case of `keys`,
      are to be looked at. In a suite that `requires_errata`, a case that fails without an entry is too; a suite whose
      errata record only where the corpus is wrong, such as WPT, counts its failures in its scoreboard instead.
    - The output. --verbose prints every case's line, and --failures, or --match, every failing case's line with its
      lines below. Each failing case to look at is listed at the end, the first SHOWN unless the run is narrowed.
    - The run's rows, by part of the suite, and its scoreboard, which a plain run of the default build writes. Below
      them, what the rows do not say: the tests that the errata excuse, and the cases that a plain run leaves out by
      deferred.txt and skip.txt, which the run finds among `keys` or a runner records (leave). What cut.txt leaves out
      is what the engine chooses not to build, as test262's features.txt is, and is not reported.
    - The run's outcomes, each case's passes and status, which --json writes and --against compares (outcomes).

    The run fails if anything is to be looked at. A run is void if what it ran on failed, as a run whose server stopped
    answering, since its outcomes then measure that failure and not the cases (void); it records neither its scoreboard
    nor its outcomes, and fails."""

    def __init__(self, args, data, keys=None, requires_errata=True, files=False, width=0, out=print):
        self.out = out           # prints a case's lines, as a runner that shows its progress prints around it
        self.args = args
        self.data = data
        self.keys = keys
        self.requires_errata = requires_errata
        self.files = files
        self.width = width
        self.passed = {}
        self.statuses = {}
        self.parts = {}          # by part, in the order first met: [tests that count, tests, tests excused,
        #                          files finished or excused, files]
        self.failing = []        # (line, lines) of each case that fails without an entry, in a suite that requires one
        self.problems = []       # what else is to be looked at
        self.left = collections.Counter()  # the cases that a plain run leaves out, by list: deferred or skip
        self.shown = bool(args.verbose or getattr(args, "failures", False) or args.match)
        self.voided = []         # why the run is void (void)

    def case(self, key, passed, count=1, status=OK, detail="", lines=(), part="", excused=None, label="", tries=(),
             finished=None):
        """Records a case and returns the tests of it that count: those that it passed and those whose failure the
        errata excuse. An entry for the case or its file excuses every test that it fails, unless `excused` gives the
        number, for a runner whose entries excuse some of a case's tests, as WPT's entries for subtests do; that runner
        looks at its own entries (look). A file is finished if it ran to its end, unless `finished` says otherwise, as
        for a file that did not end and whose entry excuses it.

        `tries` are the outcomes, each (passed, count, status), of the case's runs after the first, which a runner makes
        when timing may have decided the first (timing). If they differ from the first, a case that timing.txt lists
        counts the best of them, and any other case is to be looked at, since its result is not the engine's alone."""
        if tries and any(tried != (passed, count, status) for tried in tries):
            outcomes = [(passed, count, status)] + list(tries)
            if self.data.timing.get(key, self.data.timing.get(file_of(key))) is not None:
                passed, count, status = max(outcomes, key=lambda o: (o[2] == OK, o[0] / o[1] if o[1] else 1.0))
            else:
                self.problems.append("%s differs between runs (%s); fix it, or list it in timing.txt with why"
                                     % (key, ", ".join("%d/%d %s" % outcome for outcome in outcomes)))
        failed = passed < count or status != OK
        reason = None
        if excused is None:
            reason = self.data.recorded(key)
            excused = count - passed if failed and reason is not None else 0
            if reason is not None and not failed:
                self.problems.append("%s agrees now; drop its entry" % key)
        self.passed[key] = passed
        self.statuses[key] = status
        tally = self.parts.setdefault(part, [0, 0, 0, 0, 0])
        tally[0] += passed + excused
        tally[1] += count
        tally[2] += excused
        tally[3] += 1 if (status == OK if finished is None else finished) else 0
        tally[4] += 1
        line = case_line(key, passed, count, status, detail, self.width)
        if self.args.verbose or (failed and self.shown):
            self.out(line)
            for text in ([label] if label and self.args.verbose else []) + list(lines):
                self.out("    " + text)
            if reason is not None and excused and self.args.verbose:
                self.out("    recorded: " + reason)
        if failed and not excused and self.requires_errata:
            self.failing.append((line, list(lines)))
        return passed + excused

    def void(self, reason):
        """Makes the run void for `reason`: what the run ran on failed, so that its outcomes do not measure its cases.
        finish then says so, records nothing, and fails the run."""
        self.voided.append(reason)

    def leave(self, kind, count=1):
        """Records `count` cases that a plain run leaves out by the list `kind`, deferred or skip. A runner given `keys`
        need not: the run finds the cases of `keys` that the lists leave out (finish)."""
        self.left[kind] += count

    def look(self, text):
        """Adds something to be looked at, which fails the run."""
        self.problems.append(text)

    def rows(self, section_of=None):
        """Returns the run's Rows, by part in the order first met, each in the section that `section_of` gives for its
        part, if the suite has sections."""
        return [Row(name, counted, count, finished, files, section_of(name) if section_of else "")
                for name, (counted, count, _, finished, files) in self.parts.items()]

    def finish(self, notes=(), sort=False, covers=None, section_of=None):
        """Ends the run: prints its rows and a summary, writes its scoreboard and its outcomes unless the run is void,
        and lists what is to be looked at. The rows are the parts in the order first met, or by name if `sort`, and
        `notes` follow them on the scoreboard. `section_of` gives the section of a part, in a suite whose scoreboard
        has sections. A run that took some parts whole gives `covers`, which says whether it took a part, and its
        scoreboard keeps the rows of the others (Data.write_scoreboard). Returns the run's exit status."""
        args = self.args
        rows = self.rows(section_of)
        rows = sorted(rows, key=lambda row: row.name) if sort else rows
        # The printed tables are the scoreboard's: each section under its name, with its total where it has more than
        # one part, and each row with the tests that the errata excuse.
        tables = []
        for section, some in sections(rows):
            listed = [(row, self.parts[row.name][2]) for row in some]
            if len(some) > 1:
                listed.append((total_of(some), sum(recorded for _, recorded in listed)))
            tables.append((section, listed))
        every = [row for _, listed in tables for row, _ in listed]
        column = max((len(row.name) for row in every), default=0)
        files_width = max((len("%d/%d" % (row.finished, row.files)) for row in every), default=0)
        tests_width = max((len("%d/%d" % (row.counted, row.tests)) for row in every), default=0)
        for section, listed in tables:
            if section:
                print("\n## " + section)
            for row, recorded in listed:
                files = ("%d/%d" % (row.finished, row.files)).rjust(files_width) + "  " if self.files else ""
                print("%s  %s%s  %5.1f%%%s" % (row.name.ljust(column), files,
                                               ("%d/%d" % (row.counted, row.tests)).rjust(tests_width),
                                               pass_rate(row.counted, row.tests),
                                               "   (%d recorded)" % recorded if recorded else ""))
        for note in notes:
            print(note)
        if writes_scoreboard(args) and not self.voided:
            self.data.write_scoreboard(rows, notes, self.files, covers)
        # What the rows do not say: the tests that count because the errata excuse them, and what a plain run leaves
        # out to be built or by choice. A narrowed run runs what the lists name, as any other case.
        if self.keys is not None and not args.match:
            for key in self.keys:
                listed = self.data.left_out(key) if key not in self.passed else None
                if listed is not None:
                    self.left[listed[0]] += 1
        excused = sum(tally[2] for tally in self.parts.values())
        unit = "file" if self.files else "test"
        summary = (["errata.txt excuses %s" % counted(excused, "test")] if excused else []) + [
            "%s.txt leaves out %s" % (kind, counted(self.left[kind], unit)) for kind in ("deferred", "skip")
            if self.left[kind]]
        if summary:
            print("\n" + "\n".join(summary))
        if not self.voided:
            outcomes(args, self.passed, self.statuses)
        if self.failing and not self.shown:
            print("\n%d failing without an entry in errata.txt:" % len(self.failing))
            for line, lines in self.failing[:SHOWN]:
                print("  " + line)
                for text in lines:
                    print("      " + text)
            if len(self.failing) > SHOWN:
                print("  ... and %d more; --failures prints each" % (len(self.failing) - SHOWN))
        # A narrowed run cannot tell an entry that names no case from one whose case it left out.
        if self.keys is not None and not args.match:
            self.problems += ["%s names no case (%s)" % (key, kind) for kind, key in self.data.stale(self.keys)]
        if self.problems:
            print("\n%d to look at:" % len(self.problems))
            for problem in self.problems:
                print("  " + problem)
        if self.voided:
            print("\nThe run is void, and records neither its scoreboard nor its outcomes:")
            for reason in self.voided:
                print("  " + reason)
            return 1
        return int(bool(self.failing or self.problems))


def compare(files, args, data, width, answer, agrees, show):
    """Runs the cases of `files`, a list of (name, cases), that the run was asked for, with the suite's `data`, and
    returns the run's exit status (Results). A case has a `key` and a `label`, which a verbose run prints.
    `answer(name, batch)` returns the harness's answer to each case of the batch, `agrees(case, got)` returns true if an
    answer is right, and `show(case, got, cut)` returns the lines that tell how a case that does not agree differs,
    each cut at `cut` characters if it is not None. `width` is the width of the key's column."""
    results = Results(args, data, keys={case.key for _, cases in files for case in cases}, width=width)
    cut = clip(args.match)
    for name, cases in files:
        batch = [case for case in cases if data.runs(case.key, args.match)]
        if not batch:
            continue
        for case, got in zip(batch, answer(name, batch)):
            ok = agrees(case, got)
            results.case(case.key, int(ok), lines=() if ok else show(case, got, cut), part=name,
                         label=case.label or "")
    if not results.parts:
        sys.exit("no cases matched %s" % described(args.match))
    return results.finish()

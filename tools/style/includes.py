"""Orders includes as docs/conventions.md requires: within each run of includes, the file's own header, public headers,
internal headers, third-party headers and system headers, one blank line apart and each sorted, with a duplicate
dropped and one blank line after the run. A directive between two includes, such as a conditional, ends a run, and so
does text other than blank lines.

Which headers are third-party is the caller's to say: `third_party` holds their names, as they are included. Paths are
under the repository, spelled with forward slashes on every platform."""

import posixpath
import re

INCLUDE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]')

INCLUDE_SECTIONS = ("the file's own header", "public headers", "internal headers",
                    "third-party headers", "system headers")


def own_headers(path, names):
    """Returns the headers that the source at `path` implements, as it includes them: its public header, then the header
    with its own name beside it."""
    if not path.endswith((".cpp", ".c", ".mm")):
        return []
    stem = posixpath.splitext(posixpath.basename(path))[0]
    directory = posixpath.dirname(path)
    beside = (directory[len("lib/"):] if path.startswith("lib/") else directory) + "/" + stem + ".h"
    public = [n for n in names if n.startswith("pr/") and posixpath.basename(n) == stem + ".h"
              and directory.endswith("/src")]
    return public + [n for n in names if n == beside]


def include_section(name, bracket, own, third_party):
    """Returns the section that an include belongs to: 0 to 4, as INCLUDE_SECTIONS names them."""
    if name in own:
        return 0
    if bracket == "<":
        return 4
    if name in third_party:
        return 3
    return 1 if name.startswith("pr/") else 2


# The system headers that sort ahead of the others, in this order, because headers after them need what they declare:
# <windows.h>, which the rest of the Windows SDK needs, and <combaseapi.h>, which defines the interface keyword that
# COM's interfaces are declared with, as in WebView2.h.
INCLUDES_FIRST = ("windows.h", "combaseapi.h")


def include_sort_key(name, bracket):
    """Returns the sort key of an include: the path with its closing delimiter, so <string.h> sorts before <string>,
    and the headers of INCLUDES_FIRST ahead of every other, in their order."""
    if bracket == "<" and name in INCLUDES_FIRST:
        return chr(1 + INCLUDES_FIRST.index(name))
    return name + (">" if bracket == "<" else '"')


def runs(lines):
    """Yields the runs of includes as (first, last) line indices, each run bounded by includes and holding only
    includes and blank lines."""
    start = None
    last = None
    for index, line in enumerate(lines):
        if INCLUDE.match(line):
            if start is None:
                start = index
            last = index
        elif line.strip() and start is not None:
            yield start, last
            start = None
    if start is not None:
        yield start, last


def ordered(lines, first, last, own, third_party):
    """Returns the lines of the run from `first` to `last`, grouped and sorted."""
    sections = [[] for _ in INCLUDE_SECTIONS]
    seen = set()
    for line in lines[first:last + 1]:
        match = INCLUDE.match(line)
        if not match:
            continue
        bracket, name = match.group(1), match.group(2).strip()
        if (bracket, name) in seen:
            continue
        seen.add((bracket, name))
        sections[include_section(name, bracket, own, third_party)].append((bracket, name, line.rstrip()))
    result = []
    for number, section in enumerate(sections):
        if not section:
            continue
        if number == 0:
            section.sort(key=lambda entry: own.index(entry[1]))
        else:
            section.sort(key=lambda entry: include_sort_key(entry[1], entry[0]))
        if result:
            result.append("")
        result.extend(entry[2] for entry in section)
    return result


def ordered_text(path, text, third_party):
    """Returns `text`, the contents of the file at `path`, with its includes ordered."""
    lines = text.split("\n")
    names = [m.group(2).strip() for m in (INCLUDE.match(line) for line in lines) if m]
    own = own_headers(path, names)
    for first, last in reversed(list(runs(lines))):
        run = ordered(lines, first, last, own, third_party)
        lines[first:last + 1] = run
        # A run that lost its last section leaves the blank line before it beside the one that follows the run.
        end = first + len(run)
        while end + 1 < len(lines) and not lines[end].strip() and not lines[end + 1].strip():
            del lines[end]
    return "\n".join(lines)

"""Refills comment paragraphs so that lines break where they reach the line limit, and aligns the comments beside runs
of code, as docs/conventions.md requires.

A paragraph is a run of whole-line `//` comments at one column. A blank comment line, a list item, a line indented
past the comment's text, a row of aligned columns, a spec link and a section's title each stand on their own. If a
comment beside code moves to its run's column, its continuation lines move with it, and are refilled if they would pass
the limit."""

import re

from tools.style.source import (LINE_LIMIT, LIST_ITEM, SECTION_RULE, SPEC_LINE, SUBSECTION, comment_run_column,
                                 comment_words, line_comments)

# The extensions of the files whose `//` comments are refilled. In other languages, such as JavaScript, `//` can start a
# URL or a regular expression's text, so their comments are wrapped by hand.
EXTENSIONS = (".c", ".h", ".cpp", ".mm", ".slang")


def stands_alone(lines, number, column):
    """Returns true if the comment line at `column` is a paragraph on its own."""
    text, indented = comment_words(lines[number], column)
    return (not text or indented or "  " in text or LIST_ITEM.match(text) is not None
            or SPEC_LINE.match(text) is not None or SECTION_RULE.match(lines[number]) is not None
            or SUBSECTION.match(lines[number]) is not None)


def code_comment(line):
    """Returns the column of the `//` comment beside code on `line` and the end of that code, or None."""
    code = re.sub(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'', lambda m: " " * len(m.group(0)), line)
    own = len(line) - len(line.lstrip())
    at = code.find("//")
    return (at, len(code[:at].rstrip())) if at > own else None


def move_comment(lines, number, column, shared):
    """Moves the comment beside code on line `number`, at `column`, and its continuation lines to `shared`. Returns
    the replacement lines and the number of lines replaced."""
    end = number + 1
    while end < len(lines) and lines[end].startswith(" " * column + "//") and lines[end][:column].strip() == "":
        end += 1
    code = lines[number][:column].rstrip()
    moved = [code.ljust(shared) + lines[number][column:]]
    moved += [" " * shared + line[column:] for line in lines[number + 1:end]]
    if all(len(line) <= LINE_LIMIT for line in moved):
        return moved, end - number
    words = " ".join(line[column + 2:].strip() for line in lines[number:end]).split()
    out, line = [], code.ljust(shared) + "// " + words[0]
    for word in words[1:]:
        if len(line) + 1 + len(word) <= LINE_LIMIT:
            line += " " + word
        else:
            out.append(line)
            line = " " * shared + "// " + word
    out.append(line)
    return out, end - number


def align(text):
    """Returns `text` with the comments beside each run of code lines moved to the run's column
    (comment_run_column)."""
    lines = text.split("\n")
    comments = line_comments(text)
    runs, run, indent = [], [], 0
    for number, line in enumerate(lines):
        stripped = line.lstrip()
        own = len(line) - len(stripped)
        found = comments.get(number)
        if stripped.startswith("//"):
            if own <= indent and run:
                runs.append(run)
                run = []
            continue
        beside = code_comment(line) if found is not None and found[1] else None
        if beside is not None and (not run or own == indent):
            run.append((number, beside[1], beside[0]))
        else:
            if run:
                runs.append(run)
            run = [(number, beside[1], beside[0])] if beside is not None else []
        indent = own if beside is not None else 0
    if run:
        runs.append(run)
    for run in reversed(runs):
        shared = comment_run_column(run)
        for number, _, column in reversed(run):
            if column != shared:
                moved, count = move_comment(lines, number, column, shared)
                lines[number:number + count] = moved
    return "\n".join(lines)


def rewrap(text):
    """Returns `text` with each comment paragraph refilled to the line limit."""
    lines = text.split("\n")
    comments = line_comments(text)
    out, number = [], 0
    while number < len(lines):
        found = comments.get(number)
        if found is None or found[1] or stands_alone(lines, number, found[0]):
            out.append(lines[number])
            number += 1
            continue
        column = found[0]
        end = number + 1
        while end < len(lines) and comments.get(end) == (column, False) and not stands_alone(lines, end, column):
            end += 1
        words = " ".join(comment_words(lines[k], column)[0] for k in range(number, end)).split(" ")
        prefix = lines[number][:column + 2] + " "
        line = prefix + words[0]
        for word in words[1:]:
            if len(line) + 1 + len(word) <= LINE_LIMIT:
                line += " " + word
            else:
                out.append(line)
                line = prefix + word
        out.append(line)
        number = end
    return "\n".join(out)

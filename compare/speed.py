"""Prints a speed comparison: a program's rows, filed by engine, side by side.

The engines compare on cycles or on instructions (MEASURES). Cycles are what a call costs, including its waits on
memory, which retire no instructions; they compare engines on a machine that runs nothing else. Instructions barely move
with the machine's load, so they compare engines on a busy machine, though not their waits."""

# The measures that engines compare on, by the name of the option that chooses one.
MEASURES = ("cycles", "instructions")

from tools.bench import common


def table(command, what, measure):
    """Runs `command`, prints its rows side by side by engine, compared on `measure`, and returns false if the program
    failed."""
    rows = common.run_json(command, what)
    engines = {}
    for row in rows:
        engines.setdefault(row.pop("engine"), []).append(row)
    print_engines({"engines": engines}, measure)
    return not common.failed


def throughput(row):
    """Returns the MiB per second at which a row processed its `bytes`, or "-" if the row has no size or time."""
    if row is None or not row.get("bytes") or not row.get("time"):
        return "-"
    return "%.0f" % (row["bytes"] / (1 << 20) / (row["time"] / 1e3))


def print_engines(results, measure="cycles"):
    """Prints each row of Prax, filed as prax, and under it the row of the same name from each other engine, one line
    for each engine: its instructions and cycles, its `measure` as a multiple of Prax's, and its time for one call.
    Further columns appear if the rows carry the data: MiB per second for rows that count their bytes, the work that
    each engine did from a row's shape (the boxes laid out, reused and measured), the bytes that a terminal's lines
    hold per line, how many rows of the screen match Prax's, and the images that an engine drew through Prax's renderer.
    An engine whose rows count a device's time compares on time."""
    engines = [e for e in results["engines"] if e != "prax"]
    by_name = {engine: {row["name"]: row for row in rows} for engine, rows in results["engines"].items()}
    every = [row for rows in results["engines"].values() for row in rows]
    sized = any("bytes" in row for row in every)
    shaped = any("shape" in row for row in every)
    lined = any("lineBytes" in row for row in every)
    screens = any("sameRows" in row for row in every)
    rasterized = any("rasterized" in row for row in every)
    devices = any("gpu" in row["counts"]["time"] for row in every)

    def shape(row):
        work = row.get("shape", {})
        return "/".join(str(work[key]) if key in work else "-" for key in ("laidOut", "reused", "measured")) \
            if work else "-"

    def multiple(theirs, ours):
        if not theirs or not ours:
            return "-"
        # A multiple below 0.01 gets two significant figures, because two decimals would round it to zero.
        return "%.2f" % (theirs / ours) if theirs / ours >= 0.01 else "%.2g" % (theirs / ours)

    header = ["measure", "engine", "instr", "cycles", "x", "time"]
    header += ["raster"] if rasterized else []
    header += ["MiB/s"] if sized else []
    header += ["work"] if shaped else []
    header += ["B/line"] if lined else []
    header += ["same"] if screens else []
    lines = []
    for name, ours in by_name.get("prax", {}).items():
        mine = ours["counts"]["time"]
        rows = [("prax", ours)] + [(e, by_name[e][name]) for e in engines if name in by_name[e]]
        for index, (engine, row) in enumerate(rows):
            counts = row["counts"]["time"]
            # An engine whose work runs on a device compares on time, which holds the device's work.
            timed = "time" if "gpu" in counts else measure
            cells = [name if index == 0 else "", engine, common.scaled(counts["instructions"]),
                     common.scaled(counts.get("cycles", 0)),
                     "" if engine == "prax" else multiple(counts.get(timed, 0), mine.get(timed, 0)) + \
                     ("t" if timed != measure else ""),
                     common.duration(counts["time"])]
            cells += [str(row["rasterized"]) if row.get("rasterized") else ""] if rasterized else []
            cells += [throughput(row)] if sized else []
            cells += [shape(row)] if shaped else []
            cells += ["%.0f" % row["lineBytes"] if "lineBytes" in row else "-"] if lined else []
            if screens:
                cells += ["%d/%d" % (row["sameRows"], row["rows"]) if "sameRows" in row else ""]
            lines.append(cells)
    print(common.text_table(header, lines, left=2))
    print("x: the engine's %s as a multiple of Prax's; above 1, Prax is faster." % measure)
    if devices:
        print("t: an engine that works on a device, compared on its time, which holds the device's work.")
    if rasterized:
        print("raster: the images of what the engine drew through Prax's renderer, as it has no form of it.")
    if sized:
        print("MiB/s: the bytes processed per second, on the clock.")
    if shaped:
        print("work: laid out/reused/measured.")
    if lined:
        print("B/line: the bytes that the terminal's lines hold for each line of its screen and scrollback.")
    if screens:
        print("same: the rows of the screen whose text is Prax's, after the same input.")

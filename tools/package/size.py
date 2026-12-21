"""The bytes that lib/intl, with the lib/locale and lib/unicode that it reads, and lib/charset add to a program, by what
they hold; and beside them, on macOS, ICU's: the data of the platform's ICU and the code of libicucore, which the
intl comparison measures lib/intl against (compare/intl.py). Also the bytes of the draw size clients
(tools/bench/draw_size), linked programs that draw with lib/draw."""

import ctypes
import glob
import json
import os
import re
import struct
from collections import defaultdict

from tools import dev
from tools.fetch import checkouts

# The libraries that take ICU's place, under a build's lib directory, and their targets.
LIBRARIES = ("intl/libpr_intl.a", "locale/libpr_locale.a", "unicode/libpr_unicode.a", "charset/libpr_charset.a")
TARGETS = ("pr_intl", "pr_locale", "pr_unicode", "pr_charset")

# What each object that holds generated data holds, by the start of its name. An object that is not here holds code.
GROUPS = (
    ("collation", ("intl_collation_data", "intl_collation_root_data")),
    ("time zones", ("intl_zone_data",)),
    ("display names", ("intl_display_data",)),
    ("currencies", ("intl_currency_data",)),
    ("units", ("intl_unit_data",)),
    ("locale formats", ("intl_date_data", "intl_relative_data", "intl_number_data", "intl_list_data",
                        "intl_plural_data", "intl_locale_data", "locale_data", "locale_id_data")),
    ("unicode", ("unicode_",)),
    ("charsets", ("charset_tables",)),
)

# The groups whose two sides hold the same: lib/intl holds the units that ECMA-402 sanctions, and ICU every unit that
# CLDR names.
UNMATCHED = ("units",)

# ICU's data that the libraries have no counterpart of, by the start of its item's path past the package's name, or its
# extension: transliteration, the rule-based number formats, the dictionaries of word breaks, character names,
# StringPrep, the confusables of spoof checks, the distances of locale matching, the aliases of every converter, and
# the converters of the charsets that the Encoding Standard does not name (charset_converters).
ICU_LEFT_OUT = ("translit/", "rbnf/", "spp/", "unames.icu", "cnvalias.icu", "confusables.cfu", "langInfo.res")
ICU_LEFT_OUT_EXTENSIONS = (".dict", ".cfu", ".spp")

# The group of each of ICU's items, by the start of its path; the rest of its .res are locale formats, and the rest of
# its .icu, .nrm and .brk Unicode's.
ICU_GROUPS = (
    ("coll/", "collation"),
    ("zone/", "time zones"), ("zoneinfo64.res", "time zones"), ("metaZones.res", "time zones"),
    ("timezoneTypes.res", "time zones"), ("windowsZones.res", "time zones"),
    ("lang/", "display names"), ("region/", "display names"),
    ("curr/", "currencies"),
    ("unit/", "units"),
    ("brkitr/", "unicode"),
)

# The segments of libicucore that a program maps from it, its code and constant data.
ICU_SEGMENTS = ("__TEXT", "__DATA_CONST", "__AUTH_CONST", "__DATA", "__AUTH", "__DATA_DIRTY")


def group(name):
    """Returns the group of an object of the libraries, by its name, "code" where it holds no generated data."""
    for title, starts in GROUPS:
        if name.startswith(starts):
            return title
    return "code"


def library_sizes(build):
    """Returns the bytes of code and constant data that the libraries of `build` hold, by group: each object's text and
    data, as the platform's size reports them, without its debug information."""
    if not dev.has("size"):
        dev.fail("measuring the libraries needs the platform's size")
    found = defaultdict(int)
    for library in LIBRARIES:
        path = os.path.join(build, "lib", library)
        for line in dev.output(["size", path]).splitlines()[1:]:
            fields = line.split()
            if len(fields) < 3 or not fields[0].isdigit():
                continue
            name = re.sub(r".*\((.*)\)$", r"\1", fields[-1])
            found[group(os.path.basename(name))] += int(fields[0]) + int(fields[1])
    return found


def icu_data():
    """Returns the platform's ICU data file, or None."""
    files = sorted(glob.glob("/usr/share/icu/icudt*l.dat"))
    return files[-1] if files else None


def icu_items(path):
    """Returns the items of the ICU data file at `path`, each its path past the package's name and its bytes, from its
    table of contents: the header's size, then the count of items and each's offsets of its name and its data from
    the table."""
    with open(path, "rb") as f:
        data = f.read()
    table = struct.unpack_from("<H", data, 0)[0]
    count = struct.unpack_from("<I", data, table)[0]
    starts = []
    for i in range(count):
        name_offset, data_offset = struct.unpack_from("<II", data, table + 4 + 8 * i)
        end = data.index(b"\0", table + name_offset)
        starts.append((data[table + name_offset:end].decode().split("/", 1)[1], table + data_offset))
    starts.append(("", len(data)))
    return [(name, following - start) for (name, start), (_, following) in zip(starts, starts[1:])]


def charset_converters():
    """Returns the converters that libicucore opens for the Encoding Standard's encodings (encodings.json), by their
    names, which are their items' names in ICU's data. An encoding that ICU computes, as UTF-8 is, has no item."""
    checkouts.fetch("encodings")
    with open(os.path.join(checkouts.THIRD_PARTY, "encoding", "encodings.json"), encoding="utf-8") as f:
        names = [encoding["name"] for group in json.load(f) for encoding in group["encodings"]]
    icu = ctypes.CDLL("/usr/lib/libicucore.A.dylib")
    icu.ucnv_open.restype = ctypes.c_void_p
    icu.ucnv_open.argtypes = [ctypes.c_char_p, ctypes.POINTER(ctypes.c_int)]
    icu.ucnv_getName.restype = ctypes.c_char_p
    icu.ucnv_getName.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int)]
    icu.ucnv_close.argtypes = [ctypes.c_void_p]
    found = set()
    for name in names:
        error = ctypes.c_int(0)
        converter = icu.ucnv_open(name.encode(), ctypes.byref(error))
        if converter is None or error.value > 0:
            continue
        found.add(icu.ucnv_getName(converter, ctypes.byref(error)).decode())
        icu.ucnv_close(converter)
    return found


def icu_group(name, converters):
    """Returns the group of an item of ICU's data, or None where the libraries have no counterpart. `converters` are
    the converters of the Encoding Standard's charsets."""
    if name.endswith(".cnv"):
        return "charsets" if name[:-len(".cnv")] in converters else None
    if name.startswith(ICU_LEFT_OUT) or name.endswith(ICU_LEFT_OUT_EXTENSIONS):
        return None
    for start, title in ICU_GROUPS:
        if name.startswith(start):
            return title
    if name.endswith(".res"):
        return "locale formats"
    return "unicode"


def icu_sizes():
    """Returns the bytes of ICU's data by group, those left out under None, and of libicucore's mapped segments under
    "code", which holds its code and the Unicode properties that it builds in; or None off macOS."""
    path = icu_data()
    if not dev.darwin() or path is None:
        return None
    found = defaultdict(int)
    converters = charset_converters()
    for name, size in icu_items(path):
        found[icu_group(name, converters)] += size
    segments = dev.output(["dyld_info", "-segments", "/usr/lib/libicucore.A.dylib"])
    for match in re.finditer(r"^\s+0x[0-9A-Fa-f]+\s+(__[A-Z_]+)\s+(\d+)KB", segments, re.MULTILINE):
        if match.group(1) in ICU_SEGMENTS:
            found["code"] += int(match.group(2)) * 1024
    return found


def report(build, icu):
    """Prints the bytes of the libraries of `build` by group, and with `icu`, ICU's beside them, with the totals of the
    groups whose two sides hold the same."""
    ours = library_sizes(build)
    theirs = icu_sizes() if icu else None
    if icu and theirs is None:
        dev.fail("the comparison with ICU reads the platform's ICU, on macOS")
    titles = [title for title, _ in GROUPS] + ["code"]
    kilobytes = lambda size: "%8d KB" % (size // 1024)
    print("%-16s %11s%s" % ("", "prax", "%11s" % "ICU" if theirs else ""))
    for title in titles:
        note = "  (not alike: ECMA-402's units and CLDR's)" if title in UNMATCHED and theirs else ""
        print("%-16s %s%s%s" % (title, kilobytes(ours[title]), " " + kilobytes(theirs[title]) if theirs else "",
                                note))
    matched = [title for title in titles if title not in UNMATCHED or not theirs]
    total = sum(ours[title] for title in matched)
    print("%-16s %s%s" % ("total", kilobytes(total),
                          " " + kilobytes(sum(theirs[title] for title in matched)) if theirs else ""))
    if theirs:
        print("\nICU's code is libicucore's, with the Unicode properties that it builds in, and what it holds that "
              "the libraries have no counterpart of. Its charsets are the converters that it opens for the Encoding "
              "Standard's encodings, some of which extend others. Its data that the libraries have no counterpart of, "
              "%d KB, is left out: transliteration, rule-based number formats, dictionaries, character names, "
              "StringPrep, confusables, locale matching, and the converters of other charsets." % (theirs[None] // 1024))


def stripped_size(path, scratch):
    """Returns the bytes of the program at `path` without its symbols: of a copy under `scratch` that the platform's
    strip strips, or of the program itself where there is no strip, as on Windows, whose symbols are in the PDB."""
    if dev.WINDOWS or not dev.has("strip"):
        return os.path.getsize(path)
    copy = os.path.join(scratch, os.path.basename(path))
    dev.run(["strip", "-o", copy, path])
    return os.path.getsize(copy)


def draw_report(directory):
    """Prints the bytes of each draw size client that tools/bench/draw_size built in its build directory `directory`
    and what each adds to the empty program, which is built and linked as they are and has nothing of lib/draw."""
    clients = {}
    with open(os.path.join(directory, "draw_size_clients.txt"), encoding="utf-8") as f:
        for line in f:
            name, path = line.rstrip("\n").split(" ", 1)
            clients[name] = path
    scratch = os.path.join(directory, "stripped")
    os.makedirs(scratch, exist_ok=True)
    sizes = {name: (os.path.getsize(path), stripped_size(path, scratch)) for name, path in clients.items()}
    empty = sizes["empty"]
    print("%-10s %12s %12s %12s %12s" % ("client", "file", "stripped", "file added", "stripped added"))
    for name, (file, stripped) in sizes.items():
        print("%-10s %12s %12s %12s %12s" % (name, "{:,}".format(file), "{:,}".format(stripped),
                                             "{:,}".format(file - empty[0]), "{:,}".format(stripped - empty[1])))

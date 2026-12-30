"""Runs the code generators for the build, which compiles the tables that they write from its own tree (PR_GENERATED),
and keeps their public headers, which the repository holds, as they write them.

A generator's run is kept in a cache that every worktree shares through third_party (CACHE), by the key of its inputs:
its code (every module under tools that it imports, and the data files beside the generators), the pins of the
checkouts that it reads, and its arguments. So a run happens once for its inputs, on any build of any worktree, and
the rest copy it. A generator imports only tools.gen and tools.style, which lint checks, so that a change to the rest
of tools leaves its key as it is.

    python3 -m tools.gen.generate build NAME --stamp FILE --out DIR [ARG...]
        the build's step: copies the generator's tables into DIR, from the cache or a run, fails if a public header that
        the repository holds differs from what it writes, and touches FILE
    python3 -m tools.gen.generate headers [NAME...]
        writes the generators' public headers into the repository (./dev.sh gen)
    python3 -m tools.gen.generate cmake FILE
        writes the generators' tables, by generator, as CMake lists (cmake/generate.cmake)
    python3 -m tools.gen.generate key NAME [ARG...]
        prints the key of a generator's run
"""

import ast
import contextlib
import filecmp
import hashlib
import importlib
import io
import os
import shutil
import sys
import time

import tools
from tools import dev
from tools.fetch import checkouts
from tools.gen import gen_common

ROOT = tools.ROOT
CACHE = os.path.join(checkouts.THIRD_PARTY, "generated")

# How long a cached run that no build has used is kept.
UNUSED_DAYS = 30


class Generator:
    """A generator: the checkouts that it reads, and the files that it writes, as paths under the repository, spelled
    with forward slashes on every platform, as CMake and the cache name them. Those under an include directory are
    public headers, which the repository holds; the build compiles the rest."""

    def __init__(self, checkouts, outputs):
        self.checkouts = checkouts
        self.outputs = outputs

    def public(self):
        return [path for path in self.outputs if "/include/" in path]

    def tables(self):
        return [path for path in self.outputs if "/include/" not in path]


def files(directory, *names):
    return tuple("lib/%s/%s" % (directory, name) for name in names)


def pairs(directory, *stems):
    return tuple("lib/%s/%s%s" % (directory, stem, ext) for stem in stems for ext in (".h", ".cpp"))


GENERATORS = {
    "av1": Generator(("av1_spec",), pairs("av1/src", "av1_tables")),
    "brotli": Generator(("rfcs",), pairs("brotli/src", "brotli_tables")),
    "charset": Generator(("encodings",), files("charset/include/pr", "charset_names.h")
                         + pairs("charset/src", "charset_labels", "charset_tables", "charset_pdf_doc")),
    "css": Generator(("webref", "drafts"),
                     files("css/include/pr", "css_descriptors.h", "css_keywords.h", "css_properties.h")
                     + pairs("css/src", "css_at_rule", "css_color", "css_keyword", "css_property", "css_pseudo",
                             "css_style_group", "css_terminal", "css_value_def")
                     + files("css/src", "css_counter_style.cpp", "css_grammar.cpp", "css_unit.cpp")),
    "dom": Generator(("webref",), files("dom/include/pr", "dom_event_handler.h", "dom_input_type.h", "dom_tag.h")
                     + pairs("dom/src", "dom_attribute", "dom_event_handler", "dom_tag")),
    "float": Generator((), files("core/src", "float_convert_tables.h")),
    "font": Generator(("agl",), pairs("font/src", "font_glyph_list")),
    "gpu": Generator((), files("gpu/include/pr", "gpu_format.h") + files("gpu/src", "gpu_formats.h")),
    "html": Generator(("webref", "entities"), pairs("html/src", "html_adjust")
                      + files("html_entity/src", "html_entity.cpp")),
    "hyphen": Generator(("hyphenation", "encodings", "libhyphen"), pairs("text/src", "text_hyphen_data")
                        + pairs("text/tests", "text_hyphen_fixtures")),
    "intl": Generator(("cldr", "unicode", "tzdb"), pairs(
        "intl/src", "intl_calendar_data", "intl_collation_data", "intl_collation_root_data", "intl_currency_data",
        "intl_date_data", "intl_display_data", "intl_list_data", "intl_locale_data", "intl_number_data",
        "intl_plural_data", "intl_region_data", "intl_relative_data", "intl_time_zone_data", "intl_unit_data",
        "intl_zone_data")),
    "locale": Generator(("cldr",), files("locale/include/pr", "locale.h", "locale_preferences.h")
                        + pairs("locale/src", "locale_data", "locale_id_data")),
    "mathml": Generator(("mathml",), pairs("font/src", "font_math_unicode") + pairs("mathml/src", "mathml_dictionary")
                        + pairs("tex/src", "tex_dictionary")),
    "pdf": Generator(("arlington",), pairs("pdf/src", "pdf_model_data")),
    "pdf_cmaps": Generator(("cmaps",), pairs("pdf/src", "pdf_cmap_data")),
    "pdf_fonts": Generator(("core14_afm",), pairs("pdf/src", "pdf_standard_fonts")),
    "shaping": Generator(("unicode", "microsoft-use"), pairs("text/backends/builtin/src", "ot_syllable_data")),
    "svg": Generator(("webref",), files("svg/include/pr", "svg_attribute.h")
                     + pairs("svg/src", "svg_animate_names", "svg_attribute")),
    "time_zone": Generator(("tzdb", "cldr"), files("date_time/include/pr", "time_zones.h")
                           + files("date_time/src", "time_zone_data.h", "time_zone_data.cpp",
                                   "time_zone_tzif_data.cpp")
                           + pairs("app/backends/win32/src", "app_win32_time_zones")),
    "unicode": Generator(("unicode", "cldr"), files("unicode/src", "unicode_bidi_data.cpp", "unicode_data.cpp",
                                                    "unicode_idna_data.cpp", "unicode_line_break_data.cpp",
                                                    "unicode_normalization_data.cpp", "unicode_property_data.cpp",
                                                    "unicode_staged.h")),
    "url": Generator(("publicsuffix",), pairs("url/src", "url_public_suffix", "url_scheme")),
    "vulkan": Generator(("vulkan_registry",), pairs("gpu/backends/vulkan/src", "vulkan_extensions")),
    "wasm": Generator((), files("wasm/src", "wasm_simd.c", "wasm_simd.h", "wasm_simd_table.h")),
    "webidl": Generator(("webref",), pairs("webidl/src", "webidl_error")),
    "webp": Generator(("rfcs",), pairs("webp/src", "vp8_tables")),
}


# ----------------------------------------------------------------------------------------------------------------------
# The key of a run

def module_file(module):
    """Returns the file of a module of tools, or None for a module outside the repository."""
    if module != "tools" and not module.startswith("tools."):
        return None
    base = os.path.join(ROOT, *module.split("."))
    for candidate in (base + ".py", os.path.join(base, "__init__.py")):
        if os.path.isfile(candidate):
            return candidate
    return None


def imported(path):
    """Returns the files of the modules of tools that the module at `path` imports, the packages that hold them among
    them."""
    out = set()
    for node in ast.walk(ast.parse(open(path, encoding="utf-8").read(), path)):
        names = []
        if isinstance(node, ast.Import):
            names = [alias.name for alias in node.names]
        elif isinstance(node, ast.ImportFrom) and node.module and node.level == 0:
            names = [node.module] + [node.module + "." + alias.name for alias in node.names]
        for name in names:
            parts = name.split(".")
            for length in range(1, len(parts) + 1):
                found = module_file(".".join(parts[:length]))
                if found:
                    out.add(found)
    return out


def code(name):
    """Returns the files that a generator's run depends on in the repository, sorted: its module and every module of
    tools that it imports, directly or not, and the data files beside the generators (.txt)."""
    seen = set()
    todo = [module_file("tools.gen.gen_" + name)]
    while todo:
        path = todo.pop()
        if path in seen:
            continue
        seen.add(path)
        todo += imported(path) - seen
    for directory, _, names in os.walk(os.path.dirname(__file__)):
        seen |= {os.path.join(directory, n) for n in names if n.endswith(".txt")}
    return sorted(seen)


def pins(name):
    """Returns what pins the checkouts that a generator reads: each fetch's description."""
    out = []
    for checkout in GENERATORS[name].checkouts:
        for part in checkouts.CHECKOUTS[checkout]():
            out.append("%s %s %r" % (checkout, type(part).__name__, sorted(vars(part).items())))
    return out


def key(name, args):
    """Returns the key of a generator's run with `args`: a digest of its code, its checkouts' pins and the
    arguments. Its files are named and ordered by their paths under the repository with forward slashes, so that every
    platform computes the same key."""
    digest = hashlib.sha256()
    digest.update(repr((name, list(args), pins(name))).encode("utf-8"))
    for relative, path in sorted((os.path.relpath(path, ROOT).replace(os.sep, "/"), path) for path in code(name)):
        digest.update(relative.encode("utf-8") + b"\0")
        with open(path, "rb") as f:
            digest.update(f.read())
        digest.update(b"\0")
    return digest.hexdigest()[:20]


# ----------------------------------------------------------------------------------------------------------------------
# Runs and the cache

def run(name, args, out):
    """Runs a generator's main with `args`, writing its files into `out`, and fails unless they are the ones that
    GENERATORS lists. Its output is printed only if it fails. A generator may import another, so the module is imported
    once and its main called, rather than run again as __main__."""
    gen_common.OUT = out
    argv = sys.argv
    sys.argv = ["gen_" + name] + list(args)
    printed = io.StringIO()
    try:
        with contextlib.redirect_stdout(printed):
            importlib.import_module("tools.gen.gen_" + name).main()
    except BaseException:
        sys.stdout.write(printed.getvalue())
        raise
    finally:
        sys.argv = argv
        gen_common.OUT = ROOT
    written = set()
    for directory, _, names in os.walk(out):
        written |= {os.path.relpath(os.path.join(directory, n), out).replace(os.sep, "/") for n in names}
    listed = set(GENERATORS[name].outputs)
    if written != listed:
        dev.fail("gen_%s wrote %s and not %s, unlike its outputs in tools/gen/generate.py" % (
            name, ", ".join(sorted(written - listed)) or "nothing else", ", ".join(sorted(listed - written)) or "less"))


def entry(name, args):
    """Returns the cache's directory of a generator's run with `args`, running it there if the cache lacks it. A run
    is written beside the cache's runs and renamed into place, so that a build never sees a run in part, and two builds
    that run it at once keep the first."""
    path = os.path.join(CACHE, name, key(name, args))
    if not os.path.isdir(path):
        # The checkouts stay as the run's pins have them until it ends, and a run that another process finished while
        # this one waited for them is kept.
        with checkouts.locked(*GENERATORS[name].checkouts):
            if not os.path.isdir(path):
                prune(name)
                checkouts.fetch(*GENERATORS[name].checkouts)
                print("generating %s" % name, flush=True)
                started = time.time()
                partial = "%s.%d" % (path, os.getpid())
                shutil.rmtree(partial, ignore_errors=True)
                run(name, args, partial)
                try:
                    os.rename(partial, path)
                except OSError:
                    shutil.rmtree(partial, ignore_errors=True)
                    if not os.path.isdir(path):
                        raise
                print("generated %s in %.1fs" % (name, time.time() - started), flush=True)
    os.utime(path)
    return path


def prune(name):
    """Removes a generator's runs that no build has used for UNUSED_DAYS, and runs in part that a failed build left as
    long ago, which no run still writes."""
    directory = os.path.join(CACHE, name)
    if not os.path.isdir(directory):
        return
    for found in os.listdir(directory):
        path = os.path.join(directory, found)
        if time.time() - os.path.getmtime(path) > UNUSED_DAYS * 86400:
            shutil.rmtree(path, ignore_errors=True)


def copy(source, target):
    """Copies `source` to `target` unless it holds the same bytes, which keeps its time for what depends on it."""
    if os.path.isfile(target) and filecmp.cmp(source, target, shallow=False):
        return False
    os.makedirs(os.path.dirname(target), exist_ok=True)
    shutil.copyfile(source, target)
    return True


def tables():
    """Returns the tables that the generators' runs with their default arguments write, as {path under the repository:
    text}, running those that the cache lacks."""
    out = {}
    for name, generator in sorted(GENERATORS.items()):
        cached = entry(name, ())
        for path in generator.tables():
            with open(os.path.join(cached, path), encoding="utf-8") as f:
                out[path] = f.read()
    return out


# ----------------------------------------------------------------------------------------------------------------------
# Commands

def build(name, stamp, out, args):
    cached = entry(name, args)
    stale = [path for path in GENERATORS[name].public()
             if not os.path.isfile(os.path.join(ROOT, path))
             or not filecmp.cmp(os.path.join(cached, path), os.path.join(ROOT, path), shallow=False)]
    if stale:
        dev.fail("%s %s from what gen_%s writes; ./dev.sh gen %s rewrites %s"
                 % (", ".join(stale), "differs" if len(stale) == 1 else "differ", name, name,
                    "it" if len(stale) == 1 else "them"))
    for path in GENERATORS[name].tables():
        copy(os.path.join(cached, path), os.path.join(out, path))
    os.makedirs(os.path.dirname(stamp), exist_ok=True)
    with open(stamp, "w"):
        pass


def headers(names):
    for name in names:
        cached = entry(name, ())
        for path in GENERATORS[name].public():
            if copy(os.path.join(cached, path), os.path.join(ROOT, path)):
                print("wrote %s" % path)


def cmake(path):
    lines = ["# Written by tools/gen/generate.py: the tables and public headers of each generator, as paths under the "
             "repository.\n",
             "set(PR_GENERATORS %s)\n" % " ".join(sorted(GENERATORS))]
    for name, generator in sorted(GENERATORS.items()):
        lines.append("set(PR_GENERATED_%s %s)\n" % (name, " ".join(generator.tables())))
        lines.append("set(PR_GENERATED_PUBLIC_%s %s)\n" % (name, " ".join(generator.public())))
    text = "".join(lines)
    if not os.path.isfile(path) or open(path, encoding="utf-8").read() != text:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)


def main(argv):
    if len(argv) >= 6 and argv[0] == "build" and argv[2] == "--stamp" and argv[4] == "--out":
        name = argv[1]
        if name not in GENERATORS:
            dev.fail("no generator named %s" % name)
        build(name, argv[3], argv[5], argv[6:])
    elif argv[:1] == ["headers"]:
        unknown = [n for n in argv[1:] if n not in GENERATORS]
        if unknown:
            dev.fail("no generator named %s; they are %s" % (", ".join(unknown), ", ".join(sorted(GENERATORS))))
        headers(argv[1:] or sorted(GENERATORS))
    elif len(argv) == 2 and argv[0] == "cmake":
        cmake(argv[1])
    elif len(argv) >= 2 and argv[0] == "key" and argv[1] in GENERATORS:
        print(key(argv[1], argv[2:]))
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])

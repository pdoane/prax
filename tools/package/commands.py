"""`./dev.sh package`: the libraries built with the build's defaults and installed, then tools/package built and run
against the installed package, and configured against the source tree as FetchContent adds it.

Prax compiles once. The installed package is what the consumer builds and links against, which checks what the
package exports. The source tree is configured as a consumer's subproject and not built again: what that way of taking
Prax adds is its configuration, as the build of the installed package compiles the same libraries."""

import os
import shutil

from tools import dev
from tools.build import build as builds
from tools.package import size as sizes

USAGE = {
    "package": """\
./dev.sh package [--languages LANGUAGE,...]
    the libraries as a consumer takes them: built with the build's defaults and installed, tools/package built against
    the installed package and run, and configured against the source tree as FetchContent adds it. --languages
    builds lib/intl with the locale data of those languages alone and lib/text with their hyphenation rules alone
    (PR_INTL_LANGUAGES, PR_TEXT_HYPHEN_LANGUAGES), as --languages en,ja, and prints lib/intl's size (./dev.sh size)""",
    "size": """\
./dev.sh size [languages] [--icu]
    the code and data that lib/intl, with the lib/locale and lib/unicode that it reads, and lib/charset add to a
    program, by what they hold, in the default build or `languages`, its locale data of English and Spanish alone.
    --icu prints the platform's ICU beside them, on macOS: its data by the same groups, without what they have no
    counterpart of, and libicucore's code""",
}


def package(argv):
    dev.usage(argv, USAGE["package"])
    languages = []
    if argv[:1] == ["--languages"] and len(argv) == 2:
        languages = argv[1].split(",")
    elif argv:
        dev.fail(USAGE["package"])
    downloads = "-DPR_DOWNLOAD_DIR=" + os.path.join(dev.ROOT, "third_party", "downloads")
    strict = builds.strict_warnings()
    if dev.WINDOWS:
        builds.msvc_environment(builds.PACKAGE)
    library = os.path.join(builds.PACKAGE, "library")
    prefix = os.path.join(builds.PACKAGE, "prefix")
    launcher = builds.compiler_launcher()
    dev.run(["cmake", "-S", ".", "-B", library, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             "-DCMAKE_INSTALL_PREFIX=" + prefix, "-DPR_INTL_LANGUAGES=" + ";".join(languages),
             "-DPR_TEXT_HYPHEN_LANGUAGES=" + ";".join(languages), *strict, *launcher,
             downloads])
    dev.run(["cmake", "--build", library])
    if languages and dev.has("size"):
        sizes.report(library, icu=False)
    shutil.rmtree(prefix, ignore_errors=True)
    dev.run(["cmake", "--install", library])
    installed = os.path.join(builds.PACKAGE, "installed")
    dev.run(["cmake", "-S", "tools/package", "-B", installed, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             "-DCMAKE_PREFIX_PATH=" + prefix, *strict, *launcher])
    dev.run(["cmake", "--build", installed])
    dev.run([dev.executable(installed, "consumer")])
    dev.run(["cmake", "-S", "tools/package", "-B", os.path.join(builds.PACKAGE, "source"), "-G", "Ninja",
             "-DCMAKE_BUILD_TYPE=Release", "-DPRAX_SOURCE_DIR=" + dev.ROOT, downloads, *strict])


def size(argv):
    dev.usage(argv, USAGE["size"])
    icu = "--icu" in argv
    rest = [argument for argument in argv if argument != "--icu"]
    if rest not in ([], ["languages"]):
        dev.usage(argv, USAGE["size"], 1)
    built = builds.build(rest[0] if rest else "default", list(sizes.TARGETS))
    sizes.report(built.directory, icu)

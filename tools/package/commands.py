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
    counterpart of, and libicucore's code
./dev.sh size draw [--metal [--small]]
    the bytes of the release build's minimal draw clients (tools/bench/draw_size), which record a small picture and
    render it with the selector's renderer on the platform's GPU device, the same with color emoji from bitmap strikes
    and no lib/svg, or the CPU executor in memory, and what each adds to an empty program, as linked and stripped.
    --metal builds them, on macOS, as a consumer of Prax with Metal its only GPU backend and no writers, as a Metal
    client ships, where the GPU clients link no CPU executor. --small also compiles them for size (-Oz) and strips their
    local symbols as they link (-Wl,-x)""",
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
    if argv == ["draw"]:
        built = builds.build("release", ["draw_size"])
        sizes.draw_report(os.path.join(built.directory, "tools", "bench", "draw_size"))
        return
    if argv[:2] == ["draw", "--metal"]:
        small = argv[2:] == ["--small"]
        if not dev.darwin() or not (small or len(argv) == 2):
            dev.usage(argv, USAGE["size"], 1)
        draw_metal(small)
        return
    icu = "--icu" in argv
    rest = [argument for argument in argv if argument != "--icu"]
    if rest not in ([], ["languages"]):
        dev.usage(argv, USAGE["size"], 1)
    built = builds.build(rest[0] if rest else "default", list(sizes.TARGETS))
    sizes.report(built.directory, icu)


def draw_metal(small):
    """Builds the draw size clients as a consumer of Prax with Metal its only GPU backend, without the writers, and
    prints their sizes. The build has the CPU executor, which the CPU client links and the GPU client does not. With
    `small`, they compile for size and link without local symbols."""
    directory = os.path.join(builds.PACKAGE, "draw-metal-small" if small else "draw-metal")
    options = ["-DPR_GPU_VULKAN=OFF", "-DPR_GPU_METAL4=OFF", "-DPR_DRAW_CPU=ON", "-DPR_DRAW_WRITER_PDF=OFF",
               "-DPR_DRAW_WRITER_SVG=OFF"]
    if small:
        options += ["-DCMAKE_%s_FLAGS_RELEASE=-Oz -DNDEBUG" % language for language in ("C", "CXX", "OBJCXX")]
        options.append("-DCMAKE_EXE_LINKER_FLAGS_RELEASE=-Wl,-x")
    dev.run(["cmake", "-S", "tools/bench/draw_size", "-B", directory, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             *options, *builds.strict_warnings(), *builds.compiler_launcher(),
             "-DPR_DOWNLOAD_DIR=" + os.path.join(dev.ROOT, "third_party", "downloads")])
    dev.run(["cmake", "--build", directory, "--target", "draw_size"])
    sizes.draw_report(directory)

"""`./dev.sh package`: the libraries built with the build's defaults and installed, then tools/package built and run
against the installed package, and configured against the source tree as FetchContent adds it.

Prax compiles once. The installed package is what the consumer builds and links against, which checks what the
package exports. The source tree is configured as a consumer's subproject and not built again: what that way of taking
Prax adds is its configuration, as the build of the installed package compiles the same libraries."""

import os
import shutil

from tools import dev
from tools.build import build as builds

USAGE = {
    "package": """\
./dev.sh package
    the libraries as a consumer takes them: built with the build's defaults and installed, tools/package built against
    the installed package and run, and configured against the source tree as FetchContent adds it""",
}


def package(argv):
    dev.usage(argv, USAGE["package"])
    downloads = "-DPR_DOWNLOAD_DIR=" + os.path.join(dev.ROOT, "third_party", "downloads")
    strict = builds.strict_warnings()
    if dev.WINDOWS:
        builds.msvc_environment(builds.PACKAGE)
    library = os.path.join(builds.PACKAGE, "library")
    prefix = os.path.join(builds.PACKAGE, "prefix")
    launcher = builds.compiler_launcher()
    dev.run(["cmake", "-S", ".", "-B", library, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             "-DCMAKE_INSTALL_PREFIX=" + prefix, *strict, *launcher, downloads])
    dev.run(["cmake", "--build", library])
    shutil.rmtree(prefix, ignore_errors=True)
    dev.run(["cmake", "--install", library])
    installed = os.path.join(builds.PACKAGE, "installed")
    dev.run(["cmake", "-S", "tools/package", "-B", installed, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             "-DCMAKE_PREFIX_PATH=" + prefix, *strict, *launcher])
    dev.run(["cmake", "--build", installed])
    dev.run([dev.executable(installed, "consumer")])
    dev.run(["cmake", "-S", "tools/package", "-B", os.path.join(builds.PACKAGE, "source"), "-G", "Ninja",
             "-DCMAKE_BUILD_TYPE=Release", "-DPRAX_SOURCE_DIR=" + dev.ROOT, downloads, *strict])

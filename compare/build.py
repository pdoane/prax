"""The builds of the comparisons: Prax built as a consumer takes it and installed, and this project, built against the
installed package. Both are release builds, as the benchmarks measure."""

import os
import subprocess

from tools import dev
from tools.build import build as builds

# Where the comparisons build: Prax's build and its installed package, and this project's build.
ROOT = os.path.join(dev.ROOT, "build-compare")
PRAX = os.path.join(ROOT, "prax")
PREFIX = os.path.join(ROOT, "prefix")
PROJECT = os.path.join(ROOT, "compare")
SOURCE = os.path.join(dev.ROOT, "compare")


def build(targets, prax=()):
    """Builds and installs Prax, then builds `targets` of this project against the installed package, and `prax`, the
    programs of Prax's release build that the comparisons run whole. Nothing is built for comparisons that run no
    program of either, as one that runs only another implementation's does."""
    if not targets and not prax:
        return
    downloads = "-DPR_DOWNLOAD_DIR=" + os.path.join(dev.ROOT, "third_party", "downloads")
    if dev.WINDOWS:
        builds.msvc_environment(ROOT)
    launcher = builds.compiler_launcher()
    dev.run(["cmake", "-S", dev.ROOT, "-B", PRAX, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             "-DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON",  # as the release build is measured
             "-DCMAKE_INSTALL_PREFIX=" + PREFIX, *launcher, downloads])
    dev.run(["cmake", "--build", PRAX])
    dev.run(["cmake", "--install", PRAX], stdout=subprocess.DEVNULL)
    dev.run(["cmake", "-S", SOURCE, "-B", PROJECT, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             "-DCMAKE_PREFIX_PATH=" + PREFIX, *launcher, downloads])
    if targets:
        dev.run(["cmake", "--build", PROJECT, "--target", *targets])
    if prax:
        builds.configure(dev.ROOT, builds.RELEASE, "Release")
        dev.run(["cmake", "--build", builds.RELEASE] + [part for target in prax for part in ("--target", target)])


def program(name):
    """Returns the path of this project's program `name`."""
    return dev.executable(PROJECT, name)

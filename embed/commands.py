"""`./dev.sh embed`: applications of other toolkits that embed Prax (embed/README.md), a project of its own."""

import os
import re
import subprocess
import sys

from tools import dev
from tools.build import build as builds
from tools.build import android, commands, emsdk, simulator

USAGE = {
    "embed": """\
./dev.sh embed [web|PLATFORM-sim] <host> [--screenshot <png>] [--seconds S]
./dev.sh embed [web|android|PLATFORM-sim] --build [host]...
    an application of another toolkit that embeds Prax (embed/README.md): builds it, checks that it links none of the
    libraries that it does without, and runs it. `web` serves the page of embed_web and opens it in the system's
    browser. PLATFORM-sim is the simulator of ios, tvos or visionos, which the SwiftUI host also runs on. --screenshot
    captures either after S seconds, the page in headless Chrome. --build builds and checks every host that the
    platform has, and runs nothing, which is all that `android` does. A host whose toolkit is not installed is
    left out. Named hosts are built alone, and one that is missing fails, as CI's nightly run needs""",
}

SOURCE = os.path.join(dev.ROOT, "embed")

# The hosts, each by its target, with the libraries that it does without, as the start of their names: the backends of
# lib/app for all, since the host has the window, and what else the host shows that Prax works without.
APP = ("pr_app_", "pr_app_host")
HOSTS = {
    "embed_swiftui": APP,
    "embed_qt": APP,
    "embed_web": APP,
    "embed_android": APP,
    "draw_sdl": (*APP, "pr_ui", "pr_layout", "pr_gpu_"),
}


def configure(platform):
    """Configures the project for `platform`, web, android or a simulator's, or for this machine if it is None, and
    returns its build."""
    directory = os.path.join(dev.ROOT, "build-embed" + ("-" + platform if platform else ""))
    options = ["-DPR_DOWNLOAD_DIR=" + os.path.join(dev.ROOT, "third_party", "downloads"), *builds.strict_warnings(),
               *builds.compiler_launcher()]
    if platform == "web":
        emsdk.fetch()
        emsdk.environment(directory)
        options.append("-DCMAKE_TOOLCHAIN_FILE=" + emsdk.toolchain())
    elif platform == "android":
        android.fetch()
        options += android.toolchain()
    elif platform:
        chosen = builds.UIKIT_PLATFORMS[platform.removesuffix("-sim")]
        options += ["-DCMAKE_SYSTEM_NAME=" + chosen.system, "-DCMAKE_OSX_SYSROOT=" + chosen.simulator_sdk,
                    "-DCMAKE_OSX_ARCHITECTURES=arm64"]
    if dev.WINDOWS:
        builds.msvc_environment(directory)
    dev.run(["cmake", "-S", SOURCE, "-B", directory, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", *options],
            stdout=subprocess.DEVNULL)
    return directory


def linked(directory, host):
    """Returns the names of Prax's libraries on the link line of `host`."""
    # A bundle's target is an alias of the program inside it, which is what has the link line.
    query = dev.output(["ninja", "-C", directory, "-t", "query", host]).splitlines()
    linked_file = query[2].strip() if query[1].strip() == "input: phony" else host
    commands = dev.output(["ninja", "-C", directory, "-t", "commands", "-s", linked_file])
    return set(re.findall(r"\b(?:lib)?(pr_[a-z0-9_]+)\.(?:a|lib)\b", commands))


def build(directory, hosts):
    """Builds `hosts` and fails if one links a library that it does without."""
    for host in hosts:
        dev.run(["cmake", "--build", directory, "--target", host])
        found = linked(directory, host)
        if not found:
            dev.fail("%s links none of Prax's libraries, so its link was not read" % host)
        extra = sorted(name for name in found if name.startswith(HOSTS[host]))
        if extra:
            dev.fail("%s does without %s, and links %s" % (host, ", ".join(HOSTS[host]), ", ".join(extra)))


def embed(argv):
    dev.usage(argv, USAGE["embed"], None if argv else 1)
    platform = argv.pop(0) if argv[0] in ("web", "android", *builds.SIMULATOR_PLATFORMS) else None
    dev.usage(argv, USAGE["embed"], None if argv else 1)
    directory = configure(platform)
    present = builds.build_targets(directory)
    hosts = [host for host in HOSTS if host in present]
    named = argv[1:] if argv[0] == "--build" else argv[:1]
    for host in named:
        if host not in HOSTS:
            dev.fail("no host named %s; one of: %s" % (host, " ".join(HOSTS)))
        if host not in hosts:
            dev.fail("%s is not in this build: its toolkit is not installed, or not on this platform" % host)
    if argv[0] == "--build":
        for host in HOSTS:
            if not named and host not in hosts:
                print("%s: left out, because this platform or this machine lacks its toolkit" % host)
        build(directory, named or hosts)
        return
    if platform == "android":
        dev.fail("./dev.sh embed android builds and checks its host, with --build, and does not launch it")
    host = argv.pop(0)
    build(directory, [host])
    if platform:
        screenshot, seconds, args = commands.capture_options(argv, USAGE["embed"])
    if platform == "web":
        page = os.path.join(directory, "index.html")
        if screenshot:
            commands.capture_page(page, args, screenshot, seconds)
        else:
            commands.serve_page(page, args)
        return
    if platform:
        bundle = os.path.join(directory, host + ".app")
        sys.exit(simulator.launch(platform.removesuffix("-sim"), bundle, args, screenshot, seconds))
    program = os.path.join(directory, host + ".app", "Contents", "MacOS", host)
    if not os.path.exists(program):
        program = dev.executable(directory, host)
    sys.exit(subprocess.call([program, *argv]))

"""Android: what the Android build compiles and packages with, each at a pinned release under third_party, and running
the build's programs on a device. The NDK compiles its native code. A JDK, the SDK's platform and its build tools
compile lib/app's activity and package an application (cmake/android_package.cmake).

As the Android build's CMAKE_CROSSCOMPILING_EMULATOR, it runs a program: the build's tests run each test binary through
it (pr_write_tests). It copies the program to a device, and the directories that the program's test reads, which the
build's tests.json lists with the paths that the program knows them by (pr_test_directories). It then runs the program
there with the arguments, passes its output through, and exits with its status. A test of what calls Java is a package,
which it installs and launches as it does an application.

    python3 android.py <program> [args...]
    python3 android.py --remove

The device is one that adb reaches, connected or an emulator: the one that PR_ANDROID_DEVICE names by its serial number,
or else the first. What the tests run is in one directory, DEVICE_ROOT, and what is there already is copied again only
once it changes. `./dev.sh example` and `./dev.sh app` install and launch an application through launch(). --remove
deletes the directory and uninstalls the applications. A variable of the environment that the tests read, such as
PR_BACKEND_GPU, is passed as it is set here.

adb is the one on the path or in ANDROID_HOME, since each version of adb stops the server of another, or else a pinned
release under third_party."""

import contextlib
import hashlib
import json
import os
import platform
import random
import shlex
import shutil
import signal
import socket
import subprocess
import sys
import tarfile
import threading
import time
import zlib

if __name__ == "__main__":
    # The tests run it from any directory.
    sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))

from tools import dev  # noqa: E402
from tools.fetch import checkouts  # noqa: E402

REPOSITORY = "https://dl.google.com/android/repository/"

# The NDK's release, and its archives by sys.platform, with the SHA-1 that Google's index of the repository gives
# (repository2-3.xml).
NDK_VERSION = "r30"
NDK_ARCHIVES = {
    "darwin": ("android-ndk-r30-darwin.zip", "c060be96767eefbb8e0a27796d6f43115fc1a0c4"),
    "linux": ("android-ndk-r30-linux.zip", "5107f898313790e449e87eee2183d9a20602dee9"),
    "win32": ("android-ndk-r30-windows.zip", "9bf167a1985fa7d4a036186b78f702eab9179408"),
}
PLATFORM_TOOLS_ARCHIVES = {
    "darwin": ("platform-tools_r37.0.4-darwin.zip", "d3a7b6bec229a1f6d4a820ca5b22eefbafdeb08f"),
    "linux": ("platform-tools_r37.0.4-linux.zip", "ea47cb02c83c6194957d618fe62c3d68bccd7f38"),
    "win32": ("platform-tools_r37.0.4-win.zip", "1f41bf0a29e264e62226a9800c7e5b7c0f2b39e8"),
}
BUILD_TOOLS_VERSION = "37.0"
BUILD_TOOLS_ARCHIVES = {
    "darwin": ("build-tools_r37_macosx.zip", "eb080751b2b2028eb3604f571027d6f7b3c46321"),
    "linux": ("build-tools_r37_linux.zip", "70954e99f4c3d9d46ee70fa32624672fe7cd6ebe"),
    "win32": ("build-tools_r37_windows.zip", "e9c97e26b5b5678002e9d3fed632c841ae62d99f"),
}
# The platform whose Java classes the activity compiles against, by its API level, which is also the Android that the
# applications are written for (targetSdkVersion).
PLATFORM_LEVEL = 36
PLATFORM_ARCHIVE = ("platform-36_r02.zip", "2c1a80dd4d9f7d0e6dd336ec603d9b5c55a6f576")

# The JDK's release, Eclipse Temurin's, and its archives by sys.platform and platform.machine(), with the SHA-256 that
# its publisher gives.
JDK_VERSION = "21.0.13.1+2"
JDK_REPOSITORY = "https://github.com/adoptium/temurin21-binaries/releases/download/jdk-21.0.13.1%2B2/"
JDK_ARCHIVES = {
    ("darwin", "arm64"): ("OpenJDK21U-jdk_aarch64_mac_hotspot_21.0.13.1_2.tar.gz",
                          "48067f2b7c958ed104a9d8a5749be7d25220b0a356b4d2d1bcfaab3e16ad0b14"),
    ("darwin", "x86_64"): ("OpenJDK21U-jdk_x64_mac_hotspot_21.0.13.1_2.tar.gz",
                           "1b5eff1741bb83d32e2e19aade71452bb42e40f047c01d3e178d438304c9a26d"),
    ("linux", "x86_64"): ("OpenJDK21U-jdk_x64_linux_hotspot_21.0.13.1_2.tar.gz",
                          "bb8a93f9ae6e7a693b2b721e85dbeff26ae1a77447985a8d7afcdd9c7cf6222e"),
    ("win32", "AMD64"): ("OpenJDK21U-jdk_x64_windows_hotspot_21.0.13.1_2.zip",
                         "bbebea1469996b276683c9299c227b294f85c847039c82633218186a4ad4fbf2"),
}

DIRECTORY = "android"
NDK = os.path.join(checkouts.THIRD_PARTY, DIRECTORY, "ndk")

# The oldest Android that the build runs on, by its API level: Android 10, whose 64-bit devices all have Vulkan 1.1.
API_LEVEL = 29
ABI = "arm64-v8a"

# The directory of everything that the runner puts on a device. The shell's user, which runs the programs, may write and
# execute there. The build knows the paths under it (cmake/build.cmake).
DEVICE_ROOT = "/data/local/tmp/prax"

# The seconds that a command of adb's may take, which copies the build's largest directory many times over. A copy that
# stalls would otherwise hold the connection from every other command.
ADB_TIMEOUT = 120

# The seconds that an application may take to start.
START_TIMEOUT = 15

# The variables of the host's environment that a program reads, by the start of their names: the engine's, and the time
# zone's, TZ and TZDIR.
PASSED = ("PR_", "TZ")
# The directory of the network tests' peer on the host (tools/harness/net_peer.py), which a program reads on the device.
NET_PEER = "PR_NET_PEER"


def archive(name, archives):
    """Returns the pinned archive of `archives` for the host, extracted into the directory `name` of Android's."""
    file, digest = archives[sys.platform]
    return checkouts.Archive(os.path.join(DIRECTORY, name), REPOSITORY + file, digest)


def fetch():
    """Fetches what the build compiles and packages with, and makes the key that signs its packages, unless they are
    there."""
    archive("ndk", NDK_ARCHIVES).fetch()
    archive("build-tools", BUILD_TOOLS_ARCHIVES).fetch()
    file, digest = PLATFORM_ARCHIVE
    checkouts.Archive(os.path.join(DIRECTORY, "platform"), REPOSITORY + file, digest).fetch()
    host = (sys.platform, platform.machine())
    if host not in JDK_ARCHIVES:
        dev.fail("there is no pinned JDK for %s on %s" % host)
    file, digest = JDK_ARCHIVES[host]
    checkouts.Archive(os.path.join(DIRECTORY, "jdk"), JDK_REPOSITORY + file, digest).fetch()
    make_keystore()


def java_home():
    """The JDK's directory."""
    home = os.path.join(checkouts.THIRD_PARTY, DIRECTORY, "jdk", "jdk-" + JDK_VERSION)
    return os.path.join(home, "Contents", "Home") if sys.platform == "darwin" else home


def keystore():
    """The path of the key that signs the packages, which every build of this machine shares: a device replaces an
    installed application only by one of the same key."""
    return os.path.join(checkouts.THIRD_PARTY, DIRECTORY, "debug.keystore")


def make_keystore():
    """Makes the key that signs the packages, unless it is there: a debug key, whose password is not a secret."""
    with lock("keystore"):
        if os.path.exists(keystore()):
            return
        temporary = "%s.%d" % (keystore(), os.getpid())
        keytool = os.path.join(java_home(), "bin", dev.executable("", "keytool"))
        subprocess.run([keytool, "-genkeypair", "-keystore", temporary, "-storepass", "android", "-keypass", "android",
                        "-alias", "debug", "-dname", "CN=Android Debug", "-keyalg", "RSA", "-keysize", "2048",
                        "-validity", "10000"], check=True, capture_output=True)
        os.replace(temporary, keystore())


def ndk():
    """The NDK's directory."""
    return os.path.join(NDK, "android-ndk-" + NDK_VERSION)


def toolchain():
    """The CMake options that compile with the NDK, and package with the rest. A program holds the C++ library that it
    uses."""
    fetched = os.path.join(checkouts.THIRD_PARTY, DIRECTORY)
    return ["-DCMAKE_TOOLCHAIN_FILE=" + os.path.join(ndk(), "build", "cmake", "android.toolchain.cmake"),
            "-DANDROID_ABI=" + ABI, "-DANDROID_PLATFORM=android-%d" % API_LEVEL, "-DANDROID_STL=c++_static",
            "-DPR_ANDROID_JAVA_HOME=" + java_home(),
            "-DPR_ANDROID_BUILD_TOOLS=" + os.path.join(fetched, "build-tools", "android-" + BUILD_TOOLS_VERSION),
            "-DPR_ANDROID_PLATFORM_JAR=" + os.path.join(fetched, "platform", "android-%d" % PLATFORM_LEVEL,
                                                        "android.jar"),
            "-DPR_ANDROID_TARGET_SDK=%d" % PLATFORM_LEVEL,
            "-DPR_ANDROID_KEYSTORE=" + keystore()]


def adb():
    """Returns the path of adb."""
    home = os.environ.get("ANDROID_HOME")
    found = shutil.which("adb") or (home and shutil.which("adb", path=os.path.join(home, "platform-tools")))
    if found:
        return found
    tools = archive("platform-tools", PLATFORM_TOOLS_ARCHIVES)
    with lock("adb"):
        tools.fetch()
    return shutil.which("adb", path=os.path.join(checkouts.THIRD_PARTY, tools.directory, "platform-tools"))


@contextlib.contextmanager
def lock(name):
    """Holds the lock `name` against the other runs on this machine, since the tests run many programs at once."""
    os.makedirs(checkouts.LOCKS, exist_ok=True)
    with open(os.path.join(checkouts.LOCKS, "android-" + name), "w") as f:
        if dev.WINDOWS:
            import msvcrt
            msvcrt.locking(f.fileno(), msvcrt.LK_LOCK, 1)
        else:
            import fcntl
            fcntl.flock(f, fcntl.LOCK_EX)
        yield


class Device:
    """The device that programs run on."""

    def __init__(self):
        self.adb = adb()
        listed = subprocess.run([self.adb, "devices"], check=True, capture_output=True, text=True).stdout
        found = dict(line.split("\t") for line in listed.splitlines() if "\t" in line)
        wanted = os.environ.get("PR_ANDROID_DEVICE")
        ready = [serial for serial, state in found.items() if state == "device" and wanted in (None, serial)]
        if not ready:
            states = ", ".join("%s is %s" % entry for entry in found.items()) or "adb finds none"
            sys.exit("android: no device to run on: " + states)
        self.serial = ready[0]

    def command(self, *arguments):
        """Returns adb's command on the device."""
        return [self.adb, "-s", self.serial, *arguments]

    def run(self, *arguments):
        """Runs adb's command on the device and returns what it prints, or fails with it."""
        try:
            done = subprocess.run(self.command(*arguments), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                  timeout=ADB_TIMEOUT)
        except subprocess.TimeoutExpired:
            sys.exit("android: adb %s took longer than %d seconds" % (" ".join(arguments[:2]), ADB_TIMEOUT))
        if done.returncode != 0:
            sys.exit("android: adb %s failed: %s" % (" ".join(arguments[:2]), done.stdout.strip()))
        return done.stdout

    def shell(self, command):
        """Runs the shell's `command` on the device and returns what it prints, or fails with it."""
        return self.run("shell", command)

    def forward(self, port):
        """Forwards a free port of the device's to `port` of this host's, and returns it. The port is one that the
        device gives no connection by itself. Of the forwards whose port the device picks, tcp:0, adb's server knows
        one alone, and aborts at a connection through another."""
        for _ in range(100):
            chosen = random.randrange(20000, 32768)
            asked = subprocess.run(self.command("reverse", "--no-rebind", "tcp:%d" % chosen, "tcp:%d" % port),
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=ADB_TIMEOUT)
            if asked.returncode == 0:
                return chosen
        sys.exit("android: adb forwards no port of the device: " + asked.stdout.strip())

    def unpack(self, source, path):
        """Copies what the directory `source` holds into the device's directory `path`, the files that its links name
        in place of the links, in one stream, which is faster than adb's push of many small files. Every user of the
        device may read the copy, since an application is a user of its own."""
        def readable(entry):
            entry.mode |= 0o555 if entry.isdir() else 0o444
            return entry

        unpacking = subprocess.Popen(self.command("shell", "tar -xf - -C " + shlex.quote(path)),
                                     stdin=subprocess.PIPE)
        # The copy that takes too long ends adb, which ends the writes to it.
        limit = threading.Timer(ADB_TIMEOUT, unpacking.kill)
        limit.start()
        try:
            with tarfile.open(fileobj=unpacking.stdin, mode="w|", dereference=True) as archive:
                archive.add(source, ".", filter=readable)
            unpacking.stdin.close()
            copied = unpacking.wait() == 0
        except BrokenPipeError:
            copied = False
        finally:
            limit.cancel()
            unpacking.kill()
        if not copied:
            sys.exit("android: %s was not copied to the device" % source)

    def push(self, source, path):
        """Makes the device's `path` a copy of the file or directory `source`, unless it is one already: the device
        keeps a digest beside the copy of what was copied."""
        digest = digest_of(source)
        name = hashlib.sha256(path.encode()).hexdigest()[:24]
        stamp = "%s/stamps/%s" % (DEVICE_ROOT, name)
        with lock("%s-%s" % (self.serial.replace(":", "_"), name)):
            if self.shell("cat %s 2>/dev/null || true" % stamp).strip() == digest:
                return
            quoted = shlex.quote(path)
            parent = path if os.path.isdir(source) else os.path.dirname(path)
            self.shell("rm -rf %s %s && mkdir -p %s %s/stamps" % (quoted, stamp, shlex.quote(parent), DEVICE_ROOT))
            if os.path.isdir(source):
                self.unpack(source, path)
            else:
                self.run("push", source, path)
            self.shell("echo %s > %s" % (digest, stamp))


def digest_of(source):
    """Returns a digest of a file, or of a directory's files, by their names, sizes and times."""
    source = os.path.realpath(source)
    digest = hashlib.sha256()
    files = [source] if os.path.isfile(source) else sorted(
        os.path.join(directory, name) for directory, _, names in os.walk(source, followlinks=True) for name in names)
    for path in files:
        found = os.stat(path)
        digest.update(("%s\0%d\0%d\0" % (os.path.relpath(path, source), found.st_size, found.st_mtime_ns)).encode())
    return digest.hexdigest()


def stripped(program):
    """Returns the path of a copy of `program` without its debug information, which is most of it and stays here."""
    directory = os.path.join(os.path.dirname(program), "stripped")
    path = os.path.join(directory, os.path.basename(program))
    # Tests that share a program start at once, and a second copy would replace the first on the device as it runs.
    with lock("strip-" + hashlib.sha256(path.encode()).hexdigest()[:24]):
        if os.path.exists(path) and os.stat(path).st_mtime_ns >= os.stat(program).st_mtime_ns:
            return path
        os.makedirs(directory, exist_ok=True)
        prebuilt = os.path.join(ndk(), "toolchains", "llvm", "prebuilt")
        strip = os.path.join(prebuilt, os.listdir(prebuilt)[0], "bin", dev.executable("", "llvm-strip"))
        temporary = "%s.%d" % (path, os.getpid())
        subprocess.run([strip, "-o", temporary, program], check=True)
        os.replace(temporary, path)
        return path


def peer(device, directory):
    """Copies the directory of the network tests' peer to the device and returns its path there. The peer's servers
    listen on the host's own addresses, so the device forwards a port of its own to each, which the copy names. The
    forwards last until the device disconnects."""
    path = "%s/peer/%08x" % (DEVICE_ROOT, zlib.crc32(directory.encode()))
    lines = []
    with open(os.path.join(directory, "ports")) as f:
        for line in f:
            name, port = line.split()
            # The device refuses the port that no server of the host's listens on by itself.
            if name != "closed":
                port = str(device.forward(int(port)))
            lines.append("%s %s\n" % (name, port))
    device.push(directory, path)
    device.shell("printf %s > %s/ports" % (shlex.quote("".join(lines)), path))
    return path


def test_environment(device):
    """Returns the variables that a test reads on the device, having copied what they name there."""
    environment = {key: value for key, value in os.environ.items() if key.startswith(PASSED)}
    if NET_PEER in environment:
        environment[NET_PEER] = peer(device, environment[NET_PEER])
        environment[NET_PEER + "_TUNNELED"] = "1"
    return environment


def run(program, args):
    """Runs `program`, a binary or a package, on a device with `args` and returns its exit status."""
    program = os.path.realpath(program)
    if program.endswith(".apk"):
        device = Device()
        # An application that another covers stops, and the system then suspends it, so the tests show one at a time.
        with lock("%s-screen" % device.serial.replace(":", "_")):
            return launch(program, args, environment=test_environment(device))
    name = os.path.basename(program)
    device = Device()
    home = "%s/run/%s" % (DEVICE_ROOT, name)
    path = "%s/bin/%s/%s" % (DEVICE_ROOT, os.path.basename(os.path.dirname(program)), name)
    device.push(stripped(program), path)
    # The program's resources, which it reads from <program>.resources beside it (cmake/resources.cmake).
    if os.path.isdir(program + ".resources"):
        device.push(program + ".resources", path + ".resources")
    with open(os.path.join(os.path.dirname(program), "tests.json"), encoding="utf-8") as f:
        directories = next((test["directories"] for test in json.load(f) if test["name"] == name), {})
    temporary = home + "/tmp"
    made = [home, temporary]
    for source, target in directories.items():
        if os.path.exists(source):
            device.push(source, target)
        else:
            # A directory that the program writes.
            made.append(os.path.dirname(target))
    # A file of the host's that an argument names is copied too, and the program is given the copy.
    for i, arg in enumerate(args):
        if os.path.isabs(arg) and os.path.isfile(arg):
            args[i] = "%s/arguments/%08x/%s" % (DEVICE_ROOT, zlib.crc32(arg.encode()), os.path.basename(arg))
            device.push(arg, args[i])
    environment = dict(test_environment(device), HOME=home, TMPDIR=temporary)
    variables = " ".join("%s=%s" % (key, shlex.quote(value)) for key, value in environment.items())
    command = "mkdir -p %s && cd %s && %s exec %s" % (
        " ".join(shlex.quote(directory) for directory in made), shlex.quote(home), variables,
        " ".join(shlex.quote(word) for word in [path, *args]))
    try:
        return subprocess.run(device.command("shell", command), stdin=subprocess.DEVNULL).returncode
    except BaseException:
        # The device's shell may leave the program running once adb is gone.
        subprocess.run(device.command("shell", "pkill -f " + shlex.quote("^" + path)), timeout=ADB_TIMEOUT)
        raise


def crash_of(device, identifier, since):
    """Returns what the device logged of the last crash of the application `identifier`, and of no other's, from `since`
    on, a time of the device's clock."""
    log = "logcat -d -b crash -T %s" % shlex.quote(since)
    named = device.shell("%s | grep -F '%s' || true" % (log, identifier)).splitlines()
    # A line is its date, its time, and the process that logged it: the application's own, or the one that reports it.
    process = named[-1].split()[2] if named else ""
    return device.shell("%s --pid=%s" % (log, process)) if process.isdigit() else ""


def launch(package, args, screenshot=None, seconds=4.0, environment=None):
    """Installs the application of `package`, <name>.apk, on a device and launches it with `args`, and returns its exit
    status. Its output streams here until it exits, or until an interrupt, which stops it. With `screenshot`, the path
    of a PNG, the application runs for `seconds`, the device's screen is captured, and the application is stopped. The
    device must be awake and unlocked for the application to show. The application has the variables `environment`, or
    those of this process that a program reads."""
    name = os.path.splitext(os.path.basename(package))[0]
    identifier = "org.prax." + name
    device = Device()
    device.run("install", "-r", "-t", package)
    device.shell("am force-stop " + identifier)
    # The application connects twice to a port of the device's own, which reaches this one: its output comes over the
    # first connection, and its exit status over the second.
    server = socket.create_server(("127.0.0.1", 0))
    port = device.forward(server.getsockname()[1])
    if environment is None:
        environment = {key: value for key, value in os.environ.items() if key.startswith(PASSED)}
    environment = ["%s=%s" % entry for entry in environment.items()]
    extras = ["--ei", "org.prax.output", str(port)]
    for extra, values in (("arguments", args), ("environment", environment)):
        if values:
            # am splits an array at its commas, but for one that a backslash escapes.
            extras += ["--esa", "org.prax." + extra, ",".join(value.replace(",", "\\,") for value in values)]
    started = " ".join(shlex.quote(word) for word in
                       ["am", "start", "-n", identifier + "/org.prax.app.PraxActivity", *extras])
    status = []
    connected = threading.Event()

    def relay():
        try:
            output, _ = server.accept()
            connected.set()
            output.sendall(b"+")
            result, _ = server.accept()
            result.sendall(b"+")
        except OSError:
            return
        with output, result:
            while data := output.recv(65536):
                sys.stdout.buffer.write(data)
                sys.stdout.buffer.flush()
            status.append(result.recv(16).decode().strip())

    def running():
        """Returns true while the application's process lasts, which a crash ends before it connects or after."""
        return bool(device.shell("pidof %s || true" % identifier).strip())

    relaying = threading.Thread(target=relay, daemon=True)
    relaying.start()
    try:
        since = device.shell("date '+%m-%d %H:%M:%S.000'").strip()
        printed = device.shell(started)
        if "Error" in printed:
            sys.exit("android: %s did not start: %s" % (identifier, printed.strip()))
        # The program connects before its main(), unless a crash comes first.
        connected.wait(START_TIMEOUT)
        deadline = time.monotonic() + seconds
        while relaying.is_alive() and running() and not (screenshot and time.monotonic() > deadline):
            relaying.join(0.5)
        # Without its process, what the application wrote last is still to come, unless it never connected.
        if not running():
            relaying.join(2)
        elif screenshot and relaying.is_alive():
            # The screen may show something else, which is not the capture's to take.
            if identifier not in device.shell("dumpsys activity activities | grep -i topResumedActivity || true"):
                sys.exit("android: %s runs, but the device does not show it: is it locked?" % identifier)
            with open(screenshot, "wb") as f:
                subprocess.run(device.command("exec-out", "screencap", "-p"), stdout=f, check=True, timeout=ADB_TIMEOUT)
            print("wrote %s" % screenshot)
            return 0
        if not status or not status[0]:
            print("android: %s ended without an exit status, as in a crash:" % identifier, file=sys.stderr)
            print(crash_of(device, identifier, since), file=sys.stderr)
            return 1
        return int(status[0])
    except KeyboardInterrupt:
        return 130
    finally:
        device.shell("am force-stop " + identifier)
        device.run("reverse", "--remove", "tcp:%d" % port)
        server.close()


def remove():
    """Deletes everything that the runner put on the device: its directory, and the applications that it installed."""
    device = Device()
    device.shell("rm -rf " + DEVICE_ROOT)
    for line in device.shell("pm list packages org.prax.").splitlines():
        identifier = line.partition(":")[2].strip()
        if identifier.startswith("org.prax."):
            device.run("uninstall", identifier)


def main(argv):
    # A runner that is ended ends the adb that it runs, which would go on holding the connection.
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(1))
    if argv == ["--remove"]:
        remove()
        return 0
    if not argv:
        print(__doc__, file=sys.stderr)
        return 1
    return run(argv[0], argv[1:])


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

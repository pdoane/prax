"""Records a harness under an Instruments template with xctrace, on macOS, for profile.py and gpu_profile.py.

The harness is attached to by its pid. xctrace's --launch runs the application that LaunchServices has registered under
the executable's name in place of the path that it is given, so a harness that shares its name with an application of
another checkout would record that application. The harness starts stopped, before its first instruction, and
continues once the recording has started, so that the recording sees all of it.
"""

import ctypes
import os
import shutil
import signal
import subprocess
import sys
import time

import tools

ROOT = tools.ROOT


class Notification:
    """A Darwin notification that the process registers for before anything posts it (notify.h), so that a post is
    never missed."""

    def __init__(self, name):
        self.lib = ctypes.CDLL("/usr/lib/libSystem.dylib")
        self.name = name
        self.token = ctypes.c_int(0)
        if self.lib.notify_register_check(name.encode(), ctypes.byref(self.token)) != 0:
            sys.exit("profile: cannot register for %s" % name)
        # The first check after the registration always reports a post.
        self.posted()

    def posted(self):
        check = ctypes.c_int(0)
        self.lib.notify_check(self.token, ctypes.byref(check))
        return check.value != 0

    def close(self):
        self.lib.notify_cancel(self.token)


def record(template, binary, args, seconds, trace):
    """Records the harness at `binary`, run with `args`, under `template` for `seconds`, into the recording `trace`,
    which it replaces, and returns the harness's pid. The recording names the process as it was named when xctrace
    attached, before it became the harness, so the pid is what finds it. The harness is ended when the recording is.
    Exits if xctrace recorded nothing."""
    os.makedirs(os.path.dirname(trace), exist_ok=True)
    # xctrace writes a new recording only if none exists.
    shutil.rmtree(trace, ignore_errors=True)
    # The shell stops itself, and once continued, becomes the harness under the same pid.
    harness = subprocess.Popen(["/bin/sh", "-c", 'kill -STOP $$; exec "$0" "$@"', os.path.abspath(binary)] + args,
                               cwd=ROOT, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        _, status = os.waitpid(harness.pid, os.WUNTRACED)
        if not os.WIFSTOPPED(status):
            sys.exit("profile: %s did not start" % binary)
        started = Notification("prax.profile.started.%d" % harness.pid)
        recorder = subprocess.Popen(["xctrace", "record", "--template", template, "--output", trace, "--time-limit",
                                     "%ds" % seconds, "--notify-tracing-started", started.name,
                                     "--attach", str(harness.pid)],
                                    cwd=ROOT, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        while not started.posted() and recorder.poll() is None:
            time.sleep(0.01)
        started.close()
        os.kill(harness.pid, signal.SIGCONT)
        recorder.wait()
    finally:
        if harness.poll() is None:
            harness.kill()
        harness.wait()
    if not os.path.exists(trace):
        sys.exit("profile: xctrace recorded nothing for %s" % binary)
    return harness.pid

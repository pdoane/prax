"""WPT's server (wptserve), run from a checkout for the engine's runs of its tests, as wptrunner runs it for a browser.

The server serves the checkout with its own headers, substitutions and handlers, and with the vendor's files in place
of the checkout's: the reporter and the testdriver vendor file (tools/suite/wpt). Its ports are the ones that the system
gives it, so that runs in several worktrees do not collide, and the run learns them from the server. Its subdomain
check is off: the engine reaches WPT's hosts by its own host rules, which point them at the loopback.

Server(checkout, aliases) starts the server and waits until it answers. `aliases` maps a URL path that ends in '/' to
a directory that the server serves there too, with the checkout's handlers. Its `ports` are wptserve's ports by scheme,
its `lapses` say when it did not take a connection while it ran (Server.watch), and stop() ends it. Run as a script,
`wpt_serve.py <checkout> [<aliases as JSON>]` is the server itself, which prints one line `WPT-SERVE <json>` with its
ports once they are known, and runs until its stdin ends.
`wpt_serve.py --around <checkout> <command>...` starts the server, runs the command with `--wpt-server <http port>
<https port>` added to its arguments, and stops the server once the command ends, with the command's status.

wptserve needs a Python that still has http.server.CGIHTTPRequestHandler, which 3.15 removed, so the server runs in
the newest Python on the path that has it (PYTHONS), or else in the Python that runs this module if it has it, for a
path that names Python without its version. It writes no bytecode, since the checkout is shared.

A server started with `clocked` has a control (Control), in a process of its own, which its server processes tell what
each request does, and whose port is the server's `control`. A request's sleep, as a pipe's or a handler's, then waits
until the client wakes it, and a client on a virtual clock (pr_shell --server-control) moves its clock for the sleep by
as long as the sleep asks, and for nothing else that the server does, so that what a page does depends on what the
server does on purpose and not on how long it takes.
"""

import functools
import http.server
import json
import os
import queue
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

SUPPORT = os.path.dirname(os.path.abspath(__file__))

# The interpreters that can run wptserve, newest first.
PYTHONS = ["python3.14", "python3.13", "python3.12", "python3.11", "python3.10"]

MARKER = "WPT-SERVE "

# How long the server may take to start, in seconds.
START_TIMEOUT = 60
# Seconds between the watch's connections to each of the server's ports (Server.watch).
WATCH_INTERVAL = 0.5


def python():
    """Returns the interpreter that runs the server, or None if neither the path nor this one can."""
    for name in PYTHONS:
        path = shutil.which(name)
        if path is not None:
            return path
    if hasattr(http.server, "CGIHTTPRequestHandler"):
        return sys.executable
    return None


class Server:
    """A running server: its process and its ports by scheme, as wptserve's config gives them."""

    def __init__(self, checkout, aliases=None, log=subprocess.DEVNULL, clocked=False):
        interpreter = python()
        if interpreter is None:
            sys.exit("WPT's server needs one of %s on the path, or a Python before 3.15 to run the tools"
                     % ", ".join(PYTHONS))
        environment = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
        environment.pop(CONTROL_ENVIRONMENT, None)
        if clocked:
            environment[CONTROL_ENVIRONMENT] = ""
        command = [interpreter, os.path.abspath(__file__), checkout, json.dumps(aliases or {})]
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log, text=True,
                                        env=environment)
        self.ports = None
        self.control = None
        self.lapses = []  # (port, error) of each connection of the watch that failed (watch)
        self.stopped = threading.Event()
        for line in self.process.stdout:
            if line.startswith(MARKER):
                found = json.loads(line[len(MARKER):])
                self.ports = found["ports"]
                self.control = found.get("control")
                break
        if self.ports is None:
            self.stop()
            sys.exit("WPT's server did not start")
        # The ports are known before the servers listen on them.
        deadline = time.monotonic() + START_TIMEOUT
        for port in self.ports["http"] + self.ports["https"]:
            while not answers(port):
                if time.monotonic() > deadline or self.process.poll() is not None:
                    self.stop()
                    sys.exit("WPT's server did not start")
                time.sleep(0.05)

    def watch(self):
        """Connects to each of the server's HTTP and HTTPS ports every WATCH_INTERVAL until the server stops, and adds
        each connection that fails to `lapses`, with its error. A client of a server that lapsed met a server that was
        gone, or a machine that had no port left for the connection, and what it ran measures that and not the
        engine. A connection that is slow to be taken is no lapse, since a busy server takes it in time."""
        def look():
            while not self.stopped.wait(WATCH_INTERVAL):
                for port in self.ports["http"] + self.ports["https"]:
                    error = connection_error(port, timeout=5)
                    if error is not None and not isinstance(error, TimeoutError):
                        self.lapses.append((port, error))
        threading.Thread(target=look, daemon=True).start()

    def stop(self):
        self.stopped.set()
        if self.process.poll() is None:
            self.process.stdin.close()
            try:
                self.process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()


def connection_error(port, timeout):
    """Connects to `port` of the loopback, and returns the error if the connection fails or is not taken in `timeout`
    seconds (TimeoutError), or None if it is taken. The connection is reset, which leaves no port of the machine in
    TIME_WAIT."""
    with socket.socket() as connection:
        connection.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        connection.settimeout(timeout)
        try:
            connection.connect(("127.0.0.1", port))
        except OSError as error:
            return error
    return None


def answers(port):
    """Returns true if a server listens on `port` of the loopback."""
    return connection_error(port, timeout=1) is None


def vendor_routes(logger, aliases, config):
    """Returns the checkout's routes, with the vendor's files in place of the checkout's, as wptrunner adds its own
    (wptrunner/environment.py)."""
    from tools.serve import serve
    builder = serve.get_route_builder(logger, aliases, config)
    for name, route in (("report.js", "/resources/testharnessreport.js"),
                        ("testdriver-vendor.js", "/resources/testdriver-vendor.js")):
        builder.add_static(os.path.join(SUPPORT, name), None, "text/javascript;charset=utf8", route,
                           headers={"Cache-Control": "max-age=3600"})
    return builder


def serve_connections_on_kept_threads():
    """Makes wptserve's servers handle each connection on a thread that the process keeps for the next connection once
    the connection ends, where wptserve would start a thread for each. A handler reaches the stash through a
    multiprocessing proxy, which holds a connection to the stash's manager for each thread that uses it, so a thread for
    each connection opens a connection to the manager for each connection that touches the stash, and closes it when the
    thread ends. A handler that writes its own response, as WPT's security-features handlers do, closes its connection
    after each request, and each closed connection to the manager then holds a port of the machine in TIME_WAIT. A run
    makes enough of them to exhaust the machine's ports, which fails the connections of every run on the machine. Each
    of the server's processes calls it, since each imports wptserve for itself."""
    from wptserve import server
    jobs = queue.SimpleQueue()
    lock = threading.Lock()
    waiting = 0  # the kept threads that wait for a connection

    def keep(job):
        nonlocal waiting
        while True:
            job()
            with lock:
                waiting += 1
            job = jobs.get()

    def process_request(self, request, client_address):
        nonlocal waiting
        job = functools.partial(self.process_request_thread, request, client_address)
        with lock:
            if waiting:
                waiting -= 1
                jobs.put(job)
                return
        threading.Thread(target=keep, args=(job,), daemon=True).start()

    server.WebTestServer.process_request = process_request


def serve_responses_whole():
    """Makes wptserve give each response whose content it knows a Content-Length. wptserve streams a static file, and a
    Python handler's content is a list, so either response goes without a Content-Length, and the server closes the
    connection after it. With the content whole, the response has its length and the connection carries the next
    request, as a browser's does. A run makes tens of thousands of requests, a page that polls a handler makes thousands
    on its own, and a connection for each exhausts the machine's ports while the closed connections wait out TIME_WAIT,
    which fails the connections of every run on the machine. Each of the server's processes calls it, since each imports
    wptserve for itself."""
    from wptserve import handlers, response
    read = handlers.FileHandler.get_data

    def get_data(self, response, path, byte_ranges):
        data = read(self, response, path, byte_ranges)
        if hasattr(data, "read"):
            with data:
                return data.read()
        return data

    handlers.FileHandler.get_data = get_data
    write = response.Response.write
    from wptserve import server
    send_response = server.BaseWebTestRequestHandler.send_response

    def send_own_response(self, *args, **kwargs):
        # wptserve writes its own status lines through its response's writer, so a status line sent here is one that
        # a handler wrote itself, with its head and body.
        self.prax_own_head = True
        return send_response(self, *args, **kwargs)

    def write_whole(self):
        # A handler that wrote its own head wrote its whole response, whose body has no length and ends when the
        # connection closes, which wptserve's response after it would otherwise hold open.
        handler = self.writer._handler
        if getattr(handler, "prax_own_head", False):
            handler.prax_own_head = False
            handler.close_connection = True
            return
        # Content of strings alone is known before it is written. Content with a function or a file streams, as the
        # handler asks.
        content = self.content
        if isinstance(content, (list, tuple)) and all(isinstance(item, (bytes, str)) for item in content):
            self.content = b"".join(item.encode(self.encoding) if isinstance(item, str) else item for item in content)
        write(self)

    server.BaseWebTestRequestHandler.send_response = send_own_response
    response.Response.write = write_whole


# The environment variable that gives each of the server's processes the port of the control (Control), when the
# server's sleeps wait for the clocks of its clients.
CONTROL_ENVIRONMENT = "PRAX_WPT_CONTROL"

# How long a sleep waits, in seconds, for a client to wake it, past any page's deadline, so that a sleep of a request
# whose client has gone ends.
UNWOKEN = 120


class Control:
    """Where the server's requests say what they do, and where a client asks, so that the client's clock moves for a
    request only while the request waits on purpose, as a handler or a pipe sleeps, and by as long as the sleep asks.

    A request begins and ends (`begin <port> <target>`, `end <port>`, by its client's port), and a sleep of the request
    (`sleep <port> <seconds>`) waits until a client wakes it (`wake <id>`) or UNWOKEN passes. A client asks after its
    connections (`ask <port>...`), and the answer is a line for each request of them that the server handles:
    `<port> busy <target>`, or `<port> sleep <id> <seconds> <target>`, after a line with their number. A request
    reports over a connection that it holds from its beginning to its end, without answers, apart from a sleep's
    wake."""

    def __init__(self):
        import socketserver
        self.lock = threading.Lock()
        self.requests = {}     # by client port: None while busy, or the sleep (id, seconds, event)
        self.paths = {}        # by client port: the request's target, which the answers to asks name
        self.ids = 0
        control = self

        class Handler(socketserver.StreamRequestHandler):
            def handle(self):
                for line in self.rfile:
                    reply = control.command(line.decode().split())
                    if reply is not None:
                        self.wfile.write(reply.encode())
                        self.wfile.flush()

        socketserver.ThreadingTCPServer.daemon_threads = True
        self.server = socketserver.ThreadingTCPServer(("127.0.0.1", 0), Handler)
        self.port = self.server.server_address[1]
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def command(self, words):
        kind, arguments = words[0], words[1:]
        if kind == "begin":
            with self.lock:
                self.requests[int(arguments[0])] = None
                self.paths[int(arguments[0])] = arguments[1] if len(arguments) > 1 else "?"
        elif kind == "end":
            with self.lock:
                self.requests.pop(int(arguments[0]), None)
                self.paths.pop(int(arguments[0]), None)
        elif kind == "sleep":
            port, seconds = int(arguments[0]), float(arguments[1])
            woken = threading.Event()
            with self.lock:
                self.ids += 1
                self.requests[port] = (self.ids, seconds, woken)
            woken.wait(UNWOKEN)
            with self.lock:
                if port in self.requests:
                    self.requests[port] = None
            return "woken\n"
        elif kind == "wake":
            wanted = int(arguments[0])
            with self.lock:
                for state in self.requests.values():
                    if state is not None and state[0] == wanted:
                        state[2].set()
        elif kind == "ask":
            with self.lock:
                found = [(port, self.requests[port], self.paths.get(port, "?")) for port in map(int, arguments)
                         if port in self.requests]
            lines = ["%d busy %s" % (port, path) if state is None else
                     "%d sleep %d %r %s" % (port, state[0], state[1], path) for port, state, path in found]
            return "".join(line + "\n" for line in [str(len(lines))] + lines)
        return None


def report_requests():
    """Makes a server's process tell the control (Control) when each request begins, ends and sleeps, if the server
    has one. A sleep of a request then waits for its client to wake it, which can take less of the system's time than
    the sleep asks, so the request's clocks move ahead by what the sleep asked and the system's time did not pass:
    what a request reads of the time agrees with its sleeps, as a handler that sleeps until a clock reaches a time
    expects."""
    port = os.environ.get(CONTROL_ENVIRONMENT)
    if not port:
        return
    import time as clock
    import timeit
    from wptserve import server
    local = threading.local()
    sleep = clock.sleep
    system = {name: getattr(clock, name) for name in ("time", "monotonic", "perf_counter")}
    system_ns = {name: getattr(clock, name + "_ns") for name in system}

    def ahead():
        """Returns how far the request's clocks are ahead of the system's, in seconds."""
        return getattr(local, "ahead", 0.0)

    for name in system:
        setattr(clock, name, lambda read=system[name]: read() + ahead())
        setattr(clock, name + "_ns", lambda read=system_ns[name]: read() + round(ahead() * 1e9))
    timeit.default_timer = clock.perf_counter
    # The connections to the control that no request holds. A request holds one from its beginning to its end, so that
    # the control reads what it says in order, and the connections outlive the threads that the server starts for its
    # clients' connections, which would otherwise each make one.
    idle = []
    lock = threading.Lock()

    def say(line):
        local.control.sendall(line.encode())

    def handle(self, request_line_is_valid):
        with lock:
            held = idle.pop() if idle else None
        if held is None:
            control = socket.create_connection(("127.0.0.1", int(port)))
            held = (control, control.makefile("rb"))
        local.control, local.replies = held
        local.port = self.client_address[1]
        local.ahead = 0.0
        say("begin %d %s\n" % (local.port, self.path.split()[0] if self.path.split() else "?"))
        try:
            handled(self, request_line_is_valid)
        finally:
            say("end %d\n" % local.port)
            local.port = None
            local.ahead = 0.0
            with lock:
                idle.append(held)

    def sleep_for(seconds):
        if getattr(local, "port", None) is None or seconds <= 0:
            return sleep(seconds)
        started = system["perf_counter"]()
        say("sleep %d %r\n" % (local.port, float(seconds)))
        local.replies.readline()
        local.ahead += max(0.0, seconds - (system["perf_counter"]() - started))

    handled = server.BaseWebTestRequestHandler.finish_handling_h1
    server.BaseWebTestRequestHandler.finish_handling_h1 = handle
    clock.sleep = sleep_for


def main():
    checkout = os.path.abspath(sys.argv[1])
    aliases = json.loads(sys.argv[2]) if len(sys.argv) > 2 else {}
    # The client reads the server's stdout only for its ports. wptserve logs to stdout, in this process and in each that
    # it starts, which inherit it, and a full pipe would stop each writer at its next line, so stdout goes where stderr
    # goes, and the ports are announced on the pipe alone.
    announce = os.fdopen(os.dup(sys.stdout.fileno()), "w")
    os.dup2(sys.stderr.fileno(), sys.stdout.fileno())
    sys.path.insert(0, checkout)
    from tools import localpaths  # noqa: F401
    from tools.serve import serve
    serve_responses_whole()
    serve_connections_on_kept_threads()
    # The control runs in a process of its own, apart from the stash's and the servers' work, which its clients' asks
    # would otherwise slow.
    control = None
    if os.environ.get(CONTROL_ENVIRONMENT) == "":
        control = subprocess.Popen([sys.executable, os.path.abspath(__file__), "--control"], stdin=subprocess.PIPE,
                                   stdout=subprocess.PIPE, text=True)
        control.port = int(control.stdout.readline())
        os.environ[CONTROL_ENVIRONMENT] = str(control.port)
    report_requests()
    from wptserve import stash
    import multiprocessing
    import uuid

    logger = serve.get_logger("warning", None)
    ports = {scheme: ["auto"] * (2 if scheme in ("http", "https") else 1)
             for scheme in ("http", "https", "http-local", "https-local", "http-public", "https-public", "ws", "wss")}
    with tempfile.NamedTemporaryFile("w", suffix=".json", delete=False) as f:
        json.dump({"server_host": "127.0.0.1", "check_subdomains": False, "ports": ports,
                   "aliases": [{"url-path": path, "local-dir": os.path.abspath(directory)}
                               for path, directory in aliases.items()]}, f)
        overrides = f.name
    try:
        with serve.build_config(logger, os.path.join(checkout, "config.json"), config_path=overrides) as config:
            routes = vendor_routes(logger, config.aliases, config).get_routes()
            mp_context = multiprocessing.get_context("spawn")
            with stash.StashServer((config.server_host, serve.get_port("")), authkey=str(uuid.uuid4())):
                servers = serve.start(logger, config, routes, mp_context, None, h2=False)
                print(MARKER + json.dumps({"ports": dict(config.ports), "control": control and control.port}),
                      file=announce, flush=True)
                announce.close()
                wait_for_stdin_end()
                for server in serve.iter_servers(servers):
                    server.request_shutdown()
                for server in serve.iter_servers(servers):
                    server.wait(timeout=1)
    finally:
        os.unlink(overrides)
        if control is not None:
            control.stdin.close()
            control.wait()


def wait_for_stdin_end():
    """Returns when stdin reaches end of file, which is how a client stops the server. Reads and discards the input in
    chunks, so that the process's memory does not grow with the input."""
    while sys.stdin.buffer.read1(65536):
        pass


def around():
    """Runs the command that follows the checkout with the server's ports, and returns its status."""
    server = Server(sys.argv[2])
    try:
        command = sys.argv[3:] + ["--wpt-server", str(server.ports["http"][0]), str(server.ports["https"][0])]
        return subprocess.call(command)
    finally:
        server.stop()


def run_control():
    """Runs the control (Control), which prints its port, until its stdin ends."""
    control = Control()
    print(control.port, flush=True)
    wait_for_stdin_end()


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--around":
        sys.exit(around())
    if len(sys.argv) > 1 and sys.argv[1] == "--control":
        sys.exit(run_control())
    main()
elif __name__ == "__mp_main__":
    # A server process that multiprocessing spawned, with the path of the process that spawned it.
    serve_responses_whole()
    serve_connections_on_kept_threads()
    report_requests()

"""WPT's server (wptserve), run from a checkout for the engine's runs of its tests, as wptrunner runs it for a browser.

The server serves the checkout with its own headers, substitutions and handlers, and with the vendor's files in place
of the checkout's: the reporter and the testdriver vendor file (tools/suite/wpt). Its ports are the ones that the system
gives it, so that servers of several runs, or of one run's lanes, do not collide, and its client learns them from the
server. Its subdomain check is off: the engine reaches WPT's hosts by its own host rules, which point them at the
loopback.

A server is one process, which serves each of wptserve's schemes on a thread of its own and keeps the stash, which its
requests share across its ports, in its own memory. A server serves one client at a time, as a lane of a run does
(tools/suite/wpt/wpt.py), so what it holds and how long it takes do not depend on how many servers a run starts.

Server(checkout, aliases) starts the server and waits until it answers. `aliases` maps a URL path that ends in '/' to
a directory that the server serves there too, with the checkout's handlers. Its `ports` are wptserve's ports by scheme,
alive() says whether its process still runs, and stop() ends it. Run as a script,
`wpt_serve.py <checkout> [<aliases as JSON> [clocked]]` is the server itself, which prints one line `WPT-SERVE <json>`
with its ports once it listens on them, and runs until its stdin ends.
`wpt_serve.py --around <checkout> <command>...` starts the server, runs the command with `--wpt-server <http port>
<https port>` added to its arguments, and stops the server once the command ends, with the command's status.

wptserve needs a Python that still has http.server.CGIHTTPRequestHandler, which 3.15 removed, so the server runs in
the newest Python on the path that has it (PYTHONS), or else in the Python that runs this module if it has it, for a
path that names Python without its version. It writes no bytecode, since the checkout is shared.

A server started with `clocked` has a control (Control), whose port is the server's `control`, which its requests tell
what they do. A request's sleep, as a pipe's or a handler's, then waits until the client wakes it, and a client on a
virtual clock (pr_shell --server-control) moves its clock for the sleep by as long as the sleep asks, and for nothing
else that the server does, so that what a page does depends on what the server does on purpose and not on how long it
takes.
"""

import http.server
import json
import os
import queue
import shutil
import socket
import socketserver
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
# How many times a server is started before its client gives up. A port that the system gave the server can be taken
# by another process before the server listens on it, which ends that start.
STARTS = 3

# The schemes that the server serves, with how many ports each has. Its HTTP/2, WebTransport and DNS servers are off.
SCHEMES = {"http": 2, "https": 2, "http-local": 1, "https-local": 1, "http-public": 1, "https-public": 1, "ws": 1,
           "wss": 1}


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
    """A running server: its process and its ports by scheme, as wptserve's config gives them, and its control's port,
    or None if it is not clocked."""

    def __init__(self, checkout, aliases=None, log=subprocess.DEVNULL, clocked=False):
        interpreter = python()
        if interpreter is None:
            sys.exit("WPT's server needs one of %s on the path, or a Python before 3.15 to run the tools"
                     % ", ".join(PYTHONS))
        environment = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
        command = [interpreter, os.path.abspath(__file__), checkout, json.dumps(aliases or {})]
        if clocked:
            command.append("clocked")
        for _ in range(STARTS):
            self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log,
                                            text=True, env=environment)
            if self.started():
                return
            self.stop()
        sys.exit("WPT's server did not start")

    def started(self):
        """Reads the ports that the server announces, and returns true once it answers on them, or false if it ends or
        does not answer in START_TIMEOUT."""
        self.ports = None
        self.control = None
        for line in self.process.stdout:
            if line.startswith(MARKER):
                found = json.loads(line[len(MARKER):])
                self.ports = found["ports"]
                self.control = found["control"]
                break
        # The announcement is all that the server writes to the pipe.
        self.process.stdout.close()
        if self.ports is None:
            return False
        deadline = time.monotonic() + START_TIMEOUT
        for port in self.ports["http"] + self.ports["https"]:
            while not answers(port):
                if time.monotonic() > deadline or not self.alive():
                    return False
                time.sleep(0.05)
        return True

    def alive(self):
        return self.process.poll() is None

    def stop(self):
        self.process.stdin.close()
        try:
            self.process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()


def answers(port):
    """Returns true if a server takes a connection on `port` of the loopback. The connection is reset, which leaves no
    port of the machine in TIME_WAIT."""
    with socket.socket() as connection:
        connection.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        connection.settimeout(1)
        try:
            connection.connect(("127.0.0.1", port))
        except OSError:
            return False
    return True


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


def keep_the_stash_in_memory():
    """Makes wptserve's stash a dictionary and a lock of the process, which every request of the server's ports shares,
    where wptserve keeps it in a process of its own and reaches it over a connection for each thread that touches it.
    wptserve's stash of a process, without an address, starts empty again for each request that makes one. A handler
    that makes its own stash reads the stash's address from the environment (stash.load_env_config), which says that
    there is none."""
    from wptserve import stash
    data = {}
    lock = threading.Lock()

    def get_proxy(self, address=None, authkey=None):
        stash.Stash._proxy = data
        stash.Stash.lock = lock

    stash.Stash._get_proxy = get_proxy
    stash.Stash.get_queue = lambda self: queue.Queue()
    stash.store_env_config(None, b"")


def serve_responses_whole():
    """Makes wptserve give each response whose content it knows a Content-Length. wptserve streams a static file, and a
    Python handler's content is a list, so either response goes without a Content-Length, and the server closes the
    connection after it. With the content whole, the response has its length and the connection carries the next
    request, as a browser's does. A run makes tens of thousands of requests, a page that polls a handler makes thousands
    on its own, and a connection for each exhausts the machine's ports while the closed connections wait out TIME_WAIT,
    which fails the connections of every run on the machine."""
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


# How long a sleep waits, in seconds, for a client to wake it, past any page's deadline, so that a sleep of a request
# whose client has gone ends.
UNWOKEN = 120


class Control:
    """Where the server's requests say what they do, and where its client asks, so that the client's clock moves for a
    request only while the request waits on purpose, as a handler or a pipe sleeps, and by as long as the sleep asks.

    A request begins and ends (begin, end), by the port of its client's connection, and a sleep of the request (sleep)
    waits until the client wakes it or UNWOKEN passes. The client connects to the control's port, and asks after its
    connections (`ask <port>...`), whose answer is a line for each request of them that the server handles, after a
    line with their number: `<port> busy <target>`, or `<port> sleep <id> <seconds> <target>`. It wakes a sleep with
    `wake <id>`. A client asks after its own connections, so that the requests of a client that came before it, which
    may still run, do not stop its clock."""

    def __init__(self):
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

    def begin(self, port, target):
        with self.lock:
            self.requests[port] = None
            self.paths[port] = target

    def end(self, port):
        with self.lock:
            self.requests.pop(port, None)
            self.paths.pop(port, None)

    def sleep(self, port, seconds):
        """Returns once the client wakes the request's sleep of `seconds`, or UNWOKEN passes."""
        woken = threading.Event()
        with self.lock:
            self.ids += 1
            self.requests[port] = (self.ids, seconds, woken)
        woken.wait(UNWOKEN)
        with self.lock:
            if port in self.requests:
                self.requests[port] = None

    def command(self, words):
        """Does what a client's line says, and returns its answer, or None."""
        kind, arguments = words[0], words[1:]
        if kind == "wake":
            wanted = int(arguments[0])
            with self.lock:
                for state in self.requests.values():
                    if state is not None and state[0] == wanted:
                        state[2].set()
            return None
        if kind == "ask":
            with self.lock:
                found = [(port, self.requests[port], self.paths.get(port, "?")) for port in map(int, arguments)
                         if port in self.requests]
            lines = ["%d busy %s" % (port, path) if state is None else
                     "%d sleep %d %r %s" % (port, state[0], state[1], path) for port, state, path in found]
            return "".join(line + "\n" for line in [str(len(lines))] + lines)
        return None


def report_requests(control):
    """Makes the server's requests tell `control` when each begins, ends and sleeps. A sleep of a request then waits for
    its client to wake it, which can take less of the system's time than the sleep asks, so the request's clocks move
    ahead by what the sleep asked and the system's time did not pass: what a request reads of the time agrees with its
    sleeps, as a handler that sleeps until a clock reaches a time expects."""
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

    def handle(self, request_line_is_valid):
        local.port = self.client_address[1]
        local.ahead = 0.0
        control.begin(local.port, self.path.split()[0] if self.path.split() else "?")
        try:
            handled(self, request_line_is_valid)
        finally:
            control.end(local.port)
            local.port = None
            local.ahead = 0.0

    def sleep_for(seconds):
        if getattr(local, "port", None) is None or seconds <= 0:
            return sleep(seconds)
        started = system["perf_counter"]()
        control.sleep(local.port, float(seconds))
        local.ahead += max(0.0, seconds - (system["perf_counter"]() - started))

    handled = server.BaseWebTestRequestHandler.finish_handling_h1
    server.BaseWebTestRequestHandler.finish_handling_h1 = handle
    clock.sleep = sleep_for


def start_servers(logger, config, routes):
    """Starts a server of each of SCHEMES on each of its ports, each on threads of the process, and returns them."""
    from tools.serve import serve
    starts = {"http": serve.start_http_server, "http-local": serve.start_http_server,
              "http-public": serve.start_http_server, "https": serve.start_https_server,
              "https-local": serve.start_https_server, "https-public": serve.start_https_server,
              "ws": serve.start_ws_server, "wss": serve.start_wss_server}
    servers = []
    for scheme in SCHEMES:
        for port in config.ports[scheme]:
            server = starts[scheme](logger, config.server_host, port, config.paths, routes, config.bind_address,
                                    config)
            server.start()
            servers.append(server)
    return servers


def main():
    checkout = os.path.abspath(sys.argv[1])
    aliases = json.loads(sys.argv[2]) if len(sys.argv) > 2 else {}
    clocked = sys.argv[3:4] == ["clocked"]
    # The client reads the server's stdout only for its ports. wptserve logs to stdout, and a full pipe would stop the
    # server at its next line, so stdout goes where stderr goes, and the ports are announced on the pipe alone.
    announce = os.fdopen(os.dup(sys.stdout.fileno()), "w")
    os.dup2(sys.stderr.fileno(), sys.stdout.fileno())
    sys.path.insert(0, checkout)
    from tools import localpaths  # noqa: F401
    from tools.serve import serve
    serve_responses_whole()
    keep_the_stash_in_memory()
    control = Control() if clocked else None
    if control is not None:
        report_requests(control)

    logger = serve.get_logger("warning", None)
    ports = {scheme: ["auto"] * count for scheme, count in SCHEMES.items()}
    with tempfile.NamedTemporaryFile("w", suffix=".json", delete=False) as f:
        json.dump({"server_host": "127.0.0.1", "check_subdomains": False, "ports": ports,
                   "aliases": [{"url-path": path, "local-dir": os.path.abspath(directory)}
                               for path, directory in aliases.items()]}, f)
        overrides = f.name
    try:
        with serve.build_config(logger, os.path.join(checkout, "config.json"), config_path=overrides) as config:
            routes = vendor_routes(logger, config.aliases, config).get_routes()
            servers = start_servers(logger, config, routes)
            print(MARKER + json.dumps({"ports": {scheme: config.ports[scheme] for scheme in SCHEMES},
                                       "control": control and control.port}), file=announce, flush=True)
            announce.close()
            wait_for_stdin_end()
            for server in servers:
                server.stop()
    finally:
        os.unlink(overrides)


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


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--around":
        sys.exit(around())
    main()

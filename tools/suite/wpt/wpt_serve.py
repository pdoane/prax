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
alive() says whether its process still runs, and stop() ends it, as stop(servers) ends several at once. Run as a
script, `wpt_serve.py <checkout> [<aliases as JSON> [clocked]]` is the server itself, which prints one line
`WPT-SERVE <json>` with its ports once it listens on them, and runs until its stdin ends.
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

A clocked server also holds its client to closing the connections that it leaves idle. The client says where its
network's clock stands (`time`), and a connection that the client has left without a request for twice the idle timeout
that the client names, on that clock, is one that the client failed to close: the server records it, with its origin
and its last request, and closes it. The client asks for what the server recorded (Server.idle_failures), which says
that the client's network leaks connections, and a run that leaks them runs out of the machine's descriptors.
"""

import collections
import http.server
import json
import os
import queue
import select
import shutil
import socket
import ssl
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
        self.asking = None          # the connection to the control that asks for its failures (idle_failures)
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

    def idle_failures(self):
        """Returns each connection that the server's control found its client to have left idle without end, as a line
        that names its origin and its last request, since the last call, and forgets them. Returns an empty list if the
        server is not clocked or cannot be asked."""
        if self.control is None:
            return []
        try:
            if self.asking is None:
                self.asking = socket.create_connection(("127.0.0.1", self.control))
                self.answers = self.asking.makefile("r", encoding="utf-8")
            self.asking.sendall(b"failures\n")
            count = int(self.answers.readline())
            return [self.answers.readline().rstrip("\n") for _ in range(count)]
        except (OSError, ValueError):
            self.close_asking()
            return []

    def close_asking(self):
        if self.asking is not None:
            self.answers.close()
            self.asking.close()
        self.asking = None

    def stop(self):
        stop([self])


def stop(servers):
    """Stops each of `servers`, all at once."""
    for server in servers:
        server.close_asking()
        server.process.stdin.close()
    deadline = time.monotonic() + 10
    for server in servers:
        try:
            server.process.wait(timeout=max(0.0, deadline - time.monotonic()))
        except subprocess.TimeoutExpired:
            server.process.kill()
            server.process.wait()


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

# How many times the idle timeout that a client names a connection may stay idle on its clock before the server takes
# the client to have failed to close it (Control). The client's reports of its clock reach the server apart from its
# requests, so the server can see a request end before it sees the time at which the client sent it; the margin
# covers how far the client's clock can move in between.
IDLE_LIMIT = 2

# How long, in seconds of the system's time, the server waits for a connection that it finds idle past IDLE_LIMIT to
# close before it records the connection. The client's network says the time once it has begun to close what it held
# idle by then, and a network whose TLS runs on the platform's own threads (Network.framework) finishes the close there,
# after the client says the time. The wait decides only whether a close that the client began arrives; the clock that
# the client says measures whether the connection was idle too long.
CLOSING = 5

# A connection of the server (Control.connections): its socket, the origin and target of its last request, and the time
# on its client's network clock at which it last became idle, or None while it carries a request.
Held = collections.namedtuple("Held", "socket origin target idle")


class Control:
    """Where the server's requests say what they do, and where its client asks, so that the client's clock moves for a
    request only while the request waits on purpose, as a handler or a pipe sleeps, and by as long as the sleep asks.
    It also holds the client to closing what it leaves idle.

    A request begins and ends (begin, end), by the port of its client's connection, and a sleep of the request (sleep)
    waits until the client wakes it or UNWOKEN passes. A request can end with its response short of the length that
    its head gave, on a connection that stays open: the server sends nothing more of it, and the client waits for the
    rest for as long as it waits. The client connects to the control's port, and asks after its connections
    (`ask <port>...`), whose answer is a line for each request of them that the server handles or that ended short,
    after a line with their number: `<port> busy <target>`, `<port> sleep <id> <milliseconds> <target>`, or
    `<port> stalled <target>`. It wakes a sleep with `wake <id>`. A client asks after its own connections, so that the
    requests of a client that came before it, which may still run, do not stop its clock. A connection that an ask
    listed and a later ask does not is one that its client closed: a sleep on it ends at once, as nothing waits for its
    request, which goes on to find the connection closed.

    A client says where its network's clock stands with `time <milliseconds> <idle timeout>`, once its network has
    begun to close each connection that it held idle for the idle timeout by then, or with `settle`, which is answered
    `settled` once the server has judged its connections by the time. A connection of the server is idle from when
    it opens or its last request ends, at the time that its client last said, until its next request begins, and one
    idle for IDLE_LIMIT idle timeouts is recorded and closed. One whose response ended short is not idle, as its client
    waits on it. `failures` answers with a line with their number and a
    line for each, and forgets them. The server serves one client at a time, which says the time on a clock that started
    with it, so a time before the last one said is a new client's: each idle connection's time starts again there, and
    the connections that the client before it left close as its process ends."""

    def __init__(self):
        self.lock = threading.Lock()
        self.requests = {}     # by client port: None while busy, or the sleep (id, seconds, event)
        self.paths = {}        # by client port: the request's target, which the answers to asks name
        self.stalled = {}      # by client port: the target of the request whose response ended short
        self.listed = set()    # the client ports that the last ask listed
        self.gone = set()      # the client ports that an ask listed and a later one did not
        self.connections = {}  # by client port: what the server holds of each of its connections (Held)
        self.time = 0.0        # where the client last said that its network's clock stood
        self.failures = []     # the connections that the client left idle without end, since the last `failures`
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

    def opened(self, port, connection):
        with self.lock:
            self.connections[port] = Held(connection, "", "", self.time)
            self.gone.discard(port)

    def closed(self, port):
        with self.lock:
            self.connections.pop(port, None)
            self.stalled.pop(port, None)

    def begin(self, port, target, origin):
        with self.lock:
            self.requests[port] = None
            self.paths[port] = target
            self.stalled.pop(port, None)
            held = self.connections.get(port)
            if held is not None:
                self.connections[port] = Held(held.socket, origin, target, None)

    def end(self, port, short=False):
        """Ends the request of the connection at `port`, whose response may have ended `short` of its length on a
        connection that stays open."""
        with self.lock:
            self.requests.pop(port, None)
            target = self.paths.pop(port, None)
            if short:
                self.stalled[port] = target or "?"
            held = self.connections.get(port)
            if held is not None and not short:
                self.connections[port] = held._replace(idle=self.time)

    def check_idle(self, now, timeout):
        """Records and closes each connection idle for IDLE_LIMIT times `timeout` at the client's time `now`, unless its
        client has closed it or sent on it."""
        with self.lock:
            if now < self.time:
                self.connections = {port: held if held.idle is None else held._replace(idle=now)
                                    for port, held in self.connections.items()}
            self.time = now
            overdue = [(port, held) for port, held in self.connections.items()
                       if held.idle is not None and now - held.idle > IDLE_LIMIT * timeout]
        deadline = time.monotonic() + CLOSING
        while overdue:
            with self.lock:
                overdue = [(port, held) for port, held in overdue
                           if self.connections.get(port) is held and quiet(held.socket)]
            left = deadline - time.monotonic()
            if not overdue or left <= 0:
                break
            # A socket whose client closes it or sends on it becomes readable, which the connection's own thread may
            # take first, and may close, so the wait is short and the connections are looked at again.
            try:
                select.select([held.socket for _, held in overdue], [], [], min(left, 0.05))
            except (OSError, ValueError):
                pass
        for port, held in overdue:
            with self.lock:
                if self.connections.get(port) is not held:
                    continue
                self.connections[port] = held._replace(idle=None)
                self.failures.append("%s: a connection idle for %.0f ms of its client's clock, past twice its idle "
                                     "timeout of %.0f ms, after %s"
                                     % (held.origin or "a connection", now - held.idle, timeout,
                                        held.target or "no request"))
            try:
                held.socket.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

    def sleep(self, port, seconds):
        """Returns once the client wakes the request's sleep of `seconds`, or UNWOKEN passes, or at once once the
        client has closed the request's connection."""
        woken = threading.Event()
        with self.lock:
            if port in self.gone:
                return
            self.ids += 1
            self.requests[port] = (self.ids, seconds, woken)
        woken.wait(UNWOKEN)
        with self.lock:
            if port in self.requests:
                self.requests[port] = None

    def command(self, words):
        """Does what a client's line says, and returns its answer, or None."""
        kind, arguments = words[0], words[1:]
        if kind in ("time", "settle"):
            self.check_idle(float(arguments[0]), float(arguments[1]))
            return "settled\n" if kind == "settle" else None
        if kind == "failures":
            with self.lock:
                found, self.failures = self.failures, []
            return "".join(line + "\n" for line in [str(len(found))] + found)
        if kind == "wake":
            wanted = int(arguments[0])
            with self.lock:
                for state in self.requests.values():
                    if state is not None and state[0] == wanted:
                        state[2].set()
            return None
        if kind == "ask":
            with self.lock:
                ports = list(map(int, arguments))
                gone = self.listed - set(ports)
                self.listed = set(ports)
                self.gone |= gone
                for port in gone:
                    state = self.requests.get(port)
                    if state is not None:
                        state[2].set()
                found = [(port, self.requests[port], self.paths.get(port, "?")) for port in ports
                         if port in self.requests]
                stalled = [(port, self.stalled[port]) for port in ports if port in self.stalled]
            lines = ["%d busy %s" % (port, path) if state is None else
                     "%d sleep %d %r %s" % (port, state[0], state[1] * 1000, path) for port, state, path in found]
            lines += ["%d stalled %s" % (port, path) for port, path in stalled]
            return "".join(line + "\n" for line in [str(len(lines))] + lines)
        return None


def quiet(connection):
    """Returns true if the connection's client has neither closed it nor sent on it: its socket, below any TLS, has
    nothing to read. A closed socket is not quiet."""
    try:
        readable, _, _ = select.select([connection], [], [], 0)
    except (OSError, ValueError):
        return False
    return not readable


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
        local.writer = None
        scheme = "https" if isinstance(self.connection, ssl.SSLSocket) else "http"
        control.begin(local.port, self.path.split()[0] if self.path.split() else "?",
                      "%s://%s" % (scheme, self.headers.get("Host", "?")))
        short = False
        try:
            handled(self, request_line_is_valid)
            short = not self.close_connection and self.command != "HEAD" and ended_short(local.writer)
        finally:
            control.end(local.port, short)
            local.port = None
            local.ahead = 0.0
            local.writer = None

    def ended_short(writer):
        """Returns true if `writer` wrote less content than the length that its head gave, for a status that has
        content (rfc 9110 section 6.4.1)."""
        if writer is None or writer.prax_length is None or writer.prax_status is None:
            return False
        if writer.prax_status < 200 or writer.prax_status in (204, 304):
            return False
        return writer.prax_written < writer.prax_length

    # A request's writer counts the content that it writes after its head, and keeps the status and the length that the
    # head gave.
    from wptserve import response as responses
    writer_class = responses.ResponseWriter
    created, write_status, write_header, write, write_file = (
        writer_class.__init__, writer_class.write_status, writer_class.write_header, writer_class.write,
        writer_class.write_content_file)

    def create_writer(self, handler, response):
        created(self, handler, response)
        self.prax_status = None
        self.prax_length = None
        self.prax_written = 0
        local.writer = self

    def write_own_status(self, code, message=None):
        self.prax_status = code
        return write_status(self, code, message)

    def write_own_header(self, name, value):
        if self.encode(name).lower() == b"content-length":
            try:
                self.prax_length = int(value)
            except ValueError:
                self.prax_length = None
        return write_header(self, name, value)

    def write_counted(self, data):
        if self._headers_complete:
            self.prax_written += len(self.encode(data))
        return write(self, data)

    def write_counted_file(self, data):
        read = data.read

        def read_counted(size=-1):
            chunk = read(size)
            self.prax_written += len(chunk)
            return chunk

        data.read = read_counted
        return write_file(self, data)

    writer_class.__init__ = create_writer
    writer_class.write_status = write_own_status
    writer_class.write_header = write_own_header
    writer_class.write = write_counted
    writer_class.write_content_file = write_counted_file

    def sleep_for(seconds):
        if getattr(local, "port", None) is None or seconds <= 0:
            return sleep(seconds)
        started = system["perf_counter"]()
        control.sleep(local.port, float(seconds))
        local.ahead += max(0.0, seconds - (system["perf_counter"]() - started))

    def setup(self):
        opened(self)
        control.opened(self.client_address[1], self.connection)

    def finish(self):
        control.closed(self.client_address[1])
        finished(self)

    handled = server.BaseWebTestRequestHandler.finish_handling_h1
    opened = server.BaseWebTestRequestHandler.setup
    finished = server.BaseWebTestRequestHandler.finish
    server.BaseWebTestRequestHandler.finish_handling_h1 = handle
    server.BaseWebTestRequestHandler.setup = setup
    server.BaseWebTestRequestHandler.finish = finish
    clock.sleep = sleep_for


def start_servers(logger, config, routes):
    """Starts a server of each of SCHEMES on each of its ports, each on threads of the process."""
    from tools.serve import serve
    starts = {"http": serve.start_http_server, "http-local": serve.start_http_server,
              "http-public": serve.start_http_server, "https": serve.start_https_server,
              "https-local": serve.start_https_server, "https-public": serve.start_https_server,
              "ws": serve.start_ws_server, "wss": serve.start_wss_server}
    for scheme in SCHEMES:
        for port in config.ports[scheme]:
            starts[scheme](logger, config.server_host, port, config.paths, routes, config.bind_address, config).start()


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
            start_servers(logger, config, routes)
            print(MARKER + json.dumps({"ports": {scheme: config.ports[scheme] for scheme in SCHEMES},
                                       "control": control and control.port}), file=announce, flush=True)
            announce.close()
            wait_for_stdin_end()
    finally:
        os.unlink(overrides)
    # The process ends with its servers, whose sockets the system closes, rather than stopping each server in turn,
    # which waits out each server's poll. Nothing that the servers hold outlives the process.
    sys.stdout.flush()
    sys.stderr.flush()
    os._exit(0)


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

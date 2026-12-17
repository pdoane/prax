#pragma once

#include "pr/base.h"

#include <mutex>
#include <stdint.h>
#include <string>
#include <vector>

PR_ASSUME_NONNULL_BEGIN

// A connection to a server's control (tools/suite/wpt/wpt_serve.py, Control), which says what the server does with the
// requests of this process's connections to the loopback, so that a virtual clock moves for a request only while it
// sleeps on purpose (PageHost::setServerControl).

// A request that sleeps on purpose: its sleep, as the server numbers them, and how long it asked to sleep.
struct ServerSleep {
    uint64_t id;
    double milliseconds;
    std::string target;              // the request's target, as its request line gives it
};

// What the server does with the requests of the process's connections.
struct ServerRequests {
    uint32_t busy = 0;                    // the requests that the server handles and that do not sleep
    std::vector<std::string> busyTargets; // their targets, as their request lines give them
    std::vector<ServerSleep> sleeps;

    // The targets of the requests whose responses the server ended short of the length that their heads gave, on
    // connections that it keeps open: it sends nothing more of them.
    std::vector<std::string> stalls;
};

// The connection (connect), which the process keeps until it closes, or until an ask, a wake or a report fails. Any
// thread may use it.
class ServerControl {
public:
    ServerControl() = default;
    ServerControl(const ServerControl&) = delete;
    ServerControl& operator=(const ServerControl&) = delete;
    ~ServerControl();

    // Connects to the control at `port` of the loopback. Returns false if it cannot, or if the platform cannot list the
    // process's connections.
    bool connect(uint16_t port);
    bool connected() const;

    // Asks what the server does with the requests of the process's connections to the loopback, apart from this one.
    // Returns false, and closes the connection, if it fails.
    bool ask(ServerRequests* out);

    // Ends the sleep `id` now. Returns false, and closes the connection, if it fails.
    bool wake(uint64_t id);

    // Says that the process's network has run on its clock until `elapsed`, in milliseconds since the network started,
    // and has begun to close each connection that it held idle for `idleTimeout` by then. Returns false, and closes the
    // connection, if it fails.
    bool reportTime(double elapsed, double idleTimeout);

    // Reports the time as reportTime does, and returns once the control has judged the server's connections by it.
    bool settleTime(double elapsed, double idleTimeout);

private:
    void close();
    bool sendTime(const char* command, double elapsed, double idleTimeout);
    bool send(const char* text, size_t size);
    bool readLine(std::vector<char>* line);

    mutable std::mutex mutex_;       // held by each public call, whose exchange with the control is whole
    intptr_t socket_ = -1;           // a descriptor, or a SOCKET on Windows
    bool started_ = false;           // the connection started the platform's sockets (Winsock)
    std::vector<char> buffered_;     // what the control sent past the last line read
};

PR_ASSUME_NONNULL_END

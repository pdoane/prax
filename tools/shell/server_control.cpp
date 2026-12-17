#include "tools/shell/server_control.h"

#include <cstddef>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
// iphlpapi.h, which lists the system's connections, needs Winsock's declarations before it, so a directive ends the
// sorted run of includes above.
#if !defined(TCP_TABLE_OWNER_PID_CONNECTIONS)
#include <iphlpapi.h>
#endif
#else
#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

// Returns true if the IPv4 address `address`, in host order, is on the loopback.
bool loopback4(uint32_t address) {
    return (address >> 24) == 127;
}

// Returns true if the IPv6 address `bytes` is on the loopback, or is an IPv4 address on it.
bool loopback6(const uint8_t* bytes) {
    static const uint8_t kLoopback[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    static const uint8_t kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    return memcmp(bytes, kLoopback, 16) == 0 || (memcmp(bytes, kMapped, 12) == 0 && bytes[12] == 127);
}

#if defined(_WIN32)

SOCKET native(intptr_t socket) {
    return SOCKET(socket);
}

// Winsock, which each connection starts as it opens and ends as it closes.
bool startSockets() {
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
}

void endSockets() {
    WSACleanup();
}

intptr_t openSocket() {
    SOCKET opened = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    return opened == INVALID_SOCKET ? -1 : intptr_t(opened);
}

void closeSocket(intptr_t socket) {
    closesocket(native(socket));
}

int64_t sendSome(intptr_t socket, const char* text, size_t size) {
    return ::send(native(socket), text, int(size < INT32_MAX ? size : INT32_MAX), 0);
}

int64_t receiveSome(intptr_t socket, char* out, size_t capacity) {
    return ::recv(native(socket), out, int(capacity), 0);
}

// Returns the local port of `socket`, or zero if it has none.
uint16_t localPort(intptr_t socket) {
    sockaddr_storage local{};
    int size = sizeof local;
    if (getsockname(native(socket), reinterpret_cast<sockaddr*>(&local), &size) != 0)
        return 0;
    if (local.ss_family == AF_INET)
        return ntohs(reinterpret_cast<const sockaddr_in&>(local).sin_port);
    return ntohs(reinterpret_cast<const sockaddr_in6&>(local).sin6_port);
}

// Fills `table` with the system's table of TCP connections of `family`, with the process that owns each. Returns false
// if the system cannot list them.
bool connections(ULONG family, std::vector<char>* table) {
    ULONG size = 0;
    for (int attempt = 0; attempt < 4; ++attempt) {
        // The table can grow between the call that sizes it and the call that fills it.
        DWORD result = GetExtendedTcpTable(table->empty() ? nullptr : table->data(), &size, FALSE, family,
            TCP_TABLE_OWNER_PID_CONNECTIONS, 0);
        if (result == NO_ERROR)
            return true;
        if (result != ERROR_INSUFFICIENT_BUFFER)
            return false;
        table->resize(size);
    }
    return false;
}

// Appends the local ports of the process's TCP connections to the loopback, apart from the socket `except`, as the
// system's table of connections lists them with the process that owns each.
bool loopbackPorts(intptr_t except, std::string* out) {
    uint16_t excepted = except >= 0 ? localPort(except) : 0;
    DWORD process = GetCurrentProcessId();
    std::vector<char> table;
    if (!connections(AF_INET, &table))
        return false;
    const MIB_TCPTABLE_OWNER_PID* rows4 = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(table.data());
    for (DWORD i = 0; i < rows4->dwNumEntries; ++i) {
        const MIB_TCPROW_OWNER_PID& row = rows4->table[i];
        uint16_t port = ntohs(u_short(row.dwLocalPort));
        if (row.dwOwningPid == process && loopback4(ntohl(row.dwRemoteAddr)) && port != excepted)
            *out += " " + std::to_string(port);
    }
    table.clear();
    if (!connections(AF_INET6, &table))
        return false;
    const MIB_TCP6TABLE_OWNER_PID* rows6 = reinterpret_cast<const MIB_TCP6TABLE_OWNER_PID*>(table.data());
    for (DWORD i = 0; i < rows6->dwNumEntries; ++i) {
        const MIB_TCP6ROW_OWNER_PID& row = rows6->table[i];
        uint16_t port = ntohs(u_short(row.dwLocalPort));
        if (row.dwOwningPid == process && loopback6(row.ucRemoteAddr) && port != excepted)
            *out += " " + std::to_string(port);
    }
    return true;
}

#else

int native(intptr_t socket) {
    return int(socket);
}

bool startSockets() {
    return true;
}

void endSockets() {}

intptr_t openSocket() {
    return ::socket(AF_INET, SOCK_STREAM, 0);
}

void closeSocket(intptr_t socket) {
    ::close(native(socket));
}

int64_t sendSome(intptr_t socket, const char* text, size_t size) {
    return ::send(native(socket), text, size, 0);
}

int64_t receiveSome(intptr_t socket, char* out, size_t capacity) {
    return ::recv(native(socket), out, capacity, 0);
}

// Returns true if `address` is on the loopback.
bool loopback(const sockaddr_storage& address) {
    if (address.ss_family == AF_INET)
        return loopback4(ntohl(reinterpret_cast<const sockaddr_in&>(address).sin_addr.s_addr));
    if (address.ss_family == AF_INET6)
        return loopback6(reinterpret_cast<const sockaddr_in6&>(address).sin6_addr.s6_addr);
    return false;
}

uint16_t portOf(const sockaddr_storage& address) {
    if (address.ss_family == AF_INET)
        return ntohs(reinterpret_cast<const sockaddr_in&>(address).sin_port);
    return ntohs(reinterpret_cast<const sockaddr_in6&>(address).sin6_port);
}

// Appends the local ports of the process's TCP connections to the loopback, apart from the socket `except`, as the
// process's descriptors list them.
bool loopbackPorts(intptr_t except, std::string* out) {
    DIR* directory = opendir("/dev/fd");
    if (directory == nullptr)
        return false;
    std::vector<int> descriptors;
    while (dirent* entry = readdir(directory)) {
        char* end = nullptr;
        long fd = strtol(entry->d_name, &end, 10);
        if (end != entry->d_name && *end == '\0' && fd != except && fd != dirfd(directory))
            descriptors.push_back(int(fd));
    }
    closedir(directory);
    for (int fd : descriptors) {
        int type = 0;
        socklen_t size = sizeof type;
        if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &size) != 0 || type != SOCK_STREAM)
            continue;
        sockaddr_storage local{};
        sockaddr_storage peer{};
        socklen_t localSize = sizeof local;
        socklen_t peerSize = sizeof peer;
        if (getsockname(fd, reinterpret_cast<sockaddr*>(&local), &localSize) != 0 ||
                getpeername(fd, reinterpret_cast<sockaddr*>(&peer), &peerSize) != 0 || !loopback(peer))
            continue;
        *out += " " + std::to_string(portOf(local));
    }
    return true;
}

#endif

} // namespace

ServerControl::~ServerControl() {
    close();
}

bool ServerControl::connect(uint16_t port) {
    std::lock_guard<std::mutex> lock(mutex_);
    close();
    started_ = startSockets();
    std::string ports;
    if (!started_ || !loopbackPorts(-1, &ports)) {
        close();
        return false;
    }
    socket_ = openSocket();
    if (socket_ < 0) {
        close();
        return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int one = 1;
    setsockopt(native(socket_), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
    if (::connect(native(socket_), reinterpret_cast<sockaddr*>(&address), sizeof address) != 0) {
        close();
        return false;
    }
    return true;
}

bool ServerControl::connected() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return socket_ >= 0;
}

void ServerControl::close() {
    if (socket_ >= 0)
        closeSocket(socket_);
    socket_ = -1;
    buffered_.clear();
    if (started_)
        endSockets();
    started_ = false;
}

bool ServerControl::send(const char* text, size_t size) {
    while (size != 0) {
        int64_t sent = sendSome(socket_, text, size);
        if (sent <= 0) {
            close();
            return false;
        }
        text += sent;
        size -= size_t(sent);
    }
    return true;
}

bool ServerControl::readLine(std::vector<char>* line) {
    for (;;) {
        for (size_t i = 0; i < buffered_.size(); ++i) {
            if (buffered_[i] == '\n') {
                line->assign(buffered_.begin(), buffered_.begin() + std::ptrdiff_t(i));
                line->push_back('\0');
                buffered_.erase(buffered_.begin(), buffered_.begin() + std::ptrdiff_t(i + 1));
                return true;
            }
        }
        char chunk[4096];
        int64_t got = receiveSome(socket_, chunk, sizeof chunk);
        if (got <= 0) {
            close();
            return false;
        }
        buffered_.insert(buffered_.end(), chunk, chunk + got);
    }
}

bool ServerControl::ask(ServerRequests* out) {
    std::lock_guard<std::mutex> lock(mutex_);
    *out = {};
    if (socket_ < 0)
        return false;
    std::string request = "ask";
    if (!loopbackPorts(socket_, &request)) {
        close();
        return false;
    }
    request += "\n";
    std::vector<char> line;
    if (!send(request.data(), request.size()) || !readLine(&line))
        return false;
    unsigned long count = strtoul(line.data(), nullptr, 10);
    for (unsigned long i = 0; i < count; ++i) {
        if (!readLine(&line))
            return false;
        unsigned port = 0;
        char state[16] = {};
        int used = 0;
        if (sscanf(line.data(), "%u %15s %n", &port, state, &used) < 2)
            continue;
        const char* rest = line.data() + used;
        if (strcmp(state, "sleep") == 0) {
            unsigned long long id = 0;
            double milliseconds = 0;
            int target = 0;
            if (sscanf(rest, "%llu %lf %n", &id, &milliseconds, &target) >= 2)
                out->sleeps.push_back({.id = id, .milliseconds = milliseconds, .target = rest + target});
        } else if (strcmp(state, "stalled") == 0) {
            out->stalls.push_back(rest);
        } else {
            ++out->busy;
            out->busyTargets.push_back(rest);
        }
    }
    return true;
}

bool ServerControl::wake(uint64_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (socket_ < 0)
        return false;
    std::string line = "wake " + std::to_string(id) + "\n";
    return send(line.data(), line.size());
}

bool ServerControl::sendTime(const char* command, double elapsed, double idleTimeout) {
    if (socket_ < 0)
        return false;
    char line[96];
    int size = snprintf(line, sizeof line, "%s %.17g %.17g\n", command, elapsed, idleTimeout);
    return send(line, size_t(size));
}

bool ServerControl::reportTime(double elapsed, double idleTimeout) {
    std::lock_guard<std::mutex> lock(mutex_);
    return sendTime("time", elapsed, idleTimeout);
}

bool ServerControl::settleTime(double elapsed, double idleTimeout) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<char> line;
    return sendTime("settle", elapsed, idleTimeout) && readLine(&line);
}

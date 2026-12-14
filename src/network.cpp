#include "Block.h"
#include "lp.hpp"
#include <algorithm>
#include <charconv>
#include <iostream>
#include <thread>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <csignal>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace lp {
namespace {
#ifdef _WIN32
using Fd = SOCKET;
using Len = int;
constexpr auto invalid = INVALID_SOCKET;
struct Network {
    Network() {
        WSADATA w;
        require(!WSAStartup(MAKEWORD(2, 2), &w), "WinSock unavailable");
    }
    ~Network() { WSACleanup(); }
};
bool retryable() {
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS || e == WSAEINTR;
}
void closeFd(Fd fd) {
    closesocket(fd);
}
void nonblocking(Fd fd) {
    u_long enabled = 1;
    require(!ioctlsocket(fd, FIONBIO, &enabled), "cannot set nonblocking mode");
}
#else
using Fd = int;
using Len = socklen_t;
constexpr Fd invalid = -1;
struct Network {
    Network() { std::signal(SIGPIPE, SIG_IGN); }
};
bool retryable() {
    return errno == EINPROGRESS || errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK;
}
void closeFd(Fd fd) {
    close(fd);
}
void nonblocking(Fd fd) {
    require(fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK) != -1,
            "cannot set nonblocking mode");
}
#endif
struct Socket {
    Fd fd;
    explicit Socket(Fd value) : fd(value) {
        require(fd != invalid, "socket unavailable");
#ifndef _WIN32
        if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
            closeFd(fd);
            throw Error("cannot isolate socket");
        }
#endif
    }
    Socket(const Socket &) = delete;
    ~Socket() { closeFd(fd); }
};
struct Address {
    string host, port;
};
Address split(const string &endpoint, bool zero) {
    auto colon = endpoint.rfind(':');
    require(colon != string::npos && colon != 0, "expected host:port");
    auto port = endpoint.substr(colon + 1);
    int n = 0;
    auto r = std::from_chars(port.data(), port.data() + port.size(), n);
    require(r.ec == std::errc{} && r.ptr == port.data() + port.size() && n >= (zero ? 0 : 1) &&
                n <= 65535,
            "invalid port");
    return {endpoint.substr(0, colon), port};
}
sockaddr_in resolve(const string &endpoint, bool zero = false) {
    static Network network;
    auto addr = split(endpoint, zero);
    addrinfo hint{}, *results = nullptr;
    hint.ai_family = AF_INET;
    hint.ai_socktype = SOCK_STREAM;
    require(!getaddrinfo(addr.host.c_str(), addr.port.c_str(), &hint, &results),
            "cannot resolve " + endpoint);
    auto parsed = *reinterpret_cast<sockaddr_in *>(results->ai_addr);
    freeaddrinfo(results);
    return parsed;
}
struct Connection {
    Fd fd;
    Clock::time_point deadline;
    Connection(Fd s, Ms timeout) : fd(s), deadline(Clock::now() + timeout) { nonblocking(fd); }
    void wait(bool writing) {
        int ms = int(std::chrono::ceil<Ms>(deadline - Clock::now()).count());
        require(ms > 0, "network timeout");
#ifdef _WIN32
        fd_set set, except;
        FD_ZERO(&set);
        FD_SET(fd, &set);
        FD_ZERO(&except);
        FD_SET(fd, &except);
        timeval timeout{ms / 1000, (ms % 1000) * 1000};
        int result =
            select(0, writing ? nullptr : &set, writing ? &set : nullptr, &except, &timeout);
        require(result >= 0 && !FD_ISSET(fd, &except), "connection failed");
#else
        pollfd p{fd, short(writing ? POLLOUT : POLLIN), 0};
        int result = poll(&p, 1, ms);
        require(result >= 0, "connection failed");
#endif
        require(result != 0, "network timeout");
    }
    void connectTo(sockaddr_in addr) {
        if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0)
            return;
        require(retryable(), "connection failed");
        wait(true);
        int error = 0;
        Len n = sizeof(error);
        require(!getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&error), &n) &&
                    !error,
                "connection failed");
    }
    void write(const string &data) {
        for (size_t pos = 0; pos < data.size();) {
            wait(true);
            auto n = send(fd, data.data() + pos, int(data.size() - pos), 0);
            if (n < 0 && retryable())
                continue;
            require(n > 0, "send failed");
            pos += n;
        }
    }
    string read(size_t count) {
        string bytes(count, 0);
        for (size_t pos = 0; pos < count;) {
            wait(false);
            auto n = recv(fd, bytes.data() + pos, int(count - pos), 0);
            if (n < 0 && retryable())
                continue;
            require(n > 0, "connection closed");
            pos += n;
        }
        return bytes;
    }
    void transmit(const string &key, const string &label, const string &body) {
        string header(LP_HEADER, 0);
        require(body.size() <= LP_MAX_FRAME &&
                    !linked_Header(reinterpret_cast<byte *>(header.data()), uint32_t(body.size())),
                "invalid frame length");
        write(header + mac(key, label + header + body) + body);
    }
    string receive(const string &key, const string &label) {
        auto header = read(LP_HEADER);
        uint32_t count = 0;
        require(!linked_Length(reinterpret_cast<const byte *>(header.data()), &count),
                "invalid frame header");
        auto tag = read(32);
        auto data = read(count);
        verify(mac(key, label + header + data), tag);
        return data;
    }
};
string execute(const Config &config, const string &payload) {
    if (payload == "P")
        return "Opong";
    try {
        auto task = decode(payload);
        Args args{"exec", "-"};
        args.insert(args.end(), task.args.begin(), task.args.end());
        Process process(config.interpreter, args, task.code);
        if (process.wait(config.timeout)) {
            auto error = process.error();
            return "E" + (error.empty() ? "interpreter failed" : error);
        }
        return "O" + process.output();
    } catch (const JobError &e) {
        return string("E") + e.what();
    } catch (const Error &e) {
        return string("E") + e.what();
    } catch (const std::exception &) {
        return "Ejob execution failed";
    }
}
void handle(const Config &config, Fd fd) {
    Connection io(fd, Ms(5000));
    auto challenge = io.read(32);
    auto salt = randomBytes(32);
    auto nonce = challenge + salt;
    io.write(salt + mac(config.key, "server" + nonce));
    auto data = io.receive(config.key, "request" + nonce);
    auto answer = execute(config, data);
    io.deadline = Clock::now() + Ms(5000);
    io.transmit(config.key, "response" + nonce, answer);
}
} // namespace
void checkAddress(const string &value, bool zero) {
    split(value, zero);
}
string request(const string &addr, const string &key, const string &payload, Ms timeout) {
    require(key.size() >= 32, "short LP_KEY");
    auto address = resolve(addr);
    Socket sock(socket(AF_INET, SOCK_STREAM, 0));
    Connection io(sock.fd, timeout);
    io.connectTo(address);
    string challenge = randomBytes(32);
    io.write(challenge);
    auto nonce = challenge + io.read(32);
    verify(mac(key, "server" + nonce), io.read(32));
    io.transmit(key, "request" + nonce, payload);
    auto reply = io.receive(key, "response" + nonce);
    if (reply.at(0) == 'E')
        throw JobError(reply.substr(1));
    require(reply.at(0) == 'O', "invalid response");
    return reply.substr(1);
}
void serve(const Config &config, const string &endpoint) {
    require(config.parallel >= 1 && config.parallel <= 64, "invalid slot count");
    require(config.key.size() >= 32, "short LP_KEY");
    require(fs::is_regular_file(config.interpreter), "interpreter not found");
    auto address = resolve(endpoint, true);
    Socket listener(socket(AF_INET, SOCK_STREAM, 0));
    require(!bind(listener.fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)),
            "cannot bind " + endpoint);
    require(!listen(listener.fd, 64), "listen failed");
    Len size = sizeof(address);
    require(!getsockname(listener.fd, reinterpret_cast<sockaddr *>(&address), &size),
            "cannot read local address");
    std::cout << "listening on " << split(endpoint, true).host << ":" << ntohs(address.sin_port)
              << std::endl;
    auto worker = [&] {
        for (;;) {
            auto fd = accept(listener.fd, nullptr, nullptr);
            if (fd == invalid) {
                std::this_thread::sleep_for(Ms(10));
                continue;
            }
            try {
                Socket client(fd);
                handle(config, client.fd);
            } catch (const std::exception &) { /* Close this connection and keep serving. */
            }
        }
    };
    std::vector<std::thread> workers;
    for (unsigned i = 1; i < config.parallel; i++)
        workers.emplace_back(worker);
    worker();
    for (auto &thread : workers)
        thread.join();
}
} // namespace lp

// A small scripted web server for the tests of everything that goes online. It listens on 127.0.0.1 only, on a port
// Windows chooses, so no request leaves this PC and no firewall question appears. Nothing here waits for a clock:
// "slow" is Conn::wait(), which returns when the test calls go(). Needs ws2_32 (run.ps1 links it).
// Include it before windows.h, and so before check.h.
//
//   net::Server server([](net::Conn& c) { c.send(net::answer("200 OK", "hello")); });
//   server.url(L"/x")  server.count()  server.request(0)  server.go()
//
// The script runs once for each connection, on its own thread. When it returns, the server says it has finished
// sending and keeps the connection until the client closes it.
#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace net {

// Status line and headers, a right Content-Length, then the body
inline std::string answer(const std::string& status, const std::string& body, const std::string& headers = "") {
    return "HTTP/1.1 " + status + "\r\n" + headers + "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
}
// Headers of an answer without a length, as a station sends them
inline std::string head(const std::string& headers = "", const std::string& status = "HTTP/1.1 200 OK") {
    return status + "\r\n" + headers + "Connection: close\r\n\r\n";
}

struct Conn {
    SOCKET s;
    HANDLE go_, stop;
    int index;            // 0 for the first connection
    std::string request;  // headers as received
    bool closed = false;

    // Waits for the socket, or the end of the server
    bool ready(bool to_write) {
        for (;;) {
            if (WaitForSingleObject(stop, 0) == WAIT_OBJECT_0) return false;
            fd_set set;
            FD_ZERO(&set);
            FD_SET(s, &set);
            timeval wait = {0, 20000};
            int n = select(0, to_write ? nullptr : &set, to_write ? &set : nullptr, nullptr, &wait);
            if (n) return n > 0;
        }
    }
    bool send(const std::string& data) {
        for (size_t at = 0; at < data.size();) {
            if (closed || !ready(true)) return false;
            int n = ::send(s, data.data() + at, int(data.size() - at), 0);
            if (n <= 0) return false;
            at += n;
        }
        return true;
    }
    bool chunk(const std::string& data) {  // of "Transfer-Encoding: chunked"; an empty one ends the answer
        char size[16];
        snprintf(size, sizeof size, "%zx\r\n", data.size());
        return send(size + data + "\r\n");
    }
    // Until the test calls go(). false: the server is going away
    bool wait() {
        HANDLE both[2] = {stop, go_};
        return WaitForMultipleObjects(2, both, FALSE, INFINITE) == WAIT_OBJECT_0 + 1;
    }
    // Until the client closes. false: the server is going away first
    bool gone() {
        char some[512];
        while (!closed && ready(false))
            if (recv(s, some, sizeof some, 0) <= 0) return true;
        return closed;
    }
    void drop() {  // breaks the connection off, as a lost network does
        linger now = {1, 0};
        setsockopt(s, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&now), sizeof now);
        closesocket(s);
        closed = true;
    }
};

class Server {
public:
    int port = 0;
    std::atomic<int> left{0};  // connections that the client has closed, or that were dropped

    explicit Server(std::function<void(Conn&)> script) : script(script) {
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
        go_ = CreateSemaphoreW(nullptr, 0, 1000000, nullptr);
        stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in at = {};
        at.sin_family = AF_INET;
        at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int size = sizeof at;
        if (!bind(listener, reinterpret_cast<sockaddr*>(&at), size) && !listen(listener, SOMAXCONN) &&
            !getsockname(listener, reinterpret_cast<sockaddr*>(&at), &size))
            port = ntohs(at.sin_port);
        accepting = std::thread([this] { run(); });
    }
    ~Server() {
        SetEvent(stop);
        accepting.join();
        for (Served& t : threads) t.thread.join(), CloseHandle(t.over);
        closesocket(listener);
        CloseHandle(go_);
        CloseHandle(stop);
        WSACleanup();
    }
    Server(const Server&) = delete;

    std::wstring url(const std::wstring& path = L"/") const { return L"http://127.0.0.1:" + std::to_wstring(port) + path; }
    int count() {  // connections so far
        std::lock_guard<std::mutex> hold(lock);
        return connections;
    }
    std::string request(int index) {  // its headers; empty until they have arrived
        std::lock_guard<std::mutex> hold(lock);
        return index < int(requests.size()) ? requests[index] : "";
    }
    void go(int times = 1) { ReleaseSemaphore(go_, times, nullptr); }  // lets that many wait() calls return

private:
    std::function<void(Conn&)> script;
    SOCKET listener = INVALID_SOCKET;
    HANDLE go_, stop;
    std::mutex lock;
    std::vector<std::string> requests;
    struct Served {
        std::thread thread;
        HANDLE over;  // signalled when its connection is finished
    };
    std::vector<Served> threads;
    std::thread accepting;
    int connections = 0;

    void run() {
        Conn waiting{listener, go_, stop, 0, "", false};
        while (waiting.ready(false)) {
            SOCKET s = accept(listener, nullptr, nullptr);
            if (s == INVALID_SOCKET) break;
            std::lock_guard<std::mutex> hold(lock);
            // Finished threads are let go at once, so that a test of many connections can count its handles
            for (size_t i = threads.size(); i-- > 0;)
                if (WaitForSingleObject(threads[i].over, 0) == WAIT_OBJECT_0) {
                    threads[i].thread.join();
                    CloseHandle(threads[i].over);
                    threads.erase(threads.begin() + i);
                }
            int index = connections++;
            requests.emplace_back();
            HANDLE over = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            threads.push_back({std::thread([this, s, index, over] { serve(s, index), SetEvent(over); }), over});
        }
    }
    void serve(SOCKET s, int index) {
        Conn c{s, go_, stop, index, "", false};
        char some[1024];
        while (c.request.find("\r\n\r\n") == std::string::npos && c.request.size() < 65536 && c.ready(false)) {
            int n = recv(s, some, sizeof some, 0);
            if (n <= 0) break;
            c.request.append(some, n);
        }
        {
            std::lock_guard<std::mutex> hold(lock);
            requests[index] = c.request;
        }
        if (c.request.find("\r\n\r\n") != std::string::npos) script(c);
        if (!c.closed) {
            shutdown(s, SD_SEND);
            if (c.gone()) left++;
            if (!c.closed) closesocket(s);
        } else {
            left++;
        }
    }
};

}  // namespace net

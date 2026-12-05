// Minimal TCP socket wrapper with real timeouts on every operation (no blocking forever).
#pragma once
#include <cstdint>
#include <string>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define BAD_SOCK INVALID_SOCKET
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
typedef int sock_t;
#define BAD_SOCK (-1)
#endif

void netInit();

enum { NET_CLOSED = 0, NET_ERROR = -1, NET_TIMEOUT = -2 };

class Socket {
public:
    Socket() = default;
    explicit Socket(sock_t s) : s_(s) {}
    ~Socket() { close(); }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    Socket(Socket&& o) noexcept : s_(o.s_) { o.s_ = BAD_SOCK; }
    Socket& operator=(Socket&& o) noexcept { if (this != &o) { close(); s_ = o.s_; o.s_ = BAD_SOCK; } return *this; }

    bool connect(const std::string& host, int port, int timeoutMs, std::string* err = nullptr);
    void close();
    void shutdownBoth();
    bool valid() const { return s_ != BAD_SOCK; }
    sock_t raw() const { return s_; }

    // returns bytes sent, or NET_ERROR / NET_TIMEOUT
    int sendSome(const void* d, int n, int timeoutMs);
    bool sendAll(const void* d, size_t n, int timeoutMs);
    // returns >0 bytes, NET_CLOSED, NET_ERROR or NET_TIMEOUT
    int recvSome(void* d, int n, int timeoutMs);
    bool recvAll(void* d, size_t n, int timeoutMs);

    std::string peerIp() const;
    std::string localIp() const;
    void setBuffers(int bytes);

private:
    sock_t s_ = BAD_SOCK;
};

// Local LAN address the OS would use to reach `remote` (for telling the PS4 where our HTTP server is).
std::string localIpFor(const std::string& remote);

// Tiny HTTP/1.1 POST client (Connection: close). Returns HTTP status, or -1 on network failure.
int httpPost(const std::string& host, int port, const std::string& path, const std::string& body,
             std::string& respBody, int timeoutMs = 8000);

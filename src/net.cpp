#include "net.h"
#include "util.h"
#include <cstring>

#ifdef _WIN32
#include <mstcpip.h>
#define LASTERR WSAGetLastError()
#define WOULDBLOCK(e) ((e) == WSAEWOULDBLOCK || (e) == WSAEINPROGRESS)
static void setNonBlock(sock_t s, bool nb) { u_long m = nb ? 1 : 0; ioctlsocket(s, FIONBIO, &m); }
#define closesock closesocket
#define SENDFLAGS 0
#else
#include <fcntl.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#define LASTERR errno
#define WOULDBLOCK(e) ((e) == EINPROGRESS || (e) == EWOULDBLOCK || (e) == EAGAIN)
static void setNonBlock(sock_t s, bool nb) { int f = fcntl(s, F_GETFL, 0); fcntl(s, F_SETFL, nb ? (f | O_NONBLOCK) : (f & ~O_NONBLOCK)); }
#define closesock ::close
#define SENDFLAGS MSG_NOSIGNAL
#endif
#ifndef _WIN32
#include <netinet/tcp.h>
#endif

void netInit() {
#ifdef _WIN32
    static bool done = false;
    if (!done) { WSADATA d; WSAStartup(MAKEWORD(2, 2), &d); done = true; }
#endif
}

static bool waitSock(sock_t s, bool wr, int timeoutMs) {
    fd_set fs; FD_ZERO(&fs); FD_SET(s, &fs);
    timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
    int r = select((int)s + 1, wr ? nullptr : &fs, wr ? &fs : nullptr, nullptr, &tv);
    return r > 0;
}

bool Socket::connect(const std::string& host, int port, int timeoutMs, std::string* err) {
    netInit();
    close();
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
    std::string ps = std::to_string(port);
    if (getaddrinfo(host.c_str(), ps.c_str(), &hints, &res) != 0 || !res) {
        if (err) *err = "cannot resolve host " + host;
        return false;
    }
    sock_t s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == BAD_SOCK) { freeaddrinfo(res); if (err) *err = "socket() failed"; return false; }
    setNonBlock(s, true);
    int r = ::connect(s, res->ai_addr, (int)res->ai_addrlen);
    freeaddrinfo(res);
    if (r != 0) {
        int e = LASTERR;
        if (!WOULDBLOCK(e)) { closesock(s); if (err) *err = strfmt("connect failed (%d)", e); return false; }
        if (!waitSock(s, true, timeoutMs)) { closesock(s); if (err) *err = "connect timed out"; return false; }
        int so = 0; socklen_t sl = sizeof so;
        getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&so, &sl);
        if (so != 0) { closesock(s); if (err) *err = strfmt("connection refused (%d)", so); return false; }
    }
    setNonBlock(s, false);
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof one);
    setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, (const char*)&one, sizeof one);
#ifdef _WIN32
    tcp_keepalive ka{1, 10000, 3000}; DWORD br = 0;
    WSAIoctl(s, SIO_KEEPALIVE_VALS, &ka, sizeof ka, nullptr, 0, &br, nullptr, nullptr);
#endif
    s_ = s;
    return true;
}

void Socket::close() { if (s_ != BAD_SOCK) { closesock(s_); s_ = BAD_SOCK; } }
void Socket::shutdownBoth() {
#ifdef _WIN32
    if (s_ != BAD_SOCK) ::shutdown(s_, SD_BOTH);
#else
    if (s_ != BAD_SOCK) ::shutdown(s_, SHUT_RDWR);
#endif
}

void Socket::setBuffers(int bytes) {
    if (s_ == BAD_SOCK) return;
    setsockopt(s_, SOL_SOCKET, SO_RCVBUF, (const char*)&bytes, sizeof bytes);
    setsockopt(s_, SOL_SOCKET, SO_SNDBUF, (const char*)&bytes, sizeof bytes);
}

int Socket::sendSome(const void* d, int n, int timeoutMs) {
    if (s_ == BAD_SOCK) return NET_ERROR;
    if (!waitSock(s_, true, timeoutMs)) return NET_TIMEOUT;
    int r = ::send(s_, (const char*)d, n, SENDFLAGS);
    return r < 0 ? NET_ERROR : r;
}
bool Socket::sendAll(const void* d, size_t n, int timeoutMs) {
    const char* p = (const char*)d;
    while (n > 0) {
        int chunk = n > (1 << 20) ? (1 << 20) : (int)n;
        int r = sendSome(p, chunk, timeoutMs);
        if (r <= 0) return false;
        p += r; n -= r;
    }
    return true;
}
int Socket::recvSome(void* d, int n, int timeoutMs) {
    if (s_ == BAD_SOCK) return NET_ERROR;
    if (!waitSock(s_, false, timeoutMs)) return NET_TIMEOUT;
    int r = ::recv(s_, (char*)d, n, 0);
    if (r == 0) return NET_CLOSED;
    return r < 0 ? NET_ERROR : r;
}
bool Socket::recvAll(void* d, size_t n, int timeoutMs) {
    char* p = (char*)d;
    while (n > 0) {
        int r = recvSome(p, n > (1 << 20) ? (1 << 20) : (int)n, timeoutMs);
        if (r <= 0) return false;
        p += r; n -= r;
    }
    return true;
}

static std::string addrStr(sockaddr_in& a) {
    char b[64]; inet_ntop(AF_INET, &a.sin_addr, b, sizeof b); return b;
}
std::string Socket::peerIp() const {
    sockaddr_in a{}; socklen_t l = sizeof a;
    if (s_ == BAD_SOCK || getpeername(s_, (sockaddr*)&a, &l) != 0) return "";
    return addrStr(a);
}
std::string Socket::localIp() const {
    sockaddr_in a{}; socklen_t l = sizeof a;
    if (s_ == BAD_SOCK || getsockname(s_, (sockaddr*)&a, &l) != 0) return "";
    return addrStr(a);
}

std::string localIpFor(const std::string& remote) {
    netInit();
    sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == BAD_SOCK) return "";
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(9);
    inet_pton(AF_INET, remote.c_str(), &a.sin_addr);
    std::string r;
    if (::connect(s, (sockaddr*)&a, sizeof a) == 0) {
        sockaddr_in l{}; socklen_t ll = sizeof l;
        if (getsockname(s, (sockaddr*)&l, &ll) == 0) r = addrStr(l);
    }
    closesock(s);
    return r;
}

int httpPost(const std::string& host, int port, const std::string& path, const std::string& body,
             std::string& respBody, int timeoutMs) {
    Socket s; std::string err;
    if (!s.connect(host, port, timeoutMs, &err)) { respBody = err; return -1; }
    std::string req = "POST " + path + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                      "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) +
                      "\r\nConnection: close\r\n\r\n" + body;
    if (!s.sendAll(req.data(), req.size(), timeoutMs)) { respBody = "send failed"; return -1; }
    std::string resp; char buf[8192];
    for (;;) {
        int r = s.recvSome(buf, sizeof buf, timeoutMs);
        if (r <= 0) break;
        resp.append(buf, r);
    }
    size_t he = resp.find("\r\n\r\n");
    int code = 0;
    if (resp.size() > 12 && startsWith(resp, "HTTP/")) code = atoi(resp.c_str() + 9);
    respBody = he == std::string::npos ? resp : resp.substr(he + 4);
    return code ? code : -1;
}

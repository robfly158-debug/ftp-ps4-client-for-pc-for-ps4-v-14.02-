// Client for the ps4debug payload (GoldHEN/ps4debug, golden's protocol) on TCP 744.
// Only the core, stable commands are used: VERSION, PROC_LIST, PROC_MAPS, PROC_READ, PROC_WRITE.
#pragma once
#include "net.h"
#include <mutex>
#include <string>
#include <vector>

struct ProcInfo { int pid; std::string name; };
struct MemRegion { std::string name; uint64_t start, end, offset; uint16_t prot; };
struct ProcDetails { int pid = 0; std::string name, path, titleId, contentId; };

class Ps4Debug {
public:
    bool connect(const std::string& ip, int port = 744);
    void close();
    bool connected() { std::lock_guard<std::mutex> g(m_); return s_.valid(); }
    std::string version();
    bool procList(std::vector<ProcInfo>& out);
    bool maps(int pid, std::vector<MemRegion>& out);
    bool procInfo(int pid, ProcDetails& out);  // title id of a process (optional command)
    bool read(int pid, uint64_t addr, void* buf, uint32_t len);
    bool write(int pid, uint64_t addr, const void* buf, uint32_t len);
    std::string error() { std::lock_guard<std::mutex> g(m_); return err_; }
    std::string host() { std::lock_guard<std::mutex> g(m_); return ip_; }
    int port() { std::lock_guard<std::mutex> g(m_); return port_; }

private:
    bool sendCmd(uint32_t cmd, const void* body, uint32_t len);
    bool status(int tmo = 10000);
    bool readChunk(int pid, uint64_t addr, void* buf, uint32_t len);
    bool fail(const std::string& e);
    Socket s_;
    std::mutex m_;
    std::string err_;
    std::string ip_;
    int port_ = 744;
};

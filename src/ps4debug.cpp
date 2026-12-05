#include "ps4debug.h"
#include "util.h"
#include <cstring>

namespace {
const uint32_t PACKET_MAGIC = 0xFFAABBCC;
const uint32_t CMD_VERSION = 0xBD000001;
const uint32_t CMD_PROC_LIST = 0xBDAA0001;
const uint32_t CMD_PROC_READ = 0xBDAA0002;
const uint32_t CMD_PROC_WRITE = 0xBDAA0003;
const uint32_t CMD_PROC_MAPS = 0xBDAA0004;
const uint32_t CMD_PROC_INFO = 0xBDAA000A;
const uint32_t CMD_SUCCESS = 0x80000000;
const int TMO = 10000;
#pragma pack(push, 1)
struct Hdr { uint32_t magic, cmd, len; };
struct RWPkt { int32_t pid; uint64_t addr; uint32_t len; };
#pragma pack(pop)
static_assert(sizeof(RWPkt) == 16, "packing");
}

bool Ps4Debug::fail(const std::string& e) { err_ = e; s_.close(); return false; }

bool Ps4Debug::connect(const std::string& ip, int port) {
    std::lock_guard<std::mutex> g(m_);
    ip_ = ip; port_ = port;
    std::string e;
    if (!s_.connect(ip, port, 5000, &e)) { err_ = e + " (is ps4debug.bin loaded?)"; return false; }
    s_.setBuffers(1 << 20);
    return true;
}
void Ps4Debug::close() { std::lock_guard<std::mutex> g(m_); s_.close(); }

bool Ps4Debug::sendCmd(uint32_t cmd, const void* body, uint32_t len) {
    if (!s_.valid()) {  // transparent reconnect
        std::string e;
        if (ip_.empty() || !s_.connect(ip_, port_, 5000, &e)) { err_ = "not connected"; return false; }
        s_.setBuffers(1 << 20);
    }
    Hdr h{PACKET_MAGIC, cmd, len};
    if (!s_.sendAll(&h, sizeof h, TMO)) return fail("send failed");
    if (len && !s_.sendAll(body, len, TMO)) return fail("send failed");
    return true;
}
bool Ps4Debug::status(int tmo) {
    uint32_t st = 0;
    if (!s_.recvAll(&st, 4, tmo)) return fail("no response from ps4debug");
    if (st != CMD_SUCCESS) { err_ = strfmt("ps4debug error 0x%08X", st); return false; }
    return true;
}

std::string Ps4Debug::version() {
    std::lock_guard<std::mutex> g(m_);
    if (!sendCmd(CMD_VERSION, nullptr, 0)) return "";
    int32_t n = 0;
    if (!s_.recvAll(&n, 4, TMO) || n <= 0 || n > 256) { fail("bad version reply"); return ""; }
    std::string v(n, 0);
    if (!s_.recvAll(&v[0], n, TMO)) { fail("bad version reply"); return ""; }
    return v;
}

bool Ps4Debug::procList(std::vector<ProcInfo>& out) {
    std::lock_guard<std::mutex> g(m_);
    out.clear();
    if (!sendCmd(CMD_PROC_LIST, nullptr, 0) || !status()) return false;
    uint32_t n = 0;
    if (!s_.recvAll(&n, 4, TMO) || n > 4096) return fail("bad proc list");
    std::vector<uint8_t> b(n * 36);
    if (n && !s_.recvAll(b.data(), b.size(), TMO)) return fail("bad proc list");
    for (uint32_t i = 0; i < n; i++) {
        ProcInfo p; char nm[33] = {0};
        memcpy(nm, &b[i * 36], 32); memcpy(&p.pid, &b[i * 36 + 32], 4);
        p.name = nm; out.push_back(p);
    }
    return true;
}

bool Ps4Debug::maps(int pid, std::vector<MemRegion>& out) {
    std::lock_guard<std::mutex> g(m_);
    out.clear();
    int32_t p = pid;
    if (!sendCmd(CMD_PROC_MAPS, &p, 4) || !status()) return false;
    uint32_t n = 0;
    if (!s_.recvAll(&n, 4, TMO) || n > 100000) return fail("bad maps reply");
    // GoldHEN/golden ps4debug: 58-byte entries {name[32], start, end, offset, u16 prot}.
    // ps4debug-NG: 64-byte entries {start, end, offset, u64 prot, name[32]}. Detect by leftover bytes.
    std::vector<uint8_t> b((size_t)n * 58);
    if (n && !s_.recvAll(b.data(), b.size(), 30000)) return fail("bad maps reply");
    bool ng = false;
    if (n) {
        uint8_t probe[4096];
        int r = s_.recvSome(probe, sizeof probe, 300);
        if (r > 0) {
            b.insert(b.end(), probe, probe + r);
            size_t want = (size_t)n * 64;
            if (b.size() < want) {
                size_t have = b.size(); b.resize(want);
                if (!s_.recvAll(b.data() + have, want - have, 30000)) return fail("bad maps reply");
            }
            ng = true;
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        MemRegion r; char nm[33] = {0};
        if (ng) {
            const uint8_t* e = &b[(size_t)i * 64];
            uint64_t prot;
            memcpy(&r.start, e, 8); memcpy(&r.end, e + 8, 8); memcpy(&r.offset, e + 16, 8); memcpy(&prot, e + 24, 8);
            r.prot = (uint16_t)prot; memcpy(nm, e + 32, 32);
        } else {
            const uint8_t* e = &b[(size_t)i * 58];
            memcpy(nm, e, 32);
            memcpy(&r.start, e + 32, 8); memcpy(&r.end, e + 40, 8); memcpy(&r.offset, e + 48, 8); memcpy(&r.prot, e + 56, 2);
        }
        r.name = nm;
        out.push_back(r);
    }
    return true;
}

bool Ps4Debug::procInfo(int pid, ProcDetails& out) {
    std::lock_guard<std::mutex> g(m_);
    int32_t p = pid;
    if (!sendCmd(CMD_PROC_INFO, &p, 4) || !status(3000)) return false;  // older payloads may not answer
    uint8_t b[188];
    if (!s_.recvAll(b, sizeof b, TMO)) return fail("bad proc info reply");
    auto str = [&](size_t o, size_t n) { std::string s((const char*)b + o, n); return std::string(s.c_str()); };
    memcpy(&out.pid, b, 4);
    out.name = str(4, 40); out.path = str(44, 64); out.titleId = str(108, 16); out.contentId = str(124, 64);
    return true;
}

bool Ps4Debug::readChunk(int pid, uint64_t addr, void* buf, uint32_t len) {
    RWPkt pk{pid, addr, len};
    if (!sendCmd(CMD_PROC_READ, &pk, sizeof pk) || !status()) return false;
    if (!s_.recvAll(buf, len, TMO)) return fail("read reply truncated");
    return true;
}

bool Ps4Debug::read(int pid, uint64_t addr, void* buf, uint32_t len) {
    std::lock_guard<std::mutex> g(m_);
    const uint32_t CH = 0x100000;
    uint8_t* p = (uint8_t*)buf;
    while (len) {
        uint32_t n = len > CH ? CH : len;
        if (!readChunk(pid, addr, p, n)) return false;
        p += n; addr += n; len -= n;
    }
    return true;
}

bool Ps4Debug::write(int pid, uint64_t addr, const void* buf, uint32_t len) {
    std::lock_guard<std::mutex> g(m_);
    RWPkt pk{pid, addr, len};
    if (!sendCmd(CMD_PROC_WRITE, &pk, sizeof pk) || !status()) return false;
    if (!s_.sendAll(buf, len, TMO)) return fail("write send failed");
    return status();
}

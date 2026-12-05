// Cheat-Engine style memory scanner running on the PC over ps4debug reads.
#pragma once
#include "ps4debug.h"
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

enum class ValType { U8, U16, U32, U64, F32, F64, String, AOB };
enum class ScanCmp { Exact, Bigger, Smaller, Between, Unknown, Increased, Decreased, Changed, Unchanged, IncBy, DecBy };

const char* valTypeName(ValType t);
int valTypeSize(ValType t);  // 0 = variable
// value <-> text
bool parseValue(ValType t, const std::string& s, std::vector<uint8_t>& out, std::vector<uint8_t>* mask = nullptr);
std::string formatValue(ValType t, const uint8_t* p, size_t n, bool hex = false);

struct ScanResult { uint64_t addr; std::vector<uint8_t> prev; };

class Scanner {
public:
    explicit Scanner(Ps4Debug& dbg) : dbg_(dbg) {}
    ~Scanner() { wait(); }

    // regions to use for first scan
    std::vector<MemRegion> regions;
    std::vector<bool> regionOn;

    bool firstScan(int pid, ValType t, ScanCmp c, const std::string& v1, const std::string& v2, bool aligned);
    bool nextScan(ScanCmp c, const std::string& v1, const std::string& v2);
    void reset();
    void cancel() { cancel_ = true; }
    bool running() const { return running_; }
    float progress() const { return progress_; }
    std::string status() { std::lock_guard<std::mutex> g(m_); return status_; }

    size_t count();
    std::vector<ScanResult> page(size_t from, size_t n);
    bool snapshotMode() const { return snapshot_; }
    ValType type() const { return type_; }
    int pid() const { return pid_; }
    bool hasResults() const { return hasScan_; }
    void wait() { if (th_.joinable()) th_.join(); }

private:
    bool match(ScanCmp c, const uint8_t* cur, const uint8_t* old, size_t n) const;
    // test every start offset < limit (n bytes readable) and append matches
    void scanBlock(ScanCmp c, const uint8_t* cur, const uint8_t* old, size_t n, size_t limit, int step, uint64_t base,
                   std::vector<uint64_t>& oa, std::vector<uint8_t>& op) const;
    // run fn(job) for job in [0,n) on several ps4debug connections at once (ps4debug serves up to 8 clients)
    void forJobs(size_t n, const std::function<void(Ps4Debug&, size_t)>& fn);
public:
    int workers = 20;
private:
    void setStatus(const std::string& s) { std::lock_guard<std::mutex> g(m_); status_ = s; }
    Ps4Debug& dbg_;
    std::thread th_;
    std::mutex m_;
    std::atomic<bool> running_{false}, cancel_{false};
    std::atomic<float> progress_{0};
    std::string status_ = "No scan yet";
    ValType type_ = ValType::U32;
    int pid_ = -1;
    int width_ = 4;
    bool aligned_ = true;
    bool hasScan_ = false;
    bool snapshot_ = false;
    std::vector<uint8_t> v1_, v2_, mask_;
    // address-list mode
    std::vector<uint64_t> addrs_;
    std::vector<uint8_t> prevs_;  // width_ bytes per address
    // snapshot mode (unknown initial value)
    struct Snap { uint64_t start; std::vector<uint8_t> data; };
    std::vector<Snap> snaps_;
};

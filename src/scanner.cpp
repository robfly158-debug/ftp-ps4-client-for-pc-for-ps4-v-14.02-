#include "scanner.h"
#include "util.h"
#include <chrono>
#include <thread>
#include <algorithm>
#include <cmath>
#include <cstring>

const char* valTypeName(ValType t) {
    switch (t) {
        case ValType::U8: return "Byte";
        case ValType::U16: return "2 Bytes";
        case ValType::U32: return "4 Bytes";
        case ValType::U64: return "8 Bytes";
        case ValType::F32: return "Float";
        case ValType::F64: return "Double";
        case ValType::String: return "String";
        case ValType::AOB: return "Array of bytes";
    }
    return "?";
}
int valTypeSize(ValType t) {
    switch (t) {
        case ValType::U8: return 1; case ValType::U16: return 2; case ValType::U32: return 4;
        case ValType::U64: return 8; case ValType::F32: return 4; case ValType::F64: return 8;
        default: return 0;
    }
}

bool parseValue(ValType t, const std::string& sIn, std::vector<uint8_t>& out, std::vector<uint8_t>* mask) {
    std::string s = trim(sIn);
    out.clear(); if (mask) mask->clear();
    if (t == ValType::String) { if (s.empty()) return false; out.assign(sIn.begin(), sIn.end()); return true; }
    if (t == ValType::AOB) {
        std::string clean; for (char c : s) if (c != ' ') clean += c;
        if (clean.empty() || clean.size() % 2) return false;
        for (size_t i = 0; i < clean.size(); i += 2) {
            std::string b = clean.substr(i, 2);
            if (b == "??" || b == "**") { out.push_back(0); if (mask) mask->push_back(0); continue; }
            char* e; long v = strtol(b.c_str(), &e, 16);
            if (*e) return false;
            out.push_back((uint8_t)v); if (mask) mask->push_back(1);
        }
        return true;
    }
    if (s.empty()) return false;
    char* e = nullptr;
    int w = valTypeSize(t);
    out.resize(w);
    if (t == ValType::F32) { float f = strtof(s.c_str(), &e); if (*e) return false; memcpy(out.data(), &f, 4); return true; }
    if (t == ValType::F64) { double d = strtod(s.c_str(), &e); if (*e) return false; memcpy(out.data(), &d, 8); return true; }
    bool hex = startsWith(toLower(s), "0x");
    int64_t v = s[0] == '-' ? strtoll(s.c_str(), &e, 10) : (int64_t)strtoull(s.c_str(), &e, hex ? 16 : 10);
    if (*e) return false;
    memcpy(out.data(), &v, w);  // little endian truncation
    return true;
}

static int64_t asInt(ValType t, const uint8_t* p) {
    switch (t) {
        case ValType::U8: return *(const int8_t*)p;
        case ValType::U16: { int16_t v; memcpy(&v, p, 2); return v; }
        case ValType::U32: { int32_t v; memcpy(&v, p, 4); return v; }
        default: { int64_t v; memcpy(&v, p, 8); return v; }
    }
}
static double asDbl(ValType t, const uint8_t* p) {
    if (t == ValType::F32) { float f; memcpy(&f, p, 4); return f; }
    if (t == ValType::F64) { double d; memcpy(&d, p, 8); return d; }
    return (double)asInt(t, p);
}

std::string formatValue(ValType t, const uint8_t* p, size_t n, bool hex) {
    switch (t) {
        case ValType::F32: case ValType::F64: return strfmt("%.6g", asDbl(t, p));
        case ValType::String: { std::string s; for (size_t i = 0; i < n; i++) s += (p[i] >= 32 && p[i] < 127) ? (char)p[i] : '.'; return s; }
        case ValType::AOB: { std::string s; for (size_t i = 0; i < n; i++) s += strfmt("%02X ", p[i]); return s; }
        default: {
            int w = valTypeSize(t);
            if (hex) { uint64_t u = 0; memcpy(&u, p, w); return strfmt("0x%llX", (unsigned long long)u); }
            return strfmt("%lld", (long long)asInt(t, p));
        }
    }
}

bool Scanner::match(ScanCmp c, const uint8_t* cur, const uint8_t* old, size_t n) const {
    bool isF = type_ == ValType::F32 || type_ == ValType::F64;
    bool isBytes = type_ == ValType::String || type_ == ValType::AOB;
    if (isBytes) {
        switch (c) {
            case ScanCmp::Exact:
                for (size_t i = 0; i < n; i++) if ((mask_.empty() || mask_[i]) && cur[i] != v1_[i]) return false;
                return true;
            case ScanCmp::Changed: return memcmp(cur, old, n) != 0;
            case ScanCmp::Unchanged: return memcmp(cur, old, n) == 0;
            case ScanCmp::Unknown: return true;
            default: return false;
        }
    }
    if (isF) {
        double a = asDbl(type_, cur);
        if (std::isnan(a)) return false;
        double o = old ? asDbl(type_, old) : 0, x = v1_.empty() ? 0 : asDbl(type_, v1_.data()), y = v2_.empty() ? 0 : asDbl(type_, v2_.data());
        double eps = type_ == ValType::F32 ? 1e-4 * std::max(1.0, std::fabs(x)) : 1e-9 * std::max(1.0, std::fabs(x));
        switch (c) {
            case ScanCmp::Exact: return std::fabs(a - x) <= eps;
            case ScanCmp::Bigger: return a > x;
            case ScanCmp::Smaller: return a < x;
            case ScanCmp::Between: return a >= std::min(x, y) && a <= std::max(x, y);
            case ScanCmp::Unknown: return true;
            case ScanCmp::Increased: return a > o;
            case ScanCmp::Decreased: return a < o;
            case ScanCmp::Changed: return a != o;
            case ScanCmp::Unchanged: return a == o;
            case ScanCmp::IncBy: return std::fabs(a - (o + x)) <= eps;
            case ScanCmp::DecBy: return std::fabs(a - (o - x)) <= eps;
        }
        return false;
    }
    int64_t a = asInt(type_, cur), o = old ? asInt(type_, old) : 0;
    int64_t x = v1_.empty() ? 0 : asInt(type_, v1_.data()), y = v2_.empty() ? 0 : asInt(type_, v2_.data());
    switch (c) {
        case ScanCmp::Exact: return memcmp(cur, v1_.data(), n) == 0;
        case ScanCmp::Bigger: return a > x;
        case ScanCmp::Smaller: return a < x;
        case ScanCmp::Between: return a >= std::min(x, y) && a <= std::max(x, y);
        case ScanCmp::Unknown: return true;
        case ScanCmp::Increased: return a > o;
        case ScanCmp::Decreased: return a < o;
        case ScanCmp::Changed: return a != o;
        case ScanCmp::Unchanged: return a == o;
        case ScanCmp::IncBy: return a == o + x;
        case ScanCmp::DecBy: return a == o - x;
    }
    return false;
}

void Scanner::reset() {
    wait();
    std::lock_guard<std::mutex> g(m_);
    addrs_.clear(); addrs_.shrink_to_fit(); prevs_.clear(); prevs_.shrink_to_fit(); snaps_.clear();
    hasScan_ = false; snapshot_ = false; status_ = "No scan yet"; progress_ = 0;
}

static const size_t MAX_RESULTS = 20000000;
static const uint32_t CHUNK = 0x100000;  // 1 MB per ps4debug read

void Scanner::scanBlock(ScanCmp c, const uint8_t* cur, const uint8_t* old, size_t n, size_t limit, int step, uint64_t base,
                        std::vector<uint64_t>& oa, std::vector<uint8_t>& op) const {
    const int w = width_;
    bool isInt = !(type_ == ValType::F32 || type_ == ValType::F64 || type_ == ValType::String || type_ == ValType::AOB);
    auto add = [&](size_t i) { oa.push_back(base + i); op.insert(op.end(), cur + i, cur + i + w); };
    if (c == ScanCmp::Exact && isInt && !old) {  // fast path: typed compare, no per-value switch
        switch (w) {
            case 1: { uint8_t v = v1_[0]; for (size_t i = 0; i < limit && i + 1 <= n; i += step) if (cur[i] == v) add(i); return; }
            case 2: { uint16_t v; memcpy(&v, v1_.data(), 2); for (size_t i = 0; i < limit && i + 2 <= n; i += step) { uint16_t x; memcpy(&x, cur + i, 2); if (x == v) add(i); } return; }
            case 4: { uint32_t v; memcpy(&v, v1_.data(), 4); for (size_t i = 0; i < limit && i + 4 <= n; i += step) { uint32_t x; memcpy(&x, cur + i, 4); if (x == v) add(i); } return; }
            case 8: { uint64_t v; memcpy(&v, v1_.data(), 8); for (size_t i = 0; i < limit && i + 8 <= n; i += step) { uint64_t x; memcpy(&x, cur + i, 8); if (x == v) add(i); } return; }
        }
    }
    for (size_t i = 0; i < limit && i + w <= n; i += step)
        if (match(c, cur + i, old ? old + i : nullptr, w)) add(i);
}

void Scanner::forJobs(size_t n, const std::function<void(Ps4Debug&, size_t)>& fn) {
    // Each worker opens its own ps4debug connection. Workers that are refused simply stop; a job whose
    // connection drops is redone on the shared connection, so no memory is skipped whatever the PS4 allows.
    std::atomic<size_t> next{0};
    std::atomic<int> opened{0};
    std::string host = dbg_.host(); int port = dbg_.port();
    int W = (int)std::max<size_t>(1, std::min<size_t>((size_t)std::max(1, workers), n));
    std::vector<std::thread> th;
    for (int t = 0; t < W; t++) th.emplace_back([&, t] {
        if (t) std::this_thread::sleep_for(std::chrono::milliseconds(15 * t));  // don't flood the PS4 with connects
        Ps4Debug own;
        bool mine = !host.empty() && own.connect(host, port) && !own.version().empty();
        if (!mine && t) return;            // refused: let the others do the work
        if (mine) opened++;
        Ps4Debug* d = mine ? &own : &dbg_;
        for (size_t k; !cancel_ && (k = next++) < n;) {
            if (d != &dbg_ && !own.connected()) { fn(dbg_, k); continue; }  // lost our connection mid-scan
            fn(*d, k);
        }
        own.close();
    });
    for (auto& t : th) t.join();
    for (size_t k; !cancel_ && (k = next++) < n;) fn(dbg_, k);  // anything left over
    LOGI("Scan used %d parallel ps4debug connection(s)", std::max(1, opened.load()));
}

bool Scanner::firstScan(int pid, ValType t, ScanCmp c, const std::string& s1, const std::string& s2, bool aligned) {
    if (running_) return false;
    reset();
    type_ = t; pid_ = pid; aligned_ = aligned;
    std::vector<uint8_t> a, b, mk;
    if (c != ScanCmp::Unknown) {
        if (!parseValue(t, s1, a, &mk)) { setStatus("Invalid value"); return false; }
        if (c == ScanCmp::Between && !parseValue(t, s2, b)) { setStatus("Invalid second value"); return false; }
    } else if (t == ValType::String || t == ValType::AOB) { setStatus("Unknown scan needs a fixed-size type"); return false; }
    v1_ = a; v2_ = b; mask_ = mk;
    width_ = valTypeSize(t) ? valTypeSize(t) : (int)a.size();
    std::vector<MemRegion> rs;
    for (size_t i = 0; i < regions.size(); i++) if (i < regionOn.size() && regionOn[i]) rs.push_back(regions[i]);
    if (rs.empty()) { setStatus("No memory regions selected"); return false; }
    running_ = true; cancel_ = false; progress_ = 0;
    th_ = std::thread([this, rs, c] {
        struct Job { uint64_t addr; uint32_t n, extra; };
        std::vector<Job> jobs; uint64_t total = 0;
        for (auto& r : rs) {
            total += r.end - r.start;
            for (uint64_t a = r.start; a < r.end; a += CHUNK) {
                uint32_t n = (uint32_t)std::min<uint64_t>(CHUNK, r.end - a);
                uint32_t extra = (uint32_t)std::min<uint64_t>(width_ - 1, r.end - a - n);  // values straddling chunks
                jobs.push_back({a, n, extra});
            }
        }
        uint64_t t0 = nowMs();
        std::vector<std::vector<uint64_t>> ja(jobs.size()); std::vector<std::vector<uint8_t>> jp(jobs.size()), jd(jobs.size());
        std::vector<char> ok(jobs.size(), 0);
        std::atomic<uint64_t> doneB{0}; std::atomic<size_t> found{0};
        int step = (aligned_ && valTypeSize(type_)) ? width_ : 1;
        forJobs(jobs.size(), [&](Ps4Debug& d, size_t k) {
            auto& j = jobs[k];
            std::vector<uint8_t> buf(j.n + j.extra);
            bool rd = d.read(pid_, j.addr, buf.data(), (uint32_t)buf.size());
            if (!rd && &d != &dbg_ && !d.connected()) rd = dbg_.read(pid_, j.addr, buf.data(), (uint32_t)buf.size());
            if (rd) {
                ok[k] = 1;
                if (c == ScanCmp::Unknown) { buf.resize(j.n); jd[k] = std::move(buf); }
                else {
                    scanBlock(c, buf.data(), nullptr, buf.size(), j.n, step, j.addr, ja[k], jp[k]);
                    if ((found += ja[k].size()) >= MAX_RESULTS) cancel_ = true;
                }
            }
            uint64_t dn = doneB += j.n;
            progress_ = total ? (float)dn / (float)total : 1.f;
            double sec = std::max(0.001, (nowMs() - t0) / 1000.0);
            setStatus(strfmt("Scanning... %s / %s  (%.0f MB/s), %zu found", humanSize(dn).c_str(), humanSize(total).c_str(), dn / 1048576.0 / sec, found.load()));
        });
        bool overflow = found >= MAX_RESULTS;
        std::vector<uint64_t> addrs; std::vector<uint8_t> prevs; std::vector<Snap> snaps;
        for (size_t k = 0; k < jobs.size(); k++) {
            if (!ok[k]) continue;
            if (c == ScanCmp::Unknown) {
                if (snaps.empty() || snaps.back().start + snaps.back().data.size() != jobs[k].addr) snaps.push_back({jobs[k].addr, {}});
                snaps.back().data.insert(snaps.back().data.end(), jd[k].begin(), jd[k].end());
                std::vector<uint8_t>().swap(jd[k]);
            } else {
                addrs.insert(addrs.end(), ja[k].begin(), ja[k].end()); prevs.insert(prevs.end(), jp[k].begin(), jp[k].end());
            }
        }
        if (addrs.size() > MAX_RESULTS) { addrs.resize(MAX_RESULTS); prevs.resize(MAX_RESULTS * width_); }
        double sec = (nowMs() - t0) / 1000.0;
        bool userCancel = cancel_ && !overflow;
        std::lock_guard<std::mutex> g(m_);
        addrs_ = std::move(addrs); prevs_ = std::move(prevs); snaps_ = std::move(snaps);
        snapshot_ = c == ScanCmp::Unknown;
        hasScan_ = true;
        uint64_t snapBytes = 0; for (auto& s : snaps_) snapBytes += s.data.size();
        status_ = snapshot_ ? strfmt("Snapshot of %s taken (%.1f s). Change the value in-game, then Next Scan.", humanSize(snapBytes).c_str(), sec)
                            : strfmt("%zu results (%.1f s, %.0f MB/s)%s%s", addrs_.size(), sec, doneB / 1048576.0 / std::max(0.001, sec),
                                     overflow ? " - result limit hit, narrow your scan" : "", userCancel ? " - cancelled" : "");
        progress_ = 1; running_ = false;
    });
    return true;
}

bool Scanner::nextScan(ScanCmp c, const std::string& s1, const std::string& s2) {
    if (running_ || !hasScan_) return false;
    wait();
    std::vector<uint8_t> a, b, mk;
    bool needV = c == ScanCmp::Exact || c == ScanCmp::Bigger || c == ScanCmp::Smaller || c == ScanCmp::Between || c == ScanCmp::IncBy || c == ScanCmp::DecBy;
    if (needV && !parseValue(type_, s1, a, &mk)) { setStatus("Invalid value"); return false; }
    if (c == ScanCmp::Between && !parseValue(type_, s2, b)) { setStatus("Invalid second value"); return false; }
    if (needV) { v1_ = a; v2_ = b; mask_ = mk; }
    running_ = true; cancel_ = false; progress_ = 0;
    th_ = std::thread([this, c] {
        uint64_t t0 = nowMs();
        // jobs: [start index, end index) of addrs_ (list mode) or (snap, offset) (snapshot mode), each one read of <= 1 MB
        struct Job { uint64_t addr; uint32_t len; size_t i0, i1; size_t snap; uint64_t off; };
        std::vector<Job> jobs;
        if (snapshot_) {
            for (size_t s = 0; s < snaps_.size(); s++)
                for (uint64_t off = 0; off < snaps_[s].data.size(); off += CHUNK)
                    jobs.push_back({snaps_[s].start + off, (uint32_t)std::min<uint64_t>(CHUNK, snaps_[s].data.size() - off), 0, 0, s, off});
        } else {
            size_t i = 0, N = addrs_.size();
            while (i < N) {
                uint64_t base = addrs_[i]; size_t j = i;
                // only merge neighbours closer than GAP: re-reading big empty gaps costs more than another request
                const uint64_t GAP = 0x4000;
                while (j < N && addrs_[j] + width_ <= base + CHUNK && (j == i || addrs_[j] <= addrs_[j - 1] + width_ + GAP)) j++;
                jobs.push_back({base, (uint32_t)(addrs_[j - 1] + width_ - base), i, j, 0, 0});
                i = j;
            }
        }
        std::vector<std::vector<uint64_t>> ja(jobs.size()); std::vector<std::vector<uint8_t>> jp(jobs.size());
        std::atomic<size_t> done{0}, found{0};
        int step = aligned_ ? width_ : 1;
        forJobs(jobs.size(), [&](Ps4Debug& d, size_t k) {
            auto& j = jobs[k];
            std::vector<uint8_t> cur(j.len);
            bool rd = d.read(pid_, j.addr, cur.data(), j.len);
            if (!rd && &d != &dbg_ && !d.connected()) rd = dbg_.read(pid_, j.addr, cur.data(), j.len);
            if (rd) {
                if (snapshot_) scanBlock(c, cur.data(), &snaps_[j.snap].data[j.off], j.len, j.len, step, j.addr, ja[k], jp[k]);
                else for (size_t x = j.i0; x < j.i1; x++) {
                    const uint8_t* p = &cur[addrs_[x] - j.addr];
                    if (match(c, p, &prevs_[x * width_], width_)) { ja[k].push_back(addrs_[x]); jp[k].insert(jp[k].end(), p, p + width_); }
                }
                if ((found += ja[k].size()) >= MAX_RESULTS) cancel_ = true;
            }
            size_t dn = ++done;
            progress_ = (float)dn / (float)std::max<size_t>(1, jobs.size());
            setStatus(strfmt("Next scan... %zu%%, %zu found", dn * 100 / std::max<size_t>(1, jobs.size()), found.load()));
        });
        bool overflow = found >= MAX_RESULTS;
        std::lock_guard<std::mutex> g(m_);
        if (!cancel_ || overflow) {
            std::vector<uint64_t> na; std::vector<uint8_t> np;
            for (size_t k = 0; k < jobs.size(); k++) { na.insert(na.end(), ja[k].begin(), ja[k].end()); np.insert(np.end(), jp[k].begin(), jp[k].end()); }
            if (na.size() > MAX_RESULTS) { na.resize(MAX_RESULTS); np.resize(MAX_RESULTS * width_); }
            addrs_ = std::move(na); prevs_ = std::move(np);
            snaps_.clear(); snapshot_ = false;
            status_ = strfmt("%zu results (%.1f s)%s", addrs_.size(), (nowMs() - t0) / 1000.0, overflow ? " - result limit hit" : "");
        } else status_ = "Next scan cancelled (previous results kept)";
        progress_ = 1; running_ = false;
    });
    return true;
}

size_t Scanner::count() { std::lock_guard<std::mutex> g(m_); return addrs_.size(); }
std::vector<ScanResult> Scanner::page(size_t from, size_t n) {
    std::lock_guard<std::mutex> g(m_);
    std::vector<ScanResult> r;
    for (size_t i = from; i < addrs_.size() && i < from + n; i++)
        r.push_back({addrs_[i], std::vector<uint8_t>(prevs_.begin() + i * width_, prevs_.begin() + (i + 1) * width_)});
    return r;
}

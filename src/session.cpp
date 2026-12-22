#include "session.h"
#include "util.h"
#include <algorithm>
#include <chrono>

FtpSession::FtpSession() { th_ = std::thread(&FtpSession::worker, this); }
FtpSession::~FtpSession() {
    quit_ = true; wantConnected_ = false; cancelFlag = true;
    cv_.notify_all();
    if (th_.joinable()) th_.join();
}

void FtpSession::post(Task t) {
    { std::lock_guard<std::mutex> g(m_); tasks_.push_back(std::move(t)); }
    cv_.notify_all();
}
size_t FtpSession::pendingTasks() { std::lock_guard<std::mutex> g(m_); return tasks_.size(); }
void FtpSession::setBusy(const std::string& w) { std::lock_guard<std::mutex> g(m_); busyWhat_ = w; }

void FtpSession::connect(const FtpConfig& cfg) {
    setConfig(cfg);
    wantConnected_ = true;
    cancelFlag = false;
    post([](FtpSession& s) {
        s.ftp_.close();
        if (s.ensure()) s.doList(s.listPath_.empty() ? "/" : s.listPath_);
    });
}

void FtpSession::disconnect() {
    wantConnected_ = false;
    cancelFlag = true;
    {
        std::lock_guard<std::mutex> g(m_);
        tasks_.clear();
        for (auto& x : xfers_) if (x->state == (int)XferState::Queued) x->state = (int)XferState::Cancelled;
    }
    post([](FtpSession& s) {
        if (s.ftp_.connected()) { s.ftp_.quiet = true; FtpReply r; s.ftp_.command("QUIT", r); s.ftp_.quiet = false; }
        s.ftp_.close();
        s.state_ = ConnState::Disconnected;
        LOGI("Disconnected.");
    });
}

bool FtpSession::ensure() {
    if (ftp_.connected()) return true;
    if (!wantConnected_ || quit_) return false;
    FtpConfig cfg = config();
    bool first = state_ == ConnState::Disconnected;
    state_ = first ? ConnState::Connecting : ConnState::Reconnecting;
    const int delays[] = {0, 1000, 2000, 3000, 5000, 5000, 8000, 10000, 10000, 15000};
    for (int attempt = 0; attempt <= cfg.maxRetries; attempt++) {
        if (!wantConnected_ || quit_) break;
        int d = delays[std::min(attempt, 9)];
        if (d) {
            LOGW("Reconnecting in %d s (attempt %d/%d)...", d / 1000, attempt, cfg.maxRetries);
            for (int t = 0; t < d && wantConnected_ && !quit_; t += 100) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        FtpErr e = ftp_.connect(cfg);
        if (e == FtpErr::Ok) { state_ = ConnState::Connected; lastActivity_ = nowMs(); return true; }
        LOGE("Connect failed: %s", ftp_.error().c_str());
    }
    state_ = ConnState::Disconnected;
    if (wantConnected_) LOGE("Giving up after %d attempts. Check the PS4 FTP server is running.", cfg.maxRetries);
    wantConnected_ = false;
    return false;
}

FtpErr FtpSession::withRetry(const std::string& what, const std::function<FtpErr(FtpClient&)>& op) {
    int max = config().maxRetries;
    for (int attempt = 0;; attempt++) {
        if (!ensure()) return FtpErr::Net;
        FtpErr e = op(ftp_);
        lastActivity_ = nowMs();
        if (e != FtpErr::Net) return e;
        LOGW("%s: %s - will reconnect and retry", what.c_str(), ftp_.error().c_str());
        if (attempt >= max) return e;
    }
}

void FtpSession::doList(const std::string& path) {
    std::vector<FtpEntry> v;
    setBusy("Listing " + path);
    FtpErr e = withRetry("LIST", [&](FtpClient& c) { return c.list(path, v); });
    if (e != FtpErr::Ok) { LOGE("Cannot list %s: %s", path.c_str(), ftp_.error().c_str()); return; }
    std::sort(v.begin(), v.end(), [](const FtpEntry& a, const FtpEntry& b) {
        if (a.isDir != b.isDir) return a.isDir;
        return toLower(a.name) < toLower(b.name);
    });
    std::lock_guard<std::mutex> g(m_);
    listPath_ = path; listing_ = std::move(v); listVer_++;
}

void FtpSession::requestList(const std::string& path) {
    post([path](FtpSession& s) { s.doList(path); });
}
bool FtpSession::listingSnapshot(std::string& path, std::vector<FtpEntry>& out, uint64_t& ver) {
    std::lock_guard<std::mutex> g(m_);
    if (ver == listVer_) return false;
    path = listPath_; ver = listVer_;
    out = listing_;
    return true;
}

void FtpSession::worker() {
    while (!quit_) {
        Task t;
        {
            std::unique_lock<std::mutex> lk(m_);
            cv_.wait_for(lk, std::chrono::milliseconds(500), [&] { return quit_ || !tasks_.empty(); });
            if (quit_) break;
            if (!tasks_.empty()) { t = std::move(tasks_.front()); tasks_.pop_front(); }
        }
        if (t) {
            busy = true;
            if (wantConnected_) cancelFlag = false;
            try { t(*this); }
            catch (const std::exception& ex) { LOGE("Task error: %s", ex.what()); }
            catch (...) { LOGE("Task error (unknown)"); }
            ftp_.quiet = false;
            setBusy("");
            busy = false;
            continue;
        }
        // idle: keepalive + auto reconnect
        FtpConfig cfg = config();
        if (wantConnected_ && !ftp_.connected()) { ensure(); continue; }
        if (ftp_.connected() && cfg.keepaliveSec > 0 && nowMs() - lastActivity_ > (uint64_t)cfg.keepaliveSec * 1000) {
            ftp_.quiet = true;
            FtpErr e = ftp_.simple("NOOP");
            ftp_.quiet = false;
            lastActivity_ = nowMs();
            if (e == FtpErr::Net) LOGW("Keepalive failed (%s) - reconnecting", ftp_.error().c_str());
        }
    }
    ftp_.close();
}

// ---------------- transfers ----------------
XferPtr FtpSession::addTransfer(XferDir d, const std::string& local, const std::string& remote, uint64_t size, bool skipSame) {
    auto x = std::make_shared<XferItem>();
    x->dir = d; x->local = local; x->remote = remote; x->size = size; x->skipIfSameSize = skipSame;
    std::lock_guard<std::mutex> g(m_);
    x->id = nextId_++;
    xfers_.push_back(x);
    return x;
}

std::vector<XferPtr> FtpSession::transfers() { std::lock_guard<std::mutex> g(m_); return xfers_; }
void FtpSession::clearFinished() {
    std::lock_guard<std::mutex> g(m_);
    xfers_.erase(std::remove_if(xfers_.begin(), xfers_.end(), [](const XferPtr& x) {
        int s = x->state; return s == (int)XferState::Done || s == (int)XferState::Skipped || s == (int)XferState::Cancelled;
    }), xfers_.end());
}
void FtpSession::cancelAll() {
    {
        std::lock_guard<std::mutex> g(m_);
        for (auto& x : xfers_) if (x->state == (int)XferState::Queued) x->state = (int)XferState::Cancelled;
    }
    cancelFlag = true;
    LOGW("Cancelling transfers...");
}
void FtpSession::retryFailed() {
    std::vector<XferPtr> again;
    {
        std::lock_guard<std::mutex> g(m_);
        for (auto& x : xfers_) if (x->state == (int)XferState::Failed || x->state == (int)XferState::Cancelled) {
            x->state = (int)XferState::Queued; x->retries = 0; x->setError(""); again.push_back(x);
        }
    }
    for (auto& x : again) post([x](FtpSession& s) { s.runTransfer(x); });
}

bool FtpSession::runTransfer(const XferPtr& x) {
    if (x->state != (int)XferState::Queued) return x->state == (int)XferState::Done || x->state == (int)XferState::Skipped;
    x->state = (int)XferState::Active;
    int maxRetry = config().maxRetries;
    bool down = x->dir == XferDir::Download;
    setBusy((down ? "Downloading " : "Uploading ") + remoteBase(x->remote));

    if (down) {
        std::error_code ec;
        fs::create_directories(u8p(x->local).parent_path(), ec);
        int64_t have = fileSize(x->local);
        if (x->skipIfSameSize && have >= 0 && x->size > 0 && (uint64_t)have == x->size) {
            x->done = x->size.load(); x->state = (int)XferState::Skipped; return true;
        }
    }

    for (int attempt = 0; attempt <= maxRetry; attempt++) {
        if (cancelFlag) { x->state = (int)XferState::Cancelled; return false; }
        if (!ensure()) { x->setError("not connected"); x->state = (int)XferState::Failed; return false; }
        FtpErr e;
        uint64_t t0 = nowMs(), lastT = t0, lastB = 0;
        auto prog = [&](uint64_t done) {
            x->done = done;
            uint64_t t = nowMs();
            if (t - lastT >= 500) { x->speed = (double)(done - lastB) * 1000.0 / (double)(t - lastT); lastT = t; lastB = done; }
        };
        if (down) {
            int64_t have = fileSize(x->local);
            uint64_t offset = 0;
            if (x->size == 0) { uint64_t sz = 0; if (ftp_.size(x->remote, sz) == FtpErr::Ok) x->size = sz; }
            if (!x->noResume && have > 0 && x->size > 0 && (uint64_t)have < x->size) offset = (uint64_t)have;  // resume
            FILE* f = ufopen(x->local, offset ? "ab" : "wb");
            if (!f) { x->setError("cannot open local file for writing"); x->state = (int)XferState::Failed; LOGE("%s: %s", x->local.c_str(), x->error().c_str()); return false; }
            if (offset) LOGI("Resuming %s at %s", remoteBase(x->remote).c_str(), humanSize(offset).c_str());
            uint64_t done = offset; lastB = offset;
            e = ftp_.retr(x->remote, offset, [&](const char* d, size_t n) {
                if (fwrite(d, 1, n, f) != n) return false;
                done += n; prog(done); return true;
            }, &cancelFlag);
            fclose(f);
            if (e == FtpErr::Server && offset) {  // REST unsupported -> restart from scratch
                LOGW("Resume refused, restarting %s from 0", remoteBase(x->remote).c_str());
                std::error_code ec; fs::remove(u8p(x->local), ec);
                continue;
            }
            if (e == FtpErr::Ok && x->size == 0) x->size = done;
        } else {
            int64_t lsz = fileSize(x->local);
            if (lsz < 0) { x->setError("local file missing"); x->state = (int)XferState::Failed; return false; }
            x->size = (uint64_t)lsz;
            uint64_t offset = 0;
            if (attempt > 0) { uint64_t rs = 0; if (ftp_.size(x->remote, rs) == FtpErr::Ok && rs < x->size) offset = rs; }
            FILE* f = ufopen(x->local, "rb");
            if (!f) { x->setError("cannot open local file"); x->state = (int)XferState::Failed; return false; }
            if (offset && !fileSeek64(f, offset)) offset = 0, fileSeek64(f, 0);
            if (offset) LOGI("Resuming upload of %s at %s", remoteBase(x->local).c_str(), humanSize(offset).c_str());
            uint64_t done = offset; lastB = offset;
            e = ftp_.stor(x->remote, offset, [&](char* b, size_t n) -> int64_t {
                size_t r = fread(b, 1, n, f);
                if (r == 0 && ferror(f)) return -1;
                done += r; prog(done); return (int64_t)r;
            }, &cancelFlag);
            fclose(f);
            if (e == FtpErr::Server && offset) { LOGW("Resume refused, restarting upload from 0"); continue; }
        }
        lastActivity_ = nowMs();
        if (e == FtpErr::Ok) {
            x->done = x->size.load(); x->speed = 0; x->setError("");
            x->state = (int)XferState::Done;
            double secs = (nowMs() - t0) / 1000.0;
            LOGOK("%s %s (%s, %.1f s)", down ? "Downloaded" : "Uploaded", remoteBase(x->remote).c_str(), humanSize(x->size).c_str(), secs);
            return true;
        }
        if (e == FtpErr::Cancelled) { x->state = (int)XferState::Cancelled; x->setError("cancelled"); LOGW("Cancelled %s", remoteBase(x->remote).c_str()); return false; }
        x->setError(ftp_.error());
        if (e != FtpErr::Net) { x->state = (int)XferState::Failed; LOGE("%s failed: %s", remoteBase(x->remote).c_str(), x->error().c_str()); return false; }
        x->retries++;
        LOGW("%s interrupted (%s) - retry %d/%d", remoteBase(x->remote).c_str(), x->error().c_str(), attempt + 1, maxRetry);
    }
    x->state = (int)XferState::Failed;
    return false;
}

bool FtpSession::listRecursive(const std::string& root, std::vector<std::pair<std::string, FtpEntry>>& files,
                               std::vector<std::string>* dirs) {
    std::deque<std::string> q{root};
    while (!q.empty()) {
        if (cancelFlag) return false;
        std::string d = q.front(); q.pop_front();
        if (dirs) dirs->push_back(d);
        std::vector<FtpEntry> v;
        setBusy("Scanning " + d);
        FtpErr e = withRetry("LIST", [&](FtpClient& c) { return c.list(d, v); });
        if (e != FtpErr::Ok) { LOGE("Cannot list %s: %s", d.c_str(), ftp_.error().c_str()); return false; }
        for (auto& en : v) {
            std::string p = joinRemote(d, en.name);
            if (en.isDir) q.push_back(p); else files.push_back({p, en});
        }
    }
    return true;
}

bool FtpSession::downloadToMemory(const std::string& remote, std::vector<uint8_t>& out, uint64_t maxBytes) {
    FtpErr e = withRetry("RETR", [&](FtpClient& c) {
        out.clear();
        return c.retr(remote, 0, [&](const char* d, size_t n) {
            if (out.size() + n > maxBytes) return false;
            out.insert(out.end(), d, d + n); return true;
        }, &cancelFlag);
    });
    return e == FtpErr::Ok;
}

// ---------------- UI operations ----------------
void FtpSession::queueDownload(const std::string& remote, const std::string& local, bool isDir, uint64_t size) {
    if (!isDir) {
        auto x = addTransfer(XferDir::Download, local, remote, size, false);
        post([x](FtpSession& s) { s.runTransfer(x); });
        return;
    }
    post([remote, local](FtpSession& s) {
        std::vector<std::pair<std::string, FtpEntry>> files;
        if (!s.listRecursive(remote, files)) return;
        std::error_code ec; fs::create_directories(u8p(local), ec);
        LOGI("Queued folder %s (%zu files)", remote.c_str(), files.size());
        for (auto& f : files) {
            std::string rel = f.first.substr(remote.size());
            while (!rel.empty() && rel[0] == '/') rel.erase(0, 1);
            std::string lp = p2u8(u8p(local) / u8p(rel).make_preferred());
            auto x = s.addTransfer(XferDir::Download, lp, f.first, f.second.size, false);
            s.post([x](FtpSession& s2) { s2.runTransfer(x); });
        }
    });
}

void FtpSession::queueUpload(const std::string& local, const std::string& remote, bool isDir) {
    if (!isDir) {
        auto x = addTransfer(XferDir::Upload, local, remote, (uint64_t)std::max<int64_t>(0, fileSize(local)), false);
        post([x](FtpSession& s) { s.runTransfer(x); });
        post([remote](FtpSession& s) { s.doList(remoteParent(remote)); });
        return;
    }
    post([local, remote](FtpSession& s) {
        std::error_code ec;
        s.withRetry("MKD", [&](FtpClient& c) { FtpErr e = c.simple("MKD " + remote); return e == FtpErr::Server ? FtpErr::Ok : e; });
        size_t n = 0;
        for (auto it = fs::recursive_directory_iterator(u8p(local), ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            std::string rel = p2u8(fs::relative(it->path(), u8p(local), ec));
            rel = replaceAll(rel, "\\", "/");
            std::string rp = joinRemote(remote, rel);
            if (it->is_directory(ec)) {
                s.withRetry("MKD", [&](FtpClient& c) { FtpErr e = c.simple("MKD " + rp); return e == FtpErr::Server ? FtpErr::Ok : e; });
            } else {
                auto x = s.addTransfer(XferDir::Upload, p2u8(it->path()), rp, it->file_size(ec), false);
                s.post([x](FtpSession& s2) { s2.runTransfer(x); });
                n++;
            }
        }
        LOGI("Queued folder upload %s (%zu files)", local.c_str(), n);
        std::string parent = remoteParent(remote);
        s.post([parent](FtpSession& s2) { s2.doList(parent); });
    });
}

void FtpSession::remoteDelete(const std::string& path, bool isDir) {
    post([path, isDir](FtpSession& s) {
        if (!isDir) {
            if (s.withRetry("DELE", [&](FtpClient& c) { return c.simple("DELE " + path); }) != FtpErr::Ok)
                LOGE("Delete failed: %s", s.ftp_.error().c_str());
        } else {
            std::vector<std::pair<std::string, FtpEntry>> files; std::vector<std::string> dirs;
            if (!s.listRecursive(path, files, &dirs)) return;
            for (auto& f : files) s.withRetry("DELE", [&](FtpClient& c) { return c.simple("DELE " + f.first); });
            for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) s.withRetry("RMD", [&](FtpClient& c) { return c.simple("RMD " + *it); });
            LOGOK("Deleted %s", path.c_str());
        }
        s.doList(remoteParent(path));
    });
}
void FtpSession::remoteMkdir(const std::string& path) {
    post([path](FtpSession& s) {
        if (s.withRetry("MKD", [&](FtpClient& c) { return c.simple("MKD " + path); }) != FtpErr::Ok) LOGE("MKD failed: %s", s.ftp_.error().c_str());
        s.doList(remoteParent(path));
    });
}
void FtpSession::remoteRename(const std::string& from, const std::string& to) {
    post([from, to](FtpSession& s) {
        FtpErr e = s.withRetry("RNFR", [&](FtpClient& c) {
            FtpErr r = c.simple("RNFR " + from, 3);
            return r == FtpErr::Ok ? c.simple("RNTO " + to) : r;
        });
        if (e != FtpErr::Ok) LOGE("Rename failed: %s", s.ftp_.error().c_str());
        s.doList(remoteParent(from));
    });
}
void FtpSession::rawCommand(const std::string& cmd) {
    post([cmd](FtpSession& s) {
        FtpReply r;
        s.withRetry("RAW", [&](FtpClient& c) { return c.command(cmd, r); });
    });
}

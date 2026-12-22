// FtpSession: one worker thread owns the single FTP connection. Everything (browse, transfers,
// game scans, dumps) is a task on that thread, so the UI never blocks and never touches sockets.
// Network failures trigger reconnect with backoff and transfers resume with REST.
#pragma once
#include "ftp.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

enum class XferDir { Download, Upload };
enum class XferState { Queued, Active, Done, Failed, Cancelled, Skipped };

struct XferItem {
    int id = 0;
    XferDir dir = XferDir::Download;
    std::string local, remote;
    std::atomic<uint64_t> size{0}, done{0};
    std::atomic<int> state{(int)XferState::Queued};
    std::atomic<double> speed{0};
    void setError(const std::string& e) { std::lock_guard<std::mutex> l(em); err = e; }
    std::string error() { std::lock_guard<std::mutex> l(em); return err; }
    int retries = 0;
    bool skipIfSameSize = false;
    bool noResume = false;  // PS4 decrypts executables while sending: the size differs from LIST and REST offsets do not line up
private:
    std::mutex em;
    std::string err;
};
using XferPtr = std::shared_ptr<XferItem>;

enum class ConnState { Disconnected, Connecting, Connected, Reconnecting };

class FtpSession {
public:
    using Task = std::function<void(FtpSession&)>;
    FtpSession();
    ~FtpSession();

    void connect(const FtpConfig& cfg);
    void disconnect();
    ConnState state() const { return state_.load(); }
    FtpConfig config() { std::lock_guard<std::mutex> g(cfgM_); return cfg_; }
    void setConfig(const FtpConfig& c) { std::lock_guard<std::mutex> g(cfgM_); cfg_ = c; }

    void post(Task t);
    size_t pendingTasks();

    // ---- UI helpers (thread-safe) ----
    void requestList(const std::string& path);
    // Copies the listing only if it is newer than ver. Returns true if it was.
    bool listingSnapshot(std::string& path, std::vector<FtpEntry>& out, uint64_t& ver);
    void queueDownload(const std::string& remote, const std::string& local, bool isDir, uint64_t size);
    void queueUpload(const std::string& local, const std::string& remote, bool isDir);
    void remoteDelete(const std::string& path, bool isDir);
    void remoteMkdir(const std::string& path);
    void remoteRename(const std::string& from, const std::string& to);
    void rawCommand(const std::string& cmd);
    std::vector<XferPtr> transfers();
    void clearFinished();
    void cancelAll();
    void retryFailed();
    std::atomic<bool> busy{false};
    std::string busyWhat() { std::lock_guard<std::mutex> g(m_); return busyWhat_; }

    // ---- worker-side API (call only from inside a Task) ----
    // Ensure a live connection (reconnect with backoff). False if disconnected by user / gave up.
    bool ensure();
    // Run op with automatic reconnect+retry on network errors.
    FtpErr withRetry(const std::string& what, const std::function<FtpErr(FtpClient&)>& op);
    FtpClient& client() { return ftp_; }
    bool listRecursive(const std::string& root, std::vector<std::pair<std::string, FtpEntry>>& files,
                       std::vector<std::string>* dirs = nullptr);
    bool downloadToMemory(const std::string& remote, std::vector<uint8_t>& out, uint64_t maxBytes = 64 << 20);
    bool runTransfer(const XferPtr& x);  // used internally and by dump pipeline
    XferPtr addTransfer(XferDir d, const std::string& local, const std::string& remote, uint64_t size, bool skipSame);
    void setBusy(const std::string& what);
    std::atomic<bool> cancelFlag{false};

private:
    void worker();
    void doList(const std::string& path);

    FtpClient ftp_;
    FtpConfig cfg_;
    std::mutex cfgM_;
    std::atomic<ConnState> state_{ConnState::Disconnected};
    std::atomic<bool> wantConnected_{false};
    std::atomic<bool> quit_{false};
    std::thread th_;
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<Task> tasks_;
    std::vector<XferPtr> xfers_;
    int nextId_ = 1;
    std::string listPath_ = "/";
    std::vector<FtpEntry> listing_;
    uint64_t listVer_ = 0;
    std::string busyWhat_;
    uint64_t lastActivity_ = 0;
};

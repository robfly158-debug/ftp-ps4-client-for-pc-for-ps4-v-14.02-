// Low-level, blocking FTP client tuned for PS4 FTP servers (GoldHEN :2121, ftps4 payload :1337).
// One control connection only, passive mode, binary mode, every wait has a timeout.
#pragma once
#include "net.h"
#include <atomic>
#include <functional>
#include <string>
#include <vector>

enum class FtpErr { Ok, Server, Net, Cancelled, Local };

struct FtpReply { int code = 0; std::string text; };

struct FtpEntry {
    std::string name;
    bool isDir = false;
    bool isLink = false;
    uint64_t size = 0;
    std::string date;
    std::string perms;
};

struct FtpConfig {
    std::string host = "192.168.1.213";
    int port = 2121;
    std::string user = "anonymous";
    std::string pass = "ps4";
    int timeoutMs = 15000;
    bool forceControlIp = true;   // ignore the IP in the PASV reply (PS4 payloads often send a wrong one)
    int keepaliveSec = 20;
    int maxRetries = 8;
    bool logCommands = true;
};

class FtpClient {
public:
    FtpErr connect(const FtpConfig& cfg);
    void close();
    bool connected() const { return ctl_.valid(); }

    FtpErr command(const std::string& cmd, FtpReply& r);
    FtpErr list(const std::string& path, std::vector<FtpEntry>& out);
    // sink returns false to cancel. offset>0 sends REST first.
    FtpErr retr(const std::string& remote, uint64_t offset, const std::function<bool(const char*, size_t)>& sink,
                const std::atomic<bool>* cancel = nullptr);
    // source fills buf, returns bytes (0 = EOF, <0 = local error)
    FtpErr stor(const std::string& remote, uint64_t offset, const std::function<int64_t(char*, size_t)>& source,
                const std::atomic<bool>* cancel = nullptr);
    FtpErr size(const std::string& remote, uint64_t& out);
    FtpErr simple(const std::string& cmd, int expectClass = 2);  // send command, require reply class

    bool quiet = false;  // suppress command logging (keepalive NOOPs)
    const std::string& error() const { return err_; }
    const FtpConfig& config() const { return cfg_; }

    static void parseListing(const std::string& text, std::vector<FtpEntry>& out);

private:
    FtpErr readReply(FtpReply& r, int timeoutMs = -1);
    FtpErr sendLine(const std::string& line);
    FtpErr openPasv(Socket& data);
    FtpErr fail(FtpErr e, const std::string& msg);

    Socket ctl_;
    std::string rbuf_;
    std::string err_;
    FtpConfig cfg_;
    bool typeI_ = false;
};

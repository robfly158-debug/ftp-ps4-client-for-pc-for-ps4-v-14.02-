#include "ftp.h"
#include "util.h"
#include <cstring>
#include <sstream>

FtpErr FtpClient::fail(FtpErr e, const std::string& msg) {
    err_ = msg;
    if (e == FtpErr::Net || e == FtpErr::Cancelled) close();  // control state unknown -> drop it, caller reconnects
    return e;
}

void FtpClient::close() {
    ctl_.close();
    rbuf_.clear();
    typeI_ = false;
}

FtpErr FtpClient::sendLine(const std::string& line) {
    if (!ctl_.valid()) return fail(FtpErr::Net, "not connected");
    if (cfg_.logCommands && !quiet) {
        bool isPass = startsWith(line, "PASS");
        Log::get().add(LogLevel::Cmd, isPass ? "PASS ****" : line);
    }
    std::string l = line + "\r\n";
    if (!ctl_.sendAll(l.data(), l.size(), cfg_.timeoutMs)) return fail(FtpErr::Net, "connection lost while sending command");
    return FtpErr::Ok;
}

FtpErr FtpClient::readReply(FtpReply& r, int timeoutMs) {
    if (timeoutMs < 0) timeoutMs = cfg_.timeoutMs;
    r = FtpReply{};
    std::string first;
    int code = 0;
    for (;;) {
        size_t nl;
        while ((nl = rbuf_.find('\n')) == std::string::npos) {
            char buf[4096];
            int n = ctl_.recvSome(buf, sizeof buf, timeoutMs);
            if (n == NET_TIMEOUT) return fail(FtpErr::Net, "timed out waiting for server reply");
            if (n <= 0) return fail(FtpErr::Net, "server closed the control connection");
            rbuf_.append(buf, n);
        }
        std::string line = rbuf_.substr(0, nl);
        rbuf_.erase(0, nl + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (cfg_.logCommands && !quiet && !line.empty()) Log::get().add(LogLevel::Reply, line);
        if (code == 0) {
            if (line.size() < 3 || !isdigit((unsigned char)line[0])) continue;  // garbage before reply, skip
            code = atoi(line.substr(0, 3).c_str());
            r.text = line.size() > 4 ? line.substr(4) : "";
            if (line.size() > 3 && line[3] == '-') { first = line.substr(0, 3); continue; }
            break;
        } else {
            r.text += "\n" + line;
            if (line.size() >= 4 && line.compare(0, 3, first) == 0 && line[3] == ' ') break;
        }
    }
    r.code = code;
    return FtpErr::Ok;
}

FtpErr FtpClient::command(const std::string& cmd, FtpReply& r) {
    FtpErr e = sendLine(cmd);
    if (e != FtpErr::Ok) return e;
    e = readReply(r);
    if (e == FtpErr::Ok && r.code == 421) return fail(FtpErr::Net, "server closing connection (421)");
    return e;
}

FtpErr FtpClient::simple(const std::string& cmd, int expectClass) {
    FtpReply r;
    FtpErr e = command(cmd, r);
    if (e != FtpErr::Ok) return e;
    if (r.code / 100 != expectClass) { err_ = strfmt("%d %s", r.code, r.text.c_str()); return FtpErr::Server; }
    return FtpErr::Ok;
}

FtpErr FtpClient::connect(const FtpConfig& cfg) {
    close();
    cfg_ = cfg;
    std::string e;
    LOGI("Connecting to %s:%d ...", cfg.host.c_str(), cfg.port);
    if (!ctl_.connect(cfg.host, cfg.port, std::min(cfg.timeoutMs, 8000), &e)) return fail(FtpErr::Net, e);
    FtpReply r;
    FtpErr er = readReply(r);
    if (er != FtpErr::Ok) return er;
    if (r.code / 100 != 2) return fail(FtpErr::Net, "bad greeting: " + r.text);
    er = command("USER " + cfg.user, r);
    if (er != FtpErr::Ok) return er;
    if (r.code == 331) {
        er = command("PASS " + cfg.pass, r);
        if (er != FtpErr::Ok) return er;
    }
    if (r.code / 100 != 2) return fail(FtpErr::Net, "login rejected: " + r.text);
    if (simple("TYPE I") == FtpErr::Ok) typeI_ = true;
    LOGOK("Connected to %s:%d", cfg.host.c_str(), cfg.port);
    return FtpErr::Ok;
}

FtpErr FtpClient::openPasv(Socket& data) {
    FtpReply r;
    FtpErr e = command("PASV", r);
    if (e != FtpErr::Ok) return e;
    if (r.code != 227) { err_ = "PASV refused: " + r.text; return FtpErr::Server; }
    // find "h1,h2,h3,h4,p1,p2" anywhere in the text
    int v[6] = {0}; bool ok = false;
    for (size_t i = 0; i < r.text.size() && !ok; i++) {
        if (!isdigit((unsigned char)r.text[i])) continue;
        if (sscanf(r.text.c_str() + i, "%d,%d,%d,%d,%d,%d", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6) ok = true;
    }
    if (!ok) return fail(FtpErr::Net, "cannot parse PASV reply: " + r.text);
    int port = v[4] * 256 + v[5];
    std::string ip = strfmt("%d.%d.%d.%d", v[0], v[1], v[2], v[3]);
    if (cfg_.forceControlIp || ip == "0.0.0.0" || startsWith(ip, "127.")) ip = ctl_.peerIp().empty() ? cfg_.host : ctl_.peerIp();
    std::string ce;
    if (!data.connect(ip, port, std::min(cfg_.timeoutMs, 8000), &ce)) return fail(FtpErr::Net, "data connection failed: " + ce);
    data.setBuffers(1 << 20);
    return FtpErr::Ok;
}

void FtpClient::parseListing(const std::string& text, std::vector<FtpEntry>& out) {
    std::istringstream ss(text);
    std::string line;
    while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() < 10) continue;
        if (startsWith(line, "total")) continue;
        // unix style: perms links owner group size month day time/year name...
        std::vector<std::string> tok; size_t pos = 0;
        for (int i = 0; i < 8 && pos < line.size(); i++) {
            while (pos < line.size() && line[pos] == ' ') pos++;
            size_t st = pos;
            while (pos < line.size() && line[pos] != ' ') pos++;
            tok.push_back(line.substr(st, pos - st));
        }
        if (tok.size() < 8 || pos >= line.size()) continue;
        std::string name = line.substr(pos + 1);
        // some servers put more than one space before the name
        while (!name.empty() && name[0] == ' ') name.erase(0, 1);
        FtpEntry e;
        e.perms = tok[0];
        e.isDir = tok[0][0] == 'd';
        e.isLink = tok[0][0] == 'l';
        e.size = strtoull(tok[4].c_str(), nullptr, 10);
        e.date = tok[5] + " " + tok[6] + " " + tok[7];
        if (e.isLink) { size_t a = name.find(" -> "); if (a != std::string::npos) name = name.substr(0, a); }
        if (name == "." || name == ".." || name.empty()) continue;
        e.name = name;
        out.push_back(e);
    }
}

FtpErr FtpClient::list(const std::string& path, std::vector<FtpEntry>& out) {
    out.clear();
    FtpReply r;
    FtpErr e = command("CWD " + path, r);
    if (e != FtpErr::Ok) return e;
    if (r.code / 100 != 2) { err_ = strfmt("%d %s", r.code, r.text.c_str()); return FtpErr::Server; }
    Socket data;
    if ((e = openPasv(data)) != FtpErr::Ok) return e;
    if ((e = command("LIST", r)) != FtpErr::Ok) return e;
    if (r.code / 100 != 1 && r.code / 100 != 2) { err_ = strfmt("%d %s", r.code, r.text.c_str()); return FtpErr::Server; }
    std::string text; char buf[16384];
    for (;;) {
        int n = data.recvSome(buf, sizeof buf, cfg_.timeoutMs);
        if (n == NET_CLOSED) break;
        if (n < 0) return fail(FtpErr::Net, "listing transfer interrupted");
        text.append(buf, n);
    }
    data.close();
    if (r.code / 100 == 1) {
        if ((e = readReply(r)) != FtpErr::Ok) return e;
        if (r.code / 100 != 2) { err_ = strfmt("%d %s", r.code, r.text.c_str()); return FtpErr::Server; }
    }
    parseListing(text, out);
    return FtpErr::Ok;
}

FtpErr FtpClient::size(const std::string& remote, uint64_t& out) {
    FtpReply r;
    FtpErr e = command("SIZE " + remote, r);
    if (e != FtpErr::Ok) return e;
    if (r.code != 213) { err_ = r.text; return FtpErr::Server; }
    out = strtoull(trim(r.text).c_str(), nullptr, 10);
    return FtpErr::Ok;
}

FtpErr FtpClient::retr(const std::string& remote, uint64_t offset, const std::function<bool(const char*, size_t)>& sink,
                       const std::atomic<bool>* cancel) {
    if (!typeI_ && simple("TYPE I") == FtpErr::Ok) typeI_ = true;
    Socket data;
    FtpErr e = openPasv(data);
    if (e != FtpErr::Ok) return e;
    FtpReply r;
    if (offset > 0) {
        if ((e = command("REST " + std::to_string(offset), r)) != FtpErr::Ok) return e;
        if (r.code != 350) { err_ = "server does not support resume: " + r.text; return FtpErr::Server; }
    }
    if ((e = command("RETR " + remote, r)) != FtpErr::Ok) return e;
    if (r.code / 100 != 1 && r.code / 100 != 2) { err_ = strfmt("%d %s", r.code, r.text.c_str()); return FtpErr::Server; }
    std::vector<char> buf(1 << 18);
    for (;;) {
        if (cancel && cancel->load()) { data.close(); return fail(FtpErr::Cancelled, "cancelled"); }
        int n = data.recvSome(buf.data(), (int)buf.size(), cfg_.timeoutMs);
        if (n == NET_CLOSED) break;
        if (n == NET_TIMEOUT) return fail(FtpErr::Net, "download stalled (timeout)");
        if (n < 0) return fail(FtpErr::Net, "download connection lost");
        if (!sink(buf.data(), (size_t)n)) { data.close(); return fail(FtpErr::Local, "local write failed"); }
    }
    data.close();
    if (r.code / 100 == 1) {
        if ((e = readReply(r)) != FtpErr::Ok) return e;
        if (r.code / 100 != 2) { err_ = strfmt("%d %s", r.code, r.text.c_str()); return FtpErr::Server; }
    }
    return FtpErr::Ok;
}

FtpErr FtpClient::stor(const std::string& remote, uint64_t offset, const std::function<int64_t(char*, size_t)>& source,
                       const std::atomic<bool>* cancel) {
    if (!typeI_ && simple("TYPE I") == FtpErr::Ok) typeI_ = true;
    Socket data;
    FtpErr e = openPasv(data);
    if (e != FtpErr::Ok) return e;
    FtpReply r;
    if (offset > 0) {
        if ((e = command("REST " + std::to_string(offset), r)) != FtpErr::Ok) return e;
        if (r.code != 350) { err_ = "server does not support resume: " + r.text; return FtpErr::Server; }
    }
    if ((e = command("STOR " + remote, r)) != FtpErr::Ok) return e;
    if (r.code / 100 != 1 && r.code / 100 != 2) { err_ = strfmt("%d %s", r.code, r.text.c_str()); return FtpErr::Server; }
    std::vector<char> buf(1 << 18);
    for (;;) {
        if (cancel && cancel->load()) { data.close(); return fail(FtpErr::Cancelled, "cancelled"); }
        int64_t n = source(buf.data(), buf.size());
        if (n < 0) { data.close(); return fail(FtpErr::Local, "local read failed"); }
        if (n == 0) break;
        if (!data.sendAll(buf.data(), (size_t)n, cfg_.timeoutMs)) return fail(FtpErr::Net, "upload connection lost");
    }
    data.shutdownBoth();
    data.close();
    if (r.code / 100 == 1) {
        if ((e = readReply(r, cfg_.timeoutMs * 4)) != FtpErr::Ok) return e;  // PS4 flushes to disk before 226
        if (r.code / 100 != 2) { err_ = strfmt("%d %s", r.code, r.text.c_str()); return FtpErr::Server; }
    }
    return FtpErr::Ok;
}

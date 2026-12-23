// Games tab back-end: scan installed games over FTP, dump decrypted app0 (GoldHEN auto-decrypts
// SELFs on download), fake-sign, generate GP4, build fPKG with the built-in (or an external) PKG tool, and install
// it on the PS4 via Remote Package Installer (HTTP) or by FTP upload to /data/pkg.
#pragma once
#include "session.h"
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct SfoData { std::map<std::string, std::string> str; std::map<std::string, uint32_t> num; };
bool parseSfo(const std::vector<uint8_t>& d, SfoData& out);

struct GameInfo {
    std::string title, contentId, version, category, location;  // location: remote app dir
    bool hasPatch = false, running = false, external = false;
    std::string builtPkg;  // last built fPKG on PC
    std::string stage;     // current pipeline stage text
};
// titleId is immutable; everything else is shared between threads -> always via get()/mutate().
struct Game {
    std::string titleId;
    GameInfo get() const { std::lock_guard<std::mutex> l(mx); return info; }
    template <class F> void mutate(F f) { std::lock_guard<std::mutex> l(mx); f(info); }
    void setStage(const std::string& s) { mutate([&](GameInfo& i) { i.stage = s; }); }
    bool takeIcon(std::vector<uint8_t>& out) { std::lock_guard<std::mutex> l(mx); if (iconPng.empty()) return false; out.swap(iconPng); return true; }
    void setIcon(std::vector<uint8_t>&& d) { std::lock_guard<std::mutex> l(mx); iconPng = std::move(d); }
    void* tex = nullptr; int texW = 0, texH = 0;  // UI thread only
private:
    mutable std::mutex mx;
    GameInfo info;
    std::vector<uint8_t> iconPng;  // raw png waiting for the UI to make a texture
};
using GamePtr = std::shared_ptr<Game>;

struct FpkgSettings {
    std::string workDir;                      // where dumps / gp4 / pkgs go
    std::string pkgTool;                      // PkgTool.Core.exe or orbis-pub-cmd.exe
    std::string pkgCmd = "\"{tool}\" pkg_build \"{gp4}\" \"{out}\"";
    std::string fselfCmd;                     // optional, e.g. python make_fself.py "{in}" "{out}"
    std::string excludes = "sce_sys/license.dat;sce_sys/license.info;sce_sys/selfinfo.dat;sce_sys/imageinfo.dat;"
                           "sce_sys/target-deltainfo.dat;sce_sys/origin-deltainfo.dat;sce_sys/psreserved.dat;"
                           "sce_sys/playgo-chunk.sha;sce_sys/playgo-manifest.xml;sce_sys/pubtoolinfo.dat;"
                           "sce_sys/.digests;sce_sys/.entry_keys;sce_sys/.image_key;sce_sys/.unknown_0x21;"
                           "sce_sys/.general_digests;sce_sys/.unknown_0xC0;sce_sys/.metas;sce_sys/.entry_names;"
                           "sce_sys/app/playgo-chunk.sha;sce_sys/app/playgo-manifest.xml";
    bool mergePatch = true;
    std::string ps4Dir = "/data/pkg";         // where finished fPKGs go on the PS4
    int httpPort = 8090;
    int rpiPort = 12800;
    std::string pcIp;                         // empty = auto
};

class HttpFileServer;

// Sony retail/disc title ID prefixes (homebrew uses others like APOL, LAPY, ITEM).
inline bool isRetailTitleId(const std::string& id) {
    static const char* p[] = {"CUSA", "PLAS", "PCAS", "PCJS", "PLJS", "PLJM", "PCKS", "PCSE", "PCSB", "PCSA", "PCSF", "PCSG"};
    for (auto x : p) if (id.compare(0, 4, x) == 0) return true;
    return false;
}
struct NowPlaying { bool valid = false; std::string titleId, title, version; };

class GameManager {
public:
    explicit GameManager(FtpSession& s);
    ~GameManager();
    FpkgSettings cfg;

    void scan();
    std::vector<GamePtr> games() { std::lock_guard<std::mutex> g(m_); return games_; }
    bool scanning() const { return scanning_; }

    // Dump via FTP, then build on a helper thread. toPs4: also move the fPKG to cfg.ps4Dir and remove the PC copy.
    void dumpAndBuild(const GamePtr& g, bool toPs4);
    static bool hasBuiltinTool();
    void buildOnly(const GamePtr& g);     // build from an existing local dump
    void installRpi(const std::string& pkgPath, const std::string& ps4Ip);
    void installViaFtp(const std::string& pkgPath);
    std::string rpiStatus() { std::lock_guard<std::mutex> g(m_); return rpiStatus_; }
    float rpiProgress() const { return rpiProg_; }
    std::string dumpDir(const GamePtr& g) const { return dumpDirFor(cfg.workDir, g); }
    static std::string dumpDirFor(const std::string& work, const GamePtr& g);
    bool busy() const { return building_; }
    // Ask the PS4 (over FTP) which game is running right now. Cheap; safe to call every few seconds.
    void pollNowPlaying();
    NowPlaying nowPlaying() { std::lock_guard<std::mutex> g(m_); return np_; }
    // Game/app names for title IDs (read from the PS4's param.sfo over FTP, cached). "" while unknown.
    void lookupTitles(const std::vector<std::string>& ids);
    std::string titleName(const std::string& id);

private:
    bool build(const GamePtr& g, FpkgSettings c);
    void sendToPs4(const GamePtr& g, FpkgSettings c, std::shared_ptr<void> busy);
    static bool writeGp4(const std::string& excludes, const std::string& dir, const std::string& gp4, std::string& contentId);
    FtpSession& s_;
    std::mutex m_;
    std::vector<GamePtr> games_;
    std::atomic<bool> scanning_{false}, building_{false};
    std::unique_ptr<HttpFileServer> http_;
    std::thread buildTh_, rpiTh_;
    std::string rpiStatus_;
    std::atomic<float> rpiProg_{0};
    std::atomic<bool> polling_{false};
    NowPlaying np_;
    std::map<std::string, std::string> titleCache_;
    bool fetchTitle(FtpSession& s, const std::string& id);
};

// Very small threaded HTTP/1.1 static file server with Range support (what the PS4 installer needs).
class HttpFileServer {
public:
    ~HttpFileServer();
    bool start(int port);
    void stop();
    int port() const { return port_; }
    std::string publish(const std::string& localPath);  // returns URL path like /pkg/1/name.pkg
private:
    void loop();
    void handle(uintptr_t sock);
    std::atomic<bool> run_{false};
    std::thread th_;
    uintptr_t ls_ = (uintptr_t)~0;
    int port_ = 0;
    std::mutex m_;
    std::map<std::string, std::string> files_;
    int next_ = 1;
};

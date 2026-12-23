#include "games.h"
#include "fself.h"
#include "net.h"
#include "util.h"
#include <algorithm>
#include <cstring>
#include <regex>
#include <set>
#ifdef _WIN32
#include <windows.h>
#endif

// ---------------- param.sfo ----------------
bool parseSfo(const std::vector<uint8_t>& d, SfoData& out) {
    if (d.size() < 20 || memcmp(d.data(), "\0PSF", 4) != 0) return false;
    auto u32 = [&](size_t o) { uint32_t v; memcpy(&v, &d[o], 4); return v; };
    auto u16 = [&](size_t o) { uint16_t v; memcpy(&v, &d[o], 2); return v; };
    uint32_t keyT = u32(8), dataT = u32(12), n = u32(16);
    if (20 + (size_t)n * 16 > d.size()) return false;
    for (uint32_t i = 0; i < n; i++) {
        size_t e = 20 + i * 16;
        uint16_t ko = u16(e), fmt = u16(e + 2);
        uint32_t len = u32(e + 4), dof = u32(e + 12);
        size_t kp = keyT + ko, dp = dataT + dof;
        if (kp >= d.size() || dp + len > d.size()) continue;
        std::string key((const char*)&d[kp], strnlen((const char*)&d[kp], d.size() - kp));
        if (fmt == 0x0404 && len >= 4) out.num[key] = u32(dp);
        else { std::string v((const char*)&d[dp], len); v = v.c_str(); out.str[key] = v; }
    }
    return true;
}

static std::string jsonGet(const std::string& j, const std::string& key) {
    size_t p = j.find("\"" + key + "\"");
    if (p == std::string::npos) return "";
    p = j.find(':', p); if (p == std::string::npos) return "";
    p++; while (p < j.size() && (j[p] == ' ' || j[p] == '\t')) p++;
    if (p < j.size() && j[p] == '"') { size_t e = j.find('"', p + 1); return j.substr(p + 1, e - p - 1); }
    size_t e = j.find_first_of(",}\r\n", p);
    return trim(j.substr(p, e - p));
}
static uint64_t jsonNum(const std::string& j, const std::string& key) {
    std::string v = jsonGet(j, key);
    if (v.empty()) return 0;
    return strtoull(v.c_str(), nullptr, startsWith(toLower(v), "0x") ? 16 : 10);
}
static std::string xmlEsc(const std::string& s) {
    std::string r;
    for (char c : s) {
        switch (c) { case '&': r += "&amp;"; break; case '<': r += "&lt;"; break; case '>': r += "&gt;"; break;
                     case '"': r += "&quot;"; break; default: r += c; }
    }
    return r;
}

// Clears a flag when the last copy goes away, so tasks dropped by Disconnect cannot leave it set.
static std::shared_ptr<void> clearLater(std::atomic<bool>& f) { return std::shared_ptr<void>(nullptr, [&f](void*) { f = false; }); }

GameManager::GameManager(FtpSession& s) : s_(s) { cfg.workDir = p2u8(u8p(exeDir()) / "fpkg_work"); }
GameManager::~GameManager() {
    if (buildTh_.joinable()) buildTh_.join();
    if (rpiTh_.joinable()) rpiTh_.join();
    if (http_) http_->stop();
}

std::string GameManager::dumpDirFor(const std::string& work, const GamePtr& g) { return p2u8(u8p(work) / g->titleId); }

// ---------------- scan ----------------
void GameManager::scan() {
    if (scanning_.exchange(true)) return;
    auto busy = clearLater(scanning_);
    { std::lock_guard<std::mutex> l(m_); games_.clear(); }
    s_.post([this, busy](FtpSession& s) {
        std::regex idRe("^[A-Z]{4}[0-9]{5}$");
        std::vector<GamePtr> found;
        struct Src { const char* dir; bool ext; };
        for (Src src : {Src{"/user/app", false}, Src{"/mnt/ext0/user/app", true}, Src{"/mnt/ext1/user/app", true}}) {
            std::vector<FtpEntry> v;
            s.setBusy(std::string("Scanning ") + src.dir);
            FtpErr e = s.withRetry("LIST", [&](FtpClient& c) { return c.list(src.dir, v); });
            if (e == FtpErr::Net) { LOGE("Game scan failed: not connected"); return; }
            for (auto& en : v) {
                if (!en.isDir || !std::regex_match(en.name, idRe)) continue;
                auto g = std::make_shared<Game>();
                g->titleId = en.name;
                g->mutate([&](GameInfo& i) { i.title = en.name; i.external = src.ext; i.location = joinRemote(src.dir, en.name); });
                found.push_back(g);
            }
        }
        std::set<std::string> patches, mounted;
        std::vector<FtpEntry> v;
        if (s.withRetry("LIST", [&](FtpClient& c) { return c.list("/user/patch", v); }) == FtpErr::Ok)
            for (auto& en : v) patches.insert(en.name);
        if (s.withRetry("LIST", [&](FtpClient& c) { return c.list("/mnt/sandbox/pfsmnt", v); }) == FtpErr::Ok)
            for (auto& en : v) mounted.insert(en.name);
        for (auto& g : found) {
            bool hp = patches.count(g->titleId) > 0, run = mounted.count(g->titleId + "-app0") > 0;
            g->mutate([&](GameInfo& i) { i.hasPatch = hp; i.running = run; });
            { std::lock_guard<std::mutex> l(m_); games_.push_back(g); }
        }
        LOGI("Found %zu installed titles, reading metadata...", found.size());
        for (auto& g : found) {
            if (s.cancelFlag) break;
            s.setBusy("Reading metadata " + g->titleId);
            std::vector<uint8_t> sfo, icon;
            std::vector<std::string> metaDirs = {"/system_data/priv/appmeta/" + g->titleId,
                                                 "/system_data/priv/appmeta/external/" + g->titleId};
            for (auto& md : metaDirs) {
                if (!s.downloadToMemory(md + "/param.sfo", sfo, 1 << 20)) continue;
                SfoData sd;
                if (parseSfo(sfo, sd)) {
                    g->mutate([&](GameInfo& i) {
                        if (sd.str.count("TITLE")) i.title = sd.str["TITLE"];
                        i.contentId = sd.str["CONTENT_ID"];
                        i.version = sd.str.count("APP_VER") ? sd.str["APP_VER"] : sd.str["VERSION"];
                        i.category = sd.str["CATEGORY"];
                    });
                }
                if (s.downloadToMemory(md + "/icon0.png", icon, 4 << 20)) g->setIcon(std::move(icon));
                break;
            }
        }
        { std::lock_guard<std::mutex> l(m_);
          std::sort(games_.begin(), games_.end(), [](const GamePtr& a, const GamePtr& b) { return toLower(a->get().title) < toLower(b->get().title); }); }
        LOGOK("Game scan finished: %zu titles", found.size());
    });
}

// ---------------- now playing ----------------
void GameManager::pollNowPlaying() {
    if (polling_.exchange(true)) return;
    auto busy = clearLater(polling_);
    s_.post([this, busy](FtpSession& s) {
        s.client().quiet = true;
        std::vector<FtpEntry> v;
        FtpErr e = s.withRetry("LIST", [&](FtpClient& c) { return c.list("/mnt/sandbox/pfsmnt", v); });
        NowPlaying np;
        if (e == FtpErr::Ok) {
            for (auto& en : v) {
                if (en.name.size() == 14 && endsWith(en.name, "-app0")) {
                    // several apps can be mounted (e.g. a homebrew save tool + the game): prefer retail IDs
                    std::string id = en.name.substr(0, 9);
                    bool retail = isRetailTitleId(id);
                    if (!np.valid || (retail && !isRetailTitleId(np.titleId))) { np.titleId = id; np.valid = true; }
                }
            }
        }
        if (np.valid) {
            std::string cached;
            { std::lock_guard<std::mutex> l(m_); auto it = titleCache_.find(np.titleId); if (it != titleCache_.end()) cached = it->second; }
            if (cached.empty()) {
                std::vector<uint8_t> sfo; SfoData sd;
                std::string paths[] = {"/mnt/sandbox/pfsmnt/" + np.titleId + "-app0/sce_sys/param.sfo",
                                       "/system_data/priv/appmeta/" + np.titleId + "/param.sfo"};
                for (auto& p : paths) {
                    if (s.downloadToMemory(p, sfo, 1 << 20) && parseSfo(sfo, sd) && sd.str.count("TITLE")) {
                        cached = sd.str["TITLE"];
                        if (sd.str.count("APP_VER")) cached += "\x01" + sd.str["APP_VER"];
                        break;
                    }
                }
                if (cached.empty()) cached = np.titleId;
                std::lock_guard<std::mutex> l(m_); titleCache_[np.titleId] = cached;
            }
            size_t sep = cached.find('\x01');
            np.title = cached.substr(0, sep);
            if (sep != std::string::npos) np.version = cached.substr(sep + 1);
        }
        s.client().quiet = false;
        bool changed;
        { std::lock_guard<std::mutex> l(m_); changed = np.titleId != np_.titleId; np_ = np; }
        if (changed) {
            if (np.valid) LOGOK("Now playing: %s (%s)", np.title.c_str(), np.titleId.c_str());
            else LOGI("No game running on the PS4");
        }
    });
}

bool GameManager::fetchTitle(FtpSession& s, const std::string& id) {
    { std::lock_guard<std::mutex> l(m_); if (titleCache_.count(id)) return true; }
    std::vector<uint8_t> sfo; SfoData sd; std::string t;
    std::string paths[] = {"/system_data/priv/appmeta/" + id + "/param.sfo", "/mnt/sandbox/pfsmnt/" + id + "-app0/sce_sys/param.sfo",
                           "/user/app/" + id + "/sce_sys/param.sfo"};
    for (auto& p : paths) {
        if (s.downloadToMemory(p, sfo, 1 << 20) && parseSfo(sfo, sd) && sd.str.count("TITLE")) {
            t = sd.str["TITLE"];
            if (sd.str.count("APP_VER")) t += "\x01" + sd.str["APP_VER"];
            break;
        }
    }
    if (t.empty()) return false;
    std::lock_guard<std::mutex> l(m_); titleCache_[id] = t;
    return true;
}
void GameManager::lookupTitles(const std::vector<std::string>& ids) {
    std::vector<std::string> need;
    { std::lock_guard<std::mutex> l(m_); for (auto& i : ids) if (!i.empty() && !titleCache_.count(i)) need.push_back(i); }
    if (need.empty() || s_.state() != ConnState::Connected) return;
    s_.post([this, need](FtpSession& s) {
        s.client().quiet = true;
        for (auto& id : need) if (fetchTitle(s, id)) LOGI("%s = %s", id.c_str(), titleName(id).c_str());
        s.client().quiet = false;
    });
}
std::string GameManager::titleName(const std::string& id) {
    std::lock_guard<std::mutex> l(m_);
    auto it = titleCache_.find(id);
    if (it != titleCache_.end()) return it->second.substr(0, it->second.find('\x01'));
    for (auto& g : games_) if (g->titleId == id) { auto t = g->get().title; if (!t.empty()) return t; }
    return "";
}

// ---------------- dump ----------------
static bool isExecName(const std::string& rel) {
    std::string e = toLower(rel.substr(std::min(rel.rfind('.'), rel.size())));
    return e == ".bin" || e == ".elf" || e == ".self" || e == ".prx" || e == ".sprx";
}

// Downloads app0 with patch0 laid over it. Finished files are recorded in .dump_files, so an interrupted dump
// continues exactly where it stopped even though decrypted executables never match their listed size.
static bool dumpGame(FtpSession& s, const std::vector<std::string>& roots, const std::string& base, Game& g) {
    struct Src { std::string remote; uint64_t size; bool over; };
    std::map<std::string, Src> files;
    std::string appDir = p2u8(u8p(base) / "app"), listPath = p2u8(u8p(base) / ".dump_files");
    g.setStage("Listing files...");
    for (auto& root : roots) {
        std::vector<std::pair<std::string, FtpEntry>> v;
        if (!s.listRecursive(root, v)) return false;
        for (auto& f : v) {
            std::string rel = f.first.substr(root.size());
            while (!rel.empty() && rel[0] == '/') rel.erase(0, 1);
            files[rel] = {f.first, f.second.size, files.count(rel) > 0};
        }
    }
    uint64_t total = 0, pkgSize = 256ull << 20;  // files take whole 64 KB blocks inside a package
    for (auto& f : files) { total += f.second.size; pkgSize += (f.second.size + 0xFFFF) / 0x10000 * 0x10000 * 65 / 64; }
    std::error_code ec; fs::create_directories(u8p(appDir), ec);

    std::map<std::string, int64_t> have;  // rel -> local size when it finished
    std::vector<uint8_t> raw;
    if (readWholeFile(listPath, raw)) for (auto& l : split(std::string(raw.begin(), raw.end()), '\n')) {
        size_t t = l.rfind('\t');
        if (t != std::string::npos) have[l.substr(0, t)] = strtoll(l.c_str() + t + 1, nullptr, 10);
    }
    auto localOf = [&](const std::string& rel) { return p2u8(u8p(appDir) / u8p(rel).make_preferred()); };
    uint64_t left = 0;
    std::vector<std::pair<const std::string, Src>*> todo;
    for (auto& f : files) {
        auto h = have.find(f.first);
        if (h != have.end() && h->second >= 0 && fileSize(localOf(f.first)) == h->second) continue;
        todo.push_back(&f); left += f.second.size;
    }
    LOGI("Dumping %s: %zu files, %s (%s still to copy)", g.titleId.c_str(), files.size(), humanSize(total).c_str(), humanSize(left).c_str());
    auto sp = fs::space(u8p(base), ec);
    if (!ec && sp.available < left + pkgSize) {
        LOGE("Not enough free space in %s: building needs about %s while it runs, %s is free.", base.c_str(), humanSize(left + pkgSize).c_str(), humanSize(sp.available).c_str());
        g.setStage("Not enough temporary space on this PC"); return false;
    }
    std::vector<XferPtr> xs;
    for (auto* f : todo) {
        auto x = s.addTransfer(XferDir::Download, localOf(f->first), f->second.remote, f->second.size, false);
        x->noResume = isExecName(f->first);
        // a leftover from an older dump may be the un-patched version of this file
        if (x->noResume || f->second.over) fs::remove(u8p(x->local), ec);
        else x->skipIfSameSize = true;
        xs.push_back(x);
    }
    FILE* done = ufopen(listPath, "ab");
    if (!done) { LOGE("Cannot write %s", listPath.c_str()); return false; }
    size_t failed = 0;
    for (size_t i = 0; i < xs.size(); i++) {
        if (i % 8 == 0 || xs[i]->size > (8u << 20)) g.setStage(strfmt("Copying game files %zu/%zu", i + 1, xs.size()));
        if (s.runTransfer(xs[i])) { fprintf(done, "%s\t%lld\n", todo[i]->first.c_str(), (long long)fileSize(xs[i]->local)); fflush(done); }
        else failed++;
        if (s.cancelFlag || s.state() == ConnState::Disconnected) { failed = 1; for (size_t k = i + 1; k < xs.size(); k++) xs[k]->state = (int)XferState::Cancelled; break; }
    }
    fclose(done);
    if (failed) { LOGE("Dump of %s is not complete - press the button again to continue", g.titleId.c_str()); return false; }
    return true;
}

void GameManager::dumpAndBuild(const GamePtr& g, bool toPs4) {
    if (building_.exchange(true)) { LOGW("A build is already running"); return; }
    auto busy = clearLater(building_);
    g->setStage("Queued");
    FpkgSettings c = cfg;
    s_.post([this, g, c, toPs4, busy](FtpSession& s) {
        std::string base = dumpDirFor(c.workDir, g);
        std::string appDir = p2u8(u8p(base) / "app");
        std::string marker = p2u8(u8p(appDir) / ".dump_ok"), temp = p2u8(u8p(base) / ".temporary");
        std::error_code ec;
        // Only a folder this mode created itself is removed at the end; an existing dump is always kept.
        bool fresh = !fs::exists(u8p(base), ec) || fs::is_empty(u8p(base), ec);
        fs::create_directories(u8p(base), ec);
        if (toPs4 && fresh) writeWholeFile(temp, "", 0);
        if (!toPs4) fs::remove(u8p(temp), ec);
        if (fileSize(marker) < 0) {
            std::vector<FtpEntry> v;
            s.withRetry("LIST", [&](FtpClient& c) { return c.list("/mnt/sandbox/pfsmnt", v); });
            bool app0 = false, patch0 = false;
            for (auto& e : v) { if (e.name == g->titleId + "-app0") app0 = true; if (e.name == g->titleId + "-patch0") patch0 = true; }
            if (!app0) {
                LOGE("%s is not running. Start the game on the PS4 (GoldHEN FTP must be on), then try again.", g->titleId.c_str());
                LOGI("While a game runs its decrypted files are mounted at /mnt/sandbox/pfsmnt/%s-app0", g->titleId.c_str());
                g->setStage("Start the game on PS4 first"); return;
            }
            std::vector<std::string> roots{"/mnt/sandbox/pfsmnt/" + g->titleId + "-app0"};
            if (patch0 && c.mergePatch) roots.push_back("/mnt/sandbox/pfsmnt/" + g->titleId + "-patch0");
            g->setStage("");
            if (!dumpGame(s, roots, base, *g)) { if (!startsWith(g->get().stage, "Not enough")) g->setStage("Copy incomplete - press again to continue"); return; }
            writeWholeFile(marker, "ok", 2);
            LOGOK("Dump of %s complete: %s", g->titleId.c_str(), appDir.c_str());
        } else {
            LOGI("Using existing dump in %s (delete the folder to dump again)", appDir.c_str());
        }
        if (buildTh_.joinable()) buildTh_.join();
        buildTh_ = std::thread([this, g, c, toPs4, busy] { if (build(g, c) && toPs4) sendToPs4(g, c, busy); });
    });
}

// Upload under a temporary name, check the size, then rename, so the PS4 never shows a half-written package.
void GameManager::sendToPs4(const GamePtr& g, FpkgSettings c, std::shared_ptr<void> busy) {
    std::string pkg = g->get().builtPkg;
    g->setStage("Waiting to copy the fPKG to the PS4");
    s_.post([g, c, pkg, busy](FtpSession& s) {
        std::string dir = trim(c.ps4Dir); while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
        if (dir.empty() || dir[0] != '/') dir = "/data/pkg";
        std::string dest = joinRemote(dir, p2u8(u8p(pkg).filename())), part = dest + ".part";
        auto fail = [&](const std::string& why) { LOGE("%s: %s. The fPKG is still on this PC: %s", g->titleId.c_str(), why.c_str(), pkg.c_str()); g->setStage("Copy to PS4 failed - use Install fPKG to retry"); };
        g->setStage("Copying the fPKG to the PS4...");
        s.withRetry("MKD", [&](FtpClient& f) { return f.simple("MKD " + dir); });
        auto x = s.addTransfer(XferDir::Upload, pkg, part, (uint64_t)std::max<int64_t>(0, fileSize(pkg)), false);
        if (!s.runTransfer(x)) return fail("upload failed (" + x->error() + ")");
        std::vector<FtpEntry> v; uint64_t got = ~0ull; bool exists = false;
        if (s.withRetry("LIST", [&](FtpClient& f) { return f.list(dir, v); }) != FtpErr::Ok) return fail("cannot check the upload");
        for (auto& e : v) { if (e.name == remoteBase(part)) got = e.size; if (e.name == remoteBase(dest)) exists = true; }
        if (got != (uint64_t)fileSize(pkg)) return fail("size on the PS4 does not match");
        if (exists) s.withRetry("DELE", [&](FtpClient& f) { return f.simple("DELE " + dest); });
        FtpErr e = s.withRetry("RNFR", [&](FtpClient& f) { FtpErr r = f.simple("RNFR " + part, 3); return r == FtpErr::Ok ? f.simple("RNTO " + dest) : r; });
        if (e != FtpErr::Ok) return fail("cannot rename " + part);
        std::string base = dumpDirFor(c.workDir, g);
        if (fileSize(p2u8(u8p(base) / ".temporary")) >= 0) {
            std::error_code ec; fs::remove_all(u8p(base), ec);
            if (ec) LOGW("Could not remove temporary files in %s: %s", base.c_str(), ec.message().c_str());
            else g->mutate([](GameInfo& i) { i.builtPkg.clear(); });
        }
        LOGOK("fPKG is on the PS4: %s. Install it from GoldHEN -> Package Installer.", dest.c_str());
        g->setStage("On the PS4: " + dest);
    });
}

void GameManager::buildOnly(const GamePtr& g) {
    if (building_) { LOGW("A build is already running"); return; }
    if (fileSize(p2u8(u8p(dumpDir(g)) / "app" / "sce_sys" / "param.sfo")) < 0) {
        LOGE("No dump found at %s\\app - use Dump + Build first, or copy a dump there.", dumpDir(g).c_str()); return;
    }
    building_ = true;
    auto busy = clearLater(building_);
    if (buildTh_.joinable()) buildTh_.join();
    FpkgSettings c = cfg;
    buildTh_ = std::thread([this, g, c, busy] { build(g, c); });
}

// ---------------- built-in tools ----------------
bool GameManager::hasBuiltinTool() {
#ifdef _WIN32
    return true;
#else
    return false;
#endif
}
// PkgTool (LibOrbisPkg) is stored inside the exe; unpack it next to the work folder.
static std::string unpackPkgTool(const std::string& workDir) {
#ifdef _WIN32
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(101), MAKEINTRESOURCEW(10));
    HGLOBAL h = r ? LoadResource(nullptr, r) : nullptr;
    const void* p = h ? LockResource(h) : nullptr;
    if (!p) return "";
    std::string dir = p2u8(u8p(workDir) / "tools"), exe = p2u8(u8p(dir) / "PkgTool.exe");
    std::error_code ec; fs::create_directories(u8p(dir), ec);
    return writeWholeFile(exe, p, SizeofResource(nullptr, r)) ? exe : "";
#else
    (void)workDir; return "";
#endif
}

// An installed update's param.sfo says "gp" (patch). A full game package must say "gd" or the PS4 rejects it.
static bool fixCategory(const std::string& path) {
    std::vector<uint8_t> d; SfoData sd;
    if (!readWholeFile(path, d) || !parseSfo(d, sd)) return false;
    if (sd.str["CATEGORY"] != "gp") return true;
    auto u32 = [&](size_t o) { uint32_t v; memcpy(&v, &d[o], 4); return v; };
    for (uint32_t i = 0, n = u32(16); i < n; i++) {
        size_t e = 20 + i * 16, kp = u32(8) + (d[e] | d[e + 1] << 8), dp = (size_t)u32(12) + u32(e + 12);
        if (kp + 9 <= d.size() && memcmp(&d[kp], "CATEGORY", 9) == 0 && dp + 2 <= d.size()) {
            d[dp + 1] = 'd';
            LOGI("Changed the package category from update to full game");
            return writeWholeFile(path, d.data(), d.size());
        }
    }
    return false;
}

static bool isElf(const std::string& p) {
    FILE* f = ufopen(p, "rb"); if (!f) return false;
    unsigned char m[4] = {0}; size_t n = fread(m, 1, 4, f); fclose(f);
    return n == 4 && m[0] == 0x7F && m[1] == 'E' && m[2] == 'L' && m[3] == 'F';
}

bool GameManager::writeGp4(const std::string& excludes, const std::string& dir, const std::string& gp4, std::string& contentId) {
    std::vector<uint8_t> sfo; SfoData sd;
    if (!readWholeFile(p2u8(u8p(dir) / "sce_sys" / "param.sfo"), sfo) || !parseSfo(sfo, sd)) { LOGE("param.sfo missing or invalid in dump"); return false; }
    contentId = sd.str["CONTENT_ID"];
    if (contentId.size() != 36) { LOGE("Bad CONTENT_ID in param.sfo: '%s'", contentId.c_str()); return false; }
    std::set<std::string> ex;
    for (auto& e : split(excludes, ';')) if (!trim(e).empty()) ex.insert(toLower(trim(e)));
    std::vector<std::pair<std::string, std::string>> files;  // targ, orig
    std::set<std::string> dirs;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(u8p(dir), ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::string rel = replaceAll(p2u8(fs::relative(it->path(), u8p(dir), ec)), "\\", "/");
        if (it->is_directory(ec)) { dirs.insert(rel); continue; }
        if (rel == ".dump_ok" || ex.count(toLower(rel))) continue;
        files.push_back({rel, p2u8(it->path())});
    }
    std::sort(files.begin(), files.end());
    std::string x;
    x += "<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"yes\"?>\n";
    x += "<psproject fmt=\"gp4\" version=\"1000\">\n  <volume>\n    <volume_type>pkg_ps4_app</volume_type>\n";
    x += "    <volume_id>PS4VOLUME</volume_id>\n    <volume_ts>2020-01-01 00:00:00</volume_ts>\n";
    x += "    <package content_id=\"" + contentId + "\" passcode=\"00000000000000000000000000000000\" storage_type=\"digital50\" app_type=\"full\" />\n";
    x += "    <chunk_info chunk_count=\"1\" scenario_count=\"1\">\n      <chunks>\n        <chunk id=\"0\" layer_no=\"0\" label=\"Chunk #0\" />\n      </chunks>\n";
    x += "      <scenarios default_id=\"0\">\n        <scenario id=\"0\" type=\"sp\" initial_chunk_count=\"1\" label=\"Scenario #0\">0</scenario>\n      </scenarios>\n    </chunk_info>\n  </volume>\n";
    x += "  <files img_no=\"0\">\n";
    for (auto& f : files) x += "    <file targ_path=\"" + xmlEsc(f.first) + "\" orig_path=\"" + xmlEsc(f.second) + "\" />\n";
    x += "  </files>\n  <rootdir>\n";
    // nested dir tree
    std::function<void(const std::string&, int)> emit = [&](const std::string& parent, int depth) {
        std::string p = parent.empty() ? "" : parent + "/";
        for (auto di = dirs.lower_bound(p); di != dirs.end() && startsWith(*di, p); ++di) {  // sorted: children are contiguous
            const std::string& d = *di;
            std::string rest = d.substr(p.size());
            if (rest.find('/') != std::string::npos) continue;
            std::string ind(4 + depth * 2, ' ');
            auto kid = dirs.lower_bound(d + "/");
            bool hasKids = kid != dirs.end() && startsWith(*kid, d + "/");
            if (!hasKids) x += ind + "<dir targ_name=\"" + xmlEsc(rest) + "\" />\n";
            else { x += ind + "<dir targ_name=\"" + xmlEsc(rest) + "\">\n"; emit(d, depth + 1); x += ind + "</dir>\n"; }
        }
    };
    emit("", 0);
    x += "  </rootdir>\n</psproject>\n";
    if (!writeWholeFile(gp4, x.data(), x.size())) { LOGE("Cannot write %s", gp4.c_str()); return false; }
    LOGOK("GP4 project written: %s (%zu files)", gp4.c_str(), files.size());
    return true;
}

bool GameManager::build(const GamePtr& g, FpkgSettings cfg) {
    std::string base = dumpDirFor(cfg.workDir, g), dir = p2u8(u8p(base) / "app");
    auto stage = [&](const std::string& s) { g->setStage(s); LOGI("[%s] %s", g->titleId.c_str(), s.c_str()); };
    if (!trim(cfg.fselfCmd).empty()) {
        stage("Fake-signing executables (fSELF)...");
        std::error_code ec; int n = 0;
        for (auto it = fs::recursive_directory_iterator(u8p(dir), ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (!it->is_regular_file(ec)) continue;
            std::string p = p2u8(it->path());
            if (!isElf(p)) continue;
            std::string tmp = p + ".fself";
            std::string cmd = replaceAll(replaceAll(cfg.fselfCmd, "{in}", p), "{out}", tmp);
            int rc = runProcess(cmd, [](const std::string& l) { LOGI("  %s", l.c_str()); });
            if (rc != 0 || fileSize(tmp) <= 0) { LOGE("fSELF failed for %s (exit %d)", p.c_str(), rc); stage("fSELF failed"); return false; }
            fs::rename(u8p(tmp), it->path(), ec);
            n++;
        }
        LOGOK("Fake-signed %d executables", n);
    } else if (toLower(p2u8(u8p(cfg.pkgTool).filename())).find("orbis-pub") == std::string::npos) {  // orbis-pub-cmd signs by itself
        stage("Fake-signing executables...");
        std::error_code ec; int n = 0;
        for (auto it = fs::recursive_directory_iterator(u8p(dir), ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            std::error_code e2;
            if (!it->is_regular_file(e2)) continue;
            std::string p = p2u8(it->path()), err;
            if (!isElf(p)) continue;
            std::vector<uint8_t> in, out;
            std::string tmp = p + ".fself";
            if (!readWholeFile(p, in)) err = "cannot read file";
            else if (makeFself(in, out, err)) {
                if (!writeWholeFile(tmp, out.data(), out.size())) err = "cannot write file (disk full?)";
                else { fs::rename(u8p(tmp), it->path(), e2); if (e2) err = e2.message(); }
            }
            if (!err.empty()) { fs::remove(u8p(tmp), e2); LOGE("Cannot sign %s: %s", p.c_str(), err.c_str()); stage("Signing failed"); return false; }
            n++;
        }
        LOGOK("Fake-signed %d executables", n);
    }
    if (!fixCategory(p2u8(u8p(dir) / "sce_sys" / "param.sfo"))) { LOGE("param.sfo missing or invalid in dump"); stage("Dump has no valid param.sfo"); return false; }
    stage("Writing GP4 project...");
    std::string gp4 = p2u8(u8p(base) / (g->titleId + ".gp4")), cid;
    if (!writeGp4(cfg.excludes, dir, gp4, cid)) { stage("GP4 failed"); return false; }
    if (trim(cfg.pkgTool).empty()) {
        cfg.pkgTool = unpackPkgTool(cfg.workDir);
        cfg.pkgCmd = FpkgSettings().pkgCmd;
        if (cfg.pkgTool.empty()) { LOGE("The built-in PKG builder is only in the Windows version."); stage("PKG builder not available"); return false; }
    } else if (fileSize(cfg.pkgTool) < 0) { LOGE("PKG tool not found: %s. Clear it in Settings to use the built-in one.", cfg.pkgTool.c_str()); stage("PKG tool not found"); return false; }
    std::string out = p2u8(u8p(base) / "pkg");
    std::error_code ec; fs::create_directories(u8p(out), ec);
    std::string cmd = replaceAll(replaceAll(replaceAll(cfg.pkgCmd, "{tool}", cfg.pkgTool), "{gp4}", gp4), "{out}", out);
    stage("Building fPKG (this can take a while)...");
    LOGI("> %s", cmd.c_str());
    uint64_t t0 = nowMs();
    int rc = runProcess(cmd, [](const std::string& l) { LOGI("  %s", l.c_str()); }, base);
    std::string newest; fs::file_time_type nt = fs::file_time_type::min();
    for (auto& e : fs::directory_iterator(u8p(out), ec)) {
        if (toLower(p2u8(e.path().extension())) != ".pkg") continue;
        std::error_code e2; auto t = e.last_write_time(e2);
        if (newest.empty() || t >= nt) { nt = t; newest = p2u8(e.path()); }
    }
    if (rc != 0 || newest.empty()) { LOGE("PKG build failed (exit %d)", rc); stage("PKG build failed"); return false; }
    g->mutate([&](GameInfo& i) { i.builtPkg = newest; });
    LOGOK("fPKG built in %.0f s: %s (%s)", (nowMs() - t0) / 1000.0, newest.c_str(), humanSize(fileSize(newest)).c_str());
    stage("fPKG ready - Install it");
    return true;
}

// ---------------- install ----------------
void GameManager::installViaFtp(const std::string& pkg) {
    std::string name = p2u8(u8p(pkg).filename());
    s_.remoteMkdir("/data/pkg");
    s_.queueUpload(pkg, "/data/pkg/" + name, false);
    s_.post([name](FtpSession&) {
        LOGOK("Upload of %s queued to /data/pkg. When done: PS4 -> GoldHEN menu -> Package Installer -> /data/pkg -> %s", name.c_str(), name.c_str());
    });
}

void GameManager::installRpi(const std::string& pkg, const std::string& ps4Ip) {
    if (rpiTh_.joinable()) rpiTh_.join();
    FpkgSettings cfg = this->cfg;
    rpiTh_ = std::thread([this, pkg, ps4Ip, cfg] {
        auto st = [&](const std::string& s) { std::lock_guard<std::mutex> g(m_); rpiStatus_ = s; };
        rpiProg_ = 0;
        if (!http_) http_.reset(new HttpFileServer);
        if (http_->port() != cfg.httpPort) { http_->stop(); if (!http_->start(cfg.httpPort)) { st("HTTP server failed to start"); LOGE("Cannot listen on port %d (in use / firewall?)", cfg.httpPort); return; } }
        std::string pc = trim(cfg.pcIp).empty() ? localIpFor(ps4Ip) : trim(cfg.pcIp);
        std::string url = "http://" + pc + ":" + std::to_string(cfg.httpPort) + http_->publish(pkg);
        LOGI("Serving %s at %s", pkg.c_str(), url.c_str());
        std::string body = "{\"type\":\"direct\",\"packages\":[\"" + url + "\"]}", resp;
        st("Sending install request...");
        int code = httpPost(ps4Ip, cfg.rpiPort, "/api/install", body, resp);
        LOGI("RPI reply (%d): %s", code, trim(resp).c_str());
        if (code < 0) { st("Cannot reach Remote Package Installer on PS4:" + std::to_string(cfg.rpiPort)); LOGE("Open 'Remote Package Installer' on the PS4 first (port %d).", cfg.rpiPort); return; }
        if (jsonGet(resp, "status") != "success") { st("Install refused: " + trim(resp)); return; }
        uint64_t task = jsonNum(resp, "task_id");
        st("Installing... (task " + std::to_string(task) + ")");
        uint64_t start = nowMs();
        while (nowMs() - start < 6ull * 3600 * 1000) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            std::string pr;
            int c = httpPost(ps4Ip, cfg.rpiPort, "/api/get_task_progress", "{\"task_id\":" + std::to_string(task) + "}", pr);
            if (c < 0) { st("Lost contact with PS4 installer (install may continue on console)"); return; }
            if (jsonGet(pr, "status") != "success") { st("Progress error: " + trim(pr)); return; }
            uint64_t len = jsonNum(pr, "length_total"), done = jsonNum(pr, "transferred_total");
            if (!len) { len = jsonNum(pr, "length"); done = jsonNum(pr, "transferred"); }
            uint64_t err = jsonNum(pr, "error");
            if (err) { st(strfmt("PS4 reported error 0x%llX", (unsigned long long)err)); LOGE("Install error 0x%llX", (unsigned long long)err); return; }
            rpiProg_ = len ? (float)done / (float)len : 0.f;
            st(strfmt("Installing %s / %s", humanSize(done).c_str(), humanSize(len).c_str()));
            if (len && done >= len) { rpiProg_ = 1; st("Install complete"); LOGOK("PS4 finished installing %s", p2u8(u8p(pkg).filename()).c_str()); return; }
        }
    });
}

// ---------------- HTTP file server ----------------
HttpFileServer::~HttpFileServer() { stop(); }

bool HttpFileServer::start(int port) {
    netInit();
    sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == BAD_SOCK) return false;
    int one = 1; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof one);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port); a.sin_addr.s_addr = INADDR_ANY;
    if (bind(s, (sockaddr*)&a, sizeof a) != 0 || listen(s, 16) != 0) { Socket tmp(s); return false; }
    ls_ = (uintptr_t)s; port_ = port; run_ = true;
    th_ = std::thread(&HttpFileServer::loop, this);
    LOGOK("HTTP package server listening on port %d", port);
    return true;
}
void HttpFileServer::stop() {
    run_ = false;
    if (th_.joinable()) th_.join();
    if (ls_ != (uintptr_t)~0) { Socket tmp((sock_t)ls_); ls_ = (uintptr_t)~0; }
    port_ = 0;
}
std::string HttpFileServer::publish(const std::string& local) {
    std::lock_guard<std::mutex> g(m_);
    std::string name;
    for (char c : p2u8(u8p(local).filename())) name += (isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_') ? c : '_';
    std::string p = "/pkg/" + std::to_string(next_++) + "/" + name;
    files_[p] = local;
    return p;
}
void HttpFileServer::loop() {
    while (run_) {
        fd_set fs; FD_ZERO(&fs); FD_SET((sock_t)ls_, &fs);
        timeval tv{0, 200000};
        if (select((int)ls_ + 1, &fs, nullptr, nullptr, &tv) <= 0) continue;
        sock_t c = accept((sock_t)ls_, nullptr, nullptr);
        if (c == BAD_SOCK) continue;
        std::thread([this, c] { handle((uintptr_t)c); }).detach();
    }
}
void HttpFileServer::handle(uintptr_t raw) {
    Socket s((sock_t)raw);
    s.setBuffers(4 << 20);
    std::string buf;
    while (run_) {
        size_t he;
        while ((he = buf.find("\r\n\r\n")) == std::string::npos) {
            char b[4096]; int n = s.recvSome(b, sizeof b, 60000);
            if (n <= 0 || buf.size() > 65536) return;
            buf.append(b, n);
        }
        std::string head = buf.substr(0, he); buf.erase(0, he + 4);
        auto lines = split(head, '\n');
        auto req = split(trim(lines[0]), ' ');
        if (req.size() < 2) return;
        std::string method = req[0], path = req[1];
        bool keep = true; std::string range;
        for (size_t i = 1; i < lines.size(); i++) {
            std::string l = trim(lines[i]), ll = toLower(l);
            if (startsWith(ll, "range:")) range = trim(l.substr(6));
            if (startsWith(ll, "connection:") && ll.find("close") != std::string::npos) keep = false;
        }
        std::string local;
        { std::lock_guard<std::mutex> g(m_); auto it = files_.find(path); if (it != files_.end()) local = it->second; }
        int64_t size = local.empty() ? -1 : fileSize(local);
        if (size < 0) { std::string r = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n"; s.sendAll(r.data(), r.size(), 10000); return; }
        uint64_t from = 0, to = (uint64_t)size - 1; bool partial = false;
        if (startsWith(toLower(range), "bytes=")) {
            std::string r = range.substr(6); size_t d = r.find('-');
            if (d != std::string::npos) {
                std::string a = r.substr(0, d), b = r.substr(d + 1);
                if (!a.empty()) from = strtoull(a.c_str(), nullptr, 10);
                if (!b.empty()) to = std::min<uint64_t>(strtoull(b.c_str(), nullptr, 10), (uint64_t)size - 1);
                if (a.empty() && !b.empty()) { from = (uint64_t)size - std::min<uint64_t>(strtoull(b.c_str(), nullptr, 10), size); to = size - 1; }
                partial = true;
            }
        }
        if (from > to || from >= (uint64_t)size) {
            std::string r = strfmt("HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */%lld\r\nContent-Length: 0\r\n\r\n", (long long)size);
            s.sendAll(r.data(), r.size(), 10000); return;
        }
        uint64_t len = to - from + 1;
        std::string h = partial ? "HTTP/1.1 206 Partial Content\r\n" : "HTTP/1.1 200 OK\r\n";
        h += "Content-Type: application/octet-stream\r\nAccept-Ranges: bytes\r\n";
        h += strfmt("Content-Length: %llu\r\n", (unsigned long long)len);
        if (partial) h += strfmt("Content-Range: bytes %llu-%llu/%lld\r\n", (unsigned long long)from, (unsigned long long)to, (long long)size);
        h += keep ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n";
        if (!s.sendAll(h.data(), h.size(), 30000)) return;
        if (method == "HEAD") { if (!keep) return; continue; }
        FILE* f = ufopen(local, "rb");
        if (!f || !fileSeek64(f, from)) { if (f) fclose(f); return; }
        std::vector<char> b(1 << 20);
        while (len && run_) {
            size_t n = fread(b.data(), 1, (size_t)std::min<uint64_t>(b.size(), len), f);
            if (n == 0 || !s.sendAll(b.data(), n, 60000)) { fclose(f); return; }
            len -= n;
        }
        fclose(f);
        if (!keep) return;
    }
}

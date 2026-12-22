#include <cstdarg>
// PS4 FTP Studio - FileZilla-style FTP client for PS4 (GoldHEN / payload FTP), with
// Games -> fPKG builder/installer and a live memory editor over ps4debug.
#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_sdlrenderer2.h"
#include <SDL.h>

#include "cheats.h"
#include "games.h"
#include "ps4debug.h"
#include "scanner.h"
#include "session.h"
#include "util.h"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <map>
#include <set>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"

static SDL_Renderer* g_ren = nullptr;

// ============================================================ settings
struct AppCfg {
    FtpConfig ftp;
    std::string localDir;
    int dbgPort = 744;
    int dbgConns = 20;  // parallel ps4debug connections for memory searches
    int payloadPort = 9090;
    std::string lastPayload;
    float uiScale = 1.0f, textScale = 1.0f;
    std::string ps4debugPath;
    bool autoLoadDbg = true;
};
static std::string iniPath() { return p2u8(u8p(exeDir()) / "ps4ftpstudio.ini"); }
static void loadCfg(AppCfg& c, FpkgSettings& f) {
    std::vector<uint8_t> d;
    if (!readWholeFile(iniPath(), d)) return;
    std::string s(d.begin(), d.end());
    for (auto& line : split(s, '\n')) {
        size_t eq = line.find('='); if (eq == std::string::npos) continue;
        std::string k = trim(line.substr(0, eq)), v = line.substr(eq + 1);
        if (!v.empty() && v.back() == '\r') v.pop_back();
        if (k == "host") c.ftp.host = v; else if (k == "port") c.ftp.port = atoi(v.c_str());
        else if (k == "user") c.ftp.user = v; else if (k == "pass") c.ftp.pass = v;
        else if (k == "timeout") c.ftp.timeoutMs = atoi(v.c_str());
        else if (k == "forceip") c.ftp.forceControlIp = v == "1";
        else if (k == "keepalive") c.ftp.keepaliveSec = atoi(v.c_str());
        else if (k == "retries") c.ftp.maxRetries = atoi(v.c_str());
        else if (k == "localdir") c.localDir = v;
        else if (k == "dbgport") c.dbgPort = atoi(v.c_str());
        else if (k == "dbgconns") c.dbgConns = atoi(v.c_str());
        else if (k == "payloadport") c.payloadPort = atoi(v.c_str());
        else if (k == "lastpayload") c.lastPayload = v;
        else if (k == "uiscale") c.uiScale = (float)atof(v.c_str());
        else if (k == "textscale") c.textScale = (float)atof(v.c_str());
        else if (k == "ps4debug") c.ps4debugPath = v; else if (k == "autoloaddbg") c.autoLoadDbg = v == "1";
        else if (k == "workdir") f.workDir = v; else if (k == "pkgtool") f.pkgTool = v;
        else if (k == "pkgcmd") f.pkgCmd = v; else if (k == "fselfcmd") f.fselfCmd = v;
        else if (k == "excludes") f.excludes = v; else if (k == "mergepatch") f.mergePatch = v == "1";
        else if (k == "httpport") f.httpPort = atoi(v.c_str()); else if (k == "rpiport") f.rpiPort = atoi(v.c_str());
        else if (k == "pcip") f.pcIp = v; else if (k == "ps4dir") f.ps4Dir = v;
    }
}
static void saveCfg(const AppCfg& c, const FpkgSettings& f) {
    std::string s;
    auto kv = [&](const char* k, const std::string& v) { s += k; s += "="; s += v; s += "\n"; };
    kv("host", c.ftp.host); kv("port", std::to_string(c.ftp.port)); kv("user", c.ftp.user); kv("pass", c.ftp.pass);
    kv("timeout", std::to_string(c.ftp.timeoutMs)); kv("forceip", c.ftp.forceControlIp ? "1" : "0");
    kv("keepalive", std::to_string(c.ftp.keepaliveSec)); kv("retries", std::to_string(c.ftp.maxRetries));
    kv("localdir", c.localDir); kv("dbgport", std::to_string(c.dbgPort)); kv("dbgconns", std::to_string(c.dbgConns)); kv("payloadport", std::to_string(c.payloadPort));
    kv("lastpayload", c.lastPayload); kv("uiscale", strfmt("%.2f", c.uiScale)); kv("ps4debug", c.ps4debugPath); kv("textscale", strfmt("%.2f", c.textScale)); kv("autoloaddbg", c.autoLoadDbg ? "1" : "0");
    kv("workdir", f.workDir); kv("pkgtool", f.pkgTool); kv("pkgcmd", f.pkgCmd); kv("fselfcmd", f.fselfCmd);
    kv("excludes", f.excludes); kv("mergepatch", f.mergePatch ? "1" : "0"); kv("httpport", std::to_string(f.httpPort));
    kv("rpiport", std::to_string(f.rpiPort)); kv("pcip", f.pcIp); kv("ps4dir", f.ps4Dir);
    writeWholeFile(iniPath(), s.data(), s.size());
}

// ImGui text input bound to std::string
static int strCb(ImGuiInputTextCallbackData* d) {
    if (d->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* s = (std::string*)d->UserData; s->resize(d->BufTextLen); d->Buf = &(*s)[0];
    }
    return 0;
}
static bool InputStr(const char* label, std::string* s, ImGuiInputTextFlags fl = 0) {
    return ImGui::InputText(label, &(*s)[0], s->capacity() + 1, fl | ImGuiInputTextFlags_CallbackResize, strCb, s);
}
static void Help(const char* t) { ImGui::SameLine(); ImGui::TextDisabled("(?)"); if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", t); }

// ============================================================ app state
struct LocalEntry { std::string name; bool isDir; uint64_t size; };

struct App {
    AppCfg cfg;
    FtpSession ftp;
    GameManager games{ftp};
    Ps4Debug dbg;
    Scanner scan{dbg};

    // files tab
    std::string remotePathEdit = "/";
    std::vector<FtpEntry> remote; std::string remotePath; uint64_t remoteVer = ~0ull;
    std::set<std::string> remoteSel;
    std::vector<LocalEntry> local; std::set<std::string> localSel; bool localDirty = true;
    std::string localPathEdit;
    std::string renameFrom, renameTo, mkdirName, rawCmd;
    bool autoScrollLog = true;

    // memory tab
    std::vector<ProcInfo> procs; int pid = -1; std::string procName;
    std::vector<MemRegion> maps;
    std::string dbgVersion;
    int vtype = 2, cmpFirst = 0, cmpNext = 0;
    std::string val1, val2;
    bool aligned = true, onlyWritable = true, hexView = false;
    struct Cheat { std::string desc; uint64_t addr; ValType t; int len; bool freeze = false; std::vector<uint8_t> freezeVal; std::vector<uint8_t> live; std::string edit; };
    std::vector<Cheat> cheats;
    std::mutex liveM;
    std::map<uint64_t, std::vector<uint8_t>> liveVals;  // result address -> current bytes
    std::vector<uint64_t> visibleAddrs;
    std::thread liveTh; std::atomic<bool> liveRun{false};
    std::string hexAddr = "0x0"; std::vector<uint8_t> hexData; uint64_t hexBase = 0; std::string hexWrite;
    std::string addAddr;
    std::atomic<uint64_t> hexReq{0}; std::atomic<bool> hexOn{false}; std::string hexErr;
    std::atomic<int> livePid{-1};
    std::string gameTitleId, regionFilter;
    struct DbgResult { bool ready = false; std::vector<ProcInfo> procs; std::map<int, ProcDetails> details; int pid = -1; std::string procName, titleId, version; std::vector<MemRegion> maps; };
    std::mutex dbgM; DbgResult dbgPending; std::string dbgStatus;
    std::thread dbgTh; std::atomic<bool> dbgBusy{false};
    bool gotoMemTab = false;
    int memSub = -1, findKind = 0, findNum = 0, addType = 2;
    std::string findName = "Money", findVal;
    std::atomic<uint64_t> hexSel{0};
    std::map<int, ProcDetails> procDetail;  // pid -> title id / path (from ps4debug)
    // PS4 finder
    std::mutex findM; std::vector<std::string> foundHosts; std::atomic<bool> finding{false};
    uint64_t lastNpPoll = 0;

    // cheats tab
    CheatUploader cheatUp;
    std::string cheatFilter;
    bool cheatsTabOpen = false, cheatChoicesOnly = false;

    // payload tab
    std::string payloadStatus;

    // install
    std::string installPkg;
};

// ============================================================ helpers
static void loadLocal(App& a) {
    a.local.clear(); a.localSel.clear();
    std::error_code ec;
    if (a.cfg.localDir.empty()) {
#ifdef __ANDROID__
        a.cfg.localDir = fs::is_directory("/storage/emulated/0/Download", ec) ? "/storage/emulated/0/Download" : exeDir();
#else
        a.cfg.localDir = p2u8(fs::current_path(ec));
#endif
    }
    for (auto& e : fs::directory_iterator(u8p(a.cfg.localDir), fs::directory_options::skip_permission_denied, ec)) {
        std::error_code e2;
        LocalEntry le{p2u8(e.path().filename()), e.is_directory(e2), 0};
        if (!le.isDir) le.size = e.file_size(e2);
        a.local.push_back(le);
    }
    if (ec) LOGE("Cannot read %s: %s", a.cfg.localDir.c_str(), ec.message().c_str());
    std::sort(a.local.begin(), a.local.end(), [](const LocalEntry& x, const LocalEntry& y) {
        if (x.isDir != y.isDir) return x.isDir; return toLower(x.name) < toLower(y.name);
    });
    a.localPathEdit = a.cfg.localDir;
    a.localDirty = false;
}

static ImVec4 stateColor(ConnState s) {
    switch (s) {
        case ConnState::Connected: return ImVec4(0.3f, 0.9f, 0.3f, 1);
        case ConnState::Connecting: case ConnState::Reconnecting: return ImVec4(1.0f, 0.8f, 0.2f, 1);
        default: return ImVec4(0.9f, 0.3f, 0.3f, 1);
    }
}
static const char* stateName(ConnState s) {
    switch (s) {
        case ConnState::Connected: return "Connected";
        case ConnState::Connecting: return "Connecting";
        case ConnState::Reconnecting: return "Reconnecting";
        default: return "Disconnected";
    }
}

// ============================================================ top bar
static void dbgJob(App& a, int wantPid);
// Scan the PC's /24 for PS4 services. ~254 hosts x 3 ports, 48 threads, 400 ms connect timeout.
static void findPs4(App& a) {
    if (a.finding.exchange(true)) return;
    { std::lock_guard<std::mutex> l(a.findM); a.foundHosts.clear(); }
    std::string seed = a.cfg.ftp.host.empty() ? "192.168.1.1" : a.cfg.ftp.host;
    std::thread([&a, seed] {
        std::string me = localIpFor(seed);
        if (me.empty()) me = seed;
        auto dot = me.rfind('.');
        std::string pre = me.substr(0, dot + 1);
        LOGI("Searching %s0/24 for a PS4...", pre.c_str());
        std::atomic<int> next{1};
        std::vector<std::thread> w;
        for (int t = 0; t < 48; t++) w.emplace_back([&] {
            for (int i; (i = next++) < 255;) {
                std::string ip = pre + std::to_string(i);
                if (ip == me) continue;
                std::string ports;
                for (int p : {2121, 1337, 744}) { Socket s; if (s.connect(ip, p, 400, nullptr)) ports += (ports.empty() ? "" : ",") + std::to_string(p); }
                if (!ports.empty()) {
                    std::lock_guard<std::mutex> l(a.findM); a.foundHosts.push_back(ip + " (" + ports + ")");
                    LOGOK("Found PS4 service at %s ports %s", ip.c_str(), ports.c_str());
                }
            }
        });
        for (auto& t : w) t.join();
        { std::lock_guard<std::mutex> l(a.findM); if (a.foundHosts.empty()) LOGW("No PS4 found on %s0/24 - is FTP enabled in GoldHEN?", pre.c_str()); }
        a.finding = false;
    }).detach();
}

static void drawTopBar(App& a) {
    auto& c = a.cfg.ftp;
    ImGui::SetNextItemWidth(140 * a.cfg.uiScale); InputStr("Host", &c.host);
    ImGui::SameLine(); ImGui::SetNextItemWidth(70 * a.cfg.uiScale); ImGui::InputInt("Port", &c.port, 0);
    ImGui::SameLine(); ImGui::SetNextItemWidth(100 * a.cfg.uiScale); InputStr("User", &c.user);
    ImGui::SameLine(); ImGui::SetNextItemWidth(90 * a.cfg.uiScale); InputStr("Pass", &c.pass, ImGuiInputTextFlags_Password);
    ImGui::SameLine();
    ConnState st = a.ftp.state();
    if (st == ConnState::Disconnected) {
        if (ImGui::Button("Connect")) { saveCfg(a.cfg, a.games.cfg); a.ftp.connect(c); }
    } else if (ImGui::Button("Disconnect")) a.ftp.disconnect();
    ImGui::SameLine();
    if (ImGui::Button("2121")) c.port = 2121; if (ImGui::IsItemHovered()) ImGui::SetTooltip("GoldHEN FTP");
    ImGui::SameLine();
    if (ImGui::Button("1337")) c.port = 1337; if (ImGui::IsItemHovered()) ImGui::SetTooltip("ftps4 payload (bin/elf)");
    ImGui::SameLine();
    ImGui::TextColored(stateColor(st), "  %s", stateName(st));
    {   // live text size
        float bw = ImGui::CalcTextSize("A-").x + ImGui::GetStyle().FramePadding.x * 2;
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - bw * 2 - 70 * a.cfg.uiScale);
        ImGui::TextDisabled("Text"); ImGui::SameLine();
        if (ImGui::Button("A-")) a.cfg.textScale = std::max(0.8f, a.cfg.textScale - 0.1f);
        ImGui::SameLine(); if (ImGui::Button("A+")) a.cfg.textScale = std::min(2.0f, a.cfg.textScale + 0.1f);
    }
    if (a.ftp.busy) { ImGui::SameLine(); std::string w = a.ftp.busyWhat(); ImGui::TextDisabled("| %s", w.c_str()); }

    // ---- second row: find PS4 on the LAN + what game is running
    ImGui::BeginDisabled(a.finding);
    if (ImGui::Button(a.finding ? "Searching LAN..." : "Find PS4")) findPs4(a);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Scan your local network for a PS4 with FTP (2121/1337) or ps4debug (744) open.");
    {
        std::vector<std::string> hosts; { std::lock_guard<std::mutex> l(a.findM); hosts = a.foundHosts; }
        for (auto& h : hosts) {
            ImGui::SameLine();
            if (ImGui::SmallButton(h.c_str())) {
                auto ip = h.substr(0, h.find(' '));
                c.host = ip;
                if (h.find("2121") != std::string::npos) c.port = 2121; else if (h.find("1337") != std::string::npos) c.port = 1337;
            }
        }
    }
    bool conn = st == ConnState::Connected;
    if (conn && nowMs() - a.lastNpPoll > 15000 && a.ftp.pendingTasks() == 0 && !a.ftp.busy) { a.lastNpPoll = nowMs(); a.games.pollNowPlaying(); }
    NowPlaying np = a.games.nowPlaying();
    ImGui::SameLine(); ImGui::TextDisabled("|");
    ImGui::SameLine();
    if (np.valid) {
        ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.4f, 1), "Now playing: %s  [%s%s%s]", np.title.c_str(), np.titleId.c_str(), np.version.empty() ? "" : " v", np.version.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Open live memory")) { a.gotoMemTab = true; if (a.pid < 0 && !a.dbgBusy) dbgJob(a, -1); }
        ImGui::SameLine();
        if (ImGui::SmallButton("Browse game files")) a.ftp.requestList("/mnt/sandbox/pfsmnt/" + np.titleId + "-app0");
    } else {
        ImGui::TextDisabled(conn ? "No game running (checked every 15 s)" : "Connect to see which game is running");
        if (conn) { ImGui::SameLine(); if (ImGui::SmallButton("Check now")) { a.lastNpPoll = nowMs(); a.games.pollNowPlaying(); } }
    }
}

// ============================================================ files tab
static void drawRemote(App& a, float h) {
    std::string p;
    if (a.ftp.listingSnapshot(p, a.remote, a.remoteVer)) { a.remotePath = p; a.remotePathEdit = p; a.remoteSel.clear(); }
    bool conn = a.ftp.state() == ConnState::Connected;
    ImGui::BeginChild("remote", ImVec2(0, h), true);
    ImGui::TextColored(ImVec4(0.5f, 0.8f, 1, 1), "PS4");
    ImGui::SameLine();
    if (ImGui::ArrowButton("##rup", ImGuiDir_Up)) a.ftp.requestList(remoteParent(a.remotePath));
    ImGui::SameLine();
    if (ImGui::Button("Refresh##r")) a.ftp.requestList(a.remotePath);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1);
    if (InputStr("##rpath", &a.remotePathEdit, ImGuiInputTextFlags_EnterReturnsTrue)) a.ftp.requestList(a.remotePathEdit);
    // quick bookmarks
    const char* marks[] = {"/", "/data", "/user/app", "/user/patch", "/mnt/usb0", "/data/pkg", "/user/data/GoldHEN", "/mnt/sandbox/pfsmnt", "/user/home"};
    for (int i = 0; i < 9; i++) { if (i) ImGui::SameLine(); if (ImGui::SmallButton(marks[i])) a.ftp.requestList(marks[i]); }

    if (ImGui::BeginTable("rt", 4, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 90 * a.cfg.uiScale);
        ImGui::TableSetupColumn("Date", ImGuiTableColumnFlags_WidthFixed, 100 * a.cfg.uiScale);
        ImGui::TableSetupColumn("Perms", ImGuiTableColumnFlags_WidthFixed, 80 * a.cfg.uiScale);
        ImGui::TableHeadersRow();
        std::string navTo;
        for (auto& e : a.remote) {
            ImGui::TableNextRow(); ImGui::TableNextColumn();
            bool sel = a.remoteSel.count(e.name) > 0;
            std::string lbl = (e.isDir ? "[D] " : e.isLink ? "[L] " : "    ") + e.name;
            if (ImGui::Selectable(lbl.c_str(), sel, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
                if (!ImGui::GetIO().KeyCtrl) a.remoteSel.clear();
                if (sel && ImGui::GetIO().KeyCtrl) a.remoteSel.erase(e.name); else a.remoteSel.insert(e.name);
                if (ImGui::IsMouseDoubleClicked(0)) {
                    if (e.isDir || e.isLink) navTo = joinRemote(a.remotePath, e.name);
                    else a.ftp.queueDownload(joinRemote(a.remotePath, e.name), p2u8(u8p(a.cfg.localDir) / u8p(e.name)), false, e.size);
                }
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && !sel) { a.remoteSel.clear(); a.remoteSel.insert(e.name); }
            if (ImGui::BeginDragDropSource()) {
                ImGui::SetDragDropPayload("REMOTE", "x", 1);
                ImGui::Text("Download %zu item(s)", a.remoteSel.size());
                ImGui::EndDragDropSource();
            }
            ImGui::TableNextColumn(); if (!e.isDir) ImGui::TextUnformatted(humanSize(e.size).c_str());
            ImGui::TableNextColumn(); ImGui::TextUnformatted(e.date.c_str());
            ImGui::TableNextColumn(); ImGui::TextDisabled("%s", e.perms.c_str());
        }
        ImGui::EndTable();
        if (!navTo.empty()) a.ftp.requestList(navTo);
    }
    if (ImGui::BeginDragDropTarget()) {
        if (ImGui::AcceptDragDropPayload("LOCAL")) {
            for (auto& le : a.local) if (a.localSel.count(le.name))
                a.ftp.queueUpload(p2u8(u8p(a.cfg.localDir) / u8p(le.name)), joinRemote(a.remotePath, le.name), le.isDir);
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopupContextWindow("rctx")) {
        if (ImGui::MenuItem("Download", nullptr, false, conn && !a.remoteSel.empty()))
            for (auto& e : a.remote) if (a.remoteSel.count(e.name))
                a.ftp.queueDownload(joinRemote(a.remotePath, e.name), p2u8(u8p(a.cfg.localDir) / u8p(e.name)), e.isDir || e.isLink, e.size);
        if (ImGui::MenuItem("Rename", nullptr, false, conn && a.remoteSel.size() == 1)) { a.renameFrom = *a.remoteSel.begin(); a.renameTo = a.renameFrom; ImGui::CloseCurrentPopup(); ImGui::OpenPopup("##dummy"); }
        if (ImGui::MenuItem("Delete", nullptr, false, conn && !a.remoteSel.empty()))
            for (auto& e : a.remote) if (a.remoteSel.count(e.name)) a.ftp.remoteDelete(joinRemote(a.remotePath, e.name), e.isDir);
        if (ImGui::MenuItem("New folder", nullptr, false, conn)) a.mkdirName = "New folder";
        if (ImGui::MenuItem("Copy path", nullptr, false, a.remoteSel.size() == 1)) ImGui::SetClipboardText(joinRemote(a.remotePath, *a.remoteSel.begin()).c_str());
        if (ImGui::MenuItem("Refresh")) a.ftp.requestList(a.remotePath);
        ImGui::EndPopup();
    }
    ImGui::EndChild();
    if (!a.renameFrom.empty()) ImGui::OpenPopup("Rename");
    if (ImGui::BeginPopupModal("Rename", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Rename %s to:", a.renameFrom.c_str());
        ImGui::SetNextItemWidth(350); bool go = InputStr("##rn", &a.renameTo, ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::Button("OK") || go) { a.ftp.remoteRename(joinRemote(a.remotePath, a.renameFrom), joinRemote(a.remotePath, a.renameTo)); a.renameFrom.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::SameLine(); if (ImGui::Button("Cancel")) { a.renameFrom.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
    if (!a.mkdirName.empty()) ImGui::OpenPopup("New folder");
    if (ImGui::BeginPopupModal("New folder", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::SetNextItemWidth(350); bool go = InputStr("##mk", &a.mkdirName, ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::Button("Create") || go) { a.ftp.remoteMkdir(joinRemote(a.remotePath, a.mkdirName)); a.mkdirName.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::SameLine(); if (ImGui::Button("Cancel")) { a.mkdirName.clear(); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
}

static void drawLocal(App& a, float h) {
    if (a.localDirty) loadLocal(a);
    ImGui::BeginChild("local", ImVec2(0, h), true);
    ImGui::TextColored(ImVec4(0.6f, 1, 0.6f, 1), "PC");
    ImGui::SameLine();
    if (ImGui::ArrowButton("##lup", ImGuiDir_Up)) { auto p = u8p(a.cfg.localDir).parent_path(); a.cfg.localDir = p2u8(p); a.localDirty = true; }
    ImGui::SameLine(); if (ImGui::Button("Refresh##l")) a.localDirty = true;
    ImGui::SameLine(); if (ImGui::Button("Drives")) ImGui::OpenPopup("drv");
    if (ImGui::BeginPopup("drv")) { for (auto& d : listDrives()) if (ImGui::MenuItem(d.c_str())) { a.cfg.localDir = d; a.localDirty = true; } ImGui::EndPopup(); }
    ImGui::SameLine(); ImGui::SetNextItemWidth(-1);
    if (InputStr("##lpath", &a.localPathEdit, ImGuiInputTextFlags_EnterReturnsTrue)) { a.cfg.localDir = a.localPathEdit; a.localDirty = true; }
    ImGui::Dummy(ImVec2(0, ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.y));
    if (ImGui::BeginTable("lt", 2, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 90 * a.cfg.uiScale);
        ImGui::TableHeadersRow();
        std::string nav;
        for (auto& e : a.local) {
            ImGui::TableNextRow(); ImGui::TableNextColumn();
            bool sel = a.localSel.count(e.name) > 0;
            std::string lbl = (e.isDir ? "[D] " : "    ") + e.name;
            if (ImGui::Selectable(lbl.c_str(), sel, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
                if (!ImGui::GetIO().KeyCtrl) a.localSel.clear();
                if (sel && ImGui::GetIO().KeyCtrl) a.localSel.erase(e.name); else a.localSel.insert(e.name);
                if (ImGui::IsMouseDoubleClicked(0)) {
                    if (e.isDir) nav = p2u8(u8p(a.cfg.localDir) / u8p(e.name));
                    else if (a.ftp.state() == ConnState::Connected)
                        a.ftp.queueUpload(p2u8(u8p(a.cfg.localDir) / u8p(e.name)), joinRemote(a.remotePath, e.name), false);
                }
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && !sel) { a.localSel.clear(); a.localSel.insert(e.name); }
            if (ImGui::BeginDragDropSource()) {
                ImGui::SetDragDropPayload("LOCAL", "x", 1);
                ImGui::Text("Upload %zu item(s)", a.localSel.size());
                ImGui::EndDragDropSource();
            }
            ImGui::TableNextColumn(); if (!e.isDir) ImGui::TextUnformatted(humanSize(e.size).c_str());
        }
        ImGui::EndTable();
        if (!nav.empty()) { a.cfg.localDir = nav; a.localDirty = true; }
    }
    if (ImGui::BeginDragDropTarget()) {
        if (ImGui::AcceptDragDropPayload("REMOTE")) {
            for (auto& e : a.remote) if (a.remoteSel.count(e.name))
                a.ftp.queueDownload(joinRemote(a.remotePath, e.name), p2u8(u8p(a.cfg.localDir) / u8p(e.name)), e.isDir || e.isLink, e.size);
            a.ftp.post([&a](FtpSession&) { a.localDirty = true; });
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopupContextWindow("lctx")) {
        bool conn = a.ftp.state() == ConnState::Connected;
        if (ImGui::MenuItem("Upload", nullptr, false, conn && !a.localSel.empty()))
            for (auto& e : a.local) if (a.localSel.count(e.name))
                a.ftp.queueUpload(p2u8(u8p(a.cfg.localDir) / u8p(e.name)), joinRemote(a.remotePath, e.name), e.isDir);
        if (ImGui::MenuItem("Open in Explorer")) openInExplorer(a.cfg.localDir);
        if (ImGui::MenuItem("Refresh")) a.localDirty = true;
        ImGui::EndPopup();
    }
    ImGui::EndChild();
}

static void drawQueue(App& a) {
    auto xs = a.ftp.transfers();
    int active = 0, queued = 0, failed = 0, done = 0;
    for (auto& x : xs) { int s = x->state; if (s == (int)XferState::Active) active++; else if (s == (int)XferState::Queued) queued++; else if (s == (int)XferState::Failed) failed++; else done++; }
    ImGui::Text("Queue: %d active, %d queued, %d failed, %d finished", active, queued, failed, done);
    ImGui::SameLine(); if (ImGui::SmallButton("Clear finished")) a.ftp.clearFinished();
    ImGui::SameLine(); if (ImGui::SmallButton("Cancel all")) a.ftp.cancelAll();
    ImGui::SameLine(); if (ImGui::SmallButton("Retry failed")) a.ftp.retryFailed();
    if (ImGui::BeginTable("q", 5, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable, ImVec2(0, -1))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Dir", ImGuiTableColumnFlags_WidthFixed, 40 * a.cfg.uiScale);
        ImGui::TableSetupColumn("Progress", ImGuiTableColumnFlags_WidthFixed, 220 * a.cfg.uiScale);
        ImGui::TableSetupColumn("Speed", ImGuiTableColumnFlags_WidthFixed, 90 * a.cfg.uiScale);
        ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        // show active/queued/failed first, then most recent finished
        std::vector<XferPtr> by[4];
        for (auto& x : xs) { int s = x->state; by[s == (int)XferState::Active ? 0 : s == (int)XferState::Failed ? 1 : s == (int)XferState::Queued ? 2 : 3].push_back(std::move(x)); }
        xs.clear(); for (auto& b : by) xs.insert(xs.end(), std::make_move_iterator(b.begin()), std::make_move_iterator(b.end()));
        ImGuiListClipper clip; clip.Begin((int)xs.size());
        while (clip.Step()) for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++) {
            auto& x = xs[i];
            ImGui::TableNextRow(); ImGui::TableNextColumn();
            ImGui::TextUnformatted(remoteBase(x->remote).c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", x->remote.c_str(), x->local.c_str());
            ImGui::TableNextColumn(); ImGui::TextUnformatted(x->dir == XferDir::Download ? "<<" : ">>");
            ImGui::TableNextColumn();
            uint64_t sz = x->size, dn = x->done;
            ImGui::ProgressBar(sz ? (float)((double)dn / (double)sz) : 0.f, ImVec2(-1, 0), strfmt("%s / %s", humanSize(dn).c_str(), humanSize(sz).c_str()).c_str());
            ImGui::TableNextColumn();
            if (x->state == (int)XferState::Active) ImGui::Text("%s/s", humanSize((uint64_t)x->speed.load()).c_str());
            ImGui::TableNextColumn();
            switch ((XferState)x->state.load()) {
                case XferState::Queued: ImGui::TextDisabled("Queued"); break;
                case XferState::Active: ImGui::TextColored(ImVec4(0.4f, 0.8f, 1, 1), x->retries ? "Transferring (retry %d)" : "Transferring", x->retries); break;
                case XferState::Done: ImGui::TextColored(ImVec4(0.3f, 0.9f, 0.3f, 1), "Done"); break;
                case XferState::Skipped: ImGui::TextColored(ImVec4(0.3f, 0.9f, 0.3f, 1), "Already complete"); break;
                case XferState::Cancelled: ImGui::TextDisabled("Cancelled"); break;
                case XferState::Failed: ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Failed: %s", x->error().c_str()); break;
            }
        }
        ImGui::EndTable();
    }
}

static void drawLog(App& a) {
    static uint64_t lastVer = 0;
    static std::vector<LogLine> lines; static uint64_t linesVer = ~0ull;
    if (uint64_t v = Log::get().version(); v != linesVer) { linesVer = v; lines = Log::get().snapshot(); }
    if (ImGui::SmallButton("Clear log")) Log::get().clear();
    ImGui::SameLine(); ImGui::Checkbox("Auto-scroll", &a.autoScrollLog);
    ImGui::SameLine(); ImGui::SetNextItemWidth(260 * a.cfg.uiScale);
    if (InputStr("##raw", &a.rawCmd, ImGuiInputTextFlags_EnterReturnsTrue) && !a.rawCmd.empty()) { a.ftp.rawCommand(a.rawCmd); a.rawCmd.clear(); }
    ImGui::SameLine(); ImGui::TextDisabled("raw FTP command (e.g. SITE CHMOD 777 /data/x)");
    ImGui::BeginChild("logc", ImVec2(0, 0), true, ImGuiWindowFlags_HorizontalScrollbar);
    ImGuiListClipper clip; clip.Begin((int)lines.size());
    while (clip.Step()) for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++) {
        auto& l = lines[i];
        ImVec4 col(0.85f, 0.85f, 0.85f, 1);
        switch (l.lvl) {
            case LogLevel::Ok: col = ImVec4(0.4f, 0.95f, 0.4f, 1); break;
            case LogLevel::Warn: col = ImVec4(1, 0.8f, 0.3f, 1); break;
            case LogLevel::Error: col = ImVec4(1, 0.4f, 0.4f, 1); break;
            case LogLevel::Cmd: col = ImVec4(0.5f, 0.7f, 1, 1); break;
            case LogLevel::Reply: col = ImVec4(0.6f, 0.6f, 0.6f, 1); break;
            default: break;
        }
        ImGui::TextColored(col, "%s  %s", l.time.c_str(), l.text.c_str());
    }
    if (a.autoScrollLog && Log::get().version() != lastVer) { ImGui::SetScrollHereY(1.0f); lastVer = Log::get().version(); }
    ImGui::EndChild();
}

static void drawFilesTab(App& a) {
    float avail = ImGui::GetContentRegionAvail().y;
    float paneH = avail * 0.58f;
    ImGui::BeginTable("panes", 2, ImGuiTableFlags_Resizable);
    ImGui::TableNextColumn(); drawLocal(a, paneH);
    ImGui::TableNextColumn(); drawRemote(a, paneH);
    ImGui::EndTable();
    if (ImGui::BeginTabBar("bottom")) {
        if (ImGui::BeginTabItem("Transfer queue")) { drawQueue(a); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Log")) { drawLog(a); ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
}

// ============================================================ games tab
static void ensureIcon(Game& g) {
    std::vector<uint8_t> png;
    if (g.tex || !g.takeIcon(png)) return;
    int w, h, n;
    unsigned char* px = stbi_load_from_memory(png.data(), (int)png.size(), &w, &h, &n, 4);
    if (!px) return;
    SDL_Texture* t = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w, h);
    if (t) { SDL_UpdateTexture(t, nullptr, px, w * 4); SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND); g.tex = t; g.texW = w; g.texH = h; }
    stbi_image_free(px);
}

static void drawGamesTab(App& a) {
    bool conn = a.ftp.state() == ConnState::Connected;
    if (!conn) ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "Connect to the PS4 FTP first (top bar).");
    ImGui::BeginDisabled(!conn || a.games.scanning());
    if (ImGui::Button(a.games.scanning() ? "Scanning..." : "Scan PS4 games")) a.games.scan();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("Dump needs the game RUNNING on the PS4 (GoldHEN FTP decrypts eboot/sprx on download).");
    ImGui::SameLine(); if (ImGui::SmallButton("Open work folder")) { std::error_code ec; fs::create_directories(u8p(a.games.cfg.workDir), ec); openInExplorer(a.games.cfg.workDir); }

    // install panel
    ImGui::Separator();
    ImGui::Text("Install a .pkg on the PS4:"); ImGui::SameLine();
    ImGui::SetNextItemWidth(420 * a.cfg.uiScale); InputStr("##ipkg", &a.installPkg);
    ImGui::SameLine(); if (ImGui::Button("Browse##pkg")) { auto f = openFileDialog("PS4 packages", "*.pkg"); if (!f.empty()) a.installPkg = f; }
    ImGui::SameLine();
    ImGui::BeginDisabled(a.installPkg.empty());
    if (ImGui::Button("Install via Remote PKG Installer")) a.games.installRpi(a.installPkg, a.cfg.ftp.host);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("PC serves the pkg over HTTP; open 'Remote Package Installer' on the PS4 first.");
    ImGui::SameLine();
    ImGui::BeginDisabled(!conn);
    if (ImGui::Button("Upload to /data/pkg (FTP)")) a.games.installViaFtp(a.installPkg);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Uploads over FTP, then install it from GoldHEN -> Package Installer on the PS4.");
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    std::string rs = a.games.rpiStatus();
    if (!rs.empty()) { ImGui::ProgressBar(a.games.rpiProgress(), ImVec2(300 * a.cfg.uiScale, 0)); ImGui::SameLine(); ImGui::TextUnformatted(rs.c_str()); }
    ImGui::Separator();

    auto list = a.games.games();
    float icon = 64 * a.cfg.uiScale;
    if (ImGui::BeginTable("games", 5, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, icon + 4);
        ImGui::TableSetupColumn("Title", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Info", ImGuiTableColumnFlags_WidthFixed, 230 * a.cfg.uiScale);
        ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed, 330 * a.cfg.uiScale);
        ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (auto& g : list) {
            ensureIcon(*g);
            GameInfo gi = g->get();
            ImGui::PushID(g->titleId.c_str());
            ImGui::TableNextRow(ImGuiTableRowFlags_None, icon + 4);
            ImGui::TableNextColumn();
            if (g->tex) ImGui::Image((ImTextureID)(intptr_t)g->tex, ImVec2(icon, icon)); else ImGui::Dummy(ImVec2(icon, icon));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(gi.title.c_str());
            ImGui::TextDisabled("%s  %s%s  %s", g->titleId.c_str(), gi.version.empty() ? "" : "v", gi.version.c_str(), gi.external ? "(ext HDD)" : "");
            if (gi.running) ImGui::TextColored(ImVec4(0.3f, 0.9f, 0.3f, 1), "RUNNING - ready to dump");
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", gi.contentId.c_str());
            ImGui::TextDisabled("Category: %s  %s", gi.category.c_str(), gi.hasPatch ? "| update installed" : "");
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(a.games.busy() || !conn);
            bool canBuild = GameManager::hasBuiltinTool() || !a.games.cfg.pkgTool.empty();
            ImGui::BeginDisabled(!canBuild);
            if (ImGui::Button("Build fPKG onto PS4")) a.games.dumpAndBuild(g, true);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip(canBuild ? "Start the game first. Builds the fPKG (update included), saves it to %s on the PS4,\nthen removes the temporary files from this PC. Run again to continue if interrupted." : "Building needs the Windows version.", a.games.cfg.ps4Dir.c_str());
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Build on PC")) a.games.dumpAndBuild(g, false);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Same, but keeps the game files and the fPKG in the work folder.");
            ImGui::BeginDisabled(a.games.busy());
            if (ImGui::Button("Rebuild")) a.games.buildOnly(g);
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Folder")) { std::error_code ec; fs::create_directories(u8p(a.games.dumpDir(g)), ec); openInExplorer(a.games.dumpDir(g)); }
            if (!gi.builtPkg.empty()) {
                if (ImGui::Button("Install fPKG (RPI)")) a.games.installRpi(gi.builtPkg, a.cfg.ftp.host);
                ImGui::SameLine();
                ImGui::BeginDisabled(!conn);
                if (ImGui::Button("Install fPKG (FTP)")) a.games.installViaFtp(gi.builtPkg);
                ImGui::EndDisabled();
            }
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", gi.stage.c_str());
            if (!gi.builtPkg.empty()) ImGui::TextDisabled("%s", p2u8(u8p(gi.builtPkg).filename()).c_str());
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

// ============================================================ memory tab
static std::string regionLabel(const std::vector<MemRegion>& maps, uint64_t addr) {
    for (auto& m : maps)
        if (addr >= m.start && addr < m.end)
            return strfmt("%s+0x%llX", m.name.empty() ? "heap" : m.name.c_str(), (unsigned long long)(addr - m.start));
    return "";
}
static std::string protStr(uint16_t p) { return strfmt("%c%c%c", (p & 1) ? 'r' : '-', (p & 2) ? 'w' : '-', (p & 4) ? 'x' : '-'); }

// GPU buffers, stacks and system libraries: never hold game values, and the compositor buffers alone are ~512 MB.
static bool isSystemRegion(const std::string& n) {
    static const char* pre[] = {"lib", "Sce", "Compositor", "stack", "main stack", "audio_thread", "(NoName)Sce"};
    for (auto p : pre) if (n.compare(0, strlen(p), p) == 0) return true;
    return n.find(".sprx") != std::string::npos;
}
static void recomputeRegions(App& a) {
    if (a.scan.running()) return;
    a.scan.regions = a.maps;
    a.scan.regionOn.assign(a.maps.size(), false);
    for (size_t i = 0; i < a.maps.size(); i++) {
        auto& m = a.maps[i];
        bool rw = (m.prot & 1) && (m.prot & 2), exec = m.prot & 4;
        a.scan.regionOn[i] = a.onlyWritable ? (rw && !exec && !(m.prot & 0x30) && !isSystemRegion(m.name)) : (m.prot & 1) != 0;  // 0x30 = GPU-mapped
    }
}
static uint64_t selectedBytes(App& a) {
    uint64_t t = 0;
    for (size_t i = 0; i < a.scan.regions.size() && i < a.scan.regionOn.size(); i++) if (a.scan.regionOn[i]) t += a.scan.regions[i].end - a.scan.regions[i].start;
    return t;
}

// Live thread: refreshes visible scan results, cheat values, freezes, and the hex viewer.
// All ps4debug traffic after attach happens here or in the attach worker -> the UI never blocks.
static void startLive(App& a) {
    if (a.liveRun) return;
    a.liveRun = true;
    a.liveTh = std::thread([&a] {
        while (a.liveRun) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            int pid = a.livePid;
            if (!a.dbg.connected() || pid < 0 || a.scan.running() || a.dbgBusy) continue;
            std::vector<uint64_t> addrs; std::vector<App::Cheat> ch;
            { std::lock_guard<std::mutex> l(a.liveM); addrs = a.visibleAddrs; ch = a.cheats; }
            int w = std::max(1, valTypeSize(a.scan.type()));
            std::map<uint64_t, std::vector<uint8_t>> vals;
            for (auto ad : addrs) { std::vector<uint8_t> b(w); if (a.dbg.read(pid, ad, b.data(), w)) vals[ad] = b; }
            std::vector<std::vector<uint8_t>> chLive(ch.size());
            for (size_t i = 0; i < ch.size(); i++) {
                if (ch[i].freeze && !ch[i].freezeVal.empty()) a.dbg.write(pid, ch[i].addr, ch[i].freezeVal.data(), (uint32_t)ch[i].freezeVal.size());
                chLive[i].resize(ch[i].len);
                if (!a.dbg.read(pid, ch[i].addr, chLive[i].data(), ch[i].len)) chLive[i].clear();
            }
            std::vector<uint8_t> hex; uint64_t hexAt = a.hexReq; bool hexOk = false;
            if (a.hexOn) { hex.assign(512, 0); hexOk = a.dbg.read(pid, hexAt, hex.data(), 512); }
            std::lock_guard<std::mutex> l(a.liveM);
            a.liveVals = std::move(vals);
            for (size_t i = 0; i < ch.size() && i < a.cheats.size(); i++) if (a.cheats[i].addr == ch[i].addr) a.cheats[i].live = chLive[i];
            if (a.hexOn) { if (hexOk) { a.hexData = hex; a.hexBase = hexAt; a.hexErr.clear(); } else { a.hexData.clear(); a.hexErr = "unreadable address (not mapped)"; } }
        }
    });
}

// Attach worker: connect ps4debug (optionally auto-sending ps4debug.bin), find the game, load its memory map.
static void dbgJob(App& a, int wantPid) {
    if (a.dbgBusy.exchange(true)) return;
    if (a.dbgTh.joinable()) a.dbgTh.join();
    std::string host = a.cfg.ftp.host, payload = a.cfg.ps4debugPath; int port = a.cfg.dbgPort, plPort = a.cfg.payloadPort;
    bool autoLoad = a.cfg.autoLoadDbg;
    a.dbgTh = std::thread([&a, host, payload, port, plPort, autoLoad, wantPid] {
        auto st = [&](const std::string& s) { std::lock_guard<std::mutex> l(a.dbgM); a.dbgStatus = s; };
        App::DbgResult r;
        if (!a.dbg.connected()) {
            st("Connecting to ps4debug on " + host + ":" + std::to_string(port) + "...");
            bool ok = a.dbg.connect(host, port);
            if (!ok && autoLoad && fileSize(payload) > 0) {
                st("ps4debug not running - sending " + p2u8(u8p(payload).filename()) + " to port " + std::to_string(plPort) + "...");
                std::vector<uint8_t> d; readWholeFile(payload, d);
                Socket s; std::string e;
                if (s.connect(host, plPort, 5000, &e) && s.sendAll(d.data(), d.size(), 15000)) {
                    s.shutdownBoth(); s.close();
                    LOGOK("Sent %s to %s:%d, waiting for it to start", p2u8(u8p(payload).filename()).c_str(), host.c_str(), plPort);
                    for (int i = 0; i < 8 && !ok; i++) { std::this_thread::sleep_for(std::chrono::seconds(1)); ok = a.dbg.connect(host, port); }
                } else LOGE("Could not send payload to %s:%d (%s) - is GoldHEN BinLoader enabled?", host.c_str(), plPort, e.c_str());
            }
            if (!ok) {
                LOGE("ps4debug: %s", a.dbg.error().c_str());
                st("ps4debug not reachable. Load ps4debug.bin (Payload tab or set its path below) and try again.");
                a.dbgBusy = false; return;
            }
        }
        r.version = a.dbg.version();
        st("Reading process list...");
        if (!a.dbg.procList(r.procs)) { LOGE("ps4debug: %s", a.dbg.error().c_str()); st("Process list failed: " + a.dbg.error()); a.dbgBusy = false; return; }
        r.pid = wantPid;
        {
            // Ask ps4debug which app each process belongs to (title ID + path), so processes can be shown by game
            // name. Games are not always eboot.bin (Borderlands 2 = MAGNOLIA.elf).
            st("Reading what each process is...");
            std::string want = a.games.nowPlaying().valid ? a.games.nowPlaying().titleId : "";
            std::vector<ProcInfo> cand;
            for (auto& p : r.procs) {
                bool exe = endsWith(p.name, ".elf") || endsWith(p.name, ".self") || endsWith(p.name, ".bin") || p.name.compare(0, 3, "Sce") == 0;
                if (exe && p.pid > 1) cand.push_back(p);
            }
            std::sort(cand.begin(), cand.end(), [](const ProcInfo& x, const ProcInfo& y) { return x.pid > y.pid; });
            int best = -1, bestScore = 0; std::string bestTid;
            for (auto& p : cand) {
                ProcDetails pd;
                if (!a.dbg.procInfo(p.pid, pd)) {  // error status: skip; no reply at all: old ps4debug without PROC_INFO
                    if (!a.dbg.connected()) { a.dbg.connect(host, port); break; }
                    continue;
                }
                if (pd.titleId.empty()) continue;
                r.details[p.pid] = pd;
                if (pd.titleId.compare(0, 4, "NPXS") == 0) continue;  // system apps are never "the game"
                int sc = (!want.empty() && pd.titleId == want) ? 3 : (isRetailTitleId(pd.titleId) ? 2 : 1);
                LOGI("pid %d %s = %s", p.pid, p.name.c_str(), pd.titleId.c_str());
                if (sc > bestScore) { bestScore = sc; best = p.pid; bestTid = pd.titleId; }
            }
            if (r.pid < 0) {
                r.pid = best; r.titleId = bestTid;
                if (r.pid < 0) for (auto& p : r.procs) if (p.name == "eboot.bin" && p.pid > r.pid) r.pid = p.pid;  // fallback
            } else if (r.details.count(r.pid)) r.titleId = r.details[r.pid].titleId;
        }
        for (auto& p : r.procs) if (p.pid == r.pid) r.procName = p.name;
        if (r.pid < 0) {
            st("No game process found. Start a game, then press Attach again.");
            LOGW("ps4debug: no game process found among %zu processes", r.procs.size());
        } else {
            ProcDetails pd;
            if (r.titleId.empty() && a.dbg.procInfo(r.pid, pd)) r.titleId = pd.titleId;
            LOGI("Game process: pid %d %s [%s]", r.pid, r.procName.c_str(), r.titleId.c_str());
            st("Loading memory map...");
            if (!a.dbg.maps(r.pid, r.maps)) { LOGE("ps4debug maps: %s", a.dbg.error().c_str()); st("Memory map failed: " + a.dbg.error()); }
            else {
                uint64_t tot = 0; for (auto& m : r.maps) tot += m.end - m.start;
                LOGOK("Attached to %s (pid %d%s%s): %zu regions, %s mapped", r.procName.c_str(), r.pid,
                      r.titleId.empty() ? "" : ", ", r.titleId.c_str(), r.maps.size(), humanSize(tot).c_str());
                st("");
            }
        }
        r.ready = true;
        { std::lock_guard<std::mutex> l(a.dbgM); a.dbgPending = std::move(r); }
        a.dbgBusy = false;
    });
}

// Called every frame on the UI thread: take results from the attach worker.
static void applyDbg(App& a) {
    App::DbgResult r;
    { std::lock_guard<std::mutex> l(a.dbgM); if (!a.dbgPending.ready) return; r = std::move(a.dbgPending); a.dbgPending = App::DbgResult(); }
    a.procs = r.procs; a.dbgVersion = r.version; a.procDetail = r.details;
    { std::vector<std::string> ids; for (auto& d : r.details) if (d.second.titleId.compare(0, 4, "NPXS") != 0) ids.push_back(d.second.titleId); a.games.lookupTitles(ids); }
    if (r.pid != a.pid) { a.scan.reset(); std::lock_guard<std::mutex> l(a.liveM); a.visibleAddrs.clear(); }
    a.pid = r.pid; a.livePid = r.pid; a.procName = r.procName; a.gameTitleId = r.titleId;
    a.maps = r.maps;
    recomputeRegions(a);
    if (!a.maps.empty() && a.hexReq == 0) {  // point the viewer at the first writable region
        for (auto& m : a.maps) if ((m.prot & 3) == 3) { a.hexReq = m.start; a.hexAddr = strfmt("%llX", (unsigned long long)m.start); a.hexOn = true; break; }
    }
}

static ImFont* g_bigFont = nullptr;
static void BigText(const ImVec4& col, const char* fmt, ...) {
    char buf[512]; va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    if (g_bigFont) ImGui::PushFont(g_bigFont);
    ImGui::TextColored(col, "%s", buf);
    if (g_bigFont) ImGui::PopFont();
}
static const char* friendlyType(ValType t) {
    switch (t) {
        case ValType::U8: return "Tiny number"; case ValType::U16: return "Small number"; case ValType::U32: return "Whole number";
        case ValType::U64: return "Huge number"; case ValType::F32: return "Decimal"; case ValType::F64: return "Precise decimal";
        case ValType::String: return "Text"; default: return "Bytes";
    }
}
static void addCheat(App& a, uint64_t addr, ValType t, const std::string& name) {
    App::Cheat c; c.desc = name.empty() ? "Value" : name; c.addr = addr; c.t = t;
    c.len = valTypeSize(t) ? valTypeSize(t) : 4;
    std::lock_guard<std::mutex> l(a.liveM);
    for (auto& x : a.cheats) if (x.addr == addr && x.t == t) return;
    a.cheats.push_back(c);
    LOGOK("Added '%s' at %llX to My values", c.desc.c_str(), (unsigned long long)addr);
}
static void viewAt(App& a, uint64_t addr) {
    a.hexSel = addr; a.hexReq = addr & ~0xFull; a.hexAddr = strfmt("%llX", (unsigned long long)a.hexReq.load()); a.hexOn = true; a.memSub = 2;
}
static bool writeValue(App& a, App::Cheat& c, const std::string& text) {
    std::vector<uint8_t> b;
    if (!parseValue(c.t, text, b) || a.pid < 0) { LOGE("'%s' is not a valid %s", text.c_str(), friendlyType(c.t)); return false; }
    if (c.t == ValType::String && (int)b.size() > c.len) b.resize(c.len);
    if (!a.dbg.write(a.pid, c.addr, b.data(), (uint32_t)b.size())) { LOGE("Write failed: %s", a.dbg.error().c_str()); return false; }
    if (c.freeze) c.freezeVal = b;
    LOGOK("%s set to %s", c.desc.c_str(), text.c_str());
    return true;
}

static const char* systemAppName(const std::string& id) {
    static const std::map<std::string, const char*> n = {
        {"NPXS20000", "System core (ShellCore)"}, {"NPXS20001", "Home screen (ShellUI)"}, {"NPXS22010", "System dialog"},
        {"NPXS21000", "Live streaming"}, {"NPXS21002", "Party chat"}, {"NPXS21003", "Video capture"}, {"NPXS21004", "Video core"},
        {"NPXS21006", "Remote Play"}, {"NPXS21007", "Music"}, {"NPXS21010", "Cloud client"}, {"NPXS21016", "Zero-conf networking"},
        {"NPXS21019", "Share screen"}, {"NPXS21020", "Voice"}, {"NPXS20967", "File cleaner"}, {"NPXS20969", "Mini syscore"},
        {"NPXS20973", "Audio"}, {"NPXS20974", "Video decoder"}, {"NPXS20975", "Video encoder"}, {"NPXS20976", "Screen compositor"},
        {"NPXS20977", "AV control"}, {"NPXS20991", "System core"}};
    auto it = n.find(id); return it == n.end() ? "System app" : it->second;
}
// "Borderlands 2  [CUSA01401]  MAGNOLIA.elf  pid 325"
static std::string procLabel(App& a, int pid, const std::string& exe) {
    auto it = a.procDetail.find(pid);
    if (it == a.procDetail.end()) return strfmt("%s   pid %d", exe.c_str(), pid);
    const std::string& tid = it->second.titleId;
    std::string name = tid.compare(0, 4, "NPXS") == 0 ? systemAppName(tid) : a.games.titleName(tid);
    if (name.empty()) name = isRetailTitleId(tid) ? "Game" : "Homebrew app";
    return strfmt("%s  [%s]   %s  pid %d", name.c_str(), tid.c_str(), exe.c_str(), pid);
}

// ---------------- attach bar
static void drawAttachBar(App& a) {
    bool dc = a.dbg.connected(), busy = a.dbgBusy;
    NowPlaying np = a.games.nowPlaying();
    if (a.pid >= 0) {
        std::string nm = a.gameTitleId.empty() ? "" : a.games.titleName(a.gameTitleId);
        std::string title = nm.empty() ? a.gameTitleId : nm + "  (" + a.gameTitleId + ")";
        BigText(ImVec4(0.35f, 0.95f, 0.45f, 1), "%s", title.empty() ? "Game attached" : title.c_str());
        ImGui::SameLine(); ImGui::TextDisabled("  %s  pid %d  |  ps4debug %s", a.procName.c_str(), a.pid, a.dbgVersion.c_str());
    } else if (np.valid) {
        BigText(ImVec4(1, 0.85f, 0.3f, 1), "%s (%s) is running", np.title.c_str(), np.titleId.c_str());
        ImGui::SameLine(); ImGui::TextDisabled("  press Attach");
    } else {
        BigText(ImVec4(0.9f, 0.55f, 0.45f, 1), "%s", dc ? "ps4debug connected - no game attached" : "Not attached to a game");
    }
    ImGui::BeginDisabled(busy);
    if (ImGui::Button(busy ? "Working..." : (a.pid >= 0 ? "Re-attach / refresh" : "Attach to running game"))) dbgJob(a, -1);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Connects ps4debug (sends ps4debug.bin first if needed),\nfinds the game process (eboot.bin) and loads its memory map.");
    if (dc) { ImGui::SameLine(); if (ImGui::Button("Disconnect##dbg")) { a.dbg.close(); a.dbgVersion.clear(); a.pid = -1; a.livePid = -1; a.maps.clear(); a.scan.reset(); } }
    ImGui::SameLine(); ImGui::SetNextItemWidth(460 * a.cfg.uiScale);
    std::string cur = a.pid >= 0 ? procLabel(a, a.pid, a.procName) : "Pick a process...";
    if (ImGui::BeginCombo("##proc", cur.c_str(), ImGuiComboFlags_HeightLarge)) {
        // 1) games and apps (have a non-system title ID), 2) PS4 system apps, 3) everything else
        for (int grp = 0; grp < 3; grp++) {
            ImGui::SeparatorText(grp == 0 ? "Games & apps" : (grp == 1 ? "PS4 system apps" : "Other system processes"));
            for (auto& p : a.procs) {
                auto it = a.procDetail.find(p.pid);
                bool hasT = it != a.procDetail.end();
                bool sys = hasT && it->second.titleId.compare(0, 4, "NPXS") == 0;
                int g = hasT ? (sys ? 1 : 0) : 2;
                if (g != grp) continue;
                if (grp == 2) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                if (ImGui::Selectable(strfmt("%s##p%d", procLabel(a, p.pid, p.name).c_str(), p.pid).c_str(), p.pid == a.pid)) dbgJob(a, p.pid);
                if (grp == 2) ImGui::PopStyleColor();
                if (hasT && ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", it->second.path.c_str(), it->second.contentId.c_str());
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("ps4debug setup")) ImGui::OpenPopup("dbgsetup");
    if (ImGui::BeginPopup("dbgsetup")) {
        ImGui::SetNextItemWidth(420 * a.cfg.uiScale); InputStr("ps4debug.bin", &a.cfg.ps4debugPath);
        ImGui::SameLine(); if (ImGui::Button("Browse##dbgbin")) { auto f = openFileDialog("Payload", "*.bin"); if (!f.empty()) a.cfg.ps4debugPath = f; }
        ImGui::Checkbox("Send ps4debug.bin automatically if it isn't running", &a.cfg.autoLoadDbg);
        ImGui::SetNextItemWidth(80 * a.cfg.uiScale); ImGui::InputInt("ps4debug port", &a.cfg.dbgPort, 0);
        ImGui::SetNextItemWidth(160 * a.cfg.uiScale); ImGui::SliderInt("Search connections", &a.cfg.dbgConns, 1, 32);
        ImGui::TextDisabled("More connections = faster searches. If the PS4 refuses some, the rest carry on.");
        ImGui::TextDisabled("Payload goes to the BinLoader port from the Payload tab (GoldHEN: 9090).");
        ImGui::EndPopup();
    }
    std::string dst; { std::lock_guard<std::mutex> l(a.dbgM); dst = a.dbgStatus; }
    if (!dst.empty()) ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "%s", dst.c_str());
}

// ---------------- guided finder
static void drawFinder(App& a) {
    bool ready = a.pid >= 0 && a.dbg.connected() && !a.dbgBusy && !a.maps.empty();
    bool run = a.scan.running(), has = a.scan.hasResults();
    size_t n = run ? 0 : a.scan.count();
    bool snap = has && a.scan.snapshotMode();
    const ImVec4 hint(0.65f, 0.75f, 0.9f, 1);
    if (!ready) {
        BigText(ImVec4(1, 0.8f, 0.3f, 1), "Step 0: attach to your game");
        ImGui::TextWrapped("Start the game on the PS4, then press \"Attach to running game\" above.");
        return;
    }
    ImGui::SetNextItemWidth(220 * a.cfg.uiScale); InputStr("What are you looking for? (name it)", &a.findName);
    ImGui::BeginDisabled(has || run);
    ImGui::RadioButton("A number I can see on screen  (money, ammo, level, items...)", &a.findKind, 0);
    ImGui::RadioButton("A bar or hidden value  (health bar, stamina, timer...)", &a.findKind, 1);
    if (a.findKind == 0) {
        const char* kinds[] = {"Whole number (most games)", "Decimal number (e.g. 12.5)", "Small whole number (0-65535)", "Tiny number (0-255)", "Huge whole number"};
        ImGui::SetNextItemWidth(260 * a.cfg.uiScale); ImGui::Combo("Number type", &a.findNum, kinds, 5);
    }
    ImGui::EndDisabled();
    ValType ft = a.findKind == 1 ? ValType::F32 : (ValType[]){ValType::U32, ValType::F32, ValType::U16, ValType::U8, ValType::U64}[a.findNum];
    ImGui::Separator();

    if (run) {
        BigText(hint, "Searching game memory...");
        ImGui::ProgressBar(a.scan.progress(), ImVec2(-1, 0));
        if (ImGui::Button("Stop")) a.scan.cancel();
        return;
    }
    if (!has) {
        if (a.findKind == 0) {
            BigText(hint, "Step 1: type the number exactly as the game shows it");
            ImGui::SetNextItemWidth(200 * a.cfg.uiScale);
            bool go = InputStr("##fv", &a.findVal, ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine(); go |= ImGui::Button("Search");
            if (go && !trim(a.findVal).empty()) a.scan.firstScan(a.pid, ft, ScanCmp::Exact, trim(a.findVal), "", true);
        } else {
            BigText(hint, "Step 1: stand still in the game, then press Start");
            ImGui::TextWrapped("The tool remembers every value in the game's memory. Then you change the bar in the game and tell it what happened.");
            if (ImGui::Button("Start")) a.scan.firstScan(a.pid, ft, ScanCmp::Unknown, "", "", true);
        }
        return;
    }
    // have results
    std::string st = a.scan.status();
    if (!snap && n == 0) {
        BigText(ImVec4(1, 0.45f, 0.4f, 1), "Nothing matched.");
        ImGui::TextWrapped("Try a different Number type (many games store money as a Decimal), or Start over. "
                           "Some games show a value that is different from what they store (e.g. HP 100 stored as 1.0).");
        if (ImGui::Button("Start over")) { a.scan.reset(); a.findVal.clear(); }
        return;
    }
    if (!snap && n <= 12) {
        BigText(ImVec4(0.35f, 0.95f, 0.45f, 1), n == 1 ? "Found it! 1 address" : "Found it! %zu addresses", n);
        ImGui::TextWrapped("Add it to My values to change or freeze it. If there are several, add them all and change one at a time to see which one works.");
        if (n > 1 && ImGui::Button("Add all to My values")) {
            auto pg = a.scan.page(0, n); int k = 1;
            for (auto& r : pg) addCheat(a, r.addr, a.scan.type(), n > 1 ? strfmt("%s #%d", a.findName.empty() ? "Value" : a.findName.c_str(), k++) : a.findName);
            a.memSub = 1;
        }
        std::map<uint64_t, std::vector<uint8_t>> live; { std::lock_guard<std::mutex> l(a.liveM); live = a.liveVals; }
        std::vector<uint64_t> vis;
        auto pg = a.scan.page(0, n);
        for (size_t i = 0; i < pg.size(); i++) {
            auto& r = pg[i]; vis.push_back(r.addr);
            ImGui::PushID((int)i);
            auto it = live.find(r.addr);
            std::string v = it != live.end() ? formatValue(a.scan.type(), it->second.data(), it->second.size()) : "...";
            BigText(ImVec4(1, 1, 1, 1), "%s", v.c_str());
            ImGui::SameLine(); ImGui::TextDisabled("  at %010llX  (%s)", (unsigned long long)r.addr, regionLabel(a.maps, r.addr).c_str());
            ImGui::SameLine(); if (ImGui::Button("Add to My values")) { addCheat(a, r.addr, a.scan.type(), a.findName); a.memSub = 1; }
            ImGui::SameLine(); if (ImGui::Button("View")) viewAt(a, r.addr);
            ImGui::PopID();
        }
        { std::lock_guard<std::mutex> l(a.liveM); a.visibleAddrs = vis; }
        ImGui::Spacing();
        if (ImGui::Button("Start over")) { a.scan.reset(); a.findVal.clear(); }
        return;
    }
    // narrow down
    if (snap) BigText(hint, "Step 2: change the bar in the game, then say what happened");
    else BigText(hint, "%zu possible addresses. Step 2: change the value in the game", n);
    ImGui::TextDisabled("%s", st.c_str());
    if (a.findKind == 0) {
        ImGui::TextWrapped("Spend some money, fire a shot, pick something up... then type the NEW number:");
        ImGui::SetNextItemWidth(200 * a.cfg.uiScale);
        bool go = InputStr("##fv2", &a.findVal, ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine(); go |= ImGui::Button("Search again");
        if (go && !trim(a.findVal).empty()) a.scan.nextScan(ScanCmp::Exact, trim(a.findVal), "");
        ImGui::SameLine(); if (ImGui::Button("It didn't change")) a.scan.nextScan(ScanCmp::Unchanged, "", "");
    } else {
        if (ImGui::Button("  It went UP  ")) a.scan.nextScan(ScanCmp::Increased, "", "");
        ImGui::SameLine(); if (ImGui::Button("  It went DOWN  ")) a.scan.nextScan(ScanCmp::Decreased, "", "");
        ImGui::SameLine(); if (ImGui::Button("  It didn't change  ")) a.scan.nextScan(ScanCmp::Unchanged, "", "");
        ImGui::TextDisabled("Tip: press \"didn't change\" a few times while nothing happens - it removes a lot of noise.");
    }
    ImGui::Spacing();
    if (ImGui::Button("Start over")) { a.scan.reset(); a.findVal.clear(); }
    ImGui::SameLine(); if (ImGui::Button("Show the list (Advanced)")) a.memSub = 4;
}

// ---------------- My values (cheat table, readable)
static void drawMyValues(App& a) {
    if (ImGui::Button("Save list")) {
        std::string defName = (a.gameTitleId.empty() ? std::string("cheats") : a.gameTitleId) + ".txt";
        auto f = saveFileDialog("Cheat table", "*.txt", defName.c_str());
        if (!f.empty()) {
            std::string s; std::lock_guard<std::mutex> l(a.liveM);
            for (auto& c : a.cheats) s += strfmt("%llX|%d|%d|%s\n", (unsigned long long)c.addr, (int)c.t, c.len, c.desc.c_str());
            writeWholeFile(f, s.data(), s.size()); LOGOK("Saved %s", f.c_str());
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Load list")) {
        auto f = openFileDialog("Cheat table", "*.txt"); std::vector<uint8_t> d;
        if (!f.empty() && readWholeFile(f, d)) {
            std::lock_guard<std::mutex> l(a.liveM); a.cheats.clear();
            for (auto& ln : split(std::string(d.begin(), d.end()), '\n')) {
                auto p = split(trim(ln), '|'); if (p.size() < 4) continue;
                App::Cheat c; c.addr = strtoull(p[0].c_str(), nullptr, 16); c.t = (ValType)atoi(p[1].c_str()); c.len = atoi(p[2].c_str()); c.desc = p[3];
                a.cheats.push_back(c);
            }
        }
    }
    ImGui::SameLine(); ImGui::TextDisabled("|  Add by address:");
    ImGui::SameLine(); ImGui::SetNextItemWidth(130 * a.cfg.uiScale); InputStr("##addaddr", &a.addAddr);
    ImGui::SameLine(); ImGui::SetNextItemWidth(150 * a.cfg.uiScale);
    const char* tn[] = {"Tiny number", "Small number", "Whole number", "Huge number", "Decimal", "Precise decimal"};
    ImGui::Combo("##addt", &a.addType, tn, 6);
    ImGui::SameLine(); if (ImGui::Button("Add")) { uint64_t ad = strtoull(a.addAddr.c_str(), nullptr, 16); if (ad) addCheat(a, ad, (ValType)a.addType, "Manual"); }

    std::lock_guard<std::mutex> l(a.liveM);
    if (a.cheats.empty()) {
        ImGui::Spacing();
        BigText(ImVec4(0.65f, 0.75f, 0.9f, 1), "No values yet.");
        ImGui::TextWrapped("Use \"Find a value\" to search for something in your game (money, ammo, health). What you find shows up here, where you can change or freeze it.");
        return;
    }
    if (ImGui::BeginTable("myv", 6, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_PadOuterX, ImVec2(0, -1))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn("Current value", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Set to", ImGuiTableColumnFlags_WidthStretch, 1.6f);
        ImGui::TableSetupColumn("Lock", ImGuiTableColumnFlags_WidthFixed, 50 * a.cfg.uiScale);
        ImGui::TableSetupColumn("Where", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 70 * a.cfg.uiScale);
        ImGui::TableHeadersRow();
        int del = -1;
        for (size_t i = 0; i < a.cheats.size(); i++) {
            auto& c = a.cheats[i];
            ImGui::PushID((int)i); ImGui::TableNextRow(0, 44 * a.cfg.uiScale);
            ImGui::TableNextColumn(); ImGui::SetNextItemWidth(-1); InputStr("##d", &c.desc);
            ImGui::TextDisabled("%s", friendlyType(c.t));
            ImGui::TableNextColumn();
            std::string liveS = c.live.empty() ? "unreadable" : formatValue(c.t, c.live.data(), c.live.size(), a.hexView);
            BigText(c.freeze ? ImVec4(0.4f, 0.8f, 1, 1) : (c.live.empty() ? ImVec4(1, 0.45f, 0.4f, 1) : ImVec4(1, 1, 1, 1)), "%s", liveS.c_str());
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(110 * a.cfg.uiScale);
            if (InputStr("##v", &c.edit, ImGuiInputTextFlags_EnterReturnsTrue)) { if (writeValue(a, c, trim(c.edit))) c.edit.clear(); }
            ImGui::SameLine(); if (ImGui::Button("Set")) { if (writeValue(a, c, trim(c.edit))) c.edit.clear(); }
            bool isF = c.t == ValType::F32 || c.t == ValType::F64;
            const char* quick[] = {"99", "999", "99999", "9999999"};
            int nq = c.t == ValType::U8 ? 2 : (c.t == ValType::U16 ? 3 : 4);
            for (int q = 0; q < nq; q++) { ImGui::SameLine(); if (ImGui::SmallButton(quick[q])) writeValue(a, c, isF ? std::string(quick[q]) + ".0" : quick[q]); }
            ImGui::TableNextColumn();
            if (ImGui::Checkbox("##fz", &c.freeze) && c.freeze) c.freezeVal = c.live;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Lock: keep re-writing this value 4x a second");
            ImGui::TableNextColumn(); ImGui::TextDisabled("%s", regionLabel(a.maps, c.addr).c_str());
            ImGui::TextDisabled("%010llX", (unsigned long long)c.addr);
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("View")) viewAt(a, c.addr);
            ImGui::SameLine(); if (ImGui::SmallButton("X")) del = (int)i;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Remove");
            ImGui::PopID();
        }
        if (del >= 0) a.cheats.erase(a.cheats.begin() + del);
        ImGui::EndTable();
    }
}

// ---------------- memory viewer with value decoder
static void drawViewer(App& a) {
    bool dc = a.dbg.connected();
    ImGui::Text("Address"); ImGui::SameLine();
    ImGui::SetNextItemWidth(150 * a.cfg.uiScale); bool go = InputStr("##hexaddr", &a.hexAddr, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine(); go |= ImGui::Button("Go");
    ImGui::SameLine(); if (ImGui::Button("< Page up")) { a.hexReq = a.hexReq >= 0x200 ? a.hexReq - 0x200 : 0; a.hexAddr = strfmt("%llX", (unsigned long long)a.hexReq.load()); a.hexOn = true; }
    ImGui::SameLine(); if (ImGui::Button("Page down >")) { a.hexReq = a.hexReq + 0x200; a.hexAddr = strfmt("%llX", (unsigned long long)a.hexReq.load()); a.hexOn = true; }
    ImGui::SameLine(); bool on = a.hexOn; if (ImGui::Checkbox("Live", &on)) a.hexOn = on;
    if (go) { uint64_t v = strtoull(a.hexAddr.c_str(), nullptr, 16); a.hexReq = v & ~0xFull; a.hexSel = v; a.hexOn = true; }
    ImGui::SameLine(); ImGui::TextDisabled("  %s", regionLabel(a.maps, a.hexReq).c_str());

    std::vector<uint8_t> hd; uint64_t hb; std::string herr;
    { std::lock_guard<std::mutex> l(a.liveM); hd = a.hexData; hb = a.hexBase; herr = a.hexErr; }
    if (!herr.empty() && a.hexOn) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", herr.c_str());

    float insW = 330 * a.cfg.uiScale;
    ImGui::BeginChild("hexdump", ImVec2(-insW, 0), true, ImGuiWindowFlags_HorizontalScrollbar);
    float cw = ImGui::CalcTextSize("00").x + 4;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(3, 2));
    for (size_t i = 0; i + 16 <= hd.size(); i += 16) {
        ImGui::TextColored(ImVec4(0.5f, 0.6f, 0.8f, 1), "%010llX", (unsigned long long)(hb + i));
        for (size_t j = 0; j < 16; j++) {
            uint64_t ad = hb + i + j; uint8_t b = hd[i + j];
            ImGui::SameLine(0, j == 0 ? 12.f : (j == 8 ? 10.f : 3.f));
            ImGui::PushStyleColor(ImGuiCol_Text, b == 0 ? ImVec4(0.38f, 0.38f, 0.42f, 1) : ImVec4(0.95f, 0.95f, 0.95f, 1));
            if (ImGui::Selectable(strfmt("%02X##%llx", b, (unsigned long long)ad).c_str(), ad == a.hexSel, 0, ImVec2(cw, 0))) a.hexSel = ad;
            ImGui::PopStyleColor();
        }
        std::string asc; for (size_t j = 0; j < 16; j++) { uint8_t b = hd[i + j]; asc += (b >= 32 && b < 127) ? (char)b : '.'; }
        ImGui::SameLine(0, 12); ImGui::TextDisabled("%s", asc.c_str());
    }
    ImGui::PopStyleVar();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("inspector", ImVec2(0, 0), true);
    ImGui::Text("Selected: %010llX", (unsigned long long)a.hexSel);
    ImGui::TextDisabled("%s", regionLabel(a.maps, a.hexSel).c_str());
    ImGui::TextDisabled("Click a byte to decode it as:");
    ImGui::Separator();
    if (a.hexSel >= hb && a.hexSel < hb + hd.size()) {
        size_t o = (size_t)(a.hexSel - hb);
        ValType ts[] = {ValType::U8, ValType::U16, ValType::U32, ValType::U64, ValType::F32, ValType::F64};
        if (ImGui::BeginTable("insp", 3, ImGuiTableFlags_RowBg)) {
            for (int k = 0; k < 6; k++) {
                int w = valTypeSize(ts[k]); if (o + w > hd.size()) continue;
                ImGui::PushID(k); ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextDisabled("%s", friendlyType(ts[k]));
                ImGui::TableNextColumn(); ImGui::TextUnformatted(formatValue(ts[k], &hd[o], w).c_str());
                ImGui::TableNextColumn(); if (ImGui::SmallButton("+ Add")) addCheat(a, a.hexSel, ts[k], strfmt("%s @%llX", friendlyType(ts[k]), (unsigned long long)a.hexSel));
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    } else ImGui::TextDisabled("(not on this page)");
    ImGui::Separator();
    ImGui::TextDisabled("Write raw bytes at the selected address:");
    ImGui::SetNextItemWidth(-1); InputStr("##hexw", &a.hexWrite);
    ImGui::BeginDisabled(!dc || a.pid < 0);
    if (ImGui::Button("Write bytes")) {
        std::vector<uint8_t> b;
        if (parseValue(ValType::AOB, a.hexWrite, b)) {
            if (a.dbg.write(a.pid, a.hexSel, b.data(), (uint32_t)b.size())) LOGOK("Wrote %zu bytes at %llX", b.size(), (unsigned long long)a.hexSel.load());
            else LOGE("Write failed: %s", a.dbg.error().c_str());
        } else LOGE("Enter hex bytes like: 90 90 FF");
    }
    ImGui::EndDisabled();
    ImGui::EndChild();
}

// ---------------- memory map
static void drawMapTab(App& a) {
    if (a.maps.empty()) { ImGui::TextDisabled("Attach to a game to see its memory map."); return; }
    ImGui::Text("%zu regions, %s selected for searching", a.maps.size(), humanSize(selectedBytes(a)).c_str());
    if (ImGui::Checkbox("Game data only (recommended: skips code, graphics memory and system libraries)", &a.onlyWritable)) recomputeRegions(a);
    ImGui::SameLine(); if (ImGui::SmallButton("Select all")) { if (!a.scan.running()) for (size_t i = 0; i < a.scan.regionOn.size(); i++) a.scan.regionOn[i] = a.maps[i].prot & 1; }
    ImGui::SameLine(); if (ImGui::SmallButton("Select none")) { if (!a.scan.running()) std::fill(a.scan.regionOn.begin(), a.scan.regionOn.end(), false); }
    ImGui::SameLine(); ImGui::SetNextItemWidth(160 * a.cfg.uiScale); InputStr("Filter name", &a.regionFilter);
    if (ImGui::BeginTable("maps", 6, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable, ImVec2(0, -1))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Search", ImGuiTableColumnFlags_WidthFixed, 55 * a.cfg.uiScale);
        ImGui::TableSetupColumn("Name"); ImGui::TableSetupColumn("Start"); ImGui::TableSetupColumn("Size");
        ImGui::TableSetupColumn("What it is", ImGuiTableColumnFlags_WidthFixed, 130 * a.cfg.uiScale); ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 50 * a.cfg.uiScale);
        ImGui::TableHeadersRow();
        std::string f = toLower(a.regionFilter);
        for (size_t i = 0; i < a.maps.size() && i < a.scan.regionOn.size(); i++) {
            auto& m = a.maps[i];
            if (!f.empty() && toLower(m.name).find(f) == std::string::npos) continue;
            ImGui::PushID((int)i); ImGui::TableNextRow(); ImGui::TableNextColumn();
            bool on = a.scan.regionOn[i];
            ImGui::BeginDisabled(a.scan.running());
            if (ImGui::Checkbox("##on", &on)) a.scan.regionOn[i] = on;
            ImGui::EndDisabled();
            ImGui::TableNextColumn(); ImGui::TextUnformatted(m.name.empty() ? "(heap)" : m.name.c_str());
            ImGui::TableNextColumn(); ImGui::Text("%010llX", (unsigned long long)m.start);
            ImGui::TableNextColumn(); ImGui::TextUnformatted(humanSize(m.end - m.start).c_str());
            ImGui::TableNextColumn();
            bool w = m.prot & 2, x = m.prot & 4, gpu = m.prot & 0x30;
            const char* kind = x ? "code" : gpu ? "graphics" : isSystemRegion(m.name) ? "system" : w ? "game data" : "read-only";
            ImVec4 col = x ? ImVec4(0.9f, 0.6f, 0.4f, 1) : gpu ? ImVec4(0.6f, 0.5f, 0.9f, 1) : (w && !isSystemRegion(m.name)) ? ImVec4(0.4f, 0.9f, 0.5f, 1) : ImVec4(0.6f, 0.6f, 0.6f, 1);
            ImGui::TextColored(col, "%s %s", protStr(m.prot).c_str(), kind);
            ImGui::TableNextColumn(); if (ImGui::SmallButton("View")) viewAt(a, m.start);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

// ---------------- advanced scanner (Cheat Engine style)
static void drawAdvancedScan(App& a) {
    bool dc = a.dbg.connected(), busy = a.dbgBusy;
    const char* types[] = {"Byte", "2 Bytes", "4 Bytes", "8 Bytes", "Float", "Double", "String", "Array of bytes"};
    const char* cmpsFirst[] = {"Exact value", "Bigger than", "Smaller than", "Value between", "Unknown initial value"};
    const char* cmpsNext[] = {"Exact value", "Bigger than", "Smaller than", "Value between", "Increased", "Decreased", "Changed", "Unchanged", "Increased by", "Decreased by"};
    ScanCmp mapFirst[] = {ScanCmp::Exact, ScanCmp::Bigger, ScanCmp::Smaller, ScanCmp::Between, ScanCmp::Unknown};
    ScanCmp mapNext[] = {ScanCmp::Exact, ScanCmp::Bigger, ScanCmp::Smaller, ScanCmp::Between, ScanCmp::Increased, ScanCmp::Decreased, ScanCmp::Changed, ScanCmp::Unchanged, ScanCmp::IncBy, ScanCmp::DecBy};
    bool has = a.scan.hasResults(), run = a.scan.running();
    ImGui::BeginDisabled(has || run);
    ImGui::SetNextItemWidth(140 * a.cfg.uiScale); ImGui::Combo("Type", &a.vtype, types, 8);
    ImGui::EndDisabled();
    ImGui::SameLine(); ImGui::SetNextItemWidth(170 * a.cfg.uiScale);
    if (has) ImGui::Combo("Scan", &a.cmpNext, cmpsNext, 10); else ImGui::Combo("Scan", &a.cmpFirst, cmpsFirst, 5);
    ScanCmp cmp = has ? mapNext[a.cmpNext] : mapFirst[a.cmpFirst];
    bool needV = !(cmp == ScanCmp::Unknown || cmp == ScanCmp::Increased || cmp == ScanCmp::Decreased || cmp == ScanCmp::Changed || cmp == ScanCmp::Unchanged);
    bool enter = false;
    if (needV) { ImGui::SameLine(); ImGui::SetNextItemWidth(160 * a.cfg.uiScale); enter = InputStr("Value", &a.val1, ImGuiInputTextFlags_EnterReturnsTrue); }
    if (cmp == ScanCmp::Between) { ImGui::SameLine(); ImGui::SetNextItemWidth(120 * a.cfg.uiScale); InputStr("and", &a.val2); }
    if (!has) { ImGui::SameLine(); ImGui::Checkbox("Aligned", &a.aligned); }
    bool canScan = !run && a.pid >= 0 && dc && !busy && !a.maps.empty();
    ImGui::BeginDisabled(!canScan);
    if (!has) {
        if (ImGui::Button("First Scan") || (enter && canScan)) a.scan.firstScan(a.pid, (ValType)a.vtype, cmp, a.val1, a.val2, a.aligned);
    } else {
        if (ImGui::Button("Next Scan") || (enter && canScan)) a.scan.nextScan(cmp, a.val1, a.val2);
        ImGui::SameLine(); if (ImGui::Button("New Scan")) { a.scan.reset(); std::lock_guard<std::mutex> l(a.liveM); a.visibleAddrs.clear(); }
    }
    ImGui::EndDisabled();
    if (a.pid < 0) { ImGui::SameLine(); ImGui::TextDisabled("Attach to the game first"); }
    if (run) { ImGui::SameLine(); if (ImGui::Button("Stop")) a.scan.cancel(); }
    ImGui::SameLine(); ImGui::Checkbox("Show hex", &a.hexView);
    ImGui::ProgressBar(run ? a.scan.progress() : 0.f, ImVec2(-1, 4 * a.cfg.uiScale), "");
    ImGui::TextWrapped("%s", a.scan.status().c_str());

    size_t n = run ? 0 : a.scan.count();
    std::vector<uint64_t> vis;
    if (n && ImGui::BeginTable("res", 5, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable, ImVec2(0, -1))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Address"); ImGui::TableSetupColumn("Where"); ImGui::TableSetupColumn("Value now"); ImGui::TableSetupColumn("Previous");
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 110 * a.cfg.uiScale);
        ImGui::TableHeadersRow();
        ImGuiListClipper clip; clip.Begin((int)std::min<size_t>(n, 100000));
        ValType t = a.scan.type();
        std::map<uint64_t, std::vector<uint8_t>> live;
        { std::lock_guard<std::mutex> l(a.liveM); live = a.liveVals; }
        while (clip.Step()) {
            auto pg = a.scan.page(clip.DisplayStart, clip.DisplayEnd - clip.DisplayStart);
            for (size_t k = 0; k < pg.size(); k++) {
                auto& r = pg[k];
                vis.push_back(r.addr);
                ImGui::TableNextRow(); ImGui::PushID((int)(clip.DisplayStart + k));
                ImGui::TableNextColumn();
                ImGui::Selectable(strfmt("%010llX", (unsigned long long)r.addr).c_str(), false, ImGuiSelectableFlags_AllowDoubleClick);
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) viewAt(a, r.addr);
                ImGui::TableNextColumn(); ImGui::TextDisabled("%s", regionLabel(a.maps, r.addr).c_str());
                ImGui::TableNextColumn();
                auto it = live.find(r.addr);
                if (it != live.end()) {
                    std::string v = formatValue(t, it->second.data(), it->second.size(), a.hexView);
                    if (it->second != r.prev) ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "%s", v.c_str()); else ImGui::TextUnformatted(v.c_str());
                } else ImGui::TextDisabled("...");
                ImGui::TableNextColumn(); ImGui::TextDisabled("%s", formatValue(t, r.prev.data(), r.prev.size(), a.hexView).c_str());
                ImGui::TableNextColumn();
                if (ImGui::SmallButton("+ Add")) addCheat(a, r.addr, t, a.findName.empty() ? "Value" : a.findName);
                ImGui::SameLine(); if (ImGui::SmallButton("View")) viewAt(a, r.addr);
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
        if (n > 100000) ImGui::TextDisabled("Showing first 100000 of %zu - keep scanning to narrow down", n);
    }
    { std::lock_guard<std::mutex> l(a.liveM); if (vis.size() > 300) vis.resize(300); a.visibleAddrs = vis; }
}

static void drawMemoryTab(App& a) {
    startLive(a);
    a.scan.workers = std::max(1, a.cfg.dbgConns);
    drawAttachBar(a);
    ImGui::Separator();
    size_t nc; { std::lock_guard<std::mutex> l(a.liveM); nc = a.cheats.size(); }
    std::string labels[] = {"  Find a value  ", nc ? strfmt("  My values (%zu)  ", nc) : std::string("  My values  "), "  Memory viewer  ", "  Memory map  ", "  Advanced scan  "};
    int want = a.memSub; a.memSub = -1;
    if (ImGui::BeginTabBar("memsub")) {
        for (int i = 0; i < 5; i++) {
            if (ImGui::BeginTabItem((labels[i] + "###ms" + std::to_string(i)).c_str(), nullptr, want == i ? ImGuiTabItemFlags_SetSelected : 0)) {
                ImGui::BeginChild("msbody", ImVec2(0, 0), false);
                switch (i) { case 0: drawFinder(a); break; case 1: drawMyValues(a); break; case 2: drawViewer(a); break; case 3: drawMapTab(a); break; default: drawAdvancedScan(a); }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
        }
        ImGui::EndTabBar();
    }
}

// ============================================================ payload tab
static void drawPayloadTab(App& a) {
    ImGui::TextWrapped("Send a .bin / .elf payload (e.g. ps4debug.bin, ftps4 payload) to the PS4 bin loader.");
    ImGui::TextDisabled("GoldHEN BinLoader: 9090   |   old HEN/Mira bin loader: 9020   |   ELF loader: 9021");
    ImGui::SetNextItemWidth(500 * a.cfg.uiScale); InputStr("File", &a.cfg.lastPayload);
    ImGui::SameLine(); if (ImGui::Button("Browse##pl")) { auto f = openFileDialog("Payloads", "*.bin;*.elf"); if (!f.empty()) a.cfg.lastPayload = f; }
    ImGui::SetNextItemWidth(100 * a.cfg.uiScale); ImGui::InputInt("Port##pl", &a.cfg.payloadPort, 0);
    for (int p : {9090, 9020, 9021}) { ImGui::SameLine(); if (ImGui::SmallButton(std::to_string(p).c_str())) a.cfg.payloadPort = p; }
    if (ImGui::Button("Send payload")) {
        std::string file = a.cfg.lastPayload, host = a.cfg.ftp.host; int port = a.cfg.payloadPort;
        a.payloadStatus = "Sending...";
        std::thread([file, host, port, &a] {
            std::vector<uint8_t> d;
            if (!readWholeFile(file, d) || d.empty()) { a.payloadStatus = "Cannot read file"; LOGE("Cannot read payload %s", file.c_str()); return; }
            Socket s; std::string e;
            if (!s.connect(host, port, 5000, &e)) { a.payloadStatus = "Connect failed"; LOGE("Payload: %s:%d %s", host.c_str(), port, e.c_str()); return; }
            bool ok = s.sendAll(d.data(), d.size(), 15000);
            s.shutdownBoth();
            a.payloadStatus = ok ? "Sent" : "Send failed";
            if (ok) LOGOK("Sent %s (%s) to %s:%d", p2u8(u8p(file).filename()).c_str(), humanSize(d.size()).c_str(), host.c_str(), port);
            else LOGE("Payload send failed");
        }).detach();
        saveCfg(a.cfg, a.games.cfg);
    }
    ImGui::SameLine(); ImGui::TextUnformatted(a.payloadStatus.c_str());
}

// ============================================================ cheats tab
static void drawCheatsTab(App& a) {
    CheatUploader& u = a.cheatUp;
    ImGui::TextWrapped("Upload GoldHEN cheats and game patches. Add .zip files or folders; everything is sorted into the right folder under %s.", CheatUploader::kRoot);
    bool busy = u.loading || u.uploading;
    ImGui::BeginDisabled(busy);
#ifndef __ANDROID__
    if (ImGui::Button("Add zip / file...")) { auto f = openFileDialog("Cheats and patches", "*.zip;*.json;*.shn;*.mc4;*.xml"); if (!f.empty()) u.add({f}); }
    ImGui::SameLine();
    if (ImGui::Button("Add folder...")) { auto f = pickFolderDialog(); if (!f.empty()) u.add({f}); }
    ImGui::SameLine();
#endif
    ImGui::BeginDisabled(a.localSel.empty());
    if (ImGui::Button("Add selection from Files tab")) {
        std::vector<std::string> v;
        for (auto& n : a.localSel) v.push_back(p2u8(u8p(a.cfg.localDir) / u8p(n)));
        u.add(v);
    }
    ImGui::EndDisabled();
    ImGui::SameLine(); if (ImGui::Button("Clear##ch")) u.clear();
    ImGui::EndDisabled();
#ifndef __ANDROID__
    ImGui::SameLine(); ImGui::TextDisabled("or drop files on this window");
#endif

    ImGui::SetNextItemWidth(200 * a.cfg.uiScale); InputStr("Filter (e.g. CUSA04762)", &a.cheatFilter);
    NowPlaying np = a.games.nowPlaying();
    if (np.valid) { ImGui::SameLine(); if (ImGui::SmallButton(("Only " + np.title + "##np").c_str())) a.cheatFilter = np.titleId; }
    if (!a.cheatFilter.empty()) { ImGui::SameLine(); if (ImGui::SmallButton("Show all##ch")) a.cheatFilter.clear(); }

    static std::vector<std::string> all, multi; static std::string lastFilter; static uint64_t lastVer = ~0ull;
    if (uint64_t v = u.version; v != lastVer || lastFilter != a.cheatFilter) {
        lastVer = v; lastFilter = a.cheatFilter; all = u.match(a.cheatFilter); multi = u.match(a.cheatFilter, true);
    }
    const std::vector<std::string>& keys = all;
    bool conn = a.ftp.state() == ConnState::Connected;
    ImGui::BeginDisabled(!conn || busy || keys.empty());
    if (ImGui::Button(strfmt("Upload %zu files to PS4###chup", keys.size()).c_str())) {
        char ts[32]; time_t t = time(nullptr); strftime(ts, sizeof ts, "%Y%m%d-%H%M%S", localtime(&t));
        u.upload(a.ftp, keys, p2u8(u8p(exeDir()) / "cheat_backups" / ts));
    }
    ImGui::EndDisabled();
    if (u.uploading) {
        ImGui::SameLine(); if (ImGui::Button("Cancel##ch")) a.ftp.cancelAll();
        ImGui::SameLine(); size_t d = u.done, n = u.total;
        ImGui::ProgressBar(n ? (float)d / n : 0.f, ImVec2(-1, 0), strfmt("%zu / %zu", d, n).c_str());
    } else if (!conn) { ImGui::SameLine(); ImGui::TextDisabled("Connect to the PS4 first."); }
    { std::lock_guard<std::mutex> l(u.m); if (!u.status.empty()) ImGui::TextWrapped("%s", u.status.c_str()); }

    if (!multi.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.2f, 1), "%zu files come in more than one version. Check the picked version before uploading.", multi.size());
        ImGui::SameLine(); ImGui::Checkbox("Show only these", &a.cheatChoicesOnly);
    }
    const std::vector<std::string>& rows = a.cheatChoicesOnly && !multi.empty() ? multi : all;

    std::string chKey; int chOpt = -1;
    if (ImGui::BeginTable("ct", 3, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Goes to", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 90 * a.cfg.uiScale);
        ImGui::TableSetupColumn("From (pick one when several files share a name)", ImGuiTableColumnFlags_WidthStretch, 1.5f);
        ImGui::TableHeadersRow();
        std::lock_guard<std::mutex> l(u.m);
        ImGuiListClipper clip; clip.Begin((int)rows.size(), ImGui::GetFrameHeightWithSpacing());
        while (clip.Step()) for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++) {
            ImGui::TableNextRow(0, ImGui::GetFrameHeightWithSpacing());
            auto it = u.files.find(rows[i]); if (it == u.files.end()) continue;
            CheatFile& f = it->second; const CheatOption& cur = f.options[f.pick];
            ImGui::PushID(rows[i].c_str());
            ImGui::TableNextColumn(); ImGui::TextUnformatted(f.dest.c_str());
            ImGui::TableNextColumn(); ImGui::TextUnformatted(humanSize(cur.data->size()).c_str());
            ImGui::TableNextColumn();
            if (f.options.size() == 1) ImGui::TextDisabled("%s", cur.source.c_str());
            else {
                ImGui::BeginDisabled(busy);
                ImGui::SetNextItemWidth(-1);
                auto label = [](const CheatOption& o) {
                    std::string v = o.variant; for (auto& x : o.also) v += "  =  " + x;
                    return v.empty() ? o.source : v + "  |  " + o.source;
                };
                if (ImGui::BeginCombo("##opt", label(cur).c_str())) {
                    for (int o = 0; o < (int)f.options.size(); o++)
                        if (ImGui::Selectable((label(f.options[o]) + "##" + std::to_string(o)).c_str(), o == f.pick)) { chKey = rows[i]; chOpt = o; }
                    ImGui::EndCombo();
                } else if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", cur.source.c_str());
                ImGui::EndDisabled();
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (chOpt >= 0) u.choose(chKey, chOpt);
}

// ============================================================ settings tab
static void drawSettingsTab(App& a) {
    auto& c = a.cfg.ftp; auto& f = a.games.cfg;
    ImGui::SeparatorText("FTP connection (stability)");
    ImGui::SetNextItemWidth(120); ImGui::InputInt("Timeout (ms)", &c.timeoutMs, 1000); Help("How long to wait for the PS4 before treating the link as dead and reconnecting.");
    ImGui::SetNextItemWidth(120); ImGui::InputInt("Keepalive NOOP (s, 0=off)", &c.keepaliveSec, 5);
    ImGui::SetNextItemWidth(120); ImGui::InputInt("Max reconnect attempts", &c.maxRetries, 1);
    ImGui::Checkbox("Use control IP for passive data (fixes wrong PASV IP)", &c.forceControlIp);
    ImGui::Checkbox("Log FTP commands", &c.logCommands);
    if (ImGui::Button("Apply to live session")) a.ftp.setConfig(c);

    ImGui::SeparatorText("fPKG builder");
    ImGui::SetNextItemWidth(500); InputStr("Work folder", &f.workDir); ImGui::SameLine(); if (ImGui::Button("...##wd")) { auto d = pickFolderDialog(); if (!d.empty()) f.workDir = d; }
    ImGui::SetNextItemWidth(200); InputStr("Save fPKGs on the PS4 in", &f.ps4Dir);
    for (const char* d : {"/data/pkg", "/mnt/usb0", "/mnt/usb1"}) { ImGui::SameLine(); if (ImGui::SmallButton(d)) f.ps4Dir = d; }
    ImGui::SetNextItemWidth(500); InputStr("PKG tool exe (blank = built in)", &f.pkgTool); ImGui::SameLine(); if (ImGui::Button("...##pt")) { auto d = openFileDialog("Programs", "*.exe"); if (!d.empty()) f.pkgTool = d; }
    ImGui::SetNextItemWidth(500); InputStr("PKG command", &f.pkgCmd);
    ImGui::SameLine(); if (ImGui::SmallButton("PkgTool preset")) f.pkgCmd = "\"{tool}\" pkg_build \"{gp4}\" \"{out}\"";
    ImGui::SameLine(); if (ImGui::SmallButton("orbis-pub-cmd preset")) f.pkgCmd = "\"{tool}\" img_create --oformat pkg --skip_digest --no_progress_bar \"{gp4}\" \"{out}\"";
    ImGui::SetNextItemWidth(500); InputStr("fSELF command (optional)", &f.fselfCmd);
    Help("Run on every decrypted ELF before packing, e.g.\npython make_fself.py \"{in}\" \"{out}\"\nLeave empty to use the built-in signer.");
    ImGui::SetNextItemWidth(500); InputStr("Excluded files (;)", &f.excludes);
    ImGui::Checkbox("Merge installed update (patch0) into the dump", &f.mergePatch);

    ImGui::SeparatorText("Install");
    ImGui::SetNextItemWidth(100); ImGui::InputInt("PC HTTP port", &f.httpPort, 0);
    ImGui::SetNextItemWidth(100); ImGui::InputInt("Remote PKG Installer port", &f.rpiPort, 0);
    ImGui::SetNextItemWidth(160); InputStr("PC IP (blank = auto)", &f.pcIp);
    ImGui::TextDisabled("Allow this program through Windows Firewall so the PS4 can download from the PC.");

    ImGui::SeparatorText("UI");
    ImGui::SetNextItemWidth(120); ImGui::SliderFloat("UI scale (restart)", &a.cfg.uiScale, 0.75f, 2.0f, "%.2f");
    if (ImGui::Button("Save settings")) { saveCfg(a.cfg, f); LOGOK("Settings saved to %s", iniPath().c_str()); }
}

// ============================================================ main
static void applyStyle(float scale) {
    ImGui::StyleColorsDark();
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 0; s.FrameRounding = 4; s.GrabRounding = 4; s.TabRounding = 4; s.ChildRounding = 4;
    s.FramePadding = ImVec2(8, 5); s.ItemSpacing = ImVec2(8, 6);
    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.10f, 0.11f, 0.13f, 1);
    c[ImGuiCol_ChildBg] = ImVec4(0.12f, 0.13f, 0.15f, 1);
    c[ImGuiCol_Header] = ImVec4(0.20f, 0.35f, 0.60f, 0.8f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.25f, 0.42f, 0.70f, 0.8f);
    c[ImGuiCol_Button] = ImVec4(0.20f, 0.33f, 0.55f, 1);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.26f, 0.42f, 0.68f, 1);
    c[ImGuiCol_Tab] = ImVec4(0.15f, 0.20f, 0.30f, 1);
    c[ImGuiCol_TabActive] = ImVec4(0.22f, 0.36f, 0.60f, 1);
    s.ScaleAllSizes(scale);
}

int main(int, char**) {
    netInit();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) { fprintf(stderr, "SDL_Init: %s\n", SDL_GetError()); return 1; }
    SDL_SetHint(SDL_HINT_IME_SHOW_UI, "1");
    SDL_Window* win = SDL_CreateWindow("PS4 FTP Studio", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1400, 860,
                                       SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!win) return 1;
    g_ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_PRESENTVSYNC | SDL_RENDERER_ACCELERATED);
    if (!g_ren) g_ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    static std::string imguiIni = p2u8(u8p(exeDir()) / "ps4ftpstudio_layout.ini");
    io.IniFilename = imguiIni.c_str();

    auto* app = new App();  // heap: large object, lives for program lifetime
    App& a = *app;
    bool firstRun = fileSize(iniPath()) <= 0;
    loadCfg(a.cfg, a.games.cfg);
#ifdef __ANDROID__
    if (firstRun) { float dpi = 0; if (SDL_GetDisplayDPI(0, &dpi, nullptr, nullptr) == 0 && dpi > 0) a.cfg.uiScale = std::max(1.5f, std::min(3.0f, dpi / 160.f)); }
#else
    (void)firstRun;
#endif
    a.ftp.setConfig(a.cfg.ftp);
    applyStyle(a.cfg.uiScale);
    float fs = 15.0f * a.cfg.uiScale;
    const char* fonts[] = {"C:\\Windows\\Fonts\\segoeui.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/system/fonts/Roboto-Regular.ttf", "/system/fonts/DroidSans.ttf"};
    bool fontOk = false;
    for (auto f : fonts) if (fileSize(f) > 0 && io.Fonts->AddFontFromFileTTF(f, fs)) { fontOk = true; break; }
    if (!fontOk) { ImFontConfig fc; fc.SizePixels = 13.0f * a.cfg.uiScale; io.Fonts->AddFontDefault(&fc); }
    for (auto f : fonts) if (fileSize(f) > 0 && (g_bigFont = io.Fonts->AddFontFromFileTTF(f, fs * 1.45f))) break;
    if (!g_bigFont) { ImFontConfig fc; fc.SizePixels = 20.0f * a.cfg.uiScale; g_bigFont = io.Fonts->AddFontDefault(&fc); }

    ImGui_ImplSDL2_InitForSDLRenderer(win, g_ren);
    ImGui_ImplSDLRenderer2_Init(g_ren);
    LOGI("PS4 FTP Studio ready. GoldHEN FTP = port 2121, ftps4 payload = 1337.");

    bool done = false;
    while (!done) {
        SDL_Event ev;
        static std::vector<std::string> dropped;  // files dropped on the Cheats tab
        static uint64_t lastInput = 0;
        if (nowMs() - lastInput > 1000) SDL_WaitEventTimeout(nullptr, 50);  // idle: 20 fps is enough for progress bars
        while (SDL_PollEvent(&ev)) {
            lastInput = nowMs();
            ImGui_ImplSDL2_ProcessEvent(&ev);
            if (ev.type == SDL_QUIT) done = true;
            if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_CLOSE && ev.window.windowID == SDL_GetWindowID(win)) done = true;
            if (ev.type == SDL_DROPFILE) {  // drag files from Explorer onto the window -> upload to current PS4 dir
                std::string f = ev.drop.file; SDL_free(ev.drop.file);
                if (a.cheatsTabOpen) dropped.push_back(f);
                else if (a.ftp.state() == ConnState::Connected) {
                    std::error_code ec; bool dir = fs::is_directory(u8p(f), ec);
                    a.ftp.queueUpload(f, joinRemote(a.remotePath, p2u8(u8p(f).filename())), dir);
                }
            }
        }
        if (!dropped.empty() && !a.cheatUp.loading && !a.cheatUp.uploading) { a.cheatUp.add(dropped); dropped.clear(); }
        if (SDL_GetWindowFlags(win) & SDL_WINDOW_MINIMIZED) { SDL_Delay(50); continue; }
        ImGui_ImplSDLRenderer2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        io.FontGlobalScale = a.cfg.textScale;
#ifdef __ANDROID__
        if (io.WantTextInput && !SDL_IsTextInputActive()) SDL_StartTextInput();
        else if (!io.WantTextInput && SDL_IsTextInputActive()) SDL_StopTextInput();
#endif
        ImGui::NewFrame();

        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->WorkPos); ImGui::SetNextWindowSize(vp->WorkSize);
        ImGui::Begin("main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings);
        applyDbg(a);
        drawTopBar(a);
        ImGui::Separator();
        if (ImGui::BeginTabBar("tabs")) {
            if (ImGui::BeginTabItem("Files")) { drawFilesTab(a); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Games / fPKG")) { drawGamesTab(a); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Live Memory", nullptr, a.gotoMemTab ? ImGuiTabItemFlags_SetSelected : 0)) { drawMemoryTab(a); ImGui::EndTabItem(); }
            a.gotoMemTab = false;
            a.cheatsTabOpen = ImGui::BeginTabItem("Cheats");
            if (a.cheatsTabOpen) { drawCheatsTab(a); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Payload")) { drawPayloadTab(a); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Settings")) { drawSettingsTab(a); ImGui::EndTabItem(); }
            if (ImGui::BeginTabItem("Log")) { drawLog(a); ImGui::EndTabItem(); }
            ImGui::EndTabBar();
        }
        ImGui::End();

        ImGui::Render();
        SDL_RenderSetScale(g_ren, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
        SDL_SetRenderDrawColor(g_ren, 20, 22, 26, 255);
        SDL_RenderClear(g_ren);
        ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), g_ren);
        SDL_RenderPresent(g_ren);
    }

    saveCfg(a.cfg, a.games.cfg);
    a.liveRun = false;
    if (a.liveTh.joinable()) a.liveTh.join();
    a.scan.cancel(); a.scan.wait();
    if (a.dbgTh.joinable()) a.dbgTh.join();
    a.ftp.disconnect();
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(g_ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    std::_Exit(0);  // skip destructors of detached network threads
}

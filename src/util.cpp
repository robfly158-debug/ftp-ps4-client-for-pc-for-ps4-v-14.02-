#include "util.h"
#ifdef __ANDROID__
#include <SDL.h>
#include <SDL_system.h>
#endif
#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <ctime>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shellapi.h>
#else
#include <unistd.h>
#include <sys/wait.h>
#endif

// ---------------- logging ----------------
Log& Log::get() { static Log l; return l; }
void Log::add(LogLevel l, const std::string& s) {
    std::lock_guard<std::mutex> g(m_);  // also covers localtime's shared buffer
    std::time_t t = std::time(nullptr);
    char tb[16];
    std::strftime(tb, sizeof tb, "%H:%M:%S", std::localtime(&t));
    lines_.push_back({l, s, tb});
    if (lines_.size() > 5000) lines_.erase(lines_.begin(), lines_.begin() + 1000);
    ver_++;
}
std::vector<LogLine> Log::snapshot() { std::lock_guard<std::mutex> g(m_); return lines_; }
void Log::clear() { std::lock_guard<std::mutex> g(m_); lines_.clear(); ver_++; }

void logf(LogLevel l, const char* fmt, ...) {
    char buf[4096];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    Log::get().add(l, buf);
}

// ---------------- strings ----------------
std::string strfmt(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt);
    va_list ap2; va_copy(ap2, ap);
    int n = vsnprintf(nullptr, 0, fmt, ap);
    va_end(ap);
    std::string s(n > 0 ? n : 0, '\0');
    if (n > 0) vsnprintf(&s[0], n + 1, fmt, ap2);
    va_end(ap2);
    return s;
}
std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}
std::string toLower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }
bool startsWith(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }
bool endsWith(const std::string& s, const std::string& p) { return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0; }
std::vector<std::string> split(const std::string& s, char d) {
    std::vector<std::string> r; std::string cur;
    for (char c : s) { if (c == d) { r.push_back(cur); cur.clear(); } else cur += c; }
    r.push_back(cur); return r;
}
std::string humanSize(uint64_t n) {
    const char* u[] = {"B", "KB", "MB", "GB", "TB"};
    double v = (double)n; int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; i++; }
    return i == 0 ? strfmt("%llu B", (unsigned long long)n) : strfmt("%.2f %s", v, u[i]);
}
std::string joinRemote(const std::string& dir, const std::string& name) {
    if (dir.empty() || dir == "/") return "/" + name;
    return endsWith(dir, "/") ? dir + name : dir + "/" + name;
}
std::string remoteParent(const std::string& p) {
    if (p.empty() || p == "/") return "/";
    std::string s = p; if (endsWith(s, "/")) s.pop_back();
    size_t i = s.find_last_of('/');
    if (i == std::string::npos || i == 0) return "/";
    return s.substr(0, i);
}
std::string remoteBase(const std::string& p) {
    std::string s = p; if (s.size() > 1 && endsWith(s, "/")) s.pop_back();
    size_t i = s.find_last_of('/');
    return i == std::string::npos ? s : s.substr(i + 1);
}
std::string replaceAll(std::string s, const std::string& a, const std::string& b) {
    if (a.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(a, pos)) != std::string::npos) { s.replace(pos, a.size(), b); pos += b.size(); }
    return s;
}

// ---------------- files ----------------
fs::path u8p(const std::string& s) {
#if defined(__cpp_char8_t)
    return fs::path(std::u8string(s.begin(), s.end()));
#else
    return fs::u8path(s);
#endif
}
std::string p2u8(const fs::path& p) {
    auto u = p.u8string();
    return std::string(u.begin(), u.end());
}
FILE* ufopen(const std::string& utf8, const char* mode) {
#ifdef _WIN32
    std::wstring wm(mode, mode + strlen(mode));
    return _wfopen(u8p(utf8).wstring().c_str(), wm.c_str());
#else
    return fopen(utf8.c_str(), mode);
#endif
}
bool fileSeek64(FILE* f, uint64_t off) {
#ifdef _WIN32
    return _fseeki64(f, (long long)off, SEEK_SET) == 0;
#else
    return fseeko(f, (off_t)off, SEEK_SET) == 0;
#endif
}
int64_t fileSize(const std::string& utf8) {
    std::error_code ec;
    auto p = u8p(utf8);
    if (!fs::is_regular_file(p, ec)) return -1;
    auto n = fs::file_size(p, ec);
    return ec ? -1 : (int64_t)n;
}
std::string exeDir() {
#if defined(__ANDROID__)
    // app-specific external folder (/storage/emulated/0/Android/data/<pkg>/files): writable, visible in file managers
    const char* p = SDL_AndroidGetExternalStoragePath();
    if (!p) p = SDL_AndroidGetInternalStoragePath();
    return p ? p : ".";
#elif defined(_WIN32)
    wchar_t b[MAX_PATH * 2]; GetModuleFileNameW(nullptr, b, MAX_PATH * 2);
    return p2u8(fs::path(b).parent_path());
#else
    char b[4096]; ssize_t n = readlink("/proc/self/exe", b, sizeof b - 1);
    if (n <= 0) return ".";
    b[n] = 0; return p2u8(fs::path(b).parent_path());
#endif
}
bool readWholeFile(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = ufopen(path, "rb"); if (!f) return false;
    out.clear(); uint8_t buf[65536]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
    fclose(f); return true;
}
bool writeWholeFile(const std::string& path, const void* d, size_t n) {
    FILE* f = ufopen(path, "wb"); if (!f) return false;
    bool ok = n == 0 || fwrite(d, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}
uint64_t nowMs() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ---------------- platform ----------------
#ifdef _WIN32
static std::wstring w(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring r(n, 0); MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &r[0], n); return r;
}
static std::string u(const std::wstring& s) {
    if (s.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string r(n, 0); WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &r[0], n, nullptr, nullptr); return r;
}

int runProcess(const std::string& cmdline, const std::function<void(const std::string&)>& cb, const std::string& cwd) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{}; si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring cl = w(cmdline);
    std::wstring wcwd = w(cwd);
    BOOL ok = CreateProcessW(nullptr, &cl[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                             cwd.empty() ? nullptr : wcwd.c_str(), &si, &pi);
    CloseHandle(wr);
    if (!ok) { CloseHandle(rd); cb(strfmt("CreateProcess failed (error %lu)", GetLastError())); return -1; }
    std::string acc; char buf[4096]; DWORD n;
    while (ReadFile(rd, buf, sizeof buf, &n, nullptr) && n > 0) {
        acc.append(buf, n);
        size_t p;
        while ((p = acc.find_first_of("\r\n")) != std::string::npos) {
            std::string line = acc.substr(0, p); acc.erase(0, p + 1);
            if (!trim(line).empty()) cb(line);
        }
    }
    if (!trim(acc).empty()) cb(acc);
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return (int)code;
}

static std::string fileDlg(bool save, const char* desc, const char* spec, const char* defName) {
    std::wstring filter = w(desc); filter.push_back(0); filter += w(spec); filter.push_back(0);
    filter += L"All files"; filter.push_back(0); filter += L"*.*"; filter.push_back(0); filter.push_back(0);
    wchar_t file[MAX_PATH * 4] = {0};
    if (defName) { std::wstring d = w(defName); wcsncpy(file, d.c_str(), MAX_PATH * 4 - 1); }
    OPENFILENAMEW of{}; of.lStructSize = sizeof of; of.lpstrFilter = filter.c_str();
    of.lpstrFile = file; of.nMaxFile = MAX_PATH * 4;
    of.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    BOOL r = save ? GetSaveFileNameW(&of) : GetOpenFileNameW(&of);
    return r ? u(file) : "";
}
std::string openFileDialog(const char* d, const char* s) { return fileDlg(false, d, s, nullptr); }
std::string saveFileDialog(const char* d, const char* s, const char* n) { return fileDlg(true, d, s, n); }
std::string pickFolderDialog() {
    BROWSEINFOW bi{}; bi.lpszTitle = L"Select folder"; bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return "";
    wchar_t path[MAX_PATH * 2]; std::string r;
    if (SHGetPathFromIDListW(pidl, path)) r = u(path);
    CoTaskMemFree(pidl); return r;
}
void openInExplorer(const std::string& path) { ShellExecuteW(nullptr, L"open", w(path).c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
std::vector<std::string> listDrives() {
    std::vector<std::string> r; DWORD m = GetLogicalDrives();
    for (int i = 0; i < 26; i++) if (m & (1u << i)) r.push_back(strfmt("%c:\\", 'A' + i));
    return r;
}
#else
int runProcess(const std::string& cmdline, const std::function<void(const std::string&)>& cb, const std::string& cwd) {
    std::string c = cwd.empty() ? cmdline : "cd '" + cwd + "' && " + cmdline;
    FILE* p = popen((c + " 2>&1").c_str(), "r");
    if (!p) return -1;
    char buf[4096];
    while (fgets(buf, sizeof buf, p)) { std::string l = trim(buf); if (!l.empty()) cb(l); }
    int st = pclose(p);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
std::string openFileDialog(const char*, const char*) { return ""; }
std::string saveFileDialog(const char*, const char*, const char*) { return ""; }
std::string pickFolderDialog() { return ""; }
void openInExplorer(const std::string& path) {
#ifndef __ANDROID__
    std::system(("xdg-open '" + path + "' &").c_str());
#else
    (void)path;
#endif
}
std::vector<std::string> listDrives() {
#ifdef __ANDROID__
    return {"/storage/emulated/0", "/storage/emulated/0/Download", exeDir()};
#else
    return {"/"};
#endif
}
#endif

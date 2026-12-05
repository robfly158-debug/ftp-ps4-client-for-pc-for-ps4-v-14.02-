// Shared helpers: logging, string utils, platform glue (UTF-8 paths, process runner, dialogs).
#pragma once
#include <cstdint>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include <filesystem>

namespace fs = std::filesystem;

// ---------------- logging ----------------
enum class LogLevel { Info, Ok, Warn, Error, Cmd, Reply };
struct LogLine { LogLevel lvl; std::string text; std::string time; };

class Log {
public:
    static Log& get();
    void add(LogLevel l, const std::string& s);
    std::vector<LogLine> snapshot();
    void clear();
    uint64_t version() const { return ver_; }
private:
    std::mutex m_;
    std::vector<LogLine> lines_;
    uint64_t ver_ = 0;
};
void logf(LogLevel l, const char* fmt, ...);
#define LOGI(...) logf(LogLevel::Info, __VA_ARGS__)
#define LOGOK(...) logf(LogLevel::Ok, __VA_ARGS__)
#define LOGW(...) logf(LogLevel::Warn, __VA_ARGS__)
#define LOGE(...) logf(LogLevel::Error, __VA_ARGS__)

// ---------------- strings ----------------
std::string strfmt(const char* fmt, ...);
std::string trim(const std::string& s);
std::string toLower(std::string s);
bool startsWith(const std::string& s, const std::string& p);
bool endsWith(const std::string& s, const std::string& p);
std::vector<std::string> split(const std::string& s, char d);
std::string humanSize(uint64_t n);
std::string joinRemote(const std::string& dir, const std::string& name);
std::string remoteParent(const std::string& p);
std::string remoteBase(const std::string& p);
std::string replaceAll(std::string s, const std::string& a, const std::string& b);

// ---------------- files (UTF-8 aware) ----------------
fs::path u8p(const std::string& s);
std::string p2u8(const fs::path& p);
FILE* ufopen(const std::string& utf8, const char* mode);
bool fileSeek64(FILE* f, uint64_t off);
int64_t fileSize(const std::string& utf8);  // -1 if missing
std::string exeDir();
bool readWholeFile(const std::string& path, std::vector<uint8_t>& out);
bool writeWholeFile(const std::string& path, const void* d, size_t n);

// ---------------- platform ----------------
// Run a command line, stream output lines to cb. Returns process exit code (-1 on spawn failure).
int runProcess(const std::string& cmdline, const std::function<void(const std::string&)>& cb, const std::string& cwd = "");
std::string openFileDialog(const char* filterDesc, const char* filterSpec);   // "" if cancelled
std::string saveFileDialog(const char* filterDesc, const char* filterSpec, const char* defName);
std::string pickFolderDialog();
void openInExplorer(const std::string& path);
std::vector<std::string> listDrives();
uint64_t nowMs();

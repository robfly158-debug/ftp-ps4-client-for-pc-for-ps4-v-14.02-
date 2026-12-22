// GoldHEN cheat uploader: reads cheat/patch files out of .zip archives (nested zips too) or folders,
// sorts them into the GoldHEN folders and uploads them over the shared FTP session.
#pragma once
#include "session.h"
#include <map>

struct CheatOption {              // one candidate file for a destination
    std::string source;           // "archive.zip / folder / file"
    std::string variant;          // folder name inside the archive, e.g. "Zombie Director's Cut mode always On"
    std::shared_ptr<std::vector<uint8_t>> data;
    std::vector<std::string> also;  // other variants in the same archive with exactly this content
};
struct CheatFile {
    std::string dest;             // relative to the GoldHEN folder, e.g. "cheats/json/CUSA00001_01.00.json"
    std::vector<CheatOption> options;
    int pick = 0;
};

class CheatUploader {
public:
    static constexpr const char* kRoot = "/user/data/GoldHEN";

    void add(const std::vector<std::string>& paths);  // zip, folder or single file; loads on a background thread
    void clear();
    // Pick an option. Files offering a variant with the same name from the same source type follow along.
    void choose(const std::string& dest, int option);
    std::vector<std::string> match(const std::string& filter, bool choicesOnly = false);  // destinations whose name contains filter
    void upload(FtpSession& s, const std::vector<std::string>& dests, const std::string& backupDir);

    std::mutex m;                              // guards files and status
    std::map<std::string, CheatFile> files;    // by lower-case destination
    std::string status;
    std::atomic<bool> loading{false}, uploading{false};
    std::atomic<uint64_t> version{0};          // changes when files are added or cleared
    std::atomic<size_t> done{0}, total{0};

    // Destination for a file, "" if it is not a cheat or patch.
    static std::string destFor(const std::string& name, const std::vector<uint8_t>& data);
    // Calls cb(path inside the zip, data) for each cheat-type entry. False + err if the zip is unreadable.
    static bool readZip(const std::vector<uint8_t>& zip, const std::function<void(const std::string&, std::vector<uint8_t>&&)>& cb, std::string& err, int depth = 0);

private:
    void setStatus(const std::string& s) { std::lock_guard<std::mutex> g(m); status = s; }
};

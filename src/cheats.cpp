#include "cheats.h"
#include "util.h"
#include "stb_image.h"  // zlib inflate
#include <algorithm>
#include <cctype>

static const size_t kMaxCheat = 16u << 20, kMaxNested = 256u << 20;

static std::string extOf(const std::string& name) {
    size_t d = name.rfind('.');
    return d == std::string::npos ? "" : toLower(name.substr(d + 1));
}
static bool isCheatExt(const std::string& e) { return e == "json" || e == "shn" || e == "mc4" || e == "xml"; }

// PS4 title IDs start the file name: 4 letters + 5 digits (CUSA04762...)
static bool hasTitleId(const std::string& n) {
    if (n.size() < 9) return false;
    for (int i = 0; i < 9; i++) if (i < 4 ? !isalpha((unsigned char)n[i]) : !isdigit((unsigned char)n[i])) return false;
    return true;
}

std::string CheatUploader::destFor(const std::string& name, const std::vector<uint8_t>& data) {
    std::string e = extOf(name);
    if (!isCheatExt(e) || !hasTitleId(name) || data.empty() || name.find_first_of("/\\\r\n") != std::string::npos) return "";
    if (e != "xml") return "cheats/" + e + "/" + name;
    // game patches have a <Patch> root; other xml (e.g. decrypted .mc4.xml) is not used by GoldHEN
    static const char tag[] = "<Patch>";
    return std::search(data.begin(), data.end(), tag, tag + 7) != data.end() ? "patches/xml/" + name : "";
}

// ---------------- zip ----------------
static uint32_t le(const uint8_t* p, int n) { uint32_t v = 0; for (int i = n - 1; i >= 0; i--) v = v << 8 | p[i]; return v; }
static uint32_t crc32(const std::vector<uint8_t>& d) {
    static const std::vector<uint32_t> t = [] {
        std::vector<uint32_t> r(256);
        for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; r[i] = c; }
        return r;
    }();
    uint32_t c = ~0u;
    for (uint8_t b : d) c = t[(c ^ b) & 255] ^ (c >> 8);
    return ~c;
}

bool CheatUploader::readZip(const std::vector<uint8_t>& z, const std::function<void(const std::string&, std::vector<uint8_t>&&)>& cb, std::string& err, int depth) {
    if (z.size() < 22) { err = "not a zip file"; return false; }
    size_t e = z.size() - 22, stop = e > 65535 ? e - 65535 : 0;
    while (le(&z[e], 4) != 0x06054b50) { if (e == stop) { err = "not a zip file"; return false; } e--; }
    size_t count = le(&z[e + 10], 2), p = le(&z[e + 16], 4);
    if (count == 0xFFFF || p == 0xFFFFFFFFu) { err = "zip64 archives are not supported"; return false; }
    for (size_t i = 0; i < count; i++) {
        if (p + 46 > z.size() || le(&z[p], 4) != 0x02014b50) { err = "damaged zip file"; return false; }
        uint32_t flags = le(&z[p + 8], 2), method = le(&z[p + 10], 2), crc = le(&z[p + 16], 4);
        size_t csz = le(&z[p + 20], 4), usz = le(&z[p + 24], 4), nl = le(&z[p + 28], 2);
        size_t next = p + 46 + nl + le(&z[p + 30], 2) + le(&z[p + 32], 2), lh = le(&z[p + 42], 4);
        if (next > z.size()) { err = "damaged zip file"; return false; }
        std::string name((const char*)&z[p + 46], nl);
        p = next;
        std::string ext = extOf(name);
        bool nested = ext == "zip" && depth < 2;
        if (!nested && !isCheatExt(ext)) continue;
        if (usz == 0 || usz > (nested ? kMaxNested : kMaxCheat)) continue;
        if (flags & 1) { err = "password-protected zip"; return false; }
        if (lh + 30 > z.size() || le(&z[lh], 4) != 0x04034b50) { err = "damaged zip file"; return false; }
        size_t off = lh + 30 + le(&z[lh + 26], 2) + le(&z[lh + 28], 2);
        if (off > z.size() || csz > z.size() - off) { err = "damaged zip file"; return false; }
        std::vector<uint8_t> d(usz);
        bool ok = false;
        if (method == 0 && csz == usz) { std::copy(z.begin() + off, z.begin() + off + csz, d.begin()); ok = true; }
        else if (method == 8) ok = stbi_zlib_decode_noheader_buffer((char*)d.data(), (int)usz, (const char*)&z[off], (int)csz) == (int)usz;
        if (!ok || crc32(d) != crc) { err = "cannot unpack " + name; return false; }
        if (nested) {
            if (!readZip(d, [&](const std::string& n, std::vector<uint8_t>&& x) { cb(name + "/" + n, std::move(x)); }, err, depth + 1)) return false;
        } else cb(name, std::move(d));
    }
    return true;
}

// ---------------- selection ----------------
void CheatUploader::clear() {
    std::lock_guard<std::mutex> g(m);
    files.clear(); status.clear(); done = total = 0; version++;
}

void CheatUploader::add(const std::vector<std::string>& paths) {
    if (paths.empty() || loading.exchange(true)) return;
    setStatus("Reading files...");
    std::thread([this, paths] {
        std::map<std::string, CheatFile> found;
        std::string errs;
        for (auto pi = paths.rbegin(); pi != paths.rend(); ++pi) {  // last one added is the default
            const std::string& path = *pi;
            std::string label = p2u8(u8p(path).filename());
            auto take = [&](const std::string& inner, std::vector<uint8_t>&& d) {
                std::string in = replaceAll(inner, "\\", "/"), name = remoteBase(in), dest = destFor(name, d);
                if (dest.empty()) return;
                auto& f = found[toLower(dest)];
                if (f.dest.empty()) f.dest = dest;
                std::string dir = in.size() > name.size() ? in.substr(0, in.size() - name.size() - 1) : "", variant = remoteBase(dir);
                for (auto& o : f.options) if (*o.data == d) {  // identical copy
                    if (startsWith(o.source, label + " / ") && !variant.empty() && variant != o.variant && std::find(o.also.begin(), o.also.end(), variant) == o.also.end()) o.also.push_back(variant);
                    return;
                }
                f.options.push_back({label + (in == label ? "" : " / " + in), variant, std::make_shared<std::vector<uint8_t>>(std::move(d)), {}});
            };
            auto takeDisk = [&](const std::string& full, const std::string& rel) {
                std::string ext = extOf(full), err;
                int64_t sz = fileSize(full);
                std::vector<uint8_t> d;
                if (ext == "zip") {
                    if (sz > (int64_t)kMaxNested) err = "zip is too big";
                    else if (!readWholeFile(full, d)) err = "cannot read file";
                    else readZip(d, [&](const std::string& n, std::vector<uint8_t>&& x) { take((rel == label ? "" : rel + "/") + n, std::move(x)); }, err);
                } else if (isCheatExt(ext) && sz > 0 && sz <= (int64_t)kMaxCheat) {
                    if (readWholeFile(full, d)) take(rel, std::move(d)); else err = "cannot read file";
                }
                if (!err.empty()) { LOGE("Cheats: %s: %s", full.c_str(), err.c_str()); errs += "  " + rel + ": " + err + "."; }
            };
            std::error_code ec;
            try {
                if (fs::is_directory(u8p(path), ec)) {
                    for (fs::recursive_directory_iterator it(u8p(path), fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
                        std::error_code e2;
                        if (it->is_regular_file(e2)) takeDisk(p2u8(it->path()), replaceAll(p2u8(it->path().lexically_relative(u8p(path))), "\\", "/"));
                    }
                    if (ec) errs += "  " + label + ": " + ec.message() + ".";
                } else takeDisk(path, label);
            } catch (const std::exception& ex) { errs += "  " + label + ": " + ex.what() + "."; }
        }
        {
            std::lock_guard<std::mutex> g(m);
            for (auto& kv : found) {
                auto& f = files[kv.first];
                f.dest = kv.second.dest;
                for (auto& n : kv.second.options)  // newest archive goes first and is the default
                    f.options.erase(std::remove_if(f.options.begin(), f.options.end(), [&](const CheatOption& o) { return *o.data == *n.data; }), f.options.end());
                f.options.insert(f.options.begin(), kv.second.options.begin(), kv.second.options.end());
                f.pick = 0;
            }
            version++;
            status = strfmt("Found %zu cheat/patch files.", found.size()) + errs;
        }
        LOGI("Cheats: found %zu files", found.size());
        loading = false;
    }).detach();
}

void CheatUploader::choose(const std::string& key, int option) {
    std::lock_guard<std::mutex> g(m);
    auto it = files.find(key);
    if (it == files.end() || option < 0 || option >= (int)it->second.options.size()) return;
    it->second.pick = option;
    const CheatOption& c = it->second.options[option];
    if (c.variant.empty() || !c.also.empty()) return;
    std::string archive = c.source.substr(0, c.source.find(" / "));
    for (auto& kv : files) for (size_t i = 0; i < kv.second.options.size(); i++) {
        auto& o = kv.second.options[i];
        if (&kv.second != &it->second && (o.variant == c.variant || std::find(o.also.begin(), o.also.end(), c.variant) != o.also.end()) && o.source.substr(0, o.source.find(" / ")) == archive) { kv.second.pick = (int)i; break; }
    }
}

std::vector<std::string> CheatUploader::match(const std::string& filter, bool choicesOnly) {
    std::string f = toLower(trim(filter));
    std::vector<std::string> r;
    std::lock_guard<std::mutex> g(m);
    for (auto& kv : files) if ((!choicesOnly || kv.second.options.size() > 1) && kv.first.find(f) != std::string::npos) r.push_back(kv.first);
    return r;
}

// ---------------- upload ----------------
void CheatUploader::upload(FtpSession& session, const std::vector<std::string>& keys, const std::string& backupDir) {
    if (keys.empty() || uploading.exchange(true)) return;
    struct Job { std::string dest; std::shared_ptr<std::vector<uint8_t>> data; };
    auto jobs = std::make_shared<std::vector<Job>>();
    {
        std::lock_guard<std::mutex> g(m);
        for (auto& k : keys) { auto it = files.find(k); if (it != files.end()) jobs->push_back({it->second.dest, it->second.options[it->second.pick].data}); }
        status = "Uploading...";
    }
    done = 0; total = jobs->size();
    // Disconnect drops queued tasks without running them; the guard still clears the uploading flag.
    auto guard = std::shared_ptr<void>(nullptr, [this](void*) { uploading = false; });
    session.post([this, jobs, backupDir, guard](FtpSession& s) {
        s.setBusy("Uploading cheats");
        struct Quiet { FtpClient& c; Quiet(FtpClient& x) : c(x) { c.quiet = true; } ~Quiet() { c.quiet = false; } } quiet(s.client());
        const std::string root = kRoot;
        for (const char* d : {"", "/cheats", "/cheats/json", "/cheats/shn", "/cheats/mc4", "/patches", "/patches/xml"})
            if (s.withRetry("MKD", [&](FtpClient& c) { return c.simple("MKD " + root + d); }) == FtpErr::Net) { setStatus("Upload stopped: connection lost."); return; }

        auto listDirs = [&](std::map<std::string, uint64_t>& out) {
            out.clear();
            std::map<std::string, bool> dirs;
            for (auto& j : *jobs) dirs[remoteParent(joinRemote(root, j.dest))] = true;
            for (auto& d : dirs) {
                std::vector<FtpEntry> v;
                if (s.withRetry("LIST", [&](FtpClient& c) { return c.list(d.first, v); }) != FtpErr::Ok) { LOGE("Cheats: cannot list %s", d.first.c_str()); return false; }
                for (auto& e : v) if (!e.isDir) out[joinRemote(d.first, e.name)] = e.size;
            }
            return true;
        };
        std::map<std::string, uint64_t> have;
        if (!listDirs(have)) { setStatus("Upload stopped: cannot read the GoldHEN folder on the PS4."); return; }

        size_t sent = 0, same = 0, backed = 0, failed = 0;
        std::vector<const Job*> check;
        for (auto& j : *jobs) {
            if (s.cancelFlag) break;
            std::string remote = joinRemote(root, j.dest);
            if (have.count(remote)) {  // never overwrite something we have not saved
                std::vector<uint8_t> old;
                if (!s.downloadToMemory(remote, old)) {
                    if (s.cancelFlag || !s.client().connected()) break;
                    LOGE("Cheats: skipped %s, cannot back up the existing file", j.dest.c_str()); failed++; done++; continue;
                }
                if (old == *j.data) { same++; done++; continue; }
                fs::path bp = u8p(backupDir) / u8p(j.dest);
                std::error_code ec; fs::create_directories(bp.parent_path(), ec);
                if (!writeWholeFile(p2u8(bp), old.data(), old.size())) { LOGE("Cheats: skipped %s, cannot write backup", j.dest.c_str()); failed++; done++; continue; }
                backed++;
            }
            FtpErr e = s.withRetry("STOR", [&](FtpClient& c) {
                size_t pos = 0;
                return c.stor(remote, 0, [&](char* b, size_t n) -> int64_t {
                    n = std::min(n, j.data->size() - pos);
                    std::copy_n(j.data->data() + pos, n, b); pos += n; return (int64_t)n;
                }, &s.cancelFlag);
            });
            if (e == FtpErr::Cancelled || e == FtpErr::Net) break;
            if (e != FtpErr::Ok) { LOGE("Cheats: %s: %s", j.dest.c_str(), s.client().error().c_str()); failed++; }
            else { sent++; check.push_back(&j); }
            done++;
        }
        bool stopped = done < total;
        if (!stopped) {
            if (!listDirs(have)) { setStatus(strfmt("Uploaded %zu files, but could not verify them.", sent)); return; }
            for (auto* j : check) {
                auto it = have.find(joinRemote(root, j->dest));
                if (it == have.end() || it->second != j->data->size()) { LOGE("Cheats: %s has the wrong size on the PS4", j->dest.c_str()); failed++; sent--; }
            }
        }
        std::string r = strfmt("%s %zu uploaded, %zu already up to date, %zu failed.", stopped ? "Stopped early:" : failed ? "Finished with errors:" : "Done:", sent, same, failed);
        if (backed) r += strfmt(" %zu replaced files saved in ", backed) + backupDir;
        if (failed) r += " See the Log tab.";
        logf(stopped || failed ? LogLevel::Warn : LogLevel::Ok, "Cheats: %s", r.c_str());
        setStatus(r);
    });
}

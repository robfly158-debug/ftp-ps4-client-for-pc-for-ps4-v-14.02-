#include "fself.h"
#include <cstring>

static void sha256(const uint8_t* d, size_t n, uint8_t out[32]) {
    static const uint32_t K[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
    uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    auto rr = [](uint32_t x, int r) { return x >> r | x << (32 - r); };
    auto block = [&](const uint8_t* p) {
        uint32_t w[64], v[8];
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[i * 4] << 24 | p[i * 4 + 1] << 16 | p[i * 4 + 2] << 8 | p[i * 4 + 3];
        for (int i = 16; i < 64; i++) w[i] = w[i - 16] + (rr(w[i - 15], 7) ^ rr(w[i - 15], 18) ^ w[i - 15] >> 3) + w[i - 7] + (rr(w[i - 2], 17) ^ rr(w[i - 2], 19) ^ w[i - 2] >> 10);
        memcpy(v, h, sizeof v);
        for (int i = 0; i < 64; i++) {
            uint32_t a = v[7] + (rr(v[4], 6) ^ rr(v[4], 11) ^ rr(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K[i] + w[i];
            uint32_t b = (rr(v[0], 2) ^ rr(v[0], 13) ^ rr(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
            memmove(v + 1, v, 28); v[4] += a; v[0] = a + b;
        }
        for (int i = 0; i < 8; i++) h[i] += v[i];
    };
    size_t i = 0;
    for (; i + 64 <= n; i += 64) block(d + i);
    uint8_t t[128] = {0}; size_t r = n - i, tl = r < 56 ? 64 : 128;
    if (r) memcpy(t, d + i, r);
    t[r] = 0x80;
    for (int k = 0; k < 8; k++) t[tl - 1 - k] = (uint8_t)((uint64_t)n * 8 >> (8 * k));
    for (size_t k = 0; k < tl; k += 64) block(t + k);
    for (int k = 0; k < 32; k++) out[k] = (uint8_t)(h[k / 4] >> (24 - 8 * (k % 4)));
}

template <class T> static T rd(const std::vector<uint8_t>& v, size_t o) { T x; memcpy(&x, &v[o], sizeof x); return x; }
template <class T> static void put(std::vector<uint8_t>& v, T x) { const uint8_t* p = (const uint8_t*)&x; v.insert(v.end(), p, p + sizeof x); }
static uint64_t al(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

bool makeFself(const std::vector<uint8_t>& elf, std::vector<uint8_t>& out, std::string& err) {
    if (elf.size() < 0x40 || memcmp(elf.data(), "\x7f" "ELF\x02\x01", 6) != 0) { err = "not a 64-bit ELF"; return false; }
    uint64_t phoff = rd<uint64_t>(elf, 0x20);
    uint16_t phsz = rd<uint16_t>(elf, 0x36), phnum = rd<uint16_t>(elf, 0x38);
    if (phsz != 0x38 || !phnum || phoff > elf.size() || (uint64_t)phnum * 0x38 > elf.size() - phoff) { err = "bad program headers"; return false; }

    struct Entry { uint64_t props, off, size; const uint8_t* data; };
    std::vector<Entry> es;
    std::vector<uint8_t> version;
    for (uint32_t i = 0; i < phnum; i++) {
        size_t p = phoff + i * 0x38;
        uint32_t type = rd<uint32_t>(elf, p);
        uint64_t off = rd<uint64_t>(elf, p + 8), fsz = rd<uint64_t>(elf, p + 0x20);
        if (type == 0x6FFFFF01 && off <= elf.size() && fsz <= elf.size() - off) version.assign(elf.begin() + off, elf.begin() + off + fsz);  // PT_SCE_VERSION
        if (type != 1 && type != 0x61000010 && type != 0x61000000 && type != 0x6FFFFF00) continue;  // LOAD, SCE_RELRO, SCE_DYNLIBDATA, SCE_COMMENT
        if (off > elf.size() || fsz > elf.size() - off) { err = "ELF is cut short"; return false; }
        es.push_back({1ull << 2 | 1ull << 16 | (uint64_t)(es.size() + 1) << 20, 0, al(fsz, 0x4000) / 0x4000 * 0x20, nullptr});
        es.push_back({1ull << 2 | 1ull << 11 | 2ull << 12 | (uint64_t)i << 20, 0, fsz, elf.data() + off});
    }
    if (es.empty()) { err = "ELF has no loadable segments"; return false; }
    uint64_t hdr = al(0x20 + es.size() * 0x20 + 0x40 + phnum * 0x38, 0x10) + 0x40 + 0x30;
    uint64_t meta = es.size() * 0x50 + 0x50 + 0x100, off = hdr + meta;
    if (hdr > 0xFFFF || meta > 0xFFFF) { err = "too many segments"; return false; }
    for (auto& e : es) { e.off = off; off = al(off + e.size, 0x10); }

    out.clear(); out.reserve(off);
    put<uint32_t>(out, 0x1D3D154F); put<uint32_t>(out, 0x12010100); put<uint32_t>(out, 0x101);
    put<uint16_t>(out, (uint16_t)hdr); put<uint16_t>(out, (uint16_t)meta); put<uint64_t>(out, off);
    put<uint16_t>(out, (uint16_t)es.size()); put<uint16_t>(out, 0x22); put<uint32_t>(out, 0);
    for (auto& e : es) { put(out, e.props); put(out, e.off); put(out, e.size); put(out, e.size); }
    out.insert(out.end(), elf.begin(), elf.begin() + 0x40);
    out.insert(out.end(), elf.begin() + phoff, elf.begin() + phoff + phnum * 0x38);
    out.resize(al(out.size(), 0x10));
    put<uint64_t>(out, 0x3100000000000002ull); put<uint64_t>(out, 1); put<uint64_t>(out, 0); put<uint64_t>(out, 0);  // auth id, fake type
    uint8_t dg[32]; sha256(elf.data(), elf.size(), dg);
    out.insert(out.end(), dg, dg + 32);
    put<uint16_t>(out, 3); out.resize(out.size() + 0x2E);      // NPDRM control block
    out.resize(out.size() + es.size() * 0x50 + 0x30);          // meta blocks, start of footer
    put<uint32_t>(out, 0x10000);
    out.resize(off);                                           // rest of footer, empty signature, segments
    for (auto& e : es) if (e.data && e.size) memcpy(&out[e.off], e.data, e.size);
    out.resize(es.back().off + es.back().size);
    out.insert(out.end(), version.begin(), version.end());  // follows the last segment directly, outside the header's file size
    return true;
}

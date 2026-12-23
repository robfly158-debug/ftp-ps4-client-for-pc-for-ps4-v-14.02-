// Fake-signs a decrypted PS4 ELF (eboot.bin, .prx, .sprx) so it can be packed into an fPKG.
// C++ version of the format written by flatz' make_fself.py / OpenOrbis create-fself (GPL-3.0).
#pragma once
#include <cstdint>
#include <string>
#include <vector>
bool makeFself(const std::vector<uint8_t>& elf, std::vector<uint8_t>& out, std::string& err);

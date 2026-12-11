#include "fs_utils.h"
#include "sha256.h"
extern "C" {
#include "aes.h"
}
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {
using File = std::unique_ptr<FILE, decltype(&fclose)>;
using orbis_provisioner::Sha256;

bool copyBytes(FILE* source, FILE* dest, uint64_t bytes) {
    std::vector<uint8_t> buffer(65536);
    while (bytes) {
        size_t n = std::min<uint64_t>(bytes, buffer.size());
        if (fread(buffer.data(), 1, n, source) != n || fwrite(buffer.data(), 1, n, dest) != n) return false;
        bytes -= n;
    }
    return true;
}

void encryptSector(uint8_t* block, uint64_t sector, const AES_ctx& dataKey, const AES_ctx& tweakKey) {
    uint8_t tweak[16]{};
    for (unsigned i = 0; i < 8; ++i) tweak[i] = static_cast<uint8_t>(sector >> (8 * i));
    AES_ECB_encrypt(&tweakKey, tweak);
    for (unsigned offset = 0; offset < 4096; offset += 16) {
        auto* value = block + offset;
        for (unsigned i = 0; i < 16; ++i) value[i] ^= tweak[i];
        AES_ECB_encrypt(&dataKey, value);
        uint8_t carry = 0;
        for (unsigned i = 0; i < 16; ++i) {
            value[i] ^= tweak[i];
            uint8_t next = tweak[i] >> 7;
            tweak[i] = static_cast<uint8_t>((tweak[i] << 1) | carry);
            carry = next;
        }
        if (carry) tweak[0] ^= 0x87;
    }
}
}  // namespace

bool assembleGamePackage(const std::string& recipePath, const std::string& executable,
                         const std::string& destination, std::string* out_sha256) {
    File recipe(fopen(recipePath.c_str(), "rb"), fclose);
    char magic[8];
    uint64_t size, pfs, prefix, length;
    uint8_t digest[32], key[32];
    if (!recipe || fread(magic, 1, 8, recipe.get()) != 8 || memcmp(magic, "OTOMPKG1", 8) ||
        fread(&size, 8, 1, recipe.get()) != 1 || fread(&pfs, 8, 1, recipe.get()) != 1 ||
        fread(&prefix, 8, 1, recipe.get()) != 1 || fread(&length, 8, 1, recipe.get()) != 1 ||
        fread(digest, 1, 32, recipe.get()) != 32 || fread(key, 1, 32, recipe.get()) != 32 ||
        size > (1ULL << 32) || prefix < pfs || prefix > size || (prefix - pfs) % 4096 ||
        length == 0 || length > size - prefix) {
        return false;
    }
    const auto padded = (length + 4095) & ~uint64_t(4095);
    if (padded > size - prefix) return false;
    const auto expected = Sha256::HexEncode(digest);
    std::string hash;
    uint64_t existing;
    if (orbis_provisioner::GetFileSize(destination, existing) &&
        existing == size && Sha256::HashFileHex(destination, hash) && hash == expected) {
        if (out_sha256) *out_sha256 = hash;
        return true;
    }
    File input(fopen(executable.c_str(), "rb"), fclose);
    if (!input || !orbis_provisioner::EnsureParentDirectory(destination)) return false;
    const auto tmp = destination + ".part";
    File output(fopen(tmp.c_str(), "wb"), fclose);
    if (!output) return false;
    AES_ctx dataKey, tweakKey;
    AES_init_ctx(&dataKey, key);
    AES_init_ctx(&tweakKey, key + 16);
    bool ok = copyBytes(recipe.get(), output.get(), prefix);
    for (uint64_t pos = 0; ok && pos < length; pos += 4096) {
        std::array<uint8_t, 4096> block{};
        const size_t n = std::min<uint64_t>(length - pos, block.size());
        if (fread(block.data(), 1, n, input.get()) != n) { ok = false; break; }
        encryptSector(block.data(), (prefix - pfs + pos) / 4096, dataKey, tweakKey);
        ok = fwrite(block.data(), 1, block.size(), output.get()) == block.size();
    }
    ok = ok && fgetc(input.get()) == EOF && !ferror(input.get()) &&
         copyBytes(recipe.get(), output.get(), size - prefix - padded) &&
         fgetc(recipe.get()) == EOF && !ferror(recipe.get());
    const bool closed = fclose(output.release()) == 0;
    if (ok && closed && Sha256::HashFileHex(tmp, hash) && hash == expected &&
        rename(tmp.c_str(), destination.c_str()) == 0) {
        if (out_sha256) *out_sha256 = hash;
        return true;
    }
    remove(tmp.c_str());
    return false;
}

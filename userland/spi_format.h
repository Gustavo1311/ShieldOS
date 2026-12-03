// Shield OS - .spi package format (Shield Package Installer) and SAR archive.
//
// Layout of .spi (little-endian):
//   "SPI1" | u16 version(1) | u16 flags (1 = signed) | u32 manifest_size | manifest (key=value text)
//   | u64 payload_size | payload (SAR archive) | sha256(everything before) [32] | public key [32] | ed25519 signature [64]
//
// Layout of the SAR archive (Shield ARchive), used in the payload and in the vault:
//   "SAR1" | u32 count | entries: u8 type('f'/'d') | u32 mode | u16 path_size | path | u64 size | data
//
// This module makes no system calls: it is shared with the host tools.
#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include <cstddef>

namespace spi {

struct Entry {
    char type;  // 'f' file, 'd' directory
    uint32_t mode;
    std::string path;  // relative, without a leading "/"
    std::string data;
};

std::string archive_pack(const std::vector<Entry> &entries);
bool archive_unpack(const std::string &blob, std::vector<Entry> &out, std::string &err);

struct Manifest {
    std::vector<std::pair<std::string, std::string>> items;
    std::string get(const std::string &k, const std::string &def = "") const;
    std::vector<std::string> list(const std::string &k) const;
    static bool parse(const std::string &text, Manifest &m, std::string &err);
};

struct Package {
    std::string manifest_raw;
    Manifest manifest;
    std::string payload;
    uint8_t digest[32];
    uint8_t pubkey[32];
    uint8_t sig[64];
    bool is_signed = false;
};

// sk64 may be nullptr (unsigned package)
std::string build(const std::string &manifest_raw, const std::string &payload, const uint8_t *sk64);
bool parse(const std::string &blob, Package &pkg, std::string &err);

bool valid_pkg_name(const std::string &n);
bool safe_rel_path(const std::string &p);
int version_compare(const std::string &a, const std::string &b);

std::string to_hex(const uint8_t *b, size_t n);
bool from_hex(const std::string &h, uint8_t *out, size_t n);
std::string encode_secret_key(const uint8_t sk[64]);
bool decode_secret_key(const std::string &text, uint8_t sk[64]);
std::string encode_public_key(const uint8_t pk[32], const std::string &name);
bool decode_public_key(const std::string &text, uint8_t pk[32]);

extern const char *kValidPerms[];
bool valid_perm(const std::string &p);

}  // namespace spi

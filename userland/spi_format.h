// Shield OS - formato de pacote .spi (Shield Package Installer) e arquivo SAR.
//
// Layout do .spi (little-endian):
//   "SPI1" | u16 versao(1) | u16 flags (1 = assinado) | u32 tam_manifesto | manifesto (texto chave=valor)
//   | u64 tam_payload | payload (arquivo SAR) | sha256(tudo antes) [32] | chave publica [32] | assinatura ed25519 [64]
//
// Layout do arquivo SAR (Shield ARchive), usado no payload e no cofre:
//   "SAR1" | u32 quantidade | entradas: u8 tipo('f'/'d') | u32 modo | u16 tam_caminho | caminho | u64 tam | dados
//
// Este modulo nao usa chamadas de sistema: e compartilhado com as ferramentas do host.
#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include <cstddef>

namespace spi {

struct Entry {
    char type;  // 'f' arquivo, 'd' diretorio
    uint32_t mode;
    std::string path;  // relativo, sem "/" inicial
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

// sk64 pode ser nullptr (pacote nao assinado)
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

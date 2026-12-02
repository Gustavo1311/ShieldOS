// Shield OS - leitura e escrita de arquivos ZIP (metodo "stored", sem compressao).
// O APK ja comprime os assets; aqui o importante e o formato ser lido pelo
// java.util.zip do Android e pela versao host.
#pragma once
#include <string>
#include <vector>
#include <cstdint>

struct ZipEntry {
    std::string name;  // diretorios terminam com '/'
    std::string data;
    uint32_t mode = 0644;
    bool dir = false;
};

bool zip_write(const std::string &path, const std::vector<ZipEntry> &entries, std::string &err);
bool zip_read(const std::string &path, std::vector<ZipEntry> &entries, std::string &err);
uint32_t zip_crc32(const std::string &data);

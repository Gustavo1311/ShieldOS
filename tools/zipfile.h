// Shield OS - reading and writing of ZIP files ("stored" method, no compression).
// The APK already compresses the assets; what matters here is that the format can be read by
// java.util.zip on Android and by the host version.
#pragma once
#include <string>
#include <vector>
#include <cstdint>

struct ZipEntry {
    std::string name;  // directories end with '/'
    std::string data;
    uint32_t mode = 0644;
    bool dir = false;
};

bool zip_write(const std::string &path, const std::vector<ZipEntry> &entries, std::string &err);
bool zip_read(const std::string &path, std::vector<ZipEntry> &entries, std::string &err);
uint32_t zip_crc32(const std::string &data);

// Shield OS - minimal implementation of ZIP (stored).
#include "zipfile.h"
#include <cstdio>
#include <cstring>

uint32_t zip_crc32(const std::string &data) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        init = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (unsigned char ch : data) crc = table[(crc ^ ch) & 0xff] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

static void u16(std::string &s, uint32_t v) {
    s += (char)(v & 0xff);
    s += (char)((v >> 8) & 0xff);
}
static void u32(std::string &s, uint32_t v) {
    for (int i = 0; i < 4; i++) s += (char)((v >> (8 * i)) & 0xff);
}

bool zip_write(const std::string &path, const std::vector<ZipEntry> &entries, std::string &err) {
    std::string out, central;
    const uint32_t dos_time = 0, dos_date = (uint32_t)((2026 - 1980) << 9 | 1 << 5 | 1);
    for (auto &e : entries) {
        std::string name = e.name;
        if (e.dir && (name.empty() || name.back() != '/')) name += '/';
        uint32_t crc = e.dir ? 0 : zip_crc32(e.data);
        uint32_t size = e.dir ? 0 : (uint32_t)e.data.size();
        uint32_t offset = (uint32_t)out.size();
        u32(out, 0x04034b50);
        u16(out, 20);
        u16(out, 0x0800);
        u16(out, 0);
        u16(out, dos_time);
        u16(out, dos_date);
        u32(out, crc);
        u32(out, size);
        u32(out, size);
        u16(out, (uint32_t)name.size());
        u16(out, 0);
        out += name;
        if (!e.dir) out += e.data;

        u32(central, 0x02014b50);
        u16(central, (3 << 8) | 20);
        u16(central, 20);
        u16(central, 0x0800);
        u16(central, 0);
        u16(central, dos_time);
        u16(central, dos_date);
        u32(central, crc);
        u32(central, size);
        u32(central, size);
        u16(central, (uint32_t)name.size());
        u16(central, 0);
        u16(central, 0);
        u16(central, 0);
        u16(central, 0);
        uint32_t unix_mode = (e.dir ? 0040000u : 0100000u) | (e.mode & 07777);
        u32(central, (unix_mode << 16) | (e.dir ? 0x10 : 0));
        u32(central, offset);
        central += name;
    }
    uint32_t cd_off = (uint32_t)out.size();
    out += central;
    u32(out, 0x06054b50);
    u16(out, 0);
    u16(out, 0);
    u16(out, (uint32_t)entries.size());
    u16(out, (uint32_t)entries.size());
    u32(out, (uint32_t)central.size());
    u32(out, cd_off);
    u16(out, 0);
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) {
        err = "nao foi possivel criar " + path;
        return false;
    }
    bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    if (!ok) err = "erro de escrita em " + path;
    return ok;
}

static uint32_t rd(const std::string &s, size_t off, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v |= (uint32_t)(uint8_t)s[off + (size_t)i] << (8 * i);
    return v;
}

bool zip_read(const std::string &path, std::vector<ZipEntry> &entries, std::string &err) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) {
        err = "nao foi possivel abrir " + path;
        return false;
    }
    std::string s;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    fclose(f);
    if (s.size() < 22) {
        err = "zip invalido";
        return false;
    }
    size_t eocd = std::string::npos;
    for (size_t i = s.size() - 22 + 1; i-- > 0;) {
        if (rd(s, i, 4) == 0x06054b50) {
            eocd = i;
            break;
        }
        if (s.size() - i > 70000) break;
    }
    if (eocd == std::string::npos) {
        err = "fim do diretorio central nao encontrado";
        return false;
    }
    uint32_t count = rd(s, eocd + 10, 2), cd_off = rd(s, eocd + 16, 4);
    size_t p = cd_off;
    for (uint32_t i = 0; i < count; i++) {
        if (p + 46 > s.size() || rd(s, p, 4) != 0x02014b50) {
            err = "diretorio central corrompido";
            return false;
        }
        uint32_t method = rd(s, p + 10, 2), crc = rd(s, p + 16, 4), csize = rd(s, p + 20, 4);
        uint32_t nlen = rd(s, p + 28, 2), xlen = rd(s, p + 30, 2), clen = rd(s, p + 32, 2);
        uint32_t ext = rd(s, p + 38, 4), loff = rd(s, p + 42, 4);
        ZipEntry e;
        e.name = s.substr(p + 46, nlen);
        e.dir = !e.name.empty() && e.name.back() == '/';
        e.mode = (ext >> 16) & 07777;
        if (!e.mode) e.mode = e.dir ? 0755 : 0644;
        p += 46 + nlen + xlen + clen;
        if (method != 0) {
            err = "entrada comprimida nao suportada: " + e.name;
            return false;
        }
        if (loff + 30 > s.size() || rd(s, loff, 4) != 0x04034b50) {
            err = "cabecalho local invalido: " + e.name;
            return false;
        }
        size_t data = loff + 30 + rd(s, loff + 26, 2) + rd(s, loff + 28, 2);
        if (data + csize > s.size()) {
            err = "dados truncados: " + e.name;
            return false;
        }
        e.data = s.substr(data, csize);
        if (!e.dir && zip_crc32(e.data) != crc) {
            err = "CRC invalido: " + e.name;
            return false;
        }
        entries.push_back(e);
    }
    return true;
}

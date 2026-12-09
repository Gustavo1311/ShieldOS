// Shield OS - virtual disks: disk, lsblk, fdisk, parted, mkfs, blkid, fsck, and mount/umount of their partitions.
//
// Android does not let an app touch real partitions, so the disks live inside the system. Each disk is a
// table in /var/lib/disks/<name>.disk (size, GPT or MBR, the partitions) and each partition keeps its files in
// /var/lib/disks/<name>/p<N>. The kernel mounts that folder with a size limit (sys_mount_part): writing past
// it fails with "no space left", like a full disk. The devices /dev/vda, /dev/vda1... are told to the kernel
// after every change (sys_blkdevs) and at boot (disk boot, in /etc/init.d).
//
// Real drives (pen drives, HDs: /dev/sda...) are spoken to directly by the USB driver of the system, without
// Android's storage: fdisk, parted and mkfs write their partition table (MBR or GPT) and FAT32 on the drive.
#include "ulib.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <ctime>

namespace {

const char *DIR_ = "/var/lib/disks";
const uint64_t MiB = 1024 * 1024, SECTOR = 512;

struct Part {
    int num = 0;
    uint64_t start = 0, size = 0;  // bytes
    std::string type = "linux";    // linux, fat, swap, efi, ntfs, other
    std::string fs;                // "", ext4, vfat (real drives also exfat, ntfs, ext2/3)
    std::string label, name, uuid;
    std::string raw, puuid;        // real drives: the type code on the drive and the GUID of the partition
    uint64_t attrs = 0;
};

struct Disk {
    std::string id, dev;  // name given by the person, vda...
    uint64_t size = 0;
    std::string table;    // "", gpt, msdos
    std::string uuid;
    std::vector<Part> parts;
    bool real = false;          // a pen drive or HD (sdX)
    bool fresh = false;         // a new table was made (mklabel): every partition is new
    std::string model, fs, label;  // real: the name of the drive; a filesystem on the whole drive (no table)
};

std::string table_path(const std::string &id) { return std::string(DIR_) + "/" + id + ".disk"; }
std::string data_path(const Disk &d, int n) { return std::string(DIR_) + "/" + d.id + "/p" + std::to_string(n); }

std::string new_uuid(bool short_) {
    uint8_t b[16];
    sys_getrandom(b, sizeof b);
    std::string h = u::hex(b, sizeof b);
    if (short_) return h.substr(0, 4) + "-" + h.substr(4, 4);
    return h.substr(0, 8) + "-" + h.substr(8, 4) + "-" + h.substr(12, 4) + "-" + h.substr(16, 4) + "-" + h.substr(20, 12);
}

bool parse_table(const std::string &t, Disk &d) {
    for (auto &ln : u::split(t, '\n')) {
        size_t eq = ln.find('=');
        if (eq == std::string::npos) continue;
        std::string k = ln.substr(0, eq), v = ln.substr(eq + 1);
        if (k == "dev") d.dev = v;
        else if (k == "size") d.size = strtoull(v.c_str(), nullptr, 10);
        else if (k == "table") d.table = v;
        else if (k == "uuid") d.uuid = v;
        else if (k == "real") d.real = v == "1";
        else if (k == "model") d.model = v;
        else if (k == "fs") d.fs = v;
        else if (k == "label") d.label = v;
        else if (k == "part") {
            auto f = u::split(v, '\t', false);
            if (f.size() < 8) continue;
            Part p;
            p.num = atoi(f[0].c_str());
            p.start = strtoull(f[1].c_str(), nullptr, 10);
            p.size = strtoull(f[2].c_str(), nullptr, 10);
            p.type = f[3];
            p.fs = f[4];
            p.label = f[5];
            p.name = f[6];
            p.uuid = f[7];
            d.parts.push_back(p);
        }
    }
    std::sort(d.parts.begin(), d.parts.end(), [](const Part &a, const Part &b) { return a.start < b.start; });
    return !d.dev.empty() && d.size > 0;
}

bool load(const std::string &id, Disk &d) {
    std::string t;
    if (u::read_file(table_path(id), t) < 0) return false;
    d = Disk();
    d.id = id;
    return parse_table(t, d) && !d.real;
}

std::string cache_path(const std::string &n);

int save(const Disk &d) {
    std::string t = d.real ? "# Shield OS - pen drive ou HD (lido por disk, fdisk e parted)\n" : "# Shield OS - disco virtual (gerado por disk, fdisk e parted)\n";
    t += "dev=" + d.dev + "\nsize=" + std::to_string(d.size) + "\ntable=" + d.table + "\nuuid=" + d.uuid + "\n";
    if (d.real) t += "real=1\nmodel=" + d.model + "\nfs=" + d.fs + "\nlabel=" + d.label + "\n";
    for (auto &p : d.parts)
        t += "part=" + std::to_string(p.num) + "\t" + std::to_string(p.start) + "\t" + std::to_string(p.size) + "\t" + p.type + "\t" + p.fs + "\t" +
             p.label + "\t" + p.name + "\t" + p.uuid + "\n";
    std::string path = d.real ? cache_path(d.dev) : table_path(d.id);
    if (d.real) u::mkdir_p(DIR_, 0755);
    int r = u::write_file(path, t, false, 0644);
    if (r >= 0) sys_chmod(path.c_str(), 0644);  // anyone reads the tables (lsblk); only root changes them
    return r;
}

std::vector<Disk> all() {
    std::vector<Disk> out;
    std::vector<kdirent_t> ents;
    u::list_dir(DIR_, ents);
    for (auto &e : ents) {
        std::string n = e.name;
        Disk d;
        if (u::ends_with(n, ".disk") && load(n.substr(0, n.size() - 5), d)) out.push_back(d);
    }
    std::sort(out.begin(), out.end(), [](const Disk &a, const Disk &b) { return a.dev < b.dev; });
    return out;
}

// ---------- real drives: pen drives and HDs (sys_rawdisk_*, the USB driver of the system) ----------
//
// The partition table (MBR or GPT) and the formats are read and written on the drive itself, sector by sector.
// Only root opens a drive; what it found is kept in /var/lib/disks/<sdX>.usb so that lsblk shows it to everyone.

std::string why_not;  // why the last find_dev failed (empty: not found)

struct Raw {
    std::string name, id, model;
    uint64_t sectors = 0;
    bool open = false;
};

bool is_real_name(const std::string &n) { return n.size() == 3 && n[0] == 's' && n[1] == 'd' && n[2] >= 'a' && n[2] <= 'z'; }

std::vector<Raw> raw_list() {
    std::vector<Raw> out;
    std::vector<char> buf(8192);
    if (sys_rawdisk_list(buf.data(), buf.size()) < 0) return out;
    for (auto &ln : u::split(buf.data(), '\n')) {
        auto f = u::split(ln, '\t', false);
        if (f.size() < 6 || !is_real_name(f[0])) continue;
        Raw r;
        r.name = f[0];
        r.id = f[1];
        r.model = f[2];
        r.sectors = strtoull(f[3].c_str(), nullptr, 10);
        r.open = f[5] == "1";
        out.push_back(r);
    }
    return out;
}

uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
uint64_t le64(const uint8_t *p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }
void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
void put32(uint8_t *p, uint32_t v) { put16(p, v), put16(p + 2, v >> 16); }
void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v), put32(p + 4, (uint32_t)(v >> 32)); }

bool raw_rw(const std::string &n, bool w, uint64_t lba, uint64_t count, uint8_t *buf) {
    while (count) {
        uint32_t k = (uint32_t)std::min<uint64_t>(count, 2048);
        if (sys_rawdisk_io(n.c_str(), w, lba, k, buf) < 0) return false;
        lba += k;
        count -= k;
        buf += (size_t)k * 512;
    }
    return true;
}

bool raw_zero(const std::string &n, uint64_t lba, uint64_t count) {
    std::vector<uint8_t> z(2048 * 512, 0);
    while (count) {
        uint32_t k = (uint32_t)std::min<uint64_t>(count, 2048);
        if (sys_rawdisk_io(n.c_str(), 1, lba, k, z.data()) < 0) return false;
        lba += k;
        count -= k;
    }
    return true;
}

uint32_t crc32(const uint8_t *p, size_t n) {
    static uint32_t t[256];
    static bool ready;
    if (!ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        ready = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = t[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// GUIDs are stored with the first three fields little endian
std::string guid_str(const uint8_t *g) {
    char b[40];
    snprintf(b, sizeof b, "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", le32(g), le16(g + 4), le16(g + 6), g[8], g[9], g[10], g[11], g[12], g[13],
             g[14], g[15]);
    return b;
}

bool guid_parse(const std::string &s, uint8_t *g) {
    std::string h;
    for (char c : s)
        if (c != '-') h += c;
    if (h.size() != 32 || s.size() != 36) return false;
    uint8_t r[16];
    for (int i = 0; i < 16; i++) {
        if (!isxdigit((unsigned char)h[2 * i]) || !isxdigit((unsigned char)h[2 * i + 1])) return false;
        r[i] = (uint8_t)strtoul(h.substr(2 * i, 2).c_str(), nullptr, 16);
    }
    const int order[8] = {3, 2, 1, 0, 5, 4, 7, 6};
    for (int i = 0; i < 8; i++) g[i] = r[order[i]];
    memcpy(g + 8, r + 8, 8);
    return true;
}

bool zero_guid(const uint8_t *g) {
    for (int i = 0; i < 16; i++)
        if (g[i]) return false;
    return true;
}

const char *GPT_LINUX = "0fc63daf-8483-4772-8e79-3d69d8477de4", *GPT_DATA = "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7",
           *GPT_SWAP = "0657fd6d-a4ab-43c4-84e5-0933c84b4f4f", *GPT_EFI = "c12a7328-f81f-11d2-ba4b-00a0c93ec93b";

std::string type_of_gpt(const std::string &g) {
    if (g == GPT_LINUX) return "linux";
    if (g == GPT_DATA) return "fat";
    if (g == GPT_SWAP) return "swap";
    if (g == GPT_EFI) return "efi";
    return "other";
}

std::string type_of_mbr(int t) {
    switch (t) {
        case 0x83: return "linux";
        case 0x01: case 0x04: case 0x06: case 0x0b: case 0x0c: case 0x0e: return "fat";
        case 0x82: return "swap";
        case 0xef: return "efi";
        case 0x07: return "ntfs";
        default: return "other";
    }
}

// the code written for a partition: the one it had, unless its type was changed
std::string gpt_code(const Part &p) {
    if (!p.raw.empty() && (p.type == "other" || type_of_gpt(p.raw) == p.type || (p.type == "ntfs" && p.raw == GPT_DATA))) return p.raw;
    if (p.type == "fat" || p.type == "ntfs") return GPT_DATA;
    if (p.type == "swap") return GPT_SWAP;
    if (p.type == "efi") return GPT_EFI;
    return GPT_LINUX;
}

int mbr_code(const Part &p) {
    int had = p.raw.size() == 2 ? (int)strtol(p.raw.c_str(), nullptr, 16) : -1;
    if (had > 0 && (p.type == "other" || type_of_mbr(had) == p.type)) return had;
    if (p.type == "fat") return 0x0c;
    if (p.type == "ntfs") return 0x07;
    if (p.type == "swap") return 0x82;
    if (p.type == "efi") return 0xef;
    return 0x83;
}

std::string hex2(int v) {
    char b[4];
    snprintf(b, sizeof b, "%02x", v & 0xFF);
    return b;
}

// the filesystem at the start of a piece of the drive: FAT, exFAT, NTFS or ext2/3/4
void detect_fs(const std::string &n, uint64_t start, uint64_t size, std::string &fs, std::string &label, std::string &uuid) {
    uint8_t b[2048];
    fs.clear(), label.clear(), uuid.clear();
    if (size < sizeof b || !raw_rw(n, false, start / SECTOR, 4, b)) return;
    auto txt = [&](int off, int len) {
        std::string s((const char *)b + off, len);
        while (!s.empty() && (s.back() == ' ' || s.back() == 0)) s.pop_back();
        return s;
    };
    auto serial = [&](int off) { return u::fmt("%04X-%04X", le16(b + off + 2), le16(b + off)); };
    bool sig = b[510] == 0x55 && b[511] == 0xAA;
    if (sig && !memcmp(b + 3, "NTFS    ", 8)) {
        fs = "ntfs";
        uuid = u::fmt("%016llX", (unsigned long long)le64(b + 72));
    } else if (sig && !memcmp(b + 3, "EXFAT   ", 8)) {
        fs = "exfat";
        uuid = serial(100);
    } else if (sig && !memcmp(b + 82, "FAT32", 5)) {
        fs = "vfat";
        label = txt(71, 11);
        uuid = serial(67);
    } else if (sig && (!memcmp(b + 54, "FAT16", 5) || !memcmp(b + 54, "FAT12", 5))) {
        fs = "vfat";
        label = txt(43, 11);
        uuid = serial(39);
    } else if (le16(b + 1024 + 56) == 0xEF53) {
        uint32_t compat = le32(b + 1024 + 92), incompat = le32(b + 1024 + 96);
        fs = incompat & 0x40 ? "ext4" : compat & 4 ? "ext3" : "ext2";
        label = txt(1024 + 120, 16);
        uuid = u::hex(b + 1024 + 104, 16);
        uuid = uuid.substr(0, 8) + "-" + uuid.substr(8, 4) + "-" + uuid.substr(12, 4) + "-" + uuid.substr(16, 4) + "-" + uuid.substr(20);
    }
    if (fs == "vfat" && label == "NO NAME") label.clear();
}

std::string utf16_name(const uint8_t *p, int chars) {
    std::string s;
    for (int i = 0; i < chars; i++) {
        uint32_t c = le16(p + 2 * i);
        if (!c) break;
        if (c < 0x80) s += (char)c;
        else if (c < 0x800) s += (char)(0xC0 | c >> 6), s += (char)(0x80 | (c & 0x3F));
        else s += (char)(0xE0 | c >> 12), s += (char)(0x80 | ((c >> 6) & 0x3F)), s += (char)(0x80 | (c & 0x3F));
    }
    return s;
}

void put_utf16(uint8_t *p, const std::string &s, int chars) {
    int k = 0;
    for (size_t i = 0; i < s.size() && k < chars;) {
        unsigned char c = (unsigned char)s[i];
        uint32_t v;
        if (c < 0x80) v = c, i += 1;
        else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) v = (c & 0x1F) << 6 | (s[i + 1] & 0x3F), i += 2;
        else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) v = (c & 0x0F) << 12 | (s[i + 1] & 0x3F) << 6 | (s[i + 2] & 0x3F), i += 3;
        else v = '?', i += 1;
        put16(p + 2 * k++, v);
    }
}

// a GPT header (at lba) and its entries, if both are whole
bool gpt_read_at(const std::string &n, uint64_t lba, uint64_t sectors, Disk &d) {
    uint8_t h[512];
    if (lba >= sectors || !raw_rw(n, false, lba, 1, h) || memcmp(h, "EFI PART", 8)) return false;
    uint32_t hs = le32(h + 12);
    if (hs < 92 || hs > 512) return false;
    uint8_t c[512];
    memcpy(c, h, hs);
    put32(c + 16, 0);
    if (crc32(c, hs) != le32(h + 16)) return false;
    uint64_t at = le64(h + 72);
    uint32_t count = le32(h + 80), esz = le32(h + 84);
    if (esz < 128 || esz > 1024 || count == 0 || count > 1024 || (uint64_t)count * esz > 1024 * 1024) return false;
    uint64_t secs = ((uint64_t)count * esz + 511) / 512;
    if (at + secs > sectors) return false;
    std::vector<uint8_t> e(secs * 512);
    if (!raw_rw(n, false, at, secs, e.data()) || crc32(e.data(), (size_t)count * esz) != le32(h + 88)) return false;
    d.table = "gpt";
    d.uuid = guid_str(h + 56);
    d.parts.clear();
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *x = e.data() + (size_t)i * esz;
        if (zero_guid(x)) continue;
        uint64_t first = le64(x + 32), last = le64(x + 40);
        if (last < first || last >= sectors) continue;
        Part p;
        p.num = (int)i + 1;
        p.start = first * SECTOR;
        p.size = (last - first + 1) * SECTOR;
        p.raw = guid_str(x);
        p.type = type_of_gpt(p.raw);
        p.puuid = guid_str(x + 16);
        p.attrs = le64(x + 48);
        p.name = utf16_name(x + 56, 36);
        d.parts.push_back(p);
    }
    return true;
}

// a FAT, exFAT or NTFS boot sector where the MBR would be: the whole drive is one filesystem
bool boot_sector(const uint8_t *b) {
    return (b[0] == 0xEB || b[0] == 0xE9) &&
           (!memcmp(b + 3, "NTFS    ", 8) || !memcmp(b + 3, "EXFAT   ", 8) || !memcmp(b + 82, "FAT32", 5) || !memcmp(b + 54, "FAT1", 4));
}

std::string cache_path(const std::string &n) { return std::string(DIR_) + "/" + n + ".usb"; }

std::string raw_error(int r) {
    if (r == -EACCES) return u::tr("o Android nao deu permissao para usar o dispositivo USB (permita quando ele perguntar)");
    if (r == -ENOMEDIUM) return u::tr("nao ha midia no leitor (coloque o cartao)");
    if (r == -EOPNOTSUPP) return u::tr("discos com setores de 4096 bytes ainda nao sao suportados");
    if (r == -ENODEV) return u::tr("o dispositivo foi removido");
    if (r == -EPERM) return u::tr("precisa ser root (tente: sudo)");
    return u::tr("o dispositivo USB nao respondeu (tente conectar de novo)");
}

int save(const Disk &d);

// opens the drive (the first time Android asks for the permission) and reads its table
bool open_real(const std::string &n, Disk &d) {
    uint64_t sectors = 0;
    uint32_t ss = 0;
    int r = sys_rawdisk_open(n.c_str(), &sectors, &ss);
    if (r < 0) {
        why_not = n + ": " + raw_error(r);
        return false;
    }
    d = Disk();
    d.real = true;
    d.id = d.dev = n;
    d.size = sectors * SECTOR;
    for (auto &x : raw_list())
        if (x.name == n) d.model = x.model;
    uint8_t mbr[512];
    if (!raw_rw(n, false, 0, 1, mbr)) {
        why_not = n + ": " + raw_error(-EIO);
        return false;
    }
    if (mbr[510] == 0x55 && mbr[511] == 0xAA) {
        bool prot = false;
        for (int i = 0; i < 4; i++) prot |= mbr[446 + 16 * i + 4] == 0xEE;
        if (prot) {
            if (!gpt_read_at(n, 1, sectors, d)) gpt_read_at(n, sectors - 1, sectors, d);  // the copy at the end
        } else if (boot_sector(mbr)) {
            detect_fs(n, 0, d.size, d.fs, d.label, d.uuid);
        } else {
            bool ok = true;
            std::vector<Part> ps;
            for (int i = 0; i < 4; i++) {
                const uint8_t *e = mbr + 446 + 16 * i;
                uint32_t start = le32(e + 8), count = le32(e + 12);
                if (e[4] == 0 || count == 0) continue;
                if (start == 0 || (uint64_t)start + count > sectors) ok = false;
                Part p;
                p.num = i + 1;
                p.start = (uint64_t)start * SECTOR;
                p.size = (uint64_t)count * SECTOR;
                p.raw = hex2(e[4]);
                p.type = type_of_mbr(e[4]);
                ps.push_back(p);
            }
            if (ok) {
                d.table = "msdos";
                d.uuid = u::fmt("0x%08x", le32(mbr + 440));
                d.parts = ps;
            }
        }
    }
    for (auto &p : d.parts)
        if (p.type != "swap") detect_fs(n, p.start, p.size, p.fs, p.label, p.uuid);
    std::sort(d.parts.begin(), d.parts.end(), [](const Part &a, const Part &b) { return a.start < b.start; });
    save(d);
    return true;
}

// writes the table of the drive
bool write_real(Disk &d, std::string &why) {
    const std::string &n = d.dev;
    uint64_t sectors = d.size / SECTOR;
    std::vector<uint8_t> mbr(512);
    if (!raw_rw(n, false, 0, 1, mbr.data())) {
        why = raw_error(-EIO);
        return false;
    }
    if (boot_sector(mbr.data()) || d.table == "gpt") std::fill(mbr.begin(), mbr.end(), 0);  // keeps only a real boot loader
    std::fill(mbr.begin() + 440, mbr.end(), 0);
    auto erase_gpt = [&](uint64_t lba) {
        uint8_t h[512];
        if (raw_rw(n, false, lba, 1, h) && !memcmp(h, "EFI PART", 8)) raw_zero(n, lba, 1);
    };
    bool ok = true;
    if (d.table == "msdos") {
        put32(mbr.data() + 440, (uint32_t)strtoul(d.uuid.c_str() + (u::starts_with(d.uuid, "0x") ? 2 : 0), nullptr, 16));
        for (auto &p : d.parts) {
            if (p.num < 1 || p.num > 4) continue;
            uint8_t *e = mbr.data() + 446 + 16 * (p.num - 1);
            e[1] = 0xFE, e[2] = 0xFF, e[3] = 0xFF, e[5] = 0xFE, e[6] = 0xFF, e[7] = 0xFF;  // LBA only
            e[4] = (uint8_t)mbr_code(p);
            put32(e + 8, (uint32_t)(p.start / SECTOR));
            put32(e + 12, (uint32_t)(p.size / SECTOR));
        }
        mbr[510] = 0x55, mbr[511] = 0xAA;
        ok = raw_rw(n, true, 0, 1, mbr.data());
        // a GPT left behind would be found again by other systems
        erase_gpt(1);
        erase_gpt(sectors - 1);
    } else if (d.table == "gpt") {
        uint8_t *e = mbr.data() + 446;
        e[2] = 0x02, e[4] = 0xEE, e[5] = 0xFF, e[6] = 0xFF, e[7] = 0xFF;
        put32(e + 8, 1);
        put32(e + 12, (uint32_t)std::min<uint64_t>(sectors - 1, 0xFFFFFFFFULL));
        mbr[510] = 0x55, mbr[511] = 0xAA;
        std::vector<uint8_t> ents(128 * 128, 0);
        for (auto &p : d.parts) {
            if (p.num < 1 || p.num > 128) continue;
            uint8_t *x = ents.data() + (p.num - 1) * 128;
            if (p.puuid.empty()) p.puuid = new_uuid(false);
            guid_parse(gpt_code(p), x);
            guid_parse(p.puuid, x + 16);
            put64(x + 32, p.start / SECTOR);
            put64(x + 40, (p.start + p.size) / SECTOR - 1);
            put64(x + 48, p.attrs);
            put_utf16(x + 56, p.name, 36);
        }
        uint8_t dg[16];
        if (!guid_parse(d.uuid, dg)) {
            d.uuid = new_uuid(false);
            guid_parse(d.uuid, dg);
        }
        uint32_t ecrc = crc32(ents.data(), ents.size());
        auto header = [&](uint64_t self, uint64_t other, uint64_t at) {
            std::vector<uint8_t> h(512, 0);
            memcpy(h.data(), "EFI PART", 8);
            put32(h.data() + 8, 0x00010000);
            put32(h.data() + 12, 92);
            put64(h.data() + 24, self);
            put64(h.data() + 32, other);
            put64(h.data() + 40, 34);
            put64(h.data() + 48, sectors - 34);
            memcpy(h.data() + 56, dg, 16);
            put64(h.data() + 72, at);
            put32(h.data() + 80, 128);
            put32(h.data() + 84, 128);
            put32(h.data() + 88, ecrc);
            put32(h.data() + 16, crc32(h.data(), 92));
            return h;
        };
        auto h1 = header(1, sectors - 1, 2), h2 = header(sectors - 1, 1, sectors - 33);
        ok = raw_rw(n, true, 0, 1, mbr.data()) && raw_rw(n, true, 1, 1, h1.data()) && raw_rw(n, true, 2, 32, ents.data()) &&
             raw_rw(n, true, sectors - 33, 32, ents.data()) && raw_rw(n, true, sectors - 1, 1, h2.data());
    }
    if (!ok) {
        why = raw_error(-EIO);
        return false;
    }
    d.fs.clear(), d.label.clear();
    save(d);
    return true;
}

// FAT32, or FAT16 when the partition is too small for FAT32 (like mkfs.fat)
bool fat_format(const std::string &n, const Part &p, const std::string &label, bool &fat16, std::string &uuid, std::string &why) {
    uint64_t start = p.start / SECTOR, t64 = std::min<uint64_t>(p.size / SECTOR, 0xFFFFFFFFULL);
    uint32_t total = (uint32_t)t64, spc, rsvd = 32, fatsz, rootsecs = 0, clusters;
    if (total < 8192) {
        why = u::tr("FAT precisa de uma particao de pelo menos 4 MiB");
        return false;
    }
    uint64_t bytes = (uint64_t)total * SECTOR;
    spc = bytes <= 260 * MiB ? 1 : bytes <= 8192 * MiB ? 8 : bytes <= 16384 * MiB ? 16 : bytes <= 32768 * MiB ? 32 : 64;
    uint32_t t2 = (256 * spc + 2) / 2;
    fatsz = (uint32_t)(((uint64_t)(total - rsvd) + t2 - 1) / t2);
    clusters = (total - rsvd - 2 * fatsz) / spc;
    fat16 = clusters < 65525;
    if (fat16) {
        rsvd = 1, rootsecs = 32;
        for (spc = 1; spc <= 64; spc *= 2) {
            uint32_t v = 256 * spc + 2;
            fatsz = (total - rsvd - rootsecs + v - 1) / v;
            clusters = (total - rsvd - rootsecs - 2 * fatsz) / spc;
            if (clusters <= 65524) break;
        }
        if (clusters < 4085 || clusters > 65524) {
            why = u::tr("tamanho de particao nao suportado pelo FAT");
            return false;
        }
    }
    std::string lab = label.empty() ? "NO NAME" : label;
    lab.resize(11, ' ');
    uint8_t serial[4];
    sys_getrandom(serial, sizeof serial);
    uint8_t bs[512] = {0};
    bs[0] = 0xEB, bs[1] = fat16 ? 0x3C : 0x58, bs[2] = 0x90;
    memcpy(bs + 3, "SHIELDOS", 8);
    put16(bs + 11, 512);
    bs[13] = (uint8_t)spc;
    put16(bs + 14, rsvd);
    bs[16] = 2;
    put16(bs + 17, fat16 ? 512 : 0);
    put16(bs + 19, fat16 && total < 65536 ? total : 0);
    bs[21] = 0xF8;
    put16(bs + 22, fat16 ? fatsz : 0);
    put16(bs + 24, 63);
    put16(bs + 26, 255);
    put32(bs + 28, (uint32_t)start);
    put32(bs + 32, fat16 && total < 65536 ? 0 : total);
    if (fat16) {
        bs[36] = 0x80, bs[38] = 0x29;
        memcpy(bs + 39, serial, 4);
        memcpy(bs + 43, lab.data(), 11);
        memcpy(bs + 54, "FAT16   ", 8);
    } else {
        put32(bs + 36, fatsz);
        put32(bs + 44, 2);  // the root folder is cluster 2
        put16(bs + 48, 1);  // FSInfo
        put16(bs + 50, 6);  // copy of the boot sector
        bs[64] = 0x80, bs[66] = 0x29;
        memcpy(bs + 67, serial, 4);
        memcpy(bs + 71, lab.data(), 11);
        memcpy(bs + 82, "FAT32   ", 8);
    }
    bs[510] = 0x55, bs[511] = 0xAA;
    uint32_t root = rsvd + 2 * fatsz;
    bool ok = raw_zero(n, start, root + (fat16 ? rootsecs : spc)) && raw_rw(n, true, start, 1, bs);
    if (ok && !fat16) {
        uint8_t fi[512] = {0};
        put32(fi, 0x41615252);
        put32(fi + 484, 0x61417272);
        put32(fi + 488, clusters - 1);
        put32(fi + 492, 3);
        put32(fi + 508, 0xAA550000);
        ok = raw_rw(n, true, start + 1, 1, fi) && raw_rw(n, true, start + 6, 1, bs) && raw_rw(n, true, start + 7, 1, fi);
    }
    uint8_t fat[512] = {0};
    if (fat16) put16(fat, 0xFFF8), put16(fat + 2, 0xFFFF);
    else put32(fat, 0x0FFFFFF8), put32(fat + 4, 0x0FFFFFFF), put32(fat + 8, 0x0FFFFFFF);
    ok = ok && raw_rw(n, true, start + rsvd, 1, fat) && raw_rw(n, true, start + rsvd + fatsz, 1, fat);
    if (ok && !label.empty()) {  // the label is also an entry of the root folder
        uint8_t dir[512] = {0};
        memcpy(dir, lab.data(), 11);
        dir[11] = 0x08;
        ok = raw_rw(n, true, start + root, 1, dir);
    }
    if (!ok) {
        why = raw_error(-EIO);
        return false;
    }
    uuid = u::fmt("%02X%02X-%02X%02X", serial[3], serial[2], serial[1], serial[0]);
    return true;
}

// what root found the last time, while the drive stays taken
bool cached_real(const Raw &r, Disk &d) {
    std::string t;
    if (!r.open || u::read_file(cache_path(r.name), t) < 0) return false;
    d = Disk();
    d.id = r.name;
    return parse_table(t, d) && d.real && d.dev == r.name;
}

// real drives taken by Shield OS (opened), read again by root
std::vector<Disk> all_real(bool live) {
    std::vector<Disk> out;
    for (auto &r : raw_list()) {
        Disk d;
        if (r.open && live && u::is_root() && open_real(r.name, d)) out.push_back(d);
        else if (cached_real(r, d)) out.push_back(d);
    }
    return out;
}

// "/dev/vda1", "vda1" or "UUID=..." -> disk and partition (part 0 = the whole disk)
bool find_dev(std::string dev, Disk &d, int &part) {
    why_not.clear();
    {
        std::string n = u::starts_with(dev, "/dev/") ? dev.substr(5) : dev;
        if (n.size() >= 3 && is_real_name(n.substr(0, 3))) {  // a real drive: root reads it now
            std::string base = n.substr(0, 3), rest = n.substr(3);
            for (char ch : rest)
                if (!isdigit((unsigned char)ch)) return false;
            bool found = false;
            if (u::is_root()) found = open_real(base, d);
            else {
                for (auto &r : raw_list())
                    if (r.name == base) found = cached_real(r, d);
                if (!found) why_not = n + ": " + raw_error(-EPERM);
            }
            if (!found) return false;
            part = rest.empty() ? 0 : atoi(rest.c_str());
            if (part == 0) return true;
            for (auto &p : d.parts)
                if (p.num == part) return true;
            why_not.clear();
            return false;
        }
    }
    if (u::starts_with(dev, "UUID=") || u::starts_with(dev, "LABEL=")) {
        bool by_uuid = dev[0] == 'U';
        std::string want = dev.substr(by_uuid ? 5 : 6);
        for (auto &x : all())
            for (auto &p : x.parts)
                if ((by_uuid ? p.uuid : p.label) == want && !want.empty()) {
                    d = x;
                    part = p.num;
                    return true;
                }
        return false;
    }
    if (u::starts_with(dev, "/dev/")) dev = dev.substr(5);
    for (auto &x : all()) {
        if (dev == x.dev) {
            d = x;
            part = 0;
            return true;
        }
        if (u::starts_with(dev, x.dev) && dev.size() > x.dev.size()) {
            int n = atoi(dev.c_str() + x.dev.size());
            for (auto &p : x.parts)
                if (p.num == n && std::to_string(n) == dev.substr(x.dev.size())) {
                    d = x;
                    part = n;
                    return true;
                }
        }
    }
    return false;
}

// the message for a device find_dev did not give
std::string not_found(const std::string &dev, bool disk) {
    if (!why_not.empty()) return why_not;
    return u::fmt(disk ? u::tr("%s: disco nao encontrado") : u::tr("%s: dispositivo nao encontrado"), dev.c_str());
}

// /dev/sda1, sda...: a real drive (never opened just to mount or to look)
bool real_dev(const std::string &dev) {
    std::string n = u::starts_with(dev, "/dev/") ? dev.substr(5) : dev;
    return n.size() >= 3 && is_real_name(n.substr(0, 3));
}

Part *part_of(Disk &d, int n) {
    for (auto &p : d.parts)
        if (p.num == n) return &p;
    return nullptr;
}

std::string pdev(const Disk &d, int n) { return "/dev/" + d.dev + std::to_string(n); }

// mounts of a real drive and its partitions: (device, folder)
std::vector<std::pair<std::string, std::string>> mounts_of(const std::string &drive) {
    std::vector<std::pair<std::string, std::string>> out;
    mount_info_t mi[64];
    int k = sys_getmounts(mi, 64);
    std::string pre = "/dev/" + drive;
    for (int i = 0; i < k; i++) {
        std::string src = mi[i].source;
        if (src.compare(0, pre.size(), pre) == 0 && (src.size() == pre.size() || isdigit((unsigned char)src[pre.size()]))) out.push_back({src, mi[i].path});
    }
    return out;
}

// where a device is mounted ("" when it is not)
std::string mounted_at(const std::string &dev) {
    mount_info_t mi[64];
    int n = sys_getmounts(mi, 64);
    for (int i = 0; i < n; i++)
        if (dev == mi[i].source) return mi[i].path;
    return "";
}

bool used_space(const std::string &dev, uint64_t &used) {
    mount_info_t mi[64];
    int n = sys_getmounts(mi, 64);
    for (int i = 0; i < n; i++)
        if (dev == mi[i].source) {
            used = mi[i].used;
            return true;
        }
    return false;
}

uint64_t tree_size(const std::string &p) {
    kstat_t st;
    if (sys_stat(p.c_str(), &st) < 0) return 0;
    if (st.type != KT_DIR) return st.size;
    uint64_t s = 0;
    std::vector<kdirent_t> ents;
    u::list_dir(p, ents, false);
    for (auto &e : ents) s += tree_size(u::join(p, e.name));
    return s;
}

// tells the kernel which /dev/vd* exist
void sync_devs() {
    std::string list;
    auto ds = all();
    for (auto &r : raw_list()) {  // the real drives Shield OS took, as root last read them
        Disk d;
        if (cached_real(r, d)) ds.push_back(d);
    }
    for (auto &d : ds) {
        list += d.dev + " " + std::to_string(d.size) + "\n";
        for (auto &p : d.parts) list += d.dev + std::to_string(p.num) + " " + std::to_string(p.size) + "\n";
    }
    sys_blkdevs(list.c_str());
}

// sizes: 512, 64K, 100M, 2G, 1.5GiB, 10MB; "%" of total when allowed; sectors with "s"
bool parse_size(const std::string &s0, uint64_t total, uint64_t &out) {
    std::string s = u::lower(u::trim(s0));
    if (s.empty()) return false;
    char *end = nullptr;
    double v = strtod(s.c_str(), &end);
    if (end == s.c_str() || v < 0) return false;
    std::string unit = end;
    double mul = 1;
    if (unit == "%") {
        if (!total) return false;
        out = (uint64_t)(total * v / 100.0);
        return true;
    }
    if (unit.empty() || unit == "b") mul = 1;
    else if (unit == "s") mul = SECTOR;
    else if (unit == "k" || unit == "kib" || unit == "kb") mul = 1024;
    else if (unit == "m" || unit == "mib" || unit == "mb") mul = MiB;
    else if (unit == "g" || unit == "gib" || unit == "gb") mul = 1024.0 * MiB;
    else if (unit == "t" || unit == "tib" || unit == "tb") mul = 1024.0 * 1024 * MiB;
    else return false;
    out = (uint64_t)(v * mul);
    return true;
}

uint64_t align_up(uint64_t v) { return (v + MiB - 1) / MiB * MiB; }
uint64_t align_down(uint64_t v) { return v / MiB * MiB; }
uint64_t first_usable(const Disk &) { return MiB; }
uint64_t last_usable(const Disk &d) {
    if (d.table == "gpt") return d.size - MiB;  // GPT keeps a copy at the end
    return d.real ? std::min<uint64_t>(d.size, 0xFFFFFFFFULL * SECTOR) : d.size;  // MBR counts sectors in 32 bits (2 TiB)
}

std::string type_name(const Disk &d, const std::string &t) {
    bool gpt = d.table == "gpt";
    if (t == "fat") return gpt ? "Microsoft basic data" : "W95 FAT32 (LBA)";
    if (t == "swap") return gpt ? "Linux swap" : "Linux swap / Solaris";
    if (t == "efi") return gpt ? "EFI System" : "EFI (FAT-12/16/32)";
    if (t == "ntfs") return gpt ? "Microsoft basic data" : "HPFS/NTFS/exFAT";
    if (t == "other") return u::tr("Desconhecido");
    return gpt ? "Linux filesystem" : "Linux";
}

std::string type_from(const std::string &s0) {
    std::string s = u::lower(s0);
    if (s == "c" || s == "b" || s == "fat" || s == "fat32" || s == "vfat" || s == "11" || s == "msdata") return "fat";
    if (s == "7" || s == "07" || s == "ntfs" || s == "exfat") return "ntfs";
    if (s == "82" || s == "swap" || s == "linux-swap" || s == "19") return "swap";
    if (s == "ef" || s == "efi" || s == "esp" || s == "1") return "efi";
    if (s == "83" || s == "linux" || s == "20" || s == "ext4" || s == "ext3" || s == "ext2") return "linux";
    return "";
}

// free gaps of the disk: [start, end)
std::vector<std::pair<uint64_t, uint64_t>> gaps(const Disk &d) {
    std::vector<std::pair<uint64_t, uint64_t>> out;
    uint64_t at = first_usable(d), last = last_usable(d);
    for (auto &p : d.parts) {
        if (p.start > at && p.start - at >= MiB) out.push_back({at, p.start});
        at = std::max(at, p.start + p.size);
    }
    if (last > at && last - at >= MiB) out.push_back({at, last});
    return out;
}

int next_num(const Disk &d) {
    for (int n = 1;; n++) {
        bool used = false;
        for (auto &p : d.parts) used |= p.num == n;
        if (!used) return n;
    }
}

int max_parts(const Disk &d) { return d.table == "msdos" ? 4 : 128; }

bool overlaps(const Disk &d, uint64_t start, uint64_t size, int skip) {
    for (auto &p : d.parts)
        if (p.num != skip && start < p.start + p.size && p.start < start + size) return true;
    return false;
}

std::string sz(uint64_t b) { return u::human_size(b); }

// a partition of the disk cannot change while mounted
bool any_mounted(const Disk &d, int only = 0) {
    for (auto &p : d.parts)
        if ((only == 0 || p.num == only) && !mounted_at(pdev(d, p.num)).empty()) return true;
    return false;
}

void print_table(const Disk &d) {
    u::out(u::tr("Disco /dev/%s: %s, %llu bytes, %llu setores\n"), d.dev.c_str(), sz(d.size).c_str(), (unsigned long long)d.size,
           (unsigned long long)(d.size / SECTOR));
    if (d.real) u::out(u::tr("Modelo do disco: %s (USB)\n"), d.model.c_str());
    else u::out(u::tr("Modelo do disco: Shield OS disco virtual (%s)\n"), d.id.c_str());
    if (d.table.empty() && !d.fs.empty()) {
        u::out(u::tr("Sem tabela de particoes: o disco inteiro esta formatado em %s (crie uma tabela com fdisk ou parted mklabel)\n"), d.fs.c_str());
        return;
    }
    if (d.table.empty()) {
        u::out("%s", d.real ? u::tr("Sem tabela de particoes (crie com: fdisk ou parted mklabel)\n")
                            : u::tr("Sem tabela de particoes (crie com: fdisk, parted mklabel ou disk create -t gpt)\n"));
        return;
    }
    std::string tbl = d.table == "gpt" ? "gpt" : "dos";
    u::out(u::tr("Tipo de rotulo do disco: %s\nIdentificador do disco: %s\n"), tbl.c_str(), d.uuid.c_str());
    if (d.parts.empty()) return;
    u::out("\n%-12s %10s %10s %10s %8s %s\n", u::tr("Dispositivo"), u::tr("Inicio"), u::tr("Fim"), u::tr("Setores"), u::tr("Tamanho"), u::tr("Tipo"));
    for (auto &p : d.parts) {
        std::string dv = pdev(d, p.num), ty = type_name(d, p.type);
        u::out("%-12s %10llu %10llu %10llu %8s %s\n", dv.c_str(), (unsigned long long)(p.start / SECTOR),
               (unsigned long long)((p.start + p.size) / SECTOR - 1), (unsigned long long)(p.size / SECTOR), sz(p.size).c_str(), ty.c_str());
    }
}

int fail(const char *prog, const std::string &msg) {
    u::err("%s: %s\n", prog, msg.c_str());
    return 1;
}

bool valid_id(const std::string &s) {
    if (s.empty() || s.size() > 32) return false;
    for (char c : s)
        if (!(isalnum((unsigned char)c) || c == '-' || c == '_')) return false;
    return true;
}

std::string free_dev(const std::vector<Disk> &ds) {
    for (char c = 'a'; c <= 'z'; c++) {
        std::string n = std::string("vd") + c;
        bool used = false;
        for (auto &d : ds) used |= d.dev == n;
        if (!used) return n;
    }
    return "";
}

int mount_uid = -1;  // mount -o uid=N: who owns the files of a FAT of a pen drive

// a FAT of a pen drive or HD: the kernel reads and writes it itself (fs_fat.c)
int mount_real(const char *prog, const std::string &dev, const std::string &target, bool quiet) {
    Disk d;
    int n;
    if (!find_dev(dev, d, n)) return fail(prog, not_found(dev, false));
    uint64_t start = 0, size = d.size;
    std::string fs = d.fs, src = "/dev/" + d.dev;
    if (n > 0) {
        Part *p = part_of(d, n);
        start = p->start, size = p->size, fs = p->fs, src = pdev(d, n);
    } else if (!d.table.empty()) return fail(prog, u::fmt(u::tr("%s tem particoes: monte uma delas (exemplo: %s1)"), src.c_str(), src.c_str()));
    if (fs.empty()) return fail(prog, u::fmt(u::tr("%s: a particao nao esta formatada (use mkfs)"), src.c_str()));
    if (fs != "vfat") return fail(prog, u::fmt(u::tr("%s: o Shield OS abre so FAT16 e FAT32, e esta e %s"), src.c_str(), fs.c_str()));
    if (!u::is_dir(target)) {
        int r = u::mkdir_p(target, 0755);
        if (r < 0) return fail(prog, target + ": " + u::strerr(r));
    }
    uint32_t uid = mount_uid >= 0 ? (uint32_t)mount_uid : sys_caller();
    int r = sys_mount_fat(target.c_str(), src.c_str(), d.dev.c_str(), start / SECTOR, size / SECTOR, uid);
    if (r == -EOPNOTSUPP) return fail(prog, u::fmt(u::tr("%s: FAT12 (disquetes) nao e aberto"), src.c_str()));
    if (r == -EINVAL) return fail(prog, u::fmt(u::tr("%s: nao e um FAT valido (formate com mkfs.fat)"), src.c_str()));
    if (r < 0) return fail(prog, target + ": " + u::strerr(r));
    if (!quiet) u::out(u::tr("%s montado em %s\n"), src.c_str(), target.c_str());
    return 0;
}

// mounts a partition: kernel mounts its data folder with the size of the partition
int mount_part(const char *prog, const std::string &dev, const std::string &target, bool quiet = false) {
    Disk d;
    int n;
    if (real_dev(dev)) return mount_real(prog, dev, target, quiet);
    if (!find_dev(dev, d, n) || n == 0) return fail(prog, u::fmt(u::tr("%s: dispositivo nao encontrado"), dev.c_str()));
    Part *p = part_of(d, n);
    if (p->fs.empty()) return fail(prog, u::fmt(u::tr("%s: a particao nao esta formatada (use mkfs)"), pdev(d, n).c_str()));
    if (!u::is_dir(target)) {
        int r = u::mkdir_p(target, 0755);
        if (r < 0) return fail(prog, target + ": " + u::strerr(r));
    }
    std::string data = data_path(d, n);
    u::mkdir_p(data, 0700);
    int r = sys_mount_part(target.c_str(), pdev(d, n).c_str(), data.c_str(), p->size, p->fs == "vfat");
    if (r < 0) return fail(prog, target + ": " + u::strerr(r));
    if (!quiet) u::out(u::tr("%s montado em %s\n"), pdev(d, n).c_str(), target.c_str());
    return 0;
}

int mount_all(bool quiet) {
    std::string t;
    if (u::read_file("/etc/fstab", t) < 0) return 0;
    int bad = 0;
    for (auto &ln : u::split(t, '\n')) {
        std::string l = u::trim(ln);
        if (l.empty() || l[0] == '#') continue;
        auto f = u::split_ws(l);
        if (f.size() < 2) continue;
        if (f.size() > 3 && f[3].find("noauto") != std::string::npos) continue;
        Disk d;
        int n;
        if (real_dev(f[0])) continue;  // pen drives come and go: mounted by hand or in Disks
        if (!find_dev(f[0], d, n) || n == 0) {
            if (!quiet) u::err(u::tr("mount: %s: dispositivo nao encontrado\n"), f[0].c_str());
            bad++;
            continue;
        }
        if (!mounted_at(pdev(d, n)).empty()) continue;
        if (mount_part("mount", f[0], f[1], quiet)) bad++;
    }
    return bad ? 1 : 0;
}

}  // namespace

// ---------- disk ----------

int cmd_disk(int argc, char **argv) {
    u::Args a(argc, argv, "t");
    std::string sub = a.pos.empty() ? "list" : a.pos[0];
    if (sub == "list" || sub == "ls") {
        auto ds = all();
        auto rs = raw_list();
        if (ds.empty()) u::out("%s", u::tr("Nenhum disco virtual. Crie um com: sudo disk create nome tamanho\n"));
        else {
            u::out("%-10s %-6s %8s %-6s %s\n", u::tr("NOME"), "DEV", u::tr("TAMANHO"), u::tr("TABELA"), u::tr("PARTICOES"));
            for (auto &d : ds) {
                std::string tbl = d.table.empty() ? "-" : d.table;
                u::out("%-10s %-6s %8s %-6s %d\n", d.id.c_str(), d.dev.c_str(), sz(d.size).c_str(), tbl.c_str(), (int)d.parts.size());
            }
        }
        if (!rs.empty()) {
            u::out("\n%s", u::tr("Pen drives e HDs:\n"));
            for (auto &r : rs) {
                Disk d;
                if (cached_real(r, d))
                    u::out("  /dev/%s  %s  %s  %s\n", r.name.c_str(), r.model.c_str(), sz(d.size).c_str(), d.table.empty() ? "-" : d.table.c_str());
                else u::out(u::tr("  /dev/%s  %s  (livre para o Android; abra com: sudo disk attach %s)\n"), r.name.c_str(), r.model.c_str(), r.name.c_str());
            }
        }
        return 0;
    }
    if (sub == "attach" || sub == "eject") {  // takes a real drive from Android, or gives it back
        if (!u::is_root()) return fail("disk", u::tr("precisa ser root (tente: sudo disk)"));
        if (a.pos.size() < 2) return fail("disk", u::tr("falta o dispositivo (exemplo: sda)"));
        std::string n = a.pos[1];
        if (u::starts_with(n, "/dev/")) n = n.substr(5);
        if (!is_real_name(n)) return fail("disk", u::fmt(u::tr("%s nao e um pen drive ou HD (exemplo: sda)"), n.c_str()));
        if (sub == "eject") {
            for (auto &m : mounts_of(n)) {  // a FAT of it is open: -f unmounts first
                if (!a.has('f')) return fail("disk", u::fmt(u::tr("%s esta montado em %s: desmonte antes (umount %s) ou use disk eject -f"), m.first.c_str(), m.second.c_str(), m.second.c_str()));
                sys_sync();
                int r = sys_umount(m.second.c_str());
                if (r < 0) return fail("disk", m.second + ": " + (r == -EBUSY ? u::tr("em uso (feche os arquivos e programas que usam essa pasta)") : u::strerr(r)));
            }
            int r = sys_rawdisk_close(n.c_str());
            sys_unlink(cache_path(n).c_str());
            sync_devs();
            if (r < 0 && r != -ENODEV) return fail("disk", n + ": " + raw_error(r));
            u::out(u::tr("/dev/%s liberado. Pode remover o dispositivo, ou desconectar e conectar de novo para o Android abrir.\n"), n.c_str());
            return 0;
        }
        Disk d;
        if (!open_real(n, d)) return fail("disk", why_not);
        sync_devs();
        u::out(u::tr("/dev/%s: %s, %s. O Android deixa de usar o dispositivo ate ele ser ejetado (sudo disk eject %s).\n"), n.c_str(), d.model.c_str(),
               sz(d.size).c_str(), n.c_str());
        return 0;
    }
    if (sub == "boot") {  // at boot (init.d): devices to the kernel and /etc/fstab
        if (!u::is_root()) return 1;
        u::mkdir_p(DIR_, 0755);
        sync_devs();
        return mount_all(true);
    }
    if (sub == "sync") {
        if (!u::is_root()) return fail("disk", u::tr("precisa ser root (tente: sudo disk)"));
        sync_devs();
        return 0;
    }
    if (sub != "create" && sub != "remove" && sub != "rm" && sub != "resize") {
        u::err("%s", u::tr("uso: disk [list] | create nome tamanho [-t gpt|msdos] | resize nome tamanho | remove nome [-y] | attach sdX | eject sdX\n"));
        return 2;
    }
    if (!u::is_root()) return fail("disk", u::tr("precisa ser root (tente: sudo disk)"));
    if (a.pos.size() < 2) return fail("disk", u::tr("falta o nome do disco"));
    std::string id = a.pos[1];
    if (sub == "create") {
        if (!valid_id(id) || is_real_name(id)) return fail("disk", u::tr("nome invalido: use letras, numeros, - e _"));
        uint64_t size;
        if (a.pos.size() < 3 || !parse_size(a.pos[2], 0, size)) return fail("disk", u::tr("tamanho invalido (exemplos: 64M, 2G)"));
        size = align_down(size);
        if (size < 4 * MiB) return fail("disk", u::tr("o disco precisa ter pelo menos 4 MiB"));
        if (size > 1024ULL * 1024 * MiB) return fail("disk", u::tr("o disco pode ter no maximo 1 TiB"));
        u::mkdir_p(DIR_, 0755);
        sys_chmod(DIR_, 0755);
        auto ds = all();
        Disk tmp;
        if (load(id, tmp)) return fail("disk", u::fmt(u::tr("o disco %s ja existe"), id.c_str()));
        Disk d;
        d.id = id;
        d.dev = free_dev(ds);
        if (d.dev.empty()) return fail("disk", u::tr("limite de 26 discos"));
        d.size = size;
        std::string t = a.val('t');
        if (t == "dos" || t == "mbr") t = "msdos";
        if (!t.empty() && t != "gpt" && t != "msdos") return fail("disk", u::tr("tabela invalida: use gpt ou msdos"));
        d.table = t;
        d.uuid = t == "msdos" ? "0x" + new_uuid(true).substr(0, 4) + new_uuid(true).substr(5, 4) : new_uuid(false);
        int r = save(d);
        if (r < 0) return fail("disk", u::strerr(r));
        u::mkdir_p(std::string(DIR_) + "/" + id, 0700);
        sync_devs();
        sys_audit("disk.create", id.c_str());
        u::out(u::tr("Disco %s criado: /dev/%s, %s\n"), id.c_str(), d.dev.c_str(), sz(size).c_str());
        return 0;
    }
    Disk d;
    if (real_dev(id)) return fail("disk", u::tr("pen drives e HDs nao sao apagados nem mudam de tamanho: use fdisk ou parted, e disk eject"));
    if (!load(id, d)) return fail("disk", u::fmt(u::tr("disco nao encontrado: %s"), id.c_str()));
    if (any_mounted(d)) return fail("disk", u::fmt(u::tr("%s tem particoes montadas: desmonte antes (umount)"), id.c_str()));
    if (sub == "resize") {
        uint64_t size;
        if (a.pos.size() < 3 || !parse_size(a.pos[2], 0, size)) return fail("disk", u::tr("tamanho invalido (exemplos: 64M, 2G)"));
        size = align_down(size);
        uint64_t need = d.table == "gpt" ? MiB : 0;
        for (auto &p : d.parts) need = std::max(need, p.start + p.size + (d.table == "gpt" ? MiB : 0));
        if (size < need || size < 4 * MiB) return fail("disk", u::tr("as particoes nao cabem nesse tamanho"));
        d.size = size;
        save(d);
        sync_devs();
        u::out(u::tr("Disco %s agora tem %s\n"), id.c_str(), sz(size).c_str());
        return 0;
    }
    if (!a.has('y') && !u::confirm(u::fmt(u::tr("Apagar o disco %s e todos os arquivos das particoes?"), id.c_str()))) return 1;
    u::remove_tree(std::string(DIR_) + "/" + id);
    sys_unlink(table_path(id).c_str());
    sync_devs();
    sys_audit("disk.remove", id.c_str());
    u::out(u::tr("Disco %s apagado\n"), id.c_str());
    return 0;
}

// ---------- lsblk ----------

int cmd_lsblk(int argc, char **argv) {
    u::Args a(argc, argv);
    bool full = a.has('f'), pairs = a.has('P'), bytes = a.has('b');
    auto ds = all();
    std::vector<Raw> idle;  // real drives still with Android
    for (auto &r : raw_list()) {
        Disk d;
        if (cached_real(r, d)) ds.push_back(d);
        else idle.push_back(r);
    }
    if (pairs) {  // machine-readable, for the Disks app
        for (auto &r : idle)
            u::write_str(1, "NAME=\"" + r.name + "\" DISK=\"" + r.name + "\" TYPE=\"disk\" SIZE=\"0\" TRAN=\"usb\" MODEL=\"" + r.model + "\" OPEN=\"0\"\n");
        for (auto &d : ds) {
            std::string extra = d.real ? " TRAN=\"usb\" MODEL=\"" + d.model + "\" OPEN=\"1\" FSTYPE=\"" + d.fs + "\" LABEL=\"" + d.label + "\"" : "";
            u::write_str(1, "NAME=\"" + d.dev + "\" DISK=\"" + d.id + "\" TYPE=\"disk\" SIZE=\"" + std::to_string(d.size) + "\" TABLE=\"" + d.table +
                                "\" UUID=\"" + d.uuid + "\"" + extra + "\n");
            for (auto &p : d.parts) {
                std::string dev = pdev(d, p.num), mp = mounted_at(dev);
                uint64_t used = 0;
                bool known = used_space(dev, used);
                u::write_str(1, "NAME=\"" + d.dev + std::to_string(p.num) + "\" DISK=\"" + d.id + "\" TYPE=\"part\" NUM=\"" + std::to_string(p.num) +
                                    "\" START=\"" + std::to_string(p.start) + "\" SIZE=\"" + std::to_string(p.size) + "\" PTYPE=\"" + p.type + "\" FSTYPE=\"" +
                                    p.fs + "\" LABEL=\"" + p.label + "\" PARTLABEL=\"" + p.name + "\" UUID=\"" + p.uuid + "\" MOUNTPOINT=\"" + mp +
                                    "\" USED=\"" + (known ? std::to_string(used) : "") + "\"\n");
            }
        }
        return 0;
    }
    if (full) u::out("%-10s %-7s %-12s %-36s %s\n", u::tr("NOME"), u::tr("FORMATO"), u::tr("ROTULO"), "UUID", u::tr("MONTADO EM"));
    else u::out("%-10s %9s %-5s %s\n", u::tr("NOME"), u::tr("TAMANHO"), u::tr("TIPO"), u::tr("MONTADO EM"));
    for (auto &d : ds) {
        std::string size = bytes ? std::to_string(d.size) : sz(d.size);
        if (full) u::out("%-10s %-7s %-12s %-36s\n", d.dev.c_str(), d.fs.c_str(), d.label.c_str(), d.fs.empty() ? "" : d.uuid.c_str());
        else u::out("%-10s %9s %-5s%s\n", d.dev.c_str(), size.c_str(), u::tr("disco"), d.real ? ("  " + d.model).c_str() : "");
        for (size_t i = 0; i < d.parts.size(); i++) {
            auto &p = d.parts[i];
            std::string name = std::string(i + 1 == d.parts.size() ? "└─" : "├─") + d.dev + std::to_string(p.num);
            std::string mp = mounted_at(pdev(d, p.num)), ps = bytes ? std::to_string(p.size) : sz(p.size);
            // the tree takes 2 columns but 6 bytes: pads by hand
            std::string pad(name.size() < 14 ? 14 - name.size() : 1, ' ');
            if (full) u::out("%s%s %-7s %-12s %-36s %s\n", name.c_str(), pad.c_str(), p.fs.c_str(), p.label.c_str(), p.uuid.c_str(), mp.c_str());
            else u::out("%s%s %9s %-5s %s\n", name.c_str(), pad.c_str(), ps.c_str(), "part", mp.c_str());
        }
    }
    for (auto &r : idle) {
        if (full) u::out("%-10s\n", r.name.c_str());
        else u::out(u::tr("%-10s %9s %-5s  %s (com o Android: sudo disk attach %s)\n"), r.name.c_str(), "-", u::tr("disco"), r.model.c_str(), r.name.c_str());
    }
    if (ds.empty() && idle.empty() && !pairs) u::out("%s", u::tr("Nenhum disco virtual. Crie um com: sudo disk create nome tamanho\n"));
    return 0;
}

// ---------- changes shared by fdisk and parted ----------

namespace {

int add_part(Disk &d, uint64_t start, uint64_t end, const std::string &type, const std::string &name, std::string &why) {
    if (d.table.empty()) {
        why = u::tr("o disco nao tem tabela de particoes");
        return -1;
    }
    if ((int)d.parts.size() >= max_parts(d)) {
        why = d.table == "msdos" ? u::tr("a tabela MBR aceita no maximo 4 particoes") : u::tr("limite de particoes atingido");
        return -1;
    }
    start = align_up(std::max(start, first_usable(d)));
    end = std::min(align_down(end), last_usable(d));
    if (end <= start || end - start < MiB) {
        why = u::tr("a particao precisa ter pelo menos 1 MiB");
        return -1;
    }
    if (overlaps(d, start, end - start, 0)) {
        why = u::tr("o espaco escolhido ja esta em uso por outra particao");
        return -1;
    }
    Part p;
    p.num = next_num(d);
    p.start = start;
    p.size = end - start;
    p.type = type.empty() ? "linux" : type;
    p.name = name;
    p.uuid = new_uuid(false);
    d.parts.push_back(p);
    std::sort(d.parts.begin(), d.parts.end(), [](const Part &a, const Part &b) { return a.start < b.start; });
    return p.num;
}

// writes the new table: removes the data of the partitions that left, keeps the others
int commit(const Disk &before, Disk &after, const char *prog) {
    if (before.real) {
        auto ms = mounts_of(before.dev);  // the kernel's FAT driver is using it: the table does not change under it
        if (!ms.empty()) return fail(prog, u::fmt(u::tr("%s esta montado em %s: desmonte antes (umount %s)"), ms[0].first.c_str(), ms[0].second.c_str(), ms[0].second.c_str()));
        // a new partition starts empty: erases what an old one left at its start (like a new disk would be)
        for (auto &p : after.parts) {
            bool same = false;
            for (auto &b : before.parts) same |= !after.fresh && b.num == p.num && b.start == p.start;
            if (same) continue;
            if (p.puuid.empty()) p.puuid = p.uuid.size() == 36 ? p.uuid : new_uuid(false);
            p.fs.clear(), p.label.clear(), p.uuid.clear();
            if (!raw_zero(after.dev, p.start / SECTOR, std::min<uint64_t>(2048, p.size / SECTOR))) return fail(prog, after.dev + ": " + raw_error(-EIO));
        }
        std::string why;
        if (!write_real(after, why)) return fail(prog, after.dev + ": " + why);
        sync_devs();
        sys_audit("disk.table", after.dev.c_str());
        return 0;
    }
    for (auto &p : before.parts) {
        Part *q = part_of(after, p.num);
        bool gone = !q || q->start != p.start;
        bool shrunk = q && !gone && q->size < p.size;
        if ((gone || shrunk) && !mounted_at(pdev(before, p.num)).empty())
            return fail(prog, u::fmt(u::tr("%s esta montado: desmonte antes (umount)"), pdev(before, p.num).c_str()));
        if (shrunk && !q->fs.empty()) {
            uint64_t used = tree_size(data_path(before, p.num));
            if (used > q->size) return fail(prog, u::fmt(u::tr("%s tem %s de arquivos e nao cabe em %s"), pdev(before, p.num).c_str(), sz(used).c_str(), sz(q->size).c_str()));
        }
    }
    for (auto &p : before.parts) {
        Part *q = part_of(after, p.num);
        if (!q || q->start != p.start) {
            u::remove_tree(data_path(before, p.num));
            if (q) q->fs.clear(), q->label.clear();  // a new partition in the same number starts empty
        }
    }
    int r = save(after);
    if (r < 0) return fail(prog, u::strerr(r));
    sync_devs();
    sys_audit("disk.table", after.id.c_str());
    return 0;
}

}  // namespace

// ---------- fdisk ----------

namespace {

bool fdisk_line(const std::string &prompt, std::string &out) {
    u::write_str(1, prompt);
    std::string s;
    if (!u::read_line(0, s)) return false;
    if (!s.empty() && s.back() == '\r') s.pop_back();
    out = u::trim(s);
    return true;
}

void fdisk_help() {
    u::out("%s", u::tr("\nAjuda:\n"
                       "  p   mostra a tabela de particoes\n"
                       "  n   cria uma particao\n"
                       "  d   apaga uma particao\n"
                       "  t   muda o tipo de uma particao\n"
                       "  l   lista os tipos\n"
                       "  F   mostra o espaco livre\n"
                       "  g   cria uma tabela GPT vazia\n"
                       "  o   cria uma tabela MBR (DOS) vazia\n"
                       "  w   grava a tabela e sai\n"
                       "  q   sai sem gravar\n\n"));
}

}  // namespace

int cmd_fdisk(int argc, char **argv) {
    u::Args a(argc, argv);
    if (a.has('l') || a.pos.empty()) {
        auto ds = all();
        std::vector<Raw> idle;
        if (a.pos.empty()) {
            auto rs = all_real(true);
            ds.insert(ds.end(), rs.begin(), rs.end());
            for (auto &r : raw_list())
                if (!r.open) idle.push_back(r);
        }
        if (!a.pos.empty()) {
            Disk d;
            int n;
            if (!find_dev(a.pos[0], d, n) || n != 0) return fail("fdisk", not_found(a.pos[0], true));
            ds = {d};
        }
        if (ds.empty() && idle.empty()) u::out("%s", u::tr("Nenhum disco virtual. Crie um com: sudo disk create nome tamanho\n"));
        for (size_t i = 0; i < ds.size(); i++) {
            if (i) u::out("\n");
            print_table(ds[i]);
        }
        for (auto &r : idle)
            u::out(u::tr("%sDisco /dev/%s: %s (USB), com o Android. Para ver as particoes: sudo fdisk -l /dev/%s\n"), ds.empty() ? "" : "\n", r.name.c_str(), r.model.c_str(),
                   r.name.c_str());
        return 0;
    }
    if (!u::is_root()) return fail("fdisk", u::tr("precisa ser root (tente: sudo fdisk)"));
    Disk before;
    int pn;
    if (!find_dev(a.pos[0], before, pn) || pn != 0) return fail("fdisk", not_found(a.pos[0], true));
    Disk d = before;
    u::out("%s", u::tr("\nBem-vindo ao fdisk do Shield OS.\nAs mudancas ficam so na memoria ate voce gravar com w.\n\n"));
    if (d.table.empty()) u::out("%s", u::tr("O disco nao tem tabela de particoes. Crie uma com g (GPT) ou o (MBR).\n"));
    for (;;) {
        std::string c;
        if (!fdisk_line(u::tr("Comando (m para ajuda): "), c)) {
            u::out("\n");
            return 1;
        }
        if (c.empty()) continue;
        if (c == "m") fdisk_help();
        else if (c == "p") {
            u::out("\n");
            print_table(d);
            u::out("\n");
        } else if (c == "l") {
            u::out("%s", d.table == "msdos" ? " 83 Linux\n  c W95 FAT32 (LBA)\n  7 HPFS/NTFS/exFAT\n 82 Linux swap / Solaris\n ef EFI (FAT-12/16/32)\n"
                                            : "  1 EFI System\n 11 Microsoft basic data\n 19 Linux swap\n 20 Linux filesystem\n");
        } else if (c == "F") {
            auto g = gaps(d);
            u::out(u::tr("Espaco livre em /dev/%s:\n"), d.dev.c_str());
            for (auto &x : g)
                u::out("  %llu - %llu  (%s)\n", (unsigned long long)(x.first / SECTOR), (unsigned long long)(x.second / SECTOR - 1), sz(x.second - x.first).c_str());
            if (g.empty()) u::out("%s", u::tr("  nenhum\n"));
        } else if (c == "g" || c == "o") {
            d.table = c == "g" ? "gpt" : "msdos";
            d.parts.clear();
            d.fresh = true;
            d.uuid = c == "g" ? new_uuid(false) : "0x" + new_uuid(true).substr(0, 4) + new_uuid(true).substr(5, 4);
            u::out(c == "g" ? u::tr("Nova tabela GPT criada (%s).\n") : u::tr("Nova tabela MBR (DOS) criada (%s).\n"), d.uuid.c_str());
        } else if (c == "n") {
            if (d.table.empty()) {
                u::out("%s", u::tr("Crie antes uma tabela com g ou o.\n"));
                continue;
            }
            auto g = gaps(d);
            if (g.empty() || (int)d.parts.size() >= max_parts(d)) {
                u::out("%s", u::tr("Nao ha espaco livre para outra particao.\n"));
                continue;
            }
            int num = next_num(d);
            std::string s;
            if (!fdisk_line(u::fmt(u::tr("Numero da particao (padrao %d): "), num), s)) return 1;
            if (!s.empty()) {
                int want = atoi(s.c_str());
                if (want < 1 || want > max_parts(d) || part_of(d, want)) {
                    u::out("%s", u::tr("Numero invalido ou em uso.\n"));
                    continue;
                }
                num = want;
            }
            uint64_t first = g[0].first;
            if (!fdisk_line(u::fmt(u::tr("Primeiro setor (%llu-%llu, padrao %llu): "), (unsigned long long)(first_usable(d) / SECTOR),
                                   (unsigned long long)(last_usable(d) / SECTOR - 1), (unsigned long long)(first / SECTOR)), s)) return 1;
            if (!s.empty()) first = strtoull(s.c_str(), nullptr, 10) * SECTOR;
            uint64_t limit = last_usable(d);
            for (auto &x : g)
                if (first >= x.first && first < x.second) limit = x.second;
            if (!fdisk_line(u::fmt(u::tr("Ultimo setor, +setores ou +tamanho{K,M,G} (padrao %llu): "), (unsigned long long)(limit / SECTOR - 1)), s)) return 1;
            uint64_t end = limit;
            if (!s.empty()) {
                uint64_t v;
                if (s[0] == '+') {
                    std::string rest = s.substr(1);
                    bool sectors = !rest.empty() && isdigit((unsigned char)rest.back());
                    if (sectors) end = first + strtoull(rest.c_str(), nullptr, 10) * SECTOR;
                    else if (parse_size(rest, 0, v)) end = first + v;
                    else {
                        u::out("%s", u::tr("Tamanho invalido.\n"));
                        continue;
                    }
                } else end = (strtoull(s.c_str(), nullptr, 10) + 1) * SECTOR;
            }
            std::string why;
            int got = add_part(d, first, std::min(end, limit), "linux", "", why);
            if (got < 0) {
                u::out("%s\n", why.c_str());
                continue;
            }
            if (got != num) {  // the number asked
                part_of(d, got)->num = num;
            }
            u::out(u::tr("Criada a particao %d de tipo '%s' e tamanho %s.\n"), num, type_name(d, "linux").c_str(), sz(part_of(d, num)->size).c_str());
        } else if (c == "d" || c == "t") {
            if (d.parts.empty()) {
                u::out("%s", u::tr("Nao ha particoes.\n"));
                continue;
            }
            std::string s;
            int def = d.parts.back().num;
            if (!fdisk_line(u::fmt(u::tr("Numero da particao (padrao %d): "), def), s)) return 1;
            int num = s.empty() ? def : atoi(s.c_str());
            Part *p = part_of(d, num);
            if (!p) {
                u::out("%s", u::tr("Essa particao nao existe.\n"));
                continue;
            }
            if (c == "d") {
                d.parts.erase(std::remove_if(d.parts.begin(), d.parts.end(), [&](const Part &x) { return x.num == num; }), d.parts.end());
                u::out(u::tr("A particao %d foi apagada.\n"), num);
            } else {
                if (!fdisk_line(u::tr("Tipo (l lista os tipos): "), s)) return 1;
                std::string t = type_from(s);
                if (t.empty()) {
                    u::out("%s", u::tr("Tipo desconhecido.\n"));
                    continue;
                }
                p->type = t;
                u::out(u::tr("O tipo da particao %d agora e '%s'.\n"), num, type_name(d, t).c_str());
            }
        } else if (c == "w") {
            if (commit(before, d, "fdisk")) continue;
            u::out("%s", u::tr("A tabela de particoes foi gravada.\n"));
            return 0;
        } else if (c == "q") {
            return 0;
        } else u::out(u::tr("%s: comando desconhecido\n"), c.c_str());
    }
}

// ---------- parted ----------

int cmd_parted(int argc, char **argv) {
    u::Args a(argc, argv);
    if (a.pos.empty() || a.has('h')) {
        u::err("%s", u::tr("uso: parted [-s] /dev/vdX comando...\n"
                           "  print | mklabel gpt|msdos | mkpart nome [formato] inicio fim\n"
                           "  resizepart N fim | rm N | name N nome | set N tipo linux|fat|swap|efi\n"));
        return 2;
    }
    Disk before;
    int pn;
    if (!find_dev(a.pos[0], before, pn) || pn != 0) return fail("parted", not_found(a.pos[0], true));
    Disk d = before;
    std::vector<std::string> w(a.pos.begin() + 1, a.pos.end());
    if (w.empty()) w = {"print"};
    bool changed = false;
    // where a size given as "end" lands: % of the disk, or a size counted from the start of the disk
    auto at = [&](const std::string &s, uint64_t &out) {
        if (!parse_size(s, d.size, out)) return false;
        bool plain = !s.empty() && isdigit((unsigned char)s.back());
        if (plain) out = (uint64_t)(strtod(s.c_str(), nullptr) * 1000 * 1000);  // parted counts plain numbers in MB
        if (out > d.size) out = d.size;
        return true;
    };
    for (size_t i = 0; i < w.size();) {
        std::string c = w[i++];
        auto need = [&](size_t n) { return i + n <= w.size(); };
        if (c == "print" || c == "p") {
            print_table(d);
        } else if (c == "mklabel" || c == "mktable") {
            if (!need(1)) return fail("parted", u::tr("mklabel: falta o tipo (gpt ou msdos)"));
            std::string t = w[i++];
            if (t != "gpt" && t != "msdos" && t != "dos") return fail("parted", u::tr("tabela invalida: use gpt ou msdos"));
            d.table = t == "gpt" ? "gpt" : "msdos";
            d.parts.clear();
            d.fresh = true;
            d.uuid = d.table == "gpt" ? new_uuid(false) : "0x" + new_uuid(true).substr(0, 4) + new_uuid(true).substr(5, 4);
            changed = true;
        } else if (c == "mkpart") {
            // mkpart NAME [FS] START END: the format only gives the type, like the real parted (mkfs formats)
            std::vector<std::string> args;
            while (i < w.size() && args.size() < 4) {
                std::string x = w[i];
                if (x == "print" || x == "mkpart" || x == "rm" || x == "resizepart" || x == "name" || x == "set" || x == "mklabel") break;
                args.push_back(x);
                i++;
            }
            if (args.size() < 2) return fail("parted", u::tr("mkpart: use mkpart nome [formato] inicio fim"));
            std::string name, fs;
            if (args.size() == 2) {
            } else if (args.size() == 3) name = args[0];
            else {
                name = args[0];
                fs = args[1];
            }
            uint64_t s, e;
            if (!at(args[args.size() - 2], s) || !at(args.back(), e)) return fail("parted", u::tr("inicio ou fim invalido (exemplos: 1MiB, 50%, 100%)"));
            if (name == "primary" || name == "logical" || name == "extended") name.clear();
            std::string t = fs.empty() ? "linux" : type_from(fs);
            if (t.empty()) t = "linux";
            std::string why;
            if (add_part(d, s, e, t, name, why) < 0) return fail("parted", why);
            changed = true;
        } else if (c == "rm") {
            if (!need(1)) return fail("parted", u::tr("rm: falta o numero da particao"));
            int n = atoi(w[i++].c_str());
            if (!part_of(d, n)) return fail("parted", u::fmt(u::tr("a particao %d nao existe"), n));
            d.parts.erase(std::remove_if(d.parts.begin(), d.parts.end(), [&](const Part &x) { return x.num == n; }), d.parts.end());
            changed = true;
        } else if (c == "resizepart") {
            if (!need(2)) return fail("parted", u::tr("resizepart: use resizepart N fim"));
            int n = atoi(w[i++].c_str());
            Part *p = part_of(d, n);
            if (!p) return fail("parted", u::fmt(u::tr("a particao %d nao existe"), n));
            uint64_t e;
            if (!at(w[i++], e)) return fail("parted", u::tr("fim invalido (exemplos: 64MiB, 100%)"));
            e = std::min(align_down(e), last_usable(d));
            if (e <= p->start + MiB - 1) return fail("parted", u::tr("a particao precisa ter pelo menos 1 MiB"));
            if (overlaps(d, p->start, e - p->start, n)) return fail("parted", u::tr("o novo fim invade outra particao"));
            if (!mounted_at(pdev(d, n)).empty()) return fail("parted", u::fmt(u::tr("%s esta montado: desmonte antes (umount)"), pdev(d, n).c_str()));
            if (d.real && !p->fs.empty() && e - p->start != p->size)
                return fail("parted", u::fmt(u::tr("%s tem um sistema de arquivos %s: num pen drive ou HD o tamanho so muda apagando e criando a particao de novo"), pdev(d, n).c_str(), p->fs.c_str()));
            p->size = e - p->start;
            changed = true;
        } else if (c == "name") {
            if (!need(2)) return fail("parted", u::tr("name: use name N nome"));
            int n = atoi(w[i++].c_str());
            Part *p = part_of(d, n);
            if (!p) return fail("parted", u::fmt(u::tr("a particao %d nao existe"), n));
            if (d.table != "gpt") return fail("parted", u::tr("so tabelas GPT guardam nomes de particao"));
            p->name = w[i++];
            changed = true;
        } else if (c == "set" || c == "type") {
            if (!need(2)) return fail("parted", u::tr("set: use set N tipo linux|fat|swap|efi"));
            int n = atoi(w[i++].c_str());
            std::string tw = w[i++];
            if (tw == "type" && i < w.size()) tw = w[i++];
            Part *p = part_of(d, n);
            if (!p) return fail("parted", u::fmt(u::tr("a particao %d nao existe"), n));
            std::string t = type_from(tw);
            if (t.empty()) return fail("parted", u::tr("tipo desconhecido: use linux, fat, swap ou efi"));
            p->type = t;
            changed = true;
        } else return fail("parted", u::fmt(u::tr("comando desconhecido: %s"), c.c_str()));
    }
    if (changed) {
        if (!u::is_root()) return fail("parted", u::tr("precisa ser root (tente: sudo parted)"));
        if (commit(before, d, "parted")) return 1;
    }
    return 0;
}

// ---------- mkfs ----------

static int mkfs_run(const char *prog, std::string type, int argc, char **argv) {
    u::Args a(argc, argv, "tLn");
    if (type.empty()) type = a.val('t', "ext4");
    if (type == "fat" || type == "fat32" || type == "msdos") type = "vfat";
    if (type != "ext4" && type != "vfat") return fail(prog, u::fmt(u::tr("formato nao suportado: %s (use ext4 ou vfat)"), type.c_str()));
    if (a.pos.empty()) {
        u::err(u::tr("uso: %s [-t ext4|vfat] [-L rotulo] [-F] /dev/vdXN\n"), prog);
        return 2;
    }
    if (!u::is_root()) return fail(prog, u::fmt(u::tr("precisa ser root (tente: sudo %s)"), prog));
    Disk d;
    int n;
    if (!find_dev(a.pos[0], d, n)) return fail(prog, not_found(a.pos[0], false));
    if (n == 0) return fail(prog, u::tr("formate uma particao (por exemplo /dev/vda1), nao o disco inteiro"));
    Part *p = part_of(d, n);
    std::string dev = pdev(d, n);
    if (!mounted_at(dev).empty()) return fail(prog, u::fmt(u::tr("%s esta montado: desmonte antes (umount)"), dev.c_str()));
    std::string label = a.has('L') ? a.val('L') : a.val('n');
    if (type == "vfat") {
        if (label.size() > 11) return fail(prog, u::tr("rotulo FAT tem no maximo 11 letras"));
        for (auto &ch : label) ch = (char)toupper((unsigned char)ch);
    } else if (label.size() > 16) return fail(prog, u::tr("rotulo ext4 tem no maximo 16 letras"));
    if (d.real && type != "vfat") return fail(prog, u::tr("em pen drives e HDs o Shield OS formata em FAT32, que todos os sistemas leem: use mkfs -t vfat"));
    if (!p->fs.empty() && !a.has('F') && !a.has('y') &&
        !u::confirm(u::fmt(u::tr("%s ja tem um sistema de arquivos %s. Apagar tudo e formatar?"), dev.c_str(), p->fs.c_str())))
        return 1;
    if (d.real) {
        bool fat16 = false;
        std::string uuid, why;
        if (!fat_format(d.dev, *p, label, fat16, uuid, why)) return fail(prog, dev + ": " + why);
        // the type in the table says FAT too, so that Windows and Android recognize it
        std::string code = d.table == "gpt" ? std::string(GPT_DATA) : hex2(fat16 ? 0x0e : 0x0c);
        if (!d.table.empty() && (p->type != "fat" || p->raw != code)) {
            p->type = "fat";
            p->raw = code;
            if (!write_real(d, why)) return fail(prog, dev + ": " + why);
        }
        p->fs = "vfat";
        p->label = label;
        p->uuid = uuid;
        save(d);
        sys_audit("mkfs", dev.c_str());
        u::out(fat16 ? u::tr("Criando sistema de arquivos FAT16 em %s: %s, UUID %s\n") : u::tr("Criando sistema de arquivos FAT32 em %s: %s, UUID %s\n"), dev.c_str(),
               sz(p->size).c_str(), uuid.c_str());
        return 0;
    }
    std::string data = data_path(d, n);
    u::mkdir_p(data, 0700);
    int r = sys_part_format(data.c_str());
    if (r < 0) return fail(prog, dev + ": " + u::strerr(r));
    p->fs = type;
    p->label = label;
    p->uuid = type == "vfat" ? new_uuid(true) : new_uuid(false);
    if (p->type == "linux" && type == "vfat") p->type = "fat";
    else if (p->type == "fat" && type == "ext4") p->type = "linux";
    save(d);
    sys_audit("mkfs", dev.c_str());
    if (type == "ext4") u::out(u::tr("Criando sistema de arquivos ext4 em %s: %s, UUID %s\n"), dev.c_str(), sz(p->size).c_str(), p->uuid.c_str());
    else u::out(u::tr("Criando sistema de arquivos FAT32 em %s: %s, UUID %s\n"), dev.c_str(), sz(p->size).c_str(), p->uuid.c_str());
    return 0;
}

int cmd_mkfs(int argc, char **argv) {
    std::string me = u::basename(argv[0]);
    std::string type = me == "mkfs.ext4" ? "ext4" : (me == "mkfs.fat" || me == "mkfs.vfat") ? "vfat" : "";
    return mkfs_run(me.c_str(), type, argc, argv);
}

// ---------- blkid ----------

int cmd_blkid(int argc, char **argv) {
    u::Args a(argc, argv);
    int shown = 0;
    auto ds = all();
    auto rs = all_real(false);
    ds.insert(ds.end(), rs.begin(), rs.end());
    for (auto &d : ds)
        for (auto &p : d.parts) {
            std::string dev = pdev(d, p.num);
            if (!a.pos.empty() && std::find(a.pos.begin(), a.pos.end(), dev) == a.pos.end()) continue;
            if (p.fs.empty() && a.pos.empty()) continue;
            std::string l = dev + ":";
            if (!p.label.empty()) l += " LABEL=\"" + p.label + "\"";
            if (!p.fs.empty()) l += " UUID=\"" + p.uuid + "\" TYPE=\"" + p.fs + "\"";
            if (!p.name.empty()) l += " PARTLABEL=\"" + p.name + "\"";
            if (!p.puuid.empty()) l += " PARTUUID=\"" + p.puuid + "\"";
            u::write_str(1, l + "\n");
            shown++;
        }
    return shown || a.pos.empty() ? 0 : 2;
}

// ---------- fsck ----------

int cmd_fsck(int argc, char **argv) {
    u::Args a(argc, argv);
    if (a.pos.empty()) {
        u::err("%s", u::tr("uso: fsck /dev/vdXN\n"));
        return 2;
    }
    if (!u::is_root()) return fail("fsck", u::tr("precisa ser root (tente: sudo fsck)"));
    Disk d;
    int n;
    if (real_dev(a.pos[0])) return fail("fsck", u::tr("o fsck ainda nao verifica pen drives e HDs: use um computador"));
    if (!find_dev(a.pos[0], d, n) || n == 0) return fail("fsck", not_found(a.pos[0], false));
    Part *p = part_of(d, n);
    std::string dev = pdev(d, n);
    if (p->fs.empty()) return fail("fsck", u::fmt(u::tr("%s nao tem sistema de arquivos"), dev.c_str()));
    if (!mounted_at(dev).empty()) return fail("fsck", u::fmt(u::tr("%s esta montado: desmonte antes (umount)"), dev.c_str()));
    std::string data = data_path(d, n);
    // counts the files and the space they take
    uint64_t files = 0, dirs = 0, bytes = 0;
    std::vector<std::string> todo = {data};
    while (!todo.empty()) {
        std::string cur = todo.back();
        todo.pop_back();
        std::vector<kdirent_t> ents;
        if (u::list_dir(cur, ents, false) < 0) continue;
        for (auto &e : ents) {
            std::string full = u::join(cur, e.name);
            if (e.type == KT_DIR) {
                dirs++;
                todo.push_back(full);
            } else {
                kstat_t st;
                if (sys_stat(full.c_str(), &st) == 0) bytes += st.size;
                files++;
            }
        }
    }
    u::out(u::tr("%s (%s): %llu arquivos, %llu pastas, %s de %s usados\n"), dev.c_str(), p->fs.c_str(), (unsigned long long)files,
           (unsigned long long)dirs, sz(bytes).c_str(), sz(p->size).c_str());
    if (bytes > p->size) {
        u::out("%s", u::tr("Aviso: os arquivos passam do tamanho da particao. Apague alguns ou aumente a particao.\n"));
        return 1;
    }
    u::out("%s", u::tr("Nenhum problema encontrado.\n"));
    return 0;
}

// ---------- mount and umount of the virtual disks (called by cmd_mount / cmd_umount) ----------

int disk_mount(const std::string &dev, const std::string &target, int uid) {
    mount_uid = uid;
    return mount_part("mount", dev, target);
}
int disk_mount_all() { return mount_all(false); }

// the mount point of a device, so that "umount /dev/vda1" works
std::string disk_mountpoint(const std::string &dev) {
    Disk d;
    int n;
    if (real_dev(dev)) return mounted_at(u::starts_with(dev, "/dev/") ? dev : "/dev/" + dev);
    if (!find_dev(dev, d, n) || n == 0) return "";
    return mounted_at(pdev(d, n));
}

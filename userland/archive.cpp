// Shield OS - extract and zip: .zip, .tar and .tar.gz files.
// Downloaded files are not trusted: all names are checked before anything is
// written, there is a size limit and nothing that exists is overwritten.
#include "ulib.h"
#include "spi_format.h"
#include <zlib.h>
#include <cstring>
#include <ctime>
#include <algorithm>
#include <functional>

namespace {

const uint64_t kMaxArchive = 256ull << 20, kMaxTotal = 512ull << 20;
const size_t kMaxEntries = 20000;

struct Item {
    std::string name;
    bool dir = false;
    size_t off = 0, packed = 0;
    uint64_t size = 0;
    uint32_t crc = 0;
    int method = 0;  // 0 uncompressed, 8 deflate
    bool check = false;
};

uint32_t le(const std::string &s, size_t o, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v |= (uint32_t)(uint8_t)s[o + (size_t)i] << (8 * i);
    return v;
}

// removes "./" and extra slashes; false if the name tries to leave the destination folder
bool clean_name(std::string &n) {
    if (n.empty() || n[0] == '/') return false;
    std::string out;
    for (auto &p : u::split(n, '/')) {
        if (p == ".") continue;
        out += (out.empty() ? "" : "/") + p;
    }
    n = out;
    return n.empty() || spi::safe_rel_path(n);
}

// decompresses in blocks; sink returns false to stop
int inflate_to(const std::string &s, size_t off, size_t len, int wbits, uint64_t limit,
               const std::function<bool(const char *, size_t)> &sink) {
    z_stream z;
    memset(&z, 0, sizeof z);
    if (inflateInit2(&z, wbits) != Z_OK) return -ENOMEM;
    z.next_in = (Bytef *)s.data() + off;
    z.avail_in = (uInt)len;
    std::string buf(65536, '\0');
    uint64_t total = 0;
    int r = Z_OK, err = 0;
    while (r != Z_STREAM_END && !err) {
        z.next_out = (Bytef *)&buf[0];
        z.avail_out = (uInt)buf.size();
        r = inflate(&z, Z_NO_FLUSH);
        size_t got = buf.size() - z.avail_out;
        total += got;
        if (r != Z_OK && r != Z_STREAM_END) err = -EIO;
        else if (total > limit) err = -EFBIG;
        else if (u::interrupted()) err = -EINTR;
        else if (got && !sink(buf.data(), got)) err = -ENOSPC;
        else if (!got && !z.avail_in && r != Z_STREAM_END) err = -EIO;  // truncated
    }
    inflateEnd(&z);
    return err;
}

const char *kBad = "arquivo corrompido ou incompleto";

const char *list_zip(const std::string &s, std::vector<Item> &v) {
    size_t e = std::string::npos, low = s.size() > 66000 ? s.size() - 66000 : 0;
    for (size_t i = s.size() >= 22 ? s.size() - 22 + 1 : 0; i-- > low;)
        if (le(s, i, 4) == 0x06054b50) { e = i; break; }
    if (e == std::string::npos) return kBad;
    size_t n = le(s, e + 10, 2), p = le(s, e + 16, 4);
    for (size_t i = 0; i < n; i++) {
        if (p + 46 > s.size() || le(s, p, 4) != 0x02014b50) return kBad;
        Item it;
        uint32_t flags = le(s, p + 8, 2), nl = le(s, p + 28, 2), loc = le(s, p + 42, 4), mode = le(s, p + 38, 4) >> 16;
        it.method = (int)le(s, p + 10, 2);
        it.crc = le(s, p + 16, 4);
        it.packed = le(s, p + 20, 4);
        it.size = le(s, p + 24, 4);
        it.check = true;
        if (p + 46 + nl > s.size()) return kBad;
        it.name = s.substr(p + 46, nl);
        p += 46 + nl + le(s, p + 30, 2) + le(s, p + 32, 2);
        if (flags & 1) return u::tr("arquivos com senha nao sao suportados");
        if (it.packed == 0xffffffffu || it.size == 0xffffffffu) return u::tr("arquivo grande demais");
        if (it.method != 0 && it.method != 8) return u::tr("metodo de compactacao nao suportado");
        if ((mode & 0170000) == 0120000) continue;  // symbolic links
        it.dir = !it.name.empty() && it.name.back() == '/';
        if ((uint64_t)loc + 30 > s.size() || le(s, loc, 4) != 0x04034b50) return kBad;
        it.off = (size_t)loc + 30 + le(s, loc + 26, 2) + le(s, loc + 28, 2);
        if (it.off > s.size() || it.packed > s.size() - it.off) return kBad;
        if (it.method == 0 && it.packed != it.size) return kBad;
        v.push_back(it);
    }
    return nullptr;
}

uint64_t octal(const std::string &s, size_t o, size_t n) {
    uint64_t v = 0;
    for (size_t i = o; i < o + n; i++) {
        if (s[i] == ' ' && !v) continue;
        if (s[i] < '0' || s[i] > '7') break;
        v = v * 8 + (uint64_t)(s[i] - '0');
    }
    return v;
}

bool is_tar(const std::string &s) {
    if (s.size() < 512) return false;
    uint64_t sum = 0;
    for (size_t i = 0; i < 512; i++) sum += (i >= 148 && i < 156) ? ' ' : (uint8_t)s[i];
    return s[0] && sum == octal(s, 148, 8);
}

const char *list_tar(const std::string &s, std::vector<Item> &v) {
    std::string longname;
    for (size_t p = 0; p + 512 <= s.size();) {
        if (!s[p]) return nullptr;  // blocks of zeros: the end
        if (!is_tar(s.substr(p, 512))) return kBad;
        uint64_t size = octal(s, p + 124, 12);
        char type = s[p + 156];
        if (size > s.size() - p - 512) return kBad;
        std::string body = (type == 'L' || type == 'x') ? s.substr(p + 512, (size_t)size) : "";
        if (type == 'L') {
            longname = body.c_str();
        } else if (type == 'x') {
            for (auto &l : u::split(body, '\n')) {
                size_t a = l.find(" path=");
                if (a != std::string::npos) longname = l.substr(a + 6);
            }
        } else {
            Item it;
            it.name = longname;
            if (it.name.empty()) {
                it.name = s.substr(p, 100).c_str();
                std::string pre = s.compare(p + 257, 5, "ustar") == 0 && s[p + 263] == '0' ? s.substr(p + 345, 155).c_str() : "";
                if (!pre.empty()) it.name = pre + "/" + it.name;
            }
            longname.clear();
            it.dir = type == '5';
            it.off = p + 512;
            it.size = it.packed = it.dir ? 0 : (size_t)size;
            if (type == '0' || type == 0 || type == '5') v.push_back(it);
        }
        p += 512 + (size_t)((size + 511) / 512 * 512);
    }
    return v.empty() ? kBad : nullptr;
}

std::string free_name(const std::string &base, const std::string &ext) {
    std::string p = base + ext;
    for (int i = 1; u::exists(p); i++) p = base + u::fmt(" (%d)", i) + ext;
    return p;
}

int write_item(const std::string &s, const Item &it, const std::string &path) {
    int fd = sys_open(path.c_str(), K_O_WRONLY | K_O_CREAT | K_O_EXCL, 0644);
    if (fd < 0) return fd;
    uLong crc = crc32(0, nullptr, 0);
    uint64_t wrote = 0;
    auto sink = [&](const char *b, size_t n) {
        crc = crc32(crc, (const Bytef *)b, (uInt)n);
        wrote += n;
        for (size_t o = 0; o < n;) {
            ssize_t k = sys_write(fd, b + o, n - o);
            if (k <= 0) return false;
            o += (size_t)k;
        }
        return true;
    };
    int r = 0;
    if (it.method == 8) r = inflate_to(s, it.off, it.packed, -MAX_WBITS, it.size, sink);
    else if (it.size && !sink(s.data() + it.off, (size_t)it.size)) r = -ENOSPC;
    sys_close(fd);
    if (r == 0 && (wrote != it.size || (it.check && (uint32_t)crc != it.crc))) r = -EIO;
    return r;
}

}  // namespace

int cmd_extract(int argc, char **argv) {
    u::Args a(argc, argv, "d");
    if (a.pos.size() != 1) {
        u::err("uso: extract arquivo.zip|.tar|.tar.gz [-d pasta]\n");
        return 2;
    }
    std::string file = a.pos[0], s, stem = u::basename(file);
    kstat_t st;
    int r = sys_stat(file.c_str(), &st);
    if (r == 0 && st.size > kMaxArchive) r = -EFBIG;
    if (r == 0) r = u::read_file(file, s);
    if (r < 0) {
        u::err("extract: %s: %s\n", file.c_str(), u::strerr(r).c_str());
        return 1;
    }
    for (auto e : {".tar.gz", ".tgz", ".tar", ".zip", ".gz"})
        if (u::ends_with(u::lower(stem), e) && stem.size() > strlen(e)) { stem.resize(stem.size() - strlen(e)); break; }

    std::vector<Item> v;
    const char *why = nullptr;
    if (s.size() > 2 && (uint8_t)s[0] == 0x1f && (uint8_t)s[1] == 0x8b) {
        std::string t;
        r = inflate_to(s, 0, s.size(), 16 + MAX_WBITS, kMaxArchive, [&](const char *b, size_t n) { t.append(b, n); return true; });
        if (r < 0) why = r == -EFBIG ? u::tr("arquivo grande demais") : kBad;
        s.swap(t);
        if (!why && !is_tar(s)) {  // .gz of a single file
            Item it;
            it.name = stem;
            it.size = it.packed = s.size();
            v.push_back(it);
        }
    }
    if (!why && v.empty()) why = s.compare(0, 2, "PK") == 0 ? list_zip(s, v) : is_tar(s) ? list_tar(s, v) : u::tr("formato nao reconhecido");
    uint64_t total = 0;
    for (auto &it : v) {
        total += it.size;
        if (!why && !clean_name(it.name)) why = "recusado: o arquivo tenta gravar fora da pasta de destino";
    }
    if (!why && (total > kMaxTotal || v.size() > kMaxEntries)) why = "arquivo grande demais";
    if (why) {
        u::err("extract: %s: %s\n", u::basename(file).c_str(), u::tr(why));
        return 1;
    }
    // always in a new folder: nothing that exists is touched, and an error undoes everything
    std::string dest = a.has('d') ? a.val('d') : free_name(u::join(u::dirname(file), stem), "");
    if (u::exists(dest)) r = -EEXIST;
    else r = u::mkdir_p(dest, 0755);
    bool made = r == 0;
    for (size_t i = 0; i < v.size() && r == 0; i++) {
        if (v[i].name.empty()) continue;
        std::string p = u::join(dest, v[i].name);
        if (v[i].dir) {
            r = u::mkdir_p(p, 0755);
        } else {
            r = u::mkdir_p(u::dirname(p), 0755);
            if (r == 0) r = write_item(s, v[i], p);
        }
    }
    if (r < 0) {
        if (made) u::remove_tree(dest);
        u::err("extract: %s: %s\n", u::basename(file).c_str(), r == -EIO ? u::tr(kBad) : u::strerr(r).c_str());
        return 1;
    }
    u::out("%s\n", dest.c_str());
    return 0;
}

static void put(std::string &s, uint64_t v, int n) {
    for (int i = 0; i < n; i++) s += (char)((v >> (8 * i)) & 0xff);
}

int cmd_zip(int argc, char **argv) {
    u::Args a(argc, argv);
    if (a.pos.size() < 2) {
        u::err("uso: zip saida.zip arquivo...\n");
        return 2;
    }
    std::string out, dir;
    size_t count = 0;
    int r = 0;
    std::function<void(const std::string &, const std::string &)> add = [&](const std::string &path, const std::string &name) {
        if (r < 0) return;
        if (u::interrupted()) { r = -EINTR; return; }
        kstat_t st;
        if ((r = sys_stat(path.c_str(), &st)) < 0) return;
        bool d = st.type == KT_DIR;
        std::string data, packed, n = d ? name + "/" : name;
        if (!d && st.type != KT_REG) return;
        if (!d && (r = st.size > kMaxArchive ? -EFBIG : u::read_file(path, data)) < 0) return;
        int method = 0;
        if (!data.empty()) {
            z_stream z;
            memset(&z, 0, sizeof z);
            deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
            packed.resize(deflateBound(&z, (uLong)data.size()));
            z.next_in = (Bytef *)&data[0];
            z.avail_in = (uInt)data.size();
            z.next_out = (Bytef *)&packed[0];
            z.avail_out = (uInt)packed.size();
            deflate(&z, Z_FINISH);
            packed.resize(z.total_out);
            deflateEnd(&z);
            if (packed.size() < data.size()) method = 8;
        }
        const std::string &body = method ? packed : data;
        time_t t = (time_t)st.mtime;
        struct tm tm;
        localtime_r(&t, &tm);
        std::string h;  // fields that are the same in the local header and in the central directory
        put(h, 20, 2);
        put(h, 0x800, 2);
        put(h, (uint64_t)method, 2);
        put(h, (uint64_t)(tm.tm_hour << 11 | tm.tm_min << 5 | tm.tm_sec / 2), 2);
        put(h, (uint64_t)(std::max(0, tm.tm_year - 80) << 9 | (tm.tm_mon + 1) << 5 | tm.tm_mday), 2);
        put(h, crc32(0, (const Bytef *)data.data(), (uInt)data.size()), 4);
        put(h, body.size(), 4);
        put(h, data.size(), 4);
        put(h, n.size(), 2);
        put(h, 0, 2);
        put(dir, 0x02014b50, 4);
        put(dir, 3 << 8 | 20, 2);
        dir += h;
        put(dir, 0, 6);
        put(dir, (uint64_t)((d ? 0040755u : 0100644u)) << 16, 4);
        put(dir, out.size(), 4);
        dir += n;
        put(out, 0x04034b50, 4);
        out += h + n + body;
        if (++count > 65000 || out.size() > kMaxArchive) { r = -EFBIG; return; }
        if (d) {
            std::vector<kdirent_t> ents;
            if ((r = u::list_dir(path, ents)) < 0) return;
            for (auto &e : ents) add(u::join(path, e.name), name + "/" + e.name);
        }
    };
    for (size_t i = 1; i < a.pos.size(); i++) add(a.pos[i], u::basename(a.pos[i]));
    if (r == 0) {
        size_t at = out.size();
        out += dir;
        put(out, 0x06054b50, 4);
        put(out, 0, 4);
        put(out, count, 2);
        put(out, count, 2);
        put(out, dir.size(), 4);
        put(out, at, 4);
        put(out, 0, 2);
        r = u::exists(a.pos[0]) ? -EEXIST : u::write_file(a.pos[0], out);
    }
    if (r < 0) {
        u::err("zip: %s\n", u::strerr(r).c_str());
        return 1;
    }
    u::out("%s\n", a.pos[0].c_str());
    return 0;
}

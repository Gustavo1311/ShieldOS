// Shield OS - virtual disks: disk, lsblk, fdisk, parted, mkfs, blkid, fsck, and mount/umount of their partitions.
//
// Android does not let an app touch real partitions, so the disks live inside the system. Each disk is a
// table in /var/lib/disks/<name>.disk (size, GPT or MBR, the partitions) and each partition keeps its files in
// /var/lib/disks/<name>/p<N>. The kernel mounts that folder with a size limit (sys_mount_part): writing past
// it fails with "no space left", like a full disk. The devices /dev/vda, /dev/vda1... are told to the kernel
// after every change (sys_blkdevs) and at boot (disk boot, in /etc/init.d).
#include "ulib.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <ctime>

namespace {

const char *DIR_ = "/var/lib/disks";
const uint64_t MiB = 1024 * 1024, SECTOR = 512;

struct Part {
    int num = 0;
    uint64_t start = 0, size = 0;  // bytes
    std::string type = "linux";    // linux, fat, swap, efi
    std::string fs;                // "", ext4, vfat
    std::string label, name, uuid;
};

struct Disk {
    std::string id, dev;  // name given by the person, vda...
    uint64_t size = 0;
    std::string table;    // "", gpt, msdos
    std::string uuid;
    std::vector<Part> parts;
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

bool load(const std::string &id, Disk &d) {
    std::string t;
    if (u::read_file(table_path(id), t) < 0) return false;
    d = Disk();
    d.id = id;
    for (auto &ln : u::split(t, '\n')) {
        size_t eq = ln.find('=');
        if (eq == std::string::npos) continue;
        std::string k = ln.substr(0, eq), v = ln.substr(eq + 1);
        if (k == "dev") d.dev = v;
        else if (k == "size") d.size = strtoull(v.c_str(), nullptr, 10);
        else if (k == "table") d.table = v;
        else if (k == "uuid") d.uuid = v;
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

int save(const Disk &d) {
    std::string t = "# Shield OS - disco virtual (gerado por disk, fdisk e parted)\n";
    t += "dev=" + d.dev + "\nsize=" + std::to_string(d.size) + "\ntable=" + d.table + "\nuuid=" + d.uuid + "\n";
    for (auto &p : d.parts)
        t += "part=" + std::to_string(p.num) + "\t" + std::to_string(p.start) + "\t" + std::to_string(p.size) + "\t" + p.type + "\t" + p.fs + "\t" +
             p.label + "\t" + p.name + "\t" + p.uuid + "\n";
    int r = u::write_file(table_path(d.id), t, false, 0644);
    if (r >= 0) sys_chmod(table_path(d.id).c_str(), 0644);  // anyone reads the tables (lsblk); only root changes them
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

// "/dev/vda1", "vda1" or "UUID=..." -> disk and partition (part 0 = the whole disk)
bool find_dev(std::string dev, Disk &d, int &part) {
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

Part *part_of(Disk &d, int n) {
    for (auto &p : d.parts)
        if (p.num == n) return &p;
    return nullptr;
}

std::string pdev(const Disk &d, int n) { return "/dev/" + d.dev + std::to_string(n); }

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
    for (auto &d : all()) {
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
uint64_t last_usable(const Disk &d) { return d.table == "gpt" ? d.size - MiB : d.size; }  // GPT keeps a copy at the end

std::string type_name(const Disk &d, const std::string &t) {
    bool gpt = d.table == "gpt";
    if (t == "fat") return gpt ? "Microsoft basic data" : "W95 FAT32 (LBA)";
    if (t == "swap") return gpt ? "Linux swap" : "Linux swap / Solaris";
    if (t == "efi") return gpt ? "EFI System" : "EFI (FAT-12/16/32)";
    return gpt ? "Linux filesystem" : "Linux";
}

std::string type_from(const std::string &s0) {
    std::string s = u::lower(s0);
    if (s == "c" || s == "b" || s == "fat" || s == "fat32" || s == "vfat" || s == "11" || s == "msdata" || s == "ntfs") return "fat";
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
    u::out(u::tr("Modelo do disco: Shield OS disco virtual (%s)\n"), d.id.c_str());
    if (d.table.empty()) {
        u::out("%s", u::tr("Sem tabela de particoes (crie com: fdisk, parted mklabel ou disk create -t gpt)\n"));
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

// mounts a partition: kernel mounts its data folder with the size of the partition
int mount_part(const char *prog, const std::string &dev, const std::string &target, bool quiet = false) {
    Disk d;
    int n;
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
        if (ds.empty()) {
            u::out("%s", u::tr("Nenhum disco virtual. Crie um com: sudo disk create nome tamanho\n"));
            return 0;
        }
        u::out("%-10s %-6s %8s %-6s %s\n", u::tr("NOME"), "DEV", u::tr("TAMANHO"), u::tr("TABELA"), u::tr("PARTICOES"));
        for (auto &d : ds) {
            std::string tbl = d.table.empty() ? "-" : d.table;
            u::out("%-10s %-6s %8s %-6s %zu\n", d.id.c_str(), d.dev.c_str(), sz(d.size).c_str(), tbl.c_str(), d.parts.size());
        }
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
        u::err("%s", u::tr("uso: disk [list] | create nome tamanho [-t gpt|msdos] | resize nome tamanho | remove nome [-y]\n"));
        return 2;
    }
    if (!u::is_root()) return fail("disk", u::tr("precisa ser root (tente: sudo disk)"));
    if (a.pos.size() < 2) return fail("disk", u::tr("falta o nome do disco"));
    std::string id = a.pos[1];
    if (sub == "create") {
        if (!valid_id(id)) return fail("disk", u::tr("nome invalido: use letras, numeros, - e _"));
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
    if (pairs) {  // machine-readable, for the Disks app
        for (auto &d : ds) {
            u::write_str(1, "NAME=\"" + d.dev + "\" DISK=\"" + d.id + "\" TYPE=\"disk\" SIZE=\"" + std::to_string(d.size) + "\" TABLE=\"" + d.table +
                                "\" UUID=\"" + d.uuid + "\"\n");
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
        if (full) u::out("%-10s %-7s %-12s %-36s\n", d.dev.c_str(), "", "", "");
        else u::out("%-10s %9s %-5s\n", d.dev.c_str(), size.c_str(), u::tr("disco"));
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
    if (ds.empty() && !pairs) u::out("%s", u::tr("Nenhum disco virtual. Crie um com: sudo disk create nome tamanho\n"));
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
        if (!a.pos.empty()) {
            Disk d;
            int n;
            if (!find_dev(a.pos[0], d, n) || n != 0) return fail("fdisk", u::fmt(u::tr("%s: disco nao encontrado"), a.pos[0].c_str()));
            ds = {d};
        }
        if (ds.empty()) u::out("%s", u::tr("Nenhum disco virtual. Crie um com: sudo disk create nome tamanho\n"));
        for (size_t i = 0; i < ds.size(); i++) {
            if (i) u::out("\n");
            print_table(ds[i]);
        }
        return 0;
    }
    if (!u::is_root()) return fail("fdisk", u::tr("precisa ser root (tente: sudo fdisk)"));
    Disk before;
    int pn;
    if (!find_dev(a.pos[0], before, pn) || pn != 0) return fail("fdisk", u::fmt(u::tr("%s: disco nao encontrado"), a.pos[0].c_str()));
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
            u::out("%s", d.table == "msdos" ? " 83 Linux\n  c W95 FAT32 (LBA)\n 82 Linux swap / Solaris\n ef EFI (FAT-12/16/32)\n"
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
    if (!find_dev(a.pos[0], before, pn) || pn != 0) return fail("parted", u::fmt(u::tr("%s: disco nao encontrado"), a.pos[0].c_str()));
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
    if (!find_dev(a.pos[0], d, n)) return fail(prog, u::fmt(u::tr("%s: dispositivo nao encontrado"), a.pos[0].c_str()));
    if (n == 0) return fail(prog, u::tr("formate uma particao (por exemplo /dev/vda1), nao o disco inteiro"));
    Part *p = part_of(d, n);
    std::string dev = pdev(d, n);
    if (!mounted_at(dev).empty()) return fail(prog, u::fmt(u::tr("%s esta montado: desmonte antes (umount)"), dev.c_str()));
    std::string label = a.has('L') ? a.val('L') : a.val('n');
    if (type == "vfat") {
        if (label.size() > 11) return fail(prog, u::tr("rotulo FAT tem no maximo 11 letras"));
        for (auto &ch : label) ch = (char)toupper((unsigned char)ch);
    } else if (label.size() > 16) return fail(prog, u::tr("rotulo ext4 tem no maximo 16 letras"));
    if (!p->fs.empty() && !a.has('F') && !a.has('y') &&
        !u::confirm(u::fmt(u::tr("%s ja tem um sistema de arquivos %s. Apagar tudo e formatar?"), dev.c_str(), p->fs.c_str())))
        return 1;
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
    for (auto &d : all())
        for (auto &p : d.parts) {
            std::string dev = pdev(d, p.num);
            if (!a.pos.empty() && std::find(a.pos.begin(), a.pos.end(), dev) == a.pos.end()) continue;
            if (p.fs.empty() && a.pos.empty()) continue;
            std::string l = dev + ":";
            if (!p.label.empty()) l += " LABEL=\"" + p.label + "\"";
            if (!p.fs.empty()) l += " UUID=\"" + p.uuid + "\" TYPE=\"" + p.fs + "\"";
            if (!p.name.empty()) l += " PARTLABEL=\"" + p.name + "\"";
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
    if (!find_dev(a.pos[0], d, n) || n == 0) return fail("fsck", u::fmt(u::tr("%s: dispositivo nao encontrado"), a.pos[0].c_str()));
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

int disk_mount(const std::string &dev, const std::string &target) { return mount_part("mount", dev, target); }
int disk_mount_all() { return mount_all(false); }

// the mount point of a device, so that "umount /dev/vda1" works
std::string disk_mountpoint(const std::string &dev) {
    Disk d;
    int n;
    if (!find_dev(dev, d, n) || n == 0) return "";
    return mounted_at(pdev(d, n));
}

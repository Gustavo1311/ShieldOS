// Shield OS - mkrootfs: builds the system image (shieldos.zip) the app installs.
//
//  mkrootfs <rootfs_src> <packages_src> <output.zip> <key_dir> [dex_dir] [build_number] [previous packages.idx]
//
// A package whose version has @BUILD@ gets the number of this build only when its content changed: with the
// list published last (packages.idx), one with the same content keeps its version, so only what changed updates.
//
// Steps: copies the base tree, creates the native executables in /bin and /sbin,
// creates/uses the official Ed25519 key, packs and signs the base .spi packages,
// creates the permission database (/var/lib/meta.db) and /boot/SHA256SUMS, and writes the zip.
#include "shield/abi.h"
#include "hostfs.h"
#include "zipfile.h"
#include "../userland/spi_format.h"
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>

extern "C" {
#include "shield/crypto.h"
}

struct Node {
    bool dir = false;
    std::string data;
    uint32_t mode = 0644;
};

static std::map<std::string, Node> fs;  // key: absolute path

static void add_dir(const std::string &p, uint32_t mode = 0755) {
    std::string cur;
    size_t i = 1;
    while (i <= p.size()) {
        size_t sl = p.find('/', i);
        cur = p.substr(0, sl == std::string::npos ? p.size() : sl);
        if (!cur.empty() && !fs.count(cur)) {
            Node n;
            n.dir = true;
            n.mode = 0755;
            fs[cur] = n;
        }
        if (sl == std::string::npos) break;
        i = sl + 1;
    }
    fs[p].dir = true;
    fs[p].mode = mode;
}

static void add_file(const std::string &p, const std::string &data, uint32_t mode) {
    std::string parent = p.substr(0, p.rfind('/'));
    if (!parent.empty()) add_dir(parent, fs.count(parent) ? fs[parent].mode : 0755);
    Node n;
    n.data = data;
    n.mode = mode;
    fs[p] = n;
}

static bool load_or_create_key(const std::string &dir, uint8_t sk[64], uint8_t pk[32]) {
    hostfs::mkdirs(dir);
    std::string keyfile = dir + "/shield-official.key", text;
    if (hostfs::read_file(keyfile, text) && spi::decode_secret_key(text, sk)) {
        memcpy(pk, sk + 32, 32);
        hostfs::write_file(dir + "/shield-official.pub", spi::encode_public_key(pk, "Shield OS oficial"));
        return true;
    }
    uint8_t seed[32];
    if (!hostfs::random_bytes(seed, 32)) return false;
    ed25519_keypair(pk, sk, seed);
    secure_zero(seed, 32);
    if (!hostfs::write_file(keyfile, spi::encode_secret_key(sk), 0600)) return false;
    hostfs::write_file(dir + "/shield-official.pub", spi::encode_public_key(pk, "Shield OS oficial"));
    fprintf(stderr, "mkrootfs: new official key created in %s\n", keyfile.c_str());
    return true;
}

int main(int argc, char **argv) {
    if (argc < 5 || argc > 8) {
        fprintf(stderr, "usage: mkrootfs <rootfs_src> <packages_src> <output.zip> <key_dir> [dex_dir] [build] [previous packages.idx]\n");
        return 2;
    }
    std::string src = argv[1], pkgs = argv[2], out = argv[3], keydir = argv[4];
    std::string dexdir = argc > 5 ? argv[5] : "", build = argc > 6 ? argv[6] : "0", previous = argc > 7 ? argv[7] : "";

    // 1. base tree
    std::vector<hostfs::Item> items;
    hostfs::walk(src, "", items);
    if (items.empty()) {
        fprintf(stderr, "mkrootfs: %s is empty or missing\n", src.c_str());
        return 1;
    }
    add_dir("", 0755);
    fs.erase("");
    for (auto &it : items) {
        std::string p = "/" + it.rel;
        if (it.dir) add_dir(p);
        else add_file(p, it.data, it.exec ? 0755 : 0644);
    }

    // 2. required directories (git does not keep empty folders)
    const char *dirs[] = {"/bin", "/sbin", "/boot", "/dev", "/etc", "/etc/init.d", "/etc/skel", "/etc/spi",
                          "/etc/spi/trusted.d", "/etc/spi/perms", "/etc/shield", "/home", "/lib", "/mnt", "/opt",
                          "/proc", "/root", "/run", "/sys", "/tmp", "/usr", "/usr/bin", "/usr/lib", "/usr/share", "/usr/lib/apps", "/usr/share/applications",
                          "/var", "/var/cache", "/var/cache/spi", "/var/lib", "/var/lib/spi", "/var/lib/spi/installed",
                          "/var/lib/lastlog", "/var/lib/disks", "/var/mail", "/var/log", "/var/tmp", "/data", "/data/System", "/data/user", nullptr};
    for (int i = 0; dirs[i]; i++)
        if (!fs.count(dirs[i])) add_dir(dirs[i]);

    // 3. native programs
    int ncmd = 0;
#define CMD(n, f, d, h)                                                                          \
    add_file(std::string(d) + "/" + n, std::string("#!native ") + n + "\n# Shield OS: programa nativo embutido no nucleo\n", 0755); \
    ncmd++;
#include "../userland/commands.def"
#undef CMD

    // 4. official key
    uint8_t sk[64], pk[32];
    if (!load_or_create_key(keydir, sk, pk)) {
        fprintf(stderr, "mkrootfs: could not create/load the key\n");
        return 1;
    }
    add_file("/etc/spi/trusted.d/shield-official.pub", spi::encode_public_key(pk, "Shield OS oficial"), 0644);

    // what the packages need from the system they were built with (see spi.cpp)
    std::string api = "0";
    if (!dexdir.empty()) hostfs::read_file(dexdir + "/api", api);
    while (!api.empty() && api.back() == '\n') api.pop_back();
    add_file("/boot/api", api + " " + build + "\n", 0644);

    // the list published last, signed with the same key: the content and the version of each package
    std::map<std::string, std::pair<std::string, std::string>> before;  // name: content, version
    if (!previous.empty()) {
        std::string blob, err;
        spi::Package last;
        std::vector<spi::Entry> listed;
        if (!hostfs::read_file(previous, blob) || !spi::parse(blob, last, err) || !last.is_signed || memcmp(last.pubkey, pk, 32) != 0 ||
            !spi::archive_unpack(last.payload, listed, err))
            fprintf(stderr, "mkrootfs: %s: the previous list was not read; every package gets this build\n", previous.c_str());
        else
            for (auto &e : listed) {
                spi::Manifest lm;
                std::string lerr;
                if (spi::Manifest::parse(e.data, lm, lerr) && !lm.get("content").empty()) before[lm.get("name")] = {lm.get("content"), lm.get("version")};
            }
    }

    // 5. .spi packages: all of them are published next to the zip, with a signed list
    std::vector<spi::Entry> index;
    int kept = 0, changed = 0;
    std::string pub = (out.rfind('/') == std::string::npos ? "." : out.substr(0, out.rfind('/'))) + "/packages";
    hostfs::mkdirs(pub);
    {
        DIR *d = opendir(pkgs.c_str());
        std::vector<std::string> names;
        if (d) {
            while (struct dirent *e = readdir(d))
                if (e->d_name[0] != '.') names.push_back(e->d_name);
            closedir(d);
        }
        std::sort(names.begin(), names.end());
        // native programs: one package for each processor, from the same folder
        auto native = std::find(names.begin(), names.end(), "tor");
        if (native != names.end()) {
            names.erase(native);
            for (const char *a : {"arm", "arm64", "x64"}) names.push_back(std::string("tor@") + a);
        }
        for (auto &n : names) {
            size_t at = n.find('@');
            std::string arch = at == std::string::npos ? "" : n.substr(at + 1), lib;
            std::string dir = pkgs + "/" + n.substr(0, at), raw, err;
            if (!hostfs::read_file(dir + "/manifest", raw)) continue;
            for (size_t p; (p = raw.find("@ARCH@")) != std::string::npos;) raw.replace(p, 6, arch);
            if (!arch.empty() && (dexdir.empty() || !hostfs::read_file(dexdir + "/tor-" + arch + ".gz", lib))) {
                fprintf(stderr, "mkrootfs: tor-%s skipped (no program)\n", arch.c_str());
                continue;
            }
            size_t b = raw.find("@BUILD@");
            if (b != std::string::npos) raw.replace(b, 7, build);
            spi::Manifest m;
            if (!spi::Manifest::parse(raw, m, err)) {
                fprintf(stderr, "mkrootfs: %s: %s\n", n.c_str(), err.c_str());
                return 1;
            }
            std::vector<hostfs::Item> files;
            hostfs::walk(dir + "/root", "", files);
            std::vector<spi::Entry> entries;
            // values kept out of the code (Secrets of the build): @GOOGLE_OAUTH_SECRET@ in the files of the package
            // becomes "hex:" and the value in hexadecimal, so the published packages do not carry it as text
            const char *google = getenv("SHIELD_GOOGLE_OAUTH_SECRET");
            std::string google_hex = google && *google ? "hex:" + spi::to_hex((const uint8_t *)google, strlen(google)) : "";
            for (auto &f : files) {
                std::string data = f.data;
                if (!google_hex.empty())
                    for (size_t p; (p = data.find("@GOOGLE_OAUTH_SECRET@")) != std::string::npos;) data.replace(p, 21, google_hex);
                entries.push_back({f.dir ? 'd' : 'f', f.dir ? 0755u : (f.exec ? 0755u : 0644u), f.rel, data});
            }
            if (!arch.empty()) {
                std::string tag = "tor:" + arch;
                uint8_t msg[64], sig[64];
                sha256(tag.data(), tag.size(), msg);
                sha256(lib.data(), lib.size(), msg + 32);
                ed25519_sign(sig, msg, 64, sk);
                entries.push_back({'f', 0644u, "usr/lib/tor/libtor.so.gz", lib});
                entries.push_back({'f', 0644u, "usr/lib/tor/libtor.sig", spi::to_hex(sig, 64) + "\n"});
            }
            // programs delivered as libraries (shield/abi.h): one for each processor, signed with the key of the APK
            if (!m.get("native").empty()) {
                int found = 0;
                for (auto &libname : m.list("native")) {
                    for (const char *a : {"arm", "arm64", "x64"}) {
                        std::string so;
                        if (dexdir.empty() || !hostfs::read_file(dexdir + "/native/" + a + "/" + libname + ".so.gz", so)) continue;
                        std::string tag = "native:" + libname + ":" + a;
                        uint8_t msg[64], sig[64];
                        sha256(tag.data(), tag.size(), msg);
                        sha256(so.data(), so.size(), msg + 32);
                        ed25519_sign(sig, msg, 64, sk);
                        entries.push_back({'f', 0644u, "usr/lib/native/" + libname + "-" + a + ".so.gz", so});
                        entries.push_back({'f', 0644u, "usr/lib/native/" + libname + "-" + a + ".sig", spi::to_hex(sig, 64) + "\n"});
                        found++;
                    }
                }
                if (!found) {
                    fprintf(stderr, "mkrootfs: %s skipped (no compiled library)\n", n.c_str());
                    continue;
                }
                // spi only installs it on a system that has what it calls
                raw += (raw.empty() || raw.back() == '\n' ? "" : "\n") + std::string("abi=") + std::to_string(SHIELD_ABI) + "." + std::to_string(SHIELD_ABI_FUNCTIONS) + "\n";
            }
            struct stat src_st;
            if (stat((dir + "/src").c_str(), &src_st) == 0) {
                // package with code: includes the compiled code and signs it together with the shortcut
                // "app-x" has a window and a shortcut; any other name is a tool for the Terminal
                // a part of the system (shield-ui...) has a window too: its shortcut has the name of the package
                bool part = false;
                for (auto &e : entries) part |= e.path == "usr/share/applications/" + n + ".app";
                bool app = n.compare(0, 4, "app-") == 0 || part;
                std::string dex, id = app && !part ? n.substr(4) : n, desk = app ? "" : "tool:" + n;
                if (dexdir.empty() || !hostfs::read_file(dexdir + "/" + n + ".dex", dex)) {
                    fprintf(stderr, "mkrootfs: %s skipped (no compiled code)\n", n.c_str());
                    continue;
                }
                for (auto &e : entries)
                    if (e.path == "usr/share/applications/" + id + ".app") desk = e.data;
                if (desk.empty()) {
                    fprintf(stderr, "mkrootfs: %s has no shortcut\n", n.c_str());
                    return 1;
                }
                std::string lib, all = dex;  // a tool may need a library, signed together
                if (!app && hostfs::read_file(dexdir + "/" + n + ".lib", lib)) {
                    entries.push_back({'f', 0644u, "usr/lib/apps/" + id + ".lib", lib});
                    all += lib;
                }
                uint8_t msg[64], sig[64];
                sha256(desk.data(), desk.size(), msg);
                sha256(all.data(), all.size(), msg + 32);
                ed25519_sign(sig, msg, 64, sk);
                entries.push_back({'f', 0644u, "usr/lib/apps/" + id + ".dex", dex});
                entries.push_back({'f', 0644u, "usr/lib/apps/" + id + ".sig", spi::to_hex(sig, 64) + "\n"});
                if (!app) entries.push_back({'f', 0755u, "usr/lib/apps/" + id, "#!native devtool\n"});
            }
            // the content of the package (the manifest with @BUILD@ as it is, and its files; signatures follow them)
            std::string content;
            {
                std::string all = raw;
                if (b != std::string::npos) all.replace(b, build.size(), "@BUILD@");
                for (auto &e : entries) {
                    if (e.path.size() > 4 && e.path.compare(e.path.size() - 4, 4, ".sig") == 0) continue;
                    all += std::string(1, '\0') + e.type + e.path + '\0' + std::to_string(e.mode) + '\0' + std::to_string(e.data.size()) + '\0' + e.data;
                }
                uint8_t h[32];
                sha256(all.data(), all.size(), h);
                content = spi::to_hex(h, 32);
            }
            if (b != std::string::npos) {
                // the same content as in the list published last: the same version, so nobody gets it again.
                // The version is prefix @BUILD@ suffix: the number of the last one is between them
                size_t sol = raw.rfind('\n', b), eol = raw.find('\n', b);
                sol = sol == std::string::npos ? 0 : sol + 1;
                eol = eol == std::string::npos ? raw.size() : eol;
                size_t eq = raw.find('=', sol);
                std::string prefix = raw.substr(eq + 1, b - eq - 1), suffix = raw.substr(b + build.size(), eol - b - build.size()), num;
                auto last = before.find(m.get("name"));
                if (last != before.end() && last->second.first == content && raw.compare(sol, eq - sol, "version") == 0) {
                    const std::string &old = last->second.second;
                    if (old.size() > prefix.size() + suffix.size() && old.compare(0, prefix.size(), prefix) == 0 &&
                        old.compare(old.size() - suffix.size(), suffix.size(), suffix) == 0)
                        num = old.substr(prefix.size(), old.size() - prefix.size() - suffix.size());
                }
                if (!num.empty() && num.find_first_not_of("0123456789") == std::string::npos) {
                    raw.replace(b, build.size(), num);
                    if (!spi::Manifest::parse(raw, m, err)) return 1;
                    kept++;
                } else changed++;
            }
            std::string blob = spi::build(raw, spi::archive_pack(entries), sk);
            if (!hostfs::write_file(pub + "/" + m.get("name") + ".spi", blob)) return 1;
            uint8_t h[32];
            sha256(blob.data(), blob.size(), h);
            bool code = stat((dir + "/src").c_str(), &src_st) == 0;
            index.push_back({'f', 0644u, m.get("name"), raw + "\nsha256=" + spi::to_hex(h, 32) + (code ? "\napi=" + api : "") + "\ncontent=" + content + "\n"});
            if (m.get("download") == "yes") continue;  // not preinstalled
            std::string name = m.get("name") + "-" + m.get("version") + ".spi";
            add_file("/var/cache/spi/" + name, blob, 0644);
            fprintf(stderr, "mkrootfs: package %s (%zu entries, signed)\n", name.c_str(), entries.size());
        }
    }
    if (!hostfs::write_file(pub + "/packages.idx", spi::build("name=packages\nversion=" + build + "\n", spi::archive_pack(index), sk))) return 1;
    if (!previous.empty()) fprintf(stderr, "mkrootfs: %d packages changed (build %s), %d kept their version\n", changed, build.c_str(), kept);
    secure_zero(sk, sizeof sk);

    // 6. empty state files
    if (!fs.count("/var/log/audit.log")) add_file("/var/log/audit.log", "", 0600);
    if (!fs.count("/var/log/boot.log")) add_file("/var/log/boot.log", "", 0600);
    if (!fs.count("/var/lib/spi/owners.db")) add_file("/var/lib/spi/owners.db", "", 0644);

    // 7. special permissions
    std::map<std::string, uint32_t> special = {
        {"/tmp", 01777},       {"/var/tmp", 01777},        {"/root", 0700},         {"/etc/shadow", 0600},
        {"/var/lib/lastlog", 0700}, {"/sbin/init", 0700}, {"/sbin/login", 0700},   {"/boot/kernel.cfg", 0644},
        {"/var/log/audit.log", 0600}, {"/var/log/boot.log", 0600}, {"/etc/spi/spi.conf", 0644},
        {"/data", 0711},       {"/data/System", 0711},     {"/data/user", 0711},
        {"/var/mail", 0755},   {"/var/lib/disks", 0755},
    };
    for (auto &kv : special)
        if (fs.count(kv.first)) fs[kv.first].mode = kv.second;
    for (auto &kv : fs) {
        const std::string &p = kv.first;
        if (!kv.second.dir && (p.rfind("/etc/init.d/", 0) == 0 || p.rfind("/usr/bin/", 0) == 0)) kv.second.mode = 0755;
    }

    // 8. SHA256SUMS
    std::string sums;
    for (auto &kv : fs) {
        if (kv.second.dir) continue;
        uint8_t h[32];
        sha256(kv.second.data.data(), kv.second.data.size(), h);
        sums += spi::to_hex(h, 32) + "  " + kv.first + "\n";
    }
    add_file("/boot/SHA256SUMS", sums, 0644);

    // 9. permission database
    std::string meta = "# Shield OS - metadados de permissao (gerado pelo nucleo, nao editar)\n";
    add_file("/var/lib/meta.db", "", 0600);
    for (auto &kv : fs) {
        char line[1200];
        snprintf(line, sizeof line, "%04o 0 0 %s\n", kv.second.mode, kv.first.c_str());
        meta += line;
    }
    fs["/var/lib/meta.db"].data = meta;

    // 10. zip
    std::vector<ZipEntry> zents;
    for (auto &kv : fs) {
        ZipEntry z;
        z.name = kv.first.substr(1);
        z.dir = kv.second.dir;
        if (z.dir) z.name += "/";
        z.data = kv.second.data;
        z.mode = kv.second.mode;
        zents.push_back(z);
    }
    std::string err;
    std::string outdir = out.substr(0, out.rfind('/'));
    if (!outdir.empty() && outdir != out) hostfs::mkdirs(outdir);
    if (!zip_write(out, zents, err)) {
        fprintf(stderr, "mkrootfs: %s\n", err.c_str());
        return 1;
    }
    size_t total = 0;
    for (auto &z : zents) total += z.data.size();
    fprintf(stderr, "mkrootfs: %s created (%zu entries, %d native commands, %zu KB)\n", out.c_str(), zents.size(), ncmd,
            total / 1024);
    return 0;
}

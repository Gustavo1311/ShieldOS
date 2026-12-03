// Shield OS - spi-build: creates and inspects .spi packages on the development computer.
//
//  spi-build keygen <prefix>                       creates <prefix>.key and <prefix>.pub
//  spi-build pack <dir> <output.spi> [--key file] [--unsigned]
//  spi-build info <file.spi>
//
// <dir> contains "manifest" (key=value) and "root/" (tree installed from /).
#include "hostfs.h"
#include "../app/src/main/cpp/userland/spi_format.h"

extern "C" {
#include "shield/crypto.h"
}

static int usage() {
    fprintf(stderr,
            "usage:\n  spi-build keygen <prefix>\n  spi-build pack <dir> <output.spi> [--key file.key] [--unsigned]\n"
            "  spi-build info <file.spi>\n");
    return 2;
}

int main(int argc, char **argv) {
    if (argc < 3) return usage();
    std::string cmd = argv[1];
    if (cmd == "keygen") {
        uint8_t seed[32], pk[32], sk[64];
        if (!hostfs::random_bytes(seed, 32)) return 1;
        ed25519_keypair(pk, sk, seed);
        std::string p = argv[2];
        if (!hostfs::write_file(p + ".key", spi::encode_secret_key(sk), 0600) ||
            !hostfs::write_file(p + ".pub", spi::encode_public_key(pk, p))) {
            fprintf(stderr, "spi-build: could not write the keys\n");
            return 1;
        }
        printf("chave privada: %s.key\nchave publica: %s.pub\nfingerprint: %s\n", p.c_str(), p.c_str(), spi::to_hex(pk, 8).c_str());
        return 0;
    }
    if (cmd == "pack") {
        if (argc < 4) return usage();
        std::string dir = argv[2], out = argv[3], key;
        bool unsigned_pkg = false;
        for (int i = 4; i < argc; i++) {
            if (!strcmp(argv[i], "--key") && i + 1 < argc) key = argv[++i];
            else if (!strcmp(argv[i], "--unsigned")) unsigned_pkg = true;
        }
        std::string raw, err;
        if (!hostfs::read_file(dir + "/manifest", raw)) {
            fprintf(stderr, "spi-build: %s/manifest not found\n", dir.c_str());
            return 1;
        }
        spi::Manifest m;
        if (!spi::Manifest::parse(raw, m, err)) {
            fprintf(stderr, "spi-build: manifest: %s\n", err.c_str());
            return 1;
        }
        uint8_t sk[64];
        const uint8_t *skp = nullptr;
        if (!unsigned_pkg) {
            std::string kt;
            if (key.empty() || !hostfs::read_file(key, kt) || !spi::decode_secret_key(kt, sk)) {
                fprintf(stderr, "spi-build: give a valid key with --key (or use --unsigned)\n");
                return 1;
            }
            skp = sk;
        }
        std::vector<hostfs::Item> files;
        hostfs::walk(dir + "/root", "", files);
        std::vector<spi::Entry> entries;
        for (auto &f : files) entries.push_back({f.dir ? 'd' : 'f', f.dir ? 0755u : (f.exec ? 0755u : 0644u), f.rel, f.data});
        std::string blob = spi::build(raw, spi::archive_pack(entries), skp);
        secure_zero(sk, sizeof sk);
        if (!hostfs::write_file(out, blob)) {
            fprintf(stderr, "spi-build: could not write %s\n", out.c_str());
            return 1;
        }
        printf("%s: %s %s, %zu entradas, %zu bytes, %s\n", out.c_str(), m.get("name").c_str(), m.get("version").c_str(),
               entries.size(), blob.size(), skp ? "assinado" : "NAO assinado");
        return 0;
    }
    if (cmd == "info") {
        std::string blob, err;
        if (!hostfs::read_file(argv[2], blob)) {
            fprintf(stderr, "spi-build: could not read %s\n", argv[2]);
            return 1;
        }
        spi::Package pkg;
        if (!spi::parse(blob, pkg, err)) {
            fprintf(stderr, "spi-build: %s\n", err.c_str());
            return 1;
        }
        std::vector<spi::Entry> ents;
        spi::archive_unpack(pkg.payload, ents, err);
        printf("%s", pkg.manifest_raw.c_str());
        printf("---\nassinatura: %s\nchave: %s\nsha256: %s\narquivos:\n", pkg.is_signed ? "Ed25519 valida" : "nenhuma",
               pkg.is_signed ? spi::to_hex(pkg.pubkey, 32).c_str() : "-", spi::to_hex(pkg.digest, 32).c_str());
        for (auto &e : ents) printf("  %c %04o /%s\n", e.type, e.mode, e.path.c_str());
        return 0;
    }
    return usage();
}

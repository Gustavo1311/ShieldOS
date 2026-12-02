// Testes do formato .spi: criacao, verificacao, adulteracao e caminhos perigosos.
#include "spi_format.h"
#include <cstdio>
#include <cstring>

extern "C" {
#include "shield/crypto.h"
}

static int failures = 0;
#define CHECK(cond, name)                                     \
    do {                                                      \
        if (cond) printf("ok     %s\n", name);                \
        else {                                                \
            printf("FALHOU %s\n", name);                      \
            failures++;                                       \
        }                                                     \
    } while (0)

int main() {
    uint8_t seed[32], pk[32], sk[64];
    for (int i = 0; i < 32; i++) seed[i] = (uint8_t)(i * 7 + 1);
    ed25519_keypair(pk, sk, seed);

    std::vector<spi::Entry> ents = {{'d', 0755, "usr/bin", ""}, {'f', 0755, "usr/bin/oi", "echo oi\n"}};
    std::string payload = spi::archive_pack(ents);
    std::vector<spi::Entry> back;
    std::string err;
    CHECK(spi::archive_unpack(payload, back, err) && back.size() == 2 && back[1].data == "echo oi\n", "arquivo SAR ida e volta");

    std::string manifest = "name=teste\nversion=1.2.3\npermissions=net,sensors\n";
    std::string blob = spi::build(manifest, payload, sk);
    spi::Package pkg;
    CHECK(spi::parse(blob, pkg, err), "pacote assinado e valido");
    CHECK(pkg.is_signed && memcmp(pkg.pubkey, pk, 32) == 0, "chave publica embutida");
    CHECK(pkg.manifest.get("version") == "1.2.3" && pkg.manifest.list("permissions").size() == 2, "manifesto lido");

    std::string bad = blob;
    bad[40] ^= 1;
    CHECK(!spi::parse(bad, pkg, err), "rejeita conteudo adulterado");

    // adultera o conteudo e recalcula o hash: a assinatura deve falhar
    {
        std::string forged = blob.substr(0, blob.size() - 128);
        forged[forged.size() - 3] ^= 1;
        uint8_t d[32];
        sha256(forged.data(), forged.size(), d);
        forged.append((const char *)d, 32);
        forged += blob.substr(blob.size() - 96);
        CHECK(!spi::parse(forged, pkg, err) && err.find("assinatura") != std::string::npos, "rejeita assinatura invalida");
    }

    std::string uns = spi::build(manifest, payload, nullptr);
    CHECK(spi::parse(uns, pkg, err) && !pkg.is_signed, "pacote nao assinado identificado");

    CHECK(!spi::safe_rel_path("../etc/passwd"), "bloqueia ..");
    CHECK(!spi::safe_rel_path("/etc/passwd"), "bloqueia caminho absoluto");
    CHECK(!spi::safe_rel_path("usr/./bin"), "bloqueia .");
    CHECK(spi::safe_rel_path("usr/bin/x"), "aceita caminho normal");
    {
        std::vector<spi::Entry> evil = {{'f', 0644, "../../etc/shadow", "x"}};
        std::string p = spi::archive_pack(evil);
        CHECK(!spi::archive_unpack(p, back, err), "rejeita arquivo com caminho malicioso");
    }
    CHECK(!spi::Manifest::parse("name=x\nversion=1\npermissions=root\n", pkg.manifest, err), "rejeita permissao desconhecida");
    CHECK(spi::version_compare("1.10.0", "1.9.9") > 0 && spi::version_compare("1.0", "1.0.0") == 0, "comparacao de versoes");

    uint8_t sk2[64];
    CHECK(spi::decode_secret_key(spi::encode_secret_key(sk), sk2) && memcmp(sk, sk2, 64) == 0, "chave secreta ida e volta");

    printf("\n%s (%d falha(s))\n", failures ? "FALHA" : "TODOS OS TESTES PASSARAM", failures);
    return failures ? 1 : 0;
}

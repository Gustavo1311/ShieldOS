/* Shield OS cryptography tests with official vectors (FIPS 180, RFC 4231, RFC 7914, RFC 8439, RFC 8032). */
#include "shield/crypto.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int failures = 0;

static void unhex(const char *h, uint8_t *out) {
    size_t i, n = strlen(h) / 2;
    for (i = 0; i < n; i++) {
        unsigned v;
        sscanf(h + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
}

static void check(const char *name, const uint8_t *got, const char *hex) {
    uint8_t want[256];
    size_t n = strlen(hex) / 2;
    unhex(hex, want);
    if (memcmp(got, want, n) != 0) {
        size_t i;
        printf("FAILED %s\n  got: ", name);
        for (i = 0; i < n; i++) printf("%02x", got[i]);
        printf("\n  espera: %s\n", hex);
        failures++;
    } else {
        printf("ok     %s\n", name);
    }
}

int main(void) {
    uint8_t out[128];

    sha256("abc", 3, out);
    check("sha256(abc)", out, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    sha256("", 0, out);
    check("sha256(\"\")", out, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    {
        const char *m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        sha256(m, strlen(m), out);
        check("sha256(448 bits)", out, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    }
    /* SHA-1 (only for BitTorrent): FIPS 180 examples */
    sha1("abc", 3, out);
    check("sha1(abc)", out, "a9993e364706816aba3e25717850c26c9cd0d89d");
    sha1("", 0, out);
    check("sha1(\"\")", out, "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    {
        const char *m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        sha1(m, strlen(m), out);
        check("sha1(448 bits)", out, "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    }
    sha512("abc", 3, out);
    check("sha512(abc)", out,
          "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
          "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
    {
        uint8_t key[20];
        memset(key, 0x0b, 20);
        hmac_sha256(key, 20, "Hi There", 8, out);
        check("hmac-sha256 rfc4231 #1", out, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    }
    pbkdf2_sha256((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 1, out, 32);
    check("pbkdf2 c=1", out, "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b");
    pbkdf2_sha256((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 2, out, 32);
    check("pbkdf2 c=2", out, "ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43");
    pbkdf2_sha256((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 4096, out, 32);
    check("pbkdf2 c=4096", out, "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a");

    {
        uint8_t key[32], nonce[12];
        const char *pt = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip "
                         "for the future, sunscreen would be it.";
        size_t i;
        for (i = 0; i < 32; i++) key[i] = (uint8_t)i;
        unhex("000000000000004a00000000", nonce);
        chacha20_xor(key, nonce, 1, (const uint8_t *)pt, out, strlen(pt));
        check("chacha20 rfc8439 2.4.2", out, "6e2e359a2568f98041ba0728dd0d6981e97e7aec1d4360c20a27afccfd9fae0b");
    }
    {
        uint8_t key[32];
        const char *msg = "Cryptographic Forum Research Group";
        unhex("85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b", key);
        poly1305(key, (const uint8_t *)msg, strlen(msg), out);
        check("poly1305 rfc8439 2.5.2", out, "a8061dc1305136c6c22b8baf0c0127a9");
    }
    {
        /* RFC 8439 2.8.2 */
        uint8_t key[32], nonce[12], aad[12], tag[16], ct[128], back[128];
        const char *pt = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip "
                         "for the future, sunscreen would be it.";
        size_t n = strlen(pt);
        unhex("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f", key);
        unhex("070000004041424344454647", nonce);
        unhex("50515253c0c1c2c3c4c5c6c7", aad);
        aead_encrypt(key, nonce, aad, 12, (const uint8_t *)pt, n, ct, tag);
        check("aead ct rfc8439 2.8.2", ct, "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d6");
        check("aead tag rfc8439 2.8.2", tag, "1ae10b594f09e26a7e902ecbd0600691");
        if (aead_decrypt(key, nonce, aad, 12, ct, n, tag, back) != 0 || memcmp(back, pt, n) != 0) {
            printf("FAILED aead decrypt\n");
            failures++;
        } else printf("ok     aead decrypt\n");
        ct[5] ^= 1;
        if (aead_decrypt(key, nonce, aad, 12, ct, n, tag, back) == 0) {
            printf("FAILED aead should reject tampered data\n");
            failures++;
        } else printf("ok     aead rejects tampering\n");
    }
    {
        /* RFC 8032 tests 1 and 2 */
        uint8_t seed[32], pk[32], sk[64], sig[64], msg[1];
        unhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", seed);
        ed25519_keypair(pk, sk, seed);
        check("ed25519 pk #1", pk, "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
        ed25519_sign(sig, NULL, 0, sk);
        check("ed25519 sig #1", sig,
              "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
        if (ed25519_verify(sig, NULL, 0, pk) != 0) { printf("FAILED ed25519 verify #1\n"); failures++; }
        else printf("ok     ed25519 verify #1\n");

        unhex("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb", seed);
        ed25519_keypair(pk, sk, seed);
        check("ed25519 pk #2", pk, "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c");
        msg[0] = 0x72;
        ed25519_sign(sig, msg, 1, sk);
        check("ed25519 sig #2", sig,
              "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00");
        msg[0] = 0x73;
        if (ed25519_verify(sig, msg, 1, pk) == 0) { printf("FAILED ed25519 accepted a wrong message\n"); failures++; }
        else printf("ok     ed25519 rejects wrong message\n");
    }

    printf("\n%s (%d failure(s))\n", failures ? "FAILED" : "ALL TESTS PASSED", failures);
    return failures ? 1 : 0;
}

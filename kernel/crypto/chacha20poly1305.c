/* Shield OS - ChaCha20, Poly1305 and ChaCha20-Poly1305 AEAD (RFC 8439). */
#include "shield/crypto.h"
#include <string.h>
#include <stdlib.h>

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void st32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

#define ROTL(a, b) (((a) << (b)) | ((a) >> (32 - (b))))
#define QR(a, b, c, d)                    \
    a += b; d ^= a; d = ROTL(d, 16);      \
    c += d; b ^= c; b = ROTL(b, 12);      \
    a += b; d ^= a; d = ROTL(d, 8);       \
    c += d; b ^= c; b = ROTL(b, 7);

static void chacha_block(uint8_t out[64], const uint8_t key[32], const uint8_t nonce[12], uint32_t counter) {
    uint32_t s[16], x[16];
    int i;
    s[0] = 0x61707865; s[1] = 0x3320646e; s[2] = 0x79622d32; s[3] = 0x6b206574;
    for (i = 0; i < 8; i++) s[4 + i] = le32(key + 4 * i);
    s[12] = counter;
    s[13] = le32(nonce); s[14] = le32(nonce + 4); s[15] = le32(nonce + 8);
    memcpy(x, s, sizeof s);
    for (i = 0; i < 10; i++) {
        QR(x[0], x[4], x[8], x[12]);
        QR(x[1], x[5], x[9], x[13]);
        QR(x[2], x[6], x[10], x[14]);
        QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]);
        QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8], x[13]);
        QR(x[3], x[4], x[9], x[14]);
    }
    for (i = 0; i < 16; i++) st32(out + 4 * i, x[i] + s[i]);
    secure_zero(x, sizeof x);
    secure_zero(s, sizeof s);
}

void chacha20_xor(const uint8_t key[32], const uint8_t nonce[12], uint32_t counter,
                  const uint8_t *in, uint8_t *out, size_t len) {
    uint8_t ks[64];
    size_t i;
    while (len > 0) {
        size_t n = len < 64 ? len : 64;
        chacha_block(ks, key, nonce, counter++);
        for (i = 0; i < n; i++) out[i] = in[i] ^ ks[i];
        in += n; out += n; len -= n;
    }
    secure_zero(ks, sizeof ks);
}

void poly1305(const uint8_t key[32], const uint8_t *m, size_t len, uint8_t tag[16]) {
    uint32_t r0, r1, r2, r3, r4, s1, s2, s3, s4;
    uint32_t h0 = 0, h1 = 0, h2 = 0, h3 = 0, h4 = 0, c;
    uint32_t g0, g1, g2, g3, g4, mask;
    uint64_t f;

    r0 = le32(key + 0) & 0x3ffffff;
    r1 = (le32(key + 3) >> 2) & 0x3ffff03;
    r2 = (le32(key + 6) >> 4) & 0x3ffc0ff;
    r3 = (le32(key + 9) >> 6) & 0x3f03fff;
    r4 = (le32(key + 12) >> 8) & 0x00fffff;
    s1 = r1 * 5; s2 = r2 * 5; s3 = r3 * 5; s4 = r4 * 5;

    while (len > 0) {
        uint8_t block[16];
        size_t n = len < 16 ? len : 16;
        uint32_t hibit;
        uint64_t d0, d1, d2, d3, d4;
        if (n == 16) {
            memcpy(block, m, 16);
            hibit = 1u << 24;
        } else {
            memset(block, 0, 16);
            memcpy(block, m, n);
            block[n] = 1;
            hibit = 0;
        }
        h0 += le32(block + 0) & 0x3ffffff;
        h1 += (le32(block + 3) >> 2) & 0x3ffffff;
        h2 += (le32(block + 6) >> 4) & 0x3ffffff;
        h3 += (le32(block + 9) >> 6) & 0x3ffffff;
        h4 += (le32(block + 12) >> 8) | hibit;

        d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
        d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
        d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
        d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
        d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;

        c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x3ffffff;
        d1 += c; c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x3ffffff;
        d2 += c; c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x3ffffff;
        d3 += c; c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x3ffffff;
        d4 += c; c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x3ffffff;
        h0 += c * 5; c = h0 >> 26; h0 &= 0x3ffffff;
        h1 += c;

        m += n;
        len -= n;
    }

    c = h1 >> 26; h1 &= 0x3ffffff;
    h2 += c; c = h2 >> 26; h2 &= 0x3ffffff;
    h3 += c; c = h3 >> 26; h3 &= 0x3ffffff;
    h4 += c; c = h4 >> 26; h4 &= 0x3ffffff;
    h0 += c * 5; c = h0 >> 26; h0 &= 0x3ffffff;
    h1 += c;

    g0 = h0 + 5; c = g0 >> 26; g0 &= 0x3ffffff;
    g1 = h1 + c; c = g1 >> 26; g1 &= 0x3ffffff;
    g2 = h2 + c; c = g2 >> 26; g2 &= 0x3ffffff;
    g3 = h3 + c; c = g3 >> 26; g3 &= 0x3ffffff;
    g4 = h4 + c - (1u << 26);

    mask = (g4 >> 31) - 1;
    g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
    mask = ~mask;
    h0 = (h0 & mask) | g0;
    h1 = (h1 & mask) | g1;
    h2 = (h2 & mask) | g2;
    h3 = (h3 & mask) | g3;
    h4 = (h4 & mask) | g4;

    h0 = (h0 | (h1 << 26));
    h1 = ((h1 >> 6) | (h2 << 20));
    h2 = ((h2 >> 12) | (h3 << 14));
    h3 = ((h3 >> 18) | (h4 << 8));

    f = (uint64_t)h0 + le32(key + 16); h0 = (uint32_t)f;
    f = (uint64_t)h1 + le32(key + 20) + (f >> 32); h1 = (uint32_t)f;
    f = (uint64_t)h2 + le32(key + 24) + (f >> 32); h2 = (uint32_t)f;
    f = (uint64_t)h3 + le32(key + 28) + (f >> 32); h3 = (uint32_t)f;

    st32(tag + 0, h0);
    st32(tag + 4, h1);
    st32(tag + 8, h2);
    st32(tag + 12, h3);
}

static void aead_tag(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aadlen,
                     const uint8_t *ct, size_t len, uint8_t tag[16]) {
    uint8_t otk[64];
    size_t pad1 = (16 - aadlen % 16) % 16, pad2 = (16 - len % 16) % 16;
    size_t total = aadlen + pad1 + len + pad2 + 16, i;
    uint8_t *mac = (uint8_t *)calloc(1, total ? total : 1);
    uint8_t *p = mac;
    memset(otk, 0, sizeof otk);
    chacha20_xor(key, nonce, 0, otk, otk, 64);
    if (aadlen) memcpy(p, aad, aadlen);
    p += aadlen + pad1;
    if (len) memcpy(p, ct, len);
    p += len + pad2;
    for (i = 0; i < 8; i++) p[i] = (uint8_t)((uint64_t)aadlen >> (8 * i));
    for (i = 0; i < 8; i++) p[8 + i] = (uint8_t)((uint64_t)len >> (8 * i));
    poly1305(otk, mac, total, tag);
    secure_zero(otk, sizeof otk);
    free(mac);
}

void aead_encrypt(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aadlen,
                  const uint8_t *pt, size_t len, uint8_t *ct, uint8_t tag[16]) {
    chacha20_xor(key, nonce, 1, pt, ct, len);
    aead_tag(key, nonce, aad, aadlen, ct, len, tag);
}

int aead_decrypt(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aadlen,
                 const uint8_t *ct, size_t len, const uint8_t tag[16], uint8_t *pt) {
    uint8_t calc[16];
    aead_tag(key, nonce, aad, aadlen, ct, len, calc);
    if (!ct_equal(calc, tag, 16)) return -1;
    chacha20_xor(key, nonce, 1, ct, pt, len);
    return 0;
}

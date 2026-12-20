/*
 * Shield OS - kernel cryptographic library (written from scratch).
 * SHA-256, SHA-512, HMAC-SHA256, PBKDF2, ChaCha20-Poly1305 (RFC 8439), Ed25519.
 */
#ifndef SHIELD_CRYPTO_H
#define SHIELD_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t h[8];
    uint64_t len;
    uint8_t buf[64];
    size_t blen;
} sha256_ctx;

void sha256_init(sha256_ctx *c);
void sha256_update(sha256_ctx *c, const void *data, size_t len);
void sha256_final(sha256_ctx *c, uint8_t out[32]);
void sha256(const void *data, size_t len, uint8_t out[32]);

typedef struct {
    uint64_t h[8];
    uint64_t len;
    uint8_t buf[128];
    size_t blen;
} sha512_ctx;

void sha512_init(sha512_ctx *c);
void sha512_update(sha512_ctx *c, const void *data, size_t len);
void sha512_final(sha512_ctx *c, uint8_t out[64]);
void sha512(const void *data, size_t len, uint8_t out[64]);

void hmac_sha256(const uint8_t *key, size_t klen, const void *msg, size_t mlen, uint8_t out[32]);
void pbkdf2_sha256(const uint8_t *pw, size_t pwlen, const uint8_t *salt, size_t slen,
                   uint32_t iterations, uint8_t *out, size_t outlen);

void chacha20_xor(const uint8_t key[32], const uint8_t nonce[12], uint32_t counter,
                  const uint8_t *in, uint8_t *out, size_t len);
void poly1305(const uint8_t key[32], const uint8_t *msg, size_t len, uint8_t tag[16]);

/* ChaCha20-Poly1305 AEAD (RFC 8439). decrypt returns 0 if authenticated, -1 otherwise. */
void aead_encrypt(const uint8_t key[32], const uint8_t nonce[12],
                  const uint8_t *aad, size_t aadlen,
                  const uint8_t *pt, size_t len, uint8_t *ct, uint8_t tag[16]);
int aead_decrypt(const uint8_t key[32], const uint8_t nonce[12],
                 const uint8_t *aad, size_t aadlen,
                 const uint8_t *ct, size_t len, const uint8_t tag[16], uint8_t *pt);

/* SHA-1: only for BitTorrent (info hash and pieces), never to protect data. */
void sha1(const void *data, size_t len, uint8_t out[20]);

/* Ed25519: sk has 64 bytes (seed || public key). verify returns 0 if valid. */
void ed25519_keypair(uint8_t pk[32], uint8_t sk[64], const uint8_t seed[32]);
int ed25519_sign(uint8_t sig[64], const uint8_t *msg, size_t len, const uint8_t sk[64]);
int ed25519_verify(const uint8_t sig[64], const uint8_t *msg, size_t len, const uint8_t pk[32]);

/* 1 if equal, constant-time comparison */
int ct_equal(const void *a, const void *b, size_t n);
void secure_zero(void *p, size_t n);

#ifdef __cplusplus
}
#endif
#endif

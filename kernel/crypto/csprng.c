/*
 * Shield OS - gerador de numeros aleatorios criptograficamente seguro.
 * DRBG baseado em ChaCha20, semeado pelo /dev/urandom do hospedeiro e pela HAL
 * (SecureRandom no Android). Rechaveado a cada chamada (forward secrecy).
 */
#include "../kinternal.h"
#include <fcntl.h>
#include <unistd.h>
#include <string.h>

static uint8_t drbg_key[32];
static uint64_t drbg_counter;
static pthread_mutex_t rlock = PTHREAD_MUTEX_INITIALIZER;
static int seeded = 0;

static void mix(const uint8_t *in, size_t n) {
    sha256_ctx c;
    sha256_init(&c);
    sha256_update(&c, drbg_key, 32);
    sha256_update(&c, in, n);
    sha256_final(&c, drbg_key);
}

void csprng_init(void) {
    uint8_t seed[64];
    int fd;
    int64_t t = mono_ms();
    memset(seed, 0, sizeof seed);
    fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t r = read(fd, seed, 32);
        (void)r;
        close(fd);
    }
    hal_random(seed + 32, 32);
    pthread_mutex_lock(&rlock);
    mix(seed, sizeof seed);
    mix((const uint8_t *)&t, sizeof t);
    seeded = 1;
    pthread_mutex_unlock(&rlock);
    secure_zero(seed, sizeof seed);
}

void csprng_bytes(void *buf, size_t n) {
    uint8_t nonce[12], newkey[32];
    uint8_t *out = (uint8_t *)buf;
    if (!seeded) csprng_init();
    pthread_mutex_lock(&rlock);
    memset(nonce, 0, sizeof nonce);
    memcpy(nonce, &drbg_counter, sizeof drbg_counter);
    drbg_counter++;
    memset(out, 0, n);
    chacha20_xor(drbg_key, nonce, 1, out, out, n);
    memset(newkey, 0, sizeof newkey);
    chacha20_xor(drbg_key, nonce, 0, newkey, newkey, 32);
    memcpy(drbg_key, newkey, 32);
    pthread_mutex_unlock(&rlock);
    secure_zero(newkey, sizeof newkey);
}

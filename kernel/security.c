/*
 * Shield OS - modulo de seguranca do nucleo:
 *  - log de auditoria (somente o nucleo escreve; ninguem pode alterar)
 *  - capacidades por pacote (/etc/spi/perms/<pacote>)
 *  - interruptores de privacidade (/etc/shield/privacy.conf)
 *  - firewall de saida (/etc/firewall.rules), bloqueia tudo por padrao
 *  - keyring do nucleo (chaves em memoria, apagadas ao trancar/desligar)
 *  - chave do aparelho derivada do segredo protegido pelo Android Keystore
 */
#include "kinternal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <unistd.h>

static pthread_mutex_t audit_lock = PTHREAD_MUTEX_INITIALIZER;

int host_read_file(const char *rel, char **out, size_t *len) {
    char hp[KPATH * 2];
    FILE *f;
    long sz;
    size_t n;
    snprintf(hp, sizeof hp, "%s%s", g_kernel.root, rel);
    f = fopen(hp, "rb");
    if (!f) return -ENOENT;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0 || sz > 32 * 1024 * 1024) {
        fclose(f);
        return -EFBIG;
    }
    *out = (char *)malloc((size_t)sz + 1);
    n = fread(*out, 1, (size_t)sz, f);
    (*out)[n] = 0;
    *len = n;
    fclose(f);
    return 0;
}

int host_write_file(const char *rel, const char *data, size_t len, int append) {
    char hp[KPATH * 2], tmp[KPATH * 2 + 8];
    FILE *f;
    snprintf(hp, sizeof hp, "%s%s", g_kernel.root, rel);
    if (append) {
        f = fopen(hp, "ab");
        if (!f) return -errno;
        fwrite(data, 1, len, f);
        fclose(f);
        return 0;
    }
    snprintf(tmp, sizeof tmp, "%s.tmp", hp);
    f = fopen(tmp, "wb");
    if (!f) return -errno;
    fwrite(data, 1, len, f);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    if (rename(tmp, hp) != 0) return -errno;
    return 0;
}

void audit_log(const char *event, const char *fmt, ...) {
    char line[1024], when[32];
    int n;
    va_list ap;
    time_t now = time(NULL);
    struct tm tm;
    kproc_t *p = proc_self();
    localtime_r(&now, &tm);
    strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%S", &tm);
    n = snprintf(line, sizeof line, "%s uid=%u pid=%d pkg=%s event=%s ", when, p->uid, p->pid,
                 p->pkg[0] ? p->pkg : "-", event);
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof line - (size_t)n - 2, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
    /* impede injecao de linhas falsas no log */
    {
        int i;
        for (i = 0; i < n; i++)
            if (line[i] == '\n' || line[i] == '\r') line[i] = ' ';
    }
    line[n++] = '\n';
    line[n] = 0;
    pthread_mutex_lock(&audit_lock);
    host_write_file("/var/log/audit.log", line, (size_t)n, 1);
    pthread_mutex_unlock(&audit_lock);
}

static int valid_pkg(const char *s) {
    if (!*s || strlen(s) > 63) return 0;
    for (; *s; s++)
        if (!(islower((unsigned char)*s) || isdigit((unsigned char)*s) || *s == '-' || *s == '_' || *s == '.')) return 0;
    return 1;
}

/* o arquivo ainda e o que o instalador gravou? Em pastas do usuario, outro programa
 * poderia troca-lo para herdar as permissoes do pacote. */
static int pkg_file_intact(const char *pkg, const char *path) {
    char rel[KPATH], *data, *save = NULL, *ln, *body, hex[65];
    size_t len, blen;
    uint8_t h[32];
    int ok = 0, i;
    snprintf(rel, sizeof rel, "/var/lib/spi/installed/%s.files", pkg);
    if (host_read_file(rel, &data, &len) < 0) return 0;
    if (vfs_read_all(path, &body, &blen) < 0) {
        free(data);
        return 0;
    }
    sha256(body, blen, h);
    free(body);
    for (i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", h[i]);
    for (ln = strtok_r(data, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save)) {
        char *a = strchr(ln, ' '), *b = a ? strchr(a + 1, ' ') : NULL;
        if (b && strcmp(b + 1, path) == 0) ok = a - ln == 64 && strncmp(ln, hex, 64) == 0;
    }
    free(data);
    return ok;
}

int security_pkg_owner(const char *path, char *pkg, size_t n) {
    char *data, *save = NULL, *ln;
    size_t len;
    int found = 0;
    if (host_read_file("/var/lib/spi/owners.db", &data, &len) < 0) return -ENOENT;
    for (ln = strtok_r(data, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save)) {
        char *sp = strchr(ln, ' ');
        if (!sp) continue;
        *sp = 0;
        if (strcmp(sp + 1, path) == 0) {
            snprintf(pkg, n, "%s", ln);
            found = 1;
            break;
        }
    }
    free(data);
    if (found && !pkg_file_intact(pkg, path)) return -EKEYREJECTED;
    return found ? 0 : -ENOENT;
}

int security_pkg_has_perm(const char *pkg, const char *perm) {
    char rel[KPATH], *data, *save = NULL, *ln;
    size_t len;
    int ok = 0;
    if (!valid_pkg(pkg)) return 0;
    snprintf(rel, sizeof rel, "/etc/spi/perms/%s", pkg);
    if (host_read_file(rel, &data, &len) < 0) return 0;
    for (ln = strtok_r(data, "\n \t", &save); ln; ln = strtok_r(NULL, "\n \t", &save))
        if (strcmp(ln, perm) == 0) ok = 1;
    free(data);
    return ok;
}

int security_privacy_on(const char *key) {
    char *data, *save = NULL, *ln;
    size_t len, kl = strlen(key);
    int on = strcmp(key, "location") != 0; /* localizacao comeca desligada */
    if (host_read_file("/etc/shield/privacy.conf", &data, &len) < 0) return on;
    for (ln = strtok_r(data, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save)) {
        if (strncmp(ln, key, kl) == 0 && ln[kl] == '=') on = strncmp(ln + kl + 1, "on", 2) == 0;
    }
    free(data);
    return on;
}

int security_check_cap(const char *cap) {
    kproc_t *p = proc_self();
    if (!security_privacy_on(cap)) {
        audit_log("hw.deny", "cap=%s reason=privacy_switch", cap);
        return -EACCES;
    }
    if (p->pkg[0] && !security_pkg_has_perm(p->pkg, cap)) {
        audit_log("hw.deny", "cap=%s reason=package_permission", cap);
        return -EACCES;
    }
    audit_log("hw.access", "cap=%s", cap);
    return 0;
}

static int host_match(const char *pattern, const char *host) {
    if (strncmp(pattern, "*.", 2) == 0) {
        size_t pl = strlen(pattern + 1), hl = strlen(host);
        return hl > pl && strcmp(host + hl - pl, pattern + 1) == 0;
    }
    return strcmp(pattern, host) == 0 || strcmp(pattern, "*") == 0;
}

/* Downloads of official packages: the person asked for them and the signature is checked,
 * so the default policy does not apply. The network switch and explicit "deny" rules do. */
int security_official_check(void) {
    kproc_t *p = proc_self();
    char *data, *save = NULL, *ln;
    size_t len;
    int denied = !security_privacy_on("net") || (p->pkg[0] && !security_pkg_has_perm(p->pkg, "net"));
    if (!denied && host_read_file("/etc/firewall.rules", &data, &len) == 0) {
        for (ln = strtok_r(data, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save)) {
            char host[256];
            if (sscanf(ln, "deny %255s", host) == 1 && host_match(host, "github.com")) denied = 1;
        }
        free(data);
    }
    if (denied) audit_log("net.deny", "host=github.com reason=official_package");
    return denied ? -EACCES : 0;
}

int security_net_check(const char *url) {
    kproc_t *p = proc_self();
    char host[256], *data, *save = NULL, *ln;
    const char *h;
    size_t len, i = 0;
    int https = 0, https_only = 1, policy_allow = 0, allowed = 0, denied = 0;

    if (!security_privacy_on("net")) {
        audit_log("net.deny", "url=%s reason=privacy_switch", url);
        return -EACCES;
    }
    if (p->pkg[0] && !security_pkg_has_perm(p->pkg, "net")) {
        audit_log("net.deny", "url=%s reason=package_permission", url);
        return -EACCES;
    }
    if (strncmp(url, "https://", 8) == 0) { https = 1; h = url + 8; }
    else if (strncmp(url, "http://", 7) == 0) h = url + 7;
    else return -EINVAL;
    while (h[i] && h[i] != '/' && h[i] != ':' && h[i] != '?' && h[i] != '#' && i < sizeof host - 1) {
        host[i] = (char)tolower((unsigned char)h[i]);
        i++;
    }
    host[i] = 0;
    if (!host[0] || strchr(host, '@')) return -EINVAL;

    if (host_read_file("/etc/firewall.rules", &data, &len) == 0) {
        for (ln = strtok_r(data, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save)) {
            char a[32], b[256];
            if (ln[0] == '#') continue;
            if (sscanf(ln, "%31s %255s", a, b) != 2) continue;
            if (strcmp(a, "default") == 0) policy_allow = strcmp(b, "allow") == 0;
            else if (strcmp(a, "https-only") == 0) https_only = strcmp(b, "no") != 0;
            else if (strcmp(a, "allow") == 0 && host_match(b, host)) allowed = 1;
            else if (strcmp(a, "deny") == 0 && host_match(b, host)) denied = 1;
        }
        free(data);
    }
    if (https_only && !https) {
        audit_log("net.deny", "host=%s reason=https_only", host);
        return -EACCES;
    }
    if (denied || (!allowed && !policy_allow)) {
        audit_log("net.deny", "host=%s reason=firewall", host);
        return -EHOSTUNREACH;
    }
    audit_log("net.allow", "host=%s", host);
    return 0;
}

/* ---------- keyring ---------- */

typedef struct {
    int used;
    uint32_t uid;
    char name[64];
    uint8_t data[256];
    size_t len;
} kkey_t;

static kkey_t keys[64];
static pthread_mutex_t key_lock = PTHREAD_MUTEX_INITIALIZER;

int keyring_set(uint32_t uid, const char *name, const void *data, size_t len) {
    int i, slot = -1;
    if (len > sizeof keys[0].data) return -E2BIG;
    pthread_mutex_lock(&key_lock);
    for (i = 0; i < 64; i++) {
        if (keys[i].used && keys[i].uid == uid && strcmp(keys[i].name, name) == 0) { slot = i; break; }
        if (!keys[i].used && slot < 0) slot = i;
    }
    if (slot < 0) { pthread_mutex_unlock(&key_lock); return -ENOMEM; }
    secure_zero(&keys[slot], sizeof keys[slot]);
    keys[slot].used = 1;
    keys[slot].uid = uid;
    snprintf(keys[slot].name, sizeof keys[slot].name, "%s", name);
    memcpy(keys[slot].data, data, len);
    keys[slot].len = len;
    pthread_mutex_unlock(&key_lock);
    return 0;
}

int keyring_get(uint32_t uid, const char *name, void *out, size_t max) {
    int i, r = -ENOKEY;
    pthread_mutex_lock(&key_lock);
    for (i = 0; i < 64; i++) {
        if (keys[i].used && keys[i].uid == uid && strcmp(keys[i].name, name) == 0) {
            size_t n = keys[i].len < max ? keys[i].len : max;
            memcpy(out, keys[i].data, n);
            r = (int)n;
            break;
        }
    }
    pthread_mutex_unlock(&key_lock);
    return r;
}

int keyring_clear(uint32_t uid, const char *name) {
    int i;
    pthread_mutex_lock(&key_lock);
    for (i = 0; i < 64; i++)
        if (keys[i].used && keys[i].uid == uid && strcmp(keys[i].name, name) == 0) secure_zero(&keys[i], sizeof keys[i]);
    pthread_mutex_unlock(&key_lock);
    return 0;
}

void keyring_wipe_all(void) {
    pthread_mutex_lock(&key_lock);
    secure_zero(keys, sizeof keys);
    pthread_mutex_unlock(&key_lock);
}

int security_device_key(uint32_t uid, uint8_t out[32]) {
    uint8_t secret[32];
    char msg[64];
    if (hal_device_secret(secret) < 0) return -ENODEV;
    snprintf(msg, sizeof msg, "shield-vault-v1:%u", uid);
    hmac_sha256(secret, 32, msg, strlen(msg), out);
    secure_zero(secret, sizeof secret);
    return 0;
}

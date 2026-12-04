// Heeler pairing (see the Heeler plugin: envelope.js, pair-accept.js).
#include "pairing.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "lwip/netdb.h"
#include "lwip/sockets.h"

#include "cJSON.h"
#include "esp_log.h"
#include "mbedtls/base64.h"
#include "mbedtls/sha512.h"
#include "flash_task.h"
#include "nvs.h"

static const char *TAG = "pair";

// libssh's port header maps NI_NUMERICHOST to AI_NUMERICHOST, which Espressif's getnameinfo
// (sock_utils) rejects as a bad flag. libssh only ever asks for numeric output: wrap it
// (link flag --wrap=getnameinfo in this component's CMakeLists.txt) and pass the right flags.
int __real_getnameinfo(const struct sockaddr *, socklen_t, char *, socklen_t, char *, socklen_t, int);
int __wrap_getnameinfo(const struct sockaddr *a, socklen_t al, char *h, socklen_t hl, char *sv, socklen_t sl, int flags)
{
    (void)flags;
    return __real_getnameinfo(a, al, h, hl, sv, sl, 0x1 /* NI_NUMERICHOST */ | 0x8 /* NI_NUMERICSERV */);
}

// libssh's internal ed25519 primitives (its private headers need libssh's build config, so
// declare them here). sc25519 = 32 x u32, ge25519 = 4 field elements of 32 x u32.
typedef struct { uint32_t v[32]; } sc25519;
typedef struct { uint32_t v[4 * 32]; } ge25519;
void crypto_sign_ed25519_ref_sc25519_from32bytes(sc25519 *r, const unsigned char x[32]);
void crypto_sign_ed25519_ref_scalarmult_base(ge25519 *r, const sc25519 *s);
void crypto_sign_ed25519_ref_pack(unsigned char r[32], const ge25519 *p);
#define sc25519_from32bytes crypto_sign_ed25519_ref_sc25519_from32bytes
#define ge25519_scalarmult_base crypto_sign_ed25519_ref_scalarmult_base
#define ge25519_pack crypto_sign_ed25519_ref_pack

// ---------- decode ----------

static bool b64url_decode(const char *in, uint8_t *out, size_t cap, size_t *n)
{
    size_t len = strlen(in);
    if (len % 4 == 1 || len + 4 > 4096) return false;
    char tmp[4096];
    for (size_t i = 0; i < len; i++) {
        char c = in[i];
        if (c == '-') c = '+';
        else if (c == '_') c = '/';
        else if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
        tmp[i] = c;
    }
    size_t padded = len;
    while (padded % 4) tmp[padded++] = '=';
    tmp[padded] = 0;
    return mbedtls_base64_decode(out, cap, n, (const unsigned char *)tmp, padded) == 0;
}

static bool fp_ok(const char *fp)
{
    if (!fp || strlen(fp) != 7 + 43 || strncmp(fp, "SHA256:", 7)) return false;
    for (const char *p = fp + 7; *p; p++)
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '+' || *p == '/'))
            return false;
    return true;
}

bool pair_decode(const char *code, pair_code_t *out, const char **err)
{
    static const char prefix[] = "HERDR-PAIR:";
    memset(out, 0, sizeof(*out));
    if (strncmp(code, prefix, sizeof(prefix) - 1)) { *err = "not a pairing code"; return false; }
    const char *p = code + sizeof(prefix) - 1;
    int version = *p - '0';
    if ((version != 1 && version != 2) || p[1] != ':') { *err = "unsupported code version"; return false; }
    p += 2;

    static uint8_t json[3072];
    size_t n = 0;
    if (!b64url_decode(p, json, sizeof(json) - 1, &n)) { *err = "bad encoding"; return false; }
    json[n] = 0;
    cJSON *r = cJSON_Parse((char *)json);
    if (!cJSON_IsObject(r)) { cJSON_Delete(r); *err = "bad payload"; return false; }

    bool ok = false;
    *err = "bad payload";
    cJSON *addrs = cJSON_GetObjectItem(r, "addrs");
    cJSON *port = cJSON_GetObjectItem(r, "port");
    const char *user = cJSON_GetStringValue(cJSON_GetObjectItem(r, "user"));
    const char *fp = cJSON_GetStringValue(cJSON_GetObjectItem(r, "fp"));
    if (!cJSON_IsArray(addrs) || !cJSON_IsNumber(port) || !user || !fp || !fp_ok(fp)) goto done;
    if (port->valueint < 1 || port->valueint > 65535 || strlen(user) >= sizeof(out->cfg.user)) goto done;
    cJSON *a;
    cJSON_ArrayForEach(a, addrs) {
        const char *s = cJSON_GetStringValue(a);
        if (!s || !*s || strlen(s) >= sizeof(out->cfg.addrs[0])) goto done;
        if (out->cfg.n_addrs < PAIR_MAX_ADDRS) strcpy(out->cfg.addrs[out->cfg.n_addrs++], s);
    }
    if (!out->cfg.n_addrs) goto done;
    out->cfg.port = port->valueint;
    strcpy(out->cfg.user, user);
    strcpy(out->cfg.fp, fp);

    if (version == 2) {
        const char *sock = cJSON_GetStringValue(cJSON_GetObjectItem(r, "sock"));
        const char *herdr = cJSON_GetStringValue(cJSON_GetObjectItem(r, "herdr"));
        // Same rule as the plugin: absolute, nothing the shell would treat specially.
        for (int i = 0; i < 2; i++) {
            const char *s = i ? herdr : sock;
            if (!s || s[0] != '/' || strlen(s) >= sizeof(out->cfg.sock)) goto done;
            for (const char *c = s; *c; c++)
                if (*c == '\'' || *c == '\\' || (unsigned char)*c < 0x20 || *c == 0x7f) goto done;
        }
        strcpy(out->cfg.sock, sock);
        strcpy(out->cfg.herdr, herdr);
    }

    const char *seed = cJSON_GetStringValue(cJSON_GetObjectItem(r, "seed"));
    cJSON *exp = cJSON_GetObjectItem(r, "exp");
    if (seed) {
        size_t sn = 0;
        if (!b64url_decode(seed, out->seed, sizeof(out->seed), &sn) || sn != 32 || !cJSON_IsNumber(exp)) goto done;
        out->has_seed = true;
        out->exp = (int64_t)exp->valuedouble;
    }
    ok = true;
done:
    cJSON_Delete(r);
    return ok;
}

// ---------- keys ----------

static void put_u32(uint8_t **p, uint32_t v)
{
    (*p)[0] = v >> 24; (*p)[1] = v >> 16; (*p)[2] = v >> 8; (*p)[3] = v;
    *p += 4;
}

static void put_str(uint8_t **p, const void *s, uint32_t n)
{
    put_u32(p, n);
    memcpy(*p, s, n);
    *p += n;
}

// Heeler hands out only the 32-byte Ed25519 seed. Derive the public key, then wrap both
// as an unencrypted openssh-key-v1 file, which libssh can import.
static ssh_key pair_key_from_seed(const uint8_t seed[32])
{
    uint8_t h[64], pub[32], priv[64];
    mbedtls_sha512(seed, 32, h, 0);
    h[0] &= 248;
    h[31] &= 127;
    h[31] |= 64;
    sc25519 sc;
    ge25519 ge;
    sc25519_from32bytes(&sc, h);
    ge25519_scalarmult_base(&ge, &sc);
    ge25519_pack(pub, &ge);
    memcpy(priv, seed, 32);
    memcpy(priv + 32, pub, 32);

    uint8_t blob[256], *p = blob;
    memcpy(p, "openssh-key-v1", 15);  // includes NUL
    p += 15;
    put_str(&p, "none", 4);
    put_str(&p, "none", 4);
    put_u32(&p, 0);
    put_u32(&p, 1);
    put_u32(&p, 4 + 11 + 4 + 32);  // public blob
    put_str(&p, "ssh-ed25519", 11);
    put_str(&p, pub, 32);
    uint8_t *priv_len = p;
    p += 4;
    uint8_t *start = p;
    put_u32(&p, 0x12345678);  // check ints
    put_u32(&p, 0x12345678);
    put_str(&p, "ssh-ed25519", 11);
    put_str(&p, pub, 32);
    put_str(&p, priv, 64);
    put_str(&p, "", 0);
    for (uint8_t pad = 1; (p - start) % 8; pad++) *p++ = pad;
    uint8_t *q = priv_len;
    put_u32(&q, p - start);

    char b64[512];
    size_t n = 0;
    if (mbedtls_base64_encode((unsigned char *)b64, sizeof(b64) - 1, &n, blob, p - blob)) return NULL;
    b64[n] = 0;
    char pem[700] = "-----BEGIN OPENSSH PRIVATE KEY-----\n";
    for (size_t i = 0; i < n; i += 70) {
        strncat(pem, b64 + i, n - i < 70 ? n - i : 70);
        strcat(pem, "\n");
    }
    strcat(pem, "-----END OPENSSH PRIVATE KEY-----\n");
    ssh_key key = NULL;
    if (ssh_pki_import_privkey_base64(pem, NULL, NULL, NULL, &key) != SSH_OK) return NULL;
    return key;
}

// ---------- connect ----------

ssh_session pair_connect(const pair_cfg_t *cfg, ssh_key key, char *err, size_t errlen)
{
    snprintf(err, errlen, "no address reachable");
    for (int i = 0; i < cfg->n_addrs; i++) {
        ssh_session s = ssh_new();
        if (!s) continue;
        setenv("HOME", "/", 1);  // libssh expands default identity paths via the home dir
        int no = 0, yes = 1;
        long timeout = 8;
        unsigned port = cfg->port;
// Set one libssh option and log a failure (a wrong option otherwise surfaces much later as a connect error).
#define OPT(...) do { int r_ = ssh_options_set(s, __VA_ARGS__); if (r_) ESP_LOGW(TAG, "option %s -> %d", #__VA_ARGS__, r_); } while (0)
        OPT(SSH_OPTIONS_HOST, cfg->addrs[i]);
        OPT(SSH_OPTIONS_PORT, &port);
        OPT(SSH_OPTIONS_USER, cfg->user);
        OPT(SSH_OPTIONS_TIMEOUT, &timeout);
        OPT(SSH_OPTIONS_STRICTHOSTKEYCHECK, &no);
        OPT(SSH_OPTIONS_PROCESS_CONFIG, &no);
        OPT(SSH_OPTIONS_HOSTKEYS, "ssh-ed25519");
        OPT(SSH_OPTIONS_PUBLICKEY_ACCEPTED_TYPES, "ssh-ed25519");
        (void)yes;
        // No HOME/filesystem here: give libssh explicit dirs so ssh_options_apply can expand them.
        OPT(SSH_OPTIONS_SSH_DIR, "/ssh");
        OPT(SSH_OPTIONS_KNOWNHOSTS, "/ssh/known_hosts");
        OPT(SSH_OPTIONS_GLOBAL_KNOWNHOSTS, "/ssh/known_hosts");
        if (ssh_connect(s) != SSH_OK) {
            ESP_LOGW(TAG, "connect %s: %s", cfg->addrs[i], ssh_get_error(s));
            snprintf(err, errlen, "%s", ssh_get_error(s));  // shown on screen: no serial log needed
            ssh_free(s);
            continue;
        }
        ssh_key srv = NULL;
        unsigned char *hash = NULL;
        size_t hlen = 0;
        bool match = false;
        if (ssh_get_server_publickey(s, &srv) == SSH_OK &&
            ssh_get_publickey_hash(srv, SSH_PUBLICKEY_HASH_SHA256, &hash, &hlen) == SSH_OK) {
            char *fpr = ssh_get_fingerprint_hash(SSH_PUBLICKEY_HASH_SHA256, hash, hlen);
            match = fpr && !strcmp(fpr, cfg->fp);
            ssh_string_free_char(fpr);
            ssh_clean_pubkey_hash(&hash);
        }
        ssh_key_free(srv);
        if (!match) {
            snprintf(err, errlen, "host key mismatch");
            ssh_disconnect(s);
            ssh_free(s);
            return NULL;
        }
        if (ssh_userauth_publickey(s, NULL, key) != SSH_AUTH_SUCCESS) {
            snprintf(err, errlen, "auth rejected");
            ssh_disconnect(s);
            ssh_free(s);
            return NULL;
        }
        return s;
    }
    return NULL;
}

// ---------- enroll ----------

// NVS writes run via flash_run: this task's stack may be in PSRAM.
struct save_ctx {
    const pair_cfg_t *cfg;
    bool *ok;
};

static void save_cfg_cb(void *arg)
{
    struct save_ctx *c = arg;
    nvs_handle_t h;
    *c->ok = nvs_open("herdr", NVS_READWRITE, &h) == ESP_OK;
    if (*c->ok) {
        *c->ok = nvs_set_blob(h, "cfg", c->cfg, sizeof(*c->cfg)) == ESP_OK && nvs_commit(h) == ESP_OK;
        nvs_close(h);
    }
}


bool pair_enroll(const pair_code_t *code, pair_cfg_t *saved, char *err, size_t errlen)
{
    bool ok = false;
    ssh_key boot = NULL, dev = NULL;
    ssh_session s = NULL;
    ssh_channel ch = NULL;
    char *pub = NULL, *priv = NULL;

    if (!code->has_seed) { snprintf(err, errlen, "code has no key (expired?)"); return false; }
    time_t now = time(NULL);
    if (now > 1700000000 && now > code->exp) { snprintf(err, errlen, "code expired"); return false; }

    boot = pair_key_from_seed(code->seed);
    if (!boot || ssh_pki_generate(SSH_KEYTYPE_ED25519, 0, &dev) != SSH_OK) { snprintf(err, errlen, "key error"); goto out; }
    if (ssh_pki_export_pubkey_base64(dev, &pub) != SSH_OK ||
        ssh_pki_export_privkey_base64(dev, NULL, NULL, NULL, &priv) != SSH_OK ||
        strlen(priv) >= sizeof(saved->key)) { snprintf(err, errlen, "key export"); goto out; }

    s = pair_connect(&code->cfg, boot, err, errlen);
    if (!s) goto out;
    ch = ssh_channel_new(s);
    if (!ch || ssh_channel_open_session(ch) != SSH_OK || ssh_channel_request_exec(ch, "herdr-enroll") != SSH_OK) {
        snprintf(err, errlen, "enroll channel failed");
        goto out;
    }
    char line[256];
    int m = snprintf(line, sizeof(line), "ssh-ed25519 %s herdr-device\n", pub);
    ssh_channel_write(ch, line, m);
    ssh_channel_send_eof(ch);

    char buf[256];
    int n = ssh_channel_read_timeout(ch, buf, sizeof(buf) - 1, 0, 15000);
    if (n <= 0) { snprintf(err, errlen, "no enroll reply"); goto out; }
    buf[n] = 0;
    if (strstr(buf, "HERDR-ENROLL:OK:")) {
        ok = true;
    } else {
        const char *e = strstr(buf, "HERDR-ENROLL:ERR:");
        snprintf(err, errlen, "%.30s", e ? e + 17 : "enroll refused");
        char *nl = strchr(err, '\n');
        if (nl) *nl = 0;
    }
    if (ok) {
        *saved = code->cfg;
        strcpy(saved->key, priv);
        bool saved_ok = false;
        struct save_ctx ctx = {saved, &saved_ok};
        flash_run(save_cfg_cb, &ctx);
        ok = saved_ok;
        if (!ok) snprintf(err, errlen, "cannot save");
    }
out:
    if (ch) ssh_channel_free(ch);
    if (s) { ssh_disconnect(s); ssh_free(s); }
    ssh_key_free(boot);
    ssh_key_free(dev);
    ssh_string_free_char(pub);
    ssh_string_free_char(priv);
    return ok;
}

// ---------- storage ----------

typedef struct {
    pair_cfg_t *cfg;
    bool ok;
} load_t;

// NVS reads use the flash API: run on an internal-stack task (see flash_run).
static void load_cb(void *arg)
{
    load_t *l = arg;
    nvs_handle_t h;
    l->ok = false;
    if (nvs_open("herdr", NVS_READONLY, &h)) return;
    size_t n = sizeof(*l->cfg);
    l->ok = nvs_get_blob(h, "cfg", l->cfg, &n) == ESP_OK && n == sizeof(*l->cfg);
    nvs_close(h);
}

bool pair_load(pair_cfg_t *cfg)
{
    load_t l = {cfg, false};
    flash_run(load_cb, &l);
    return l.ok;
}

static void clear_cb(void *arg)
{
    nvs_handle_t h;
    if (nvs_open("herdr", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "cfg");
        nvs_commit(h);
        nvs_close(h);
    }
}

void pair_clear(void)
{
    flash_run(clear_cb, NULL);
}

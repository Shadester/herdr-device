#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "libssh/libssh.h"

#define PAIR_MAX_ADDRS 4

// Saved after a successful enrollment (NVS blob).
typedef struct {
    char addrs[PAIR_MAX_ADDRS][48];
    int n_addrs;
    int port;
    char user[48];
    char fp[56];      // "SHA256:<43 chars>", the Mac's Ed25519 host key
    char sock[100];   // herdr socket (pairing code v2), "" for v1
    char herdr[100];  // herdr launcher (v2), "" for v1
    char key[512];    // device private key, OpenSSH PEM
} pair_cfg_t;

typedef struct {
    pair_cfg_t cfg;   // everything except key
    uint8_t seed[32]; // bootstrap key seed
    bool has_seed;
    int64_t exp;      // unix seconds
} pair_code_t;

// Parse "HERDR-PAIR:<1|2>:<b64url>". On failure returns false and sets *err.
bool pair_decode(const char *code, pair_code_t *out, const char **err);
// Connect to the first reachable address with host key pinned to cfg->fp, auth with key.
// Returns a connected+authenticated session, or NULL with err filled.
ssh_session pair_connect(const pair_cfg_t *cfg, ssh_key key, char *err, size_t errlen);
// Full enrollment: bootstrap login, send a fresh device key, save to NVS into *saved.
bool pair_enroll(const pair_code_t *code, pair_cfg_t *saved, char *err, size_t errlen);
ssh_key pair_key_from_seed(const uint8_t seed[32]);  // exposed for tests
bool pair_load(pair_cfg_t *cfg);
void pair_clear(void);

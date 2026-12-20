#include "ospkg.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mbedtls/bignum.h"
#include "mbedtls/ecdsa.h"
#include "mbedtls/ecp.h"
#include "mbedtls/sha256.h"

/* Generated at build time from config/ospkg/trust*.json */
#include "ospkg_trust_data.h"

#define OSPKG_RELEASE_DOMAIN "ospkg-release-v2\n"
#define OSPKG_RELEASE_MAX_BYTES (64U * 1024U)
#define OSPKG_SIG_MAX_BYTES 4096U
#define OSPKG_CURRENT_MAX_BYTES 4096U

typedef struct {
    const char *ptr;
    size_t len;
} vline_t;

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool is_lower_hex_n(const char *s, size_t n)
{
    if (!s || strlen(s) != n) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

static int parse_hex_exact(const char *s, uint8_t *out, size_t nbytes)
{
    if (!s || strlen(s) != nbytes * 2) return -1;
    for (size_t i = 0; i < nbytes; i++) {
        int hi = hex_nibble(s[i * 2]);
        int lo = hex_nibble(s[i * 2 + 1]);
        if (hi < 0 || lo < 0) return -1;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

int ospkg_verify_ecdsa_sha256(const char *public_key_hex,
                               const char *r_hex, const char *s_hex,
                               const void *msg, size_t msg_len)
{
    if (!public_key_hex || !r_hex || !s_hex) return OSPKG_ERR_VERIFY;
    if (msg_len > 0 && !msg) return OSPKG_ERR_VERIFY;

    uint8_t pub[65], rbuf[32], sbuf[32];
    if (strlen(public_key_hex) != 130 || public_key_hex[0] != '0' ||
        public_key_hex[1] != '4') {
        return OSPKG_ERR_VERIFY;
    }
    if (parse_hex_exact(public_key_hex, pub, sizeof(pub)) != 0) return OSPKG_ERR_VERIFY;
    if (parse_hex_exact(r_hex, rbuf, sizeof(rbuf)) != 0) return OSPKG_ERR_VERIFY;
    if (parse_hex_exact(s_hex, sbuf, sizeof(sbuf)) != 0) return OSPKG_ERR_VERIFY;

    uint8_t hash[32];
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    if (mbedtls_sha256_starts(&sha, 0) != 0 ||
        (msg_len > 0 && mbedtls_sha256_update(&sha, (const unsigned char *)msg, msg_len) != 0) ||
        mbedtls_sha256_finish(&sha, hash) != 0) {
        mbedtls_sha256_free(&sha);
        return OSPKG_ERR_VERIFY;
    }
    mbedtls_sha256_free(&sha);

    mbedtls_ecp_group grp;
    mbedtls_ecp_point Q;
    mbedtls_mpi r, s;
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&Q);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);

    int rc = OSPKG_ERR_VERIFY;
    if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) != 0) goto out;
    if (mbedtls_ecp_point_read_binary(&grp, &Q, pub, sizeof(pub)) != 0) goto out;
    if (mbedtls_ecp_check_pubkey(&grp, &Q) != 0) goto out;
    if (mbedtls_mpi_read_binary(&r, rbuf, sizeof(rbuf)) != 0) goto out;
    if (mbedtls_mpi_read_binary(&s, sbuf, sizeof(sbuf)) != 0) goto out;
    if (mbedtls_mpi_cmp_int(&r, 1) < 0 || mbedtls_mpi_cmp_int(&s, 1) < 0) goto out;
    if (mbedtls_mpi_cmp_mpi(&r, &grp.N) >= 0 || mbedtls_mpi_cmp_mpi(&s, &grp.N) >= 0) goto out;
    if (mbedtls_ecdsa_verify(&grp, hash, sizeof(hash), &Q, &r, &s) != 0) goto out;
    rc = OSPKG_OK;

out:
    mbedtls_mpi_free(&s);
    mbedtls_mpi_free(&r);
    mbedtls_ecp_point_free(&Q);
    mbedtls_ecp_group_free(&grp);
    return rc;
}

bool ospkg_validate_snapshot_id(const char *s)
{
    if (!s || !s[0]) return false;
    size_t len = strlen(s);
    if (len > 64) return false;
    char c0 = s[0];
    if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z') ||
          (c0 >= '0' && c0 <= '9'))) {
        return false;
    }
    for (size_t i = 1; i < len; i++) {
        char c = s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

static bool starts_with_local_ci(const char *s)
{
    static const char local[5] = { 'l', 'o', 'c', 'a', 'l' };
    for (int i = 0; i < 5; i++) {
        if (!s[i]) return false;
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != local[i]) return false;
    }
    return true;
}

static bool validate_key_id(const char *s)
{
    if (!s) return false;
    size_t len = strlen(s);
    if (len < 1 || len > 48) return false;
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

static bool validate_channel_name(const char *s)
{
    return s && (strcmp(s, "testing") == 0 || strcmp(s, "stable") == 0);
}

static bool validate_channel_like(const char *s)
{
    if (!s || !s[0]) return false;
    size_t len = strlen(s);
    if (len > 32) return false;
    char c0 = s[0];
    if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= '0' && c0 <= '9'))) return false;
    for (size_t i = 1; i < len; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

static int parse_positive_int(const char *s, int *out)
{
    if (!s || !s[0]) return -1;
    if (s[0] < '1' || s[0] > '9') return -1;
    long v = 0;
    for (size_t i = 0; s[i]; i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        v = v * 10 + (s[i] - '0');
        if (v > INT_MAX) return -1;
    }
    if (v <= 0) return -1;
    *out = (int)v;
    return 0;
}

static int split_lines_strict(const char *buf, size_t len, size_t max_bytes,
                              vline_t *lines, size_t max_lines, size_t *out_count)
{
    if (!buf || len == 0 || len > max_bytes) return -1;
    if (memchr(buf, '\0', len) != NULL || memchr(buf, '\r', len) != NULL) return -1;
    if (buf[len - 1] != '\n') return -1;
    size_t pos = 0;
    size_t count = 0;
    while (pos < len) {
        const char *nl = (const char *)memchr(buf + pos, '\n', len - pos);
        if (!nl) return -1;
        size_t l = (size_t)(nl - (buf + pos));
        if (l == 0) return -1;
        if (count >= max_lines) return -1;
        lines[count].ptr = buf + pos;
        lines[count].len = l;
        count++;
        pos += l + 1;
    }
    *out_count = count;
    return 0;
}

static bool line_eq(const vline_t *ln, const char *lit)
{
    size_t l = strlen(lit);
    return ln->len == l && memcmp(ln->ptr, lit, l) == 0;
}

static int field_span(const vline_t *ln, const char *key,
                      const char **val, size_t *vlen)
{
    size_t kl = strlen(key);
    if (ln->len <= kl) return -1;
    if (memcmp(ln->ptr, key, kl) != 0) return -1;
    if (ln->ptr[kl] != '=') return -1;
    const char *v = ln->ptr + kl + 1;
    size_t vl = ln->len - kl - 1;
    if (vl == 0) return -1;
    *val = v;
    *vlen = vl;
    return 0;
}

static int field_copy(const vline_t *ln, const char *key, char *out, size_t out_sz)
{
    const char *v = NULL;
    size_t vl = 0;
    if (field_span(ln, key, &v, &vl) != 0) return -1;
    if (vl >= out_sz) return -1;
    memcpy(out, v, vl);
    out[vl] = '\0';
    return 0;
}

static int field_eq(const vline_t *ln, const char *key, const char *expected)
{
    const char *v = NULL;
    size_t vl = 0;
    if (field_span(ln, key, &v, &vl) != 0) return -1;
    size_t el = strlen(expected);
    if (vl != el || memcmp(v, expected, el) != 0) return -1;
    return 0;
}

static const ospkg_trust_key_t *trust_find(const char *key_id)
{
    for (size_t i = 0; i < (size_t)OSPKG_TRUST_KEY_COUNT; i++) {
        if (strcmp(ospkg_trust_keys[i].key_id, key_id) == 0) {
            return &ospkg_trust_keys[i];
        }
    }
    return NULL;
}

int ospkg_parse_verify_current(const ospkg_ctx_t *ctx, const char *channel,
                                const char *buf, size_t len,
                                ospkg_channel_current_t *out)
{
    if (!ctx || !channel || !buf || !out) return OSPKG_ERR_VERIFY;
    memset(out, 0, sizeof(*out));
    if (!validate_channel_name(channel)) return OSPKG_ERR_VERIFY;
    if (!ctx->has_platform) return OSPKG_ERR_VERIFY;

    vline_t lines[16];
    size_t n = 0;
    if (split_lines_strict(buf, len, OSPKG_CURRENT_MAX_BYTES, lines, 16, &n) != 0) {
        return OSPKG_ERR_VERIFY;
    }
    if (n != 13) return OSPKG_ERR_VERIFY;
    if (!line_eq(&lines[0], "ospkg-current-v2")) return OSPKG_ERR_VERIFY;
    if (field_eq(&lines[1], "format", "2") != 0) return OSPKG_ERR_VERIFY;

    char f_channel[16];
    char f_arch[OSPKG_MAX_ARCH];
    char f_platform[OSPKG_MAX_PLATFORM];
    char f_abi[OSPKG_MAX_ABI];
    char f_sequence[16];
    char f_snapshot[OSPKG_MAX_SNAPSHOT];
    char f_release_sha[OSPKG_MAX_SHA256];
    char f_alg[40];
    char f_key_id[64];
    char f_r[80];
    char f_s[80];

    if (field_copy(&lines[2], "channel", f_channel, sizeof(f_channel)) != 0 ||
        field_copy(&lines[3], "arch", f_arch, sizeof(f_arch)) != 0 ||
        field_copy(&lines[4], "platform", f_platform, sizeof(f_platform)) != 0 ||
        field_copy(&lines[5], "abi", f_abi, sizeof(f_abi)) != 0 ||
        field_copy(&lines[6], "sequence", f_sequence, sizeof(f_sequence)) != 0 ||
        field_copy(&lines[7], "snapshot", f_snapshot, sizeof(f_snapshot)) != 0 ||
        field_copy(&lines[8], "release_sha256", f_release_sha, sizeof(f_release_sha)) != 0 ||
        field_copy(&lines[9], "alg", f_alg, sizeof(f_alg)) != 0 ||
        field_copy(&lines[10], "key_id", f_key_id, sizeof(f_key_id)) != 0 ||
        field_copy(&lines[11], "r", f_r, sizeof(f_r)) != 0 ||
        field_copy(&lines[12], "s", f_s, sizeof(f_s)) != 0) {
        return OSPKG_ERR_VERIFY;
    }

    if (strcmp(f_channel, channel) != 0) return OSPKG_ERR_VERIFY;
    if (strcmp(f_arch, ctx->arch) != 0) return OSPKG_ERR_VERIFY;
    if (strcmp(f_platform, ctx->platform) != 0) return OSPKG_ERR_VERIFY;
    if (strcmp(f_abi, ctx->abi) != 0) return OSPKG_ERR_VERIFY;
    int sequence = 0;
    if (parse_positive_int(f_sequence, &sequence) != 0) return OSPKG_ERR_VERIFY;
    if (!ospkg_validate_snapshot_id(f_snapshot)) return OSPKG_ERR_VERIFY;
    if (!ospkg_validate_sha256(f_release_sha)) return OSPKG_ERR_VERIFY;
    if (strcmp(f_alg, "ecdsa-p256-sha256") != 0) return OSPKG_ERR_VERIFY;
    if (!validate_key_id(f_key_id)) return OSPKG_ERR_VERIFY;
    if (!is_lower_hex_n(f_r, 64) || !is_lower_hex_n(f_s, 64)) return OSPKG_ERR_VERIFY;

    const ospkg_trust_key_t *key = trust_find(f_key_id);
    if (!key) return OSPKG_ERR_VERIFY;
    if (strcmp(key->channel, f_channel) != 0) return OSPKG_ERR_VERIFY;

    size_t signed_len = (size_t)(lines[9].ptr - buf);
    if (signed_len == 0 || signed_len >= len) return OSPKG_ERR_VERIFY;
    if (ospkg_verify_ecdsa_sha256(key->public_key, f_r, f_s, buf, signed_len) != OSPKG_OK) {
        return OSPKG_ERR_VERIFY;
    }

    out->sequence = sequence;
    snprintf(out->channel, sizeof(out->channel), "%s", f_channel);
    snprintf(out->arch, sizeof(out->arch), "%s", f_arch);
    snprintf(out->platform, sizeof(out->platform), "%s", f_platform);
    snprintf(out->abi, sizeof(out->abi), "%s", f_abi);
    snprintf(out->snapshot, sizeof(out->snapshot), "%s", f_snapshot);
    snprintf(out->release_sha256, sizeof(out->release_sha256), "%s", f_release_sha);
    snprintf(out->key_id, sizeof(out->key_id), "%s", f_key_id);
    return OSPKG_OK;
}

/* ---- strict compact canonical JSON parser for release.json ---- */

typedef struct {
    const char *p;
    const char *end;
} jparse_t;

static int jp_char(jparse_t *j, char c)
{
    if (j->p >= j->end || *j->p != c) return -1;
    j->p++;
    return 0;
}

static int jp_string(jparse_t *j, char *out, size_t out_sz)
{
    if (jp_char(j, '"') != 0) return -1;
    size_t n = 0;
    while (j->p < j->end) {
        unsigned char c = (unsigned char)*j->p++;
        if (c == '"') {
            if (n >= out_sz) return -1;
            out[n] = '\0';
            return 0;
        }
        if (c < 0x20 || c >= 0x7f || c == '\\') return -1;
        if (n + 1 >= out_sz) return -1;
        out[n++] = (char)c;
    }
    return -1;
}

static int jp_uint(jparse_t *j, int *out)
{
    if (j->p >= j->end) return -1;
    if (*j->p == '0') {
        j->p++;
        if (j->p < j->end && *j->p >= '0' && *j->p <= '9') return -1;
        *out = 0;
        return 0;
    }
    if (*j->p < '1' || *j->p > '9') return -1;
    long v = 0;
    while (j->p < j->end && *j->p >= '0' && *j->p <= '9') {
        v = v * 10 + (*j->p - '0');
        if (v > INT_MAX) return -1;
        j->p++;
    }
    *out = (int)v;
    return 0;
}

static bool copy_str(char *dst, size_t dst_sz, const char *src)
{
    size_t l = strlen(src);
    if (l >= dst_sz) return false;
    memcpy(dst, src, l + 1);
    return true;
}

static const char *expected_target_triple(const char *arch)
{
    if (strcmp(arch, "x86_64") == 0) return "x86_64-unknown-none";
    if (strcmp(arch, "aarch64") == 0) return "aarch64-none-elf";
    return NULL;
}

static bool validate_iso_basic(const char *s)
{
    size_t l = strlen(s);
    if (l < 19 || l > 40) return false;
    static const char *pat = "dddd-dd-ddTdd:dd:dd";
    for (size_t i = 0; i < 19; i++) {
        char c = s[i];
        if (pat[i] == 'd') {
            if (c < '0' || c > '9') return false;
        } else if (c != pat[i]) {
            return false;
        }
    }
    for (size_t i = 19; i < l; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || c == '.' || c == ':' ||
              c == '+' || c == '-' || c == 'Z')) {
            return false;
        }
    }
    return true;
}

static int parse_target_entry(jparse_t *j, const char *profile_key,
                              const ospkg_ctx_t *ctx,
                              ospkg_release_target_t *selected, bool *have_selected,
                              bool *is_selected)
{
    *is_selected = false;
    if (jp_char(j, '{') != 0) return -1;
    if (j->p < j->end && *j->p == '}') return -1;

    char profile[64], target[64], arch[32], platform[32], abi[32];
    char recipes[64], sdk[80], index[300], index_sha[80];
    bool seen[9];
    memset(seen, 0, sizeof(seen));
    static const char *const keys[9] = {
        "profile", "target", "arch", "platform", "abi",
        "recipes_commit", "sdk_sha256", "index", "index_sha256"
    };

    for (;;) {
        char key[64];
        if (jp_string(j, key, sizeof(key)) != 0) return -1;
        if (jp_char(j, ':') != 0) return -1;
        int kidx = -1;
        for (int i = 0; i < 9; i++) {
            if (strcmp(key, keys[i]) == 0) { kidx = i; break; }
        }
        if (kidx < 0 || seen[kidx]) return -1;
        seen[kidx] = true;
        char *dst = NULL;
        size_t dsz = 0;
        switch (kidx) {
        case 0: dst = profile; dsz = sizeof(profile); break;
        case 1: dst = target; dsz = sizeof(target); break;
        case 2: dst = arch; dsz = sizeof(arch); break;
        case 3: dst = platform; dsz = sizeof(platform); break;
        case 4: dst = abi; dsz = sizeof(abi); break;
        case 5: dst = recipes; dsz = sizeof(recipes); break;
        case 6: dst = sdk; dsz = sizeof(sdk); break;
        case 7: dst = index; dsz = sizeof(index); break;
        default: dst = index_sha; dsz = sizeof(index_sha); break;
        }
        if (jp_string(j, dst, dsz) != 0) return -1;
        if (j->p < j->end && *j->p == ',') { j->p++; continue; }
        if (j->p < j->end && *j->p == '}') { j->p++; break; }
        return -1;
    }
    for (int i = 0; i < 9; i++) {
        if (!seen[i]) return -1;
    }

    if (strcmp(profile, profile_key) != 0) return -1;
    if (!ospkg_validate_target(profile)) return -1;
    if (strcmp(arch, "x86_64") != 0 && strcmp(arch, "aarch64") != 0) return -1;
    const char *want_target = expected_target_triple(arch);
    if (!want_target || strcmp(target, want_target) != 0) return -1;
    if (!validate_channel_like(platform) || !validate_channel_like(abi)) return -1;
    if (!is_lower_hex_n(recipes, 40)) return -1;
    if (!ospkg_validate_sha256(sdk)) return -1;
    char want_index[300];
    int n = snprintf(want_index, sizeof(want_index), "%s/%s/%s/INDEX.v2",
                     arch, platform, abi);
    if (n < 0 || (size_t)n >= sizeof(want_index)) return -1;
    if (strcmp(index, want_index) != 0) return -1;
    if (!ospkg_validate_sha256(index_sha)) return -1;

    if (strcmp(profile, ctx->target) == 0) {
        if (strcmp(arch, ctx->arch) != 0 || !ctx->has_platform ||
            strcmp(platform, ctx->platform) != 0 || strcmp(abi, ctx->abi) != 0) {
            return -1;
        }
        if (*have_selected) return -1;
        if (!copy_str(selected->profile, sizeof(selected->profile), profile) ||
            !copy_str(selected->target, sizeof(selected->target), target) ||
            !copy_str(selected->arch, sizeof(selected->arch), arch) ||
            !copy_str(selected->platform, sizeof(selected->platform), platform) ||
            !copy_str(selected->abi, sizeof(selected->abi), abi) ||
            !copy_str(selected->recipes_commit, sizeof(selected->recipes_commit), recipes) ||
            !copy_str(selected->sdk_sha256, sizeof(selected->sdk_sha256), sdk) ||
            !copy_str(selected->index, sizeof(selected->index), index) ||
            !copy_str(selected->index_sha256, sizeof(selected->index_sha256), index_sha)) {
            return -1;
        }
        *have_selected = true;
        *is_selected = true;
    }
    return 0;
}

static int parse_targets(jparse_t *j, const ospkg_ctx_t *ctx,
                         ospkg_release_target_t *selected, bool *have_selected)
{
    if (jp_char(j, '{') != 0) return -1;
    if (j->p < j->end && *j->p == '}') return -1;
    char profiles[16][64];
    size_t pcount = 0;
    for (;;) {
        char profile[64];
        if (jp_string(j, profile, sizeof(profile)) != 0) return -1;
        if (jp_char(j, ':') != 0) return -1;
        if (pcount >= 16) return -1;
        for (size_t i = 0; i < pcount; i++) {
            if (strcmp(profiles[i], profile) == 0) return -1;
        }
        copy_str(profiles[pcount++], sizeof(profiles[0]), profile);
        bool is_sel = false;
        if (parse_target_entry(j, profile, ctx, selected, have_selected, &is_sel) != 0) {
            return -1;
        }
        if (j->p < j->end && *j->p == ',') { j->p++; continue; }
        if (j->p < j->end && *j->p == '}') { j->p++; break; }
        return -1;
    }
    return 0;
}

static int parse_release_json_strict(const char *buf, size_t len,
                                     const ospkg_ctx_t *ctx,
                                     const char *expected_snapshot,
                                     ospkg_release_target_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!buf || len < 2 || len > OSPKG_RELEASE_MAX_BYTES) return -1;
    if (memchr(buf, '\0', len) != NULL || memchr(buf, '\r', len) != NULL) return -1;
    size_t json_len = len;
    if (buf[json_len - 1] == '\n') json_len--;
    if (json_len == 0) return -1;

    jparse_t j = { buf, buf + json_len };
    if (jp_char(&j, '{') != 0) return -1;
    if (j.p < j.end && *j.p == '}') return -1;

    bool seen[6];
    memset(seen, 0, sizeof(seen));
    static const char *const top_keys[6] = {
        "format", "channel", "snapshot", "sequence", "created_at", "targets"
    };
    bool have_selected = false;

    for (;;) {
        char key[64];
        if (jp_string(&j, key, sizeof(key)) != 0) return -1;
        if (jp_char(&j, ':') != 0) return -1;
        int kidx = -1;
        for (int i = 0; i < 6; i++) {
            if (strcmp(key, top_keys[i]) == 0) { kidx = i; break; }
        }
        if (kidx < 0 || seen[kidx]) return -1;
        seen[kidx] = true;
        if (kidx == 0) {
            int v = 0;
            if (jp_uint(&j, &v) != 0 || v != 2) return -1;
        } else if (kidx == 1) {
            char ch[32];
            if (jp_string(&j, ch, sizeof(ch)) != 0 || strcmp(ch, "snapshot") != 0) return -1;
        } else if (kidx == 2) {
            char snap[OSPKG_MAX_SNAPSHOT];
            if (jp_string(&j, snap, sizeof(snap)) != 0) return -1;
            if (!ospkg_validate_snapshot_id(snap)) return -1;
            if (starts_with_local_ci(snap)) return -1;
            if (!expected_snapshot || strcmp(snap, expected_snapshot) != 0) return -1;
        } else if (kidx == 3) {
            int v = 0;
            if (jp_uint(&j, &v) != 0 || v <= 0) return -1;
        } else if (kidx == 4) {
            char ts[48];
            if (jp_string(&j, ts, sizeof(ts)) != 0) return -1;
            if (!validate_iso_basic(ts)) return -1;
        } else {
            if (parse_targets(&j, ctx, out, &have_selected) != 0) return -1;
        }
        if (j.p < j.end && *j.p == ',') { j.p++; continue; }
        if (j.p < j.end && *j.p == '}') { j.p++; break; }
        return -1;
    }
    if (j.p != j.end) return -1;
    for (int i = 0; i < 6; i++) {
        if (!seen[i]) return -1;
    }
    if (!have_selected) return -1;
    return 0;
}

int ospkg_verify_release(const ospkg_ctx_t *ctx,
                          const ospkg_channel_current_t *current,
                          const char *release_buf, size_t release_len,
                          const char *sig_buf, size_t sig_len,
                          ospkg_release_target_t *out)
{
    if (!ctx || !current || !release_buf || !sig_buf || !out) return OSPKG_ERR_VERIFY;
    memset(out, 0, sizeof(*out));
    if (!ospkg_validate_snapshot_id(current->snapshot)) return OSPKG_ERR_VERIFY;

    if (release_len == 0 || release_len > OSPKG_RELEASE_MAX_BYTES) return OSPKG_ERR_VERIFY;
    if (!ospkg_validate_sha256(current->release_sha256)) return OSPKG_ERR_VERIFY;

    char actual_sha[OSPKG_MAX_SHA256];
    if (ospkg_sha256_buf(release_buf, release_len, actual_sha) != 0) {
        return OSPKG_ERR_VERIFY;
    }
    if (strcmp(actual_sha, current->release_sha256) != 0) return OSPKG_ERR_VERIFY;

    vline_t lines[8];
    size_t n = 0;
    if (split_lines_strict(sig_buf, sig_len, OSPKG_SIG_MAX_BYTES, lines, 8, &n) != 0) {
        return OSPKG_ERR_VERIFY;
    }
    if (n != 5 || !line_eq(&lines[0], "ospkg-sig-v2")) return OSPKG_ERR_VERIFY;
    if (field_eq(&lines[1], "alg", "ecdsa-p256-sha256") != 0) return OSPKG_ERR_VERIFY;
    char f_key_id[64], f_r[80], f_s[80];
    if (field_copy(&lines[2], "key_id", f_key_id, sizeof(f_key_id)) != 0 ||
        field_copy(&lines[3], "r", f_r, sizeof(f_r)) != 0 ||
        field_copy(&lines[4], "s", f_s, sizeof(f_s)) != 0) {
        return OSPKG_ERR_VERIFY;
    }
    if (!validate_key_id(f_key_id)) return OSPKG_ERR_VERIFY;
    if (!is_lower_hex_n(f_r, 64) || !is_lower_hex_n(f_s, 64)) return OSPKG_ERR_VERIFY;
    const ospkg_trust_key_t *key = trust_find(f_key_id);
    if (!key || !validate_channel_name(key->channel)) return OSPKG_ERR_VERIFY;

    size_t dlen = strlen(OSPKG_RELEASE_DOMAIN);
    char *msg = (char *)malloc(dlen + release_len);
    if (!msg) return OSPKG_ERR_IO;
    memcpy(msg, OSPKG_RELEASE_DOMAIN, dlen);
    memcpy(msg + dlen, release_buf, release_len);
    int vrc = ospkg_verify_ecdsa_sha256(key->public_key, f_r, f_s, msg, dlen + release_len);
    free(msg);
    if (vrc != OSPKG_OK) return OSPKG_ERR_VERIFY;

    if (parse_release_json_strict(release_buf, release_len, ctx,
                                  current->snapshot, out) != 0) {
        memset(out, 0, sizeof(*out));
        return OSPKG_ERR_VERIFY;
    }
    return OSPKG_OK;
}

#include "ospkg.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define OSPKG_REPO_CONF_PATH "/etc/ospkg/repo.conf"
#define OSPKG_REPO_CONF_MAX_BYTES 8192U
#define OSPKG_SIGNED_STATE_MAX_BYTES 4096U
#define OSPKG_SIGNED_CURRENT_MAX_BYTES 4096U
#define OSPKG_SIGNED_SIG_MAX_BYTES 4096U
#define OSPKG_SIGNED_RELEASE_MAX_BYTES (64U * 1024U)

typedef struct {
    int sequence;
    char channel[16];
    char arch[OSPKG_MAX_ARCH];
    char platform[OSPKG_MAX_PLATFORM];
    char abi[OSPKG_MAX_ABI];
    char snapshot[OSPKG_MAX_SNAPSHOT];
    char release_sha256[OSPKG_MAX_SHA256];
    char index_sha256[OSPKG_MAX_SHA256];
} signed_state_t;

typedef struct {
    const char *ptr;
    size_t len;
} sline_t;

bool ospkg_is_valid_repo_url(const char *u)
{
    if (!u) return false;
    size_t l = strlen(u);
    if (l == 0 || l >= OSPKG_MAX_URL) return false;
    bool ok = false;
    if (strncmp(u, "http://", 7) == 0 && l > 7) ok = true;
    if (strncmp(u, "https://", 8) == 0 && l > 8) ok = true;
#ifdef OS01_HOST_TEST
    if (strncmp(u, "file://", 7) == 0 && l > 7) ok = true;
#endif
    if (!ok) return false;
    for (size_t i = 0; i < l; i++) {
        unsigned char c = (unsigned char)u[i];
        if (c <= 0x20 || c >= 0x7f) return false;
        if (strchr(";|&$`\"'\\<>()!*?[]{}~", (int)c) != NULL) return false;
    }
    return true;
}

static int parse_repo_conf_buf(const char *buf, size_t len,
                               char *out_url, size_t url_sz,
                               char *out_channel, size_t channel_sz)
{
    if (!buf || !out_url || !out_channel || url_sz == 0 || channel_sz == 0) return -1;
    if (len == 0 || len > OSPKG_REPO_CONF_MAX_BYTES) return -1;
    if (memchr(buf, '\0', len) != NULL) return -1;
    bool have_url = false;
    bool have_channel = false;
    size_t pos = 0;
    while (pos < len) {
        const char *nl = (const char *)memchr(buf + pos, '\n', len - pos);
        size_t l = nl ? (size_t)(nl - (buf + pos)) : (len - pos);
        if (l > 0 && buf[pos + l - 1] == '\r') return -1;
        if (l == 0 || buf[pos] == '#') {
            pos += l + (nl ? 1 : 0);
            continue;
        }
        if (l >= OSPKG_MAX_URL + 32) return -1;
        char line[OSPKG_MAX_URL + 32];
        memcpy(line, buf + pos, l);
        line[l] = '\0';
        char *eq = strchr(line, '=');
        if (!eq || eq == line || eq[1] == '\0') return -1;
        *eq = '\0';
        const char *key = line;
        const char *val = eq + 1;
        if (strcmp(key, "url") == 0) {
            if (have_url) return -1;
            if (!ospkg_is_valid_repo_url(val)) return -1;
            size_t vl = strlen(val);
            while (vl > 7 && val[vl - 1] == '/') vl--;
            if (vl >= url_sz) return -1;
            memcpy(out_url, val, vl);
            out_url[vl] = '\0';
            have_url = true;
        } else if (strcmp(key, "channel") == 0) {
            if (have_channel) return -1;
            if (strcmp(val, "testing") != 0 && strcmp(val, "stable") != 0) return -1;
            if (strlen(val) >= channel_sz) return -1;
            snprintf(out_channel, channel_sz, "%s", val);
            have_channel = true;
        } else {
            return -1;
        }
        pos += l + (nl ? 1 : 0);
    }
    return (have_url && have_channel) ? 0 : -1;
}

static int resolve_repo_conf_path(const ospkg_ctx_t *ctx, char *out, size_t out_sz)
{
    if (!ctx || !out || out_sz == 0) return -1;
    struct stat st;
    if (ctx->repo_conf_override[0]) {
        int n = snprintf(out, out_sz, "%s", ctx->repo_conf_override);
        if (n < 0 || (size_t)n >= out_sz) return -1;
        return (stat(out, &st) == 0 && S_ISREG(st.st_mode)) ? 0 : -1;
    }
    if (ospkg_join_root(ctx, OSPKG_REPO_CONF_PATH, out, out_sz) != 0) {
        return -1;
    }
    if (stat(out, &st) == 0 && S_ISREG(st.st_mode)) {
        return 0;
    }
#ifndef OS01_HOST_TEST
    if (ctx->root[0] && stat(OSPKG_REPO_CONF_PATH, &st) == 0 && S_ISREG(st.st_mode)) {
        int n = snprintf(out, out_sz, "%s", OSPKG_REPO_CONF_PATH);
        if (n < 0 || (size_t)n >= out_sz) return -1;
        return 0;
    }
#endif
    return -1;
}

int ospkg_repo_conf_exists(const ospkg_ctx_t *ctx)
{
    char path[OSPKG_MAX_PATH];
    return resolve_repo_conf_path(ctx, path, sizeof(path)) == 0 ? 1 : 0;
}

int ospkg_load_repo_conf(const ospkg_ctx_t *ctx, char *out_url, size_t url_sz,
                          char *out_channel, size_t channel_sz)
{
    if (!ctx || !out_url || !out_channel || url_sz == 0 || channel_sz == 0) return -1;
    out_url[0] = '\0';
    out_channel[0] = '\0';
    char path[OSPKG_MAX_PATH];
    if (resolve_repo_conf_path(ctx, path, sizeof(path)) != 0) return -1;
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(path, OSPKG_REPO_CONF_MAX_BYTES, &buf, &len) != 0) return -1;
    int rc = parse_repo_conf_buf(buf, len, out_url, url_sz, out_channel, channel_sz);
    free(buf);
    return rc;
}

static bool valid_snapshot(const char *s)
{
    return ospkg_validate_snapshot_id(s);
}

static int parse_positive_int(const char *s, int *out)
{
    if (!s || !s[0]) return -1;
    if (s[0] < '1' || s[0] > '9') return -1;
    long v = 0;
    for (size_t i = 0; s[i]; i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        v = v * 10 + (s[i] - '0');
        if (v > 2147483647L) return -1;
    }
    if (v <= 0) return -1;
    *out = (int)v;
    return 0;
}

static bool sline_eq(const sline_t *ln, const char *lit)
{
    size_t l = strlen(lit);
    return ln->len == l && memcmp(ln->ptr, lit, l) == 0;
}

static int sfield(const sline_t *ln, const char *key, char *out, size_t out_sz)
{
    size_t kl = strlen(key);
    if (ln->len <= kl || memcmp(ln->ptr, key, kl) != 0 || ln->ptr[kl] != '=') return -1;
    const char *v = ln->ptr + kl + 1;
    size_t vl = ln->len - kl - 1;
    if (vl == 0 || vl >= out_sz) return -1;
    memcpy(out, v, vl);
    out[vl] = '\0';
    return 0;
}

static int split_state_lines(const char *buf, size_t len, sline_t *lines, size_t max_lines,
                             size_t *out_count)
{
    if (!buf || len == 0 || len > OSPKG_SIGNED_STATE_MAX_BYTES) return -1;
    if (memchr(buf, '\0', len) || memchr(buf, '\r', len)) return -1;
    if (buf[len - 1] != '\n') return -1;
    size_t count = 0, pos = 0;
    while (pos < len) {
        const char *nl = (const char *)memchr(buf + pos, '\n', len - pos);
        if (!nl) return -1;
        size_t l = (size_t)(nl - (buf + pos));
        if (l == 0 || count >= max_lines) return -1;
        lines[count].ptr = buf + pos;
        lines[count].len = l;
        count++;
        pos += l + 1;
    }
    *out_count = count;
    return 0;
}

static int parse_state_buf(const char *buf, size_t len, signed_state_t *st)
{
    memset(st, 0, sizeof(*st));
    sline_t lines[16];
    size_t n = 0;
    if (split_state_lines(buf, len, lines, 16, &n) != 0) return -1;
    if (n != 10) return -1;
    if (!sline_eq(&lines[0], "ospkg-signed-state-v2")) return -1;
    if (sline_eq(&lines[1], "format=2") == 0) return -1;
    char seq[16];
    if (sfield(&lines[2], "channel", st->channel, sizeof(st->channel)) != 0 ||
        sfield(&lines[3], "arch", st->arch, sizeof(st->arch)) != 0 ||
        sfield(&lines[4], "platform", st->platform, sizeof(st->platform)) != 0 ||
        sfield(&lines[5], "abi", st->abi, sizeof(st->abi)) != 0 ||
        sfield(&lines[6], "sequence", seq, sizeof(seq)) != 0 ||
        sfield(&lines[7], "snapshot", st->snapshot, sizeof(st->snapshot)) != 0 ||
        sfield(&lines[8], "release_sha256", st->release_sha256, sizeof(st->release_sha256)) != 0 ||
        sfield(&lines[9], "index_sha256", st->index_sha256, sizeof(st->index_sha256)) != 0) {
        return -1;
    }
    if (strcmp(st->channel, "testing") != 0 && strcmp(st->channel, "stable") != 0) return -1;
    if (!ospkg_validate_arch(st->arch) || strcmp(st->arch, "any") == 0) return -1;
    if (!ospkg_validate_platform(st->platform) || strcmp(st->platform, "any") == 0) return -1;
    if (!ospkg_validate_abi(st->abi)) return -1;
    if (parse_positive_int(seq, &st->sequence) != 0) return -1;
    if (!valid_snapshot(st->snapshot)) return -1;
    if (!ospkg_validate_sha256(st->release_sha256)) return -1;
    if (!ospkg_validate_sha256(st->index_sha256)) return -1;
    return 0;
}

static int build_state_path(const char *cache_dir, const char *channel,
                            const ospkg_ctx_t *ctx, char *out, size_t out_sz)
{
    int n = snprintf(out, out_sz, "%s/signed-%s-%s-%s-%s.state",
                     cache_dir, channel, ctx->arch, ospkg_channel_platform(ctx), ctx->abi);
    return (n < 0 || (size_t)n >= out_sz) ? -1 : 0;
}

static int build_gen_path(const char *cache_dir, const char *channel,
                          const ospkg_ctx_t *ctx, int sequence, const char *snapshot,
                          char *out, size_t out_sz)
{
    int n = snprintf(out, out_sz, "%s/signed-gen-%s-%s-%s-%s-%d-%s",
                     cache_dir, channel, ctx->arch, ospkg_channel_platform(ctx), ctx->abi,
                     sequence, snapshot);
    return (n < 0 || (size_t)n >= out_sz) ? -1 : 0;
}

static int build_tmp_path(const char *cache_dir, const char *tag, char *out, size_t out_sz)
{
    int n = snprintf(out, out_sz, "%s/.signed-%s.%ld.tmp", cache_dir, tag, (long)getpid());
    return (n < 0 || (size_t)n >= out_sz) ? -1 : 0;
}

static int load_state_file(const char *state_path, const char *channel,
                           const ospkg_ctx_t *ctx, bool *exists, signed_state_t *st)
{
    *exists = false;
    struct stat sb;
    if (stat(state_path, &sb) != 0) {
        if (errno == ENOENT) return OSPKG_OK;
        return OSPKG_ERR_IO;
    }
    if (!S_ISREG(sb.st_mode)) return OSPKG_ERR_VERIFY;
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(state_path, OSPKG_SIGNED_STATE_MAX_BYTES, &buf, &len) != 0) {
        return OSPKG_ERR_IO;
    }
    int rc = parse_state_buf(buf, len, st);
    free(buf);
    if (rc != 0) return OSPKG_ERR_VERIFY;
    if (strcmp(st->channel, channel) != 0 ||
        strcmp(st->arch, ctx->arch) != 0 ||
        strcmp(st->platform, ospkg_channel_platform(ctx)) != 0 ||
        strcmp(st->abi, ctx->abi) != 0) {
        return OSPKG_ERR_VERIFY;
    }
    *exists = true;
    return OSPKG_OK;
}

static int fetch_file_mem(const char *url, const char *tmp_path, size_t max_bytes,
                          char **out_buf, size_t *out_len)
{
    *out_buf = NULL;
    *out_len = 0;
    (void)unlink(tmp_path);
    int rc = ospkg_fetch_url(url, tmp_path, (uint64_t)max_bytes);
    if (rc != OSPKG_OK) {
        (void)unlink(tmp_path);
        return rc;
    }
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(tmp_path, max_bytes, &buf, &len) != 0) {
        (void)unlink(tmp_path);
        return OSPKG_ERR_IO;
    }
    (void)unlink(tmp_path);
    *out_buf = buf;
    *out_len = len;
    return OSPKG_OK;
}

static int write_gen_file(const char *dir, const char *name,
                          const char *data, size_t len)
{
    char path[OSPKG_MAX_PATH];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, name);
    if (n < 0 || (size_t)n >= sizeof(path)) return -1;
    return ospkg_write_file_atomic(path, data, len, 0644);
}

int ospkg_update_signed_repo(const ospkg_ctx_t *ctx)
{
    if (!ctx) return OSPKG_ERR_IO;
    if (!ctx->has_platform || !ctx->platform[0] || !ctx->arch[0] || !ctx->target[0]) {
        fprintf(stderr, "ospkg: signed repository requires a known platform\n");
        return OSPKG_ERR_VERIFY;
    }
    char url[OSPKG_MAX_URL];
    char channel[16];
    if (ospkg_load_repo_conf(ctx, url, sizeof(url), channel, sizeof(channel)) != 0) {
        fprintf(stderr, "ospkg: invalid /etc/ospkg/repo.conf\n");
        return OSPKG_ERR_IO;
    }
    char cache_dir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "cache", cache_dir, sizeof(cache_dir)) != 0 ||
        ospkg_mkdir_p(cache_dir, 0755) != 0) {
        return OSPKG_ERR_IO;
    }
    char state_path[OSPKG_MAX_PATH];
    if (build_state_path(cache_dir, channel, ctx, state_path, sizeof(state_path)) != 0) {
        return OSPKG_ERR_IO;
    }
    signed_state_t old_st;
    bool have_old = false;
    int rc = load_state_file(state_path, channel, ctx, &have_old, &old_st);
    if (rc != OSPKG_OK) {
        fprintf(stderr, "ospkg: cached signed index state is invalid\n");
        return rc;
    }

    char tmp_cur[OSPKG_MAX_PATH], tmp_rel[OSPKG_MAX_PATH];
    char tmp_sig[OSPKG_MAX_PATH], tmp_idx[OSPKG_MAX_PATH];
    if (build_tmp_path(cache_dir, "current", tmp_cur, sizeof(tmp_cur)) != 0 ||
        build_tmp_path(cache_dir, "release", tmp_rel, sizeof(tmp_rel)) != 0 ||
        build_tmp_path(cache_dir, "sig", tmp_sig, sizeof(tmp_sig)) != 0 ||
        build_tmp_path(cache_dir, "index", tmp_idx, sizeof(tmp_idx)) != 0) {
        return OSPKG_ERR_IO;
    }

    char urlbuf[OSPKG_MAX_URL + OSPKG_MAX_PATH + 256];
    char *cur_buf = NULL, *rel_buf = NULL, *sig_buf = NULL, *idx_buf = NULL;
    size_t cur_len = 0, rel_len = 0, sig_len = 0, idx_len = 0;
    char gen_final[OSPKG_MAX_PATH], gen_tmp[OSPKG_MAX_PATH], gen_tmp_suffix[64];
    gen_final[0] = '\0';
    gen_tmp[0] = '\0';
    bool gen_created = false;
    bool state_written = false;
    ospkg_channel_current_t cur;
    memset(&cur, 0, sizeof(cur));
    ospkg_release_target_t target;
    memset(&target, 0, sizeof(target));

    int n = snprintf(urlbuf, sizeof(urlbuf), "%s/channels/%s/%s/%s/%s/current",
                     url, channel, ctx->arch, ospkg_channel_platform(ctx), ctx->abi);
    if (n < 0 || (size_t)n >= sizeof(urlbuf)) {
        rc = OSPKG_ERR_IO;
        goto cleanup;
    }
    ospkg_progress_download_begin("fetching channel pointer", 0);
    rc = fetch_file_mem(urlbuf, tmp_cur, OSPKG_SIGNED_CURRENT_MAX_BYTES, &cur_buf, &cur_len);
    if (rc != OSPKG_OK) {
        ospkg_progress_clear();
        fprintf(stderr, "ospkg: failed to fetch signed channel pointer\n");
        goto cleanup;
    }
    ospkg_progress_stage("verifying channel pointer");
    if (ospkg_parse_verify_current(ctx, channel, cur_buf, cur_len, &cur) != OSPKG_OK) {
        ospkg_progress_clear();
        fprintf(stderr, "ospkg: signed channel pointer failed verification\n");
        rc = OSPKG_ERR_VERIFY;
        goto cleanup;
    }
    if (have_old) {
        if (cur.sequence < old_st.sequence) {
            ospkg_progress_clear();
            fprintf(stderr, "ospkg: refusing channel sequence rollback (%d < %d)\n",
                    cur.sequence, old_st.sequence);
            rc = OSPKG_ERR_VERIFY;
            goto cleanup;
        }
        if (cur.sequence == old_st.sequence &&
            (strcmp(cur.snapshot, old_st.snapshot) != 0 ||
             strcmp(cur.release_sha256, old_st.release_sha256) != 0)) {
            ospkg_progress_clear();
            fprintf(stderr, "ospkg: refusing channel sequence %d with different payload\n",
                    cur.sequence);
            rc = OSPKG_ERR_VERIFY;
            goto cleanup;
        }
    }

    n = snprintf(urlbuf, sizeof(urlbuf), "%s/snapshots/%s/release.json",
                 url, cur.snapshot);
    if (n < 0 || (size_t)n >= sizeof(urlbuf)) {
        rc = OSPKG_ERR_IO;
        goto cleanup;
    }
    ospkg_progress_download_begin("fetching release metadata", 0);
    rc = fetch_file_mem(urlbuf, tmp_rel, OSPKG_SIGNED_RELEASE_MAX_BYTES, &rel_buf, &rel_len);
    if (rc != OSPKG_OK) {
        ospkg_progress_clear();
        fprintf(stderr, "ospkg: failed to fetch release.json\n");
        goto cleanup;
    }
    ospkg_progress_stage("verifying release metadata");
    char actual_sha[OSPKG_MAX_SHA256];
    if (ospkg_sha256_buf(rel_buf, rel_len, actual_sha) != 0 ||
        strcmp(actual_sha, cur.release_sha256) != 0) {
        ospkg_progress_clear();
        fprintf(stderr, "ospkg: release.json digest mismatch\n");
        rc = OSPKG_ERR_VERIFY;
        goto cleanup;
    }

    n = snprintf(urlbuf, sizeof(urlbuf), "%s/snapshots/%s/release.sig",
                 url, cur.snapshot);
    if (n < 0 || (size_t)n >= sizeof(urlbuf)) {
        rc = OSPKG_ERR_IO;
        goto cleanup;
    }
    ospkg_progress_download_begin("fetching release signature", 0);
    rc = fetch_file_mem(urlbuf, tmp_sig, OSPKG_SIGNED_SIG_MAX_BYTES, &sig_buf, &sig_len);
    if (rc != OSPKG_OK) {
        ospkg_progress_clear();
        fprintf(stderr, "ospkg: failed to fetch release.sig\n");
        goto cleanup;
    }
    ospkg_progress_stage("verifying release signature");
    if (ospkg_verify_release(ctx, &cur, rel_buf, rel_len, sig_buf, sig_len, &target) != OSPKG_OK) {
        ospkg_progress_clear();
        fprintf(stderr, "ospkg: release signature or metadata verification failed\n");
        rc = OSPKG_ERR_VERIFY;
        goto cleanup;
    }

    n = snprintf(urlbuf, sizeof(urlbuf), "%s/snapshots/%s/%s",
                 url, cur.snapshot, target.index);
    if (n < 0 || (size_t)n >= sizeof(urlbuf)) {
        rc = OSPKG_ERR_IO;
        goto cleanup;
    }
    ospkg_progress_download_begin("fetching signed index", 0);
    rc = fetch_file_mem(urlbuf, tmp_idx, OSPKG_INDEX_MAX_BYTES, &idx_buf, &idx_len);
    if (rc != OSPKG_OK) {
        ospkg_progress_clear();
        fprintf(stderr, "ospkg: failed to fetch INDEX.v2\n");
        goto cleanup;
    }
    ospkg_progress_stage("verifying signed index");
    if (ospkg_sha256_buf(idx_buf, idx_len, actual_sha) != 0 ||
        strcmp(actual_sha, target.index_sha256) != 0) {
        ospkg_progress_clear();
        fprintf(stderr, "ospkg: INDEX.v2 digest mismatch\n");
        rc = OSPKG_ERR_VERIFY;
        goto cleanup;
    }
    ospkg_index_t idx;
    if (ospkg_parse_index_v2_signed_buf(idx_buf, idx_len, ctx, cur.snapshot, &idx) != 0) {
        ospkg_progress_clear();
        fprintf(stderr, "ospkg: signed INDEX.v2 failed validation\n");
        rc = OSPKG_ERR_VERIFY;
        goto cleanup;
    }
    ospkg_index_free(&idx);

    if (build_gen_path(cache_dir, channel, ctx, cur.sequence, cur.snapshot,
                       gen_final, sizeof(gen_final)) != 0) {
        rc = OSPKG_ERR_IO;
        goto cleanup;
    }
    n = snprintf(gen_tmp_suffix, sizeof(gen_tmp_suffix), ".tmp.%ld", (long)getpid());
    if (n < 0 || (size_t)n >= sizeof(gen_tmp_suffix)) {
        rc = OSPKG_ERR_IO;
        goto cleanup;
    }
    n = snprintf(gen_tmp, sizeof(gen_tmp), "%s%s", gen_final, gen_tmp_suffix);
    if (n < 0 || (size_t)n >= sizeof(gen_tmp)) {
        rc = OSPKG_ERR_IO;
        goto cleanup;
    }
    (void)ospkg_rm_rf(gen_tmp);
    if (ospkg_mkdir_p(gen_tmp, 0755) != 0) {
        rc = OSPKG_ERR_IO;
        goto cleanup;
    }
    if (write_gen_file(gen_tmp, "current", cur_buf, cur_len) != 0 ||
        write_gen_file(gen_tmp, "release.json", rel_buf, rel_len) != 0 ||
        write_gen_file(gen_tmp, "release.sig", sig_buf, sig_len) != 0 ||
        write_gen_file(gen_tmp, "INDEX.v2", idx_buf, idx_len) != 0) {
        fprintf(stderr, "ospkg: failed to write signed index generation\n");
        rc = OSPKG_ERR_IO;
        goto cleanup;
    }
    struct stat gst;
    if (stat(gen_final, &gst) != 0) {
        if (rename(gen_tmp, gen_final) != 0) {
            rc = OSPKG_ERR_IO;
            goto cleanup;
        }
        (void)ospkg_fsync_dir_of(gen_final);
        gen_created = true;
    } else {
        if (!S_ISDIR(gst.st_mode)) {
            rc = OSPKG_ERR_IO;
            goto cleanup;
        }
        if (write_gen_file(gen_final, "current", cur_buf, cur_len) != 0 ||
            write_gen_file(gen_final, "release.json", rel_buf, rel_len) != 0 ||
            write_gen_file(gen_final, "release.sig", sig_buf, sig_len) != 0 ||
            write_gen_file(gen_final, "INDEX.v2", idx_buf, idx_len) != 0) {
            rc = OSPKG_ERR_IO;
            goto cleanup;
        }
        (void)ospkg_rm_rf(gen_tmp);
    }

    char state_text[1024];
    int sl = snprintf(state_text, sizeof(state_text),
                      "ospkg-signed-state-v2\n"
                      "format=2\n"
                      "channel=%s\n"
                      "arch=%s\n"
                      "platform=%s\n"
                      "abi=%s\n"
                      "sequence=%d\n"
                      "snapshot=%s\n"
                      "release_sha256=%s\n"
                      "index_sha256=%s\n",
                      cur.channel, cur.arch, cur.platform, cur.abi,
                      cur.sequence, cur.snapshot, cur.release_sha256,
                      target.index_sha256);
    if (sl < 0 || (size_t)sl >= sizeof(state_text)) {
        rc = OSPKG_ERR_IO;
        goto cleanup;
    }
    if (ospkg_write_file_atomic(state_path, state_text, (size_t)sl, 0644) != 0) {
        fprintf(stderr, "ospkg: failed to commit signed index state\n");
        rc = OSPKG_ERR_IO;
        goto cleanup;
    }
    state_written = true;
    rc = OSPKG_OK;

cleanup:
    ospkg_progress_clear();
    if (!state_written) {
        if (gen_tmp[0]) (void)ospkg_rm_rf(gen_tmp);
        if (gen_created && gen_final[0]) {
            bool is_old_gen = false;
            if (have_old) {
                char old_gen[OSPKG_MAX_PATH];
                if (build_gen_path(cache_dir, channel, ctx, old_st.sequence,
                                   old_st.snapshot, old_gen, sizeof(old_gen)) == 0 &&
                    strcmp(old_gen, gen_final) == 0) {
                    is_old_gen = true;
                }
            }
            if (!is_old_gen) (void)ospkg_rm_rf(gen_final);
        }
    }
    (void)unlink(tmp_cur);
    (void)unlink(tmp_rel);
    (void)unlink(tmp_sig);
    (void)unlink(tmp_idx);
    free(cur_buf);
    free(rel_buf);
    free(sig_buf);
    free(idx_buf);
    return rc;
}

int ospkg_load_signed_index(const ospkg_ctx_t *ctx, const char *channel,
                             ospkg_index_t *out)
{
    if (!ctx || !channel || !out) return OSPKG_ERR_IO;
    memset(out, 0, sizeof(*out));
    if (strcmp(channel, "testing") != 0 && strcmp(channel, "stable") != 0) {
        return OSPKG_ERR_VERIFY;
    }
    if (!ctx->has_platform || !ctx->platform[0] || !ctx->arch[0] || !ctx->target[0]) {
        return OSPKG_ERR_VERIFY;
    }
    char cache_dir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "cache", cache_dir, sizeof(cache_dir)) != 0) {
        return OSPKG_ERR_IO;
    }
    char state_path[OSPKG_MAX_PATH];
    if (build_state_path(cache_dir, channel, ctx, state_path, sizeof(state_path)) != 0) {
        return OSPKG_ERR_IO;
    }
    signed_state_t st;
    bool exists = false;
    int rc = load_state_file(state_path, channel, ctx, &exists, &st);
    if (rc != OSPKG_OK) return rc;
    if (!exists) return OSPKG_ERR_IO;

    char gen_dir[OSPKG_MAX_PATH];
    if (build_gen_path(cache_dir, channel, ctx, st.sequence, st.snapshot,
                       gen_dir, sizeof(gen_dir)) != 0) {
        return OSPKG_ERR_IO;
    }
    char *cur_buf = NULL, *rel_buf = NULL, *sig_buf = NULL, *idx_buf = NULL;
    size_t cur_len = 0, rel_len = 0, sig_len = 0, idx_len = 0;
    rc = OSPKG_ERR_IO;

    char p[OSPKG_MAX_PATH];
    int n = snprintf(p, sizeof(p), "%s/current", gen_dir);
    if (n < 0 || (size_t)n >= sizeof(p) ||
        ospkg_read_file_all(p, OSPKG_SIGNED_CURRENT_MAX_BYTES, &cur_buf, &cur_len) != 0) {
        goto fail;
    }
    n = snprintf(p, sizeof(p), "%s/release.json", gen_dir);
    if (n < 0 || (size_t)n >= sizeof(p) ||
        ospkg_read_file_all(p, OSPKG_SIGNED_RELEASE_MAX_BYTES, &rel_buf, &rel_len) != 0) {
        goto fail;
    }
    n = snprintf(p, sizeof(p), "%s/release.sig", gen_dir);
    if (n < 0 || (size_t)n >= sizeof(p) ||
        ospkg_read_file_all(p, OSPKG_SIGNED_SIG_MAX_BYTES, &sig_buf, &sig_len) != 0) {
        goto fail;
    }
    n = snprintf(p, sizeof(p), "%s/INDEX.v2", gen_dir);
    if (n < 0 || (size_t)n >= sizeof(p) ||
        ospkg_read_file_all(p, OSPKG_INDEX_MAX_BYTES, &idx_buf, &idx_len) != 0) {
        goto fail;
    }

    ospkg_channel_current_t cur;
    if (ospkg_parse_verify_current(ctx, channel, cur_buf, cur_len, &cur) != OSPKG_OK) {
        rc = OSPKG_ERR_VERIFY;
        goto fail;
    }
    if (cur.sequence != st.sequence ||
        strcmp(cur.channel, st.channel) != 0 ||
        strcmp(cur.arch, st.arch) != 0 ||
        strcmp(cur.platform, st.platform) != 0 ||
        strcmp(cur.abi, st.abi) != 0 ||
        strcmp(cur.snapshot, st.snapshot) != 0 ||
        strcmp(cur.release_sha256, st.release_sha256) != 0) {
        rc = OSPKG_ERR_VERIFY;
        goto fail;
    }
    char sha[OSPKG_MAX_SHA256];
    if (ospkg_sha256_buf(rel_buf, rel_len, sha) != 0 ||
        strcmp(sha, cur.release_sha256) != 0) {
        rc = OSPKG_ERR_VERIFY;
        goto fail;
    }
    ospkg_release_target_t target;
    if (ospkg_verify_release(ctx, &cur, rel_buf, rel_len, sig_buf, sig_len, &target) != OSPKG_OK) {
        rc = OSPKG_ERR_VERIFY;
        goto fail;
    }
    if (strcmp(target.index_sha256, st.index_sha256) != 0) {
        rc = OSPKG_ERR_VERIFY;
        goto fail;
    }
    if (ospkg_sha256_buf(idx_buf, idx_len, sha) != 0 ||
        strcmp(sha, target.index_sha256) != 0) {
        rc = OSPKG_ERR_VERIFY;
        goto fail;
    }
    if (ospkg_parse_index_v2_signed_buf(idx_buf, idx_len, ctx, st.snapshot, out) != 0) {
        rc = OSPKG_ERR_VERIFY;
        goto fail;
    }
    rc = OSPKG_OK;

fail:
    free(cur_buf);
    free(rel_buf);
    free(sig_buf);
    free(idx_buf);
    return rc;
}

int ospkg_fetch_dev_index(const ospkg_ctx_t *ctx, ospkg_index_t *out)
{
    if (!ctx || !out || !ctx->dev_repo_mode || !ctx->dev_repo_url[0]) {
        return OSPKG_ERR_IO;
    }
    const char *chan_plat = ospkg_channel_platform(ctx);
    char url[OSPKG_MAX_URL + 160];
    int n = snprintf(url, sizeof(url), "%s/dev/%s/%s/%s/INDEX.v2",
                     ctx->dev_repo_url, ctx->arch, chan_plat, ctx->abi);
    if (n < 0 || (size_t)n >= sizeof(url)) {
        return OSPKG_ERR_IO;
    }
    char *buf = NULL;
    size_t len = 0;
    ospkg_progress_stage("fetching dev-repo index");
    int rc = ospkg_fetch_url_mem(url, OSPKG_INDEX_MAX_BYTES, &buf, &len);
    if (rc != OSPKG_OK) {
        ospkg_progress_clear();
        fprintf(stderr, "ospkg: failed to fetch dev-repo index %s\n", url);
        return rc;
    }
    ospkg_progress_stage("verifying dev-repo index");
    if (ospkg_parse_index_v2_buf(buf, len, ctx->arch, chan_plat,
                                 ctx->abi, ctx->target, out) != 0) {
        ospkg_progress_clear();
        free(buf);
        fprintf(stderr, "ospkg: dev-repo INDEX.v2 failed validation\n");
        return OSPKG_ERR_VERIFY;
    }
    free(buf);
    return OSPKG_OK;
}

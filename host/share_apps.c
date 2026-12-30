/* SPDX-License-Identifier: GPL-2.0-or-later */
#if !defined(__APPLE__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "share_apps.h"
#include "share_windows.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#define SA_MTIME_SEC(st) ((int64_t)(st)->st_mtimespec.tv_sec)
#else
#define SA_MTIME_SEC(st) ((int64_t)(st)->st_mtim.tv_sec)
#endif

#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif

static pthread_mutex_t apps_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_apps_root[PATH_MAX];
static char g_appdata_root[PATH_MAX];
static _Atomic int g_appdata_busy;

void hv_share_apps_set_roots(const char *apps_dir, const char *appdata_dir) {
    char resolved_apps[PATH_MAX];
    char resolved_data[PATH_MAX];
    resolved_apps[0] = '\0';
    resolved_data[0] = '\0';
    if (apps_dir && apps_dir[0]) {
        if (!realpath(apps_dir, resolved_apps)) resolved_apps[0] = '\0';
    }
    if (appdata_dir && appdata_dir[0]) {
        if (!realpath(appdata_dir, resolved_data)) resolved_data[0] = '\0';
    }
    pthread_mutex_lock(&apps_mu);
    snprintf(g_apps_root, sizeof g_apps_root, "%s", resolved_apps);
    snprintf(g_appdata_root, sizeof g_appdata_root, "%s", resolved_data);
    pthread_mutex_unlock(&apps_mu);
}

void hv_share_apps_set_appdata_busy(int busy) {
    atomic_store_explicit(&g_appdata_busy, busy ? 1 : 0, memory_order_release);
}

int hv_share_apps_is_appdata_busy(void) {
    return atomic_load_explicit(&g_appdata_busy, memory_order_acquire) != 0;
}

static int copy_roots(char *apps_out, size_t apps_cap, char *data_out, size_t data_cap) {
    pthread_mutex_lock(&apps_mu);
    if (apps_out && apps_cap) snprintf(apps_out, apps_cap, "%s", g_apps_root);
    if (data_out && data_cap) snprintf(data_out, data_cap, "%s", g_appdata_root);
    pthread_mutex_unlock(&apps_mu);
    return 0;
}

/* ---- growable text buffer ---- */

typedef struct Buf {
    char *s;
    size_t len;
    size_t cap;
    int failed;
} Buf;

static void buf_add(Buf *b, const void *p, size_t n) {
    if (b->failed || n == 0) return;
    if (n > (size_t)-1 - b->len - 1) {
        b->failed = 1;
        return;
    }
    if (b->len + n + 1 > b->cap) {
        size_t ncap = b->cap ? b->cap : 1024u;
        while (ncap < b->len + n + 1) {
            if (ncap > (size_t)1u << 26) {
                b->failed = 1;
                return;
            }
            ncap *= 2;
        }
        char *next = realloc(b->s, ncap);
        if (!next) {
            b->failed = 1;
            return;
        }
        b->s = next;
        b->cap = ncap;
    }
    memcpy(b->s + b->len, p, n);
    b->len += n;
    b->s[b->len] = '\0';
}

static void buf_adds(Buf *b, const char *s) {
    if (s) buf_add(b, s, strlen(s));
}

static void buf_addf(Buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void buf_addf(Buf *b, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n > 0) buf_add(b, tmp, (size_t)n < sizeof tmp ? (size_t)n : sizeof tmp - 1);
}

static void buf_add_json_str(Buf *b, const char *s) {
    buf_add(b, "\"", 1);
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            unsigned char ch = *p;
            if (ch == '"') buf_adds(b, "\\\"");
            else if (ch == '\\') buf_adds(b, "\\\\");
            else if (ch == '\b') buf_adds(b, "\\b");
            else if (ch == '\f') buf_adds(b, "\\f");
            else if (ch == '\n') buf_adds(b, "\\n");
            else if (ch == '\r') buf_adds(b, "\\r");
            else if (ch == '\t') buf_adds(b, "\\t");
            else if (ch < 0x20) buf_addf(b, "\\u%04x", (unsigned)ch);
            else buf_add(b, p, 1);
        }
    }
    buf_add(b, "\"", 1);
}

/* ---- hash & validation helpers ---- */

static uint64_t fnv_init(void) { return 14695981039346656037ULL; }

static uint64_t fnv_bytes(uint64_t h, const void *data, size_t n) {
    const unsigned char *p = data;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t fnv_str(uint64_t h, const char *s) {
    return fnv_bytes(h, s, strlen(s) + 1);
}

static uint64_t fnv_u64(uint64_t h, uint64_t v) {
    uint8_t b[8];
    for (int i = 0; i < 8; i++) b[i] = (uint8_t)((v >> (i * 8)) & 0xffu);
    return fnv_bytes(h, b, sizeof b);
}

static int is_ctrl(unsigned char c) { return c < 0x20 || c == 0x7f; }

static int entry_name_ok(const char *name) {
    if (!name || !name[0]) return 0;
    if (!strcmp(name, ".") || !strcmp(name, "..")) return 0;
    size_t n = 0;
    for (; name[n]; n++) {
        unsigned char c = (unsigned char)name[n];
        if (n >= 255 || c == '/' || c == '\\' || is_ctrl(c)) return 0;
    }
    return 1;
}

static int rel_path_ok(const char *rel) {
    if (!rel || !rel[0] || rel[0] == '/') return 0;
    size_t total = 0;
    const char *p = rel;
    while (*p) {
        const char *seg = p;
        size_t slen = 0;
        while (*p && *p != '/') {
            unsigned char c = (unsigned char)*p;
            if (c == '\\' || is_ctrl(c)) return 0;
            p++;
            slen++;
            total++;
            if (total > HV_SHARE_APPS_MAX_REL_PATH) return 0;
        }
        if (slen == 0 || slen > 255) return 0;
        if (slen == 1 && seg[0] == '.') return 0;
        if (slen == 2 && seg[0] == '.' && seg[1] == '.') return 0;
        if (*p == '/') {
            p++;
            total++;
            if (total > HV_SHARE_APPS_MAX_REL_PATH || !*p) return 0;
        }
    }
    return 1;
}

static int rel_symlink_confined(int parent_depth, const char *target) {
    if (!target || !target[0] || target[0] == '/') return 0;
    int depth = parent_depth;
    const char *p = target;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *seg = p;
        size_t slen = 0;
        while (*p && *p != '/') {
            unsigned char c = (unsigned char)*p;
            if (c == '\\' || is_ctrl(c)) return 0;
            p++;
            slen++;
            if (slen > 255) return 0;
        }
        if (slen == 1 && seg[0] == '.') continue;
        if (slen == 2 && seg[0] == '.' && seg[1] == '.') {
            if (depth <= 0) return 0;
            depth--;
        } else {
            depth++;
        }
    }
    return 1;
}

static int app_id_valid(const char *id) {
    if (!id || !id[0]) return 0;
    size_t n = strlen(id);
    if (n > 96 || id[0] == '.') return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)id[i];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                 c == '.' || c == '_' || c == '-';
        if (!ok) return 0;
        if (c == '.' && i + 1 < n && id[i + 1] == '.') return 0;
    }
    return 1;
}

/* ---- lightweight XML plist & sidecar metadata readers ---- */

static void xml_unescape_into(const char *src, size_t len, char *out, size_t cap) {
    size_t k = 0;
    for (size_t i = 0; i < len && k + 1 < cap; i++) {
        if (src[i] == '&') {
            if (len - i >= 5 && !memcmp(src + i, "&amp;", 5)) { out[k++] = '&'; i += 4; continue; }
            if (len - i >= 4 && !memcmp(src + i, "&lt;", 4)) { out[k++] = '<'; i += 3; continue; }
            if (len - i >= 4 && !memcmp(src + i, "&gt;", 4)) { out[k++] = '>'; i += 3; continue; }
            if (len - i >= 6 && !memcmp(src + i, "&quot;", 6)) { out[k++] = '"'; i += 5; continue; }
            if (len - i >= 6 && !memcmp(src + i, "&apos;", 6)) { out[k++] = '\''; i += 5; continue; }
        }
        unsigned char ch = (unsigned char)src[i];
        if (!is_ctrl(ch)) out[k++] = (char)ch;
    }
    out[k] = '\0';
}

static int plist_get_string(const char *xml, const char *key, char *out, size_t cap) {
    if (!xml || !key || !out || cap == 0) return 0;
    out[0] = '\0';
    char pat[128];
    int pn = snprintf(pat, sizeof pat, "<key>%s</key>", key);
    if (pn <= 0 || (size_t)pn >= sizeof pat) return 0;
    const char *p = strstr(xml, pat);
    if (!p) return 0;
    p += pn;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (strncmp(p, "<string>", 8) != 0) return 0;
    p += 8;
    const char *end = strstr(p, "</string>");
    if (!end) return 0;
    xml_unescape_into(p, (size_t)(end - p), out, cap);
    return out[0] != '\0';
}

typedef struct AppMeta {
    char name[132];
    char bundle_id[132];
    char display_name[132];
    char version[64];
    char kind[8];
    int has_kind;
    int arm64;
    int intel;
    int has_arch;
} AppMeta;

static char *read_fd_bounded(int fd, size_t max_bytes, size_t *out_len) {
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) return NULL;
    if (st.st_size < 0 || (uint64_t)st.st_size > max_bytes) return NULL;
    size_t sz = (size_t)st.st_size;
    char *buf = malloc(sz + 1);
    if (!buf) return NULL;
    size_t got = 0;
    while (got < sz) {
        ssize_t r = pread(fd, buf + got, sz - got, (off_t)got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { free(buf); return NULL; }
        got += (size_t)r;
    }
    buf[sz] = '\0';
    if (out_len) *out_len = sz;
    return buf;
}

static char *read_file_in_dir(int dirfd, const char *name, size_t max_bytes, size_t *out_len) {
    int fd = openat(dirfd, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return NULL;
    char *data = read_fd_bounded(fd, max_bytes, out_len);
    close(fd);
    return data;
}

static int json_skip_ws(const char *s, size_t len, size_t *pos) {
    while (*pos < len && (s[*pos] == ' ' || s[*pos] == '\t' || s[*pos] == '\r' || s[*pos] == '\n')) (*pos)++;
    return *pos < len;
}

static int json_read_str(const char *s, size_t len, size_t *pos, char *out, size_t cap) {
    if (*pos >= len || s[*pos] != '"') return 0;
    (*pos)++;
    size_t k = 0;
    while (*pos < len) {
        unsigned char c = (unsigned char)s[(*pos)++];
        if (c == '"') {
            if (out && cap) out[k] = '\0';
            return 1;
        }
        if (c < 0x20) return 0;
        if (c == '\\') {
            if (*pos >= len) return 0;
            unsigned char e = (unsigned char)s[(*pos)++];
            if (e == '"' || e == '\\' || e == '/') c = e;
            else if (e == 'b') c = '\b';
            else if (e == 'f') c = '\f';
            else if (e == 'n') c = '\n';
            else if (e == 'r') c = '\r';
            else if (e == 't') c = '\t';
            else if (e == 'u') {
                if (len - *pos < 4) return 0;
                *pos += 4;
                c = '?';
            } else {
                return 0;
            }
        }
        if (out && cap && k + 1 < cap) out[k++] = (char)c;
    }
    return 0;
}

static int json_skip_value(const char *s, size_t len, size_t *pos, int depth) {
    if (depth > 8 || !json_skip_ws(s, len, pos)) return 0;
    char ch = s[*pos];
    if (ch == '"') return json_read_str(s, len, pos, NULL, 0);
    if (ch == '{' || ch == '[') {
        char close = ch == '{' ? '}' : ']';
        (*pos)++;
        if (!json_skip_ws(s, len, pos)) return 0;
        if (s[*pos] == close) { (*pos)++; return 1; }
        for (;;) {
            if (!json_skip_ws(s, len, pos)) return 0;
            if (ch == '{') {
                if (!json_read_str(s, len, pos, NULL, 0)) return 0;
                if (!json_skip_ws(s, len, pos) || s[*pos] != ':') return 0;
                (*pos)++;
            }
            if (!json_skip_value(s, len, pos, depth + 1)) return 0;
            if (!json_skip_ws(s, len, pos)) return 0;
            if (s[*pos] == ',') { (*pos)++; continue; }
            if (s[*pos] == close) { (*pos)++; return 1; }
            return 0;
        }
    }
    size_t start = *pos;
    while (*pos < len && s[*pos] != ',' && s[*pos] != '}' && s[*pos] != ']' &&
           s[*pos] != ' ' && s[*pos] != '\t' && s[*pos] != '\r' && s[*pos] != '\n') (*pos)++;
    return *pos > start;
}

/* Parses optional .mados-apps-meta.json sidecar: {"apps":[{"name":"...","bundleId":"...",...}]}. */
static AppMeta *load_sidecar_meta(int apps_fd, size_t *out_count) {
    *out_count = 0;
    size_t len = 0;
    char *json = read_file_in_dir(apps_fd, ".mados-apps-meta.json", HV_SHARE_APPS_MAX_META_BYTES, &len);
    if (!json) return NULL;

    AppMeta *list = calloc(HV_SHARE_APPS_MAX_BUNDLES, sizeof *list);
    if (!list) { free(json); return NULL; }
    size_t count = 0;
    size_t pos = 0;
    if (!json_skip_ws(json, len, &pos) || json[pos] != '{') goto done;
    pos++;
    while (json_skip_ws(json, len, &pos) && json[pos] != '}') {
        char key[32];
        if (!json_read_str(json, len, &pos, key, sizeof key)) goto done;
        if (!json_skip_ws(json, len, &pos) || json[pos] != ':') goto done;
        pos++;
        if (!strcmp(key, "apps") && json_skip_ws(json, len, &pos) && json[pos] == '[') {
            pos++;
            while (json_skip_ws(json, len, &pos) && json[pos] != ']' && count < HV_SHARE_APPS_MAX_BUNDLES) {
                if (json[pos] != '{') goto done;
                pos++;
                AppMeta m;
                memset(&m, 0, sizeof m);
                while (json_skip_ws(json, len, &pos) && json[pos] != '}') {
                    char fkey[32];
                    if (!json_read_str(json, len, &pos, fkey, sizeof fkey)) goto done;
                    if (!json_skip_ws(json, len, &pos) || json[pos] != ':') goto done;
                    pos++;
                    if (!json_skip_ws(json, len, &pos)) goto done;
                    if (!strcmp(fkey, "name")) {
                        if (!json_read_str(json, len, &pos, m.name, sizeof m.name)) goto done;
                    } else if (!strcmp(fkey, "bundleId")) {
                        if (!json_read_str(json, len, &pos, m.bundle_id, sizeof m.bundle_id)) goto done;
                    } else if (!strcmp(fkey, "displayName")) {
                        if (!json_read_str(json, len, &pos, m.display_name, sizeof m.display_name)) goto done;
                    } else if (!strcmp(fkey, "version")) {
                        if (!json_read_str(json, len, &pos, m.version, sizeof m.version)) goto done;
                    } else if (!strcmp(fkey, "kind")) {
                        char kv[16];
                        if (!json_read_str(json, len, &pos, kv, sizeof kv)) goto done;
                        if (!strcmp(kv, "tl")) {
                            memcpy(m.kind, "tl", 3);
                            m.has_kind = 1;
                        } else if (!strcmp(kv, "vm")) {
                            memcpy(m.kind, "vm", 3);
                            m.has_kind = 1;
                        }
                    } else if (!strcmp(fkey, "arm64")) {
                        if (len - pos >= 4 && !memcmp(json + pos, "true", 4)) { m.arm64 = 1; m.has_arch = 1; pos += 4; }
                        else if (len - pos >= 5 && !memcmp(json + pos, "false", 5)) { m.arm64 = 0; m.has_arch = 1; pos += 5; }
                        else goto done;
                    } else if (!strcmp(fkey, "intel")) {
                        if (len - pos >= 4 && !memcmp(json + pos, "true", 4)) { m.intel = 1; m.has_arch = 1; pos += 4; }
                        else if (len - pos >= 5 && !memcmp(json + pos, "false", 5)) { m.intel = 0; m.has_arch = 1; pos += 5; }
                        else goto done;
                    } else {
                        if (!json_skip_value(json, len, &pos, 0)) goto done;
                    }
                    if (json_skip_ws(json, len, &pos) && json[pos] == ',') pos++;
                }
                if (json_skip_ws(json, len, &pos) && json[pos] == '}') pos++;
                if (hv_win_shared_app_name_valid(m.name)) list[count++] = m;
                if (json_skip_ws(json, len, &pos) && json[pos] == ',') pos++;
            }
            if (json_skip_ws(json, len, &pos) && json[pos] == ']') pos++;
        } else {
            if (!json_skip_value(json, len, &pos, 0)) goto done;
        }
        if (json_skip_ws(json, len, &pos) && json[pos] == ',') pos++;
    }
done:
    free(json);
    if (count == 0) {
        free(list);
        return NULL;
    }
    *out_count = count;
    return list;
}

/* ---- recursive bundle walk (used for manifest fingerprint and bundle listing) ---- */

typedef struct WalkCtx {
    int emit_json;
    Buf *json;
    int first;
    uint64_t hash;
    uint64_t file_count;
    uint64_t total_bytes;
    uint64_t entry_count;
    int64_t max_mtime;
    int err;
} WalkCtx;

static int walk_bundle_dir(int dirfd, const char *rel_prefix, int depth, WalkCtx *ctx) {
    if (depth > HV_SHARE_APPS_MAX_DEPTH) { ctx->err = ELOOP; return -1; }
    int dupfd = dup(dirfd);
    if (dupfd < 0) { ctx->err = errno; return -1; }
    DIR *dp = fdopendir(dupfd);
    if (!dp) { ctx->err = errno; close(dupfd); return -1; }

    /* Collect and sort names so fingerprint order is deterministic across filesystems. */
    char **names = NULL;
    size_t nnames = 0, cap = 0;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (!entry_name_ok(de->d_name)) {
            ctx->err = EACCES;
            goto fail;
        }
        if (nnames == cap) {
            size_t ncap = cap ? cap * 2 : 32u;
            char **next = realloc(names, ncap * sizeof *next);
            if (!next) { ctx->err = ENOMEM; goto fail; }
            names = next;
            cap = ncap;
        }
        names[nnames] = strdup(de->d_name);
        if (!names[nnames]) { ctx->err = ENOMEM; goto fail; }
        nnames++;
    }
    closedir(dp);
    dp = NULL;

    if (nnames > 1) {
        for (size_t i = 0; i + 1 < nnames; i++) {
            for (size_t j = i + 1; j < nnames; j++) {
                if (strcmp(names[i], names[j]) > 0) {
                    char *tmp = names[i];
                    names[i] = names[j];
                    names[j] = tmp;
                }
            }
        }
    }

    for (size_t i = 0; i < nnames; i++) {
        const char *name = names[i];
        if (++ctx->entry_count > HV_SHARE_APPS_MAX_ENTRIES) { ctx->err = E2BIG; goto fail; }
        char rel[HV_SHARE_APPS_MAX_REL_PATH + 1];
        int rn = rel_prefix[0]
                     ? snprintf(rel, sizeof rel, "%s/%s", rel_prefix, name)
                     : snprintf(rel, sizeof rel, "%s", name);
        if (rn <= 0 || (size_t)rn >= sizeof rel) { ctx->err = ENAMETOOLONG; goto fail; }

        struct stat st;
        if (fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) { ctx->err = errno; goto fail; }
        int64_t mtime = SA_MTIME_SEC(&st);
        if (mtime > ctx->max_mtime) ctx->max_mtime = mtime;

        unsigned mode = (unsigned)(st.st_mode & 0777);
        ctx->hash = fnv_str(ctx->hash, rel);
        ctx->hash = fnv_u64(ctx->hash, (uint64_t)mode);
        ctx->hash = fnv_u64(ctx->hash, (uint64_t)mtime);

        if (S_ISREG(st.st_mode)) {
            uint64_t sz = st.st_size > 0 ? (uint64_t)st.st_size : 0u;
            ctx->file_count++;
            ctx->total_bytes += sz;
            ctx->hash = fnv_u64(ctx->hash, 1u);
            ctx->hash = fnv_u64(ctx->hash, sz);
            if (ctx->emit_json) {
                buf_adds(ctx->json, ctx->first ? "{" : ",{");
                ctx->first = 0;
                buf_adds(ctx->json, "\"path\":");
                buf_add_json_str(ctx->json, rel);
                buf_addf(ctx->json, ",\"type\":\"file\",\"mode\":%u,\"size\":%llu,\"mtime\":%lld}",
                         mode, (unsigned long long)sz, (long long)mtime);
            }
        } else if (S_ISDIR(st.st_mode)) {
            ctx->hash = fnv_u64(ctx->hash, 2u);
            if (ctx->emit_json) {
                buf_adds(ctx->json, ctx->first ? "{" : ",{");
                ctx->first = 0;
                buf_adds(ctx->json, "\"path\":");
                buf_add_json_str(ctx->json, rel);
                buf_addf(ctx->json, ",\"type\":\"dir\",\"mode\":%u}", mode);
            }
            int subfd = openat(dirfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (subfd < 0) { ctx->err = errno; goto fail; }
            int rc = walk_bundle_dir(subfd, rel, depth + 1, ctx);
            close(subfd);
            if (rc != 0) goto fail;
        } else if (S_ISLNK(st.st_mode)) {
            char target[PATH_MAX + 1];
            ssize_t tl = readlinkat(dirfd, name, target, sizeof target - 1);
            if (tl <= 0 || tl >= (ssize_t)(sizeof target - 1)) { ctx->err = EACCES; goto fail; }
            target[tl] = '\0';
            if (!rel_symlink_confined(depth, target)) { ctx->err = EACCES; goto fail; }
            ctx->hash = fnv_u64(ctx->hash, 3u);
            ctx->hash = fnv_str(ctx->hash, target);
            if (ctx->emit_json) {
                buf_adds(ctx->json, ctx->first ? "{" : ",{");
                ctx->first = 0;
                buf_adds(ctx->json, "\"path\":");
                buf_add_json_str(ctx->json, rel);
                buf_adds(ctx->json, ",\"type\":\"symlink\",\"target\":");
                buf_add_json_str(ctx->json, target);
                buf_adds(ctx->json, "}");
            }
        } else {
            ctx->err = EACCES; /* reject FIFOs, sockets, devices */
            goto fail;
        }
    }

    for (size_t i = 0; i < nnames; i++) free(names[i]);
    free(names);
    return ctx->json && ctx->json->failed ? -1 : 0;

fail:
    if (dp) closedir(dp);
    for (size_t i = 0; i < nnames; i++) free(names[i]);
    free(names);
    return -1;
}

static char *read_info_plist(int bundle_fd, size_t *out_len) {
    int contents_fd = openat(bundle_fd, "Contents", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (contents_fd < 0) return NULL;
    char *plist = read_file_in_dir(contents_fd, "Info.plist", HV_SHARE_APPS_MAX_META_BYTES, out_len);
    close(contents_fd);
    return plist;
}

int hv_share_apps_build_manifest(char **out_json, size_t *out_len) {
    if (!out_json || !out_len) { errno = EINVAL; return -1; }
    *out_json = NULL;
    *out_len = 0;

    char apps_root[PATH_MAX];
    copy_roots(apps_root, sizeof apps_root, NULL, 0);
    if (!apps_root[0]) { errno = ENOENT; return -1; }

    int apps_fd = open(apps_root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (apps_fd < 0) return -1;

    size_t meta_count = 0;
    AppMeta *metas = load_sidecar_meta(apps_fd, &meta_count);

    int dupfd = dup(apps_fd);
    if (dupfd < 0) {
        int e = errno;
        free(metas);
        close(apps_fd);
        errno = e;
        return -1;
    }
    DIR *dp = fdopendir(dupfd);
    if (!dp) {
        int e = errno;
        free(metas);
        close(dupfd);
        close(apps_fd);
        errno = e;
        return -1;
    }

    char **names = NULL;
    size_t nnames = 0, cap = 0;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL && nnames < HV_SHARE_APPS_MAX_BUNDLES) {
        if (!hv_win_shared_app_name_valid(de->d_name)) continue;
        struct stat st;
        if (fstatat(apps_fd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(st.st_mode)) continue;
        if (nnames == cap) {
            size_t ncap = cap ? cap * 2 : 16u;
            char **next = realloc(names, ncap * sizeof *next);
            if (!next) break;
            names = next;
            cap = ncap;
        }
        names[nnames] = strdup(de->d_name);
        if (names[nnames]) nnames++;
    }
    closedir(dp);

    for (size_t i = 0; i + 1 < nnames; i++) {
        for (size_t j = i + 1; j < nnames; j++) {
            if (strcmp(names[i], names[j]) > 0) {
                char *tmp = names[i];
                names[i] = names[j];
                names[j] = tmp;
            }
        }
    }

    Buf b = {0};
    buf_adds(&b, "{\"version\":1,\"apps\":[");
    int first = 1;
    for (size_t i = 0; i < nnames; i++) {
        const char *name = names[i];
        int bundle_fd = openat(apps_fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (bundle_fd < 0) continue;

        size_t plist_len = 0;
        char *plist = read_info_plist(bundle_fd, &plist_len);

        WalkCtx wctx = {0};
        wctx.hash = fnv_init();
        if (plist && plist_len > 0) {
            wctx.hash = fnv_bytes(wctx.hash, plist, plist_len);
        }
        int wrc = walk_bundle_dir(bundle_fd, "", 0, &wctx);
        close(bundle_fd);
        if (wrc != 0) {
            free(plist);
            continue;
        }

        const AppMeta *meta = NULL;
        for (size_t j = 0; j < meta_count; j++) {
            if (!strcmp(metas[j].name, name)) { meta = &metas[j]; break; }
        }

        char bundle_id[132] = {0};
        char display_name[132] = {0};
        char version[64] = {0};
        const char *kind = "vm";
        int arm64 = 1;
        int intel = 0;

        if (meta && meta->bundle_id[0]) snprintf(bundle_id, sizeof bundle_id, "%s", meta->bundle_id);
        else if (plist) plist_get_string(plist, "CFBundleIdentifier", bundle_id, sizeof bundle_id);

        if (meta && meta->display_name[0]) snprintf(display_name, sizeof display_name, "%s", meta->display_name);
        else if (plist && !plist_get_string(plist, "CFBundleDisplayName", display_name, sizeof display_name)) {
            plist_get_string(plist, "CFBundleName", display_name, sizeof display_name);
        }
        if (!display_name[0]) {
            size_t nl = strlen(name);
            size_t base_len = nl > 4 ? nl - 4 : nl;
            if (base_len >= sizeof display_name) base_len = sizeof display_name - 1;
            memcpy(display_name, name, base_len);
            display_name[base_len] = '\0';
        }

        if (meta && meta->version[0]) snprintf(version, sizeof version, "%s", meta->version);
        else if (plist && !plist_get_string(plist, "CFBundleShortVersionString", version, sizeof version)) {
            plist_get_string(plist, "CFBundleVersion", version, sizeof version);
        }
        if (meta && meta->has_kind) kind = meta->kind;
        if (meta && meta->has_arch) { arm64 = meta->arm64; intel = meta->intel; }

        char fp[20];
        snprintf(fp, sizeof fp, "%016llx", (unsigned long long)wctx.hash);

        buf_adds(&b, first ? "{" : ",{");
        first = 0;
        buf_adds(&b, "\"name\":"); buf_add_json_str(&b, name);
        buf_adds(&b, ",\"bundleId\":"); buf_add_json_str(&b, bundle_id);
        buf_adds(&b, ",\"displayName\":"); buf_add_json_str(&b, display_name);
        buf_adds(&b, ",\"version\":"); buf_add_json_str(&b, version);
        buf_adds(&b, ",\"kind\":"); buf_add_json_str(&b, kind);
        buf_addf(&b, ",\"arm64\":%s,\"intel\":%s", arm64 ? "true" : "false", intel ? "true" : "false");
        buf_adds(&b, ",\"fingerprint\":"); buf_add_json_str(&b, fp);
        buf_addf(&b, ",\"fileCount\":%llu,\"totalBytes\":%llu,\"mtime\":%lld}",
                 (unsigned long long)wctx.file_count,
                 (unsigned long long)wctx.total_bytes,
                 (long long)wctx.max_mtime);

        free(plist);
    }
    buf_adds(&b, "]}");

    for (size_t i = 0; i < nnames; i++) free(names[i]);
    free(names);
    free(metas);
    close(apps_fd);

    if (b.failed || !b.s) {
        free(b.s);
        errno = ENOMEM;
        return -1;
    }
    *out_json = b.s;
    *out_len = b.len;
    return 0;
}

int hv_share_apps_build_bundle_list(const char *app_name, char **out_json, size_t *out_len) {
    if (!out_json || !out_len || !hv_win_shared_app_name_valid(app_name)) {
        errno = EINVAL;
        return -1;
    }
    *out_json = NULL;
    *out_len = 0;

    char apps_root[PATH_MAX];
    copy_roots(apps_root, sizeof apps_root, NULL, 0);
    if (!apps_root[0]) { errno = ENOENT; return -1; }

    int apps_fd = open(apps_root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (apps_fd < 0) return -1;
    int bundle_fd = openat(apps_fd, app_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int saved_err = errno;
    close(apps_fd);
    if (bundle_fd < 0) { errno = saved_err; return -1; }

    Buf b = {0};
    buf_adds(&b, "{\"name\":");
    buf_add_json_str(&b, app_name);
    buf_adds(&b, ",\"entries\":[");

    WalkCtx wctx = {0};
    wctx.emit_json = 1;
    wctx.json = &b;
    wctx.first = 1;
    wctx.hash = fnv_init();
    int rc = walk_bundle_dir(bundle_fd, "", 0, &wctx);
    saved_err = wctx.err ? wctx.err : errno;
    close(bundle_fd);
    if (rc != 0 || b.failed) {
        free(b.s);
        errno = b.failed ? ENOMEM : (saved_err ? saved_err : EACCES);
        return -1;
    }
    buf_adds(&b, "]}");
    if (b.failed || !b.s) {
        free(b.s);
        errno = ENOMEM;
        return -1;
    }
    *out_json = b.s;
    *out_len = b.len;
    return 0;
}

static int open_rel_in_dir(int root_fd, const char *rel_path, int write_mode, int *out_parent_fd,
                           char *out_leaf, size_t leaf_cap) {
    if (!rel_path_ok(rel_path)) { errno = EINVAL; return -1; }
    int cur = dup(root_fd);
    if (cur < 0) return -1;

    const char *p = rel_path;
    for (;;) {
        const char *slash = strchr(p, '/');
        if (!slash) {
            size_t len = strlen(p);
            if (len == 0 || len >= leaf_cap) {
                close(cur);
                errno = ENAMETOOLONG;
                return -1;
            }
            memcpy(out_leaf, p, len + 1);
            *out_parent_fd = cur;
            return 0;
        }
        size_t slen = (size_t)(slash - p);
        if (slen == 0 || slen > 255) {
            close(cur);
            errno = EINVAL;
            return -1;
        }
        char seg[256];
        memcpy(seg, p, slen);
        seg[slen] = '\0';
        int next = openat(cur, seg, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (next < 0 && write_mode && errno == ENOENT) {
            if (mkdirat(cur, seg, 0755) == 0 || errno == EEXIST) {
                next = openat(cur, seg, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            }
        }
        if (next < 0) {
            int e = errno;
            close(cur);
            errno = e;
            return -1;
        }
        close(cur);
        cur = next;
        p = slash + 1;
    }
}

int hv_share_apps_open_bundle_file(const char *app_name, const char *rel_path, int *out_fd, uint64_t *out_size) {
    if (!out_fd || !out_size || !hv_win_shared_app_name_valid(app_name) || !rel_path_ok(rel_path)) {
        errno = EINVAL;
        return -1;
    }
    *out_fd = -1;
    *out_size = 0;

    char apps_root[PATH_MAX];
    copy_roots(apps_root, sizeof apps_root, NULL, 0);
    if (!apps_root[0]) { errno = ENOENT; return -1; }

    int apps_fd = open(apps_root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (apps_fd < 0) return -1;
    int bundle_fd = openat(apps_fd, app_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int e = errno;
    close(apps_fd);
    if (bundle_fd < 0) { errno = e; return -1; }

    int parent_fd = -1;
    char leaf[256];
    if (open_rel_in_dir(bundle_fd, rel_path, 0, &parent_fd, leaf, sizeof leaf) != 0) {
        e = errno;
        close(bundle_fd);
        errno = e;
        return -1;
    }
    close(bundle_fd);

    int fd = openat(parent_fd, leaf, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    e = errno;
    close(parent_fd);
    if (fd < 0) { errno = e; return -1; }

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        errno = EACCES;
        return -1;
    }
    *out_fd = fd;
    *out_size = st.st_size > 0 ? (uint64_t)st.st_size : 0u;
    return 0;
}

int hv_share_apps_validate_appdata_path(const char *subpath, char *out_app_id, size_t id_cap,
                                        char *out_rel, size_t rel_cap) {
    if (!subpath || !subpath[0]) return 0;
    const char *slash = strchr(subpath, '/');
    char app_id[100];
    const char *rel = "";
    if (!slash) {
        size_t len = strlen(subpath);
        if (len >= sizeof app_id) return 0;
        memcpy(app_id, subpath, len + 1);
    } else {
        size_t len = (size_t)(slash - subpath);
        if (len == 0 || len >= sizeof app_id) return 0;
        memcpy(app_id, subpath, len);
        app_id[len] = '\0';
        rel = slash + 1;
        if (!rel[0] || !rel_path_ok(rel)) return 0;
    }
    if (!app_id_valid(app_id)) return 0;
    if (out_app_id && id_cap) {
        if (strlen(app_id) >= id_cap) return 0;
        snprintf(out_app_id, id_cap, "%s", app_id);
    }
    if (out_rel && rel_cap) {
        if (strlen(rel) >= rel_cap) return 0;
        snprintf(out_rel, rel_cap, "%s", rel);
    }
    return 1;
}

static int errno_to_http(int e) {
    if (e == ENOENT) return 404;
    if (e == EINVAL || e == ENAMETOOLONG) return 400;
    if (e == EACCES || e == ELOOP || e == EPERM || e == EISDIR || e == ENOTDIR) return 403;
    return 500;
}

static int open_appdata_parent(const char *subpath, int write_mode, int *out_parent_fd,
                               char *out_leaf, size_t leaf_cap, int *out_http_status) {
    if (hv_share_apps_is_appdata_busy()) {
        if (out_http_status) *out_http_status = 409;
        return -1;
    }
    char app_id[100], rel[HV_SHARE_APPS_MAX_REL_PATH + 1];
    if (!hv_share_apps_validate_appdata_path(subpath, app_id, sizeof app_id, rel, sizeof rel) || !rel[0]) {
        if (out_http_status) *out_http_status = 400;
        return -1;
    }
    char data_root[PATH_MAX];
    copy_roots(NULL, 0, data_root, sizeof data_root);
    if (!data_root[0]) {
        if (out_http_status) *out_http_status = 404;
        return -1;
    }
    int root_fd = open(data_root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (root_fd < 0) {
        if (out_http_status) *out_http_status = errno_to_http(errno);
        return -1;
    }
    int app_fd = openat(root_fd, app_id, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (app_fd < 0 && write_mode && errno == ENOENT) {
        if (mkdirat(root_fd, app_id, 0755) == 0 || errno == EEXIST) {
            app_fd = openat(root_fd, app_id, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        }
    }
    int e = errno;
    close(root_fd);
    if (app_fd < 0) {
        if (out_http_status) *out_http_status = errno_to_http(e);
        return -1;
    }
    int rc = open_rel_in_dir(app_fd, rel, write_mode, out_parent_fd, out_leaf, leaf_cap);
    e = errno;
    close(app_fd);
    if (rc != 0) {
        if (out_http_status) *out_http_status = errno_to_http(e);
        return -1;
    }
    return 0;
}

int hv_share_apps_open_appdata_file(const char *subpath, int write_mode, int *out_fd, uint64_t *out_size,
                                    int *out_http_status) {
    if (!out_fd || !out_size) {
        if (out_http_status) *out_http_status = 400;
        return -1;
    }
    *out_fd = -1;
    *out_size = 0;

    int parent_fd = -1;
    char leaf[256];
    if (open_appdata_parent(subpath, write_mode, &parent_fd, leaf, sizeof leaf, out_http_status) != 0) return -1;

    int flags = (write_mode ? (O_RDWR | O_CREAT) : O_RDONLY) | O_NOFOLLOW | O_CLOEXEC;
    int fd = openat(parent_fd, leaf, flags, 0644);
    int e = errno;
    close(parent_fd);
    if (fd < 0) {
        if (out_http_status) *out_http_status = errno_to_http(e);
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        if (out_http_status) *out_http_status = 403;
        return -1;
    }
    *out_fd = fd;
    *out_size = st.st_size > 0 ? (uint64_t)st.st_size : 0u;
    if (out_http_status) *out_http_status = 200;
    return 0;
}

int hv_share_apps_write_appdata_file(const char *subpath, const uint8_t *data, size_t len, int *out_http_status) {
    if (len > HV_SHARE_APPS_MAX_APPDATA_PUT) {
        if (out_http_status) *out_http_status = 413;
        return -1;
    }
    if (!data && len > 0) {
        if (out_http_status) *out_http_status = 400;
        return -1;
    }
    int parent_fd = -1;
    char leaf[256];
    if (open_appdata_parent(subpath, 1, &parent_fd, leaf, sizeof leaf, out_http_status) != 0) return -1;

    /* Reject replacing a symlink target explicitly. */
    struct stat existing;
    if (fstatat(parent_fd, leaf, &existing, AT_SYMLINK_NOFOLLOW) == 0 && !S_ISREG(existing.st_mode)) {
        close(parent_fd);
        if (out_http_status) *out_http_status = 403;
        return -1;
    }

    char tmp[64];
    int fd = -1;
    static _Atomic unsigned long tmp_seq;
    for (int attempt = 0; attempt < 8; attempt++) {
        unsigned long seq = atomic_fetch_add(&tmp_seq, 1);
        snprintf(tmp, sizeof tmp, ".mados-put-%lu-%lu", (unsigned long)getpid(), seq);
        fd = openat(parent_fd, tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (fd >= 0) break;
    }
    if (fd < 0) {
        int e = errno;
        close(parent_fd);
        if (out_http_status) *out_http_status = errno_to_http(e);
        return -1;
    }

    size_t off = 0;
    int write_err = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { write_err = errno ? errno : EIO; break; }
        off += (size_t)w;
    }
    close(fd);

    if (write_err || hv_share_apps_is_appdata_busy()) {
        unlinkat(parent_fd, tmp, 0);
        close(parent_fd);
        if (out_http_status) *out_http_status = hv_share_apps_is_appdata_busy() ? 409 : errno_to_http(write_err);
        return -1;
    }
    if (renameat(parent_fd, tmp, parent_fd, leaf) != 0) {
        int e = errno;
        unlinkat(parent_fd, tmp, 0);
        close(parent_fd);
        if (out_http_status) *out_http_status = errno_to_http(e);
        return -1;
    }
    close(parent_fd);
    if (out_http_status) *out_http_status = 204;
    return 0;
}

int hv_share_apps_delete_appdata_file(const char *subpath, int *out_http_status) {
    int parent_fd = -1;
    char leaf[256];
    if (open_appdata_parent(subpath, 0, &parent_fd, leaf, sizeof leaf, out_http_status) != 0) return -1;

    struct stat st;
    if (fstatat(parent_fd, leaf, &st, AT_SYMLINK_NOFOLLOW) != 0) {
        int e = errno;
        close(parent_fd);
        if (out_http_status) *out_http_status = errno_to_http(e);
        return -1;
    }
    if (!S_ISREG(st.st_mode)) {
        close(parent_fd);
        if (out_http_status) *out_http_status = 403;
        return -1;
    }
    if (unlinkat(parent_fd, leaf, 0) != 0) {
        int e = errno;
        close(parent_fd);
        if (out_http_status) *out_http_status = errno_to_http(e);
        return -1;
    }
    close(parent_fd);
    if (out_http_status) *out_http_status = 204;
    return 0;
}

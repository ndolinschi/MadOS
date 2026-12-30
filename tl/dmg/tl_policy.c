/* SPDX-License-Identifier: GPL-2.0-or-later */
#if !defined(__APPLE__) && !defined(_XOPEN_SOURCE) && !defined(_GNU_SOURCE)
#define _XOPEN_SOURCE 700
#endif

#include "tl_policy.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    POLICY_MAX_DEPTH = 32,
    POLICY_MAX_ENTRIES = 20000,
    POLICY_MAX_LINK_HOPS = 40,
    POLICY_MAX_SEG_LEN = 255,
    POLICY_MAX_APP_ID = 96,
};

static void policy_err(char *err, size_t errlen, const char *fmt, ...) {
    if (!err || !errlen) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
}

static int is_ctrl(unsigned char c) { return c < 0x20 || c == 0x7f; }

static int seg_valid_span(const char *s, size_t n) {
    if (n == 0 || n > POLICY_MAX_SEG_LEN) return 0;
    if (n == 1 && s[0] == '.') return 0;
    if (n == 2 && s[0] == '.' && s[1] == '.') return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '/' || c == '\\' || is_ctrl(c)) return 0;
    }
    return 1;
}

int tl_entry_name_valid(const char *name) {
    if (!name || !name[0]) return 0;
    size_t n = 0;
    while (name[n]) {
        if (n >= POLICY_MAX_SEG_LEN) return 0;
        unsigned char c = (unsigned char)name[n];
        if (c == '/' || c == '\\' || is_ctrl(c)) return 0;
        n++;
    }
    if (n == 1 && name[0] == '.') return 0;
    if (n == 2 && name[0] == '.' && name[1] == '.') return 0;
    return 1;
}

int tl_exec_name_valid(const char *name) {
    if (!name || !name[0] || name[0] == '/') return 0;
    size_t total = 0;
    const char *p = name;
    while (*p) {
        const char *seg = p;
        size_t slen = 0;
        while (*p && *p != '/') {
            unsigned char c = (unsigned char)*p;
            if (c == '\\' || is_ctrl(c)) return 0;
            p++;
            slen++;
            total++;
            if (total > POLICY_MAX_SEG_LEN) return 0;
        }
        if (!seg_valid_span(seg, slen)) return 0;
        if (*p == '/') {
            p++;
            total++;
            if (total > POLICY_MAX_SEG_LEN || !*p) return 0; /* trailing '/' rejected */
        }
    }
    return 1;
}

typedef struct Seg {
    const char *ptr;
    size_t len;
} Seg;

static int push_seg(Seg **arr, size_t *len, size_t *cap, const char *ptr, size_t slen) {
    if (*len >= *cap) {
        size_t ncap = *cap ? *cap * 2 : 16;
        if (ncap > 256) return 0;
        Seg *n = realloc(*arr, ncap * sizeof *n);
        if (!n) return 0;
        *arr = n;
        *cap = ncap;
    }
    (*arr)[(*len)++] = (Seg){ptr, slen};
    return 1;
}

static int format_segs(const Seg *segs, size_t count, char *out, size_t out_cap) {
    if (!out || !out_cap) return 1;
    if (count == 0) {
        if (out_cap < 2) return 0;
        out[0] = '.';
        out[1] = '\0';
        return 1;
    }
    size_t pos = 0;
    for (size_t i = 0; i < count; i++) {
        size_t need = (i ? 1 : 0) + segs[i].len;
        if (need >= out_cap - pos) return 0;
        if (i) out[pos++] = '/';
        memcpy(out + pos, segs[i].ptr, segs[i].len);
        pos += segs[i].len;
    }
    out[pos] = '\0';
    return 1;
}

int tl_symlink_confined(const char *rel_link_path, const char *target, char *resolved_out, size_t out_cap) {
    if (!rel_link_path || !rel_link_path[0] || !target || !target[0]) return 0;
    if (rel_link_path[0] == '/' || target[0] == '/') return 0;

    Seg *stack = NULL;
    size_t depth = 0, cap = 0;
    int ok = 0;

    /* Parse rel_link_path: reject empty, ".", "..", '\\', control chars, trailing '/'. */
    const char *p = rel_link_path;
    while (*p) {
        const char *seg = p;
        size_t slen = 0;
        while (*p && *p != '/') {
            unsigned char c = (unsigned char)*p;
            if (c == '\\' || is_ctrl(c)) goto done;
            p++;
            slen++;
        }
        if (!seg_valid_span(seg, slen)) goto done;
        if (!push_seg(&stack, &depth, &cap, seg, slen)) goto done;
        if (*p == '/') {
            p++;
            if (!*p) goto done;
        }
    }
    if (depth == 0) goto done;
    depth--; /* start from the link's parent directory */

    /* Apply target relative to the parent directory. */
    p = target;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *seg = p;
        size_t slen = 0;
        while (*p && *p != '/') {
            unsigned char c = (unsigned char)*p;
            if (c == '\\' || is_ctrl(c)) goto done;
            p++;
            slen++;
        }
        if (slen > POLICY_MAX_SEG_LEN) goto done;
        if (slen == 1 && seg[0] == '.') {
            continue;
        } else if (slen == 2 && seg[0] == '.' && seg[1] == '.') {
            if (depth == 0) goto done; /* popped above bundle root */
            depth--;
        } else {
            if (!push_seg(&stack, &depth, &cap, seg, slen)) goto done;
        }
    }

    ok = format_segs(stack, depth, resolved_out, out_cap);
done:
    free(stack);
    return ok;
}

typedef struct LinkRec {
    char *rel;
    char *target;
} LinkRec;

typedef struct WalkState {
    size_t entries;
    LinkRec *links;
    size_t nlinks, caplinks;
    char *err;
    size_t errlen;
} WalkState;

static char *dup_str(const char *s) {
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

static char *join_rel(const char *dir, const char *name) {
    if (!dir || !dir[0]) return dup_str(name);
    size_t dl = strlen(dir), nl = strlen(name);
    char *p = malloc(dl + 1 + nl + 1);
    if (!p) return NULL;
    memcpy(p, dir, dl);
    p[dl] = '/';
    memcpy(p + dl + 1, name, nl + 1);
    return p;
}

static int record_link(WalkState *ws, const char *rel, const char *target) {
    if (ws->nlinks == ws->caplinks) {
        size_t ncap = ws->caplinks ? ws->caplinks * 2 : 64;
        LinkRec *n = realloc(ws->links, ncap * sizeof *n);
        if (!n) { policy_err(ws->err, ws->errlen, "out of memory"); return -1; }
        ws->links = n;
        ws->caplinks = ncap;
    }
    char *r = dup_str(rel);
    char *t = dup_str(target);
    if (!r || !t) {
        free(r);
        free(t);
        policy_err(ws->err, ws->errlen, "out of memory");
        return -1;
    }
    ws->links[ws->nlinks++] = (LinkRec){r, t};
    return 0;
}

static int link_cmp(const void *a, const void *b) {
    const LinkRec *x = a, *y = b;
    return strcmp(x->rel, y->rel);
}

static const LinkRec *find_link(const WalkState *ws, const char *rel) {
    size_t lo = 0, hi = ws->nlinks;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = strcmp(ws->links[mid].rel, rel);
        if (c == 0) return &ws->links[mid];
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

/* Follow known symlinks step-by-step so chained escapes (e.g. a/x -> .., a/y -> x/..)
   and symlink cycles are rejected. */
static int verify_link_chain(const WalkState *ws, const LinkRec *start) {
    Seg *stack = NULL;
    size_t depth = 0, cap = 0;
    char *cur = NULL;
    char *pending = NULL;
    char *buffers[POLICY_MAX_LINK_HOPS + 1];
    size_t nbufs = 0;
    int ok = 0;

    /* Initialize stack with parent directory of start->rel. */
    const char *p = start->rel;
    while (*p) {
        const char *seg = p;
        size_t slen = 0;
        while (*p && *p != '/') { p++; slen++; }
        if (!push_seg(&stack, &depth, &cap, seg, slen)) goto done;
        if (*p == '/') p++;
    }
    if (depth == 0) goto done;
    depth--;

    pending = dup_str(start->target);
    if (!pending) goto done;
    const char *rem = pending;
    /* Keep backing copies alive until done so Seg pointers remain valid. */
    buffers[nbufs++] = pending;
    int hops = 0;

    while (*rem) {
        while (*rem == '/') rem++;
        if (!*rem) break;
        const char *seg = rem;
        size_t slen = 0;
        while (*rem && *rem != '/') { rem++; slen++; }
        if (slen == 1 && seg[0] == '.') continue;
        if (slen == 2 && seg[0] == '.' && seg[1] == '.') {
            if (depth == 0) goto done;
            depth--;
            continue;
        }
        if (!push_seg(&stack, &depth, &cap, seg, slen)) goto done;

        /* Format current candidate path and check if it is itself a symlink. */
        size_t total = 0;
        for (size_t i = 0; i < depth; i++) total += (i ? 1 : 0) + stack[i].len;
        free(cur);
        cur = malloc(total + 1);
        if (!cur) goto done;
        if (!format_segs(stack, depth, cur, total + 1)) goto done;
        const LinkRec *next = find_link(ws, cur);
        if (next) {
            if (++hops > POLICY_MAX_LINK_HOPS) goto done;
            if (next->target[0] == '/') goto done;
            depth--; /* resolve relative to this symlink's parent directory */
            size_t tlen = strlen(next->target);
            size_t rlen = strlen(rem);
            char *joined = malloc(tlen + 1 + rlen + 1);
            if (!joined) goto done;
            memcpy(joined, next->target, tlen);
            if (rlen) {
                joined[tlen] = '/';
                memcpy(joined + tlen + 1, rem, rlen + 1);
            } else {
                joined[tlen] = '\0';
            }
            if (nbufs >= POLICY_MAX_LINK_HOPS + 1) { free(joined); goto done; }
            buffers[nbufs++] = joined;
            rem = joined;
        }
    }

    ok = 1;
done:
    for (size_t i = 0; i < nbufs; i++) free(buffers[i]);
    free(cur);
    free(stack);
    return ok;
}

static int walk_dir(WalkState *ws, int dir_fd, const char *rel_dir, int depth) {
    if (depth > POLICY_MAX_DEPTH) {
        close(dir_fd);
        policy_err(ws->err, ws->errlen, "bundle nesting exceeds max depth %d", POLICY_MAX_DEPTH);
        return -1;
    }
    DIR *dp = fdopendir(dir_fd);
    if (!dp) {
        int e = errno;
        close(dir_fd);
        policy_err(ws->err, ws->errlen, "cannot read directory %s: %s", rel_dir[0] ? rel_dir : ".", strerror(e));
        return -1;
    }
    int rc = 0;
    for (;;) {
        errno = 0;
        struct dirent *de = readdir(dp);
        if (!de) {
            if (errno != 0) {
                policy_err(ws->err, ws->errlen, "readdir failed in %s: %s", rel_dir[0] ? rel_dir : ".", strerror(errno));
                rc = -1;
            }
            break;
        }
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (++ws->entries > POLICY_MAX_ENTRIES) {
            policy_err(ws->err, ws->errlen, "bundle exceeds max entry count %d", POLICY_MAX_ENTRIES);
            rc = -1;
            break;
        }
        if (!tl_entry_name_valid(de->d_name)) {
            policy_err(ws->err, ws->errlen, "invalid entry name in bundle");
            rc = -1;
            break;
        }
        char *rel = join_rel(rel_dir, de->d_name);
        if (!rel) {
            policy_err(ws->err, ws->errlen, "out of memory");
            rc = -1;
            break;
        }
        struct stat st;
        if (fstatat(dirfd(dp), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            policy_err(ws->err, ws->errlen, "fstatat failed for %s: %s", rel, strerror(errno));
            free(rel);
            rc = -1;
            break;
        }
        if (S_ISDIR(st.st_mode)) {
            int sub = openat(dirfd(dp), de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
            if (sub < 0) {
                policy_err(ws->err, ws->errlen, "cannot open directory %s: %s", rel, strerror(errno));
                free(rel);
                rc = -1;
                break;
            }
            rc = walk_dir(ws, sub, rel, depth + 1);
            free(rel);
            if (rc != 0) break;
        } else if (S_ISLNK(st.st_mode)) {
            char target[4096];
            ssize_t r = readlinkat(dirfd(dp), de->d_name, target, sizeof target);
            if (r < 0 || (size_t)r >= sizeof target) {
                policy_err(ws->err, ws->errlen, "cannot read symlink %s", rel);
                free(rel);
                rc = -1;
                break;
            }
            target[r] = '\0';
            if (memchr(target, '\0', (size_t)r) || !tl_symlink_confined(rel, target, NULL, 0)) {
                policy_err(ws->err, ws->errlen, "symlink escapes bundle root: %s -> %s", rel, target);
                free(rel);
                rc = -1;
                break;
            }
            rc = record_link(ws, rel, target);
            free(rel);
            if (rc != 0) break;
        } else if (S_ISREG(st.st_mode)) {
            free(rel);
        } else {
            policy_err(ws->err, ws->errlen, "disallowed special file in bundle: %s", rel);
            free(rel);
            rc = -1;
            break;
        }
    }
    closedir(dp);
    return rc;
}

int tl_validate_bundle_symlinks(const char *bundle_root, char *err, size_t errlen) {
    if (err && errlen) err[0] = '\0';
    if (!bundle_root || !bundle_root[0]) {
        policy_err(err, errlen, "empty bundle path");
        return -1;
    }
    int root_fd = open(bundle_root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (root_fd < 0) {
        policy_err(err, errlen, "cannot open bundle root %s: %s", bundle_root, strerror(errno));
        return -1;
    }
    WalkState ws = {0};
    ws.err = err;
    ws.errlen = errlen;
    int rc = walk_dir(&ws, root_fd, "", 0);
    if (rc == 0 && ws.nlinks > 0) {
        qsort(ws.links, ws.nlinks, sizeof *ws.links, link_cmp);
        for (size_t i = 0; i < ws.nlinks; i++) {
            if (!verify_link_chain(&ws, &ws.links[i])) {
                policy_err(err, errlen, "symlink chain escapes or loops: %s", ws.links[i].rel);
                rc = -1;
                break;
            }
        }
    }
    for (size_t i = 0; i < ws.nlinks; i++) {
        free(ws.links[i].rel);
        free(ws.links[i].target);
    }
    free(ws.links);
    return rc;
}

static uint32_t fnv1a_update(uint32_t h, const char *s) {
    if (!s) return h;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    return h;
}

static int is_id_safe(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
}

int tl_safe_app_id(const char *bundle_id, const char *bundle_name, char *out, size_t out_cap) {
    if (!out || out_cap < 16) return -1;
    size_t max_len = out_cap - 1;
    if (max_len > POLICY_MAX_APP_ID) max_len = POLICY_MAX_APP_ID;

    int used_fallback = !(bundle_id && bundle_id[0]);
    const char *src = used_fallback ? (bundle_name && bundle_name[0] ? bundle_name : "app") : bundle_id;

    uint32_t hash = 2166136261u;
    hash = fnv1a_update(hash, used_fallback ? bundle_name : bundle_id);

    char san[POLICY_MAX_APP_ID + 1];
    size_t slen = 0;
    int modified = 0;
    int prev_dot = 0;
    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        char ch;
        if (is_id_safe(*p)) {
            ch = (char)*p;
        } else {
            ch = '-';
            modified = 1;
        }
        if (slen == 0 && (ch == '.' || ch == '-')) {
            modified = 1;
            continue;
        }
        if (ch == '.' && prev_dot) {
            ch = '-';
            modified = 1;
        }
        prev_dot = (ch == '.');
        if (slen < POLICY_MAX_APP_ID) san[slen++] = ch;
        else modified = 1;
    }
    if (slen == 0) {
        memcpy(san, "app", 3);
        slen = 3;
        modified = 1;
    }
    san[slen] = '\0';

    int need_hash = used_fallback || modified || slen > max_len;
    if (!need_hash) {
        memcpy(out, san, slen + 1);
        return 0;
    }

    char suffix[16];
    int suff_len = snprintf(suffix, sizeof suffix, "-%08x", hash);
    if (suff_len < 0 || (size_t)suff_len >= max_len) {
        snprintf(out, out_cap, "a-%08x", hash);
        return 0;
    }
    size_t base_max = max_len - (size_t)suff_len;
    size_t base_len = slen < base_max ? slen : base_max;
    while (base_len > 0 && san[base_len - 1] == '-') base_len--;
    if (base_len == 0) {
        const char *fb = "app";
        size_t fl = strlen(fb);
        if (fl > base_max) fl = base_max;
        memcpy(out, fb, fl);
        base_len = fl;
    } else {
        memcpy(out, san, base_len);
    }
    memcpy(out + base_len, suffix, (size_t)suff_len + 1);
    return 0;
}

static uint32_t read_be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

int tl_icns_find_best_png(const uint8_t *data, size_t len, size_t *out_off, size_t *out_len) {
    static const uint8_t png_sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    static const char *const rank[] = {"ic10", "ic09", "ic14", "ic08", "ic13", "ic07", "ic12", "ic11"};
    if (!data || len < 8 || memcmp(data, "icns", 4) != 0) return -1;
    uint32_t total = read_be32(data + 4);
    if (total < 8 || total > len) return -1;

    size_t best_rank = sizeof rank / sizeof rank[0];
    size_t best_off = 0, best_len = 0;

    size_t pos = 8;
    while (pos < total) {
        if (total - pos < 8) return -1;
        const uint8_t *hdr = data + pos;
        uint32_t csize = read_be32(hdr + 4);
        if (csize < 8 || csize > total - pos) return -1;
        size_t plen = (size_t)csize - 8;
        if (plen >= 8 && memcmp(hdr + 8, png_sig, 8) == 0) {
            for (size_t r = 0; r < best_rank; r++) {
                if (memcmp(hdr, rank[r], 4) == 0) {
                    best_rank = r;
                    best_off = pos + 8;
                    best_len = plen;
                    break;
                }
            }
        }
        pos += csize;
    }

    if (best_rank == sizeof rank / sizeof rank[0]) return -1;
    if (out_off) *out_off = best_off;
    if (out_len) *out_len = best_len;
    return 0;
}

static int ascii_ieq_span(const char *a, size_t alen, const char *b) {
    size_t blen = strlen(b);
    if (alen != blen) return 0;
    for (size_t i = 0; i < alen; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + ('a' - 'A'));
        if (ca != cb) return 0;
    }
    return 1;
}

int tl_guest_path_blocked(const char *path) {
    if (!path || !path[0]) return 0;
    /* Normalize path segments on the stack to catch traversal like Mac Apps/../Machines/disk.img. */
    Seg segs[128];
    size_t depth = 0;
    const char *p = path;
    while (*p) {
        while (*p == '/' || *p == '\\') p++;
        if (!*p) break;
        const char *seg = p;
        size_t slen = 0;
        while (*p && *p != '/' && *p != '\\') {
            p++;
            slen++;
        }
        if (slen == 1 && seg[0] == '.') {
            continue;
        }
        if (slen == 2 && seg[0] == '.' && seg[1] == '.') {
            if (depth > 0) depth--;
            continue;
        }
        if (depth >= 128) return 1; /* fail closed on absurdly deep paths */
        segs[depth].ptr = seg;
        segs[depth].len = slen;
        depth++;
    }
    for (size_t i = 0; i < depth; i++) {
        if (ascii_ieq_span(segs[i].ptr, segs[i].len, "pairingFile.plist")) {
            return 1;
        }
        if (i + 1 < depth && ascii_ieq_span(segs[i].ptr, segs[i].len, "Documents")) {
            if (ascii_ieq_span(segs[i + 1].ptr, segs[i + 1].len, "Machines") ||
                ascii_ieq_span(segs[i + 1].ptr, segs[i + 1].len, "StikJIT")) {
                return 1;
            }
        }
    }
    return 0;
}

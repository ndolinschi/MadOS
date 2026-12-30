/* SPDX-License-Identifier: GPL-2.0-or-later */
#if !defined(__APPLE__) && !defined(_XOPEN_SOURCE) && !defined(_GNU_SOURCE)
#define _XOPEN_SOURCE 700
#endif

#include "zip_import.h"
#include "tl_policy.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

enum {
    ZIP_MAX_ENTRIES = 50000,
    ZIP_MAX_DEPTH = 32,
    ZIP_MAX_RATIO = 200,
    ZIP_MAX_CD_BYTES = 64u << 20,
    ZIP_MAX_SYMLINK_LEN = 4095,
    ZIP_IO_CHUNK = 65536,
};

#define ZIP_MAX_FILE_BYTES (2ULL << 30)
#define ZIP_MAX_TOTAL_BYTES (4ULL << 30)
#define ZIP_RATIO_THRESHOLD (1ULL << 20)

static void zerr(char *err, size_t errlen, const char *fmt, ...) {
    if (!err || !errlen) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
}

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int pread_full(int fd, void *buf, size_t len, uint64_t off) {
    uint8_t *p = buf;
    size_t done = 0;
    while (done < len) {
        ssize_t r = pread(fd, p + done, len - done, (off_t)(off + done));
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        done += (size_t)r;
    }
    return 0;
}

static int write_full(int fd, const void *buf, size_t len) {
    const uint8_t *p = buf;
    size_t done = 0;
    while (done < len) {
        ssize_t w = write(fd, p + done, len - done);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        done += (size_t)w;
    }
    return 0;
}

static char *zstrdup(const char *s) {
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

static char *zjoin(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    char *p = malloc(la + 1 + lb + 1);
    if (!p) return NULL;
    memcpy(p, a, la);
    p[la] = '/';
    memcpy(p + la + 1, b, lb + 1);
    return p;
}

static int remove_tree_fd(int dir_fd) {
    DIR *dp = fdopendir(dir_fd);
    if (!dp) { close(dir_fd); return -1; }
    int rc = 0;
    for (;;) {
        errno = 0;
        struct dirent *de = readdir(dp);
        if (!de) { if (errno) rc = -1; break; }
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        struct stat st;
        if (fstatat(dirfd(dp), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) { rc = -1; continue; }
        if (S_ISDIR(st.st_mode)) {
            int sub = openat(dirfd(dp), de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
            if (sub < 0) { rc = -1; continue; }
            if (remove_tree_fd(sub) != 0) rc = -1;
            if (unlinkat(dirfd(dp), de->d_name, AT_REMOVEDIR) != 0) rc = -1;
        } else {
            if (unlinkat(dirfd(dp), de->d_name, 0) != 0) rc = -1;
        }
    }
    closedir(dp);
    return rc;
}

static void remove_tree_path(const char *path) {
    if (!path) return;
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        if (fd >= 0) remove_tree_fd(fd);
        rmdir(path);
    } else {
        unlink(path);
    }
}

typedef struct ZipEntry {
    char *name;         /* normalized without trailing '/' */
    uint16_t method;
    uint32_t crc32;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint32_t local_off;
    uint16_t mode;
    int is_dir;
    int is_lnk;
    int is_macosx;
} ZipEntry;

typedef struct PendingLink {
    char *rel_path;
    char *target;
} PendingLink;

typedef struct PendingMode {
    char *rel_path;
    uint16_t mode;
} PendingMode;

static int is_app_name(const char *s, size_t n) {
    return n >= 5 && memcmp(s + n - 4, ".app", 4) == 0;
}

/* Validates ZIP entry path strictly against zip-slip and normalizes trailing '/'. */
static int validate_zip_path(const char *raw, size_t rlen, int *out_is_dir, char **out_clean) {
    if (rlen == 0 || memchr(raw, '\0', rlen)) return 0;
    if (raw[0] == '/') return 0;
    int is_dir = (raw[rlen - 1] == '/');
    size_t len = is_dir ? rlen - 1 : rlen;
    if (len == 0) return 0;

    size_t depth = 0;
    size_t i = 0;
    while (i < len) {
        size_t start = i;
        while (i < len && raw[i] != '/') {
            unsigned char c = (unsigned char)raw[i];
            if (c == '\\' || c < 0x20 || c == 0x7f) return 0;
            i++;
        }
        size_t slen = i - start;
        if (slen == 0 || slen > 255) return 0;
        char seg[256];
        memcpy(seg, raw + start, slen);
        seg[slen] = '\0';
        if (!tl_entry_name_valid(seg)) return 0;
        if (++depth > ZIP_MAX_DEPTH) return 0;
        if (i < len) {
            i++;
            if (i == len) return 0; /* multiple trailing slashes */
        }
    }

    char *clean = malloc(len + 1);
    if (!clean) return 0;
    memcpy(clean, raw, len);
    clean[len] = '\0';
    *out_is_dir = is_dir;
    *out_clean = clean;
    return 1;
}

static int find_eocd(int fd, uint64_t fsize, uint64_t *cd_off, uint64_t *cd_size, uint32_t *nentries, char *err, size_t errlen) {
    if (fsize < 22) { zerr(err, errlen, "not a valid ZIP archive"); return -1; }
    size_t search = fsize < 65557 ? (size_t)fsize : 65557;
    uint8_t *tail = malloc(search);
    if (!tail) { zerr(err, errlen, "out of memory"); return -1; }
    uint64_t base = fsize - search;
    if (pread_full(fd, tail, search, base) != 0) {
        free(tail);
        zerr(err, errlen, "cannot read ZIP trailer");
        return -1;
    }
    int found = 0;
    for (size_t i = search - 22 + 1; i-- > 0;) {
        if (le32(tail + i) == 0x06054b50u) {
            uint16_t clen = le16(tail + i + 20);
            if (base + i + 22 + clen == fsize) {
                uint16_t disk_no = le16(tail + i + 4);
                uint16_t cd_disk = le16(tail + i + 6);
                uint16_t ent_disk = le16(tail + i + 8);
                uint16_t ent_total = le16(tail + i + 10);
                uint32_t csize = le32(tail + i + 12);
                uint32_t coff = le32(tail + i + 16);
                if (ent_total == 0xffffu || csize == 0xffffffffu || coff == 0xffffffffu) {
                    free(tail);
                    zerr(err, errlen, "ZIP64 archives are not supported");
                    return -1;
                }
                if (disk_no != 0 || cd_disk != 0 || ent_disk != ent_total) {
                    free(tail);
                    zerr(err, errlen, "multi-disk ZIP archives are not supported");
                    return -1;
                }
                *cd_off = coff;
                *cd_size = csize;
                *nentries = ent_total;
                found = 1;
                break;
            }
        }
    }
    free(tail);
    if (!found) { zerr(err, errlen, "ZIP end-of-central-directory not found"); return -1; }
    if (*nentries > ZIP_MAX_ENTRIES) { zerr(err, errlen, "ZIP exceeds max entry count"); return -1; }
    if (*cd_size > ZIP_MAX_CD_BYTES || *cd_off > fsize || *cd_size > fsize - *cd_off) {
        zerr(err, errlen, "ZIP central directory is invalid");
        return -1;
    }
    return 0;
}

static int parse_cd(int fd, uint64_t fsize, ZipEntry **out_entries, size_t *out_count, char *err, size_t errlen) {
    uint64_t cd_off = 0, cd_size = 0;
    uint32_t expected = 0;
    if (find_eocd(fd, fsize, &cd_off, &cd_size, &expected, err, errlen) != 0) return -1;
    if (expected == 0) { *out_entries = NULL; *out_count = 0; return 0; }
    uint8_t *cd = malloc((size_t)cd_size);
    if (!cd) { zerr(err, errlen, "out of memory"); return -1; }
    if (pread_full(fd, cd, (size_t)cd_size, cd_off) != 0) {
        free(cd);
        zerr(err, errlen, "cannot read ZIP central directory");
        return -1;
    }
    ZipEntry *entries = calloc(expected, sizeof *entries);
    if (!entries) { free(cd); zerr(err, errlen, "out of memory"); return -1; }

    size_t pos = 0;
    uint64_t total_uncomp = 0;
    size_t count = 0;
    for (uint32_t i = 0; i < expected; i++) {
        if (cd_size - pos < 46 || le32(cd + pos) != 0x02014b50u) {
            zerr(err, errlen, "corrupt ZIP central directory entry");
            goto fail;
        }
        uint16_t ver_made = le16(cd + pos + 4);
        uint16_t flags = le16(cd + pos + 8);
        uint16_t method = le16(cd + pos + 10);
        uint32_t crc = le32(cd + pos + 16);
        uint32_t csize = le32(cd + pos + 20);
        uint32_t usize = le32(cd + pos + 24);
        uint16_t nlen = le16(cd + pos + 28);
        uint16_t elen = le16(cd + pos + 30);
        uint16_t clen = le16(cd + pos + 32);
        uint32_t ext_attr = le32(cd + pos + 38);
        uint32_t lhoff = le32(cd + pos + 42);
        pos += 46;
        if (cd_size - pos < (uint64_t)nlen + elen + clen) {
            zerr(err, errlen, "truncated ZIP central directory entry");
            goto fail;
        }
        if (flags & 1u) {
            zerr(err, errlen, "encrypted ZIP entries are not supported");
            goto fail;
        }
        if (method != 0 && method != 8) {
            zerr(err, errlen, "unsupported ZIP compression method %u", method);
            goto fail;
        }
        if (csize == 0xffffffffu || usize == 0xffffffffu || lhoff == 0xffffffffu) {
            zerr(err, errlen, "ZIP64 entries are not supported");
            goto fail;
        }
        if ((uint64_t)usize > ZIP_MAX_FILE_BYTES) {
            zerr(err, errlen, "ZIP entry exceeds maximum file size");
            goto fail;
        }
        if ((uint64_t)usize > ZIP_RATIO_THRESHOLD && (csize == 0 || (uint64_t)usize / csize > ZIP_MAX_RATIO)) {
            zerr(err, errlen, "ZIP bomb detected (compression ratio exceeds limit)");
            goto fail;
        }
        if ((uint64_t)usize > ZIP_MAX_TOTAL_BYTES - total_uncomp) {
            zerr(err, errlen, "ZIP exceeds maximum unpacked size");
            goto fail;
        }
        total_uncomp += usize;

        int is_dir = 0;
        char *clean = NULL;
        if (!validate_zip_path((const char *)cd + pos, nlen, &is_dir, &clean)) {
            zerr(err, errlen, "unsafe path in ZIP archive");
            goto fail;
        }
        pos += (size_t)nlen + elen + clen;

        uint16_t mode = 0;
        int is_lnk = 0;
        if ((ver_made >> 8) == 3 || ((ext_attr >> 16) & S_IFMT) != 0) {
            mode = (uint16_t)(ext_attr >> 16);
            mode_t ftype = mode & S_IFMT;
            if (ftype == S_IFLNK) {
                is_lnk = 1;
                is_dir = 0;
            } else if (ftype == S_IFDIR) {
                is_dir = 1;
            } else if (ftype != 0 && ftype != S_IFREG) {
                free(clean);
                zerr(err, errlen, "disallowed special file in ZIP archive");
                goto fail;
            }
        }
        int is_macosx = !strcmp(clean, "__MACOSX") || !strncmp(clean, "__MACOSX/", 9);
        entries[count++] = (ZipEntry){
            .name = clean,
            .method = method,
            .crc32 = crc,
            .comp_size = csize,
            .uncomp_size = usize,
            .local_off = lhoff,
            .mode = mode & 07777u,
            .is_dir = is_dir,
            .is_lnk = is_lnk,
            .is_macosx = is_macosx,
        };
    }
    free(cd);
    *out_entries = entries;
    *out_count = count;
    return 0;

fail:
    free(cd);
    for (size_t i = 0; i < count; i++) free(entries[i].name);
    free(entries);
    return -1;
}

static int locate_entry_data(int fd, uint64_t fsize, const ZipEntry *e, uint64_t *data_off, char *err, size_t errlen) {
    uint8_t lh[30];
    if ((uint64_t)e->local_off > fsize || 30 > fsize - e->local_off || pread_full(fd, lh, 30, e->local_off) != 0) {
        zerr(err, errlen, "cannot read ZIP local header for %s", e->name);
        return -1;
    }
    if (le32(lh) != 0x04034b50u) {
        zerr(err, errlen, "invalid ZIP local header for %s", e->name);
        return -1;
    }
    uint16_t nlen = le16(lh + 26);
    uint16_t elen = le16(lh + 28);
    uint64_t off = (uint64_t)e->local_off + 30 + nlen + elen;
    if (off > fsize || e->comp_size > fsize - off) {
        zerr(err, errlen, "ZIP entry %s data out of bounds", e->name);
        return -1;
    }
    *data_off = off;
    return 0;
}

static int extract_stream_to_cb(int fd, uint64_t data_off, const ZipEntry *e, uint64_t *total_written,
                                int (*sink)(void *ctx, const uint8_t *buf, size_t len), void *ctx,
                                char *err, size_t errlen) {
    uint8_t *inbuf = malloc(ZIP_IO_CHUNK);
    uint8_t *outbuf = e->method == 8 ? malloc(ZIP_IO_CHUNK) : NULL;
    if (!inbuf || (e->method == 8 && !outbuf)) {
        free(inbuf);
        free(outbuf);
        zerr(err, errlen, "out of memory");
        return -1;
    }

    uLong crc = crc32(0L, Z_NULL, 0);
    uint64_t comp_rem = e->comp_size;
    uint64_t comp_pos = data_off;
    uint64_t written = 0;
    int rc = 0;

    if (e->method == 0) {
        if (e->comp_size != e->uncomp_size) {
            zerr(err, errlen, "stored ZIP entry size mismatch for %s", e->name);
            rc = -1;
        }
        while (rc == 0 && comp_rem > 0) {
            size_t want = comp_rem < ZIP_IO_CHUNK ? (size_t)comp_rem : ZIP_IO_CHUNK;
            if (pread_full(fd, inbuf, want, comp_pos) != 0) {
                zerr(err, errlen, "read error for ZIP entry %s", e->name);
                rc = -1;
                break;
            }
            if (want > ZIP_MAX_TOTAL_BYTES - *total_written) {
                zerr(err, errlen, "ZIP exceeds maximum unpacked size");
                rc = -1;
                break;
            }
            if (sink(ctx, inbuf, want) != 0) { rc = -1; break; }
            crc = crc32(crc, inbuf, (uInt)want);
            comp_pos += want;
            comp_rem -= want;
            written += want;
            *total_written += want;
        }
    } else {
        z_stream z = {0};
        if (inflateInit2(&z, -15) != Z_OK) {
            zerr(err, errlen, "zlib inflateInit2 failed");
            rc = -1;
        } else {
            int ended = 0;
            while (rc == 0 && !ended) {
                if (z.avail_in == 0 && comp_rem > 0) {
                    size_t want = comp_rem < ZIP_IO_CHUNK ? (size_t)comp_rem : ZIP_IO_CHUNK;
                    if (pread_full(fd, inbuf, want, comp_pos) != 0) {
                        zerr(err, errlen, "read error for ZIP entry %s", e->name);
                        rc = -1;
                        break;
                    }
                    comp_pos += want;
                    comp_rem -= want;
                    z.next_in = inbuf;
                    z.avail_in = (uInt)want;
                }
                z.next_out = outbuf;
                z.avail_out = ZIP_IO_CHUNK;
                int zr = inflate(&z, comp_rem == 0 ? Z_FINISH : Z_NO_FLUSH);
                size_t got = ZIP_IO_CHUNK - z.avail_out;
                if (got > 0) {
                    if (got > ZIP_MAX_FILE_BYTES - written || written + got > e->uncomp_size) {
                        zerr(err, errlen, "ZIP bomb detected (output exceeds declared size for %s)", e->name);
                        rc = -1;
                        break;
                    }
                    if (got > ZIP_MAX_TOTAL_BYTES - *total_written) {
                        zerr(err, errlen, "ZIP exceeds maximum unpacked size");
                        rc = -1;
                        break;
                    }
                    uint64_t next_w = written + got;
                    if (next_w > ZIP_RATIO_THRESHOLD && (e->comp_size == 0 || next_w / e->comp_size > ZIP_MAX_RATIO)) {
                        zerr(err, errlen, "ZIP bomb detected (compression ratio exceeds limit)");
                        rc = -1;
                        break;
                    }
                    if (sink(ctx, outbuf, got) != 0) { rc = -1; break; }
                    crc = crc32(crc, outbuf, (uInt)got);
                    written = next_w;
                    *total_written += got;
                }
                if (zr == Z_STREAM_END) {
                    ended = 1;
                } else if (zr != Z_OK && zr != Z_BUF_ERROR) {
                    zerr(err, errlen, "corrupt deflate stream for %s", e->name);
                    rc = -1;
                } else if (got == 0 && z.avail_in == 0 && comp_rem == 0) {
                    zerr(err, errlen, "truncated deflate stream for %s", e->name);
                    rc = -1;
                }
            }
            inflateEnd(&z);
        }
    }

    free(inbuf);
    free(outbuf);
    if (rc == 0) {
        if (written != e->uncomp_size) {
            zerr(err, errlen, "ZIP entry %s unpacked size mismatch", e->name);
            return -1;
        }
        if ((uint32_t)crc != e->crc32) {
            zerr(err, errlen, "ZIP entry %s checksum mismatch", e->name);
            return -1;
        }
    }
    return rc;
}

static int fd_sink(void *ctx, const uint8_t *buf, size_t len) {
    int fd = *(int *)ctx;
    return write_full(fd, buf, len);
}

typedef struct MemSink {
    uint8_t *buf;
    size_t len, cap;
} MemSink;

static int mem_sink(void *ctx, const uint8_t *buf, size_t len) {
    MemSink *m = ctx;
    if (len > m->cap - m->len) return -1;
    memcpy(m->buf + m->len, buf, len);
    m->len += len;
    return 0;
}

/* Opens/creates parent directories of rel_path under root_fd using O_NOFOLLOW.
   Returns an open fd for the parent directory, and points *out_base to the final segment. */
static int open_parent_ensure(int root_fd, const char *rel_path, const char **out_base, char *err, size_t errlen) {
    int cur = dup(root_fd);
    if (cur < 0) { zerr(err, errlen, "dup failed: %s", strerror(errno)); return -1; }
    const char *p = rel_path;
    for (;;) {
        const char *slash = strchr(p, '/');
        if (!slash) {
            *out_base = p;
            return cur;
        }
        size_t slen = (size_t)(slash - p);
        char seg[256];
        if (slen == 0 || slen >= sizeof seg) { close(cur); zerr(err, errlen, "invalid path segment"); return -1; }
        memcpy(seg, p, slen);
        seg[slen] = '\0';
        if (mkdirat(cur, seg, 0700) != 0 && errno != EEXIST) {
            zerr(err, errlen, "mkdirat failed for %s: %s", seg, strerror(errno));
            close(cur);
            return -1;
        }
        int next = openat(cur, seg, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        close(cur);
        if (next < 0) {
            zerr(err, errlen, "openat failed for %s: %s", seg, strerror(errno));
            return -1;
        }
        cur = next;
        p = slash + 1;
    }
}

typedef struct AppTarget {
    char *prefix;   /* e.g. "Foo.app" or "Wrapper/Foo.app" */
    char *app_name; /* e.g. "Foo.app" */
} AppTarget;

static int add_app_target(AppTarget **apps, size_t *napps, size_t *cap, const char *prefix, const char *app_name) {
    for (size_t i = 0; i < *napps; i++) {
        if (!strcmp((*apps)[i].prefix, prefix)) return 0;
    }
    if (*napps == *cap) {
        size_t ncap = *cap ? *cap * 2 : 4;
        AppTarget *n = realloc(*apps, ncap * sizeof *n);
        if (!n) return -1;
        *apps = n;
        *cap = ncap;
    }
    char *p = zstrdup(prefix);
    char *a = zstrdup(app_name);
    if (!p || !a) { free(p); free(a); return -1; }
    (*apps)[(*napps)++] = (AppTarget){p, a};
    return 0;
}

static int find_app_targets(const ZipEntry *entries, size_t count, AppTarget **out_apps, size_t *out_napps, char *err, size_t errlen) {
    AppTarget *apps = NULL;
    size_t napps = 0, cap = 0;

    /* Pass 1: look for top-level .app bundles. */
    for (size_t i = 0; i < count; i++) {
        if (entries[i].is_macosx) continue;
        const char *name = entries[i].name;
        const char *slash = strchr(name, '/');
        size_t flen = slash ? (size_t)(slash - name) : strlen(name);
        if (is_app_name(name, flen) && (slash != NULL || entries[i].is_dir)) {
            char seg[256];
            if (flen >= sizeof seg) continue;
            memcpy(seg, name, flen);
            seg[flen] = '\0';
            if (add_app_target(&apps, &napps, &cap, seg, seg) != 0) goto oom;
        }
    }
    if (napps > 0) { *out_apps = apps; *out_napps = napps; return 0; }

    /* Pass 2: allow .app bundles inside one single wrapper directory. */
    char wrapper[256] = "";
    int single_wrapper = 1;
    for (size_t i = 0; i < count; i++) {
        if (entries[i].is_macosx) continue;
        const char *name = entries[i].name;
        const char *slash = strchr(name, '/');
        if (!slash) {
            if (!entries[i].is_dir) { single_wrapper = 0; break; }
            if (!wrapper[0]) {
                size_t flen = strlen(name);
                if (flen >= sizeof wrapper) { single_wrapper = 0; break; }
                memcpy(wrapper, name, flen + 1);
            } else if (strcmp(wrapper, name) != 0) {
                single_wrapper = 0;
                break;
            }
            continue;
        }
        size_t flen = (size_t)(slash - name);
        if (flen >= sizeof wrapper) { single_wrapper = 0; break; }
        if (!wrapper[0]) {
            memcpy(wrapper, name, flen);
            wrapper[flen] = '\0';
        } else if (strlen(wrapper) != flen || memcmp(wrapper, name, flen) != 0) {
            single_wrapper = 0;
            break;
        }
    }
    if (single_wrapper && wrapper[0]) {
        for (size_t i = 0; i < count; i++) {
            if (entries[i].is_macosx) continue;
            const char *name = entries[i].name;
            const char *slash = strchr(name, '/');
            if (!slash) continue;
            const char *sub = slash + 1;
            const char *slash2 = strchr(sub, '/');
            size_t slen = slash2 ? (size_t)(slash2 - sub) : strlen(sub);
            if (is_app_name(sub, slen) && (slash2 != NULL || entries[i].is_dir)) {
                char seg[256];
                if (slen >= sizeof seg) continue;
                memcpy(seg, sub, slen);
                seg[slen] = '\0';
                char *prefix = zjoin(wrapper, seg);
                if (!prefix || add_app_target(&apps, &napps, &cap, prefix, seg) != 0) {
                    free(prefix);
                    goto oom;
                }
                free(prefix);
            }
        }
    }

    *out_apps = apps;
    *out_napps = napps;
    return 0;

oom:
    for (size_t i = 0; i < napps; i++) { free(apps[i].prefix); free(apps[i].app_name); }
    free(apps);
    zerr(err, errlen, "out of memory");
    return -1;
}

static int commit_staged_dir(const char *dest_dir, const char *stage_path, const char *app_name, char *err, size_t errlen) {
    char *final_path = zjoin(dest_dir, app_name);
    if (!final_path) { zerr(err, errlen, "out of memory"); return -1; }

    struct stat st;
    int exists = (lstat(final_path, &st) == 0);
    if (!exists && errno != ENOENT) {
        zerr(err, errlen, "lstat failed for %s: %s", final_path, strerror(errno));
        free(final_path);
        return -1;
    }
    if (exists && !S_ISDIR(st.st_mode)) {
        zerr(err, errlen, "destination %s exists and is not a directory", final_path);
        free(final_path);
        return -1;
    }

    if (!exists) {
        if (rename(stage_path, final_path) != 0) {
            zerr(err, errlen, "rename failed for %s: %s", final_path, strerror(errno));
            free(final_path);
            return -1;
        }
        free(final_path);
        return 0;
    }

    char *backup_tmpl = zjoin(dest_dir, ".tlold.XXXXXX");
    if (!backup_tmpl) { free(final_path); zerr(err, errlen, "out of memory"); return -1; }
    char *backup_path = mkdtemp(backup_tmpl);
    if (!backup_path) {
        zerr(err, errlen, "mkdtemp backup failed: %s", strerror(errno));
        free(backup_tmpl);
        free(final_path);
        return -1;
    }
    if (rename(final_path, backup_path) != 0) {
        zerr(err, errlen, "cannot move existing %s aside: %s", final_path, strerror(errno));
        rmdir(backup_path);
        free(backup_tmpl);
        free(final_path);
        return -1;
    }
    if (rename(stage_path, final_path) != 0) {
        int e = errno;
        (void)rename(backup_path, final_path);
        zerr(err, errlen, "cannot commit %s: %s", final_path, strerror(e));
        free(backup_tmpl);
        free(final_path);
        return -1;
    }
    remove_tree_path(backup_path);
    free(backup_tmpl);
    free(final_path);
    return 0;
}

static int import_one_app(int zip_fd, uint64_t fsize, const ZipEntry *entries, size_t count,
                          const AppTarget *app, const char *dest_dir, uint64_t *total_written,
                          char *err, size_t errlen) {
    if (!tl_entry_name_valid(app->app_name)) {
        zerr(err, errlen, "invalid app bundle name");
        return -1;
    }
    char *stage_tmpl = zjoin(dest_dir, ".tlzip.XXXXXX");
    if (!stage_tmpl) { zerr(err, errlen, "out of memory"); return -1; }
    char *stage_path = mkdtemp(stage_tmpl);
    if (!stage_path) {
        zerr(err, errlen, "mkdtemp failed: %s", strerror(errno));
        free(stage_tmpl);
        return -1;
    }
    int stage_fd = open(stage_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (stage_fd < 0) {
        zerr(err, errlen, "cannot open staging directory: %s", strerror(errno));
        remove_tree_path(stage_path);
        free(stage_tmpl);
        return -1;
    }

    PendingLink *links = NULL;
    size_t nlinks = 0, caplinks = 0;
    PendingMode *modes = NULL;
    size_t nmodes = 0, capmodes = 0;
    size_t plen = strlen(app->prefix);
    int rc = 0;

    /* Pass 1: directories and regular files; defer confined symlinks. */
    for (size_t i = 0; i < count && rc == 0; i++) {
        const ZipEntry *e = &entries[i];
        if (e->is_macosx) continue;
        if (strncmp(e->name, app->prefix, plen) != 0) continue;
        if (e->name[plen] == '\0') continue; /* root .app dir itself */
        if (e->name[plen] != '/') continue;
        const char *rel = e->name + plen + 1;

        const char *base = NULL;
        int pfd = open_parent_ensure(stage_fd, rel, &base, err, errlen);
        if (pfd < 0) { rc = -1; break; }

        if (e->is_dir) {
            if (mkdirat(pfd, base, 0700) != 0 && errno != EEXIST) {
                zerr(err, errlen, "mkdirat failed for %s: %s", rel, strerror(errno));
                close(pfd);
                rc = -1;
                break;
            }
            close(pfd);
            if (e->mode) {
                if (nmodes == capmodes) {
                    size_t ncap = capmodes ? capmodes * 2 : 32;
                    PendingMode *nm = realloc(modes, ncap * sizeof *nm);
                    if (!nm) { zerr(err, errlen, "out of memory"); rc = -1; break; }
                    modes = nm;
                    capmodes = ncap;
                }
                char *dr = zstrdup(rel);
                if (!dr) { zerr(err, errlen, "out of memory"); rc = -1; break; }
                modes[nmodes++] = (PendingMode){dr, e->mode};
            }
        } else if (e->is_lnk) {
            close(pfd);
            if (e->uncomp_size == 0 || e->uncomp_size > ZIP_MAX_SYMLINK_LEN) {
                zerr(err, errlen, "invalid symlink length for %s", rel);
                rc = -1;
                break;
            }
            uint64_t data_off = 0;
            if (locate_entry_data(zip_fd, fsize, e, &data_off, err, errlen) != 0) { rc = -1; break; }
            uint8_t target_buf[ZIP_MAX_SYMLINK_LEN + 1];
            MemSink ms = {target_buf, 0, e->uncomp_size};
            if (extract_stream_to_cb(zip_fd, data_off, e, total_written, mem_sink, &ms, err, errlen) != 0) {
                rc = -1;
                break;
            }
            target_buf[ms.len] = '\0';
            if (memchr(target_buf, '\0', ms.len) || !tl_symlink_confined(rel, (const char *)target_buf, NULL, 0)) {
                zerr(err, errlen, "symlink escapes bundle root: %s -> %s", rel, (const char *)target_buf);
                rc = -1;
                break;
            }
            if (nlinks == caplinks) {
                size_t ncap = caplinks ? caplinks * 2 : 32;
                PendingLink *nl = realloc(links, ncap * sizeof *nl);
                if (!nl) { zerr(err, errlen, "out of memory"); rc = -1; break; }
                links = nl;
                caplinks = ncap;
            }
            char *lr = zstrdup(rel);
            char *lt = zstrdup((const char *)target_buf);
            if (!lr || !lt) { free(lr); free(lt); zerr(err, errlen, "out of memory"); rc = -1; break; }
            links[nlinks++] = (PendingLink){lr, lt};
        } else {
            uint64_t data_off = 0;
            if (locate_entry_data(zip_fd, fsize, e, &data_off, err, errlen) != 0) {
                close(pfd);
                rc = -1;
                break;
            }
            int out_fd = openat(pfd, base, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
            close(pfd);
            if (out_fd < 0) {
                zerr(err, errlen, "cannot create %s: %s", rel, strerror(errno));
                rc = -1;
                break;
            }
            rc = extract_stream_to_cb(zip_fd, data_off, e, total_written, fd_sink, &out_fd, err, errlen);
            if (rc == 0) {
                uint16_t mode = e->mode ? (uint16_t)(e->mode & ~(S_ISUID | S_ISGID)) : 0644;
                (void)fchmod(out_fd, mode);
            }
            if (close(out_fd) != 0 && rc == 0) {
                zerr(err, errlen, "close failed for %s: %s", rel, strerror(errno));
                rc = -1;
            }
        }
    }

    /* Pass 2: create deferred confined symlinks. */
    for (size_t i = 0; i < nlinks && rc == 0; i++) {
        const char *base = NULL;
        int pfd = open_parent_ensure(stage_fd, links[i].rel_path, &base, err, errlen);
        if (pfd < 0) { rc = -1; break; }
        if (symlinkat(links[i].target, pfd, base) != 0) {
            zerr(err, errlen, "symlinkat failed for %s: %s", links[i].rel_path, strerror(errno));
            rc = -1;
        }
        close(pfd);
    }

    if (rc == 0) rc = tl_validate_bundle_symlinks(stage_path, err, errlen);

    /* Apply deferred directory modes (keep owner rwx so cleanup and use always work). */
    for (size_t i = nmodes; i-- > 0 && rc == 0;) {
        int dfd = openat(stage_fd, modes[i].rel_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        if (dfd >= 0) {
            (void)fchmod(dfd, ((modes[i].mode & 07777u) & ~(S_ISUID | S_ISGID)) | 0700u);
            close(dfd);
        }
    }

    close(stage_fd);
    for (size_t i = 0; i < nlinks; i++) { free(links[i].rel_path); free(links[i].target); }
    free(links);
    for (size_t i = 0; i < nmodes; i++) free(modes[i].rel_path);
    free(modes);

    if (rc == 0) rc = commit_staged_dir(dest_dir, stage_path, app->app_name, err, errlen);
    if (rc != 0) remove_tree_path(stage_path);
    free(stage_tmpl);
    return rc;
}

int tl_zip_import(const char *zip_path, const char *dest_dir, char *err, size_t errlen) {
    if (err && errlen) err[0] = '\0';
    if (!zip_path || !zip_path[0] || !dest_dir || !dest_dir[0]) {
        zerr(err, errlen, "invalid arguments to tl_zip_import");
        return -1;
    }

    int fd = open(zip_path, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        zerr(err, errlen, "cannot open ZIP archive %s", zip_path);
        if (fd >= 0) close(fd);
        return -1;
    }
    uint64_t fsize = (uint64_t)st.st_size;

    ZipEntry *entries = NULL;
    size_t count = 0;
    if (parse_cd(fd, fsize, &entries, &count, err, errlen) != 0) {
        close(fd);
        return -1;
    }

    AppTarget *apps = NULL;
    size_t napps = 0;
    if (find_app_targets(entries, count, &apps, &napps, err, errlen) != 0) {
        for (size_t i = 0; i < count; i++) free(entries[i].name);
        free(entries);
        close(fd);
        return -1;
    }
    if (napps == 0) {
        for (size_t i = 0; i < count; i++) free(entries[i].name);
        free(entries);
        free(apps);
        close(fd);
        return 0;
    }

    if (mkdir(dest_dir, 0755) != 0 && errno != EEXIST) {
        zerr(err, errlen, "cannot create destination %s: %s", dest_dir, strerror(errno));
        goto fail;
    }
    if (stat(dest_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        zerr(err, errlen, "destination %s is not a directory", dest_dir);
        goto fail;
    }

    /* Trim trailing slashes from dest_dir for clean staging paths. */
    char *clean_dest = zstrdup(dest_dir);
    if (!clean_dest) { zerr(err, errlen, "out of memory"); goto fail; }
    size_t dlen = strlen(clean_dest);
    while (dlen > 1 && clean_dest[dlen - 1] == '/') clean_dest[--dlen] = '\0';

    uint64_t total_written = 0;
    int imported = 0;
    for (size_t i = 0; i < napps; i++) {
        if (import_one_app(fd, fsize, entries, count, &apps[i], clean_dest, &total_written, err, errlen) != 0) {
            free(clean_dest);
            goto fail;
        }
        imported++;
    }
    free(clean_dest);

    for (size_t i = 0; i < napps; i++) { free(apps[i].prefix); free(apps[i].app_name); }
    free(apps);
    for (size_t i = 0; i < count; i++) free(entries[i].name);
    free(entries);
    close(fd);
    return imported;

fail:
    for (size_t i = 0; i < napps; i++) { free(apps[i].prefix); free(apps[i].app_name); }
    free(apps);
    for (size_t i = 0; i < count; i++) free(entries[i].name);
    free(entries);
    close(fd);
    return -1;
}

/* What HFS+ and APFS share: finding the volume, paths, compressed files
   (decmpfs) and copying a folder out. */
#if !defined(__APPLE__) && !defined(_XOPEN_SOURCE) && !defined(_GNU_SOURCE)
#define _XOPEN_SOURCE 700
#endif

#ifdef __APPLE__
#include <compression.h>
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tl_dmg_private.h"
#include "tl_policy.h"

enum {
    EXTRACT_MAX_DEPTH = 32,
    EXTRACT_MAX_ENTRIES = 50000,
    EXTRACT_IO_BUF = 1 << 20,
    EXTRACT_MAX_SYMLINK = 4095,
};

#define EXTRACT_MAX_FILE_BYTES (2ULL << 30)
#define EXTRACT_MAX_TOTAL_BYTES (4ULL << 30)
#define DECMPFS_MAX_BYTES (1ULL << 30)
#define DECMPFS_MAX_RSRC (512ULL << 20)

int tl_vol_read(TlVolume *vol, uint64_t off, void *buf, size_t len) {
    if (vol->base > UINT64_MAX - off) return -1;
    return tl_disk_read(vol->disk, vol->base + off, buf, len);
}

static int probe(TlDisk *disk, uint64_t off) {
    uint8_t b[1100];
    if (tl_disk_read(disk, off, b, sizeof b)) return 0;
    if (!memcmp(b + 32, "NXSB", 4)) return 2;
    if ((b[1024] == 'H' && (b[1025] == '+' || b[1025] == 'X'))) return 1;
    return 0;
}

TlVolume *tl_volume_open(TlDisk *disk, char *err, size_t errlen) {
    int n = tl_disk_partition_count(disk);
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < n; i++) {
            uint64_t off = tl_disk_partition_offset(disk, i);
            int kind = probe(disk, off);
            if (kind == 2 && pass == 0) return tl_apfs_open(disk, off, err, errlen);
            if (kind == 1 && pass == 1) return tl_hfs_open(disk, off, err, errlen);
        }
    /* A partition map the image does not split out: look at GPT's usual first partition. */
    if (probe(disk, 40 * 512) == 2) return tl_apfs_open(disk, 40 * 512, err, errlen);
    if (probe(disk, 40 * 512) == 1) return tl_hfs_open(disk, 40 * 512, err, errlen);
    tl_set_err(err, errlen, "no HFS+ or APFS volume in this image");
    return NULL;
}

void tl_volume_close(TlVolume *vol) {
    if (!vol) return;
    free(vol->z_data);
    vol->ops->close(vol);
}

const char *tl_volume_kind(const TlVolume *vol) { return vol->ops->kind; }
const char *tl_volume_name(const TlVolume *vol) { return vol->name; }
int tl_volume_list(TlVolume *vol, const TlNode *dir, TlListFn visit, void *ctx) {
    return vol->ops->list(vol, dir, visit, ctx);
}
ssize_t tl_volume_readlink(TlVolume *vol, const TlNode *link, char *buf, size_t len) {
    return vol->ops->readlink(vol, link, buf, len);
}

typedef struct LookupCtx {
    const char *want;
    int found;
    TlNode next;
} LookupCtx;

static int lookup_cb(const char *name, const TlNode *node, void *ctx) {
    LookupCtx *lc = ctx;
    if (strcmp(name, lc->want)) return 0;
    lc->next = *node;
    lc->found = 1;
    return 1;
}

int tl_volume_lookup(TlVolume *vol, const char *path, TlNode *out) {
    if (!vol || !path || !out) return -1;
    TlNode cur = vol->root;
    char part[1024];
    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        size_t n = strcspn(p, "/");
        if (n >= sizeof part) return -1;
        memcpy(part, p, n);
        part[n] = 0;
        p += n;
        if (!S_ISDIR(cur.mode)) return -1;
        LookupCtx lc = {part, 0, {0}};
        vol->ops->list(vol, &cur, lookup_cb, &lc);
        if (!lc.found) return -1;
        cur = lc.next;
    }
    *out = cur;
    return 0;
}

/* ---- compressed files (decmpfs) ---- */

typedef struct __attribute__((packed)) DecmpfsHeader {
    uint32_t magic; /* 'fpmc' */
    uint32_t type;
    uint64_t size;
} DecmpfsHeader;

int64_t tl_decmpfs_size(TlVolume *vol, const TlNode *node) {
    DecmpfsHeader h;
    if (vol->ops->get_xattr(vol, node, "com.apple.decmpfs", &h, sizeof h) < (ssize_t)sizeof h) return -1;
    if (h.magic != 0x636d7066u || h.size > DECMPFS_MAX_BYTES) return -1;
    return (int64_t)h.size;
}

#ifdef __APPLE__
/* Raw LZVN, which libcompression reads inside an LZFSE stream's "bvxn" block. */
static int lzvn_decode(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen) {
    if (inlen > UINT32_MAX - 16 || outlen > UINT32_MAX) return -1;
    size_t wrapped_len = inlen + 16;
    uint8_t *w = malloc(wrapped_len);
    if (!w) return -1;
    uint32_t hdr[3] = {0x6e787662 /* bvxn */, (uint32_t)outlen, (uint32_t)inlen};
    memcpy(w, hdr, 12);
    memcpy(w + 12, in, inlen);
    memcpy(w + 12 + inlen, "bvx$", 4);
    size_t got = compression_decode_buffer(out, outlen, w, wrapped_len, NULL, COMPRESSION_LZFSE);
    free(w);
    return got == outlen ? 0 : -1;
}
#endif

static int decode_block(uint32_t type, const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen) {
    switch (type) {
    case 3: case 4: /* zlib; a first byte of 0xFF (low nibble 0xF) means stored */
        if (inlen && (in[0] & 0x0f) == 0x0f) {
            if (inlen - 1 < outlen) return -1;
            if (outlen) memcpy(out, in + 1, outlen);
            return 0;
        }
        return tl_inflate(in, inlen, out, outlen, 0);
    case 7: case 8: /* LZVN; 0x06 first means stored */
        if (inlen && in[0] == 0x06) {
            if (inlen - 1 < outlen) return -1;
            if (outlen) memcpy(out, in + 1, outlen);
            return 0;
        }
#ifdef __APPLE__
        return lzvn_decode(in, inlen, out, outlen);
#else
        return -1;
#endif
    case 11: case 12: /* LZFSE; 0xFF first means stored */
        if (inlen && in[0] == 0xff) {
            if (inlen - 1 < outlen) return -1;
            if (outlen) memcpy(out, in + 1, outlen);
            return 0;
        }
#ifdef __APPLE__
        return compression_decode_buffer(out, outlen, in, inlen, NULL, COMPRESSION_LZFSE) == outlen ? 0 : -1;
#else
        return -1;
#endif
    case 1: case 9: case 10:
        if (inlen < outlen) return -1;
        if (outlen) memcpy(out, in, outlen);
        return 0;
    default: return -1;
    }
}

static int decompress_whole(TlVolume *vol, const TlNode *node) {
    if (vol->z_data && vol->z_id == node->id) return 0;
    ssize_t xl = vol->ops->get_xattr(vol, node, "com.apple.decmpfs", NULL, 0);
    if (xl < (ssize_t)sizeof(DecmpfsHeader) || (uint64_t)xl > DECMPFS_MAX_RSRC) return -1;
    uint8_t *x = malloc((size_t)xl);
    if (!x || vol->ops->get_xattr(vol, node, "com.apple.decmpfs", x, (size_t)xl) != xl) { free(x); return -1; }
    DecmpfsHeader h;
    memcpy(&h, x, sizeof h);
    if (h.magic != 0x636d7066u || h.size > DECMPFS_MAX_BYTES) { free(x); return -1; }
    uint8_t *out = calloc(1, h.size ? (size_t)h.size : 1);
    int rc = -1;
    if (!out) goto done;
    if (h.type == 3 || h.type == 7 || h.type == 11 || h.type == 1 || h.type == 9) {
        /* Inline: the data follows the header in the attribute. */
        rc = decode_block(h.type, x + sizeof h, (size_t)xl - sizeof h, out, (size_t)h.size);
    } else if (h.type == 4 || h.type == 8 || h.type == 12 || h.type == 10) {
        uint64_t rlen = vol->ops->fork_size(vol, node, 1);
        if (rlen > DECMPFS_MAX_RSRC) goto done;
        uint8_t *r = malloc(rlen ? (size_t)rlen : 1);
        if (!r || vol->ops->read_fork(vol, node, 1, 0, r, (size_t)rlen) != (ssize_t)rlen) { free(r); goto done; }
        rc = 0;
        uint64_t nblocks = (h.size + 0xffffu) / 0x10000u;
        if (h.type == 4) {
            /* A classic resource fork: data at 260, starting with count and (offset, size) pairs. */
            if (rlen < 264) {
                rc = -1;
            } else {
                const uint8_t *tbl = r + 260;
                uint32_t count;
                memcpy(&count, tbl, 4);
                if (count < nblocks) {
                    rc = -1;
                } else {
                    for (uint64_t i = 0; rc == 0 && i < nblocks; i++) {
                        uint64_t eoff = 4 + i * 8;
                        if (eoff > rlen - 260 || 8 > rlen - 260 - eoff) { rc = -1; break; }
                        uint32_t bo, bs;
                        memcpy(&bo, tbl + eoff, 4);
                        memcpy(&bs, tbl + eoff + 4, 4);
                        uint64_t ulen = h.size - i * 0x10000ull < 0x10000 ? h.size - i * 0x10000ull : 0x10000;
                        if ((uint64_t)bo > rlen - 260 || (uint64_t)bs > rlen - 260 - bo) { rc = -1; break; }
                        rc = decode_block(4, r + 260 + bo, bs, out + i * 0x10000ull, (size_t)ulen);
                    }
                }
            }
        } else if (h.type == 10) {
            if (rlen >= h.size) {
                if (h.size) memcpy(out, r, (size_t)h.size);
                rc = 0;
            } else {
                rc = -1;
            }
        } else {
            /* LZVN and LZFSE: a table of nblocks+1 offsets from the fork's start. */
            if (rlen < 8) {
                rc = -1;
            } else {
                for (uint64_t i = 0; rc == 0 && i < nblocks; i++) {
                    if (i > rlen / 4 - 2) { rc = -1; break; }
                    uint32_t a, b;
                    memcpy(&a, r + 4 * i, 4);
                    memcpy(&b, r + 4 * (i + 1), 4);
                    uint64_t ulen = h.size - i * 0x10000ull < 0x10000 ? h.size - i * 0x10000ull : 0x10000;
                    if (b < a || b > rlen) { rc = -1; break; }
                    rc = decode_block(h.type, r + a, b - a, out + i * 0x10000ull, (size_t)ulen);
                }
            }
        }
        free(r);
    }
done:
    free(x);
    if (rc) { free(out); return -1; }
    free(vol->z_data);
    vol->z_data = out, vol->z_len = h.size, vol->z_id = node->id;
    return 0;
}

ssize_t tl_volume_read(TlVolume *vol, const TlNode *node, uint64_t off, void *buf, size_t len) {
    if (!S_ISREG(node->mode)) return -1;
    if (node->flags & 0x20 /* UF_COMPRESSED */) {
        if (decompress_whole(vol, node)) return -1;
        if (off >= vol->z_len) return 0;
        size_t n = (size_t)(vol->z_len - off < len ? vol->z_len - off : len);
        if (n) memcpy(buf, vol->z_data + off, n);
        return (ssize_t)n;
    }
    return vol->ops->read_fork(vol, node, 0, off, buf, len);
}

/* ---- copying out ---- */

static char *vstrdup(const char *s) {
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

static char *vjoin(const char *a, const char *b) {
    if (!a || !a[0]) return vstrdup(b);
    size_t la = strlen(a), lb = strlen(b);
    char *p = malloc(la + 1 + lb + 1);
    if (!p) return NULL;
    memcpy(p, a, la);
    p[la] = '/';
    memcpy(p + la + 1, b, lb + 1);
    return p;
}

static int write_all(int fd, const uint8_t *buf, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t w = write(fd, buf + done, len - done);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        done += (size_t)w;
    }
    return 0;
}

static int rm_tree_fd(int dir_fd) {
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
            if (rm_tree_fd(sub) != 0) rc = -1;
            if (unlinkat(dirfd(dp), de->d_name, AT_REMOVEDIR) != 0) rc = -1;
        } else {
            if (unlinkat(dirfd(dp), de->d_name, 0) != 0) rc = -1;
        }
    }
    closedir(dp);
    return rc;
}

static void rm_tree_path(const char *path) {
    if (!path) return;
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        if (fd >= 0) rm_tree_fd(fd);
        rmdir(path);
    } else {
        unlink(path);
    }
}

static int split_dest(const char *dest, char **out_parent, char **out_base, char *err, size_t errlen) {
    if (!dest || !dest[0]) { tl_set_err(err, errlen, "empty destination path"); return -1; }
    char *copy = vstrdup(dest);
    if (!copy) { tl_set_err(err, errlen, "out of memory"); return -1; }
    size_t len = strlen(copy);
    while (len > 1 && copy[len - 1] == '/') copy[--len] = '\0';
    if (!strcmp(copy, "/")) {
        free(copy);
        tl_set_err(err, errlen, "refusing to extract onto /");
        return -1;
    }
    char *slash = strrchr(copy, '/');
    char *parent = NULL;
    char *base = NULL;
    if (!slash) {
        parent = vstrdup(".");
        base = vstrdup(copy);
    } else if (slash == copy) {
        parent = vstrdup("/");
        base = vstrdup(slash + 1);
    } else {
        *slash = '\0';
        parent = vstrdup(copy);
        base = vstrdup(slash + 1);
    }
    free(copy);
    if (!parent || !base || !tl_entry_name_valid(base)) {
        free(parent);
        free(base);
        tl_set_err(err, errlen, "invalid destination name");
        return -1;
    }
    *out_parent = parent;
    *out_base = base;
    return 0;
}

typedef struct Linked {
    uint64_t id;
    char *rel_path;
} Linked;

typedef struct PendingLink {
    char *rel_path;
    char *target;
} PendingLink;

typedef struct PendingMode {
    char *rel_path;
    uint16_t mode;
} PendingMode;

typedef struct Extractor {
    TlVolume *vol;
    int stage_fd;
    char *err;
    size_t errlen;
    Linked *links;
    size_t nlinks, caplinks;
    PendingLink *symlinks;
    size_t nsymlinks, capsymlinks;
    PendingMode *dmodes;
    size_t ndmodes, capdmodes;
    size_t entries;
    uint64_t total_bytes;
    uint8_t *buf;
} Extractor;

static int open_parent_nofollow(int root_fd, const char *rel_path, const char **out_base, char *err, size_t errlen) {
    int cur = dup(root_fd);
    if (cur < 0) { tl_set_err(err, errlen, "dup failed: %s", strerror(errno)); return -1; }
    const char *p = rel_path;
    for (;;) {
        const char *slash = strchr(p, '/');
        if (!slash) {
            *out_base = p;
            return cur;
        }
        size_t slen = (size_t)(slash - p);
        char seg[256];
        if (slen == 0 || slen >= sizeof seg) { close(cur); tl_set_err(err, errlen, "invalid path segment"); return -1; }
        memcpy(seg, p, slen);
        seg[slen] = '\0';
        int next = openat(cur, seg, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        close(cur);
        if (next < 0) {
            tl_set_err(err, errlen, "cannot open parent directory %s: %s", seg, strerror(errno));
            return -1;
        }
        cur = next;
        p = slash + 1;
    }
}

static int extract_file_at(Extractor *x, const TlNode *node, int parent_fd, const char *name, const char *rel_path) {
    if (node->size > EXTRACT_MAX_FILE_BYTES) {
        tl_set_err(x->err, x->errlen, "%s exceeds max single file size", rel_path);
        return -1;
    }
    if (node->size > EXTRACT_MAX_TOTAL_BYTES - x->total_bytes) {
        tl_set_err(x->err, x->errlen, "extraction exceeds max total size");
        return -1;
    }
    if (node->nlink > 1) {
        for (size_t i = 0; i < x->nlinks; i++) {
            if (x->links[i].id == node->id) {
                if (linkat(x->stage_fd, x->links[i].rel_path, parent_fd, name, 0) != 0) {
                    tl_set_err(x->err, x->errlen, "cannot link %s: %s", rel_path, strerror(errno));
                    return -1;
                }
                return 0;
            }
        }
    }
    int fd = openat(parent_fd, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) {
        tl_set_err(x->err, x->errlen, "cannot create %s: %s", rel_path, strerror(errno));
        return -1;
    }
    uint64_t off = 0;
    for (;;) {
        ssize_t n = tl_volume_read(x->vol, node, off, x->buf, EXTRACT_IO_BUF);
        if (n < 0) {
            close(fd);
            tl_set_err(x->err, x->errlen, "cannot read %s from the image", rel_path);
            return -1;
        }
        if (n == 0) break;
        if ((uint64_t)n > EXTRACT_MAX_FILE_BYTES - off || (uint64_t)n > EXTRACT_MAX_TOTAL_BYTES - x->total_bytes) {
            close(fd);
            tl_set_err(x->err, x->errlen, "extraction exceeds size limits");
            return -1;
        }
        if (write_all(fd, x->buf, (size_t)n) != 0) {
            close(fd);
            tl_set_err(x->err, x->errlen, "cannot write %s", rel_path);
            return -1;
        }
        off += (uint64_t)n;
        x->total_bytes += (uint64_t)n;
    }
    (void)fchmod(fd, node->mode & 07777u & ~(S_ISUID | S_ISGID));
    if (close(fd) != 0) {
        tl_set_err(x->err, x->errlen, "close failed for %s: %s", rel_path, strerror(errno));
        return -1;
    }
    if (off != node->size) {
        tl_set_err(x->err, x->errlen, "%s: read %llu of %llu bytes", rel_path, (unsigned long long)off, (unsigned long long)node->size);
        return -1;
    }
    if (node->nlink > 1) {
        if (x->nlinks == x->caplinks) {
            size_t ncap = x->caplinks ? x->caplinks * 2 : 64;
            Linked *nl = realloc(x->links, ncap * sizeof *nl);
            if (!nl) { tl_set_err(x->err, x->errlen, "out of memory"); return -1; }
            x->links = nl;
            x->caplinks = ncap;
        }
        char *dup = vstrdup(rel_path);
        if (!dup) { tl_set_err(x->err, x->errlen, "out of memory"); return -1; }
        x->links[x->nlinks++] = (Linked){node->id, dup};
    }
    return 0;
}

static int record_dmode(Extractor *x, const char *rel_path, uint16_t mode) {
    if (x->ndmodes == x->capdmodes) {
        size_t ncap = x->capdmodes ? x->capdmodes * 2 : 64;
        PendingMode *nm = realloc(x->dmodes, ncap * sizeof *nm);
        if (!nm) { tl_set_err(x->err, x->errlen, "out of memory"); return -1; }
        x->dmodes = nm;
        x->capdmodes = ncap;
    }
    char *dup = vstrdup(rel_path);
    if (!dup) { tl_set_err(x->err, x->errlen, "out of memory"); return -1; }
    x->dmodes[x->ndmodes++] = (PendingMode){dup, mode};
    return 0;
}

static int record_symlink(Extractor *x, const char *rel_path, const char *target) {
    if (x->nsymlinks == x->capsymlinks) {
        size_t ncap = x->capsymlinks ? x->capsymlinks * 2 : 64;
        PendingLink *nl = realloc(x->symlinks, ncap * sizeof *nl);
        if (!nl) { tl_set_err(x->err, x->errlen, "out of memory"); return -1; }
        x->symlinks = nl;
        x->capsymlinks = ncap;
    }
    char *r = vstrdup(rel_path);
    char *t = vstrdup(target);
    if (!r || !t) { free(r); free(t); tl_set_err(x->err, x->errlen, "out of memory"); return -1; }
    x->symlinks[x->nsymlinks++] = (PendingLink){r, t};
    return 0;
}

typedef struct DirExtractCtx {
    Extractor *x;
    int dir_fd;
    const char *rel_dir;
    int depth;
    int rc;
} DirExtractCtx;

static int extract_dir_children(Extractor *x, const TlNode *dir, int dir_fd, const char *rel_dir, int depth);

static int extract_child_cb(const char *name, const TlNode *child, void *ctx) {
    DirExtractCtx *dc = ctx;
    Extractor *x = dc->x;
    if (++x->entries > EXTRACT_MAX_ENTRIES) {
        tl_set_err(x->err, x->errlen, "extraction exceeds max entry count %d", EXTRACT_MAX_ENTRIES);
        dc->rc = -1;
        return 1;
    }
    if (!tl_entry_name_valid(name)) {
        tl_set_err(x->err, x->errlen, "invalid entry name in disk image");
        dc->rc = -1;
        return 1;
    }
    char *rel = vjoin(dc->rel_dir, name);
    if (!rel) {
        tl_set_err(x->err, x->errlen, "out of memory");
        dc->rc = -1;
        return 1;
    }
    if (S_ISDIR(child->mode)) {
        if (dc->depth >= EXTRACT_MAX_DEPTH) {
            tl_set_err(x->err, x->errlen, "directory nesting exceeds max depth %d", EXTRACT_MAX_DEPTH);
            free(rel);
            dc->rc = -1;
            return 1;
        }
        if (mkdirat(dc->dir_fd, name, 0700) != 0) {
            tl_set_err(x->err, x->errlen, "cannot make %s: %s", rel, strerror(errno));
            free(rel);
            dc->rc = -1;
            return 1;
        }
        int sub = openat(dc->dir_fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        if (sub < 0) {
            tl_set_err(x->err, x->errlen, "cannot open %s: %s", rel, strerror(errno));
            free(rel);
            dc->rc = -1;
            return 1;
        }
        dc->rc = extract_dir_children(x, child, sub, rel, dc->depth + 1);
        close(sub);
        if (dc->rc == 0) dc->rc = record_dmode(x, rel, child->mode);
    } else if (S_ISLNK(child->mode)) {
        char target[EXTRACT_MAX_SYMLINK + 1];
        ssize_t r = tl_volume_readlink(x->vol, child, target, EXTRACT_MAX_SYMLINK);
        if (r <= 0 || r > EXTRACT_MAX_SYMLINK) {
            tl_set_err(x->err, x->errlen, "cannot read symlink %s", rel);
            dc->rc = -1;
        } else {
            target[r] = '\0';
            if (memchr(target, '\0', (size_t)r) || !tl_symlink_confined(rel, target, NULL, 0)) {
                tl_set_err(x->err, x->errlen, "refusing unconfined symlink %s -> %s", rel, target);
                dc->rc = -1;
            } else {
                dc->rc = record_symlink(x, rel, target);
            }
        }
    } else if (S_ISREG(child->mode)) {
        dc->rc = extract_file_at(x, child, dc->dir_fd, name, rel);
    } else {
        tl_set_err(x->err, x->errlen, "refusing special file %s", rel);
        dc->rc = -1;
    }
    free(rel);
    return dc->rc != 0 ? 1 : 0;
}

static int extract_dir_children(Extractor *x, const TlNode *dir, int dir_fd, const char *rel_dir, int depth) {
    DirExtractCtx dc = {x, dir_fd, rel_dir, depth, 0};
    int lrc = tl_volume_list(x->vol, dir, extract_child_cb, &dc);
    if (dc.rc != 0) return -1;
    if (lrc < 0) { tl_set_err(x->err, x->errlen, "failed listing directory %s", rel_dir); return -1; }
    return 0;
}

static int commit_dir(const char *parent_dir, const char *stage_path, const char *dest, char *err, size_t errlen) {
    struct stat st;
    int exists = (lstat(dest, &st) == 0);
    if (!exists && errno != ENOENT) {
        tl_set_err(err, errlen, "lstat failed for %s: %s", dest, strerror(errno));
        return -1;
    }
    if (exists && !S_ISDIR(st.st_mode)) {
        tl_set_err(err, errlen, "destination %s exists and is not a directory", dest);
        return -1;
    }
    if (!exists) {
        if (rename(stage_path, dest) != 0) {
            tl_set_err(err, errlen, "rename failed for %s: %s", dest, strerror(errno));
            return -1;
        }
        return 0;
    }
    char *backup_tmpl = vjoin(parent_dir, ".tlold.XXXXXX");
    if (!backup_tmpl) { tl_set_err(err, errlen, "out of memory"); return -1; }
    char *backup_path = mkdtemp(backup_tmpl);
    if (!backup_path) {
        tl_set_err(err, errlen, "mkdtemp backup failed: %s", strerror(errno));
        free(backup_tmpl);
        return -1;
    }
    if (rename(dest, backup_path) != 0) {
        tl_set_err(err, errlen, "cannot replace %s: %s", dest, strerror(errno));
        rmdir(backup_path);
        free(backup_tmpl);
        return -1;
    }
    if (rename(stage_path, dest) != 0) {
        int e = errno;
        (void)rename(backup_path, dest);
        tl_set_err(err, errlen, "rename failed for %s: %s", dest, strerror(e));
        free(backup_tmpl);
        return -1;
    }
    rm_tree_path(backup_path);
    free(backup_tmpl);
    return 0;
}

int tl_volume_extract(TlVolume *vol, const char *path, const char *dest, char *err, size_t errlen) {
    if (err && errlen) err[0] = '\0';
    if (!vol || !path || !dest) { tl_set_err(err, errlen, "invalid arguments"); return -1; }
    TlNode node;
    if (tl_volume_lookup(vol, path, &node)) { tl_set_err(err, errlen, "%s is not in the image", path); return -1; }
    if (S_ISLNK(node.mode)) { tl_set_err(err, errlen, "refusing to extract standalone symlink (%s)", path); return -1; }
    if (!S_ISDIR(node.mode) && !S_ISREG(node.mode)) {
        tl_set_err(err, errlen, "refusing to extract special file (%s)", path);
        return -1;
    }

    char *parent_dir = NULL, *base_name = NULL;
    if (split_dest(dest, &parent_dir, &base_name, err, errlen) != 0) return -1;

    char *stage_tmpl = vjoin(parent_dir, ".tlstage.XXXXXX");
    uint8_t *io_buf = malloc(EXTRACT_IO_BUF);
    if (!stage_tmpl || !io_buf) {
        free(parent_dir);
        free(base_name);
        free(stage_tmpl);
        free(io_buf);
        tl_set_err(err, errlen, "out of memory");
        return -1;
    }
    char *stage_path = mkdtemp(stage_tmpl);
    if (!stage_path) {
        tl_set_err(err, errlen, "cannot create staging dir in %s: %s", parent_dir, strerror(errno));
        free(parent_dir);
        free(base_name);
        free(stage_tmpl);
        free(io_buf);
        return -1;
    }
    int stage_fd = open(stage_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (stage_fd < 0) {
        tl_set_err(err, errlen, "cannot open staging dir: %s", strerror(errno));
        rm_tree_path(stage_path);
        free(parent_dir);
        free(base_name);
        free(stage_tmpl);
        free(io_buf);
        return -1;
    }

    Extractor x = {0};
    x.vol = vol;
    x.stage_fd = stage_fd;
    x.err = err;
    x.errlen = errlen;
    x.buf = io_buf;

    int rc = 0;
    if (S_ISREG(node.mode)) {
        rc = extract_file_at(&x, &node, stage_fd, base_name, base_name);
        close(stage_fd);
        stage_fd = -1;
        if (rc == 0) {
            struct stat st;
            if (lstat(dest, &st) == 0 && S_ISDIR(st.st_mode)) {
                tl_set_err(err, errlen, "destination %s is a directory", dest);
                rc = -1;
            } else {
                char *staged_file = vjoin(stage_path, base_name);
                if (!staged_file || rename(staged_file, dest) != 0) {
                    tl_set_err(err, errlen, "rename failed for %s: %s", dest, strerror(errno));
                    rc = -1;
                }
                free(staged_file);
            }
        }
        rm_tree_path(stage_path);
    } else {
        rc = extract_dir_children(&x, &node, stage_fd, "", 0);
        /* Pass 2: create deferred confined symlinks. */
        for (size_t i = 0; i < x.nsymlinks && rc == 0; i++) {
            const char *leaf = NULL;
            int pfd = open_parent_nofollow(stage_fd, x.symlinks[i].rel_path, &leaf, err, errlen);
            if (pfd < 0) { rc = -1; break; }
            if (symlinkat(x.symlinks[i].target, pfd, leaf) != 0) {
                tl_set_err(err, errlen, "symlinkat failed for %s: %s", x.symlinks[i].rel_path, strerror(errno));
                rc = -1;
            }
            close(pfd);
        }
        if (rc == 0) rc = tl_validate_bundle_symlinks(stage_path, err, errlen);
        /* Apply deferred directory modes (keep owner rwx). */
        for (size_t i = x.ndmodes; i-- > 0 && rc == 0;) {
            int dfd = openat(stage_fd, x.dmodes[i].rel_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
            if (dfd >= 0) {
                (void)fchmod(dfd, ((x.dmodes[i].mode & 07777u) & ~(S_ISUID | S_ISGID)) | 0700u);
                close(dfd);
            }
        }
        if (rc == 0) (void)fchmod(stage_fd, ((node.mode & 07777u) & ~(S_ISUID | S_ISGID)) | 0700u);
        close(stage_fd);
        stage_fd = -1;
        if (rc == 0) rc = commit_dir(parent_dir, stage_path, dest, err, errlen);
        if (rc != 0) rm_tree_path(stage_path);
    }

    for (size_t i = 0; i < x.nlinks; i++) free(x.links[i].rel_path);
    free(x.links);
    for (size_t i = 0; i < x.nsymlinks; i++) { free(x.symlinks[i].rel_path); free(x.symlinks[i].target); }
    free(x.symlinks);
    for (size_t i = 0; i < x.ndmodes; i++) free(x.dmodes[i].rel_path);
    free(x.dmodes);
    free(parent_dir);
    free(base_name);
    free(stage_tmpl);
    free(io_buf);
    return rc;
}

void tl_utf16be_to_utf8(const uint8_t *in, size_t units, char *out, size_t outlen) {
    size_t o = 0;
    for (size_t i = 0; i < units && o + 5 < outlen; i++) {
        uint32_t c = (uint32_t)in[2 * i] << 8 | in[2 * i + 1];
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < units) {
            uint32_t lo = (uint32_t)in[2 * i + 2] << 8 | in[2 * i + 3];
            if (lo >= 0xdc00 && lo < 0xe000) c = 0x10000 + ((c - 0xd800) << 10) + (lo - 0xdc00), i++;
        }
        if (c == '/') c = ':'; /* HFS+ keeps a POSIX ':' as '/' */
        if (c < 0x80) out[o++] = (char)c;
        else if (c < 0x800) out[o++] = (char)(0xc0 | c >> 6), out[o++] = (char)(0x80 | (c & 0x3f));
        else if (c < 0x10000) out[o++] = (char)(0xe0 | c >> 12), out[o++] = (char)(0x80 | ((c >> 6) & 0x3f)), out[o++] = (char)(0x80 | (c & 0x3f));
        else out[o++] = (char)(0xf0 | c >> 18), out[o++] = (char)(0x80 | ((c >> 12) & 0x3f)), out[o++] = (char)(0x80 | ((c >> 6) & 0x3f)), out[o++] = (char)(0x80 | (c & 0x3f));
    }
    out[o] = 0;
}

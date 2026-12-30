/* APFS, read-only: the newest checkpoint's container superblock, the object
   maps, and the first volume's file-system tree read whole into memory
   (inodes, directory records, extents and extended attributes). Encrypted
   volumes are refused. */
#if !defined(__APPLE__) && !defined(_XOPEN_SOURCE) && !defined(_GNU_SOURCE)
#define _XOPEN_SOURCE 700
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "tl_dmg_private.h"
#include "tl_policy.h"

enum {
    APFS_MAX_NODES = 65536,
    APFS_MAX_DESC_BLOCKS = 1024,
    APFS_MAX_RECORDS = 200000,
};

static uint16_t le16(const uint8_t *p) { return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t le64(const uint8_t *p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

enum { J_INODE = 3, J_XATTR = 4, J_EXTENT = 8, J_DREC = 9 };

typedef struct Inode {
    uint64_t id, private_id, size;
    uint32_t flags, uid, gid, nlink;
    uint16_t mode;
} Inode;

typedef struct Drec {
    uint64_t parent, file_id;
    char *name;
} Drec;

typedef struct Ext {
    uint64_t owner, logical, len, phys;
} Ext;

typedef struct Xattr {
    uint64_t owner;
    char *name;
    uint16_t flags;
    uint8_t *data; /* embedded */
    uint32_t data_len;
    uint64_t stream_id, stream_size;
} Xattr;

typedef struct Apfs {
    uint32_t bs;
    uint64_t xid;
    uint64_t container_omap_tree, volume_omap_tree;
    int hashed_names;
    Inode *inodes; size_t ninodes, capi;
    Drec *drecs; size_t ndrecs, capd;
    Ext *exts; size_t nexts, cape;
    Xattr *xattrs; size_t nxattrs, capx;
} Apfs;

static int read_block(TlVolume *vol, uint64_t block, uint8_t *buf) {
    Apfs *a = vol->impl;
    if (block > UINT64_MAX / a->bs) return -1;
    return tl_vol_read(vol, block * a->bs, buf, a->bs);
}

/* B-tree node: a table of contents, then keys growing up and values growing down. */
typedef struct Node {
    uint16_t flags, level;
    uint32_t nkeys;
    const uint8_t *toc, *keys, *vals_end;
    int fixed;
} Node;

static int parse_node(Apfs *a, const uint8_t *b, Node *n) {
    if (a->bs < 96) return -1;
    n->flags = le16(b + 32), n->level = le16(b + 34), n->nkeys = le32(b + 36);
    uint16_t toff = le16(b + 40), tlen = le16(b + 42);
    uint32_t footer = (n->flags & 1) ? 40u : 0u;
    if (56u + (uint32_t)toff + (uint32_t)tlen + footer > a->bs) return -1;
    n->fixed = (n->flags & 4) != 0;
    uint32_t esz = n->fixed ? 4u : 8u;
    if ((uint64_t)n->nkeys * esz > tlen) return -1;
    n->toc = b + 56 + toff;
    n->keys = b + 56 + toff + tlen;
    n->vals_end = b + a->bs - footer;
    return 0;
}

static int node_kv(const Node *n, uint32_t i, const uint8_t **k, uint16_t *klen, const uint8_t **v, uint16_t *vlen) {
    if (i >= n->nkeys || n->vals_end < n->keys) return -1;
    size_t avail = (size_t)(n->vals_end - n->keys);
    if (n->fixed) {
        const uint8_t *e = n->toc + 4 * (size_t)i;
        uint16_t ko = le16(e), vo = le16(e + 2);
        if ((size_t)ko > avail || 16u > avail - ko) return -1;
        *k = n->keys + ko;
        *klen = 16;
        if (vo == 0xffffu) {
            *v = NULL;
            *vlen = 0;
        } else {
            if (vo < 16 || (size_t)vo > avail) return -1;
            *v = n->vals_end - vo;
            *vlen = 16;
        }
    } else {
        const uint8_t *e = n->toc + 8 * (size_t)i;
        uint16_t ko = le16(e), kl = le16(e + 2), vo = le16(e + 4), vl = le16(e + 6);
        if ((size_t)ko > avail || (size_t)kl > avail - ko) return -1;
        *k = n->keys + ko;
        *klen = kl;
        if (vo == 0xffffu) {
            *v = NULL;
            *vlen = 0;
        } else {
            if ((size_t)vo > avail || (size_t)vl > vo) return -1;
            *v = n->vals_end - vo;
            *vlen = vl;
        }
    }
    return 0;
}

/* Object map: a virtual object id to its block, as of the newest transaction. */
static uint64_t omap_lookup(TlVolume *vol, uint64_t tree, uint64_t oid) {
    Apfs *a = vol->impl;
    uint8_t *b = malloc(a->bs);
    if (!b) return 0;
    uint64_t block = tree, found = 0;
    for (int depth = 0; depth < 16; depth++) {
        if (read_block(vol, block, b)) break;
        Node n;
        if (parse_node(a, b, &n)) break;
        /* The last key at or below (oid, xid). */
        int64_t best = -1;
        for (uint32_t i = 0; i < n.nkeys; i++) {
            const uint8_t *k, *v;
            uint16_t kl, vl;
            if (node_kv(&n, i, &k, &kl, &v, &vl) != 0 || kl < 16) { best = -1; break; }
            uint64_t koid = le64(k), kxid = le64(k + 8);
            if (koid < oid || (koid == oid && kxid <= a->xid)) best = (int64_t)i;
            else break;
        }
        if (best < 0) break;
        const uint8_t *k, *v;
        uint16_t kl, vl;
        if (node_kv(&n, (uint32_t)best, &k, &kl, &v, &vl) != 0 || !v || kl < 16) break;
        if (n.level == 0) {
            if (vl < 16) break;
            if (le64(k) == oid) found = le64(v + 8);
            break;
        }
        if (vl < 8) break;
        block = le64(v);
    }
    free(b);
    return found;
}

static void *grow_array(void *arr, size_t *n, size_t *cap, size_t elem_size) {
    if (*n >= APFS_MAX_RECORDS) return NULL;
    if (*n == *cap) {
        size_t ncap = *cap ? *cap * 2 : 256;
        void *na = realloc(arr, ncap * elem_size);
        if (!na) return NULL;
        arr = na;
        *cap = ncap;
    }
    return arr;
}

static char *dup_bounded(const char *s, size_t n) {
    char *p = malloc(n + 1);
    if (!p) return NULL;
    if (n) memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static int add_record(Apfs *a, const uint8_t *k, uint16_t klen, const uint8_t *v, uint16_t vlen) {
    if (klen < 8) return -1;
    uint64_t hdr = le64(k);
    uint64_t oid = hdr & 0x0fffffffffffffffull;
    int type = (int)(hdr >> 60);
    if (type == J_INODE && vlen >= 92) {
        Inode *arr = grow_array(a->inodes, &a->ninodes, &a->capi, sizeof *arr);
        if (!arr) return -1;
        a->inodes = arr;
        Inode *in = &a->inodes[a->ninodes++];
        memset(in, 0, sizeof *in);
        in->id = oid;
        in->private_id = le64(v + 8);
        in->nlink = le32(v + 56);
        in->flags = le32(v + 68), in->uid = le32(v + 72), in->gid = le32(v + 76);
        in->mode = le16(v + 80);
        /* Extended fields: the data stream's size. */
        if (vlen >= 96) {
            uint16_t nx = le16(v + 92);
            if ((uint32_t)nx * 4u > (uint32_t)(vlen - 96)) return -1;
            const uint8_t *desc = v + 96;
            size_t data_off = 96u + 4u * (size_t)nx;
            for (uint16_t i = 0; i < nx && data_off <= vlen; i++) {
                uint8_t xt = desc[4 * i];
                uint16_t xs = le16(desc + 4 * i + 2);
                if (xs > vlen - data_off) return -1;
                if (xt == 8 /* INO_EXT_TYPE_DSTREAM */ && xs >= 8) in->size = le64(v + data_off);
                size_t step = ((size_t)xs + 7u) & ~7u;
                if (step > vlen - data_off) break;
                data_off += step;
            }
        }
        if (!S_ISDIR(in->mode)) in->nlink = in->nlink ? in->nlink : 1;
        else in->nlink = 1;
    } else if (type == J_DREC) {
        if (vlen < 8) return -1;
        const char *name;
        size_t nlen;
        if (a->hashed_names) {
            if (klen < 12) return -1;
            nlen = le32(k + 8) & 0x3ffu;
            if (nlen > (size_t)(klen - 12)) return -1;
            name = (const char *)k + 12;
        } else {
            if (klen < 10) return -1;
            nlen = le16(k + 8);
            if (nlen > (size_t)(klen - 10)) return -1;
            name = (const char *)k + 10;
        }
        while (nlen > 0 && name[nlen - 1] == '\0') nlen--;
        if (nlen == 0 || memchr(name, '\0', nlen) != NULL) return 0;
        char *dup = dup_bounded(name, nlen);
        if (!dup) return -1;
        if (!tl_entry_name_valid(dup)) {
            free(dup);
            return 0;
        }
        Drec *arr = grow_array(a->drecs, &a->ndrecs, &a->capd, sizeof *arr);
        if (!arr) { free(dup); return -1; }
        a->drecs = arr;
        Drec *d = &a->drecs[a->ndrecs++];
        d->parent = oid;
        d->name = dup;
        d->file_id = le64(v);
    } else if (type == J_EXTENT) {
        if (klen < 16 || vlen < 16) return -1;
        uint64_t logical = le64(k + 8);
        uint64_t elen = le64(v) & 0x00ffffffffffffffull;
        if (elen > UINT64_MAX - logical) return -1;
        Ext *arr = grow_array(a->exts, &a->nexts, &a->cape, sizeof *arr);
        if (!arr) return -1;
        a->exts = arr;
        Ext *e = &a->exts[a->nexts++];
        e->owner = oid;
        e->logical = logical;
        e->len = elen;
        e->phys = le64(v + 8);
    } else if (type == J_XATTR) {
        if (klen < 10 || vlen < 4) return -1;
        uint16_t xnlen = le16(k + 8);
        if (xnlen > klen - 10) return -1;
        while (xnlen > 0 && k[10 + xnlen - 1] == 0) xnlen--;
        uint16_t flags = le16(v);
        uint16_t dl = le16(v + 2);
        if (flags & 2) {
            if (dl > vlen - 4) return -1;
        } else if (dl >= 16) {
            if (vlen < 20) return -1;
        }
        char *xname = dup_bounded((const char *)k + 10, xnlen);
        if (!xname) return -1;
        uint8_t *xdata = NULL;
        if (flags & 2) {
            xdata = malloc(dl ? dl : 1);
            if (!xdata) { free(xname); return -1; }
            if (dl) memcpy(xdata, v + 4, dl);
        }
        Xattr *arr = grow_array(a->xattrs, &a->nxattrs, &a->capx, sizeof *arr);
        if (!arr) { free(xname); free(xdata); return -1; }
        a->xattrs = arr;
        Xattr *x = &a->xattrs[a->nxattrs++];
        memset(x, 0, sizeof *x);
        x->owner = oid;
        x->name = xname;
        x->flags = flags;
        if (flags & 2) {
            x->data = xdata;
            x->data_len = dl;
        } else if (dl >= 16) {
            x->stream_id = le64(v + 4);
            x->stream_size = le64(v + 12);
        }
    }
    return 0;
}

static int walk_fs_tree(TlVolume *vol, uint64_t block, int depth, size_t *visited_nodes) {
    Apfs *a = vol->impl;
    if (depth > 16 || ++(*visited_nodes) > APFS_MAX_NODES) return -1;
    uint8_t *b = malloc(a->bs);
    if (!b || read_block(vol, block, b)) { free(b); return -1; }
    Node n;
    if (parse_node(a, b, &n)) { free(b); return -1; }
    int rc = 0;
    for (uint32_t i = 0; i < n.nkeys && !rc; i++) {
        const uint8_t *k, *v;
        uint16_t kl, vl;
        if (node_kv(&n, i, &k, &kl, &v, &vl) != 0) { rc = -1; break; }
        if (!v) continue;
        if (n.level == 0) {
            rc = add_record(a, k, kl, v, vl);
        } else {
            if (vl < 8) { rc = -1; break; }
            uint64_t child = omap_lookup(vol, a->volume_omap_tree, le64(v));
            rc = child ? walk_fs_tree(vol, child, depth + 1, visited_nodes) : -1;
        }
    }
    free(b);
    return rc;
}

static int cmp_inode(const void *x, const void *y) {
    const Inode *a = x, *b = y;
    return a->id < b->id ? -1 : a->id > b->id;
}
static int cmp_drec(const void *x, const void *y) {
    const Drec *a = x, *b = y;
    return a->parent < b->parent ? -1 : a->parent > b->parent ? 1 : strcmp(a->name, b->name);
}
static int cmp_ext(const void *x, const void *y) {
    const Ext *a = x, *b = y;
    return a->owner < b->owner ? -1 : a->owner > b->owner ? 1 : a->logical < b->logical ? -1 : a->logical > b->logical;
}

static const Inode *inode(Apfs *a, uint64_t id) {
    size_t lo = 0, hi = a->ninodes;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (a->inodes[mid].id < id) lo = mid + 1;
        else hi = mid;
    }
    return lo < a->ninodes && a->inodes[lo].id == id ? &a->inodes[lo] : NULL;
}

static void to_node(TlVolume *vol, const Inode *in, TlNode *n) {
    memset(n, 0, sizeof *n);
    n->id = in->id, n->mode = in->mode, n->uid = in->uid, n->gid = in->gid, n->flags = in->flags;
    n->size = in->size, n->nlink = in->nlink;
    if (n->flags & 0x20) {
        int64_t z = tl_decmpfs_size(vol, n);
        if (z >= 0) n->size = (uint64_t)z;
    }
}

static int apfs_list(TlVolume *vol, const TlNode *dir, TlListFn visit, void *ctx) {
    Apfs *a = vol->impl;
    size_t lo = 0, hi = a->ndrecs;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (a->drecs[mid].parent < dir->id) lo = mid + 1;
        else hi = mid;
    }
    for (size_t i = lo; i < a->ndrecs && a->drecs[i].parent == dir->id; i++) {
        const Inode *in = inode(a, a->drecs[i].file_id);
        if (!in) continue;
        TlNode n;
        to_node(vol, in, &n);
        if (visit(a->drecs[i].name, &n, ctx)) return 1;
    }
    return 0;
}

/* Bytes of a data stream (a file's, or a big attribute's) through its extents. */
static ssize_t stream_read(TlVolume *vol, uint64_t owner, uint64_t size, uint64_t off, void *buf, size_t len) {
    Apfs *a = vol->impl;
    if (off >= size) return 0;
    if (len > size - off) len = (size_t)(size - off);
    size_t lo = 0, hi = a->nexts;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (a->exts[mid].owner < owner) lo = mid + 1;
        else hi = mid;
    }
    uint8_t *out = buf;
    size_t done = 0;
    for (size_t i = lo; i < a->nexts && a->exts[i].owner == owner && done < len; i++) {
        const Ext *e = &a->exts[i];
        if (e->len > UINT64_MAX - e->logical) return -1;
        uint64_t want = off + done;
        uint64_t e_end = e->logical + e->len;
        if (e_end <= want) continue;
        if (e->logical > want) {
            /* Mid-file sparse hole: zero only the gap before this extent. */
            uint64_t gap = e->logical - want;
            size_t z = (size_t)(gap < len - done ? gap : len - done);
            memset(out + done, 0, z);
            done += z;
            want += z;
            if (done >= len) break;
        }
        uint64_t in_ext = want - e->logical;
        size_t n = (size_t)(e->len - in_ext < len - done ? e->len - in_ext : len - done);
        if (!e->phys) {
            memset(out + done, 0, n); /* explicit sparse extent */
        } else {
            if (e->phys > UINT64_MAX / a->bs) return -1;
            uint64_t phys_off = e->phys * a->bs;
            if (in_ext > UINT64_MAX - phys_off) return -1;
            if (tl_vol_read(vol, phys_off + in_ext, out + done, n)) return -1;
        }
        done += n;
    }
    if (done < len) memset(out + done, 0, len - done), done = len; /* a hole at the end */
    return (ssize_t)done;
}

static const Xattr *find_xattr(Apfs *a, uint64_t owner, const char *name) {
    for (size_t i = 0; i < a->nxattrs; i++)
        if (a->xattrs[i].owner == owner && !strcmp(a->xattrs[i].name, name)) return &a->xattrs[i];
    return NULL;
}

static ssize_t apfs_get_xattr(TlVolume *vol, const TlNode *n, const char *name, void *buf, size_t len) {
    Apfs *a = vol->impl;
    const Xattr *x = find_xattr(a, n->id, name);
    if (!x) return -1;
    if (x->flags & 2) {
        size_t c = x->data_len < len ? x->data_len : len;
        if (buf && c) memcpy(buf, x->data, c);
        return x->data_len;
    }
    if (buf && stream_read(vol, x->stream_id, x->stream_size, 0, buf, len < x->stream_size ? len : (size_t)x->stream_size) < 0) return -1;
    return (ssize_t)x->stream_size;
}

static ssize_t apfs_read_fork(TlVolume *vol, const TlNode *n, int resource, uint64_t off, void *buf, size_t len) {
    Apfs *a = vol->impl;
    if (resource) {
        const Xattr *x = find_xattr(a, n->id, "com.apple.ResourceFork");
        if (!x) return -1;
        if (x->flags & 2) {
            if (off >= x->data_len) return 0;
            size_t c = x->data_len - off < len ? x->data_len - (size_t)off : len;
            if (c) memcpy(buf, x->data + off, c);
            return (ssize_t)c;
        }
        return stream_read(vol, x->stream_id, x->stream_size, off, buf, len);
    }
    const Inode *in = inode(a, n->id);
    if (!in) return -1;
    return stream_read(vol, in->private_id, in->size, off, buf, len);
}

static uint64_t apfs_fork_size(TlVolume *vol, const TlNode *n, int resource) {
    Apfs *a = vol->impl;
    if (resource) {
        const Xattr *x = find_xattr(a, n->id, "com.apple.ResourceFork");
        return !x ? 0 : (x->flags & 2) ? x->data_len : x->stream_size;
    }
    const Inode *in = inode(a, n->id);
    return in ? in->size : 0;
}

static ssize_t apfs_readlink(TlVolume *vol, const TlNode *n, char *buf, size_t len) {
    ssize_t r = apfs_get_xattr(vol, n, "com.apple.fs.symlink", buf, len);
    if (r < 0) return -1;
    if ((size_t)r > len) r = (ssize_t)len;
    while (r > 0 && buf[r - 1] == 0) r--; /* stored with its NUL */
    return r;
}

static void apfs_close(TlVolume *vol) {
    Apfs *a = vol->impl;
    for (size_t i = 0; i < a->ndrecs; i++) free(a->drecs[i].name);
    for (size_t i = 0; i < a->nxattrs; i++) free(a->xattrs[i].name), free(a->xattrs[i].data);
    free(a->inodes), free(a->drecs), free(a->exts), free(a->xattrs);
    free(a);
    free(vol);
}

static const TlVolOps apfs_ops = {"APFS", apfs_list, apfs_read_fork, apfs_fork_size, apfs_get_xattr, apfs_readlink, apfs_close};

TlVolume *tl_apfs_open(TlDisk *disk, uint64_t base, char *err, size_t errlen) {
    TlVolume *vol = calloc(1, sizeof *vol);
    Apfs *a = calloc(1, sizeof *a);
    if (!vol || !a) { free(vol); free(a); tl_set_err(err, errlen, "out of memory"); return NULL; }
    vol->ops = &apfs_ops, vol->disk = disk, vol->base = base, vol->impl = a;
    uint8_t sb0[4096];
    if (tl_vol_read(vol, 0, sb0, sizeof sb0) || memcmp(sb0 + 32, "NXSB", 4)) {
        tl_set_err(err, errlen, "no APFS container");
        apfs_close(vol);
        return NULL;
    }
    a->bs = le32(sb0 + 36);
    if (a->bs < 4096 || a->bs > 65536 || (a->bs & (a->bs - 1))) {
        tl_set_err(err, errlen, "bad APFS block size");
        apfs_close(vol);
        return NULL;
    }
    uint8_t *sb = malloc(a->bs), *b = malloc(a->bs);
    if (!sb || !b) {
        free(sb);
        free(b);
        tl_set_err(err, errlen, "out of memory");
        apfs_close(vol);
        return NULL;
    }
    memcpy(sb, sb0, sizeof sb0 < a->bs ? sizeof sb0 : a->bs);
    if (a->bs > sizeof sb0 && read_block(vol, 0, sb)) {
        free(sb);
        free(b);
        tl_set_err(err, errlen, "cannot read APFS superblock");
        apfs_close(vol);
        return NULL;
    }
    /* The newest superblock in the checkpoint descriptor area. */
    uint32_t desc_blocks = le32(sb + 104);
    uint64_t desc_base = le64(sb + 112);
    a->xid = le64(sb + 16);
    if (!(desc_blocks & 0x80000000u) && desc_blocks <= APFS_MAX_DESC_BLOCKS) {
        for (uint32_t i = 0; i < desc_blocks; i++) {
            if (desc_base > UINT64_MAX - i || read_block(vol, desc_base + i, b)) break;
            if ((le32(b + 24) & 0xffff) == 1 && !memcmp(b + 32, "NXSB", 4) && le64(b + 16) > a->xid) {
                memcpy(sb, b, a->bs);
                a->xid = le64(b + 16);
            }
        }
    }
    uint64_t omap = le64(sb + 160), fs_oid = le64(sb + 184);
    int ok = 0;
    if (omap && fs_oid && !read_block(vol, omap, b)) {
        a->container_omap_tree = le64(b + 48);
        uint64_t vsb_block = omap_lookup(vol, a->container_omap_tree, fs_oid);
        if (vsb_block && !read_block(vol, vsb_block, b) && !memcmp(b + 32, "APSB", 4)) {
            uint64_t incompat = le64(b + 56), fs_flags = le64(b + 264);
            a->hashed_names = (incompat & (1 | 8)) != 0;
            snprintf(vol->name, sizeof vol->name, "%.255s", (const char *)b + 704);
            uint64_t vol_omap = le64(b + 128), root_tree = le64(b + 136);
            if (!(fs_flags & 1 /* APFS_FS_UNENCRYPTED */) || (fs_flags & 8 /* APFS_FS_ONEKEY */)) {
                tl_set_err(err, errlen, "Encrypted APFS volumes are not supported.");
            } else if (vol_omap && !read_block(vol, vol_omap, b)) {
                a->volume_omap_tree = le64(b + 48);
                uint64_t root_block = omap_lookup(vol, a->volume_omap_tree, root_tree);
                size_t visited = 0;
                if (root_block && !walk_fs_tree(vol, root_block, 0, &visited)) ok = 1;
                else tl_set_err(err, errlen, "cannot read the APFS file tree");
            }
        }
    }
    free(sb), free(b);
    if (!ok) {
        if (err && !*err) tl_set_err(err, errlen, "cannot read the APFS volume");
        apfs_close(vol);
        return NULL;
    }
    if (a->ninodes > 1) qsort(a->inodes, a->ninodes, sizeof *a->inodes, cmp_inode);
    if (a->ndrecs > 1) qsort(a->drecs, a->ndrecs, sizeof *a->drecs, cmp_drec);
    if (a->nexts > 1) qsort(a->exts, a->nexts, sizeof *a->exts, cmp_ext);
    const Inode *root = inode(a, 2);
    if (root) to_node(vol, root, &vol->root);
    else vol->root = (TlNode){.id = 2, .mode = S_IFDIR | 0755, .nlink = 1};
    return vol;
}

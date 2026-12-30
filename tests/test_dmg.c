/* SPDX-License-Identifier: GPL-2.0-or-later */
#if !defined(__APPLE__) && !defined(_POSIX_C_SOURCE) && !defined(_GNU_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "tl_dmg.h"
#include "tl_policy.h"
#include "zip_import.h"

#include <assert.h>
#ifndef TL_NO_BZIP2
#include <bzlib.h>
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

static void put_be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static void put_be64(uint8_t *p, uint64_t v) { put_be32(p, (uint32_t)(v >> 32)); put_be32(p + 4, (uint32_t)v); }

static void put_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void put_le64(uint8_t *p, uint64_t v) { put_le32(p, (uint32_t)v); put_le32(p + 4, (uint32_t)(v >> 32)); }

static void write_all_file(const char *path, const void *data, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(fd >= 0);
    const uint8_t *p = data;
    size_t done = 0;
    while (done < len) {
        ssize_t w = write(fd, p + done, len - done);
        assert(w > 0);
        done += (size_t)w;
    }
    close(fd);
}

static char *read_all_file(const char *path, size_t *out_len) {
    int fd = open(path, O_RDONLY);
    assert(fd >= 0);
    struct stat st;
    assert(fstat(fd, &st) == 0);
    char *b = malloc((size_t)st.st_size + 1);
    assert(b != NULL);
    ssize_t r = read(fd, b, (size_t)st.st_size);
    assert(r == st.st_size);
    b[r] = '\0';
    close(fd);
    if (out_len) *out_len = (size_t)r;
    return b;
}

static char *b64_encode(const uint8_t *in, size_t len) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t out_len = ((len + 2) / 3) * 4;
    char *out = malloc(out_len + 1);
    assert(out != NULL);
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < len) v |= (uint32_t)in[i + 1] << 8;
        if (i + 2 < len) v |= (uint32_t)in[i + 2];
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = (i + 1 < len) ? tbl[(v >> 6) & 63] : '=';
        out[o++] = (i + 2 < len) ? tbl[v & 63] : '=';
    }
    out[o] = '\0';
    return out;
}

static void rm_rf_simple(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *dp = opendir(path);
        if (dp) {
            struct dirent *de;
            while ((de = readdir(dp)) != NULL) {
                if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
                char sub[1024];
                snprintf(sub, sizeof sub, "%s/%s", path, de->d_name);
                rm_rf_simple(sub);
            }
            closedir(dp);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
}

/* ---- UDIF tests ---- */

typedef struct TestChunk {
    uint32_t type;
    uint64_t rel_sec, count, rel_off, length;
} TestChunk;

static void write_udif(const char *path, const uint8_t *payload, size_t plen,
                       const TestChunk *chunks, uint32_t nchunks,
                       uint64_t koly_xml_off, uint64_t koly_xml_len, int override_xml) {
    size_t mlen = 204 + (size_t)nchunks * 40;
    uint8_t *mish = calloc(1, mlen);
    assert(mish != NULL);
    memcpy(mish, "mish", 4);
    put_be32(mish + 200, nchunks);
    for (uint32_t i = 0; i < nchunks; i++) {
        uint8_t *e = mish + 204 + 40 * i;
        put_be32(e, chunks[i].type);
        put_be64(e + 8, chunks[i].rel_sec);
        put_be64(e + 16, chunks[i].count);
        put_be64(e + 24, chunks[i].rel_off);
        put_be64(e + 32, chunks[i].length);
    }
    char *b64 = b64_encode(mish, mlen);
    free(mish);
    char xml[8192];
    int xlen = snprintf(xml, sizeof xml,
                        "<?xml version=\"1.0\"?><plist><dict><key>resource-fork</key><dict>"
                        "<key>blkx</key><array><dict><key>Name</key><string>disk</string>"
                        "<key>Data</key><data>%s</data></dict></array></dict></dict></plist>", b64);
    free(b64);
    assert(xlen > 0 && (size_t)xlen < sizeof xml);

    size_t total = plen + (size_t)xlen + 512;
    uint8_t *img = calloc(1, total);
    assert(img != NULL);
    if (plen) memcpy(img, payload, plen);
    memcpy(img + plen, xml, (size_t)xlen);
    uint8_t *koly = img + plen + (size_t)xlen;
    memcpy(koly, "koly", 4);
    put_be64(koly + 24, 0); /* data fork offset */
    put_be64(koly + 216, override_xml ? koly_xml_off : plen);
    put_be64(koly + 224, override_xml ? koly_xml_len : (uint64_t)xlen);
    put_be64(koly + 492, 0);
    write_all_file(path, img, total);
    free(img);
}

static void test_udif(const char *tmp) {
    char p[512], err[256];

    /* Encrypted DMG ("encrcdsa") */
    snprintf(p, sizeof p, "%s/enc.dmg", tmp);
    uint8_t enc[64] = "encrcdsa0123456789";
    write_all_file(p, enc, sizeof enc);
    assert(tl_disk_open(p, err, sizeof err) == NULL);
    assert(strstr(err, "Encrypted disk images") != NULL);

    /* Valid UDIF with raw + zero + zlib + bzip2 + ADC chunks (5 sectors; zero sector 3 when TL_NO_BZIP2) */
    uint8_t s0[512], s2[512], s4[512];
    memset(s0, 'R', sizeof s0);
    memset(s2, 'Z', sizeof s2);
    memset(s4, 'A', sizeof s4);

    uint8_t zbuf[1024];
    uLongf zlen = sizeof zbuf;
    assert(compress(zbuf, &zlen, s2, sizeof s2) == Z_OK);

#ifndef TL_NO_BZIP2
    uint8_t s3[512];
    memset(s3, 'B', sizeof s3);
    char bbuf[1024];
    unsigned int blen = sizeof bbuf;
    assert(BZ2_bzBuffToBuffCompress(bbuf, &blen, (char *)s3, sizeof s3, 1, 0, 0) == BZ_OK);
#endif

    /* ADC encoding of 512 'A' bytes: literal 'A' (0x80, 'A'), then 2-byte match runs dist=1 */
    uint8_t adcbuf[64];
    size_t alen = 0;
    adcbuf[alen++] = 0x80; adcbuf[alen++] = 'A'; /* literal 1 byte */
    size_t rem = 511;
    while (rem > 0) {
        size_t run = rem > 67 ? 67 : rem;
        assert(run >= 4);
        adcbuf[alen++] = (uint8_t)(0x40 | (run - 4));
        adcbuf[alen++] = 0x00;
        adcbuf[alen++] = 0x00; /* dist = 1 */
        rem -= run;
    }

    uint8_t payload[4096];
    size_t off = 0;
    size_t off0 = off; memcpy(payload + off, s0, 512); off += 512;
    size_t off2 = off; memcpy(payload + off, zbuf, zlen); off += zlen;
#ifndef TL_NO_BZIP2
    size_t off3 = off; memcpy(payload + off, bbuf, blen); off += blen;
#endif
    size_t off4 = off; memcpy(payload + off, adcbuf, alen); off += alen;

    TestChunk ok_chunks[5] = {
        {0x00000001u, 0, 1, off0, 512},      /* raw */
        {0x00000000u, 1, 1, 0, 0},           /* zero */
        {0x80000005u, 2, 1, off2, zlen},     /* zlib */
#ifndef TL_NO_BZIP2
        {0x80000006u, 3, 1, off3, blen},     /* bzip2 */
#else
        {0x00000000u, 3, 1, 0, 0},           /* zero (bzip2 skipped without libbz2) */
#endif
        {0x80000004u, 4, 1, off4, alen},     /* ADC */
    };
    snprintf(p, sizeof p, "%s/valid.dmg", tmp);
    write_udif(p, payload, off, ok_chunks, 5, 0, 0, 0);
    TlDisk *d = tl_disk_open(p, err, sizeof err);
    assert(d != NULL);
    assert(tl_disk_size(d) == 5 * 512);
    uint8_t got[5 * 512];
    assert(tl_disk_read(d, 0, got, sizeof got) == 0);
    for (int i = 0; i < 512; i++) assert(got[i] == 'R');
    for (int i = 0; i < 512; i++) assert(got[512 + i] == 0);
    for (int i = 0; i < 512; i++) assert(got[1024 + i] == 'Z');
#ifndef TL_NO_BZIP2
    for (int i = 0; i < 512; i++) assert(got[1536 + i] == 'B');
#else
    for (int i = 0; i < 512; i++) assert(got[1536 + i] == 0);
#endif
    for (int i = 0; i < 512; i++) assert(got[2048 + i] == 'A');
    /* uint64 wraparound read rejected */
    assert(tl_disk_read(d, UINT64_MAX - 8, got, 16) == -1);
    tl_disk_close(d);

    /* XML table offset+length wraparound */
    snprintf(p, sizeof p, "%s/wrap.dmg", tmp);
    write_udif(p, payload, off, ok_chunks, 1, UINT64_MAX - 10, 20, 1);
    assert(tl_disk_open(p, err, sizeof err) == NULL);

    /* Huge compressed chunk (> 64 MiB) rejected */
    TestChunk huge = {0x80000005u, 0, (128u << 20) / 512, 0, 16};
    snprintf(p, sizeof p, "%s/huge.dmg", tmp);
    write_udif(p, payload, 16, &huge, 1, 0, 0, 0);
    assert(tl_disk_open(p, err, sizeof err) == NULL);

    /* LZFSE & LZMA rejected on Linux test build */
#ifndef __APPLE__
    TestChunk lzfse = {0x80000007u, 0, 1, 0, 8};
    snprintf(p, sizeof p, "%s/lzfse.dmg", tmp);
    write_udif(p, payload, 8, &lzfse, 1, 0, 0, 0);
    assert(tl_disk_open(p, err, sizeof err) == NULL);
    assert(strstr(err, "Unsupported DMG codec on Linux test build") != NULL);

    TestChunk lzma = {0x80000008u, 0, 1, 0, 8};
    snprintf(p, sizeof p, "%s/lzma.dmg", tmp);
    write_udif(p, payload, 8, &lzma, 1, 0, 0, 0);
    assert(tl_disk_open(p, err, sizeof err) == NULL);
    assert(strstr(err, "Unsupported DMG codec on Linux test build") != NULL);
#endif
}

/* ---- HFS+ tests ---- */

static void write_hfs_fork(uint8_t *p, uint64_t size, uint32_t blocks, uint32_t start, uint32_t count) {
    put_be64(p, size);
    put_be32(p + 12, blocks);
    put_be32(p + 16, start);
    put_be32(p + 20, count);
}

static void build_hfs_image(const char *path, uint32_t first_leaf, uint32_t node1_flink, int bad_rec_off, int add_app) {
    const uint32_t bs = 4096;
    const uint32_t nblocks = 16;
    uint8_t *img = calloc(nblocks, bs);
    assert(img != NULL);

    /* Volume header at offset 1024 */
    uint8_t *vh = img + 1024;
    vh[0] = 'H'; vh[1] = '+';
    put_be32(vh + 40, bs);
    /* Catalog B-tree in blocks 2..3 (2 nodes of 4096) */
    write_hfs_fork(vh + 272, 2 * bs, 2, 2, 2);
    /* Attributes B-tree in blocks 4..5 if testing bad xattr? Leave empty for clean catalog test. */

    uint8_t *cat = img + 2 * bs;
    /* Node 0: header node */
    cat[8] = 1; /* header */
    put_be16(cat + 10, 1);
    put_be32(cat + 14 + 2, 1); /* root */
    put_be32(cat + 14 + 10, first_leaf); /* first_leaf */
    put_be16(cat + 14 + 18, 4096); /* node_size */

    /* Node 1: leaf node */
    uint8_t *nd = cat + 4096;
    put_be32(nd, node1_flink);
    nd[8] = (uint8_t)-1; /* leaf */
    uint16_t pos = 14;
    uint16_t nrec = 0;

    if (bad_rec_off == 1) {
        nrec = 1;
        put_be16(nd + 10, nrec);
        put_be16(nd + 4096 - 2, 4095); /* OOB record offset past tbl_start */
    } else if (bad_rec_off == 2) {
        nrec = 1;
        put_be16(nd + 10, nrec);
        put_be16(nd + 14, 5000); /* oversized key length */
        put_be16(nd + 4096 - 2, 14);
    } else if (bad_rec_off == 3) {
        nrec = 1;
        put_be16(nd + 10, nrec);
        put_be16(nd + 4000, 6);
        put_be16(nd + 4008, 2); /* file record, but reclen < 248 */
        put_be16(nd + 4096 - 2, 4000);
    } else if (add_app) {
        /* File record under root (parent=2): "hello.txt" pointing to block 8 (len 5) */
        const char *fname = "hello.txt";
        size_t flen = strlen(fname);
        uint16_t rec_off = pos;
        uint16_t klen = (uint16_t)(6 + flen * 2);
        put_be16(nd + pos, klen);
        put_be32(nd + pos + 2, 2); /* parent */
        put_be16(nd + pos + 6, (uint16_t)flen);
        for (size_t i = 0; i < flen; i++) put_be16(nd + pos + 8 + i * 2, (uint16_t)fname[i]);
        pos = (uint16_t)(pos + 2 + klen);
        uint8_t *rec = nd + pos;
        put_be16(rec, 2); /* file */
        put_be32(rec + 8, 16); /* id */
        put_be16(rec + 42, S_IFREG | 0644);
        write_hfs_fork(rec + 88, 5, 1, 8, 1);
        memcpy(img + 8 * bs, "hello", 5);
        pos = (uint16_t)(pos + 248);
        put_be16(nd + 4096 - 2 * (++nrec), rec_off);
        put_be16(nd + 10, nrec);
    }

    write_all_file(path, img, nblocks * bs);
    free(img);
}

static void test_hfs(const char *tmp) {
    char p[512], err[256];
    TlDisk *d;

    /* node == 0xffffffff wraparound */
    snprintf(p, sizeof p, "%s/hfs_wrap.img", tmp);
    build_hfs_image(p, 0xffffffffu, 0, 0, 0);
    d = tl_disk_open(p, err, sizeof err);
    assert(d != NULL);
    assert(tl_volume_open(d, err, sizeof err) == NULL);
    tl_disk_close(d);

    /* cyclic leaf B-tree */
    snprintf(p, sizeof p, "%s/hfs_cycle.img", tmp);
    build_hfs_image(p, 1, 1, 0, 0);
    d = tl_disk_open(p, err, sizeof err);
    assert(d != NULL);
    assert(tl_volume_open(d, err, sizeof err) == NULL);
    tl_disk_close(d);

    /* bad record offset, oversized key length, and truncated file record */
    for (int mode = 1; mode <= 3; mode++) {
        snprintf(p, sizeof p, "%s/hfs_badrec_%d.img", tmp, mode);
        build_hfs_image(p, 1, 0, mode, 0);
        d = tl_disk_open(p, err, sizeof err);
        assert(d != NULL);
        assert(tl_volume_open(d, err, sizeof err) == NULL);
        tl_disk_close(d);
    }

    /* valid HFS+ read and single-file atomic extract */
    snprintf(p, sizeof p, "%s/hfs_ok.img", tmp);
    build_hfs_image(p, 1, 0, 0, 1);
    d = tl_disk_open(p, err, sizeof err);
    assert(d != NULL);
    TlVolume *v = tl_volume_open(d, err, sizeof err);
    assert(v != NULL);
    assert(strcmp(tl_volume_kind(v), "HFS+") == 0);
    char outf[512];
    snprintf(outf, sizeof outf, "%s/extracted.txt", tmp);
    assert(tl_volume_extract(v, "/hello.txt", outf, err, sizeof err) == 0);
    size_t len = 0;
    char *content = read_all_file(outf, &len);
    assert(len == 5 && memcmp(content, "hello", 5) == 0);
    free(content);
    tl_volume_close(v);
    tl_disk_close(d);
}

/* ---- APFS tests ---- */

typedef struct ApfsKv {
    uint8_t k[128];
    uint16_t klen;
    uint8_t v[160];
    uint16_t vlen;
} ApfsKv;

static void build_apfs_image(const char *path, uint64_t fs_flags, const ApfsKv *kvs, uint32_t nkvs) {
    const uint32_t bs = 4096;
    const uint32_t nblocks = 16;
    uint8_t *img = calloc(nblocks, bs);
    assert(img != NULL);

    /* Block 0: NXSB */
    uint8_t *nx = img;
    put_le64(nx + 16, 1); /* xid */
    memcpy(nx + 32, "NXSB", 4);
    put_le32(nx + 36, bs);
    put_le32(nx + 104, 0); /* desc_blocks */
    put_le64(nx + 160, 1); /* container omap block */
    put_le64(nx + 184, 100); /* fs_oid */

    /* Block 1: container omap -> tree at block 2 */
    put_le64(img + 1 * bs + 48, 2);

    /* Block 2: fixed-size omap btree mapping fs_oid 100 -> block 3 */
    uint8_t *co = img + 2 * bs;
    put_le16(co + 32, 1 | 2 | 4); /* root | leaf | fixed */
    put_le16(co + 34, 0); /* level 0 */
    put_le32(co + 36, 1); /* nkeys */
    put_le16(co + 40, 0); /* toff */
    put_le16(co + 42, 4); /* tlen */
    uint8_t *co_toc = co + 56;
    put_le16(co_toc, 0);   /* ko */
    put_le16(co_toc + 2, 16); /* vo */
    uint8_t *co_keys = co + 56 + 4;
    put_le64(co_keys, 100); /* oid */
    put_le64(co_keys + 8, 1); /* xid */
    uint8_t *co_vals_end = co + bs - 40;
    put_le64(co_vals_end - 16 + 8, 3); /* paddr = block 3 */

    /* Block 3: APSB */
    uint8_t *vsb = img + 3 * bs;
    memcpy(vsb + 32, "APSB", 4);
    put_le64(vsb + 56, 0); /* incompat (non-hashed names) */
    put_le64(vsb + 128, 4); /* vol omap block */
    put_le64(vsb + 136, 200); /* root tree oid */
    put_le64(vsb + 264, fs_flags);
    strcpy((char *)vsb + 704, "TestAPFS");

    /* Block 4: vol omap -> tree at block 5 */
    put_le64(img + 4 * bs + 48, 5);

    /* Block 5: fixed-size vol omap btree mapping root_tree 200 -> block 6 */
    uint8_t *vo = img + 5 * bs;
    put_le16(vo + 32, 1 | 2 | 4);
    put_le16(vo + 34, 0);
    put_le32(vo + 36, 1);
    put_le16(vo + 40, 0);
    put_le16(vo + 42, 4);
    put_le16(vo + 56, 0);
    put_le16(vo + 58, 16);
    put_le64(vo + 60, 200);
    put_le64(vo + 68, 1);
    put_le64(vo + bs - 40 - 16 + 8, 6);

    /* Block 6: variable-size fs tree leaf node */
    uint8_t *ft = img + 6 * bs;
    put_le16(ft + 32, 1 | 2); /* root | leaf (variable) */
    put_le16(ft + 34, 0);
    put_le32(ft + 36, nkvs);
    uint16_t tlen = (uint16_t)(nkvs * 8);
    put_le16(ft + 40, 0);
    put_le16(ft + 42, tlen);
    uint8_t *toc = ft + 56;
    uint8_t *keys = ft + 56 + tlen;
    uint8_t *vals_end = ft + bs - 40;
    uint16_t ko = 0, vo_off = 0;
    for (uint32_t i = 0; i < nkvs; i++) {
        memcpy(keys + ko, kvs[i].k, kvs[i].klen);
        vo_off = (uint16_t)(vo_off + kvs[i].vlen);
        memcpy(vals_end - vo_off, kvs[i].v, kvs[i].vlen);
        put_le16(toc + i * 8, ko);
        put_le16(toc + i * 8 + 2, kvs[i].klen);
        put_le16(toc + i * 8 + 4, vo_off);
        put_le16(toc + i * 8 + 6, kvs[i].vlen);
        ko = (uint16_t)(ko + kvs[i].klen);
    }

    /* Data blocks 8 and 9 for sparse hole test */
    memset(img + 8 * bs, 'A', bs);
    memset(img + 9 * bs, 'B', bs);

    write_all_file(path, img, nblocks * bs);
    free(img);
}

static int collect_names_cb(const char *name, const TlNode *node, void *ctx) {
    (void)node;
    char *out = ctx;
    if (out[0]) strcat(out, ",");
    strcat(out, name);
    return 0;
}

static void test_apfs(const char *tmp) {
    char p[512], err[256];
    TlDisk *d;

    /* ONEKEY (8), UNENCRYPTED|ONEKEY (9), and unflagged (0) must all be rejected */
    uint64_t bad_flags[3] = {0, 8, 9};
    for (int i = 0; i < 3; i++) {
        snprintf(p, sizeof p, "%s/apfs_enc_%d.img", tmp, i);
        build_apfs_image(p, bad_flags[i], NULL, 0);
        d = tl_disk_open(p, err, sizeof err);
        assert(d != NULL);
        assert(tl_volume_open(d, err, sizeof err) == NULL);
        assert(strstr(err, "Encrypted APFS") != NULL);
        tl_disk_close(d);
    }

    /* Crafted J_XATTR with embedded dl=65535 on 4-byte value (65 KB OOB regression) */
    ApfsKv bad_xattr = {0};
    put_le64(bad_xattr.k, ((uint64_t)4 << 60) | 10); /* J_XATTR, oid 10 */
    put_le16(bad_xattr.k + 8, 1);
    bad_xattr.k[10] = 'x';
    bad_xattr.klen = 11;
    put_le16(bad_xattr.v, 2); /* embedded */
    put_le16(bad_xattr.v + 2, 65535);
    bad_xattr.vlen = 4;
    snprintf(p, sizeof p, "%s/apfs_xattr_oob.img", tmp);
    build_apfs_image(p, 1, &bad_xattr, 1);
    d = tl_disk_open(p, err, sizeof err);
    assert(d != NULL);
    assert(tl_volume_open(d, err, sizeof err) == NULL);
    tl_disk_close(d);

    /* Sparse hole test + invalid "../evil" drec filtering */
    ApfsKv kvs[5];
    memset(kvs, 0, sizeof kvs);
    /* 0: inode 10, private_id 10, size 12288, regular file */
    put_le64(kvs[0].k, ((uint64_t)3 << 60) | 10);
    kvs[0].klen = 8;
    put_le64(kvs[0].v + 8, 10); /* private_id */
    put_le32(kvs[0].v + 56, 1); /* nlink */
    put_le16(kvs[0].v + 80, S_IFREG | 0644);
    put_le16(kvs[0].v + 92, 1); /* 1 xfield */
    kvs[0].v[96] = 8; /* INO_EXT_TYPE_DSTREAM */
    put_le16(kvs[0].v + 98, 8);
    put_le64(kvs[0].v + 100, 12288);
    kvs[0].vlen = 108;

    /* 1: valid drec "sparse.bin" -> inode 10 */
    put_le64(kvs[1].k, ((uint64_t)9 << 60) | 2);
    put_le16(kvs[1].k + 8, 11);
    memcpy(kvs[1].k + 10, "sparse.bin", 11);
    kvs[1].klen = 21;
    put_le64(kvs[1].v, 10);
    kvs[1].vlen = 8;

    /* 2: invalid drec "../evil" -> must be rejected/filtered by tl_entry_name_valid */
    put_le64(kvs[2].k, ((uint64_t)9 << 60) | 2);
    put_le16(kvs[2].k + 8, 8);
    memcpy(kvs[2].k + 10, "../evil", 8);
    kvs[2].klen = 18;
    put_le64(kvs[2].v, 10);
    kvs[2].vlen = 8;

    /* 3: extent [0..4096) -> phys block 8 ('A') */
    put_le64(kvs[3].k, ((uint64_t)8 << 60) | 10);
    put_le64(kvs[3].k + 8, 0);
    kvs[3].klen = 16;
    put_le64(kvs[3].v, 4096);
    put_le64(kvs[3].v + 8, 8);
    kvs[3].vlen = 16;

    /* 4: extent [8192..12288) -> phys block 9 ('B'), leaving mid-file hole [4096..8192) */
    put_le64(kvs[4].k, ((uint64_t)8 << 60) | 10);
    put_le64(kvs[4].k + 8, 8192);
    kvs[4].klen = 16;
    put_le64(kvs[4].v, 4096);
    put_le64(kvs[4].v + 8, 9);
    kvs[4].vlen = 16;

    snprintf(p, sizeof p, "%s/apfs_sparse.img", tmp);
    build_apfs_image(p, 1, kvs, 5);
    d = tl_disk_open(p, err, sizeof err);
    assert(d != NULL);
    TlVolume *v = tl_volume_open(d, err, sizeof err);
    assert(v != NULL);
    assert(strcmp(tl_volume_kind(v), "APFS") == 0);

    TlNode root, f;
    assert(tl_volume_lookup(v, "/", &root) == 0);
    char names[256] = "";
    tl_volume_list(v, &root, collect_names_cb, names);
    assert(strcmp(names, "sparse.bin") == 0);

    assert(tl_volume_lookup(v, "/sparse.bin", &f) == 0);
    uint8_t buf[12288];
    assert(tl_volume_read(v, &f, 0, buf, sizeof buf) == (ssize_t)sizeof buf);
    for (int i = 0; i < 4096; i++) assert(buf[i] == 'A');
    for (int i = 4096; i < 8192; i++) assert(buf[i] == 0);
    for (int i = 8192; i < 12288; i++) assert(buf[i] == 'B');

    uint8_t mid[5000];
    assert(tl_volume_read(v, &f, 5000, mid, sizeof mid) == (ssize_t)sizeof mid);
    for (int i = 0; i < 3192; i++) assert(mid[i] == 0);
    for (int i = 3192; i < 5000; i++) assert(mid[i] == 'B');

    tl_volume_close(v);
    tl_disk_close(d);
}

/* ---- tl_app_info tests ---- */

static void write_thin_macho(const char *path, uint32_t cpu, uint32_t sub, uint32_t build_minos) {
    uint8_t b[128] = {0};
    put_le32(b, 0xfeedfacfu);
    put_le32(b + 4, cpu);
    put_le32(b + 8, sub);
    if (build_minos) {
        put_le32(b + 16, 1); /* ncmds */
        put_le32(b + 20, 24); /* sizeofcmds */
        put_le32(b + 32, 0x32u); /* LC_BUILD_VERSION */
        put_le32(b + 36, 24); /* cmdsize */
        put_le32(b + 40, 1); /* PLATFORM_MACOS */
        put_le32(b + 44, build_minos);
    }
    write_all_file(path, b, sizeof b);
}

static void write_fat_macho(const char *path) {
    uint8_t b[512] = {0};
    put_be32(b, 0xcafebabeu); /* FAT_CIGAM on little-endian hosts */
    put_be32(b + 4, 3);
    /* arm64 slice at 128 */
    put_be32(b + 8, 0x0100000cu); put_be32(b + 12, 0); put_be32(b + 16, 128); put_be32(b + 20, 128);
    /* arm64e slice at 256 */
    put_be32(b + 28, 0x0100000cu); put_be32(b + 32, 2); put_be32(b + 36, 256); put_be32(b + 40, 64);
    /* x86_64 slice at 320 */
    put_be32(b + 48, 0x01000007u); put_be32(b + 52, 3); put_be32(b + 56, 320); put_be32(b + 60, 64);

    uint8_t *s = b + 128;
    put_le32(s, 0xfeedfacfu); put_le32(s + 4, 0x0100000cu); put_le32(s + 8, 0);
    put_le32(s + 16, 1); put_le32(s + 20, 24);
    put_le32(s + 32, 0x32u); put_le32(s + 36, 24); put_le32(s + 40, 1);
    put_le32(s + 44, (14u << 16) | (2u << 8) | 1u);
    write_all_file(path, b, sizeof b);
}

static void test_appinfo(const char *tmp) {
    char app[512], p[600], err[256];
    TlAppInfo info;

    snprintf(app, sizeof app, "%s/Demo.app", tmp);
    mkdir(app, 0755);
    snprintf(p, sizeof p, "%s/Contents", app); mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/Contents/MacOS", app); mkdir(p, 0755);

    /* Reject traversal CFBundleExecutable */
    snprintf(p, sizeof p, "%s/Contents/Info.plist", app);
    const char *evil = "<plist><dict><key>CFBundleExecutable</key><string>../../evil</string></dict></plist>";
    write_all_file(p, evil, strlen(evil));
    assert(tl_app_info(app, &info, err, sizeof err) == -1);
    assert(strstr(err, "invalid executable") != NULL);

    /* Valid XML plist + fat Mach-O */
    const char *good = "<plist><dict>"
                       "<key>CFBundleDisplayName</key><string>A &amp; B</string>"
                       "<key>CFBundleIdentifier</key><string>com.example.ab</string>"
                       "<key>CFBundleExecutable</key><string>Demo</string>"
                       "<key>LSMinimumSystemVersion</key><string>13.0</string>"
                       "</dict></plist>";
    write_all_file(p, good, strlen(good));
    snprintf(p, sizeof p, "%s/Contents/MacOS/Demo", app);
    write_fat_macho(p);
    assert(tl_app_info(app, &info, err, sizeof err) == 0);
    assert(strcmp(info.name, "A & B") == 0);
    assert(strcmp(info.identifier, "com.example.ab") == 0);
    assert(strcmp(info.executable, "Demo") == 0);
    assert(strcmp(info.min_macos, "13.0") == 0);
    assert(info.has_arm64 && info.has_arm64e && info.has_x86_64);
    assert(strcmp(info.build_min_macos, "14.2.1") == 0);

    /* Thin Mach-O arch checks */
    snprintf(p, sizeof p, "%s/thin_x64", tmp);
    write_thin_macho(p, 0x01000007u, 3, 0);
    assert(tl_app_info(p, &info, err, sizeof err) == 0);
    assert(info.has_x86_64 && !info.has_arm64 && !info.has_arm64e);

    snprintf(p, sizeof p, "%s/thin_arm64e", tmp);
    write_thin_macho(p, 0x0100000cu, 2, 0);
    assert(tl_app_info(p, &info, err, sizeof err) == 0);
    assert(info.has_arm64e && !info.has_arm64);

    /* Crafted Mach-O with cmdsize == 0 must terminate cleanly */
    snprintf(p, sizeof p, "%s/bad_cmdsize", tmp);
    uint8_t bad[64] = {0};
    put_le32(bad, 0xfeedfacfu); put_le32(bad + 4, 0x0100000cu);
    put_le32(bad + 16, 100); put_le32(bad + 20, 16);
    write_all_file(p, bad, sizeof bad);
    assert(tl_app_info(p, &info, err, sizeof err) == 0);
    assert(info.has_arm64);
}

/* ---- Synthetic ZIP builder & tests ---- */

typedef struct Buf {
    uint8_t *data;
    size_t len, cap;
} Buf;

static void buf_push(Buf *b, const void *p, size_t n) {
    if (b->len + n > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 4096;
        while (ncap < b->len + n) ncap *= 2;
        b->data = realloc(b->data, ncap);
        assert(b->data != NULL);
        b->cap = ncap;
    }
    if (n) memcpy(b->data + b->len, p, n);
    b->len += n;
}

typedef struct ZItem {
    const char *name;
    const uint8_t *raw;
    size_t raw_len;
    uint16_t method;
    uint32_t mode; /* Unix st_mode */
    int lie_small_usize;
} ZItem;

static void build_zip(const char *path, const ZItem *items, size_t nitems) {
    Buf body = {0}, cd = {0};
    for (size_t i = 0; i < nitems; i++) {
        const ZItem *it = &items[i];
        uint32_t lhoff = (uint32_t)body.len;
        uint32_t crc = (uint32_t)crc32(crc32(0L, Z_NULL, 0), it->raw, (uInt)it->raw_len);
        uint8_t *comp = NULL;
        size_t clen = it->raw_len;
        const uint8_t *payload = it->raw;

        if (it->method == 8) {
            uLong bound = compressBound((uLong)it->raw_len) + 32;
            comp = malloc(bound);
            assert(comp != NULL);
            z_stream z = {0};
            assert(deflateInit2(&z, Z_BEST_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) == Z_OK);
            z.next_in = (Bytef *)it->raw;
            z.avail_in = (uInt)it->raw_len;
            z.next_out = comp;
            z.avail_out = (uInt)bound;
            assert(deflate(&z, Z_FINISH) == Z_STREAM_END);
            clen = bound - z.avail_out;
            deflateEnd(&z);
            payload = comp;
        }
        uint32_t hdr_usize = it->lie_small_usize ? 100u : (uint32_t)it->raw_len;
        uint16_t nlen = (uint16_t)strlen(it->name);

        uint8_t lh[30] = {0};
        put_le32(lh, 0x04034b50u);
        put_le16(lh + 4, 20);
        put_le16(lh + 8, it->method);
        put_le32(lh + 14, crc);
        put_le32(lh + 18, (uint32_t)clen);
        put_le32(lh + 22, hdr_usize);
        put_le16(lh + 26, nlen);
        buf_push(&body, lh, sizeof lh);
        buf_push(&body, it->name, nlen);
        buf_push(&body, payload, clen);

        uint8_t ce[46] = {0};
        put_le32(ce, 0x02014b50u);
        put_le16(ce + 4, 0x031eu); /* Unix */
        put_le16(ce + 6, 20);
        put_le16(ce + 10, it->method);
        put_le32(ce + 16, crc);
        put_le32(ce + 20, (uint32_t)clen);
        put_le32(ce + 24, hdr_usize);
        put_le16(ce + 28, nlen);
        put_le32(ce + 38, it->mode << 16);
        put_le32(ce + 42, lhoff);
        buf_push(&cd, ce, sizeof ce);
        buf_push(&cd, it->name, nlen);
        free(comp);
    }

    uint8_t eocd[22] = {0};
    put_le32(eocd, 0x06054b50u);
    put_le16(eocd + 8, (uint16_t)nitems);
    put_le16(eocd + 10, (uint16_t)nitems);
    put_le32(eocd + 12, (uint32_t)cd.len);
    put_le32(eocd + 16, (uint32_t)body.len);
    buf_push(&body, cd.data, cd.len);
    buf_push(&body, eocd, sizeof eocd);
    write_all_file(path, body.data, body.len);
    free(body.data);
    free(cd.data);
}

static void test_zip_import(const char *tmp) {
    char zpath[512], dest[512], p[600], err[256];
    const uint8_t plist[] = "plist-data";
    const uint8_t bin[] = "binary-payload-deflated-binary-payload-deflated";
    const uint8_t lnk_cur[] = "A";
    const uint8_t lnk_foo[] = "Versions/Current/Foo";

    /* 1. Valid .app with confined symlinks, deflate file, and __MACOSX skipped */
    ZItem valid_items[] = {
        {"__MACOSX/._My.app", plist, sizeof plist - 1, 0, S_IFREG | 0644, 0},
        {"My.app/", NULL, 0, 0, S_IFDIR | 0755, 0},
        {"My.app/Contents/Info.plist", plist, sizeof plist - 1, 0, S_IFREG | 0644, 0},
        {"My.app/Contents/Frameworks/Foo.framework/Versions/A/Foo", bin, sizeof bin - 1, 8, S_IFREG | 0755, 0},
        {"My.app/Contents/Frameworks/Foo.framework/Versions/Current", lnk_cur, sizeof lnk_cur - 1, 0, S_IFLNK | 0777, 0},
        {"My.app/Contents/Frameworks/Foo.framework/Foo", lnk_foo, sizeof lnk_foo - 1, 0, S_IFLNK | 0777, 0},
    };
    snprintf(zpath, sizeof zpath, "%s/valid.zip", tmp);
    snprintf(dest, sizeof dest, "%s/out_valid", tmp);
    build_zip(zpath, valid_items, sizeof valid_items / sizeof valid_items[0]);
    assert(tl_zip_import(zpath, dest, err, sizeof err) == 1);

    snprintf(p, sizeof p, "%s/My.app/Contents/Frameworks/Foo.framework/Foo", dest);
    char lbuf[128];
    ssize_t lr = readlink(p, lbuf, sizeof lbuf - 1);
    assert(lr > 0); lbuf[lr] = '\0';
    assert(strcmp(lbuf, "Versions/Current/Foo") == 0);
    size_t fl = 0;
    char *fc = read_all_file(p, &fl); /* follows confined symlink chain! */
    assert(fl == sizeof bin - 1 && memcmp(fc, bin, fl) == 0);
    free(fc);
    assert(tl_zip_import(zpath, dest, err, sizeof err) == 1); /* atomic replace succeeds */

    /* 2. Valid .app inside one wrapper folder */
    ZItem wrap_items[] = {
        {"Release/Wrap.app/Contents/Info.plist", plist, sizeof plist - 1, 0, S_IFREG | 0644, 0},
    };
    snprintf(zpath, sizeof zpath, "%s/wrap.zip", tmp);
    snprintf(dest, sizeof dest, "%s/out_wrap", tmp);
    build_zip(zpath, wrap_items, 1);
    assert(tl_zip_import(zpath, dest, err, sizeof err) == 1);
    snprintf(p, sizeof p, "%s/Wrap.app/Contents/Info.plist", dest);
    struct stat st;
    assert(stat(p, &st) == 0);

    /* 3. Zip-slip ../evil rejected */
    ZItem slip_items[] = {
        {"../evil", plist, sizeof plist - 1, 0, S_IFREG | 0644, 0},
    };
    snprintf(zpath, sizeof zpath, "%s/slip.zip", tmp);
    snprintf(dest, sizeof dest, "%s/out_slip", tmp);
    build_zip(zpath, slip_items, 1);
    assert(tl_zip_import(zpath, dest, err, sizeof err) == -1);
    snprintf(p, sizeof p, "%s/evil", tmp);
    assert(lstat(p, &st) != 0);

    /* 4. Escaping symlink rejected */
    const uint8_t esc_tgt[] = "/etc/passwd";
    ZItem esc_items[] = {
        {"Bad.app/Contents/Info.plist", plist, sizeof plist - 1, 0, S_IFREG | 0644, 0},
        {"Bad.app/Contents/Link", esc_tgt, sizeof esc_tgt - 1, 0, S_IFLNK | 0777, 0},
    };
    snprintf(zpath, sizeof zpath, "%s/esc_sym.zip", tmp);
    snprintf(dest, sizeof dest, "%s/out_esc", tmp);
    build_zip(zpath, esc_items, 2);
    assert(tl_zip_import(zpath, dest, err, sizeof err) == -1);

    /* 5. Relative escaping symlink rejected */
    const uint8_t rel_esc[] = "../../etc/passwd";
    ZItem rel_esc_items[] = {
        {"Bad.app/Contents/Link", rel_esc, sizeof rel_esc - 1, 0, S_IFLNK | 0777, 0},
    };
    snprintf(zpath, sizeof zpath, "%s/rel_esc.zip", tmp);
    build_zip(zpath, rel_esc_items, 1);
    assert(tl_zip_import(zpath, dest, err, sizeof err) == -1);

    /* 6. Zip bomb (> 200x ratio for file > 1 MiB) */
    size_t bomb_sz = (1536u << 10);
    uint8_t *zeros = calloc(1, bomb_sz);
    assert(zeros != NULL);
    ZItem bomb_items[] = {
        {"Bomb.app/Contents/zeros", zeros, bomb_sz, 8, S_IFREG | 0644, 0},
    };
    snprintf(zpath, sizeof zpath, "%s/bomb.zip", tmp);
    snprintf(dest, sizeof dest, "%s/out_bomb", tmp);
    build_zip(zpath, bomb_items, 1);
    assert(tl_zip_import(zpath, dest, err, sizeof err) == -1);
    assert(strstr(err, "bomb") != NULL);

    /* 7. Lying header zip bomb (declared 100 bytes, stream inflates larger) */
    ZItem lie_items[] = {
        {"Lie.app/Contents/big", zeros, 2048, 8, S_IFREG | 0644, 1},
    };
    snprintf(zpath, sizeof zpath, "%s/lie.zip", tmp);
    build_zip(zpath, lie_items, 1);
    assert(tl_zip_import(zpath, dest, err, sizeof err) == -1);
    free(zeros);
}

int main(void) {
    char tmpl[] = "/tmp/tl_dmg_test.XXXXXX";
    char *tmp = mkdtemp(tmpl);
    assert(tmp != NULL);

    test_udif(tmp);
    test_hfs(tmp);
    test_apfs(tmp);
    test_appinfo(tmp);
    test_zip_import(tmp);

    rm_rf_simple(tmp);
    printf("test_dmg: all passed\n");
    return 0;
}

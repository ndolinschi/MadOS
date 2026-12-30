/* The UDIF container of a .dmg: a trailer ("koly") pointing at a property
   list whose "blkx" entries describe each partition as runs of sectors, each
   stored raw, zero-filled or compressed. */
#if !defined(__APPLE__) && !defined(_XOPEN_SOURCE) && !defined(_GNU_SOURCE)
#define _XOPEN_SOURCE 700
#endif

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <compression.h>
#endif
#if defined(__APPLE__) || !defined(TL_NO_BZIP2)
#include <bzlib.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include "tl_dmg.h"
#include "tl_dmg_private.h"

enum {
    CHUNK_ZERO = 0x00000000,
    CHUNK_RAW = 0x00000001,
    CHUNK_IGNORE = 0x00000002,
    CHUNK_ADC = 0x80000004,
    CHUNK_ZLIB = 0x80000005,
    CHUNK_BZIP2 = 0x80000006,
    CHUNK_LZFSE = 0x80000007,
    CHUNK_LZMA = 0x80000008,
    CHUNK_COMMENT = 0x7ffffffe,
    CHUNK_END = 0xffffffff,
};

enum {
    MAX_UDIF_PARTS = 256,
    MAX_UDIF_CHUNKS = 262144,
    MAX_CHUNK_BYTES = 64u << 20,
    MAX_CHUNK_SECTORS = MAX_CHUNK_BYTES / 512,
    MAX_PLIST_BYTES = 64u << 20,
};

typedef struct Chunk {
    uint64_t sector, count; /* absolute, in 512-byte sectors */
    uint64_t offset, length; /* in the file */
    uint32_t type;
} Chunk;

typedef struct Partition {
    char name[128];
    uint64_t sector, count;
} Partition;

#define CACHE_SLOTS 4

struct TlDisk {
    int fd;
    uint64_t file_size, size;
    Chunk *chunks;
    size_t nchunks;
    Partition *parts;
    int nparts;
    struct {
        long chunk;
        uint8_t *data;
        size_t cap;
        uint64_t used;
    } cache[CACHE_SLOTS];
    uint64_t tick;
    uint8_t *packed;
    size_t packed_cap;
};

void tl_set_err(char *err, size_t len, const char *fmt, ...) {
    if (!err || !len) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, len, fmt, ap);
    va_end(ap);
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

static int chunk_cmp(const void *a, const void *b) {
    const Chunk *x = a, *y = b;
    return x->sector < y->sector ? -1 : x->sector > y->sector;
}

static int is_compressed_chunk(uint32_t type) {
    return type == CHUNK_ADC || type == CHUNK_ZLIB || type == CHUNK_BZIP2 || type == CHUNK_LZFSE || type == CHUNK_LZMA;
}

static int add_blkx(TlDisk *d, const uint8_t *b, size_t len, const char *name, char *err, size_t errlen) {
    if (len < 204 || memcmp(b, "mish", 4)) {
        tl_set_err(err, errlen, "the image's partition table is damaged");
        return -1;
    }
    if (d->nparts >= MAX_UDIF_PARTS) {
        tl_set_err(err, errlen, "too many partitions in disk image");
        return -1;
    }
    uint64_t first = be64(b + 8), count = be64(b + 16), data_off = be64(b + 24);
    uint32_t n = be32(b + 200);
    if (n > MAX_UDIF_CHUNKS || d->nchunks > MAX_UDIF_CHUNKS - n) {
        tl_set_err(err, errlen, "too many chunks in disk image");
        return -1;
    }
    if ((uint64_t)n * 40 > len - 204) {
        tl_set_err(err, errlen, "the image's chunk table is truncated");
        return -1;
    }
    Partition *p = realloc(d->parts, (size_t)(d->nparts + 1) * sizeof *p);
    if (!p) { tl_set_err(err, errlen, "out of memory"); return -1; }
    d->parts = p;
    Partition *part = &d->parts[d->nparts++];
    snprintf(part->name, sizeof part->name, "%s", name ? name : "");
    part->sector = first, part->count = count;
    if (n == 0) return 0;
    Chunk *c = realloc(d->chunks, (d->nchunks + n) * sizeof *c);
    if (!c) { tl_set_err(err, errlen, "out of memory"); return -1; }
    d->chunks = c;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = b + 204 + 40 * (size_t)i;
        uint32_t type = be32(e);
        if (type == CHUNK_COMMENT || type == CHUNK_END) continue;
#ifndef __APPLE__
        if (type == CHUNK_LZFSE || type == CHUNK_LZMA) {
            tl_set_err(err, errlen, "Unsupported DMG codec on Linux test build");
            return -1;
        }
#endif
        uint64_t rel_sec = be64(e + 8);
        uint64_t ch_count = be64(e + 16);
        uint64_t rel_off = be64(e + 24);
        uint64_t ch_len = be64(e + 32);
        if (ch_count == 0) continue;
        if (first > UINT64_MAX - rel_sec) { tl_set_err(err, errlen, "chunk sector overflow"); return -1; }
        uint64_t ch_sector = first + rel_sec;
        if (ch_sector > UINT64_MAX - ch_count) { tl_set_err(err, errlen, "chunk range overflow"); return -1; }
        uint64_t end_sec = ch_sector + ch_count;
        if (end_sec > UINT64_MAX / 512) { tl_set_err(err, errlen, "chunk byte size overflow"); return -1; }
        if (data_off > UINT64_MAX - rel_off) { tl_set_err(err, errlen, "chunk offset overflow"); return -1; }
        if (is_compressed_chunk(type) && ch_count > MAX_CHUNK_SECTORS) {
            tl_set_err(err, errlen, "compressed chunk exceeds 64 MB limit");
            return -1;
        }
        Chunk *ch = &d->chunks[d->nchunks++];
        ch->type = type;
        ch->sector = ch_sector;
        ch->count = ch_count;
        ch->offset = data_off + rel_off;
        ch->length = ch_len;
        if (end_sec * 512 > d->size) d->size = end_sec * 512;
    }
    return 0;
}

#ifndef __APPLE__
static int b64_val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static uint8_t *b64_decode(const char *s, size_t slen, size_t *out_len) {
    size_t cap = (slen / 4 + 1) * 3;
    uint8_t *out = malloc(cap ? cap : 1);
    if (!out) return NULL;
    size_t o = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < slen; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        if (c == '=') break;
        int v = b64_val(c);
        if (v < 0) { free(out); return NULL; }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[o++] = (uint8_t)((acc >> bits) & 0xffu);
        }
    }
    *out_len = o;
    return out;
}

static const char *find_tag_span(const char *s, const char *end, const char *open_tag, const char *close_tag,
                                 const char **body_start, const char **body_end) {
    size_t olen = strlen(open_tag), clen = strlen(close_tag);
    const char *p = s;
    while (p < end && (size_t)(end - p) >= olen) {
        const char *hit = strstr(p, open_tag);
        if (!hit || hit >= end) return NULL;
        const char *bs = hit + olen;
        const char *be = strstr(bs, close_tag);
        if (!be || be > end) return NULL;
        *body_start = bs;
        *body_end = be;
        return be + clen;
    }
    return NULL;
}

/* Minimal XML plist reader for Linux builds: extracts resource-fork/blkx Data and Name entries. */
static int parse_blkx_xml(TlDisk *d, const uint8_t *xml, size_t len, char *err, size_t errlen) {
    char *text = malloc(len + 1);
    if (!text) { tl_set_err(err, errlen, "out of memory"); return -1; }
    memcpy(text, xml, len);
    text[len] = '\0';
    const char *rf = strstr(text, "<key>resource-fork</key>");
    const char *bk = rf ? strstr(rf, "<key>blkx</key>") : NULL;
    const char *arr_s = bk ? strstr(bk, "<array>") : NULL;
    const char *arr_e = arr_s ? strstr(arr_s, "</array>") : NULL;
    if (!arr_s || !arr_e) {
        free(text);
        tl_set_err(err, errlen, "the image's partition table cannot be read");
        return -1;
    }
    const char *p = arr_s + 7;
    int rc = 0;
    int saw_any = 0;
    while (p < arr_e && rc == 0) {
        const char *ds = strstr(p, "<dict>");
        if (!ds || ds >= arr_e) break;
        const char *de = strstr(ds + 6, "</dict>");
        if (!de || de > arr_e) { rc = -1; break; }
        char name[128] = "";
        const char *data_s = NULL, *data_e = NULL;
        const char *kp = ds + 6;
        while (kp < de) {
            const char *ks = NULL, *ke = NULL;
            const char *after = find_tag_span(kp, de, "<key>", "</key>", &ks, &ke);
            if (!after) break;
            size_t klen = (size_t)(ke - ks);
            if (klen == 4 && !memcmp(ks, "Data", 4)) {
                const char *next = find_tag_span(after, de, "<data>", "</data>", &data_s, &data_e);
                kp = next ? next : after;
            } else if ((klen == 4 && !memcmp(ks, "Name", 4)) || (klen == 6 && !memcmp(ks, "CFName", 6))) {
                const char *vs = NULL, *ve = NULL;
                const char *next = find_tag_span(after, de, "<string>", "</string>", &vs, &ve);
                if (next && !name[0]) {
                    size_t vl = (size_t)(ve - vs);
                    if (vl >= sizeof name) vl = sizeof name - 1;
                    memcpy(name, vs, vl);
                    name[vl] = '\0';
                }
                kp = next ? next : after;
            } else {
                kp = after;
            }
        }
        if (data_s && data_e) {
            size_t blen = 0;
            uint8_t *bytes = b64_decode(data_s, (size_t)(data_e - data_s), &blen);
            if (!bytes) {
                tl_set_err(err, errlen, "the image's partition table cannot be decoded");
                rc = -1;
            } else {
                saw_any = 1;
                rc = add_blkx(d, bytes, blen, name, err, errlen);
                free(bytes);
            }
        }
        p = de + 7;
    }
    free(text);
    if (!saw_any && rc == 0) {
        tl_set_err(err, errlen, "the image's partition table cannot be read");
        return -1;
    }
    return rc;
}
#endif

static int read_plist(TlDisk *d, uint64_t off, uint64_t len, char *err, size_t errlen) {
    if (!len || off > d->file_size || len > d->file_size - off || len > MAX_PLIST_BYTES) {
        tl_set_err(err, errlen, "the image's table is damaged");
        return -1;
    }
    uint8_t *xml = malloc((size_t)len);
    if (!xml || pread(d->fd, xml, (size_t)len, (off_t)off) != (ssize_t)len) {
        free(xml);
        tl_set_err(err, errlen, "cannot read the image's table");
        return -1;
    }
    int rc = -1;
#ifdef __APPLE__
    CFDataRef data = CFDataCreateWithBytesNoCopy(NULL, xml, (CFIndex)len, kCFAllocatorNull);
    CFPropertyListRef plist = CFPropertyListCreateWithData(NULL, data, kCFPropertyListImmutable, NULL, NULL);
    CFRelease(data);
    if (plist && CFGetTypeID(plist) == CFDictionaryGetTypeID()) {
        CFDictionaryRef rf = CFDictionaryGetValue(plist, CFSTR("resource-fork"));
        CFArrayRef blkx = rf && CFGetTypeID(rf) == CFDictionaryGetTypeID() ? CFDictionaryGetValue(rf, CFSTR("blkx")) : NULL;
        if (blkx && CFGetTypeID(blkx) == CFArrayGetTypeID()) {
            rc = 0;
            for (CFIndex i = 0; i < CFArrayGetCount(blkx); i++) {
                CFDictionaryRef e = CFArrayGetValueAtIndex(blkx, i);
                if (CFGetTypeID(e) != CFDictionaryGetTypeID()) continue;
                CFDataRef bytes = CFDictionaryGetValue(e, CFSTR("Data"));
                CFStringRef name = CFDictionaryGetValue(e, CFSTR("Name"));
                if (!name || CFGetTypeID(name) != CFStringGetTypeID()) name = CFDictionaryGetValue(e, CFSTR("CFName"));
                char cname[128] = "";
                if (name && CFGetTypeID(name) == CFStringGetTypeID()) CFStringGetCString(name, cname, sizeof cname, kCFStringEncodingUTF8);
                if (!bytes || CFGetTypeID(bytes) != CFDataGetTypeID()) continue;
                if (add_blkx(d, CFDataGetBytePtr(bytes), (size_t)CFDataGetLength(bytes), cname, err, errlen)) { rc = -1; break; }
            }
        }
    }
    if (plist) CFRelease(plist);
#else
    rc = parse_blkx_xml(d, xml, (size_t)len, err, errlen);
#endif
    free(xml);
    if (rc && err && !err[0]) tl_set_err(err, errlen, "the image's partition table cannot be read");
    return rc;
}

TlDisk *tl_disk_open(const char *path, char *err, size_t errlen) {
    if (err && errlen) err[0] = '\0';
    if (!path || !path[0]) { tl_set_err(err, errlen, "empty disk image path"); return NULL; }
    TlDisk *d = calloc(1, sizeof *d);
    if (!d) { tl_set_err(err, errlen, "out of memory"); return NULL; }
    d->fd = open(path, O_RDONLY);
    struct stat st;
    if (d->fd < 0 || fstat(d->fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        tl_set_err(err, errlen, "cannot open %s: %s", path, d->fd < 0 ? strerror(errno) : "not a regular file");
        if (d->fd >= 0) close(d->fd);
        free(d);
        return NULL;
    }
    d->file_size = (uint64_t)st.st_size;
    for (int i = 0; i < CACHE_SLOTS; i++) d->cache[i].chunk = -1;

    if (d->file_size >= 8) {
        uint8_t magic[8];
        if (pread(d->fd, magic, 8, 0) == 8 && !memcmp(magic, "encrcdsa", 8)) {
            tl_set_err(err, errlen, "Encrypted disk images are not supported.");
            tl_disk_close(d);
            return NULL;
        }
    }

    uint8_t koly[512];
    if (d->file_size >= 512 && pread(d->fd, koly, 512, (off_t)(d->file_size - 512)) == 512 && !memcmp(koly, "koly", 4)) {
        uint64_t fork = be64(koly + 24);
        uint64_t xml_off = be64(koly + 216), xml_len = be64(koly + 224);
        if (read_plist(d, xml_off, xml_len, err, errlen)) { tl_disk_close(d); return NULL; }
        for (size_t i = 0; i < d->nchunks; i++) {
            if (d->chunks[i].offset > UINT64_MAX - fork) {
                tl_set_err(err, errlen, "chunk offset overflow");
                tl_disk_close(d);
                return NULL;
            }
            d->chunks[i].offset += fork;
        }
        if (d->nchunks > 1) qsort(d->chunks, d->nchunks, sizeof *d->chunks, chunk_cmp);
        uint64_t koly_sectors = be64(koly + 492);
        if (koly_sectors <= UINT64_MAX / 512 && koly_sectors * 512 > d->size) d->size = koly_sectors * 512;
    } else {
        /* No trailer: a plain disk or volume image. */
        d->chunks = calloc(1, sizeof *d->chunks);
        d->parts = calloc(1, sizeof *d->parts);
        if (!d->chunks || !d->parts) {
            tl_set_err(err, errlen, "out of memory");
            tl_disk_close(d);
            return NULL;
        }
        d->chunks[0] = (Chunk){0, d->file_size / 512, 0, d->file_size, CHUNK_RAW};
        d->nchunks = 1;
        d->size = d->file_size;
        d->parts[0] = (Partition){"whole image", 0, d->file_size / 512};
        d->nparts = 1;
    }
    return d;
}

void tl_disk_close(TlDisk *d) {
    if (!d) return;
    if (d->fd >= 0) close(d->fd);
    for (int i = 0; i < CACHE_SLOTS; i++) free(d->cache[i].data);
    free(d->packed);
    free(d->chunks);
    free(d->parts);
    free(d);
}

uint64_t tl_disk_size(const TlDisk *d) { return d->size; }
int tl_disk_partition_count(const TlDisk *d) { return d->nparts; }
const char *tl_disk_partition_name(const TlDisk *d, int i) { return i >= 0 && i < d->nparts ? d->parts[i].name : NULL; }
uint64_t tl_disk_partition_offset(const TlDisk *d, int i) { return i >= 0 && i < d->nparts ? d->parts[i].sector * 512 : 0; }
uint64_t tl_disk_partition_size(const TlDisk *d, int i) { return i >= 0 && i < d->nparts ? d->parts[i].count * 512 : 0; }

/* Apple Data Compression, the oldest dmg codec. */
static int adc_decode(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen) {
    size_t i = 0, o = 0;
    while (i < inlen && o < outlen) {
        uint8_t b = in[i++];
        if (b & 0x80) {
            size_t n = (b & 0x7f) + 1;
            if (n > inlen - i || n > outlen - o) return -1;
            memcpy(out + o, in + i, n);
            i += n, o += n;
        } else {
            size_t n, dist;
            if (b & 0x40) {
                if (inlen - i < 2) return -1;
                n = (b & 0x3f) + 4, dist = ((size_t)in[i] << 8 | in[i + 1]) + 1, i += 2;
            } else {
                if (inlen - i < 1) return -1;
                n = ((b >> 2) & 0x0f) + 3, dist = ((size_t)(b & 3) << 8 | in[i]) + 1, i += 1;
            }
            if (dist > o || n > outlen - o) return -1;
            for (size_t k = 0; k < n; k++, o++) out[o] = out[o - dist];
        }
    }
    return o == outlen ? 0 : -1;
}

int tl_inflate(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen, int raw) {
    if (outlen == 0) return 0;
    if (!in || !out || inlen > UINT_MAX || outlen > UINT_MAX) return -1;
    z_stream z = {0};
    if (inflateInit2(&z, raw ? -15 : 15) != Z_OK) return -1;
    z.next_in = (Bytef *)in, z.avail_in = (uInt)inlen;
    z.next_out = out, z.avail_out = (uInt)outlen;
    int r = inflate(&z, Z_FINISH);
    size_t got = outlen - z.avail_out;
    inflateEnd(&z);
    return (r == Z_STREAM_END || r == Z_OK || r == Z_BUF_ERROR) && got == outlen ? 0 : -1;
}

static int decode_chunk(TlDisk *d, const Chunk *c, uint8_t *out, size_t outlen) {
    if (outlen > MAX_CHUNK_BYTES) return -1;
    if (c->type == CHUNK_ZERO || c->type == CHUNK_IGNORE) {
        memset(out, 0, outlen);
        return 0;
    }
    if (c->offset > d->file_size) return -1;
    if (c->type == CHUNK_RAW) {
        uint64_t avail = d->file_size - c->offset;
        uint64_t maxn = c->length < avail ? c->length : avail;
        size_t n = maxn < outlen ? (size_t)maxn : outlen;
        if (n && pread(d->fd, out, n, (off_t)c->offset) != (ssize_t)n) return -1;
        if (n < outlen) memset(out + n, 0, outlen - n);
        return 0;
    }
    if (c->length > MAX_CHUNK_BYTES || c->length > d->file_size - c->offset) return -1;
    if (d->packed_cap < c->length) {
        size_t ncap = (size_t)(c->length ? c->length : 1);
        uint8_t *np = realloc(d->packed, ncap);
        if (!np) return -1;
        d->packed = np;
        d->packed_cap = ncap;
    }
    if (c->length && pread(d->fd, d->packed, (size_t)c->length, (off_t)c->offset) != (ssize_t)c->length) return -1;
    switch (c->type) {
    case CHUNK_ZLIB: return tl_inflate(d->packed, (size_t)c->length, out, outlen, 0);
    case CHUNK_ADC: return adc_decode(d->packed, (size_t)c->length, out, outlen);
    case CHUNK_BZIP2: {
#if defined(__APPLE__) || !defined(TL_NO_BZIP2)
        if (c->length > UINT_MAX || outlen > UINT_MAX) return -1;
        unsigned int got = (unsigned int)outlen;
        return BZ2_bzBuffToBuffDecompress((char *)out, &got, (char *)d->packed, (unsigned int)c->length, 0, 0) == BZ_OK &&
                       got == outlen
                   ? 0
                   : -1;
#else
        return -1;
#endif
    }
    case CHUNK_LZFSE:
#ifdef __APPLE__
        return compression_decode_buffer(out, outlen, d->packed, (size_t)c->length, NULL, COMPRESSION_LZFSE) == outlen ? 0 : -1;
#else
        return -1;
#endif
    case CHUNK_LZMA:
#ifdef __APPLE__
        return compression_decode_buffer(out, outlen, d->packed, (size_t)c->length, NULL, COMPRESSION_LZMA) == outlen ? 0 : -1;
#else
        return -1;
#endif
    default: return -1;
    }
}

static const uint8_t *chunk_data(TlDisk *d, long index) {
    for (int i = 0; i < CACHE_SLOTS; i++)
        if (d->cache[i].chunk == index) {
            d->cache[i].used = ++d->tick;
            return d->cache[i].data;
        }
    int slot = 0;
    for (int i = 1; i < CACHE_SLOTS; i++)
        if (d->cache[i].used < d->cache[slot].used) slot = i;
    const Chunk *c = &d->chunks[index];
    if (c->count == 0 || c->count > MAX_CHUNK_SECTORS) return NULL;
    size_t need = (size_t)c->count * 512;
    if (d->cache[slot].cap < need) {
        free(d->cache[slot].data);
        d->cache[slot].data = malloc(need);
        d->cache[slot].cap = d->cache[slot].data ? need : 0;
        if (!d->cache[slot].data) return NULL;
    }
    d->cache[slot].chunk = -1;
    if (decode_chunk(d, c, d->cache[slot].data, need)) return NULL;
    d->cache[slot].chunk = index;
    d->cache[slot].used = ++d->tick;
    return d->cache[slot].data;
}

int tl_disk_read(TlDisk *d, uint64_t off, void *buf, size_t len) {
    if (!d) return -1;
    if (len == 0) return 0;
    if (!buf || off > d->size || len > d->size - off) return -1;
    uint8_t *out = buf;
    while (len) {
        uint64_t sector = off / 512;
        /* The chunk holding this sector: the last one starting at or before it. */
        size_t lo = 0, hi = d->nchunks;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (d->chunks[mid].sector <= sector) lo = mid + 1;
            else hi = mid;
        }
        if (!lo) return -1;
        long idx = (long)lo - 1;
        const Chunk *c = &d->chunks[idx];
        if (c->sector > UINT64_MAX / 512 || c->count > UINT64_MAX / 512 || c->sector > UINT64_MAX / 512 - c->count) return -1;
        uint64_t start = c->sector * 512, end = (c->sector + c->count) * 512;
        if (off >= end) { /* a gap the image does not describe: zeros */
            uint64_t next = (size_t)lo < d->nchunks ? d->chunks[lo].sector * 512 : d->size;
            if (next <= off) return -1;
            size_t n = (size_t)(next - off < len ? next - off : len);
            memset(out, 0, n);
            out += n, off += n, len -= n;
            continue;
        }
        size_t n = (size_t)(end - off < len ? end - off : len);
        if (c->type == CHUNK_RAW) {
            uint64_t delta = off - start;
            if (c->offset > UINT64_MAX - delta) return -1;
            uint64_t at = c->offset + delta;
            if (at > d->file_size) return -1;
            uint64_t avail = delta < c->length ? c->length - delta : 0;
            uint64_t favail = d->file_size - at;
            if (favail < avail) avail = favail;
            size_t r = (size_t)(avail < n ? avail : n);
            if (r && pread(d->fd, out, r, (off_t)at) != (ssize_t)r) return -1;
            if (r < n) memset(out + r, 0, n - r);
        } else if (c->type == CHUNK_ZERO || c->type == CHUNK_IGNORE) {
            memset(out, 0, n);
        } else {
            const uint8_t *data = chunk_data(d, idx);
            if (!data) return -1;
            memcpy(out, data + (off - start), n);
        }
        out += n, off += n, len -= n;
    }
    return 0;
}

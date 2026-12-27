/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#define SNAPSHOT_SEAL_ONLY
#include "../host/snapshot.c"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                            \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static void write_all(int fd, const void *buf, size_t len, off_t off) {
    CHECK(pwrite(fd, buf, len, off) == (ssize_t)len);
}

static void flip_byte(int fd, off_t off) {
    uint8_t b = 0;
    CHECK(pread(fd, &b, 1, off) == 1);
    b ^= 0x01u;
    CHECK(pwrite(fd, &b, 1, off) == 1);
}

static int make_temp_fd(char tmpl[64]) {
    strcpy(tmpl, "/tmp/mados-snap-test-XXXXXX");
    int fd = mkstemp(tmpl);
    CHECK(fd >= 0);
    if (fd >= 0) unlink(tmpl);
    return fd;
}

static void test_sha256_nist_abc(void) {
#ifndef __APPLE__
    static const uint8_t expected[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
    };
    SnapSha256Ctx ctx;
    uint8_t got[32];
    snap_sha256_init(&ctx);
    snap_sha256_update(&ctx, (const uint8_t *)"abc", 3);
    snap_sha256_final(&ctx, got);
    CHECK(memcmp(got, expected, 32) == 0);
#endif
}

typedef struct StackJob {
    int fd;
    uint64_t body_end;
    int seal_rc;
    int verify_rc;
    int sealed_flag;
} StackJob;

static void *small_stack_worker(void *arg) {
    StackJob *j = arg;
    j->seal_rc = snapshot_seal(j->fd, j->body_end);
    j->verify_rc = snapshot_check_trailer_and_tail(j->fd, j->body_end + SNAP_HASH_LEN, &j->sealed_flag);
    return NULL;
}

static void test_sealed_and_small_stack(void) {
    char tmpl[64];
    int fd = make_temp_fd(tmpl);
    if (fd < 0) return;

    SnapHeader h;
    memset(&h, 0x42, sizeof h);
    memcpy(h.magic, SNAP_MAGIC, 8);
    h.version = SNAP_VERSION;
    h.header_bytes = sizeof h;

    /* Larger than SNAP_HASH_BUF_BYTES (256 KiB) to exercise multi-chunk hashing. */
    size_t body_len = 300u * 1024u;
    uint8_t *body = malloc(body_len);
    CHECK(body != NULL);
    for (size_t i = 0; i < body_len; i++) body[i] = (uint8_t)(i * 31u + 7u);

    uint64_t before_trailer = sizeof h + body_len;
    uint64_t fsize = before_trailer + sizeof(Trailer) + SNAP_HASH_LEN;
    Trailer t = {TAG('E', 'N', 'D', ' '), 0, fsize};

    write_all(fd, &h, sizeof h, 0);
    write_all(fd, body, body_len, (off_t)sizeof h);
    write_all(fd, &t, sizeof t, (off_t)before_trailer);

    /* Run on a 256 KiB stack (smaller than iOS DispatchQueue's 512 KiB stack). */
    StackJob job = {.fd = fd, .body_end = before_trailer + sizeof t, .seal_rc = -99, .verify_rc = -99, .sealed_flag = -1};
    pthread_attr_t attr;
    pthread_t th;
    pthread_attr_init(&attr);
    CHECK(pthread_attr_setstacksize(&attr, 256u * 1024u) == 0);
    CHECK(pthread_create(&th, &attr, small_stack_worker, &job) == 0);
    pthread_attr_destroy(&attr);
    pthread_join(th, NULL);
    CHECK(job.seal_rc == 0);
    CHECK(job.verify_rc == 0);
    CHECK(job.sealed_flag == 1);

    /* Flip 1 bit in header -> must fail. */
    flip_byte(fd, 12);
    int sealed = -1;
    CHECK(snapshot_check_trailer_and_tail(fd, fsize, &sealed) != 0 && sealed == 1);
    flip_byte(fd, 12);
    CHECK(snapshot_check_trailer_and_tail(fd, fsize, &sealed) == 0);

    /* Flip 1 bit in body -> must fail. */
    flip_byte(fd, (off_t)(sizeof h + 12345));
    CHECK(snapshot_check_trailer_and_tail(fd, fsize, &sealed) != 0 && sealed == 1);
    flip_byte(fd, (off_t)(sizeof h + 12345));

    /* Flip 1 bit in digest -> must fail. */
    flip_byte(fd, (off_t)(fsize - 1));
    CHECK(snapshot_check_trailer_and_tail(fd, fsize, &sealed) != 0 && sealed == 1);
    flip_byte(fd, (off_t)(fsize - 1));

    /* Zero out all 32 digest bytes -> MUST fail (no fallback to legacy). */
    uint8_t zeros[SNAP_HASH_LEN] = {0};
    write_all(fd, zeros, sizeof zeros, (off_t)(fsize - SNAP_HASH_LEN));
    CHECK(snapshot_check_trailer_and_tail(fd, fsize, &sealed) != 0 && sealed == 1);

    /* Truncated file -> must fail. */
    CHECK(snapshot_check_trailer_and_tail(fd, fsize - 10, &sealed) != 0);

    free(body);
    close(fd);
}

static void test_legacy_unsealed(void) {
    char tmpl[64];
    int fd = make_temp_fd(tmpl);
    if (fd < 0) return;

    SnapHeader h;
    memset(&h, 0x11, sizeof h);
    uint8_t body[512];
    memset(body, 0xab, sizeof body);
    uint64_t fsize = sizeof h + sizeof body + sizeof(Trailer);
    Trailer t = {TAG('E', 'N', 'D', ' '), 0, fsize};

    write_all(fd, &h, sizeof h, 0);
    write_all(fd, body, sizeof body, (off_t)sizeof h);
    write_all(fd, &t, sizeof t, (off_t)(sizeof h + sizeof body));

    int sealed = -1;
    CHECK(snapshot_check_trailer_and_tail(fd, fsize, &sealed) == 0);
    CHECK(sealed == 0);

    /* Corrupt legacy trailer -> must fail. */
    flip_byte(fd, (off_t)(fsize - 1));
    CHECK(snapshot_check_trailer_and_tail(fd, fsize, &sealed) != 0);
    close(fd);
}

int main(void) {
    test_sha256_nist_abc();
    test_sealed_and_small_stack();
    test_legacy_unsealed();
    if (failures) {
        fprintf(stderr, "snapshot_integrity: %d failure(s)\n", failures);
        return 1;
    }
    puts("snapshot_integrity: ok");
    return 0;
}

/* Host disk scatter-gather (preadv/pwritev); runs on Linux without the full engine. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <unistd.h>

#include "../core/machine.h"
#include "disk.h"

int hv_knob[HV_K_COUNT];

static int failures;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                            \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static int open_tmp(HvDisk *d, uint64_t size) {
    char path[] = "/tmp/henge-diov-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) return -1;
    int bad = ftruncate(fd, (off_t)size) != 0 || hv_disk_open(d, path, 0, 0) != 0;
    close(fd);
    unlink(path);
    return bad ? -1 : 0;
}

int main(void) {
    HvDisk d = {0};
    CHECK(open_tmp(&d, 1 << 20) == 0);
    uint8_t a[512], b[512], out[1024];
    for (int i = 0; i < 512; i++) a[i] = (uint8_t)i, b[i] = (uint8_t)(0x80 + i);
    struct iovec wv[] = {{a, 512}, {b, 512}};
    CHECK(hv_disk_writev(&d, 8192, wv, 2) == 0);
    memset(out, 0, sizeof out);
    struct iovec rv[] = {{out, 512}, {out + 512, 512}};
    CHECK(hv_disk_readv(&d, 8192, rv, 2) == 0);
    CHECK(memcmp(out, a, 512) == 0);
    CHECK(memcmp(out + 512, b, 512) == 0);
    CHECK(hv_disk_readv(&d, d.size, rv, 1) != 0); /* past end */
    hv_disk_close(&d);
    printf(failures ? "%d failures\n" : "ok\n", failures);
    return failures != 0;
}
/* Scatter-gather virtio-blk I/O (preadv/pwritev) and batched virtio-net RX. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "disk.h"
#include "gicv3.h"
#include "virtio_blk.h"
#include "virtio_net.h"
#include "vmapple.h"

static int failures;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                            \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

#define RAM_SIZE (8ull << 20)
#define QSIZE 32
#define F_NEXT 1
#define F_WRITE 2

static HvMachine m;
static uint8_t *mem;

static uint8_t *ram(uint64_t pa) { return mem + (pa - VMAPPLE_MEM); }

static void wr(HvVirtio *v, uint64_t off, uint64_t val, unsigned size) { v->pci.bar_write(&v->pci, 4, off, val, size); }

static void start_queue(HvVirtio *v, int q, uint64_t desc, uint64_t avail, uint64_t used) {
    memset(ram(desc), 0, 0x3000);
    wr(v, 0x14, 0, 1);
    wr(v, 0x16, (uint64_t)q, 2);
    wr(v, 0x18, QSIZE, 2);
    wr(v, 0x20, desc, 8);
    wr(v, 0x28, avail, 8);
    wr(v, 0x30, used, 8);
    wr(v, 0x1c, 1, 2);
    wr(v, 0x14, 1 | 2 | 8 | 4, 1);
}

static void put_desc(uint64_t table, int i, uint64_t addr, uint32_t len, uint16_t flags, uint16_t next) {
    uint8_t *d = ram(table) + 16 * i;
    memcpy(d, &addr, 8);
    memcpy(d + 8, &len, 4);
    memcpy(d + 12, &flags, 2);
    memcpy(d + 14, &next, 2);
}

static uint16_t rd16(uint64_t pa) {
    uint16_t v;
    memcpy(&v, ram(pa), 2);
    return v;
}

static void wr16(uint64_t pa, uint16_t v) { memcpy(ram(pa), &v, 2); }

static void offer(uint64_t avail, uint16_t head) {
    uint16_t idx = rd16(avail + 2);
    wr16(avail + 4 + 2 * (idx % QSIZE), head);
    wr16(avail + 2, (uint16_t)(idx + 1));
}

static void kick(HvVirtio *v, int q) { wr(v, 0x3000 + 4u * (unsigned)q, (uint64_t)q, 2); }

static int temp_disk(HvDisk *d, uint64_t size) {
    char path[] = "/tmp/henge-io-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) return -1;
    int bad = ftruncate(fd, (off_t)size) != 0 || hv_disk_open(d, path, 0, 0) != 0;
    close(fd);
    unlink(path);
    return bad ? -1 : 0;
}

static void test_disk_readv_writev(void) {
    HvDisk d = {0};
    CHECK(temp_disk(&d, 256 << 10) == 0);
    uint8_t a[512], b[512], c[512], b_expect[512];
    for (int i = 0; i < 512; i++) a[i] = (uint8_t)i, b[i] = (uint8_t)(i + 7), c[i] = 0;
    struct iovec wv[] = {{a, 512}, {b, 512}};
    CHECK(hv_disk_writev(&d, 4096, wv, 2) == 0);
    memcpy(b_expect, b, sizeof b_expect);
    struct iovec rv[] = {{c, 256}, {c + 256, 256}, {b, 512}};
    CHECK(hv_disk_readv(&d, 4096, rv, 3) == 0);
    CHECK(memcmp(c, a, 512) == 0);
    CHECK(memcmp(b, b_expect, 512) == 0);
    hv_disk_close(&d);
}

/* Four guest buffers in one read: one preadv from the worker. */
static void test_blk_scatter_gather(HvVirtioBlk *blk, HvDisk *disk) {
    enum {
        DESC = VMAPPLE_MEM + 0x10000,
        AVAIL = VMAPPLE_MEM + 0x11000,
        USED = VMAPPLE_MEM + 0x12000,
        HDR = VMAPPLE_MEM + 0x20000,
        S0 = VMAPPLE_MEM + 0x21000,
        S1 = VMAPPLE_MEM + 0x22000,
        S2 = VMAPPLE_MEM + 0x23000,
        S3 = VMAPPLE_MEM + 0x24000,
        ST = VMAPPLE_MEM + 0x25000,
    };
    static const uint8_t pat[4] = {0x11, 0x22, 0x33, 0x44};
    for (int i = 0; i < 4; i++) {
        uint8_t page[512];
        memset(page, pat[i], sizeof page);
        CHECK(hv_disk_write(disk, (uint64_t)(100 + i) * 512, page, 512) == 0);
    }
    HvVirtio *v = &blk->vio;
    start_queue(v, 0, DESC, AVAIL, USED);
    struct {
        uint32_t type, reserved;
        uint64_t sector;
    } hdr = {0, 0, 100};
    memcpy(ram(HDR), &hdr, sizeof hdr);
    put_desc(DESC, 0, HDR, 16, F_NEXT, 1);
    put_desc(DESC, 1, S0, 512, F_NEXT | F_WRITE, 2);
    put_desc(DESC, 2, S1, 512, F_NEXT | F_WRITE, 3);
    put_desc(DESC, 3, S2, 512, F_NEXT | F_WRITE, 4);
    put_desc(DESC, 4, S3, 512, F_NEXT | F_WRITE, 5);
    put_desc(DESC, 5, ST, 1, F_WRITE, 0);
    ram(ST)[0] = 0xff;
    offer(AVAIL, 0);
    kick(v, 0);
    hv_virtio_blk_drain(blk);
    CHECK(ram(ST)[0] == 0);
    for (int i = 0; i < 4; i++) {
        uint64_t at = (uint64_t[]){S0, S1, S2, S3}[i];
        for (unsigned j = 0; j < 512; j++) CHECK(ram(at)[j] == pat[i]);
    }
    CHECK(rd16(USED + 2) == 1);
}

static void test_net_batch(HvVirtioNet *net) {
    enum {
        DESC = VMAPPLE_MEM + 0x10000,
        AVAIL = VMAPPLE_MEM + 0x11000,
        USED = VMAPPLE_MEM + 0x12000,
        B0 = VMAPPLE_MEM + 0x30000,
        B1 = VMAPPLE_MEM + 0x31000,
        B2 = VMAPPLE_MEM + 0x32000,
    };
    HvVirtio *v = &net->vio;
    start_queue(v, 0, DESC, AVAIL, USED);
    put_desc(DESC, 0, B0, 2048, F_WRITE, 0);
    put_desc(DESC, 1, B1, 2048, F_WRITE, 0);
    put_desc(DESC, 2, B2, 2048, F_WRITE, 0);
    offer(AVAIL, 0);
    offer(AVAIL, 1);
    offer(AVAIL, 2);
    kick(v, 0);
    uint8_t f0[60], f1[60], f2[60];
    for (int i = 0; i < 60; i++) f0[i] = (uint8_t)i, f1[i] = (uint8_t)(i + 0x40), f2[i] = (uint8_t)(i + 0x80);
    const uint8_t *frames[] = {f0, f1, f2};
    uint32_t lens[] = {60, 60, 60};
    uint64_t before = net->rx_frames;
    CHECK(hv_virtio_net_receive_batch(net, frames, lens, 3) == 3);
    CHECK(net->rx_frames == before + 3);
    CHECK(memcmp(ram(B0 + 12), f0, 60) == 0);
    CHECK(memcmp(ram(B1 + 12), f1, 60) == 0);
    CHECK(memcmp(ram(B2 + 12), f2, 60) == 0);
    CHECK(rd16(USED + 2) == 3);
    const uint8_t *extra[] = {f0};
    uint32_t elen[] = {60};
    CHECK(hv_virtio_net_receive_batch(net, extra, elen, 1) == 0); /* no fourth buffer */
}

int main(void) {
    if (hv_machine_init(&m, 4 << 20) != 0) return 1;
    mem = mmap(NULL, RAM_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    static HvDisk disk;
    if (mem == MAP_FAILED || hv_machine_add_ram(&m, VMAPPLE_MEM, RAM_SIZE, mem, 0) != 0 || temp_disk(&disk, 8 << 20) != 0) {
        fprintf(stderr, "setup failed\n");
        return 1;
    }
    HvGic *gic = hv_gicv3_create(&m, VMAPPLE_GIC_DIST, VMAPPLE_GIC_REDIST);
    HvPcie *bus = hv_pcie_create(&m, gic, VMAPPLE_PCIE_ECAM, 0x10000000, VMAPPLE_PCIE_MMIO, 0x1fff0000, 32);
    static const uint8_t mac[6] = {2, 0, 0, 0x12, 0x34, 0x56};
    HvVirtioBlk *blk = hv_virtio_blk_create(&m, bus, &disk, HV_VBLK_PLAIN);
    HvVirtioNet *net = hv_virtio_net_create(&m, bus, mac);
    if (!blk || !net) {
        fprintf(stderr, "devices failed\n");
        return 1;
    }
    test_disk_readv_writev();
    test_blk_scatter_gather(blk, &disk);
    test_net_batch(net);
    hv_virtio_blk_destroy(blk);
    hv_disk_close(&disk);
    printf(failures ? "%d failures\n" : "ok\n", failures);
    return failures != 0;
}
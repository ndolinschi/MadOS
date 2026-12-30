/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "WorkerBridge.h"

#include <os/proc.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <unistd.h>

/* Standalone worker stubs satisfying henge-tl.c / henge-tl-app.m without linking libhengevm.a. */
_Atomic int henge_tl_ran = 0;
int henge_vm_state(void) { return 0; }

extern int csops(pid_t pid, unsigned int ops, void *useraddr, size_t usersize);
#define MADOS_CS_OPS_STATUS 0
#define MADOS_CS_DEBUGGED 0x10000000u

size_t mados_worker_available_memory(void) {
    return os_proc_available_memory();
}

uint64_t mados_worker_largest_reservation_gb(void) {
    uint64_t lo = 0, hi = 128;
    while (lo < hi) {
        uint64_t mid = lo + (hi - lo + 1) / 2;
        size_t sz = (size_t)mid << 30;
        void *p = mmap(NULL, sz, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (p != MAP_FAILED) {
            munmap(p, sz);
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    return lo;
}

int mados_worker_cs_debugged(void) {
    uint32_t flags = 0;
    if (csops(getpid(), MADOS_CS_OPS_STATUS, &flags, sizeof flags) != 0) {
        return 0;
    }
    return (flags & MADOS_CS_DEBUGGED) != 0 ? 1 : 0;
}

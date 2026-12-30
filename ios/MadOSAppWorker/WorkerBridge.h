/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MADOS_WORKER_BRIDGE_H
#define MADOS_WORKER_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#include "worker_ipc.h"
#include "Native/henge-ios-jit.h"
#include "Native/henge-tl.h"

size_t mados_worker_available_memory(void);
uint64_t mados_worker_largest_reservation_gb(void);
int mados_worker_cs_debugged(void);

#endif

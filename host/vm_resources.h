/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Deterministic shared resource manager for the single macOS VM and detached app windows. */
#ifndef HENGEVM_VM_RESOURCES_H
#define HENGEVM_VM_RESOURCES_H

#include <stdint.h>

#define HV_RES_GUEST_FLOOR_MB 2048u
#define HV_RES_HOST_LOW_MB 1024u
#define HV_RES_IDLE_LIGHT_SEC 15u
#define HV_RES_IDLE_BALLOON_SEC 30u

typedef struct HvVmResourceInput {
    uint64_t ram_mb;
    uint64_t host_avail_mb; /* 0 = unknown */
    int active_scenes;
    int visible_scenes;
    int watched_windows;
    uint32_t idle_sec;
    int thermal_level; /* 0 nominal, 1 fair, 2 serious, 3 critical */
    int memory_pressure; /* 0 normal, 1 warning, 2 critical (DispatchSource / UIKit) */
} HvVmResourceInput;

typedef struct HvVmResourcePlan {
    uint32_t stream_fps;
    uint64_t balloon_target_mb;
    uint32_t capture_scale; /* 1 or 2 */
} HvVmResourcePlan;

void hv_vm_resources_plan(const HvVmResourceInput *in, HvVmResourcePlan *out);

#endif

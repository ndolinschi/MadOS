/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "vm_resources.h"

void hv_vm_resources_plan(const HvVmResourceInput *in, HvVmResourcePlan *out) {
    if (!in || !out) return;

    int active = in->active_scenes > 0;
    int visible = in->visible_scenes > 0 || active;
    int watched = in->watched_windows > 0 ? in->watched_windows : 0;
    int thermal = in->thermal_level < 0 ? 0 : (in->thermal_level > 3 ? 3 : in->thermal_level);

    /* 1. Demand-driven window stream FPS: zero capture CPU when hidden or unwatched. */
    uint32_t fps = 0;
    if (visible && watched > 0) {
        if (!active || in->idle_sec >= HV_RES_IDLE_LIGHT_SEC) {
            fps = 2;
        } else if (thermal >= 2) {
            fps = 10;
        } else if (thermal == 1) {
            fps = 15;
        } else if (watched >= 2) {
            fps = 20;
        } else {
            fps = 30;
        }
    }

    /* 2. Safe balloon reclaim while idle/backgrounded/pressured, never below 2048 MB guest floor. */
    uint64_t max_reclaim = in->ram_mb > HV_RES_GUEST_FLOOR_MB ? (in->ram_mb - HV_RES_GUEST_FLOOR_MB) : 0;
    uint64_t balloon = 0;
    if (!visible) {
        balloon = (in->ram_mb * 35u) / 100u;
    } else if (in->idle_sec >= HV_RES_IDLE_BALLOON_SEC) {
        balloon = (in->ram_mb * 15u) / 100u;
    }
    if (in->host_avail_mb > 0 && in->host_avail_mb < HV_RES_HOST_LOW_MB) {
        uint64_t host_reclaim = (in->ram_mb * 30u) / 100u;
        if (host_reclaim > balloon) balloon = host_reclaim;
    }
    int pressure = in->memory_pressure < 0 ? 0 : (in->memory_pressure > 2 ? 2 : in->memory_pressure);
    if (pressure >= 2) {
        uint64_t urgent = (in->ram_mb * 40u) / 100u;
        if (urgent > balloon) balloon = urgent;
    } else if (pressure == 1) {
        uint64_t warn = (in->ram_mb * 25u) / 100u;
        if (warn > balloon) balloon = warn;
    }
    if (thermal >= 2) {
        uint64_t thermal_reclaim = (in->ram_mb * 20u) / 100u;
        if (thermal_reclaim > balloon) balloon = thermal_reclaim;
    }
    if (active && in->idle_sec < HV_RES_IDLE_LIGHT_SEC && thermal < 2 && pressure == 0 &&
        (in->host_avail_mb == 0 || in->host_avail_mb >= HV_RES_HOST_LOW_MB)) {
        balloon = 0;
    }
    if (balloon > max_reclaim) balloon = max_reclaim;

    /* 3. Retina (2x) capture only for a single active window under nominal thermal headroom. */
    uint32_t scale = (active && watched == 1 && in->idle_sec < HV_RES_IDLE_LIGHT_SEC && thermal == 0) ? 2u : 1u;

    out->stream_fps = fps;
    out->balloon_target_mb = balloon;
    out->capture_scale = scale;
}

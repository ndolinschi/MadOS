/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Deterministic unit tests for shared VM resource policy (host/vm_resources.c). */
#include "vm_resources.h"

#include <stdio.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main(void) {
    HvVmResourcePlan p = {0};

    /* Active single window, nominal thermals, plenty of RAM -> 30 fps / 0 MB balloon / 2x scale. */
    HvVmResourceInput in = {
        .ram_mb = 4096,
        .host_avail_mb = 4096,
        .active_scenes = 1,
        .visible_scenes = 1,
        .watched_windows = 1,
        .idle_sec = 0,
        .thermal_level = 0,
    };
    hv_vm_resources_plan(&in, &p);
    CHECK(p.stream_fps == 30);
    CHECK(p.balloon_target_mb == 0);
    CHECK(p.capture_scale == 2);

    /* 2+ watched windows -> 20 fps / 1x scale. */
    in.watched_windows = 2;
    hv_vm_resources_plan(&in, &p);
    CHECK(p.stream_fps == 20);
    CHECK(p.balloon_target_mb == 0);
    CHECK(p.capture_scale == 1);

    /* Unwatched windows -> 0 fps (no wasted capture CPU). */
    in.watched_windows = 0;
    hv_vm_resources_plan(&in, &p);
    CHECK(p.stream_fps == 0);
    CHECK(p.balloon_target_mb == 0);

    /* Thermal fair -> 15 fps / 1x scale / no reclaim yet. */
    in.watched_windows = 1;
    in.thermal_level = 1;
    hv_vm_resources_plan(&in, &p);
    CHECK(p.stream_fps == 15);
    CHECK(p.balloon_target_mb == 0);
    CHECK(p.capture_scale == 1);

    /* Thermal serious -> 10 fps + 20% reclaim (819 MB on 4096 MB VM). */
    in.thermal_level = 2;
    hv_vm_resources_plan(&in, &p);
    CHECK(p.stream_fps == 10);
    CHECK(p.balloon_target_mb == (4096u * 20u) / 100u);
    CHECK(p.capture_scale == 1);

    /* Idle 15s -> 2 fps / 0 MB balloon yet. */
    in.thermal_level = 0;
    in.idle_sec = 15;
    hv_vm_resources_plan(&in, &p);
    CHECK(p.stream_fps == 2);
    CHECK(p.balloon_target_mb == 0);
    CHECK(p.capture_scale == 1);

    /* Idle 30s -> 2 fps + 15% balloon (614 MB on 4096 MB VM). */
    in.idle_sec = 30;
    hv_vm_resources_plan(&in, &p);
    CHECK(p.stream_fps == 2);
    CHECK(p.balloon_target_mb == (4096u * 15u) / 100u);
    CHECK(p.capture_scale == 1);

    /* All scenes hidden -> 0 fps + 35% balloon (1433 MB on 4096 MB VM). */
    in.active_scenes = 0;
    in.visible_scenes = 0;
    in.idle_sec = 0;
    hv_vm_resources_plan(&in, &p);
    CHECK(p.stream_fps == 0);
    CHECK(p.balloon_target_mb == (4096u * 35u) / 100u);
    CHECK(p.capture_scale == 1);

    /* Floor protection: 2048 MB VM never balloons below 2048 MB even when hidden or low host RAM. */
    in.ram_mb = 2048;
    in.host_avail_mb = 512;
    hv_vm_resources_plan(&in, &p);
    CHECK(p.stream_fps == 0);
    CHECK(p.balloon_target_mb == 0);

    /* 2560 MB VM hidden -> max reclaim clamped to 512 MB (floor 2048 MB). */
    in.ram_mb = 2560;
    in.host_avail_mb = 4096;
    hv_vm_resources_plan(&in, &p);
    CHECK(p.balloon_target_mb == 512);

    /* Host low RAM (< 1024 MB) while active -> 30% reclaim clamped to floor. */
    in.ram_mb = 4096;
    in.active_scenes = 1;
    in.visible_scenes = 1;
    in.watched_windows = 1;
    in.host_avail_mb = 700;
    hv_vm_resources_plan(&in, &p);
    CHECK(p.balloon_target_mb == (4096u * 30u) / 100u);

    /* Immediate wake once host RAM recovers -> balloon immediately deflates to 0 MB. */
    in.host_avail_mb = 4096;
    in.idle_sec = 0;
    in.thermal_level = 0;
    hv_vm_resources_plan(&in, &p);
    CHECK(p.stream_fps == 30);
    CHECK(p.balloon_target_mb == 0);
    CHECK(p.capture_scale == 2);

    /* Visible but inactive (e.g. app switcher overlay) -> 2 fps, no reclaim until idle 30s. */
    in.active_scenes = 0;
    in.visible_scenes = 1;
    hv_vm_resources_plan(&in, &p);
    CHECK(p.stream_fps == 2);
    CHECK(p.balloon_target_mb == 0);

    /* iOS memory pressure warning while active -> 25% balloon (1024 MB on 4096 MB VM). */
    in.active_scenes = 1;
    in.visible_scenes = 1;
    in.watched_windows = 1;
    in.idle_sec = 0;
    in.thermal_level = 0;
    in.host_avail_mb = 4096;
    in.memory_pressure = 1;
    hv_vm_resources_plan(&in, &p);
    CHECK(p.balloon_target_mb == (4096u * 25u) / 100u);

    /* Critical pressure -> 40% (1638 MB). */
    in.memory_pressure = 2;
    hv_vm_resources_plan(&in, &p);
    CHECK(p.balloon_target_mb == (4096u * 40u) / 100u);

    if (failures == 0) {
        puts("vm_resources: ok");
        return 0;
    }
    fprintf(stderr, "vm_resources: %d failure(s)\n", failures);
    return 1;
}

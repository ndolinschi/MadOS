/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Bounded host <-> guest bridge for individual macOS app windows and installed app discovery. */
#ifndef HENGEVM_SHARE_WINDOWS_H
#define HENGEVM_SHARE_WINDOWS_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#define HV_WIN_MAX_CATALOG (64u * 1024u)
#define HV_WIN_MAX_WINDOWS 32u
#define HV_WIN_MAX_APPS 64u
#define HV_WIN_CATALOG_RATE_MAX 10
#define HV_WIN_CATALOG_TTL_MS 15000

#define HV_WIN_MAX_FRAME_BYTES (2u * 1024u * 1024u)
#define HV_WIN_MAX_POOL_BYTES (8u * 1024u * 1024u)
#define HV_WIN_MAX_STREAM_SLOTS 8
#define HV_WIN_MAX_FPS 35
#define HV_WIN_GLOBAL_MAX_FPS 120
#define HV_WIN_FRAME_TTL_MS 15000
#define HV_WIN_MAX_DIM 8192u
#define HV_WIN_MAX_PIXELS 33554432ULL

#define HV_WIN_MAX_COMMANDS 64
#define HV_WIN_MAX_CMD_LEN 512
#define HV_WIN_MAX_WATCH 8
#define HV_WIN_RATE_WINDOW_MS 1000

/* Status codes returned by put/enqueue helpers. */
#define HV_WIN_OK 0
#define HV_WIN_ERR_INVALID -1
#define HV_WIN_ERR_RATE -2
#define HV_WIN_ERR_TOO_LARGE -3
#define HV_WIN_ERR_FULL -4
#define HV_WIN_ERR_NOT_FOUND -5

typedef struct HvWinFrameSlot {
    int in_use;
    uint32_t win_id;
    uint32_t width;
    uint32_t height;
    uint64_t seq;
    uint8_t *data;
    size_t len;
    int64_t updated_ms;
    uint64_t lru_tick;
    int rate_init;
    int64_t rate_window_ms;
    int rate_count;
} HvWinFrameSlot;

typedef struct HvShareWindowsState {
    pthread_mutex_t mu;
    pthread_cond_t cv;

    char *catalog;
    size_t catalog_len;
    uint64_t catalog_gen;
    int64_t catalog_updated_ms;
    int catalog_rate_init;
    int64_t catalog_rate_window_ms;
    int catalog_rate_count;

    HvWinFrameSlot slots[HV_WIN_MAX_STREAM_SLOTS];
    size_t pool_bytes;
    uint64_t lru_clock;
    int frame_rate_init;
    int64_t frame_rate_window_ms;
    int frame_rate_count;

    uint32_t watched_ids[HV_WIN_MAX_WATCH];
    size_t watched_count;
    uint32_t target_fps;
    uint32_t capture_scale;
    uint64_t watch_gen;

    char cmds[HV_WIN_MAX_COMMANDS][HV_WIN_MAX_CMD_LEN];
    size_t cmd_head;
    size_t cmd_count;
} HvShareWindowsState;

void hv_share_win_init(HvShareWindowsState *s);
void hv_share_win_destroy(HvShareWindowsState *s);

int hv_win_bundle_id_valid(const char *s);
int hv_win_shared_app_name_valid(const char *s);
int hv_win_image_magic_valid(const uint8_t *buf, size_t len);
int hv_win_cmd_validate(const char *json);

/* Validates, sanitizes control chars, and stores catalog JSON. */
int hv_share_win_put_catalog(HvShareWindowsState *s, const char *json, size_t len, int64_t now_ms);
/* Copies current non-expired catalog JSON into out. Returns byte length, or 0 if empty/stale. */
size_t hv_share_win_get_catalog(HvShareWindowsState *s, int64_t now_ms, char *out, size_t cap, uint64_t *out_gen);

/* Validates JPEG/PNG magic, dimensions, rate limits, and LRU pool cap before storing frame. */
int hv_share_win_put_frame(HvShareWindowsState *s, uint32_t win_id, uint32_t width, uint32_t height, uint64_t seq,
                           const uint8_t *data, size_t len, int64_t now_ms);
/* Copies latest non-expired frame for win_id into out. Returns byte length, or HV_WIN_ERR_* (< 0). */
int hv_share_win_get_frame(HvShareWindowsState *s, uint32_t win_id, int64_t now_ms, uint8_t *out, size_t cap,
                           uint32_t *out_w, uint32_t *out_h, uint64_t *out_seq);

void hv_share_win_set_watch(HvShareWindowsState *s, const uint32_t *ids, size_t count, uint32_t fps, uint32_t scale);
int hv_share_win_enqueue(HvShareWindowsState *s, const char *json_cmd);
/* Writes JSON {"watch":{"fps":N,"scale":S,"ids":[...]},"commands":[...]} into out. Optionally waits up to timeout_ms. */
size_t hv_share_win_poll_commands(HvShareWindowsState *s, char *out, size_t cap, int timeout_ms);

#endif

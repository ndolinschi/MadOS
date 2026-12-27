#include "share_focus.h"

#include <string.h>

void hv_share_focus_init(HvShareFocusState *s) {
    if (!s) return;
    memset(s, 0, sizeof *s);
    s->state = HV_SHARE_FOCUS_UNKNOWN;
}

int hv_share_focus_parse(const char *buf, size_t len) {
    if (!buf || len == 0 || len > HV_SHARE_FOCUS_MAX_BODY) return HV_SHARE_FOCUS_TOKEN_INVALID;
    if (len == 4 && memcmp(buf, "none", 4) == 0) return HV_SHARE_FOCUS_TOKEN_NONE;
    if (len == 8 && memcmp(buf, "editable", 8) == 0) return HV_SHARE_FOCUS_TOKEN_EDITABLE;
    if (len == 7 && memcmp(buf, "refocus", 7) == 0) return HV_SHARE_FOCUS_TOKEN_REFOCUS;
    if (len == 6 && memcmp(buf, "denied", 6) == 0) return HV_SHARE_FOCUS_TOKEN_DENIED;
    return HV_SHARE_FOCUS_TOKEN_INVALID;
}

int hv_share_focus_read(const HvShareFocusState *s, int64_t now_ms, uint64_t *out_gen) {
    if (!s) {
        if (out_gen) *out_gen = 0;
        return HV_SHARE_FOCUS_UNKNOWN;
    }
    if (out_gen) *out_gen = s->generation;
    if (!s->has_update || now_ms < s->updated_ms ||
        (uint64_t)now_ms - (uint64_t)s->updated_ms > (uint64_t)HV_SHARE_FOCUS_TTL_MS) {
        return HV_SHARE_FOCUS_UNKNOWN;
    }
    return s->state;
}

int hv_share_focus_apply(HvShareFocusState *s, int token, int64_t now_ms) {
    if (!s) return -1;
    int next_state;
    switch (token) {
    case HV_SHARE_FOCUS_TOKEN_NONE:
        next_state = HV_SHARE_FOCUS_NONE;
        break;
    case HV_SHARE_FOCUS_TOKEN_EDITABLE:
    case HV_SHARE_FOCUS_TOKEN_REFOCUS:
        next_state = HV_SHARE_FOCUS_EDITABLE;
        break;
    case HV_SHARE_FOCUS_TOKEN_DENIED:
        next_state = HV_SHARE_FOCUS_DENIED;
        break;
    default:
        return -1;
    }

    if (!s->has_update || now_ms < s->rate_window_ms ||
        (uint64_t)now_ms - (uint64_t)s->rate_window_ms >= (uint64_t)HV_SHARE_FOCUS_RATE_WINDOW_MS) {
        s->rate_window_ms = now_ms;
        s->rate_count = 0;
    }
    if (s->rate_count >= HV_SHARE_FOCUS_RATE_MAX) return -2;
    s->rate_count++;

    int prev = hv_share_focus_read(s, now_ms, NULL);
    if (next_state != prev || token == HV_SHARE_FOCUS_TOKEN_REFOCUS) s->generation++;
    s->state = next_state;
    s->has_update = 1;
    s->updated_ms = now_ms;
    return 0;
}

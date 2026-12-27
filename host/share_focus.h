#ifndef HENGEVM_SHARE_FOCUS_H
#define HENGEVM_SHARE_FOCUS_H

#include <stddef.h>
#include <stdint.h>

#define HV_SHARE_FOCUS_MAX_BODY 16
#define HV_SHARE_FOCUS_TTL_MS 20000
#define HV_SHARE_FOCUS_RATE_WINDOW_MS 1000
#define HV_SHARE_FOCUS_RATE_MAX 10

enum HvShareFocus {
    HV_SHARE_FOCUS_UNKNOWN = -1,
    HV_SHARE_FOCUS_NONE = 0,
    HV_SHARE_FOCUS_EDITABLE = 1,
    HV_SHARE_FOCUS_DENIED = 2,
};

enum HvShareFocusToken {
    HV_SHARE_FOCUS_TOKEN_INVALID = -1,
    HV_SHARE_FOCUS_TOKEN_NONE = 0,
    HV_SHARE_FOCUS_TOKEN_EDITABLE = 1,
    HV_SHARE_FOCUS_TOKEN_REFOCUS = 2,
    HV_SHARE_FOCUS_TOKEN_DENIED = 3,
};

typedef struct HvShareFocusState {
    int state;
    int has_update;
    uint64_t generation;
    int64_t updated_ms;
    int64_t rate_window_ms;
    int rate_count;
} HvShareFocusState;

void hv_share_focus_init(HvShareFocusState *s);
int hv_share_focus_parse(const char *buf, size_t len);
int hv_share_focus_apply(HvShareFocusState *s, int token, int64_t now_ms);
int hv_share_focus_read(const HvShareFocusState *s, int64_t now_ms, uint64_t *out_gen);

#endif

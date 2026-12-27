#include "share_focus.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    /* Strict token parsing: only the fixed vocabulary is accepted. */
    assert(hv_share_focus_parse("none", 4) == HV_SHARE_FOCUS_TOKEN_NONE);
    assert(hv_share_focus_parse("editable", 8) == HV_SHARE_FOCUS_TOKEN_EDITABLE);
    assert(hv_share_focus_parse("refocus", 7) == HV_SHARE_FOCUS_TOKEN_REFOCUS);
    assert(hv_share_focus_parse("denied", 6) == HV_SHARE_FOCUS_TOKEN_DENIED);

    /* Reject malformed, padded, wrong-case, embedded-NUL, oversized, and text payloads. */
    assert(hv_share_focus_parse(NULL, 4) == HV_SHARE_FOCUS_TOKEN_INVALID);
    assert(hv_share_focus_parse("", 0) == HV_SHARE_FOCUS_TOKEN_INVALID);
    assert(hv_share_focus_parse("none\n", 5) == HV_SHARE_FOCUS_TOKEN_INVALID);
    assert(hv_share_focus_parse(" none", 5) == HV_SHARE_FOCUS_TOKEN_INVALID);
    assert(hv_share_focus_parse("NONE", 4) == HV_SHARE_FOCUS_TOKEN_INVALID);
    assert(hv_share_focus_parse("none\0x", 6) == HV_SHARE_FOCUS_TOKEN_INVALID);
    assert(hv_share_focus_parse("editable!", 9) == HV_SHARE_FOCUS_TOKEN_INVALID);
    assert(hv_share_focus_parse("{\"s\":\"none\"}", 12) == HV_SHARE_FOCUS_TOKEN_INVALID);
    assert(hv_share_focus_parse("secret password", 15) == HV_SHARE_FOCUS_TOKEN_INVALID);
    assert(hv_share_focus_parse("aaaaaaaaaaaaaaaaa", 17) == HV_SHARE_FOCUS_TOKEN_INVALID);

    /* Initial state is unknown with generation 0. */
    HvShareFocusState s;
    hv_share_focus_init(&s);
    uint64_t gen = 99;
    assert(hv_share_focus_read(&s, 1000, &gen) == HV_SHARE_FOCUS_UNKNOWN);
    assert(gen == 0);
    assert(hv_share_focus_read(NULL, 1000, &gen) == HV_SHARE_FOCUS_UNKNOWN);
    assert(gen == 0);

    /* Invalid token does not alter state or generation. */
    assert(hv_share_focus_apply(&s, HV_SHARE_FOCUS_TOKEN_INVALID, 1000) == -1);
    assert(hv_share_focus_apply(NULL, HV_SHARE_FOCUS_TOKEN_NONE, 1000) == -1);
    assert(hv_share_focus_read(&s, 1000, &gen) == HV_SHARE_FOCUS_UNKNOWN);
    assert(gen == 0);

    /* State transitions and keepalive vs refocus generation rules. */
    assert(hv_share_focus_apply(&s, HV_SHARE_FOCUS_TOKEN_EDITABLE, 1000) == 0);
    assert(hv_share_focus_read(&s, 1000, &gen) == HV_SHARE_FOCUS_EDITABLE);
    assert(gen == 1);

    /* Keepalive editable does not bump generation. */
    assert(hv_share_focus_apply(&s, HV_SHARE_FOCUS_TOKEN_EDITABLE, 5000) == 0);
    assert(hv_share_focus_read(&s, 5000, &gen) == HV_SHARE_FOCUS_EDITABLE);
    assert(gen == 1);

    /* Refocus bumps generation even when already editable. */
    assert(hv_share_focus_apply(&s, HV_SHARE_FOCUS_TOKEN_REFOCUS, 6000) == 0);
    assert(hv_share_focus_read(&s, 6000, &gen) == HV_SHARE_FOCUS_EDITABLE);
    assert(gen == 2);

    /* Transition to none and denied bump generation. */
    assert(hv_share_focus_apply(&s, HV_SHARE_FOCUS_TOKEN_NONE, 7000) == 0);
    assert(hv_share_focus_read(&s, 7000, &gen) == HV_SHARE_FOCUS_NONE);
    assert(gen == 3);
    assert(hv_share_focus_apply(&s, HV_SHARE_FOCUS_TOKEN_DENIED, 8000) == 0);
    assert(hv_share_focus_read(&s, 8000, &gen) == HV_SHARE_FOCUS_DENIED);
    assert(gen == 4);

    /* TTL expiry and clock rollback return unknown. */
    assert(hv_share_focus_read(&s, 8000 + HV_SHARE_FOCUS_TTL_MS, &gen) == HV_SHARE_FOCUS_DENIED);
    assert(hv_share_focus_read(&s, 8000 + HV_SHARE_FOCUS_TTL_MS + 1, &gen) == HV_SHARE_FOCUS_UNKNOWN);
    assert(hv_share_focus_read(&s, 7999, &gen) == HV_SHARE_FOCUS_UNKNOWN);

    /* Applying the same state after TTL expiry bumps generation because prior state was unknown. */
    assert(hv_share_focus_apply(&s, HV_SHARE_FOCUS_TOKEN_DENIED, 30000) == 0);
    assert(hv_share_focus_read(&s, 30000, &gen) == HV_SHARE_FOCUS_DENIED);
    assert(gen == 5);

    /* Rate limit: HV_SHARE_FOCUS_RATE_MAX updates per 1s window, then -2 until window resets. */
    hv_share_focus_init(&s);
    for (int i = 0; i < HV_SHARE_FOCUS_RATE_MAX; i++) {
        int tok = (i % 2 == 0) ? HV_SHARE_FOCUS_TOKEN_EDITABLE : HV_SHARE_FOCUS_TOKEN_NONE;
        assert(hv_share_focus_apply(&s, tok, 10000 + i * 10) == 0);
    }
    assert(hv_share_focus_apply(&s, HV_SHARE_FOCUS_TOKEN_EDITABLE, 10500) == -2);
    assert(hv_share_focus_apply(&s, HV_SHARE_FOCUS_TOKEN_EDITABLE, 10999) == -2);
    assert(hv_share_focus_apply(&s, HV_SHARE_FOCUS_TOKEN_EDITABLE, 11000) == 0);

    printf("PASS: share focus parser, generation rules, TTL expiry, and rate limit\n");
    return 0;
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "worker_ipc.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)((v >> 8) & 0xffu);
    p[1] = (uint8_t)(v & 0xffu);
}

static size_t make_jpeg(uint8_t *buf, uint16_t w, uint16_t h) {
    size_t pos = 0;
    buf[pos++] = 0xff;
    buf[pos++] = 0xd8;
    buf[pos++] = 0xff;
    buf[pos++] = 0xc0;
    put_be16(buf + pos, 17u);
    pos += 2;
    buf[pos++] = 8;
    put_be16(buf + pos, h);
    pos += 2;
    put_be16(buf + pos, w);
    pos += 2;
    buf[pos++] = 3;
    memset(buf + pos, 1, 9);
    pos += 9;
    buf[pos++] = 0xff;
    buf[pos++] = 0xd9;
    return pos;
}

int main(void) {
    uint8_t hdr[HV_WORKER_HEADER_SIZE];
    assert(hv_worker_ipc_encode_header(HV_WORKER_MSG_FRAME, 0x12345678u, 1024u, hdr) == 0);
    uint16_t type = 0;
    uint32_t flags = 0, len = 0;
    assert(hv_worker_ipc_decode_header(hdr, &type, &flags, &len) == 0);
    assert(type == HV_WORKER_MSG_FRAME && flags == 0x12345678u && len == 1024u);

    /* Reject bad magic, version, type, oversize payload. */
    uint8_t bad[HV_WORKER_HEADER_SIZE];
    memcpy(bad, hdr, sizeof bad);
    bad[0] = 'X';
    assert(hv_worker_ipc_decode_header(bad, &type, &flags, &len) == -1);
    memcpy(bad, hdr, sizeof bad);
    bad[5] = 2;
    assert(hv_worker_ipc_decode_header(bad, &type, &flags, &len) == -1);
    assert(hv_worker_ipc_encode_header(0, 0, 10, hdr) == -1);
    assert(hv_worker_ipc_encode_header(99, 0, 10, hdr) == -1);
    assert(hv_worker_ipc_encode_header(HV_WORKER_MSG_FRAME, 0, HV_WORKER_MAX_PAYLOAD + 1u, hdr) == -1);

    /* Constant-time 64-hex token comparison. */
    const char *t1 = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    const char *t1_upper = "0123456789ABCDEF0123456789abcdef0123456789ABCDEF0123456789abcdef";
    const char *t2 = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdee";
    const char *bad_hex = "g123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    assert(hv_worker_ipc_token_equal(t1, t1) == 1);
    assert(hv_worker_ipc_token_equal(t1, t1_upper) == 1);
    assert(hv_worker_ipc_token_equal(t1, t2) == 0);
    assert(hv_worker_ipc_token_equal(t1, "short") == 0);
    assert(hv_worker_ipc_token_equal(bad_hex, bad_hex) == 0);
    assert(hv_worker_ipc_token_equal(NULL, t1) == 0);

    /* JPEG frame validation + bomb/mismatch rejection. */
    uint8_t jpg[64];
    size_t jlen = make_jpeg(jpg, 600, 400);
    assert(hv_worker_ipc_validate_frame(jpg, jlen, 600, 400) == 1);
    assert(hv_worker_ipc_validate_frame(jpg, jlen, 601, 400) == 0);
    assert(hv_worker_ipc_validate_frame(jpg, jlen, 0, 400) == 0);
    size_t bomb = make_jpeg(jpg, 4096, 4096);
    assert(hv_worker_ipc_validate_frame(jpg, bomb, 4096, 4096) == 1);
    size_t huge = make_jpeg(jpg, 5000, 5000);
    assert(hv_worker_ipc_validate_frame(jpg, huge, 5000, 5000) == 0);
    uint8_t garbage[16] = {0};
    assert(hv_worker_ipc_validate_frame(garbage, sizeof garbage, 10, 10) == 0);

    /* Input clamping and NaN/Inf rejection. */
    double x = -15.0, y = 900.0;
    int32_t kc = 250;
    assert(hv_worker_ipc_clamp_input(HV_WORKER_INPUT_MOUSE_DOWN, &x, &y, &kc, 600, 400) == 1);
    assert(x == 0.0 && y == 400.0 && kc == 127);
    x = NAN;
    y = 10.0;
    assert(hv_worker_ipc_clamp_input(HV_WORKER_INPUT_MOUSE_DOWN, &x, &y, &kc, 600, 400) == 0);
    x = INFINITY;
    assert(hv_worker_ipc_clamp_input(HV_WORKER_INPUT_MOUSE_MOVE, &x, &y, &kc, 600, 400) == 0);
    x = 10.0;
    assert(hv_worker_ipc_clamp_input(0, &x, &y, &kc, 600, 400) == 0);
    assert(hv_worker_ipc_clamp_input(6, &x, &y, &kc, 600, 400) == 0);

    puts("test_worker_ipc: ok");
    return 0;
}

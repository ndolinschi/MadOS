/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "worker_ipc.h"

#include <math.h>
#include <string.h>

static const uint8_t k_magic[4] = {'M', 'W', 'R', 'K'};

static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)((v >> 8) & 0xffu);
    p[1] = (uint8_t)(v & 0xffu);
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xffu);
    p[1] = (uint8_t)((v >> 16) & 0xffu);
    p[2] = (uint8_t)((v >> 8) & 0xffu);
    p[3] = (uint8_t)(v & 0xffu);
}

static uint16_t get_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int valid_msg_type(uint16_t type) {
    return type >= HV_WORKER_MSG_HELLO && type <= HV_WORKER_MSG_ERROR;
}

int hv_worker_ipc_encode_header(uint16_t type, uint32_t flags, uint32_t payload_len,
                                uint8_t out[HV_WORKER_HEADER_SIZE]) {
    if (!out || !valid_msg_type(type) || payload_len > HV_WORKER_MAX_PAYLOAD) {
        return -1;
    }
    memcpy(out, k_magic, sizeof k_magic);
    put_be16(out + 4, (uint16_t)HV_WORKER_PROTO_VERSION);
    put_be16(out + 6, type);
    put_be32(out + 8, flags);
    put_be32(out + 12, payload_len);
    return 0;
}

int hv_worker_ipc_decode_header(const uint8_t in[HV_WORKER_HEADER_SIZE],
                                uint16_t *out_type, uint32_t *out_flags, uint32_t *out_len) {
    if (!in || !out_type || !out_flags || !out_len) {
        return -1;
    }
    if (memcmp(in, k_magic, sizeof k_magic) != 0) {
        return -1;
    }
    uint16_t version = get_be16(in + 4);
    uint16_t type = get_be16(in + 6);
    uint32_t flags = get_be32(in + 8);
    uint32_t len = get_be32(in + 12);
    if (version != HV_WORKER_PROTO_VERSION || !valid_msg_type(type) || len > HV_WORKER_MAX_PAYLOAD) {
        return -1;
    }
    *out_type = type;
    *out_flags = flags;
    *out_len = len;
    return 0;
}

static int is_hex_byte(unsigned char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}

static unsigned char lower_ascii(unsigned char ch) {
    if (ch >= 'A' && ch <= 'Z') {
        return (unsigned char)(ch + ('a' - 'A'));
    }
    return ch;
}

static size_t bounded_len(const char *s, size_t max_len) {
    size_t n = 0;
    while (n < max_len && s[n] != '\0') n++;
    return n;
}

int hv_worker_ipc_token_equal(const char *expected, const char *actual) {
    if (!expected || !actual) return 0;
    size_t elen = bounded_len(expected, HV_WORKER_TOKEN_HEX_LEN + 1u);
    size_t alen = bounded_len(actual, HV_WORKER_TOKEN_HEX_LEN + 1u);
    if (elen != HV_WORKER_TOKEN_HEX_LEN || alen != HV_WORKER_TOKEN_HEX_LEN) {
        return 0;
    }
    unsigned char diff = 0;
    for (size_t i = 0; i < HV_WORKER_TOKEN_HEX_LEN; i++) {
        unsigned char ec = (unsigned char)expected[i];
        unsigned char ac = (unsigned char)actual[i];
        if (!is_hex_byte(ec) || !is_hex_byte(ac)) {
            diff |= 0xffu;
        }
        diff |= (unsigned char)(lower_ascii(ec) ^ lower_ascii(ac));
    }
    return diff == 0;
}

static int is_jpeg_sof(uint8_t marker) {
    switch (marker) {
    case 0xc0:
    case 0xc1:
    case 0xc2:
    case 0xc3:
    case 0xc5:
    case 0xc6:
    case 0xc7:
    case 0xc9:
    case 0xca:
    case 0xcb:
    case 0xcd:
    case 0xce:
    case 0xcf:
        return 1;
    default:
        return 0;
    }
}

int hv_worker_ipc_validate_frame(const uint8_t *jpeg, size_t len, uint32_t w, uint32_t h) {
    if (!jpeg || len < 12 || len > HV_WORKER_MAX_PAYLOAD) return 0;
    if (w == 0 || h == 0 || w > HV_WORKER_MAX_DIM || h > HV_WORKER_MAX_DIM) return 0;
    if ((uint64_t)w * (uint64_t)h > (uint64_t)HV_WORKER_MAX_PIXELS) return 0;
    if (jpeg[0] != 0xff || jpeg[1] != 0xd8 || jpeg[2] != 0xff) return 0;

    size_t pos = 2;
    while (pos < len) {
        if (jpeg[pos] != 0xff) return 0;
        while (pos < len && jpeg[pos] == 0xff) pos++;
        if (pos >= len) return 0;
        uint8_t marker = jpeg[pos++];
        if (marker == 0x00 || marker == 0xd8 || marker == 0xd9 || marker == 0xda) return 0;
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        if (len - pos < 2) return 0;
        size_t seg_len = get_be16(jpeg + pos);
        if (seg_len < 2 || seg_len > len - pos) return 0;
        if (is_jpeg_sof(marker)) {
            if (seg_len < 8) return 0;
            uint32_t sh = get_be16(jpeg + pos + 3);
            uint32_t sw = get_be16(jpeg + pos + 5);
            if (sw == 0 || sh == 0 || sw > HV_WORKER_MAX_DIM || sh > HV_WORKER_MAX_DIM) return 0;
            if ((uint64_t)sw * (uint64_t)sh > (uint64_t)HV_WORKER_MAX_PIXELS) return 0;
            return (sw == w && sh == h);
        }
        pos += seg_len;
    }
    return 0;
}

int hv_worker_ipc_clamp_input(int32_t kind, double *x, double *y, int32_t *keycode,
                              uint32_t max_w, uint32_t max_h) {
    if (kind < HV_WORKER_INPUT_MOUSE_DOWN || kind > HV_WORKER_INPUT_KEY) return 0;
    if (!x || !y || !keycode) return 0;
    if (!isfinite(*x) || !isfinite(*y)) return 0;

    double mw = max_w > 0 ? (double)max_w : (double)HV_WORKER_MAX_DIM;
    double mh = max_h > 0 ? (double)max_h : (double)HV_WORKER_MAX_DIM;
    if (*x < 0.0) *x = 0.0;
    if (*x > mw) *x = mw;
    if (*y < 0.0) *y = 0.0;
    if (*y > mh) *y = mh;

    if (*keycode < 0) *keycode = 0;
    if (*keycode > 127) *keycode = 127;
    return 1;
}

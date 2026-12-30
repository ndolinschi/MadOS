/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Authenticated framed loopback IPC protocol for the experimental NSExtension app worker. */
#ifndef HENGEVM_WORKER_IPC_H
#define HENGEVM_WORKER_IPC_H

#include <stddef.h>
#include <stdint.h>

#define HV_WORKER_HEADER_SIZE 16u
#define HV_WORKER_PROTO_VERSION 1u
#define HV_WORKER_MAX_PAYLOAD (2u * 1024u * 1024u)
#define HV_WORKER_TOKEN_HEX_LEN 64u
#define HV_WORKER_MAX_DIM 4096u
#define HV_WORKER_MAX_PIXELS (16u * 1024u * 1024u)

enum HvWorkerMsgType {
    HV_WORKER_MSG_HELLO = 1,
    HV_WORKER_MSG_PROBE_REQ = 2,
    HV_WORKER_MSG_PROBE_RES = 3,
    HV_WORKER_MSG_JIT_ATTACHED = 4,
    HV_WORKER_MSG_JIT_RES = 5,
    HV_WORKER_MSG_BENCH_START = 6,
    HV_WORKER_MSG_BENCH_STOP = 7,
    HV_WORKER_MSG_FRAME = 8,
    HV_WORKER_MSG_INPUT = 9,
    HV_WORKER_MSG_RUN_TL = 10,
    HV_WORKER_MSG_TL_OUTPUT = 11,
    HV_WORKER_MSG_STOP = 12,
    HV_WORKER_MSG_ERROR = 13,
};

/* Input event kinds (kind field in AppWorkerInputEvent). */
enum HvWorkerInputKind {
    HV_WORKER_INPUT_MOUSE_DOWN = 1,
    HV_WORKER_INPUT_MOUSE_UP = 2,
    HV_WORKER_INPUT_MOUSE_MOVE = 3,
    HV_WORKER_INPUT_MOUSE_DRAG = 4,
    HV_WORKER_INPUT_KEY = 5,
};

/* Encodes a 16-byte big-endian MWRK header. Returns 0 on success, -1 on invalid args or oversize payload. */
int hv_worker_ipc_encode_header(uint16_t type, uint32_t flags, uint32_t payload_len,
                                uint8_t out[HV_WORKER_HEADER_SIZE]);

/* Decodes and validates a 16-byte big-endian MWRK header. Returns 0 on success, -1 on rejection. */
int hv_worker_ipc_decode_header(const uint8_t in[HV_WORKER_HEADER_SIZE],
                                uint16_t *out_type, uint32_t *out_flags, uint32_t *out_len);

/* Constant-time comparison of 64-character hex tokens. Returns 1 if equal and valid hex, 0 otherwise. */
int hv_worker_ipc_token_equal(const char *expected, const char *actual);

/* Validates JPEG magic, SOF dimensions (1..HV_WORKER_MAX_DIM), pixel cap (<=16M), and size (<=2 MiB). */
int hv_worker_ipc_validate_frame(const uint8_t *jpeg, size_t len, uint32_t w, uint32_t h);

/* Validates input kind (1..5), rejects NaN/Inf coords, and clamps coordinates and keycode. */
int hv_worker_ipc_clamp_input(int32_t kind, double *x, double *y, int32_t *keycode,
                              uint32_t max_w, uint32_t max_h);

#endif

/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "share_windows.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void hv_share_win_init(HvShareWindowsState *s) {
    memset(s, 0, sizeof *s);
    s->capture_scale = 1;
    pthread_mutex_init(&s->mu, NULL);
    pthread_cond_init(&s->cv, NULL);
}

void hv_share_win_destroy(HvShareWindowsState *s) {
    pthread_mutex_lock(&s->mu);
    free(s->catalog);
    s->catalog = NULL;
    s->catalog_len = 0;
    for (int i = 0; i < HV_WIN_MAX_STREAM_SLOTS; i++) {
        free(s->slots[i].data);
        s->slots[i].data = NULL;
        s->slots[i].len = 0;
        s->slots[i].in_use = 0;
    }
    s->pool_bytes = 0;
    pthread_mutex_unlock(&s->mu);
    pthread_cond_destroy(&s->cv);
    pthread_mutex_destroy(&s->mu);
}

int hv_win_bundle_id_valid(const char *s) {
    if (!s || !*s) return 0;
    size_t n = strlen(s);
    if (n > 128) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        int ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                 ch == '.' || ch == '_' || ch == '-';
        if (!ok) return 0;
        if (ch == '.' && i + 1 < n && s[i + 1] == '.') return 0;
    }
    return 1;
}

int hv_win_shared_app_name_valid(const char *s) {
    if (!s) return 0;
    size_t n = strlen(s);
    if (n < 5 || n > 128) return 0;
    if (s[0] == '.') return 0;
    if (strcmp(s + n - 4, ".app") != 0) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch < 0x20 || ch == 0x7f || ch == '/' || ch == '\\') return 0;
        if (ch == '.' && i + 1 < n && s[i + 1] == '.') return 0;
    }
    return 1;
}

static uint16_t read_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int is_jpeg_sof_marker(uint8_t marker) {
    switch (marker) {
    case 0xc0: /* SOF0 */
    case 0xc1: /* SOF1 */
    case 0xc2: /* SOF2 */
    case 0xc3: /* SOF3 */
    case 0xc5: /* SOF5 */
    case 0xc6: /* SOF6 */
    case 0xc7: /* SOF7 */
    case 0xc9: /* SOF9 */
    case 0xca: /* SOF10 */
    case 0xcb: /* SOF11 */
    case 0xcd: /* SOF13 */
    case 0xce: /* SOF14 */
    case 0xcf: /* SOF15 */
        return 1;
    default:
        return 0;
    }
}

static int parse_image_dimensions(const uint8_t *buf, size_t len, uint32_t *out_w, uint32_t *out_h) {
    if (!buf || !out_w || !out_h || len < 12) return 0;

    /* PNG: 8-byte signature + length(4) + "IHDR"(4) + width(4) + height(4). */
    static const uint8_t png[8] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a};
    if (memcmp(buf, png, 8) == 0) {
        if (len < 24) return 0;
        if (read_be32(buf + 8) != 13u) return 0;
        if (memcmp(buf + 12, "IHDR", 4) != 0) return 0;
        *out_w = read_be32(buf + 16);
        *out_h = read_be32(buf + 20);
        return 1;
    }

    /* JPEG: FF D8 FF followed by bounded marker segments until SOF*. */
    if (buf[0] != 0xff || buf[1] != 0xd8 || buf[2] != 0xff) return 0;
    size_t pos = 2;
    while (pos < len) {
        if (buf[pos] != 0xff) return 0;
        while (pos < len && buf[pos] == 0xff) pos++;
        if (pos >= len) return 0;
        uint8_t marker = buf[pos++];
        if (marker == 0x00 || marker == 0xd8 || marker == 0xd9 || marker == 0xda) return 0;
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        if (len - pos < 2) return 0;
        size_t seg_len = read_be16(buf + pos);
        if (seg_len < 2 || seg_len > len - pos) return 0;
        if (is_jpeg_sof_marker(marker)) {
            if (seg_len < 8) return 0;
            *out_h = read_be16(buf + pos + 3);
            *out_w = read_be16(buf + pos + 5);
            return 1;
        }
        pos += seg_len;
    }
    return 0;
}

int hv_win_image_magic_valid(const uint8_t *buf, size_t len) {
    uint32_t w = 0, h = 0;
    if (!parse_image_dimensions(buf, len, &w, &h)) return 0;
    if (w == 0 || h == 0 || w > HV_WIN_MAX_DIM || h > HV_WIN_MAX_DIM) return 0;
    if ((uint64_t)w * (uint64_t)h > HV_WIN_MAX_PIXELS) return 0;
    return 1;
}

static int is_json_ws(unsigned char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

static int is_hex_digit(unsigned char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}

static uint64_t json_key_hash(const char *p, size_t n) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint64_t)(unsigned char)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

typedef struct JsonKeySlot {
    const char *ptr;
    size_t len;
    uint64_t hash;
} JsonKeySlot;

typedef struct JsonKeySet {
    JsonKeySlot *slots;
    size_t cap;
    size_t count;
    int on_heap;
} JsonKeySet;

static int json_key_set_grow(JsonKeySet *ks) {
    size_t new_cap = ks->cap * 2;
    if (new_cap < ks->cap) return -1;
    JsonKeySlot *next = calloc(new_cap, sizeof *next);
    if (!next) return -1;
    size_t mask = new_cap - 1;
    for (size_t i = 0; i < ks->cap; i++) {
        if (!ks->slots[i].ptr) continue;
        size_t idx = (size_t)ks->slots[i].hash & mask;
        while (next[idx].ptr) idx = (idx + 1) & mask;
        next[idx] = ks->slots[i];
    }
    if (ks->on_heap) free(ks->slots);
    ks->slots = next;
    ks->cap = new_cap;
    ks->on_heap = 1;
    return 0;
}

static int json_key_set_insert(JsonKeySet *ks, const char *ptr, size_t len) {
    if (ks->count * 2 >= ks->cap) {
        if (json_key_set_grow(ks) != 0) return -1;
    }
    uint64_t h = json_key_hash(ptr, len);
    size_t mask = ks->cap - 1;
    size_t idx = (size_t)h & mask;
    while (ks->slots[idx].ptr) {
        if (ks->slots[idx].hash == h && ks->slots[idx].len == len && memcmp(ks->slots[idx].ptr, ptr, len) == 0) {
            return -1; /* duplicate key */
        }
        idx = (idx + 1) & mask;
    }
    ks->slots[idx].ptr = ptr;
    ks->slots[idx].len = len;
    ks->slots[idx].hash = h;
    ks->count++;
    return 0;
}

typedef struct JsonParser {
    const char *s;
    size_t len;
    size_t pos;
} JsonParser;

static void jp_skip_ws(JsonParser *p) {
    while (p->pos < p->len && is_json_ws((unsigned char)p->s[p->pos])) p->pos++;
}

static int jp_parse_string(JsonParser *p, int is_key, const char **out_ptr, size_t *out_len) {
    if (p->pos >= p->len || p->s[p->pos] != '"') return -1;
    p->pos++;
    size_t start = p->pos;
    while (p->pos < p->len) {
        unsigned char ch = (unsigned char)p->s[p->pos++];
        if (ch == '"') {
            if (out_ptr) *out_ptr = p->s + start;
            if (out_len) *out_len = (p->pos - 1) - start;
            return 0;
        }
        if (ch < 0x20) return -1;
        if (ch == '\\') {
            /* Reject all escapes (including \uXXXX) inside object keys to match Foundation strictly. */
            if (is_key || p->pos >= p->len) return -1;
            unsigned char esc = (unsigned char)p->s[p->pos++];
            switch (esc) {
            case '"':
            case '\\':
            case '/':
            case 'b':
            case 'f':
            case 'n':
            case 'r':
            case 't':
                break;
            case 'u':
                if (p->len - p->pos < 4) return -1;
                for (int i = 0; i < 4; i++) {
                    if (!is_hex_digit((unsigned char)p->s[p->pos++])) return -1;
                }
                break;
            default:
                return -1;
            }
        }
    }
    return -1;
}

static int jp_parse_number(JsonParser *p) {
    if (p->pos < p->len && p->s[p->pos] == '-') p->pos++;
    if (p->pos >= p->len) return -1;
    if (p->s[p->pos] == '0') {
        p->pos++;
    } else if (p->s[p->pos] >= '1' && p->s[p->pos] <= '9') {
        while (p->pos < p->len && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') p->pos++;
    } else {
        return -1;
    }
    if (p->pos < p->len && p->s[p->pos] == '.') {
        p->pos++;
        if (p->pos >= p->len || p->s[p->pos] < '0' || p->s[p->pos] > '9') return -1;
        while (p->pos < p->len && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') p->pos++;
    }
    if (p->pos < p->len && (p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
        p->pos++;
        if (p->pos < p->len && (p->s[p->pos] == '+' || p->s[p->pos] == '-')) p->pos++;
        if (p->pos >= p->len || p->s[p->pos] < '0' || p->s[p->pos] > '9') return -1;
        while (p->pos < p->len && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') p->pos++;
    }
    return 0;
}

static int jp_parse_object(JsonParser *p, int depth, unsigned *out_windows, unsigned *out_apps, unsigned *out_top_keys);
static int jp_parse_array(JsonParser *p, int depth, unsigned *out_count, unsigned max_items);

static int jp_parse_value(JsonParser *p, int depth) {
    jp_skip_ws(p);
    if (p->pos >= p->len) return -1;
    unsigned char ch = (unsigned char)p->s[p->pos];
    if (ch == '{') return jp_parse_object(p, depth + 1, NULL, NULL, NULL);
    if (ch == '[') return jp_parse_array(p, depth + 1, NULL, 0);
    if (ch == '"') return jp_parse_string(p, 0, NULL, NULL);
    if (ch == 't') {
        if (p->len - p->pos < 4 || memcmp(p->s + p->pos, "true", 4) != 0) return -1;
        p->pos += 4;
        return 0;
    }
    if (ch == 'f') {
        if (p->len - p->pos < 5 || memcmp(p->s + p->pos, "false", 5) != 0) return -1;
        p->pos += 5;
        return 0;
    }
    if (ch == 'n') {
        if (p->len - p->pos < 4 || memcmp(p->s + p->pos, "null", 4) != 0) return -1;
        p->pos += 4;
        return 0;
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) return jp_parse_number(p);
    return -1;
}

static int jp_parse_array(JsonParser *p, int depth, unsigned *out_count, unsigned max_items) {
    if (depth > 16 || p->pos >= p->len || p->s[p->pos] != '[') return -1;
    p->pos++;
    jp_skip_ws(p);
    unsigned count = 0;
    if (p->pos < p->len && p->s[p->pos] == ']') {
        p->pos++;
        if (out_count) *out_count = 0;
        return 0;
    }
    for (;;) {
        if (jp_parse_value(p, depth) != 0) return -1;
        if (out_count || max_items > 0) {
            count++;
            if (max_items > 0 && count > max_items) return -1;
        }
        jp_skip_ws(p);
        if (p->pos >= p->len) return -1;
        if (p->s[p->pos] == ',') {
            p->pos++;
            jp_skip_ws(p);
            continue;
        }
        if (p->s[p->pos] == ']') {
            p->pos++;
            if (out_count) *out_count = count;
            return 0;
        }
        return -1;
    }
}

static int jp_parse_object(JsonParser *p, int depth, unsigned *out_windows, unsigned *out_apps, unsigned *out_top_keys) {
    if (depth > 16 || p->pos >= p->len || p->s[p->pos] != '{') return -1;
    p->pos++;
    jp_skip_ws(p);
    unsigned top_keys = 0;
    if (p->pos < p->len && p->s[p->pos] == '}') {
        p->pos++;
        if (out_windows) *out_windows = 0;
        if (out_apps) *out_apps = 0;
        if (out_top_keys) *out_top_keys = 0;
        return 0;
    }
    JsonKeySlot init_slots[16] = {{0}};
    JsonKeySet ks = {.slots = init_slots, .cap = 16, .count = 0, .on_heap = 0};
    unsigned wins = 0, apps = 0;
    for (;;) {
        jp_skip_ws(p);
        const char *kptr = NULL;
        size_t klen = 0;
        if (jp_parse_string(p, 1, &kptr, &klen) != 0) goto fail;
        if (json_key_set_insert(&ks, kptr, klen) != 0) goto fail;
        top_keys++;
        jp_skip_ws(p);
        if (p->pos >= p->len || p->s[p->pos] != ':') goto fail;
        p->pos++;
        jp_skip_ws(p);
        if (depth == 1 && out_windows && klen == 7 && memcmp(kptr, "windows", 7) == 0) {
            if (jp_parse_array(p, depth + 1, &wins, HV_WIN_MAX_WINDOWS) != 0) goto fail;
        } else if (depth == 1 && out_apps && klen == 4 && memcmp(kptr, "apps", 4) == 0) {
            if (jp_parse_array(p, depth + 1, &apps, HV_WIN_MAX_APPS) != 0) goto fail;
        } else {
            if (jp_parse_value(p, depth) != 0) goto fail;
        }
        jp_skip_ws(p);
        if (p->pos >= p->len) goto fail;
        if (p->s[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->s[p->pos] == '}') {
            p->pos++;
            if (ks.on_heap) free(ks.slots);
            if (out_windows) *out_windows = wins;
            if (out_apps) *out_apps = apps;
            if (out_top_keys) *out_top_keys = top_keys;
            return 0;
        }
        goto fail;
    }
fail:
    if (ks.on_heap) free(ks.slots);
    return -1;
}

/* Validates a single top-level RFC 8259 JSON object with strict unique unescaped keys. */
static int json_check_structure(const char *s, size_t len, unsigned *out_windows, unsigned *out_apps,
                                unsigned *out_top_keys) {
    JsonParser p = {.s = s, .len = len, .pos = 0};
    jp_skip_ws(&p);
    if (p.pos >= p.len || p.s[p.pos] != '{') return -1;
    if (jp_parse_object(&p, 1, out_windows, out_apps, out_top_keys) != 0) return -1;
    jp_skip_ws(&p);
    if (p.pos != p.len) return -1;
    return 0;
}

/* Extracts an unescaped string value for a top-level (depth-1) JSON key. */
static int json_extract_top_string(const char *json, const char *key, char *out, size_t cap) {
    if (!json || !key || !out || cap == 0) return 0;
    size_t n = strlen(json);
    int depth = 0;
    int expect_key = 0;
    size_t i = 0;
    while (i < n && is_json_ws((unsigned char)json[i])) i++;
    if (i >= n || json[i] != '{') return 0;

    while (i < n) {
        unsigned char ch = (unsigned char)json[i];
        if (is_json_ws(ch)) {
            i++;
            continue;
        }
        if (ch == '{') {
            depth++;
            if (depth == 1) expect_key = 1;
            i++;
            continue;
        }
        if (ch == '}') {
            depth--;
            if (depth == 0) break;
            i++;
            continue;
        }
        if (ch == '[') {
            depth++;
            i++;
            continue;
        }
        if (ch == ']') {
            depth--;
            i++;
            continue;
        }
        if (ch == ',') {
            if (depth == 1) expect_key = 1;
            i++;
            continue;
        }
        if (ch == '"') {
            if (depth == 1 && expect_key) {
                i++;
                char kbuf[64];
                size_t kl = 0;
                int has_esc = 0, trunc = 0;
                while (i < n && json[i] != '"') {
                    if (json[i] == '\\') {
                        has_esc = 1;
                        if (i + 1 >= n) return 0;
                        i += 2;
                        continue;
                    }
                    if (kl + 1 < sizeof kbuf) kbuf[kl++] = json[i];
                    else trunc = 1;
                    i++;
                }
                if (i >= n || json[i] != '"') return 0;
                i++;
                kbuf[kl] = 0;
                expect_key = 0;
                while (i < n && is_json_ws((unsigned char)json[i])) i++;
                if (i >= n || json[i] != ':') return 0;
                i++;
                while (i < n && is_json_ws((unsigned char)json[i])) i++;
                if (!has_esc && !trunc && strcmp(kbuf, key) == 0) {
                    if (i >= n || json[i] != '"') return 0;
                    i++;
                    size_t vl = 0;
                    while (i < n && json[i] != '"') {
                        if (json[i] == '\\') return 0; /* reject escapes in action/bundle/name identifiers */
                        if (vl + 1 >= cap) return 0;
                        out[vl++] = json[i++];
                    }
                    if (i >= n || json[i] != '"') return 0;
                    out[vl] = 0;
                    return 1;
                }
                continue;
            }
            /* Skip non-matching string value safely. */
            i++;
            while (i < n) {
                if (json[i] == '\\') {
                    if (i + 1 >= n) return 0;
                    i += 2;
                    continue;
                }
                if (json[i] == '"') {
                    i++;
                    break;
                }
                i++;
            }
            continue;
        }
        i++;
    }
    return 0;
}

int hv_win_cmd_validate(const char *json) {
    if (!json) return 0;
    size_t n = strlen(json);
    if (n < 2 || n >= HV_WIN_MAX_CMD_LEN) return 0;
    if (memchr(json, '\r', n) || memchr(json, '\n', n)) return 0;
    unsigned top_keys = 0;
    if (json_check_structure(json, n, NULL, NULL, &top_keys) != 0) return 0;
    char action[32];
    if (!json_extract_top_string(json, "action", action, sizeof action)) return 0;
    static const char *const allowed[] = {"launch", "open_shared_app", "sync_apps", "focus", "resize", "close",
                                          "mouse", "scroll", "key"};
    int ok = 0;
    for (size_t i = 0; i < sizeof allowed / sizeof allowed[0]; i++) {
        if (!strcmp(action, allowed[i])) {
            ok = 1;
            break;
        }
    }
    if (!ok) return 0;
    if (!strcmp(action, "launch")) {
        char bundle[160];
        if (!json_extract_top_string(json, "bundle", bundle, sizeof bundle)) return 0;
        if (!hv_win_bundle_id_valid(bundle)) return 0;
    } else if (!strcmp(action, "open_shared_app")) {
        if (top_keys != 2) return 0;
        char app_name[160];
        if (!json_extract_top_string(json, "name", app_name, sizeof app_name)) return 0;
        if (!hv_win_shared_app_name_valid(app_name)) return 0;
    } else if (!strcmp(action, "sync_apps")) {
        if (top_keys == 1) {
            return 1;
        }
        if (top_keys != 2) return 0;
        char app_name[160];
        if (!json_extract_top_string(json, "name", app_name, sizeof app_name)) return 0;
        if (!hv_win_shared_app_name_valid(app_name)) return 0;
    }
    return 1;
}

static int rate_check_and_bump(int *init, int64_t *win_ms, int *count, int64_t now_ms, int max_per_sec) {
    if (!*init || now_ms < *win_ms || (uint64_t)now_ms - (uint64_t)*win_ms >= (uint64_t)HV_WIN_RATE_WINDOW_MS) {
        *init = 1;
        *win_ms = now_ms;
        *count = 0;
    }
    if (*count >= max_per_sec) return 0;
    (*count)++;
    return 1;
}

int hv_share_win_put_catalog(HvShareWindowsState *s, const char *json, size_t len, int64_t now_ms) {
    if (!s || !json || len == 0) return HV_WIN_ERR_INVALID;
    if (len > HV_WIN_MAX_CATALOG) return HV_WIN_ERR_TOO_LARGE;

    char *clean = malloc(len + 1);
    if (!clean) return HV_WIN_ERR_FULL;
    size_t k = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)json[i];
        if (ch < 0x20 && !is_json_ws(ch)) continue;
        clean[k++] = (char)ch;
    }
    clean[k] = 0;

    unsigned wins = 0, apps = 0;
    if (json_check_structure(clean, k, &wins, &apps, NULL) != 0 || wins > HV_WIN_MAX_WINDOWS || apps > HV_WIN_MAX_APPS) {
        free(clean);
        return HV_WIN_ERR_INVALID;
    }

    pthread_mutex_lock(&s->mu);
    if (!rate_check_and_bump(&s->catalog_rate_init, &s->catalog_rate_window_ms, &s->catalog_rate_count, now_ms,
                             HV_WIN_CATALOG_RATE_MAX)) {
        pthread_mutex_unlock(&s->mu);
        free(clean);
        return HV_WIN_ERR_RATE;
    }
    free(s->catalog);
    s->catalog = clean;
    s->catalog_len = k;
    s->catalog_gen++;
    s->catalog_updated_ms = now_ms;
    pthread_mutex_unlock(&s->mu);
    return HV_WIN_OK;
}

size_t hv_share_win_get_catalog(HvShareWindowsState *s, int64_t now_ms, char *out, size_t cap, uint64_t *out_gen) {
    if (!s || !out || cap == 0) return 0;
    pthread_mutex_lock(&s->mu);
    if (out_gen) *out_gen = s->catalog_gen;
    if (!s->catalog || now_ms < s->catalog_updated_ms ||
        (uint64_t)now_ms - (uint64_t)s->catalog_updated_ms > (uint64_t)HV_WIN_CATALOG_TTL_MS) {
        out[0] = 0;
        pthread_mutex_unlock(&s->mu);
        return 0;
    }
    size_t n = s->catalog_len;
    if (n + 1 > cap) {
        out[0] = 0;
        pthread_mutex_unlock(&s->mu);
        return 0;
    }
    memcpy(out, s->catalog, n);
    out[n] = 0;
    pthread_mutex_unlock(&s->mu);
    return n;
}

static void evict_slot_locked(HvShareWindowsState *s, int idx) {
    free(s->slots[idx].data);
    s->pool_bytes -= s->slots[idx].len;
    memset(&s->slots[idx], 0, sizeof s->slots[idx]);
}

static int find_or_evict_slot_locked(HvShareWindowsState *s, uint32_t win_id, size_t need_bytes) {
    int existing = -1, empty = -1, lru = -1;
    for (int i = 0; i < HV_WIN_MAX_STREAM_SLOTS; i++) {
        if (s->slots[i].in_use && s->slots[i].win_id == win_id) {
            existing = i;
            break;
        }
        if (!s->slots[i].in_use && empty < 0) empty = i;
        if (s->slots[i].in_use && (lru < 0 || s->slots[i].lru_tick < s->slots[lru].lru_tick)) lru = i;
    }
    int target = existing >= 0 ? existing : (empty >= 0 ? empty : lru);
    size_t replacing = (existing >= 0) ? s->slots[existing].len : (empty >= 0 ? 0 : s->slots[target].len);
    if (s->pool_bytes - replacing + need_bytes > HV_WIN_MAX_POOL_BYTES) {
        for (;;) {
            if (s->pool_bytes - replacing + need_bytes <= HV_WIN_MAX_POOL_BYTES) break;
            int victim = -1;
            for (int i = 0; i < HV_WIN_MAX_STREAM_SLOTS; i++) {
                if (!s->slots[i].in_use || i == target) continue;
                if (victim < 0 || s->slots[i].lru_tick < s->slots[victim].lru_tick) victim = i;
            }
            if (victim < 0) break;
            evict_slot_locked(s, victim);
        }
    }
    return target;
}

int hv_share_win_put_frame(HvShareWindowsState *s, uint32_t win_id, uint32_t width, uint32_t height, uint64_t seq,
                           const uint8_t *data, size_t len, int64_t now_ms) {
    if (!s || win_id == 0 || width == 0 || width > HV_WIN_MAX_DIM || height == 0 || height > HV_WIN_MAX_DIM ||
        (uint64_t)width * (uint64_t)height > HV_WIN_MAX_PIXELS || !data || len == 0)
        return HV_WIN_ERR_INVALID;
    if (len > HV_WIN_MAX_FRAME_BYTES) return HV_WIN_ERR_TOO_LARGE;
    if (!hv_win_image_magic_valid(data, len)) return HV_WIN_ERR_INVALID;

    pthread_mutex_lock(&s->mu);
    /* Enforce global frame ceiling before checking/allocating to block win_id churn. */
    if (s->frame_rate_init && now_ms >= s->frame_rate_window_ms &&
        (uint64_t)now_ms - (uint64_t)s->frame_rate_window_ms < (uint64_t)HV_WIN_RATE_WINDOW_MS &&
        s->frame_rate_count >= HV_WIN_GLOBAL_MAX_FPS) {
        pthread_mutex_unlock(&s->mu);
        return HV_WIN_ERR_RATE;
    }
    int existing = -1;
    for (int i = 0; i < HV_WIN_MAX_STREAM_SLOTS; i++) {
        if (s->slots[i].in_use && s->slots[i].win_id == win_id) {
            existing = i;
            break;
        }
    }
    if (existing >= 0) {
        HvWinFrameSlot *es = &s->slots[existing];
        if (es->rate_init && now_ms >= es->rate_window_ms &&
            (uint64_t)now_ms - (uint64_t)es->rate_window_ms < (uint64_t)HV_WIN_RATE_WINDOW_MS &&
            es->rate_count >= HV_WIN_MAX_FPS) {
            pthread_mutex_unlock(&s->mu);
            return HV_WIN_ERR_RATE;
        }
    }
    pthread_mutex_unlock(&s->mu);

    uint8_t *copy = malloc(len);
    if (!copy) return HV_WIN_ERR_FULL;
    memcpy(copy, data, len);

    pthread_mutex_lock(&s->mu);
    if (!rate_check_and_bump(&s->frame_rate_init, &s->frame_rate_window_ms, &s->frame_rate_count, now_ms,
                             HV_WIN_GLOBAL_MAX_FPS)) {
        pthread_mutex_unlock(&s->mu);
        free(copy);
        return HV_WIN_ERR_RATE;
    }
    existing = -1;
    for (int i = 0; i < HV_WIN_MAX_STREAM_SLOTS; i++) {
        if (s->slots[i].in_use && s->slots[i].win_id == win_id) {
            existing = i;
            break;
        }
    }
    if (existing >= 0) {
        HvWinFrameSlot *es = &s->slots[existing];
        if (!rate_check_and_bump(&es->rate_init, &es->rate_window_ms, &es->rate_count, now_ms, HV_WIN_MAX_FPS)) {
            pthread_mutex_unlock(&s->mu);
            free(copy);
            return HV_WIN_ERR_RATE;
        }
    }
    int idx = find_or_evict_slot_locked(s, win_id, len);
    HvWinFrameSlot *slot = &s->slots[idx];
    int prev_ri = (existing == idx) ? slot->rate_init : 1;
    int64_t prev_rw = (existing == idx) ? slot->rate_window_ms : now_ms;
    int prev_rc = (existing == idx) ? slot->rate_count : 1;
    if (slot->in_use) {
        free(slot->data);
        s->pool_bytes -= slot->len;
    }
    slot->in_use = 1;
    slot->win_id = win_id;
    slot->width = width;
    slot->height = height;
    slot->seq = seq;
    slot->data = copy;
    slot->len = len;
    slot->updated_ms = now_ms;
    slot->lru_tick = ++s->lru_clock;
    slot->rate_init = prev_ri;
    slot->rate_window_ms = prev_rw;
    slot->rate_count = prev_rc;
    s->pool_bytes += len;
    pthread_mutex_unlock(&s->mu);
    return HV_WIN_OK;
}

int hv_share_win_get_frame(HvShareWindowsState *s, uint32_t win_id, int64_t now_ms, uint8_t *out, size_t cap,
                           uint32_t *out_w, uint32_t *out_h, uint64_t *out_seq) {
    if (!s || win_id == 0 || !out || cap == 0) return HV_WIN_ERR_INVALID;
    pthread_mutex_lock(&s->mu);
    int idx = -1;
    for (int i = 0; i < HV_WIN_MAX_STREAM_SLOTS; i++) {
        if (s->slots[i].in_use && s->slots[i].win_id == win_id) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        pthread_mutex_unlock(&s->mu);
        return HV_WIN_ERR_NOT_FOUND;
    }
    HvWinFrameSlot *slot = &s->slots[idx];
    if (now_ms < slot->updated_ms || (uint64_t)now_ms - (uint64_t)slot->updated_ms > (uint64_t)HV_WIN_FRAME_TTL_MS) {
        evict_slot_locked(s, idx);
        pthread_mutex_unlock(&s->mu);
        return HV_WIN_ERR_NOT_FOUND;
    }
    if (slot->len > cap) {
        pthread_mutex_unlock(&s->mu);
        return HV_WIN_ERR_TOO_LARGE;
    }
    memcpy(out, slot->data, slot->len);
    int n = (int)slot->len;
    slot->lru_tick = ++s->lru_clock;
    if (out_w) *out_w = slot->width;
    if (out_h) *out_h = slot->height;
    if (out_seq) *out_seq = slot->seq;
    pthread_mutex_unlock(&s->mu);
    return n;
}

void hv_share_win_set_watch(HvShareWindowsState *s, const uint32_t *ids, size_t count, uint32_t fps, uint32_t scale) {
    if (!s) return;
    if (count > HV_WIN_MAX_WATCH) count = HV_WIN_MAX_WATCH;
    if (fps > HV_WIN_MAX_FPS) fps = HV_WIN_MAX_FPS;
    uint32_t clamped_scale = scale >= 2 ? 2u : 1u;
    pthread_mutex_lock(&s->mu);
    s->watched_count = count;
    for (size_t i = 0; i < count; i++) s->watched_ids[i] = ids ? ids[i] : 0;
    s->target_fps = fps;
    s->capture_scale = clamped_scale;
    s->watch_gen++;
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);
}

int hv_share_win_enqueue(HvShareWindowsState *s, const char *json_cmd) {
    if (!s || !hv_win_cmd_validate(json_cmd)) return HV_WIN_ERR_INVALID;
    size_t len = strlen(json_cmd);
    pthread_mutex_lock(&s->mu);
    if (s->cmd_count >= HV_WIN_MAX_COMMANDS) {
        /* Drop oldest queued "mouse" event if present to avoid stalling control actions. */
        int dropped = 0;
        for (size_t i = 0; i < s->cmd_count; i++) {
            size_t pos = (s->cmd_head + i) % HV_WIN_MAX_COMMANDS;
            char act[32];
            if (json_extract_top_string(s->cmds[pos], "action", act, sizeof act) && !strcmp(act, "mouse")) {
                for (size_t j = i; j + 1 < s->cmd_count; j++) {
                    size_t dst = (s->cmd_head + j) % HV_WIN_MAX_COMMANDS;
                    size_t src = (s->cmd_head + j + 1) % HV_WIN_MAX_COMMANDS;
                    memcpy(s->cmds[dst], s->cmds[src], HV_WIN_MAX_CMD_LEN);
                }
                s->cmd_count--;
                dropped = 1;
                break;
            }
        }
        if (!dropped) {
            pthread_mutex_unlock(&s->mu);
            return HV_WIN_ERR_FULL;
        }
    }
    size_t tail = (s->cmd_head + s->cmd_count) % HV_WIN_MAX_COMMANDS;
    memcpy(s->cmds[tail], json_cmd, len + 1);
    s->cmd_count++;
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);
    return HV_WIN_OK;
}

static int append_fmt(char *out, size_t cap, size_t *off, const char *fmt, ...) {
    if (*off >= cap) return 0;
    size_t rem = cap - *off;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + *off, rem, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= rem) return 0;
    *off += (size_t)n;
    return 1;
}

static int append_str(char *out, size_t cap, size_t *off, const char *str) {
    size_t len = strlen(str);
    if (*off >= cap || len >= cap - *off) return 0;
    memcpy(out + *off, str, len);
    *off += len;
    out[*off] = 0;
    return 1;
}

size_t hv_share_win_poll_commands(HvShareWindowsState *s, char *out, size_t cap, int timeout_ms) {
    if (!s || !out || cap < 64) return 0;
    pthread_mutex_lock(&s->mu);
    uint64_t seen_watch = s->watch_gen;
    if (s->cmd_count == 0 && timeout_ms > 0) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += timeout_ms / 1000;
        until.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
        if (until.tv_nsec >= 1000000000L) {
            until.tv_sec++;
            until.tv_nsec -= 1000000000L;
        }
        while (s->cmd_count == 0 && s->watch_gen == seen_watch) {
            if (pthread_cond_timedwait(&s->cv, &s->mu, &until) == ETIMEDOUT) break;
        }
    }

    size_t off = 0;
    uint32_t scale = s->capture_scale >= 2 ? 2u : 1u;
    if (!append_fmt(out, cap, &off, "{\"watch\":{\"fps\":%u,\"scale\":%u,\"ids\":[", s->target_fps, scale)) {
        out[0] = 0;
        pthread_mutex_unlock(&s->mu);
        return 0;
    }
    for (size_t i = 0; i < s->watched_count; i++) {
        if (!append_fmt(out, cap, &off, "%s%u", i ? "," : "", s->watched_ids[i])) break;
    }
    if (!append_str(out, cap, &off, "]},\"commands\":[")) {
        out[0] = 0;
        pthread_mutex_unlock(&s->mu);
        return 0;
    }
    int first = 1;
    while (s->cmd_count > 0) {
        const char *cmd = s->cmds[s->cmd_head];
        size_t need = strlen(cmd) + (first ? 0u : 1u) + 3u; /* leave space for "]}" + NUL */
        if (need >= cap - off) break;
        if (!first) {
            if (!append_str(out, cap, &off, ",")) break;
        }
        if (!append_str(out, cap, &off, cmd)) break;
        first = 0;
        s->cmd_head = (s->cmd_head + 1) % HV_WIN_MAX_COMMANDS;
        s->cmd_count--;
    }
    (void)append_str(out, cap, &off, "]}");
    pthread_mutex_unlock(&s->mu);
    return off;
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "web_ui_auth.h"

#include <stdio.h>
#include <string.h>

static unsigned char ascii_lower(unsigned char c) {
    if (c >= 'A' && c <= 'Z') {
        return (unsigned char)(c + ('a' - 'A'));
    }
    return c;
}

static int is_ascii_space(unsigned char c) {
    return c == ' ' || c == '\t';
}

static int has_prefix(const char *s, const char *prefix, size_t prefix_len) {
    return strncmp(s, prefix, prefix_len) == 0;
}

static int has_prefix_ci(const char *s, const char *prefix, size_t prefix_len) {
    for (size_t i = 0; i < prefix_len; i++) {
        if (s[i] == '\0') {
            return 0;
        }
        if (ascii_lower((unsigned char)s[i]) != ascii_lower((unsigned char)prefix[i])) {
            return 0;
        }
    }
    return 1;
}

static int port_str_matches(const char *port_str, uint16_t expected_port) {
    if (!port_str || expected_port == 0) {
        return 0;
    }
    if (port_str[0] < '1' || port_str[0] > '9') {
        return 0;
    }
    char expected[8];
    int elen = snprintf(expected, sizeof(expected), "%u", (unsigned)expected_port);
    if (elen <= 0 || (size_t)elen >= sizeof(expected)) {
        return 0;
    }
    size_t plen = 0;
    while (port_str[plen] != '\0') {
        if (port_str[plen] < '0' || port_str[plen] > '9') {
            return 0;
        }
        if (plen >= sizeof(expected)) {
            return 0;
        }
        plen++;
    }
    return plen == (size_t)elen && memcmp(port_str, expected, plen) == 0;
}

int hv_webui_host_valid(const char *host_header, uint16_t expected_port) {
    if (!host_header || expected_port == 0) {
        return 0;
    }
    const char *port_str = NULL;
    if (has_prefix(host_header, "127.0.0.1:", 10)) {
        port_str = host_header + 10;
    } else if (has_prefix_ci(host_header, "localhost:", 10)) {
        port_str = host_header + 10;
    } else if (has_prefix(host_header, "[::1]:", 6)) {
        port_str = host_header + 6;
    } else {
        return 0;
    }
    return port_str_matches(port_str, expected_port);
}

int hv_webui_origin_valid(const char *origin_header, uint16_t expected_port) {
    if (!origin_header || expected_port == 0) {
        return 0;
    }
    if (!has_prefix(origin_header, "http://", 7)) {
        return 0;
    }
    return hv_webui_host_valid(origin_header + 7, expected_port);
}

int hv_webui_token_equal(const char *expected, const char *candidate) {
    if (!expected || !candidate) {
        return 0;
    }
    size_t elen = strlen(expected);
    size_t clen = strlen(candidate);
    if (elen < 32 || clen < 32) {
        return 0;
    }
    volatile unsigned char diff = (elen == clen) ? 0 : 1;
    size_t max_len = elen > clen ? elen : clen;
    for (size_t i = 0; i < max_len; i++) {
        unsigned char a = i < elen ? (unsigned char)expected[i] : 0;
        unsigned char b = i < clen ? (unsigned char)candidate[i] : 0;
        diff = (unsigned char)(diff | (unsigned char)(a ^ b));
    }
    return diff == 0 ? 1 : 0;
}

int hv_webui_extract_bearer(const char *auth_header, char *out, size_t out_cap) {
    if (!out || out_cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (!auth_header) {
        return 0;
    }
    if (!has_prefix_ci(auth_header, "Bearer", 6)) {
        return 0;
    }
    const char *p = auth_header + 6;
    if (*p != ' ') {
        return 0;
    }
    while (*p == ' ') {
        p++;
    }
    if (*p == '\0') {
        return 0;
    }
    const char *start = p;
    while (*p != '\0') {
        unsigned char c = (unsigned char)*p;
        if (c <= 0x20 || c >= 0x7f) {
            return 0;
        }
        p++;
    }
    size_t tok_len = (size_t)(p - start);
    if (tok_len == 0 || tok_len >= out_cap) {
        return 0;
    }
    memcpy(out, start, tok_len);
    out[tok_len] = '\0';
    return 1;
}

static int valid_cookie_name(const char *name, size_t len) {
    if (len == 0) {
        return 0;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c <= 0x20 || c >= 0x7f || c == '=' || c == ';') {
            return 0;
        }
    }
    return 1;
}

int hv_webui_extract_cookie(const char *cookie_header, const char *cookie_name, char *out, size_t out_cap) {
    if (!out || out_cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (!cookie_header || !cookie_name) {
        return 0;
    }
    size_t target_len = strlen(cookie_name);
    if (!valid_cookie_name(cookie_name, target_len)) {
        return 0;
    }

    int found = 0;
    const char *p = cookie_header;
    while (*p != '\0') {
        while (is_ascii_space((unsigned char)*p)) {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *seg_start = p;
        const char *eq = NULL;
        while (*p != '\0' && *p != ';') {
            if (*p == '=' && !eq) {
                eq = p;
            }
            p++;
        }
        const char *seg_end = p;
        if (*p == ';') {
            p++;
        }
        if (!eq) {
            continue;
        }
        const char *name_end = eq;
        while (name_end > seg_start && is_ascii_space((unsigned char)name_end[-1])) {
            name_end--;
        }
        size_t name_len = (size_t)(name_end - seg_start);
        if (name_len != target_len || memcmp(seg_start, cookie_name, target_len) != 0) {
            continue;
        }
        if (found) {
            /* Reject duplicate cookies with the target name to prevent shadowing. */
            out[0] = '\0';
            return 0;
        }
        const char *val_start = eq + 1;
        while (val_start < seg_end && is_ascii_space((unsigned char)*val_start)) {
            val_start++;
        }
        const char *val_end = seg_end;
        while (val_end > val_start && is_ascii_space((unsigned char)val_end[-1])) {
            val_end--;
        }
        size_t val_len = (size_t)(val_end - val_start);
        if (val_len == 0 || val_len >= out_cap) {
            out[0] = '\0';
            return 0;
        }
        for (size_t i = 0; i < val_len; i++) {
            unsigned char c = (unsigned char)val_start[i];
            if (c < 0x20 || c >= 0x7f) {
                out[0] = '\0';
                return 0;
            }
        }
        memcpy(out, val_start, val_len);
        out[val_len] = '\0';
        found = 1;
    }
    return found;
}

int hv_webui_endpoint_allowed(const char *method, const char *path) {
    if (!method || !path || method[0] == '\0' || path[0] != '/') {
        return 0;
    }
    for (size_t i = 0; path[i] != '\0'; i++) {
        unsigned char c = (unsigned char)path[i];
        if (c <= 0x20 || c >= 0x7f || c == '?' || c == '#' || c == '%' || c == '\\') {
            return 0;
        }
        if (c == '.' && path[i + 1] == '.') {
            return 0;
        }
        if (c == '/' && path[i + 1] == '/') {
            return 0;
        }
    }

    if (strcmp(method, "GET") == 0) {
        if (strcmp(path, "/") == 0 ||
            strcmp(path, "/manifest.webmanifest") == 0 ||
            strcmp(path, "/icon.png") == 0 ||
            strcmp(path, "/api/status") == 0 ||
            strcmp(path, "/api/frame.jpg") == 0) {
            return 1;
        }
        return 0;
    }
    if (strcmp(method, "POST") == 0) {
        if (strcmp(path, "/api/auth") == 0 ||
            strcmp(path, "/api/input") == 0) {
            return 1;
        }
        return 0;
    }
    return 0;
}

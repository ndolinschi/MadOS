/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef HENGE_WEB_UI_AUTH_H
#define HENGE_WEB_UI_AUTH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns 1 if host_header is strictly 127.0.0.1:<port>, localhost:<port> (case-insensitive),
   or [::1]:<port> with an exact decimal port match (no leading zeros or trailing junk). */
int hv_webui_host_valid(const char *host_header, uint16_t expected_port);

/* Returns 1 if origin_header is strictly http://127.0.0.1:<port>, http://localhost:<port>,
   or http://[::1]:<port> with an exact decimal port match. */
int hv_webui_origin_valid(const char *origin_header, uint16_t expected_port);

/* Constant-time token comparison. Returns 1 only when both are non-NULL, length >= 32,
   and equal in length and contents. */
int hv_webui_token_equal(const char *expected, const char *candidate);

/* Extracts the bearer token from "Bearer <token>" (ASCII case-insensitive scheme, one or more
   ASCII spaces separator, no trailing whitespace or extra tokens). Returns 1 on success. */
int hv_webui_extract_bearer(const char *auth_header, char *out, size_t out_cap);

/* Extracts cookie_name from a ';'-separated Cookie header, trimming leading/trailing ASCII
   spaces. Rejects duplicate occurrences of cookie_name and values that do not fit in out. */
int hv_webui_extract_cookie(const char *cookie_header, const char *cookie_name, char *out, size_t out_cap);

/* Strict allowlist for the experimental localhost Web UI HTTP server. */
int hv_webui_endpoint_allowed(const char *method, const char *path);

#ifdef __cplusplus
}
#endif

#endif /* HENGE_WEB_UI_AUTH_H */

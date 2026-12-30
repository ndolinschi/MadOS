/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../host/web_ui_auth.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

static void check(int cond, const char *msg) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        failures++;
    }
}

int main(void) {
    /* Host validation: accepted forms */
    check(hv_webui_host_valid("127.0.0.1:8080", 8080) == 1, "ipv4 loopback host valid");
    check(hv_webui_host_valid("localhost:8080", 8080) == 1, "localhost host valid");
    check(hv_webui_host_valid("LOCALHOST:8080", 8080) == 1, "uppercase LOCALHOST valid");
    check(hv_webui_host_valid("LocalHost:65535", 65535) == 1, "mixed-case LocalHost max port");
    check(hv_webui_host_valid("[::1]:8080", 8080) == 1, "ipv6 loopback host valid");
    check(hv_webui_host_valid("127.0.0.1:1", 1) == 1, "min port valid");

    /* Host validation: DNS rebinding and malformed values */
    check(hv_webui_host_valid(NULL, 8080) == 0, "NULL host rejected");
    check(hv_webui_host_valid("", 8080) == 0, "empty host rejected");
    check(hv_webui_host_valid("127.0.0.1:0", 0) == 0, "port 0 rejected");
    check(hv_webui_host_valid("evil.com:8080", 8080) == 0, "evil.com rejected");
    check(hv_webui_host_valid("127.0.0.1.evil.com:8080", 8080) == 0, "127.0.0.1.evil.com rejected");
    check(hv_webui_host_valid("localhost.evil.com:8080", 8080) == 0, "localhost.evil.com rejected");
    check(hv_webui_host_valid("localhost.:8080", 8080) == 0, "localhost trailing dot rejected");
    check(hv_webui_host_valid("localhost:9999", 8080) == 0, "wrong port rejected");
    check(hv_webui_host_valid("localhost:08080", 8080) == 0, "leading zero port rejected");
    check(hv_webui_host_valid("localhost:8080 ", 8080) == 0, "trailing space rejected");
    check(hv_webui_host_valid(" localhost:8080", 8080) == 0, "leading space rejected");
    check(hv_webui_host_valid("localhost:8080/x", 8080) == 0, "trailing path rejected");
    check(hv_webui_host_valid("localhost:8080:8080", 8080) == 0, "double port rejected");
    check(hv_webui_host_valid("127.0.0.1", 8080) == 0, "missing port rejected");
    check(hv_webui_host_valid("0.0.0.0:8080", 8080) == 0, "0.0.0.0 rejected");
    check(hv_webui_host_valid("::1:8080", 8080) == 0, "unbracketed ::1 rejected");
    check(hv_webui_host_valid("user@localhost:8080", 8080) == 0, "userinfo rejected");
    check(hv_webui_host_valid("http://127.0.0.1:8080", 8080) == 0, "scheme in Host rejected");
    check(hv_webui_host_valid("127.0.0.1:+8080", 8080) == 0, "plus sign in port rejected");
    check(hv_webui_host_valid("127.0.0.1:73616", 8080) == 0, "overflow port rejected");

    /* Origin validation */
    check(hv_webui_origin_valid("http://127.0.0.1:8080", 8080) == 1, "ipv4 origin valid");
    check(hv_webui_origin_valid("http://localhost:8080", 8080) == 1, "localhost origin valid");
    check(hv_webui_origin_valid("http://LocalHost:8080", 8080) == 1, "mixed-case localhost origin valid");
    check(hv_webui_origin_valid("http://[::1]:8080", 8080) == 1, "ipv6 origin valid");
    check(hv_webui_origin_valid(NULL, 8080) == 0, "NULL origin rejected");
    check(hv_webui_origin_valid("", 8080) == 0, "empty origin rejected");
    check(hv_webui_origin_valid("null", 8080) == 0, "null origin rejected");
    check(hv_webui_origin_valid("https://evil.com", 8080) == 0, "https evil origin rejected");
    check(hv_webui_origin_valid("https://127.0.0.1:8080", 8080) == 0, "https loopback origin rejected");
    check(hv_webui_origin_valid("HTTP://127.0.0.1:8080", 8080) == 0, "uppercase scheme rejected");
    check(hv_webui_origin_valid("http://127.0.0.1:8080/", 8080) == 0, "origin trailing slash rejected");
    check(hv_webui_origin_valid("http://127.0.0.1:8080/x", 8080) == 0, "origin with path rejected");
    check(hv_webui_origin_valid("http://127.0.0.1:9999", 8080) == 0, "origin wrong port rejected");
    check(hv_webui_origin_valid("http://127.0.0.1:08080", 8080) == 0, "origin leading zero port rejected");

    /* Token comparison */
    const char *tok = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    const char *tok_diff_last = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdee";
    const char *tok_32 = "0123456789abcdef0123456789abcdef";
    const char *tok_31 = "0123456789abcdef0123456789abcde";
    const char *tok_longer = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef0";
    check(hv_webui_token_equal(tok, tok) == 1, "matching 64-byte token accepted");
    check(hv_webui_token_equal(tok_32, tok_32) == 1, "matching 32-byte token accepted");
    check(hv_webui_token_equal(tok_31, tok_31) == 0, "31-byte token rejected");
    check(hv_webui_token_equal(tok, tok_diff_last) == 0, "single bit diff rejected");
    check(hv_webui_token_equal(tok, tok_longer) == 0, "length mismatch rejected");
    check(hv_webui_token_equal(tok, tok_32) == 0, "prefix match rejected");
    check(hv_webui_token_equal(NULL, tok) == 0, "NULL expected rejected");
    check(hv_webui_token_equal(tok, NULL) == 0, "NULL candidate rejected");

    /* Bearer extraction */
    char buf[128];
    check(hv_webui_extract_bearer("Bearer abcdef123456", buf, sizeof(buf)) == 1 && strcmp(buf, "abcdef123456") == 0, "standard Bearer parsed");
    check(hv_webui_extract_bearer("bearer   xyz789", buf, sizeof(buf)) == 1 && strcmp(buf, "xyz789") == 0, "lowercase bearer multi-space parsed");
    check(hv_webui_extract_bearer("BEARER tok_1-2.3", buf, sizeof(buf)) == 1 && strcmp(buf, "tok_1-2.3") == 0, "uppercase BEARER parsed");
    check(hv_webui_extract_bearer("Bearer ", buf, sizeof(buf)) == 0 && buf[0] == '\0', "empty bearer rejected");
    check(hv_webui_extract_bearer("Bearer\tabc", buf, sizeof(buf)) == 0, "tab separator rejected");
    check(hv_webui_extract_bearer("Bearer abc ", buf, sizeof(buf)) == 0, "trailing space rejected");
    check(hv_webui_extract_bearer("Bearer abc def", buf, sizeof(buf)) == 0, "extra token rejected");
    check(hv_webui_extract_bearer("Basic abcdef", buf, sizeof(buf)) == 0, "Basic scheme rejected");
    check(hv_webui_extract_bearer("BearerX abc", buf, sizeof(buf)) == 0, "BearerX prefix rejected");
    check(hv_webui_extract_bearer("Bearer abcdef", buf, 6) == 0 && buf[0] == '\0', "small out buffer rejected");
    check(hv_webui_extract_bearer(NULL, buf, sizeof(buf)) == 0, "NULL auth header rejected");
    check(hv_webui_extract_bearer("Bearer abc", NULL, 10) == 0, "NULL out buffer rejected");
    check(hv_webui_extract_bearer("Bearer abc", buf, 0) == 0, "zero cap rejected");

    /* Cookie extraction */
    check(hv_webui_extract_cookie("mados_session=tok123", "mados_session", buf, sizeof(buf)) == 1 && strcmp(buf, "tok123") == 0, "single cookie parsed");
    check(hv_webui_extract_cookie("foo=bar; mados_session=abc999; baz=1", "mados_session", buf, sizeof(buf)) == 1 && strcmp(buf, "abc999") == 0, "middle cookie parsed");
    check(hv_webui_extract_cookie("  foo=bar ;  mados_session = zzz111 ; ", "mados_session", buf, sizeof(buf)) == 1 && strcmp(buf, "zzz111") == 0, "trimmed spaces cookie parsed");
    check(hv_webui_extract_cookie("other_mados_session=bad; mados_session_2=bad2", "mados_session", buf, sizeof(buf)) == 0 && buf[0] == '\0', "substring cookie name rejected");
    check(hv_webui_extract_cookie("malformed; mados_session=okval", "mados_session", buf, sizeof(buf)) == 1 && strcmp(buf, "okval") == 0, "malformed segment skipped");
    check(hv_webui_extract_cookie("mados_session=first; mados_session=second", "mados_session", buf, sizeof(buf)) == 0 && buf[0] == '\0', "duplicate cookie rejected");
    check(hv_webui_extract_cookie("mados_session=", "mados_session", buf, sizeof(buf)) == 0, "empty cookie value rejected");
    check(hv_webui_extract_cookie("mados_session=   ", "mados_session", buf, sizeof(buf)) == 0, "whitespace cookie value rejected");
    check(hv_webui_extract_cookie("mados_session=abcdef", "mados_session", buf, 6) == 0, "cookie buffer overflow rejected");
    check(hv_webui_extract_cookie("mados_session=a=b", "mados_session", buf, sizeof(buf)) == 1 && strcmp(buf, "a=b") == 0, "equals in cookie value preserved");
    check(hv_webui_extract_cookie(NULL, "mados_session", buf, sizeof(buf)) == 0, "NULL cookie header rejected");
    check(hv_webui_extract_cookie("a=b", "", buf, sizeof(buf)) == 0, "empty cookie name rejected");
    check(hv_webui_extract_cookie("a=b", "a;b", buf, sizeof(buf)) == 0, "semicolon in cookie name rejected");

    /* Endpoint allowlist */
    check(hv_webui_endpoint_allowed("GET", "/") == 1, "GET / allowed");
    check(hv_webui_endpoint_allowed("GET", "/manifest.webmanifest") == 1, "GET /manifest.webmanifest allowed");
    check(hv_webui_endpoint_allowed("GET", "/icon.png") == 1, "GET /icon.png allowed");
    check(hv_webui_endpoint_allowed("POST", "/api/auth") == 1, "POST /api/auth allowed");
    check(hv_webui_endpoint_allowed("GET", "/api/status") == 1, "GET /api/status allowed");
    check(hv_webui_endpoint_allowed("GET", "/api/frame.jpg") == 1, "GET /api/frame.jpg allowed");
    check(hv_webui_endpoint_allowed("POST", "/api/input") == 1, "POST /api/input allowed");

    check(hv_webui_endpoint_allowed("POST", "/") == 0, "POST / rejected");
    check(hv_webui_endpoint_allowed("GET", "/api/auth") == 0, "GET /api/auth rejected");
    check(hv_webui_endpoint_allowed("POST", "/api/status") == 0, "POST /api/status rejected");
    check(hv_webui_endpoint_allowed("GET", "/api/input") == 0, "GET /api/input rejected");
    check(hv_webui_endpoint_allowed("DELETE", "/api/status") == 0, "DELETE rejected");
    check(hv_webui_endpoint_allowed("GET", "/api/status/") == 0, "trailing slash on /api/* rejected");
    check(hv_webui_endpoint_allowed("GET", "/api/frame.jpg?x=1") == 0, "query string rejected");
    check(hv_webui_endpoint_allowed("GET", "/#frag") == 0, "fragment rejected");
    check(hv_webui_endpoint_allowed("GET", "/%2e%2e/etc/passwd") == 0, "percent encoding rejected");
    check(hv_webui_endpoint_allowed("GET", "/../api/status") == 0, "dot-dot traversal rejected");
    check(hv_webui_endpoint_allowed("GET", "//api/status") == 0, "double slash rejected");
    check(hv_webui_endpoint_allowed("GET", "/api\\status") == 0, "backslash rejected");
    check(hv_webui_endpoint_allowed("POST", "/install") == 0, "/install rejected");
    check(hv_webui_endpoint_allowed("POST", "/launch") == 0, "/launch rejected");
    check(hv_webui_endpoint_allowed("GET", "/files") == 0, "/files rejected");
    check(hv_webui_endpoint_allowed("GET", "api/status") == 0, "missing leading slash rejected");
    check(hv_webui_endpoint_allowed(NULL, "/") == 0, "NULL method rejected");
    check(hv_webui_endpoint_allowed("GET", NULL) == 0, "NULL path rejected");

    if (failures > 0) {
        fprintf(stderr, "test_web_ui_auth: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_web_ui_auth: ok\n");
    return 0;
}

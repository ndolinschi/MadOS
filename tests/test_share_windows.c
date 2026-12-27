/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Real Unix-socket HTTP and unit tests for the bounded guest app window bridge (host/share_windows.c + host/share.c). */
#include "share.h"
#include "share_windows.h"

#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static char base[] = "/tmp/henge-win-XXXXXX";
static char sock[64];
static char reply[256 * 1024];
static size_t reply_len;

static int dial(void) {
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    strcpy(addr.sun_path, sock);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct timeval patience = {.tv_sec = 10};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
    if (fd < 0 || connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        perror("connect");
        exit(1);
    }
    return fd;
}

static int send_bytes(int fd, const void *p, size_t n) {
    for (const char *s = p; n;) {
        ssize_t w = send(fd, s, n, 0);
        if (w <= 0) return -1;
        s += w, n -= (size_t)w;
    }
    return 0;
}

static int read_reply(int fd) {
    reply_len = 0;
    ssize_t n;
    while (reply_len + 1 < sizeof reply && (n = read(fd, reply + reply_len, sizeof reply - 1 - reply_len)) > 0) {
        reply_len += (size_t)n;
    }
    reply[reply_len] = 0;
    int status = 0;
    return sscanf(reply, "HTTP/1.1 %d", &status) == 1 ? status : 0;
}

static int ask_raw(const void *bytes, size_t n) {
    int fd = dial();
    send_bytes(fd, bytes, n);
    int status = read_reply(fd);
    close(fd);
    return status;
}

static int ask_bin(const char *method, const char *path, const char *headers, const void *body, size_t body_len) {
    char head[1024];
    int hn = snprintf(head, sizeof head, "%s %s HTTP/1.1\r\nHost: 10.0.2.4\r\nConnection: close\r\n%sContent-Length: %zu\r\n\r\n",
                      method, path, headers, body_len);
    int fd = dial();
    send_bytes(fd, head, (size_t)hn);
    if (body_len > 0) send_bytes(fd, body, body_len);
    int status = read_reply(fd);
    close(fd);
    return status;
}

static int ask(const char *method, const char *path, const char *headers, const char *body) {
    return ask_bin(method, path, headers, body, strlen(body));
}

static const char *reply_body(void) {
    const char *end = strstr(reply, "\r\n\r\n");
    return end ? end + 4 : "";
}

static void test_unit_bounds_and_ttl(void) {
    HvShareWindowsState s;
    hv_share_win_init(&s);

    /* Bundle ID strict validation. */
    CHECK(hv_win_bundle_id_valid("com.apple.TextEdit") == 1);
    CHECK(hv_win_bundle_id_valid("org.example.My_App-2") == 1);
    CHECK(hv_win_bundle_id_valid("com.bad;rm -rf /") == 0);
    CHECK(hv_win_bundle_id_valid("../evil") == 0);
    CHECK(hv_win_bundle_id_valid("com.a..b") == 0);
    CHECK(hv_win_bundle_id_valid("") == 0);

    /* Catalog sanitization, trailing object rejection, rate limit (including t=0), and TTL. */
    const char dirty[] = "{\"windows\":[{\"id\":1,\"title\":\"Hi\x01\x02!\"}],\"apps\":[]}";
    CHECK(hv_share_win_put_catalog(&s, dirty, sizeof dirty - 1, 0) == HV_WIN_OK);
    char out[4096];
    uint64_t gen = 0;
    size_t n = hv_share_win_get_catalog(&s, 0, out, sizeof out, &gen);
    CHECK(n > 0 && gen == 1 && strstr(out, "Hi!") != NULL);
    CHECK(hv_share_win_get_catalog(&s, HV_WIN_CATALOG_TTL_MS + 1, out, sizeof out, &gen) == 0);

    /* Trailing second object "{}{}" must be rejected. */
    const char two_obj[] = "{\"windows\":[]}{\"x\":1}";
    CHECK(hv_share_win_put_catalog(&s, two_obj, sizeof two_obj - 1, 2000) == HV_WIN_ERR_INVALID);

    /* Command validation: top-level key parsing only, reject spoofed nested action & CRLF. */
    CHECK(hv_win_cmd_validate("{\"action\":\"launch\",\"bundle\":\"com.apple.TextEdit\"}") == 1);
    CHECK(hv_win_cmd_validate("{\"action\":\"launch\",\"bundle\":\"com.bad;id\"}") == 0);
    CHECK(hv_win_cmd_validate("{\"action\":\"launch\",\"bundle\":\"../evil\"}") == 0);
    CHECK(hv_win_cmd_validate("{\"action\":\"exec\",\"bundle\":\"com.apple.TextEdit\"}") == 0);
    CHECK(hv_win_cmd_validate("{\"note\":\"{\\\"action\\\":\\\"close\\\"}\",\"action\":\"bogus\"}") == 0);
    CHECK(hv_win_cmd_validate("{\"action\":\"close\",\"id\":1}\r\n") == 0);

    /* Queue overflow drops oldest mouse event while preserving control commands. */
    CHECK(hv_share_win_enqueue(&s, "{\"action\":\"focus\",\"id\":1}") == HV_WIN_OK);
    for (int i = 0; i < HV_WIN_MAX_COMMANDS - 1; i++) {
        char cmd[96];
        snprintf(cmd, sizeof cmd, "{\"action\":\"mouse\",\"id\":1,\"x\":%d,\"y\":2,\"event\":\"move\"}", i);
        CHECK(hv_share_win_enqueue(&s, cmd) == HV_WIN_OK);
    }
    CHECK(hv_share_win_enqueue(&s, "{\"action\":\"close\",\"id\":1}") == HV_WIN_OK);
    uint32_t watch_ids[2] = {10, 20};
    hv_share_win_set_watch(&s, watch_ids, 2, 20, 2);
    char poll[32768];
    size_t pn = hv_share_win_poll_commands(&s, poll, sizeof poll, 0);
    CHECK(pn > 0);
    CHECK(strstr(poll, "\"fps\":20,\"scale\":2,\"ids\":[10,20]") != NULL);
    CHECK(strstr(poll, "\"action\":\"focus\"") != NULL);
    CHECK(strstr(poll, "\"action\":\"close\"") != NULL);

    /* Frame LRU eviction (9th window evicts 1st), pool byte cap, TTL expiry, and global 120/s rate limit. */
    static const uint8_t jpeg_hdr[16] = {0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1};
    uint8_t *big = malloc(1500u * 1024u);
    CHECK(big != NULL);
    memset(big, 0x42, 1500u * 1024u);
    memcpy(big, jpeg_hdr, sizeof jpeg_hdr);
    for (uint32_t id = 1; id <= 9; id++) {
        CHECK(hv_share_win_put_frame(&s, id, 640, 480, id, big, 1500u * 1024u, 5000) == HV_WIN_OK);
        CHECK(s.pool_bytes <= HV_WIN_MAX_POOL_BYTES);
    }
    uint8_t *recv = malloc(1600u * 1024u);
    CHECK(recv != NULL);
    uint32_t rw = 0, rh = 0;
    uint64_t rseq = 0;
    CHECK(hv_share_win_get_frame(&s, 1, 5000, recv, 1600u * 1024u, &rw, &rh, &rseq) == HV_WIN_ERR_NOT_FOUND);
    CHECK(hv_share_win_get_frame(&s, 9, 5000, recv, 1600u * 1024u, &rw, &rh, &rseq) == (int)(1500u * 1024u));
    CHECK(rw == 640 && rh == 480 && rseq == 9);
    CHECK(hv_share_win_get_frame(&s, 9, 5000 + HV_WIN_FRAME_TTL_MS + 1, recv, 1600u * 1024u, &rw, &rh, &rseq) == HV_WIN_ERR_NOT_FOUND);

    /* Per-window rate limit (35/s). */
    for (int i = 0; i < HV_WIN_MAX_FPS; i++) {
        CHECK(hv_share_win_put_frame(&s, 100, 10, 10, (uint64_t)i, jpeg_hdr, sizeof jpeg_hdr, 30000) == HV_WIN_OK);
    }
    CHECK(hv_share_win_put_frame(&s, 100, 10, 10, 999, jpeg_hdr, sizeof jpeg_hdr, 30000) == HV_WIN_ERR_RATE);

    /* Global rotating win_id rate limit (120/s total). */
    int ok_count = 0, rate_hit = 0;
    for (int i = 0; i < HV_WIN_GLOBAL_MAX_FPS + 10; i++) {
        int rc = hv_share_win_put_frame(&s, (uint32_t)(2000 + i), 10, 10, (uint64_t)i, jpeg_hdr, sizeof jpeg_hdr, 40000);
        if (rc == HV_WIN_OK) ok_count++;
        else if (rc == HV_WIN_ERR_RATE) rate_hit++;
    }
    CHECK(ok_count == HV_WIN_GLOBAL_MAX_FPS);
    CHECK(rate_hit == 10);

    free(recv);
    free(big);
    hv_share_win_destroy(&s);
}

static void *enqueue_soon(void *arg) {
    (void)arg;
    usleep(80000);
    hv_share_windows_enqueue("{\"action\":\"focus\",\"id\":7}");
    return NULL;
}

static void *hold_poll(void *arg) {
    int *status_out = arg;
    *status_out = ask("GET", "/.henge/windows/commands?wait=400", "", "");
    return NULL;
}

static void test_http_endpoints(void) {
    /* Method checks (405 + Allow). */
    CHECK(ask("GET", "/.henge/windows/catalog", "", "") == 405 && strstr(reply, "Allow: PUT"));
    CHECK(ask("GET", "/.henge/windows/frame", "", "") == 405 && strstr(reply, "Allow: PUT"));
    CHECK(ask("PUT", "/.henge/windows/commands", "", "{}") == 405 && strstr(reply, "Allow: GET"));

    /* Missing Content-Length and chunked rejected with 400. */
    const char no_len[] = "PUT /.henge/windows/catalog HTTP/1.1\r\nHost: 10.0.2.4\r\nConnection: close\r\n\r\n{}";
    CHECK(ask_raw(no_len, sizeof no_len - 1) == 400);
    const char chunked[] = "PUT /.henge/windows/catalog HTTP/1.1\r\nHost: 10.0.2.4\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n2\r\n{}\r\n0\r\n\r\n";
    CHECK(ask_raw(chunked, sizeof chunked - 1) == 400);

    /* Oversized catalog (>64 KB) rejected with 413. */
    char *huge = malloc(HV_WIN_MAX_CATALOG + 64);
    memset(huge, 'a', HV_WIN_MAX_CATALOG + 64);
    huge[0] = '{';
    huge[HV_WIN_MAX_CATALOG + 63] = '}';
    CHECK(ask_bin("PUT", "/.henge/windows/catalog", "", huge, HV_WIN_MAX_CATALOG + 64) == 413);
    free(huge);

    /* >32 windows rejected with 400. */
    char many[4096];
    size_t off = (size_t)snprintf(many, sizeof many, "{\"windows\":[");
    for (int i = 0; i < 33; i++) off += (size_t)snprintf(many + off, sizeof many - off, "%s{\"id\":%d}", i ? "," : "", i + 1);
    off += (size_t)snprintf(many + off, sizeof many - off, "],\"apps\":[]}");
    CHECK(ask("PUT", "/.henge/windows/catalog", "", many) == 400);

    /* Valid catalog accepted and retrievable via host API. */
    const char valid_cat[] = "{\"screenRecording\":true,\"windows\":[{\"id\":7,\"app\":\"TextEdit\",\"bundle\":\"com.apple.TextEdit\",\"title\":\"Note\",\"x\":0,\"y\":0,\"w\":400,\"h\":300}],\"apps\":[{\"bundle\":\"com.apple.TextEdit\",\"name\":\"TextEdit\",\"running\":true}]}";
    CHECK(ask("PUT", "/.henge/windows/catalog", "", valid_cat) == 204);
    char cat_buf[4096];
    uint64_t gen = 0;
    CHECK(hv_share_windows_catalog(cat_buf, sizeof cat_buf, &gen) > 0 && gen >= 1 && strstr(cat_buf, "TextEdit"));

    /* Bad JSON and trailing object rejected with 400. */
    CHECK(ask("PUT", "/.henge/windows/catalog", "", "{bad") == 400);
    CHECK(ask("PUT", "/.henge/windows/catalog", "", "{\"windows\":[]}{}") == 400);

    /* Catalog burst rate limit (>10/s -> 429). */
    int saw_429 = 0;
    for (int i = 0; i < 14; i++) {
        int st = ask("PUT", "/.henge/windows/catalog", "", "{\"windows\":[],\"apps\":[]}");
        if (st == 429) saw_429 = 1;
    }
    CHECK(saw_429 == 1);

    /* Frame validation: JPEG & PNG magic accepted; fake bytes -> 400; bad dims -> 400; >2MB -> 413. */
    static const uint8_t jpeg_data[12] = {0xff, 0xd8, 0xff, 0xe0, 0, 8, 1, 2, 3, 4, 0xff, 0xd9};
    static const uint8_t png_data[12] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0, 0, 0, 0};
    static const uint8_t fake_data[12] = {'N', 'O', 'T', '_', 'I', 'M', 'G', '_', 'B', 'Y', 'T', 'E'};
    CHECK(ask_bin("PUT", "/.henge/windows/frame?id=7&w=400&h=300&seq=5", "", jpeg_data, sizeof jpeg_data) == 204);
    uint8_t fbuf[64];
    uint32_t fw = 0, fh = 0;
    uint64_t fseq = 0;
    CHECK(hv_share_windows_frame(7, fbuf, sizeof fbuf, &fw, &fh, &fseq) == (int)sizeof jpeg_data);
    CHECK(fw == 400 && fh == 300 && fseq == 5);
    CHECK(ask_bin("PUT", "/.henge/windows/frame?id=8&w=320&h=240&seq=2", "", png_data, sizeof png_data) == 204);
    CHECK(ask_bin("PUT", "/.henge/windows/frame?id=7&w=400&h=300&seq=6", "", fake_data, sizeof fake_data) == 400);
    CHECK(ask_bin("PUT", "/.henge/windows/frame?id=0&w=400&h=300", "", jpeg_data, sizeof jpeg_data) == 400);
    CHECK(ask_bin("PUT", "/.henge/windows/frame?id=7&w=9000&h=300", "", jpeg_data, sizeof jpeg_data) == 400);
    uint8_t *too_big = calloc(1, HV_WIN_MAX_FRAME_BYTES + 16);
    memcpy(too_big, jpeg_data, 4);
    CHECK(ask_bin("PUT", "/.henge/windows/frame?id=7&w=400&h=300", "", too_big, HV_WIN_MAX_FRAME_BYTES + 16) == 413);
    free(too_big);

    /* Commands long-poll wakes on enqueue and rejects second concurrent blocking poll with 429. */
    uint32_t ids[1] = {7};
    hv_share_windows_set_watch(ids, 1, 30, 2);
    CHECK(ask("GET", "/.henge/windows/commands?wait=0", "", "") == 200);
    CHECK(strstr(reply_body(), "\"fps\":30,\"scale\":2,\"ids\":[7]") != NULL);

    pthread_t waiter;
    pthread_create(&waiter, NULL, enqueue_soon, NULL);
    CHECK(ask("GET", "/.henge/windows/commands?wait=2000", "", "") == 200);
    CHECK(strstr(reply_body(), "\"action\":\"focus\",\"id\":7") != NULL);
    pthread_join(waiter, NULL);

    int poll_status = 0;
    pthread_t holder;
    pthread_create(&holder, NULL, hold_poll, &poll_status);
    usleep(60000);
    CHECK(ask("GET", "/.henge/windows/commands?wait=400", "", "") == 429);
    CHECK(ask("GET", "/.henge/windows/commands?wait=0", "", "") == 200);
    pthread_join(holder, NULL);
    CHECK(poll_status == 200);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    test_unit_bounds_and_ttl();

    if (!mkdtemp(base)) {
        perror("mkdtemp");
        return 1;
    }
    char folder[128];
    snprintf(folder, sizeof folder, "%s/in", base);
    mkdir(folder, 0755);
    snprintf(sock, sizeof sock, "%s/s.sock", base);
    if (hv_share_start(folder, sock, NULL) != 0) {
        fprintf(stderr, "hv_share_start failed\n");
        return 1;
    }
    test_http_endpoints();

    unlink(sock);
    rmdir(folder);
    rmdir(base);

    if (failures == 0) {
        puts("share_windows: ok");
        return 0;
    }
    fprintf(stderr, "share_windows: %d failure(s)\n", failures);
    return 1;
}

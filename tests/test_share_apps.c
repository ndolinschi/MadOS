/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Real Unix-socket HTTP and unit tests for host/share_apps.c and /.henge/apps and /.henge/appdata routes. */
#include "share.h"
#include "share_apps.h"

#include <fcntl.h>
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

static char base[] = "/tmp/henge-apps-XXXXXX";
static char sock[128];
static char reply[256 * 1024];
static size_t reply_len;

static void write_file(const char *path, const char *content, mode_t mode) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0) {
        perror(path);
        exit(1);
    }
    size_t n = strlen(content);
    if (n && write(fd, content, n) != (ssize_t)n) {
        perror("write");
        exit(1);
    }
    close(fd);
    chmod(path, mode);
}

static int dial(void) {
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    strcpy(addr.sun_path, sock);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct timeval tv = {.tv_sec = 10};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (fd < 0 || connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        perror("connect");
        exit(1);
    }
    return fd;
}

static int ask(const char *method, const char *path, const char *body) {
    size_t blen = body ? strlen(body) : 0;
    char head[1024];
    int hn = snprintf(head, sizeof head,
                      "%s %s HTTP/1.1\r\nHost: 10.0.2.4\r\nConnection: close\r\nContent-Length: %zu\r\n\r\n",
                      method, path, blen);
    int fd = dial();
    if (send(fd, head, (size_t)hn, 0) != hn) { close(fd); return 0; }
    if (blen && send(fd, body, blen, 0) != (ssize_t)blen) { close(fd); return 0; }
    reply_len = 0;
    ssize_t n;
    while (reply_len + 1 < sizeof reply && (n = read(fd, reply + reply_len, sizeof reply - 1 - reply_len)) > 0) {
        reply_len += (size_t)n;
    }
    reply[reply_len] = '\0';
    close(fd);
    int status = 0;
    return sscanf(reply, "HTTP/1.1 %d", &status) == 1 ? status : 0;
}

static const char *reply_body(void) {
    const char *end = strstr(reply, "\r\n\r\n");
    return end ? end + 4 : "";
}

static void extract_fp(const char *manifest, char *out, size_t cap) {
    out[0] = '\0';
    const char *k = strstr(manifest, "\"fingerprint\":\"");
    if (!k) return;
    k += strlen("\"fingerprint\":\"");
    const char *end = strchr(k, '"');
    if (!end) return;
    size_t n = (size_t)(end - k);
    if (n >= cap) n = cap - 1;
    memcpy(out, k, n);
    out[n] = '\0';
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    if (!mkdtemp(base)) {
        perror("mkdtemp");
        return 1;
    }

    char share_dir[256], apps_dir[256], data_dir[256], p[512];
    snprintf(share_dir, sizeof share_dir, "%s/share", base);
    snprintf(apps_dir, sizeof apps_dir, "%s/apps", base);
    snprintf(data_dir, sizeof data_dir, "%s/data", base);
    snprintf(sock, sizeof sock, "%s/s.sock", base);
    mkdir(share_dir, 0755);
    mkdir(apps_dir, 0755);
    mkdir(data_dir, 0755);

    /* Create Demo.app bundle with Info.plist, executable, and confined symlink. */
    snprintf(p, sizeof p, "%s/Demo.app", apps_dir); mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/Demo.app/Contents", apps_dir); mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/Demo.app/Contents/MacOS", apps_dir); mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/Demo.app/Contents/Resources", apps_dir); mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/Demo.app/Contents/Info.plist", apps_dir);
    write_file(p,
               "<?xml version=\"1.0\"?><plist><dict>"
               "<key>CFBundleIdentifier</key><string>com.example.Demo</string>"
               "<key>CFBundleDisplayName</key><string>Demo App</string>"
               "<key>CFBundleShortVersionString</key><string>1.2.3</string>"
               "</dict></plist>",
               0644);
    snprintf(p, sizeof p, "%s/Demo.app/Contents/MacOS/Demo", apps_dir);
    write_file(p, "BIN-V1", 0755);
    snprintf(p, sizeof p, "%s/Demo.app/Contents/Resources/link", apps_dir);
    CHECK(symlink("../Info.plist", p) == 0);

    /* Sidecar metadata overrides kind to "tl". */
    snprintf(p, sizeof p, "%s/.mados-apps-meta.json", apps_dir);
    write_file(p, "{\"version\":1,\"apps\":[{\"name\":\"Demo.app\",\"bundleId\":\"com.example.Demo\",\"displayName\":\"Demo App\",\"kind\":\"tl\",\"arm64\":true,\"intel\":false}]}", 0644);

    /* Create Evil.app with escaping symlink. */
    snprintf(p, sizeof p, "%s/Evil.app", apps_dir); mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/Evil.app/Contents", apps_dir); mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/Evil.app/Contents/escape", apps_dir);
    CHECK(symlink("../../../etc/passwd", p) == 0);

    CHECK(hv_share_start(share_dir, sock, NULL) == 0);
    hv_share_set_apps_roots(apps_dir, data_dir);

    /* 1. Manifest happy path, Evil.app excluded, fingerprint stability and change detection. */
    CHECK(ask("GET", "/.henge/apps/manifest", NULL) == 200);
    CHECK(strstr(reply_body(), "\"name\":\"Demo.app\"") != NULL);
    CHECK(strstr(reply_body(), "\"bundleId\":\"com.example.Demo\"") != NULL);
    CHECK(strstr(reply_body(), "\"version\":\"1.2.3\"") != NULL);
    CHECK(strstr(reply_body(), "\"kind\":\"tl\"") != NULL);
    CHECK(strstr(reply_body(), "Evil.app") == NULL);
    char fp1[32], fp2[32], fp3[32];
    extract_fp(reply_body(), fp1, sizeof fp1);
    CHECK(strlen(fp1) == 16);

    CHECK(ask("GET", "/.henge/apps/manifest", NULL) == 200);
    extract_fp(reply_body(), fp2, sizeof fp2);
    CHECK(strcmp(fp1, fp2) == 0);

    snprintf(p, sizeof p, "%s/Demo.app/Contents/MacOS/Demo", apps_dir);
    write_file(p, "BIN-V2-LONGER", 0755);
    CHECK(ask("GET", "/.henge/apps/manifest", NULL) == 200);
    extract_fp(reply_body(), fp3, sizeof fp3);
    CHECK(strcmp(fp1, fp3) != 0);

    /* 2. Host copy strictly read-only from guest. */
    CHECK(ask("PUT", "/.henge/apps/manifest", "{}") == 403);
    CHECK(ask("DELETE", "/.henge/apps/file/Demo.app/Contents/Info.plist", NULL) == 403);
    CHECK(ask("PUT", "/.henge/apps/file/Demo.app/Contents/MacOS/Demo", "hacked") == 403);
    CHECK(ask("POST", "/.henge/apps/list/Demo.app", "x") == 403);

    /* 3. Bundle list and file download + Evil.app rejection. */
    CHECK(ask("GET", "/.henge/apps/list/Demo.app", NULL) == 200);
    CHECK(strstr(reply_body(), "\"path\":\"Contents/MacOS/Demo\",\"type\":\"file\"") != NULL);
    CHECK(strstr(reply_body(), "\"type\":\"symlink\",\"target\":\"../Info.plist\"") != NULL);
    CHECK(ask("GET", "/.henge/apps/list/Evil.app", NULL) == 403);
    int st_trav1 = ask("GET", "/.henge/apps/list/..%2FEvil.app", NULL);
    CHECK(st_trav1 == 400 || st_trav1 == 403 || st_trav1 == 404);
    CHECK(ask("GET", "/.henge/apps/list/Missing.app", NULL) == 404);

    CHECK(ask("GET", "/.henge/apps/file/Demo.app/Contents/MacOS/Demo", NULL) == 200);
    CHECK(strcmp(reply_body(), "BIN-V2-LONGER") == 0);
    CHECK(ask("GET", "/.henge/apps/file/Demo.app/Contents/Resources/link", NULL) == 403);
    int st_trav2 = ask("GET", "/.henge/apps/file/Demo.app/Contents/../../secret", NULL);
    CHECK(st_trav2 == 400 || st_trav2 == 403 || st_trav2 == 404);
    CHECK(ask("GET", "/.henge/apps/file/Evil.app/Contents/escape", NULL) == 403);

    /* 4. App Data CRUD, path validation, symlink rejection, and busy guard (409). */
    CHECK(ask("PUT", "/.henge/appdata/com.example.Demo/sub/prefs.json", "{\"ok\":true}") == 204);
    CHECK(ask("GET", "/.henge/appdata/com.example.Demo/sub/prefs.json", NULL) == 200);
    CHECK(strcmp(reply_body(), "{\"ok\":true}") == 0);

    hv_share_set_appdata_busy(1);
    CHECK(ask("GET", "/.henge/appdata/com.example.Demo/sub/prefs.json", NULL) == 409);
    CHECK(ask("PUT", "/.henge/appdata/com.example.Demo/sub/prefs.json", "{\"no\":true}") == 409);
    CHECK(ask("DELETE", "/.henge/appdata/com.example.Demo/sub/prefs.json", NULL) == 409);
    hv_share_set_appdata_busy(0);

    /* Reject symlink inside App Data and invalid IDs. */
    snprintf(p, sizeof p, "%s/com.example.Demo/evil-link", data_dir);
    CHECK(symlink("/etc/hosts", p) == 0);
    CHECK(ask("GET", "/.henge/appdata/com.example.Demo/evil-link", NULL) == 403);
    CHECK(ask("PUT", "/.henge/appdata/com.example.Demo/evil-link", "x") == 403);
    CHECK(ask("DELETE", "/.henge/appdata/com.example.Demo/evil-link", NULL) == 403);
    unlink(p);
    CHECK(ask("PUT", "/.henge/appdata/.hidden/x", "x") == 400);
    CHECK(ask("PUT", "/.henge/appdata/bad%20id/x", "x") == 400);

    CHECK(ask("DELETE", "/.henge/appdata/com.example.Demo/sub/prefs.json", NULL) == 204);
    CHECK(ask("GET", "/.henge/appdata/com.example.Demo/sub/prefs.json", NULL) == 404);

    if (failures == 0) {
        puts("test_share_apps: ok");
        return 0;
    }
    fprintf(stderr, "test_share_apps: %d failure(s)\n", failures);
    return 1;
}

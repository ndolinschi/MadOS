/* The shared folder's server (host/share.c) over its Unix socket: what a request may reach, what a move or a copy
   leaves behind, and what connections may hold. */
#include "share.h"
#include "share_focus.h"

#include <stdint.h>
#include <time.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
#endif
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static uint64_t uptime_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static char base[] = "/tmp/henge-share-XXXXXX", sock[64];
static char reply[4 << 20]; /* the last response, NUL-terminated */
static size_t reply_len;

/* A path below the test's own folder; a few may be in use at once. */
static const char *at(const char *fmt, ...) {
    static char paths[4][512];
    static int turn;
    char *p = paths[turn++ % 4];
    int n = snprintf(p, 512, "%s/", base);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p + n, 512 - (size_t)n, fmt, ap);
    va_end(ap);
    return p;
}
static void put_file(const char *path, const char *text) {
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd < 0 || write(fd, text, strlen(text)) != (ssize_t)strlen(text)) {
        perror(path);
        exit(1);
    }
    close(fd);
}
static void put_big(const char *path, size_t n) {
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd < 0) {
        perror(path);
        exit(1);
    }
    char zero[8192];
    memset(zero, 0, sizeof zero);
    while (n) {
        size_t chunk = n > sizeof zero ? sizeof zero : n;
        if (write(fd, zero, chunk) != (ssize_t)chunk) {
            perror(path);
            exit(1);
        }
        n -= chunk;
    }
    close(fd);
}
static void shrink_rcvbuf(int fd) {
    int sz = 4096;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &sz, sizeof sz);
}
static int holds(const char *path, const char *text) {
    char got[64] = "";
    int fd = open(path, O_RDONLY);
    ssize_t n = fd < 0 ? -1 : read(fd, got, sizeof got - 1);
    if (fd >= 0) close(fd);
    return n == (ssize_t)strlen(text) && memcmp(got, text, (size_t)n) == 0;
}
static int is_there(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0;
}
static int is_link(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0 && S_ISLNK(st.st_mode);
}

/* ---- requests ---- */

static int dial(void) {
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    strcpy(addr.sun_path, sock);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct timeval patience = {.tv_sec = 30};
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
/* Everything until the server closes; returns the status, or 0 without one. */
static int read_reply(int fd) {
    reply_len = 0;
    ssize_t n;
    while (reply_len + 1 < sizeof reply && (n = read(fd, reply + reply_len, sizeof reply - 1 - reply_len)) > 0) reply_len += (size_t)n;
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
static int ask(const char *method, const char *path, const char *headers, const char *body) {
    char request[2048];
    int n = snprintf(request, sizeof request, "%s %s HTTP/1.1\r\nHost: 10.0.2.4\r\nConnection: close\r\n%sContent-Length: %zu\r\n\r\n%s", method, path,
                     headers, strlen(body), body);
    return ask_raw(request, (size_t)n);
}
static int ask_to(const char *method, const char *from, const char *to) {
    char headers[512];
    snprintf(headers, sizeof headers, "Destination: http://10.0.2.4%s\r\n", to);
    return ask(method, from, headers, "");
}
static const char *body(void) {
    const char *end = strstr(reply, "\r\n\r\n");
    return end ? end + 4 : "";
}

/* ---- the folder ---- */

static void test_links(void) {
    mkdir(at("in/real"), 0755);
    put_file(at("in/real/a"), "inside");
    mkdir(at("in/tree"), 0755);
    put_file(at("in/tree/f"), "plain");
    symlink(at("out"), at("in/outdir"));
    symlink(at("out/secret"), at("in/outfile"));
    symlink(at("out/made"), at("in/dangling"));
    symlink(at("out/secret"), at("in/tree/l"));
    symlink("../real/a", at("in/tree/k"));
    symlink("real", at("in/inner"));

    /* A link out of the folder leads nowhere. */
    CHECK(ask("GET", "/outdir/secret", "", "") == 404);
    CHECK(ask("GET", "/outfile", "", "") == 404);
    CHECK(ask("PROPFIND", "/outdir/", "Depth: 1\r\n", "") == 404);
    CHECK(ask("PROPFIND", "/outfile", "Depth: 0\r\n", "") == 404);
    CHECK(ask("PUT", "/outdir/new", "", "x") == 403);
    CHECK(ask("PUT", "/outdir/secret", "", "x") == 403);
    CHECK(ask("DELETE", "/outdir/secret", "", "") == 403);
    CHECK(ask("MKCOL", "/outdir/d", "", "") == 403);
    CHECK(ask("LOCK", "/outdir/made", "", "") == 403);
    ask("LOCK", "/dangling", "", "");
    CHECK(ask_to("MOVE", "/outdir/secret", "/x") == 404);
    CHECK(ask_to("MOVE", "/real/a", "/outdir/a") == 403);
    CHECK(ask_to("COPY", "/real/a", "/outdir/a") == 403);
    CHECK(ask_to("COPY", "/outdir", "/x") == 404);
    CHECK(ask_to("COPY", "/outdir/secret", "/x") == 404);
    CHECK(!is_there(at("in/x")));
    CHECK(holds(at("in/real/a"), "inside"));

    /* Nor does one in a folder that is copied; one to a file inside is copied as the file. */
    CHECK(ask_to("COPY", "/tree", "/tree2") == 201);
    CHECK(holds(at("in/tree2/f"), "plain"));
    CHECK(!is_link(at("in/tree2/l"))); /* a symlink outside the folder is not replicated */
    CHECK(!is_link(at("in/tree2/k")) && holds(at("in/tree2/k"), "inside"));

    /* A link to a file inside reads as the file. */
    CHECK(ask("PROPFIND", "/tree/k", "Depth: 0\r\n", "") == 207);
    CHECK(ask("GET", "/tree/k", "", "") == 200 && strcmp(body(), "inside") == 0);

    /* A link to a folder inside works. */
    CHECK(ask("GET", "/inner/a", "", "") == 200 && strcmp(body(), "inside") == 0);
    CHECK(ask("PROPFIND", "/inner/", "Depth: 1\r\n", "") == 207 && strstr(reply, "<D:href>/inner/a</D:href>"));
    CHECK(ask("PUT", "/inner/b", "", "new") == 201 && holds(at("in/real/b"), "new"));
    CHECK(ask("PUT", "/inner/b", "", "newer") == 204 && holds(at("in/real/b"), "newer"));
    CHECK(ask("DELETE", "/inner/b", "", "") == 204 && !is_there(at("in/real/b")));

    /* Deleting a link deletes the link. */
    CHECK(ask("DELETE", "/outdir", "", "") == 204 && !is_there(at("in/outdir")));
    CHECK(ask("DELETE", "/tree2", "", "") == 204 && !is_there(at("in/tree2")));
    CHECK(holds(at("out/secret"), "outside"));
    int entries = 0;
    DIR *d = opendir(at("out"));
    while (d && readdir(d)) entries++;
    if (d) closedir(d);
    CHECK(entries == 3); /* . .. secret */
}

static void test_move_copy(void) {
    /* The folder itself stays, however it is spelled. */
    put_file(at("in/keep"), "kept");
    CHECK(ask("DELETE", "/", "", "") == 403);
    CHECK(ask("DELETE", "//", "", "") == 403);
    CHECK(ask("DELETE", "/./", "", "") == 403);
    CHECK(ask_to("COPY", "/keep", "/") == 400);
    CHECK(ask_to("MOVE", "/keep", "//") == 400);
    CHECK(holds(at("in/keep"), "kept"));

    /* One file under two spellings. */
    CHECK(ask_to("MOVE", "/keep", "//keep") == 204);
    CHECK(holds(at("in/keep"), "kept"));
    CHECK(ask_to("MOVE", "/keep", "/./keep") == 204);
    CHECK(holds(at("in/keep"), "kept"));
    CHECK(ask_to("COPY", "/keep", "//keep") == 403);
    CHECK(holds(at("in/keep"), "kept"));

    mkdir(at("in/Foo"), 0755);
    put_file(at("in/Foo/f"), "folder");
    put_file(at("in/Bar"), "file");
    if (is_there(at("in/foo"))) {
        CHECK(ask_to("MOVE", "/Foo", "/foo") == 204);
        CHECK(holds(at("in/foo/f"), "folder"));
        CHECK(ask_to("MOVE", "/Bar", "/bar") == 204);
        CHECK(holds(at("in/bar"), "file"));
    } else {
        printf("skipped: a rename that only changes case (this volume tells case apart)\n");
    }

    /* Two hard links are two names: moving one onto the other leaves one. */
    put_file(at("in/h1"), "linked");
    CHECK(link(at("in/h1"), at("in/h2")) == 0);
    CHECK(ask_to("MOVE", "/h1", "/h2") == 204);
    CHECK(!is_there(at("in/h1")) && holds(at("in/h2"), "linked"));

    /* Into itself, or over the folder it is in. */
    mkdir(at("in/d"), 0755);
    put_file(at("in/d/x"), "deep");
    CHECK(ask_to("MOVE", "/d/x", "/d") == 403);
    CHECK(ask_to("COPY", "/d/x", "/d") == 403);
    CHECK(ask_to("MOVE", "/d", "/d/y") == 403);
    CHECK(ask_to("COPY", "/d", "/d/y") == 403);
    CHECK(holds(at("in/d/x"), "deep") && !is_there(at("in/d/y")));

    /* The ordinary cases. */
    CHECK(ask_to("COPY", "/d", "/e") == 201 && holds(at("in/e/x"), "deep"));
    put_file(at("in/e/z"), "extra");
    CHECK(ask_to("COPY", "/d", "/e") == 204 && holds(at("in/e/x"), "deep") && !is_there(at("in/e/z")));
    CHECK(ask_to("COPY", "/keep", "/e") == 204 && holds(at("in/e"), "kept"));
    CHECK(ask_to("MOVE", "/e", "/h2") == 204 && holds(at("in/h2"), "kept") && !is_there(at("in/e")));
    CHECK(ask_to("MOVE", "/d", "/h2") == 204 && holds(at("in/h2/x"), "deep") && !is_there(at("in/d")));
    CHECK(ask("MOVE", "/h2", "Overwrite: F\r\nDestination: /keep\r\n", "") == 412 && holds(at("in/keep"), "kept"));
    CHECK(ask_to("MOVE", "/h2", "/none/x") == 409 && holds(at("in/h2/x"), "deep"));
    CHECK(ask_to("MOVE", "/none", "/keep") == 404 && holds(at("in/keep"), "kept"));
    CHECK(ask("PUT", "/none/x", "", "x") == 409);
    CHECK(ask("PUT", "/h2", "", "x") == 405);
    CHECK(ask("MKCOL", "/h2/n", "", "") == 201 && ask("MKCOL", "/h2/n", "", "") == 405);
    CHECK(ask("LOCK", "/h2/l", "", "") == 201 && holds(at("in/h2/l"), ""));
    CHECK(ask("DELETE", "/h2", "", "") == 204 && !is_there(at("in/h2")));

    /* Nothing put aside stays behind. */
    DIR *d = opendir(at("in"));
    for (struct dirent *e; d && (e = readdir(d));) CHECK(strncmp(e->d_name, ".henge-put-", 11) != 0);
    if (d) closedir(d);
}

enum { COPY_LEVELS = 32 }; /* COPY_DEPTH in share.c */

/* A folder of `levels` folders, each in the one before; returns the path of the last. */
static const char *put_levels(const char *name, int levels) {
    static char path[512];
    snprintf(path, sizeof path, "%s", at("in/%s", name));
    mkdir(path, 0755);
    for (int i = 1; i < levels; i++) {
        strcat(path, "/d");
        mkdir(path, 0755);
    }
    return path;
}

/* How many names in a folder start with `start`; `found` gets the last one's path. */
static int names(const char *folder, const char *start, char found[512]) {
    int n = 0;
    DIR *d = opendir(folder);
    for (struct dirent *e; d && (e = readdir(d));)
        if (strncmp(e->d_name, start, strlen(start)) == 0) {
            if (found) snprintf(found, 512, "%s/%s", folder, e->d_name);
            n++;
        }
    if (d) closedir(d);
    return n;
}

/* A copy that fails leaves what it was to replace. */
static void test_failed_copy(void) {
#ifdef __APPLE__
    char found[512] = "";
#endif
    put_levels("levels", COPY_LEVELS);
    CHECK(ask_to("COPY", "/levels", "/levels2") == 201);
    put_levels("deeper", COPY_LEVELS + 1);
    put_file(at("in/old"), "original");
    CHECK(ask_to("COPY", "/deeper", "/old") == 403);
    CHECK(holds(at("in/old"), "original"));
    CHECK(names(at("in"), ".henge-put-", NULL) == 0);

#ifdef __APPLE__
    /* When the part that was copied can't be removed (its files are locked), the old one stays beside it, in sight. */
    char path[512];
    snprintf(path, sizeof path, "%s", at("in/deeper"));
    for (int i = 0; i < COPY_LEVELS; i++) {
        char file[600];
        for (int k = 0; k < 4; k++) {
            snprintf(file, sizeof file, "%s/%c%d-%d", path, k % 2 ? 'z' : 'a', i, k);
            put_file(file, "x");
            CHECK(chflags(file, UF_IMMUTABLE) == 0);
        }
        strcat(path, "/d");
    }
    CHECK(ask_to("COPY", "/deeper", "/old") == 403);
    CHECK(names(at("in"), ".henge-put-", NULL) == 0);
    CHECK(names(at("in"), "old.old-", found) == 1 && holds(found, "original"));
#endif
}

static int run(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static int run(const char *fmt, ...) {
    char command[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(command, sizeof command, fmt, ap);
    va_end(ap);
    return system(command);
}

/* The same on an exFAT volume, which can't rename without replacing (RENAME_EXCL). */
static void test_failed_copy_exfat(void) {
#ifndef __APPLE__
    printf("skipped: exFAT copy test (macOS only)\n");
    return;
#endif
    static const char limited[] = "/usr/bin/perl -e 'alarm 60; exec @ARGV' /usr/bin/hdiutil"; /* hdiutil can hang */
    mkdir(at("in/vol"), 0755);
    if (run("%s create -quiet -size 16m -fs ExFAT -volname HENGETEST '%s/x.dmg' </dev/null", limited, base) != 0 ||
        run("%s attach -quiet -nobrowse -mountpoint '%s/in/vol' '%s/x.dmg' </dev/null", limited, base, base) != 0) {
        printf("skipped: a failed copy on exFAT (no disk image could be made and attached)\n");
        return;
    }
    int fd = open(at("in/vol/old"), O_CREAT | O_EXCL | O_WRONLY, 0644);
    if (fd < 0 || write(fd, "original", 8) != 8) {
        printf("skipped: a failed copy on exFAT (the volume can't be written: %s)\n", strerror(errno));
    } else {
        put_levels("deeper-too", COPY_LEVELS + 1);
        CHECK(ask_to("COPY", "/deeper-too", "/vol/old") == 403);
        CHECK(holds(at("in/vol/old"), "original"));
        CHECK(names(at("in/vol"), ".henge-put-", NULL) == 0);
    }
    if (fd >= 0) close(fd);
    if (run("%s detach -quiet -force '%s/in/vol' </dev/null", limited, base) != 0) fprintf(stderr, "could not detach %s/in/vol\n", base);
}

/* Several copies asked for at once hold no more descriptors than one. */
static void test_copies_at_once(void) {
    enum { COPIES = 6, FILES = 300 };
    const char *last = put_levels("source", COPY_LEVELS);
    for (int i = 0; i < FILES; i++) {
        char file[600];
        snprintf(file, sizeof file, "%s/file-%03d", last, i);
        put_file(file, "x");
    }
    struct rlimit was, low;
    CHECK(getrlimit(RLIMIT_NOFILE, &was) == 0);
    low = was;
    low.rlim_cur = 170; /* one copy takes 64, and each request asked for here about 5; six copies would take 384 */
    CHECK(setrlimit(RLIMIT_NOFILE, &low) == 0);
    int fds[COPIES];
    for (int i = 0; i < COPIES; i++) {
        char request[256];
        fds[i] = dial();
        int n = snprintf(request, sizeof request, "COPY /source HTTP/1.1\r\nDestination: /copy%d\r\nConnection: close\r\n\r\n", i);
        CHECK(send_bytes(fds[i], request, (size_t)n) == 0);
    }
    for (int i = 0; i < COPIES; i++) {
        CHECK(read_reply(fds[i]) == 201);
        close(fds[i]);
    }
    CHECK(setrlimit(RLIMIT_NOFILE, &was) == 0);
}

static int count(const char *s, const char *what) {
    int n = 0;
    while ((s = strstr(s, what))) n++, s += strlen(what);
    return n;
}

static void test_listing(void) {
    enum { FILES = 1000 };
    mkdir(at("in/many"), 0755);
    for (int i = 0; i < FILES; i++) put_file(at("in/many/file-%04d", i), "");
    CHECK(ask("PROPFIND", "/many/", "Depth: 1\r\n", "") == 207);
    CHECK(strstr(reply, "Transfer-Encoding: chunked\r\n") != NULL && strstr(reply, "Content-Length") == NULL);
    /* Join the chunks where they are. */
    char *from = strstr(reply, "\r\n\r\n"), *to;
    int whole = 0;
    if (from) {
        char *start = to = from += 4;
        for (;;) {
            char *data;
            unsigned long n = strtoul(from, &data, 16);
            if (data == from || strncmp(data, "\r\n", 2) != 0 || n > (size_t)(reply + reply_len - data)) break;
            if (n == 0) {
                whole = 1;
                break;
            }
            memmove(to, data + 2, n);
            to += n, from = data + 2 + n + 2;
        }
        *to = 0;
        CHECK(whole);
        CHECK(count(start, "<D:response>") == FILES + 1 && count(start, "</D:response>") == FILES + 1);
        CHECK(to - start > 16 && strcmp(to - 16, "</D:multistatus>") == 0);
    }
    static const char old[] = "PROPFIND /many/ HTTP/1.0\r\nDepth: 1\r\n\r\n";
    CHECK(ask_raw(old, sizeof old - 1) == 207);
    CHECK(strstr(reply, "chunked") == NULL && count(reply, "<D:response>") == FILES + 1);
}

/* ---- connections ---- */

/* What is allocated now. The process's footprint also has freed memory that the system keeps for a while. */
static uint64_t allocated(void) {
#ifdef __APPLE__
    malloc_statistics_t info;
    malloc_zone_statistics(NULL, &info);
    return info.size_in_use;
#else
    return 0;
#endif
}

static void test_clipboard_memory(void) {
    enum { SENDERS = 40, MB = 1 << 20 };
    static char piece[MB];
    memset(piece, 'x', sizeof piece);
    static const char head[] = "PUT /.henge/clipboard HTTP/1.1\r\nContent-Length: 16777216\r\n\r\n";
    uint64_t before = allocated();
    int fds[SENDERS];
    for (int i = 0; i < SENDERS; i++) { /* 15 MB of 16, and then nothing */
        fds[i] = dial();
        CHECK(send_bytes(fds[i], head, sizeof head - 1) == 0);
        for (int k = 0; k < 15; k++) send_bytes(fds[i], piece, sizeof piece);
    }
    uint64_t after = allocated();
    printf("%d clipboards at once: %llu -> %llu bytes allocated\n", SENDERS, (unsigned long long)before, (unsigned long long)after);
    CHECK(after <= before + 100 * (uint64_t)MB); /* one is 16 MB; all of them would be 600 MB */
    CHECK(ask("PUT", "/.henge/clipboard", "", "hello") == 204);
    char *text = hv_share_take_clipboard();
    CHECK(text && strcmp(text, "hello") == 0);
    free(text);
    for (int i = 0; i < SENDERS; i++) close(fds[i]);
}

static const char options[] = "OPTIONS / HTTP/1.1\r\n\r\n";

/* A connection that has been answered once and now waits. */
static int dial_idle(void) {
    for (int tries = 0; tries < 500; tries++) {
        int fd = dial();
        char got[1024];
        size_t n = 0;
        ssize_t r = 0;
        send_bytes(fd, options, sizeof options - 1);
        while (n + 1 < sizeof got && (r = read(fd, got + n, sizeof got - 1 - n)) > 0) {
            n += (size_t)r;
            got[n] = 0;
            if (strstr(got, "\r\n\r\n")) break;
        }
        if (r > 0 && !strncmp(got, "HTTP/1.1 200", 12)) return fd;
        close(fd);
        usleep(10000); /* the server is still closing earlier connections */
    }
    return -1;
}

static void test_connections(void) {
    enum { PLACES = 32 }; /* CONNS_MAX in share.c */
    int fds[PLACES];
    uint64_t start = uptime_ns();
    for (int i = 0; i < PLACES; i++) {
        fds[i] = dial_idle();
        CHECK(fds[i] >= 0);
    }
    int fd = dial();
    uint64_t took = uptime_ns() - start; /* without the wait for an answer that does not come */
    int status = read_reply(fd);
    close(fd);
    if (took < HV_SHARE_QUIET_SECONDS * 1000000000ull) CHECK(status == 503);
    else printf("skipped: a full server refuses (this Mac was too slow to fill it)\n");
    /* When they have been quiet for long, a new one gets in. */
    sleep(HV_SHARE_QUIET_SECONDS + 1);
    CHECK(ask("OPTIONS", "/", "", "") == 200);
    for (int i = 0; i < PLACES; i++)
        if (fds[i] >= 0) close(fds[i]);
}

static void test_zero_byte(void) {
    CHECK(ask_raw("\0\r\n\r\n", 5) == 400);
    CHECK(ask("OPTIONS", "/", "", "") == 200);
}

static void test_http_body_headers(void) {
    static const char *const bad[] = {
        "PUT /tree/f HTTP/1.1\r\nHost: x\r\nContent-Length: -1\r\n\r\n",
        "PUT /tree/f HTTP/1.1\r\nHost: x\r\nContent-Length: 5\r\nContent-Length: 6\r\n\r\n",
        "PUT /tree/f HTTP/1.1\r\nHost: x\r\nContent-Length: 5\r\nTransfer-Encoding: chunked\r\n\r\n",
        "PUT /tree/f HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: gzip\r\n\r\n",
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) CHECK(ask_raw(bad[i], strlen(bad[i])) == 400);
    CHECK(ask("OPTIONS", "/", "", "") == 200);
}

static void test_lock_token(void) {
    int st = ask("LOCK", "/tree/f", "If: (<script>alert(1)</script>)\r\n", "");
    CHECK(st == 200 || st == 201);
    const char *b = body();
    CHECK(strstr(b, "<script>") == NULL);
    CHECK(strstr(b, "&lt;script&gt;") == NULL);
    CHECK(strstr(b, "opaquelocktoken:henge-") != NULL);
    CHECK(strstr(reply, "Lock-Token: <opaquelocktoken:") != NULL);
    st = ask("LOCK", "/tree/f", "If: (<opaquelocktoken:henge-dead-beef>)\r\n", "");
    CHECK(st == 200 || st == 201);
    CHECK(strstr(body(), "henge-dead-beef") != NULL);
}

/* Guest opens many large downloads but never reads; blocked sends must become evictable. */
static void test_blocked_send_eviction(void) {
    enum { PLACES = 32, SZ = 128 * 1024 };
    put_big(at("in/big"), SZ);
    char req[160];
    snprintf(req, sizeof req, "GET /big HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
    int fds[PLACES];
    for (int i = 0; i < PLACES; i++) {
        fds[i] = dial();
        shrink_rcvbuf(fds[i]);
        CHECK(send_bytes(fds[i], req, strlen(req)) == 0);
    }
    usleep(300000);
    sleep(HV_SHARE_QUIET_SECONDS + 1);
    CHECK(ask("OPTIONS", "/", "", "") == 200);
    for (int i = 0; i < PLACES; i++)
        if (fds[i] >= 0) close(fds[i]);
    unlink(at("in/big"));
}

/* One byte every second on a huge PUT body; drip limits should free a slot. */
static void test_slow_drip(void) {
    enum { PLACES = 32 };
    int fds[PLACES];
    static const char head[] = "PUT /tree/slow HTTP/1.1\r\nHost: x\r\nContent-Length: 5000000\r\n\r\n";
    for (int i = 0; i < PLACES; i++) {
        fds[i] = dial();
        CHECK(send_bytes(fds[i], head, sizeof head - 1) == 0);
        CHECK(send_bytes(fds[i], "x", 1) == 0);
    }
    sleep(HV_SHARE_DRIP_SECONDS + 2);
    CHECK(ask("OPTIONS", "/", "", "") == 200);
    for (int i = 0; i < PLACES; i++)
        if (fds[i] >= 0) close(fds[i]);
}

static void clean_up(void) {
    char command[256];
#ifdef __APPLE__
    snprintf(command, sizeof command, "/usr/bin/chflags -R nouchg '%s'; /bin/rm -rf '%s'", base, base);
#else
    snprintf(command, sizeof command, "/bin/rm -rf '%s'", base);
#endif
    if (system(command) != 0) fprintf(stderr, "could not remove %s\n", base);
}

static void test_focus_endpoint(void) {
    uint64_t gen0 = 0, gen1 = 0, gen2 = 0, gen3 = 0;
    CHECK(ask("GET", "/.henge/focus", "", "") == 405);
    CHECK(strstr(reply, "Allow: PUT") != NULL);
    static const char chunked[] =
        "PUT /.henge/focus HTTP/1.1\r\nHost: 10.0.2.4\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
        "8\r\neditable\r\n0\r\n\r\n";
    CHECK(ask_raw(chunked, sizeof chunked - 1) == 400);
    CHECK(ask("PUT", "/.henge/focus", "", "") == 400);
    CHECK(ask("PUT", "/.henge/focus", "", "0123456789abcdefX") == 413);
    CHECK(ask("PUT", "/.henge/focus", "", "password123") == 400);
    CHECK(ask("PUT", "/.henge/focus", "", "editable\n") == 400);
    CHECK(ask("PUT", "/.henge/focus", "", "editable") == 204);
    CHECK(hv_share_text_focus(&gen0) == HV_SHARE_FOCUS_EDITABLE);
    CHECK(ask("PUT", "/.henge/focus", "", "refocus") == 204);
    CHECK(hv_share_text_focus(&gen1) == HV_SHARE_FOCUS_EDITABLE && gen1 > gen0);
    CHECK(ask("PUT", "/.henge/focus", "", "none") == 204);
    CHECK(hv_share_text_focus(&gen2) == HV_SHARE_FOCUS_NONE && gen2 > gen1);
    CHECK(ask("PUT", "/.henge/focus", "", "denied") == 204);
    CHECK(hv_share_text_focus(&gen3) == HV_SHARE_FOCUS_DENIED && gen3 > gen2);

    /* Missing Content-Length on PUT must be rejected with 400. */
    static const char no_cl[] = "PUT /.henge/focus HTTP/1.1\r\nHost: 10.0.2.4\r\nConnection: close\r\n\r\n";
    CHECK(ask_raw(no_cl, sizeof no_cl - 1) == 400);

    /* Burst beyond 10 updates/sec in the current window must trigger 429. */
    int saw_429 = 0;
    for (int i = 0; i < 16; i++) {
        int st = ask("PUT", "/.henge/focus", "", (i & 1) ? "none" : "editable");
        if (st == 429) {
            saw_429 = 1;
            break;
        }
        CHECK(st == 204);
    }
    CHECK(saw_429);
}

static void test_multimount(void) {
    mkdir(at("mnt_ro"), 0755);
    mkdir(at("mnt_rw"), 0755);
    mkdir(at("mnt_work"), 0755);
    put_file(at("mnt_ro/foo.txt"), "readonly-data");
    put_file(at("mnt_ro/regular"), "from-ro");

    /* Invalid mount prefixes, non-directory paths, and unknown flags are rejected. */
    CHECK(hv_share_mount(NULL, at("mnt_rw"), 0) == -1);
    CHECK(hv_share_mount("", at("mnt_rw"), 0) == -1);
    CHECK(hv_share_mount("/", at("mnt_rw"), 0) == -1);
    CHECK(hv_share_mount("MacApps", at("mnt_rw"), 0) == -1);
    CHECK(hv_share_mount("/a/", at("mnt_rw"), 0) == -1);
    CHECK(hv_share_mount("/a//b", at("mnt_rw"), 0) == -1);
    CHECK(hv_share_mount("/../x", at("mnt_rw"), 0) == -1);
    CHECK(hv_share_mount("/./x", at("mnt_rw"), 0) == -1);
    CHECK(hv_share_mount("/.henge", at("mnt_rw"), 0) == -1);
    CHECK(hv_share_mount("/.henge/sub", at("mnt_rw"), 0) == -1);
    CHECK(hv_share_mount("/.he", at("mnt_rw"), 0) == -1);
    CHECK(hv_share_mount("/a\\b", at("mnt_rw"), 0) == -1);
    CHECK(hv_share_mount("/a\x01b", at("mnt_rw"), 0) == -1);
    CHECK(hv_share_mount("/badfile", at("mnt_ro/foo.txt"), 0) == -1);
    CHECK(hv_share_mount("/badflag", at("mnt_rw"), 2u) == -1);

    CHECK(hv_share_mount("/Mac Apps", at("mnt_ro"), HV_SHARE_MOUNT_RDONLY) == 0);
    CHECK(hv_share_mount("/App Data", at("mnt_rw"), 0) == 0);
    CHECK(hv_share_mount("/Folders/Work", at("mnt_work"), 0) == 0);

    /* PROPFIND / lists virtual mount folders without duplicates. */
    mkdir(at("in/App Data"), 0755);
    CHECK(ask("PROPFIND", "/", "Depth: 1\r\n", "") == 207);
    CHECK(count(reply, "<D:href>/Mac%20Apps/</D:href>") == 1);
    CHECK(count(reply, "<D:href>/App%20Data/</D:href>") == 1);
    CHECK(count(reply, "<D:href>/Folders/</D:href>") == 1);
    rmdir(at("in/App Data"));

    /* PROPFIND /Folders synthesizes /Folders/<alias>. */
    CHECK(ask("PROPFIND", "/Folders", "Depth: 1\r\n", "") == 207);
    CHECK(strstr(reply, "<D:href>/Folders/Work/</D:href>") != NULL);
    CHECK(ask("PROPFIND", "/Folders/", "Depth: 0\r\n", "") == 207);
    CHECK(strstr(reply, "<D:href>/Folders/Work/</D:href>") == NULL);

    /* Virtual /Folders rejects mutations with 403. */
    CHECK(ask("PUT", "/Folders", "", "x") == 403);
    CHECK(ask("DELETE", "/Folders", "", "") == 403);
    CHECK(ask("MKCOL", "/Folders", "", "") == 403);
    CHECK(ask("PROPPATCH", "/Folders", "", "") == 403);
    CHECK(ask("LOCK", "/Folders", "", "") == 403);
    CHECK(ask_to("MOVE", "/Folders", "/Folders2") == 403);
    CHECK(ask_to("COPY", "/keep", "/Folders") == 403);

    /* RO mount allows GET and PROPFIND, rejects all mutations with 403. */
    CHECK(ask("GET", "/Mac%20Apps/foo.txt", "", "") == 200 && strcmp(body(), "readonly-data") == 0);
    CHECK(ask("PROPFIND", "/Mac%20Apps/foo.txt", "Depth: 0\r\n", "") == 207);
    CHECK(ask("PROPFIND", "/Mac%20Apps/", "Depth: 1\r\n", "") == 207 && strstr(reply, "<D:href>/Mac%20Apps/foo.txt</D:href>") != NULL);
    CHECK(ask("PUT", "/Mac%20Apps/new.txt", "", "nope") == 403);
    CHECK(ask("PUT", "/Mac%20Apps/foo.txt", "", "nope") == 403);
    CHECK(ask("PUT", "/Mac%20Apps", "", "nope") == 403);
    CHECK(ask("DELETE", "/Mac%20Apps/foo.txt", "", "") == 403);
    CHECK(ask("DELETE", "/Mac%20Apps", "", "") == 403);
    CHECK(ask("MKCOL", "/Mac%20Apps/sub", "", "") == 403);
    CHECK(ask("MKCOL", "/Mac%20Apps", "", "") == 403);
    CHECK(ask("PROPPATCH", "/Mac%20Apps/foo.txt", "", "") == 403);
    CHECK(ask("LOCK", "/Mac%20Apps/foo.txt", "", "") == 403);
    CHECK(ask_to("MOVE", "/Mac%20Apps/foo.txt", "/Mac%20Apps/bar.txt") == 403);
    CHECK(!is_there(at("mnt_ro/new.txt")) && holds(at("mnt_ro/foo.txt"), "readonly-data"));

    /* RW mounts allow PUT and GET. */
    CHECK(ask("PUT", "/App%20Data/bar.txt", "", "appdata") == 201);
    CHECK(ask("GET", "/App%20Data/bar.txt", "", "") == 200 && strcmp(body(), "appdata") == 0);
    CHECK(holds(at("mnt_rw/bar.txt"), "appdata"));
    CHECK(ask("PUT", "/Folders/Work/doc.txt", "", "workdoc") == 201);
    CHECK(ask("GET", "/Folders/Work/doc.txt", "", "") == 200 && strcmp(body(), "workdoc") == 0);
    CHECK(holds(at("mnt_work/doc.txt"), "workdoc"));

    /* Cross-mount MOVE is rejected; COPY into RO mount is rejected; COPY from RO to RW works. */
    CHECK(ask_to("MOVE", "/App%20Data/bar.txt", "/Mac%20Apps/bar.txt") == 403);
    CHECK(ask_to("MOVE", "/App%20Data/bar.txt", "/Folders/Work/bar.txt") == 403);
    CHECK(ask_to("MOVE", "/App%20Data/bar.txt", "/bar.txt") == 403);
    CHECK(ask_to("COPY", "/App%20Data/bar.txt", "/Mac%20Apps/bar.txt") == 403);
    CHECK(ask_to("COPY", "/Mac%20Apps/foo.txt", "/App%20Data/from_ro.txt") == 201);
    CHECK(holds(at("mnt_rw/from_ro.txt"), "readonly-data"));
    CHECK(holds(at("mnt_rw/bar.txt"), "appdata"));
    CHECK(!is_there(at("mnt_ro/bar.txt")) && !is_there(at("mnt_work/bar.txt")));

    /* Unmount removes the mount and subsequent requests return 404. */
    CHECK(hv_share_unmount("/Folders/Work") == 0);
    CHECK(hv_share_unmount("/Folders/Work") == -1);
    CHECK(ask("GET", "/Folders/Work/doc.txt", "", "") == 404);
    CHECK(ask("PROPFIND", "/Folders", "Depth: 1\r\n", "") == 404);
    CHECK(ask("PROPFIND", "/", "Depth: 1\r\n", "") == 207 && strstr(reply, "<D:href>/Folders/</D:href>") == NULL);

    hv_share_clear_mounts();
    CHECK(ask("GET", "/App%20Data/bar.txt", "", "") == 404);
    CHECK(ask("GET", "/Mac%20Apps/foo.txt", "", "") == 404);
}

static void test_range_bounds(void) {
    put_file(at("in/range.txt"), "0123456789");
    put_file(at("in/empty.txt"), "");
    CHECK(ask("GET", "/range.txt", "Range: bytes=10-5\r\n", "") == 416);
    CHECK(ask("GET", "/range.txt", "Range: bytes=abc\r\n", "") == 416);
    CHECK(ask("GET", "/range.txt", "Range: bytes=1-abc\r\n", "") == 416);
    CHECK(ask("GET", "/range.txt", "Range: bytes=0-1,2-3\r\n", "") == 416);
    CHECK(ask("GET", "/range.txt", "Range: bytes=-0\r\n", "") == 416);
    CHECK(ask("GET", "/range.txt", "Range: bytes=10-\r\n", "") == 416);
    CHECK(ask("GET", "/range.txt", "Range: bytes=0- 5\r\n", "") == 416);
    CHECK(ask("GET", "/range.txt", "Range: bytes=0-2\r\nRange: bytes=1-3\r\n", "") == 416);
    CHECK(ask("GET", "/empty.txt", "Range: bytes=0-0\r\n", "") == 416);
    CHECK(ask("GET", "/range.txt", "Range: bytes=2-5\r\n", "") == 206);
    CHECK(strstr(reply, "Content-Length: 4\r\n") != NULL);
    CHECK(strstr(reply, "Content-Range: bytes 2-5/10\r\n") != NULL);
    CHECK(strcmp(body(), "2345") == 0);
    CHECK(ask("GET", "/range.txt", "Range: bytes=-3\r\n", "") == 206 && strcmp(body(), "789") == 0);
}

static void test_clipboard_poll_cap(void) {
    /* Seed seq so we know what value to block on and then wake cleanly. */
    hv_share_set_clipboard("seed");
    CHECK(ask("GET", "/.henge/clipboard?since=0", "", "") == 200);
    unsigned long seq = 0;
    const char *xh = strcasestr(reply, "X-Henge-Seq:");
    CHECK(xh && sscanf(xh, "X-Henge-Seq: %lu", &seq) == 1);

    char req[256];
    int n = snprintf(req, sizeof req,
                     "GET /.henge/clipboard?since=%lu HTTP/1.1\r\nHost: 10.0.2.4\r\nConnection: close\r\n\r\n", seq);
    int p1 = dial(), p2 = dial();
    CHECK(send_bytes(p1, req, (size_t)n) == 0);
    CHECK(send_bytes(p2, req, (size_t)n) == 0);
    usleep(150000); /* let both enter clipboard_get() wait */

    /* 3rd and 4th concurrent polls are rejected immediately with 429 or 503. */
    int st3 = ask_raw(req, (size_t)n);
    int st4 = ask_raw(req, (size_t)n);
    CHECK(st3 == 429 || st3 == 503);
    CHECK(st4 == 429 || st4 == 503);

    /* Normal WebDAV GET continues working while polls are parked. */
    CHECK(ask("GET", "/tree/f", "", "") == 200 && strcmp(body(), "plain") == 0);

    /* Wake the 2 parked polls and confirm slots are released afterward. */
    hv_share_set_clipboard("wake");
    CHECK(read_reply(p1) == 200 && strcmp(body(), "wake") == 0);
    CHECK(read_reply(p2) == 200 && strcmp(body(), "wake") == 0);
    close(p1);
    close(p2);
    CHECK(ask("GET", "/.henge/clipboard?since=0", "", "") == 200 && strcmp(body(), "wake") == 0);
}

static void test_symlink_security_hardening(void) {
    /* PUT through both existing and dangling external symlink parents must return 403 (no 409 oracle). */
    symlink(at("out"), at("in/ext_parent"));
    symlink(at("out/does-not-exist"), at("in/ext_dangling_parent"));
    CHECK(ask("PUT", "/ext_parent/pwn", "", "x") == 403);
    CHECK(ask("PUT", "/ext_dangling_parent/pwn", "", "x") == 403);
    CHECK(!is_there(at("out/pwn")));

    /* Escaping, dangling-escaping, and absolute symlinks inside a copied folder must not be replicated. */
    mkdir(at("in/symtree"), 0755);
    mkdir(at("in/symtree/sub"), 0755);
    put_file(at("in/symtree/ok.txt"), "ok");
    symlink(at("in/real"), at("in/symtree/abs_dir"));
    symlink("../../out/secret", at("in/symtree/sub/rel_esc"));
    symlink("../../out/no-such-file", at("in/symtree/sub/rel_esc_dangling"));
    symlink("../../real", at("in/symtree/sub/rel_in_deep"));
    CHECK(ask_to("COPY", "/symtree", "/symtree_copy") == 201);
    CHECK(holds(at("in/symtree_copy/ok.txt"), "ok"));
    CHECK(!is_there(at("in/symtree_copy/abs_dir")));
    CHECK(!is_there(at("in/symtree_copy/sub/rel_esc")));
    CHECK(!is_there(at("in/symtree_copy/sub/rel_esc_dangling")));

    /* Shallower copy where a relative directory symlink would climb out of root must omit it. */
    CHECK(ask_to("COPY", "/symtree/sub", "/shallow_sub") == 201);
    CHECK(!is_there(at("in/shallow_sub/rel_in_deep")));

    /* Deleting a folder containing a symlink to an external directory must NOT delete external files. */
    mkdir(at("out_keep"), 0755);
    put_file(at("out_keep/precious"), "stay");
    mkdir(at("in/deltree"), 0755);
    symlink(at("out_keep"), at("in/deltree/link_out"));
    CHECK(ask("DELETE", "/deltree", "", "") == 204);
    CHECK(!is_there(at("in/deltree")));
    CHECK(holds(at("out_keep/precious"), "stay"));

    unlink(at("in/ext_parent"));
    unlink(at("in/ext_dangling_parent"));
}

int main(void) {
    alarm(420); /* hdiutil may take 60 seconds three times */
    signal(SIGPIPE, SIG_IGN);
    if (!mkdtemp(base)) {
        perror("mkdtemp");
        return 1;
    }
    snprintf(sock, sizeof sock, "%s/s", base);
    mkdir(at("in"), 0755);
    mkdir(at("out"), 0755);
    put_file(at("out/secret"), "outside");
    if (hv_share_start(at("in"), sock, NULL) != 0) {
        fprintf(stderr, "the server did not start\n");
        return 1;
    }
    test_links();
    test_move_copy();
    test_failed_copy();
    test_failed_copy_exfat();
    test_copies_at_once();
    test_listing();
    test_zero_byte();
    test_http_body_headers();
    test_lock_token();
    test_focus_endpoint();
    test_multimount();
    test_range_bounds();
    test_clipboard_poll_cap();
    test_symlink_security_hardening();
    test_clipboard_memory();
    test_connections();
    test_blocked_send_eviction();
    test_slow_drip();
    clean_up();
    printf("shared folder: %d failures\n", failures);
    return failures != 0;
}

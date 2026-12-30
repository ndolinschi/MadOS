/* The folder and clipboard a virtual Mac shares with the device it runs on.

   The folder is a small WebDAV server, because macOS has a WebDAV client built in, so it mounts like any
   network drive with nothing to install for that part. The network hands each connection the guest makes to
   10.0.2.4:80 to a Unix socket in the app's own storage: no TCP port is open, so other apps can't reach this.

   /.henge/ is not part of the folder. It has the clipboard, where the helper inside macOS (tools/henge-agent.m)
   waits for the device's clipboard and sends the guest's, and what it takes to install that helper.

   Requests reach only what is in the folder. A symbolic link in it works as long as it leads somewhere inside; one
   that leads out can be renamed or deleted, but not followed.

   Locks are accepted but not enforced: macOS only writes to a server that offers them, and there is one client. */
#include "share.h"
#include "share_apps.h"
#include "share_focus.h"
#include "share_windows.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#ifdef __APPLE__
#include <copyfile.h>
#include <removefile.h>
#else
#include "share_linux_stubs.h"
#endif
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define HEAD_MAX (32 * 1024)
#define SMALL_BODY_MAX (16 * 1024 * 1024) /* a clipboard, or a request's XML */
#define TEMP_PREFIX ".henge-put-"
#define LISTING_PIECE (256 * 1024) /* a longer listing goes out in chunks of this */
/* Folders within folders in one COPY, which a mounted folder does not use (macOS reads and writes instead). Each level
   holds two descriptors, of the 256 an app has. */
#define COPY_DEPTH 32

#ifndef O_NOFOLLOW_ANY
#define O_NOFOLLOW_ANY O_NOFOLLOW
#endif
#ifndef O_SEARCH
#define O_SEARCH (O_RDONLY | O_DIRECTORY)
#endif
#ifdef __APPLE__
#define ST_MTIME_SEC(st) ((st)->st_mtimespec.tv_sec)
#define ST_CRTIME_SEC(st) ((st)->st_birthtimespec.tv_sec)
#else
#include <sys/statfs.h>
#define ST_MTIME_SEC(st) ((st)->st_mtim.tv_sec)
#define ST_CRTIME_SEC(st) ((st)->st_ctim.tv_sec)
#endif

static void henge_rand_buf(void *buf, size_t len) {
#ifdef __APPLE__
    arc4random_buf(buf, len);
#else
    unsigned char *b = buf;
    for (size_t i = 0; i < len; i++) b[i] = (unsigned char)(rand() & 0xff);
#endif
}

static uint32_t henge_rand32(void) {
#ifdef __APPLE__
    return arc4random();
#else
    return (uint32_t)rand();
#endif
}

/* At once: well above what macOS uses, a few for the mounted folder and two for the helper. */
#define CONNS_MAX 32
/* With every place taken, a connection that has waited this long for the guest makes room for a new one. */
#ifndef HV_SHARE_QUIET_SECONDS
#define HV_SHARE_QUIET_SECONDS 60
#endif
#ifndef HV_SHARE_MAX_CONN_SECONDS
#define HV_SHARE_MAX_CONN_SECONDS (2 * 3600)
#endif
/* A connection that moves almost no data for this long is treated as a slowloris-style drip. */
#ifndef HV_SHARE_DRIP_SECONDS
#define HV_SHARE_DRIP_SECONDS 300
#endif
#ifndef HV_SHARE_DRIP_BYTES
#define HV_SHARE_DRIP_BYTES 4096
#endif
#ifndef HV_SHARE_AGENT_MAX_BYTES
#define HV_SHARE_AGENT_MAX_BYTES (8u * 1024u * 1024u)
#endif
#define BODY_LENGTH_MAX ((long long)1 << 40)
#define CHUNK_SIZE_MAX (4 << 20)

#define MOUNTS_MAX 32
#define CLIP_POLLS_MAX 2

typedef struct ShareMount {
    int used;
    char prefix[256];
    size_t prefix_len;
    char root[PATH_MAX];
    unsigned flags;
} ShareMount;

typedef struct MountRef {
    int id;             /* -1 = primary root, -2 = virtual /Folders, >= 0 = mounts[id] */
    const char *root;   /* resolved host dir, or NULL for id == -2 */
    const char *prefix; /* "/" or mounts[id].prefix or "/Folders" */
    int rdonly;
    char rel[PATH_MAX]; /* relative path under root, without leading/trailing slash */
} MountRef;

static char root[PATH_MAX];
static char agent_path[PATH_MAX];
static pthread_rwlock_t mounts_rwlock = PTHREAD_RWLOCK_INITIALIZER;
static ShareMount mounts[MOUNTS_MAX];
static _Atomic int active_clip_polls;

static int valid_mount_prefix(const char *prefix) {
    if (!prefix || prefix[0] != '/') return 0;
    size_t len = strlen(prefix);
    if (len < 2 || len >= sizeof(((ShareMount *)0)->prefix)) return 0;
    if (prefix[len - 1] == '/') return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)prefix[i];
        if (c < 0x20 || c == 0x7f || c == '\\') return 0;
    }
    for (const char *s = prefix; s; ) {
        const char *part = s + 1, *end = strchr(part, '/');
        size_t slen = end ? (size_t)(end - part) : strlen(part);
        if (slen == 0) return 0;
        if (slen == 1 && part[0] == '.') return 0;
        if (slen == 2 && part[0] == '.' && part[1] == '.') return 0;
        s = end;
    }
    if (strcmp(prefix, "/.henge") == 0 || strncmp(prefix, "/.henge/", 8) == 0 || strncmp("/.henge", prefix, len) == 0) return 0;
    return 1;
}

static int has_folders_child_locked(void) {
    for (int i = 0; i < MOUNTS_MAX; i++)
        if (mounts[i].used && strncmp(mounts[i].prefix, "/Folders/", 9) == 0) return 1;
    return 0;
}

/* Caller must hold mounts_rwlock (rdlock or wrlock). */
static int resolve_mount_locked(const char *path, MountRef *out) {
    size_t plen = strlen(path);
    while (plen > 1 && path[plen - 1] == '/') plen--;
    int best = -1;
    size_t best_len = 0;
    for (int i = 0; i < MOUNTS_MAX; i++) {
        if (!mounts[i].used) continue;
        size_t mlen = mounts[i].prefix_len;
        if (plen < mlen || mlen <= best_len) continue;
        if (memcmp(path, mounts[i].prefix, mlen) == 0 && (plen == mlen || path[mlen] == '/')) {
            best = i;
            best_len = mlen;
        }
    }
    if (best >= 0) {
        out->id = best;
        out->root = mounts[best].root;
        out->prefix = mounts[best].prefix;
        out->rdonly = (mounts[best].flags & HV_SHARE_MOUNT_RDONLY) != 0;
        if (plen == best_len) {
            out->rel[0] = 0;
        } else {
            size_t rlen = plen - best_len - 1;
            if (rlen >= sizeof out->rel) {
                errno = ENAMETOOLONG;
                return -1;
            }
            memcpy(out->rel, path + best_len + 1, rlen);
            out->rel[rlen] = 0;
        }
        return 0;
    }
    if (plen == 8 && memcmp(path, "/Folders", 8) == 0 && has_folders_child_locked()) {
        out->id = -2;
        out->root = NULL;
        out->prefix = "/Folders";
        out->rdonly = 1;
        out->rel[0] = 0;
        return 0;
    }
    out->id = -1;
    out->root = root;
    out->prefix = "/";
    out->rdonly = 0;
    if (plen <= 1) {
        out->rel[0] = 0;
    } else {
        size_t rlen = plen - 1;
        if (rlen >= sizeof out->rel) {
            errno = ENAMETOOLONG;
            return -1;
        }
        memcpy(out->rel, path + 1, rlen);
        out->rel[rlen] = 0;
    }
    return 0;
}

int hv_share_mount(const char *prefix, const char *host_dir, unsigned flags) {
    if (!valid_mount_prefix(prefix) || !host_dir || !*host_dir || (flags & ~HV_SHARE_MOUNT_RDONLY) != 0) {
        errno = EINVAL;
        return -1;
    }
    char resolved[PATH_MAX];
    if (!realpath(host_dir, resolved)) return -1;
    struct stat st;
    if (stat(resolved, &st) != 0 || !S_ISDIR(st.st_mode)) {
        if (stat(resolved, &st) == 0) errno = ENOTDIR;
        return -1;
    }
    size_t plen = strlen(prefix);
    pthread_rwlock_wrlock(&mounts_rwlock);
    int slot = -1;
    for (int i = 0; i < MOUNTS_MAX; i++) {
        if (mounts[i].used && strcmp(mounts[i].prefix, prefix) == 0) {
            slot = i;
            break;
        }
        if (slot < 0 && !mounts[i].used) slot = i;
    }
    if (slot < 0) {
        pthread_rwlock_unlock(&mounts_rwlock);
        errno = ENOSPC;
        return -1;
    }
    mounts[slot].used = 1;
    memcpy(mounts[slot].prefix, prefix, plen + 1);
    mounts[slot].prefix_len = plen;
    snprintf(mounts[slot].root, sizeof mounts[slot].root, "%s", resolved);
    mounts[slot].flags = flags & HV_SHARE_MOUNT_RDONLY;
    pthread_rwlock_unlock(&mounts_rwlock);
    return 0;
}

int hv_share_unmount(const char *prefix) {
    if (!prefix) {
        errno = EINVAL;
        return -1;
    }
    int found = -1;
    pthread_rwlock_wrlock(&mounts_rwlock);
    for (int i = 0; i < MOUNTS_MAX; i++) {
        if (mounts[i].used && strcmp(mounts[i].prefix, prefix) == 0) {
            memset(&mounts[i], 0, sizeof mounts[i]);
            found = 0;
            break;
        }
    }
    pthread_rwlock_unlock(&mounts_rwlock);
    if (found != 0) errno = ENOENT;
    return found;
}

void hv_share_clear_mounts(void) {
    pthread_rwlock_wrlock(&mounts_rwlock);
    memset(mounts, 0, sizeof mounts);
    pthread_rwlock_unlock(&mounts_rwlock);
}

/* ---- the clipboard ---- */

static pthread_mutex_t clip_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t clip_cond = PTHREAD_COND_INITIALIZER;
static char *device_clip; /* the device's, for the guest */
static unsigned long device_seq;
static char *guest_clip; /* the guest's, until the device takes it */
static time_t agent_seen;

/* Separate lock so guest focus updates never block on clipboard waiters. */
static pthread_mutex_t focus_mu = PTHREAD_MUTEX_INITIALIZER;
static HvShareFocusState focus_state = {.state = HV_SHARE_FOCUS_UNKNOWN};

static int64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

int hv_share_text_focus(uint64_t *generation) {
    pthread_mutex_lock(&focus_mu);
    int state = hv_share_focus_read(&focus_state, monotonic_ms(), generation);
    pthread_mutex_unlock(&focus_mu);
    return state;
}

static pthread_once_t win_once = PTHREAD_ONCE_INIT;
static HvShareWindowsState win_state;
static void win_init_once(void) { hv_share_win_init(&win_state); }
static HvShareWindowsState *win_bus(void) {
    pthread_once(&win_once, win_init_once);
    return &win_state;
}

size_t hv_share_windows_catalog(char *out, size_t cap, uint64_t *generation) {
    return hv_share_win_get_catalog(win_bus(), monotonic_ms(), out, cap, generation);
}

int hv_share_windows_frame(uint32_t win_id, uint8_t *out, size_t cap, uint32_t *w, uint32_t *h, uint64_t *seq) {
    return hv_share_win_get_frame(win_bus(), win_id, monotonic_ms(), out, cap, w, h, seq);
}

int hv_share_windows_enqueue(const char *json_cmd) {
    return hv_share_win_enqueue(win_bus(), json_cmd);
}

static _Atomic int win_cmd_waiting;

void hv_share_windows_set_watch(const uint32_t *ids, size_t count, uint32_t fps, uint32_t scale) {
    hv_share_win_set_watch(win_bus(), ids, count, fps, scale);
}

void hv_share_set_clipboard(const char *text) {
    pthread_mutex_lock(&clip_mu);
    free(device_clip);
    device_clip = strdup(text);
    device_seq++;
    pthread_cond_broadcast(&clip_cond);
    pthread_mutex_unlock(&clip_mu);
}

char *hv_share_take_clipboard(void) {
    pthread_mutex_lock(&clip_mu);
    char *text = guest_clip;
    guest_clip = NULL;
    pthread_mutex_unlock(&clip_mu);
    return text;
}

long hv_share_agent_seen(void) {
    pthread_mutex_lock(&clip_mu);
    long ago = agent_seen ? (long)(time(NULL) - agent_seen) : -1;
    pthread_mutex_unlock(&clip_mu);
    return ago;
}

/* ---- connections ---- */

typedef struct Conn {
    int fd;
    char buf[64 * 1024]; /* read ahead */
    size_t at, have;
    uint64_t opened_ns;
    _Atomic uint64_t waiting; /* uptime when blocked on the guest socket (send/recv), else 0 */
    _Atomic uint64_t bytes_moved;
    _Atomic int hold_eviction; /* clipboard long poll */
} Conn;

typedef struct Request {
    char method[16];
    char target[HEAD_MAX]; /* as sent, without the query */
    char path[PATH_MAX];   /* decoded */
    char query[128];
    char destination[PATH_MAX]; /* decoded path */
    char if_header[256];
    long long length;
    int length_set;
    int chunked, expect_continue, close, http10, overwrite, depth;
    long long range_from, range_to; /* -1: none */
    int range_set, range_invalid;
    long chunk_left;
    int body_done;
} Request;

static pthread_mutex_t conns_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t conns_cond = PTHREAD_COND_INITIALIZER; /* a place is free, or the clipboard body is done */
static Conn *conns[CONNS_MAX];
static Conn *clip_conn; /* the one sending a clipboard: a body kept in memory, so one at a time */

static uint64_t uptime_ns(void) {
#ifdef __APPLE__
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

static void conn_add_bytes(Conn *c, size_t bytes) {
    if (bytes) atomic_fetch_add(&c->bytes_moved, bytes);
}

/* Only connections blocked waiting on the guest are evicted (not during local disk work). */
static int conn_should_evict(const Conn *c, uint64_t now) {
    if (atomic_load(&c->hold_eviction)) return 0;
    uint64_t w = atomic_load(&c->waiting);
    if (!w) return 0;
    uint64_t blocked = now - w;
    if (blocked >= (uint64_t)HV_SHARE_QUIET_SECONDS * 1000000000ull) return 1;
    uint64_t moved = atomic_load(&c->bytes_moved);
    if (now - c->opened_ns >= (uint64_t)HV_SHARE_DRIP_SECONDS * 1000000000ull && moved < (uint64_t)HV_SHARE_DRIP_BYTES) return 1;
    if (now - c->opened_ns >= (uint64_t)HV_SHARE_MAX_CONN_SECONDS * 1000000000ull &&
        blocked >= (uint64_t)HV_SHARE_QUIET_SECONDS * 1000000000ull)
        return 1;
    return 0;
}

static int conn_place(Conn *c) {
    for (int i = 0; i < CONNS_MAX; i++)
        if (!conns[i]) {
            conns[i] = c;
            return 0;
        }
    return -1;
}

/* Gives a connection one of the places, or returns -1. */
static int conn_enter(Conn *c) {
    pthread_mutex_lock(&conns_mu);
    int rc = conn_place(c);
    if (rc != 0) {
        uint64_t now = uptime_ns();
        Conn *victim = NULL;
        uint64_t victim_idle = 0;
        for (int i = 0; i < CONNS_MAX; i++) {
            Conn *x = conns[i];
            if (!x || !conn_should_evict(x, now)) continue;
            uint64_t w = atomic_load(&x->waiting);
            uint64_t idle = w ? now - w : 0;
            if (!victim || idle > victim_idle) victim = x, victim_idle = idle;
        }
        if (victim) {
            shutdown(victim->fd, SHUT_RDWR);
            struct timespec second = {.tv_sec = 1};
            while ((rc = conn_place(c)) != 0 && pthread_cond_timedwait_relative_np(&conns_cond, &conns_mu, &second) == 0) {}
        }
    }
    pthread_mutex_unlock(&conns_mu);
    return rc;
}

static void conn_leave(Conn *c) {
    pthread_mutex_lock(&conns_mu);
    for (int i = 0; i < CONNS_MAX; i++)
        if (conns[i] == c) conns[i] = NULL;
    close(c->fd); /* under the lock: nobody shuts down a number that is someone else's by now */
    pthread_cond_broadcast(&conns_cond);
    pthread_mutex_unlock(&conns_mu);
}

/* The newest clipboard is the one that counts: one still arriving on another connection ends. */
static void clip_enter(Conn *c) {
    pthread_mutex_lock(&conns_mu);
    while (clip_conn) {
        shutdown(clip_conn->fd, SHUT_RDWR);
        pthread_cond_wait(&conns_cond, &conns_mu);
    }
    clip_conn = c;
    pthread_mutex_unlock(&conns_mu);
}

static void clip_leave(void) {
    pthread_mutex_lock(&conns_mu);
    clip_conn = NULL;
    pthread_cond_broadcast(&conns_cond);
    pthread_mutex_unlock(&conns_mu);
}

/* A growing string for XML. */
typedef struct Text {
    char *s;
    size_t len, cap;
    int failed; /* out of memory: what it has is not whole */
} Text;

static void add(Text *t, const char *s, size_t n) {
    if (t->failed) return;
    if (t->len + n + 1 > t->cap) {
        size_t cap = (t->len + n + 1) * 2;
        char *grown = realloc(t->s, cap);
        if (!grown) {
            t->failed = 1;
            return;
        }
        t->s = grown, t->cap = cap;
    }
    memcpy(t->s + t->len, s, n);
    t->len += n;
    t->s[t->len] = 0;
}

static void adds(Text *t, const char *s) { add(t, s, strlen(s)); }

static void addf(Text *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void addf(Text *t, const char *fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n > 0) add(t, line, (size_t)n < sizeof line ? (size_t)n : sizeof line - 1);
}

static void add_xml(Text *t, const char *s) {
    for (; *s; s++) {
        switch (*s) {
        case '&': adds(t, "&amp;"); break;
        case '<': adds(t, "&lt;"); break;
        case '>': adds(t, "&gt;"); break;
        case '"': adds(t, "&quot;"); break;
        default: add(t, s, 1);
        }
    }
}

static void add_url(Text *t, const char *s) {
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("-._~/", c)) add(t, s, 1);
        else addf(t, "%%%02X", c);
    }
}

static int parse_body_length(const char *v, long long *out) {
    if (!v) return -1;
    while (*v == ' ' || *v == '\t') v++;
    if (!*v) return -1;
    char *end = NULL;
    errno = 0;
    long long n = strtoll(v, &end, 10);
    if (errno || end == v) return -1;
    while (*end == ' ' || *end == '\t') end++;
    if (*end) return -1;
    if (n < 0 || n > BODY_LENGTH_MAX) return -1;
    *out = n;
    return 0;
}

static int parse_range_header(const char *v, long long *from, long long *to) {
    if (!v || strncasecmp(v, "bytes=", 6) != 0) return -1;
    const char *s = v + 6;
    if (*s == '-') {
        s++;
        if (*s < '0' || *s > '9') return -1;
        char *end = NULL;
        errno = 0;
        long long b = strtoll(s, &end, 10);
        if (errno || end == s || b <= 0) return -1;
        while (*end == ' ' || *end == '\t') end++;
        if (*end) return -1;
        *from = -1;
        *to = b;
        return 0;
    }
    if (*s < '0' || *s > '9') return -1;
    char *end = NULL;
    errno = 0;
    long long a = strtoll(s, &end, 10);
    if (errno || end == s || a < 0 || *end != '-') return -1;
    s = end + 1;
    if (*s == 0) {
        *from = a;
        *to = -1;
        return 0;
    }
    if (*s == ' ' || *s == '\t') {
        while (*s == ' ' || *s == '\t') s++;
        if (*s) return -1;
        *from = a;
        *to = -1;
        return 0;
    }
    if (*s < '0' || *s > '9') return -1;
    errno = 0;
    long long b = strtoll(s, &end, 10);
    if (errno || end == s || b < 0) return -1;
    while (*end == ' ' || *end == '\t') end++;
    if (*end || a > b) return -1;
    *from = a;
    *to = b;
    return 0;
}

static int te_chunked_only(const char *v) {
    while (*v == ' ' || *v == '\t') v++;
    if (strncasecmp(v, "chunked", 7) != 0) return 0;
    v += 7;
    while (*v == ' ' || *v == '\t') v++;
    return *v == 0;
}

static int lock_token_ok(const char *token) {
    if (!token || !*token) return 0;
    if (strncmp(token, "opaquelocktoken:", 16) != 0) return 0;
    if (strlen(token) >= 120) return 0;
    for (const unsigned char *p = (const unsigned char *)token; *p; p++) {
        if (*p < 0x20 || *p == 0x7f) return 0;
        if (strchr("<>&\"'\\", (char)*p)) return 0;
    }
    return 1;
}

static int send_all(Conn *c, const void *p, size_t n) {
    const char *at = p;
    while (n) {
        atomic_store(&c->waiting, uptime_ns());
        ssize_t w = send(c->fd, at, n, 0);
        int e = errno;
        atomic_store(&c->waiting, 0);
        if (w < 0 && e == EINTR) continue;
        if (w <= 0) return -1;
        conn_add_bytes(c, (size_t)w);
        at += w, n -= (size_t)w;
    }
    return 0;
}

static ssize_t conn_read(Conn *c, void *out, size_t n) {
    if (c->at < c->have) {
        size_t take = c->have - c->at < n ? c->have - c->at : n;
        memcpy(out, c->buf + c->at, take);
        c->at += take;
        conn_add_bytes(c, take);
        return (ssize_t)take;
    }
    for (;;) {
        atomic_store(&c->waiting, uptime_ns());
        ssize_t r = recv(c->fd, out, n, 0);
        int e = errno;
        atomic_store(&c->waiting, 0);
        if (r < 0 && e == EINTR) continue;
        if (r > 0) conn_add_bytes(c, (size_t)r);
        return r;
    }
}

/* A line of a chunked body's framing. */
static int conn_line(Conn *c, char *line, size_t cap) {
    size_t n = 0;
    while (n + 1 < cap) {
        char ch;
        if (conn_read(c, &ch, 1) != 1) return -1;
        if (ch == '\n') {
            if (n && line[n - 1] == '\r') n--;
            line[n] = 0;
            return 0;
        }
        line[n++] = ch;
    }
    return -1;
}

/* The next piece of the request's body: >0 bytes, 0 at its end, <0 if the connection broke. */
static ssize_t body_read(Conn *c, Request *r, void *out, size_t n) {
    if (r->body_done) return 0;
    if (r->chunked) {
        if (r->chunk_left == 0) {
            char line[64];
            if (conn_line(c, line, sizeof line) != 0) return -1;
            if (!line[0] && conn_line(c, line, sizeof line) != 0) return -1; /* the CRLF ending the last chunk */
            char *end = NULL;
            errno = 0;
            unsigned long long cs = strtoull(line, &end, 16);
            if (errno || end == line) return -1;
            while (*end == ' ' || *end == '\t') end++;
            if (*end == ';') {
                end++;
                while (*end == ' ' || *end == '\t') end++;
                if (*end) return -1;
            } else if (*end) return -1;
            if (cs > CHUNK_SIZE_MAX) return -1;
            r->chunk_left = (long long)cs;
            if (r->chunk_left == 0) {
                while (conn_line(c, line, sizeof line) == 0 && line[0]) {} /* trailers */
                r->body_done = 1;
                return 0;
            }
        }
        size_t take = (size_t)r->chunk_left < n ? (size_t)r->chunk_left : n;
        ssize_t got = conn_read(c, out, take);
        if (got <= 0) return -1;
        r->chunk_left -= got;
        return got;
    }
    if (r->length <= 0) {
        r->body_done = 1;
        return 0;
    }
    size_t take = (unsigned long long)r->length < n ? (size_t)r->length : n;
    ssize_t got = conn_read(c, out, take);
    if (got <= 0) return -1;
    r->length -= got;
    return got;
}

static void body_ready(Conn *c, Request *r) {
    if (r->expect_continue) {
        r->expect_continue = 0;
        static const char go[] = "HTTP/1.1 100 Continue\r\n\r\n";
        send_all(c, go, sizeof go - 1);
    }
}

/* Reads what is left of a body, so the connection can carry on. Returns -1 if it can't. */
static int body_discard(Conn *c, Request *r) {
    char junk[8192];
    body_ready(c, r);
    for (;;) {
        ssize_t got = body_read(c, r, junk, sizeof junk);
        if (got == 0) return 0;
        if (got < 0) return -1;
    }
}

static char *body_small(Conn *c, Request *r, size_t *len) {
    Text t = {0};
    char piece[16384];
    body_ready(c, r);
    for (;;) {
        ssize_t got = body_read(c, r, piece, sizeof piece);
        if (got < 0 || t.len + (size_t)got > SMALL_BODY_MAX) {
            free(t.s);
            return NULL;
        }
        if (got == 0) break;
        add(&t, piece, (size_t)got);
    }
    add(&t, "", 0);
    if (t.failed) {
        free(t.s);
        return NULL;
    }
    *len = t.len;
    return t.s;
}

static int respond(Conn *c, Request *r, int status, const char *reason, const char *headers, const char *body, size_t len) {
    char head[2048];
    int n = snprintf(head, sizeof head, "HTTP/1.1 %d %s\r\nServer: Henge\r\nContent-Length: %zu\r\n%s%s\r\n", status, reason, len,
                     headers ? headers : "", r->close ? "Connection: close\r\n" : "");
    if (send_all(c, head, (size_t)n) != 0) return -1;
    return (body && len && strcmp(r->method, "HEAD") != 0) ? send_all(c, body, len) : 0;
}

static int respond_empty(Conn *c, Request *r, int status, const char *reason) {
    return respond(c, r, status, reason, NULL, NULL, 0);
}

/* ---- paths ---- */

static int hex(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Percent-decodes a URL path, makes one name of each place ("//a" and "/./a" are "/a"), and refuses any path that
   could leave the folder. */
static int decode_path(const char *in, char *out, size_t cap) {
    size_t n = 0;
    for (const char *p = in; *p; p++) {
        int c = (unsigned char)*p;
        if (c == '%') {
            int a = hex(p[1]), b = a < 0 ? -1 : hex(p[2]);
            if (a < 0 || b < 0) return -1;
            c = a * 16 + b;
            p += 2;
            if (c == 0) return -1;
        }
        if (n + 1 >= cap) return -1;
        out[n++] = (char)c;
    }
    out[n] = 0;
    if (out[0] != '/') return -1;
    char *to = out;
    for (const char *s = out; s; ) {
        const char *part = s + 1, *end = strchr(part, '/');
        size_t len = end ? (size_t)(end - part) : strlen(part);
        if (len == 2 && part[0] == '.' && part[1] == '.') return -1;
        if (len && !(len == 1 && part[0] == '.')) {
            *to++ = '/';
            memmove(to, part, len);
            to += len;
            if (end && !end[1]) *to++ = '/'; /* a folder's trailing slash stays */
        }
        s = end;
    }
    if (to == out) *to++ = '/';
    *to = 0;
    return 0;
}

#define DIR_FLAGS (O_SEARCH | O_CLOEXEC)
#define WALK_DIR_FLAGS (O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)

static int real_under_root_path(const char *mroot, const char *real) {
    size_t n = strcmp(mroot, "/") == 0 ? 0 : strlen(mroot);
    return strncmp(real, mroot, n) == 0 && (real[n] == 0 || real[n] == '/');
}

/* Where a path (from mroot, without the leading slash) leads through its links, as a path without any: only if
   that is inside mroot. */
static int resolve_inside_root(const char *mroot, const char *rel, char *out, size_t cap) {
    char full[PATH_MAX], real[PATH_MAX];
    int wn = (rel && rel[0]) ? snprintf(full, sizeof full, "%s/%s", mroot, rel)
                             : snprintf(full, sizeof full, "%s", mroot);
    if (wn < 0 || wn >= (int)sizeof full) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (!realpath(full, real)) return -1;
    if (!real_under_root_path(mroot, real)) {
        errno = EACCES;
        return -1;
    }
    size_t n = strcmp(mroot, "/") == 0 ? 0 : strlen(mroot);
    const char *in = real[n] ? real + n + 1 : "";
    snprintf(out, cap, "%s", *in ? in : ".");
    return 0;
}

static int dirfd_path(int dirfd, char out[PATH_MAX]) {
#ifdef __APPLE__
    return fcntl(dirfd, F_GETPATH, out);
#else
    char fdpath[64];
    snprintf(fdpath, sizeof fdpath, "/proc/self/fd/%d", dirfd);
    ssize_t dn = readlink(fdpath, out, PATH_MAX - 1);
    if (dn < 0) return -1;
    out[dn] = 0;
    return 0;
#endif
}

/* Resolves a symlink relative to an open directory into real(3); returns 0 on success. */
static int symlink_real_target(int dirfd, const char *name, char *real) {
    char link[PATH_MAX];
    ssize_t n = readlinkat(dirfd, name, link, sizeof link - 1);
    if (n < 0) return -1;
    link[n] = 0;
    char dir[PATH_MAX], full[PATH_MAX];
    if (dirfd_path(dirfd, dir) != 0) return -1;
    if (link[0] == '/') {
        if (!realpath(link, real)) return -1;
    } else if (snprintf(full, sizeof full, "%s/%s", dir, link) >= (int)sizeof full) {
        return -1;
    } else if (!realpath(full, real)) {
        return -1;
    }
    return 0;
}

/* Verifies a relative symlink target does not lexically climb above mroot from dirfd. */
static int relative_path_stays_inside(const char *mroot, int dirfd, const char *rel_target) {
    if (!rel_target || !rel_target[0] || rel_target[0] == '/') return 0;
    char dir[PATH_MAX];
    if (dirfd_path(dirfd, dir) != 0 || !real_under_root_path(mroot, dir)) return 0;
    size_t n = strcmp(mroot, "/") == 0 ? 0 : strlen(mroot);
    int depth = 0;
    const char *p = dir + n;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        depth++;
        const char *end = strchr(p, '/');
        p = end ? end + 1 : "";
    }
    p = rel_target;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *end = strchr(p, '/');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len == 2 && p[0] == '.' && p[1] == '.') {
            if (depth == 0) return 0;
            depth--;
        } else if (!(len == 1 && p[0] == '.')) {
            depth++;
        }
        p = end ? end + 1 : "";
    }
    return 1;
}

/* Walks parent directory components one at a time with O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC.
   When follow_dir_links is set, symlinks resolving strictly inside mroot are re-walked from mroot without
   following symlinks; any symlink escaping mroot or dangling fails with EACCES to avoid existence oracles. */
static int open_dir_walk(const char *mroot, const char *dir_rel, int follow_dir_links) {
    if (!dir_rel || !dir_rel[0] || strcmp(dir_rel, ".") == 0)
        return open(mroot, WALK_DIR_FLAGS);
    char work[PATH_MAX];
    if (snprintf(work, sizeof work, "%s", dir_rel) >= (int)sizeof work) {
        errno = ENAMETOOLONG;
        return -1;
    }
    int max_restarts = follow_dir_links ? 8 : 0;
    for (int syms = 0; syms <= max_restarts; syms++) {
        int cur = open(mroot, WALK_DIR_FLAGS);
        if (cur < 0) return -1;
        const char *p = work;
        int restarted = 0;
        while (*p) {
            while (*p == '/') p++;
            if (!*p) break;
            const char *end = strchr(p, '/');
            size_t len = end ? (size_t)(end - p) : strlen(p);
            char seg[PATH_MAX];
            if (len >= sizeof seg) {
                close(cur);
                errno = ENAMETOOLONG;
                return -1;
            }
            memcpy(seg, p, len);
            seg[len] = 0;
            if (strcmp(seg, "..") == 0) {
                close(cur);
                errno = EACCES;
                return -1;
            }
            if (strcmp(seg, ".") == 0) {
                p = end ? end + 1 : "";
                continue;
            }
            int next = openat(cur, seg, WALK_DIR_FLAGS);
            if (next < 0) {
                int e = errno;
                struct stat st;
                if ((e == ELOOP || e == ENOTDIR || e == EMLINK) &&
                    fstatat(cur, seg, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(st.st_mode)) {
                    close(cur);
                    if (!follow_dir_links || syms >= max_restarts) {
                        errno = EACCES;
                        return -1;
                    }
                    size_t prefix_len = (size_t)(p + len - work);
                    char prefix[PATH_MAX], inside[PATH_MAX], next_work[PATH_MAX];
                    if (prefix_len >= sizeof prefix) {
                        errno = ENAMETOOLONG;
                        return -1;
                    }
                    memcpy(prefix, work, prefix_len);
                    prefix[prefix_len] = 0;
                    if (resolve_inside_root(mroot, prefix, inside, sizeof inside) != 0) {
                        errno = EACCES;
                        return -1;
                    }
                    const char *rest = end ? end + 1 : "";
                    const char *in = strcmp(inside, ".") == 0 ? "" : inside;
                    int wn;
                    if (in[0] && rest[0]) wn = snprintf(next_work, sizeof next_work, "%s/%s", in, rest);
                    else if (in[0]) wn = snprintf(next_work, sizeof next_work, "%s", in);
                    else wn = snprintf(next_work, sizeof next_work, "%s", rest);
                    if (wn < 0 || wn >= (int)sizeof next_work) {
                        errno = ENAMETOOLONG;
                        return -1;
                    }
                    memcpy(work, next_work, (size_t)wn + 1);
                    restarted = 1;
                    break;
                }
                close(cur);
                errno = e;
                return -1;
            }
            struct stat st;
            if (fstat(next, &st) != 0 || !S_ISDIR(st.st_mode)) {
                close(next);
                close(cur);
                errno = EACCES;
                return -1;
            }
            close(cur);
            cur = next;
            p = end ? end + 1 : "";
        }
        if (!restarted) return cur;
    }
    errno = EACCES;
    return -1;
}

/* A name in an open directory of a mount: what every change is made through. */
typedef struct Place {
    int dir;
    char name[PATH_MAX]; /* "." for the mount root itself */
} Place;

static int find_place_impl(const char *mroot, const char *rel_in, int follow, int follow_dir_links, Place *p) {
    char rel[PATH_MAX];
    snprintf(rel, sizeof rel, "%s", rel_in + (rel_in[0] == '/'));
    size_t n = strlen(rel);
    while (n && rel[n - 1] == '/') rel[--n] = 0;
    if (n == 0 || strcmp(rel, ".") == 0) {
        p->dir = open(mroot, WALK_DIR_FLAGS);
        if (p->dir < 0) return -1;
        strcpy(p->name, ".");
        return 0;
    }
    if (follow) {
        char inside[PATH_MAX];
        if (resolve_inside_root(mroot, rel, inside, sizeof inside) != 0) return -1;
        return find_place_impl(mroot, strcmp(inside, ".") == 0 ? "" : inside, 0, 0, p);
    }
    char *slash = strrchr(rel, '/');
    snprintf(p->name, sizeof p->name, "%s", slash ? slash + 1 : rel);
    const char *dir_rel = "";
    if (slash) {
        *slash = 0;
        dir_rel = rel;
    }
    p->dir = open_dir_walk(mroot, dir_rel, follow_dir_links);
    if (p->dir < 0) return -1;
    return 0;
}

/* 0 with the place, for close(p->dir), or -1 with errno. The name need not exist. With `follow`, a link there is
   replaced by what it leads to; without, the place is the link itself. */
static int find_place_in(const char *mroot, const char *rel, int follow, Place *p) {
    return find_place_impl(mroot, rel, follow, 1, p);
}

static int place_stat(const Place *p, struct stat *st) { return fstatat(p->dir, p->name, st, AT_SYMLINK_NOFOLLOW); }

/* A name no listing shows and no client knows. */
static void temp_name(char out[64]) {
    unsigned long long r[2];
    henge_rand_buf(r, sizeof r);
    snprintf(out, 64, TEMP_PREFIX "%016llx%016llx", r[0], r[1]);
}

/* Gives something put aside its name back, without replacing what has that name by now: then it stays beside it, under
   a name that listings show. */
static void put_back(int dir, const char *aside, const char *name) {
    struct stat st;
#ifdef __APPLE__
    if (renameatx_np(dir, aside, dir, name, RENAME_EXCL) == 0) return;
#else
    if (renameat(dir, aside, dir, name) == 0) return;
#endif
    /* exFAT and MS-DOS volumes can't rename that way. */
    if ((errno == ENOTSUP || errno == EINVAL) && fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) != 0 && errno == ENOENT &&
        renameat(dir, aside, dir, name) == 0)
        return;
    char beside[PATH_MAX + 32];
    uint32_t n = henge_rand32();
    snprintf(beside, sizeof beside, "%s.old-%08x", name, n);
    if (renameat(dir, aside, dir, beside) == 0) return;
    snprintf(beside, sizeof beside, "old-%08x", n); /* that was too long for a name */
    renameat(dir, aside, dir, beside);
}

/* Links are removed, not followed. A folder is first renamed to a temporary name, so nothing can be moved into it
   while it is emptied. */
static int remove_entry(int dir, const char *name) {
    struct stat st;
    if (fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) != 0) return -1;
    if (!S_ISDIR(st.st_mode)) return unlinkat(dir, name, 0);
    char temp[64];
    temp_name(temp);
    if (renameat(dir, name, dir, temp) != 0) return -1;
    if (removefileat(dir, temp, NULL, REMOVEFILE_RECURSIVE) == 0) return 0;
    int e = errno;
    put_back(dir, temp, name); /* what is left of it */
    errno = e;
    return -1;
}

static int same_file(const struct stat *a, const struct stat *b) { return a->st_dev == b->st_dev && a->st_ino == b->st_ino; }

/* Is the open directory `dir` the folder `top`, or somewhere below it? */
static int is_below(int dir, const char *mroot, const struct stat *top) {
    struct stat st, base = {0}, last = {0};
    int fd = openat(dir, ".", DIR_FLAGS), below = 0;
    if (mroot && stat(mroot, &base) != 0) base = (struct stat){0};
    while (fd >= 0 && fstat(fd, &st) == 0) {
        if ((below = same_file(&st, top)) || (mroot && same_file(&st, &base)) || same_file(&st, &last)) break;
        last = st;
        int up = openat(fd, "..", DIR_FLAGS);
        close(fd);
        fd = up;
    }
    if (fd >= 0) close(fd);
    return below;
}

/* The file a link in a folder being copied leads to, open, if it is inside src_root; or -1. */
static __attribute__((noinline)) int open_linked_file(const char *src_root, int dir, const char *name) {
    char at[PATH_MAX], rel[PATH_MAX];
    if (dirfd_path(dir, at) != 0) return -1;
    size_t n = strcmp(src_root, "/") == 0 ? 0 : strlen(src_root);
    if (strncmp(at, src_root, n) != 0 || (at[n] && at[n] != '/')) return -1;
    if (snprintf(rel, sizeof rel, "%s%s%s", at[n] ? at + n + 1 : "", at[n] && at[n + 1] ? "/" : "", name) >= (int)sizeof rel)
        return -1;
    Place p;
    struct stat st;
    if (find_place_in(src_root, rel, 1, &p) != 0) return -1;
    int fd = place_stat(&p, &st) == 0 && S_ISREG(st.st_mode) ? openat(p.dir, p.name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC) : -1;
    close(p.dir);
    return fd;
}

static int copy_file(int from, int dir, const char *name) {
    int to = openat(dir, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (to < 0) return -1;
    int rc = fcopyfile(from, to, NULL, COPYFILE_ALL), e = errno;
    close(to);
    errno = e;
    return rc;
}

static __attribute__((noinline)) int copy_link(const char *src_root, const char *dst_root, int from, const char *name, int dir,
                                               const char *new_name) {
    char target[PATH_MAX], real[PATH_MAX];
    ssize_t n = readlinkat(from, name, target, sizeof target - 1);
    if (n < 0) return -1;
    target[n] = 0;
    if (target[0] == '/' || strcmp(src_root, dst_root) != 0 ||
        !relative_path_stays_inside(src_root, from, target) ||
        !relative_path_stays_inside(dst_root, dir, target) ||
        symlink_real_target(from, name, real) != 0 || !real_under_root_path(src_root, real)) {
        errno = EACCES;
        return -1;
    }
    return symlinkat(target, dir, new_name);
}

/* Copies through open directories, never through a path. A link to a file inside src_root becomes a copy of the
   file; absolute, cross-mount, or escaping symlinks are omitted on recursive copy and rejected at depth 0.
   The helpers above keep their path buffers off this one's stack, which is COPY_DEPTH deep.
   EEXIST means that new_name itself was taken. */
static int copy_entry(const char *src_root, const char *dst_root, int from, const char *name, int dir, const char *new_name, int depth) {
    struct stat st;
    if (fstatat(from, name, &st, AT_SYMLINK_NOFOLLOW) != 0) return -1;
    int rc, e;
    if (S_ISREG(st.st_mode) || S_ISLNK(st.st_mode)) {
        int fd = S_ISLNK(st.st_mode) ? open_linked_file(src_root, from, name) : openat(from, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) {
            if (S_ISLNK(st.st_mode)) {
                int lr = copy_link(src_root, dst_root, from, name, dir, new_name);
                return lr == 0 ? 0 : (errno == EACCES && depth > 0 ? 0 : -1);
            }
            return -1;
        }
        rc = copy_file(fd, dir, new_name), e = errno;
        close(fd);
        errno = e;
        return rc;
    }
    if (!S_ISDIR(st.st_mode)) { /* a pipe or a socket: nothing to copy */
        errno = ENOTSUP;
        return depth ? 0 : -1;
    }
    if (depth >= COPY_DEPTH) {
        errno = ENAMETOOLONG;
        return -1;
    }
    int in = openat(from, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (in < 0) return -1;
    DIR *d = fdopendir(in);
    if (!d) {
        e = errno;
        close(in);
        errno = e;
        return -1;
    }
    rc = mkdirat(dir, new_name, 0700);
    int out = rc == 0 ? openat(dir, new_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
    if (out < 0) rc = -1;
    while (rc == 0) {
        errno = 0;
        struct dirent *entry = readdir(d);
        if (!entry) {
            if (errno) rc = -1;
            break;
        }
        if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0)
            rc = copy_entry(src_root, dst_root, in, entry->d_name, out, entry->d_name, depth + 1);
    }
    if (rc == 0) rc = fcopyfile(in, out, NULL, COPYFILE_METADATA);
    e = errno == EEXIST && out >= 0 ? EBUSY : errno;
    if (out >= 0) close(out);
    closedir(d);
    errno = e;
    return rc;
}

/* ---- the folder ---- */

static void init_synth_dir_stat(struct stat *st, int rdonly) {
    memset(st, 0, sizeof *st);
    st->st_mode = S_IFDIR | (rdonly ? 0555 : 0755);
    time_t now = time(NULL);
    ST_MTIME_SEC(st) = now;
    ST_CRTIME_SEC(st) = now;
}

static void path_displayname(const char *path, char *out, size_t cap) {
    if (strcmp(path, "/") == 0) {
        snprintf(out, cap, "Henge");
        return;
    }
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/') len--;
    const char *slash = path;
    for (size_t i = 0; i < len; i++)
        if (path[i] == '/') slash = path + i;
    size_t n = (size_t)(path + len - (slash + 1));
    if (n >= cap) n = cap - 1;
    memcpy(out, slash + 1, n);
    out[n] = 0;
}

static void add_entry(Text *t, const char *url_path, const char *name, const struct stat *st, const char *quota_root) {
    int dir = S_ISDIR(st->st_mode);
    char modified[64], created[64];
    struct tm tm;
    gmtime_r(&ST_MTIME_SEC(st), &tm);
    strftime(modified, sizeof modified, "%a, %d %b %Y %H:%M:%S GMT", &tm);
    gmtime_r(&ST_CRTIME_SEC(st), &tm);
    strftime(created, sizeof created, "%Y-%m-%dT%H:%M:%SZ", &tm);
    adds(t, "<D:response><D:href>");
    add_url(t, url_path);
    if (dir && url_path[strlen(url_path) - 1] != '/') adds(t, "/");
    adds(t, "</D:href><D:propstat><D:prop><D:displayname>");
    add_xml(t, name);
    addf(t, "</D:displayname><D:getlastmodified>%s</D:getlastmodified><D:creationdate>%s</D:creationdate>", modified, created);
    if (dir) {
        adds(t, "<D:resourcetype><D:collection/></D:resourcetype>");
    } else {
        addf(t, "<D:resourcetype/><D:getcontentlength>%lld</D:getcontentlength><D:getcontenttype>application/octet-stream</D:getcontenttype>"
                "<D:getetag>\"%llx-%llx\"</D:getetag>",
             (long long)st->st_size, (unsigned long long)st->st_size, (unsigned long long)ST_MTIME_SEC(st));
    }
    adds(t, "<D:supportedlock><D:lockentry><D:lockscope><D:exclusive/></D:lockscope><D:locktype><D:write/></D:locktype></D:lockentry></D:supportedlock>"
            "<D:lockdiscovery/>");
    if (quota_root) {
        struct statfs fs;
        if (statfs(quota_root, &fs) == 0) {
            addf(t, "<D:quota-available-bytes>%llu</D:quota-available-bytes><D:quota-used-bytes>%llu</D:quota-used-bytes>",
                 (unsigned long long)fs.f_bavail * fs.f_bsize, (unsigned long long)(fs.f_blocks - fs.f_bfree) * fs.f_bsize);
        }
    }
    adds(t, "</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>");
}

/* Sends what there is of a long listing, so that memory does not grow with the folder. */
static int listing_send(Conn *c, Request *r, Text *t, int *started) {
    char line[256];
    if (t->failed) return -1;
    if (!*started) {
        if (r->http10) r->close = 1; /* it has no chunks: the listing ends where the connection does */
        int n = snprintf(line, sizeof line, "HTTP/1.1 207 Multi-Status\r\nServer: Henge\r\nContent-Type: application/xml; charset=utf-8\r\n%s%s\r\n",
                         r->http10 ? "" : "Transfer-Encoding: chunked\r\n", r->close ? "Connection: close\r\n" : "");
        if (send_all(c, line, (size_t)n) != 0) return -1;
        *started = 1;
    }
    int n = snprintf(line, sizeof line, "%zx\r\n", t->len);
    if ((!r->http10 && send_all(c, line, (size_t)n) != 0) || send_all(c, t->s, t->len) != 0 || (!r->http10 && send_all(c, "\r\n", 2) != 0)) return -1;
    t->len = 0;
    return 0;
}

/* Collects unique first path segments under base_prefix (e.g. "/" or "/Folders/"). Caller holds mounts_rwlock. */
static int collect_virtual_children_locked(const char *base_prefix, char names[MOUNTS_MAX][256], int exact_idx[MOUNTS_MAX]) {
    size_t blen = strlen(base_prefix);
    int n = 0;
    for (int i = 0; i < MOUNTS_MAX; i++) {
        if (!mounts[i].used || strncmp(mounts[i].prefix, base_prefix, blen) != 0) continue;
        const char *seg = mounts[i].prefix + blen;
        const char *slash = strchr(seg, '/');
        size_t slen = slash ? (size_t)(slash - seg) : strlen(seg);
        if (!slen || slen >= 256) continue;
        int found = -1;
        for (int k = 0; k < n; k++) {
            if (strlen(names[k]) == slen && memcmp(names[k], seg, slen) == 0) {
                found = k;
                break;
            }
        }
        if (found < 0) {
            memcpy(names[n], seg, slen);
            names[n][slen] = 0;
            exact_idx[n] = slash ? -1 : i;
            n++;
        } else if (!slash) {
            exact_idx[found] = i;
        }
    }
    return n;
}

static int propfind_finish(Conn *c, Request *r, Text *t, int started, int rc) {
    adds(t, "</D:multistatus>");
    if (t->failed) rc = -1;
    if (rc == 0 && started) {
        rc = listing_send(c, r, t, &started);
        if (rc == 0 && !r->http10) rc = send_all(c, "0\r\n\r\n", 5);
    } else if (rc == 0) {
        rc = respond(c, r, 207, "Multi-Status", "Content-Type: application/xml; charset=utf-8\r\n", t->s, t->len);
    }
    free(t->s);
    return rc;
}

static int do_propfind_folders(Conn *c, Request *r) {
    Text t = {0};
    int started = 0, rc = 0;
    struct stat st;
    init_synth_dir_stat(&st, 1);
    adds(&t, "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:multistatus xmlns:D=\"DAV:\">");
    add_entry(&t, r->path, "Folders", &st, NULL);
    if (r->depth != 0) {
        char names[MOUNTS_MAX][256];
        int exact_idx[MOUNTS_MAX];
        int nvirt = collect_virtual_children_locked("/Folders/", names, exact_idx);
        for (int k = 0; rc == 0 && k < nvirt; k++) {
            char url[PATH_MAX];
            struct stat cs;
            if (snprintf(url, sizeof url, "/Folders/%s", names[k]) >= (int)sizeof url) continue;
            if (exact_idx[k] >= 0 && stat(mounts[exact_idx[k]].root, &cs) == 0 && S_ISDIR(cs.st_mode)) {
                /* use real directory timestamps */
            } else {
                init_synth_dir_stat(&cs, exact_idx[k] >= 0 ? (mounts[exact_idx[k]].flags & HV_SHARE_MOUNT_RDONLY) != 0 : 1);
            }
            add_entry(&t, url, names[k], &cs, NULL);
            if (t.len >= LISTING_PIECE) rc = listing_send(c, r, &t, &started);
        }
    }
    return propfind_finish(c, r, &t, started, rc);
}

static int do_propfind(Conn *c, Request *r) {
    if (body_discard(c, r) != 0) return -1;
    MountRef m;
    if (resolve_mount_locked(r->path, &m) != 0) return respond_empty(c, r, 404, "Not Found");
    if (m.id == -2) return do_propfind_folders(c, r);
    Place p;
    struct stat st;
    if (find_place_in(m.root, m.rel, 1, &p) != 0) return respond_empty(c, r, 404, "Not Found");
    if (place_stat(&p, &st) != 0 || S_ISLNK(st.st_mode)) {
        close(p.dir);
        return respond_empty(c, r, 404, "Not Found");
    }
    int fd = S_ISDIR(st.st_mode) && r->depth != 0 ? openat(p.dir, p.name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
    close(p.dir);
    Text t = {0};
    int started = 0, rc = 0;
    adds(&t, "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:multistatus xmlns:D=\"DAV:\">");
    int is_root = strcmp(r->path, "/") == 0;
    char dname[256];
    path_displayname(r->path, dname, sizeof dname);
    add_entry(&t, r->path, dname, &st, is_root && m.id == -1 ? m.root : NULL);
    char virt_names[MOUNTS_MAX][256];
    int virt_idx[MOUNTS_MAX];
    int virt_seen[MOUNTS_MAX] = {0};
    int nvirt = (is_root && r->depth != 0 && S_ISDIR(st.st_mode)) ? collect_virtual_children_locked("/", virt_names, virt_idx) : 0;
    if (fd >= 0) {
        DIR *d = fdopendir(fd);
        struct dirent *e;
        while (rc == 0 && d && (e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || !strncmp(e->d_name, TEMP_PREFIX, strlen(TEMP_PREFIX))) continue;
            char url[PATH_MAX];
            struct stat cs;
            if (snprintf(url, sizeof url, "%s%s%s", r->path, r->path[strlen(r->path) - 1] == '/' ? "" : "/", e->d_name) >= (int)sizeof url) continue;
            if (fstatat(fd, e->d_name, &cs, AT_SYMLINK_NOFOLLOW) != 0 || !(S_ISREG(cs.st_mode) || S_ISDIR(cs.st_mode))) continue; /* no links */
            for (int k = 0; k < nvirt; k++)
                if (strcmp(virt_names[k], e->d_name) == 0) virt_seen[k] = 1;
            add_entry(&t, url, e->d_name, &cs, NULL);
            if (t.len >= LISTING_PIECE) rc = listing_send(c, r, &t, &started);
        }
        if (d) closedir(d);
        else close(fd);
    }
    for (int k = 0; rc == 0 && k < nvirt; k++) {
        if (virt_seen[k]) continue;
        char url[PATH_MAX];
        struct stat cs;
        if (snprintf(url, sizeof url, "/%s", virt_names[k]) >= (int)sizeof url) continue;
        if (virt_idx[k] >= 0 && stat(mounts[virt_idx[k]].root, &cs) == 0 && S_ISDIR(cs.st_mode)) {
            /* use real directory timestamps */
        } else {
            init_synth_dir_stat(&cs, virt_idx[k] >= 0 ? (mounts[virt_idx[k]].flags & HV_SHARE_MOUNT_RDONLY) != 0 : 1);
        }
        add_entry(&t, url, virt_names[k], &cs, NULL);
        if (t.len >= LISTING_PIECE) rc = listing_send(c, r, &t, &started);
    }
    return propfind_finish(c, r, &t, started, rc);
}

static int do_proppatch(Conn *c, Request *r) {
    if (body_discard(c, r) != 0) return -1;
    MountRef m;
    if (resolve_mount_locked(r->path, &m) != 0 || m.rdonly || m.id == -2) return respond_empty(c, r, 403, "Forbidden");
    Text t = {0};
    adds(&t, "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:multistatus xmlns:D=\"DAV:\"><D:response><D:href>");
    add_url(&t, r->path);
    adds(&t, "</D:href><D:propstat><D:prop/><D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response></D:multistatus>");
    int rc = respond(c, r, 207, "Multi-Status", "Content-Type: application/xml; charset=utf-8\r\n", t.s, t.len);
    free(t.s);
    return rc;
}

static int do_get(Conn *c, Request *r) {
    if (body_discard(c, r) != 0) return -1;
    MountRef m;
    if (resolve_mount_locked(r->path, &m) != 0) return respond_empty(c, r, 404, "Not Found");
    if (m.id == -2) return respond_empty(c, r, 405, "Method Not Allowed");
    Place p;
    struct stat st;
    if (find_place_in(m.root, m.rel, 1, &p) != 0) return respond_empty(c, r, 404, "Not Found");
    int fd = openat(p.dir, p.name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    close(p.dir);
    if (fd < 0 || fstat(fd, &st) != 0) {
        if (fd >= 0) close(fd);
        return respond_empty(c, r, 404, "Not Found");
    }
    if (S_ISDIR(st.st_mode)) {
        close(fd);
        return respond_empty(c, r, 405, "Method Not Allowed");
    }
    long long from = 0, to = st.st_size - 1;
    int partial = 0;
    if (r->range_invalid) {
        close(fd);
        char h[80];
        snprintf(h, sizeof h, "Content-Range: bytes */%lld\r\n", (long long)st.st_size);
        return respond(c, r, 416, "Range Not Satisfiable", h, NULL, 0);
    }
    if (r->range_from >= 0 || r->range_to >= 0) {
        if (st.st_size <= 0) {
            close(fd);
            return respond(c, r, 416, "Range Not Satisfiable", "Content-Range: bytes */0\r\n", NULL, 0);
        }
        if (r->range_from < 0) { /* the last N bytes */
            if (r->range_to <= 0) {
                close(fd);
                char h[80];
                snprintf(h, sizeof h, "Content-Range: bytes */%lld\r\n", (long long)st.st_size);
                return respond(c, r, 416, "Range Not Satisfiable", h, NULL, 0);
            }
            from = st.st_size > r->range_to ? st.st_size - r->range_to : 0;
            to = st.st_size - 1;
        } else {
            from = r->range_from;
            to = (r->range_to >= 0 && r->range_to < st.st_size) ? r->range_to : st.st_size - 1;
        }
        if (from >= st.st_size || from > to) {
            close(fd);
            char h[80];
            snprintf(h, sizeof h, "Content-Range: bytes */%lld\r\n", (long long)st.st_size);
            return respond(c, r, 416, "Range Not Satisfiable", h, NULL, 0);
        }
        partial = 1;
    }
    long long len = st.st_size ? to - from + 1 : 0;
    char modified[64];
    struct tm tm;
    gmtime_r(&ST_MTIME_SEC(&st), &tm);
    strftime(modified, sizeof modified, "%a, %d %b %Y %H:%M:%S GMT", &tm);
    char head[1024];
    int n = snprintf(head, sizeof head,
                     "HTTP/1.1 %s\r\nServer: Henge\r\nContent-Length: %lld\r\nContent-Type: application/octet-stream\r\nAccept-Ranges: bytes\r\n"
                     "Last-Modified: %s\r\nETag: \"%llx-%llx\"\r\n",
                     partial ? "206 Partial Content" : "200 OK", len, modified, (unsigned long long)st.st_size,
                     (unsigned long long)ST_MTIME_SEC(&st));
    if (partial) n += snprintf(head + n, sizeof head - (size_t)n, "Content-Range: bytes %lld-%lld/%lld\r\n", from, to, (long long)st.st_size);
    n += snprintf(head + n, sizeof head - (size_t)n, "%s\r\n", r->close ? "Connection: close\r\n" : "");
    int rc = send_all(c, head, (size_t)n);
    if (rc == 0 && strcmp(r->method, "HEAD") != 0) {
        static const size_t piece = 256 * 1024;
        char *buf = malloc(piece);
        if (!buf) rc = -1;
        long long at = from, left = len;
        while (rc == 0 && left > 0) {
            ssize_t got = pread(fd, buf, (size_t)left < piece ? (size_t)left : piece, at);
            if (got <= 0) rc = -1;
            else {
                rc = send_all(c, buf, (size_t)got);
                at += got, left -= got;
            }
        }
        free(buf);
    }
    close(fd);
    return rc;
}

/* Into a temporary file beside it, then renamed, so a transfer cut short leaves the old file alone. */
static int do_put(Conn *c, Request *r) {
    MountRef m;
    if (resolve_mount_locked(r->path, &m) != 0 || m.rdonly || m.id == -2) {
        if (body_discard(c, r) != 0) return -1;
        return respond_empty(c, r, 403, "Forbidden");
    }
    if (m.rel[0] == 0) {
        if (body_discard(c, r) != 0) return -1;
        return respond_empty(c, r, 405, "Method Not Allowed");
    }
    Place p;
    char temp[64];
    struct stat st;
    if (find_place_in(m.root, m.rel, 0, &p) != 0) {
        int gone = errno == ENOENT;
        if (body_discard(c, r) != 0) return -1;
        return gone ? respond_empty(c, r, 409, "Conflict") : respond_empty(c, r, 403, "Forbidden");
    }
    int existed = place_stat(&p, &st) == 0;
    /* A link is replaced, unless it is to a folder: only that much is asked about where it leads. */
    if (existed && (S_ISDIR(st.st_mode) || (S_ISLNK(st.st_mode) && fstatat(p.dir, p.name, &st, 0) == 0 && S_ISDIR(st.st_mode)))) {
        close(p.dir);
        if (body_discard(c, r) != 0) return -1;
        return respond_empty(c, r, 405, "Method Not Allowed");
    }
    static const size_t piece = 256 * 1024;
    char *buf = malloc(piece);
    temp_name(temp);
    int fd = buf ? openat(p.dir, temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600) : -1;
    if (fd < 0) {
        free(buf);
        close(p.dir);
        if (body_discard(c, r) != 0) return -1;
        return respond_empty(c, r, 507, "Insufficient Storage");
    }
    fchmod(fd, 0644);
    body_ready(c, r);
    int full = 0;
    for (;;) {
        ssize_t got = body_read(c, r, buf, piece);
        if (got < 0) { /* the client went away: no response to give */
            close(fd);
            unlinkat(p.dir, temp, 0);
            close(p.dir);
            free(buf);
            return -1;
        }
        if (got == 0) break;
        if (!full) {
            for (ssize_t done = 0; done < got;) {
                ssize_t w = write(fd, buf + done, (size_t)(got - done));
                if (w < 0 && errno == EINTR) continue;
                if (w <= 0) {
                    full = 1;
                    break;
                }
                done += w;
            }
        }
    }
    free(buf);
    close(fd);
    if (!full && renameat(p.dir, temp, p.dir, p.name) != 0) full = 1;
    if (full) unlinkat(p.dir, temp, 0);
    close(p.dir);
    if (full) {
        return respond_empty(c, r, 507, "Insufficient Storage");
    }
    return existed ? respond_empty(c, r, 204, "No Content") : respond_empty(c, r, 201, "Created");
}

static int do_delete(Conn *c, Request *r) {
    if (body_discard(c, r) != 0) return -1;
    MountRef m;
    if (resolve_mount_locked(r->path, &m) != 0 || m.rdonly || m.id == -2 || m.rel[0] == 0)
        return respond_empty(c, r, 403, "Forbidden");
    Place p;
    int rc = find_place_in(m.root, m.rel, 0, &p), e = errno;
    if (rc == 0) {
        rc = remove_entry(p.dir, p.name), e = errno;
        close(p.dir);
    }
    if (rc != 0) return e == ENOENT ? respond_empty(c, r, 404, "Not Found") : respond_empty(c, r, 403, "Forbidden");
    return respond_empty(c, r, 204, "No Content");
}

static int do_mkcol(Conn *c, Request *r) {
    if (body_discard(c, r) != 0) return -1;
    MountRef m;
    if (resolve_mount_locked(r->path, &m) != 0 || m.rdonly || m.id == -2)
        return respond_empty(c, r, 403, "Forbidden");
    Place p;
    int rc, e;
    if (strcmp(r->path, "/") == 0) {
        rc = mkdir(m.root, 0755), e = errno; /* back, if the person deleted it */
    } else if (m.rel[0] == 0) {
        return respond_empty(c, r, 405, "Method Not Allowed");
    } else if ((rc = find_place_in(m.root, m.rel, 0, &p)) != 0) {
        e = errno;
    } else {
        rc = mkdirat(p.dir, p.name, 0755), e = errno;
        close(p.dir);
    }
    if (rc == 0) return respond_empty(c, r, 201, "Created");
    if (e == EEXIST) return respond_empty(c, r, 405, "Method Not Allowed");
    if (e == ENOENT) return respond_empty(c, r, 409, "Conflict");
    return respond_empty(c, r, 403, "Forbidden");
}

/* Returns the response's status. What was at `to` is put aside first and removed only once the new one is there. */
static int move_copy(const char *src_root, const char *dst_root, const char *below_root, const Place *from, const Place *to, int move,
                     int overwrite) {
    struct stat a, b;
    if (place_stat(from, &a) != 0) return 404;
    int existed = place_stat(to, &b) == 0;
    if (existed && !overwrite) return 412;
    if (S_ISDIR(a.st_mode) && is_below(to->dir, below_root, &a)) return 403;
    if (existed && S_ISDIR(b.st_mode) && is_below(from->dir, below_root, &b)) return 403;
    int done = existed ? 204 : 201;
    /* One name for two spellings of it ("Foo" and "foo"), and a file over a file: a rename does it by itself. Two
       hard links to one file need the long way, because renaming one to the other does nothing. */
    int simple = !existed || (same_file(&a, &b) ? S_ISDIR(a.st_mode) || a.st_nlink == 1 : !S_ISDIR(a.st_mode) && !S_ISDIR(b.st_mode));
    if (move && simple) return renameat(from->dir, from->name, to->dir, to->name) == 0 ? done : errno == ENOENT ? 409 : 403;
    char aside[64];
    temp_name(aside);
    if (existed) {
        if (renameat(to->dir, to->name, to->dir, aside) != 0) return 403;
        if (place_stat(from, &a) != 0) { /* the source went with it: they were one name */
            put_back(to->dir, aside, to->name);
            return move ? done : 403;
        }
    }
    int rc = move ? renameat(from->dir, from->name, to->dir, to->name)
                  : copy_entry(src_root, dst_root, from->dir, from->name, to->dir, to->name, 0), e = errno;
    if (rc != 0) {
        if (!move && e != EEXIST) remove_entry(to->dir, to->name);
        if (existed) put_back(to->dir, aside, to->name);
        return e == ENOENT ? 409 : 403;
    }
    if (existed) remove_entry(to->dir, aside);
    return done;
}

static int do_move_copy(Conn *c, Request *r, int move) {
    if (body_discard(c, r) != 0) return -1;
    if (!r->destination[0] || strcmp(r->path, "/") == 0 || strcmp(r->destination, "/") == 0) return respond_empty(c, r, 400, "Bad Request");
    MountRef from_m, to_m;
    if (resolve_mount_locked(r->path, &from_m) != 0 || resolve_mount_locked(r->destination, &to_m) != 0)
        return respond_empty(c, r, 403, "Forbidden");
    if (move) {
        if (from_m.rdonly || from_m.id == -2 || to_m.rdonly || to_m.id == -2 || from_m.id != to_m.id ||
            from_m.rel[0] == 0 || to_m.rel[0] == 0)
            return respond_empty(c, r, 403, "Forbidden");
    } else {
        if (from_m.id == -2 || to_m.rdonly || to_m.id == -2 || to_m.rel[0] == 0)
            return respond_empty(c, r, 403, "Forbidden");
    }
    static pthread_mutex_t copy_mu = PTHREAD_MUTEX_INITIALIZER; /* one COPY at a time, for the descriptors it holds */
    Place from, to;
    if (find_place_in(from_m.root, from_m.rel, !move, &from) != 0) return respond_empty(c, r, 404, "Not Found");
    int status;
    if (find_place_in(to_m.root, to_m.rel, 0, &to) != 0) {
        status = errno == ENOENT ? 409 : 403;
    } else {
        const char *below_root = from_m.id == to_m.id ? from_m.root : NULL;
        if (!move) pthread_mutex_lock(&copy_mu);
        status = move_copy(from_m.root, to_m.root, below_root, &from, &to, move, r->overwrite);
        if (!move) pthread_mutex_unlock(&copy_mu);
        close(to.dir);
    }
    close(from.dir);
    return respond_empty(c, r, status, status == 201 ? "Created" : status == 204 ? "No Content" : status == 404 ? "Not Found" :
                         status == 409 ? "Conflict" : status == 412 ? "Precondition Failed" : "Forbidden");
}

static int do_lock(Conn *c, Request *r) {
    if (body_discard(c, r) != 0) return -1;
    MountRef m;
    if (resolve_mount_locked(r->path, &m) != 0 || m.rdonly || m.id == -2)
        return respond_empty(c, r, 403, "Forbidden");
    static unsigned long counter;
    char token[128];
    int have_token = 0;
    const char *open_ = strchr(r->if_header, '<'), *end = open_ ? strchr(open_, '>') : NULL;
    if (open_ && end && end > open_ + 1 && (size_t)(end - open_ - 1) < sizeof token) {
        char refreshed[128];
        snprintf(refreshed, sizeof refreshed, "%.*s", (int)(end - open_ - 1), open_ + 1);
        if (lock_token_ok(refreshed)) {
            snprintf(token, sizeof token, "%s", refreshed);
            have_token = 1;
        }
    }
    if (!have_token) {
        snprintf(token, sizeof token, "opaquelocktoken:henge-%lx-%lx", (unsigned long)time(NULL),
                 __atomic_add_fetch(&counter, 1, __ATOMIC_RELAXED));
    }
    int status = 200;
    Place p;
    struct stat st;
    if (find_place_in(m.root, m.rel, 0, &p) != 0) return errno == ENOENT ? respond_empty(c, r, 409, "Conflict") : respond_empty(c, r, 403, "Forbidden");
    if (place_stat(&p, &st) != 0) { /* locking a name that isn't there makes an empty file */
        int fd = openat(p.dir, p.name, O_CREAT | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (fd < 0) {
            close(p.dir);
            return respond_empty(c, r, 409, "Conflict");
        }
        close(fd);
        status = 201;
    }
    close(p.dir);
    Text t = {0};
    adds(&t, "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:prop xmlns:D=\"DAV:\"><D:lockdiscovery><D:activelock>"
              "<D:locktype><D:write/></D:locktype><D:lockscope><D:exclusive/></D:lockscope><D:depth>0</D:depth>"
              "<D:timeout>Second-3600</D:timeout><D:locktoken><D:href>");
    add_xml(&t, token);
    adds(&t, "</D:href></D:locktoken></D:activelock></D:lockdiscovery></D:prop>");
    char headers[256];
    snprintf(headers, sizeof headers, "Content-Type: application/xml; charset=utf-8\r\nLock-Token: <%s>\r\n", token);
    int rc = respond(c, r, status, status == 201 ? "Created" : "OK", headers, t.s, t.len);
    free(t.s);
    return rc;
}

/* ---- /.henge/ ---- */

/* What "curl -s http://10.0.2.4/.henge/install | sh" runs in macOS. */
static const char install_script[] =
    "#!/bin/sh\n"
    "D=\"$HOME/Library/Application Support/Henge\"\n"
    "P=\"$HOME/Library/LaunchAgents/com.henge.agent.plist\"\n"
    "mkdir -p \"$D\" \"$HOME/Library/LaunchAgents\"\n"
    "launchctl bootout \"gui/$(id -u)/com.henge.agent\" 2>/dev/null\n"
    "curl -fsS --proto '=http' --max-redirs 0 \"http://" HV_SHARE_ADDR "/.henge/agent\" | gunzip > \"$D/henge-agent\" || { echo 'Could not reach Henge.'; exit 1; }\n"
    "chmod 755 \"$D/henge-agent\"\n"
    "cat > \"$P\" <<EOF\n"
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
    "<plist version=\"1.0\"><dict>\n"
    "<key>Label</key><string>com.henge.agent</string>\n"
    "<key>ProgramArguments</key><array><string>$D/henge-agent</string></array>\n"
    "<key>RunAtLoad</key><true/><key>KeepAlive</key><true/>\n"
    "<key>LimitLoadToSessionType</key><string>Aqua</string>\n"
    "<key>ProcessType</key><string>Background</string>\n"
    "</dict></plist>\n"
    "EOF\n"
    "launchctl bootstrap \"gui/$(id -u)\" \"$P\"\n"
    "echo 'Henge is set up. You can close this window.'\n";

/* What "curl -s http://10.0.2.4/.henge/lighten | sh" runs in macOS: less background work and drawing, for a Mac
   whose CPUs are emulated: less animation and drawing, and the system part (update checks, Time Machine) with the
   Mac's password once. Apple's own background agents can't be turned off with System Integrity Protection on
   (launchctl disable of gui/ agents did not survive a log out on the Mac bench, 2026-11-08), so it doesn't try.
   Reduce Motion and Reduce Transparency need System Settings (a script can't write com.apple.universalaccess).
   Nothing reads the script's own stdin (sh is reading the script from it). */
static const char lighten_script[] =
    "#!/bin/sh\n"
    "echo 'Making macOS lighter for Henge...'\n"
    "defaults write com.apple.universalaccess reduceMotion -bool true 2>/dev/null </dev/null || "
    "echo '  Reduce Motion: turn it on in System Settings, Accessibility, Motion.'\n"
    "defaults write com.apple.universalaccess reduceTransparency -bool true 2>/dev/null </dev/null || "
    "echo '  Reduce Transparency: turn it on in System Settings, Accessibility, Display.'\n"
    "defaults write -g NSAutomaticWindowAnimationsEnabled -bool false </dev/null\n"
    "defaults write -g NSWindowResizeTime -float 0.001 </dev/null\n"
    "defaults write com.apple.dock launchanim -bool false </dev/null\n"
    "defaults -currentHost write com.apple.screensaver idleTime -int 0 </dev/null\n"
    "defaults write com.apple.WindowManager StandardHideWidgets -int 1 </dev/null\n"
    "defaults write com.apple.WindowManager StageManagerHideWidgets -int 1 </dev/null\n"
    "W=\"/System/Library/Desktop Pictures/Solid Colors/Black.png\"\n"
    "[ -f \"$W\" ] || W=$(ls \"/System/Library/Desktop Pictures/Solid Colors/\"*.png 2>/dev/null | head -1)\n"
    "if [ -n \"$W\" ]; then\n"
    "  osascript -l JavaScript - \"$W\" >/dev/null 2>&1 <<'JS'\n"
    "ObjC.import('AppKit');\n"
    "function run(argv) {\n"
    "  var url = $.NSURL.fileURLWithPath(argv[0]), screens = $.NSScreen.screens;\n"
    "  for (var i = 0; i < screens.count; i++)\n"
    "    $.NSWorkspace.sharedWorkspace.setDesktopImageURLForScreenOptionsError(url, screens.objectAtIndex(i), $({}), null);\n"
    "}\n"
    "JS\n"
    "fi\n"
    "killall Dock 2>/dev/null\n"
    "echo 'Done: window and Dock animations, desktop widgets, the screen saver and a moving wallpaper are off.'\n"
    "echo 'Also turn on Reduce Motion and Reduce Transparency: System Settings, Accessibility.'\n"
    "echo 'Log out and back in for all of it to take effect. To undo: curl -s http://" HV_SHARE_ADDR "/.henge/unlighten | sh'\n";

/* And back. The wallpaper stays as it is: pick one in System Settings. */
static const char unlighten_script[] =
    "#!/bin/sh\n"
    "defaults write com.apple.universalaccess reduceMotion -bool false 2>/dev/null </dev/null\n"
    "defaults write com.apple.universalaccess reduceTransparency -bool false 2>/dev/null </dev/null\n"
    "defaults delete -g NSAutomaticWindowAnimationsEnabled 2>/dev/null </dev/null\n"
    "defaults delete -g NSWindowResizeTime 2>/dev/null </dev/null\n"
    "defaults delete com.apple.dock launchanim 2>/dev/null </dev/null\n"
    "defaults -currentHost delete com.apple.screensaver idleTime 2>/dev/null </dev/null\n"
    "defaults write com.apple.WindowManager StandardHideWidgets -int 0 </dev/null\n"
    "defaults write com.apple.WindowManager StageManagerHideWidgets -int 0 </dev/null\n"
    "killall Dock 2>/dev/null\n"
    "echo 'Back as it was, apart from the wallpaper (System Settings, Wallpaper).'\n"
    "echo 'Log out and back in (or restart) for all of it to take effect.'\n";

static int serve_agent(Conn *c, Request *r) {
    if (body_discard(c, r) != 0) return -1;
    int fd = agent_path[0] ? open(agent_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC) : -1;
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        if (fd >= 0) close(fd);
        return respond_empty(c, r, 404, "Not Found");
    }
    if (st.st_size <= 0 || (uint64_t)st.st_size > HV_SHARE_AGENT_MAX_BYTES) {
        close(fd);
        return respond_empty(c, r, 413, "Payload Too Large");
    }
    char *data = malloc((size_t)st.st_size);
    ssize_t got = data ? pread(fd, data, (size_t)st.st_size, 0) : -1;
    close(fd);
    int rc = got == st.st_size ? respond(c, r, 200, "OK", "Content-Type: application/octet-stream\r\n", data, (size_t)got)
                               : respond_empty(c, r, 500, "Internal Server Error");
    free(data);
    return rc;
}

/* GET ?since=N waits up to 25 s for a newer clipboard than N. */
static int clipboard_get(Conn *c, Request *r) {
    if (body_discard(c, r) != 0) return -1;
    int cur = atomic_load(&active_clip_polls);
    for (;;) {
        if (cur >= CLIP_POLLS_MAX) return respond_empty(c, r, 429, "Too Many Requests");
        if (atomic_compare_exchange_weak(&active_clip_polls, &cur, cur + 1)) break;
    }
    unsigned long since = 0;
    const char *q = strstr(r->query, "since=");
    if (q) since = strtoul(q + 6, NULL, 10);
    struct timespec until;
    struct timeval now;
    gettimeofday(&now, NULL);
    until.tv_sec = now.tv_sec + 25;
    until.tv_nsec = now.tv_usec * 1000;
    atomic_store(&c->hold_eviction, 1);
    pthread_mutex_lock(&clip_mu);
    agent_seen = time(NULL);
    while (device_seq <= since && pthread_cond_timedwait(&clip_cond, &clip_mu, &until) != ETIMEDOUT) {}
    agent_seen = time(NULL);
    unsigned long seq = device_seq;
    char *text = seq > since && device_clip ? strdup(device_clip) : NULL;
    pthread_mutex_unlock(&clip_mu);
    atomic_store(&c->hold_eviction, 0);
    atomic_fetch_sub(&active_clip_polls, 1);
    char headers[64];
    snprintf(headers, sizeof headers, "X-Henge-Seq: %lu\r\n", seq);
    int rc = text ? respond(c, r, 200, "OK", headers, text, strlen(text)) : respond(c, r, 204, "No Content", headers, NULL, 0);
    free(text);
    return rc;
}

static int clipboard_put(Conn *c, Request *r) {
    size_t len = 0;
    clip_enter(c);
    char *text = body_small(c, r, &len);
    clip_leave();
    if (!text) return -1;
    pthread_mutex_lock(&clip_mu);
    free(guest_clip);
    guest_clip = text;
    agent_seen = time(NULL);
    pthread_mutex_unlock(&clip_mu);
    return respond_empty(c, r, 204, "No Content");
}

/* Bounded, heap-free handler for guest editable-text focus tokens. Always closes the connection so
   unread bytes or framing mismatches cannot smuggle a second request, and caps socket wait time. */
static int focus_put(Conn *c, Request *r) {
    r->close = 1;
    if (r->chunked || !r->length_set || r->length <= 0) {
        return respond_empty(c, r, 400, "Bad Request");
    }
    if (r->length > HV_SHARE_FOCUS_MAX_BODY) {
        return respond_empty(c, r, 413, "Payload Too Large");
    }
    struct timeval timeout = {.tv_sec = 5, .tv_usec = 0};
    setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    size_t want = (size_t)r->length;
    char buf[HV_SHARE_FOCUS_MAX_BODY];
    body_ready(c, r);
    size_t have = 0;
    while (have < want) {
        ssize_t got = body_read(c, r, buf + have, want - have);
        if (got <= 0) return -1;
        have += (size_t)got;
    }
    int token = hv_share_focus_parse(buf, want);
    if (token < 0) return respond_empty(c, r, 400, "Bad Request");
    pthread_mutex_lock(&focus_mu);
    int rc = hv_share_focus_apply(&focus_state, token, monotonic_ms());
    pthread_mutex_unlock(&focus_mu);
    if (rc == -2) return respond_empty(c, r, 429, "Too Many Requests");
    pthread_mutex_lock(&clip_mu);
    agent_seen = time(NULL);
    pthread_mutex_unlock(&clip_mu);
    return respond_empty(c, r, 204, "No Content");
}

static int query_u64(const char *query, const char *name, uint64_t *out) {
    if (!query || !*query) return 0;
    size_t nlen = strlen(name);
    const char *p = query;
    while (*p) {
        if (!strncmp(p, name, nlen) && p[nlen] == '=') {
            const char *v = p + nlen + 1;
            if (!*v || *v < '0' || *v > '9') return 0;
            char *end = NULL;
            unsigned long long val = strtoull(v, &end, 10);
            if (!end || (*end && *end != '&')) return 0;
            *out = (uint64_t)val;
            return 1;
        }
        p = strchr(p, '&');
        if (!p) break;
        p++;
    }
    return 0;
}

static int windows_catalog_put(Conn *c, Request *r) {
    r->close = 1;
    if (r->chunked || !r->length_set || r->length <= 0) return respond_empty(c, r, 400, "Bad Request");
    if (r->length > (long long)HV_WIN_MAX_CATALOG) return respond_empty(c, r, 413, "Payload Too Large");
    struct timeval timeout = {.tv_sec = 5, .tv_usec = 0};
    setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    size_t want = (size_t)r->length;
    char *buf = malloc(want + 1);
    if (!buf) return respond_empty(c, r, 503, "Service Unavailable");
    body_ready(c, r);
    size_t have = 0;
    while (have < want) {
        ssize_t got = body_read(c, r, buf + have, want - have);
        if (got <= 0) { free(buf); return -1; }
        have += (size_t)got;
    }
    buf[want] = 0;
    int rc = hv_share_win_put_catalog(win_bus(), buf, want, monotonic_ms());
    free(buf);
    if (rc == HV_WIN_ERR_RATE) return respond_empty(c, r, 429, "Too Many Requests");
    if (rc == HV_WIN_ERR_TOO_LARGE) return respond_empty(c, r, 413, "Payload Too Large");
    if (rc != HV_WIN_OK) return respond_empty(c, r, 400, "Bad Request");
    pthread_mutex_lock(&clip_mu);
    agent_seen = time(NULL);
    pthread_mutex_unlock(&clip_mu);
    return respond_empty(c, r, 204, "No Content");
}

static int windows_frame_put(Conn *c, Request *r) {
    r->close = 1;
    if (r->chunked || !r->length_set || r->length <= 0) return respond_empty(c, r, 400, "Bad Request");
    if (r->length > (long long)HV_WIN_MAX_FRAME_BYTES) return respond_empty(c, r, 413, "Payload Too Large");
    uint64_t id = 0, w = 0, h = 0, seq = 0;
    if (!query_u64(r->query, "id", &id) || !query_u64(r->query, "w", &w) || !query_u64(r->query, "h", &h) ||
        id == 0 || id > UINT32_MAX || w == 0 || w > HV_WIN_MAX_DIM || h == 0 || h > HV_WIN_MAX_DIM) {
        return respond_empty(c, r, 400, "Bad Request");
    }
    (void)query_u64(r->query, "seq", &seq);
    struct timeval timeout = {.tv_sec = 5, .tv_usec = 0};
    setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    size_t want = (size_t)r->length;
    uint8_t *buf = malloc(want);
    if (!buf) return respond_empty(c, r, 503, "Service Unavailable");
    body_ready(c, r);
    size_t have = 0;
    while (have < want) {
        ssize_t got = body_read(c, r, (char *)buf + have, want - have);
        if (got <= 0) { free(buf); return -1; }
        have += (size_t)got;
    }
    int rc = hv_share_win_put_frame(win_bus(), (uint32_t)id, (uint32_t)w, (uint32_t)h, seq, buf, want, monotonic_ms());
    free(buf);
    if (rc == HV_WIN_ERR_RATE) return respond_empty(c, r, 429, "Too Many Requests");
    if (rc == HV_WIN_ERR_TOO_LARGE) return respond_empty(c, r, 413, "Payload Too Large");
    if (rc != HV_WIN_OK) return respond_empty(c, r, 400, "Bad Request");
    return respond_empty(c, r, 204, "No Content");
}

static int windows_commands_get(Conn *c, Request *r) {
    if (body_discard(c, r) != 0) return -1;
    uint64_t wait_ms = 20000;
    if (query_u64(r->query, "wait", &wait_ms) && wait_ms > 20000) wait_ms = 20000;
    int holding = 0;
    if (wait_ms > 0) {
        if (atomic_exchange(&win_cmd_waiting, 1) != 0) {
            return respond_empty(c, r, 429, "Too Many Requests");
        }
        holding = 1;
    }
    size_t cap = 32u * 1024u;
    char *buf = malloc(cap);
    if (!buf) {
        if (holding) atomic_store(&win_cmd_waiting, 0);
        return respond_empty(c, r, 503, "Service Unavailable");
    }
    atomic_store(&c->hold_eviction, 1);
    size_t n = hv_share_win_poll_commands(win_bus(), buf, cap, (int)wait_ms);
    atomic_store(&c->hold_eviction, 0);
    if (holding) atomic_store(&win_cmd_waiting, 0);
    int rc = respond(c, r, 200, "OK", "Content-Type: application/json\r\n", buf, n);
    free(buf);
    return rc;
}

static int stream_fd_response(Conn *c, Request *r, int fd, uint64_t size, const char *content_type) {
    char headers[256];
    int hn = snprintf(headers, sizeof headers, "HTTP/1.1 200 OK\r\nServer: Henge\r\nContent-Type: %s\r\nContent-Length: %llu\r\n%s\r\n",
                      content_type, (unsigned long long)size, r->close ? "Connection: close\r\n" : "");
    if (hn <= 0 || send_all(c, headers, (size_t)hn) != 0) {
        close(fd);
        return -1;
    }
    if (strcmp(r->method, "HEAD") != 0 && size > 0) {
        char buf[65536];
        uint64_t rem = size;
        off_t off = 0;
        while (rem > 0) {
            size_t want = rem < sizeof buf ? (size_t)rem : sizeof buf;
            ssize_t got = pread(fd, buf, want, off);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) {
                close(fd);
                return -1;
            }
            if (send_all(c, buf, (size_t)got) != 0) {
                close(fd);
                return -1;
            }
            off += got;
            rem -= (uint64_t)got;
        }
    }
    close(fd);
    return 0;
}

static int serve_apps_endpoint(Conn *c, Request *r, const char *sub) {
    /* Host copy of Mac Apps is strictly read-only from the guest VM. */
    if (strcmp(r->method, "GET") != 0 && strcmp(r->method, "HEAD") != 0) {
        if (body_discard(c, r) != 0) return -1;
        return respond_empty(c, r, 403, "Forbidden");
    }
    if (body_discard(c, r) != 0) return -1;
    if (!strcmp(sub, "manifest")) {
        char *json = NULL;
        size_t len = 0;
        if (hv_share_apps_build_manifest(&json, &len) != 0) {
            return respond_empty(c, r, errno == ENOENT ? 404 : 500, errno == ENOENT ? "Not Found" : "Internal Server Error");
        }
        int rc = respond(c, r, 200, "OK", "Content-Type: application/json\r\n", json, len);
        free(json);
        return rc;
    }
    if (!strncmp(sub, "list/", 5)) {
        const char *app_name = sub + 5;
        if (!hv_win_shared_app_name_valid(app_name)) return respond_empty(c, r, 403, "Forbidden");
        char *json = NULL;
        size_t len = 0;
        if (hv_share_apps_build_bundle_list(app_name, &json, &len) != 0) {
            int st = errno == ENOENT ? 404 : (errno == EINVAL ? 400 : 403);
            const char *msg = st == 404 ? "Not Found" : (st == 400 ? "Bad Request" : "Forbidden");
            return respond_empty(c, r, st, msg);
        }
        int rc = respond(c, r, 200, "OK", "Content-Type: application/json\r\n", json, len);
        free(json);
        return rc;
    }
    if (!strncmp(sub, "file/", 5)) {
        const char *rest = sub + 5;
        const char *slash = strchr(rest, '/');
        if (!slash || slash == rest || slash[1] == '\0') return respond_empty(c, r, 400, "Bad Request");
        size_t nlen = (size_t)(slash - rest);
        char app_name[160];
        if (nlen >= sizeof app_name) return respond_empty(c, r, 403, "Forbidden");
        memcpy(app_name, rest, nlen);
        app_name[nlen] = '\0';
        const char *rel = slash + 1;
        if (!hv_win_shared_app_name_valid(app_name)) return respond_empty(c, r, 403, "Forbidden");
        int fd = -1;
        uint64_t size = 0;
        if (hv_share_apps_open_bundle_file(app_name, rel, &fd, &size) != 0) {
            int st = errno == ENOENT ? 404 : (errno == EINVAL ? 400 : 403);
            const char *msg = st == 404 ? "Not Found" : (st == 400 ? "Bad Request" : "Forbidden");
            return respond_empty(c, r, st, msg);
        }
        return stream_fd_response(c, r, fd, size, "application/octet-stream");
    }
    return respond_empty(c, r, 404, "Not Found");
}

static const char *http_status_reason(int status) {
    switch (status) {
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    default: return "Internal Server Error";
    }
}

static int serve_appdata_endpoint(Conn *c, Request *r, const char *sub) {
    if (!strcmp(r->method, "GET") || !strcmp(r->method, "HEAD")) {
        if (body_discard(c, r) != 0) return -1;
        int fd = -1, status = 0;
        uint64_t size = 0;
        if (hv_share_apps_open_appdata_file(sub, 0, &fd, &size, &status) != 0) {
            return respond_empty(c, r, status, http_status_reason(status));
        }
        return stream_fd_response(c, r, fd, size, "application/octet-stream");
    }
    if (!strcmp(r->method, "PUT")) {
        r->close = 1;
        if (r->chunked || !r->length_set || r->length < 0) {
            return respond_empty(c, r, 400, "Bad Request");
        }
        if (r->length > (long long)HV_SHARE_APPS_MAX_APPDATA_PUT) {
            return respond_empty(c, r, 413, "Payload Too Large");
        }
        if (hv_share_apps_is_appdata_busy()) {
            return respond_empty(c, r, 409, "Conflict");
        }
        size_t want = (size_t)r->length;
        uint8_t *buf = want ? malloc(want) : NULL;
        if (want && !buf) return respond_empty(c, r, 503, "Service Unavailable");
        body_ready(c, r);
        size_t have = 0;
        while (have < want) {
            ssize_t got = body_read(c, r, buf + have, want - have);
            if (got <= 0) {
                free(buf);
                return -1;
            }
            have += (size_t)got;
        }
        int status = 0;
        hv_share_apps_write_appdata_file(sub, buf, want, &status);
        free(buf);
        return respond_empty(c, r, status, http_status_reason(status));
    }
    if (!strcmp(r->method, "DELETE")) {
        if (body_discard(c, r) != 0) return -1;
        int status = 0;
        hv_share_apps_delete_appdata_file(sub, &status);
        return respond_empty(c, r, status, http_status_reason(status));
    }
    if (body_discard(c, r) != 0) return -1;
    return respond_empty(c, r, 405, "Method Not Allowed");
}

static int serve_henge(Conn *c, Request *r) {
    const char *what = r->path + strlen("/.henge/");
    if (!strncmp(what, "apps/", 5)) {
        return serve_apps_endpoint(c, r, what + 5);
    }
    if (!strncmp(what, "appdata/", 8)) {
        return serve_appdata_endpoint(c, r, what + 8);
    }
    if (!strcmp(what, "focus")) {
        if (!strcmp(r->method, "PUT")) return focus_put(c, r);
        r->close = 1;
        return respond(c, r, 405, "Method Not Allowed", "Allow: PUT\r\n", NULL, 0);
    }
    if (!strcmp(what, "windows/catalog")) {
        if (!strcmp(r->method, "PUT")) return windows_catalog_put(c, r);
        r->close = 1;
        return respond(c, r, 405, "Method Not Allowed", "Allow: PUT\r\n", NULL, 0);
    }
    if (!strcmp(what, "windows/frame")) {
        if (!strcmp(r->method, "PUT")) return windows_frame_put(c, r);
        r->close = 1;
        return respond(c, r, 405, "Method Not Allowed", "Allow: PUT\r\n", NULL, 0);
    }
    if (!strcmp(what, "windows/commands")) {
        if (!strcmp(r->method, "GET")) return windows_commands_get(c, r);
        r->close = 1;
        return respond(c, r, 405, "Method Not Allowed", "Allow: GET\r\n", NULL, 0);
    }
    if (!strcmp(what, "install") && !strcmp(r->method, "GET")) {
        if (body_discard(c, r) != 0) return -1;
        return respond(c, r, 200, "OK", "Content-Type: text/plain\r\n", install_script, sizeof install_script - 1);
    }
    if ((!strcmp(what, "lighten") || !strcmp(what, "unlighten")) && !strcmp(r->method, "GET")) {
        if (body_discard(c, r) != 0) return -1;
        const char *s = what[0] == 'l' ? lighten_script : unlighten_script;
        return respond(c, r, 200, "OK", "Content-Type: text/plain\r\n", s, strlen(s));
    }
    if (!strcmp(what, "agent") && !strcmp(r->method, "GET")) return serve_agent(c, r);
    if (!strcmp(what, "clipboard") && !strcmp(r->method, "GET")) return clipboard_get(c, r);
    if (!strcmp(what, "clipboard") && !strcmp(r->method, "PUT")) return clipboard_put(c, r);
    if (body_discard(c, r) != 0) return -1;
    return respond_empty(c, r, 404, "Not Found");
}

/* ---- requests ---- */

static int header_is(const char *line, const char *name, const char **value) {
    size_t n = strlen(name);
    if (strncasecmp(line, name, n) != 0 || line[n] != ':') return 0;
    const char *v = line + n + 1;
    while (*v == ' ' || *v == '\t') v++;
    *value = v;
    return 1;
}

/* 1 with a request, 0 when the client is done, -1 on a malformed one. */
static int read_request(Conn *c, Request *r) {
    static __thread char head[HEAD_MAX];
    size_t n = 0;
    for (;;) {
        char ch;
        ssize_t got = conn_read(c, &ch, 1);
        if (got <= 0) return n ? -1 : 0;
        if (n + 1 >= sizeof head) return -1;
        head[n++] = ch;
        if (n >= 4 && !memcmp(head + n - 4, "\r\n\r\n", 4)) break;
        if (n == 2 && !memcmp(head, "\r\n", 2)) n = 0; /* blank lines between requests */
    }
    head[n] = 0;
    memset(r, 0, sizeof *r);
    r->range_from = r->range_to = -1;
    r->overwrite = 1;
    r->depth = 1;
    char *line = head, *eol = strstr(line, "\r\n");
    if (!eol) return -1; /* a zero byte before the first line's end */
    *eol = 0;
    char version[16];
    if (sscanf(line, "%15s %32767s %15s", r->method, r->target, version) != 3) return -1;
    char *query = strchr(r->target, '?');
    if (query) {
        *query++ = 0;
        snprintf(r->query, sizeof r->query, "%s", query);
    }
    /* A client may send the whole URL. */
    if (!strncasecmp(r->target, "http://", 7)) {
        char *p = strchr(r->target + 7, '/');
        memmove(r->target, p ? p : "/", strlen(p ? p : "/") + 1);
    }
    if (decode_path(r->target, r->path, sizeof r->path) != 0) return -1;
    if (!strcmp(version, "HTTP/1.0")) r->close = r->http10 = 1;
    for (line = eol + 2; *line; line = eol + 2) {
        eol = strstr(line, "\r\n");
        if (!eol) break;
        *eol = 0;
        const char *v;
        if (header_is(line, "Content-Length", &v)) {
            long long n;
            if (parse_body_length(v, &n) != 0) return -1;
            if (r->length_set && r->length != n) return -1;
            r->length = n;
            r->length_set = 1;
        } else if (header_is(line, "Transfer-Encoding", &v)) {
            if (!te_chunked_only(v)) return -1;
            r->chunked = 1;
        }
        else if (header_is(line, "Expect", &v)) r->expect_continue = strcasestr(v, "100-continue") != NULL;
        else if (header_is(line, "Connection", &v)) r->close = strcasestr(v, "close") != NULL || r->close;
        else if (header_is(line, "Depth", &v)) r->depth = v[0] == '0' ? 0 : 1;
        else if (header_is(line, "Overwrite", &v)) r->overwrite = v[0] != 'F' && v[0] != 'f';
        else if (header_is(line, "If", &v)) snprintf(r->if_header, sizeof r->if_header, "%s", v);
        else if (header_is(line, "Destination", &v)) {
            const char *p = v;
            if (!strncasecmp(p, "http://", 7) || !strncasecmp(p, "https://", 8)) {
                p = strchr(strstr(p, "//") + 2, '/');
                if (!p) p = "/";
            }
            if (decode_path(p, r->destination, sizeof r->destination) != 0) r->destination[0] = 0;
        } else if (header_is(line, "Range", &v)) {
            long long a = -1, b = -1;
            if (r->range_set || parse_range_header(v, &a, &b) != 0) {
                r->range_invalid = 1;
            } else {
                r->range_from = a;
                r->range_to = b;
            }
            r->range_set = 1;
        }
    }
    if (r->chunked && r->length_set) return -1;
    return 1;
}

static int handle(Conn *c, Request *r) {
    if (!strncmp(r->path, "/.henge/", 8)) return serve_henge(c, r);
    const char *m = r->method;
    if (!strcmp(m, "OPTIONS")) {
        if (body_discard(c, r) != 0) return -1;
        return respond(c, r, 200, "OK",
                       "DAV: 1, 2\r\nMS-Author-Via: DAV\r\nAllow: OPTIONS, GET, HEAD, PUT, DELETE, MKCOL, PROPFIND, PROPPATCH, MOVE, COPY, LOCK, UNLOCK\r\n", NULL, 0);
    }
    pthread_rwlock_rdlock(&mounts_rwlock);
    int rc;
    if (!strcmp(m, "PROPFIND")) rc = do_propfind(c, r);
    else if (!strcmp(m, "PROPPATCH")) rc = do_proppatch(c, r);
    else if (!strcmp(m, "GET") || !strcmp(m, "HEAD")) rc = do_get(c, r);
    else if (!strcmp(m, "PUT")) rc = do_put(c, r);
    else if (!strcmp(m, "DELETE")) rc = do_delete(c, r);
    else if (!strcmp(m, "MKCOL")) rc = do_mkcol(c, r);
    else if (!strcmp(m, "MOVE")) rc = do_move_copy(c, r, 1);
    else if (!strcmp(m, "COPY")) rc = do_move_copy(c, r, 0);
    else if (!strcmp(m, "LOCK")) rc = do_lock(c, r);
    else if (!strcmp(m, "UNLOCK")) {
        MountRef mr;
        if (body_discard(c, r) != 0) rc = -1;
        else if (resolve_mount_locked(r->path, &mr) == 0 && (mr.rdonly || mr.id == -2)) rc = respond_empty(c, r, 403, "Forbidden");
        else rc = respond_empty(c, r, 204, "No Content");
    } else {
        if (body_discard(c, r) != 0) rc = -1;
        else rc = respond_empty(c, r, 405, "Method Not Allowed");
    }
    pthread_rwlock_unlock(&mounts_rwlock);
    return rc;
}

static void *connection(void *arg) {
    Conn *c = arg;
    Request *r = malloc(sizeof *r);
    while (r) {
        int got = read_request(c, r);
        if (got <= 0) {
            if (got < 0) {
                memset(r, 0, sizeof *r);
                strcpy(r->method, "GET");
                r->close = 1;
                respond_empty(c, r, 400, "Bad Request");
            }
            break;
        }
        if (getenv("HV_SHARE_LOG")) fprintf(stderr, "share: %s %s\n", r->method, r->path);
        if (handle(c, r) != 0 || r->close) break;
    }
    conn_leave(c);
    free(r);
    free(c);
    return NULL;
}

static void *listener(void *arg) {
    int server = (int)(intptr_t)arg;
    for (;;) {
        int fd = accept(server, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED) continue;
            usleep(100000);
            continue;
        }
#ifdef SO_NOSIGPIPE
        int on = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
        Conn *c = calloc(1, sizeof *c);
        if (!c) {
            close(fd);
            continue;
        }
        c->fd = fd;
        c->opened_ns = uptime_ns();
        atomic_store(&c->waiting, 0);
        atomic_store(&c->bytes_moved, 0);
        atomic_store(&c->hold_eviction, 0);
        if (conn_enter(c) != 0) {
            static const char busy[] = "HTTP/1.1 503 Service Unavailable\r\nServer: Henge\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            send(fd, busy, sizeof busy - 1, MSG_DONTWAIT);
            close(fd);
            free(c);
            continue;
        }
        pthread_t t;
        pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&t, &a, connection, c) != 0) {
            conn_leave(c);
            free(c);
        }
        pthread_attr_destroy(&a);
    }
    return NULL;
}

int hv_share_start(const char *folder, const char *socket_path, const char *agent) {
    static int started;
    if (started) return 0;
    if (!realpath(folder, root)) return -1;
    if (agent) snprintf(agent_path, sizeof agent_path, "%s", agent);
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (strlen(socket_path) >= sizeof addr.sun_path) {
        fprintf(stderr, "hengevm: share: socket path too long: %s\n", socket_path);
        return -1;
    }
    strcpy(addr.sun_path, socket_path);
    unlink(socket_path);
    int server = socket(AF_UNIX, SOCK_STREAM, 0);
    if (server < 0 || bind(server, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(server, 16) != 0) {
        fprintf(stderr, "hengevm: share: %s: %s\n", socket_path, strerror(errno));
        if (server >= 0) close(server);
        return -1;
    }
    chmod(socket_path, 0600);
    pthread_t t;
    pthread_create(&t, NULL, listener, (void *)(intptr_t)server);
    pthread_detach(t);
    started = 1;
    return 0;
}

void hv_share_set_apps_roots(const char *apps_dir, const char *appdata_dir) {
    hv_share_apps_set_roots(apps_dir, appdata_dir);
}

void hv_share_set_appdata_busy(int busy) {
    hv_share_apps_set_appdata_busy(busy);
}

#include "share_linux_stubs.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int fcopyfile(int from, int to, void *state, int flags) {
    (void)state;
    (void)flags;
    (void)to;
    struct stat st;
    if (fstat(from, &st) == 0 && S_ISDIR(st.st_mode)) return 0; /* COPYFILE_METADATA on a directory */
    char buf[65536];
    for (;;) {
        ssize_t n = read(from, buf, sizeof buf);
        if (n < 0) return -1;
        if (n == 0) return 0;
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(to, buf + off, (size_t)(n - off));
            if (w < 0) return -1;
            off += w;
        }
    }
}

static int rm_r(int dirfd, const char *name) {
    struct stat st;
    if (fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) return -1;
    if (!S_ISDIR(st.st_mode)) return unlinkat(dirfd, name, 0);
    int fd = openat(dirfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    DIR *d = fdopendir(fd);
    if (!d) {
        int err = errno;
        close(fd);
        errno = err;
        return -1;
    }
    int rc = 0, err = 0;
    for (;;) {
        errno = 0;
        struct dirent *e = readdir(d);
        if (!e) {
            if (errno) {
                rc = -1;
                err = errno;
            }
            break;
        }
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (rm_r(fd, e->d_name) != 0) {
            rc = -1;
            err = errno;
            break;
        }
    }
    closedir(d);
    if (rc != 0) {
        errno = err;
        return -1;
    }
    return unlinkat(dirfd, name, AT_REMOVEDIR);
}

int removefileat(int dirfd, const char *path, void *state, int flags) {
    (void)state;
    (void)flags;
    return rm_r(dirfd, path);
}

int pthread_cond_timedwait_relative_np(pthread_cond_t *cond, pthread_mutex_t *mutex, const struct timespec *rel) {
    struct timespec abs;
    clock_gettime(CLOCK_REALTIME, &abs);
    abs.tv_sec += rel->tv_sec;
    abs.tv_nsec += rel->tv_nsec;
    if (abs.tv_nsec >= 1000000000L) {
        abs.tv_sec += abs.tv_nsec / 1000000000L;
        abs.tv_nsec %= 1000000000L;
    }
    return pthread_cond_timedwait(cond, mutex, &abs);
}
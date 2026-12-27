/* Minimal substitutes for macOS-only APIs when building share tests on Linux. */
#ifndef HENGE_SHARE_LINUX_STUBS_H
#define HENGE_SHARE_LINUX_STUBS_H

#include <pthread.h>
#include <time.h>

#define COPYFILE_ALL 0
#define COPYFILE_METADATA 0
#define REMOVEFILE_RECURSIVE 0

int fcopyfile(int from, int to, void *state, int flags);
int removefileat(int dirfd, const char *path, void *state, int flags);
int pthread_cond_timedwait_relative_np(pthread_cond_t *cond, pthread_mutex_t *mutex, const struct timespec *rel);

#endif
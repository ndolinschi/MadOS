/* Installing macOS on a fresh virtual Mac, the way Virtualization.framework's
   VZMacOSInstaller does: the machine boots its ROM in DFU mode and shows up
   as a USB device, and a standard restore (personalized with Apple's signing
   server for this machine's ECID, then the restore OS writes the disk) runs
   over that link. The restore tools are the open-source libirecovery,
   usbmuxd and idevicerestore, without the boot-ROM exploit and with checks on what
   the guest sends (marked HengeVM), talking to the guest through host/libusb_shim.c. Nothing of Apple's is
   decrypted or patched here: encrypted images go to the guest as they are, and
   the restore OS asks for its keys itself (the host just fetches the URL). */

#include "install.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "idevicerestore/src/idevicerestore.h"
#include "usb_host.h"

int usbmuxd_main(int argc, char **argv);
void usbmuxd_request_exit(void);
void usbmuxd_reset_exit(void);

static pthread_mutex_t g_install_mu = PTHREAD_MUTEX_INITIALIZER;
static HvInstallProgress g_progress;
static void *g_progress_user;
static HvVirtioUsb *g_usb;
static pthread_t g_mux_thread;
static pthread_t g_restore_thread;
static int g_mux_started;
static int g_restore_started;
static int g_mux_port;
static int g_mux_attempt;
static char g_ipsw[1024], g_cache[1024], g_mux[64];
static uint64_t g_ecid;
static volatile int g_result = 1; /* 1 running, 0 done, < 0 failed */

static void *mux_thread(void *arg) {
    (void)arg;
    char *argv[] = {"usbmuxd", "-f", "-p", "-P", "NONE", "-S", g_mux, "-C", g_cache, NULL};
    int argc = 9;
    if (getenv("HV_INSTALL_LOG")) {
        static char *v[] = {"usbmuxd", "-f", "-v", "-v", "-p", "-P", "NONE", "-S", NULL, "-C", NULL, NULL};
        v[8] = g_mux, v[10] = g_cache;
        usbmuxd_main(11, v);
    } else {
        usbmuxd_main(argc, argv);
    }
    fprintf(stderr, "install: usbmuxd stopped\n");
    return NULL;
}

static void progress(int step, double p, void *user) {
    (void)user;
    pthread_mutex_lock(&g_install_mu);
    HvInstallProgress cb = g_progress;
    void *pu = g_progress_user;
    pthread_mutex_unlock(&g_install_mu);
    if (cb) cb(step, p, pu);
}

static void *restore_thread(void *arg) {
    (void)arg;
    struct idevicerestore_client_t *c = idevicerestore_client_new();
    if (!c) {
        g_result = -1;
        return NULL;
    }
    int flags = FLAG_ERASE;
    if (getenv("HV_INSTALL_LOG")) flags |= FLAG_DEBUG;
    idevicerestore_set_flags(c, flags);
    idevicerestore_set_ipsw(c, g_ipsw);
    idevicerestore_set_cache_path(c, g_cache);
    if (g_ecid) idevicerestore_set_ecid(c, g_ecid);
    idevicerestore_set_progress_callback(c, progress, NULL);
    int r = idevicerestore_start(c);
    fprintf(stderr, "install: restore finished: %d\n", r);
    idevicerestore_client_free(c);
    g_result = r == 0 ? 0 : -1;
    progress(r == 0 ? HV_INSTALL_DONE : HV_INSTALL_FAILED, 1.0, NULL);
    return NULL;
}

static void wake_mux_listener(int port) {
    if (port <= 0) return;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return;
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    (void)connect(fd, (struct sockaddr *)&addr, sizeof addr);
    close(fd);
}

int hv_install_start(HvVirtioUsb *usb, const char *ipsw, const char *workdir, uint64_t ecid, HvInstallProgress cb,
                     void *user) {
    if (!usb) return -1;
    pthread_mutex_lock(&g_install_mu);
    if (g_mux_started || g_restore_started) {
        pthread_mutex_unlock(&g_install_mu);
        return -1;
    }
    snprintf(g_ipsw, sizeof g_ipsw, "%s", ipsw);
    snprintf(g_cache, sizeof g_cache, "%s", workdir);
    /* A private usbmuxd on loopback; rotate port across retries to avoid TIME_WAIT collisions. */
    g_mux_port = 27100 + (int)((getpid() + g_mux_attempt++) % 800);
    snprintf(g_mux, sizeof g_mux, "127.0.0.1:%d", g_mux_port);
    setenv("USBMUXD_SOCKET_ADDRESS", g_mux, 1);
    g_ecid = ecid;
    g_usb = usb;
    g_progress = cb;
    g_progress_user = user;
    g_result = 1;
    hv_libusb_shim_attach(usb);
    usbmuxd_reset_exit();
    if (pthread_create(&g_mux_thread, NULL, mux_thread, NULL) != 0) {
        g_usb = NULL;
        g_progress = NULL;
        g_progress_user = NULL;
        pthread_mutex_unlock(&g_install_mu);
        hv_libusb_shim_detach();
        unsetenv("USBMUXD_SOCKET_ADDRESS");
        return -1;
    }
    g_mux_started = 1;
    pthread_mutex_unlock(&g_install_mu);

    usleep(300000);

    pthread_mutex_lock(&g_install_mu);
    if (pthread_create(&g_restore_thread, NULL, restore_thread, NULL) != 0) {
        pthread_t mux = g_mux_thread;
        int port = g_mux_port;
        g_mux_started = 0;
        g_usb = NULL;
        g_progress = NULL;
        g_progress_user = NULL;
        pthread_mutex_unlock(&g_install_mu);
        usbmuxd_request_exit();
        wake_mux_listener(port);
        pthread_join(mux, NULL);
        hv_libusb_shim_detach();
        unsetenv("USBMUXD_SOCKET_ADDRESS");
        return -1;
    }
    g_restore_started = 1;
    pthread_mutex_unlock(&g_install_mu);
    return 0;
}

int hv_install_finish(void) {
    pthread_mutex_lock(&g_install_mu);
    HvVirtioUsb *usb = g_usb;
    int join_restore = g_restore_started;
    pthread_t restore_th = g_restore_thread;
    int join_mux = g_mux_started;
    pthread_t mux_th = g_mux_thread;
    int port = g_mux_port;
    g_restore_started = 0;
    g_mux_started = 0;
    g_usb = NULL;
    g_progress = NULL;
    g_progress_user = NULL;
    pthread_mutex_unlock(&g_install_mu);

    if (usb) hv_vusb_set_online(usb, 0);
    if (join_restore) pthread_join(restore_th, NULL);
    if (join_mux) {
        usbmuxd_request_exit();
        wake_mux_listener(port);
        pthread_join(mux_th, NULL);
    }
    hv_libusb_shim_detach();

    pthread_mutex_lock(&g_install_mu);
    g_result = 1;
    g_mux_port = 0;
    pthread_mutex_unlock(&g_install_mu);
    unsetenv("USBMUXD_SOCKET_ADDRESS");
    return 0;
}

int hv_install_result(void) { return g_result; }

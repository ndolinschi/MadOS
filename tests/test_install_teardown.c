/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Proves hv_libusb_shim_detach() waits for every in-flight transfer/refresh to leave
   HvVirtioUsb before returning, so freeing the VM's USB device immediately after detach
   cannot trigger a use-after-free, and a second attach -> transfer -> detach cycle works. */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "usb_host.h"
#include "libusb-1.0/libusb.h"

static int failures;
static _Atomic int g_uaf_hits;
static _Atomic int g_stop_racers;
static _Atomic int g_in_calls;

#define MAGIC_ALIVE 0x55534231

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                            \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static HvVirtioUsb *mock_usb_new(void) {
    HvVirtioUsb *u = calloc(1, sizeof *u);
    pthread_mutex_init(&u->mu, NULL);
    pthread_cond_init(&u->cv, NULL);
    u->online = 1;
    u->session = 1;
    u->log = MAGIC_ALIVE;
    return u;
}

static void mock_usb_free(HvVirtioUsb *u) {
    u->log = 0;
    pthread_cond_destroy(&u->cv);
    pthread_mutex_destroy(&u->mu);
    free(u);
}

static void touch_usb(HvVirtioUsb *d) {
    if (!d || d->log != MAGIC_ALIVE) atomic_fetch_add(&g_uaf_hits, 1);
}

int hv_vusb_online(HvVirtioUsb *d, uint32_t *session) {
    touch_usb(d);
    pthread_mutex_lock(&d->mu);
    int on = d->online;
    if (session) *session = d->session;
    pthread_mutex_unlock(&d->mu);
    return on;
}

void hv_vusb_set_online(HvVirtioUsb *d, int on) {
    touch_usb(d);
    pthread_mutex_lock(&d->mu);
    d->online = on;
    d->session++;
    pthread_cond_broadcast(&d->cv);
    pthread_mutex_unlock(&d->mu);
}

int hv_usb_reset(HvVirtioUsb *d, int timeout_ms) {
    (void)timeout_ms;
    touch_usb(d);
    return hv_vusb_online(d, NULL) ? 0 : HV_USB_EGONE;
}

int hv_usb_control(HvVirtioUsb *d, uint8_t bmRequestType, uint8_t bRequest, uint16_t wValue, uint16_t wIndex,
                   void *data, uint16_t wLength, int timeout_ms) {
    (void)bmRequestType;
    (void)bRequest;
    (void)wIndex;
    (void)timeout_ms;
    touch_usb(d);
    atomic_fetch_add(&g_in_calls, 1);
    usleep(5000); /* hold the lease across concurrent detach */
    if (!hv_vusb_online(d, NULL)) return HV_USB_EGONE;
    if ((wValue >> 8) == 1 && data && wLength >= 18) {
        uint8_t desc[18] = {18, 1, 0, 2, 0, 0, 0, 64, 0xac, 0x05, 0x27, 0x12, 0, 1, 0, 0, 0, 1};
        memcpy(data, desc, 18);
        return 18;
    }
    if ((wValue >> 8) == 2 && data && wLength >= 4) {
        memset(data, 0, wLength);
        uint8_t *p = data;
        p[0] = 9; p[1] = 2; p[2] = 9; p[3] = 0;
        return wLength;
    }
    return 0;
}

int hv_vusb_send(HvVirtioUsb *d, uint8_t type, uint8_t ep, const void *data, uint32_t len) {
    (void)type; (void)ep; (void)data; (void)len;
    touch_usb(d);
    return hv_vusb_online(d, NULL) ? 0 : HV_USB_EGONE;
}

int hv_vusb_send_in(HvVirtioUsb *d, uint8_t ep, uint32_t len) {
    (void)ep; (void)len;
    touch_usb(d);
    return hv_vusb_online(d, NULL) ? 0 : HV_USB_EGONE;
}

int hv_vusb_recv(HvVirtioUsb *d, uint8_t ep, HvVusbMsg *m, int timeout_ms) {
    (void)ep; (void)m;
    touch_usb(d);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += (long)timeout_ms * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec += ts.tv_nsec / 1000000000L; ts.tv_nsec %= 1000000000L; }
    pthread_mutex_lock(&d->mu);
    while (d->online) {
        if (pthread_cond_timedwait(&d->cv, &d->mu, &ts) != 0) break;
    }
    int on = d->online;
    pthread_mutex_unlock(&d->mu);
    return on ? 0 : -1;
}

static void *racer_thread(void *arg) {
    libusb_context *ctx = arg;
    while (!atomic_load(&g_stop_racers)) {
        libusb_device **list = NULL;
        ssize_t n = libusb_get_device_list(ctx, &list);
        if (n > 0 && list) libusb_free_device_list(list, 1);
        else if (list) libusb_free_device_list(list, 0);
        usleep(1000);
    }
    return NULL;
}

static void run_cycle(libusb_context *ctx, int cycle) {
    HvVirtioUsb *usb = mock_usb_new();
    hv_libusb_shim_attach(usb);
    atomic_store(&g_stop_racers, 0);

    pthread_t racers[4];
    for (int i = 0; i < 4; i++) CHECK(pthread_create(&racers[i], NULL, racer_thread, ctx) == 0);

    /* Wait briefly for enumeration/racing to be active, then detach mid-flight. */
    usleep(30000);
    hv_libusb_shim_detach();
    /* Immediately free HvVirtioUsb: ASan catches ANY post-detach access or race. */
    mock_usb_free(usb);

    /* Keep racers hammering briefly while detached to verify safe NULL-device handling. */
    usleep(20000);
    atomic_store(&g_stop_racers, 1);
    for (int i = 0; i < 4; i++) pthread_join(racers[i], NULL);

    CHECK(atomic_load(&g_uaf_hits) == 0);
    fprintf(stderr, "install_teardown: cycle %d detached and freed cleanly\n", cycle);
}

int main(void) {
    libusb_context *ctx = NULL;
    CHECK(libusb_init(&ctx) == 0);
    run_cycle(ctx, 1);
    run_cycle(ctx, 2);
    libusb_exit(ctx);
    CHECK(atomic_load(&g_uaf_hits) == 0);
    if (failures) {
        fprintf(stderr, "install_teardown: %d failure(s)\n", failures);
        return 1;
    }
    puts("install_teardown: ok");
    return 0;
}

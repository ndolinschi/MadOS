#include "net_filter.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                            \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static void check_ip(const char *text, int lan, int may) {
    struct in_addr a;
    CHECK(inet_pton(AF_INET, text, &a.s_addr) == 1);
    uint32_t h = ntohl(a.s_addr);
    CHECK(hv_net_ipv4_guest_may_send(h, lan) == may);
}

static void test_ipv4_table(void) {
    static const char *const slirp_always[] = {"10.0.2.2", "10.0.2.3", "10.0.2.4", "10.0.2.15"};
    for (size_t i = 0; i < sizeof slirp_always / sizeof *slirp_always; i++)
        check_ip(slirp_always[i], 0, 1);

    static const char *const blocked_no_lan[] = {
        "10.1.0.1", "192.168.1.1", "172.16.0.1", "127.0.0.1", "169.254.1.1", "100.64.0.1", "198.18.0.1",
        "224.0.0.1", "255.255.255.255",
    };
    for (size_t i = 0; i < sizeof blocked_no_lan / sizeof *blocked_no_lan; i++)
        check_ip(blocked_no_lan[i], 0, 0);

    static const char *const internet[] = {"1.1.1.1", "8.8.8.8", "128.0.0.1", "198.20.0.1"};
    for (size_t i = 0; i < sizeof internet / sizeof *internet; i++)
        check_ip(internet[i], 0, 1);

    check_ip("192.168.0.1", 1, 1);
    check_ip("10.5.5.5", 1, 1);
}

static uint32_t udp_frame(uint8_t *f, const char *dest) {
    static const uint8_t macs[12] = {0x52, 0x55, 10, 0, 2, 2, 2, 0, 0, 0x12, 0x34, 0x56};
    memcpy(f, macs, 12);
    f[12] = 0x08;
    f[13] = 0;
    uint8_t *ip = f + 14;
    memset(ip, 0, 28);
    ip[0] = 0x45;
    ip[9] = 17;
    ip[2] = 0;
    ip[3] = 28;
    inet_pton(AF_INET, "10.0.2.15", ip + 12);
    inet_pton(AF_INET, dest, ip + 16);
    return 14u + 28u;
}

static void test_frames(void) {
    uint8_t frame[128];
    CHECK(!hv_net_guest_tx_should_drop(frame, udp_frame(frame, "1.1.1.1"), 0));
    CHECK(hv_net_guest_tx_should_drop(frame, udp_frame(frame, "192.168.1.1"), 0));
    CHECK(!hv_net_guest_tx_should_drop(frame, udp_frame(frame, "10.0.2.3"), 0));
    CHECK(!hv_net_guest_tx_should_drop(frame, udp_frame(frame, "192.168.1.1"), 1));
    frame[12] = 0x86;
    frame[13] = 0xdd;
    CHECK(hv_net_guest_tx_should_drop(frame, 64, 0));
    CHECK(!hv_net_guest_tx_should_drop(frame, 64, 1));
}

int main(void) {
    test_ipv4_table();
    test_frames();
    if (failures) {
        fprintf(stderr, "%d failures\n", failures);
        return 1;
    }
    puts("ok");
    return 0;
}
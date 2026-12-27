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

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }

static uint32_t udp_frame(uint8_t *f, const char *dest, unsigned sport, unsigned dport) {
    static const uint8_t macs[12] = {0x52, 0x55, 10, 0, 2, 2, 2, 0, 0, 0x12, 0x34, 0x56};
    memcpy(f, macs, 12);
    f[12] = 0x08;
    f[13] = 0;
    uint8_t *ip = f + 14;
    memset(ip, 0, 28);
    ip[0] = 0x45;
    ip[9] = 17;
    put16(ip + 2, 28);
    inet_pton(AF_INET, "10.0.2.15", ip + 12);
    inet_pton(AF_INET, dest, ip + 16);
    uint8_t *udp = ip + 20;
    put16(udp, sport);
    put16(udp + 2, dport);
    put16(udp + 4, 8);
    return 14u + 28u;
}

/* DHCP Discover: Ethernet, IPv4 0.0.0.0 -> 255.255.255.255, UDP 68 -> 67, BOOTP + magic cookie. */
static uint32_t dhcp_discover_frame(uint8_t *f) {
    static const uint8_t eth[14] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x52, 0x54, 0x00, 0x12, 0x34, 0x56, 0x08, 0x00};
    memcpy(f, eth, 14);
    uint8_t *ip = f + 14;
    memset(ip, 0, 20);
    ip[0] = 0x45;
    ip[8] = 64;
    ip[9] = 17;
    put16(ip + 2, 20 + 8 + 240);
    inet_pton(AF_INET, "0.0.0.0", ip + 12);
    inet_pton(AF_INET, "255.255.255.255", ip + 16);
    uint8_t *udp = ip + 20;
    put16(udp, 68);
    put16(udp + 2, 67);
    put16(udp + 4, 8 + 240);
    uint8_t *dhcp = udp + 8;
    memset(dhcp, 0, 240);
    dhcp[0] = 1; /* BOOTREQUEST */
    dhcp[1] = 1; /* ethernet */
    dhcp[2] = 6;
    dhcp[28] = 0x52;
    dhcp[29] = 0x54;
    dhcp[30] = 0x00;
    dhcp[31] = 0x12;
    dhcp[32] = 0x34;
    dhcp[33] = 0x56;
    dhcp[236] = 99;
    dhcp[237] = 130;
    dhcp[238] = 83;
    dhcp[239] = 99;
    return 14u + 20u + 8u + 240u;
}

static void test_frames(void) {
    uint8_t frame[400];
    CHECK(!hv_net_guest_tx_should_drop(frame, udp_frame(frame, "1.1.1.1", 5000, 53), 0));
    CHECK(hv_net_guest_tx_should_drop(frame, udp_frame(frame, "192.168.1.1", 5000, 53), 0));
    CHECK(!hv_net_guest_tx_should_drop(frame, udp_frame(frame, "10.0.2.3", 5000, 53), 0));
    CHECK(!hv_net_guest_tx_should_drop(frame, udp_frame(frame, "192.168.1.1", 5000, 53), 1));
    /* DHCP broadcast is allowed when LAN is off; other UDP to 255.255.255.255 is not. */
    CHECK(!hv_net_guest_tx_should_drop(frame, dhcp_discover_frame(frame), 0));
    CHECK(hv_net_guest_tx_should_drop(frame, udp_frame(frame, "255.255.255.255", 5000, 5000), 0));
    /* Truncated IPv4 must not bypass the filter. */
    uint32_t n = udp_frame(frame, "192.168.1.1", 5000, 53);
    CHECK(hv_net_guest_tx_should_drop(frame, n - 5, 0));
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
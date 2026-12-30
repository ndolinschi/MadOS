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
    for (size_t i = 0; i < sizeof slirp_always / sizeof *slirp_always; i++) {
        check_ip(slirp_always[i], 0, 1);
        check_ip(slirp_always[i], 1, 1);
    }

    static const char *const blocked_no_lan[] = {
        "10.0.2.1", "10.0.2.99", "10.1.0.1", "192.168.1.1", "172.16.0.1", "127.0.0.1", "127.1.2.3",
        "169.254.1.1", "100.64.0.1", "198.18.0.1", "224.0.0.1", "255.255.255.255",
    };
    for (size_t i = 0; i < sizeof blocked_no_lan / sizeof *blocked_no_lan; i++)
        check_ip(blocked_no_lan[i], 0, 0);

    static const char *const internet[] = {"1.1.1.1", "8.8.8.8", "128.0.0.1", "198.20.0.1"};
    for (size_t i = 0; i < sizeof internet / sizeof *internet; i++)
        check_ip(internet[i], 0, 1);

    check_ip("192.168.0.1", 1, 1);
    check_ip("10.5.5.5", 1, 1);
    check_ip("10.0.2.99", 1, 1);
    check_ip("127.0.0.1", 1, 0);
    check_ip("127.1.2.3", 1, 0);
}

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }

static uint32_t udp_frame(uint8_t *f, const char *src, const char *dest, unsigned sport, unsigned dport, unsigned payload) {
    static const uint8_t macs[12] = {0x52, 0x55, 10, 0, 2, 2, 2, 0, 0, 0x12, 0x34, 0x56};
    unsigned ip_total = 20 + 8 + payload;
    memcpy(f, macs, 12);
    f[12] = 0x08;
    f[13] = 0;
    uint8_t *ip = f + 14;
    memset(ip, 0, ip_total);
    ip[0] = 0x45;
    ip[9] = 17;
    put16(ip + 2, ip_total);
    inet_pton(AF_INET, src, ip + 12);
    inet_pton(AF_INET, dest, ip + 16);
    uint8_t *udp = ip + 20;
    put16(udp, sport);
    put16(udp + 2, dport);
    put16(udp + 4, 8 + payload);
    return 14u + ip_total;
}

static void dhcp_fill_bootp(uint8_t *dhcp) {
    memset(dhcp, 0, 240);
    dhcp[0] = 1;
    dhcp[1] = 1;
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
}

static uint32_t dhcp_discover_frame(uint8_t *f) {
    uint32_t n = udp_frame(f, "0.0.0.0", "255.255.255.255", 68, 67, 240);
    dhcp_fill_bootp(f + 14 + 20 + 8);
    return n;
}

static uint32_t arp_request_frame(uint8_t *f, const char *sender_ip, const char *target_ip) {
    memset(f, 0, 42);
    memset(f, 0xff, 6);
    f[12] = 0x08;
    f[13] = 0x06;
    uint8_t *arp = f + 14;
    arp[0] = 0;
    arp[1] = 1;
    arp[2] = 0x08;
    arp[3] = 0;
    arp[4] = 6;
    arp[5] = 4;
    arp[6] = 0;
    arp[7] = 1; /* request */
    arp[8] = 0x02;
    arp[9] = 0x00;
    arp[10] = 0x00;
    arp[11] = 0x12;
    arp[12] = 0x34;
    arp[13] = 0x56;
    inet_pton(AF_INET, sender_ip, arp + 14);
    inet_pton(AF_INET, target_ip, arp + 24);
    return 42;
}

static uint32_t ipv6_frame(uint8_t *f, const char *src, const char *dest) {
    static const uint8_t macs[12] = {0x52, 0x55, 10, 0, 2, 2, 2, 0, 0, 0x12, 0x34, 0x56};
    memset(f, 0, 14 + 40 + 10);
    memcpy(f, macs, 12);
    f[12] = 0x86;
    f[13] = 0xdd;
    uint8_t *ip6 = f + 14;
    ip6[0] = 0x60;
    ip6[5] = 10;
    ip6[6] = 17; /* UDP */
    ip6[7] = 64;
    CHECK(inet_pton(AF_INET6, src, ip6 + 8) == 1);
    CHECK(inet_pton(AF_INET6, dest, ip6 + 24) == 1);
    return 14u + 40u + 10u;
}

static void test_frames(void) {
    uint8_t frame[400];
    CHECK(!hv_net_guest_tx_should_drop(frame, udp_frame(frame, "10.0.2.15", "1.1.1.1", 5000, 443, 0), 0));
    CHECK(hv_net_guest_tx_should_drop(frame, udp_frame(frame, "10.0.2.15", "192.168.1.1", 5000, 53, 0), 0));
    CHECK(!hv_net_guest_tx_should_drop(frame, udp_frame(frame, "10.0.2.15", "10.0.2.3", 5000, 53, 0), 0));
    CHECK(hv_net_guest_tx_should_drop(frame, udp_frame(frame, "10.0.2.15", "10.0.2.1", 5000, 80, 0), 0));
    CHECK(hv_net_guest_tx_should_drop(frame, udp_frame(frame, "10.0.2.15", "10.0.2.99", 5000, 80, 0), 0));
    CHECK(!hv_net_guest_tx_should_drop(frame, udp_frame(frame, "10.0.2.15", "192.168.1.1", 5000, 53, 0), 1));
    CHECK(hv_net_guest_tx_should_drop(frame, udp_frame(frame, "10.0.2.15", "127.0.0.1", 5000, 80, 0), 1));
    CHECK(hv_net_guest_tx_should_drop(frame, udp_frame(frame, "10.0.2.15", "127.1.2.3", 5000, 80, 0), 1));

    uint32_t n = dhcp_discover_frame(frame);
    CHECK(!hv_net_guest_tx_should_drop(frame, n, 0));
    CHECK(hv_net_guest_tx_should_drop(frame, udp_frame(frame, "10.0.2.15", "255.255.255.255", 5000, 5000, 0), 0));

    /* Forged DHCP: short frame, inflated UDP length — must drop without reading past the buffer. */
    memset(frame, 0, sizeof frame);
    n = 42;
    frame[12] = 0x08;
    frame[13] = 0;
    uint8_t *ip = frame + 14;
    ip[0] = 0x45;
    ip[9] = 17;
    put16(ip + 2, 28);
    inet_pton(AF_INET, "0.0.0.0", ip + 12);
    inet_pton(AF_INET, "255.255.255.255", ip + 16);
    uint8_t *udp = ip + 20;
    put16(udp, 68);
    put16(udp + 2, 67);
    put16(udp + 4, 300);
    CHECK(hv_net_guest_tx_should_drop(frame, n, 0));

    /* Valid ARP for gateway and probe; LAN off. Loopback ARP dropped even when LAN is on. */
    CHECK(!hv_net_guest_tx_should_drop(frame, arp_request_frame(frame, "10.0.2.15", "10.0.2.2"), 0));
    CHECK(!hv_net_guest_tx_should_drop(frame, arp_request_frame(frame, "0.0.0.0", "10.0.2.15"), 0));
    CHECK(hv_net_guest_tx_should_drop(frame, arp_request_frame(frame, "10.0.2.15", "192.168.1.1"), 0));
    CHECK(hv_net_guest_tx_should_drop(frame, arp_request_frame(frame, "10.0.2.15", "10.0.2.99"), 0));
    CHECK(hv_net_guest_tx_should_drop(frame, arp_request_frame(frame, "10.0.2.15", "127.0.0.1"), 1));

    /* 802.1Q must not bypass (private IP hidden behind a tag). */
    n = udp_frame(frame, "10.0.2.15", "192.168.1.1", 5000, 53, 0);
    frame[12] = 0x81;
    frame[13] = 0x00;
    put16(frame + 14, 0);
    frame[16] = 0x08;
    frame[17] = 0x00;
    CHECK(hv_net_guest_tx_should_drop(frame, n + 4, 0));

    n = udp_frame(frame, "10.0.2.15", "192.168.1.1", 5000, 53, 0);
    CHECK(hv_net_guest_tx_should_drop(frame, n - 5, 0));

    /* IPv6: non-loopback follows lan_enabled; loopback and IPv4-mapped loopback always dropped. */
    n = ipv6_frame(frame, "2001:db8::2", "2001:db8::1");
    CHECK(hv_net_guest_tx_should_drop(frame, n, 0));
    CHECK(!hv_net_guest_tx_should_drop(frame, n, 1));
    CHECK(!hv_net_guest_tx_should_drop(frame, 14 + 40, 1));
    CHECK(hv_net_guest_tx_should_drop(frame, 14 + 39, 0));
    CHECK(hv_net_guest_tx_should_drop(frame, 14 + 39, 1));

    n = ipv6_frame(frame, "2001:db8::2", "::1");
    CHECK(hv_net_guest_tx_should_drop(frame, n, 0));
    CHECK(hv_net_guest_tx_should_drop(frame, n, 1));

    n = ipv6_frame(frame, "2001:db8::2", "::ffff:127.0.0.1");
    CHECK(hv_net_guest_tx_should_drop(frame, n, 0));
    CHECK(hv_net_guest_tx_should_drop(frame, n, 1));

    n = ipv6_frame(frame, "2001:db8::2", "::ffff:127.255.255.254");
    CHECK(hv_net_guest_tx_should_drop(frame, n, 1));

    n = ipv6_frame(frame, "2001:db8::2", "::ffff:1.1.1.1");
    CHECK(hv_net_guest_tx_should_drop(frame, n, 0));
    CHECK(!hv_net_guest_tx_should_drop(frame, n, 1));

    /* Malformed IPv6 version nibble must be dropped even when LAN is on. */
    n = ipv6_frame(frame, "2001:db8::2", "2001:db8::1");
    frame[14] = 0x40;
    CHECK(hv_net_guest_tx_should_drop(frame, n, 0));
    CHECK(hv_net_guest_tx_should_drop(frame, n, 1));

    /* Legacy QinQ (0x9100) and unknown EtherTypes must be dropped when LAN is off. */
    n = udp_frame(frame, "10.0.2.15", "192.168.1.1", 5000, 53, 0);
    frame[12] = 0x91;
    frame[13] = 0x00;
    CHECK(hv_net_guest_tx_should_drop(frame, n, 0));
    frame[12] = 0x88;
    frame[13] = 0xb5;
    CHECK(hv_net_guest_tx_should_drop(frame, 64, 0));

    /* Invalid IPv4 version nibble must be dropped even for an otherwise allowed destination. */
    n = udp_frame(frame, "10.0.2.15", "1.1.1.1", 5000, 443, 0);
    frame[14] = 0x65;
    CHECK(hv_net_guest_tx_should_drop(frame, n, 0));
}

static void test_guest_sequence_lan_off(void) {
    uint8_t frame[400];
    CHECK(!hv_net_guest_tx_should_drop(frame, dhcp_discover_frame(frame), 0));
    CHECK(!hv_net_guest_tx_should_drop(frame, arp_request_frame(frame, "10.0.2.15", "10.0.2.2"), 0));
    CHECK(!hv_net_guest_tx_should_drop(frame, udp_frame(frame, "10.0.2.15", "10.0.2.3", 5000, 53, 12), 0));
    CHECK(!hv_net_guest_tx_should_drop(frame, udp_frame(frame, "10.0.2.15", "93.184.216.34", 5000, 443, 0), 0));
}

int main(void) {
    test_ipv4_table();
    test_frames();
    test_guest_sequence_lan_off();
    if (failures) {
        fprintf(stderr, "%d failures\n", failures);
        return 1;
    }
    puts("ok");
    return 0;
}
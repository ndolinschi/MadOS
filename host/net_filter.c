#include "net_filter.h"

#include <arpa/inet.h>
#include <string.h>

#define ETHERTYPE_IP4 0x0800
#define ETHERTYPE_IP6 0x86dd
#define ETHERTYPE_ARP 0x0806

/* Slirp's 10.0.2.0/24 — DNS, gateway, shared folder, DHCP (host byte order). */
static int slirp_virtual_ipv4(uint32_t ip) { return (ip & 0xffffff00u) == 0x0a000200u; }

/* Like restore/curl public-only IPv4, plus VPN DNS ranges; does not use host interfaces. */
static int ipv4_noninternet(uint32_t ip) {
    static const struct {
        uint32_t net;
        int bits;
    } blocked[] = {
        {0x00000000, 8},
        {0x0a000000, 8},  /* private (10.0.2.0/24 carved out below) */
        {0x64400000, 10}, /* CGNAT / many VPN overlays */
        {0x7f000000, 8},
        {0xa9fe0000, 16}, /* link-local */
        {0xac100000, 12},
        {0xc0a80000, 16},
        {0xc6120000, 15}, /* 198.18.0.0/15 — common VPN "fake" answers */
        {0xe0000000, 3},  /* multicast, reserved, broadcast */
    };
    if (slirp_virtual_ipv4(ip)) return 0;
    for (size_t i = 0; i < sizeof blocked / sizeof blocked[0]; i++) {
        if (((ip ^ blocked[i].net) >> (32 - blocked[i].bits)) == 0) return 1;
    }
    return 0;
}

int hv_net_ipv4_guest_may_send(uint32_t ip_host, int lan_enabled) {
    if (lan_enabled) return 1;
    return !ipv4_noninternet(ip_host);
}

static int ipv4_dest_host(const uint8_t *frame, uint32_t len, uint32_t *ip_out) {
    if (len < 14 + 20 || frame[12] != 0x08 || frame[13] != 0) return -1;
    const uint8_t *ip = frame + 14;
    unsigned ihl = (unsigned)(ip[0] & 15) * 4u;
    if (ihl < 20 || len < 14u + ihl || len < 14u + ihl + 8u) return -1;
    uint32_t be;
    memcpy(&be, ip + 16, 4);
    *ip_out = ntohl(be);
    return 0;
}

static int arp_target_ipv4(const uint8_t *frame, uint32_t len, uint32_t *ip_out) {
    if (len < 42 || frame[12] != 0x08 || frame[13] != 0x06) return -1;
    if (frame[20] != 0 || frame[21] != 2) return -1; /* IPv4 ARP */
    uint32_t be;
    memcpy(&be, frame + 38, 4);
    *ip_out = ntohl(be);
    return 0;
}

int hv_net_guest_tx_should_drop(const uint8_t *frame, uint32_t len, int lan_enabled) {
    if (len < 14) return 1;
    unsigned et = (unsigned)frame[12] << 8 | frame[13];
    if (et == ETHERTYPE_IP6) return lan_enabled ? 0 : 1;
    if (et == ETHERTYPE_ARP) {
        uint32_t t;
        if (arp_target_ipv4(frame, len, &t) != 0) return 0;
        return hv_net_ipv4_guest_may_send(t, lan_enabled) ? 0 : 1;
    }
    if (et != ETHERTYPE_IP4) return 0;
    uint32_t dest;
    if (ipv4_dest_host(frame, len, &dest) != 0) return 0;
    return hv_net_ipv4_guest_may_send(dest, lan_enabled) ? 0 : 1;
}

int hv_net_guest_rx_should_drop(const uint8_t *frame, uint32_t len, int lan_enabled) {
    (void)frame;
    (void)len;
    (void)lan_enabled;
    return 0;
}
#include "net_filter.h"

#include <arpa/inet.h>
#include <string.h>

#define ETHERTYPE_IP4 0x0800
#define ETHERTYPE_IP6 0x86dd
#define ETHERTYPE_ARP 0x0806
#define ETHERTYPE_VLAN 0x8100
#define ETHERTYPE_QINQ 0x88a8

#define DHCP_BOOTP_MIN 240u /* BOOTP through DHCP magic cookie (byte 239) */

/* Slirp's virtual hosts: gateway, DNS, shared folder, guest DHCP (host byte order). */
static int slirp_virtual_ipv4(uint32_t ip) {
    return ip == 0x0a000202u || ip == 0x0a000203u || ip == 0x0a000204u || ip == 0x0a00020fu;
}

static int ipv4_loopback(uint32_t ip) { return (ip & 0xff000000u) == 0x7f000000u; }

/* Like restore/curl public-only IPv4, plus VPN DNS ranges; does not use host interfaces. */
static int ipv4_noninternet(uint32_t ip) {
    static const struct {
        uint32_t net;
        int bits;
    } blocked[] = {
        {0x00000000, 8},
        {0x0a000000, 8},  /* private (slirp virtual hosts carved out below) */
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
    if (ipv4_loopback(ip_host)) return 0;
    if (lan_enabled) return 1;
    return !ipv4_noninternet(ip_host);
}

/* L3 payload starts at 14 for untagged Ethernet. Tagged/VLAN returns -1 (drop). */
static int eth_l3_offset(const uint8_t *frame, uint32_t len, unsigned *et_out) {
    if (len < 14) return -1;
    unsigned et = (unsigned)frame[12] << 8 | frame[13];
    if (et == ETHERTYPE_VLAN || et == ETHERTYPE_QINQ) return -1;
    *et_out = et;
    return 14;
}

static int ipv4_dest_host_at(const uint8_t *frame, uint32_t len, unsigned l3, uint32_t *ip_out) {
    if (len < l3 + 20) return -1;
    const uint8_t *ip = frame + l3;
    if ((ip[0] >> 4) != 4) return -1;
    unsigned ihl = (unsigned)(ip[0] & 15) * 4u;
    if (ihl < 20 || len < l3 + ihl) return -1;
    uint32_t be;
    memcpy(&be, ip + 16, 4);
    *ip_out = ntohl(be);
    return 0;
}

static int arp_target_ipv4_at(const uint8_t *frame, uint32_t len, unsigned l3, uint32_t *ip_out) {
    if (len < l3 + 28) return -1;
    const uint8_t *arp = frame + l3;
    if (arp[0] != 0 || arp[1] != 1) return -1;       /* Ethernet */
    if (arp[2] != 0x08 || arp[3] != 0) return -1;    /* IPv4 */
    if (arp[4] != 6 || arp[5] != 4) return -1;
    unsigned op = (unsigned)arp[6] << 8 | arp[7];
    if (op != 1 && op != 2) return -1; /* request, reply */
    uint32_t be;
    memcpy(&be, arp + 24, 4);
    *ip_out = ntohl(be);
    return 0;
}

/* BOOTREQUEST from UDP/68 to UDP/67 at 255.255.255.255 (DHCP Discover/Request before a lease). */
static int ipv4_slirp_dhcp_client_at(const uint8_t *frame, uint32_t len, unsigned l3) {
    uint32_t dest;
    if (ipv4_dest_host_at(frame, len, l3, &dest) != 0 || dest != 0xffffffffu) return 0;
    const uint8_t *ip = frame + l3;
    unsigned ihl = (unsigned)(ip[0] & 15) * 4u;
    if (ip[9] != 17) return 0;
    unsigned ip_len = (unsigned)((ip[2] << 8) | ip[3]);
    if (ip_len < ihl + 8u || len < l3 + ip_len) return 0;
    unsigned ip_payload = ip_len - ihl;
    const uint8_t *udp = ip + ihl;
    if (ip_payload < 8) return 0;
    uint16_t sport = (uint16_t)(udp[0] << 8 | udp[1]);
    uint16_t dport = (uint16_t)(udp[2] << 8 | udp[3]);
    if (sport != 68 || dport != 67) return 0;
    unsigned udp_len = (unsigned)((udp[4] << 8) | udp[5]);
    if (udp_len < 8 + DHCP_BOOTP_MIN || udp_len > ip_payload) return 0;
    if (len < l3 + ihl + udp_len) return 0;
    const uint8_t *dhcp = udp + 8;
    if (dhcp[0] != 1 || dhcp[1] != 1 || dhcp[2] != 6) return 0;
    return dhcp[236] == 99 && dhcp[237] == 130 && dhcp[238] == 83 && dhcp[239] == 99;
}

static int ipv6_loopback_or_mapped(const uint8_t dst[16]) {
    static const uint8_t loopback[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    static const uint8_t v4mapped_prefix[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    if (memcmp(dst, loopback, 16) == 0) return 1;
    if (memcmp(dst, v4mapped_prefix, 12) == 0 && dst[12] == 127) return 1;
    return 0;
}

int hv_net_guest_tx_should_drop(const uint8_t *frame, uint32_t len, int lan_enabled) {
    if (len < 14) return 1;
    unsigned et;
    int l3 = eth_l3_offset(frame, len, &et);
    if (l3 < 0) return 1;
    if (et == ETHERTYPE_IP6) {
        if (len < (uint32_t)l3 + 40u) return 1;
        const uint8_t *ip6 = frame + l3;
        if ((ip6[0] >> 4) != 6) return 1;
        if (ipv6_loopback_or_mapped(ip6 + 24)) return 1;
        return lan_enabled ? 0 : 1;
    }
    if (et == ETHERTYPE_ARP) {
        uint32_t t;
        if (arp_target_ipv4_at(frame, len, (unsigned)l3, &t) != 0) return 1;
        return hv_net_ipv4_guest_may_send(t, lan_enabled) ? 0 : 1;
    }
    if (et != ETHERTYPE_IP4) return lan_enabled ? 0 : 1;
    uint32_t dest;
    if (ipv4_dest_host_at(frame, len, (unsigned)l3, &dest) != 0) return 1;
    if (!lan_enabled && ipv4_slirp_dhcp_client_at(frame, len, (unsigned)l3)) return 0;
    return hv_net_ipv4_guest_may_send(dest, lan_enabled) ? 0 : 1;
}

int hv_net_guest_rx_should_drop(const uint8_t *frame, uint32_t len, int lan_enabled) {
    (void)frame;
    (void)len;
    (void)lan_enabled;
    return 0;
}
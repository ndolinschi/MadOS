/* Guest egress policy for slirp-backed virtio-net (see net_filter.c). */
#ifndef NET_FILTER_H
#define NET_FILTER_H

#include <stdint.h>

/* IPv4 destination in host byte order. Slirp virtual 10.0.2.0/24 is always allowed. */
int hv_net_ipv4_guest_may_send(uint32_t ip_host, int lan_enabled);

/* 1 = drop an Ethernet frame the guest sent (before slirp_input). */
int hv_net_guest_tx_should_drop(const uint8_t *frame, uint32_t len, int lan_enabled);

/* 1 = drop a frame slirp would deliver to the guest (after NAT). */
int hv_net_guest_rx_should_drop(const uint8_t *frame, uint32_t len, int lan_enabled);

#endif
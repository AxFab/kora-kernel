/*
 *      This file is part of the KoraOS project.
 *  Copyright (C) 2015  <Fabien Bavent>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU Affero General Public License as
 *  published by the Free Software Foundation, either version 3 of the
 *  License, or (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU Affero General Public License for more details.
 *
 *  You should have received a copy of the GNU Affero General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 *   - - - - - - - - - - - - - - -
 */
#include <kernel/core.h>
#include "ip4.h"

/* Add some data to a sum, an odd byte is completed by a zero */
static uint32_t ip4_sum(uint32_t sum, const void *ptr, unsigned len)
{
    const uint8_t *data = ptr;
    for (unsigned i = 0; i + 1 < len; i += 2)
        sum += (data[i] << 8) | data[i + 1];
    if (len & 1)
        sum += data[len - 1] << 8;
    while (sum > 0xFFFF)
        sum = (sum >> 16) + (sum & 0xFFFF);
    return sum;
}

/* Compute the checksum of some data, it gives zero when they already hold a valid one */
uint16_t ip4_checksum(const void *ptr, unsigned len)
{
    return htons(~ip4_sum(0, ptr, len) & 0xFFFF);
}

/* Compute the checksum used by TCP and UDP, which covers both addresses */
uint16_t ip4_pseudo_checksum(const uint8_t *source, const uint8_t *target, int protocol, const void *ptr, unsigned len)
{
    uint32_t sum = protocol + len;
    sum = ip4_sum(sum, source, IP4_ALEN);
    sum = ip4_sum(sum, target, IP4_ALEN);
    return htons(~ip4_sum(sum, ptr, len) & 0xFFFF);
}

#define IP4_DONT_FRAGMENT 0x4000
#define IP4_FRAGMENT_MASK 0x3FFF // More fragments, and the offset

/* Write a IP header on the socket buffer */
int ip4_header(skb_t *skb, ip4_route_t *route, int protocol, unsigned length)
{
    assert(route && route->net && route->net->proto);
    // TODO -- Split into fragments
    if (length + sizeof(ip4_header_t) > skb->ifnet->mtu) {
        net_log(skb, "ipv4:Packet too big");
        return -1;
    }

    switch (route->net->protocol) {
    case NET_AF_ETH:
        if (eth_header(skb, route->addr, ETH_IP4) != 0)
            return -1;
        break;
    case NET_AF_LO:
        if (lo_header(skb, ETH_IP4, 0) != 0)
            return -1;
        break;
    default:
        net_log(skb, ":ipv4:Unknown protocol");
        return -1;
    }

    net_log(skb, ",ipv4");
    ip4_header_t *header = net_skb_reserve(skb, sizeof(ip4_header_t));
    if (header == NULL) {
        net_log(skb, ":Unexpected end of data");
        return -1;
    }

    ip4_master_t *master = ip4_readmaster(skb->ifnet->stack);
    memset(header, 0, sizeof(ip4_header_t));
    header->version = 4; // Ipv4
    header->header_length = 5; // No option
    header->service_type = 0; // No features
    header->length = htons(sizeof(ip4_header_t) + length);
    header->identifier = htons(atomic_xadd(&master->identifier, 1) & 0xFFFF);
    header->offset = htons(IP4_DONT_FRAGMENT);
    header->ttl = route->ttl;
    header->protocol = protocol;
    memcpy(header->source, route->src, IP4_ALEN);
    memcpy(header->target, route->ip, IP4_ALEN);

    header->checksum = ip4_checksum(header, sizeof(ip4_header_t));
    return 0;
}

/* Check a packet is for us */
static bool ip4_istarget(skb_t *skb, const ip4_header_t *header, bool *broadcast)
{
    ip4_subnet_t subnet;
    *broadcast = memcmp(header->target, mac_broadcast, IP4_ALEN) == 0;
    if (*broadcast || skb->ifnet->protocol == NET_AF_LO)
        return true;
    // Without an address, a DHCP server might use the one it will give us
    if (!ip4_getsubnet(skb->ifnet, &subnet))
        return header->protocol == IP4_UDP;
    *broadcast = memcmp(header->target, subnet.broadcast, IP4_ALEN) == 0;
    return *broadcast || memcmp(header->target, subnet.address, IP4_ALEN) == 0;
}

/* Handle the reception of an IP4 packet */
int ip4_receive(skb_t *skb)
{
    net_log(skb, ",ipv4");
    unsigned start = skb->pen;
    ip4_header_t *header = net_skb_reserve(skb, sizeof(ip4_header_t));
    if (header == NULL) {
        net_log(skb, ":Unexpected end of data");
        return -1;
    }

    unsigned hdlen = header->header_length * 4;
    unsigned length = ntohs(header->length);
    if (header->version != 4 || hdlen < sizeof(ip4_header_t) || length < hdlen || length > skb->length - start) {
        net_log(skb, ":Bad header");
        return -1;
    }

    if (ip4_checksum(header, hdlen) != 0) {
        net_log(skb, ":Bad checksum");
        return -1;
    }

    // Skip the options, and forget the padding of the small packets
    skb->pen = start + hdlen;
    skb->length = skb->size = start + length;
    length -= hdlen;

    // TODO -- Put the fragments back together
    if (ntohs(header->offset) & IP4_FRAGMENT_MASK) {
        net_log(skb, ":Unsupported fragment");
        return -1;
    }

    // TODO -- If router is configure, reroute the package (TTL-1)
    bool broadcast;
    if (!ip4_istarget(skb, header, &broadcast)) {
        net_log(skb, ":Wrong recipient");
        return -1;
    }

    memcpy(&skb->addr[skb->addrlen], header->source, IP4_ALEN);
    skb->addrlen += IP4_ALEN;

    // TODO -- Check if ithat's a raw socket

    // Transfer to upper layer protocol
    switch (header->protocol) {
    case IP4_TCP:
        return tcp_receive(skb, header, length);
    case IP4_UDP:
        return udp_receive(skb, header, length);
    case IP4_ICMP:
        return icmp_receive(skb, header, length, broadcast);
    default:
        net_log(skb, ":Unknown protocol");
        return -1;
    }
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

int ip4_socket(socket_t *sock, int method)
{
    return -1;
}

long ip4_socket_send(socket_t *sock, const uint8_t *addr, const char *buf, size_t len, int flags)
{
    return -1;
}

long ip4_socket_recv(socket_t *sock, uint8_t *addr, char *buf, size_t len, int flags)
{
    return -1;
}


int ip4_clear(netstack_t * stack, ifnet_t * ifnet)
{
    ip4_master_t *master = ip4_readmaster(stack);
    ip4_info_t *info = ip4_readinfo(ifnet);
    if (info->qry_arps.count_ > 0)
        return -1; // TODO -- Forget them all...
    if (info->qry_pings.count_ > 0)
        return -1; // TODO -- Forget them all...
    if (info->dhcp != NULL)
        dhcmp_clear(ifnet, info);

    ip4_unsetip(ifnet);
    char key[24];
    int lg = snprintf(key, 24, "%s.%d", ifnet->proto->name, ifnet->idx);
    splock_lock(&master->lock);
    hmp_remove(&master->ifinfos, key, lg);
    splock_unlock(&master->lock);
    mtx_destroy(&info->qry_lock);
    cnd_destroy(&info->qry_cnd);
    kfree(info);
    return 0;
}

/* Look at the delays of the protocols */
static void ip4_tick(netstack_t *stack)
{
    splock_lock(&stack->lock);
    ifnet_t *net = ll_first(&stack->list, ifnet_t, node);
    splock_unlock(&stack->lock);
    while (net) {
        if (net->flags & NET_CONNECTED)
            dhcp_tick(net);
        splock_lock(&stack->lock);
        net = ll_next(&net->node, ifnet_t, node);
        splock_unlock(&stack->lock);
    }
}

/* Fill-out the prototype structure for IP4 */
void ip4_proto(nproto_t *proto)
{
    proto->addrlen = 6;
    proto->name = "ipv4";
    proto->socket = ip4_socket;
    // proto->bind = ip4_tcp_bind;
    // proto->connect = ip4_tcp_connect;
    proto->send = ip4_socket_send;
    proto->recv = ip4_socket_recv;
    proto->clear = ip4_clear;
    proto->tick = ip4_tick;
    // proto->close = ip4_tcp_close;
}

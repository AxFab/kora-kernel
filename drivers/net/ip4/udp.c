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
#include "ip4.h"

typedef struct udp_header udp_header_t;

PACK(struct udp_header {
    uint16_t src_port;
    uint16_t dest_port;
    uint16_t length;
    uint16_t checksum;
});

/* Look for an ephemeral port on UDP */
uint16_t udp_ephemeral_port(socket_t *sock)
{
    ip4_master_t *master = ip4_readmaster(sock->stack);
    return ip4_ephemeral_port(master, &master->udp_ports, sock);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

/* Write an UDP header on a packet using the provided parameters */
int udp_header(skb_t *skb, ip4_route_t *route, unsigned length, uint16_t rport, uint16_t lport)
{
    if (ip4_header(skb, route, IP4_UDP, length + sizeof(udp_header_t)) != 0)
        return -1;

    net_log(skb, ",udp");
    udp_header_t *header = net_skb_reserve(skb, sizeof(udp_header_t));
    if (header == NULL) {
        net_log(skb, ":Unexpected end of data");
        return -1;
    }

    header->src_port = htons(lport);
    header->dest_port = htons(rport);
    header->length = htons(length + sizeof(udp_header_t));
    header->checksum = 0;
    return 0;
}

/* Compute UDP checksum, once the data are written */
void udp_checksum(skb_t *skb, ip4_route_t *route, unsigned length)
{
    if (skb->err)
        return;
    length += sizeof(udp_header_t);
    udp_header_t *header = (void *)&skb->buf[skb->pen - length];
    header->checksum = 0;
    header->checksum = ip4_pseudo_checksum(route->src, route->ip, IP4_UDP, header, length);
    if (header->checksum == 0) // Zero means there is no checksum
        header->checksum = 0xFFFF;
}

/* Handle the reception of a UDP packet */
int udp_receive(skb_t *skb, const ip4_header_t *ip, unsigned length)
{
    net_log(skb, ",udp");
    udp_header_t *header = net_skb_reserve(skb, sizeof(udp_header_t));
    if (header == NULL) {
        net_log(skb, ":Unexpected end of data");
        return -1;
    }

    unsigned lg = ntohs(header->length);
    if (lg < sizeof(udp_header_t) || lg > length) {
        net_log(skb, ":Unexpected packet length");
        return -1;
    }
    if (header->checksum != 0 && ip4_pseudo_checksum(ip->source, ip->target, IP4_UDP, header, lg) != 0) {
        net_log(skb, ":Bad checksum");
        return -1;
    }
    length = lg - sizeof(udp_header_t);
    skb->length = skb->size = skb->pen + length;

    uint16_t port = ntohs(header->dest_port);
    ip4_info_t *info = ip4_readinfo(skb->ifnet);
    if ((port == IP4_PORT_DHCP && info->use_dhcp) || (port == IP4_PORT_DHCP_SRV && info->use_dhcp_server))
        return dhcp_receive(skb, length);

    memcpy(&skb->addr[skb->addrlen], &header->src_port, sizeof(uint16_t));
    skb->addrlen += sizeof(uint16_t);

    ip4_master_t *master = ip4_readmaster(skb->ifnet->stack);
    socket_t *sock = ip4_lookfor_socket(master, &master->udp_ports, ip->target, port, &skb->addr[skb->addrlen - 6]);
    if (sock == NULL) {
        net_log(skb, ":Nobody on this port");
        return -1;
    }

    int ret = net_socket_push(sock, skb);
    if (ret != 0)
        net_log(skb, ":Queue is full");
    net_socket_release(sock);
    return ret;
}

int udp_socket_bind(socket_t *sock, const uint8_t *addr, size_t len)
{
    if (len < 6)
        return -1;
    ip4_master_t *master = ip4_readmaster(sock->stack);
    return ip4_socket_bind(master, &master->udp_ports, sock, addr);
}


int udp_socket_accept(socket_t *sock, socket_t *model, skb_t *skb)
{
    ip4_master_t *master = ip4_readmaster(sock->stack);
    return ip4_socket_accept(master, &master->udp_ports, sock, model, skb);
}

int udp_socket_connect(socket_t *sock, const uint8_t *addr, size_t len)
{
    // Nothing is sent, just check this is a valid address
    static const uint8_t none[IP4_ALEN] = { 0 };
    if (len < 6 || memcmp(addr, none, IP4_ALEN) == 0 || (addr[4] == 0 && addr[5] == 0))
        return -1;
    return 0;
}

/* Send a single datagram */
long udp_socket_send(socket_t *sock, const uint8_t *addr, const char *buf, size_t len, int flags)
{
    assert(sock && addr && (buf || len == 0));
    uint16_t rport = (addr[4] << 8) | addr[5];
    if (rport == 0 || len > 0xFFFF)
        return -1;

    // Look for a route
    ip4_route_t route;
    if (ip4_find_route(sock->stack, &route, addr) != 0)
        return -1;
    if (!(sock->flags & NET_ADDR_BINDED) && udp_ephemeral_port(sock) == 0)
        return -1;
    uint16_t lport = (sock->laddr[4] << 8) | sock->laddr[5];

    // It's refused when bigger than the MTU
    skb_t *skb = net_packet(route.net);
    if (udp_header(skb, &route, len, rport, lport) != 0)
        return net_skb_trash(skb);
    net_skb_write(skb, buf, len);
    udp_checksum(skb, &route, len);
    return net_skb_send(skb) != 0 ? -1 : (long)len;
}

/* Receive a single datagram, what doesn't fit on the buffer is lost */
long udp_socket_recv(socket_t *sock, uint8_t *addr, char *buf, size_t len, int flags)
{
    skb_t *skb = NULL;
    while (skb == NULL) {
        skb = net_socket_pull(sock, NULL, 0, -1);
        if (skb == NULL && (sock->flags & NET_SOCK_CLOSED))
            return -1;
    }

    long lg = MIN(len, skb->length - skb->pen);
    net_skb_read(skb, buf, lg);
    memcpy(addr, &skb->addr[skb->addrlen - 6], 6);
    kfree(skb);
    return lg;
}

int udp_socket_close(socket_t *sock)
{
    if ((sock->flags & NET_ADDR_BINDED) == 0)
        return 0;
    ip4_master_t *master = ip4_readmaster(sock->stack);
    return ip4_socket_close(master, &master->udp_ports, sock);
}

/* Fill-out the prototype structure for UDP */
void udp_proto(nproto_t* proto)
{
    proto->addrlen = 6;
    proto->name = "udp/ipv4";
    proto->bind = udp_socket_bind;
    proto->connect = udp_socket_connect;
    proto->accept = udp_socket_accept;
    proto->send = udp_socket_send;
    proto->recv = udp_socket_recv;
    proto->close = udp_socket_close;
}

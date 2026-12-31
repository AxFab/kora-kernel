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
#include <kernel/threads.h>
#include <kernel/core.h>
#include <stddef.h>

typedef struct icmp_header icmp_header_t;

PACK(struct icmp_header {
    uint8_t type;
    uint8_t code;
    uint16_t checksum;
    uint32_t data;
});

#define ICMP_PONG 0
#define ICMP_PING 8

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

/* Build and send an ICMP packet, its content comes from a buffer or from a received packet */
static int icmp_packet(ip4_route_t *route, int type, int code, uint32_t data, net_iter_t *iter, skb_t *source, unsigned len)
{
    icmp_header_t header = { .type = type, .code = code, .data = data, .checksum = 0 };
    ip4_payload_t payload = {
        .protocol = IP4_ICMP,
        .header = &header,
        .header_length = sizeof(header),
        .checksum = offsetof(icmp_header_t, checksum),
        .iter = iter,
        .skb = source,
        .length = len,
    };
    return ip4_send(route, &payload);
}

/* Handle an ICMP package and respond if required */
int icmp_receive(skb_t *skb, const ip4_header_t *ip, unsigned length, bool broadcast)
{
    assert(skb && skb->ifnet);
    net_log(skb, ",icmp");
    icmp_header_t *header = net_skb_reserve(skb, sizeof(icmp_header_t));
    if (header == NULL || length < sizeof(icmp_header_t)) {
        net_log(skb, ":Unexpected end of data");
        return -1;
    }

    if (ip4_skb_checksum(NULL, 0, skb, header, length) != 0) {
        net_log(skb, ":Bad checksum");
        return -1;
    }

    length -= sizeof(icmp_header_t);
    ip4_info_t *info = ip4_readinfo(skb->ifnet);

    // Never respond to a broadcast, everybody would do so
    if (header->type == ICMP_PING && !broadcast) {
        ip4_route_t route;
        memset(&route, 0, sizeof(route));
        memcpy(route.ip, ip->source, IP4_ALEN);
        memcpy(route.src, ip->target, IP4_ALEN);
        route.net = skb->ifnet;
        route.ttl = info->ttl;
        if (route.net->protocol == NET_AF_ETH)
            memcpy(route.addr, skb->addr, ETH_ALEN);
        icmp_packet(&route, ICMP_PONG, 0, header->data, NULL, skb, length);

    } else if (header->type == ICMP_PONG) {
        net_qry_t *qry;
        mtx_lock(&info->qry_lock);
        for ll_each(&info->qry_pings, qry, net_qry_t, lnode) {
            if (qry->key == header->data)
                break;
        }
        if (qry != NULL) {
            // Check the payload!
            ll_remove(&info->qry_pings, &qry->lnode);
            qry->elapsed = xtime_read(XTIME_CLOCK) - qry->start;
            uint8_t res[NET_MAX_RESPONSE];
            unsigned lg = MIN(length, NET_MAX_RESPONSE);
            net_skb_read(skb, res, lg);
            qry->success = qry->len == length && memcmp(qry->res, res, lg) == 0;
            qry->len = lg;
            memcpy(qry->res, res, lg);
            qry->received = true;
            cnd_broadcast(&info->qry_cnd);
        }
        mtx_unlock(&info->qry_lock);
    }

    net_skb_free(skb);
    return 0;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

/* Send a PING request to the following IP route, `icmp_wait` must follow if there is a query */
int icmp_ping(ip4_route_t *route, const char *buf, unsigned len, net_qry_t *qry)
{
    if (route == NULL || route->net == NULL)
        return -1;
    uint16_t seq = 1;
    uint32_t data = rand16() | (htons(seq) << 16);
    ip4_info_t *info = ip4_readinfo(route->net);

    if (qry != NULL) {
        // The start of the payload is kept in order to check the response
        memset(qry, 0, sizeof(net_qry_t));
        qry->start = xtime_read(XTIME_CLOCK);
        qry->len = len;
        memcpy(qry->res, buf, MIN(len, NET_MAX_RESPONSE));
        qry->key = data;
        mtx_lock(&info->qry_lock);
        ll_append(&info->qry_pings, &qry->lnode);
        mtx_unlock(&info->qry_lock);
    }

    iovec_t iov = { .buf = (char *)buf, .len = len };
    net_iter_t iter = { .iov = &iov, .count = 1 };
    if (icmp_packet(route, ICMP_PING, 0, data, &iter, NULL, len) == 0)
        return 0;
    if (qry != NULL)
        ip4_qry_wait(info, &info->qry_pings, qry, 0);
    return -1;
}

/* Wait for the response of a PING request, and forget the query */
int icmp_wait(ip4_route_t *route, net_qry_t *qry, xtime_t delay)
{
    ip4_info_t *info = ip4_readinfo(route->net);
    return ip4_qry_wait(info, &info->qry_pings, qry, delay);
}

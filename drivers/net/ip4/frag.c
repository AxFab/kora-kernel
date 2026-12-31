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

/* Fragments of the received packets, until the last one comes. Everything here is
 * done by the deamon, so it only keeps some packets and never waits for them.
 *
 * Anybody can send wrong fragments, on purpose to use all our memory: there is a
 * limit for all of them together, and the oldest packets are forgotten first. Two
 * fragments which overlap are never valid, that's used to fool the firewalls. */
#define IP4_FRAGMENTS_MEMORY 0x40000 // 256 Kb
#define IP4_FRAGMENTS_DELAY SEC_TO_USEC(30)

typedef struct ip4_packet ip4_packet_t;

struct ip4_packet {
    llnode_t node;
    ifnet_t *ifnet;
    uint8_t source[IP4_ALEN];
    uint8_t target[IP4_ALEN];
    uint16_t identifier;
    uint8_t protocol;
    xtime_t start;
    unsigned length; // Zero until we get the last fragment
    unsigned received;
    size_t memory;
    llhead_t parts; // Sorted by `offset`
};

static void ip4_forget_packet(ip4_master_t *master, ip4_packet_t *packet)
{
    skb_t *skb;
    ll_remove(&master->fragments, &packet->node);
    master->fragments_memory -= packet->memory;
    while ((skb = ll_dequeue(&packet->parts, skb_t, node)) != NULL) {
        skb->ifnet->rx_dropped++;
        net_skb_free(skb);
    }
    kfree(packet);
}

/* Forget the fragments which wait for too long, or those of an interface */
void ip4_drop_fragments(ip4_master_t *master, ifnet_t *ifnet)
{
    xtime_t now = xtime_read(XTIME_CLOCK);
    mtx_lock(&master->flock);
    ip4_packet_t *packet = ll_first(&master->fragments, ip4_packet_t, node);
    while (packet) {
        ip4_packet_t *next = ll_next(&packet->node, ip4_packet_t, node);
        // The clock might have been changed
        bool expired = now - packet->start > IP4_FRAGMENTS_DELAY || now < packet->start;
        if (ifnet != NULL ? packet->ifnet == ifnet : expired)
            ip4_forget_packet(master, packet);
        packet = next;
    }
    mtx_unlock(&master->flock);
}

/* Look for the packet of a fragment, or start a new one */
static ip4_packet_t *ip4_find_packet(ip4_master_t *master, ifnet_t *ifnet, const ip4_header_t *header)
{
    ip4_packet_t *packet;
    for ll_each(&master->fragments, packet, ip4_packet_t, node) {
        if (packet->identifier == header->identifier && packet->protocol == header->protocol && packet->ifnet == ifnet
            && memcmp(packet->source, header->source, IP4_ALEN) == 0 && memcmp(packet->target, header->target, IP4_ALEN) == 0)
            return packet;
    }

    packet = kalloc(sizeof(ip4_packet_t));
    packet->ifnet = ifnet;
    packet->identifier = header->identifier;
    packet->protocol = header->protocol;
    memcpy(packet->source, header->source, IP4_ALEN);
    memcpy(packet->target, header->target, IP4_ALEN);
    packet->start = xtime_read(XTIME_CLOCK);
    packet->memory = sizeof(ip4_packet_t);
    master->fragments_memory += packet->memory;
    ll_append(&master->fragments, &packet->node);
    return packet;
}

/* Insert a fragment at its place, most of the time that's the end. Returns 1 when we
 * have it already, or -1 if it can't belong to this packet. */
static int ip4_insert_fragment(ip4_packet_t *packet, skb_t *skb, unsigned length, bool more)
{
    unsigned end = skb->offset + length;
    skb_t *previous = ll_last(&packet->parts, skb_t, node);
    // Nothing comes after the last one
    if (packet->length != 0 && (more ? end >= packet->length : end != packet->length))
        return -1;
    if (!more && previous != NULL && previous->offset >= end)
        return -1;

    while (previous != NULL && previous->offset > skb->offset)
        previous = ll_previous(&previous->node, skb_t, node);
    skb_t *next = previous != NULL ? ll_next(&previous->node, skb_t, node) : ll_first(&packet->parts, skb_t, node);

    if (previous != NULL) {
        unsigned limit = previous->offset + previous->length - previous->pen;
        if (previous->offset == skb->offset && limit == end)
            return 1;
        if (limit > skb->offset)
            return -1;
    }
    if (next != NULL && next->offset < end)
        return -1;

    skb->node.prev_ = previous != NULL ? &previous->node : NULL;
    skb->node.next_ = next != NULL ? &next->node : NULL;
    if (previous != NULL)
        previous->node.next_ = &skb->node;
    else
        packet->parts.first_ = &skb->node;
    if (next != NULL)
        next->node.prev_ = &skb->node;
    else
        packet->parts.last_ = &skb->node;
    packet->parts.count_++;
    if (!more)
        packet->length = end;
    packet->received += length;
    return 0;
}

/* Keep a fragment until the others come, or returns -1 to let the caller free it. With
 * the last one, `whole` is the first fragment which holds the others. */
int ip4_reassemble(skb_t *skb, const ip4_header_t *header, unsigned length, skb_t **whole)
{
    *whole = NULL;
    uint16_t field = ntohs(header->offset);
    bool more = field & IP4_MORE_FRAGMENTS;
    skb->offset = (field & IP4_OFFSET_MASK) * 8;
    if (length == 0 || (more && length % 8 != 0) || skb->offset + length > IP4_MAX_LENGTH - sizeof(ip4_header_t)) {
        net_log(skb, ":Bad fragment");
        return -1;
    }

    ip4_master_t *master = ip4_readmaster(skb->ifnet->stack);
    mtx_lock(&master->flock);
    ip4_packet_t *packet = ip4_find_packet(master, skb->ifnet, header);
    int ret = ip4_insert_fragment(packet, skb, length, more);
    if (ret != 0) {
        net_log(skb, ret > 0 ? ":Fragment already there" : ":Overlapped fragment");
        if (ret < 0)
            ip4_forget_packet(master, packet);
        mtx_unlock(&master->flock);
        return -1;
    }

    size_t memory = sizeof(skb_t) + skb->size;
    packet->memory += memory;
    master->fragments_memory += memory;
    if (packet->received == packet->length) {
        // There is no hole, as nothing overlaps
        *whole = ll_take(&packet->parts, skb_t, node);
        (*whole)->parts = packet->parts;
        llist_init(&packet->parts);
        ip4_forget_packet(master, packet);
    }

    while (master->fragments_memory > IP4_FRAGMENTS_MEMORY)
        ip4_forget_packet(master, ll_first(&master->fragments, ip4_packet_t, node));
    mtx_unlock(&master->flock);
    return 0;
}

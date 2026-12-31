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
#include <kernel/net.h>
#include <kernel/stdc.h>
#include <kora/mcrs.h>

/* Create a new tx packet */
skb_t *net_packet(ifnet_t *net)
{
    if (net == NULL)
        return NULL;
    int len = net->mtu + NET_MAX_HEADER;
    skb_t *skb = kalloc(sizeof(skb_t) + len);
    skb->ifnet = net;
    skb->size = len;
    return skb;
}

/* Create a new rx packet and push it into received queue */
void net_skb_recv(ifnet_t *net, uint8_t *buf, unsigned len)
{
    assert(net != NULL && net->stack != NULL && buf != NULL);
    netstack_t *stack = net->stack;
    if (stack->rx_list.count_ >= NET_MAX_QUEUE) {
        net->rx_dropped++;
        return;
    }
    skb_t *skb = kalloc(sizeof(skb_t) + len);
    skb->size = len;
    skb->ifnet = net;
    memcpy(skb->buf, buf, len);
    skb->length = len;
    skb->protocol = net->protocol;
    net->rx_packets++;
    net->rx_bytes += len;

    // Push on packets queue
    splock_lock(&stack->rx_lock);
    ll_enqueue(&stack->rx_list, &skb->node);
    splock_unlock(&stack->rx_lock);
    sem_release(&stack->rx_sem);
}

/* Send a tx packet to the network card */
int net_skb_send(skb_t *skb)
{
    assert(skb && skb->ifnet);
    assert(skb->ifnet->ops && skb->ifnet->ops->send);
    if (skb->err)
        return net_skb_trash(skb);
    skb->ifnet->tx_packets++;
    int ret = skb->ifnet->ops->send(skb->ifnet, skb);
    if (ret != 0)
        skb->ifnet->tx_errors++;
    else
        skb->ifnet->tx_bytes += skb->length;
    net_skb_free(skb);
    return ret;
}

/* Trash a faulty tx packet */
int net_skb_trash(skb_t *skb)
{
    assert(skb && skb->ifnet);
    assert(skb->data == NULL);
    kprintf(KL_NET, "Error on packet %s \n", skb->log);
    skb->ifnet->tx_packets++;
    skb->ifnet->tx_dropped++;
    net_skb_free(skb);
    return -1;
}

/* Release a packet with all its parts */
void net_skb_free(skb_t *skb)
{
    skb_t *part;
    while ((part = ll_dequeue(&skb->parts, skb_t, node)) != NULL)
        kfree(part);
    kfree(skb);
}

/* Length of what is still to be read, with all the parts */
unsigned net_skb_left(skb_t *skb)
{
    unsigned left = skb->length > skb->pen ? skb->length - skb->pen : 0;
    skb_t *part;
    for ll_each(&skb->parts, part, skb_t, node)
        left += part->length - part->pen;
    return left;
}

/* Get the next bytes of a packet, `len` is reduced to what can be read at once */
static void *net_skb_next(skb_t *skb, unsigned *len)
{
    skb_t *part = skb;
    if (skb->pen >= skb->length) {
        for ll_each(&skb->parts, part, skb_t, node) {
            if (part->pen < part->length)
                break;
        }
    }
    assert(part != NULL);
    *len = MIN(*len, part->length - part->pen);
    part->pen += *len;
    return &part->buf[part->pen - *len];
}

/* Read data from a packet */
int net_skb_read(skb_t *skb, void *buf, unsigned len)
{
    assert(skb && skb->ifnet);
    if (skb->err)
        return -1;
    if (net_skb_left(skb) < len) {
        skb->err |= NET_OVERFILL;
        return -1;
    }

    char *dst = buf;
    while (len > 0) {
        unsigned lg = len;
        void *src = net_skb_next(skb, &lg);
        memcpy(dst, src, lg);
        dst += lg;
        len -= lg;
    }
    return 0;
}

/* Read data from a packet into the buffers of a message */
int net_skb_copy(skb_t *skb, net_iter_t *iter, unsigned len)
{
    assert(skb && len <= net_skb_left(skb));
    while (len > 0) {
        unsigned lg = len;
        void *src = net_skb_next(skb, &lg);
        if (net_iter_write(iter, src, lg) != 0)
            return -1;
        len -= lg;
    }
    return 0;
}

/* Write data on a packet */
int net_skb_write(skb_t *skb, const void *buf, unsigned len)
{
    assert(skb && skb->ifnet);
    if (skb->err)
        return -1;
    if (skb->pen + len > skb->size) {
        skb->err |= NET_OVERFILL;
        return -1;
    }

    memcpy(&skb->buf[skb->pen], buf, len);
    skb->pen += len;
    if (skb->pen > skb->length)
        skb->length = skb->pen;
    return 0;
}


/* Get pointer on data from a packet and move cursor. `size` is the length of a
 * received packet, the protocols reduce both when there is some padding. */
void *net_skb_reserve(skb_t *skb, unsigned len)
{
    assert(skb && skb->ifnet);
    if (skb->err)
        return NULL;
    if (skb->pen + len > skb->size) {
        skb->err |= NET_OVERFILL;
        return NULL;
    }

    void *ptr = &skb->buf[skb->pen];
    skb->pen += len;
    if (skb->pen > skb->length)
        skb->length = skb->pen;
    return ptr;
}

EXPORT_SYMBOL(net_packet, 0);
EXPORT_SYMBOL(net_skb_recv, 0);
EXPORT_SYMBOL(net_skb_send, 0);
EXPORT_SYMBOL(net_skb_trash, 0);
EXPORT_SYMBOL(net_skb_read, 0);
EXPORT_SYMBOL(net_skb_left, 0);
EXPORT_SYMBOL(net_skb_copy, 0);
EXPORT_SYMBOL(net_skb_free, 0);
EXPORT_SYMBOL(net_skb_write, 0);
EXPORT_SYMBOL(net_skb_reserve, 0);

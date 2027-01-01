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
#include <stdio.h>
#include <stdlib.h>
#include <kernel/net.h>
#include <kernel/threads.h>
#include <kernel/core.h>


typedef struct subnet subnet_t;

struct subnet
{
    size_t len;
    ifnet_t *slots[0];
};

netstack_t *lan_init(const char *name, int cards);
int lan_connect(subnet_t *subnet, ifnet_t *ifnet);
int lan_disconnect(subnet_t *subnet, ifnet_t *ifnet);
void lan_lose(int count);
void lan_shuffle(int count, int copies);
void lan_noise(int lost, int late);
int lan_fuzz(subnet_t *subnet, int count, unsigned seed);
void eth_setup(netstack_t *);
int ip4_start(netstack_t *);

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
#define ETH_ALEN 6

// The last packets, used as models for the malformed ones
#define LAN_SAVED 32
#define LAN_MAX_PACKET 1600

static struct {
    unsigned length;
    uint8_t buf[LAN_MAX_PACKET];
} lan_saved[LAN_SAVED];
static int lan_count = 0;
static int lan_lost = 0; // Number of packets to lose

// Packets to send later, in another order
#define LAN_SHUFFLED 64
static skb_t *lan_shuffled[LAN_SHUFFLED];
static int lan_shuffle_count = 0;
static int lan_shuffle_wait = 0;
static int lan_shuffle_copies = 0;

// Chances to lose a packet, or to send it after the next one (%)
static int lan_noise_lost = 0;
static int lan_noise_late = 0;
static skb_t *lan_late = NULL;

// The devices are used by the deamon of each stack
static mtx_t lan_lock;
static once_flag lan_once = ONCE_FLAG_INIT;

static void lan_lock_init()
{
    mtx_init(&lan_lock, mtx_plain);
}

/* Fake ethernet controller, method called to check connection */
void fake_eth_link(ifnet_t *net)
{
    net->flags |= NET_CONNECTED;
    net_event(net, NET_EV_LINK, 0);
}

void fake_eth_unlink(ifnet_t *net)
{
    net->flags &= ~NET_CONNECTED;
    net_event(net, NET_EV_UNLINK, 0);
}

int fake_eth_close(ifnet_t *net)
{
    if (net->drv_data != NULL)
        lan_disconnect(net->drv_data, net);
    return 0;
}

/* Everybody else receives this packet */
static void lan_dispatch(subnet_t *subnet, skb_t *skb)
{
    for (unsigned i = 0; i < subnet->len; ++i) {
        if (subnet->slots[i] && subnet->slots[i] != skb->ifnet)
            net_skb_recv(subnet->slots[i], skb->buf, skb->length);
    }
}

/* Keep a packet, then send them all with the last one */
static void lan_mix(subnet_t *subnet, skb_t *skb)
{
    skb_t *copy = malloc(sizeof(skb_t) + skb->length);
    memcpy(copy, skb, sizeof(skb_t) + skb->length);
    lan_shuffled[lan_shuffle_count++] = copy;
    if (lan_shuffle_count < lan_shuffle_wait)
        return;
    for (int i = 0; i < lan_shuffle_copies; ++i)
        lan_dispatch(subnet, lan_shuffled[rand() % (lan_shuffle_count - 1)]);
    while (lan_shuffle_count > 0) {
        int idx = rand() % lan_shuffle_count;
        copy = lan_shuffled[idx];
        lan_shuffled[idx] = lan_shuffled[--lan_shuffle_count];
        lan_dispatch(subnet, copy);
        free(copy);
    }
    lan_shuffle_wait = 0;
}

/* Fake ethernet controller, method to send a packet */
static int fake_eth_send(ifnet_t *net, skb_t *skb)
{
    if ((net->flags & NET_CONNECTED) == 0) {
        printf("Tx %s: %s : disconnected\n", net->stack->hostname, skb->log);
        return -1;
    }

    // kdump2(skb->buf, skb->length);
    mtx_lock(&lan_lock);
    subnet_t *subnet = (subnet_t *)net->drv_data;
    if (subnet == NULL) {
        mtx_unlock(&lan_lock);
        return -1;
    }

    bool lost = lan_lost > 0;
    if (lost)
        lan_lost--;
    else
        lost = rand() % 100 < lan_noise_lost;
    printf("Tx %s: %s%s\n", net->stack->hostname, skb->log, lost ? " (lost)" : "");
    if (skb->length <= LAN_MAX_PACKET) {
        int idx = lan_count++ % LAN_SAVED;
        lan_saved[idx].length = skb->length;
        memcpy(lan_saved[idx].buf, skb->buf, skb->length);
    }

    skb_t *late = lan_late;
    lan_late = NULL;
    if (!lost && lan_shuffle_wait > 0)
        lan_mix(subnet, skb);
    else if (!lost && late == NULL && rand() % 100 < lan_noise_late) {
        lan_late = malloc(sizeof(skb_t) + skb->length);
        memcpy(lan_late, skb, sizeof(skb_t) + skb->length);
    } else if (!lost)
        lan_dispatch(subnet, skb);
    if (late != NULL) {
        lan_dispatch(subnet, late);
        free(late);
    }
    mtx_unlock(&lan_lock);
    return 0;
}

struct net_ops fake_eth_ops = {
    .link = fake_eth_link,
    .send = fake_eth_send,
    .close = fake_eth_close,
};

void fake_eth_setup(netstack_t *stack)
{
    uint8_t hwaddr[ETH_ALEN];
    hwaddr[0] = 0x80;
    for (int i = 1; i < 6; ++i)
        hwaddr[i] = rand8();
    ifnet_t *net = net_device(stack, NET_AF_ETH, hwaddr, &fake_eth_ops, NULL);
    net->mtu = 1500;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

netstack_t *lan_init(const char *name, int cards)
{
    call_once(&lan_once, lan_lock_init);
    // Create the network stack
    netstack_t *stack = net_create_stack();
    stack->hostname = kstrdup(name);
    // Register known protocols
    lo_setup(stack);
    eth_setup(stack);
    ip4_start(stack);
    // Create feke ethernet devices
    for (int i = 0; i < cards; ++i)
        fake_eth_setup(stack);

    char buf[128];
    snprintf(buf, 128, "deamon-%s", stack->hostname);
    task_start(buf, net_deamon, stack);
    return stack;
}

int lan_connect(subnet_t *subnet, ifnet_t *ifnet)
{
    if (ifnet->drv_data != NULL) {
        printf("Error, this device %s:%s:%d is already connected somewhere else\n",
            ifnet->stack->hostname, ifnet->proto->name, ifnet->idx);
        return -1;
    }
    mtx_lock(&lan_lock);
    for (unsigned i = 0; i < subnet->len; ++i) {
        if (subnet->slots[i] == NULL) {
            subnet->slots[i] = ifnet;
            ifnet->drv_data = subnet;
            mtx_unlock(&lan_lock);
            ifnet->ops->link(ifnet);
            return 0;
        }
    }
    ifnet->drv_data = NULL;
    mtx_unlock(&lan_lock);
    printf("Error, no place for the device %s:%s:%d on this subnet\n",
        ifnet->stack->hostname, ifnet->proto->name, ifnet->idx);
    return -1;
}

int lan_disconnect(subnet_t *subnet, ifnet_t *ifnet)
{
    if (ifnet->drv_data != subnet) {
        printf("Error, this device %s:%s:%d is not connected to this subnet\n",
            ifnet->stack->hostname, ifnet->proto->name, ifnet->idx);
        return -1;
    }
    int count = 0;
    mtx_lock(&lan_lock);
    for (unsigned i = 0; i < subnet->len; ++i) {
        if (subnet->slots[i] == ifnet)
            subnet->slots[i] = NULL;
        else if (subnet->slots[i] != ifnet && subnet->slots[i] != NULL)
            count++;
    }

    ifnet->drv_data = NULL;
    mtx_unlock(&lan_lock);
    fake_eth_unlink(ifnet);
    return count;
}


/* The next packets will be lost, on all networks */
void lan_lose(int count)
{
    mtx_lock(&lan_lock);
    lan_lost = count;
    mtx_unlock(&lan_lock);
}

/* From now, some packets are lost and others are late */
void lan_noise(int lost, int late)
{
    mtx_lock(&lan_lock);
    lan_noise_lost = lost;
    lan_noise_late = late;
    free(lan_late);
    lan_late = NULL;
    mtx_unlock(&lan_lock);
}

/* The next packets will be sent together in another order, and some of them twice */
void lan_shuffle(int count, int copies)
{
    mtx_lock(&lan_lock);
    lan_shuffle_wait = MIN(count, LAN_SHUFFLED);
    lan_shuffle_copies = copies;
    mtx_unlock(&lan_lock);
}

static uint16_t lan_checksum(const uint8_t *data, unsigned len, uint32_t sum)
{
    for (unsigned i = 0; i < len; ++i)
        sum += i & 1 ? data[i] : data[i] << 8;
    while (sum > 0xFFFF)
        sum = (sum >> 16) + (sum & 0xFFFF);
    return ~sum;
}

/* Write valid checksums, or most of the malformed packets will be rejected too soon */
static void lan_fix_packet(uint8_t *buf, unsigned len)
{
    uint8_t *ip = &buf[14];
    if (len < 34 || buf[12] != 8 || buf[13] != 0)
        return;
    unsigned hdlen = (ip[0] & 0xF) * 4;
    unsigned total = (ip[2] << 8) | ip[3];
    if (hdlen < 20 || hdlen + 14 > len)
        return;
    ip[10] = ip[11] = 0;
    uint16_t sum = lan_checksum(ip, hdlen, 0);
    ip[10] = sum >> 8;
    ip[11] = sum & 0xFF;
    if (total + 14 > len || total < hdlen + 8)
        return;
    uint8_t *data = &ip[hdlen];
    if (ip[9] == 1) { // ICMP
        data[2] = data[3] = 0;
        sum = lan_checksum(data, total - hdlen, 0);
        data[2] = sum >> 8;
        data[3] = sum & 0xFF;
    } else if (ip[9] == 6 && total >= hdlen + 20) { // TCP
        data[16] = data[17] = 0;
        uint32_t pseudo = 6 + total - hdlen;
        for (int i = 12; i < 20; i += 2)
            pseudo += (ip[i] << 8) | ip[i + 1];
        sum = lan_checksum(data, total - hdlen, pseudo);
        data[16] = sum >> 8;
        data[17] = sum & 0xFF;
    } else if (ip[9] == 17) // UDP, zero means there is no checksum
        data[6] = data[7] = 0;
}

/* Send malformed packets to everybody, made from those already seen */
int lan_fuzz(subnet_t *subnet, int count, unsigned seed)
{
    uint8_t buf[LAN_MAX_PACKET];
    static const uint8_t values[] = { 0, 1, 3, 4, 5, 0x7F, 0x80, 0xFF };
    srand(seed);
    for (int n = 0; n < count; ++n) {
        mtx_lock(&lan_lock);
        int saved = MIN(lan_count, LAN_SAVED);
        if (saved == 0) {
            mtx_unlock(&lan_lock);
            return -1;
        }
        int idx = rand() % saved;
        unsigned len = lan_saved[idx].length;
        memcpy(buf, lan_saved[idx].buf, len);
        // Keep the ethernet header, or it will not go anywhere
        int changes = rand() % 4;
        for (int i = 0; i < changes && len > 14; ++i) {
            // More often on the headers
            unsigned pos = 14 + rand() % MIN(len - 14, rand() % 2 ? 32 : len);
            buf[pos] = rand() % 2 ? values[rand() % sizeof(values)] : rand();
        }
        if (rand() % 3 == 0)
            len = rand() % (len + 1);
        if (rand() % 4 != 0)
            lan_fix_packet(buf, len);
        for (unsigned i = 0; i < subnet->len; ++i) {
            if (subnet->slots[i])
                net_skb_recv(subnet->slots[i], buf, len);
        }
        mtx_unlock(&lan_lock);
        if (n % 32 == 0) {
            // Don't fill the queues
            struct timespec sl = { .tv_sec = 0, .tv_nsec = 10000000 };
            thrd_sleep(&sl, NULL);
        }
    }
    return 0;
}


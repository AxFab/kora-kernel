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

#define ARP_HW_ETH htons(1)
#define ARP_PC_IP htons(0x0800)

#define ARP_REQUEST htons(1)
#define ARP_REPLY htons(2)

#define ARP_TRIES 3
#define ARP_TIMEOUT 1000000LL // For each try, in µs
#define ARP_VALIDITY 60000000LL // An address is asked again after that delay

typedef struct arp_header arp_header_t;

PACK(struct arp_header {
    uint16_t hardware;
    uint16_t protocol;
    uint8_t hw_length;
    uint8_t pc_length;
    uint16_t opcode;
});

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

const uint8_t mac_broadcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

/* Save an hardware address. With `create` it replaces the oldest one if required,
 * otherwise we only update what we know already. The lock must be held. */
static void arp_store(ip4_info_t *info, const uint8_t *ip, const uint8_t *mac, bool create)
{
    ip4_arp_t *slot = &info->arps[0];
    for (int i = 0; i < ARP_CACHE; ++i) {
        ip4_arp_t *entry = &info->arps[i];
        if (entry->expire != 0 && memcmp(entry->ip, ip, IP4_ALEN) == 0) {
            slot = entry;
            create = true;
            break;
        }
        if (entry->expire < slot->expire)
            slot = entry;
    }
    if (!create)
        return;
    memcpy(slot->ip, ip, IP4_ALEN);
    memcpy(slot->mac, mac, ETH_ALEN);
    slot->expire = xtime_read(XTIME_CLOCK) + ARP_VALIDITY;
}

/* Look for an hardware address we know already */
static bool arp_lookup(ip4_info_t *info, const uint8_t *ip, uint8_t *mac)
{
    bool found = false;
    xtime_t now = xtime_read(XTIME_CLOCK);
    mtx_lock(&info->qry_lock);
    for (int i = 0; i < ARP_CACHE && !found; ++i) {
        ip4_arp_t *entry = &info->arps[i];
        // The clock might have been changed
        if (entry->expire <= now || entry->expire > now + ARP_VALIDITY || memcmp(entry->ip, ip, IP4_ALEN) != 0)
            continue;
        memcpy(mac, entry->mac, ETH_ALEN);
        found = true;
    }
    mtx_unlock(&info->qry_lock);
    return found;
}

/* Forget all known hardware addresses */
void arp_flush(ifnet_t *net)
{
    ip4_info_t *info = ip4_readinfo(net);
    mtx_lock(&info->qry_lock);
    memset(info->arps, 0, sizeof(info->arps));
    mtx_unlock(&info->qry_lock);
}

/* Send an ARP packet from local and provided parameters */
static int arp_packet(ifnet_t *ifnet, const uint8_t *mac, const uint8_t *ip, int opcode)
{
    assert(ifnet != NULL && ifnet->stack != NULL && ifnet->proto != NULL);
    if (ifnet->protocol != NET_AF_ETH)
        return - 1;

    skb_t *skb = net_packet(ifnet);
    if (unlikely(skb == NULL))
        return -1;
    if (unlikely(eth_header(skb, mac, ETH_ARP) != 0))
        return net_skb_trash(skb);

    net_log(skb, ",arp");
    arp_header_t *header = net_skb_reserve(skb, sizeof(arp_header_t));
    if (unlikely(header == NULL)) {
        net_log(skb, ":Unexpected end of data");
        return net_skb_trash(skb);
    }

    // Without any address, we use zero
    ip4_subnet_t subnet;
    ip4_getsubnet(ifnet, &subnet);
    header->hardware = ARP_HW_ETH;
    header->protocol = ARP_PC_IP;
    header->hw_length = ETH_ALEN;
    header->pc_length = IP4_ALEN;
    header->opcode = opcode;
    net_skb_write(skb, ifnet->hwaddr, ETH_ALEN);
    net_skb_write(skb, subnet.address, IP4_ALEN);
    net_skb_write(skb, mac, ETH_ALEN);
    net_skb_write(skb, ip, IP4_ALEN);
    return net_skb_send(skb);
}

/* Handle an ARP package, respond to request and save result of response */
int arp_receive(skb_t *skb)
{
    assert(skb && skb->ifnet);
    net_log(skb, ",arp");
    arp_header_t *header = net_skb_reserve(skb, sizeof(arp_header_t));
    if (header == NULL) {
        net_log(skb, ":Unexpected end of data");
        return -1;
    }

    if (header->hardware != ARP_HW_ETH || header->protocol != ARP_PC_IP
        || header->hw_length != ETH_ALEN || header->pc_length != IP4_ALEN) {
        net_log(skb, ":Unsupported format");
        return -1;
    }

    uint8_t source_mac[ETH_ALEN];
    uint8_t source_ip[IP4_ALEN];
    uint8_t target_mac[ETH_ALEN];
    uint8_t target_ip[IP4_ALEN];
    net_skb_read(skb, source_mac, ETH_ALEN);
    net_skb_read(skb, source_ip, IP4_ALEN);
    net_skb_read(skb, target_mac, ETH_ALEN);
    if (net_skb_read(skb, target_ip, IP4_ALEN) != 0) {
        net_log(skb, ":Unexpected end of data");
        return -1;
    }

    ip4_info_t *info = ip4_readinfo(skb->ifnet);
    ip4_subnet_t subnet;
    if (!ip4_getsubnet(skb->ifnet, &subnet)) {
        net_log(skb, ":Not configured");
        return -1;
    }

    // TODO -- Protect aggainst ARP poisonning
    bool forme = memcmp(subnet.address, target_ip, IP4_ALEN) == 0;
    if (memcmp(subnet.address, source_ip, IP4_ALEN) == 0) {
        kprintf(-1, "\033[31mThe address %d.%d.%d.%d is used by somebody else\033[0m\n",
            source_ip[0], source_ip[1], source_ip[2], source_ip[3]);
        net_skb_free(skb);
        return 0;
    }

    // Look if somebody was waiting for this address
    net_qry_t *qry, *next;
    bool wanted = false;
    uint32_t key;
    memcpy(&key, source_ip, IP4_ALEN);
    mtx_lock(&info->qry_lock);
    for (qry = ll_first(&info->qry_arps, net_qry_t, lnode); qry && forme && header->opcode == ARP_REPLY; qry = next) {
        next = ll_next(&qry->lnode, net_qry_t, lnode);
        if (qry->key != key)
            continue;
        ll_remove(&info->qry_arps, &qry->lnode);
        qry->elapsed = xtime_read(XTIME_CLOCK) - qry->start;
        memcpy(qry->res, source_mac, ETH_ALEN);
        qry->len = ETH_ALEN;
        qry->received = qry->success = true;
        wanted = true;
    }
    arp_store(info, source_ip, source_mac, wanted);
    if (wanted)
        cnd_broadcast(&info->qry_cnd);
    mtx_unlock(&info->qry_lock);

    if (forme && header->opcode == ARP_REQUEST)
        arp_packet(skb->ifnet, source_mac, source_ip, ARP_REPLY);
    net_skb_free(skb);
    return 0;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

/* Send an ARP request to look for harware address of the following ip, `arp_wait` must follow if there is a query */
int arp_whois(ifnet_t *net, const uint8_t *ip, net_qry_t *qry)
{
    ip4_info_t *info = ip4_readinfo(net);
    if (qry != NULL) {
        memset(qry, 0, sizeof(net_qry_t));
        qry->start = xtime_read(XTIME_CLOCK);
        memcpy(&qry->key, ip, IP4_ALEN);
        mtx_lock(&info->qry_lock);
        ll_append(&info->qry_arps, &qry->lnode);
        mtx_unlock(&info->qry_lock);
    }

    if (arp_packet(net, mac_broadcast, ip, ARP_REQUEST) == 0)
        return 0;
    if (qry != NULL)
        ip4_qry_wait(info, &info->qry_arps, qry, 0);
    return -1;
}

/* Wait for the response of an ARP request, and forget the query */
int arp_wait(ifnet_t *net, net_qry_t *qry, xtime_t delay)
{
    ip4_info_t *info = ip4_readinfo(net);
    return ip4_qry_wait(info, &info->qry_arps, qry, delay);
}

/* Find an hardware address, on the cache or by asking for it. The deamon can't use it */
int arp_resolve(ifnet_t *net, const uint8_t *ip, uint8_t *mac)
{
    if (arp_lookup(ip4_readinfo(net), ip, mac))
        return 0;
    // Those packets might be lost
    net_qry_t qry;
    for (int i = 0; i < ARP_TRIES; ++i) {
        if (arp_whois(net, ip, &qry) != 0)
            return -1;
        if (arp_wait(net, &qry, ARP_TIMEOUT) == 0) {
            memcpy(mac, qry.res, ETH_ALEN);
            return 0;
        }
    }
    return -1;
}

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
#include <time.h>
#include <kernel/core.h>
#include <assert.h>

#define BOOT_REQUEST 1
#define BOOT_REPLY 2

#define DHCP_MAGIC  htonl(0x63825363)

#define DHCP_DISCOVER 1
#define DHCP_OFFER 2
#define DHCP_REQUEST 3
#define DHCP_DECLINE 4
#define DHCP_PACK 5
#define DHCP_PNACK 6
#define DHCP_RELEASE 7
#define DHCP_INFORM 8

#define DHCP_OPT_PAD 0
#define DHCP_OPT_SUBNETMASK 1
#define DHCP_OPT_ROUTER 3
#define DHCP_OPT_DNSIP 6
#define DHCP_OPT_HOSTNAME 12
#define DHCP_OPT_DOMAIN 15
#define DHCP_OPT_BROADCAST 28
#define DHCP_OPT_QRYIP 50
#define DHCP_OPT_LEASETIME 51
#define DHCP_OPT_MSGTYPE 53
#define DHCP_OPT_SERVERIP 54
#define DHCP_OPT_QRYLIST 55
#define DHCP_OPT_RENEWALTIME 58
#define DHCP_OPT_REBINDINGTIME 59
#define DHCP_OPT_VENDOR 60
#define DHCP_OPT_CLIENTMAC 61
#define DHCP_OPT_END 255

typedef struct dhcp_header dhcp_header_t;
typedef struct dhcp_msg dhcp_msg_t;
typedef struct dhcp_lease dhcp_lease_t;

#define DHCP_MAX_LEASES 16
#define DHCP_FIRST_HOST 4 // Number of the first address we give on the network
#define DHCP_MIN_LENGTH 300 // Smaller packets might be lost by old equipments
#define DHCP_MAX_OPTIONS 128
#define DHCP_TRIES 3 // To send a request, before looking for another server
#define DHCP_BROADCAST_FLAG htons(0x8000)

#define SECONDS(n) ((xtime_t)(n) * 1000000LL)

/* The address given by our server to one of its clients */
struct dhcp_lease {
    uint8_t mac[ETH_ALEN];
    uint8_t ip[IP4_ALEN];
    xtime_t expired; // Nobody has it when zero
};

/* Mode of the client:
 *   0 - Doesn't run
 *   DHCP_DISCOVER - Looks for a server
 *   DHCP_REQUEST - Asks for the address of an offer
 *   DHCP_PACK - Has an address
 */
struct dhcp_info {
    int mode;
    int tries;
    uint32_t transaction;
    xtime_t last_request;
    xtime_t expire;
    xtime_t renewal;
    uint8_t ip[IP4_ALEN]; // Address offered
    uint8_t server[IP4_ALEN];
    splock_t lock;

    dhcp_lease_t leases[DHCP_MAX_LEASES];
};

PACK(struct dhcp_header {
    uint8_t opcode;
    uint8_t htype;
    uint8_t hlen;
    uint8_t hops;
    uint32_t xid;
    uint16_t secs;
    uint16_t flags;
    uint8_t ciaddr[4];
    uint8_t yiaddr[4];
    uint8_t siaddr[4];
    uint8_t giaddr[4];
    uint8_t chaddr[16];
    char sname[64];
    char file[128];
    uint32_t magic;
});


struct dhcp_msg {
    int mode;
    uint32_t uid;
    bool broadcast; // The client can't receive anything else
    uint8_t chaddr[ETH_ALEN];
    uint8_t ciaddr[IP4_ALEN]; // Address used by the client
    uint8_t yiaddr[IP4_ALEN]; // Address given to the client
    uint8_t qryip[IP4_ALEN]; // Address requested by the client
    uint8_t server[IP4_ALEN];
    uint8_t submsk[IP4_ALEN];
    uint8_t gateway[IP4_ALEN];
    uint8_t dns[IP4_ALEN];
    uint32_t lease_time;
};

static const uint8_t dhcp_none[IP4_ALEN] = { 0 };

static char dhcp2boot[] = {
    0,
    BOOT_REQUEST, // DHCP_DISCOVER  1
    BOOT_REPLY, // DHCP_OFFER  2
    BOOT_REQUEST, // DHCP_REQUEST  3
    BOOT_REQUEST, // DHCP_DECLINE  4
    BOOT_REPLY, // DHCP_PACK  5
    BOOT_REPLY, // DHCP_PNACK  6
    BOOT_REQUEST, // DHCP_RELEASE  7
    BOOT_REQUEST, // DHCP_INFORM  8
};

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

/* Gets DHCP information linked to a specific device */
static dhcp_info_t *dhcp_readinfo(ifnet_t *ifnet)
{
    ip4_info_t *ipinfo = ip4_readinfo(ifnet);
    assert(ipinfo != NULL);
    if (ipinfo->dhcp != NULL)
        return ipinfo->dhcp;
    dhcp_info_t *info = kalloc(sizeof(dhcp_info_t));
    splock_init(&info->lock);
    if (atomic_ptr_cmpxchg((void *)&ipinfo->dhcp, NULL, info) != NULL)
        kfree(info); // Somebody else was faster
    return ipinfo->dhcp;
}

/* Read the first address of an option */
static void dhcp_read_address(uint8_t *ip, const uint8_t *value, unsigned len)
{
    if (len >= IP4_ALEN)
        memcpy(ip, value, IP4_ALEN);
}

/* Read the content of a message, returns -1 if it's malformed */
static int dhcp_parse_msg(dhcp_msg_t *msg, skb_t *skb, const dhcp_header_t *header)
{
    memset(msg, 0, sizeof(dhcp_msg_t));
    msg->uid = header->xid;
    msg->broadcast = (header->flags & DHCP_BROADCAST_FLAG) != 0;
    memcpy(msg->chaddr, header->chaddr, ETH_ALEN);
    memcpy(msg->ciaddr, header->ciaddr, IP4_ALEN);
    memcpy(msg->yiaddr, header->yiaddr, IP4_ALEN);

    uint8_t type, len;
    uint8_t value[255];
    while (skb->pen < skb->length) {
        if (net_skb_read(skb, &type, 1) != 0)
            return -1;
        if (type == DHCP_OPT_END)
            break;
        if (type == DHCP_OPT_PAD)
            continue;
        if (net_skb_read(skb, &len, 1) != 0 || net_skb_read(skb, value, len) != 0)
            return -1;

        switch (type) {
        case DHCP_OPT_MSGTYPE:
            if (len >= 1)
                msg->mode = value[0];
            break;
        case DHCP_OPT_QRYIP:
            dhcp_read_address(msg->qryip, value, len);
            break;
        case DHCP_OPT_SERVERIP:
            dhcp_read_address(msg->server, value, len);
            break;
        case DHCP_OPT_SUBNETMASK:
            dhcp_read_address(msg->submsk, value, len);
            break;
        case DHCP_OPT_ROUTER:
            dhcp_read_address(msg->gateway, value, len);
            break;
        case DHCP_OPT_DNSIP:
            dhcp_read_address(msg->dns, value, len);
            break;
        case DHCP_OPT_LEASETIME:
            if (len >= sizeof(uint32_t)) {
                memcpy(&msg->lease_time, value, sizeof(uint32_t));
                msg->lease_time = ntohl(msg->lease_time);
            }
            break;
        }
    }

    if (msg->mode < DHCP_DISCOVER || msg->mode > DHCP_INFORM)
        return -1;
    return header->opcode == dhcp2boot[msg->mode] ? 0 : -1;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

/* Write an option, and returns the length used */
static int dhcp_option(uint8_t *opts, uint8_t type, uint8_t len, const void *value)
{
    opts[0] = type;
    opts[1] = len;
    memcpy(&opts[2], value, len);
    return len + 2;
}

/* Write the options of a client. The message has the address we would like to have, if any */
static int dhcp_opts_write_req(uint8_t *opts, const dhcp_msg_t *msg)
{
    static const uint8_t query[] = {
        DHCP_OPT_SUBNETMASK, DHCP_OPT_DOMAIN, DHCP_OPT_ROUTER, DHCP_OPT_DNSIP, DHCP_OPT_LEASETIME
    };
    int len = 0;
    if (memcmp(msg->qryip, dhcp_none, IP4_ALEN) != 0)
        len += dhcp_option(&opts[len], DHCP_OPT_QRYIP, IP4_ALEN, msg->qryip);
    if (memcmp(msg->server, dhcp_none, IP4_ALEN) != 0)
        len += dhcp_option(&opts[len], DHCP_OPT_SERVERIP, IP4_ALEN, msg->server);
    // TODO -- HOSTNAME
    len += dhcp_option(&opts[len], DHCP_OPT_QRYLIST, sizeof(query), query);
    return len;
}

/* Write the options of a server */
static int dhcp_opts_write_res(uint8_t *opts, const dhcp_msg_t *msg)
{
    int len = dhcp_option(opts, DHCP_OPT_SERVERIP, IP4_ALEN, msg->server);
    if (msg->mode == DHCP_PNACK)
        return len;

    uint32_t leasetime = htonl(msg->lease_time);
    len += dhcp_option(&opts[len], DHCP_OPT_LEASETIME, sizeof(uint32_t), &leasetime);
    len += dhcp_option(&opts[len], DHCP_OPT_SUBNETMASK, IP4_ALEN, msg->submsk);
    if (memcmp(msg->gateway, dhcp_none, IP4_ALEN) != 0)
        len += dhcp_option(&opts[len], DHCP_OPT_ROUTER, IP4_ALEN, msg->gateway);
    if (memcmp(msg->dns, dhcp_none, IP4_ALEN) != 0)
        len += dhcp_option(&opts[len], DHCP_OPT_DNSIP, IP4_ALEN, msg->dns);
    // TODO -- Add the domain if we have one.
    return len;
}

/* Build and send a new DHCP packet */
static int dhcp_packet(ifnet_t *net, ip4_route_t *route, const dhcp_msg_t *msg)
{
    static const char vendor[] = "KoraOS";
    int opcode = dhcp2boot[msg->mode];
    uint8_t opts[DHCP_MAX_OPTIONS];
    uint8_t mode = msg->mode;
    uint8_t mac[ETH_ALEN + 1] = { 1 };
    memcpy(&mac[1], msg->chaddr, ETH_ALEN);

    int len = dhcp_option(opts, DHCP_OPT_MSGTYPE, 1, &mode);
    if (opcode == BOOT_REQUEST) {
        len += dhcp_option(&opts[len], DHCP_OPT_CLIENTMAC, ETH_ALEN + 1, mac);
        len += dhcp_option(&opts[len], DHCP_OPT_VENDOR, sizeof(vendor) - 1, vendor);
        len += dhcp_opts_write_req(&opts[len], msg);
    } else
        len += dhcp_opts_write_res(&opts[len], msg);
    opts[len++] = DHCP_OPT_END;
    while (len + sizeof(dhcp_header_t) < DHCP_MIN_LENGTH)
        opts[len++] = DHCP_OPT_PAD;
    assert(len <= DHCP_MAX_OPTIONS);

    int length = sizeof(dhcp_header_t) + len;
    int rport = opcode == BOOT_REQUEST ? IP4_PORT_DHCP_SRV : IP4_PORT_DHCP;
    int lport = opcode == BOOT_REQUEST ? IP4_PORT_DHCP : IP4_PORT_DHCP_SRV;
    skb_t *skb = net_packet(net);
    if (udp_header(skb, route, length, rport, lport) != 0)
        return net_skb_trash(skb);

    net_log(skb, ",dhcp");
    dhcp_header_t *header = net_skb_reserve(skb, sizeof(dhcp_header_t));
    if (header == NULL) {
        net_log(skb, ":Unexpected end of data");
        return net_skb_trash(skb);
    }

    memset(header, 0, sizeof(dhcp_header_t));
    header->opcode = opcode;
    header->htype = 1;
    header->hlen = ETH_ALEN;
    header->xid = msg->uid;
    header->flags = msg->broadcast ? DHCP_BROADCAST_FLAG : 0;
    memcpy(header->ciaddr, msg->ciaddr, IP4_ALEN);
    memcpy(header->yiaddr, msg->yiaddr, IP4_ALEN);
    memcpy(header->chaddr, msg->chaddr, ETH_ALEN);
    header->magic = DHCP_MAGIC;
    net_skb_write(skb, opts, len);
    udp_checksum(skb, route, length);
    return net_skb_send(skb);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// Server

/* Send the response of a server */
static void dhcp_respond(ifnet_t *net, const dhcp_msg_t *msg, int mode, const uint8_t *ip)
{
    ip4_subnet_t subnet;
    if (!ip4_getsubnet(net, &subnet))
        return;

    dhcp_msg_t res;
    memset(&res, 0, sizeof(res));
    res.mode = mode;
    res.uid = msg->uid;
    res.broadcast = msg->broadcast;
    memcpy(res.chaddr, msg->chaddr, ETH_ALEN);
    memcpy(res.server, subnet.address, IP4_ALEN);

    ip4_route_t route;
    ip4_broadcast_route(net->stack, &route, net);
    if (mode != DHCP_PNACK) {
        memcpy(res.yiaddr, ip, IP4_ALEN);
        memcpy(res.submsk, subnet.submask, IP4_ALEN);
        memcpy(res.gateway, subnet.gateway, IP4_ALEN);
        memcpy(res.dns, ip4_readmaster(net->stack)->dns, IP4_ALEN);
        res.lease_time = ip4_readinfo(net)->lease_time;
        if (!msg->broadcast) {
            memcpy(route.ip, ip, IP4_ALEN);
            memcpy(route.addr, msg->chaddr, ETH_ALEN);
        }
    }
    dhcp_packet(net, &route, &res);
}

/* Look for the lease of a client. The lock must be held */
static dhcp_lease_t *dhcp_find_lease(dhcp_info_t *info, const uint8_t *mac)
{
    for (int i = 0; i < DHCP_MAX_LEASES; ++i) {
        if (info->leases[i].expired != 0 && memcmp(info->leases[i].mac, mac, ETH_ALEN) == 0)
            return &info->leases[i];
    }
    return NULL;
}

/* Look for an available address: those never used, then those of an old lease. The lock must be held */
static dhcp_lease_t *dhcp_new_lease(dhcp_info_t *info, const ip4_subnet_t *subnet, const uint8_t *mac)
{
    dhcp_lease_t *lease = NULL;
    xtime_t now = xtime_read(XTIME_CLOCK);
    uint32_t mask, address;
    memcpy(&mask, subnet->submask, IP4_ALEN);
    memcpy(&address, subnet->address, IP4_ALEN);
    mask = ntohl(mask);
    address = ntohl(address);
    for (int i = 0; i < DHCP_MAX_LEASES; ++i) {
        uint32_t host = DHCP_FIRST_HOST + i;
        if (host >= ~mask || host == (address & ~mask))
            continue; // Too big for this network, or that's our own
        dhcp_lease_t *slot = &info->leases[i];
        if (slot->expired > now || (lease != NULL && lease->expired <= slot->expired))
            continue;
        lease = slot;
        uint32_t ip = htonl((address & mask) | host);
        memcpy(lease->ip, &ip, IP4_ALEN);
    }
    if (lease != NULL)
        memcpy(lease->mac, mac, ETH_ALEN);
    return lease;
}

/* As a server, handle a DHCP_DISCOVERY message and propose an IP addresses */
static void dhcp_on_discovery(ifnet_t *net, dhcp_msg_t *msg)
{
    dhcp_info_t *info = dhcp_readinfo(net);
    ip4_subnet_t subnet;
    uint8_t ip[IP4_ALEN];
    if (!ip4_getsubnet(net, &subnet))
        return;

    // A client always gets the same address
    splock_lock(&info->lock);
    dhcp_lease_t *lease = dhcp_find_lease(info, msg->chaddr);
    if (lease == NULL)
        lease = dhcp_new_lease(info, &subnet, msg->chaddr);
    if (lease != NULL) {
        // It's only reserved for a short time, until the request
        lease->expired = MAX(lease->expired, xtime_read(XTIME_CLOCK) + SECONDS(30));
        memcpy(ip, lease->ip, IP4_ALEN);
    }
    splock_unlock(&info->lock);

    if (lease == NULL)
        kprintf(-1, "No more IP available on this sub-network\n");
    else
        dhcp_respond(net, msg, DHCP_OFFER, ip);
}

/* As a server, handle DHCP_REQUEST and give lease for the requested IP */
static void dhcp_on_request(ifnet_t *net, dhcp_msg_t *msg)
{
    dhcp_info_t *info = dhcp_readinfo(net);
    ip4_subnet_t subnet;
    if (!ip4_getsubnet(net, &subnet))
        return;
    bool other = memcmp(msg->server, dhcp_none, IP4_ALEN) != 0 && memcmp(msg->server, subnet.address, IP4_ALEN) != 0;

    // A client which already uses its address doesn't write it as an option
    uint8_t ip[IP4_ALEN];
    bool known = memcmp(msg->qryip, dhcp_none, IP4_ALEN) != 0;
    memcpy(ip, known ? msg->qryip : msg->ciaddr, IP4_ALEN);

    splock_lock(&info->lock);
    dhcp_lease_t *lease = dhcp_find_lease(info, msg->chaddr);
    bool valid = lease != NULL && memcmp(lease->ip, ip, IP4_ALEN) == 0;
    if (other && lease != NULL)
        lease->expired = 1; // The client selected another server
    else if (valid)
        lease->expired = xtime_read(XTIME_CLOCK) + SECONDS(ip4_readinfo(net)->lease_time);
    splock_unlock(&info->lock);

    if (!other)
        dhcp_respond(net, msg, valid ? DHCP_PACK : DHCP_PNACK, ip);
}

/* As a server, handle DHCP_RELEASE or DHCP_DECLINE */
static void dhcp_on_release(ifnet_t *net, dhcp_msg_t *msg)
{
    dhcp_info_t *info = dhcp_readinfo(net);
    splock_lock(&info->lock);
    dhcp_lease_t *lease = dhcp_find_lease(info, msg->chaddr);
    if (lease != NULL && msg->mode == DHCP_RELEASE)
        lease->expired = 1; // Still the preferred one of this client
    else if (lease != NULL) {
        // Somebody else uses this address, don't give it for a while
        memset(lease->mac, 0, ETH_ALEN);
        lease->expired = xtime_read(XTIME_CLOCK) + SECONDS(DHCP_LEASE_DURATION);
    }
    splock_unlock(&info->lock);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// Client

/* Send a request, according to the state of the client */
static int dhcp_query(ifnet_t *net, dhcp_info_t *info)
{
    dhcp_msg_t msg;
    ip4_route_t route;
    memset(&msg, 0, sizeof(msg));
    memcpy(msg.chaddr, net->hwaddr, ETH_ALEN);
    ip4_broadcast_route(net->stack, &route, net);

    splock_lock(&info->lock);
    info->tries++;
    info->last_request = xtime_read(XTIME_CLOCK);
    msg.uid = info->transaction;
    msg.mode = info->mode == DHCP_DISCOVER ? DHCP_DISCOVER : DHCP_REQUEST;
    if (info->mode == DHCP_REQUEST) {
        memcpy(msg.qryip, info->ip, IP4_ALEN);
        memcpy(msg.server, info->server, IP4_ALEN);
    } else if (info->mode == DHCP_PACK)
        memcpy(msg.ciaddr, info->ip, IP4_ALEN); // To renew the lease
    splock_unlock(&info->lock);
    return dhcp_packet(net, &route, &msg);
}

/* As client, handle the recepion of a DHCP_OFFER message which propose an IP address */
static void dhcp_on_offer(ifnet_t *net, dhcp_msg_t *msg)
{
    dhcp_info_t *info = dhcp_readinfo(net);
    if (ip4_identify(msg->yiaddr) <= 0 || memcmp(msg->server, dhcp_none, IP4_ALEN) == 0)
        return;

    // Ignore unsolicited packets
    splock_lock(&info->lock);
    bool expected = msg->uid == info->transaction && info->mode == DHCP_DISCOVER;
    if (expected) {
        info->mode = DHCP_REQUEST;
        info->tries = 0;
        memcpy(info->ip, msg->yiaddr, IP4_ALEN);
        memcpy(info->server, msg->server, IP4_ALEN);
    }
    splock_unlock(&info->lock);
    if (expected)
        dhcp_query(net, info);
}

/* As client, handle the recepion of a DHCP_ACK message by taking the proposed lease */
static void dhcp_on_ack(ifnet_t *net, dhcp_msg_t *msg)
{
    dhcp_info_t *info = dhcp_readinfo(net);
    if (msg->lease_time == 0)
        return;

    // Ignore unsolicited packets
    splock_lock(&info->lock);
    bool renew = info->mode == DHCP_PACK && info->tries > 0;
    bool expected = msg->uid == info->transaction && (info->mode == DHCP_REQUEST || renew);
    expected = expected && memcmp(info->ip, msg->yiaddr, IP4_ALEN) == 0;
    if (expected) {
        // The lease starts when we asked for it
        info->mode = DHCP_PACK;
        info->tries = 0;
        info->expire = info->last_request + SECONDS(msg->lease_time);
        info->renewal = info->last_request + SECONDS(msg->lease_time) / 2;
    }
    splock_unlock(&info->lock);
    if (!expected)
        return;

    if (memcmp(msg->dns, dhcp_none, IP4_ALEN) != 0)
        memcpy(ip4_readmaster(net->stack)->dns, msg->dns, IP4_ALEN);
    ip4_subnet_t subnet;
    if (!renew || !ip4_getsubnet(net, &subnet) || memcmp(subnet.address, msg->yiaddr, IP4_ALEN) != 0)
        ip4_setip(net, msg->yiaddr, msg->submsk, msg->gateway);
}

/* Forget our address, and look for a new one */
static int dhcp_restart(ifnet_t *net, dhcp_info_t *info)
{
    splock_lock(&info->lock);
    info->mode = DHCP_DISCOVER;
    info->tries = 0;
    info->transaction = rand32();
    splock_unlock(&info->lock);
    ip4_unsetip(net);
    return dhcp_query(net, info);
}

/* As client, handle the recepion of a DHCP_NACK message */
static void dhcp_on_nack(ifnet_t *net, dhcp_msg_t *msg)
{
    dhcp_info_t *info = dhcp_readinfo(net);

    // Ignore unsolicited packets
    splock_lock(&info->lock);
    bool expected = msg->uid == info->transaction && info->tries > 0 && info->mode != DHCP_DISCOVER;
    splock_unlock(&info->lock);
    if (expected)
        dhcp_restart(net, info);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

/* Start the discovery process of a DHCP client in order to set IP address */
int dhcp_discovery(ifnet_t *ifnet)
{
    /* The link might be signaled twice */
    dhcp_info_t *info = dhcp_readinfo(ifnet);
    xtime_t now = xtime_read(XTIME_CLOCK);
    if (info->mode == DHCP_DISCOVER && now >= info->last_request && now - info->last_request < SECONDS(1))
        return -1;
    return dhcp_restart(ifnet, info);
}

/* Look at the delays of the DHCP client: missing response, renewal or end of the lease */
void dhcp_tick(ifnet_t *ifnet)
{
    ip4_info_t *ip4 = ip4_readinfo(ifnet);
    if (!ip4->use_dhcp || ifnet->protocol != NET_AF_ETH)
        return;
    dhcp_info_t *info = dhcp_readinfo(ifnet);
    xtime_t now = xtime_read(XTIME_CLOCK);

    splock_lock(&info->lock);
    int mode = info->mode;
    int tries = info->tries;
    xtime_t elapsed = now - info->last_request;
    bool expired = mode == DHCP_PACK && now >= info->expire;
    bool renew = mode == DHCP_PACK && now >= info->renewal;
    // Wait longer each time: 2s, 4s, 8s... up to 32s
    xtime_t delay = SECONDS(2 << MIN(4, MAX(0, tries - 1)));
    bool late = tries == 0 || elapsed >= delay || elapsed < 0;
    splock_unlock(&info->lock);

    if (expired || (mode == DHCP_REQUEST && late && tries >= DHCP_TRIES))
        dhcp_restart(ifnet, info);
    else if (late && (mode == DHCP_DISCOVER || mode == DHCP_REQUEST || renew))
        dhcp_query(ifnet, info);
}

/* Handle the reception of a DHCP packet */
int dhcp_receive(skb_t *skb, int length)
{
    assert(skb && skb->ifnet);
    net_log(skb, ",dhcp");
    dhcp_header_t *header = net_skb_reserve(skb, sizeof(dhcp_header_t));
    if (header == NULL) {
        net_log(skb, ":Unexpected end of data");
        return -1;
    }

    if (header->htype != 1 || header->hlen != ETH_ALEN || header->magic != DHCP_MAGIC) {
        net_log(skb, ":Unsupported format");
        return -1;
    }

    ip4_info_t *ip4 = ip4_readinfo(skb->ifnet);
    if (header->opcode == BOOT_REQUEST ? !ip4->use_dhcp_server : !ip4->use_dhcp) {
        net_log(skb, header->opcode == BOOT_REQUEST ? ":No server" : ":No client");
        return -1;
    }

    dhcp_msg_t msg;
    if (dhcp_parse_msg(&msg, skb, header) != 0) {
        net_log(skb, ":Malformed message");
        return -1;
    }

    // That's the response of another client
    if (header->opcode == BOOT_REPLY && memcmp(msg.chaddr, skb->ifnet->hwaddr, ETH_ALEN) != 0) {
        net_log(skb, ":Wrong recipient");
        return -1;
    }

    switch (msg.mode) {
    case DHCP_DISCOVER:
        dhcp_on_discovery(skb->ifnet, &msg);
        break;
    case DHCP_OFFER:
        dhcp_on_offer(skb->ifnet, &msg);
        break;
    case DHCP_REQUEST:
        dhcp_on_request(skb->ifnet, &msg);
        break;
    case DHCP_PACK:
        dhcp_on_ack(skb->ifnet, &msg);
        break;
    case DHCP_PNACK:
        dhcp_on_nack(skb->ifnet, &msg);
        break;
    case DHCP_DECLINE:
    case DHCP_RELEASE:
        dhcp_on_release(skb->ifnet, &msg);
        break;
    case DHCP_INFORM:
        // TODO
        break;
    }

    net_skb_free(skb);
    return 0;
}

int dhcmp_clear(ifnet_t *ifnet, ip4_info_t *info)
{
    info->use_dhcp = false;
    info->use_dhcp_server = false;
    kfree(info->dhcp);
    info->dhcp = NULL;
    return 0;
}

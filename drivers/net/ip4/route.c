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
#include <kernel/core.h>
#include <kernel/errno.h>

/* Identify the IP class of an IP address */
int ip4_identify(const uint8_t *ip)
{
    uint32_t ipval = ntohl(*((const uint32_t *)ip));
    int ip_class = 0;
    if (ipval == 0)
        ip_class = 0; // INET_ANY
    else if (ipval < 0x01000000)
        ip_class = -1; // Unautorized ?
    else if (ipval < 0x7F000000)
        ip_class = 1; // CLASS A - mask 255.0.0.0 (1.0.0.0 - 127.0.0.0)
    else if (ipval < 0x80000000)
        ip_class = 6; // LOCALHOST - mask 255.0.0.0 (127.x.x.x)
    else if (ipval < 0xC0000000)
        ip_class = 2; // CLASS B - mask 255.255.0.0  (128.0.0.0 - 191.255.0.0)
    else if (ipval < 0xE0000000)
        ip_class = 3; // CLASS C - mask 255.255.255.0  (192.0.0.0 - 223.255.255.0)
    else if (ipval < 0xF0000000)
        ip_class = 4; // CLASS D - mask 255.255.255.? (224.0.0.0 - 239.255.255.25)
    else
        ip_class = 5; // CLASS E - mask 255.255.255.? (240.0.0.0 - 255.255.255.255)

    if (ip_class == 4 || ip_class == 5)
        ip_class = -1; // Don't support multicast yet
    return ip_class;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

#define IP4_VAL(p) ntohl(*((const uint32_t *)(p)))

/* Use a network to send a packet */
static void ip4_use_subnet(ip4_route_t *route, const ip4_subnet_t *subnet)
{
    route->net = subnet->ifnet;
    memcpy(route->src, subnet->address, IP4_ALEN);
}

/* Look for the network to use, `next` gives the address of who will receive the packet */
static int ip4_select_route(ip4_master_t *master, ip4_route_t *route, uint8_t *next, bool *broadcast)
{
    ip4_subnet_t *subnet;
    ip4_subnet_t *lo = NULL;
    ip4_subnet_t *eth = NULL;
    ip4_subnet_t *gateway = NULL;
    ip4_subnet_t *local = NULL;
    uint32_t ipval = IP4_VAL(route->ip);

    // TODO -- Should we use a round robin for ifnet selection (gold feature)
    // TODO -- We should mark bad gateway (without internet connction)
    for ll_each(&master->subnets, subnet, ip4_subnet_t, node) {
        if (lo == NULL && subnet->ifnet->protocol == NET_AF_LO)
            lo = subnet;
        if (eth == NULL && subnet->ifnet->protocol == NET_AF_ETH)
            eth = subnet;
        if (gateway == NULL && IP4_VAL(subnet->gateway) != 0 && memcmp(subnet->gateway, subnet->address, IP4_ALEN) != 0)
            gateway = subnet;
        uint32_t mask = IP4_VAL(subnet->submask);
        if (local == NULL && (ipval & mask) == (IP4_VAL(subnet->address) & mask))
            local = subnet;

        // That's for ourself
        if (memcmp(subnet->address, route->ip, IP4_ALEN) == 0) {
            while (lo == NULL && subnet != NULL) {
                if (subnet->ifnet->protocol == NET_AF_LO)
                    lo = subnet;
                subnet = ll_next(&subnet->node, ip4_subnet_t, node);
            }
            if (lo == NULL)
                return -1;
            ip4_use_subnet(route, lo);
            memcpy(route->src, route->ip, IP4_ALEN);
            return 0;
        }
    }

    if (ipval == 0xFFFFFFFF && eth != NULL) {
        ip4_use_subnet(route, eth);
        *broadcast = true;
    } else if (local != NULL) {
        ip4_use_subnet(route, local);
        *broadcast = memcmp(local->broadcast, route->ip, IP4_ALEN) == 0;
        memcpy(next, route->ip, IP4_ALEN);
    } else if (gateway != NULL && ip4_identify(route->ip) > 0) {
        ip4_use_subnet(route, gateway);
        memcpy(next, gateway->gateway, IP4_ALEN);
    } else
        return -1;
    return 0;
}

/* Find a route for broadcast */
int ip4_broadcast_route(netstack_t *stack, ip4_route_t *route, ifnet_t *ifnet)
{
    if (ifnet == NULL || ifnet->protocol != NET_AF_ETH)
        return -1;
    // We might not have any address, then the source is zero
    ip4_subnet_t subnet;
    ip4_getsubnet(ifnet, &subnet);
    memset(route, 0, sizeof(ip4_route_t));
    memset(route->ip, 0xFF, IP4_ALEN);
    memcpy(route->src, subnet.address, IP4_ALEN);
    memcpy(route->addr, mac_broadcast, ETH_ALEN);
    route->net = ifnet;
    route->ttl = ip4_readinfo(ifnet)->ttl;
    return 0;
}

/* Find a route for an IP. It might wait for an hardware address, so the deamon can't use it */
int ip4_find_route(netstack_t *stack, ip4_route_t *route, const uint8_t *ip)
{
    uint8_t next[IP4_ALEN];
    bool broadcast = false;
    ip4_master_t *master = ip4_readmaster(stack);
    memset(route, 0, sizeof(ip4_route_t));
    memcpy(route->ip, ip, IP4_ALEN);

    splock_lock(&master->rlock);
    int ret = ip4_select_route(master, route, next, &broadcast);
    splock_unlock(&master->rlock);
    if (ret != 0) {
        route->net = NULL;
        errno = ENETUNREACH;
        return -1;
    }

    route->ttl = ip4_readinfo(route->net)->ttl;
    if (route->net->protocol == NET_AF_LO)
        return 0;
    if (broadcast) {
        memcpy(route->addr, mac_broadcast, ETH_ALEN);
        return 0;
    }
    if (route->net->protocol == NET_AF_ETH && arp_resolve(route->net, next, route->addr) == 0)
        return 0;
    route->net = NULL;
    errno = EHOSTUNREACH;
    return -1;
}

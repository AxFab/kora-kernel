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
#include <kernel/threads.h>
#include "ip4.h"
#include <kernel/core.h>

 /* - */
int ip4_readip(uint8_t *ip, const char *str)
{
    int i;
    char *p;
    uint8_t buf[4];
    for (i = 0; i < IP4_ALEN; ++i) {
        long v = strtol(str, &p, 10);
        if (v < 0 || v > 255)
            return -1;
        buf[i] = (uint8_t)v;
        if (p == str || (i != IP4_ALEN - 1 && *p != '.'))
            return -1;
        str = p + 1;
    }
    memcpy(ip, buf, IP4_ALEN);
    return 0;
}

/* - */
int ip4_readaddr(uint8_t *addr, const char *str)
{
    long port = 0;
    uint8_t ip[IP4_ALEN];
    if (ip4_readip(ip, str) != 0)
        return -1;
    const char *p = strchr(str, ':');
    if (p != NULL) {
        char *end;
        port = strtol(p + 1, &end, 10);
        if (end == p + 1 || port < 0 || port > 0xFFFF)
            return -1;
    }
    memcpy(addr, ip, IP4_ALEN);
    addr[4] = port >> 8;
    addr[5] = port & 0xFF;
    return 0;
}

/* - */
char *ip4_writeip(const uint8_t *ip, char *buf, int len)
{
    snprintf(buf, len, "%d.%d.%d.%d", ip[0], ip[1], ip[2], ip[3]);
    return buf;
}

/* - */
ip4_info_t *ip4_readinfo(ifnet_t *ifnet)
{
    assert(ifnet && ifnet->stack && ifnet->proto);
    ip4_master_t *master = ip4_readmaster(ifnet->stack);
    char key[24];
    int lg = snprintf(key, 24, "%s.%d", ifnet->proto->name, ifnet->idx);
    splock_lock(&master->lock);
    ip4_info_t *info = hmp_get(&master->ifinfos, key, lg);
    if (info == NULL) {
        info = kalloc(sizeof(ip4_info_t));
        info->ttl = 128;
        info->use_dhcp = true;
        info->lease_time = DHCP_LEASE_DURATION;
        mtx_init(&info->qry_lock, mtx_plain);
        cnd_init(&info->qry_cnd);
        hmp_put(&master->ifinfos, key, lg, info);
    }
    splock_unlock(&master->lock);
    return info;
}

/* - */
ip4_master_t *ip4_readmaster(netstack_t *stack)
{
    assert(stack);
    nproto_t *proto = net_protocol(stack, NET_AF_IP4);
    ip4_master_t *master = proto->data;
    assert(master != NULL);
    return master;
}


/* Wait for the response of a query, and remove it from its list */
int ip4_qry_wait(ip4_info_t *info, llhead_t *list, net_qry_t *qry, xtime_t delay)
{
    xtime_t end = xtime_read(XTIME_CLOCK) + delay;
    mtx_lock(&info->qry_lock);
    while (!qry->received) {
        // The clock might have been changed
        xtime_t left = end - xtime_read(XTIME_CLOCK);
        if (left <= 0 || left > delay)
            break;
        struct timespec xt = net_timeout(left);
        cnd_timedwait(&info->qry_cnd, &info->qry_lock, &xt);
    }
    if (!qry->received)
        ll_remove(list, &qry->lnode);
    mtx_unlock(&info->qry_lock);
    return qry->success ? 0 : -1;
}

/* - */
void ip4_checkup(ifnet_t *net, int event, int param)
{
    if (event == NET_EV_UNLINK)
        arp_flush(net);
    if (!(net->flags & NET_CONNECTED) || event != NET_EV_LINK)
        return;

    ip4_info_t *info = ip4_readinfo(net);
    ip4_subnet_t subnet;
    if (net->protocol == NET_AF_ETH) {
        // This might be another network than before
        if (info->use_dhcp)
            dhcp_discovery(net);
        else if (ip4_getsubnet(net, &subnet))
            arp_whois(net, subnet.address, NULL);
    } else if (net->protocol == NET_AF_LO) {
        const uint8_t localhost[IP4_ALEN] = { 127, 0, 0, 1 };
        ip4_setip(net, localhost, NULL, NULL);
    }
}

ip4_class_t ip4_classes[] = {
    { "Any", { 0, 0, 0, 0} },
    { "Class A", { 255, 0, 0, 0} },
    { "Class B", { 255, 255, 0, 0} },
    { "Class C", { 255, 255, 255, 0} },
    { "Class D", { 255, 255, 255, 255} },
    { "Class E", { 255, 255, 255, 255} },
    { "Localhost", { 255, 0, 0, 0} },
};

/* Configure the address of an interface, without mask we use the one of the IP class */
int ip4_setip(ifnet_t *net, const uint8_t *ip, const uint8_t *submsk, const uint8_t *gateway)
{
    static const uint8_t none[IP4_ALEN] = { 0 };
    char tmp[16];
    ip4_master_t *master = ip4_readmaster(net->stack);
    ip4_info_t *info = ip4_readinfo(net);

    int ipclass = ip4_identify(ip);
    if (ipclass <= 0) {
        kprintf(-1, "Invalid IP for %s:%d, %s\n", net->stack->hostname, net->idx, ip4_writeip(ip, tmp, 16));
        return -1;
    }
    if (submsk == NULL || memcmp(submsk, none, IP4_ALEN) == 0)
        submsk = ip4_classes[ipclass].mask;

    // The parameters might come from the current configuration
    ip4_subnet_t subnet;
    memset(&subnet, 0, sizeof(subnet));
    memcpy(subnet.address, ip, IP4_ALEN);
    memcpy(subnet.submask, submsk, IP4_ALEN);
    for (int i = 0; i < IP4_ALEN; ++i)
        subnet.broadcast[i] = subnet.address[i] | ~subnet.submask[i];
    if (gateway != NULL)
        memcpy(subnet.gateway, gateway, IP4_ALEN);
    subnet.ifnet = net;

    splock_lock(&master->rlock);
    if (info->subnet.ifnet != NULL)
        ll_remove(&master->subnets, &info->subnet.node);
    info->subnet = subnet;
    ll_append(&master->subnets, &info->subnet.node);
    splock_unlock(&master->rlock);

    kprintf(-1, "Setup IP %s:%d, %s\n", net->stack->hostname, net->idx, ip4_writeip(subnet.address, tmp, 16));

    // Tell everybody about our address
    if (net->protocol == NET_AF_ETH && (net->flags & NET_CONNECTED))
        arp_whois(net, subnet.address, NULL);
    return 0;
}

/* Forget the address of an interface */
void ip4_unsetip(ifnet_t *net)
{
    ip4_master_t *master = ip4_readmaster(net->stack);
    ip4_info_t *info = ip4_readinfo(net);
    splock_lock(&master->rlock);
    if (info->subnet.ifnet != NULL)
        ll_remove(&master->subnets, &info->subnet.node);
    memset(&info->subnet, 0, sizeof(ip4_subnet_t));
    splock_unlock(&master->rlock);
}

/* Copy the configuration of an interface, returns false when it has no address */
bool ip4_getsubnet(ifnet_t *net, ip4_subnet_t *subnet)
{
    ip4_master_t *master = ip4_readmaster(net->stack);
    ip4_info_t *info = ip4_readinfo(net);
    splock_lock(&master->rlock);
    *subnet = info->subnet;
    splock_unlock(&master->rlock);
    return subnet->ifnet != NULL;
}

/* Check if an address is one of ours */
bool ip4_islocal(netstack_t *stack, const uint8_t *ip)
{
    ip4_master_t *master = ip4_readmaster(stack);
    ip4_subnet_t *subnet;
    splock_lock(&master->rlock);
    for ll_each(&master->subnets, subnet, ip4_subnet_t, node) {
        if (memcmp(subnet->address, ip, IP4_ALEN) == 0)
            break;
    }
    splock_unlock(&master->rlock);
    return subnet != NULL;
}

/* - */
int ip4_teardown_stack(netstack_t *stack)
{
    nproto_t *proto = net_protocol(stack, NET_AF_IP4);
    nproto_t *tcp_proto = net_protocol(stack, NET_AF_TCP);
    nproto_t *udp_proto = net_protocol(stack, NET_AF_UDP);
    ip4_master_t *info = proto->data;
    if (info->ifinfos.count > 0)
        return -1;
    if (info->tcp_ports.count_ > 0 || info->udp_ports.count_ > 0) {
        kprintf(-1, "\033[31mCan't remove network protocol IP4, ports are still opened\033[0m\n");
        return -1;
    }

    net_unregister(stack, ip4_checkup);
    net_rm_protocol(stack, NET_AF_TCP);
    net_rm_protocol(stack, NET_AF_UDP);
    net_rm_protocol(stack, NET_AF_IP4);

    eth_unregister(stack, ETH_IP4, ip4_receive);
    eth_unregister(stack, ETH_ARP, arp_receive);
    lo_unregister(stack, ETH_IP4, ip4_receive);

    hmp_destroy(&info->ifinfos);
    mtx_destroy(&info->flock);
    mtx_destroy(&info->tcp_lock);
    kfree(info);
    kfree(proto);
    kfree(tcp_proto);
    kfree(udp_proto);
    return 0;
}


/* - */
int ip4_start(netstack_t *stack)
{
    nproto_t *proto = net_protocol(stack, NET_AF_IP4);
    if (proto != NULL)
        return -1;

    proto = kalloc(sizeof(nproto_t));
    ip4_master_t *master = kalloc(sizeof(ip4_master_t));
    splock_init(&master->plock);
    splock_init(&master->lock);
    splock_init(&master->rlock);
    mtx_init(&master->flock, mtx_plain);
    mtx_init(&master->tcp_lock, mtx_plain);
    bbtree_init(&master->udp_ports);
    bbtree_init(&master->tcp_ports);
    hmp_init(&master->ifinfos, 8);
    master->ephemeral = rand16() % 0x2000; // Harder to guess
    proto->data = master;
    ip4_proto(proto);
    proto->teardown = ip4_teardown_stack;
    net_set_protocol(stack, NET_AF_IP4, proto);

    nproto_t *proto_tcp = kalloc(sizeof(nproto_t));
    tcp_proto(proto_tcp);
    net_set_protocol(stack, NET_AF_TCP, proto_tcp);

    nproto_t *proto_udp = kalloc(sizeof(nproto_t));
    udp_proto(proto_udp);
    net_set_protocol(stack, NET_AF_UDP, proto_udp);

    eth_handshake(stack, ETH_IP4, ip4_receive);
    eth_handshake(stack, ETH_ARP, arp_receive);
    lo_handshake(stack, ETH_IP4, ip4_receive);
    net_handler(stack, ip4_checkup);
    return 0;
}

/* Configure an interface: `ip=`, `mask=`, `gateway=`, `dns=`, `dhcp-server` and `lease=` (seconds) */
void ip4_config(ifnet_t *net, const char *str)
{
    static const uint8_t server[IP4_ALEN] = { 192, 168, 0, 1 };
    ip4_subnet_t subnet;
    uint8_t dns[IP4_ALEN];
    char *ptr;
    char *arg;
    char *cpy = kstrdup(str);
    int ret = 0;
    ip4_master_t *master = ip4_readmaster(net->stack);
    ip4_info_t *info = ip4_readinfo(net);
    bool address = false;
    ip4_getsubnet(net, &subnet);
    for (arg = strtok_r(cpy, " \t\n", &ptr); arg != NULL && ret == 0; arg = strtok_r(NULL, " \t\n", &ptr)) {
        if (strcmp(arg, "dhcp-server") == 0) {
            info->use_dhcp_server = true;
            address = true;
            if (subnet.address[0] == 0)
                memcpy(subnet.address, server, IP4_ALEN);
            memcpy(subnet.gateway, subnet.address, IP4_ALEN);
        } else if (strncmp(arg, "ip=", 3) == 0) {
            address = true;
            ret = ip4_readip(subnet.address, arg + 3);
            memset(subnet.submask, 0, IP4_ALEN);
        } else if (strncmp(arg, "mask=", 5) == 0) {
            address = true;
            ret = ip4_readip(subnet.submask, arg + 5);
        } else if (strncmp(arg, "gateway=", 8) == 0) {
            address = true;
            ret = ip4_readip(subnet.gateway, arg + 8);
        } else if (strncmp(arg, "dns=", 4) == 0) {
            ret = ip4_readip(dns, arg + 4);
            if (ret == 0)
                memcpy(master->dns, dns, IP4_ALEN);
        } else if (strncmp(arg, "lease=", 6) == 0)
            info->lease_time = MAX(1, strtol(arg + 6, NULL, 10));
        else
            ret = -1;
    }

    if (ret != 0)
        kprintf(-1, "Wrong network configuration '%s'\n", str);
    else if (address) {
        info->use_dhcp = false; // The address is fixed
        ip4_setip(net, subnet.address, subnet.submask, subnet.gateway);
    }
    kfree(cpy);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

void ip4_setup()
{
    ip4_start(net_stack());
}

// Its tasks and those who wait for a packet never stop
EXPORT_MODULE(ip4, ip4_setup, NULL);

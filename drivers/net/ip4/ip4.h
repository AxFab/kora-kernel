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
#ifndef _SRC_IP4_H
#define _SRC_IP4_H 1

#include <stdint.h>
#include <kora/splock.h>
#include <kora/llist.h>
#include <bits/cdefs.h>
#include <kernel/net.h>
#include <kernel/stdc.h>
#include <kernel/threads.h>
#include <kora/hmap.h>
#include <kora/mcrs.h>
#include <kora/time.h>

 // Ethernet
#define ETH_ALEN 6
#define ETH_IP4 htons(0x0800)
#define ETH_IP6 htons(0x86DD)
#define ETH_ARP htons(0x0806)
/* Print as a readable string a MAC address */
char *eth_writemac(const uint8_t *mac, char *buf, int len);
/* Registers a new protocol capable of using Ethernet */
int eth_handshake(netstack_t *stack, uint16_t protocol, net_recv_t recv);
/* Unregisters a protocol capable of using Ethernet */
int eth_unregister(netstack_t *stack, uint16_t protocol, net_recv_t recv);
/* Writes a ethernet header on a tx packet */
int eth_header(skb_t *skb, const uint8_t *addr, uint16_t protocol);



// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

#define IP4_ALEN 4

#define IP4_ICMP 0x01
#define IP4_TCP 0x06
#define IP4_UDP 0x11

#define IP4_PORT_DNS 53
#define IP4_PORT_DHCP_SRV 67
#define IP4_PORT_DHCP 68

extern const uint8_t mac_broadcast[6];

typedef struct ip4_master ip4_master_t;
typedef struct ip4_info ip4_info_t;
typedef struct dhcp_info dhcp_info_t;
typedef struct icmp_info icmp_info_t;
typedef struct ip4_route ip4_route_t;
typedef struct ip4_port ip4_port_t;
typedef struct ip4_subnet ip4_subnet_t;
typedef struct ip4_class ip4_class_t;
typedef struct ip4_header ip4_header_t;
typedef struct ip4_arp ip4_arp_t;
typedef struct ip4_payload ip4_payload_t;

PACK(struct ip4_header {
    uint8_t header_length : 4;
    uint8_t version : 4;
    uint8_t service_type;
    uint16_t length;
    uint16_t identifier;
    uint16_t offset;
    uint8_t ttl;
    uint8_t protocol;
    uint16_t checksum;
    uint8_t source[IP4_ALEN];
    uint8_t target[IP4_ALEN];
});

#define IP4_MORE_FRAGMENTS 0x2000
#define IP4_OFFSET_MASK 0x1FFF // By 8 bytes
#define IP4_MAX_LENGTH 0xFFFF // Of a packet, with its header

/* What ip4_send() has to send: the header of the upper protocol, then the data which come
 * either from a message or from a received packet. */
struct ip4_payload {
    int protocol;
    const void *header;
    unsigned header_length;
    unsigned checksum; // Position of the checksum on the header
    bool pseudo; // The checksum covers the addresses
    net_iter_t *iter;
    skb_t *skb;
    unsigned length; // Of the data
};

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// IPv4
/* Compute the checksum of some data, it gives zero when they already hold a valid one */
uint16_t ip4_checksum(const void *ptr, unsigned len);
/* Compute the checksum used by TCP and UDP, which covers both addresses */
uint16_t ip4_pseudo_checksum(const uint8_t *source, const uint8_t *target, int protocol, const void *ptr, unsigned len);
/* Compute the checksum of a received packet made of several parts, `ptr` is on the first one */
uint16_t ip4_skb_checksum(const ip4_header_t *pseudo, int protocol, skb_t *skb, const void *ptr, unsigned len);
/* Write a IP header on the socket buffer, for a packet which isn't bigger than the MTU */
int ip4_header(skb_t *skb, ip4_route_t *route, int protocol, unsigned length);
/* Send a packet, on several fragments when it's required */
int ip4_send(ip4_route_t *route, ip4_payload_t *payload);
/* Keep a fragment until the others come, or returns -1 to let the caller free it. With
 * the last one, `whole` is the first fragment which holds the others. */
int ip4_reassemble(skb_t *skb, const ip4_header_t *header, unsigned length, skb_t **whole);
/* Forget the fragments which wait for too long, or those of an interface */
void ip4_drop_fragments(ip4_master_t *master, ifnet_t *ifnet);
/* Handle the reception of an IP4 packet */
int ip4_receive(skb_t *skb);
/* Fill-out the prototype structure for IP4 */
void ip4_proto(nproto_t *proto);

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// TCP
/* Look for an ephemeral port on TCP */
uint16_t tcp_ephemeral_port(socket_t *sock);
/* Handle the reception of a TCP packet */
int tcp_receive(skb_t *skb, const ip4_header_t *ip, unsigned length);
/* Fill-out the prototype structure for TCP */
void tcp_proto(nproto_t* proto);

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// UDP
/* Look for an ephemeral port on UDP */
uint16_t udp_ephemeral_port(socket_t *sock);
/* Write an UDP header on a packet using the provided parameters */
int udp_header(skb_t *skb, ip4_route_t *route, unsigned length, uint16_t rport, uint16_t lport);
/* Compute UDP checksum */
void udp_checksum(skb_t *skb, ip4_route_t *route, unsigned length);
/* Handle the reception of a UDP packet */
int udp_receive(skb_t *skb, const ip4_header_t *ip, unsigned length);
/* Fill-out the prototype structure for UDP */
void udp_proto(nproto_t* proto);

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// ICMP
/* Handle an ICMP package and respond if required */
int icmp_receive(skb_t *skb, const ip4_header_t *ip, unsigned length, bool broadcast);
/* Write an TCP header on a packet using the provided parameters */
int tcp_header(skb_t *skb, ip4_route_t *route, unsigned length, uint16_t rport, uint16_t lport);
/* Send a PING request to the following IP route, `icmp_wait` must follow if there is a query */
int icmp_ping(ip4_route_t *route, const char *buf, unsigned len, net_qry_t *qry);
/* Wait for the response of a PING request, and forget the query */
int icmp_wait(ip4_route_t *route, net_qry_t *qry, xtime_t delay);

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// DHCP
#define DHCP_LEASE_DURATION 900
/* Handle the reception of a DHCP packet */
int dhcp_receive(skb_t *skb, int length);
/* Start the discovery process of a DHCP client in order to set IP address */
int dhcp_discovery(ifnet_t* net);
/* Look at the delays of the DHCP client: missing response, renewal or end of the lease */
void dhcp_tick(ifnet_t *ifnet);
/* - */
int dhcmp_clear(ifnet_t *ifnet, ip4_info_t *info);

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// DNS
/* Look for the address of a domain, using the DNS server of the network */
int dns_resolve(netstack_t *stack, const char *domain, uint8_t *ip);

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// ARP
/* Handle an ARP package, respond to request and save result of response */
int arp_receive(skb_t *skb);
/* Send an ARP request to look for harware address of the following ip, `arp_wait` must follow if there is a query */
int arp_whois(ifnet_t *net, const uint8_t *ip, net_qry_t *qry);
/* Wait for the response of an ARP request, and forget the query */
int arp_wait(ifnet_t *net, net_qry_t *qry, xtime_t delay);
/* Find an hardware address, on the cache or by asking for it. The deamon can't use it */
int arp_resolve(ifnet_t *net, const uint8_t *ip, uint8_t *mac);
/* Forget all known hardware addresses */
void arp_flush(ifnet_t *net);

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

struct ip4_route {
    uint8_t ip[IP4_ALEN];
    uint8_t src[IP4_ALEN]; // Our address on this network
    uint8_t addr[8];
    ifnet_t *net;
    int ttl;
};

struct ip4_subnet
{
    llnode_t node;
    ifnet_t *ifnet;
    uint8_t address[IP4_ALEN];
    uint8_t submask[IP4_ALEN];
    uint8_t gateway[IP4_ALEN];
    uint8_t broadcast[IP4_ALEN];
};

#define ARP_CACHE 16

struct ip4_arp
{
    uint8_t ip[IP4_ALEN];
    uint8_t mac[ETH_ALEN];
    xtime_t expire; // Zero when it isn't used
};

struct ip4_info {
    int ttl;
    bool use_dhcp;
    bool use_dhcp_server;
    bool use_routing;
    int lease_time; // Given by our DHCP server, in seconds

    dhcp_info_t *dhcp;
    ip4_subnet_t subnet; // Protected by ip4_master_t::rlock

    // Pending queries, and the hardware addresses we know
    mtx_t qry_lock;
    cnd_t qry_cnd;
    llhead_t qry_arps;
    llhead_t qry_pings;
    ip4_arp_t arps[ARP_CACHE];
};

struct ip4_master {
    splock_t plock;
    bbtree_t udp_ports;
    bbtree_t tcp_ports;
    uint16_t ephemeral;
    atomic_int identifier;

    splock_t lock;
    hmap_t ifinfos;

    splock_t rlock;
    llhead_t subnets;
    uint8_t dns[IP4_ALEN];

    mtx_t flock;
    llhead_t fragments; // Incomplete packets, the oldest is the first
    size_t fragments_memory;
};

struct ip4_class
{
    const char *label;
    uint8_t mask[IP4_ALEN];
};

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// Routing
/* Identify the IP class of an IP address */
int ip4_identify(const uint8_t *ip);
/* Find a route for broadcast */
int ip4_broadcast_route(netstack_t *stack, ip4_route_t *route, ifnet_t *ifnet);
/* Find a route for an IP. It might wait for an hardware address, so the deamon can't use it */
int ip4_find_route(netstack_t *stack, ip4_route_t *route, const uint8_t *ip);

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// Generic socket handling
/* Bind a socket to a local port in order to redirect incoming packet */
int ip4_socket_bind(ip4_master_t *master, bbtree_t *tree, socket_t *sock, const uint8_t *addr);
/* Look for an ephemeral port on UDP or TCP */
uint16_t ip4_ephemeral_port(ip4_master_t *master, bbtree_t *tree, socket_t *sock);
/* Check if a socket is listen a port. `raddr` is the address and the port of the sender.
 * The socket must be released after usage. */
socket_t *ip4_lookfor_socket(ip4_master_t *master, bbtree_t *tree, const uint8_t *target, uint16_t port, const uint8_t *raddr);

int ip4_socket_accept(ip4_master_t *master, bbtree_t *tree, socket_t *sock, socket_t *model, skb_t *skb);

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=



int ip4_socket_close(ip4_master_t *master, bbtree_t *tree, socket_t *sock);


int ip4_readip(uint8_t *ip, const char *str);
char *ip4_writeip(const uint8_t *ip, char *buf, int len);
/* Configure the address of an interface, without mask we use the one of the IP class */
int ip4_setip(ifnet_t *net, const uint8_t *ip, const uint8_t *submsk, const uint8_t *gateway);
/* Forget the address of an interface */
void ip4_unsetip(ifnet_t *net);
/* Copy the configuration of an interface, returns false when it has no address */
bool ip4_getsubnet(ifnet_t *net, ip4_subnet_t *subnet);
/* Check if an address is one of ours */
bool ip4_islocal(netstack_t *stack, const uint8_t *ip);
void ip4_config(ifnet_t *net, const char *str);
int ip4_start(netstack_t *stack);


/* Wait for the response of a query, and remove it from its list */
int ip4_qry_wait(ip4_info_t *info, llhead_t *list, net_qry_t *qry, xtime_t delay);
ip4_info_t *ip4_readinfo(ifnet_t *ifnet);
ip4_master_t* ip4_readmaster(netstack_t* stack);


#endif /* _SRC_IP4_H */

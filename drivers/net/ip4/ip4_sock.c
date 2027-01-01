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
#include <assert.h>
#include <kernel/errno.h>

struct ip4_port
{
    bbnode_t bnode;
    uint16_t port;
    socket_t *sock;
    uint8_t bind[IP4_ALEN];
    hmap_t clients;
};

#define IP4_EPHEMERAL_MIN 0xC000
#define IP4_EPHEMERAL_MAX 0xEE47
#define IP4_EPHEMERAL_COUNT (IP4_EPHEMERAL_MAX - IP4_EPHEMERAL_MIN + 1)

/* Read the port of an address, which might not be aligned */
static uint16_t ip4_readport(const uint8_t *addr)
{
    return (addr[4] << 8) | addr[5];
}

static const uint8_t ip4_any[IP4_ALEN] = { 0 };

/* Does a socket with the address `bind` get what is sent to `target` */
static bool ip4_match(const uint8_t *bind, const uint8_t *target)
{
    return memcmp(bind, ip4_any, IP4_ALEN) == 0 || memcmp(bind, target, IP4_ALEN) == 0;
}

/* Give a port to a socket, unless somebody uses it. The lock must be held */
static int ip4_take_port(bbtree_t *tree, ip4_port_t *nport, socket_t *sock, uint16_t port, const uint8_t *addr)
{
    if (bbtree_search_eq(tree, port, ip4_port_t, bnode) != NULL)
        return -1;
    nport->sock = sock;
    nport->bnode.value = nport->port = port;
    if (addr != NULL)
        memcpy(nport->bind, addr, IP4_ALEN);
    bbtree_insert(tree, &nport->bnode);
    return 0;
}

/* Bind a socket to a local port in order to redirect incoming packet */
int ip4_socket_bind(ip4_master_t *master, bbtree_t *tree, socket_t *sock, const uint8_t *addr)
{
    if (memcmp(addr, ip4_any, IP4_ALEN) != 0 && !ip4_islocal(sock->stack, addr)) {
        errno = EADDRNOTAVAIL;
        return -1;
    }
    uint16_t port = ip4_readport(addr);
    if (port == 0)
        return ip4_ephemeral_port(master, tree, sock) == 0 ? -1 : 0;

    ip4_port_t *nport = kalloc(sizeof(ip4_port_t));
    hmp_init(&nport->clients, 8);
    splock_lock(&master->plock);
    bool taken = ip4_take_port(tree, nport, sock, port, addr) == 0;
    bool reused = false;
    if (!taken && sock->flags & NET_SOCK_REUSE) {
        // A server starts again, while the connections of the previous one aren't all over
        ip4_port_t *iport = bbtree_search_eq(tree, port, ip4_port_t, bnode);
        reused = iport->sock == NULL;
        if (reused) {
            iport->sock = sock;
            memcpy(iport->bind, addr, IP4_ALEN);
        }
    }
    splock_unlock(&master->plock);
    if (taken)
        return 0;
    hmp_destroy(&nport->clients);
    kfree(nport);
    if (reused)
        return 0;
    errno = EADDRINUSE;
    return -1;
}

/* Look for an ephemeral port on UDP or TCP */
uint16_t ip4_ephemeral_port(ip4_master_t *master, bbtree_t *tree, socket_t *sock)
{
    ip4_port_t *nport = kalloc(sizeof(ip4_port_t));
    hmp_init(&nport->clients, 8);

    // Looking for the next ephemeral port, those just closed aren't used again
    splock_lock(&master->plock);
    int count = IP4_EPHEMERAL_COUNT;
    while (count-- > 0) {
        uint16_t port = IP4_EPHEMERAL_MIN + master->ephemeral;
        master->ephemeral = (master->ephemeral + 1) % IP4_EPHEMERAL_COUNT;
        if (ip4_take_port(tree, nport, sock, port, sock->laddr) != 0)
            continue;

        // Bind the socket
        sock->laddr[4] = port >> 8;
        sock->laddr[5] = port & 0xFF;
        sock->flags |= NET_ADDR_BINDED;
        splock_unlock(&master->plock);
        return port;
    }

    splock_unlock(&master->plock);
    hmp_destroy(&nport->clients);
    kfree(nport);
    errno = EADDRINUSE;
    return 0;
}

int ip4_socket_close(ip4_master_t *master, bbtree_t *tree, socket_t *sock)
{
    splock_lock(&master->plock);
    ip4_port_t *iport = bbtree_search_eq(tree, ip4_readport(sock->laddr), ip4_port_t, bnode);
    if (iport == NULL) {
        splock_unlock(&master->plock);
        return 0;
    }

    if (iport->sock == sock)
        iport->sock = NULL;
    else if (hmp_get(&iport->clients, (char *)sock->raddr, 6) == sock)
        hmp_remove(&iport->clients, (char *)sock->raddr, 6);
    else {
        splock_unlock(&master->plock);
        return -1;
    }

    // The port is still used by the clients when the listening socket is closed
    bool last = iport->sock == NULL && iport->clients.count == 0;
    if (last)
        bbtree_remove(tree, iport->port);
    splock_unlock(&master->plock);
    if (last) {
        hmp_destroy(&iport->clients);
        kfree(iport);
    }
    return 0;
}

/* Check if a socket is listen a port. `raddr` is the address and the port of the sender.
 * The socket must be released after usage. */
socket_t *ip4_lookfor_socket(ip4_master_t *master, bbtree_t *tree, const uint8_t *target, uint16_t port, const uint8_t *raddr)
{
    splock_lock(&master->plock);
    ip4_port_t *iport = bbtree_search_eq(tree, port, ip4_port_t, bnode);
    if (iport == NULL) {
        splock_unlock(&master->plock);
        return NULL;
    }

    // Is this a new client, or one we know already
    socket_t *sock = hmp_get(&iport->clients, (const char *)raddr, 6);
    if (sock != NULL)
        sock = ip4_match(sock->laddr, target) ? sock : NULL;
    else if (ip4_match(iport->bind, target))
        sock = iport->sock;
    // A connected socket only listens to its peer
    if (sock != NULL && (sock->flags & NET_ADDR_CONNECTED) && memcmp(sock->raddr, raddr, 6) != 0)
        sock = NULL;
    if (sock != NULL)
        net_socket_open(sock);
    splock_unlock(&master->plock);
    return sock;
}

/* Accept a new client socket */
int ip4_socket_accept(ip4_master_t *master, bbtree_t *tree, socket_t *sock, socket_t *model, skb_t *skb)
{
    // Connect and bind the socket
    memcpy(sock->raddr, &skb->addr[skb->addrlen - 6], 6);
    memcpy(sock->laddr, model->laddr, 6);
    sock->flags |= NET_ADDR_CONNECTED | NET_ADDR_BINDED;

    // Looking for the port
    splock_lock(&master->plock);
    ip4_port_t *iport = bbtree_search_eq(tree, ip4_readport(model->laddr), ip4_port_t, bnode);
    if (iport == NULL || iport->sock != model || hmp_get(&iport->clients, (char *)sock->raddr, 6) != NULL) {
        splock_unlock(&master->plock);
        return -1;
    }

    hmp_put(&iport->clients, (char *)sock->raddr, 6, sock);
    splock_unlock(&master->plock);
    return 0;
}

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
#include <kernel/memory.h>
#include <kernel/errno.h>
#include <kora/mcrs.h>

#define NET_MAX_MESSAGE 0x1000000 // For each buffer, no protocol can send as much

static socket_t *net_socket_alloc(netstack_t *stack, nproto_t *proto, int protocol)
{
    socket_t *sock = kalloc(sizeof(socket_t));
    sock->stack = stack;
    sock->proto = proto;
    sock->protocol = protocol;
    sock->refs = 1;
    sock->rtimeout = -1;
    mtx_init(&sock->lock, mtx_plain);
    splock_init(&sock->rlock);
    sem_init(&sock->rsem, 0);
    llist_init(&sock->lskb);
    return sock;
}

/* Keep a socket while it's used */
socket_t *net_socket_open(socket_t *sock)
{
    atomic_inc(&sock->refs);
    return sock;
}

/* Stop using a socket, the last one frees it */
void net_socket_release(socket_t *sock)
{
    if (atomic_xadd(&sock->refs, -1) != 1)
        return;
    skb_t *skb;
    while ((skb = ll_dequeue(&sock->lskb, skb_t, node)) != NULL)
        net_skb_free(skb);

    if (sock->proto->release)
        sock->proto->release(sock);
    sem_destroy(&sock->rsem);
    mtx_destroy(&sock->lock);
    kfree(sock);
}

/* Memory used by a packet */
static size_t net_skb_memory(skb_t *skb)
{
    size_t total = sizeof(skb_t) + skb->size;
    skb_t *part;
    for ll_each(&skb->parts, part, skb_t, node)
        total += sizeof(skb_t) + part->size;
    return total;
}

/* The address of the sender, as used by the protocol of the socket */
static uint8_t *net_socket_sender(socket_t *sock, skb_t *skb)
{
    return &skb->addr[skb->addrlen - sock->proto->addrlen];
}

/* The listening socket might have more packets from the new client: move them */
static void net_socket_move(socket_t *sock, socket_t *model)
{
    llhead_t moved = INIT_LLHEAD;
    splock_lock(&model->rlock);
    skb_t *skb = ll_last(&model->lskb, skb_t, node); // The oldest
    while (skb) {
        skb_t *next = ll_previous(&skb->node, skb_t, node);
        if (memcmp(net_socket_sender(model, skb), sock->raddr, sock->proto->addrlen) == 0) {
            ll_remove(&model->lskb, &skb->node);
            model->rmemory -= net_skb_memory(skb);
            ll_enqueue(&moved, &skb->node);
        }
        skb = next;
    }
    splock_unlock(&model->rlock);

    while ((skb = ll_dequeue(&moved, skb_t, node)) != NULL) {
        sem_tryacquire(&model->rsem);
        if (net_socket_push(sock, skb) != 0)
            net_skb_free(skb);
    }
}

/* Create a client socket from a listening one, the packet is always consumed */
static socket_t *net_socket_from(socket_t *model, skb_t *skb)
{
    assert(model != NULL && model->stack != NULL && model->proto != NULL);
    assert(skb != NULL);

    if (model->proto->accept == NULL) {
        net_skb_free(skb);
        return NULL;
    }

    // The packet is there before others can come
    socket_t *sock = net_socket_alloc(model->stack, model->proto, model->protocol);
    net_socket_push(sock, skb);

    // Check with protocol, the client might be known already
    if (model->proto->accept(sock, model, skb) != 0) {
        net_socket_release(sock);
        return NULL;
    }

    net_socket_move(sock, model);
    return sock;
}

 /* Create an endpoint for communication */
socket_t *net_socket(netstack_t *stack, int protocol, int method)
{
    assert(stack != NULL);
    nproto_t *proto = net_protocol(stack, protocol);
    if (proto == NULL || proto->send == NULL || proto->recv == NULL)
        return NULL; // No such protocol or is not socket capable

    socket_t *sock = net_socket_alloc(stack, proto, protocol);

    // Check protocol is accepting
    if (proto->socket && proto->socket(sock, method) != 0) {
        net_socket_release(sock);
        return NULL;
    }

    return sock;
}

/* Close a socket endpoint */
int net_socket_close(socket_t *sock)
{
    int ret = 0;
    mtx_lock(&sock->lock);
    if (sock->proto->close)
        ret = sock->proto->close(sock);
    if (ret == 0)
        sock->flags |= NET_SOCK_CLOSED;
    mtx_unlock(&sock->lock);
    if (ret != 0)
        return ret;

    // Wake up those who wait for a packet, see net_socket_pull()
    sem_release(&sock->rsem);
    net_socket_release(sock);
    return 0;
}

/* Bind a name to a socket - set its local address */
int net_socket_bind(socket_t *sock, uint8_t *addr, size_t len)
{
    if (sock->proto->addrlen != len) {
        errno = EINVAL;
        return -1;
    }
    mtx_lock(&sock->lock);
    if (sock->flags & (NET_ADDR_BINDED | NET_SOCK_CLOSED)) {
        mtx_unlock(&sock->lock);
        errno = EINVAL;
        return -1;
    }
    // The protocol might complete the address
    memcpy(sock->laddr, addr, len);
    if (sock->proto->bind && sock->proto->bind(sock, addr, len) != 0) {
        memset(sock->laddr, 0, len);
        mtx_unlock(&sock->lock);
        return -1;
    }

    sock->flags |= NET_ADDR_BINDED;
    mtx_unlock(&sock->lock);
    return 0;
}

/* Connect a socket with a single address - set its remote address */
int net_socket_connect(socket_t *sock, uint8_t *addr, size_t len)
{
    if (sock->proto->addrlen != len) {
        errno = EINVAL;
        return -1;
    }
    mtx_lock(&sock->lock);
    if (sock->flags & (NET_ADDR_CONNECTED | NET_SOCK_CLOSED)) {
        errno = sock->flags & NET_SOCK_CLOSED ? EBADF : EISCONN;
        mtx_unlock(&sock->lock);
        return -1;
    }
    // The protocol might wait, and the socket be closed meanwhile
    net_socket_open(sock);
    int ret = sock->proto->connect ? sock->proto->connect(sock, addr, len) : 0;
    int err = errno;
    if (ret == 0) {
        memcpy(sock->raddr, addr, len);
        sock->flags |= NET_ADDR_CONNECTED;
    }
    mtx_unlock(&sock->lock);
    net_socket_release(sock);
    errno = err;
    return ret == 0 ? 0 : -1;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

/* Get the next buffer of a message, and move after `len` bytes at most */
static char *net_iter_next(net_iter_t *iter, size_t *len)
{
    while (iter->count > 0 && iter->off >= iter->iov->len) {
        iter->iov++;
        iter->count--;
        iter->off = 0;
    }
    assert(iter->count > 0);
    char *ptr = iter->iov->buf + iter->off;
    *len = MIN(*len, iter->iov->len - iter->off);
    iter->off += *len;
    return ptr;
}

/* Take the next bytes of a message */
int net_iter_read(net_iter_t *iter, void *buf, size_t len)
{
    char *dst = buf;
    while (len > 0) {
        size_t lg = len;
        const char *src = net_iter_next(iter, &lg);
        if (!iter->user)
            memcpy(dst, src, lg);
        else if (copy_from_user(dst, src, lg) != 0)
            return -1;
        dst += lg;
        len -= lg;
    }
    return 0;
}

/* Fill the next bytes of a message */
int net_iter_write(net_iter_t *iter, const void *buf, size_t len)
{
    const char *src = buf;
    while (len > 0) {
        size_t lg = len;
        char *dst = net_iter_next(iter, &lg);
        if (!iter->user)
            memcpy(dst, src, lg);
        else if (copy_to_user(dst, src, lg) != 0)
            return -1;
        src += lg;
        len -= lg;
    }
    return 0;
}

/* Prepare to go through the buffers of a message, gives their total length */
static size_t net_iter_init(net_iter_t *iter, const netmsg_t *msg)
{
    assert(msg != NULL && msg->iolven <= IOVLEN_MAX);
    iter->iov = msg->iov;
    iter->count = msg->iolven;
    iter->off = 0;
    iter->user = msg->user;
    size_t total = 0;
    for (unsigned i = 0; i < msg->iolven; ++i)
        total += MIN(msg->iov[i].len, NET_MAX_MESSAGE);
    return total;
}

/* Sending a series of data to an address, a connected socket doesn't need it */
long net_socket_send(socket_t *sock, const netmsg_t *msg, int flags)
{
    assert(sock != NULL && sock->proto != NULL);
    assert(sock->proto->send != NULL);
    net_iter_t iter;
    size_t len = net_iter_init(&iter, msg);

    // The protocol might wait, and the socket be closed meanwhile
    long ret = -1;
    net_socket_open(sock);
    mtx_lock(&sock->lock);
    if (sock->flags & NET_SOCK_CLOSED)
        errno = EBADF;
    else if (msg->addrlen == sock->proto->addrlen)
        ret = sock->proto->send(sock, msg->addr, &iter, len, flags);
    else if (sock->flags & NET_ADDR_CONNECTED)
        ret = sock->proto->send(sock, sock->raddr, &iter, len, flags);
    else
        errno = sock->proto->next != NULL ? ENOTCONN : EDESTADDRREQ;
    mtx_unlock(&sock->lock);
    int err = errno;
    net_socket_release(sock);
    errno = err;
    return ret;
}

/* Receiving a series of data from an address. The socket isn't locked, or it won't
 * be possible to send something while waiting. */
long net_socket_recv(socket_t *sock, netmsg_t *msg, int flags)
{
    assert(sock != NULL && sock->proto != NULL);
    assert(sock->proto->recv != NULL);
    net_iter_t iter;
    size_t len = net_iter_init(&iter, msg);
    uint8_t addr[NET_MAX_HWADRLEN];

    net_socket_open(sock);
    long ret = sock->proto->recv(sock, addr, &iter, len, flags);
    if (ret >= 0) {
        if (msg->addrlen == sock->proto->addrlen)
            memcpy(msg->addr, addr, sock->proto->addrlen);
        msg->length = ret;
        ret = MIN((size_t)ret, len);
    }
    int err = errno;
    net_socket_release(sock);
    errno = err;
    return ret;
}

/* Writing data to a socket */
long net_socket_write(socket_t *sock, const char *buf, size_t len, int flags)
{
    netmsg_t *msg = kalloc(sizeof(netmsg_t) + sizeof(iovec_t));
    msg->iolven = 1;
    msg->iov[0].buf = (char *)buf;
    msg->iov[0].len = len;
    long bytes = net_socket_send(sock, msg, flags);
    kfree(msg);
    return bytes;
}

/* Reading data from a socket */
long net_socket_read(socket_t *sock, char *buf, size_t len, int flags)
{
    netmsg_t *msg = kalloc(sizeof(netmsg_t) + sizeof(iovec_t));
    msg->iolven = 1;
    msg->iov[0].buf = buf;
    msg->iov[0].len = len;
    long bytes = net_socket_recv(sock, msg, flags);
    kfree(msg);
    return bytes;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

/* Turn the socket into listening mode, or change the number of clients who can wait */
int net_socket_listen(socket_t *sock, int backlog)
{
    int ret = -1;
    mtx_lock(&sock->lock);
    if (sock->flags & NET_SOCK_CLOSED)
        errno = EBADF;
    else if (sock->proto->listen == NULL)
        errno = EOPNOTSUPP;
    else
        ret = sock->proto->listen(sock, backlog);
    if (ret == 0)
        sock->flags |= NET_SOCK_LISTING;
    mtx_unlock(&sock->lock);
    return ret;
}

/* End one or both directions of a connection */
int net_socket_shutdown(socket_t *sock, int how)
{
    int ret = -1;
    mtx_lock(&sock->lock);
    if (sock->flags & NET_SOCK_CLOSED)
        errno = EBADF;
    else if (sock->proto->shutdown == NULL)
        errno = EOPNOTSUPP;
    else
        ret = sock->proto->shutdown(sock, how);
    mtx_unlock(&sock->lock);
    return ret;
}

/* Look for a client socket */
socket_t *net_socket_accept(socket_t *sock, xtime_t timeout)
{
    if (sock->proto->next == NULL && sock->proto->accept == NULL) {
        errno = EOPNOTSUPP;
        return NULL;
    }

    // Without connections, any packet can be a new client
    mtx_lock(&sock->lock);
    if (sock->proto->next == NULL && sock->flags & NET_ADDR_BINDED)
        sock->flags |= NET_SOCK_LISTING;
    bool listing = sock->flags & NET_SOCK_LISTING;
    mtx_unlock(&sock->lock);
    if (!listing) {
        errno = EINVAL;
        return NULL;
    }

    socket_t *client = NULL;
    net_socket_open(sock);
    if (sock->proto->next != NULL) {
        client = sock->proto->next(sock, timeout);
        int err = errno;
        net_socket_release(sock);
        errno = err;
        return client;
    }
    while (client == NULL) {
        // Listen for incoming packet
        skb_t *skb = net_socket_pull(sock, NULL, 0, timeout);
        if (skb != NULL)
            client = net_socket_from(sock, skb);
        else if (timeout >= 0 || (sock->flags & NET_SOCK_CLOSED))
            break;
    }
    net_socket_release(sock);
    return client;
}

/* Wait for an incoming packet on this socket. A signal can stop it, only the tasks
 * of the applications receive some. */
skb_t *net_socket_pull(socket_t *sock, uint8_t *addr, int length, xtime_t timeout)
{
    struct timespec xt = net_timeout(timeout);
    int ret = timeout == 0 ? sem_tryacquire(&sock->rsem) : sem_acquire_intr(&sock->rsem, timeout < 0 ? NULL : &xt);
    if (ret != thrd_success) {
        errno = ret == thrd_busy ? EAGAIN : EINTR;
        return NULL;
    }

    if (sock->flags & NET_SOCK_CLOSED) {
        sem_release(&sock->rsem); // For the next one
        errno = EBADF;
        return NULL;
    }

    splock_lock(&sock->rlock);
    skb_t *skb = ll_dequeue(&sock->lskb, skb_t, node);
    if (skb != NULL)
        sock->rmemory -= net_skb_memory(skb);
    splock_unlock(&sock->rlock);
    if (skb == NULL)
        errno = EAGAIN;
    return skb;
}

/* Signal an incoming packet on this socket. If the queue is full returns -1, and
 * the caller still has the packet. */
int net_socket_push(socket_t *sock, skb_t *skb)
{
    size_t memory = net_skb_memory(skb);
    splock_lock(&sock->rlock);
    if (sock->lskb.count_ >= NET_MAX_SOCK_QUEUE || sock->rmemory + memory > NET_MAX_SOCK_MEMORY) {
        splock_unlock(&sock->rlock);
        return -1;
    }
    ll_enqueue(&sock->lskb, &skb->node);
    sock->rmemory += memory;
    splock_unlock(&sock->rlock);
    sem_release(&sock->rsem);
    return 0;
}

EXPORT_SYMBOL(net_socket, 0);
EXPORT_SYMBOL(net_socket_close, 0);
EXPORT_SYMBOL(net_socket_open, 0);
EXPORT_SYMBOL(net_socket_release, 0);
EXPORT_SYMBOL(net_socket_bind, 0);
EXPORT_SYMBOL(net_socket_connect, 0);
EXPORT_SYMBOL(net_socket_send, 0);
EXPORT_SYMBOL(net_socket_recv, 0);
EXPORT_SYMBOL(net_iter_read, 0);
EXPORT_SYMBOL(net_iter_write, 0);
EXPORT_SYMBOL(net_socket_write, 0);
EXPORT_SYMBOL(net_socket_read, 0);
EXPORT_SYMBOL(net_socket_listen, 0);
EXPORT_SYMBOL(net_socket_shutdown, 0);
EXPORT_SYMBOL(net_socket_accept, 0);
EXPORT_SYMBOL(net_socket_pull, 0);
EXPORT_SYMBOL(net_socket_push, 0);

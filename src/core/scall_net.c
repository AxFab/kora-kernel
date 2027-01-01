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
#include <kernel/tasks.h>
#include <kernel/memory.h>
#include <kernel/vfs.h>
#include <kernel/net.h>
#include <kernel/errno.h>
#include <kernel/signum.h>
#include <kernel/fcntl.h>
#include <kernel/syscalls.h>

/* The sockets of the applications. The network knows nothing about the files: here a
 * socket becomes an inode without any name (FL_SOCK), so that a descriptor can be closed,
 * duplicated or given to another program as any other file. */

/* The `fcntl` commands of the C library, see its <bits/fcntl.h> */
#define F_GETFL 3
#define F_SETFL 4

/* An IPv4 address, that's `struct sockaddr_in` on the C library */
struct sockaddr_ip4 {
    uint16_t family;
    uint16_t port; // Big endian
    uint8_t ip[4];
    uint8_t zero[8];
};

/* Used by the protocol: the address then the port */
#define IP4_ADDRESS 6

/* The options are kept on the inode */
struct sockfile {
    socket_t *sock;
    int type;
    bool nonblock;
    bool broadcast; // Only kept for who asks, it's always allowed
};

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* A program calling read() or write() uses a single buffer of its memory */
static netmsg_t *socket_message(char *buf, size_t len, int flags)
{
    netmsg_t *msg = kalloc(sizeof(netmsg_t) + sizeof(iovec_t));
    msg->user = flags & IO_USER;
    msg->iolven = 1;
    msg->iov[0].buf = buf;
    msg->iov[0].len = len;
    return msg;
}

/* A message is on the heap of the kernel until it's sent */
static int socket_require(size_t len)
{
    return page_require(MIN(len, 0x10000) * 2 / PAGE_SIZE + 1);
}

static int socket_read(inode_t *ino, char *buf, size_t len, xoff_t off, int flags)
{
    struct sockfile *file = ino->fl_data;
    netmsg_t *msg = socket_message(buf, len, flags);
    long ret = net_socket_recv(file->sock, msg, file->nonblock || flags & IO_NOBLOCK ? NET_MSG_NOWAIT : 0);
    kfree(msg);
    return ret;
}

static int socket_write(inode_t *ino, const char *buf, size_t len, xoff_t off, int flags)
{
    struct sockfile *file = ino->fl_data;
    if (socket_require(len) != 0)
        return -1;
    netmsg_t *msg = socket_message((char *)buf, len, flags);
    long ret = net_socket_send(file->sock, msg, file->nonblock || flags & IO_NOBLOCK ? NET_MSG_NOWAIT : 0);
    kfree(msg);
    return ret;
}

/* With the last descriptor the port is free at once, and the tasks waiting for a message
 * have to give up. They still use the inode. */
static void socket_usage(inode_t *ino, int flags, int use)
{
    struct sockfile *file = ino->fl_data;
    if (use < 0)
        net_socket_close(file->sock);
}

static void socket_destroy(inode_t *ino)
{
    struct sockfile *file = ino->fl_data;
    net_socket_release(file->sock);
    kfree(file);
}

static int socket_ioctl(inode_t *ino, int cmd, void **params)
{
    struct sockfile *file = ino->fl_data;
    if (cmd == F_GETFL)
        return O_RDWR | (file->nonblock ? O_NONBLOCK : 0);
    if (cmd == F_SETFL) {
        file->nonblock = (size_t)params[0] & O_NONBLOCK;
        return 0;
    }
    errno = EINVAL;
    return -1;
}

static fl_ops_t socket_ops = {
    .read = socket_read,
    .write = socket_write,
    .usage = socket_usage,
    .destroy = socket_destroy,
    .user = true,
};

static ino_ops_t socket_ino_ops = {
    .ioctl = socket_ioctl,
};

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Get the file of a socket, it must be released after usage */
static file_t *socket_use(int fd, struct sockfile **psocket)
{
    file_t *file = file_use(__current->fset, fd);
    if (file == NULL)
        return NULL;
    if (file->ino->type != FL_SOCK) {
        file_release(file);
        errno = ENOTSOCK;
        return NULL;
    }
    *psocket = file->ino->fl_data;
    return file;
}

/* Release a file without changing the error */
static long socket_done(file_t *file, long ret)
{
    int err = errno;
    file_release(file);
    errno = err;
    return ret;
}

/* Read an address given by the application */
static int address_from_user(uint8_t *addr, const void *ptr, size_t len)
{
    struct sockaddr_ip4 value;
    if (len < sizeof(value)) {
        errno = EINVAL;
        return -1;
    }
    if (check_user(ptr, sizeof(value), VM_RD) != 0 || copy_from_user(&value, ptr, sizeof(value)) != 0)
        return -1;
    if (value.family != AF_INET) {
        errno = EAFNOSUPPORT;
        return -1;
    }
    memcpy(addr, value.ip, 4);
    memcpy(&addr[4], &value.port, 2);
    return 0;
}

/* Give an address to the application, cut when its buffer is too small. Returns the
 * length of the whole address. */
static long address_to_user(void *ptr, size_t len, const uint8_t *addr)
{
    struct sockaddr_ip4 value = { .family = AF_INET };
    memcpy(value.ip, addr, 4);
    memcpy(&value.port, &addr[4], 2);
    len = MIN(len, sizeof(value));
    if (check_user(ptr, len, VM_WR) != 0 || copy_to_user(ptr, &value, len) != 0)
        return -1;
    return sizeof(value);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Give a descriptor to a socket, which is closed on error. The reference of the caller
 * is now the one released by net_socket_close(). */
static long socket_descriptor(socket_t *sock, int type, int options)
{
    struct sockfile *file = kalloc(sizeof(struct sockfile));
    file->sock = net_socket_open(sock);
    file->type = type;
    file->nonblock = options & SOCK_NONBLOCK;

    inode_t *ino = vfs_inode(1, FL_SOCK, NULL, &socket_ino_ops);
    ino->fl_data = file;
    ino->fops = &socket_ops;
    file_t *stream = file_from_inode(ino, VM_RW);
    vfs_close_inode(ino);
    return resx_put(__current->fset, RESX_FILE, stream, (void *)file_close);
}

/* Create a socket, for UDP or TCP over IPv4 */
long sys_socket(int domain, int type, int protocol)
{
    socket_t *sock = NULL;
    int options = type & ~SOCK_TYPE_MASK;
    int kproto = 0;
    type &= SOCK_TYPE_MASK;
    if (domain != AF_INET)
        errno = EAFNOSUPPORT;
    else if (options & ~(SOCK_NONBLOCK | SOCK_CLOEXEC))
        errno = EINVAL;
    else if (domain == AF_INET && type == SOCK_DGRAM && (protocol == 0 || protocol == IPPROTO_UDP))
        kproto = NET_AF_UDP;
    else if (domain == AF_INET && type == SOCK_STREAM && (protocol == 0 || protocol == IPPROTO_TCP))
        kproto = NET_AF_TCP;
    else
        errno = EPROTONOSUPPORT;

    if (kproto == 0 || page_require(1) != 0)
        return -1;

    sock = net_socket(net_stack(), kproto, 0);
    if (sock == NULL) { // The driver isn't there
        errno = EAFNOSUPPORT;
        return -1;
    }
    return socket_descriptor(sock, type, options);
}

/* Set the local address of a socket */
long sys_bind(int fd, const void *addr, size_t len)
{
    struct sockfile *sf;
    uint8_t address[IP4_ADDRESS];
    file_t *file = socket_use(fd, &sf);
    if (file == NULL)
        return -1;
    long ret = address_from_user(address, addr, len);
    if (ret == 0)
        ret = net_socket_bind(sf->sock, address, IP4_ADDRESS);
    return socket_done(file, ret);
}

/* Select the only address to talk to */
long sys_connect(int fd, const void *addr, size_t len)
{
    struct sockfile *sf;
    uint8_t address[IP4_ADDRESS];
    file_t *file = socket_use(fd, &sf);
    if (file == NULL)
        return -1;
    long ret = address_from_user(address, addr, len);
    if (ret == 0)
        ret = net_socket_connect(sf->sock, address, IP4_ADDRESS);
    return socket_done(file, ret);
}

/* Get ready for clients, `backlog` of them can wait for sys_accept() */
long sys_listen(int fd, int backlog)
{
    struct sockfile *sf;
    file_t *file = socket_use(fd, &sf);
    if (file == NULL)
        return -1;
    return socket_done(file, net_socket_listen(sf->sock, backlog));
}

/* Wait for a client, and give a new descriptor to talk to it. `addr` can be NULL, otherwise
 * it gets the address of the client, and `len` its length. */
long sys_accept(int fd, void *addr, uint32_t *len, int options)
{
    struct sockfile *sf;
    uint32_t length = 0;
    if (options & ~(SOCK_NONBLOCK | SOCK_CLOEXEC)) {
        errno = EINVAL;
        return -1;
    }
    file_t *file = socket_use(fd, &sf);
    if (file == NULL)
        return -1;
    if (sf->sock->proto->listen == NULL) { // UDP doesn't have any connection
        errno = EOPNOTSUPP;
        return socket_done(file, -1);
    }

    // Look at everything first, a client can't be accepted twice
    if (addr != NULL) {
        if (check_user(len, sizeof(length), VM_RW) != 0 || copy_from_user(&length, len, sizeof(length)) != 0)
            return socket_done(file, -1);
        if (check_user(addr, MIN(length, sizeof(struct sockaddr_ip4)), VM_WR) != 0)
            return socket_done(file, -1);
    }
    if (page_require(1) != 0)
        return socket_done(file, -1);

    socket_t *client = net_socket_accept(sf->sock, sf->nonblock ? 0 : sf->sock->rtimeout);
    if (client == NULL)
        return socket_done(file, -1);
    if (addr != NULL) {
        long ret = address_to_user(addr, length, client->raddr);
        length = ret;
        if (ret < 0 || copy_to_user(len, &length, sizeof(length)) != 0) {
            int err = errno;
            net_socket_close(client);
            errno = err;
            return socket_done(file, -1);
        }
    }
    return socket_done(file, socket_descriptor(client, sf->type, options));
}

/* End one or both directions of a connection, the descriptor is still open */
long sys_shutdown(int fd, int how)
{
    struct sockfile *sf;
    file_t *file = socket_use(fd, &sf);
    if (file == NULL)
        return -1;
    long ret = -1;
    if (how == SHUT_RD || how == SHUT_WR || how == SHUT_RDWR)
        ret = net_socket_shutdown(sf->sock, how == SHUT_RD ? NET_SHUT_RD : how == SHUT_WR ? NET_SHUT_WR : NET_SHUT_RD | NET_SHUT_WR);
    else
        errno = EINVAL;
    return socket_done(file, ret);
}

/* Read the description of a message, and check its buffers */
static netmsg_t *message_from_user(struct msghdr *header, const struct msghdr *ptr, int access)
{
    if (check_user(ptr, sizeof(*header), VM_RD) != 0 || copy_from_user(header, ptr, sizeof(*header)) != 0)
        return NULL;
    size_t count = header->iovlen;
    if (count > IOVLEN_MAX) {
        errno = EMSGSIZE;
        return NULL;
    }

    size_t size = count * sizeof(iovec_t);
    if (check_user(header->iov, size, VM_RD) != 0)
        return NULL;
    netmsg_t *msg = kalloc(sizeof(netmsg_t) + size);
    msg->user = true;
    msg->iolven = count;
    int ret = size == 0 ? 0 : copy_from_user(msg->iov, header->iov, size);
    for (size_t i = 0; ret == 0 && i < count; ++i)
        ret = check_user(msg->iov[i].buf, msg->iov[i].len, access);
    if (ret == 0)
        return msg;
    int err = errno;
    kfree(msg);
    errno = err;
    return NULL;
}

/* Send a message, to the address it gives or to the one of connect() */
long sys_sendmsg(int fd, const struct msghdr *ptr, int flags)
{
    struct sockfile *sf;
    struct msghdr header;
    if (flags & ~(MSG_DONTWAIT | MSG_NOSIGNAL)) {
        errno = EOPNOTSUPP;
        return -1;
    }
    file_t *file = socket_use(fd, &sf);
    if (file == NULL)
        return -1;

    long ret = -1;
    netmsg_t *msg = message_from_user(&header, ptr, VM_RD);
    if (msg == NULL)
        return socket_done(file, -1);
    size_t total = 0;
    for (unsigned i = 0; i < msg->iolven; ++i)
        total += MIN(msg->iov[i].len, 0x10000);
    if (header.name == NULL || address_from_user(msg->addr, header.name, header.namelen) == 0) {
        msg->addrlen = header.name != NULL ? IP4_ADDRESS : 0;
        if (socket_require(total) == 0)
            ret = net_socket_send(sf->sock, msg, sf->nonblock || flags & MSG_DONTWAIT ? NET_MSG_NOWAIT : 0);
    }
    int err = errno;
    kfree(msg);
    if (ret < 0 && err == EPIPE && !(flags & MSG_NOSIGNAL)) {
        // As for write(), see sys_write()
        splock_lock(&__scheduler.lock);
        task_raise_thread(__current, SIGPIPE, NULL);
        splock_unlock(&__scheduler.lock);
    }
    errno = err;
    return socket_done(file, ret);
}

/* Wait for a message, and give the address of the sender */
long sys_recvmsg(int fd, struct msghdr *ptr, int flags)
{
    struct sockfile *sf;
    struct msghdr header;
    if (flags & ~(MSG_DONTWAIT | MSG_TRUNC)) {
        errno = EOPNOTSUPP;
        return -1;
    }
    file_t *file = socket_use(fd, &sf);
    if (file == NULL)
        return -1;

    // Look at everything first, a message can't be received twice
    netmsg_t *msg = NULL;
    if (check_user(ptr, sizeof(header), VM_RW) == 0)
        msg = message_from_user(&header, ptr, VM_WR);
    if (msg == NULL)
        return socket_done(file, -1);
    long ret = header.name == NULL ? 0 : check_user(header.name, MIN(header.namelen, sizeof(struct sockaddr_ip4)), VM_WR);
    if (ret == 0) {
        msg->addrlen = IP4_ADDRESS;
        ret = net_socket_recv(sf->sock, msg, sf->nonblock || flags & MSG_DONTWAIT ? NET_MSG_NOWAIT : 0);
    }
    if (ret >= 0) {
        header.flags = msg->length > (size_t)ret ? MSG_TRUNC : 0;
        header.controllen = 0;
        if (flags & MSG_TRUNC)
            ret = msg->length;
        long len = header.name == NULL ? 0 : address_to_user(header.name, header.namelen, msg->addr);
        header.namelen = len;
        if (len < 0 || copy_to_user(ptr, &header, sizeof(header)) != 0)
            ret = -1;
    }
    int err = errno;
    kfree(msg);
    errno = err;
    return socket_done(file, ret);
}

/* Give the address of a socket, or the one it is connected to. Returns its length. */
long sys_sockname(int fd, void *addr, size_t len, int peer)
{
    struct sockfile *sf;
    file_t *file = socket_use(fd, &sf);
    if (file == NULL)
        return -1;
    long ret = -1;
    if (peer && !(sf->sock->flags & NET_ADDR_CONNECTED))
        errno = ENOTCONN;
    else
        ret = address_to_user(addr, len, peer ? sf->sock->raddr : sf->sock->laddr);
    return socket_done(file, ret);
}

/* Read or change (`set`) an option, all of them are an `int64_t` */
long sys_sockopt(int fd, int option, int64_t *ptr, int set)
{
    struct sockfile *sf;
    int64_t value;
    if (check_user(ptr, sizeof(value), set ? VM_RD : VM_WR) != 0 || (set && copy_from_user(&value, ptr, sizeof(value)) != 0))
        return -1;
    file_t *file = socket_use(fd, &sf);
    if (file == NULL)
        return -1;

    long ret = 0;
    socket_t *sock = sf->sock;
    switch (option) {
    case SO_RCVTIMEO: // In microseconds, zero is no limit
        if (set && value < 0) {
            errno = EINVAL;
            ret = -1;
        } else if (set)
            sock->rtimeout = value == 0 ? -1 : value;
        else
            value = MAX(0, sock->rtimeout);
        break;
    case SO_REUSEADDR: // For bind(), see ip4_socket_bind()
        mtx_lock(&sock->lock);
        if (!set)
            value = sock->flags & NET_SOCK_REUSE ? 1 : 0;
        else if (value)
            sock->flags |= NET_SOCK_REUSE;
        else
            sock->flags &= ~NET_SOCK_REUSE;
        mtx_unlock(&sock->lock);
        break;
    case SO_BROADCAST:
        if (set)
            sf->broadcast = value != 0;
        else
            value = sf->broadcast ? 1 : 0;
        break;
    case SO_TYPE:
    case SO_ERROR:
    case SO_ACCEPTCONN:
        if (!set) {
            value = option == SO_TYPE ? sf->type : option == SO_ACCEPTCONN && sock->flags & NET_SOCK_LISTING ? 1 : 0;
            break;
        }
        /* fall through */
    default:
        errno = ENOPROTOOPT;
        ret = -1;
        break;
    }
    if (ret == 0 && !set)
        ret = copy_to_user(ptr, &value, sizeof(value));
    return socket_done(file, ret);
}

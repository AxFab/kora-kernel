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
#include "../cli.h"
#include <stdlib.h>
#include <stdint.h>
#include <kernel/threads.h>
#include <kernel/net.h>
#include <kernel/errno.h>
#include <kernel/stdc.h>
#include <kora/mcrs.h>
#include <kora/time.h>
#include <math.h>

int alloc_check();

#include "../../drivers/net/ip4/ip4.h"

int ip4_readaddr(uint8_t *addr, const char *str);

// ======================================================

typedef struct
{
    void *ptr;
    size_t len;
    int type;
} buffer_t;

typedef struct subnet subnet_t;

int task_start(const char *name, void *func, void *arg);

netstack_t *lan_init(const char *name, int cards);
int lan_connect(subnet_t *subnet, ifnet_t *ifnet);
int lan_disconnect(subnet_t *subnet, ifnet_t *ifnet);
void lan_lose(int count);
void lan_shuffle(int count, int copies);
void lan_noise(int lost, int late);
int lan_fuzz(subnet_t *subnet, int count, unsigned seed);

struct subnet
{
    size_t len;
    ifnet_t *slots[0];
};

/* Only used by the messages of the applications, see `netmsg_t::user` */
int copy_from_user(void *buf, const void *ptr, size_t len)
{
    memcpy(buf, ptr, len);
    return 0;
}

int copy_to_user(void *ptr, const void *buf, size_t len)
{
    memcpy(ptr, buf, len);
    return 0;
}

#define MAX_MESSAGE 0x10000

// ======================================================

char* vfs_inokey(void* ino, char* tmp)
{
    tmp[0] = '\0';
    return tmp;
}

const char *ksymbol(size_t ptr, char *buf, size_t len)
{
    buf[0] = '\0';
    return buf;
}

//size_t block_fetch(void *ino, xoff_t off) { return 0; }
//int block_release(void *ino, xoff_t off, size_t page, bool dirty) { return -1; }

size_t vfs_fetch_page(void *ino, xoff_t off) { return 0; }
int vfs_release_page(void *ino, xoff_t off, size_t pg, bool dirty) { return -1; }

// ======================================================

int test_ping()
{
    subnet_t subnet;
    memset(&subnet, 0, sizeof(subnet_t));
    // We create a small fake network
    netstack_t* ndGateway = lan_init("Gateway", 1);
    netstack_t* ndAlice = lan_init("Alice", 1);

    ifnet_t* gateway_eth0 = net_interface(ndGateway, NET_AF_ETH, 0);
    ip4_config(gateway_eth0, "ip=192.168.0.1 dhcp-server");
    struct timespec st = { .tv_sec = 1, .tv_nsec = 0 };
    thrd_sleep(&st, NULL); // Give time to setup (1s)

    // We plug Alice to an interface of the Gateway
    lan_connect(&subnet, gateway_eth0);
    lan_connect(&subnet, net_interface(ndAlice, NET_AF_ETH, 0));

    thrd_sleep(&st, NULL);
    uint8_t ip[4];
    ip4_readip(ip, "192.168.0.1");
    ip4_route_t route;
    ip4_find_route(ndAlice, &route, ip);
    net_qry_t qry;
    icmp_ping(&route, "ABCD", 4, &qry);

    // We wait...
    st.tv_sec = 1500;
    thrd_sleep(&st, NULL);
    return 0;
}

int test_service()
{
    int len = sizeof(subnet_t) + 4 * sizeof(void *);
    subnet_t *subnet = malloc(len);
    memset(subnet, 0, len);
    subnet->len = 4;

    // We create a small fake network
    netstack_t* ndAlice = lan_init("Alice", 1);
    netstack_t* ndBob = lan_init("Bob", 1);

    ifnet_t* alice_eth0 = net_interface(ndAlice, NET_AF_ETH, 1);
    ip4_config(alice_eth0, "ip=192.168.0.1");

    ifnet_t* bob_eth0 = net_interface(ndBob, NET_AF_ETH, 1);
    ip4_config(bob_eth0, "ip=192.168.0.2");

    struct timespec st = { .tv_sec = 1, .tv_nsec = 0 };
    thrd_sleep(&st, NULL); // Give time to setup (1s)

    // We plug Alice to an interface of the Gateway
    lan_connect(subnet, alice_eth0);
    lan_connect(subnet, bob_eth0);

    st.tv_sec = 2;
    thrd_sleep(&st, NULL); // Give time to setup (2s)


    // Alice open a IP4/UDP socket
    socket_t *alice_srv = net_socket(ndAlice, NET_AF_UDP, 0);
    if (alice_srv == NULL)
        return -1;

    // Alice bind the UDP socket to port 7003
    uint8_t ipaddr[6] = { 0 };
    ipaddr[4] = htons(7003) & 0xff;
    ipaddr[5] = htons(7003) >> 8;
    net_socket_bind(alice_srv, ipaddr, 6);

    // Alice accept connection (async)
    net_socket_accept(alice_srv, false);

    // Bob open a IP4/UDP socket
    socket_t* bob_cnx = net_socket(ndBob, NET_AF_UDP, 0);

    // Bob connect to UDP port 7003 on 192.168.0.1
    ipaddr[0] = 192;
    ipaddr[1] = 168;
    ipaddr[2] = 0;
    ipaddr[3] = 1;
    ipaddr[4] = htons(7003) & 0xff;
    ipaddr[5] = htons(7003) >> 8;
    net_socket_connect(bob_cnx, ipaddr, 6);

    // Check Alice have a connection (TCP)

    // Bob say "Hello, I'm Bob"
    net_socket_write(bob_cnx, "Hello, I'm Bob\n", strlen("Hello, I'm Bob\n"), 0);

    // Alice read the message
    socket_t *alice_cnx = net_socket_accept(alice_srv, true);
    if (alice_cnx == NULL)
        return -1;
    char buf[128];
    net_socket_read(alice_cnx, buf, 128, 0);
    // Check it's equal to it!

    // Alice send "Hello Bob, I'm Alice"
    net_socket_write(alice_cnx, "Hello Bob, I'm Alice\n", strlen("Hello Bob, I'm Alice\n"), 0);

    // Bob read the message
    net_socket_read(bob_cnx, buf, 128, 0);
    // Bob close the socket
    net_socket_close(bob_cnx);

    // Alice loose connection (TCP)



    // We wait...
    // Sleep(1500000);

    return 0;
}

int test_router()
{
    subnet_t subnet1;
    memset(&subnet1, 0, sizeof(subnet_t));

    subnet_t subnet2;
    memset(&subnet2, 0, sizeof(subnet_t));


    // We create a small fake network
    netstack_t* ndGateway = lan_init("Gateway", 2);
    netstack_t* ndAlice = lan_init("Alice", 1);
    netstack_t* ndBob = lan_init("Bob", 1);
    netstack_t* ndCharlie = lan_init("Charlie", 1);

    ifnet_t* gateway_eth0 = net_interface(ndGateway, NET_AF_ETH, 0);
    ip4_config(gateway_eth0, "ip=192.168.0.1 dhcp-server");

    ifnet_t* gateway_eth1 = net_interface(ndGateway, NET_AF_ETH, 1);
    ip4_config(gateway_eth1, "ip=192.168.128.1 dhcp-server");
    struct timespec st = { .tv_sec = 1, .tv_nsec = 0 };
    thrd_sleep(&st, NULL); // Give time to setup (1s)

    // We plug Alice to an interface of the Gateway
    lan_connect(&subnet1, gateway_eth0);
    lan_connect(&subnet1, net_interface(ndAlice, NET_AF_ETH, 0));

    lan_connect(&subnet2, gateway_eth1);
    lan_connect(&subnet2, net_interface(ndBob, NET_AF_ETH, 0));
    lan_connect(&subnet2, net_interface(ndCharlie, NET_AF_ETH, 0));


    // We wait...
    st.tv_sec = 1500;
    thrd_sleep(&st, NULL);

    return 0;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

#define OBJ_BUFFER 1
#define OBJ_SUBNET 2
#define OBJ_NSTACK 3
#define OBJ_SOCKET 4

static ifnet_t *fetch_ifnet(char *name)
{
    char *host = strtok(name, ":");
    char *prot = strtok(NULL, ":");
    int idx = strtol(strtok(NULL, ":"), NULL, 10);
    netstack_t *stack = cli_fetch(name, OBJ_NSTACK);
    if (stack == NULL) {
        printf("The stack '%s' doesn't exist\n", host);
        return NULL;
    }
    ifnet_t *ifnet = net_interface(stack, NET_AF_ETH, idx);
    if (ifnet == NULL) {
        printf("The device '%s:%d' doesn't exist on stack %s\n", prot, idx, host);
        return NULL;
    }
    return ifnet;
}

static subnet_t *fetch_subnet(char *name)
{
    subnet_t *subnet = cli_fetch(name, OBJ_SUBNET);
    if (subnet == NULL) {
        subnet = calloc(sizeof(subnet_t) + 16 * sizeof(void *), 1);
        subnet->len = 16;
        cli_store(name, subnet, OBJ_SUBNET);
    }
    return subnet;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

int do_node(void *cfg, size_t *params)
{
    char *name = (char *)params[0];
    int cards = (int)params[1];
    netstack_t *stack = lan_init(name, cards);
    if (stack == NULL)
        return cli_error("Unable to initizalise stack %s\n", name);
    cli_store(name, stack, OBJ_NSTACK);
    return 0;
}

int do_kill(void *cfg, size_t *params)
{
    char *host = (char *)params[0];
    netstack_t *stack = cli_fetch(host, OBJ_NSTACK);
    if (stack == NULL)
        return cli_error("Unable to find the stack named '%s'\n", host);
    cli_remove(host, OBJ_NSTACK);
    int ret = net_destroy_stack(stack);
    return ret;
}

int do_link(void *cfg, size_t * params)
{
    char *lan = (char *)params[0];
    char *name = (char *)params[1];
    subnet_t *subnet = fetch_subnet(lan);
    ifnet_t *ifnet = fetch_ifnet(name);
    if (subnet == NULL || ifnet == NULL)
        return -1;
    lan_connect(subnet, ifnet);
    return 0;
}

int do_unlink(void *cfg, size_t *params)
{
    char *lan = (char *)params[0];
    char *name = (char *)params[1];
    subnet_t *subnet = fetch_subnet(lan);
    ifnet_t *ifnet = fetch_ifnet(name);
    if (subnet == NULL || ifnet == NULL)
        return -1;
    int stay = lan_disconnect(subnet, ifnet);
    if (stay == 0) {
        cli_remove(lan, OBJ_SUBNET);
        free(subnet);
    }
    return 0;
}

int do_tempo(void *cfg, size_t *params)
{
    struct timespec sl;
    sl.tv_sec = 0;
    sl.tv_nsec = 500 * 1000 * 1000;
    thrd_sleep(&sl, NULL);
    return 0;
}

int do_wait(void *cfg, size_t *params)
{
    struct timespec sl = { .tv_sec = params[0] / 1000, .tv_nsec = (params[0] % 1000) * 1000000 };
    thrd_sleep(&sl, NULL);
    return 0;
}

int do_text(void *cfg, size_t *params)
{
    char *name = (char *)params[0];
    char *value = (char *)params[1];
    buffer_t *buffer = cli_fetch(name, OBJ_BUFFER);
    if (buffer != NULL) {
        free(buffer->ptr);
        free(buffer);
    }
    buffer = malloc(sizeof(buffer_t));
    buffer->ptr = strdup(value);
    buffer->len = strlen(value);
    buffer->type = 1;
    cli_store(name, buffer, OBJ_BUFFER);
    return 0;
}


int do_rmbuf(void *cfg, size_t *params)
{
    char *name = (char *)params[0];
    buffer_t *buffer = cli_fetch(name, OBJ_BUFFER);
    if (buffer == NULL)
        return cli_error("Unknwon buffer");
    free(buffer->ptr);
    free(buffer);
    cli_remove(name, OBJ_BUFFER);
    return 0;
}

int do_expect(void *cfg, size_t * params)
{
    char *cmd = (char *)params[0];
    char *oprd0 = (char *)params[1];
    char *oprd1 = (char *)params[2];

    if (strcmp(cmd, "EQ") == 0) {
        buffer_t *buf0 = cli_fetch(oprd0, OBJ_BUFFER);
        buffer_t *buf1 = cli_fetch(oprd1, OBJ_BUFFER);
        if (buf0 == NULL || buf1 == NULL)
            return cli_error("Unavailable operands");
        if (buf0->len != buf1->len || memcmp(buf0->ptr, buf1->ptr, buf0->len) != 0)
            return -1;
        return 0;

    } else if (strcmp(cmd, "NULL") == 0) {
        return cli_fetch(oprd0, OBJ_SOCKET) == NULL ? 0 : -1;

    } else if (strcmp(cmd, "NONULL") == 0) {
        socket_t *sock = cli_fetch(oprd0, OBJ_SOCKET);
        if (sock == NULL)
            return -1;
        return 0;
    }

    return cli_error("Unknown operator %s", cmd);
}

int do_print(void *cfg, size_t *params)
{
    char *name = (char *)params[0];
    buffer_t *buffer = cli_fetch(name, OBJ_BUFFER);
    printf("Value %s:\n", name);
    kdump(buffer->ptr, (int)buffer->len);
    return 0;
}

int do_socket(void *cfg, size_t *params)
{
    char *host = (char *)params[0];
    char *name = (char *)params[1];
    char *protol = (char *)params[2];
    // char *method = (char *)params[3];
    netstack_t *stack = cli_fetch(host, OBJ_NSTACK);
    int protocol = 0;
    if (strcmp(protol, "udp") == 0 || strcmp(protol, "udp/ip4") == 0)
        protocol = NET_AF_UDP;
    else if (strcmp(protol, "tcp") == 0 || strcmp(protol, "tcp/ip4") == 0)
        protocol = NET_AF_TCP;
    socket_t *sock = net_socket(stack, protocol, 0);
    if (sock == NULL) {
        printf("Unable to create the socket\n");
        return -1;
    }
    cli_store(name, sock, OBJ_SOCKET);
    return 0;
}

int do_close(void *cfg, size_t *params)
{
    char *name = (char *)params[0];
    socket_t *sock = cli_fetch(name, OBJ_SOCKET);
    if (sock == NULL)
        return cli_error("Unknwon socket\n");
    int ret = net_socket_close(sock);
    if (ret == 0)
        cli_remove(name, OBJ_SOCKET);
    return ret;
}

int do_bind(void *cfg, size_t *params)
{
    char *name = (char *)params[0];
    char *addr = (char *)params[1];
    uint8_t haddr[NET_MAX_HWADRLEN];
    socket_t *sock = cli_fetch(name, OBJ_SOCKET);
    if (sock == NULL) {
        printf("Unknwon socket\n");
        return -1;
    }
    if (ip4_readaddr(haddr, addr) != 0)
        return cli_error("Wrong address\n");
    return net_socket_bind(sock, haddr, 6);
}

int do_connect(void *cfg, size_t *params)
{
    char *name = (char *)params[0];
    char *addr = (char *)params[1];
    uint8_t haddr[NET_MAX_HWADRLEN];
    socket_t *sock = cli_fetch(name, OBJ_SOCKET);
    if (sock == NULL) {
        printf("Unknwon socket\n");
        return -1;
    }
    if (ip4_readaddr(haddr, addr) != 0)
        return cli_error("Wrong address\n");
    return net_socket_connect(sock, haddr, 6);
}

int do_send(void *cfg, size_t *params)
{
    char *name = (char *)params[0];
    char *buff = (char *)params[1];
    socket_t *sock = cli_fetch(name, OBJ_SOCKET);
    buffer_t *buffer = cli_fetch(buff, OBJ_BUFFER);
    if (sock == NULL || buffer == NULL)
        return cli_error("Unknwon element");
    long bytes = net_socket_write(sock, (const char *)buffer->ptr, buffer->len, 0);
    return bytes == (long)buffer->len ? 0 : -1;
}

int do_recv(void *cfg, size_t *params)
{
    char *name = (char *)params[0];
    char *buff = (char *)params[1];
    socket_t *sock = cli_fetch(name, OBJ_SOCKET);
    buffer_t *buffer = cli_fetch(buff, OBJ_BUFFER);
    if (buffer == NULL)
        buffer = malloc(sizeof(buffer_t));
    else
        free(buffer->ptr);
    buffer->ptr = malloc(MAX_MESSAGE);
    buffer->len = MAX_MESSAGE;
    buffer->type = 1;
    cli_store(buff, buffer, OBJ_BUFFER);
    if (sock == NULL || buffer == NULL)
        return cli_error("Unknwon element");
    long ret = net_socket_read(sock, buffer->ptr, buffer->len, 0);
    buffer->len = MAX(0, ret);
    if (ret < 0)
        return cli_error("Did not received any data\n");
    return 0;
}

/* The message is made of several parts */
int do_sendto(void *cfg, size_t *params)
{
    socket_t *sock = cli_fetch((char *)params[0], OBJ_SOCKET);
    buffer_t *buffer = cli_fetch((char *)params[2], OBJ_BUFFER);
    if (sock == NULL || buffer == NULL)
        return cli_error("Unknwon element");
    netmsg_t *msg = calloc(1, sizeof(netmsg_t) + 2 * sizeof(iovec_t));
    msg->addrlen = 6;
    msg->iolven = 2;
    msg->iov[0].buf = buffer->ptr;
    msg->iov[0].len = buffer->len / 3;
    msg->iov[1].buf = (char *)buffer->ptr + buffer->len / 3;
    msg->iov[1].len = buffer->len - buffer->len / 3;
    long bytes = -1;
    if (ip4_readaddr(msg->addr, (char *)params[1]) == 0)
        bytes = net_socket_send(sock, msg, 0);
    free(msg);
    return bytes == (long)buffer->len ? 0 : -1;
}

/* Receive a message on several parts, and check the address of the sender (the port only if provided) */
int do_recvfrom(void *cfg, size_t *params)
{
    socket_t *sock = cli_fetch((char *)params[0], OBJ_SOCKET);
    buffer_t *buffer = cli_fetch((char *)params[1], OBJ_BUFFER);
    uint8_t addr[6];
    if (sock == NULL || buffer == NULL || ip4_readaddr(addr, (char *)params[2]) != 0)
        return cli_error("Unknwon element");
    char *buf = malloc(MAX_MESSAGE);
    netmsg_t *msg = calloc(1, sizeof(netmsg_t) + 2 * sizeof(iovec_t));
    msg->addrlen = 6;
    msg->iolven = 2;
    msg->iov[0].buf = buf;
    msg->iov[0].len = 7;
    msg->iov[1].buf = &buf[7];
    msg->iov[1].len = MAX_MESSAGE - 7;
    long ret = net_socket_recv(sock, msg, 0);
    bool match = memcmp(addr, msg->addr, addr[4] || addr[5] ? 6 : 4) == 0;
    free(msg);
    free(buffer->ptr);
    buffer->ptr = buf;
    buffer->len = MAX(0, ret);
    return ret >= 0 && match ? 0 : -1;
}

/* Those which must be refused */
int do_sendko(void *cfg, size_t *params)
{
    return do_send(cfg, params) == 0 ? cli_error("Should not be sent\n") : 0;
}

int do_bindko(void *cfg, size_t *params)
{
    return do_bind(cfg, params) == 0 ? cli_error("Should be refused\n") : 0;
}

/* Create a buffer of a given size */
int do_data(void *cfg, size_t *params)
{
    char *name = (char *)params[0];
    buffer_t *buffer = cli_fetch(name, OBJ_BUFFER);
    if (buffer == NULL)
        buffer = calloc(1, sizeof(buffer_t));
    free(buffer->ptr);
    buffer->len = (int)params[1];
    buffer->ptr = malloc(buffer->len + 1);
    buffer->type = 1;
    for (size_t i = 0; i < buffer->len; ++i)
        ((char *)buffer->ptr)[i] = rand();
    cli_store(name, buffer, OBJ_BUFFER);
    return 0;
}

int do_lose(void *cfg, size_t *params)
{
    lan_lose((int)params[0]);
    return 0;
}

/* The next packets are sent together, in another order and with some copies */
int do_shuffle(void *cfg, size_t *params)
{
    lan_shuffle((int)params[0], (int)params[1]);
    return 0;
}

/* From now, a part of the packets is lost or late (%) */
int do_noise(void *cfg, size_t *params)
{
    lan_noise((int)params[0], (int)params[1]);
    return 0;
}

/* Nothing must be waiting on this socket */
int do_nothing(void *cfg, size_t *params)
{
    socket_t *sock = cli_fetch((char *)params[0], OBJ_SOCKET);
    if (sock == NULL)
        return cli_error("Unknwon socket\n");
    skb_t *skb = net_socket_pull(sock, NULL, 0, 300000);
    if (skb == NULL)
        return 0;
    net_skb_free(skb);
    return cli_error("Unexpected message\n");
}

/* One of both directions of a transfer */
struct transfer
{
    socket_t *from;
    socket_t *to;
    unsigned seed;
    long size;
    long sent;
    long received;
    bool same;
    atomic_int over;
};

static uint8_t transfer_byte(struct transfer *tr, long pos)
{
    return (pos * 31 + pos / 253 + tr->seed) & 0xFF;
}

static void transfer_send(struct transfer *tr)
{
    char buf[5000];
    while (tr->sent < tr->size) {
        long len = MIN(tr->size - tr->sent, 1 + (tr->sent * 7 + tr->seed) % 5000);
        for (long i = 0; i < len; ++i)
            buf[i] = transfer_byte(tr, tr->sent + i);
        if (net_socket_write(tr->from, buf, len, 0) != len)
            break;
        tr->sent += len;
    }
    atomic_inc(&tr->over);
}

static void transfer_recv(struct transfer *tr)
{
    char buf[3000];
    tr->same = true;
    while (tr->received < tr->size) {
        long len = net_socket_read(tr->to, buf, 1 + (tr->received * 3 + tr->seed) % 3000, 0);
        if (len <= 0)
            break;
        for (long i = 0; i < len; ++i)
            tr->same = tr->same && (uint8_t)buf[i] == transfer_byte(tr, tr->received + i);
        tr->received += len;
    }
    atomic_inc(&tr->over);
}

/* Send many data on both directions at once, between two connected sockets */
int do_transfer(void *cfg, size_t *params)
{
    socket_t *one = cli_fetch((char *)params[0], OBJ_SOCKET);
    socket_t *two = cli_fetch((char *)params[1], OBJ_SOCKET);
    if (one == NULL || two == NULL)
        return cli_error("Unknwon socket\n");
    struct transfer trs[2] = {
        { .from = one, .to = two, .seed = 7, .size = (long)params[2] },
        { .from = two, .to = one, .seed = 99, .size = (long)params[2] },
    };
    bool success = true;
    struct timespec sl = { .tv_sec = 0, .tv_nsec = 10 * 1000 * 1000 };
    for (int i = 0; i < 2; ++i) {
        task_start("Transfer send", transfer_send, &trs[i]);
        task_start("Transfer recv", transfer_recv, &trs[i]);
    }
    for (int i = 0; i < 2; ++i) {
        while (trs[i].over != 2)
            thrd_sleep(&sl, NULL);
        printf("Transfer: %ld sent, %ld received, %s\n", trs[i].sent, trs[i].received, trs[i].same ? "same data" : "WRONG data");
        success = success && trs[i].same && trs[i].sent == trs[i].size && trs[i].received == trs[i].size;
    }
    return success ? 0 : cli_error("Wrong transfer\n");
}

/* The other side has closed the connection */
int do_finished(void *cfg, size_t *params)
{
    char buf[16];
    socket_t *sock = cli_fetch((char *)params[0], OBJ_SOCKET);
    if (sock == NULL)
        return cli_error("Unknwon socket\n");
    return net_socket_read(sock, buf, 16, 0) == 0 ? 0 : cli_error("The connection isn't finished\n");
}

/* Those which must fail, with this error */
static int check_errno(const char *name, bool success)
{
    static const struct { const char *name; int value; } errors[] = {
        { "ECONNREFUSED", ECONNREFUSED }, { "ECONNRESET", ECONNRESET }, { "ETIMEDOUT", ETIMEDOUT },
        { "EPIPE", EPIPE }, { "ENOTCONN", ENOTCONN }, { "EISCONN", EISCONN }, { "EAGAIN", EAGAIN },
        { "EINVAL", EINVAL }, { "EHOSTUNREACH", EHOSTUNREACH }, { "EOPNOTSUPP", EOPNOTSUPP },
    };
    int err = errno;
    if (success)
        return cli_error("Should be refused\n");
    for (unsigned i = 0; i < sizeof(errors) / sizeof(*errors); ++i) {
        if (strcmp(errors[i].name, name) == 0 && errors[i].value == err)
            return 0;
    }
    return cli_error("Error %d instead of %s\n", err, name);
}

int do_connectko(void *cfg, size_t *params)
{
    uint8_t haddr[NET_MAX_HWADRLEN];
    socket_t *sock = cli_fetch((char *)params[0], OBJ_SOCKET);
    if (sock == NULL || ip4_readaddr(haddr, (char *)params[1]) != 0)
        return cli_error("Unknwon element\n");
    return check_errno((char *)params[2], net_socket_connect(sock, haddr, 6) == 0);
}

int do_recvko(void *cfg, size_t *params)
{
    char buf[16];
    socket_t *sock = cli_fetch((char *)params[0], OBJ_SOCKET);
    if (sock == NULL)
        return cli_error("Unknwon socket\n");
    int flags = strcmp((char *)params[1], "EAGAIN") == 0 ? NET_MSG_NOWAIT : 0;
    return check_errno((char *)params[1], net_socket_read(sock, buf, 16, flags) >= 0);
}

int do_writeko(void *cfg, size_t *params)
{
    socket_t *sock = cli_fetch((char *)params[0], OBJ_SOCKET);
    if (sock == NULL)
        return cli_error("Unknwon socket\n");
    return check_errno((char *)params[1], net_socket_write(sock, "Hello", 5, 0) >= 0);
}

/* Fill the buffers of both sides without reading, then read everything */
int do_fill(void *cfg, size_t *params)
{
    socket_t *from = cli_fetch((char *)params[0], OBJ_SOCKET);
    socket_t *to = cli_fetch((char *)params[1], OBJ_SOCKET);
    if (from == NULL || to == NULL)
        return cli_error("Unknwon socket\n");
    struct transfer tr = { .seed = 3 };
    char buf[1000];
    long size = 0;
    struct timespec sl = { .tv_sec = 0, .tv_nsec = 200 * 1000 * 1000 };
    for (int wait = 0; wait < 10;) {
        for (int i = 0; i < 1000; ++i)
            buf[i] = transfer_byte(&tr, size + i);
        long len = net_socket_write(from, buf, 1000, NET_MSG_NOWAIT);
        if (len > 0) {
            size += len;
            wait = 0;
        } else if (errno != EAGAIN)
            return cli_error("Unexpected error\n");
        else {
            wait++;
            thrd_sleep(&sl, NULL);
        }
    }
    printf("Both sides keep %ld bytes\n", size);
    for (long pos = 0; pos < size;) {
        long len = net_socket_read(to, buf, 1000, 0);
        if (len <= 0)
            return cli_error("Missing data\n");
        for (long i = 0; i < len; ++i, ++pos) {
            if ((uint8_t)buf[i] != transfer_byte(&tr, pos))
                return cli_error("Wrong data\n");
        }
    }
    return size > 0x8000 && size < 0x20000 ? 0 : -1;
}

/* Wait until a node has this number of TCP connections, with those which are closing */
int do_connections(void *cfg, size_t *params)
{
    netstack_t *stack = cli_fetch((char *)params[0], OBJ_NSTACK);
    if (stack == NULL)
        return cli_error("Unknown stack\n");
    ip4_master_t *master = ip4_readmaster(stack);
    struct timespec sl = { .tv_sec = 0, .tv_nsec = 100 * 1000 * 1000 };
    int count = 0;
    for (int i = 0; i < 100; ++i) {
        mtx_lock(&master->tcp_lock);
        count = master->tcp_cnxs.count_;
        mtx_unlock(&master->tcp_lock);
        if (count == (int)params[1])
            return 0;
        thrd_sleep(&sl, NULL);
    }
    return cli_error("There are %d connections\n", count);
}

int do_fuzz(void *cfg, size_t *params)
{
    return lan_fuzz(fetch_subnet((char *)params[0]), (int)params[1], (unsigned)params[2]);
}

/* Wait for an interface to get an address, or to lose it with `none` */
int do_address(void *cfg, size_t *params)
{
    char *expected = (char *)params[1];
    ifnet_t *ifnet = fetch_ifnet((char *)params[0]);
    if (ifnet == NULL)
        return -1;
    char tmp[16] = "none";
    struct timespec sl = { .tv_sec = 0, .tv_nsec = 50 * 1000 * 1000 };
    for (int i = 0; i < 400; ++i) {
        ip4_subnet_t subnet;
        strcpy(tmp, "none");
        if (ip4_getsubnet(ifnet, &subnet))
            ip4_writeip(subnet.address, tmp, 16);
        if (strcmp(tmp, expected) == 0)
            return 0;
        thrd_sleep(&sl, NULL);
    }
    return cli_error("The address is %s instead of %s\n", tmp, expected);
}

struct dns_server
{
    socket_t *sock;
    const char *domain;
    uint8_t ip[4];
};

/* Small DNS server, which ends with its socket. The response starts by an alias. */
static void dns_server(struct dns_server *srv)
{
    netmsg_t *msg = calloc(1, sizeof(netmsg_t) + sizeof(iovec_t));
    uint8_t buf[600];
    for (;;) {
        msg->addrlen = 6;
        msg->iolven = 1;
        msg->iov[0].buf = (char *)buf;
        msg->iov[0].len = 512;
        long len = net_socket_recv(srv->sock, msg, 0);
        if (len < 0)
            break;
        if (len < 18)
            continue;
        // Compare the domain
        char name[256] = "";
        for (int i = 12; i < len && buf[i] != 0; i += buf[i] + 1) {
            strncat(name, (char *)&buf[i + 1], buf[i]);
            strcat(name, ".");
        }
        bool found = strlen(name) == strlen(srv->domain) + 1 && memcmp(name, srv->domain, strlen(srv->domain)) == 0;
        buf[2] = 0x81;
        buf[3] = found ? 0x80 : 0x83;
        if (found) {
            const uint8_t cname[] = { 0xC0, 12, 0, 5, 0, 1, 0, 0, 0, 60, 0, 4, 1, 'x', 0xC0, 12 };
            const uint8_t answer[] = { 0xC0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4 };
            buf[7] = 2;
            memcpy(&buf[len], cname, sizeof(cname));
            len += sizeof(cname);
            memcpy(&buf[len], answer, sizeof(answer));
            len += sizeof(answer);
            memcpy(&buf[len], srv->ip, 4);
            len += 4;
        }
        msg->iov[0].len = len;
        net_socket_send(srv->sock, msg, 0);
    }
    net_socket_release(srv->sock);
    free(msg);
    free((void *)srv->domain);
    free(srv);
}

int do_dnsd(void *cfg, size_t *params)
{
    socket_t *sock = cli_fetch((char *)params[0], OBJ_SOCKET);
    if (sock == NULL)
        return cli_error("Unknwon socket\n");
    struct dns_server *srv = malloc(sizeof(struct dns_server));
    srv->sock = net_socket_open(sock);
    srv->domain = strdup((char *)params[1]);
    ip4_readip(srv->ip, (char *)params[2]);
    task_start("DNS server", dns_server, srv);
    return 0;
}

int do_resolve(void *cfg, size_t *params)
{
    netstack_t *stack = cli_fetch((char *)params[0], OBJ_NSTACK);
    if (stack == NULL)
        return cli_error("Unknown stack\n");
    uint8_t ip[4];
    char tmp[16] = "none";
    if (dns_resolve(stack, (char *)params[1], ip) == 0)
        ip4_writeip(ip, tmp, 16);
    printf("Domain %s: %s\n", (char *)params[1], tmp);
    return strcmp(tmp, (char *)params[2]) == 0 ? 0 : -1;
}

int do_accept(void *cfg, size_t *params)
{
    char *name = (char *)params[0];
    char *name2 = (char *)params[1];
    int timeout = (int)params[2];
    socket_t *sock = cli_fetch(name, OBJ_SOCKET);
    if (sock == NULL)
        return cli_error("Unknwon socket\n");
    socket_t *client = net_socket_accept(sock, (xtime_t)timeout * 1000);
    if (client != NULL)
        cli_store(name2, client, OBJ_SOCKET);
    else
        cli_warn("No incoming socket\n");
    return 0;
}

/* Get ready for clients */
int do_listen(void *cfg, size_t *params)
{
    socket_t *sock = cli_fetch((char *)params[0], OBJ_SOCKET);
    if (sock == NULL)
        return cli_error("Unknwon socket\n");
    return net_socket_listen(sock, (int)params[1]);
}

int do_listenko(void *cfg, size_t *params)
{
    socket_t *sock = cli_fetch((char *)params[0], OBJ_SOCKET);
    if (sock == NULL)
        return cli_error("Unknwon socket\n");
    return check_errno((char *)params[1], net_socket_listen(sock, 5) == 0);
}

int do_acceptko(void *cfg, size_t *params)
{
    socket_t *sock = cli_fetch((char *)params[0], OBJ_SOCKET);
    if (sock == NULL)
        return cli_error("Unknwon socket\n");
    return check_errno((char *)params[1], net_socket_accept(sock, 0) != NULL);
}

/* End a direction of a connection: RD, WR or RDWR */
static int shutdown_from(size_t *params)
{
    const char *how = (char *)params[1];
    socket_t *sock = cli_fetch((char *)params[0], OBJ_SOCKET);
    if (sock == NULL)
        return cli_error("Unknwon socket\n");
    return net_socket_shutdown(sock, (strstr(how, "RD") ? NET_SHUT_RD : 0) | (strstr(how, "WR") ? NET_SHUT_WR : 0));
}

int do_shutdown(void *cfg, size_t *params)
{
    return shutdown_from(params);
}

int do_shutdownko(void *cfg, size_t *params)
{
    return check_errno((char *)params[2], shutdown_from(params) == 0);
}

/* A server which starts again, see NET_SOCK_REUSE */
int do_reuse(void *cfg, size_t *params)
{
    socket_t *sock = cli_fetch((char *)params[0], OBJ_SOCKET);
    if (sock == NULL)
        return cli_error("Unknwon socket\n");
    sock->flags |= NET_SOCK_REUSE;
    return 0;
}

int do_ip4_config(void *cfg, size_t *params)
{
    char *name = (char *)params[0];
    char *arg = (char *)params[1];
    ifnet_t *ifnet = fetch_ifnet(name);
    if (ifnet == NULL)
        return -1;
    ip4_config(ifnet, arg);
    return 0;
}

int do_ping(void *cfg, size_t *params)
{
    char *host = (char *)params[0];
    char *target = (char *)params[1];
    int len = params[2] == 0 ? 4 : MIN(MAX_MESSAGE, (int)params[2]);
    netstack_t *stack = cli_fetch(host, OBJ_NSTACK);
    if (stack == NULL)
        return cli_error("The stack '%s' doesn't exist\n", host);

    uint8_t ip[4];
    static uint8_t payload[MAX_MESSAGE];
    uint8_t salt = rand();
    for (int i = 0; i < len; ++i)
        payload[i] = i ^ salt;
    ip4_readip(ip, target);
    ip4_route_t route;
    if (ip4_find_route(stack, &route, ip) != 0)
        return cli_error("Unable to find a route to '%s' from '%s'\n", target, host);
    net_qry_t qry;
    int ret = icmp_ping(&route, (char *)payload, len, &qry);
    if (ret != 0)
        return cli_error("Unable to complete ping request on %s\n", host);

    icmp_wait(&route, &qry, 5000000);
    if (qry.success)
        printf("Ping request completed with success\n");
    else if (qry.received)
        printf("Ping request completed but wrong payload\n");
    else
        printf("Ping request timeout\n");
    return qry.success ? 0 : -1;
}

/* Nobody should respond */
int do_noping(void *cfg, size_t *params)
{
    return do_ping(cfg, params) == 0 ? cli_error("Unexpected response\n") : 0;
}

int do_test(void *cfg, size_t *params)
{
    test_service();
    return 0;
}

int do_restart(void *cfg, size_t *params)
{
    cli_warn("Checking...\n");
    return alloc_check();
}


cli_cmd_t __commands[] = {
    { "RESTART", "", { 0, 0, 0, 0, 0 }, do_restart, 1 },
    { "QUIT", "", { 0, 0, 0, 0, 0 }, do_restart, 1 },
    // LAN
    { "NODE", "", { ARG_STR, ARG_INT, 0, 0, 0 }, do_node, 1 },
    { "KILL", "", { ARG_STR, 0, 0, 0, 0 }, do_kill, 1 },
    { "LINK", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_link, 1 },
    { "UNLINK", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_unlink, 1 },
    { "TEMPO", "", { 0, 0, 0, 0, 0 }, do_tempo, 1 },
    { "WAIT", "", { ARG_INT, 0, 0, 0, 0 }, do_wait, 1 },
    { "TEXT", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_text, 1 },
    { "RMBUF", "", { ARG_STR, 0, 0, 0, 0 }, do_rmbuf, 1 },
    // SOCK
    { "SOCKET", "", { ARG_STR, ARG_STR, ARG_STR, ARG_STR, 0 }, do_socket, 3 },
    { "CLOSE", "", { ARG_STR, 0, 0, 0, 0 }, do_close, 1 },
    { "BIND", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_bind, 2 },
    { "CONNECT", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_connect, 2 },
    { "SEND", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_send, 2 },
    { "RECV", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_recv, 2 },
    { "ACCEPT", "", { ARG_STR, ARG_STR, ARG_INT, 0, 0 }, do_accept, 2 },
    { "SENDTO", "", { ARG_STR, ARG_STR, ARG_STR, 0, 0 }, do_sendto, 3 },
    { "RECVFROM", "", { ARG_STR, ARG_STR, ARG_STR, 0, 0 }, do_recvfrom, 3 },
    { "SEND_KO", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_sendko, 2 },
    { "BIND_KO", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_bindko, 2 },
    { "DATA", "", { ARG_STR, ARG_INT, 0, 0, 0 }, do_data, 2 },
    { "LOSE", "", { ARG_INT, 0, 0, 0, 0 }, do_lose, 1 },
    { "SHUFFLE", "", { ARG_INT, ARG_INT, 0, 0, 0 }, do_shuffle, 2 },
    { "NOTHING", "", { ARG_STR, 0, 0, 0, 0 }, do_nothing, 1 },
    { "NOISE", "", { ARG_INT, ARG_INT, 0, 0, 0 }, do_noise, 2 },
    // TCP
    { "LISTEN", "", { ARG_STR, ARG_INT, 0, 0, 0 }, do_listen, 2 },
    { "LISTEN_KO", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_listenko, 2 },
    { "ACCEPT_KO", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_acceptko, 2 },
    { "SHUTDOWN", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_shutdown, 2 },
    { "SHUTDOWN_KO", "", { ARG_STR, ARG_STR, ARG_STR, 0, 0 }, do_shutdownko, 3 },
    { "REUSE", "", { ARG_STR, 0, 0, 0, 0 }, do_reuse, 1 },
    { "TRANSFER", "", { ARG_STR, ARG_STR, ARG_INT, 0, 0 }, do_transfer, 3 },
    { "FILL", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_fill, 2 },
    { "FINISHED", "", { ARG_STR, 0, 0, 0, 0 }, do_finished, 1 },
    { "CONNECT_KO", "", { ARG_STR, ARG_STR, ARG_STR, 0, 0 }, do_connectko, 3 },
    { "RECV_KO", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_recvko, 2 },
    { "WRITE_KO", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_writeko, 2 },
    { "CONNECTIONS", "", { ARG_STR, ARG_INT, 0, 0, 0 }, do_connections, 2 },
    { "FUZZ", "", { ARG_STR, ARG_INT, ARG_INT, 0, 0 }, do_fuzz, 3 },
    // IP4
    { "ADDRESS", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_address, 2 },
    { "DNSD", "", { ARG_STR, ARG_STR, ARG_STR, 0, 0 }, do_dnsd, 3 },
    { "RESOLVE", "", { ARG_STR, ARG_STR, ARG_STR, 0, 0 }, do_resolve, 3 },
    { "IP4_CONFIG", "", { ARG_STR, ARG_STR, 0, 0, 0 }, do_ip4_config, 1 },
    { "PING", "", { ARG_STR, ARG_STR, ARG_INT, 0, 0 }, do_ping, 2 },
    { "NOPING", "", { ARG_STR, ARG_STR, ARG_INT, 0, 0 }, do_noping, 2 },

    { "TEST", "", { 0, 0, 0, 0, 0 }, do_test, 0 },
    { "EXPECT", "", { ARG_STR, ARG_STR, ARG_STR, 0, 0 }, do_expect, 2 },
    CLI_END_OF_COMMANDS,
};

int main(int argc, char **argv)
{
    return cli_main(argc, argv, NULL, NULL, NULL);
}

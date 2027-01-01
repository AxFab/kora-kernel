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
/* Driver used by scripts/test-net.sh, to check the network stack and e1000.
 *
 * The network is the one emulated by QEMU (-nic user):
 *   - 10.0.2.2, the gateway, responds to pings and has a TFTP server
 *   - a port of the host is sent to the port 7 of the kernel, for UDP and TCP
 *   - 10.0.2.100 sends back what it receives on the TCP port 7 */
#include <kernel/net.h>
#include <kernel/mods.h>
#include <kernel/tasks.h>
#include <kernel/errno.h>
#include <kora/mcrs.h>
#include <string.h>
#include "../../drivers/net/ip4/ip4.h"

#define TFTP_PORT 69
#define TFTP_LENGTH 100000 // Size of the file, see scripts/test-net.sh
#define TFTP_BLOCK 512
#define ECHO_COUNT 9 // Messages sent by the script
#define ECHO_TCP_COUNT 4 // Connections from the script
#define TCP_LENGTH 1000000
#define WORKERS 4
#define PINGS 25

static atomic_int __ended;
static atomic_int __failed;
static atomic_int __worker_failed;
static const uint8_t __gateway[] = { 10, 0, 2, 2 };

static void check(bool ok, const char *name)
{
    if (!ok)
        atomic_inc(&__failed);
    kprintf(-1, "%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
}

static void set_addr(uint8_t *addr, const uint8_t *ip, uint16_t port)
{
    if (ip != NULL)
        memcpy(addr, ip, IP4_ALEN);
    else
        memset(addr, 0, IP4_ALEN);
    addr[4] = port >> 8;
    addr[5] = port & 0xFF;
}

/* Send or receive a datagram with its address */
static long send_to(socket_t *sock, const uint8_t *addr, const void *buf, size_t len)
{
    char tmp[sizeof(netmsg_t) + sizeof(iovec_t)];
    netmsg_t *msg = (netmsg_t *)tmp;
    msg->addrlen = 6;
    memcpy(msg->addr, addr, 6);
    msg->iolven = 1;
    msg->iov[0].buf = (char *)buf;
    msg->iov[0].len = len;
    return net_socket_send(sock, msg, 0);
}

static long recv_from(socket_t *sock, uint8_t *addr, void *buf, size_t len, xtime_t timeout)
{
    skb_t *skb = net_socket_pull(sock, NULL, 0, timeout);
    if (skb == NULL)
        return -1;
    len = MIN(len, net_skb_left(skb));
    memcpy(addr, &skb->addr[skb->addrlen - 6], 6);
    net_skb_read(skb, buf, len);
    net_skb_free(skb);
    return len;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* A buffer for a big message, kalloc() is limited to a page */
#define BIG_BUFFER 0x10000

static char *big_buffer()
{
    return kmap(BIG_BUFFER, NULL, 0, VM_RW | VMA_ANON);
}

static bool ping(const uint8_t *ip, unsigned len)
{
    char *buf = len > PAGE_SIZE ? big_buffer() : kalloc(MAX(1, len));
    for (unsigned i = 0; i < len; ++i)
        buf[i] = rand8();
    ip4_route_t route;
    net_qry_t qry;
    bool ok = ip4_find_route(net_stack(), &route, ip) == 0;
    ok = ok && icmp_ping(&route, buf, len, &qry) == 0 && icmp_wait(&route, &qry, SEC_TO_USEC(5)) == 0;
    if (len > PAGE_SIZE)
        kunmap(buf, BIG_BUFFER);
    else
        kfree(buf);
    return ok;
}

static void test_loopback()
{
    static const uint8_t localhost[] = { 127, 0, 0, 1 };
    uint8_t addr[6];
    uint8_t from[6];
    char buf[64];
    bool ok = true;
    for (int i = 0; i < 9; ++i)
        ok = ok && ping(localhost, i);
    check(ok && ping(localhost, 1473) && ping(localhost, 20000) && ping(localhost, 65507), "Ping of localhost");

    socket_t *sock = net_socket(net_stack(), NET_AF_UDP, 0);
    set_addr(addr, NULL, 0);
    ok = sock != NULL && net_socket_bind(sock, addr, 6) == 0;
    memcpy(addr, sock->laddr, 6);
    memcpy(addr, localhost, 4);
    for (int i = 0; i < 40; ++i)
        ok = ok && send_to(sock, addr, &i, sizeof(i)) == sizeof(i);
    for (int i = 0; i < 40; ++i) {
        int value = -1;
        ok = ok && recv_from(sock, from, &value, sizeof(value), SEC_TO_USEC(2)) == sizeof(value);
        ok = ok && value == i && memcmp(from, addr, 6) == 0;
    }
    check(ok, "Datagrams on localhost");
    check(recv_from(sock, from, buf, 64, 0) < 0, "Nothing more to receive");
    xtime_t start = xtime_read(XTIME_CLOCK);
    ok = recv_from(sock, from, buf, 64, 50000) < 0;
    check(ok && xtime_read(XTIME_CLOCK) - start >= 50000, "Receive with a delay");
    net_socket_close(sock);
}

static bool test_dhcp()
{
    static const uint8_t mask[] = { 255, 255, 255, 0 };
    static const uint8_t address[] = { 10, 0, 2, 15 };
    static const uint8_t dns[] = { 10, 0, 2, 3 };
    ip4_subnet_t subnet;
    ifnet_t *net = net_interface(net_stack(), NET_AF_ETH, 1);
    check(net != NULL, "Ethernet device");
    if (net == NULL)
        return false;
    bool ok = false;
    for (int i = 0; i < 200 && !ok; ++i) {
        ok = ip4_getsubnet(net, &subnet);
        if (!ok)
            sleep_timer(50000);
    }
    check(ok && memcmp(subnet.address, address, 4) == 0, "Address given by DHCP");
    check(ok && memcmp(subnet.submask, mask, 4) == 0 && memcmp(subnet.gateway, __gateway, 4) == 0, "Mask and gateway");
    check(memcmp(ip4_readmaster(net_stack())->dns, dns, 4) == 0, "DNS server");
    return ok;
}

static void ping_worker(void *arg)
{
    for (unsigned i = 0; i < PINGS; ++i) {
        if (!ping(__gateway, (i * 7 + (size_t)arg) % NET_MAX_RESPONSE)) {
            atomic_inc(&__worker_failed);
            break;
        }
    }
    atomic_inc(&__ended);
    task_stop(0);
}

static void test_ping()
{
    static const uint8_t myself[] = { 10, 0, 2, 15 };
    static const uint8_t nobody[] = { 10, 0, 2, 77 };
    check(ping(__gateway, 0) && ping(__gateway, 1) && ping(__gateway, NET_MAX_RESPONSE), "Ping of the gateway");
    // Those need many IPv4 fragments
    check(ping(__gateway, 1473) && ping(__gateway, 4000) && ping(__gateway, 9000), "Big pings of the gateway");
    check(ping(myself, 33), "Ping of our own address");
    check(!ping(nobody, 4), "Nobody responds");
    for (size_t i = 0; i < WORKERS; ++i)
        task_start("Ping worker", ping_worker, (void *)i);
    while (__ended != WORKERS)
        sleep_timer(20000);
    check(__worker_failed == 0, "Pings from several tasks");
}

/* Read a file by TFTP (RFC 1350), each block is a datagram to receive and one to send */
static bool tftp_read(const char *name)
{
    uint8_t server[6];
    uint8_t from[6];
    uint8_t ack[4] = { 0, 4, 0, 0 };
    uint8_t *buf = kalloc(1024);
    int len = 2;
    buf[1] = 1; // Read request
    strcpy((char *)&buf[len], name);
    len += strlen(name) + 1;
    strcpy((char *)&buf[len], "octet");
    len += 6;

    socket_t *sock = net_socket(net_stack(), NET_AF_UDP, 0);
    set_addr(server, __gateway, TFTP_PORT);
    bool ok = send_to(sock, server, buf, len) == len;
    int total = 0;
    int block = 1;
    while (ok) {
        long lg = recv_from(sock, from, buf, 1024, SEC_TO_USEC(5));
        ok = lg >= 4 && buf[1] == 3 && ((buf[2] << 8) | buf[3]) == block;
        for (long i = 4; ok && i < lg; ++i, ++total)
            ok = buf[i] == '0' + total % 10;
        ack[2] = block >> 8;
        ack[3] = block & 0xFF;
        ok = ok && send_to(sock, from, ack, 4) == 4;
        block++;
        if (lg < 4 + TFTP_BLOCK)
            break;
    }
    net_socket_close(sock);
    kfree(buf);
    return ok && total == TFTP_LENGTH;
}

/* A big datagram on the network, and those which are refused */
static void test_udp()
{
    uint8_t addr[6];
    char *buf = big_buffer();
    memset(buf, 0, BIG_BUFFER);
    check(tftp_read("data.txt"), "Read a file by TFTP");

    socket_t *sock = net_socket(net_stack(), NET_AF_UDP, 0);
    set_addr(addr, __gateway, 9);
    bool ok = true;
    for (int i = 0; i < 100; ++i) // More than the device can store
        ok = ok && send_to(sock, addr, buf, 1472) == 1472;
    check(ok, "Send many datagrams");
    for (int i = 1473; ok && i < 65507; i += 4003)
        ok = send_to(sock, addr, buf, i) == i;
    check(ok && send_to(sock, addr, buf, 65507) == 65507, "Send big datagrams");
    check(send_to(sock, addr, buf, 65508) < 0, "Refuse a datagram too big");
    net_socket_close(sock);
    kunmap(buf, BIG_BUFFER);
}

/* The script waits for this line, then it sends its messages */
static void test_echo()
{
    uint8_t addr[6];
    char *buf = big_buffer();
    socket_t *sock = net_socket(net_stack(), NET_AF_UDP, 0);
    set_addr(addr, NULL, 7);
    bool ok = net_socket_bind(sock, addr, 6) == 0;
    kprintf(-1, "[READY]\n");
    for (int i = 0; ok && i < ECHO_COUNT; ++i) {
        long len = recv_from(sock, addr, buf, BIG_BUFFER, SEC_TO_USEC(10));
        ok = len > 0 && send_to(sock, addr, buf, len) == len;
    }
    check(ok, "Respond to the host");
    net_socket_close(sock);
    kunmap(buf, BIG_BUFFER);
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

struct stream {
    socket_t *sock;
    long length;
    atomic_int over; // 1 is a success, 2 an error
};

/* Send the data of a transfer */
static void stream_send(struct stream *stream)
{
    char *buf = kalloc(3000);
    long pos = 0;
    while (pos < stream->length) {
        long len = MIN(stream->length - pos, 1 + pos * 7 % 3000);
        for (long i = 0; i < len; ++i)
            buf[i] = (pos + i) * 31 + (pos + i) / 253;
        if (net_socket_write(stream->sock, buf, len, 0) != len)
            break;
        pos += len;
    }
    kfree(buf);
    atomic_store(&stream->over, pos == stream->length ? 1 : 2);
    task_stop(0);
}

/* Receive and check them */
static bool stream_recv(socket_t *sock, long length)
{
    char *buf = kalloc(3000);
    long pos = 0;
    bool ok = true;
    while (ok && pos < length) {
        long len = net_socket_read(sock, buf, 3000, 0);
        ok = len > 0;
        for (long i = 0; i < len && ok; ++i, ++pos)
            ok = buf[i] == (char)(pos * 31 + pos / 253);
    }
    kfree(buf);
    return ok;
}

static bool stream_transfer(socket_t *from, socket_t *to, long length)
{
    struct stream *stream = kalloc(sizeof(struct stream));
    stream->sock = from;
    stream->length = length;
    task_start("TCP sender", stream_send, stream);
    bool ok = stream_recv(to, length);
    while (ok && stream->over == 0)
        sleep_timer(5000);
    ok = ok && stream->over == 1;
    if (ok) // Or the other task still uses it
        kfree(stream);
    return ok;
}

static bool tcp_connect(socket_t **sock, const uint8_t *ip, uint16_t port)
{
    uint8_t addr[6];
    set_addr(addr, ip, port);
    *sock = net_socket(net_stack(), NET_AF_TCP, 0);
    return *sock != NULL && net_socket_connect(*sock, addr, 6) == 0;
}

static socket_t *tcp_listen(uint16_t port)
{
    uint8_t addr[6];
    set_addr(addr, NULL, port);
    socket_t *sock = net_socket(net_stack(), NET_AF_TCP, 0);
    if (net_socket_bind(sock, addr, 6) != 0) {
        net_socket_close(sock);
        return NULL;
    }
    net_socket_listen(sock, 8);
    return sock;
}

static void test_tcp_loopback()
{
    static const uint8_t localhost[] = { 127, 0, 0, 1 };
    char buf[8];
    socket_t *one, *two;
    check(!tcp_connect(&one, localhost, 8000) && errno == ECONNREFUSED, "TCP, nobody on this port");
    net_socket_close(one);
    socket_t *srv = tcp_listen(8000);
    bool ok = srv != NULL && tcp_connect(&one, localhost, 8000);
    two = ok ? net_socket_accept(srv, SEC_TO_USEC(2)) : NULL;
    check(two != NULL, "TCP connection on localhost");
    if (two == NULL)
        return;
    xtime_t start = xtime_read(XTIME_CLOCK);
    ok = stream_transfer(one, two, TCP_LENGTH) && stream_transfer(two, one, TCP_LENGTH);
    unsigned ms = (unsigned)(xtime_read(XTIME_CLOCK) - start) / 1000;
    kprintf(-1, "[INFO] TCP, 2 Mb on localhost in %d ms\n", ms);
    check(ok, "TCP transfer on localhost");
    ok = net_socket_write(one, "End", 3, 0) == 3 && net_socket_close(one) == 0;
    ok = ok && net_socket_read(two, buf, 8, 0) == 3 && net_socket_read(two, buf, 8, 0) == 0;
    check(ok && net_socket_close(two) == 0 && net_socket_close(srv) == 0, "TCP end of a connection");
}

static void test_tcp_network()
{
    static const uint8_t echo[] = { 10, 0, 2, 100 };
    socket_t *sock;
    check(!tcp_connect(&sock, __gateway, 1) && errno == ECONNREFUSED, "TCP connection refused by the host");
    net_socket_close(sock);
    bool ok = tcp_connect(&sock, echo, 7);
    check(ok, "TCP connection to the host");
    check(ok && stream_transfer(sock, sock, TCP_LENGTH), "TCP transfer with the host");
    net_socket_close(sock);
}

/* The script connects itself after this line, each time it reads back its data */
static void test_tcp_echo()
{
    socket_t *srv = tcp_listen(7);
    char *buf = kalloc(3000);
    bool ok = srv != NULL;
    kprintf(-1, "[READY-TCP]\n");
    for (int i = 0; ok && i < ECHO_TCP_COUNT; ++i) {
        socket_t *sock = net_socket_accept(srv, SEC_TO_USEC(10));
        long len = 0;
        ok = sock != NULL;
        while (ok && (len = net_socket_read(sock, buf, 3000, 0)) > 0)
            ok = net_socket_write(sock, buf, len, 0) == len;
        ok = ok && len == 0;
        if (sock != NULL)
            net_socket_close(sock);
    }
    check(ok, "TCP respond to the host");
    kfree(buf);
    if (srv != NULL)
        net_socket_close(srv);
}

static const char __big[4000];

static int read_heap()
{
    // Let the deamon finish its work
    sleep_timer(300000);
    return (int)heap_used();
}

static void test_leaks()
{
    static const uint8_t localhost[] = { 127, 0, 0, 1 };
    uint8_t addr[6];
    tftp_read("data.txt");
    int before = read_heap();
    bool ok = tftp_read("data.txt");
    for (int i = 0; i < 50; ++i) {
        // Those packets are never read
        socket_t *sock = net_socket(net_stack(), NET_AF_UDP, 0);
        set_addr(addr, localhost, 4000);
        net_socket_bind(sock, addr, 6);
        ok = ok && send_to(sock, addr, "Hello", 5) == 5;
        ok = ok && send_to(sock, addr, __big, sizeof(__big)) == sizeof(__big);
        ok = ok && ping(__gateway, i * 60);
        net_socket_close(sock);
    }
    // Those end at once, as there are data nobody reads
    socket_t *srv = tcp_listen(4001);
    for (int i = 0; ok && i < 50; ++i) {
        socket_t *one;
        ok = tcp_connect(&one, localhost, 4001);
        socket_t *two = net_socket_accept(srv, SEC_TO_USEC(2));
        ok = ok && two != NULL && net_socket_write(one, __big, sizeof(__big), 0) == sizeof(__big);
        sleep_timer(10000);
        ok = ok && net_socket_close(two) == 0;
        net_socket_close(one);
    }
    net_socket_close(srv);
    sleep_timer(SEC_TO_USEC(1)); // See tcp_tick()
    int after = read_heap();
    kprintf(-1, "Heap used: %d, then %d\n", before, after);
    // A block might be a few bytes bigger than asked, a leak would be there at each loop
    check(ok && after < before + 100, "Everything is released");
}

static void test_main()
{
    test_loopback();
    test_tcp_loopback();
    if (test_dhcp()) {
        test_ping();
        test_udp();
        test_tcp_network();
        test_leaks();
        // The host might not have any DNS server, that's not an error
        uint8_t ip[IP4_ALEN];
        char tmp[16];
        bool found = dns_resolve(net_stack(), "kernel.org", ip) == 0;
        kprintf(-1, "[INFO] DNS, kernel.org is %s\n", found ? ip4_writeip(ip, tmp, 16) : "not found");
        test_echo();
        test_tcp_echo();
    }
    kprintf(-1, "[DONE] %s\n", __failed == 0 ? "success" : "failure");
    task_stop(0);
}

void netkrn_setup()
{
    task_start("Network test", test_main, NULL);
}

void netkrn_teardown()
{
}

EXPORT_MODULE(netkrn, netkrn_setup, netkrn_teardown);

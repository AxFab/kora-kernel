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

typedef struct dns_header dns_header_t;

// The fields use the network order
PACK(struct dns_header {
    uint16_t transaction;
    uint16_t flags;
    uint16_t qdcount;
    uint16_t ancount;
    uint16_t nscount;
    uint16_t arcount;
});

#define DNS_OPT_STANDARD_QRY 0x0100
#define DNS_OPT_RESPONSE 0x8000
#define DNS_OPT_ERROR 0x000F

#define DNS_MAX_LENGTH 512 // Of a message on UDP
#define DNS_MAX_DOMAIN 253
#define DNS_MAX_LABEL 63
#define DNS_TRIES 3
#define DNS_TIMEOUT 2000000LL // For each try, in µs

#define DNS_TYPE_A 0x0001 // Host address IPv4
#define DNS_TYPE_NS 0x0002 // Server name
#define DNS_TYPE_MD 0x0003 // (Deprecated MX)
#define DNS_TYPE_MF 0x0004 // (Deprecated MX)
#define DNS_TYPE_CNAME 0x0005 // Canonical name
#define DNS_TYPE_SOA 0x0006 // Autority zone
#define DNS_TYPE_WKS 0x000B // Internet service
#define DNS_TYPE_HINFO 0x000D // Machine information
#define DNS_TYPE_MX 0x000F // Mail exchange
#define DNS_TYPE_TXT 0x0010 // Text

#define DNS_CLASS_IN 0x0001 // Internet

/* Write a domain as a list of labels, returns the length or -1 if it isn't valid */
static int dns_write_domain(uint8_t *buf, const char *domain)
{
    int len = 0;
    if (strlen(domain) > DNS_MAX_DOMAIN)
        return -1;
    while (*domain != '\0') {
        const char *dot = strchr(domain, '.');
        int lg = dot != NULL ? dot - domain : (int)strlen(domain);
        if (lg == 0 || lg > DNS_MAX_LABEL)
            return -1;
        buf[len++] = lg;
        memcpy(&buf[len], domain, lg);
        len += lg;
        domain += dot != NULL ? lg + 1 : lg;
    }
    if (len == 0)
        return -1;
    buf[len++] = 0;
    return len;
}

/* Skip a domain, which might end by a reference. Returns the new position or -1 */
static int dns_skip_domain(const uint8_t *buf, int len, int pos)
{
    while (pos < len) {
        uint8_t lg = buf[pos];
        if ((lg & 0xC0) == 0xC0)
            return pos + 2 <= len ? pos + 2 : -1;
        if (lg & 0xC0)
            return -1;
        pos += lg + 1;
        if (lg == 0)
            return pos;
    }
    return -1;
}

static int dns_read16(const uint8_t *buf)
{
    return (buf[0] << 8) | buf[1];
}

/* Build a request, returns its length */
static int dns_request(uint8_t *buf, const char *domain, uint16_t transac)
{
    dns_header_t header = {
        .transaction = transac,
        .flags = htons(DNS_OPT_STANDARD_QRY),
        .qdcount = htons(1),
    };
    int len = dns_write_domain(&buf[sizeof(header)], domain);
    if (len < 0)
        return -1;
    memcpy(buf, &header, sizeof(header));
    len += sizeof(header);
    buf[len++] = 0;
    buf[len++] = DNS_TYPE_A;
    buf[len++] = 0;
    buf[len++] = DNS_CLASS_IN;
    return len;
}

/* Read a response: returns 0 with an address, 1 if that's not our response, or -1 if there is no address */
static int dns_response(const uint8_t *buf, int len, const uint8_t *request, int rlen, uint8_t *ip)
{
    dns_header_t header;
    if (len < rlen)
        return 1;
    memcpy(&header, buf, sizeof(header));
    int flags = ntohs(header.flags);
    // The question must be the same as ours (domains are always written as we did)
    if (memcmp(buf, request, sizeof(uint16_t)) != 0 || (flags & DNS_OPT_RESPONSE) == 0 || header.qdcount != htons(1)
        || memcmp(&buf[sizeof(header)], &request[sizeof(header)], rlen - sizeof(header)) != 0)
        return 1;
    if (flags & DNS_OPT_ERROR)
        return -1;

    // An alias comes with the address of its target
    int pos = rlen;
    int count = ntohs(header.ancount);
    while (count-- > 0) {
        pos = dns_skip_domain(buf, len, pos);
        if (pos < 0 || pos + 10 > len)
            return -1;
        int type = dns_read16(&buf[pos]);
        int class = dns_read16(&buf[pos + 2]);
        int lg = dns_read16(&buf[pos + 8]);
        pos += 10;
        if (pos + lg > len)
            return -1;
        if (type == DNS_TYPE_A && class == DNS_CLASS_IN && lg == IP4_ALEN) {
            memcpy(ip, &buf[pos], IP4_ALEN);
            return 0;
        }
        pos += lg;
    }
    return -1;
}

/* Look for the address of a domain, using the DNS server of the network */
int dns_resolve(netstack_t *stack, const char *domain, uint8_t *ip)
{
    static const uint8_t none[IP4_ALEN] = { 0 };
    // It might be an address already
    const char *p = domain;
    while ((*p >= '0' && *p <= '9') || *p == '.')
        p++;
    if (*p == '\0')
        return ip4_readip(ip, domain);

    uint8_t server[6] = { 0 };
    memcpy(server, ip4_readmaster(stack)->dns, IP4_ALEN);
    server[5] = IP4_PORT_DNS;
    if (memcmp(server, none, IP4_ALEN) == 0)
        return -1;

    uint8_t *request = kalloc(DNS_MAX_LENGTH);
    uint16_t transac = rand16();
    int rlen = dns_request(request, domain, transac);
    socket_t *sock = rlen < 0 ? NULL : net_socket(stack, NET_AF_UDP, 0);
    if (sock == NULL || net_socket_connect(sock, server, 6) != 0) {
        if (sock != NULL)
            net_socket_close(sock);
        kfree(request);
        return -1;
    }

    int ret = 1;
    for (int i = 0; i < DNS_TRIES && ret > 0; ++i) {
        if (net_socket_write(sock, (char *)request, rlen, 0) != rlen)
            break;
        xtime_t end = xtime_read(XTIME_CLOCK) + DNS_TIMEOUT;
        while (ret > 0) {
            xtime_t left = end - xtime_read(XTIME_CLOCK);
            if (left <= 0 || left > DNS_TIMEOUT)
                break;
            skb_t *skb = net_socket_pull(sock, NULL, 0, left);
            if (skb == NULL)
                continue;
            ret = dns_response(&skb->buf[skb->pen], skb->length - skb->pen, request, rlen, ip);
            net_skb_free(skb);
        }
    }

    net_socket_close(sock);
    kfree(request);
    return ret == 0 ? 0 : -1;
}

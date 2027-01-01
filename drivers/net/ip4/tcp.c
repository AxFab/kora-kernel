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
#include <kernel/errno.h>
#include <kernel/threads.h>
#include <stddef.h>

/* TCP (RFC 9293)
 *
 * The state machine is run by the deamon of the network, in tcp_receive() and tcp_tick().
 * The programs only add or take data, and wait for a change on `cnd`.
 *
 * Locks, always taken in this order:
 *   sock->lock         taken by the caller of connect(), send() and close(). The deamon never
 *                      uses it, and it's released while waiting.
 *   master->tcp_lock   the list of all the connections
 *   cnx->mtx           a connection. The one of a listening socket is always the last.
 * Nobody waits or uses the memory of a program with the last two.
 *
 * A connection goes on after close(), until both sides know it: the list of the
 * connections has a reference on each socket, tcp_tick() removes those in TCP_STATE_CLOSED. */

typedef struct tcp_header tcp_header_t;

PACK(struct tcp_header {
    uint16_t src_port;
    uint16_t dest_port;
    uint32_t seq_no;
    uint32_t ack_no;
    uint16_t flags;
    uint16_t window;
    uint16_t checksum;
    uint16_t urgent;
});

enum {
    TCP_STATE_CLOSED,
    TCP_STATE_LISTEN,
    TCP_STATE_SYN_SENT,
    TCP_STATE_SYN_RECEIVED,
    TCP_STATE_ESTABLISHED,
    TCP_STATE_FIN_WAIT_1,
    TCP_STATE_FIN_WAIT_2,
    TCP_STATE_CLOSE_WAIT,
    TCP_STATE_CLOSING,
    TCP_STATE_LAST_ACK,
    TCP_STATE_TIME_WAIT,
};

enum {
    TCP_FLAG_FIN = 0x01, // Finalize transmission
    TCP_FLAG_SYN = 0x02, // Synchronisation
    TCP_FLAG_RST = 0x04, // Reset
    TCP_FLAG_PSH = 0x08, // Push data
    TCP_FLAG_ACK = 0x10, // Acknowledge
    TCP_FLAG_URG = 0x20, // Urgency
    TCP_FLAG_ECE = 0x40,
    TCP_FLAG_CWR = 0x80,
};

#define TCP_OPTION_END 0
#define TCP_OPTION_NOP 1
#define TCP_OPTION_MSS 2

#define TCP_MSS_DEFAULT 536 // When the other side says nothing
#define TCP_MSS_MIN 88
#define TCP_MSS_MAX 1460

#define TCP_RCV_BUFFER 0x8000 // Our window
#define TCP_SND_BUFFER 0x10000 // Memory used by what isn't acknowledged
#define TCP_MAX_PACKETS 256 // Received and not read yet, they might be very small
#define TCP_MAX_BACKLOG 32 // Clients of a listening socket, waiting for accept()

// Delays, as a number of NET_TICK
#define TCP_RTO_MIN 2
#define TCP_RTO_MAX 60
#define TCP_LINGER 120 // State TIME_WAIT, or wait for the FIN of the other side
#define TCP_SYN_RETRIES 4
#define TCP_RETRIES 8

// The sequence numbers start again from zero after 4 Gb
#define SEQ_LT(a, b) ((int32_t)((a) - (b)) < 0)
#define SEQ_LEQ(a, b) ((int32_t)((a) - (b)) <= 0)

typedef struct tcp_connection tcp_connection_t;
typedef struct tcp_segment tcp_segment_t;
typedef struct tcp_chunk tcp_chunk_t;
typedef struct tcp_piece tcp_piece_t;

struct tcp_connection {
    int state;
    int error; // To be reported once
    bool orphan; // close() has been called
    socket_t *sock;
    llnode_t node; // On `master->tcp_cnxs`
    bool listed;

    // Sequence numbers
    uint32_t snd_una; // The first one not acknowledged
    uint32_t snd_nxt; // The next one to send, goes back to `snd_una` to send again
    uint32_t snd_max; // After the last one sent
    uint32_t snd_end; // After the last one of `chunks`
    uint32_t rcv_nxt;
    uint32_t rcv_adv; // End of the window we gave

    // Window management
    uint16_t snd_wnd;
    uint32_t snd_wl1; // Segment which gave the window
    uint32_t snd_wl2;
    unsigned mss;
    unsigned cwnd; // Congestion window (RFC 5681)
    unsigned ssthresh;
    bool recovery;
    uint32_t recover;
    int dup_acks;

    // Delays
    int timer; // Ticks before sending again, zero when there is nothing to wait
    int linger;
    int retries;
    int rto;
    unsigned srtt; // In µs
    unsigned rttvar;
    bool rtt_wait;
    uint32_t rtt_seq;
    xtime_t rtt_start;

    llhead_t chunks; // To send or to send again
    size_t snd_used;
    llhead_t packets; // Data in order, for recv()
    size_t rcv_used;
    llhead_t pieces; // Data received too early
    bool reading;
    bool ack_due;
    bool fin_received;
    bool read_end; // shutdown() for reading: what comes is lost

    // Listening sockets
    socket_t *model; // The one which received this client, until the end of the handshake
    llhead_t backlog;
    llnode_t bnode;
    int pending; // Clients which haven't ended their handshake
    int max_clients;

    cnd_t cnd;
    mtx_t mtx;

    ip4_route_t route;
};

// What a received header says
struct tcp_segment {
    uint32_t seq, ack;
    uint16_t window;
    uint8_t flags;
    unsigned mss;
    unsigned length; // Of the data
};

// Data to send. SYN and FIN are alone on theirs.
struct tcp_chunk {
    llnode_t node;
    uint32_t seq;
    int flags;
    unsigned length;
    char data[0];
};

// A packet which came before others
struct tcp_piece {
    llnode_t node;
    uint32_t seq;
    unsigned length;
    bool fin;
    skb_t *skb;
};

static int tcp_socket_create(socket_t *sock, int method);

/* Look for an ephemeral port on TCP */
uint16_t tcp_ephemeral_port(socket_t *sock)
{
    ip4_master_t *master = ip4_readmaster(sock->stack);
    return ip4_ephemeral_port(master, &master->tcp_ports, sock);
}

/* Give back the port, it does nothing the second time */
static void tcp_unbind(socket_t *sock)
{
    ip4_master_t *master = ip4_readmaster(sock->stack);
    if (sock->flags & NET_ADDR_BINDED)
        ip4_socket_close(master, &master->tcp_ports, sock);
}

static uint16_t tcp_port(const uint8_t *addr)
{
    return (addr[4] << 8) | addr[5];
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// Packets

/* Send a packet with the fields of this header, in the order of this computer. `mss` is
 * the only option, or zero. */
static int tcp_send_packet(ip4_route_t *route, tcp_header_t *fields, unsigned mss, const char *data, size_t len)
{
    uint8_t buf[sizeof(tcp_header_t) + 4];
    unsigned hdlen = sizeof(tcp_header_t) + (mss != 0 ? 4 : 0);
    tcp_header_t header = {
        .src_port = htons(fields->src_port),
        .dest_port = htons(fields->dest_port),
        .seq_no = htonl(fields->seq_no),
        .ack_no = fields->flags & TCP_FLAG_ACK ? htonl(fields->ack_no) : 0,
        .flags = htons(((hdlen / 4) << 12) | fields->flags),
        .window = htons(fields->window),
    };
    memcpy(buf, &header, sizeof(header));
    if (mss != 0) {
        buf[sizeof(header)] = TCP_OPTION_MSS;
        buf[sizeof(header) + 1] = 4;
        buf[sizeof(header) + 2] = mss >> 8;
        buf[sizeof(header) + 3] = mss & 0xFF;
    }

    iovec_t iov = { .buf = (char *)data, .len = len };
    net_iter_t iter = { .iov = &iov, .count = 1, .off = 0, .user = false };
    ip4_payload_t payload = {
        .protocol = IP4_TCP,
        .header = buf,
        .header_length = hdlen,
        .checksum = offsetof(tcp_header_t, checksum),
        .pseudo = true,
        .iter = &iter,
        .length = len,
    };
    return ip4_send(route, &payload);
}

/* The biggest segment our side of this route can use */
static unsigned tcp_route_mss(const ip4_route_t *route)
{
    unsigned headers = sizeof(ip4_header_t) + sizeof(tcp_header_t);
    unsigned mss = route->net->mtu > headers ? route->net->mtu - headers : 0;
    return MIN(TCP_MSS_MAX, MAX(TCP_MSS_MIN, mss));
}

/* Send a segment. The mutex of the connection must be held. If it's lost or can't be
 * sent now, tcp_tick() will send it again. */
static void tcp_send_segment(tcp_connection_t *cnx, uint32_t seq, int flags, const char *data, size_t len)
{
    socket_t *sock = cnx->sock;
    // Open the window only when it's worth it, and never take back what we gave
    uint32_t edge = cnx->rcv_nxt + (TCP_RCV_BUFFER - cnx->rcv_used);
    if (SEQ_LEQ(cnx->rcv_adv + cnx->mss, edge))
        cnx->rcv_adv = edge;
    tcp_header_t fields = {
        .src_port = tcp_port(sock->laddr),
        .dest_port = tcp_port(sock->raddr),
        .seq_no = seq,
        .ack_no = cnx->rcv_nxt,
        .flags = flags,
        .window = flags & TCP_FLAG_ACK ? cnx->rcv_adv - cnx->rcv_nxt : TCP_RCV_BUFFER,
    };
    if (flags & TCP_FLAG_ACK)
        cnx->ack_due = false;
    tcp_send_packet(&cnx->route, &fields, flags & TCP_FLAG_SYN ? tcp_route_mss(&cnx->route) : 0, data, len);
}

/* Send a segment without any data: ACK or RST+ACK */
static void tcp_send_command(tcp_connection_t *cnx, int flags)
{
    tcp_send_segment(cnx, cnx->snd_max, flags, NULL, 0);
}

/* The way back to the sender of a packet, without looking for its hardware address: the
 * deamon can't wait. The address and the port are already on `skb->addr`. */
static void tcp_route_back(ip4_route_t *route, skb_t *skb, const ip4_header_t *ip)
{
    memset(route, 0, sizeof(ip4_route_t));
    memcpy(route->ip, ip->source, IP4_ALEN);
    memcpy(route->src, ip->target, IP4_ALEN);
    route->net = skb->ifnet;
    route->ttl = ip4_readinfo(skb->ifnet)->ttl;
    if (skb->ifnet->protocol == NET_AF_ETH)
        memcpy(route->addr, skb->addr, ETH_ALEN);
}

/* Tell the sender that nobody knows its connection */
static void tcp_refuse(skb_t *skb, const ip4_header_t *ip, uint16_t port, const tcp_segment_t *seg)
{
    if (seg->flags & TCP_FLAG_RST)
        return;
    tcp_header_t fields = {
        .src_port = port,
        .dest_port = tcp_port(&skb->addr[skb->addrlen - 6]),
        .flags = TCP_FLAG_RST,
    };
    if (seg->flags & TCP_FLAG_ACK)
        fields.seq_no = seg->ack;
    else {
        fields.flags |= TCP_FLAG_ACK;
        fields.ack_no = seg->seq + seg->length + (seg->flags & TCP_FLAG_SYN ? 1 : 0) + (seg->flags & TCP_FLAG_FIN ? 1 : 0);
    }
    ip4_route_t route;
    tcp_route_back(&route, skb, ip);
    tcp_send_packet(&route, &fields, 0, NULL, 0);
}

/* Look for the MSS, the other options aren't used */
static unsigned tcp_read_mss(const uint8_t *options, unsigned len)
{
    unsigned i = 0;
    while (i < len && options[i] != TCP_OPTION_END) {
        if (options[i] == TCP_OPTION_NOP) {
            ++i;
            continue;
        }
        if (i + 2 > len || options[i + 1] < 2 || i + options[i + 1] > len)
            break;
        if (options[i] == TCP_OPTION_MSS && options[i + 1] == 4)
            return (options[i + 2] << 8) | options[i + 3];
        i += options[i + 1];
    }
    return TCP_MSS_DEFAULT;
}

/* Check and read the header of a packet, which is then ready to read its data */
static tcp_header_t *tcp_read_header(skb_t *skb, const ip4_header_t *ip, unsigned length, tcp_segment_t *seg)
{
    // It never uses fragments when both sides follow the MTU
    if (skb->parts.count_ > 0 || length < sizeof(tcp_header_t))
        return NULL;
    tcp_header_t *header = net_skb_reserve(skb, sizeof(tcp_header_t));
    if (header == NULL)
        return NULL;

    uint16_t field = ntohs(header->flags);
    unsigned hdlen = (field >> 12) * 4;
    if (hdlen < sizeof(tcp_header_t) || hdlen > length)
        return NULL;
    if (ip4_skb_checksum(ip, IP4_TCP, skb, header, length) != 0)
        return NULL;
    const uint8_t *options = net_skb_reserve(skb, hdlen - sizeof(tcp_header_t));
    if (options == NULL)
        return NULL;

    seg->seq = ntohl(header->seq_no);
    seg->ack = ntohl(header->ack_no);
    seg->window = ntohs(header->window);
    seg->flags = field & 0xFF;
    seg->mss = tcp_read_mss(options, hdlen - sizeof(tcp_header_t));
    seg->length = length - hdlen;
    skb->length = skb->size = skb->pen + seg->length; // Forget the padding
    return header;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// Connections, their mutex must be held

/* Prepare a connection, before its first segment */
static void tcp_open(tcp_connection_t *cnx, int state)
{
    cnx->state = state;
    cnx->error = 0;
    cnx->fin_received = cnx->read_end = false;
    // Our random numbers are the same after each boot, the clock isn't
    uint32_t seq = rand32() + (uint32_t)(xtime_read(XTIME_CLOCK) / 4);
    cnx->snd_una = cnx->snd_nxt = cnx->snd_max = cnx->snd_end = seq;
    cnx->snd_wnd = 0;
    cnx->mss = TCP_MSS_DEFAULT;
    cnx->ssthresh = 0xFFFF;
    cnx->recovery = false;
    cnx->dup_acks = 0;
    cnx->timer = cnx->linger = cnx->retries = 0;
    cnx->rto = TCP_RTO_MIN;
    cnx->srtt = 0;
    cnx->rtt_wait = false;
}

/* The other side has given its first sequence number */
static void tcp_synchronize(tcp_connection_t *cnx, const tcp_segment_t *seg)
{
    cnx->rcv_nxt = seg->seq + 1;
    cnx->rcv_adv = cnx->rcv_nxt + TCP_RCV_BUFFER;
    cnx->snd_wnd = seg->window;
    cnx->snd_wl1 = seg->seq;
    cnx->snd_wl2 = seg->ack;
    cnx->mss = MAX(TCP_MSS_MIN, MIN(seg->mss, tcp_route_mss(&cnx->route)));
    cnx->cwnd = 4 * cnx->mss;
}

/* Forget everything but the data which might still be read */
static void tcp_clean(tcp_connection_t *cnx)
{
    tcp_chunk_t *chunk;
    tcp_piece_t *piece;
    while ((chunk = ll_dequeue(&cnx->chunks, tcp_chunk_t, node)) != NULL)
        kfree(chunk);
    while ((piece = ll_dequeue(&cnx->pieces, tcp_piece_t, node)) != NULL) {
        net_skb_free(piece->skb);
        kfree(piece);
    }
    cnx->snd_used = 0;
    cnx->timer = 0;
}

/* End of a connection. The deamon will remove it from the list later. */
static void tcp_finish(tcp_connection_t *cnx, int error)
{
    cnx->state = TCP_STATE_CLOSED;
    cnx->error = error;
    tcp_clean(cnx);
    cnd_broadcast(&cnx->cnd);
}

static void tcp_abort(tcp_connection_t *cnx, int error)
{
    if (cnx->state != TCP_STATE_SYN_SENT) // Nobody knows it yet
        tcp_send_command(cnx, TCP_FLAG_RST | TCP_FLAG_ACK);
    tcp_finish(cnx, error);
}

static unsigned tcp_chunk_size(const tcp_chunk_t *chunk)
{
    return chunk->length + (chunk->flags & (TCP_FLAG_SYN | TCP_FLAG_FIN) ? 1 : 0);
}

/* Add a chunk after the others */
static void tcp_push_chunk(tcp_connection_t *cnx, tcp_chunk_t *chunk)
{
    chunk->seq = cnx->snd_end;
    cnx->snd_end += tcp_chunk_size(chunk);
    cnx->snd_used += sizeof(tcp_chunk_t) + chunk->length;
    ll_append(&cnx->chunks, &chunk->node);
}

/* SYN and FIN are handled like data, to be sent again when they are lost */
static void tcp_push_flag(tcp_connection_t *cnx, int flag)
{
    tcp_chunk_t *chunk = kalloc(sizeof(tcp_chunk_t));
    chunk->flags = flag;
    tcp_push_chunk(cnx, chunk);
}

/* Send `len` bytes of a chunk, from the sequence number `seq` */
static void tcp_send_chunk(tcp_connection_t *cnx, tcp_chunk_t *chunk, uint32_t seq, unsigned len)
{
    int flags = chunk->flags;
    if (cnx->state != TCP_STATE_SYN_SENT)
        flags |= TCP_FLAG_ACK;
    if (len > 0)
        flags |= TCP_FLAG_PSH;
    uint32_t end = seq + len + (tcp_chunk_size(chunk) - chunk->length);
    if (SEQ_LT(cnx->snd_max, end)) {
        // Only measure the delay of what is sent once
        if (!cnx->rtt_wait && seq == cnx->snd_max) {
            cnx->rtt_wait = true;
            cnx->rtt_seq = end;
            cnx->rtt_start = xtime_read(XTIME_CLOCK);
        }
        cnx->snd_max = end;
    }
    tcp_send_segment(cnx, seq, flags, chunk->data + (seq - chunk->seq), len);
}

/* Send all what the windows allow */
static void tcp_output(tcp_connection_t *cnx)
{
    tcp_chunk_t *chunk;
    unsigned window = MIN(cnx->snd_wnd, cnx->cwnd);
    for ll_each(&cnx->chunks, chunk, tcp_chunk_t, node) {
        uint32_t end = chunk->seq + tcp_chunk_size(chunk);
        if (SEQ_LEQ(end, cnx->snd_nxt))
            continue;
        unsigned flight = cnx->snd_nxt - cnx->snd_una;
        unsigned room = window > flight ? window - flight : 0;
        unsigned left = chunk->length - (cnx->snd_nxt - chunk->seq);
        if (left > room) {
            // Cut a chunk only when nothing will come to open the window
            if (room > 0 && flight == 0) {
                tcp_send_chunk(cnx, chunk, cnx->snd_nxt, room);
                cnx->snd_nxt += room;
            }
            break;
        }
        tcp_send_chunk(cnx, chunk, cnx->snd_nxt, left);
        cnx->snd_nxt = end;
    }
    if (cnx->timer == 0 && cnx->chunks.count_ > 0)
        cnx->timer = cnx->rto;
}

/* Send again the first segment */
static void tcp_send_again(tcp_connection_t *cnx)
{
    tcp_chunk_t *chunk = ll_first(&cnx->chunks, tcp_chunk_t, node);
    if (chunk == NULL)
        return;
    cnx->rtt_wait = false;
    tcp_send_chunk(cnx, chunk, cnx->snd_una, chunk->length - (cnx->snd_una - chunk->seq));
}

/* Nothing was acknowledged for too long */
static void tcp_timeout(tcp_connection_t *cnx)
{
    bool handshake = cnx->state == TCP_STATE_SYN_SENT || cnx->state == TCP_STATE_SYN_RECEIVED;
    if (++cnx->retries > (handshake ? TCP_SYN_RETRIES : TCP_RETRIES)) {
        tcp_finish(cnx, ETIMEDOUT);
        return;
    }

    cnx->timer = MIN(TCP_RTO_MAX, cnx->rto << cnx->retries);
    cnx->ssthresh = MAX((cnx->snd_max - cnx->snd_una) / 2, 2 * cnx->mss);
    cnx->cwnd = cnx->mss;
    cnx->recovery = false;
    cnx->dup_acks = 0;
    cnx->rtt_wait = false;
    cnx->snd_nxt = cnx->snd_una;
    tcp_chunk_t *chunk = ll_first(&cnx->chunks, tcp_chunk_t, node);
    if (cnx->snd_wnd == 0 && chunk->length > 0) {
        // The window is closed. Its opening might be lost: ask for it with a single byte
        tcp_send_chunk(cnx, chunk, cnx->snd_una, 1);
        cnx->rtt_wait = false;
    } else
        tcp_output(cnx);
}

/* Update the delay before sending again (RFC 6298) */
static void tcp_measure(tcp_connection_t *cnx)
{
    cnx->rtt_wait = false;
    xtime_t delay = xtime_read(XTIME_CLOCK) - cnx->rtt_start;
    if (delay < 0 || delay > SEC_TO_USEC(60)) // The clock might have been changed
        return;
    unsigned rtt = MAX(1, (unsigned)delay);
    if (cnx->srtt == 0) {
        cnx->srtt = rtt;
        cnx->rttvar = rtt / 2;
    } else {
        unsigned diff = rtt > cnx->srtt ? rtt - cnx->srtt : cnx->srtt - rtt;
        cnx->rttvar = cnx->rttvar - cnx->rttvar / 4 + diff / 4;
        cnx->srtt = cnx->srtt - cnx->srtt / 8 + rtt / 8;
    }
    // One more, as the first tick might come at once
    int ticks = (cnx->srtt + 4 * cnx->rttvar) / NET_TICK + 1;
    cnx->rto = MIN(TCP_RTO_MAX, MAX(TCP_RTO_MIN, ticks));
}

/* The other side has received what is before `ack` */
static void tcp_acknowledge(tcp_connection_t *cnx, uint32_t ack)
{
    unsigned count = ack - cnx->snd_una;
    if (cnx->rtt_wait && SEQ_LEQ(cnx->rtt_seq, ack))
        tcp_measure(cnx);
    cnx->snd_una = ack;
    if (SEQ_LT(cnx->snd_nxt, ack))
        cnx->snd_nxt = ack;
    cnx->retries = 0;
    cnx->timer = 0;
    cnx->dup_acks = 0;

    tcp_chunk_t *chunk;
    while ((chunk = ll_first(&cnx->chunks, tcp_chunk_t, node)) != NULL) {
        if (SEQ_LT(ack, chunk->seq + tcp_chunk_size(chunk)))
            break;
        ll_remove(&cnx->chunks, &chunk->node);
        cnx->snd_used -= sizeof(tcp_chunk_t) + chunk->length;
        kfree(chunk);
    }

    if (cnx->recovery && SEQ_LT(ack, cnx->recover))
        tcp_send_again(cnx); // Another one was lost
    else if (cnx->recovery) {
        cnx->recovery = false;
        cnx->cwnd = cnx->ssthresh;
    } else if (cnx->cwnd < cnx->ssthresh)
        cnx->cwnd += MIN(count, cnx->mss);
    else if (cnx->cwnd < 0x10000) // The window can't be bigger
        cnx->cwnd += MAX(1, cnx->mss * cnx->mss / cnx->cwnd);
    cnd_broadcast(&cnx->cnd); // There is some place for send()
}

/* Handle the acknowledgment and the window of a segment */
static void tcp_handle_ack(tcp_connection_t *cnx, const tcp_segment_t *seg)
{
    if (SEQ_LT(cnx->snd_una, seg->ack))
        tcp_acknowledge(cnx, seg->ack);
    else if (seg->ack == cnx->snd_una && seg->length == 0 && !(seg->flags & TCP_FLAG_FIN)
        && cnx->snd_max != cnx->snd_una && seg->window == cnx->snd_wnd && seg->window != 0) {
        // The other side receives something, but not the next one
        if (++cnx->dup_acks == 3 && !cnx->recovery) {
            cnx->ssthresh = MAX((cnx->snd_max - cnx->snd_una) / 2, 2 * cnx->mss);
            cnx->cwnd = cnx->ssthresh;
            cnx->recovery = true;
            cnx->recover = cnx->snd_max;
            tcp_send_again(cnx);
        }
    }

    // An old segment doesn't change the window
    if (SEQ_LT(seg->ack, cnx->snd_una) || SEQ_LT(seg->seq, cnx->snd_wl1) || (seg->seq == cnx->snd_wl1 && SEQ_LT(seg->ack, cnx->snd_wl2)))
        return;
    if (cnx->snd_wnd == 0 && seg->window != 0)
        cnx->timer = 0;
    if (seg->window == 0 && !cnx->orphan)
        cnx->retries = MIN(cnx->retries, TCP_RETRIES / 2); // It's still there
    cnx->snd_wnd = seg->window;
    cnx->snd_wl1 = seg->seq;
    cnx->snd_wl2 = seg->ack;
}

/* Add data in order, after those received */
static void tcp_queue_data(tcp_connection_t *cnx, skb_t *skb, uint32_t seq)
{
    skb->pen += cnx->rcv_nxt - seq; // What we already have
    unsigned length = skb->length - skb->pen;
    cnx->rcv_nxt += length;
    if (cnx->read_end) {
        net_skb_free(skb);
        return;
    }
    cnx->rcv_used += length;
    ll_append(&cnx->packets, &skb->node);
}

/* The pieces which are now in order. Returns true when the last one is FIN. */
static bool tcp_queue_pieces(tcp_connection_t *cnx)
{
    bool fin = false;
    tcp_piece_t *piece = ll_first(&cnx->pieces, tcp_piece_t, node);
    while (piece != NULL) {
        tcp_piece_t *next = ll_next(&piece->node, tcp_piece_t, node);
        if (SEQ_LEQ(piece->seq, cnx->rcv_nxt)) {
            uint32_t end = piece->seq + piece->length;
            ll_remove(&cnx->pieces, &piece->node);
            if (SEQ_LT(cnx->rcv_nxt, end))
                tcp_queue_data(cnx, piece->skb, piece->seq);
            else
                net_skb_free(piece->skb);
            fin = fin || (piece->fin && end == cnx->rcv_nxt);
            kfree(piece);
            next = ll_first(&cnx->pieces, tcp_piece_t, node); // Others might follow this one
        }
        piece = next;
    }
    return fin;
}

/* Keep a packet received too early */
static bool tcp_keep_piece(tcp_connection_t *cnx, skb_t *skb, uint32_t seq, unsigned length, bool fin)
{
    tcp_piece_t *piece;
    for ll_each(&cnx->pieces, piece, tcp_piece_t, node) {
        if (piece->seq == seq && piece->length >= length && (piece->fin || !fin))
            return false;
    }
    piece = kalloc(sizeof(tcp_piece_t));
    piece->seq = seq;
    piece->length = length;
    piece->fin = fin;
    piece->skb = skb;
    ll_append(&cnx->pieces, &piece->node);
    return true;
}

/* Read the data and the FIN of a segment, returns true when the packet is kept */
static bool tcp_handle_data(tcp_connection_t *cnx, skb_t *skb, const tcp_segment_t *seg)
{
    bool kept = false;
    bool fin = seg->flags & TCP_FLAG_FIN;
    uint32_t seq = seg->seq;
    unsigned length = seg->length;
    cnx->ack_due = true;

    // Forget what is out of our window
    uint32_t end = seq + length;
    if (SEQ_LT(cnx->rcv_adv, end)) {
        length -= end - cnx->rcv_adv;
        skb->length = skb->size = skb->pen + length;
        end = cnx->rcv_adv;
        fin = false;
    }
    if (length == 0 && !fin)
        return false;
    if (length > 0 && SEQ_LT(cnx->rcv_nxt, end) && cnx->packets.count_ + cnx->pieces.count_ >= TCP_MAX_PACKETS)
        return false;

    if (SEQ_LT(cnx->rcv_nxt, seq))
        return tcp_keep_piece(cnx, skb, seq, length, fin);
    if (SEQ_LT(cnx->rcv_nxt, end)) {
        tcp_queue_data(cnx, skb, seq);
        kept = true;
    }
    fin = fin && end == cnx->rcv_nxt;
    fin = tcp_queue_pieces(cnx) || fin;
    if (fin) {
        cnx->rcv_nxt++;
        cnx->rcv_adv++;
        cnx->fin_received = true;
        if (cnx->state == TCP_STATE_ESTABLISHED)
            cnx->state = TCP_STATE_CLOSE_WAIT;
        else if (cnx->state == TCP_STATE_FIN_WAIT_1)
            cnx->state = TCP_STATE_CLOSING;
        else if (cnx->state == TCP_STATE_FIN_WAIT_2) {
            cnx->state = TCP_STATE_TIME_WAIT;
            cnx->linger = TCP_LINGER;
        }
    }
    if (kept || fin)
        cnd_broadcast(&cnx->cnd);
    return kept;
}

/* Our FIN has been received */
static void tcp_handle_closed(tcp_connection_t *cnx)
{
    if (cnx->state == TCP_STATE_FIN_WAIT_1) {
        cnx->state = TCP_STATE_FIN_WAIT_2;
        if (cnx->orphan) // After shutdown(), the other side can send as long as it wants
            cnx->linger = TCP_LINGER;
    } else if (cnx->state == TCP_STATE_CLOSING) {
        cnx->state = TCP_STATE_TIME_WAIT;
        cnx->linger = TCP_LINGER;
    } else if (cnx->state == TCP_STATE_LAST_ACK)
        tcp_finish(cnx, 0);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// Work of the deamon

/* Add a connection to the list. Both `tcp_lock` and the mutex of the connection must be held */
static void tcp_list_add(ip4_master_t *master, tcp_connection_t *cnx)
{
    if (cnx->listed)
        return;
    cnx->listed = true;
    net_socket_open(cnx->sock);
    ll_append(&master->tcp_cnxs, &cnx->node);
}

/* A listening socket doesn't wait for this client anymore */
static void tcp_leave_model(tcp_connection_t *cnx)
{
    socket_t *model = cnx->model;
    tcp_connection_t *listener = model->data;
    mtx_lock(&listener->mtx);
    listener->pending--;
    mtx_unlock(&listener->mtx);
    cnx->model = NULL;
    net_socket_release(model);
}

/* Remove a closed connection of the list, `tcp_lock` must be held */
static void tcp_list_remove(ip4_master_t *master, tcp_connection_t *cnx)
{
    socket_t *sock = cnx->sock;
    ll_remove(&master->tcp_cnxs, &cnx->node);
    mtx_lock(&cnx->mtx);
    cnx->listed = false;
    bool unbind = cnx->orphan;
    bool handshake = cnx->model != NULL;
    mtx_unlock(&cnx->mtx);
    if (handshake) // Nobody else knows this socket
        tcp_leave_model(cnx);
    if (unbind || handshake)
        tcp_unbind(sock);
    if (handshake)
        net_socket_release(sock);
    net_socket_release(sock);
}

/* Look at the delays of all the connections */
static void tcp_tick(netstack_t *stack)
{
    ip4_master_t *master = ip4_readmaster(stack);
    mtx_lock(&master->tcp_lock);
    tcp_connection_t *cnx = ll_first(&master->tcp_cnxs, tcp_connection_t, node);
    while (cnx != NULL) {
        tcp_connection_t *next = ll_next(&cnx->node, tcp_connection_t, node);
        mtx_lock(&cnx->mtx);
        if (cnx->linger > 0 && --cnx->linger == 0)
            tcp_finish(cnx, 0);
        if (cnx->timer > 0 && --cnx->timer == 0)
            tcp_timeout(cnx);
        bool closed = cnx->state == TCP_STATE_CLOSED;
        mtx_unlock(&cnx->mtx);
        if (closed)
            tcp_list_remove(master, cnx);
        cnx = next;
    }
    mtx_unlock(&master->tcp_lock);
}

/* An interface is removed: its connections end there */
static int tcp_clear(netstack_t *stack, ifnet_t *ifnet)
{
    ip4_master_t *master = ip4_readmaster(stack);
    mtx_lock(&master->tcp_lock);
    tcp_connection_t *cnx = ll_first(&master->tcp_cnxs, tcp_connection_t, node);
    while (cnx != NULL) {
        tcp_connection_t *next = ll_next(&cnx->node, tcp_connection_t, node);
        mtx_lock(&cnx->mtx);
        bool found = cnx->route.net == ifnet;
        if (found && cnx->state != TCP_STATE_CLOSED)
            tcp_finish(cnx, ENETDOWN);
        mtx_unlock(&cnx->mtx);
        if (found)
            tcp_list_remove(master, cnx);
        cnx = next;
    }
    mtx_unlock(&master->tcp_lock);
    return 0;
}

/* A new client on a listening socket: respond at once, accept() gets it when it's ready */
static void tcp_handle_client(socket_t *model, skb_t *skb, const ip4_header_t *ip, const tcp_segment_t *seg)
{
    ip4_master_t *master = ip4_readmaster(model->stack);
    tcp_connection_t *listener = model->data;
    mtx_lock(&listener->mtx);
    bool full = listener->state != TCP_STATE_LISTEN || listener->backlog.count_ + listener->pending >= listener->max_clients;
    if (!full)
        listener->pending++;
    mtx_unlock(&listener->mtx);
    if (full) {
        net_log(skb, ":Too many clients");
        return; // It will try again
    }

    socket_t *sock = net_socket(model->stack, NET_AF_TCP, 0);
    tcp_connection_t *cnx = sock->data;
    cnx->model = net_socket_open(model);
    if (ip4_socket_accept(master, &master->tcp_ports, sock, model, skb) != 0) {
        tcp_leave_model(cnx);
        net_socket_release(sock);
        return;
    }
    memcpy(sock->laddr, ip->target, IP4_ALEN);

    mtx_lock(&master->tcp_lock);
    mtx_lock(&cnx->mtx);
    tcp_route_back(&cnx->route, skb, ip);
    tcp_open(cnx, TCP_STATE_SYN_RECEIVED);
    tcp_synchronize(cnx, seg);
    tcp_list_add(master, cnx);
    tcp_push_flag(cnx, TCP_FLAG_SYN);
    tcp_output(cnx);
    mtx_unlock(&cnx->mtx);
    mtx_unlock(&master->tcp_lock);
}

/* The handshake is over, returns false if the client can't be accepted anymore */
static bool tcp_handle_established(tcp_connection_t *cnx)
{
    cnx->state = TCP_STATE_ESTABLISHED;
    cnd_broadcast(&cnx->cnd);
    if (cnx->model == NULL)
        return true;

    // The reference of the socket goes to the listening one, then to who calls accept()
    socket_t *model = cnx->model;
    tcp_connection_t *listener = model->data;
    mtx_lock(&listener->mtx);
    bool success = listener->state == TCP_STATE_LISTEN;
    if (success) {
        listener->pending--;
        cnx->model = NULL;
        ll_append(&listener->backlog, &cnx->bnode);
        cnd_broadcast(&listener->cnd);
    }
    mtx_unlock(&listener->mtx);
    if (success)
        net_socket_release(model);
    return success;
}

/* We wait for a response to our SYN */
static void tcp_receive_syn_sent(tcp_connection_t *cnx, skb_t *skb, const ip4_header_t *ip, uint16_t port, const tcp_segment_t *seg)
{
    bool ack = seg->flags & TCP_FLAG_ACK;
    if (ack && seg->ack != cnx->snd_max) {
        tcp_refuse(skb, ip, port, seg);
        return;
    }
    if (seg->flags & TCP_FLAG_RST) {
        if (ack)
            tcp_finish(cnx, ECONNREFUSED);
        return;
    }
    if (!(seg->flags & TCP_FLAG_SYN))
        return;

    tcp_synchronize(cnx, seg);
    if (ack) {
        tcp_acknowledge(cnx, seg->ack);
        tcp_handle_established(cnx);
        tcp_send_command(cnx, TCP_FLAG_ACK);
    } else {
        // Both sides have called connect()
        cnx->state = TCP_STATE_SYN_RECEIVED;
        cnx->snd_nxt = cnx->snd_una;
        tcp_output(cnx);
    }
}

/* Handle a segment of a connection, returns true when the packet is kept */
static bool tcp_receive_segment(tcp_connection_t *cnx, skb_t *skb, const ip4_header_t *ip, uint16_t port, const tcp_segment_t *seg)
{
    // Is there something for our window ?
    bool fin = seg->flags & TCP_FLAG_FIN;
    bool syn = seg->flags & TCP_FLAG_SYN;
    unsigned size = seg->length + (fin ? 1 : 0) + (syn ? 1 : 0);
    bool valid = SEQ_LEQ(seg->seq, cnx->rcv_adv) && SEQ_LEQ(cnx->rcv_nxt, seg->seq + size);
    if (size > 0 && seg->seq + size == cnx->rcv_nxt)
        valid = false;
    if (seg->flags & TCP_FLAG_RST) {
        // Only the exact number is trusted, others get a response (RFC 5961)
        if (seg->seq == cnx->rcv_nxt)
            tcp_finish(cnx, cnx->state == TCP_STATE_SYN_RECEIVED ? ECONNREFUSED : ECONNRESET);
        else if (valid)
            tcp_send_command(cnx, TCP_FLAG_ACK);
        return false;
    }
    if (!valid || syn) {
        tcp_send_command(cnx, TCP_FLAG_ACK);
        return false;
    }
    if (!(seg->flags & TCP_FLAG_ACK))
        return false;

    if (SEQ_LT(cnx->snd_max, seg->ack) || (cnx->state == TCP_STATE_SYN_RECEIVED && SEQ_LEQ(seg->ack, cnx->snd_una))) {
        if (cnx->state == TCP_STATE_SYN_RECEIVED)
            tcp_refuse(skb, ip, port, seg);
        else
            tcp_send_command(cnx, TCP_FLAG_ACK);
        return false;
    }
    if (cnx->state == TCP_STATE_SYN_RECEIVED && !tcp_handle_established(cnx)) {
        tcp_abort(cnx, ECONNRESET);
        return false;
    }

    tcp_handle_ack(cnx, seg);
    if (cnx->chunks.count_ == 0)
        tcp_handle_closed(cnx);

    bool kept = false;
    if (size > 0 && (cnx->state == TCP_STATE_ESTABLISHED || cnx->state == TCP_STATE_FIN_WAIT_1 || cnx->state == TCP_STATE_FIN_WAIT_2)) {
        if (cnx->orphan && seg->length > 0) { // Nobody will read it
            tcp_abort(cnx, ECONNRESET);
            return false;
        }
        kept = tcp_handle_data(cnx, skb, seg);
    }
    if (cnx->state != TCP_STATE_CLOSED) {
        tcp_output(cnx);
        if (cnx->ack_due)
            tcp_send_command(cnx, TCP_FLAG_ACK);
    }
    return kept;
}

/* Handle the reception of a TCP packet */
int tcp_receive(skb_t *skb, const ip4_header_t *ip, unsigned length)
{
    net_log(skb, ",tcp");
    tcp_segment_t seg;
    tcp_header_t *header = tcp_read_header(skb, ip, length, &seg);
    if (header == NULL) {
        net_log(skb, ":Bad packet");
        return -1;
    }

    // It only works between two addresses, never with a broadcast
    netstack_t *stack = skb->ifnet->stack;
    if (!ip4_islocal(stack, ip->target)) {
        net_log(skb, ":Wrong recipient");
        return -1;
    }

    uint16_t port = ntohs(header->dest_port);
    memcpy(&skb->addr[skb->addrlen], &header->src_port, sizeof(uint16_t));
    skb->addrlen += sizeof(uint16_t);
    const uint8_t *raddr = &skb->addr[skb->addrlen - 6];
    if (tcp_port(raddr) == 0)
        return -1;

    ip4_master_t *master = ip4_readmaster(stack);
    socket_t *sock = ip4_lookfor_socket(master, &master->tcp_ports, ip->target, port, raddr);
    if (sock == NULL) {
        net_log(skb, ":Nobody on this port");
        tcp_refuse(skb, ip, port, &seg);
        return -1;
    }

    tcp_connection_t *cnx = sock->data;
    bool client = false;
    bool kept = false;
    mtx_lock(&cnx->mtx);
    if (cnx->state == TCP_STATE_LISTEN) {
        client = (seg.flags & (TCP_FLAG_SYN | TCP_FLAG_ACK | TCP_FLAG_RST)) == TCP_FLAG_SYN;
        if (!client)
            tcp_refuse(skb, ip, port, &seg);
    } else if (cnx->state == TCP_STATE_CLOSED || memcmp(sock->raddr, raddr, 6) != 0 || memcmp(cnx->route.src, ip->target, IP4_ALEN) != 0)
        tcp_refuse(skb, ip, port, &seg);
    else if (cnx->state == TCP_STATE_SYN_SENT)
        tcp_receive_syn_sent(cnx, skb, ip, port, &seg);
    else
        kept = tcp_receive_segment(cnx, skb, ip, port, &seg);
    bool unbind = cnx->state == TCP_STATE_CLOSED && (cnx->orphan || cnx->model != NULL);
    mtx_unlock(&cnx->mtx);
    if (unbind) // Don't wait for tcp_tick()
        tcp_unbind(sock);

    if (client)
        tcp_handle_client(sock, skb, ip, &seg);
    net_socket_release(sock);
    if (!kept)
        net_skb_free(skb);
    return 0;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
// Sockets

/* Wait for a change, returns false after a signal or when the socket is closed. The
 * socket isn't locked meanwhile, or close() would have to wait too. */
static bool tcp_wait(socket_t *sock, tcp_connection_t *cnx)
{
    mtx_unlock(&sock->lock);
    int ret = cnd_wait_intr(&cnx->cnd, &cnx->mtx, NULL);
    mtx_unlock(&cnx->mtx);
    mtx_lock(&sock->lock);
    mtx_lock(&cnx->mtx);
    if (cnx->orphan)
        errno = EBADF;
    else if (ret == EINTR)
        errno = EINTR;
    else
        return true;
    return false;
}

/* The same for those who don't lock the socket, with a limit (or -1) */
static bool tcp_wait_until(tcp_connection_t *cnx, xtime_t end)
{
    int ret;
    if (end < 0)
        ret = cnd_wait_intr(&cnx->cnd, &cnx->mtx, NULL);
    else {
        xtime_t left = end - xtime_read(XTIME_CLOCK);
        if (left <= 0) {
            errno = EAGAIN;
            return false;
        }
        struct timespec xt = net_timeout(left);
        ret = cnd_wait_intr(&cnx->cnd, &cnx->mtx, &xt);
    }
    if (ret == EINTR)
        errno = EINTR;
    return ret != EINTR;
}

/* Why it's not possible to use the connection. An error is given only once. */
static int tcp_error(tcp_connection_t *cnx, int otherwise)
{
    errno = cnx->error != 0 ? cnx->error : otherwise;
    cnx->error = 0;
    return -1;
}

static int tcp_socket_create(socket_t *sock, int method)
{
    tcp_connection_t *cnx = kalloc(sizeof(tcp_connection_t));
    mtx_init(&cnx->mtx, mtx_plain);
    cnd_init(&cnx->cnd);
    cnx->state = TCP_STATE_CLOSED;
    cnx->sock = sock;
    sock->data = cnx;
    return 0;
}

static void tcp_socket_release(socket_t *sock)
{
    tcp_connection_t *cnx = sock->data;
    if (cnx == NULL)
        return;
    skb_t *skb;
    tcp_clean(cnx);
    while ((skb = ll_dequeue(&cnx->packets, skb_t, node)) != NULL)
        net_skb_free(skb);
    cnd_destroy(&cnx->cnd);
    mtx_destroy(&cnx->mtx);
    kfree(cnx);
}

int tcp_socket_bind(socket_t *sock, const uint8_t *addr, size_t len)
{
    if (len < 6)
        return -1;
    ip4_master_t *master = ip4_readmaster(sock->stack);
    return ip4_socket_bind(master, &master->tcp_ports, sock, addr);
}

int tcp_socket_connect(socket_t *sock, const uint8_t *addr, size_t len)
{
    // Check address and port are valid
    static const uint8_t none[IP4_ALEN] = { 0 };
    if (len < 6 || memcmp(addr, none, IP4_ALEN) == 0 || (addr[4] == 0 && addr[5] == 0)) {
        errno = EINVAL;
        return -1;
    }

    // Only the one which calls connect() changes this state, and the socket is locked
    tcp_connection_t *cnx = sock->data;
    if (cnx->state != TCP_STATE_CLOSED) {
        errno = cnx->state == TCP_STATE_LISTEN ? EINVAL : EALREADY;
        return -1;
    }

    ip4_route_t route;
    if (ip4_find_route(sock->stack, &route, addr) != 0)
        return -1;
    if (!(sock->flags & NET_ADDR_BINDED) && tcp_ephemeral_port(sock) == 0)
        return -1;

    ip4_master_t *master = ip4_readmaster(sock->stack);
    mtx_lock(&master->tcp_lock);
    mtx_lock(&cnx->mtx);
    memcpy(sock->laddr, route.src, IP4_ALEN);
    memcpy(sock->raddr, addr, 6);
    cnx->route = route;
    tcp_open(cnx, TCP_STATE_SYN_SENT);
    tcp_list_add(master, cnx);
    mtx_unlock(&master->tcp_lock);
    tcp_push_flag(cnx, TCP_FLAG_SYN);
    tcp_output(cnx);

    // The deamon sends it again, and gives up after some time
    int ret = 0;
    while (ret == 0 && (cnx->state == TCP_STATE_SYN_SENT || cnx->state == TCP_STATE_SYN_RECEIVED)) {
        if (!tcp_wait(sock, cnx)) {
            int err = errno;
            if (cnx->state != TCP_STATE_CLOSED)
                tcp_abort(cnx, 0);
            errno = err;
            ret = -1;
        }
    }
    if (ret == 0 && cnx->state == TCP_STATE_CLOSED)
        ret = tcp_error(cnx, ECONNRESET);
    mtx_unlock(&cnx->mtx);
    return ret;
}

/* Turn the socket into listening mode: from now the deamon responds to the clients */
static int tcp_socket_listen(socket_t *sock, int backlog)
{
    // As for connect(), nobody else changes this state
    tcp_connection_t *cnx = sock->data;
    if ((cnx->state != TCP_STATE_CLOSED && cnx->state != TCP_STATE_LISTEN) || sock->flags & NET_ADDR_CONNECTED) {
        errno = EINVAL;
        return -1;
    }
    if (!(sock->flags & NET_ADDR_BINDED) && tcp_ephemeral_port(sock) == 0)
        return -1;

    // There might be something left by a connect() which has failed
    ip4_master_t *master = ip4_readmaster(sock->stack);
    mtx_lock(&master->tcp_lock);
    if (cnx->listed && cnx->state == TCP_STATE_CLOSED)
        tcp_list_remove(master, cnx);
    mtx_unlock(&master->tcp_lock);

    mtx_lock(&cnx->mtx);
    cnx->max_clients = MIN(TCP_MAX_BACKLOG, MAX(1, backlog));
    if (cnx->state == TCP_STATE_CLOSED) {
        memset(sock->raddr, 0, sizeof(sock->raddr));
        memset(&cnx->route, 0, sizeof(cnx->route));
        cnx->error = 0;
        cnx->state = TCP_STATE_LISTEN;
    }
    mtx_unlock(&cnx->mtx);
    return 0;
}

/* Wait for a client */
static socket_t *tcp_socket_next(socket_t *sock, xtime_t timeout)
{
    xtime_t end = timeout < 0 ? -1 : xtime_read(XTIME_CLOCK) + timeout;
    tcp_connection_t *cnx = sock->data;
    tcp_connection_t *client = NULL;
    mtx_lock(&cnx->mtx);
    for (;;) {
        if (cnx->state != TCP_STATE_LISTEN) {
            errno = cnx->orphan ? EBADF : EINVAL;
            break;
        }
        client = ll_take(&cnx->backlog, tcp_connection_t, bnode);
        if (client != NULL || !tcp_wait_until(cnx, end))
            break;
    }
    mtx_unlock(&cnx->mtx);
    return client != NULL ? client->sock : NULL;
}

/* Send data, it returns once they are all on our buffer */
long tcp_socket_send(socket_t *sock, const uint8_t *addr, net_iter_t *iter, size_t len, int flags)
{
    assert(sock && addr && iter);
    tcp_connection_t *cnx = sock->data;
    size_t sent = 0;
    int ret = 0;
    mtx_lock(&cnx->mtx);
    for (;;) {
        if (cnx->state != TCP_STATE_ESTABLISHED && cnx->state != TCP_STATE_CLOSE_WAIT) {
            ret = tcp_error(cnx, sock->flags & NET_ADDR_CONNECTED ? EPIPE : ENOTCONN);
            break;
        }
        if (sent == len)
            break;
        unsigned length = MIN(len - sent, cnx->mss);
        if (cnx->snd_used + sizeof(tcp_chunk_t) + length > TCP_SND_BUFFER) {
            if (flags & NET_MSG_NOWAIT) {
                errno = EAGAIN;
                ret = -1;
            } else if (!tcp_wait(sock, cnx))
                ret = -1;
            if (ret != 0)
                break;
            continue;
        }

        // Reading the memory of a program might wait for a disk. The socket is locked:
        // nobody else can add data meanwhile.
        mtx_unlock(&cnx->mtx);
        tcp_chunk_t *chunk = kalloc(sizeof(tcp_chunk_t) + length);
        chunk->length = length;
        ret = net_iter_read(iter, chunk->data, length);
        mtx_lock(&cnx->mtx);
        if (ret != 0 || (cnx->state != TCP_STATE_ESTABLISHED && cnx->state != TCP_STATE_CLOSE_WAIT)) {
            kfree(chunk);
            if (ret != 0)
                break;
            continue;
        }
        tcp_push_chunk(cnx, chunk);
        tcp_output(cnx);
        sent += length;
    }
    mtx_unlock(&cnx->mtx);
    return sent > 0 || ret == 0 ? (long)sent : -1;
}

/* Tell there is some place again, when our window was almost closed */
static void tcp_open_window(tcp_connection_t *cnx)
{
    bool receive = cnx->state == TCP_STATE_ESTABLISHED || cnx->state == TCP_STATE_FIN_WAIT_1 || cnx->state == TCP_STATE_FIN_WAIT_2;
    if (receive && SEQ_LEQ(cnx->rcv_adv + TCP_RCV_BUFFER / 2, cnx->rcv_nxt + (TCP_RCV_BUFFER - cnx->rcv_used)))
        tcp_send_command(cnx, TCP_FLAG_ACK);
}

/* Receive the data which are there, or wait for the first ones. Zero is the end. */
long tcp_socket_recv(socket_t *sock, uint8_t *addr, net_iter_t *iter, size_t len, int flags)
{
    tcp_connection_t *cnx = sock->data;
    xtime_t end = sock->rtimeout < 0 ? -1 : xtime_read(XTIME_CLOCK) + sock->rtimeout;
    size_t count = 0;
    int ret = 0;
    mtx_lock(&cnx->mtx);
    while (ret == 0 && len > 0 && (cnx->packets.count_ == 0 || cnx->reading)) {
        if (cnx->orphan) {
            errno = EBADF;
            ret = -1;
        } else if (!cnx->reading && cnx->error != 0)
            ret = tcp_error(cnx, 0);
        else if (!cnx->reading && (cnx->fin_received || cnx->read_end || (cnx->state == TCP_STATE_CLOSED && sock->flags & NET_ADDR_CONNECTED)))
            break;
        else if (!cnx->reading && (cnx->state == TCP_STATE_CLOSED || cnx->state == TCP_STATE_LISTEN)) {
            errno = ENOTCONN;
            ret = -1;
        } else if (flags & NET_MSG_NOWAIT) {
            errno = EAGAIN;
            ret = -1;
        } else if (!tcp_wait_until(cnx, end))
            ret = -1;
    }

    skb_t *skb;
    while (ret == 0 && count < len && (skb = ll_first(&cnx->packets, skb_t, node)) != NULL) {
        // Writing on the memory of a program might wait for a disk, and the deamon needs the
        // mutex. The others have to wait for the end, or the data would be mixed.
        ll_remove(&cnx->packets, &skb->node);
        cnx->reading = true;
        mtx_unlock(&cnx->mtx);
        unsigned pen = skb->pen;
        unsigned length = MIN(len - count, net_skb_left(skb));
        ret = net_skb_copy(skb, iter, length);
        mtx_lock(&cnx->mtx);
        cnx->reading = false;
        if (ret != 0)
            skb->pen = pen;
        else {
            count += length;
            cnx->rcv_used -= length;
        }
        if (skb->pen < skb->length)
            ll_push_front(&cnx->packets, &skb->node);
        else
            net_skb_free(skb);
    }
    if (count > 0 || ret != 0)
        cnd_broadcast(&cnx->cnd); // For the other readers
    if (count > 0)
        tcp_open_window(cnx);
    mtx_unlock(&cnx->mtx);
    memcpy(addr, sock->raddr, 6);
    return count > 0 || ret == 0 ? (long)count : -1;
}

/* Nothing more to send, the FIN goes after the data */
static void tcp_send_end(tcp_connection_t *cnx)
{
    cnx->state = cnx->state == TCP_STATE_ESTABLISHED ? TCP_STATE_FIN_WAIT_1 : TCP_STATE_LAST_ACK;
    tcp_push_flag(cnx, TCP_FLAG_FIN);
    tcp_output(cnx);
}

/* End one or both directions. The socket is locked: no send() is adding data. */
int tcp_socket_shutdown(socket_t *sock, int how)
{
    tcp_connection_t *cnx = sock->data;
    int ret = 0;
    mtx_lock(&cnx->mtx);
    if (cnx->state == TCP_STATE_CLOSED || !(sock->flags & NET_ADDR_CONNECTED)) {
        errno = ENOTCONN;
        ret = -1;
    }
    if (ret == 0 && how & NET_SHUT_RD) {
        skb_t *skb;
        cnx->read_end = true;
        while ((skb = ll_dequeue(&cnx->packets, skb_t, node)) != NULL) {
            cnx->rcv_used -= net_skb_left(skb);
            net_skb_free(skb);
        }
        tcp_open_window(cnx);
    }
    if (ret == 0 && how & NET_SHUT_WR && (cnx->state == TCP_STATE_ESTABLISHED || cnx->state == TCP_STATE_CLOSE_WAIT))
        tcp_send_end(cnx);
    cnd_broadcast(&cnx->cnd);
    mtx_unlock(&cnx->mtx);
    return ret;
}

/* Nobody will use this socket, but the other side has to receive all the data */
int tcp_socket_close(socket_t *sock)
{
    tcp_connection_t *cnx = sock->data;
    llhead_t backlog = INIT_LLHEAD;
    tcp_connection_t *client;
    mtx_lock(&cnx->mtx);
    cnx->orphan = true;
    switch (cnx->state) {
    case TCP_STATE_CLOSED:
        break;
    case TCP_STATE_LISTEN:
        while ((client = ll_take(&cnx->backlog, tcp_connection_t, bnode)) != NULL)
            ll_append(&backlog, &client->bnode);
        cnx->state = TCP_STATE_CLOSED;
        break;
    case TCP_STATE_SYN_SENT:
    case TCP_STATE_SYN_RECEIVED: // Somebody is waiting for the handshake
        tcp_abort(cnx, 0);
        break;
    default:
        if (cnx->packets.count_ > 0) // Some data are lost, the other side must know it
            tcp_abort(cnx, 0);
        else if (cnx->state == TCP_STATE_ESTABLISHED || cnx->state == TCP_STATE_CLOSE_WAIT)
            tcp_send_end(cnx);
        else if (cnx->state == TCP_STATE_FIN_WAIT_2) // After shutdown(), see tcp_handle_closed()
            cnx->linger = TCP_LINGER;
        break;
    }
    bool closed = cnx->state == TCP_STATE_CLOSED;
    bool handshakes = cnx->pending > 0;
    cnd_broadcast(&cnx->cnd);
    mtx_unlock(&cnx->mtx);
    if (closed)
        tcp_unbind(sock);

    // Those which haven't finished their handshake
    if (handshakes) {
        ip4_master_t *master = ip4_readmaster(sock->stack);
        mtx_lock(&master->tcp_lock);
        for ll_each(&master->tcp_cnxs, client, tcp_connection_t, node) {
            mtx_lock(&client->mtx);
            bool found = client->model == sock;
            if (found && client->state != TCP_STATE_CLOSED)
                tcp_abort(client, 0);
            mtx_unlock(&client->mtx);
            if (found)
                tcp_unbind(client->sock);
        }
        mtx_unlock(&master->tcp_lock);
    }

    // Those nobody has accepted
    while ((client = ll_take(&backlog, tcp_connection_t, bnode)) != NULL) {
        socket_t *other = client->sock;
        mtx_lock(&client->mtx);
        client->orphan = true;
        if (client->state != TCP_STATE_CLOSED)
            tcp_abort(client, 0);
        mtx_unlock(&client->mtx);
        tcp_unbind(other);
        net_socket_release(other);
    }
    return 0;
}

/* Fill-out the prototype structure for TCP */
void tcp_proto(nproto_t *proto)
{
    proto->addrlen = 6;
    proto->name = "tcp/ipv4";
    proto->socket = tcp_socket_create;
    proto->bind = tcp_socket_bind;
    proto->connect = tcp_socket_connect;
    proto->listen = tcp_socket_listen;
    proto->next = tcp_socket_next;
    proto->send = tcp_socket_send;
    proto->recv = tcp_socket_recv;
    proto->shutdown = tcp_socket_shutdown;
    proto->close = tcp_socket_close;
    proto->release = tcp_socket_release;
    proto->clear = tcp_clear;
    proto->tick = tcp_tick;
}

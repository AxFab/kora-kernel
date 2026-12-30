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
#include <kernel/bus/pci.h>
#include <kernel/arch.h>
#include <kernel/tasks.h>
#include <kernel/irq.h>
#include <kernel/mods.h>
#include <kernel/syscalls.h>
#include <kora/mcrs.h>
#include <string.h>
#include "e1000_hw.h"

#define INTEL_VENDOR  0x8086
#define ETERNET_CLASS  0x020000

#define NUM_RX_DESC 32
#define NUM_TX_DESC 32
#define E1000_MAX_LENGTH 2048 // Size of the buffers, see REG_RCTL

// Bits of the registers
#define CTRL_LRST (1 << 3) // Link reset
#define CTRL_ASDE (1 << 5) // Auto-speed detection
#define CTRL_SLU (1 << 6) // Set link up
#define CTRL_ILOS (1 << 7) // Invert loss-of-signal
#define CTRL_RST (1 << 26) // Reset
#define CTRL_VME (1 << 30) // VLAN
#define CTRL_PHY_RST (1 << 31)
#define STATUS_LU (1 << 1) // Link up
#define RAH_AV (1 << 31) // Address valid

#define DESC_DONE (1 << 0) // The device doesn't use this one anymore
#define DESC_EOP (1 << 1) // End of packet

PACK(struct rx_desc {
    volatile uint64_t addr;
    volatile uint16_t length;
    volatile uint16_t checksum;
    volatile uint8_t  status;
    volatile uint8_t  errors;
    volatile uint16_t special;
});

PACK(struct tx_desc {
    volatile uint64_t addr;
    volatile uint16_t length;
    volatile uint8_t  cso;
    volatile uint8_t  cmd;
    volatile uint8_t  status;
    volatile uint8_t  css;
    volatile uint16_t special;
});

typedef struct e1000_device {
    ifnet_t *dev;
    struct PCI_device *pci;
    char *name;

    // The interrupts give their causes to the task, which handles the packets
    atomic_int causes;
    atomic_int rx_wake;
    atomic_int tx_wake;

    size_t rx_phys;
    unsigned rx_index; // The next one to be filled by the device
    uint8_t *rx_virt[NUM_RX_DESC];
    struct rx_desc *rx_base;

    mtx_t tx_lock;
    size_t tx_phys;
    unsigned tx_index; // The next one we can fill
    uint8_t *tx_virt[NUM_TX_DESC];
    struct tx_desc *tx_base;
} e1000_device_t;

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Check we can fill a descriptor. One is always kept free, or a full ring would
 * look like an empty one. As they are used in order, checking the last is enough. */
static bool e1000_tx_ready(e1000_device_t *ifnet)
{
    struct tx_desc *last = &ifnet->tx_base[(ifnet->tx_index + 1) % NUM_TX_DESC];
    return last->cmd == 0 || (last->status & DESC_DONE) != 0;
}

int e1000_send(ifnet_t *net, skb_t *skb)
{
    e1000_device_t *ifnet = net->drv_data;
    if (skb->length > E1000_MAX_LENGTH || (net->flags & NET_CONNECTED) == 0)
        return -1;

    mtx_lock(&ifnet->tx_lock);
    xtime_t end = xtime_read(XTIME_CLOCK) + SEC_TO_USEC(1);
    for (;;) {
        int seq = ifnet->tx_wake;
        if (e1000_tx_ready(ifnet))
            break;
        xtime_t left = end - xtime_read(XTIME_CLOCK);
        if (left <= 0 || left > SEC_TO_USEC(1)) {
            mtx_unlock(&ifnet->tx_lock);
            return -1; // The device is stuck
        }
        futex_wait((int *)&ifnet->tx_wake, seq, left, 0);
    }

    struct tx_desc *desc = &ifnet->tx_base[ifnet->tx_index];
    memcpy(ifnet->tx_virt[ifnet->tx_index], skb->buf, skb->length);
    desc->length = skb->length;
    desc->status = 0;
    desc->cmd = CMD_EOP | CMD_IFCS | CMD_RS;
    ifnet->tx_index = (ifnet->tx_index + 1) % NUM_TX_DESC;
    PCI_wr32(ifnet->pci, 0, REG_TDT, ifnet->tx_index);
    mtx_unlock(&ifnet->tx_lock);
    return 0;
}

/* Push all received packets to the network stack */
static void e1000_recv(e1000_device_t *ifnet)
{
    for (;;) {
        struct rx_desc *desc = &ifnet->rx_base[ifnet->rx_index];
        if ((desc->status & DESC_DONE) == 0)
            break;

        // Without EOP, that's a part of something too big for us
        if ((desc->errors & 0x97) || (desc->status & DESC_EOP) == 0 || desc->length > E1000_MAX_LENGTH)
            ifnet->dev->rx_dropped++;
        else
            net_skb_recv(ifnet->dev, ifnet->rx_virt[ifnet->rx_index], desc->length);

        // Give it back to the device
        desc->status = 0;
        PCI_wr32(ifnet->pci, 0, REG_RDT, ifnet->rx_index);
        ifnet->rx_index = (ifnet->rx_index + 1) % NUM_RX_DESC;
    }
}

/* Look if a cable is connected, and tell the network stack about it */
static void e1000_check_link(e1000_device_t *ifnet)
{
    static const char *speeds[] = { "10Mb/s", "100Mb/s", "1Gb/s", "1Gb/s" };
    ifnet_t *net = ifnet->dev;
    uint32_t status = PCI_rd32(ifnet->pci, 0, REG_STATUS);
    bool up = (status & STATUS_LU) != 0;
    if (up == ((net->flags & NET_CONNECTED) != 0))
        return;
    if (up)
        net->flags |= NET_CONNECTED;
    else
        net->flags &= ~NET_CONNECTED;
    kprintf(-1, "[e1000] %s, Link is %s, Speed: %s\n", ifnet->name, up ? "up" : "down", speeds[(status >> 6) & 3]);
    net_event(net, up ? NET_EV_LINK : NET_EV_UNLINK, 0);
}

static void e1000_task(e1000_device_t *ifnet)
{
    e1000_check_link(ifnet);
    for (;;) {
        int seq = ifnet->rx_wake;
        int causes = atomic_xchg(&ifnet->causes, 0);
        if (causes & ICR_LSC)
            e1000_check_link(ifnet);
        if (causes & ICR_RXO)
            ifnet->dev->rx_dropped++;
        e1000_recv(ifnet);
        futex_wait((int *)&ifnet->rx_wake, seq, -1, 0);
    }
}

/* We can't handle the packets here, that requires to allocate and to lock */
static int e1000_irq_handler(e1000_device_t *ifnet)
{
    // Reading the register acknowledges the interrupt
    uint32_t causes = PCI_rd32(ifnet->pci, 0, REG_ICR);
    if (causes == 0)
        return -1;

    if (causes & (ICR_TXDW | ICR_TXQE)) {
        atomic_inc(&ifnet->tx_wake);
        futex_wake((int *)&ifnet->tx_wake, 1, 0);
    }
    if (causes & (ICR_LSC | ICR_RXO | ICR_RXT0 | ICR_RXDMT0)) {
        int prev = ifnet->causes;
        while (atomic_cmpxchg(&ifnet->causes, prev, prev | causes) != prev)
            prev = ifnet->causes;
        atomic_inc(&ifnet->rx_wake);
        futex_wake((int *)&ifnet->rx_wake, 1, 0);
    }
    return 0;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

/* Read a word of the EEPROM, returns -1 without EEPROM */
static int e1000_read_eeprom(struct PCI_device *pci, int address)
{
    PCI_wr32(pci, 0, REG_EERD, 1 | (address << 8));
    for (int i = 0; i < 1000; ++i) {
        uint32_t value = PCI_rd32(pci, 0, REG_EERD);
        if (value & 0x10)
            return value >> 16;
    }
    return -1;
}

static int e1000_read_mac(struct PCI_device *pci, uint8_t *mac)
{
    int i;
    for (i = 0; i < 3; ++i) {
        int value = e1000_read_eeprom(pci, i);
        if (value < 0)
            break;
        mac[i * 2 + 0] = value & 0xFF;
        mac[i * 2 + 1] = value >> 8;
    }
    if (i == 3)
        return 0;

    // Without EEPROM, the device might know it already
    uint32_t low = PCI_rd32(pci, 0, REG_RA);
    uint32_t high = PCI_rd32(pci, 0, REG_RA + 4);
    if (low == 0)
        return -1;
    memcpy(mac, &low, 4);
    memcpy(&mac[4], &high, 2);
    return 0;
}

/* Reset the device, it doesn't send any interrupt after this */
static void e1000_reset(struct PCI_device *pci)
{
    PCI_wr32(pci, 0, REG_IMC, ~0);
    PCI_wr32(pci, 0, REG_RCTL, 0);
    PCI_wr32(pci, 0, REG_TCTL, 0);
    PCI_rd32(pci, 0, REG_STATUS); // Flush
    sleep_timer(MSEC_TO_USEC(10));
    PCI_wr32(pci, 0, REG_CTRL, PCI_rd32(pci, 0, REG_CTRL) | CTRL_RST);
    sleep_timer(MSEC_TO_USEC(20)); // The device also reads its EEPROM
    PCI_wr32(pci, 0, REG_IMC, ~0);
    PCI_rd32(pci, 0, REG_ICR);
}

/* Allocate the descriptors and their buffers */
static void e1000_alloc_rings(e1000_device_t *ifnet)
{
    ifnet->rx_base = kmap(PAGE_SIZE, NULL, 0, VM_RW | VM_RESOLVE);
    ifnet->rx_phys = mmu_read((size_t)ifnet->rx_base);
    uint8_t *map = kmap(PAGE_SIZE * NUM_RX_DESC, NULL, 0, VM_RW | VM_RESOLVE);
    memset(ifnet->rx_base, 0, PAGE_SIZE);
    for (int i = 0; i < NUM_RX_DESC; ++i) {
        ifnet->rx_virt[i] = &map[PAGE_SIZE * i];
        ifnet->rx_base[i].addr = mmu_read((size_t)ifnet->rx_virt[i]);
    }

    ifnet->tx_base = kmap(PAGE_SIZE, NULL, 0, VM_RW | VM_RESOLVE);
    ifnet->tx_phys = mmu_read((size_t)ifnet->tx_base);
    map = kmap(PAGE_SIZE * NUM_TX_DESC, NULL, 0, VM_RW | VM_RESOLVE);
    memset(ifnet->tx_base, 0, PAGE_SIZE);
    for (int i = 0; i < NUM_TX_DESC; ++i) {
        ifnet->tx_virt[i] = &map[PAGE_SIZE * i];
        ifnet->tx_base[i].addr = mmu_read((size_t)ifnet->tx_virt[i]);
    }
}

/* Configure and start the device, after a reset */
static void e1000_init_hw(e1000_device_t *ifnet)
{
    struct PCI_device *pci = ifnet->pci;
    uint8_t *mac = ifnet->dev->hwaddr;

    uint32_t ctrl = PCI_rd32(pci, 0, REG_CTRL);
    ctrl |= CTRL_ASDE | CTRL_SLU;
    ctrl &= ~(CTRL_LRST | CTRL_ILOS | CTRL_VME | CTRL_PHY_RST);
    PCI_wr32(pci, 0, REG_CTRL, ctrl);

    /* Disables flow control */
    PCI_wr32(pci, 0, REG_FCAL, 0);
    PCI_wr32(pci, 0, REG_FCAH, 0);
    PCI_wr32(pci, 0, REG_FCT, 0);
    PCI_wr32(pci, 0, REG_FCTTV, 0);

    /* Only our address, and no multicast */
    PCI_wr32(pci, 0, REG_RA, mac[0] | (mac[1] << 8) | (mac[2] << 16) | ((uint32_t)mac[3] << 24));
    PCI_wr32(pci, 0, REG_RA + 4, mac[4] | (mac[5] << 8) | RAH_AV);
    for (int i = 0; i < 0x80; i++)
        PCI_wr32(pci, 0, REG_MTA + i * 4, 0);

    // Descriptors must be aligned on 16 bytes, and the length on 128 bytes! Min is 8 descriptors!
    // All of them are given to the device, but the one of the tail.
    PCI_wr32(pci, 0, REG_RDBAL, ifnet->rx_phys);
    PCI_wr32(pci, 0, REG_RDBAH, 0);
    PCI_wr32(pci, 0, REG_RDLEN, NUM_RX_DESC * sizeof(struct rx_desc));
    PCI_wr32(pci, 0, REG_RDH, 0);
    PCI_wr32(pci, 0, REG_RDT, NUM_RX_DESC - 1);
    PCI_wr32(pci, 0, REG_RCTL, RCTL_EN | RCTL_BAM | RCTL_SECRC | RCTL_BSIZE_2048);

    PCI_wr32(pci, 0, REG_TDBAL, ifnet->tx_phys);
    PCI_wr32(pci, 0, REG_TDBAH, 0);
    PCI_wr32(pci, 0, REG_TDLEN, NUM_TX_DESC * sizeof(struct tx_desc));
    PCI_wr32(pci, 0, REG_TDH, 0);
    PCI_wr32(pci, 0, REG_TDT, 0);
    PCI_wr32(pci, 0, REG_TIPG, 0x0060200A); // Values of the manual
    PCI_wr32(pci, 0, REG_TCTL, TCTL_EN | TCTL_PSP | (15 << TCTL_CT_SHIFT) | (64 << TCTL_COLD_SHIFT));

    PCI_wr32(pci, 0, REG_RDTR, 0); // No delay for rx
    PCI_wr32(pci, 0, REG_ITR, 500); // But no more than 8000 interrupts per second

    // Enable Interrupt
    PCI_wr32(pci, 0, REG_IMS, ICR_TXDW | ICR_LSC | ICR_RXDMT0 | ICR_RXO | ICR_RXT0);
    PCI_rd32(pci, 0, REG_STATUS); // Flush
}

net_ops_t e1000_ops = {
    .send = e1000_send,
};

static int e1000_startup(struct PCI_device *pci, const char *name)
{
    if (!(pci->bar[0].base & 1)) {
        pci->bar[0].mmio = (uint32_t)kmap(pci->bar[0].size, NULL, pci->bar[0].base & ~15, VM_RW | VMA_PHYS | VM_UNCACHABLE);
        kprintf(KL_DBG, "%s MMIO mapped at %x\n", name, pci->bar[0].mmio);
    }

    /* PCI Init command: ports, memory and access to the memory by the device */
    uint16_t cmd = PCI_cfg_rd16(pci, PCI_COMMAND);
    PCI_cfg_wr32(pci, PCI_COMMAND, cmd | (1 << 2) | (1 << 1) | (1 << 0));
    e1000_reset(pci);

    /* Find MAC address */
    uint8_t hwaddr[6];
    if (e1000_read_mac(pci, hwaddr) != 0) {
        kprintf(-1, "[e1000] No address found for %s\n", name);
        return -1;
    }

    e1000_device_t *ifnet = kalloc(sizeof(e1000_device_t));
    ifnet->pci = pci;
    ifnet->name = strdup(name);
    mtx_init(&ifnet->tx_lock, mtx_plain);

    ifnet_t *net = net_device(net_stack(), NET_AF_ETH, hwaddr, &e1000_ops, ifnet);
    if (net == NULL) {
        kprintf(-1, "[e1000] Error creating ethernet device: %s\n", name);
        kfree(ifnet->name);
        kfree(ifnet);
        return -1;
    }

    net->mtu = 1500; // TODO - Support for jumbo frames
    ifnet->dev = net;
    e1000_alloc_rings(ifnet);
    irq_register(pci->irq, (irq_handler_t)e1000_irq_handler, ifnet);
    e1000_init_hw(ifnet);

    char tmp[32];
    snprintf(tmp, 32, "e1000.eth%d", net->idx);
    task_start(tmp, e1000_task, ifnet);
    return 0;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

struct e1000_id {
    uint16_t id;
    const char *name;
};


struct e1000_id __e1000_ids[] = {
    { .id = E1000_DEV_ID_82542, .name = "E1000 82542" },
    { .id = E1000_DEV_ID_82543GC_FIBER, .name = "T Server (82543GC-fiber)" },
    { .id = E1000_DEV_ID_82543GC_COPPER, .name = "T Server (82543GC-copper)" },
    { .id = E1000_DEV_ID_82544EI_COPPER, .name = "E1000 82544EI COPPER" },
    { .id = E1000_DEV_ID_82544EI_FIBER, .name = "E1000 82544EI FIBER" },
    { .id = E1000_DEV_ID_82544GC_COPPER, .name = "E1000 82544GC COPPER" },
    { .id = E1000_DEV_ID_82544GC_LOM, .name = "E1000 82544GC LOM" },
    { .id = E1000_DEV_ID_82540EM, .name = "MT Desktop (82540EM)" },
    { .id = E1000_DEV_ID_82540EM_LOM, .name = "E1000 82540EM LOM" },
    { .id = E1000_DEV_ID_82540EP_LOM, .name = "E1000 82540EP LOM" },
    { .id = E1000_DEV_ID_82540EP, .name = "E1000 82540EP" },
    { .id = E1000_DEV_ID_82540EP_LP, .name = "E1000 82540EP LP" },
    { .id = E1000_DEV_ID_82545EM_COPPER, .name = "E1000 82545EM COPPER" },
    { .id = E1000_DEV_ID_82545EM_FIBER, .name = "E1000 82545EM FIBER" },
    { .id = E1000_DEV_ID_82545GM_COPPER, .name = "E1000 82545GM COPPER" },
    { .id = E1000_DEV_ID_82545GM_FIBER, .name = "E1000 82545GM FIBER" },
    { .id = E1000_DEV_ID_82545GM_SERDES, .name = "E1000 82545GM SERDES" },
    { .id = E1000_DEV_ID_82546EB_COPPER, .name = "E1000 82546EB COPPER" },
    { .id = E1000_DEV_ID_82546EB_FIBER, .name = "E1000 82546EB FIBER" },
    { .id = E1000_DEV_ID_82546EB_QUAD_COPPER, .name = "E1000 82546EB QUAD COPPER" },
    { .id = E1000_DEV_ID_82541EI, .name = "E1000 82541EI" },
    { .id = E1000_DEV_ID_82541EI_MOBILE, .name = "E1000 82541EI MOBILE" },
    { .id = E1000_DEV_ID_82541ER_LOM, .name = "E1000 82541ER LOM" },
    { .id = E1000_DEV_ID_82541ER, .name = "E1000 82541ER" },
    { .id = E1000_DEV_ID_82547GI, .name = "E1000 82547GI" },
    { .id = E1000_DEV_ID_82541GI, .name = "E1000 82541GI" },
    { .id = E1000_DEV_ID_82541GI_MOBILE, .name = "E1000 82541GI MOBILE" },
    { .id = E1000_DEV_ID_82541GI_LF, .name = "E1000 82541GI LF" },
    { .id = E1000_DEV_ID_82546GB_COPPER, .name = "E1000 82546GB COPPER" },
    { .id = E1000_DEV_ID_82546GB_FIBER, .name = "E1000 82546GB FIBER" },
    { .id = E1000_DEV_ID_82546GB_SERDES, .name = "E1000 82546GB SERDES" },
    { .id = E1000_DEV_ID_82546GB_PCIE, .name = "E1000 82546GB PCIE" },
    { .id = E1000_DEV_ID_82546GB_QUAD_COPPER, .name = "E1000 82546GB QUAD COPPER" },
    { .id = E1000_DEV_ID_82547EI, .name = "E1000 82547EI" },
    { .id = E1000_DEV_ID_82547EI_MOBILE, .name = "E1000 82547EI MOBILE" },
    { .id = E1000_DEV_ID_82546GB_QUAD_COPPER_KSP3, .name = "E1000 82546GB QUAD COPPER KSP3" },
    { .id = E1000_DEV_ID_INTEL_CE4100_GBE, .name = "E1000 INTEL CE4100 GBE" },
};


int e1000_match_pci_device(uint16_t vendor, uint32_t class, uint16_t device)
{
    unsigned i;
    if (vendor != INTEL_VENDOR || class != ETERNET_CLASS)
        return -1;
    for (i = 0; i < sizeof(__e1000_ids) / sizeof(struct e1000_id); ++i) {
        if (__e1000_ids[i].id == device)
            return i;
    }

    return -1;
}

void e1000_setup()
{
    int i;
    char name[64];
    struct PCI_device *pci;
    while ((pci = pci_search(e1000_match_pci_device, &i)) != NULL) {
        snprintf(name, sizeof(name), "Intel PRO/1000 %s", __e1000_ids[i].name);
        kprintf(-1, "Found %s (PCI.%02d.%02d)\n", name, pci->bus, pci->slot);
        e1000_startup(pci, name);
    }
}

// The card writes on our memory, and its task never stops
EXPORT_MODULE(e1000, e1000_setup, NULL);

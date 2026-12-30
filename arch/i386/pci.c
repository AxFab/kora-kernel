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
#include <kernel/stdc.h>
#include <kernel/arch.h>
#include <kernel/bus/pci.h>
#include <kora/splock.h>
#include <kernel/mods.h>


#define PCI_IO_CFG_ADDRESS 0xCF8
#define PCI_IO_CFG_DATA 0xCFC

#define PCI_OFF_VENDOR_ID 0x00 // 16bits
#define PCI_OFF_DEVICE_ID 0x02 // 16bits
#define PCI_OFF_COMMAND 0x04 // 16bits
#define PCI_OFF_STATUS 0x06 // 16bits
#define PCI_OFF_CLASS 0x08 // 32bits
#define PCI_OFF_CACHE_LINE_SIZE 0x0c // 8bits
#define PCI_OFF_LATENCY_TIMER 0x0d // 8bits
#define PCI_OFF_HEADER_TYPE 0x0e // 8bits
#define PCI_OFF_BIST 0x0f // 8bits
#define PCI_OFF_BAR0 0x10 // 32bits
#define PCI_OFF_BAR1 0x14 // 32bits
#define PCI_OFF_BAR2 0x18 // 32bits
#define PCI_OFF_SECONDARY_BUS 0x19 // 8bits, only for the bridges
#define PCI_OFF_BAR3 0x1C // 32bits
#define PCI_OFF_BAR4 0x20 // 32bits
#define PCI_OFF_BAR5 0x24 // 32bits
#define PCI_OFF_INTERRUPT_LINE 0x3C



/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

static uint32_t __pci_address(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset)
{
    uint32_t address = 0;

    /* Create configuration address */
    address |= (uint32_t)bus << 16;
    address |= (uint32_t)(slot & 0x1f) << 11;
    address |= (uint32_t)(func & 0x7) << 8;
    address |= (uint32_t)(offset & 0xfc);
    address |= 0x80000000;
    return address;
}

/* The address and the data are two ports, nobody can use them between both */
static splock_t pci_cfg_lock = INIT_SPLOCK;

/* Read 32 bits from the PCI configuration */
uint32_t pci_config_read32(uint8_t bus, uint8_t slot, uint8_t func,
                           uint8_t offset)
{
    splock_lock(&pci_cfg_lock);
    outl(PCI_IO_CFG_ADDRESS, __pci_address(bus, slot, func, offset));
    uint32_t value = inl(PCI_IO_CFG_DATA);
    splock_unlock(&pci_cfg_lock);
    return value;
}

/* Read 8 bits from the PCI configuration */
uint8_t pci_config_read8(uint8_t bus, uint8_t slot, uint8_t func,
                         uint8_t offset)
{
    return (pci_config_read32(bus, slot, func, offset) >> ((offset & 3) * 8)) & 0xff;
}

/* Read 16 bits from the PCI configuration */
uint16_t pci_config_read16(uint8_t bus, uint8_t slot, uint8_t func,
                           uint8_t offset)
{
    return (pci_config_read32(bus, slot, func, offset) >> ((offset & 2) * 8)) & 0xffff;
}

/* Write 32 bits from the PCI configuration */
void pci_config_write32(uint8_t bus, uint8_t slot, uint8_t func,
                        uint8_t offset, uint32_t value)
{
    splock_lock(&pci_cfg_lock);
    outl(PCI_IO_CFG_ADDRESS, __pci_address(bus, slot, func, offset));
    outl(PCI_IO_CFG_DATA, value);
    splock_unlock(&pci_cfg_lock);
}


static const char *pci_vendor_name(uint32_t vendor_id)
{
    switch (vendor_id) {
    case 0x04B3:
        return "IBM";
    case 0x8086:
        return "Intel corporation";
    case 0x1022:
        return "Intel corporation";
    case 0x80ee:
        return "InnoTek";
    case 0x05ac:
        return "Apple Inc.";
    case 0x106b:
        return "Apple Inc.";
    }
    return NULL;
}

static const char *pci_class_name(uint32_t class_id)
{
    switch (class_id >> 8) {
    case 0x0101:
        return "IDE Controller";
    case 0x0206:
        return "PICMG 2.14 Multi Computing";
    case 0x0608:
        return "RACEway Bridge";
    case 0x0E00:
        return "I20 Architecture";
    }
    switch (class_id) {
    case 0x010000:
        return "SCSI Bus Controller";
    case 0x010200:
        return "Floppy Disk Controller";
    case 0x010300:
        return "IPI Bus Controller";
    case 0x010400:
        return "RAID Controller";
    case 0x010520:
        return "ATA Controller (Single DMA)";
    case 0x010530:
        return "ATA Controller (Chained DMA)";
    case 0x020000:
        return "Ethernet Controller";
    case 0x020100:
        return "Token Ring Controller";
    case 0x030000:
        return "VGA-Compatible Controller";
    case 0x040000:
        return "Video Device";
    case 0x040100:
        return "Audio Device";
    case 0x060000:
        return "Host bridge";
    case 0x060100:
        return "ISA bridge";
    case 0x060200:
        return "EISA bridge";
    case 0x060300:
        return "MCA bridge";
    case 0x060400:
        return "PCI-to-PCI bridge";
    case 0x068000:
        return "Bridge Device";
    case 0x088000:
        return "System Peripheral";
    case 0x0C0300:
        return "USB (Universal Host)";
    case 0x0C0310:
        return "USB (Open Host)";
    case 0x0C0320:
        return "USB2 (Intel Enhanced Host)";
    case 0x0C0330:
        return "USB3 XHCI";
    }
    return NULL;
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

#define PCI_DEVICES_MAX 128
#define PCI_BUS_MAX 256

struct PCI_device device_stack[PCI_DEVICES_MAX];
splock_t pci_lock;
int dev_sp = 0;

/* Buses to look at, each one only once: a wrong bridge can't make a loop */
static uint8_t pci_buses[PCI_BUS_MAX / 8];

/* Read what a device needs: its IO ports or the size of its memory */
static void pci_read_bars(struct PCI_device *dev, int count)
{
    uint8_t bus = dev->bus, slot = dev->slot, func = dev->func;
    // The device must not answer at the temporary addresses. On the same register
    // as the command, writing zeros on the status doesn't change it.
    uint32_t command = pci_config_read32(bus, slot, func, PCI_OFF_COMMAND) & 0xffff;
    pci_config_write32(bus, slot, func, PCI_OFF_COMMAND, command & ~3);

    for (int i = 0; i < count; ++i) {
        int add = PCI_OFF_BAR0 + i * 4;
        uint32_t bar = pci_config_read32(bus, slot, func, add);
        pci_config_write32(bus, slot, func, add, 0xFFFFFFFF);
        uint32_t mask = pci_config_read32(bus, slot, func, add);
        pci_config_write32(bus, slot, func, add, bar);

        dev->bar[i].base = bar;
        dev->bar[i].size = 0;
        if (mask == 0)
            continue;
        if (bar & 1) {
            dev->bar[i].size = (~(mask & ~3) + 1) & 0xffff;
            kprintf(KL_MSG, "    IO region #%d: %x..%x\n", i, bar & ~3, (bar & ~3) + dev->bar[i].size);
            continue;
        }

        dev->bar[i].size = ~(mask & ~15) + 1;
        kprintf(KL_MSG, "    MMIO %sregion #%d: %08x..%08x\n", bar & 8 ? "PREFETCH " : "", i,
                bar & ~15, (bar & ~15) + dev->bar[i].size);
        if ((bar & 6) == 4 && i + 1 < count) {
            // The next one is only the high part of the address
            uint32_t high = pci_config_read32(bus, slot, func, add + 4);
            ++i;
            dev->bar[i].base = high;
            dev->bar[i].size = 0;
            if (high != 0) {
                kprintf(KL_ERR, "PCI: memory after 4 Gb is not supported\n");
                dev->bar[i - 1].size = 0;
            }
        }
    }
    pci_config_write32(bus, slot, func, PCI_OFF_COMMAND, command);
}

static void pci_device(uint8_t bus, uint8_t slot, uint8_t func, uint16_t vendor_id)
{
    uint8_t head = pci_config_read8(bus, slot, func, PCI_OFF_HEADER_TYPE) & 0x7f;
    if (head == 1) {
        uint8_t next = pci_config_read8(bus, slot, func, PCI_OFF_SECONDARY_BUS);
        pci_buses[next / 8] |= 1 << (next % 8);
    }

    if (dev_sp >= PCI_DEVICES_MAX) {
        kprintf(KL_ERR, "PCI: too many devices, PCI.%02x.%02x.%x is ignored\n", bus, slot, func);
        return;
    }

    /* We found a new PCI device */
    struct PCI_device *dev = &device_stack[dev_sp++];
    dev->bus = bus;
    dev->slot = slot;
    dev->func = func;
    dev->irq = pci_config_read8(bus, slot, func, PCI_OFF_INTERRUPT_LINE);
    if (dev->irq == 0xff)
        dev->irq = 0; // Not connected
    dev->busy = 0;
    dev->vendor_id = vendor_id;
    dev->class_id = pci_config_read32(bus, slot, func, PCI_OFF_CLASS) >> 8;
    dev->device_id = pci_config_read16(bus, slot, func, PCI_OFF_DEVICE_ID);
    mtx_init(&dev->mtx, mtx_plain);

    const char *vendor_name = pci_vendor_name(vendor_id);
    const char *class_name = pci_class_name(dev->class_id);

    kprintf(KL_MSG, "PCI.%02x.%02x.%x ", bus, slot, func);
    if (vendor_name != NULL)
        kprintf(KL_MSG, " - %s", vendor_name);
    if (class_name != NULL)
        kprintf(KL_MSG, " - %s", class_name);
    kprintf(KL_MSG, " (%04x.%05x.%04x) ", vendor_id, dev->class_id, dev->device_id);
    if (dev->irq != 0)
        kprintf(KL_MSG, " IRQ%d", dev->irq);
    kprintf(KL_MSG, "\n");

    if (head == 0) // The addresses of the bridges are used by the devices behind
        pci_read_bars(dev, PCI_BARS);
}

static void pci_check_slot(uint8_t bus, uint8_t slot)
{
    uint16_t vendor_id = pci_config_read16(bus, slot, 0, PCI_OFF_VENDOR_ID);
    if (vendor_id == 0xffff)
        return;

    uint8_t head = pci_config_read8(bus, slot, 0, PCI_OFF_HEADER_TYPE);
    pci_device(bus, slot, 0, vendor_id);
    for (uint8_t func = 1; func < 8 && (head & 0x80) != 0; func++) {
        vendor_id = pci_config_read16(bus, slot, func, PCI_OFF_VENDOR_ID);
        if (vendor_id != 0xffff)
            pci_device(bus, slot, func, vendor_id);
    }
}

/* -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-= */

void pci_setup()
{
    splock_lock(&pci_lock);
    pci_buses[0] = 1;
    // Each function of a host bridge gives a bus
    uint8_t head = pci_config_read8(0, 0, 0, PCI_OFF_HEADER_TYPE);
    for (uint8_t func = 1; func < 8 && (head & 0x80) != 0; func++) {
        if (pci_config_read16(0, 0, func, PCI_OFF_VENDOR_ID) != 0xffff
            && pci_config_read32(0, 0, func, PCI_OFF_CLASS) >> 8 == 0x060000)
            pci_buses[0] |= 1 << func;
    }

    // The buses behind a bridge always have a higher number
    for (int bus = 0; bus < PCI_BUS_MAX; ++bus) {
        if ((pci_buses[bus / 8] & (1 << (bus % 8))) == 0)
            continue;
        for (uint8_t slot = 0; slot < 32; slot++)
            pci_check_slot(bus, slot);
    }
    splock_unlock(&pci_lock);
}

struct PCI_device *pci_search(pci_matcher match, int *data)
{
    int i, m;
    splock_lock(&pci_lock);
    for (i = 0; i < dev_sp; ++i) {
        if (device_stack[i].busy != 0)
            continue;
        m = match(device_stack[i].vendor_id, device_stack[i].class_id,
                  device_stack[i].device_id);
        if (m >= 0) {
            if (data)
                *data = m;
            device_stack[i].busy = 1;
            splock_unlock(&pci_lock);
            return &device_stack[i];
        }
    }
    splock_unlock(&pci_lock);
    return NULL;
}

/* The driver doesn't use this device anymore, another one can find it */
void pci_release(struct PCI_device *dev)
{
    splock_lock(&pci_lock);
    dev->busy = 0;
    splock_unlock(&pci_lock);
}

EXPORT_SYMBOL(pci_config_read8, 0);
EXPORT_SYMBOL(pci_config_read16, 0);
EXPORT_SYMBOL(pci_config_read32, 0);
EXPORT_SYMBOL(pci_config_write32, 0);
EXPORT_SYMBOL(pci_search, 0);
EXPORT_SYMBOL(pci_release, 0);

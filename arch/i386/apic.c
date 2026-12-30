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
#include <kernel/core.h>
#include <kernel/memory.h>
#include "power.h"

#define APIC_ID  (0x20 / 4) // Local APIC ID
#define APIC_VERS  (0x30 / 4) // Local APIC Version
#define APIC_TPR  (0x80 / 4) // Task Priority Register
#define APIC_APR  (0x90 / 4) // Arbitration Priority Register
#define APIC_PPR  (0xA0 / 4) // Processor Priority Register
#define APIC_EOI  (0xB0 / 4) // EOI Register
#define APIC_RRD  (0xC0 / 4) // Remote Read Register
#define APIC_LDR  (0xD0 / 4) // Logical Destination Register
#define APIC_DFR  (0xE0 / 4) // Destination Format Register
#define APIC_SVR  (0xF0 / 4) // Spurious Interrupt Vector Register

#define APIC_ESR  (0x280 / 4) // Error Status Register
#define APIC_ICR_LOW  (0x300 / 4)
#define APIC_ICR_HIGH  (0x310 / 4)
#define APIC_LVT_TMR (0x320 / 4) // LVT Timer
#define APIC_LVT_PERF (0x320 / 4) // LVT Perf
#define APIC_LVT_LINT0 (0x320 / 4) // LVT Int 0
#define APIC_LVT_LINT1 (0x320 / 4) // LVT Int 1
#define APIC_LVT_ERR  (0x370 / 4) // LVT Error register
#define APIC_TM_INC (0x380 / 4) // Timer initial counter
#define APIC_TM_CUC (0x390 / 4) // Timer current counter
#define APIC_TM_DIV (0x3E0 / 4) // Timer divide

void x86_delay(int);

typedef struct acpi_head acpi_head_t;
typedef struct acpi_rsdp acpi_rsdp_t;
typedef struct acpi_rsdt acpi_rsdt_t;
typedef struct acpi_madt acpi_madt_t;
typedef struct acpi_gas acpi_gas_t;
typedef struct acpi_fadt acpi_fadt_t;

typedef struct madt_lapic madt_lapic_t;
typedef struct madt_ioapic madt_ioapic_t;
typedef struct madt_override madt_override_t;

typedef struct acpi_hpet acpi_hpet_t;

PACK(struct acpi_rsdp {
    char signature[8];
    uint8_t checksum;
    char oem[6];
    uint8_t revision;
    uint32_t rsdt;
    uint32_t length;
    uint64_t xsdt;
});

PACK(struct acpi_head {
    char signature[4];
    uint32_t length;
    uint8_t revision;
    uint8_t checksum;
    char oem[6];
    char oem_tbl[8];
    uint32_t oem_rev;
    uint32_t creator_id;
    uint32_t creator_revision;
});

PACK(struct acpi_rsdt {
    acpi_head_t header;
    uint32_t tables[0];
});

PACK(struct acpi_madt {
    acpi_head_t header;
    uint32_t local_apic;
    uint32_t flags;
    uint8_t records[0];
});

PACK(struct acpi_gas {
    uint8_t address_space;
    uint8_t bit_width;
    uint8_t bit_offset;
    uint8_t access_size;
    uint64_t base;
});

PACK(struct acpi_fadt {
    acpi_head_t header;
    uint32_t firmware_ctrl;
    uint32_t dsdt;

    uint8_t reserved;
    uint8_t profile;
    uint16_t sci_irq;
    uint32_t smi_command_port;
    uint8_t acpi_enable;
    uint8_t acpi_disable;
    uint8_t s4bios_req;
    uint8_t pstate_ctrl;
    uint32_t pm1a_event_block;
    uint32_t pm1b_event_block;
    uint32_t pm1a_ctrl_block;
    uint32_t pm1b_ctrl_block;
    uint32_t pm2_ctrl_block;
    uint32_t pm_timer_block;
    uint32_t gpe0_block;
    uint32_t gpe1_block;
    uint8_t pm1_event_length;
    uint8_t pm1_ctrl_length;
    uint8_t pm2_ctrl_length;
    uint8_t pm_timer_length;
    uint8_t gpe0_length;
    uint8_t gpe1_length;
    uint8_t gpe1_base;
    uint8_t cstate_ctrl;
    uint16_t worst_c2_latency;
    uint16_t worst_c3_latency;
    uint16_t flush_size;
    uint16_t flush_stride;
    uint8_t duty_offset;
    uint8_t duty_width;

    uint8_t day_alarm;
    uint8_t month_alarm;
    uint8_t century;

    uint16_t boot_flags;
    uint8_t reserved2;
    uint32_t flags;

    acpi_gas_t reset_register;
    uint8_t reset_command;
    uint8_t reserved3[3];

    uint64_t x_firmware_ctrl;
    uint64_t x_dsdt;

    acpi_gas_t x_pm1a_event_block;
    acpi_gas_t x_pm1b_event_block;
    acpi_gas_t x_pm1a_ctrl_block;
    acpi_gas_t x_pm1b_ctrl_block;
    acpi_gas_t x_pm2_ctrl_block;
    acpi_gas_t x_pm_timer_block;
    acpi_gas_t x_gpe0_block;
    acpi_gas_t x_gpe1_block;
});

PACK(struct madt_lapic {
    uint8_t type;
    uint8_t size;
    uint8_t acpi_id;
    uint8_t apic_id;
    uint32_t flags;
});

PACK(struct madt_ioapic {
    uint8_t type;
    uint8_t size;
    uint8_t apic_id;
    uint8_t reserved;
    uint32_t base;
    uint32_t gsi;
});

PACK(struct madt_override {
    uint8_t type;
    uint8_t size;
    uint8_t bus;
    uint8_t irq;
    uint32_t gsi;
    uint16_t flags;
});

PACK(struct acpi_hpet {
    acpi_head_t header;
    uint16_t cap;
    uint16_t vendor;
    acpi_gas_t base;
    uint8_t hpet_seq;
    uint16_t min_periodic_count;
    uint8_t page_protect;
});

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

/* ISA IRQ → GSI mapping table (identity by default; updated by MADT overrides) */
static uint8_t isa_gsi[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 };

/* Saved I/O APIC pointer and ID for reprogramming after override entries */
static uint8_t *ioapic_base = NULL;
static int      ioapic_apic_id = 0;
static int      ioapic_pins = 0;

/* Stacks used by the processors without any task */
size_t *cpu_kstacks;

/* The number of each processor for its APIC id, or 0xFF if it can't be used. The
 * ids are given by the hardware and can be anything, the first processor is 0. */
uint8_t cpu_ids[256];

#define CPU_MAX 16 // See SMP_MAX and CLOCK_CPUS

void x86_cpuid(int, int, int *);

static void cpu_register(sys_info_t *sysinfo, int apic_id)
{
    int no = cpu_ids[apic_id];
    cpu_info_t *cpu = &sysinfo->cpu_table[no];
    cpu->id = apic_id;
    cpu->arch = &sysinfo->cpu_table[0].arch[no];
    if (no == 0)
        cpu->stack = (void *)0x4000;
    else
        cpu->stack = kmap(PAGE_SIZE, NULL, 0, VMA_STACK | VM_RW | VM_RESOLVE);
    cpu_kstacks[no] = (size_t)cpu->stack + PAGE_SIZE - 16;
}

/* Prepare the table for the processors found on `cpu_ids` */
static void cpu_create_table(sys_info_t *sysinfo, int count)
{
    sysinfo->cpu_count = count;
    sysinfo->cpu_table = kalloc(count * sizeof(cpu_info_t));
    sysinfo->cpu_table->arch = kalloc(count * sizeof(x86_cpu_t));
    cpu_kstacks = kalloc(count * sizeof(size_t));
    for (int i = 0; i < 256; ++i) {
        if (cpu_ids[i] != 0xFF)
            cpu_register(sysinfo, i);
    }
}

/* The processor which runs this code is always the first one */
static void cpu_first(void)
{
    int res[4];
    x86_cpuid(1, 0, res);
    memset(cpu_ids, 0xFF, sizeof(cpu_ids));
    cpu_ids[(unsigned)res[1] >> 24] = 0;
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=


#define IOAPIC_ID  0x00
#define IOAPIC_VERSION  0x01
#define IOAPIC_ARBITRATION  0x02
#define IOAPIC_IRQ_TABLE  0x10

static uint32_t ioapic_read(int no, uint8_t *ioapic, uint32_t index)
{
    volatile uint32_t *select = (uint32_t *)ioapic;
    volatile uint32_t *data = (uint32_t *)(ioapic + 16);
    select[0] = index;
    return data[0];
}

static void ioapic_write(int no, uint8_t *ioapic, uint32_t index,
                         uint32_t value)
{
    volatile uint32_t *select = (uint32_t *)ioapic;
    volatile uint32_t *data = (uint32_t *)(ioapic + 16);
    select[0] = index;
    data[0] = value;
}

static void ioapic_write_irq(int no, uint8_t *ioapic, int irq, uint64_t flags)
{
    uint64_t value = (0x20 + irq) | flags;
    uint32_t reg = (irq << 1) + 0x10;
    ioapic_write(no, ioapic, reg, value & 0xffffffff);
    ioapic_write(no, ioapic, reg + 1, (value >> 32) & 0xffffffff);
}

static void ioapic_register(sys_info_t *sysinfo, madt_ioapic_t *info)
{
    uint8_t *ioapic = kmap(PAGE_SIZE, NULL, info->base, VM_RW | VMA_PHYS | VM_UNCACHABLE);

    int irq_count = (ioapic_read(info->apic_id, ioapic,
                                 IOAPIC_VERSION) >> 16) & 0xFF;

    kprintf(-1, " - ioapic: apic:%d, base:%x, GSIs:%d, IRQs %d\n",
            info->apic_id, info->base, info->gsi, irq_count);

    if (info->gsi != 0) {
        // There are only some vectors, for the legacy interruptions
        for (int i = 0; i <= irq_count; ++i)
            ioapic_write(info->apic_id, ioapic, IOAPIC_IRQ_TABLE + i * 2, 0x10000);
        kunmap(ioapic, PAGE_SIZE);
        return;
    }

    /* Save for later reprogramming by override entries */
    ioapic_base    = ioapic;
    ioapic_apic_id = info->apic_id;
    ioapic_pins = MIN(irq_count + 1, 32);

    int i;
    uint64_t flags;
    for (i = 0; i < ioapic_pins; ++i) {
        /* Edge-triggered, active-high, unmasked, physical destination CPU 0:
         * the clock counts the time only once. */
        flags = 0;
        ioapic_write_irq(info->apic_id, ioapic, i, flags);
    }

    // kunmap(ioapic, PAGE_SIZE);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

static void apic_override_register(sys_info_t *sysinfo, madt_override_t *info)
{
    kprintf(-1, " - override IRQ %d on bus %d, GSIs %d, %s %s.\n",
            info->irq, info->bus, info->gsi,
            (info->flags & 8) ? "level" : "edge",
            (info->flags & 2) ? "low" : "high");

    if (info->gsi >= (unsigned)ioapic_pins || info->irq >= 16)
        return;

    /* Store the ISA → GSI remapping so irq_gsi() can translate at runtime. */
    isa_gsi[info->irq] = (uint8_t)info->gsi;

    if (info->gsi == info->irq)
        return;

    /* Reprogram the GSI pin with the polarity/trigger declared in the MADT.
     *   MADT flags bits 1:0  — polarity  (0/1 = active-high, 3 = active-low)
     *   MADT flags bits 3:2  — trigger   (0/1 = edge,        3 = level)
     */
    uint64_t redir = 0;
    if (info->flags & 2)           redir |= (1ULL << 13); /* active-low */
    if ((info->flags >> 2) & 2)    redir |= (1ULL << 15); /* level-triggered */
    /* Physical destination CPU 0, fixed delivery, not masked */
    ioapic_write_irq(ioapic_apic_id, ioapic_base, (int)info->gsi, redir);

    /* Mask the original ISA pin to suppress stale/spurious interrupts there. */
    ioapic_write_irq(ioapic_apic_id, ioapic_base, (int)info->irq, 0x10000ULL);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=


static int acpi_checksum(acpi_head_t *header)
{
    uint8_t *ptr = (uint8_t *)header;
    uint8_t *end = ptr + header->length;
    uint8_t sum = 0;
    while (ptr < end)
        sum += *(ptr++);
    return sum;
}

/* The tables can be anywhere, their length is on their header */
static acpi_head_t *acpi_map(size_t phys)
{
    size_t offset = phys % PAGE_SIZE;
    if (phys < PAGE_SIZE)
        return NULL;
    size_t length = sizeof(acpi_head_t);
    for (;;) {
        size_t size = ALIGN_UP(offset + length, PAGE_SIZE);
        char *map = kmap(size, NULL, phys - offset, VM_RD | VMA_PHYS | VM_UNCACHABLE);
        acpi_head_t *head = (acpi_head_t *)(map + offset);
        if (length == head->length && acpi_checksum(head) == 0)
            return head;
        bool retry = length == sizeof(acpi_head_t) && head->length > length && head->length < _Mib_;
        length = head->length;
        kunmap(map, size);
        if (!retry)
            break;
    }
    kprintf(-1, "Invalid ACPI table at %p.\n", phys);
    return NULL;
}

static void acpi_fadt_setup(sys_info_t *sysinfo, acpi_fadt_t *fadt)
{
    kprintf(-1, "FADT Table at %p\n", fadt);
    if (fadt->header.length < offsetof(acpi_fadt_t, flags) + sizeof(uint32_t))
        return;

    power_info_t info;
    memset(&info, 0, sizeof(info));
    info.event[0] = fadt->pm1a_event_block;
    info.event[1] = fadt->pm1b_event_block;
    info.event_length = fadt->pm1_event_length;
    info.control[0] = fadt->pm1a_ctrl_block;
    info.control[1] = fadt->pm1b_ctrl_block;
    info.gpe[0] = fadt->gpe0_block;
    info.gpe[1] = fadt->gpe1_block;
    info.gpe_length[0] = fadt->gpe0_length;
    info.gpe_length[1] = fadt->gpe1_length;
    info.irq = fadt->sci_irq;
    info.smi_command = fadt->smi_command_port;
    info.acpi_enable = fadt->acpi_enable;
    // The first versions of the ACPI don't have this register
    if (fadt->header.length > offsetof(acpi_fadt_t, reset_command) && fadt->flags & (1 << 10)
        && fadt->reset_register.address_space == 1) {
        info.reset_port = fadt->reset_register.base;
        info.reset_value = fadt->reset_command;
    }

    acpi_head_t *dsdt = acpi_map(fadt->dsdt);
    power_setup(&info, dsdt, dsdt != NULL ? dsdt->length : 0);
    if (dsdt != NULL) {
        size_t offset = (size_t)dsdt % PAGE_SIZE;
        kunmap((char *)dsdt - offset, ALIGN_UP(offset + dsdt->length, PAGE_SIZE));
    }
}


static void acpi_madt_setup(sys_info_t *sysinfo, acpi_madt_t *madt)
{
    kprintf(-1, "MADT Table at %p\n", madt);
    // The address of the local APIC comes from the processor, see cpuid_setup()

    // First number the processors, then the interruptions controllers which must be
    // known before the changes of the lines
    int cpus = 1;
    for (int step = 0; step < 3; ++step) {
        uint8_t *ptr = madt->records;
        uint8_t *end = (uint8_t *)madt + madt->header.length;
        while (ptr + 2 <= end) {
            madt_lapic_t *lapic = (madt_lapic_t *)ptr;
            if (lapic->size < 2 || ptr + lapic->size > end) {
                kprintf(KL_ERR, "Invalid ACPI MADT entry.\n");
                break;
            }
            ptr += lapic->size;
            if (step == 0 && lapic->type == 0 && lapic->size >= sizeof(madt_lapic_t)) {
                kprintf(-1, " - lapic: acpi:%d apic:%d, flags %x\n",
                        lapic->acpi_id, lapic->apic_id, lapic->flags);
                if ((lapic->flags & 1) == 0 || cpu_ids[lapic->apic_id] != 0xFF)
                    continue; // Disabled, or the current one
                if (cpus < CPU_MAX)
                    cpu_ids[lapic->apic_id] = cpus++;
                else
                    kprintf(KL_ERR, "The processor %d can't be used\n", lapic->apic_id);
            } else if (step == 1 && lapic->type == 1 && lapic->size >= sizeof(madt_ioapic_t))
                ioapic_register(sysinfo, (madt_ioapic_t *)lapic);
            else if (step == 2 && lapic->type == 2 && lapic->size >= sizeof(madt_override_t))
                apic_override_register(sysinfo, (madt_override_t *)lapic);
        }
    }
    if (ioapic_base != NULL)
        cpu_create_table(sysinfo, cpus);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

static void acpi_hpet_setup(sys_info_t *sysinfo, acpi_hpet_t *hpet)
{
    kprintf(-1, "HPET Table at %p\n", hpet);
}

// -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=

/* Look for the first structure, which is aligned on 16 bytes */
static acpi_rsdp_t *acpi_search(size_t start, size_t end)
{
    for (char *ptr = (char *)start; ptr < (char *)end; ptr += 16) {
        if (memcmp(ptr, "RSD PTR ", 8) != 0)
            continue;
        uint8_t sum = 0;
        for (int i = 0; i < 20; ++i) // Size of the first version
            sum += ptr[i];
        if (sum == 0)
            return (acpi_rsdp_t *)ptr;
    }
    return NULL;
}

/* Initialize ACPI - Thermal monitor and clock ctrl */
void acpi_setup(sys_info_t *sysinfo)
{
    cpu_first();
    acpi_rsdp_t *rsdp = acpi_search(0xE0000, 0x100000);
    if (rsdp == NULL)
        rsdp = acpi_search(0x80000, 0xA0000);
    kprintf(-1, rsdp != NULL ? "Found ACPI at %p\n" : "Not found ACPI.\n", rsdp);
    sysinfo->arch->acpi = rsdp;
    acpi_rsdt_t *rsdt = rsdp != NULL ? (acpi_rsdt_t *)acpi_map(rsdp->rsdt) : NULL;

    // Browse table
    int n = rsdt != NULL ? (rsdt->header.length - sizeof(acpi_head_t)) / sizeof(uint32_t) : 0;
    for (int i = 0; i < n; ++i) {
        acpi_head_t *rstb = acpi_map(rsdt->tables[i]);
        if (rstb == NULL)
            continue;

        switch (*((uint32_t *)rstb)) {
        case 0x50434146: // FACP
            acpi_fadt_setup(sysinfo, (acpi_fadt_t *)rstb);
            break;
        case 0x43495041: // APIC
            if (sysinfo->cpu_table == NULL)
                acpi_madt_setup(sysinfo, (acpi_madt_t *)rstb);
            break;
        case 0x54455048: // HPET
            acpi_hpet_setup(sysinfo, (acpi_hpet_t *)rstb);
            break;
        default:
            kprintf(-1, "ACPI RSDT entry unknown '%08x'.\n", *((uint32_t *)rstb));
            break;
        }
    }

    // Without it there is only this processor, with the old interruptions controller
    if (sysinfo->cpu_table == NULL) {
        cpu_first();
        cpu_create_table(sysinfo, 1);
    }
}

volatile uint32_t *apic_ptr = NULL;
void ap_start(void);
void pic_mask_off(void);

/* Translate an ISA IRQ number to the GSI it was remapped to by the MADT.
 * Returns the ISA IRQ unchanged when no APIC / no override is present. */
int irq_gsi(int isa_irq)
{
    if (apic_ptr != NULL && (unsigned)isa_irq < 16)
        return (int)isa_gsi[isa_irq];
    return isa_irq;
}

void apic_setup(sys_info_t *sysinfo)
{
    if (sysinfo->arch->apic == 0 || ioapic_base == NULL)
        return;

    // Should always be 0xFEE00000
    kprintf(-1, "Local APIC at %x\n", sysinfo->arch->apic);
    apic_ptr = kmap(PAGE_SIZE, NULL, sysinfo->arch->apic, VM_RW | VMA_PHYS | VM_UNCACHABLE);

    /* Enable the local APIC: set software-enable bit (8) in the Spurious
     * Interrupt Vector Register, and use 0xFF as the spurious vector. */
    apic_ptr[APIC_SVR] = (apic_ptr[APIC_SVR] & ~0xFFU) | 0x100 | 0xFF;

    /* Note: pic_mask_off() is NOT called here because pic_setup() runs
     * after apic_setup() and would re-unmask the 8259.  The caller
     * (cpu_setup) calls pic_mask_off() after pic_setup() when APIC is on. */

    kprintf(-1, "Send INIT IPI to all APs\n");
    apic_ptr[APIC_ICR_LOW] = 0x0C4500;
    x86_delay(10000); // 10-millisecond delay loop.

    kprintf(-1, "Broadcast SIPI IPI to APs (x2)\n");
    uint32_t sipi_ipi = 0x000C4600 | ((size_t)ap_start >> 12);

    apic_ptr[APIC_ICR_LOW] = sipi_ipi;
    x86_delay(200); // 200-microsecond delay loop.

    apic_ptr[APIC_ICR_LOW] = sipi_ipi;
    x86_delay(10000); // 10-millisecond delay loop.
}

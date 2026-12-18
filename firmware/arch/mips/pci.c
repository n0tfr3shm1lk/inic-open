/* SPDX-License-Identifier: GPL-2.0 */
/*
 * RT3883 PCIe host bring-up and TLB mapping of the PCIe memory window.
 *
 * The RT3883 PCI/PCIe controller lives at 0x10140000. The PCI memory
 * window is at physical 0x20000000, which is outside the 512 MiB KSEG1
 * direct map, so it is mapped through one 64 KiB MIPS TLB entry at
 * 0xC0000000.
 */
#include "inic_types.h"

#define KSEG1_BASE 0xA0000000u
#define PHYS_MASK  0x1FFFFFFFu
#define REG32(a)   (*(volatile inic_u32 *)(KSEG1_BASE | ((a) & PHYS_MASK)))

#define SYS_BASE   0x10000000u
#define PCI_BASE   0x10140000u

#define SYS_SYSCFG1       0x14u
#define SYS_CLKCFG1       0x30u
#define SYS_RSTCTRL       0x34u
#define SYS_PCIE_CLK_GEN0 0x7cu
#define SYS_PCIE_CLK_GEN1 0x80u

#define PCI_PCICFG         0x0000u
#define PCI_CFGADDR        0x0020u
#define PCI_CFGDATA        0x0024u
#define PCI_MEMBASE        0x0028u
#define PCI_IOBASE         0x002cu
#define PCI_ARBCTL         0x0080u

#define PCI_REG_BASE(x)      (0x1000u + (x) * 0x1000u)
#define PCI_BAR0SETUP(x)     (PCI_REG_BASE(x) + 0x10u)
#define PCI_IMBASEBAR0(x)    (PCI_REG_BASE(x) + 0x18u)
#define PCI_ID(x)            (PCI_REG_BASE(x) + 0x30u)
#define PCI_CLASS(x)         (PCI_REG_BASE(x) + 0x34u)
#define PCI_SUBID(x)         (PCI_REG_BASE(x) + 0x38u)
#define PCI_STATUS(x)        (PCI_REG_BASE(x) + 0x50u)

#define RT3883_MEM_BASE     0x20000000u
#define RT3883_IO_BASE      0x10160000u
#define PCI_VIRT_BASE       0xC0000000u
#define PCI_VIRT_SIZE       0x00020000u

#define RSTCTRL_PCIE        (1u << 23)
#define CLKCFG1_PCI_CLK     (1u << 19)
#define CLKCFG1_PCIE_CLK    (1u << 21)

static inline inic_u32 sys_rd(unsigned int off)
{
	return REG32(SYS_BASE + off);
}

static inline void sys_wr(unsigned int off, inic_u32 val)
{
	REG32(SYS_BASE + off) = val;
}

static inline inic_u32 pci_rd(unsigned int off)
{
	return REG32(PCI_BASE + off);
}

static inline void pci_wr(unsigned int off, inic_u32 val)
{
	REG32(PCI_BASE + off) = val;
}

static void pci_delay_ms(unsigned int ms)
{
	volatile unsigned int i;

	/* A conservative busy loop; PCIe needs a few hundred ms after reset. */
	for (i = 0; i < ms * 20000u; i++)
		__asm__ __volatile__("nop");
}

static inic_u32 pci_cfg_addr(unsigned int bus, unsigned int slot,
			     unsigned int func, unsigned int reg)
{
	return 0x80000000u | (bus << 16) | (slot << 11) | (func << 8) |
	       (reg & 0xfcu);
}

static inic_u32 pci_cfg_read(unsigned int bus, unsigned int slot,
			     unsigned int func, unsigned int reg)
{
	pci_wr(PCI_CFGADDR, pci_cfg_addr(bus, slot, func, reg));
	return pci_rd(PCI_CFGDATA);
}

static void pci_cfg_write(unsigned int bus, unsigned int slot,
			  unsigned int func, unsigned int reg, inic_u32 val)
{
	pci_wr(PCI_CFGADDR, pci_cfg_addr(bus, slot, func, reg));
	pci_wr(PCI_CFGDATA, val);
}

static void tlb_map_pci_window(void)
{
	inic_u32 ehi = PCI_VIRT_BASE & ~0x1ffffu;
	inic_u32 pfn0 = (RT3883_MEM_BASE >> 12) << 6;
	inic_u32 pfn1 = ((RT3883_MEM_BASE + 0x10000u) >> 12) << 6;

	/* C=3 (uncached), D=1, V=1, G=1. */
	__asm__ __volatile__(
		"mtc0 %0, $10\n\t"
		"mtc0 %1, $2\n\t"
		"mtc0 %2, $3\n\t"
		"li $8, 0x1e000\n\t"
		"mtc0 $8, $5\n\t"
		"mtc0 $0, $0\n\t"
		"tlbwi\n\t"
		"nop\n\t"
		"nop\n\t"
		: : "r"(ehi), "r"(pfn0 | 0x1fu), "r"(pfn1 | 0x1fu)
		: "$8", "memory");
}

/*
 * Map a physical address from the RT3883 PCI memory window (0x20000000)
 * to the TLB-mapped virtual window. Returns NULL for other addresses.
 */
volatile inic_u8 *inic_pci_window_ptr(inic_u32 addr)
{
	if (addr < RT3883_MEM_BASE || addr >= RT3883_MEM_BASE + PCI_VIRT_SIZE)
		return (volatile inic_u8 *)0;
	return (volatile inic_u8 *)(PCI_VIRT_BASE + (addr - RT3883_MEM_BASE));
}

volatile inic_u8 *inic_pci_reg_ptr(inic_u32 off)
{
	return (volatile inic_u8 *)(PCI_VIRT_BASE + off);
}

int inic_pci_init(void)
{
	inic_u32 syscfg1, clkcfg1, rst, v;
	unsigned int i;
	int link = 0;

	rst = sys_rd(SYS_RSTCTRL);
	syscfg1 = sys_rd(SYS_SYSCFG1);
	clkcfg1 = sys_rd(SYS_CLKCFG1);

	/* Reset and clock setup, same sequence as mainline pci-rt3883.c. */
	rst |= RSTCTRL_PCIE;
	sys_wr(SYS_RSTCTRL, rst);

	syscfg1 &= ~0x30u;
	syscfg1 |= (2u << 4);
	sys_wr(SYS_SYSCFG1, syscfg1);

	v = sys_rd(SYS_PCIE_CLK_GEN0);
	sys_wr(SYS_PCIE_CLK_GEN0, v & ~(1u << 31));

	v = sys_rd(SYS_PCIE_CLK_GEN1);
	v &= 0x80ffffffu;
	sys_wr(SYS_PCIE_CLK_GEN1, v);
	v = sys_rd(SYS_PCIE_CLK_GEN1);
	v |= 0x0a000000u;
	sys_wr(SYS_PCIE_CLK_GEN1, v);

	v = sys_rd(SYS_PCIE_CLK_GEN0);
	sys_wr(SYS_PCIE_CLK_GEN0, v | (1u << 31));

	pci_delay_ms(50);

	rst &= ~RSTCTRL_PCIE;
	sys_wr(SYS_RSTCTRL, rst);

	syscfg1 |= (1u << 8) | (1u << 7);
	sys_wr(SYS_SYSCFG1, syscfg1);

	clkcfg1 &= ~(CLKCFG1_PCI_CLK | CLKCFG1_PCIE_CLK);
	clkcfg1 |= CLKCFG1_PCIE_CLK;
	sys_wr(SYS_CLKCFG1, clkcfg1);
	sys_wr(SYS_RSTCTRL, rst);
	pci_delay_ms(50);

	/* De-assert the PCIe reset line and set the P2P bridge device number. */
	pci_wr(PCI_PCICFG, 1u << 16);
	(void)pci_rd(PCI_PCICFG);
	pci_delay_ms(100);

	for (i = 0; i < 100; i++) {
		if (pci_rd(PCI_STATUS(1)) & 1u) {
			link = 1;
			break;
		}
		pci_delay_ms(5);
	}

	if (!link)
		return -1;

	/* Host controller windows and bridge BARs. */
	pci_wr(PCI_MEMBASE, RT3883_MEM_BASE);
	pci_wr(PCI_IOBASE, RT3883_IO_BASE);
	pci_wr(PCI_BAR0SETUP(0), 0x03ff0000u);
	pci_wr(PCI_IMBASEBAR0(0), 0);
	pci_wr(PCI_ID(0), 0x08021814u);
	pci_wr(PCI_CLASS(0), 0x00800001u);
	pci_wr(PCI_SUBID(0), 0x28801814u);
	pci_wr(PCI_BAR0SETUP(1), 0x03ff0000u);
	pci_wr(PCI_IMBASEBAR0(1), 0);
	pci_wr(PCI_ID(1), 0x08021814u);
	pci_wr(PCI_CLASS(1), 0x06040001u);
	pci_wr(PCI_SUBID(1), 0x28801814u);

	/* Root port: bus 1 behind it, 256 MiB memory window. */
	pci_cfg_write(0, 1, 0, 0x18, 0x00010100u);
	pci_cfg_write(0, 1, 0, 0x20, 0x20100000u);
	v = pci_cfg_read(0, 1, 0, 0x04);
	pci_cfg_write(0, 1, 0, 0x04, v | 0x0007u);
	pci_cfg_write(0, 1, 0, 0x10, 0);

	/* Endpoint: BAR0 at PCI address 0, memory and bus-master enabled. */
	pci_cfg_write(1, 0, 0, 0x10, 0x20000000u);
	pci_cfg_write(1, 0, 0, 0x14, 0);
	v = pci_cfg_read(1, 0, 0, 0x04);
	pci_cfg_write(1, 0, 0, 0x04, v | 0x0006u);

	pci_wr(PCI_BAR0SETUP(0), 0);
	pci_wr(PCI_BAR0SETUP(1), 0x00ff0001u);
	pci_wr(PCI_ARBCTL, 0x79u);
	pci_wr(0x000cu, pci_rd(0x000cu) | (1u << 20));

	tlb_map_pci_window();
	return 0;
}

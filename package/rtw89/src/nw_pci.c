/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* PCI endpoint shim for Rtw89Wifi (Realtek RTL8852BE on Orin PCIe C5):
 * config space via board callbacks, BAR2 (1 MiB) MMIO window, single MSI vector. */
#include "lx_pci.h"
#include "lx_plat.h"
#include "nw_board.h"

const struct nw_board *nw_board;
struct atomic_notifier_head lx_panic_list;
static struct pci_driver *g_drv;
static struct pci_dev g_dev;
static struct pci_dev g_bridge = { .vendor = PCI_VENDOR_ID_INTEL, .device = 0x229a };
static struct msi_desc g_msi[32];
static struct pci_bus g_bus = { 1 };

/* Tegra234 PCIe C5 supports full 64-bit inbound DMA across XNU's >4 GiB RAM
 * (0x1_0000_0000..0x2_8000_0000), while upstream rtw89_pci_is_dac_compatible_bridge()
 * only enables RTL8852BE manual 36-bit DAC (RTW89_PCIE_L1_CTRL 0x719 |= BIT(5))
 * when pci_upstream_bridge() reports Intel or ASMedia 0x2806. */
struct pci_dev *pci_upstream_bridge(struct pci_dev *d) {
  (void)d;
  return &g_bridge;
}

int lx_pci_read_config(struct pci_dev *d, int off, int size, u32 *v) {
  (void)d;
  return nw_board->cfg_read(off, size, v);
}

int lx_pci_write_config(struct pci_dev *d, int off, int size, u32 v) {
  (void)d;
  return nw_board->cfg_write(off, size, v);
}

int pcie_capability_clear_and_set_word(struct pci_dev *d, int off, u16 clear, u16 set) {
  u32 v = 0;
  int r = lx_pci_read_config(d, 0x80000000 | off, 2, &v);
  if (r) return r;
  v = (v & ~(u32)clear) | set;
  return lx_pci_write_config(d, 0x80000000 | off, 2, v);
}

int pci_enable_device(struct pci_dev *d) { (void)d; return 0; }
void pci_disable_device(struct pci_dev *d) { (void)d; }
int pci_is_enabled(struct pci_dev *d) { (void)d; return 1; }
void pci_set_master(struct pci_dev *d) { (void)d; }
int pci_request_region(struct pci_dev *d, int bar, const char *n) { (void)d; (void)bar; (void)n; return 0; }
void pci_release_region(struct pci_dev *d, int bar) { (void)d; (void)bar; }
int pci_assign_resource(struct pci_dev *d, int bar) { (void)d; (void)bar; return 0; }

void *pci_iomap(struct pci_dev *d, int bar, unsigned long max) {
  (void)d; (void)max;
  int expected = (nw_board && nw_board->bar_index) ? (int)nw_board->bar_index : 2;
  if (bar != expected) return 0;
  return nw_board->bar;
}

void pci_iounmap(struct pci_dev *d, void *p) { (void)d; (void)p; }

unsigned long lx_pci_resource_len(struct pci_dev *d, int bar) {
  (void)d;
  int expected = (nw_board && nw_board->bar_index) ? (int)nw_board->bar_index : 2;
  return (bar == expected && nw_board) ? (unsigned long)nw_board->bar_len : 0UL;
}

void *lx_ioremap(phys_addr_t pa, size_t n) {
  (void)n;
  return (nw_board && nw_board->map_phys) ? nw_board->map_phys(pa, n) : (void *)(unsigned long)pa;
}

int pci_alloc_irq_vectors(struct pci_dev *d, unsigned int min, unsigned int max, unsigned int flags) {
  (void)flags;
  unsigned int n = max < 32u ? max : 32u;
  if (n < min) return -ENOSPC;
  u32 lo = 0, hi = 0, data = 0;
  if (nw_board->msi_target && nw_board->msi_target(&lo, &hi, &data) == 0 && nw_board->msi_cap) {
    for (unsigned int i = 0; i < n; i++) {
      g_msi[i].msg.address_lo = lo;
      g_msi[i].msg.address_hi = hi;
      g_msi[i].msg.data = data + i;
      g_msi[i].pci.msi_attrib.is_64 = 1;
    }
    int mme = 0;
    while ((1u << mme) < n) mme++;
    u32 ctl = 0;
    nw_board->cfg_read(nw_board->msi_cap, 4, &ctl);
    int is64 = (ctl >> 23) & 1;
    nw_board->cfg_write(nw_board->msi_cap + 4, 4, lo);
    if (is64) {
      nw_board->cfg_write(nw_board->msi_cap + 8, 4, hi);
      nw_board->cfg_write(nw_board->msi_cap + 12, 4, data);
    } else {
      nw_board->cfg_write(nw_board->msi_cap + 8, 4, data);
    }
    ctl = (ctl & 0xff8fffffu) | ((u32)mme << 20) | (1u << 16);
    nw_board->cfg_write(nw_board->msi_cap, 4, ctl);
    d->msi_enabled = 1;
  } else {
    /* Polling / INTx fallback when board does not program an MSI target. */
    d->msi_enabled = 0;
    n = 1u;
  }
  d->nvec = n;
  d->irq = (u32)nw_board->irq_base;
  return (int)n;
}

void pci_free_irq_vectors(struct pci_dev *d) { d->nvec = 0; d->msi_enabled = 0; }
int pci_irq_vector(struct pci_dev *d, unsigned int nr) { (void)d; return nw_board->irq_base + (int)nr; }
struct msi_desc *irq_get_msi_desc(unsigned int irq) {
  unsigned int i = irq - (unsigned int)nw_board->irq_base;
  return i < 32u ? &g_msi[i] : 0;
}

int pci_register_driver(struct pci_driver *drv) {
  g_drv = drv;
  memset(&g_dev, 0, sizeof g_dev);
  g_dev.vendor = nw_board->vendor_id ? nw_board->vendor_id : PCI_VENDOR_ID_REALTEK;
  g_dev.device = nw_board->device_id;
  g_dev.dev.name = "wlan0pci";
  g_dev.dev.dma_mask = 0xffffffffffffffffull;
  device_initialize(&g_dev.dev);
  g_dev.msi_cap = nw_board->msi_cap;
  g_dev.bus = &g_bus;
  {
    u32 sub = 0;
    if (!nw_board->cfg_read(0x2c, 4, &sub)) {
      g_dev.subsystem_vendor = (u16)(sub & 0xffffu);
      g_dev.subsystem_device = (u16)(sub >> 16);
    }
    u32 rev = 0;
    if (!nw_board->cfg_read(0x08, 4, &rev)) {
      g_dev.revision = (u8)(rev & 0xffu);
    }
  }
  if (nw_board->pci_mrrs) {
    u32 mrrs_code = 1u; /* 256 bytes default on Orin PCIe C5 */
    switch (nw_board->pci_mrrs) {
    case 128:  mrrs_code = 0u; break;
    case 256:  mrrs_code = 1u; break;
    case 512:  mrrs_code = 2u; break;
    case 1024: mrrs_code = 3u; break;
    case 2048: mrrs_code = 4u; break;
    case 4096: mrrs_code = 5u; break;
    default:   mrrs_code = 1u; break;
    }
    u32 ctl = 0;
    if (!nw_board->cfg_read(0x80000008, 2, &ctl)) {
      nw_board->cfg_write(0x80000008, 2, (ctl & ~0x7000u) | (mrrs_code << 12));
    }
  }
  for (const struct pci_device_id *id = drv->id_table; id && id->vendor; id++) {
    if ((id->vendor == PCI_ANY_ID || id->vendor == g_dev.vendor) &&
        (id->device == PCI_ANY_ID || id->device == g_dev.device)) {
      return drv->probe(&g_dev, id);
    }
  }
  return -ENODEV;
}

void pci_unregister_driver(struct pci_driver *drv) {
  if (g_drv == drv) {
    if (drv->remove) drv->remove(&g_dev);
    g_drv = 0;
  }
}

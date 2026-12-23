/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Minimal Linux KPI delta implementations required by unmodified Linux rtw89
 * on top of Ath12kWifi's shim/src/lx_rt.c. */
#include "lx_pci.h"
#include "lx_plat.h"
#include "nw_board.h"

void *memchr_inv(const void *start, int c, size_t bytes) {
  const u8 *p = (const u8 *)start;
  u8 ch = (u8)c;
  for (size_t i = 0; i < bytes; i++) {
    if (p[i] != ch) return (void *)(p + i);
  }
  return 0;
}

int pci_find_ext_capability(struct pci_dev *dev, int cap) {
  (void)dev;
  if (!nw_board || !nw_board->cfg_read || cap <= 0) return 0;
  u32 pos = 0x100u;
  for (unsigned hop = 0; hop < 48u && pos >= 0x100u && pos <= 0xffcu; hop++) {
    u32 hdr = 0;
    if ((pos & 3u) || nw_board->cfg_read((int)pos, 4, &hdr) || hdr == 0u || hdr == 0xffffffffu)
      return 0;
    if ((int)(hdr & 0xffffu) == cap) return (int)pos;
    u32 next = (hdr >> 20) & 0xffcu;
    if (next == 0u || next == pos) return 0;
    pos = next;
  }
  return 0;
}

int pci_request_regions(struct pci_dev *dev, const char *res_name) {
  (void)dev; (void)res_name;
  return 0;
}

void pci_release_regions(struct pci_dev *dev) {
  (void)dev;
}

int devm_request_threaded_irq(struct device *dev, unsigned int irq,
                              irq_handler_t handler, irq_handler_t thread_fn,
                              unsigned long irqflags, const char *devname, void *dev_id) {
  (void)dev;
  return request_threaded_irq(irq, handler, thread_fn, irqflags, devname, dev_id);
}

void devm_free_irq(struct device *dev, unsigned int irq, void *dev_id) {
  (void)dev;
  free_irq(irq, dev_id);
}

const char *dev_driver_string(const struct device *dev) {
  (void)dev;
  return "rtw89_8852be";
}

void sort(void *base, size_t num, size_t size,
          int (*cmp_func)(const void *, const void *),
          void (*swap_func)(void *, void *, int)) {
  if (!base || num < 2 || size == 0 || !cmp_func) return;
  u8 *arr = (u8 *)base;
  for (size_t i = 1; i < num; i++) {
    for (size_t j = i; j > 0; j--) {
      u8 *a = arr + (j - 1) * size;
      u8 *b = arr + j * size;
      if (cmp_func(a, b) <= 0) break;
      if (swap_func) {
        swap_func(a, b, (int)size);
      } else {
        for (size_t k = 0; k < size; k++) {
          u8 t = a[k]; a[k] = b[k]; b[k] = t;
        }
      }
    }
  }
}

/* Jetson AGX Orin is DT-based (no ACPI); stub rtw89 ACPI regulatory/SAR queries. */
int rtw89_acpi_sar_get_subband(void *rtwdev, u32 center_freq) {
  (void)rtwdev; (void)center_freq; return 0;
}
int rtw89_acpi_sar_subband_to_band(void *rtwdev, int subband) {
  (void)rtwdev; (void)subband; return 0;
}
int rtw89_acpi_evaluate_dsm(void *rtwdev, int func, void *res) {
  (void)rtwdev; (void)func; (void)res; return -ENOENT;
}
int rtw89_acpi_evaluate_rtag(void *rtwdev, void *res) {
  (void)rtwdev; (void)res; return -ENOENT;
}
int rtw89_acpi_evaluate_sar(void *rtwdev, void *cfg) {
  (void)rtwdev; (void)cfg; return -ENOENT;
}
int rtw89_acpi_evaluate_dynamic_sar_indicator(void *rtwdev, void *cfg, bool *changed) {
  (void)rtwdev; (void)cfg; if (changed) *changed = false; return -ENOENT;
}

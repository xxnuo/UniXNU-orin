/* The PCI endpoint as the WiFi driver sees it. Config space, the register window and the message interrupts come from the board code. */
#ifndef LX_PCI_H
#define LX_PCI_H
#include "lx_ath.h"
#define PCI_VENDOR_ID_QCOM 0x17cb
#define PCI_VENDOR_ID_REALTEK 0x10ec
#define PCI_VENDOR_ID_INTEL 0x8086
#define PCI_VENDOR_ID_ASMEDIA 0x1b21
#define PCI_EXT_CAP_ID_ERR 0x01
#define PCI_EXT_CAP_ID_DSN 0x03
#define PCI_EXT_CAP_ID_LTR 0x18
#define PCI_EXT_CAP_ID_L1SS 0x1e
#define PCI_L1SS_CTL1 0x08
#define PCI_L1SS_CTL1_L1SS_MASK 0x0000000f
#define PCI_L1SS_CTL1_ASPM_L1_1 0x00000004
#define PCI_L1SS_CTL1_ASPM_L1_2 0x00000008
#define PCI_L1SS_CTL1_PCIPM_L1_1 0x00000001
#define PCI_L1SS_CTL1_PCIPM_L1_2 0x00000002
#define PCI_EXP_LNKCTL_CLKREQ_EN 0x0100
#define PCI_EXP_DEVCTL2 0x28
#define PCI_EXP_DEVCTL2_LTR_EN 0x0400
#define PCI_EXP_DEVCTL2_COMP_TMOUT_DIS 0x0010
#define PCI_EXP_DEVCAP2 0x24
#define PCI_EXP_DEVCAP2_LTR 0x0800
#define PCI_ANY_ID (~0)
typedef unsigned long kernel_ulong_t;
#define PCI_DEVICE_ID 0x02
#define PCI_COMMAND 0x04
#define PCI_EXP_LNKCTL 0x10
#define PCI_EXP_LNKCTL_ASPMC 0x0003
#define PCI_EXP_LNKCTL_ASPM_L0S 0x0001
#define PCI_EXP_LNKCTL_ASPM_L1 0x0002
#define PCI_MSI_FLAGS 0x02
#define PCI_MSI_FLAGS_ENABLE 0x0001
#define PCI_MSI_ADDRESS_LO 0x04
#define PCI_MSI_ADDRESS_HI 0x08
#define PCI_MSI_DATA_32 0x08
#define PCI_MSI_DATA_64 0x0c
#define PCI_IRQ_MSI 0x2
#define PCI_IRQ_INTX 0x1
#define PCI_IRQ_ALL_TYPES 0x3
#define PCI_IRQ_MSIX 0x4
#define PCI_EXP_LNKSTA 0x12
#define PCI_EXP_LNKSTA_CLS 0x000f
#define PCI_EXP_LNKSTA_NLW 0x03f0
struct pci_device_id { u32 vendor, device, subvendor, subdevice, class, class_mask; unsigned long driver_data; };
#define PCI_DEVICE(v, d) .vendor = (v), .device = (d), .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID
struct msi_msg { u32 address_lo, address_hi, data; };
struct msi_desc { struct msi_msg msg; struct { struct { u8 is_64; } msi_attrib; } pci; };
struct pci_bus { int number; };
struct pci_ops { int unused; };
struct pci_dev {
  u16 subsystem_vendor, subsystem_device;
  struct device dev; u16 vendor, device; u32 irq; struct pci_bus *bus; u8 revision;
  u32 msi_cap_off; int msi_enabled; unsigned int nvec; u16 msi_cap;
};
typedef int pci_ers_result_t;
typedef int pci_channel_state_t;
#define PCI_ERS_RESULT_NONE 1
#define PCI_ERS_RESULT_CAN_RECOVER 2
#define PCI_ERS_RESULT_NEED_RESET 3
#define PCI_ERS_RESULT_DISCONNECT 4
#define PCI_ERS_RESULT_RECOVERED 5
struct pci_error_handlers {
  pci_ers_result_t (*error_detected)(struct pci_dev *, pci_channel_state_t);
  pci_ers_result_t (*slot_reset)(struct pci_dev *);
  void (*resume)(struct pci_dev *);
  void (*reset_prepare)(struct pci_dev *);
  void (*reset_done)(struct pci_dev *);
};
struct pci_driver {
  const char *name; const struct pci_device_id *id_table;
  int (*probe)(struct pci_dev *, const struct pci_device_id *); void (*remove)(struct pci_dev *);
  struct device_driver driver; void (*shutdown)(struct pci_dev *); const struct dev_pm_ops *pm;
  const struct pci_error_handlers *err_handler;
};
struct dev_pm_ops { int unused; };
#define SIMPLE_DEV_PM_OPS(n, s, r) const struct dev_pm_ops n = { 0 }
#define DEFINE_SIMPLE_DEV_PM_OPS(n, s, r) const struct dev_pm_ops n = { 0 }
#define EXPORT_SIMPLE_DEV_PM_OPS(n, s, r) const struct dev_pm_ops n = { 0 }
#define pm_sleep_ptr(p) (p)
#define pci_get_drvdata(p) dev_get_drvdata(&(p)->dev)
#define pci_set_drvdata(p, d) dev_set_drvdata(&(p)->dev, d)
int lx_pci_read_config(struct pci_dev *d, int off, int size, u32 *v);
int lx_pci_write_config(struct pci_dev *d, int off, int size, u32 v);
#define pci_read_config_dword(d, o, v) lx_pci_read_config(d, o, 4, v)
#define pci_write_config_dword(d, o, v) lx_pci_write_config(d, o, 4, v)
static inline int pci_read_config_word(struct pci_dev *d, int o, u16 *v) { u32 t = 0; int r = lx_pci_read_config(d, o, 2, &t); *v = t; return r; }
static inline int pci_read_config_byte(struct pci_dev *d, int o, u8 *v) { u32 t = 0; int r = lx_pci_read_config(d, o, 1, &t); *v = (u8)t; return r; }
#define pci_write_config_word(d, o, v) lx_pci_write_config(d, o, 2, v)
#define pci_write_config_byte(d, o, v) lx_pci_write_config(d, o, 1, v)
int pci_request_regions(struct pci_dev *d, const char *n);
void pci_release_regions(struct pci_dev *d);
int pci_find_ext_capability(struct pci_dev *d, int cap);
int devm_request_threaded_irq(struct device *dev, unsigned int irq,
                              irq_handler_t handler, irq_handler_t thread_fn,
                              unsigned long irqflags, const char *devname, void *dev_id);
void devm_free_irq(struct device *dev, unsigned int irq, void *dev_id);
void *memchr_inv(const void *start, int c, size_t bytes);
const char *dev_driver_string(const struct device *dev);
static inline bool is_vmalloc_addr(const void *x) { (void)x; return false; }
static inline int device_set_wakeup_enable(struct device *dev, bool enable) { (void)dev; (void)enable; return 0; }
static inline int pcie_capability_read_word(struct pci_dev *d, int o, u16 *v) { u32 t = 0; int r = lx_pci_read_config(d, 0x80000000 | o, 2, &t); *v = t; return r; }
int pcie_capability_clear_and_set_word(struct pci_dev *d, int o, u16 clear, u16 set);
#define pcie_capability_clear_word(d, o, c) pcie_capability_clear_and_set_word(d, o, c, 0)
#define pcie_capability_set_word(d, o, s) pcie_capability_clear_and_set_word(d, o, 0, s)
struct pci_dev *pci_upstream_bridge(struct pci_dev *d);
int pci_enable_device(struct pci_dev *d);
void pci_disable_device(struct pci_dev *d);
int pci_is_enabled(struct pci_dev *d);
void pci_set_master(struct pci_dev *d);
int pci_request_region(struct pci_dev *d, int bar, const char *n);
void pci_release_region(struct pci_dev *d, int bar);
void *pci_iomap(struct pci_dev *d, int bar, unsigned long max);
void pci_iounmap(struct pci_dev *d, void *p);
unsigned long lx_pci_resource_len(struct pci_dev *d, int bar);
#define pci_resource_len(d, b) lx_pci_resource_len(d, b)
int pci_assign_resource(struct pci_dev *d, int bar);
int pci_alloc_irq_vectors(struct pci_dev *d, unsigned int min, unsigned int max, unsigned int flags);
void pci_free_irq_vectors(struct pci_dev *d);
int pci_irq_vector(struct pci_dev *d, unsigned int nr);
int pci_register_driver(struct pci_driver *drv);
void pci_unregister_driver(struct pci_driver *drv);
#define pci_domain_nr(b) 0
#define pci_alloc_irq_vectors_affinity(...) (-ENOSYS)
#define pcie_aspm_enabled(d) 0
#define pci_clear_master(d) ((void)0)
#define pci_save_state(d) 0
#define pci_restore_state(d) ((void)0)
#define pci_name(d) "0000:01:00.0"
#define pm_runtime_get_sync(d) 0
#define pm_runtime_put_sync(d) 0
/* platform devices are not used on this board; the type is only referred to */
struct platform_device { struct device dev; };
struct platform_driver { int (*probe)(struct platform_device *); void (*remove)(struct platform_device *); struct device_driver driver; };
struct of_device_id { char compatible[128]; const void *data; };
#define MODULE_DEVICE_TABLE_LX(...)
struct qcom_smem_state; struct clk; struct regulator; struct rproc;
#define IRQ_DISABLE_UNLAZY 1
#define irq_set_status_flags(i, f) ((void)0)
#define irq_clear_status_flags(i, f) ((void)0)
#define irq_set_affinity_and_hint(i, m) 0
struct msi_desc *irq_get_msi_desc(unsigned int irq);
#define from_work(var, w, member) container_of(w, __typeof__(*(var)), member)
#define module_param_named(...)
#define module_param(...)
#define module_param_array(...)
#define MODULE_PARM_DESC(...)
#define MODULE_VERSION(...)
#define DECLARE_EWMA(name, p, w) \
  struct ewma_##name { unsigned long internal; }; \
  static inline void ewma_##name##_init(struct ewma_##name *e) { e->internal = 0; } \
  static inline unsigned long ewma_##name##_read(struct ewma_##name *e) { return e->internal >> (p); } \
  static inline void ewma_##name##_add(struct ewma_##name *e, unsigned long v) { \
    unsigned long c = e->internal, shift = __builtin_ctzl((unsigned long)(w)); \
    e->internal = c ? (((c << shift) - c) + (v << (p))) >> shift : (v << (p)); }

#define sizeof_field(t, m) sizeof(((t *)0)->m)
#define PTR_ALIGN(p, a) ((__typeof__(p))ALIGN((unsigned long)(p), a))
#define roundup(x, y) ((((x) + ((y) - 1)) / (y)) * (y))
#define rounddown(x, y) ((x) - ((x) % (y)))
#define roundup_pow_of_two(x) ({ unsigned long _v = (x), _r = 1; while (_r < _v) _r <<= 1; _r; })
#define noinline_for_stack
#define noinline __attribute__((noinline))
#define MSEC_PER_SEC 1000L
#define USEC_PER_SEC 1000000L
#define min3(a, b, c) min(min(a, b), c)
#define max3(a, b, c) max(max(a, b), c)
#define struct_size(p, m, n) (sizeof(*(p)) + sizeof((p)->m[0]) * (n))
#define DEFINE_RAW_FLEX(type, name, member, count) \
  _Static_assert(__builtin_constant_p(count), "onstack flex array requires constant count"); \
  union { u8 bytes[sizeof(type) + sizeof(((type *)0)->member[0]) * (count)]; type obj; } name##_u = { }; \
  type *name = (type *)&name##_u
#define size_add(a, b) ((a) + (b))
#define size_mul(a, b) ((a) * (b))
#define memset_startat(p, v, m) memset((char *)(p) + __builtin_offsetof(__typeof__(*(p)), m), v, sizeof(*(p)) - __builtin_offsetof(__typeof__(*(p)), m))
#define list_first_entry_or_null(p, t, m) (list_empty(p) ? (t *)0 : list_first_entry(p, t, m))
#define list_for_each_safe(p, n, h) for (p = (h)->next, n = p->next; p != (h); p = n, n = p->next)
#define list_for_each_entry_continue(p, h, m) for (p = list_next_entry(p, m); &p->m != (h); p = list_next_entry(p, m))
#define list_last_entry(p, t, m) list_entry((p)->prev, t, m)
#define list_is_last(e, h) ((e)->next == (h))
#define list_replace(o, n) do { (n)->next = (o)->next; (n)->next->prev = (n); (n)->prev = (o)->prev; (n)->prev->next = (n); } while (0)
#define le64_get_bits(v, m) (((u64)(v) & (m)) >> __builtin_ctzll(m))
#define u32p_replace_bits(p, v, m) (*(p) = ((*(p)) & ~(m)) | ((((u32)(v)) << __builtin_ctz(m)) & (m)))
#define skb_get_queue_mapping(s) ((s)->queue_mapping)
#define skb_set_queue_mapping(s, q) ((s)->queue_mapping = (q))
#define SKB_DATA_ALIGN(x) ALIGN(x, 64)
#define scnprintf(b, n, ...) ({ int _r = snprintf(b, n, __VA_ARGS__); _r >= (int)(n) ? (int)(n) - 1 : _r; })
#define strscpy(d, s, n) ({ size_t _n = (n); strncpy(d, s, _n); if (_n) (d)[_n - 1] = 0; strlen(d); })
#define strscpy_pad(d, s, n) strscpy(d, s, n)
#define isascii(c) ((unsigned)(c) < 128)
#define firmware_request_nowarn(fw, n, d) lx_request_firmware(fw, n)
#define to_pci_dev(d) container_of(d, struct pci_dev, dev)
#define SET_SYSTEM_SLEEP_PM_OPS(a, b)
#define SET_RUNTIME_PM_OPS(a, b, c)
#define cpumask_of(c) ((const struct cpumask *)0)
struct cpumask { int unused; };
#define timer_container_of(v, t, m) container_of(t, __typeof__(*(v)), m)
#define ECOMM 70
struct va_format { const char *fmt; va_list *va; };
struct sysinfo { unsigned long totalram, freeram, mem_unit; };
#define si_meminfo(i) memset(i, 0, sizeof *(i))
#define dmi_walk(f, d) (-ENODEV)
#define dmi_get_system_info(x) ((const char *)0)
#define dmi_get_bios_year() 0
struct dmi_system_id { void *driver_data; };
static inline const struct dmi_system_id *dmi_first_match(const struct dmi_system_id *list) { (void)list; return 0; }
#define struct_size_t(type, member, count) (sizeof(type) + sizeof(((type *)0)->member[0]) * (count))
#define PCI_D0 0
#define PCI_D3hot 3
#define PCI_D3cold 4
static inline int pci_enable_wake(struct pci_dev *dev, int state, bool enable) { (void)dev; (void)state; (void)enable; return 0; }
#define __free(f) __attribute__((cleanup(lx_cleanup_##f)))
static inline void lx_cleanup_kfree(void *p) { lx_free(*(void **)p); }
#define no_free_ptr(p) ({ __typeof__(p) _p = (p); (p) = 0; _p; })
#define return_ptr(p) return no_free_ptr(p)
/* scope-based guards: released when the variable leaves its block */
#define LX_CAT2(a, b) a##b
#define LX_CAT(a, b) LX_CAT2(a, b)
static inline void lx_g_mutex_exit(struct mutex **m) { mutex_unlock(*m); }
static inline struct mutex *lx_g_mutex_enter(struct mutex *m) { mutex_lock(m); return m; }
static inline void lx_g_spinlock_bh_exit(spinlock_t **l) { spin_unlock_bh(*l); }
static inline spinlock_t *lx_g_spinlock_bh_enter(spinlock_t *l) { spin_lock_bh(l); return l; }
static inline void lx_g_rcu_exit(int *x) { (void)x; lx_rcu_read_unlock(); }
static inline int lx_g_rcu_enter(void) { lx_rcu_read_lock(); return 0; }
#define guard(kind) for (int LX_CAT(lx_once_, __LINE__) = 0; 0;) {} LX_GUARD_##kind
#define scoped_guard(kind, ...) \
  for (bool LX_CAT(lx_scoped_, __LINE__) = false; !LX_CAT(lx_scoped_, __LINE__);) \
    for (LX_GUARD_##kind(__VA_ARGS__); !LX_CAT(lx_scoped_, __LINE__) && (LX_CAT(lx_scoped_, __LINE__) = true);)
#define LX_GUARD_mutex(m) struct mutex *LX_CAT(lx_g_, __LINE__) __attribute__((cleanup(lx_g_mutex_exit))) = lx_g_mutex_enter(m)
#define LX_GUARD_spinlock_bh(l) spinlock_t *LX_CAT(lx_g_, __LINE__) __attribute__((cleanup(lx_g_spinlock_bh_exit))) = lx_g_spinlock_bh_enter(l)
#define LX_GUARD_spinlock_irqsave(l) spinlock_t *LX_CAT(lx_g_, __LINE__) __attribute__((cleanup(lx_g_spinlock_bh_exit))) = lx_g_spinlock_bh_enter(l)
#define LX_GUARD_spinlock_irq(l) spinlock_t *LX_CAT(lx_g_, __LINE__) __attribute__((cleanup(lx_g_spinlock_bh_exit))) = lx_g_spinlock_bh_enter(l)
#define LX_GUARD_spinlock(l) spinlock_t *LX_CAT(lx_g_, __LINE__) __attribute__((cleanup(lx_g_spinlock_bh_exit))) = lx_g_spinlock_bh_enter(l)
#define LX_GUARD_rcu() int LX_CAT(lx_g_, __LINE__) __attribute__((cleanup(lx_g_rcu_exit))) = lx_g_rcu_enter()
struct wiphy;
void lx_g_wiphy_exit(struct wiphy **w);
struct wiphy *lx_g_wiphy_enter(struct wiphy *w);
#define LX_GUARD_wiphy(w) struct wiphy *LX_CAT(lx_g_, __LINE__) __attribute__((cleanup(lx_g_wiphy_exit))) = lx_g_wiphy_enter(w)
#define lockdep_assert_wiphy(w)
#define rtnl_lock() lx_rtnl_lock()
#define rtnl_unlock() lx_rtnl_unlock()
#define ASSERT_RTNL()

#define SZ_512M 0x20000000
#define SZ_256M 0x10000000
#define SZ_16M 0x1000000
#define SZ_32M 0x2000000
#define SZ_1G 0x40000000
#define put_unaligned_le16(v, p) do { u16 _v = (v); memcpy((p), &_v, 2); } while (0)
#define put_unaligned_le32x(v, p) put_unaligned_le32(v, p)
#define list_move(e, h) do { list_del(e); list_add(e, h); } while (0)
#define kzalloc_flex(p, m, n, ...) lx_alloc(sizeof(p) + sizeof(((__typeof__(p) *)0)->m[0]) * (n), 1)
#define kmalloc_flex(p, m, n, ...) lx_alloc(sizeof(p) + sizeof(((__typeof__(p) *)0)->m[0]) * (n), 0)
#define iounmap(p) ((void)(p))
#define idr_for_each_entry(i, p, id) for (id = 0; id < (int)(i)->cap; id++) if (((p) = (i)->slot[id]) != 0)
#define div_u64(a, b) ((u64)(a) / (u32)(b))
#define div64_u64(a, b) ((u64)(a) / (u64)(b))
#define atomic_dec_if_positive(a) ({ int _v = atomic_read(a) - 1; if (_v >= 0) atomic_set(a, _v); _v; })
#define rcu_read_lock_any_held() 1
struct ethhdr { u8 h_dest[6]; u8 h_source[6]; __be16 h_proto; } __packed;
struct reserved_mem { phys_addr_t base, size; };
struct resource { phys_addr_t start, end; };
#define IPV6_ADDR_SCOPE_LINKLOCAL 2
#define IPV6_ADDR_SCOPE_GLOBAL 14
struct inet6_ifaddr { int unused; }; struct inet6_dev { int unused; }; struct ifacaddr6 { int unused; };
#define ipv6_addr_src_scope(a) 0
#define QCOM_SCM_LX 1
#define DEFINE_MUTEX(n) struct mutex n = { 0 }
#define isprint(c) ((unsigned)(c) - 32u < 95u)
#define isdigit_lx(c) ((c) >= '0' && (c) <= '9')
#define dma_mb() mb()
#define le64_encode_bits(v, m) ((__le64)((((u64)(v)) << __builtin_ctzll(m)) & (m)))
#define of_graph_get_endpoint_by_regs(...) ((struct device_node *)0)
#define of_graph_get_remote_endpoint(...) ((struct device_node *)0)
#define of_graph_get_port_parent(...) ((struct device_node *)0)
#define CHECKSUM_NONE 0
#define CHECKSUM_UNNECESSARY 1
#define CHECKSUM_PARTIAL 3
#define IFA_F_DADFAILED 0x08
void *lx_ioremap(phys_addr_t pa, size_t n);
#define ioremap(pa, n) lx_ioremap(pa, n)
#define ioremap_wc(pa, n) lx_ioremap(pa, n)
#define memremap(pa, n, f) lx_ioremap(pa, n)
#define memunmap(p) ((void)(p))
#define MEMREMAP_WC 0

#define SET_LATE_SYSTEM_SLEEP_PM_OPS(a, b)
#define memcpy_and_pad(d, dl, s, sl, p) do { size_t _l = (sl) < (dl) ? (sl) : (dl); memcpy(d, s, _l); if ((dl) > _l) memset((char *)(d) + _l, p, (dl) - _l); } while (0)
static inline int list_count_nodes(struct list_head *h) { int n = 0; struct list_head *p; for (p = h->next; p != h; p = p->next) n++; return n; }
#define get_unaligned_be64(p) ({ u64 _v; memcpy(&_v, (p), 8); __builtin_bswap64(_v); })
#define get_unaligned_le64(p) ({ u64 _v; memcpy(&_v, (p), 8); _v; })
#define list_for_each_entry_safe_reverse(p, n, h, m) for (p = list_entry((h)->prev, __typeof__(*p), m), n = list_entry(p->m.prev, __typeof__(*p), m); &p->m != (h); p = n, n = list_entry(n->m.prev, __typeof__(*n), m))
static inline unsigned char *skb_tail_pointer(const struct sk_buff *s) { return s->tail; }
#define WARN_ONCE(c, ...) WARN(c)
#define u8p_replace_bits(p, v, m) (*(p) = ((*(p)) & ~(m)) | ((((u8)(v)) << __builtin_ctz(m)) & (m)))
#define u16p_replace_bits(p, v, m) (*(p) = ((*(p)) & ~(m)) | ((((u16)(v)) << __builtin_ctz(m)) & (m)))
#define skb_queue_len_lockless(q) ((q)->qlen)
#define synchronize_net() synchronize_rcu()
#define __ffs64(x) __builtin_ctzll(x)
#define list_cut_before(a, b, e) lx_list_cut_before(a, b, e)
static inline void lx_list_cut_before(struct list_head *dst, struct list_head *src, struct list_head *entry) {
  if (src->next == entry) { INIT_LIST_HEAD(dst); return; }
  dst->next = src->next; dst->next->prev = dst; dst->prev = entry->prev; dst->prev->next = dst; src->next = entry; entry->prev = src; }
static inline void list_splice_tail(struct list_head *l, struct list_head *h) { if (list_empty(l)) return; l->next->prev = h->prev; h->prev->next = l->next; l->prev->next = h; h->prev = l->prev; }
static inline void list_splice(struct list_head *l, struct list_head *h) { if (list_empty(l)) return; l->prev->next = h->next; h->next->prev = l->prev; l->next->prev = h; h->next = l->next; }
static inline void list_splice_init(struct list_head *l, struct list_head *h) { list_splice(l, h); INIT_LIST_HEAD(l); }
#define rcu_dereference_rtnl(p) (p)
#define le32_to_cpup(p) (*(p))
#define le16_to_cpup(p) (*(p))
static inline u16 be16_to_cpup(const __be16 *p) { return get_unaligned_be16(p); }
struct crypto_shash { int unused; };
struct shash_desc { struct crypto_shash *tfm; u8 ctx[64]; };
struct crypto_shash *crypto_alloc_shash(const char *alg, u32 type, u32 mask);
void crypto_free_shash(struct crypto_shash *t);
int crypto_shash_setkey(struct crypto_shash *t, const u8 *key, unsigned int len);
int crypto_shash_init(struct shash_desc *d);
int crypto_shash_update(struct shash_desc *d, const u8 *data, unsigned int len);
int crypto_shash_final(struct shash_desc *d, u8 *out);
#define SHASH_DESC_ON_STACK(d, t) struct shash_desc d##_store; struct shash_desc *d = &d##_store; d->tfm = (t)
#define dev_coredumpv(d, p, n, f) lx_free(p)
#define in6_dev_get(d) ((struct inet6_dev *)0)
int skb_cow_data(struct sk_buff *s, int tail, struct sk_buff **trailer);
void *pskb_put(struct sk_buff *s, struct sk_buff *tail, int n);
struct sk_buff *skb_realloc_headroom(struct sk_buff *s, unsigned int h);
#define shash_desc_zero(d) memset(d, 0, sizeof *(d))
static inline void __skb_queue_before(struct sk_buff_head *q, struct sk_buff *next, struct sk_buff *s) { s->next = next; s->prev = next->prev; next->prev->next = s; next->prev = s; q->qlen++; }
#define skb_copy_from_linear_data(s, to, n) memcpy(to, (s)->data, n)
static inline struct sk_buff *skb_peek_tail(const struct sk_buff_head *q) { struct sk_buff *s = q->prev; return s == (const struct sk_buff *)q ? 0 : s; }
#define smp_processor_id() 0
#define PCI_VDEVICE(v, d) .vendor = PCI_VENDOR_ID_##v, .device = (d), .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID
#define ffz(x) __builtin_ctzl(~(x))
#define BITS_TO_BYTES(nr) (((nr) + 7) / 8)
typedef atomic_t refcount_t;
static inline void refcount_set(refcount_t *r, int n) { atomic_set(r, n); }
static inline unsigned int refcount_read(const refcount_t *r) { return (unsigned int)atomic_read(r); }
static inline void refcount_inc(refcount_t *r) { atomic_inc(r); }
static inline bool refcount_dec_and_test(refcount_t *r) { return atomic_dec_and_test(r); }
static inline bool refcount_inc_not_zero(refcount_t *r) {
  int v = atomic_read(r);
  if (v <= 0) return false;
  atomic_set(r, v + 1);
  return true;
}
#define le32p_replace_bits(p, v, m) (*(p) = (__le32)(((*(p)) & ~(u32)(m)) | ((((u32)(v)) << __builtin_ctz((u32)(m))) & (u32)(m))))
#define le16p_replace_bits(p, v, m) (*(p) = (__le16)(((*(p)) & ~(u16)(m)) | ((((u16)(v)) << __builtin_ctz((u32)(m))) & (u16)(m))))
#define le64p_replace_bits(p, v, m) (*(p) = (__le64)(((*(p)) & ~(u64)(m)) | ((((u64)(v)) << __builtin_ctzll((u64)(m))) & (u64)(m))))
#define le32_replace_bits(old, v, m) ((__le32)(((u32)(old) & ~(u32)(m)) | ((((u32)(v)) << __builtin_ctz((u32)(m))) & (u32)(m))))
#define le16_replace_bits(old, v, m) ((__le16)(((u16)(old) & ~(u16)(m)) | ((((u16)(v)) << __builtin_ctz((u32)(m))) & (u16)(m))))
#define clamp_t(type, val, lo, hi) ({ type __v = (type)(val); type __lo = (type)(lo); type __hi = (type)(hi); __v < __lo ? __lo : (__v > __hi ? __hi : __v); })
#define min_t(type, x, y) ({ type __x = (type)(x); type __y = (type)(y); __x < __y ? __x : __y; })
#define max_t(type, x, y) ({ type __x = (type)(x); type __y = (type)(y); __x > __y ? __x : __y; })
#define umin(x, y) ({ unsigned long long __x = (unsigned long long)(x); unsigned long long __y = (unsigned long long)(y); __x < __y ? __x : __y; })
#define umax(x, y) ({ unsigned long long __x = (unsigned long long)(x); unsigned long long __y = (unsigned long long)(y); __x > __y ? __x : __y; })
#ifndef S8_MAX
#define S8_MAX ((s8)127)
#endif
#ifndef S8_MIN
#define S8_MIN ((s8)(-128))
#endif
#ifndef U64_MAX
#define U64_MAX (~0ULL)
#endif
#ifndef BITS_PER_BYTE
#define BITS_PER_BYTE 8
#endif
#define BITS_PER_TYPE(type) (sizeof(type) * BITS_PER_BYTE)
#define ALIGN_DOWN(x, a) ((x) & ~((typeof(x))(a) - 1))
#define DIV_ROUND_DOWN_ULL(ll, d) ((unsigned long long)(ll) / (unsigned int)(d))
#define DIV_ROUND_CLOSEST(x, divisor) ({ typeof(x) __x = (x); typeof(divisor) __d = (divisor); (((typeof(x))-1) > 0 || (((typeof(divisor))-1) > 0) || (__x) > 0) ? (((__x) + ((__d) / 2)) / (__d)) : (((__x) - ((__d) / 2)) / (__d)); })
#define roundup_u64(x, y) ((((u64)(x) + (u64)(y) - 1ULL) / (u64)(y)) * (u64)(y))
static inline u64 div_u64_rem(u64 dividend, u32 divisor, u32 *remainder) {
  *remainder = (u32)(dividend % divisor);
  return dividend / divisor;
}
static inline s32 sign_extend32(u32 value, int index) {
  u8 shift = (u8)(31 - index);
  return (s32)(value << shift) >> shift;
}
static inline u16 u16_replace_bits(u16 old, u16 v, u16 m) {
  return (u16)((old & ~m) | ((v << __builtin_ctz((u32)m)) & m));
}
static inline void le16_add_cpu(__le16 *var, u16 val) { *var = cpu_to_le16(le16_to_cpu(*var) + val); }
#define flex_array_size(p, member, count) (sizeof((p)->member[0]) * (count))
#ifndef KBUILD_MODNAME
#define KBUILD_MODNAME "rtw89"
#endif
#define str_enable_disable(v) ((v) ? "enable" : "disable")
#define str_on_off(v) ((v) ? "on" : "off")
#define str_yes_no(v) ((v) ? "yes" : "no")
static inline s64 ktime_us_delta(ktime_t later, ktime_t earlier) { return (later - earlier) / 1000LL; }
static inline s64 ktime_ms_delta(ktime_t later, ktime_t earlier) { return (later - earlier) / 1000000LL; }
static inline void *devm_kzalloc(struct device *dev, size_t size, gfp_t gfp) { (void)dev; (void)gfp; return lx_alloc(size, 1); }
static inline void *devm_kcalloc(struct device *dev, size_t n, size_t size, gfp_t gfp) { (void)dev; (void)gfp; return lx_alloc(n * size, 1); }
static inline void *devm_kmemdup(struct device *dev, const void *src, size_t len, gfp_t gfp) {
  (void)dev; (void)gfp; void *p = lx_alloc(len, 0); if (p && src) memcpy(p, src, len); return p;
}
static inline void devm_kfree(struct device *dev, const void *p) { (void)dev; lx_free(p); }
#define dev_info_once(dev, fmt, ...) dev_info(dev, fmt, ##__VA_ARGS__)
#ifndef NAPI_POLL_WEIGHT
#define NAPI_POLL_WEIGHT 64
#endif
static inline bool napi_is_scheduled(struct napi_struct *n) { return n && n->scheduled != 0; }
#define netif_device_detach(d) ((void)(d))
#define netif_device_attach(d) ((void)(d))
static inline unsigned char *skb_transport_header(const struct sk_buff *s) { return s->head + s->transport_header; }
static inline void skb_queue_splice(const struct sk_buff_head *list, struct sk_buff_head *head) {
  if (!skb_queue_empty(list)) {
    struct sk_buff *first = list->next;
    struct sk_buff *last = list->prev;
    struct sk_buff *at = head->next;
    first->prev = (struct sk_buff *)head;
    head->next = first;
    last->next = at;
    at->prev = last;
    head->qlen += list->qlen;
  }
}
#include <linux/bitmap.h>
#endif

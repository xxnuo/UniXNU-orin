/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Kernel H4 host bridge (/dev/rtkbt_host) backing UniXNU/QcaBluetooth's
 * macOS /dev/cu.BLTH transport (qbt_tty.c) for Jetson AGX Orin RTL8852BE USB
 * Bluetooth 5.2 (13d3:3570).
 *
 * Userspace OrinBluetoothRtkd opens /dev/rtkbt_host, initializes the Realtek
 * USB device via public IOKit/usb/IOUSBLib.h + btrtl firmware upload, signals
 * ORIN_BT_IOC_SET_READY (which completes qbt_transport_power_result for
 * BlueTool and /dev/cu.BLTH), and bridges H4 frames via read()/write(). */

#include "OrinBluetoothIoctl.h"
#include "qbt_transport.h"

#include <kern/locks.h>
#include <kern/thread.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/select.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/vnode.h>

extern kern_return_t thread_terminate(thread_t);

/* Telemetry counters: [0] open, [1] ready, [2] tx_bytes_lo, [3] rx_bytes_lo,
 * [4] power_reqs, [5] power_ok, [6] rx_drops, [7] fw_version. */
volatile uint32_t orin_bt_host_stats[8];

static LCK_GRP_DECLARE(g_bt_host_grp, "unixnu.orin.bt.host");
static LCK_MTX_DECLARE(g_bt_host_lock, &g_bt_host_grp);

static struct {
  int major;
  void *node;
  bool started;
  bool open;
  bool closing;
  bool ready;
  bool rsel_used;
  struct selinfo rsel;
  uint32_t power_seq;
  uint32_t power_want;     /* 0 = none, 1 = on, 2 = off */
  uint32_t power_pending;  /* 1 when qbt_tty is awaiting power_result */
  uint32_t speed;
  uint32_t fw_version;
  int32_t last_error;
  uint8_t bd_addr[6];
  uint8_t have_bd_addr;
  char firmware[64];
  uint64_t host_rx_bytes;
  uint64_t host_tx_bytes;
  uint64_t rx_drops;
} g_host = {
  .major = -1,
  .speed = ORIN_BT_NOMINAL_SPEED,
};

static void host_wake_readers_locked(void) {
  wakeup(&g_host.host_tx_bytes);
  if (g_host.rsel_used) {
    g_host.rsel_used = false;
    selwakeup(&g_host.rsel);
  }
}

/* qbt_transport_ops::wake — called by qbt_tty.c when bluetoothd writes to
 * /dev/cu.BLTH or frees room in its RX FIFO. */
static void rtk_transport_wake(void *context __unused) {
  lck_mtx_lock(&g_bt_host_lock);
  host_wake_readers_locked();
  wakeup(&g_host.host_rx_bytes);
  lck_mtx_unlock(&g_bt_host_lock);
}

/* qbt_transport_ops::power — called by qbt_tty.c when BlueTool reads
 * kern.qbt_power_on or bluetoothd opens a stopped /dev/cu.BLTH.
 * Per qbt_transport.h, never invoke qbt_transport_power_result() inline. */
static int rtk_transport_power(void *context __unused, bool enabled) {
  lck_mtx_lock(&g_bt_host_lock);
  g_host.power_seq++;
  g_host.power_want = enabled ? 1U : 2U;
  g_host.power_pending = 1U;
  orin_bt_host_stats[4] = g_host.power_seq;
  wakeup(&g_host.power_pending);
  lck_mtx_unlock(&g_bt_host_lock);
  return 0;
}

static void rtk_power_worker(void *context __unused, wait_result_t res __unused) {
  for (;;) {
    lck_mtx_lock(&g_bt_host_lock);
    while (!g_host.power_pending) {
      (void)msleep(&g_host.power_pending, &g_bt_host_lock, PZERO, "rtkbtpwr", NULL);
    }
    const bool want_on = (g_host.power_want == 1U);
    if (!want_on) {
      g_host.power_pending = 0U;
      lck_mtx_unlock(&g_bt_host_lock);
      qbt_transport_power_result(false, 0, "", 0U);
      continue;
    }

    /* Wait up to 25 seconds for OrinBluetoothRtkd to finish USB bring-up and
     * invoke ORIN_BT_IOC_SET_READY if it has not already done so. */
    unsigned waited = 0U;
    while (!g_host.ready && g_host.last_error == 0 && waited < 250U) {
      struct timespec pause = {0, 100 * 1000 * 1000};
      (void)msleep(&g_host.ready, &g_bt_host_lock, PZERO, "rtkbtw", &pause);
      waited++;
    }
    const bool is_ready = g_host.ready;
    const int err = is_ready ? 0 : (g_host.last_error ? g_host.last_error : ETIMEDOUT);
    const uint32_t speed = g_host.speed ? g_host.speed : ORIN_BT_NOMINAL_SPEED;
    char fw[64];
    strlcpy(fw, g_host.firmware, sizeof(fw));
    g_host.power_pending = 0U;
    if (is_ready) {
      orin_bt_host_stats[5]++;
    }
    lck_mtx_unlock(&g_bt_host_lock);

    qbt_transport_power_result(is_ready, err, fw, speed);
  }
}

static int rtk_host_open(dev_t dev __unused, int flags __unused, int devtype __unused,
                         struct proc *p) {
  lck_mtx_lock(&g_bt_host_lock);
  if (g_host.open) {
    lck_mtx_unlock(&g_bt_host_lock);
    return EBUSY;
  }
  g_host.open = true;
  g_host.closing = false;
  g_host.last_error = 0;
  orin_bt_host_stats[0] = 1U;
  lck_mtx_unlock(&g_bt_host_lock);
  printf("OrinBluetoothHost: /dev/%s opened by pid=%d\n", ORIN_BT_HOST_DEV_NAME, proc_pid(p));
  return 0;
}

static int rtk_host_close(dev_t dev __unused, int flags __unused, int devtype __unused,
                          struct proc *p __unused) {
  lck_mtx_lock(&g_bt_host_lock);
  g_host.closing = true;
  const bool was_ready = g_host.ready;
  g_host.ready = false;
  host_wake_readers_locked();
  wakeup(&g_host.host_rx_bytes);
  wakeup(&g_host.ready);
  g_host.open = false;
  g_host.closing = false;
  orin_bt_host_stats[0] = 0U;
  orin_bt_host_stats[1] = 0U;
  lck_mtx_unlock(&g_bt_host_lock);
  if (was_ready) {
    qbt_transport_power_result(false, ENETDOWN, "", 0U);
  }
  printf("OrinBluetoothHost: /dev/%s closed\n", ORIN_BT_HOST_DEV_NAME);
  return 0;
}

/* Daemon reads H4 TX bytes originating from bluetoothd (/dev/cu.BLTH). */
static int rtk_host_read(dev_t dev __unused, struct uio *uio, int ioflag) {
  uint8_t chunk[512];
  int error = 0;

  lck_mtx_lock(&g_bt_host_lock);
  while (qbt_transport_tx_pending() == 0U) {
    if (!g_host.open || g_host.closing) {
      lck_mtx_unlock(&g_bt_host_lock);
      return ENXIO;
    }
    if (ioflag & IO_NDELAY) {
      lck_mtx_unlock(&g_bt_host_lock);
      return EAGAIN;
    }
    error = msleep(&g_host.host_tx_bytes, &g_bt_host_lock, PZERO | PCATCH, "rtkbtrd", NULL);
    if (error) {
      lck_mtx_unlock(&g_bt_host_lock);
      return error;
    }
  }
  lck_mtx_unlock(&g_bt_host_lock);

  while (uio_resid(uio) > 0) {
    const uint32_t want = (uint32_t)MIN((user_ssize_t)sizeof(chunk), uio_resid(uio));
    const uint32_t got = qbt_transport_tx_take(chunk, want);
    if (got == 0U) break;
    error = uiomove((const char *)chunk, (int)got, uio);
    if (error) break;
    lck_mtx_lock(&g_bt_host_lock);
    g_host.host_tx_bytes += got;
    orin_bt_host_stats[2] = (uint32_t)g_host.host_tx_bytes;
    lck_mtx_unlock(&g_bt_host_lock);
  }
  return error;
}

/* Daemon writes H4 RX frames (Events/ACL from USB) to deliver to /dev/cu.BLTH. */
static int rtk_host_write(dev_t dev __unused, struct uio *uio, int ioflag __unused) {
  uint8_t chunk[512];
  int error = 0;

  while (uio_resid(uio) > 0) {
    const uint32_t want = (uint32_t)MIN((user_ssize_t)sizeof(chunk), uio_resid(uio));
    error = uiomove((char *)chunk, (int)want, uio);
    if (error) break;

    uint32_t off = 0U;
    unsigned retries = 0U;
    while (off < want) {
      const uint32_t taken = qbt_transport_receive(chunk + off, want - off);
      if (taken > 0U) {
        off += taken;
        lck_mtx_lock(&g_bt_host_lock);
        g_host.host_rx_bytes += taken;
        orin_bt_host_stats[3] = (uint32_t)g_host.host_rx_bytes;
        lck_mtx_unlock(&g_bt_host_lock);
        continue;
      }
      /* RX FIFO temporarily full while bluetoothd is active: back off briefly. */
      if (!qbt_transport_active() || ++retries > 50U) {
        lck_mtx_lock(&g_bt_host_lock);
        g_host.rx_drops += (want - off);
        orin_bt_host_stats[6] = (uint32_t)g_host.rx_drops;
        lck_mtx_unlock(&g_bt_host_lock);
        break;
      }
      lck_mtx_lock(&g_bt_host_lock);
      struct timespec pause = {0, 10 * 1000 * 1000};
      (void)msleep(&g_host.host_rx_bytes, &g_bt_host_lock, PZERO | PCATCH, "rtkbtwr", &pause);
      lck_mtx_unlock(&g_bt_host_lock);
    }
  }
  return error;
}

static int rtk_host_select(dev_t dev __unused, int which, void *wql, struct proc *p) {
  int ready = 0;
  lck_mtx_lock(&g_bt_host_lock);
  if (which == FREAD) {
    if (qbt_transport_tx_pending() > 0U || !g_host.open || g_host.closing) {
      ready = 1;
    } else {
      g_host.rsel_used = true;
      selrecord(p, &g_host.rsel, wql);
    }
  } else if (which == FWRITE) {
    ready = 1;
  }
  lck_mtx_unlock(&g_bt_host_lock);
  return ready;
}

static int rtk_host_ioctl(dev_t dev __unused, u_long cmd, caddr_t data,
                          int fflag __unused, struct proc *p __unused) {
  switch ((uint32_t)cmd) {
    case ORIN_BT_IOC_SET_READY: {
      struct orin_bt_ready_info info;
      memcpy(&info, data, sizeof(info));
      info.firmware[sizeof(info.firmware) - 1U] = '\0';

      lck_mtx_lock(&g_bt_host_lock);
      g_host.ready = (info.enabled != 0U && info.error == 0);
      g_host.last_error = info.error;
      g_host.speed = info.speed ? info.speed : ORIN_BT_NOMINAL_SPEED;
      g_host.fw_version = info.fw_version;
      g_host.have_bd_addr = info.have_bd_addr;
      if (info.have_bd_addr) {
        memcpy(g_host.bd_addr, info.bd_addr, sizeof(g_host.bd_addr));
      }
      strlcpy(g_host.firmware, info.firmware, sizeof(g_host.firmware));
      orin_bt_host_stats[1] = g_host.ready ? 1U : 0U;
      orin_bt_host_stats[7] = g_host.fw_version;
      wakeup(&g_host.ready);
      const uint32_t speed = g_host.speed;
      lck_mtx_unlock(&g_bt_host_lock);

      qbt_transport_power_result(info.enabled != 0U, info.error, info.firmware, speed);
      printf("OrinBluetoothHost: ready=%u err=%d fw=%s ver=0x%08x\n",
             info.enabled ? 1U : 0U, info.error, info.firmware, info.fw_version);
      return 0;
    }
    case ORIN_BT_IOC_GET_STATUS: {
      struct orin_bt_host_status st;
      memset(&st, 0, sizeof(st));
      lck_mtx_lock(&g_bt_host_lock);
      st.tty_active = qbt_transport_active() ? 1U : 0U;
      st.tx_pending = qbt_transport_tx_pending();
      st.power_seq = g_host.power_seq;
      st.power_want = g_host.power_want;
      st.host_rx_bytes = g_host.host_rx_bytes;
      st.host_tx_bytes = g_host.host_tx_bytes;
      lck_mtx_unlock(&g_bt_host_lock);
      memcpy(data, &st, sizeof(st));
      return 0;
    }
    default:
      return ENOTTY;
  }
}

static const struct cdevsw g_rtk_host_cdevsw = {
  .d_open = rtk_host_open,
  .d_close = rtk_host_close,
  .d_read = rtk_host_read,
  .d_write = rtk_host_write,
  .d_ioctl = rtk_host_ioctl,
  .d_stop = eno_stop,
  .d_reset = eno_reset,
  .d_ttys = NULL,
  .d_select = rtk_host_select,
  .d_mmap = eno_mmap,
  .d_strategy = eno_strat,
  .d_reserved_1 = eno_getc,
  .d_reserved_2 = eno_putc,
  .d_type = 0,
};

static bool rtk_host_make_node(void) {
  lck_mtx_lock(&g_bt_host_lock);
  if (g_host.major < 0) {
    g_host.major = cdevsw_add(-1, &g_rtk_host_cdevsw);
    if (g_host.major >= 0) {
      (void)cdevsw_setkqueueok(g_host.major, &g_rtk_host_cdevsw, 0);
    }
  }
  if (g_host.major >= 0 && !g_host.node) {
    g_host.node = devfs_make_node(makedev(g_host.major, 0), DEVFS_CHAR,
                                  UID_ROOT, GID_WHEEL, 0600, ORIN_BT_HOST_DEV_NAME);
  }
  const bool ok = (g_host.node != NULL);
  lck_mtx_unlock(&g_bt_host_lock);
  return ok;
}

static void rtk_host_node_thread(void *context __unused, wait_result_t res __unused) {
  unsigned tries = 0U;
  while (!rtk_host_make_node() && ++tries < 600U) {
    struct timespec pause = {0, 100 * 1000 * 1000};
    (void)msleep(&g_host.node, NULL, PZERO, "rtkbtnode", &pause);
  }
  printf("OrinBluetoothHost: /dev/%s %s after %u waits\n",
         ORIN_BT_HOST_DEV_NAME, g_host.node ? "ready" : "failed", tries);
  thread_terminate(current_thread());
}

/* Writable runtime sysctl OIDs (in .bss / __NATIVE_DATA, NOT __DATA_CONST and
 * without CTLFLAG_PERMANENT) replacing qbt_tty.c's XNU_KERNEL_PRIVATE linker-set
 * OIDs which XnuPrelink does not register into __DATA,__sysctl_set. */
static struct sysctl_oid g_qbt_boot_oid;
static struct sysctl_oid g_qbt_firmware_oid;
static struct sysctl_oid g_qbt_power_on_oid;

static int rtk_wait_ready_result(unsigned max_ticks_100ms) {
  lck_mtx_lock(&g_bt_host_lock);
  unsigned waited = 0U;
  while (!g_host.ready && g_host.last_error == 0 && waited < max_ticks_100ms) {
    struct timespec pause = {0, 100 * 1000 * 1000};
    const int err = msleep(&g_host.ready, &g_bt_host_lock, PZERO | PCATCH, "rtkbtctl", &pause);
    if (err && err != EWOULDBLOCK) {
      lck_mtx_unlock(&g_bt_host_lock);
      return -err;
    }
    waited++;
  }
  const int res = g_host.ready ? 0 : (g_host.last_error ? g_host.last_error : ETIMEDOUT);
  lck_mtx_unlock(&g_bt_host_lock);
  return res;
}

static int rtk_qbt_boot_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  int value = 0;
  if (!req->oldptr) return SYSCTL_OUT(req, &value, sizeof(value));
  const int res = rtk_wait_ready_result(150U);
  if (res < 0) return -res;
  value = res;
  return SYSCTL_OUT(req, &value, sizeof(value));
}

static int rtk_qbt_power_on_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  int result = 0;
  if (req->newptr) return EPERM;
  if (!req->oldptr) return SYSCTL_OUT(req, &result, sizeof(result));
  const int res = rtk_wait_ready_result(250U);
  if (res < 0) return -res;
  result = res;
  return SYSCTL_OUT(req, &result, sizeof(result));
}

static int rtk_qbt_firmware_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
  char fw[64];
  lck_mtx_lock(&g_bt_host_lock);
  strlcpy(fw, g_host.firmware, sizeof(fw));
  lck_mtx_unlock(&g_bt_host_lock);
  return SYSCTL_OUT(req, fw, strlen(fw) + 1U);
}

static void rtk_register_runtime_sysctl(struct sysctl_oid *oidp, const char *name,
                                        unsigned int kind,
                                        int (*handler) SYSCTL_HANDLER_ARGS,
                                        const char *fmt, const char *descr) {
  memset(oidp, 0, sizeof(*oidp));
  oidp->oid_parent = &sysctl__kern_children;
  oidp->oid_number = OID_AUTO;
  oidp->oid_kind = kind | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_OID2;
  oidp->oid_arg1 = NULL;
  oidp->oid_arg2 = 0;
  oidp->oid_name = name;
  oidp->oid_handler = handler;
  oidp->oid_fmt = fmt;
  oidp->oid_descr = descr;
  oidp->oid_version = SYSCTL_OID_VERSION;
  oidp->oid_refcnt = 0;
  sysctl_register_oid(oidp);
}

void orin_bluetooth_host_probe(void) {
  unsigned usb_enabled = 0U;
  unsigned bt_enabled = 1U; /* default-on when usb=1; opt-out via bluetooth=0 */
  PE_parse_boot_argn("usb", &usb_enabled, sizeof(usb_enabled));
  PE_parse_boot_argn("bluetooth", &bt_enabled, sizeof(bt_enabled));
  if (usb_enabled != 1U || bt_enabled == 0U) {
    return;
  }

  lck_mtx_lock(&g_bt_host_lock);
  if (g_host.started) {
    lck_mtx_unlock(&g_bt_host_lock);
    return;
  }
  g_host.started = true;
  lck_mtx_unlock(&g_bt_host_lock);

  const struct qbt_transport_ops ops = {
    .context = NULL,
    .wake = rtk_transport_wake,
    .power = rtk_transport_power,
  };
  const int rc = qbt_transport_init(&ops);
  if (rc != 0) {
    printf("OrinBluetoothHost: qbt_transport_init failed (%d)\n", rc);
    return;
  }

  /* Register writable runtime kern.qbt_* OIDs for BlueTool and diagnostics. */
  rtk_register_runtime_sysctl(&g_qbt_boot_oid, "qbt_boot", CTLTYPE_INT,
                              rtk_qbt_boot_sysctl, "I",
                              "Orin RTL8852BE Bluetooth bring-up result");
  rtk_register_runtime_sysctl(&g_qbt_firmware_oid, "qbt_firmware", CTLTYPE_STRING,
                              rtk_qbt_firmware_sysctl, "A",
                              "Orin RTL8852BE Bluetooth firmware label");
  rtk_register_runtime_sysctl(&g_qbt_power_on_oid, "qbt_power_on", CTLTYPE_INT,
                              rtk_qbt_power_on_sysctl, "I",
                              "Orin RTL8852BE Bluetooth startup request");

  thread_t pwr_thread = THREAD_NULL;
  if (kernel_thread_start(rtk_power_worker, NULL, &pwr_thread) == KERN_SUCCESS) {
    thread_deallocate(pwr_thread);
  }

  if (!rtk_host_make_node()) {
    thread_t node_thread = THREAD_NULL;
    if (kernel_thread_start(rtk_host_node_thread, NULL, &node_thread) == KERN_SUCCESS) {
      thread_deallocate(node_thread);
    }
  }
  printf("OrinBluetoothHost: initialized (/dev/cu.BLTH <-> /dev/%s)\n", ORIN_BT_HOST_DEV_NAME);
}

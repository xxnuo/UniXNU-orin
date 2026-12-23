/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ORIN_BLUETOOTH_IOCTL_H
#define ORIN_BLUETOOTH_IOCTL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ORIN_BT_HOST_DEV_NAME "rtkbt_host"
#define ORIN_BT_HOST_DEV_PATH "/dev/rtkbt_host"

/* Default H4 nominal speed reported to qbt_tty (/dev/cu.BLTH) and BlueTool. */
#define ORIN_BT_NOMINAL_SPEED 3200000U

struct orin_bt_ready_info {
  uint32_t enabled;       /* 1 = controller ready, 0 = down */
  int32_t error;          /* 0 on success, positive errno on failure */
  uint32_t speed;         /* nominal H4 line speed (3200000) */
  uint32_t fw_version;    /* Realtek fw_version (e.g. 0xdac834ce) */
  uint8_t bd_addr[6];     /* hardware BD_ADDR (LSB first, HCI order) */
  uint8_t have_bd_addr;   /* 1 if bd_addr is valid */
  uint8_t reserved;
  char firmware[64];      /* NUL-terminated build label for kern.qbt_firmware */
};

struct orin_bt_host_status {
  uint32_t tty_active;    /* 1 if /dev/cu.BLTH is open and active */
  uint32_t tx_pending;    /* bytes queued from bluetoothd -> USB daemon */
  uint32_t power_seq;     /* monotonic count of power_on/off requests */
  uint32_t power_want;    /* 0 = none, 1 = on, 2 = off */
  uint64_t host_rx_bytes; /* daemon -> kernel -> /dev/cu.BLTH */
  uint64_t host_tx_bytes; /* /dev/cu.BLTH -> kernel -> daemon */
};

/* Explicit Darwin/BSD _IOW/_IOR encodings matching <sys/ioccom.h> so host tests
 * on Linux and arm64e Darwin kernel/userspace share identical ioctl numbers. */
#define ORIN_BT_IOC_IN  0x80000000U
#define ORIN_BT_IOC_OUT 0x40000000U
#define ORIN_BT_IOC(dir, group, num, len) \
  ((uint32_t)((dir) | (((uint32_t)(len) & 0x1fffU) << 16) | ((uint32_t)(group) << 8) | (uint32_t)(num)))

#define ORIN_BT_IOC_SET_READY  ORIN_BT_IOC(ORIN_BT_IOC_IN,  'R', 1U, sizeof(struct orin_bt_ready_info))
#define ORIN_BT_IOC_GET_STATUS ORIN_BT_IOC(ORIN_BT_IOC_OUT, 'R', 2U, sizeof(struct orin_bt_host_status))

#ifdef __cplusplus
}
#endif

#endif /* ORIN_BLUETOOTH_IOCTL_H */

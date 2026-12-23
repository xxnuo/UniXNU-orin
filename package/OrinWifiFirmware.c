/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* VFS firmware reader for Jetson AGX Orin RTL8852BE Wi-Fi 6.
 * Loads /private/var/ngpu/firmware/rtw89/{rtw8852b_fw-1.bin,rtw8852b_fw.bin,join.txt}
 * once the Data addon has been installed (native_gpu_addon_stage >= 1). */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <sys/uio.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <IOKit/IOLib.h>

#define ORIN_WIFI_FIRMWARE_ROOT "/private/var/ngpu/firmware/rtw89"

extern volatile int native_gpu_addon_stage __attribute__((weak_import));

int orin_wifi_firmware_read(const char *name, uint8_t **data, size_t *size) {
  if (!name || !data || !size) return EINVAL;
  *data = NULL;
  *size = 0;

  /* Strip optional directory prefix (rtw89 passes "rtw89/rtw8852b_fw-1.bin"). */
  const char *base = name;
  for (const char *p = name; *p; ++p) {
    if (*p == '/') base = p + 1;
  }
  if (strcmp(base, "rtw8852b_fw-1.bin") != 0 &&
      strcmp(base, "rtw8852b_fw.bin") != 0 &&
      strcmp(base, "join.txt") != 0) {
    return ENOENT;
  }
  if (&native_gpu_addon_stage && native_gpu_addon_stage < 1) {
    return EAGAIN;
  }

  char path[160];
  snprintf(path, sizeof(path), "%s/%s", ORIN_WIFI_FIRMWARE_ROOT, base);
  vfs_context_t ctx = vfs_context_kernel();
  vnode_t vp = NULL;
  int error = vnode_open(path, FREAD, 0, 0, &vp, ctx);
  uint8_t *buffer = NULL;
  size_t length = 0;
  if (!error) {
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_data_size);
    error = vnode_getattr(vp, &va, ctx);
    if (!error && (vnode_vtype(vp) != VREG || !va.va_data_size || va.va_data_size > 4u * 1024u * 1024u)) {
      error = EINVAL;
    }
    if (!error) {
      length = (size_t)va.va_data_size;
      buffer = (uint8_t *)IOMallocData(length);
      if (!buffer) {
        error = ENOMEM;
      } else {
        int resid = 0;
        error = vn_rdwr(UIO_READ, vp, (caddr_t)buffer, (int)length, 0, UIO_SYSSPACE,
                        IO_NOAUTH, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
        if (!error && resid) error = EIO;
      }
    }
  }
  if (vp) vnode_close(vp, FREAD, ctx);
  if (error) {
    if (buffer) IOFreeData(buffer, length);
    return error;
  }
  *data = buffer;
  *size = length;
  return 0;
}

/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef LX_LINUX_IOPOLL_H
#define LX_LINUX_IOPOLL_H

#include <linux/errno.h>
#include <linux/delay.h>
#include <linux/ktime.h>

#define read_poll_timeout_atomic(op, val, cond, delay_us, timeout_us, delay_before_read, args...) \
({ \
	u64 __timeout_us = (timeout_us); \
	unsigned long __delay_us = (delay_us); \
	u64 __start_ns = lx_now_ns(); \
	if ((delay_before_read) && __delay_us) \
		udelay(__delay_us); \
	for (;;) { \
		(val) = op(args); \
		if (cond) \
			break; \
		if (__timeout_us && (lx_now_ns() - __start_ns) >= __timeout_us * 1000ULL) { \
			(val) = op(args); \
			break; \
		} \
		if (__delay_us) \
			udelay(__delay_us); \
		else \
			udelay(1); \
	} \
	(cond) ? 0 : -ETIMEDOUT; \
})

#define read_poll_timeout(op, val, cond, sleep_us, timeout_us, sleep_before_read, args...) \
({ \
	u64 __timeout_us = (timeout_us); \
	unsigned long __sleep_us = (sleep_us); \
	u64 __start_ns = lx_now_ns(); \
	if ((sleep_before_read) && __sleep_us) \
		usleep_range(__sleep_us, __sleep_us + (__sleep_us >> 2) + 1); \
	for (;;) { \
		(val) = op(args); \
		if (cond) \
			break; \
		if (__timeout_us && (lx_now_ns() - __start_ns) >= __timeout_us * 1000ULL) { \
			(val) = op(args); \
			break; \
		} \
		if (__sleep_us >= 1000) \
			msleep((unsigned int)(__sleep_us / 1000)); \
		else if (__sleep_us) \
			udelay(__sleep_us); \
		else \
			udelay(1); \
	} \
	(cond) ? 0 : -ETIMEDOUT; \
})

#endif /* LX_LINUX_IOPOLL_H */

/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef LX_LINUX_SORT_H
#define LX_LINUX_SORT_H

#include <linux/types.h>

typedef int (*cmp_func_t)(const void *, const void *);
typedef void (*swap_func_t)(void *, void *, int);

void sort(void *base, size_t num, size_t size, cmp_func_t cmp_func, swap_func_t swap_func);

#endif /* LX_LINUX_SORT_H */

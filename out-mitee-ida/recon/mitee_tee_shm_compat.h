/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MITEE_TEE_SHM_COMPAT_H
#define _MITEE_TEE_SHM_COMPAT_H
#include <linux/tee_core.h>
int mitee_tee_shm_get_fd(struct tee_shm *shm);
#endif

/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MCA_FG_LIFECYCLE_H_
#define _MCA_FG_LIFECYCLE_H_

/* May sleep; call outside fuel-gauge callbacks before releasing data. */
int platform_fg_ic_ops_unregister(unsigned int ic_role, void *data);

#endif

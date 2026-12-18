/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MCA_WIRELESS_LIFECYCLE_H_
#define _MCA_WIRELESS_LIFECYCLE_H_

/* May sleep; call outside wireless callbacks before freeing provider data. */
int platform_class_wireless_unregister_ops(unsigned int role, void *data);

#endif

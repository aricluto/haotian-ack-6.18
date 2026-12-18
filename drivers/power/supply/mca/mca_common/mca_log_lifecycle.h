/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MCA_LOG_LIFECYCLE_H_
#define _MCA_LOG_LIFECYCLE_H_

/* May sleep; call outside charge-log callbacks before freeing private data. */
int mca_log_charge_log_unregister(unsigned int type, void *data);

#endif

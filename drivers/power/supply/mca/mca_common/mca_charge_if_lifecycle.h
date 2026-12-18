/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MCA_CHARGE_IF_LIFECYCLE_H_
#define _MCA_CHARGE_IF_LIFECYCLE_H_

/* May sleep; do not call from a charge-interface callback. */
int mca_charge_if_ops_unregister(const char *type_name, void *data);

#endif

/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MCA_QC_LIFECYCLE_H_
#define _MCA_QC_LIFECYCLE_H_

struct protocol_class_qc_ops;

/* May sleep; drain provider callbacks before freeing their private data. */
int protocol_class_qc_unregister_ops(unsigned int port_num,
				     struct protocol_class_qc_ops *ops, void *data);

#endif

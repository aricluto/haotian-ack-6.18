/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MCA_PROTOCOL_LIFECYCLE_H_
#define _MCA_PROTOCOL_LIFECYCLE_H_

struct adapter_protocol_class_ops;

/* May sleep; call outside protocol callbacks before freeing provider data. */
int protocol_class_unregister_ops(unsigned int protocol,
				  struct adapter_protocol_class_ops *ops,
				  void *data);

#endif

/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MCA_BC12_LIFECYCLE_H_
#define _MCA_BC12_LIFECYCLE_H_

struct platform_bc12_class_ops;

/* May sleep; drain callbacks before releasing a provider's private data. */
int platform_bc12_class_ops_unregister(unsigned int role,
				       struct platform_bc12_class_ops *ops,
				       void *data);

#endif

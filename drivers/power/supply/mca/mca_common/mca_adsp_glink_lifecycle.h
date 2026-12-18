/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MCA_ADSP_GLINK_LIFECYCLE_H_
#define _MCA_ADSP_GLINK_LIFECYCLE_H_

struct mca_adsp_glink_ops;

/* May sleep; call outside glink callbacks before freeing private data. */
int mca_adsp_glink_unregister_ops(struct mca_adsp_glink_ops *ops, void *priv);
int mca_adsp_glink_qbg_unregister_ops(struct mca_adsp_glink_ops *ops, void *priv);

#endif

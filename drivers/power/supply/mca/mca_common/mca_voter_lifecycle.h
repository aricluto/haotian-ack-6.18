/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MCA_VOTER_LIFECYCLE_H_
#define _MCA_VOTER_LIFECYCLE_H_

/* May sleep; call outside voter callbacks before releasing provider data. */
void mca_detach_votables(void *data);

#endif

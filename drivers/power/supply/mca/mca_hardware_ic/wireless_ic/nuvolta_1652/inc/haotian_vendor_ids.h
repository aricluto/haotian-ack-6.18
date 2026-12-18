/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _HAOTIAN_NUVOLTA_VENDOR_IDS_H_
#define _HAOTIAN_NUVOLTA_VENDOR_IDS_H_

/* Haotian OS4 DT/vendor IDs differ from the imported MCA internal enum. */
static inline int haotian_nuvolta_local_vendor(int vendor)
{
	switch (vendor) {
	case 1:
		return WLS_CHIP_VENDOR_FUDA1651;
	case 2:
		return WLS_CHIP_VENDOR_FUDA1665;
	case 3:
		return WLS_CHIP_VENDOR_FUDA1661;
	default:
		return vendor;
	}
}

#endif

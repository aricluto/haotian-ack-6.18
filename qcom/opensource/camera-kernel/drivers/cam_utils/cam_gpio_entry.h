/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CAM_GPIO_ENTRY_H
#define CAM_GPIO_ENTRY_H

struct cam_gpio_entry {
	unsigned int gpio;
	unsigned long flags;
	const char *label;
};

#endif

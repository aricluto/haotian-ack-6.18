/* SPDX-License-Identifier: GPL-2.0-only */
/* Haotian stock ioctl payloads; fixed alignment also applies to compat callers. */
#ifndef _MITEE_TUI_UAPI_H
#define _MITEE_TUI_UAPI_H

#include <linux/ioctl.h>
#include <linux/types.h>

#define MITEE_TUI_IO_NOTIFY _IO('t', 1)
#define MITEE_TUI_IO_WAITCMD _IO('t', 2)
#define MITEE_TUI_IO_ACK _IO('t', 3)
#define MITEE_TUI_IO_CLOSE _IO('t', 4)
#define MITEE_TUI_IO_CANCEL _IO('t', 5)
#define MITEE_TUI_IO_REGISTER _IO('t', 6)
#define MITEE_TUI_IO_ALLOC _IO('t', 7)
#define MITEE_TUI_IO_FREE _IO('t', 8)

struct mitee_tui_command {
	__u32 id;
};

struct mitee_tui_response {
	__u32 id;
	__u32 return_code;
	union {
		struct {
			__u32 width;
			__u32 height;
			__u32 dpi;
		} resolution;
		struct {
			__u8 name[16];
			__s32 fd;
			__s32 id;
			__aligned_u64 size;
		} font;
	} data;
};

struct mitee_tui_ack_buffer {
	__aligned_u64 pointer;
	__aligned_u64 size;
};

struct mitee_tui_alloc {
	__u8 name[16];
	__aligned_u64 size;
	__u32 flags;
	__s32 id;
	__s32 fd;
	__u32 reserved;
};
#endif

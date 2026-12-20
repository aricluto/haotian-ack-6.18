#ifndef _FAKE_UUID_H
#define _FAKE_UUID_H
#include <linux/types.h>
#define UUID_SIZE 16
typedef struct {
	u8 b[UUID_SIZE];
} uuid_t;
#endif

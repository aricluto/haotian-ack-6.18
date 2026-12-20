#ifndef _FAKE_JIFFIES_H
#define _FAKE_JIFFIES_H
#include <linux/types.h>
static inline unsigned long msecs_to_jiffies(const unsigned int m)
{
	return (unsigned long)m;
}
#endif

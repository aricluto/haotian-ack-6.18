#ifndef _FAKE_UACCESS_H
#define _FAKE_UACCESS_H
#include <string.h>
#ifndef __user
#define __user
#endif
unsigned long hosttest_copy_from_user(void *to, const void *from, unsigned long n)
	__attribute__((weak));
unsigned long hosttest_copy_to_user(void *to, const void *from, unsigned long n)
	__attribute__((weak));
static inline unsigned long copy_from_user(void *to, const void *from,
					   unsigned long n)
{
	if (hosttest_copy_from_user)
		return hosttest_copy_from_user(to, from, n);
	memcpy(to, from, n);
	return 0;
}
static inline unsigned long copy_to_user(void *to, const void *from,
					 unsigned long n)
{
	if (hosttest_copy_to_user)
		return hosttest_copy_to_user(to, from, n);
	memcpy(to, from, n);
	return 0;
}
#endif

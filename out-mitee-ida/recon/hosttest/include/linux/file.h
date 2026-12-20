#ifndef _FAKE_FILE_H
#define _FAKE_FILE_H
#include <linux/fs.h>

int hosttest_get_unused_fd_flags(unsigned flags) __attribute__((weak));
void hosttest_put_unused_fd(unsigned int fd) __attribute__((weak));
void hosttest_fd_install(unsigned int fd, struct file *file)
	__attribute__((weak));

static inline int get_unused_fd_flags(unsigned flags)
{
	if (hosttest_get_unused_fd_flags)
		return hosttest_get_unused_fd_flags(flags);
	return 100;
}

static inline void put_unused_fd(unsigned int fd)
{
	if (hosttest_put_unused_fd)
		hosttest_put_unused_fd(fd);
}

static inline void fd_install(unsigned int fd, struct file *file)
{
	if (hosttest_fd_install)
		hosttest_fd_install(fd, file);
}
#endif

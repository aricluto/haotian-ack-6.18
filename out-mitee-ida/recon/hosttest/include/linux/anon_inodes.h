#ifndef _FAKE_ANON_INODES_H
#define _FAKE_ANON_INODES_H
#include <stdlib.h>
#include <linux/fs.h>

struct file *hosttest_anon_inode_getfile(const char *name,
					 const struct file_operations *fops,
					 void *priv, int flags)
	__attribute__((weak));

static inline struct file *anon_inode_getfile(const char *name,
					      const struct file_operations *fops,
					      void *priv, int flags)
{
	struct file *file;

	if (hosttest_anon_inode_getfile)
		return hosttest_anon_inode_getfile(name, fops, priv, flags);
	file = calloc(1, sizeof(*file));
	if (!file)
		return (void *)(long)-12;
	file->f_op = fops;
	file->private_data = priv;
	file->f_name = name;
	file->f_flags = flags;
	return file;
}
#endif

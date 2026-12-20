#ifndef _FAKE_FS_H
#define _FAKE_FS_H
#include <linux/errno.h>
#include <linux/types.h>

struct module;
struct cdev;
struct poll_table_struct;
struct vm_area_struct;

struct inode {
	struct cdev *i_cdev;
};

struct path {
	void *dummy;
};

struct file {
	void *private_data;
	struct path f_path;
	const struct file_operations *f_op;
	const char *f_name;
	int f_flags;
};

struct file *get_file_rcu(struct file **f);
void fput(struct file *f);

int hosttest_alloc_chrdev_region(dev_t *dev, unsigned baseminor,
				 unsigned count, const char *name)
	__attribute__((weak));
void hosttest_unregister_chrdev_region(dev_t from, unsigned count)
	__attribute__((weak));

static inline int alloc_chrdev_region(dev_t *dev, unsigned baseminor,
				      unsigned count, const char *name)
{
	static unsigned next_major = 240;

	if (hosttest_alloc_chrdev_region)
		return hosttest_alloc_chrdev_region(dev, baseminor, count, name);
	*dev = (next_major++ << 8) | baseminor;
	return 0;
}

static inline void unregister_chrdev_region(dev_t from, unsigned count)
{
	if (hosttest_unregister_chrdev_region)
		hosttest_unregister_chrdev_region(from, count);
}

struct file_operations {
	struct module *owner;
	__poll_t (*poll)(struct file *, struct poll_table_struct *);
	long (*unlocked_ioctl)(struct file *, unsigned int, unsigned long);
	long (*compat_ioctl)(struct file *, unsigned int, unsigned long);
	int (*mmap)(struct file *, struct vm_area_struct *);
	int (*open)(struct inode *, struct file *);
	int (*release)(struct inode *, struct file *);
};

static inline long compat_ptr_ioctl(struct file *file, unsigned int cmd,
				    unsigned long arg)
{
	(void)file;
	(void)cmd;
	(void)arg;
	return -EINVAL;
}
#endif

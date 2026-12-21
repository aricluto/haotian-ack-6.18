// SPDX-License-Identifier: GPL-2.0-only
/*
 * unfairmem - adjust the min watermark for important tasks.
 *
 * Ported from the stock Android 6.6 module (unfairmem.ko, author huzhongyang)
 * to ACK 6.18.39.  The stock module compares the PID array against the raw
 * 6.6 task_struct offset 1560 (SP_EL0 + 0x618), which is task_struct->pid;
 * the 6.18 port uses current->pid directly (see pahole of vmlinux).
 */
#include <linux/module.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/sched.h>
#include <trace/hooks/mm.h>
#include <trace/hooks/vmscan.h>

#define MIMEM_MAX_PIDS	6

static int boost_flag;
static int pid_array[MIMEM_MAX_PIDS];
static int msf_pid;
static struct proc_dir_entry *mimem_rootdir;

/* Contiguous non-zero PID list, same semantics as the stock unrolled checks. */
static bool mimem_pid_match(int pid)
{
	int i;

	for (i = 0; i < MIMEM_MAX_PIDS; i++) {
		int p = READ_ONCE(pid_array[i]);

		if (!p)
			break;
		if (p == pid)
			return true;
	}
	return false;
}

static void mi_get_page_wmark_boost(void *data, unsigned int alloc_flags,
				    unsigned long *page_wmark)
{
	int flag = READ_ONCE(boost_flag);

	if ((unsigned int)(flag - 1) <= 1 && mimem_pid_match(current->pid)) {
		/* stock: wmark -= wmark >> (flag == 1 ? 2 : 3) */
		*page_wmark -= *page_wmark >> (flag == 1 ? 2 : 3);
		return;
	}

	/* stock: default path adds 12.5% to the watermark */
	*page_wmark += *page_wmark >> 3;
}

static void try_shrink_skip(void *data, gfp_t gfp_mask, int nid,
			    struct mem_cgroup *memcg, int priority, bool *bypass)
{
	int flag = READ_ONCE(boost_flag);

	if ((unsigned int)(flag - 1) <= 1 && mimem_pid_match(current->pid))
		*bypass = true;
}

static int mimem_scene_show(struct seq_file *m, void *v);
static int mimem_sf_pid_show(struct seq_file *m, void *v);

static int mimem_scene_open(struct inode *inode, struct file *file)
{
	return single_open(file, mimem_scene_show, NULL);
}

static int mimem_scene_show(struct seq_file *m, void *v)
{
	int i;

	seq_printf(m, "BOOST_SCENE: %d\n", READ_ONCE(boost_flag));
	seq_printf(m, "%lu PID Array:\n", (unsigned long)MIMEM_MAX_PIDS);
	for (i = 0; i < MIMEM_MAX_PIDS; i++) {
		int p = READ_ONCE(pid_array[i]);

		if (!p)
			break;
		seq_printf(m, "%d ", p);
	}
	seq_printf(m, "\n");
	return 0;
}

static ssize_t mimem_scene_write(struct file *file, const char __user *ubuf,
				 size_t count, loff_t *ppos)
{
	char s[128];
	int flag, pids[MIMEM_MAX_PIDS - 1] = { 0 };
	int n;

	if (count > sizeof(s) - 2)
		return -ENOSPC;

	memset(s, 0, sizeof(s));
	if (copy_from_user(s, ubuf, count))
		return -EFAULT;
	s[count] = '\0';

	if (sscanf(s, "%d", &flag) != 1)
		return -EINVAL;

	WRITE_ONCE(boost_flag, flag);
	if (READ_ONCE(msf_pid))
		WRITE_ONCE(pid_array[0], READ_ONCE(msf_pid));

	if ((unsigned int)(flag - 1) <= 1) {
		int i;

		memset(pid_array, 0, sizeof(pid_array));
		WRITE_ONCE(pid_array[0], READ_ONCE(msf_pid));

		n = sscanf(s, "%d %d %d %d %d %d", &flag, &pids[0], &pids[1],
			   &pids[2], &pids[3], &pids[4]);
		if (n <= 1) {
			WRITE_ONCE(boost_flag, 0);
			pr_info("unfair_mem: set /proc/mi_mem_engine/scene_tid  failed\n");
			return -EINVAL;
		}
		WRITE_ONCE(boost_flag, flag);
		for (i = 0; i < MIMEM_MAX_PIDS - 1; i++)
			WRITE_ONCE(pid_array[i + 1], pids[i]);
	}

	return count;
}

static int mimem_sf_pid_open(struct inode *inode, struct file *file)
{
	return single_open(file, mimem_sf_pid_show, NULL);
}

static ssize_t mimem_sf_pid_write(struct file *file, const char __user *ubuf,
				  size_t count, loff_t *ppos)
{
	char s[128];
	int pid;

	if (count > sizeof(s) - 2)
		return -ENOSPC;

	memset(s, 0, sizeof(s));
	if (copy_from_user(s, ubuf, count))
		return -EFAULT;
	s[count] = '\0';

	if (sscanf(s, "%d", &pid) != 1)
		return -EINVAL;

	WRITE_ONCE(msf_pid, pid);
	return count;
}

static int mimem_sf_pid_show(struct seq_file *m, void *v)
{
	seq_printf(m, "surfaceflinger PID :\n");
	seq_printf(m, "%d ", READ_ONCE(msf_pid));
	seq_printf(m, "\n");
	return 0;
}

static const struct proc_ops scene_tid_proc_fops = {
	.proc_open	= mimem_scene_open,
	.proc_read	= seq_read,
	.proc_write	= mimem_scene_write,
	.proc_lseek	= seq_lseek,
	.proc_release	= single_release,
};

static const struct proc_ops sf_pid_proc_fops = {
	.proc_open	= mimem_sf_pid_open,
	.proc_read	= seq_read,
	.proc_write	= mimem_sf_pid_write,
	.proc_lseek	= seq_lseek,
	.proc_release	= single_release,
};

static int __init unfair_mem_init(void)
{
	int ret;

	pr_info("in %s\n", __func__);
	WRITE_ONCE(boost_flag, 0);

	ret = register_trace_android_vh_get_page_wmark(mi_get_page_wmark_boost, NULL);
	if (ret)
		return ret;
	ret = register_trace_android_vh_shrink_slab_bypass(try_shrink_skip, NULL);
	if (ret)
		goto err_shrink;

	mimem_rootdir = proc_mkdir("mi_mem_engine", NULL);
	if (!mimem_rootdir) {
		pr_info("unfair_mem: create /proc/mi_mem_engine failed\n");
		ret = -ENOMEM;
		goto err_dir;
	}
	if (!proc_create("scene_tid", 0664, mimem_rootdir, &scene_tid_proc_fops)) {
		pr_info("unfair_mem: create /proc/mi_mem_engine/scene_tid failed\n");
		ret = -ENOMEM;
		goto err_scene;
	}
	if (!proc_create("sf_pid", 0664, mimem_rootdir, &sf_pid_proc_fops)) {
		pr_info("unfair_mem: create /proc/mi_mem_engine/sf_pid failed\n");
		ret = -ENOMEM;
		goto err_sfpid;
	}
	return 0;

err_sfpid:
	remove_proc_entry("scene_tid", mimem_rootdir);
err_scene:
	remove_proc_entry("mi_mem_engine", NULL);
	mimem_rootdir = NULL;
err_dir:
	unregister_trace_android_vh_shrink_slab_bypass(try_shrink_skip, NULL);
err_shrink:
	unregister_trace_android_vh_get_page_wmark(mi_get_page_wmark_boost, NULL);
	return ret;
}

static void __exit unfair_mem_exit(void)
{
	unregister_trace_android_vh_shrink_slab_bypass(try_shrink_skip, NULL);
	unregister_trace_android_vh_get_page_wmark(mi_get_page_wmark_boost, NULL);
	if (mimem_rootdir) {
		remove_proc_entry("sf_pid", mimem_rootdir);
		remove_proc_entry("scene_tid", mimem_rootdir);
		remove_proc_entry("mi_mem_engine", NULL);
		mimem_rootdir = NULL;
	}
	pr_info("in %s\n", __func__);
}

module_init(unfair_mem_init);
module_exit(unfair_mem_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("huzhongyang");
MODULE_DESCRIPTION("A moudle to adjust min watermark for important task.");
MODULE_INFO(staging, "Y");

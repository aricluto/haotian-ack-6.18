// SPDX-License-Identifier: GPL-2.0-only
/*
 * perf_helper - Xiaomi performance / scheduling helper.
 *
 * Ported from the stock Android 6.6 module (perf_helper.ko, depends=sched-walt)
 * to ACK 6.18.39.  Sources used: reversed/perf_helper.c + .strings.txt and the
 * stock disassembly (stock-modules/perf_helper.ko).
 *
 * ACK 6.18 adaptations:
 *  - removed 6.6-only helpers: __get_task_comm -> get_task_comm(),
 *    kmalloc_trace -> kmalloc(), fortify_panic -> __fortify_panic (compiler
 *    emitted), raw_read_lock(tasklist_lock) -> read_lock()
 *  - walt_rq.skip_mvp is NOT exported by sched-walt in 6.18, so the
 *    tick_entry write of walt_rq.skip_mvp is intentionally omitted (see
 *    STATUS.md); no other walt ABI is touched
 *  - per-task long-running timestamp lives in android_vendor_data1[63]
 *    (walt_task_struct occupies bytes 0..439, mi_reclaim uses slot 62),
 *    verified with a compile-time assert and pahole
 *  - struct cftype callbacks use 6.18 signatures (read_u64 / write with
 *    struct kernfs_open_file); cgroup_rm_cftypes() on module exit
 *  - sysfs kobjects use the module kobject as parent, matching stock
 *    (&__this_module.mkobj.kobj)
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
#include <linux/sched/task.h>
#include <linux/sched/signal.h>
#include <linux/sched/clock.h>
#include <linux/sched/walt.h>

extern u64 walt_sched_clock(void);
#include <kernel/sched/sched.h>
#include <linux/preempt.h>
#include <linux/spinlock.h>
#include <linux/mutex.h>
#include <linux/list.h>
#include <linux/timekeeping.h>
#include <linux/rtc.h>
#include <linux/string.h>
#include <linux/kthread.h>
#include <linux/pm_wakeup.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/cgroup.h>
#include <linux/memcontrol.h>
#include <linux/cpumask.h>
#include <linux/rcupdate.h>
#include <linux/freezer.h>
#include <linux/swap.h>
#include <linux/atomic.h>
#include <linux/err.h>
#include <linux/wait.h>
#include <trace/hooks/mm.h>
#include <trace/hooks/vmscan.h>
#include <trace/hooks/sched.h>

#define PERF_HELPER_TS_SLOT	63
static_assert(sizeof(struct walt_task_struct) <= PERF_HELPER_TS_SLOT * sizeof(u64));
static_assert(PERF_HELPER_TS_SLOT <
	      ARRAY_SIZE(((struct task_struct *)0)->android_vendor_data1));

static inline u64 *perf_task_ts(struct task_struct *p)
{
	return &p->android_vendor_data1[PERF_HELPER_TS_SLOT];
}

/* ------------------------------------------------------------------ */
/* /proc/perflock_records                                             */
/* ------------------------------------------------------------------ */

#define PLR_MAX_RECORDS		2048
#define PLR_STR_LEN		128

struct perflock_record_entry {
	char msg[PLR_STR_LEN];
	struct timespec64 ts;
};

static struct perflock_record_entry plr_buff[PLR_MAX_RECORDS];
static raw_spinlock_t plr_lock;
static int plr_num;		/* number of valid records, capped at 2048 */
static int index_head;		/* oldest record index once full */
static int index_tail;		/* last written record index */
static int plr_write_idx;	/* next write slot */

static int perflock_records_open(struct inode *inode, struct file *file);

static void perflock_rec_print(struct seq_file *m,
			       struct perflock_record_entry *e)
{
	struct rtc_time tm;

	rtc_time64_to_tm(e->ts.tv_sec, &tm);
	seq_printf(m, "%d-%02d-%02d %02d:%02d:%02d UTC { %s }\n",
		   tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
		   tm.tm_hour, tm.tm_min, tm.tm_sec, e->msg);
}

static int perflock_records_show(struct seq_file *m, void *v)
{
	unsigned long flags;
	int i;

	raw_spin_lock_irqsave(&plr_lock, flags);
	if (plr_num <= PLR_MAX_RECORDS - 1) {
		for (i = 0; i < plr_num; i++)
			perflock_rec_print(m, &plr_buff[i]);
	} else {
		for (i = index_head; i < PLR_MAX_RECORDS; i++)
			perflock_rec_print(m, &plr_buff[i]);
		if (index_head > index_tail) {
			for (i = 0; i <= index_tail; i++)
				perflock_rec_print(m, &plr_buff[i]);
		}
	}
	raw_spin_unlock_irqrestore(&plr_lock, flags);
	return 0;
}

static int perflock_records_open(struct inode *inode, struct file *file)
{
	return single_open(file, perflock_records_show, NULL);
}

static ssize_t perflock_records_write(struct file *file,
				      const char __user *ubuf,
				      size_t count, loff_t *ppos)
{
	char buf[PLR_STR_LEN + 1];
	struct perflock_record_entry *e;
	unsigned long flags;
	int idx;

	if (count > PLR_STR_LEN)
		return -EINVAL;
	memset(buf, 0, sizeof(buf));
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	if (!raw_spin_trylock_irqsave(&plr_lock, flags))
		return count;
	if (plr_write_idx < 0 || plr_write_idx >= PLR_MAX_RECORDS) {
		raw_spin_unlock_irqrestore(&plr_lock, flags);
		return count;
	}
	idx = plr_write_idx;
	index_tail = idx;
	e = &plr_buff[idx];
	ktime_get_real_ts64(&e->ts);
	plr_write_idx = idx + 1;
	if (plr_write_idx >= PLR_MAX_RECORDS)
		plr_write_idx = 0;
	snprintf(e->msg, sizeof(e->msg), "%s", buf);
	if (++plr_num >= PLR_MAX_RECORDS) {
		plr_num = PLR_MAX_RECORDS;
		index_head = (index_tail + 1 <= PLR_MAX_RECORDS - 1) ?
			     index_tail + 1 : 0;
	}
	raw_spin_unlock_irqrestore(&plr_lock, flags);
	return count;
}

/* ------------------------------------------------------------------ */
/* /proc/kswapd_pid, /proc/kcompactd_pid, /proc/sfui_pid, /proc/sfre_pid */
/* ------------------------------------------------------------------ */

static int pid_pid_show_common(struct seq_file *m, const char *name,
			       size_t len, bool need_mm)
{
	struct task_struct *p;
	int pid = 0;

	read_lock(&tasklist_lock);
	for_each_process(p) {
		if (!!p->mm != need_mm)
			continue;
		if (!strncmp(p->comm, name, len)) {
			pid = p->pid;
			break;
		}
	}
	read_unlock(&tasklist_lock);
	seq_printf(m, "%d", pid);
	return 0;
}

static int kswapd_pid_show(struct seq_file *m, void *v)
{
	return pid_pid_show_common(m, "kswapd0", 7, false);
}

static int kcompactd_pid_show(struct seq_file *m, void *v)
{
	return pid_pid_show_common(m, "kcompactd0", 10, false);
}

static int sfui_pid_show(struct seq_file *m, void *v)
{
	return pid_pid_show_common(m, "surfaceflinger", 14, true);
}

static int sfre_pid_show(struct seq_file *m, void *v)
{
	struct task_struct *p, *t;
	int pid = 0;

	read_lock(&tasklist_lock);
	for_each_process(p) {
		if (!p->mm || strncmp(p->comm, "surfaceflinger", 14))
			continue;
		for_each_thread(p, t) {
			if (!strncmp(t->comm, "RenderEngine", 12)) {
				pid = t->pid;
				goto out;
			}
		}
	}
out:
	read_unlock(&tasklist_lock);
	seq_printf(m, "%d", pid);
	return 0;
}

/* ------------------------------------------------------------------ */
/* /proc/perflock_exception                                           */
/* ------------------------------------------------------------------ */

#define PLE_MAX_ENTRIES		128
#define PLE_STR_LEN		1024

struct perflock_exception_entry {
	char msg[PLE_STR_LEN];
	struct timespec64 ts;
	int count;
};

static struct perflock_exception_entry ple_buff[PLE_MAX_ENTRIES];
static raw_spinlock_t ple_lock;
static int ple_num;
static int ple_write_index;

static int perflock_exception_open(struct inode *inode, struct file *file);

static void perflock_exception_print(struct seq_file *m,
				     struct perflock_exception_entry *e)
{
	struct rtc_time tm;

	rtc_time64_to_tm(e->ts.tv_sec, &tm);
	seq_printf(m, "%d-%02d-%02d %02d:%02d:%02d UTC { %s count = %d }\n",
		   tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
		   tm.tm_hour, tm.tm_min, tm.tm_sec, e->msg, e->count + 1);
}

static int perflock_exception_show(struct seq_file *m, void *v)
{
	unsigned long flags;
	int i;

	raw_spin_lock_irqsave(&ple_lock, flags);
	if (ple_num > PLE_MAX_ENTRIES - 1) {
		for (i = ple_write_index; i < PLE_MAX_ENTRIES; i++)
			perflock_exception_print(m, &ple_buff[i]);
		if (ple_write_index != 0) {
			for (i = 0; i < ple_write_index; i++)
				perflock_exception_print(m, &ple_buff[i]);
		}
	} else {
		for (i = 0; i < ple_num; i++)
			perflock_exception_print(m, &ple_buff[i]);
	}
	raw_spin_unlock_irqrestore(&ple_lock, flags);
	return 0;
}

static int perflock_exception_open(struct inode *inode, struct file *file)
{
	return single_open(file, perflock_exception_show, NULL);
}

static ssize_t perflock_exception_write(struct file *file,
					const char __user *ubuf,
					size_t count, loff_t *ppos)
{
	char s[PLE_STR_LEN + 1];
	struct perflock_exception_entry *e;
	unsigned long flags;
	int i;

	if (count > PLE_STR_LEN) {
		pr_info("perflock_exception userbuf size longer than 1024");
		return -EINVAL;
	}
	memset(s, 0, sizeof(s));
	if (copy_from_user(s, ubuf, count)) {
		pr_info("perflock_exception cant copy_from_userbuf");
		return -EFAULT;
	}
	s[count] = '\0';

	if (!raw_spin_trylock_irqsave(&ple_lock, flags))
		return count;

	for (i = 0; i < ple_num; i++) {
		if (strcmp(s, ple_buff[i].msg))
			continue;
		if (ple_buff[i].count != INT_MAX)
			ple_buff[i].count++;
		raw_spin_unlock_irqrestore(&ple_lock, flags);
		return count;
	}
	if (ple_write_index < 0 || ple_write_index >= PLE_MAX_ENTRIES) {
		raw_spin_unlock_irqrestore(&ple_lock, flags);
		return count;
	}
	e = &ple_buff[ple_write_index];
	e->count = 0;
	ktime_get_real_ts64(&e->ts);
	snprintf(e->msg, sizeof(e->msg), "%s", s);
	ple_write_index = (ple_write_index + 1) & (PLE_MAX_ENTRIES - 1);
	if (ple_num + 1 < PLE_MAX_ENTRIES)
		ple_num++;
	else
		ple_num = PLE_MAX_ENTRIES;

	raw_spin_unlock_irqrestore(&ple_lock, flags);
	return count;
}

/* ------------------------------------------------------------------ */
/* /proc/kdamond_cpuset                                               */
/* ------------------------------------------------------------------ */

static int kdamond_pid;
static char cpu_set[64];

static int kdamond_cpuset_open(struct inode *inode, struct file *file);

static int kdamond_cpuset_show(struct seq_file *m, void *v)
{
	seq_printf(m, "kdamond pid:%d cpu_set:%s\n", kdamond_pid, cpu_set);
	return 0;
}

static int kdamond_cpuset_open(struct inode *inode, struct file *file)
{
	return single_open(file, kdamond_cpuset_show, NULL);
}

static ssize_t kdamond_cpuset_write(struct file *file,
				    const char __user *ubuf,
				    size_t count, loff_t *ppos)
{
	char src[65];
	char *orig, *buf, *list, *tok, *p;
	struct task_struct *task;
	cpumask_t mask;
	int cpus[64];
	int n = 0, i, cpu, pid = 0;

	if (count > 64)
		return -EINVAL;
	memset(src, 0, sizeof(src));
	if (copy_from_user(src, ubuf, count))
		return -EFAULT;
	src[count] = '\0';

	orig = kstrdup(src, GFP_KERNEL);
	if (!orig) {
		pr_info("kdamond_cpuset_input_parse: param err(%s)\n", src);
		return -EINVAL;
	}
	buf = orig;
	list = strsep(&buf, ";");
	if (!list)
		goto err;
	p = list;
	while ((tok = strsep(&p, ",")) != NULL) {
		if (kstrtoint(tok, 10, &cpu))
			goto err;
		if (cpu < 0)
			goto err;
		if (n >= ARRAY_SIZE(cpus))
			break;
		cpus[n++] = cpu;
	}
	if (!buf || kstrtoint(buf, 10, &pid))
		goto err;
	if (pid < 1)
		goto err;

	cpumask_clear(&mask);
	for (i = 0; i < n; i++) {
		if (cpus[i] >= 0 && cpus[i] < nr_cpu_ids)
			cpumask_set_cpu(cpus[i], &mask);
	}
	kfree(orig);
	strscpy(cpu_set, src, sizeof(cpu_set));
	WRITE_ONCE(kdamond_pid, pid);
	rcu_read_lock();
	task = find_task_by_vpid(pid);
	if (task)
		get_task_struct(task);
	rcu_read_unlock();
	if (task) {
		set_cpus_allowed_ptr(task, &mask);
		put_task_struct(task);
	}
	return count;

err:
	kfree(orig);
	pr_info("kdamond_cpuset_input_parse: param err(%s)\n", src);
	return -EINVAL;
}

/* ------------------------------------------------------------------ */
/* /proc/mimdlog, /proc/global_reclaim, sysfs mimd                   */
/* ------------------------------------------------------------------ */

#define ML_MAX_RECORDS		2048
#define ML_STR_LEN		128
#define TRIGGER_MAX_EVENTS	11

struct mimd_log_entry {
	char msg[ML_STR_LEN];
	struct timespec64 ts;
};

struct trigger_event {
	struct list_head list;
	char name[64];
};

static struct mimd_log_entry ml_buff[ML_MAX_RECORDS];
static raw_spinlock_t ml_lock;
static int ml_num;
static int ml_write_idx;
static char reclaim_buff[64];
static raw_spinlock_t mr_lock;
static int reclaim_target;
static int scan_type;
static DECLARE_WAIT_QUEUE_HEAD(reclaim_wq);
static atomic_t reclaim_pending = ATOMIC_INIT(0);
static struct task_struct *reclaim_task;
static cpumask_t reclaim_cpumask;
static struct wakeup_source *ws;

static LIST_HEAD(trigger_head);
static DEFINE_MUTEX(trigger_event_lock);
static int trigger_event_count;

struct memcg_reclaim_info {
	struct cgroup_subsys_state *css;
	struct list_head list;
	unsigned long reclaimed_kb;
	int fg;
};

static LIST_HEAD(memcg_list_head);
static DEFINE_MUTEX(memcg_list_lock);
static struct kobject *mimd_kobj;
static bool mimd_cftypes_added;
static bool mimd_css_offline_registered;

static long long notifier_data;

/* ------------------------------------------------------------------ */
/* sched_assi sysfs state                                             */
/* ------------------------------------------------------------------ */

static unsigned long long sched_long_runnable_check = 60000;
static unsigned long long sched_long_running_check = 60000;
static unsigned long long last_running_print_time[8];
static struct kobject *sched_assi_kobj;

static struct kobject *perf_helper_kobj(void)
{
	return &THIS_MODULE->mkobj.kobj;
}

/* ------------------------------------------------------------------ */
/* mimd implementation                                                */
/* ------------------------------------------------------------------ */

static void mimd_log_print(struct seq_file *m, struct mimd_log_entry *e)
{
	struct rtc_time tm;

	rtc_time64_to_tm(e->ts.tv_sec, &tm);
	seq_printf(m, "%d-%02d-%02d %02d:%02d:%02d UTC { %s }\n",
		   tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
		   tm.tm_hour, tm.tm_min, tm.tm_sec, e->msg);
}

static int mimd_show(struct seq_file *m, void *v)
{
	unsigned long flags;
	int i;

	raw_spin_lock_irqsave(&ml_lock, flags);
	if (ml_num >= ML_MAX_RECORDS) {
		for (i = 0; i < ML_MAX_RECORDS; i++)
			mimd_log_print(m, &ml_buff[i]);
	} else {
		for (i = 0; i < ml_num; i++)
			mimd_log_print(m, &ml_buff[i]);
	}
	raw_spin_unlock_irqrestore(&ml_lock, flags);
	return 0;
}

static int mimdlog_open(struct inode *inode, struct file *file)
{
	return single_open(file, mimd_show, NULL);
}

static ssize_t mimdlog_write(struct file *file, const char __user *ubuf,
			     size_t count, loff_t *ppos)
{
	char buf[ML_STR_LEN + 1];
	struct mimd_log_entry *e;
	unsigned long flags;
	int idx;

	if (count > ML_STR_LEN)
		return -EINVAL;
	memset(buf, 0, sizeof(buf));
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	if (!raw_spin_trylock_irqsave(&ml_lock, flags))
		return count;
	idx = ml_write_idx;
	if (idx < 0 || idx >= ML_MAX_RECORDS) {
		raw_spin_unlock_irqrestore(&ml_lock, flags);
		return count;
	}
	e = &ml_buff[idx];
	ktime_get_real_ts64(&e->ts);
	ml_write_idx = idx + 1;
	if (ml_write_idx >= ML_MAX_RECORDS)
		ml_write_idx = 0;
	snprintf(e->msg, sizeof(e->msg), "%s", buf);
	if (ml_num + 1 < ML_MAX_RECORDS)
		ml_num++;
	else
		ml_num = ML_MAX_RECORDS;
	raw_spin_unlock_irqrestore(&ml_lock, flags);
	return count;
}

static int g_recliam_fn(void *unused)
{
	while (!kthread_should_stop()) {
		wait_event_interruptible(reclaim_wq,
					 atomic_read(&reclaim_pending) > 0 ||
					 kthread_should_stop());
		if (kthread_should_stop())
			break;
		if (atomic_dec_if_positive(&reclaim_pending) < 0)
			continue;

		{
			u64 target = (u32)READ_ONCE(reclaim_target);
			u64 nr = target % 10000000ULL;
			u64 q = target / 10000000ULL;
			u64 reclaimed = 0;
			int i, st;

			st = (q == 3) ? 3 : (q == 2) ? 2 : 0;
			WRITE_ONCE(scan_type, st);
			if (ws)
				pm_wakeup_ws_event(ws, 30000, false);
			for (i = 0; i < 11 && nr && reclaimed < nr; i++) {
				unsigned long r;

				WRITE_ONCE(scan_type, st);
				r = try_to_free_mem_cgroup_pages(NULL, nr - reclaimed,
								 GFP_KERNEL,
								 MEMCG_RECLAIM_MAY_SWAP,
								 NULL);
				WRITE_ONCE(scan_type, 0);
				reclaimed += r;
				if (!r)
					break;
			}
			WRITE_ONCE(scan_type, 0);
			if (raw_spin_trylock(&mr_lock)) {
				snprintf(reclaim_buff, sizeof(reclaim_buff),
					 "reclaim %lu pages", (unsigned long)reclaimed);
				raw_spin_unlock(&mr_lock);
			}
			pr_info("perf_helper %s reclaimed: %lu kbytes\n",
				"g_recliam_func", (unsigned long)reclaimed << 2);
			if (ws)
				__pm_relax(ws);
		}
	}
	return 0;
}

static int global_reclaim_open(struct inode *inode, struct file *file);
static ssize_t global_reclaim_write(struct file *file,
				    const char __user *ubuf,
				    size_t count, loff_t *ppos);
static int global_reclaim_show(struct seq_file *m, void *v);

static int global_reclaim_open(struct inode *inode, struct file *file)
{
	return single_open(file, global_reclaim_show, NULL);
}

static ssize_t global_reclaim_write(struct file *file,
				    const char __user *ubuf,
				    size_t count, loff_t *ppos)
{
	char buf[65];
	u64 val;

	if (count > 64)
		return -EINVAL;
	memset(buf, 0, sizeof(buf));
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';
	if (kstrtoull(buf, 10, &val))
		return -EINVAL;
	if (!val)
		return 0;
	WRITE_ONCE(reclaim_target, (int)(u32)val);
	atomic_inc(&reclaim_pending);
	wake_up_interruptible(&reclaim_wq);
	return count;
}

static int global_reclaim_show(struct seq_file *m, void *v)
{
	unsigned long flags;

	raw_spin_lock_irqsave(&mr_lock, flags);
	seq_printf(m, "%s", reclaim_buff);
	raw_spin_unlock_irqrestore(&mr_lock, flags);
	return 0;
}

static ssize_t mimdtrigger_show(struct kobject *kobj,
				struct kobj_attribute *attr, char *buf)
{
	struct trigger_event *ev;
	int len = 0;

	mutex_lock(&trigger_event_lock);
	if (!list_empty(&trigger_head)) {
		ev = list_first_entry(&trigger_head, struct trigger_event, list);
		len = snprintf(buf, 64, "%s\n", ev->name);
		list_del(&ev->list);
		kfree(ev);
		trigger_event_count--;
	}
	mutex_unlock(&trigger_event_lock);
	return len;
}

static ssize_t mimdtrigger_store(struct kobject *kobj,
				 struct kobj_attribute *attr,
				 const char *buf, size_t count)
{
	char dest[64];
	struct trigger_event *ev;

	strscpy(dest, buf, sizeof(dest));
	mutex_lock(&trigger_event_lock);
	if (trigger_event_count >= TRIGGER_MAX_EVENTS) {
		mutex_unlock(&trigger_event_lock);
		pr_info("mimdtrigger: trigger_event so manay that discard\n");
		return count;
	}
	ev = kmalloc(sizeof(*ev), GFP_KERNEL);
	if (!ev) {
		mutex_unlock(&trigger_event_lock);
		pr_info("mimdtrigger: kmalloc struct trigger_event failed\n");
		return count;
	}
	strscpy(ev->name, dest, sizeof(ev->name));
	INIT_LIST_HEAD(&ev->list);
	list_add_tail(&ev->list, &trigger_head);
	trigger_event_count++;
	mutex_unlock(&trigger_event_lock);
	return count;
}

static ssize_t mimdnotifier_show(struct kobject *kobj,
				 struct kobj_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%lld\n", READ_ONCE(notifier_data));
}

static ssize_t mimdnotifier_store(struct kobject *kobj,
				  struct kobj_attribute *attr,
				  const char *buf, size_t count)
{
	long long val = 0;
	int ret;

	ret = kstrtoll(buf, 10, &val);
	if (ret)
		return ret;
	WRITE_ONCE(notifier_data, val);
	return count;
}

static struct kobj_attribute mimdtrigger_attr =
	__ATTR(mimdtrigger, 0664, mimdtrigger_show, mimdtrigger_store);
static struct kobj_attribute mimdnotifier_attr =
	__ATTR(mimdnotifier, 0664, mimdnotifier_show, mimdnotifier_store);

static struct attribute *mimd_attrs[] = {
	&mimdtrigger_attr.attr,
	&mimdnotifier_attr.attr,
	NULL,
};

static const struct attribute_group mimd_attr_group = {
	.attrs = mimd_attrs,
};

static void android_vh_tune_scan_type(void *data, enum scan_balance *stp)
{
	u32 st = READ_ONCE(scan_type);
	char comm[TASK_COMM_LEN];

	if (current->flags & PF_KSWAPD)
		return;
	if (!st)
		return;
	get_task_comm(comm, current);
	/*
	 * Only override scan_type for mimd tasks, g_reclaim_thread
	 * (truncated to 15 chars by TASK_COMM_LEN=16), or sh.
	 * Stock had an inverted && check that matched almost every task.
	 */
	if (strstr(comm, "mimd") ||
	    !strcmp(comm, "g_reclaim_threa") ||
	    !strcmp(comm, "sh"))
		*(int *)stp = st;
}

/* memcg cgroup legacy files */
static struct memcg_reclaim_info *memcg_find(struct cgroup_subsys_state *css)
{
	struct memcg_reclaim_info *info;

	list_for_each_entry(info, &memcg_list_head, list) {
		if (info->css == css)
			return info;
	}
	return NULL;
}

static struct memcg_reclaim_info *
memcg_get_or_create_locked(struct cgroup_subsys_state *css, int fg_val)
{
	struct memcg_reclaim_info *info, *new_info;

	mutex_lock(&memcg_list_lock);
	info = memcg_find(css);
	if (info) {
		info->fg = fg_val;
		return info;
	}
	mutex_unlock(&memcg_list_lock);

	new_info = kmalloc(sizeof(*new_info), GFP_KERNEL);
	if (!new_info)
		return NULL;
	new_info->css = css;
	new_info->reclaimed_kb = 0;
	new_info->fg = fg_val;
	INIT_LIST_HEAD(&new_info->list);

	mutex_lock(&memcg_list_lock);
	info = memcg_find(css);
	if (info) {
		kfree(new_info);
		info->fg = fg_val;
		return info;
	}
	list_add_tail(&new_info->list, &memcg_list_head);
	return new_info;
}

static void memcg_css_offline_hook(void *data, struct cgroup_subsys_state *css,
				   struct mem_cgroup *memcg)
{
	struct memcg_reclaim_info *info;

	mutex_lock(&memcg_list_lock);
	info = memcg_find(css);
	if (info) {
		list_del(&info->list);
		kfree(info);
	}
	mutex_unlock(&memcg_list_lock);
}

static u64 memcg_read_reclaimed_kb(struct cgroup_subsys_state *css,
				   struct cftype *cft)
{
	struct memcg_reclaim_info *info;
	u64 ret = 0;

	mutex_lock(&memcg_list_lock);
	info = memcg_find(css);
	if (info)
		ret = info->reclaimed_kb;
	mutex_unlock(&memcg_list_lock);
	return ret;
}

static ssize_t memcg_reclaim_once(struct kernfs_open_file *of, char *buf,
				  size_t nbytes, loff_t off)
{
	struct cgroup_subsys_state *css = of_css(of);
	struct memcg_reclaim_info *info;
	unsigned long long val = 0;
	unsigned long long rem, q;
	unsigned long nr, reclaimed = 0;
	int i, st;

	if (kstrtoull(strim(buf), 10, &val))
		return -EINVAL;

	if (css) {
		info = memcg_get_or_create_locked(css, 0);
		if (!info)
			return -ENOMEM;
		mutex_unlock(&memcg_list_lock);
	}

	q = val / 10000000ULL;
	rem = val % 10000000ULL;
	st = (q == 3) ? 3 : (q == 2) ? 2 : 0;
	nr = rem;
	for (i = 0; i < 10; i++) {
		unsigned long r;

		WRITE_ONCE(scan_type, st);
		/* Stock 6.6 passed 1 (old may_swap); 6.18 uses MEMCG_RECLAIM_MAY_SWAP (2). */
		r = try_to_free_mem_cgroup_pages(css ? mem_cgroup_from_css(css) : NULL, nr,
						 GFP_KERNEL, MEMCG_RECLAIM_MAY_SWAP, NULL);
		WRITE_ONCE(scan_type, 0);
		reclaimed += r;
		if (!r)
			break;
		mutex_lock(&memcg_list_lock);
		info = css ? memcg_find(css) : NULL;
		if (info && info->fg == 1) {
			mutex_unlock(&memcg_list_lock);
			pr_info("perf_helper, memcg reclaim once stop!\n");
			break;
		}
		mutex_unlock(&memcg_list_lock);
		if (r >= nr)
			break;
		nr -= r;
	}

	mutex_lock(&memcg_list_lock);
	if (css) {
		info = memcg_find(css);
		if (info)
			info->reclaimed_kb = reclaimed << 2;
	}
	mutex_unlock(&memcg_list_lock);
	pr_info("perf_helper %s reclaimed: %lu kbytes\n",
		"memcg_reclaim_once", reclaimed << 2);
	return nbytes;
}

static ssize_t memcg_process_fg(struct kernfs_open_file *of, char *buf,
				    size_t nbytes, loff_t off)
{
	struct cgroup_subsys_state *css = of_css(of);
	struct memcg_reclaim_info *info;
	int val = 0;

	if (kstrtoint(strim(buf), 10, &val))
		return -EINVAL;
	if (!css)
		return nbytes;
	info = memcg_get_or_create_locked(css, val > 0);
	if (!info)
		return -ENOMEM;
	mutex_unlock(&memcg_list_lock);
	return nbytes;
}

static struct cftype memcg_ctrl_files[] = {
	{
		.name = "reclaim_once",
		.read_u64 = memcg_read_reclaimed_kb,
		.write = memcg_reclaim_once,
	},
	{
		.name = "process_fg",
		.write = memcg_process_fg,
	},
	{ },
};

static const struct proc_ops mimdlog_ops = {
	.proc_open = mimdlog_open,
	.proc_read = seq_read,
	.proc_write = mimdlog_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static const struct proc_ops global_reclaim_ops = {
	.proc_open = global_reclaim_open,
	.proc_read = seq_read,
	.proc_write = global_reclaim_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int mimd_init(void)
{
	struct task_struct *t;
	int ret = 0;

	raw_spin_lock_init(&ml_lock);
	raw_spin_lock_init(&mr_lock);
	INIT_LIST_HEAD(&trigger_head);
	INIT_LIST_HEAD(&memcg_list_head);

	ret = register_trace_android_vh_tune_scan_type(android_vh_tune_scan_type, NULL);
	if (ret)
		pr_info("%s: register android_vh_tune_scan_type failed: %d\n",
			"mimd_init", ret);

	t = kthread_create_on_node(g_recliam_fn, NULL, NUMA_NO_NODE,
				   "g_reclaim_thread");
	if (IS_ERR(t)) {
		pr_info("%s: create reclaim thread failed\n", "mimd_init");
		reclaim_task = NULL;
	} else {
		reclaim_task = t;
		cpumask_clear(&reclaim_cpumask);
		cpumask_set_cpu(0, &reclaim_cpumask);
		cpumask_set_cpu(1, &reclaim_cpumask);
		cpumask_set_cpu(2, &reclaim_cpumask);
		cpumask_set_cpu(3, &reclaim_cpumask);
		cpumask_and(&reclaim_cpumask, &reclaim_cpumask, cpu_online_mask);
		if (cpumask_empty(&reclaim_cpumask))
			cpumask_copy(&reclaim_cpumask, cpu_online_mask);
		set_cpus_allowed_ptr(t, &reclaim_cpumask);
		wake_up_process(t);
	}

	ws = wakeup_source_register(NULL, "reclaim_wakeup_source");
	if (!ws)
		pr_info("%s: register reclaim wakeup source failed\n", "mimd_init");

	if (!proc_create("mimdlog", 0664, NULL, &mimdlog_ops))
		pr_info("%s: create mimdlog node failed\n", "mimd_init");

	if (!proc_create("global_reclaim", 0664, NULL, &global_reclaim_ops))
		pr_info("%s: create global_reclaim node failed\n", "mimd_init");

	mimd_kobj = kobject_create_and_add("mimd", perf_helper_kobj());
	if (mimd_kobj && sysfs_create_group(mimd_kobj, &mimd_attr_group))
		pr_info("%s create mimd sysfs nodes group failed\n", "mimd_init");

	if (!register_trace_android_vh_mem_cgroup_css_offline(memcg_css_offline_hook, NULL))
		mimd_css_offline_registered = true;

	if (!cgroup_add_legacy_cftypes(&memory_cgrp_subsys, memcg_ctrl_files))
		mimd_cftypes_added = true;

	return ret;
}

static void mimd_exit(void)
{
	struct trigger_event *ev, *evn;
	struct memcg_reclaim_info *info, *infon;

	if (mimd_cftypes_added) {
		cgroup_rm_cftypes(memcg_ctrl_files);
		mimd_cftypes_added = false;
	}
	if (mimd_css_offline_registered) {
		unregister_trace_android_vh_mem_cgroup_css_offline(memcg_css_offline_hook, NULL);
		mimd_css_offline_registered = false;
	}
	unregister_trace_android_vh_tune_scan_type(android_vh_tune_scan_type, NULL);
	remove_proc_entry("mimdlog", NULL);
	remove_proc_entry("global_reclaim", NULL);
	if (mimd_kobj) {
		sysfs_remove_group(mimd_kobj, &mimd_attr_group);
		kobject_put(mimd_kobj);
		mimd_kobj = NULL;
	}
	if (ws) {
		wakeup_source_unregister(ws);
		ws = NULL;
	}
	if (reclaim_task && !IS_ERR(reclaim_task)) {
		kthread_stop(reclaim_task);
		reclaim_task = NULL;
	}
	mutex_lock(&trigger_event_lock);
	list_for_each_entry_safe(ev, evn, &trigger_head, list) {
		list_del(&ev->list);
		kfree(ev);
		trigger_event_count--;
	}
	mutex_unlock(&trigger_event_lock);
	mutex_lock(&memcg_list_lock);
	list_for_each_entry_safe(info, infon, &memcg_list_head, list) {
		list_del(&info->list);
		kfree(info);
	}
	mutex_unlock(&memcg_list_lock);
}

/* ------------------------------------------------------------------ */
/* perflock init/exit                                                 */
/* ------------------------------------------------------------------ */

static const struct proc_ops perflock_records_ops = {
	.proc_open	= perflock_records_open,
	.proc_read	= seq_read,
	.proc_write	= perflock_records_write,
	.proc_lseek	= seq_lseek,
	.proc_release	= single_release,
};

static int pid_open_common(struct inode *inode, struct file *file,
			   int (*show)(struct seq_file *, void *))
{
	return single_open(file, show, NULL);
}

static int kswapd_pid_open(struct inode *inode, struct file *file)
{
	return pid_open_common(inode, file, kswapd_pid_show);
}
static int kcompactd_pid_open(struct inode *inode, struct file *file)
{
	return pid_open_common(inode, file, kcompactd_pid_show);
}
static int sfui_pid_open(struct inode *inode, struct file *file)
{
	return pid_open_common(inode, file, sfui_pid_show);
}
static int sfre_pid_open(struct inode *inode, struct file *file)
{
	return pid_open_common(inode, file, sfre_pid_show);
}

#define PID_PROC_OPS(_open) {			\
	.proc_open = _open,			\
	.proc_read = seq_read,			\
	.proc_lseek = seq_lseek,		\
	.proc_release = single_release,		\
}

static const struct proc_ops kswapd_pid_ops = PID_PROC_OPS(kswapd_pid_open);
static const struct proc_ops kcompactd_pid_ops = PID_PROC_OPS(kcompactd_pid_open);
static const struct proc_ops sfui_pid_ops = PID_PROC_OPS(sfui_pid_open);
static const struct proc_ops sfre_pid_ops = PID_PROC_OPS(sfre_pid_open);

static const struct proc_ops perflock_exception_ops = {
	.proc_open	= perflock_exception_open,
	.proc_read	= seq_read,
	.proc_write	= perflock_exception_write,
	.proc_lseek	= seq_lseek,
	.proc_release	= single_release,
};

static const struct proc_ops kdamond_cpuset_ops = {
	.proc_open	= kdamond_cpuset_open,
	.proc_read	= seq_read,
	.proc_write	= kdamond_cpuset_write,
	.proc_lseek	= seq_lseek,
	.proc_release	= single_release,
};

static void perflock_init(void)
{
	raw_spin_lock_init(&plr_lock);
	raw_spin_lock_init(&ple_lock);
	if (!proc_create("perflock_records", 0664, NULL, &perflock_records_ops))
		pr_info("%s: create perflock_records node failed\n", "perflock_init");
	if (!proc_create("kswapd_pid", 0440, NULL, &kswapd_pid_ops))
		pr_info("%s: create kswapd_pid node failed\n", "perflock_init");
	if (!proc_create("kcompactd_pid", 0664, NULL, &kcompactd_pid_ops))
		pr_info("%s: create kcompactd_pid node failed\n", "perflock_init");
	if (!proc_create("sfui_pid", 0664, NULL, &sfui_pid_ops))
		pr_info("%s: create sfui_pid node failed\n", "perflock_init");
	if (!proc_create("sfre_pid", 0664, NULL, &sfre_pid_ops))
		pr_info("%s: create sfre_pid node failed\n", "perflock_init");
	if (!proc_create("perflock_exception", 0664, NULL, &perflock_exception_ops))
		pr_info("%s: create perflock_exception node failed\n", "perflock_init");
	if (!proc_create("kdamond_cpuset", 0664, NULL, &kdamond_cpuset_ops))
		pr_info("%s: create kdamond_cpuset node failed\n", "perflock_init");
}

static void perflock_exit(void)
{
	remove_proc_entry("perflock_records", NULL);
	remove_proc_entry("kswapd_pid", NULL);
	remove_proc_entry("kcompactd_pid", NULL);
	remove_proc_entry("sfui_pid", NULL);
	remove_proc_entry("sfre_pid", NULL);
	remove_proc_entry("perflock_exception", NULL);
	remove_proc_entry("kdamond_cpuset", NULL);
}

/* ------------------------------------------------------------------ */
/* sched_assi                                                         */
/* ------------------------------------------------------------------ */

static bool is_entity_eligible(struct sched_entity *se, struct cfs_rq *cfs_rq)
{
	struct sched_entity *curr;
	s64 avg;
	long load;
	s64 key;
	u64 zero;

	if (!se || !cfs_rq)
		return false;
	curr = cfs_rq->curr;
	avg = cfs_rq->sum_w_vruntime;
	load = (long)cfs_rq->sum_weight;
	zero = cfs_rq->zero_vruntime;
	if (curr && curr->on_rq) {
		unsigned long weight = scale_load_down(curr->load.weight);

		avg += (s64)(curr->vruntime - zero) * weight;
		load += weight;
	}
	key = (s64)(se->vruntime - zero);
	return (__int128)avg >= (__int128)key * load;
}

static u64 se_running_time(struct task_struct *p)
{
	return p->se.sum_exec_runtime - p->se.prev_sum_exec_runtime;
}

static void dump_se_line(const char *which, struct sched_entity *se)
{
	struct cfs_rq *cfs_rq;

	if (!se)
		return;
	cfs_rq = se->cfs_rq;
	printk_deferred(KERN_ERR "[SCHED_ASSI] %s vruntime:%llu deadline:%llu vlag:%lld slice:%llu exec_start:%llu eligible:%d\n",
			which, (u64)se->vruntime, (u64)se->deadline,
			(s64)se->vlag, (u64)se->slice,
			(u64)se->exec_start,
			is_entity_eligible(se, cfs_rq));
}

static void dump_arch_se(struct task_struct *p)
{
	struct sched_entity *se = &p->se;
	struct sched_entity *parent = se->parent;
	struct task_group *tg = p->sched_task_group;
	u64 shares = 0;

	dump_se_line("se", se);
	if (!parent) {
		printk_deferred(KERN_ERR "[SCHED_ASSI] task in root_task_group\n");
		return;
	}
	dump_se_line("pse", parent);
	if (tg)
		shares = tg->shares;
	printk_deferred(KERN_ERR "[SCHED_ASSI] pse weight:%lu pse cfs min_vruntime:%llu shares:%lu\n",
			(unsigned long)parent->load.weight,
			parent->cfs_rq ? (u64)parent->cfs_rq->zero_vruntime : 0ULL,
			(unsigned long)shares);
}

static void android_rvh_tick_entry(void *data, struct rq *rq)
{
	struct task_struct *curr, *rtask = NULL;
	struct task_struct *p;
	unsigned long long chk_run = READ_ONCE(sched_long_runnable_check);
	unsigned long long chk_ling = READ_ONCE(sched_long_running_check);
	u64 now, thresh;
	int cpu;

	if (!rq)
		return;
	cpu = rq->cpu;
	if (cpu < 0 || cpu >= 8)
		return;
	if ((chk_run >> 5) > 0x752)
		return;
	if (list_empty(&rq->cfs_tasks))
		return;
	list_for_each_entry(p, &rq->cfs_tasks, se.group_node) {
		if (p == rq->curr)
			continue;
		rtask = p;
		break;
	}
	if (!rtask)
		return;
	if (!*perf_task_ts(rtask))
		return;
	now = walt_sched_clock();
	thresh = chk_run * 1000000ULL;
	if (now - *perf_task_ts(rtask) <= thresh)
		return;
	/*
	 * Stock sets per-CPU walt_rq.skip_mvp = 1 here.  sched-walt in 6.18
	 * does not export walt_rq (no accessor), so this side effect is
	 * omitted; see STATUS.md.
	 */

	curr = rq->curr;
	if (!curr)
		return;
	if ((chk_ling >> 5) > 0x752)
		return;
	if (curr->prio < MAX_RT_PRIO)
		return;
	if (curr->flags & PF_IDLE)
		return;
	if (se_running_time(curr) <= chk_ling * 1000000ULL)
		return;
	if (last_running_print_time[cpu] + 3000000000ULL >= now)
		return;
	last_running_print_time[cpu] = now;

	if (list_empty(&rq->cfs_tasks)) {
		printk_deferred(KERN_ERR "[SCHED_ASSI] error dump no runable tasks\n");
		return;
	}

	printk_deferred(KERN_ERR "[SCHED_ASSI] >>>>>>>>>>>>>>>> sched hang dump of cpu%d task number:%u cfs task number:%u <<<<<<<<<<<<<<<<\n",
			cpu, rq->nr_running, rq->cfs.h_nr_runnable);
	printk_deferred(KERN_ERR "[SCHED_ASSI] task:%s:%d leader:%s:%d policy:%u preempt_count:0x%llx running time:%llu\n",
			curr->comm, curr->pid,
			curr->group_leader ? curr->group_leader->comm : curr->comm,
			curr->tgid, curr->policy,
			(u64)preempt_count(), se_running_time(curr));
	dump_arch_se(curr);
	printk_deferred(KERN_ERR "[SCHED_ASSI] rtask:%s:%d leader:%s:%d\n",
			rtask->comm, rtask->pid,
			rtask->group_leader ? rtask->group_leader->comm : rtask->comm,
			rtask->tgid);
	dump_se_line("rse", &rtask->se);
	if (!rtask->se.parent) {
		printk_deferred(KERN_ERR "[SCHED_ASSI] rtask in root_task_group\n");
	} else {
		dump_se_line("rpse", rtask->se.parent);
	}
	printk_deferred(KERN_ERR "[SCHED_ASSI] >>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>> dump end <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
}

static void android_rvh_schedule(void *data, struct task_struct *prev,
				 struct task_struct *next, struct rq *rq)
{
	if (prev != next) {
		if (prev && prev->on_cpu == 1 && prev->prio >= MAX_RT_PRIO &&
		    !(prev->flags & PF_IDLE) && !*perf_task_ts(prev))
			*perf_task_ts(prev) = walt_sched_clock();
		if (next && next->prio >= MAX_RT_PRIO &&
		    !(next->flags & PF_IDLE) && *perf_task_ts(next))
			*perf_task_ts(next) = 0;
	}
}

static void android_rvh_enqueue_task(void *data, struct rq *rq,
				     struct task_struct *p, int flags)
{
	if (p && p->prio >= MAX_RT_PRIO && !(p->flags & PF_IDLE) &&
	    !*perf_task_ts(p))
		*perf_task_ts(p) = walt_sched_clock();
}

static void android_rvh_dequeue_task(void *data, struct rq *rq,
				     struct task_struct *p, int flags)
{
	if (p && p->prio >= MAX_RT_PRIO && !(p->flags & PF_IDLE) &&
	    *perf_task_ts(p))
		*perf_task_ts(p) = 0;
}

static ssize_t sched_long_runnable_check_show(struct kobject *kobj,
					      struct kobj_attribute *attr, char *s)
{
	return scnprintf(s, 64, "%llu\n", READ_ONCE(sched_long_runnable_check));
}

static ssize_t sched_long_runnable_check_store(struct kobject *kobj,
					       struct kobj_attribute *attr,
					       const char *s, size_t count)
{
	unsigned long long v = 0;
	int ret = kstrtoull(s, 10, &v);

	if (ret)
		return ret;
	WRITE_ONCE(sched_long_runnable_check, v);
	return count;
}

static ssize_t sched_long_running_check_show(struct kobject *kobj,
					     struct kobj_attribute *attr, char *s)
{
	return scnprintf(s, 64, "%llu\n", READ_ONCE(sched_long_running_check));
}

static ssize_t sched_long_running_check_store(struct kobject *kobj,
					      struct kobj_attribute *attr,
					      const char *s, size_t count)
{
	unsigned long long v = 0;
	int ret = kstrtoull(s, 10, &v);

	if (ret)
		return ret;
	WRITE_ONCE(sched_long_running_check, v);
	return count;
}

static struct kobj_attribute sched_long_runnable_check_attr =
	__ATTR(sched_long_runnable, 0664, sched_long_runnable_check_show,
	       sched_long_runnable_check_store);
static struct kobj_attribute sched_long_running_check_attr =
	__ATTR(sched_long_running, 0664, sched_long_running_check_show,
	       sched_long_running_check_store);

static struct attribute *sched_assi_attrs[] = {
	&sched_long_runnable_check_attr.attr,
	&sched_long_running_check_attr.attr,
	NULL,
};

static const struct attribute_group sched_assi_attr_group = {
	.attrs = sched_assi_attrs,
};

static int sched_assi_init(void)
{
	register_trace_android_rvh_tick_entry(android_rvh_tick_entry, NULL);
	register_trace_android_rvh_schedule(android_rvh_schedule, NULL);
	register_trace_android_rvh_enqueue_task(android_rvh_enqueue_task, NULL);
	register_trace_android_rvh_dequeue_task(android_rvh_dequeue_task, NULL);
	sched_assi_kobj = kobject_create_and_add("sched_assi", perf_helper_kobj());
	if (sched_assi_kobj &&
	    sysfs_create_group(sched_assi_kobj, &sched_assi_attr_group))
		pr_info("%s create sched_assi sysfs nodes group failed\n",
			"sched_assi_init");
	return 0;
}

static void sched_assi_exit(void)
{
	if (sched_assi_kobj) {
		sysfs_remove_group(sched_assi_kobj, &sched_assi_attr_group);
		kobject_put(sched_assi_kobj);
		sched_assi_kobj = NULL;
	}
}

static int __init perf_helper_init(void)
{
	perflock_init();
	mimd_init();
	sched_assi_init();
	return 0;
}

static void __exit perf_helper_exit(void)
{
	perflock_exit();
	mimd_exit();
	sched_assi_exit();
}

module_init(perf_helper_init);
module_exit(perf_helper_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Xiaomi performance helper");
MODULE_INFO(staging, "Y");

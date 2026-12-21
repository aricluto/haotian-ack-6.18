// SPDX-License-Identifier: GPL-2.0
/*
 * mi_mtmr: common vendor hooks, sysfs root, reclaim thread and stats.
 *
 * Ported from the reconstructed stock 6.6 module to ACK 6.18.39.
 */
#include "mi_mtmr.h"

struct kobject *mi_mtmr_kobj;
EXPORT_SYMBOL(mi_mtmr_kobj);

/* All subsystems default to disabled, matching stock .bss defaults. */
u8 mi_readahead_lru_enable;
u8 noncompress_lru_enable;
u8 mi_nomap_lru_enable;
u8 mi_mtmr_trace_enable;
u8 mi_kshrinkslabd_enable;
u8 mi_vippagecache_enable;
u8 mi_mtmr_cs_enabled;
u8 mi_mtmr_dr_enabled;
u8 mi_mtmr_dfx_enable;

/* Tunables with stock .data defaults. */
unsigned int mi_readahead_lru_count = 6;
unsigned int mi_readahead_lru_age_ms = 300;
unsigned int mi_mtmr_min_target_ratio = 4;
unsigned int noncompress_ratio = 50;
unsigned int max_sleep_time = 30000;
unsigned long mi_mtmr_min_target;
unsigned long mi_mtmr_max_target;

atomic_long_t nr_readahead_total;
atomic_long_t nr_noncompress;
atomic_long_t nr_nomap_inlist;
atomic_long_t nr_readahead_max;
atomic_long_t nr_reclaim_from_sysfs;
atomic_long_t nr_readahead_sysfs_scanned;
atomic_long_t nr_readahead_kswapd_reclaimed;
atomic_long_t nr_readahead_reclaimed;
atomic_long_t nr_noncompress_max;
atomic_long_t nr_noncompress_wp;
atomic_long_t nr_nomap_max;
atomic_long_t nomap_shrink_call_count;
atomic_long_t nomap_shrink_inlist_sum;
atomic_long_t nomap_shrink_nr_to_scan_sum;
atomic_long_t nomap_shrink_reclaimed_sum;
atomic_long_t nomap_shrink_failed_sum;
atomic_long_t nr_nomap_reclaimed;

static DEFINE_PER_CPU(long, nr_readahead_total_diff);
static DEFINE_PER_CPU(long, nr_noncompress_diff);
static DEFINE_PER_CPU(long, nr_nomap_inlist_diff);

static DEFINE_MUTEX(mi_mtmr_hooks_init_lock);
static DEFINE_MUTEX(mi_mtmr_reclaim_lock);
static DECLARE_WAIT_QUEUE_HEAD(mi_mtmr_kswapd_wait);
static atomic_t mi_mtmr_kswapd_wakeup = ATOMIC_INIT(0);
static unsigned int mi_mtmr_kswapd_reason;
static struct task_struct *mi_mtmr_kswapd_thread;
int mi_mtmr_kswapd_pid;
unsigned long mi_mtmr_cooldown_expires;
static u8 mi_mtmr_hooks_is_inited;
static u8 mi_mtmr_reclaim_is_inited;
static int kswapd_trace_count;

static noinline __used void tracing_mark_write_impl(const char *buf)
{
	trace_puts(buf);
}

void tracing_mark_write(const char *buf)
{
	tracing_mark_write_impl(buf);
}

static long *mi_stat_percpu(enum mi_stat_kind kind, int cpu)
{
	switch (kind) {
	case MI_STAT_NONCOMPRESS:
		return per_cpu_ptr(&nr_noncompress_diff, cpu);
	case MI_STAT_NOMAP:
		return per_cpu_ptr(&nr_nomap_inlist_diff, cpu);
	case MI_STAT_READAHEAD:
	default:
		return per_cpu_ptr(&nr_readahead_total_diff, cpu);
	}
}

static atomic_long_t *mi_stat_global_ptr(enum mi_stat_kind kind)
{
	switch (kind) {
	case MI_STAT_NONCOMPRESS:
		return &nr_noncompress;
	case MI_STAT_NOMAP:
		return &nr_nomap_inlist;
	case MI_STAT_READAHEAD:
	default:
		return &nr_readahead_total;
	}
}

void mi_stat_add(enum mi_stat_kind kind, long delta)
{
	long *p;
	long v;

	preempt_disable();
	p = mi_stat_percpu(kind, raw_smp_processor_id());
	v = *p + delta;
	if (v >= 65 || v <= -65) {
		atomic_long_add(v, mi_stat_global_ptr(kind));
		v = 0;
	}
	*p = v;
	preempt_enable();
}

unsigned long mi_stat_total(enum mi_stat_kind kind)
{
	long total = atomic_long_read(mi_stat_global_ptr(kind));
	int cpu;

	for_each_possible_cpu(cpu)
		total += *mi_stat_percpu(kind, cpu);
	return (unsigned long)total;
}

unsigned long mi_stat_global(enum mi_stat_kind kind)
{
	return (unsigned long)atomic_long_read(mi_stat_global_ptr(kind));
}

void mi_stat_reset(enum mi_stat_kind kind)
{
	int cpu;

	atomic_long_set(mi_stat_global_ptr(kind), 0);
	for_each_possible_cpu(cpu)
		*mi_stat_percpu(kind, cpu) = 0;
}

/* ---------------- common vendor hooks ---------------- */

static void mi_vh_lruvec_add_folio(void *data, struct lruvec *lruvec,
				   struct folio *folio, enum lru_list lru,
				   bool tail, bool *skip)
{
	if (folio_test_unevictable(folio)) {
		mi_folio_clear_flag(folio, MI_FOLIO_FLAG_NOMAP);
		mi_folio_clear_flag(folio, MI_FOLIO_FLAG_RA);
		mi_folio_clear_flag(folio, MI_FOLIO_FLAG_NC);
		return;
	}

	/*
	 * Handle existing custom flags even if the sysfs enable knob was
	 * turned off while folios were already tracked; otherwise the
	 * core LRU code would operate on our private list linkage.
	 */
	if (mi_folio_test_flag(folio, MI_FOLIO_FLAG_NOMAP)) {
		if (mi_memcg_ctrl_allows(folio)) {
			mi_nomap_lru_add_folio(folio);
			*skip = true;
		} else {
			mi_folio_clear_flag(folio, MI_FOLIO_FLAG_NOMAP);
		}
		return;
	}

	if (mi_folio_test_flag(folio, MI_FOLIO_FLAG_RA)) {
		if (mi_memcg_ctrl_allows(folio)) {
			if (mi_readahead_lru_add_folio(folio) != 0) {
				mi_folio_clear_flag(folio, MI_FOLIO_FLAG_RA);
				return;
			}
			*skip = true;
		} else {
			mi_folio_clear_flag(folio, MI_FOLIO_FLAG_RA);
		}
		return;
	}

	if (mi_folio_test_flag(folio, MI_FOLIO_FLAG_NC)) {
		if (folio_order(folio) != 0) {
			mi_folio_clear_flag(folio, MI_FOLIO_FLAG_NC);
			return;
		}
		mi_noncompress_lru_add_folio(folio);
		*skip = true;
	}
}

static void mi_vh_lruvec_del_folio(void *data, struct lruvec *lruvec,
				   struct folio *folio, enum lru_list lru,
				   bool *skip)
{
	if (folio_test_unevictable(folio))
		return;

	if (mi_folio_test_and_clear_flag(folio, MI_FOLIO_FLAG_NOMAP)) {
		mi_nomap_lru_del_folio(folio);
		*skip = true;
	}
	if (mi_folio_test_and_clear_flag(folio, MI_FOLIO_FLAG_RA)) {
		mi_readahead_lru_del_folio(folio);
		*skip = true;
	}
	if (mi_folio_test_and_clear_flag(folio, MI_FOLIO_FLAG_NC)) {
		mi_noncompress_lru_del_folio(folio);
		*skip = true;
	}
}

static void mi_vh_mm_free_page(void *data, struct page *page)
{
	struct folio *folio;

	if (!page)
		return;
	folio = page_folio(page);
	clear_bit(MI_FOLIO_FLAG_RA, folio_flags(folio, 0));
	clear_bit(MI_FOLIO_FLAG_NC, folio_flags(folio, 0));
	clear_bit(MI_FOLIO_FLAG_NOMAP, folio_flags(folio, 0));
	clear_bit(MI_FOLIO_FLAG_VIP, folio_flags(folio, 0));
}

static void mi_vh_meminfo_proc_show(void *data, struct seq_file *m)
{
	unsigned long ra = mi_stat_total(MI_STAT_READAHEAD);
	unsigned long nc = mi_stat_total(MI_STAT_NONCOMPRESS);
	unsigned long nomap = mi_stat_total(MI_STAT_NOMAP);

	if (ra >= 1)
		seq_printf(m, "MiReadahead:    %8lu kB\n", ra * 4);
	if (nc >= 1)
		seq_printf(m, "MiNonCompress:  %8lu kB\n", nc * 4);
	if (nomap >= 1)
		seq_printf(m, "MiNomap:        %8lu kB\n", nomap * 4);
}

static void mi_vh_shrink_folio_list(void *data, struct folio *folio,
				    bool dirty, bool writeback,
				    bool *activate, bool *keep)
{
	if (mi_folio_test_flag(folio, MI_FOLIO_FLAG_NC))
		*keep = true;

	if (READ_ONCE(mi_vippagecache_enable))
		mi_shrink_folio_list_vip(folio, dirty, writeback, keep);
}

static void mi_vh_tune_scan_type(void *data, enum scan_balance *scan_type)
{
	unsigned long ra_global = mi_stat_global(MI_STAT_READAHEAD);
	unsigned long nomap_global = mi_stat_global(MI_STAT_NOMAP);

	if (current->flags & PF_KSWAPD) {
		bool has_ra = !mi_readahead_list_empty();

		if ((has_ra || mi_abs_long((long)ra_global) > mi_mtmr_min_target) &&
		    !mi_mtmr_is_in_cooldown()) {
			unsigned long total =
				global_node_page_state(NR_ACTIVE_FILE) +
				global_node_page_state(NR_INACTIVE_FILE) +
				mi_abs_long((long)ra_global) +
				mi_abs_long((long)nomap_global);

			if ((total >> 10) >= 0xaf) {
				/* scan_balance: SCAN_ANON == 2 */
				*(int *)scan_type = 2;
				mi_mtmr_kswapd_wakeup_now(MI_MTMR_WAKEUP_KSWAPD);
			}
		}

		if (++kswapd_trace_count >= 1000) {
			char s[128] = {};
			unsigned long free_mb =
				global_zone_page_state(NR_FREE_PAGES) >> 8;
			unsigned long anon_mb =
				(global_node_page_state(NR_ACTIVE_ANON) +
				 global_node_page_state(NR_INACTIVE_ANON)) >> 8;
			unsigned long file_mb =
				(global_node_page_state(NR_ACTIVE_FILE) +
				 global_node_page_state(NR_INACTIVE_FILE)) >> 8;

			snprintf(s, sizeof(s), "I|%d| MTMR 07: %lu %lu %lu %lu %lu\n",
				 __task_pid_nr_ns(current, PIDTYPE_TGID, NULL),
				 free_mb, anon_mb, file_mb,
				 mi_abs_long((long)ra_global) >> 8,
				 mi_abs_long((long)nomap_global) >> 8);
			tracing_mark_write(s);
			kswapd_trace_count = 0;
		}
	}

	mi_dr_handle_tune_scan_type(scan_type);
}

static int mi_register_common_hooks(void)
{
	int ret;

	ret = register_trace_android_vh_lruvec_add_folio(mi_vh_lruvec_add_folio, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "lruvec_add_folio", ret);
		return ret;
	}
	ret = register_trace_android_vh_lruvec_del_folio(mi_vh_lruvec_del_folio, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "lruvec_del_folio", ret);
		goto err_lru_add;
	}
	ret = register_trace_android_vh_mm_free_page(mi_vh_mm_free_page, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "mm_free_page", ret);
		goto err_lru_del;
	}
	ret = register_trace_android_vh_meminfo_proc_show(mi_vh_meminfo_proc_show, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "meminfo_proc_show", ret);
		goto err_mm_free;
	}
	ret = register_trace_android_vh_shrink_folio_list(mi_vh_shrink_folio_list, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "shrink_folio_list", ret);
		goto err_meminfo;
	}
	ret = register_trace_android_vh_tune_scan_type(mi_vh_tune_scan_type, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "tune_scan_type", ret);
		goto err_shrink_folio;
	}
	return 0;

err_shrink_folio:
	unregister_trace_android_vh_shrink_folio_list(mi_vh_shrink_folio_list, NULL);
err_meminfo:
	unregister_trace_android_vh_meminfo_proc_show(mi_vh_meminfo_proc_show, NULL);
err_mm_free:
	unregister_trace_android_vh_mm_free_page(mi_vh_mm_free_page, NULL);
err_lru_del:
	unregister_trace_android_vh_lruvec_del_folio(mi_vh_lruvec_del_folio, NULL);
err_lru_add:
	unregister_trace_android_vh_lruvec_add_folio(mi_vh_lruvec_add_folio, NULL);
	return ret;
}

int mi_mtmr_hooks_init(void)
{
	int ret = 0;

	if (READ_ONCE(mi_mtmr_hooks_is_inited))
		return 0;

	mutex_lock(&mi_mtmr_hooks_init_lock);
	if (!mi_mtmr_hooks_is_inited &&
	    (READ_ONCE(mi_readahead_lru_enable) ||
	     READ_ONCE(noncompress_lru_enable) ||
	     READ_ONCE(mi_nomap_lru_enable) ||
	     READ_ONCE(mi_vippagecache_enable) ||
	     READ_ONCE(mi_mtmr_cs_enabled) ||
	     READ_ONCE(mi_mtmr_dr_enabled))) {
		ret = mi_register_common_hooks();
		if (!ret) {
			mi_mtmr_hooks_is_inited = 1;
			pr_info("mi_mtmr: Common vendor hooks registered successfully\n");
		}
	}
	mutex_unlock(&mi_mtmr_hooks_init_lock);
	return ret;
}

void mi_mtmr_hooks_exit(void)
{
	if (!READ_ONCE(mi_mtmr_hooks_is_inited))
		return;

	mutex_lock(&mi_mtmr_hooks_init_lock);
	if (mi_mtmr_hooks_is_inited) {
		unregister_trace_android_vh_tune_scan_type(mi_vh_tune_scan_type, NULL);
		unregister_trace_android_vh_shrink_folio_list(mi_vh_shrink_folio_list, NULL);
		unregister_trace_android_vh_meminfo_proc_show(mi_vh_meminfo_proc_show, NULL);
		unregister_trace_android_vh_mm_free_page(mi_vh_mm_free_page, NULL);
		unregister_trace_android_vh_lruvec_del_folio(mi_vh_lruvec_del_folio, NULL);
		unregister_trace_android_vh_lruvec_add_folio(mi_vh_lruvec_add_folio, NULL);
		mi_mtmr_hooks_is_inited = 0;
		pr_info("mi_mtmr: Common vendor hooks unregistered\n");
	}
	mutex_unlock(&mi_mtmr_hooks_init_lock);
}

/* ---------------- reclaim thread ---------------- */

void mi_mtmr_kswapd_wakeup_now(enum mi_mtmr_wakeup_reason reason)
{
	WRITE_ONCE(mi_mtmr_kswapd_reason, reason);
	if (atomic_xchg(&mi_mtmr_kswapd_wakeup, 1) == 0)
		wake_up(&mi_mtmr_kswapd_wait);
}

bool mi_mtmr_is_in_cooldown(void)
{
	return time_before(jiffies, READ_ONCE(mi_mtmr_cooldown_expires));
}

static bool mi_system_kswapd_running(void)
{
	struct pglist_data *pgdat = NODE_DATA(0);
	struct task_struct *kswapd;
	bool running = false;

	mutex_lock(&pgdat->kswapd_lock);
	kswapd = pgdat->kswapd;
	if (kswapd)
		running = (READ_ONCE(kswapd->__state) == TASK_RUNNING);
	mutex_unlock(&pgdat->kswapd_lock);
	return running;
}

static int mi_mtmr_kswapd_func(void *unused)
{
	char s[128] = {};

	set_freezable();

	while (!kthread_should_stop()) {
		unsigned int reason;
		unsigned long v20 = 0;
		unsigned long v19 = 0;

		if (atomic_xchg(&mi_mtmr_kswapd_wakeup, 0) != 1) {
			wait_event_freezable(mi_mtmr_kswapd_wait,
					     atomic_read(&mi_mtmr_kswapd_wakeup) ||
					     kthread_should_stop());
			if (kthread_should_stop())
				break;
			atomic_xchg(&mi_mtmr_kswapd_wakeup, 0);
		}

		reason = READ_ONCE(mi_mtmr_kswapd_reason);
		if (reason != MI_MTMR_WAKEUP_THRESHOLD) {
			if (reason == MI_MTMR_WAKEUP_KSWAPD) {
				while (mi_system_kswapd_running()) {
					if (mi_abs_long((long)mi_stat_global(MI_STAT_NOMAP)) < 0x201)
						break;
					shrink_nomap(0x200);
				}

				if (mi_system_kswapd_running()) {
					while (mi_system_kswapd_running()) {
						unsigned long r;

						if (mi_readahead_list_empty() &&
						    mi_abs_long((long)mi_stat_global(MI_STAT_READAHEAD)) <=
						    mi_mtmr_min_target)
							break;
						r = shrink_readahead(0x200);
						atomic_long_add(r, &nr_readahead_kswapd_reclaimed);
						v20 += r;
						if (r)
							v19++;
					}
				}

				if (mi_readahead_list_empty() &&
				    mi_abs_long((long)mi_stat_global(MI_STAT_READAHEAD)) <=
				    mi_mtmr_min_target) {
					mi_mtmr_cooldown_expires =
						jiffies + msecs_to_jiffies(mi_readahead_lru_age_ms);
				}
			}
		} else {
			unsigned long inlist =
				mi_abs_long((long)mi_stat_global(MI_STAT_NOMAP));

			v19 = 0;
			v20 = 0;
			if (mi_mtmr_min_target != 0 &&
			    inlist > 2 * mi_mtmr_min_target) {
				unsigned long done = 0;

				while (1) {
					unsigned long r = shrink_nomap(0x200);

					if (r == 0)
						break;
					done += r;
					if (done >= mi_mtmr_min_target)
						break;
				}
			}
		}

		memset(s, 0, sizeof(s));
		snprintf(s, sizeof(s), "I|%d|MTMR 01: %lu/%lu %lu\n",
			 __task_pid_nr_ns(current, PIDTYPE_TGID, NULL),
			 v20, v19 << 9,
			 mi_stat_total(MI_STAT_READAHEAD));
		tracing_mark_write(s);
	}

	return 0;
}

int mi_mtmr_reclaim_init(void)
{
	struct task_struct *tsk;
	unsigned long total;
	int ret = 0;

	mutex_lock(&mi_mtmr_reclaim_lock);
	if (mi_mtmr_reclaim_is_inited) {
		mutex_unlock(&mi_mtmr_reclaim_lock);
		return 0;
	}

	total = totalram_pages();
	mi_mtmr_min_target = total * mi_mtmr_min_target_ratio / 100;
	mi_mtmr_max_target = total * 10 / 100;

	tsk = kthread_create_on_node(mi_mtmr_kswapd_func, NULL, NUMA_NO_NODE,
				     "mi_mtmr_kswapd");
	if (IS_ERR(tsk)) {
		ret = PTR_ERR(tsk);
		pr_err("mi_mtmr: Failed to create mi_mtmr_kswapd thread: %d\n", ret);
		mi_mtmr_kswapd_thread = NULL;
	} else {
		wake_up_process(tsk);
		mi_mtmr_kswapd_thread = tsk;
		mi_mtmr_kswapd_pid = tsk->pid;
		mi_mtmr_reclaim_is_inited = 1;
		pr_info("mi_mtmr: mi_mtmr reclaim thread started\n");
	}
	mutex_unlock(&mi_mtmr_reclaim_lock);
	return ret;
}

void mi_mtmr_reclaim_exit(void)
{
	mutex_lock(&mi_mtmr_reclaim_lock);
	if (!mi_mtmr_reclaim_is_inited) {
		mutex_unlock(&mi_mtmr_reclaim_lock);
		return;
	}
	if (mi_mtmr_kswapd_thread) {
		kthread_stop(mi_mtmr_kswapd_thread);
		mi_mtmr_kswapd_thread = NULL;
	}
	mi_mtmr_kswapd_pid = 0;
	mi_mtmr_reclaim_is_inited = 0;
	mutex_unlock(&mi_mtmr_reclaim_lock);
	pr_info("mi_mtmr: mi_mtmr reclaim thread stopped\n");
}

/* ---------------- top-level sysfs ---------------- */

static ssize_t ra_enable_show(struct kobject *kobj,
			      struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(mi_readahead_lru_enable) & 1);
}

static ssize_t ra_enable_store(struct kobject *kobj,
			       struct kobj_attribute *attr,
			       const char *buf, size_t count)
{
	bool v = false;
	int ret;

	ret = kstrtobool(buf, &v);
	if (ret)
		return ret;
	WRITE_ONCE(mi_readahead_lru_enable, v);
	if (v) {
		ret = mi_readahead_lru_init();
		if (ret) {
			WRITE_ONCE(mi_readahead_lru_enable, 0);
			return ret;
		}
	}
	return count;
}

static ssize_t nc_enable_show(struct kobject *kobj,
			      struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(noncompress_lru_enable) & 1);
}

static ssize_t nc_enable_store(struct kobject *kobj,
			       struct kobj_attribute *attr,
			       const char *buf, size_t count)
{
	bool v = false;
	int ret;

	ret = kstrtobool(buf, &v);
	if (ret)
		return ret;
	WRITE_ONCE(noncompress_lru_enable, v);
	if (v) {
		ret = mi_noncompress_lru_init();
		if (ret) {
			WRITE_ONCE(noncompress_lru_enable, 0);
			return ret;
		}
	}
	pr_info("mi_mtmr: noncompress LRU %s\n", v ? "enabled" : "disabled");
	return count;
}

static ssize_t nomap_enable_show(struct kobject *kobj,
				 struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(mi_nomap_lru_enable) & 1);
}

static ssize_t nomap_enable_store(struct kobject *kobj,
				  struct kobj_attribute *attr,
				  const char *buf, size_t count)
{
	bool v = false;
	int ret;

	ret = kstrtobool(buf, &v);
	if (ret)
		return ret;
	WRITE_ONCE(mi_nomap_lru_enable, v);
	if (v) {
		ret = mi_nomap_lru_init();
		if (ret) {
			WRITE_ONCE(mi_nomap_lru_enable, 0);
			return ret;
		}
	}
	return count;
}

static ssize_t min_target_ratio_show(struct kobject *kobj,
				     struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(mi_mtmr_min_target_ratio));
}

static ssize_t min_target_ratio_store(struct kobject *kobj,
				      struct kobj_attribute *attr,
				      const char *buf, size_t count)
{
	unsigned int v = 0;
	int ret;

	ret = kstrtouint(buf, 0, &v);
	if (ret)
		return ret;
	if (v < 1 || v > 10)
		return -EINVAL;
	WRITE_ONCE(mi_mtmr_min_target_ratio, v);
	mi_mtmr_min_target = totalram_pages() * v / 100;
	pr_info("mi_mtmr: min_target set to %lu (%u%%)\n", mi_mtmr_min_target, v);
	return count;
}

static ssize_t trace_enable_show(struct kobject *kobj,
				 struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(mi_mtmr_trace_enable) & 1);
}

static ssize_t trace_enable_store(struct kobject *kobj,
				  struct kobj_attribute *attr,
				  const char *buf, size_t count)
{
	bool v = false;
	int ret;

	ret = kstrtobool(buf, &v);
	if (ret)
		return ret;
	WRITE_ONCE(mi_mtmr_trace_enable, v);
	pr_info("mi_mtmr: trace %s\n", v ? "enabled" : "disabled");
	return count;
}

static ssize_t kshrinkslabd_enable_show(struct kobject *kobj,
					struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(mi_kshrinkslabd_enable) & 1);
}

static ssize_t kshrinkslabd_enable_store(struct kobject *kobj,
					 struct kobj_attribute *attr,
					 const char *buf, size_t count)
{
	bool v = false;
	int ret;

	ret = kstrtobool(buf, &v);
	if (ret)
		return ret;
	WRITE_ONCE(mi_kshrinkslabd_enable, v);
	if (v) {
		ret = mi_kshrinkslabd_init();
		if (ret) {
			WRITE_ONCE(mi_kshrinkslabd_enable, 0);
			return ret;
		}
	}
	return count;
}

static ssize_t vippagecache_enable_show(struct kobject *kobj,
					struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(mi_vippagecache_enable) & 1);
}

static ssize_t vippagecache_enable_store(struct kobject *kobj,
					 struct kobj_attribute *attr,
					 const char *buf, size_t count)
{
	bool v = false;
	int ret;

	ret = kstrtobool(buf, &v);
	if (ret)
		return ret;
	WRITE_ONCE(mi_vippagecache_enable, v);
	if (v) {
		ret = mi_vippagecache_init();
		if (ret) {
			WRITE_ONCE(mi_vippagecache_enable, 0);
			return ret;
		}
	}
	return count;
}

static ssize_t cs_enable_show(struct kobject *kobj,
			      struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(mi_mtmr_cs_enabled) & 1);
}

static ssize_t cs_enable_store(struct kobject *kobj,
			       struct kobj_attribute *attr,
			       const char *buf, size_t count)
{
	bool v = false;
	int ret;

	ret = kstrtobool(buf, &v);
	if (ret)
		return ret;
	WRITE_ONCE(mi_mtmr_cs_enabled, v);
	if (v) {
		ret = mi_mtmr_cs_init();
		if (ret) {
			WRITE_ONCE(mi_mtmr_cs_enabled, 0);
			return ret;
		}
	}
	return count;
}

static ssize_t dr_enable_show(struct kobject *kobj,
			      struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(mi_mtmr_dr_enabled) & 1);
}

static ssize_t dr_enable_store(struct kobject *kobj,
			       struct kobj_attribute *attr,
			       const char *buf, size_t count)
{
	bool v = false;
	int ret;

	ret = kstrtobool(buf, &v);
	if (ret)
		return ret;
	WRITE_ONCE(mi_mtmr_dr_enabled, v);
	if (v) {
		ret = mi_mtmr_dr_init();
		if (ret) {
			WRITE_ONCE(mi_mtmr_dr_enabled, 0);
			return ret;
		}
	}
	return count;
}

static ssize_t dfx_enable_show(struct kobject *kobj,
			       struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(mi_mtmr_dfx_enable) & 1);
}

static ssize_t dfx_enable_store(struct kobject *kobj,
				struct kobj_attribute *attr,
				const char *buf, size_t count)
{
	bool v = false;
	int ret;

	ret = kstrtobool(buf, &v);
	if (ret)
		return ret;
	WRITE_ONCE(mi_mtmr_dfx_enable, v);
	if (v) {
		ret = mi_mtmr_dfx_init();
		if (ret) {
			WRITE_ONCE(mi_mtmr_dfx_enable, 0);
			return ret;
		}
	}
	return count;
}

static struct kobj_attribute ra_enable_attr =
	__ATTR(readahead.enable, 0644, ra_enable_show, ra_enable_store);
static struct kobj_attribute nc_enable_attr =
	__ATTR(noncompress.enable, 0644, nc_enable_show, nc_enable_store);
static struct kobj_attribute nomap_enable_attr =
	__ATTR(nomap.enable, 0644, nomap_enable_show, nomap_enable_store);
static struct kobj_attribute min_target_ratio_attr =
	__ATTR(min_target_ratio, 0644, min_target_ratio_show, min_target_ratio_store);
static struct kobj_attribute trace_enable_attr =
	__ATTR(trace_enable, 0644, trace_enable_show, trace_enable_store);
static struct kobj_attribute kshrinkslabd_enable_attr =
	__ATTR(kshrinkslabd.enable, 0644, kshrinkslabd_enable_show,
	       kshrinkslabd_enable_store);
static struct kobj_attribute vippagecache_enable_attr =
	__ATTR(vippagecache.enable, 0644, vippagecache_enable_show,
	       vippagecache_enable_store);
static struct kobj_attribute cs_enable_attr =
	__ATTR(cs.enable, 0644, cs_enable_show, cs_enable_store);
static struct kobj_attribute dr_enable_attr =
	__ATTR(dr.enable, 0644, dr_enable_show, dr_enable_store);
static struct kobj_attribute dfx_enable_attr =
	__ATTR(dfx.enable, 0644, dfx_enable_show, dfx_enable_store);

static struct attribute *mi_mtmr_attrs[] = {
	&ra_enable_attr.attr,
	&nc_enable_attr.attr,
	&nomap_enable_attr.attr,
	&min_target_ratio_attr.attr,
	&trace_enable_attr.attr,
	&kshrinkslabd_enable_attr.attr,
	&vippagecache_enable_attr.attr,
	&cs_enable_attr.attr,
	&dr_enable_attr.attr,
	&dfx_enable_attr.attr,
	NULL,
};

static const struct attribute_group mi_mtmr_attr_group = {
	.attrs = mi_mtmr_attrs,
};

int mi_mtmr_sysfs_init(void)
{
	if (!mi_mtmr_kobj)
		return -EINVAL;
	return sysfs_create_group(mi_mtmr_kobj, &mi_mtmr_attr_group);
}

void mi_mtmr_sysfs_exit(void)
{
	if (mi_mtmr_kobj)
		sysfs_remove_group(mi_mtmr_kobj, &mi_mtmr_attr_group);
}

static int __init mi_mtmr_init(void)
{
	int ret;

	mi_mtmr_kobj = kobject_create_and_add("mi_mtmr", kernel_kobj);
	if (!mi_mtmr_kobj)
		return -ENOMEM;

	ret = mi_mtmr_sysfs_init();
	if (ret) {
		kobject_put(mi_mtmr_kobj);
		mi_mtmr_kobj = NULL;
		return ret;
	}

	mi_readahead_lru_init();
	mi_noncompress_lru_init();
	mi_nomap_lru_init();
	mi_kshrinkslabd_init();
	mi_vippagecache_init();
	mi_mtmr_cs_init();
	mi_mtmr_dfx_init();
	mi_mtmr_dr_init();

	pr_info("mi_mtmr: mi_mtmr has inited successfully\n");
	return 0;
}

static void __exit mi_mtmr_exit(void)
{
	mi_mtmr_dr_exit();
	mi_mtmr_dfx_exit();
	mi_mtmr_cs_exit();
	mi_vippagecache_exit();
	mi_kshrinkslabd_exit();
	mi_mtmr_reclaim_exit();
	mi_nomap_lru_exit();
	mi_noncompress_lru_exit();
	mi_readahead_lru_exit();
	mi_mtmr_hooks_exit();
	mi_mtmr_sysfs_exit();
	if (mi_mtmr_kobj) {
		kobject_put(mi_mtmr_kobj);
		mi_mtmr_kobj = NULL;
	}
	pr_info("mi_mtmr: mi_mtmr has exited successfully\n");
}

module_init(mi_mtmr_init);
module_exit(mi_mtmr_exit);

MODULE_DESCRIPTION("A module for multi-thread memory reclamation");
MODULE_LICENSE("GPL");

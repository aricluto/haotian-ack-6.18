// SPDX-License-Identifier: GPL-2.0
/*
 * mi_mtmr: kshrinkslabd slab reclaim worker and statistics.
 */
#include "mi_mtmr.h"
#include <linux/math64.h>

struct kshrinkslabd_stats kshrinkslabd_stats;
EXPORT_SYMBOL(kshrinkslabd_stats);

struct kshrinkslabd_control {
	u32 gfp_mask;
	u32 sleep_time;
	int slabinfo_last;
	int nid;
	int priority;
	int should_increase_sleep_time;
	int unused_field;
	int app_start;
	int skip_app_start;
	int urgent;
	int consec_low_count;
	unsigned long last_wakeup_jiffies;
};

static_assert(sizeof(struct kshrinkslabd_control) == 56);
static_assert(offsetof(struct kshrinkslabd_control, gfp_mask) == 0);
static_assert(offsetof(struct kshrinkslabd_control, sleep_time) == 4);
static_assert(offsetof(struct kshrinkslabd_control, nid) == 12);
static_assert(offsetof(struct kshrinkslabd_control, priority) == 16);
static_assert(offsetof(struct kshrinkslabd_control, app_start) == 28);
static_assert(offsetof(struct kshrinkslabd_control, skip_app_start) == 32);
static_assert(offsetof(struct kshrinkslabd_control, urgent) == 36);
static_assert(offsetof(struct kshrinkslabd_control, consec_low_count) == 40);
static_assert(offsetof(struct kshrinkslabd_control, last_wakeup_jiffies) == 48);

static struct kshrinkslabd_control kc;
static struct timer_list ks_app_launch_timer;
static DECLARE_WAIT_QUEUE_HEAD(kshrinkslabd_wait);
static struct task_struct *kshrinkslabd_tsk;
static int kshrinkslabd_pid;
static u8 kshrinkslabd_cpus_set;
static u8 kshrinkslabd_is_inited;
static u8 kshrinkslabd_sysfs_created;
static int max_priority;
static unsigned int slab_pressure_high_mb;
static unsigned int slab_pressure_low_mb;
static struct kobject *mi_kshrinkslabd_kobj;

static void kshrinkslabd_end_stats(void);

static void ks_app_launch_timer_cb(struct timer_list *timer)
{
	if (cmpxchg(&kc.app_start, 1, 0) == 1) {
		pr_warn("mi_mtmr: kshrinkslabd: app_start auto-reset to 0 after %dms timeout\n",
			3000);
		kshrinkslabd_end_stats();
	}
}

static void kshrinkslabd_end_stats(void)
{
	struct kshrinkslabd_stats *st = &kshrinkslabd_stats;
	unsigned long flags;
	u64 run_delta = 0, runnable_delta = 0;
	u64 now_ns;

	spin_lock_irqsave(&st->lock, flags);

	if (st->app_launch_start_ts != 0 && st->cur_fg_dr_time != 0) {
		u64 pct;

		now_ns = ktime_get_ns();
		if (now_ns != st->app_launch_start_ts) {
			pct = div64_u64(10000ULL * st->cur_fg_dr_time,
					now_ns - st->app_launch_start_ts);
			if (pct > st->fg_dr_time_max_pct)
				st->fg_dr_time_max_pct = pct;
			st->fg_dr_time_pct_sum += pct;
		}
	}

	if (st->cur_launch_has_fg_dr)
		st->fg_dr_count_launch++;

	if (kshrinkslabd_tsk) {
		u64 run = kshrinkslabd_tsk->se.sum_exec_runtime;
		u64 runnable = kshrinkslabd_tsk->sched_info.run_delay;

		run_delta = run >= st->baseline_run ?
			    run - st->baseline_run : 0;
		runnable_delta = runnable >= st->baseline_runnable ?
				 runnable - st->baseline_runnable : 0;
	}

	st->app_launch_start_ts = 0;
	st->app_launch_active = 0;
	st->shrinkslab_running_time += run_delta;
	st->shrinkslab_runnable_time += runnable_delta;
	st->kshrinkslab_wakeup_num += st->cur_wakeup_cnt;

	spin_unlock_irqrestore(&st->lock, flags);
}

static unsigned long ks_slab_pages(void)
{
	return global_node_page_state_pages(NR_SLAB_RECLAIMABLE_B);
}

static int kshrinkslabd(void *unused)
{
	char s[128] = {};

	current->flags |= PF_MEMALLOC | PF_KSWAPD;
	set_freezable();

	memset(&kc, 0, sizeof(kc));
	kc.gfp_mask = GFP_KERNEL;
	kc.sleep_time = READ_ONCE(max_sleep_time);
	kc.nid = 0;
	kc.priority = 4;
	kc.should_increase_sleep_time = 0;
	kc.app_start = 0;
	kc.skip_app_start = 0;
	kc.urgent = 0;
	kc.consec_low_count = 0;
	kc.last_wakeup_jiffies = 0;

	while (!kthread_should_stop()) {
		bool run_shrink = true;

		while (!kthread_should_stop()) {
			wait_event_freezable_timeout(kshrinkslabd_wait,
						     kthread_should_stop() ||
						     READ_ONCE(kc.urgent),
						     msecs_to_jiffies(READ_ONCE(kc.sleep_time)));
			if (kthread_should_stop())
				break;

			if (xchg(&kc.urgent, 0) == 1) {
				kc.consec_low_count = 0;
				kc.sleep_time = 1000;
				run_shrink = true;
				break;
			}

			if (READ_ONCE(kc.should_increase_sleep_time) == 1) {
				unsigned long slab_kb = 4 * ks_slab_pages();
				unsigned long high_kb =
					(unsigned long)READ_ONCE(slab_pressure_high_mb) << 10;
				unsigned long low_kb =
					(unsigned long)READ_ONCE(slab_pressure_low_mb) << 10;
				unsigned int base;

				if (kc.consec_low_count <= 4)
					kc.consec_low_count++;
				if (high_kb <= slab_kb)
					base = 1000;
				else if (low_kb >= slab_kb)
					base = 10000;
				else
					base = 9000 * (high_kb - slab_kb) /
					       (high_kb - low_kb) + 1000;

				{
					unsigned int sleep = base +
						5000 * kc.consec_low_count + 5000;
					unsigned int max_sleep = READ_ONCE(max_sleep_time);

					if (sleep <= 1000)
						sleep = 1000;
					if (sleep > max_sleep)
						sleep = max_sleep;
					kc.sleep_time = sleep;
				}
				run_shrink = false;
				continue;
			}

			kc.sleep_time = 1000;
			run_shrink = true;
			break;
		}

		if (kthread_should_stop() || !run_shrink)
			continue;

		/* LABEL_33: account wakeup and run shrink_slab */
		{
			unsigned long flags;

			spin_lock_irqsave(&kshrinkslabd_stats.lock, flags);
			kshrinkslabd_stats.shrinkslabd_wakeup_cnt++;
			if (READ_ONCE(kshrinkslabd_stats.app_launch_active))
				kshrinkslabd_stats.cur_wakeup_cnt++;
			spin_unlock_irqrestore(&kshrinkslabd_stats.lock, flags);
		}

		if (READ_ONCE(kc.app_start) == 1 &&
		    READ_ONCE(kc.skip_app_start) == 0)
			continue;

		if (kshrinkslabd_tsk && !kshrinkslabd_cpus_set) {
			cpumask_t max_mask, allowed;
			unsigned long best = 0;
			int cpu;

			cpumask_clear(&max_mask);
			for_each_possible_cpu(cpu) {
				unsigned long scale = per_cpu(cpu_scale, cpu);

				if (scale > best) {
					best = scale;
					cpumask_clear(&max_mask);
					cpumask_set_cpu(cpu, &max_mask);
				} else if (scale == best) {
					cpumask_set_cpu(cpu, &max_mask);
				}
			}
			cpumask_andnot(&allowed, cpu_online_mask, &max_mask);
			if (!cpumask_empty(&allowed)) {
				set_cpus_allowed_ptr(kshrinkslabd_tsk, &allowed);
				kshrinkslabd_cpus_set = 1;
			} else {
				pr_warn("mi_mtmr: kshrinkslabd: set_cpus affinity_mask empty, bind failed\n");
			}
		}

		kc.priority = max_priority;
		max_priority = 12;

		{
			int pid = __task_pid_nr_ns(current, PIDTYPE_TGID, NULL);

			memset(s, 0, sizeof(s));
			snprintf(s, sizeof(s), "B|%d|MTMR 05: %u\n", pid,
				 (unsigned int)kc.priority);
			tracing_mark_write(s);
		}

		{
			ktime_t t0 = ktime_get();
			unsigned int freed = 0;
			struct mem_cgroup *memcg;

			memcg = mem_cgroup_iter(NULL, NULL, NULL);
			do {
				freed += shrink_slab(READ_ONCE(kc.gfp_mask),
						     READ_ONCE(kc.nid), memcg,
						     READ_ONCE(kc.priority));
				memcg = mem_cgroup_iter(NULL, memcg, NULL);
			} while (memcg);

			{
				int pid = __task_pid_nr_ns(current, PIDTYPE_TGID, NULL);

				memset(s, 0, sizeof(s));
				snprintf(s, sizeof(s), "E|%d|MTMR 05\n", pid);
				tracing_mark_write(s);
				memset(s, 0, sizeof(s));
				snprintf(s, sizeof(s), "I|%d|MTMR 05: %u\n",
					 pid, freed);
				tracing_mark_write(s);
			}
			pr_info("mi_mtmr: shrink_slab: freed=%u priority=%u slab=%lukB wait=%ums\n",
				freed, (unsigned int)kc.priority,
				4 * ks_slab_pages(),
				(unsigned int)kc.sleep_time);

			{
				unsigned long flags;

				spin_lock_irqsave(&kshrinkslabd_stats.lock, flags);
				kshrinkslabd_stats.shrinkslabd_time +=
					div64_u64(ktime_get_ns() -
						  ktime_to_ns(t0), 1000);
				spin_unlock_irqrestore(&kshrinkslabd_stats.lock, flags);
			}

			{
				int v64 = 0;

				if (freed != 0) {
					unsigned long flags;

					spin_lock_irqsave(&kshrinkslabd_stats.lock, flags);
					kshrinkslabd_stats.shrinkslabd_obj_num += freed;
					if (READ_ONCE(kshrinkslabd_stats.app_launch_active))
						kshrinkslabd_stats.cur_obj_num += freed;
					spin_unlock_irqrestore(&kshrinkslabd_stats.lock, flags);

					if ((freed >> 4) > 0x270) {
						kc.consec_low_count = 0;
						v64 = 0;
					} else {
						if (kc.consec_low_count > 4)
							v64 = 1;
						else {
							kc.consec_low_count++;
							v64 = 1;
						}
					}
				} else {
					if (kc.consec_low_count > 4)
						v64 = 1;
					else {
						kc.consec_low_count++;
						v64 = 1;
					}
				}

				{
					unsigned long slab_kb = 4 * ks_slab_pages();
					unsigned long high_kb =
						(unsigned long)READ_ONCE(slab_pressure_high_mb) << 10;
					unsigned long low_kb =
						(unsigned long)READ_ONCE(slab_pressure_low_mb) << 10;
					unsigned int base, add, sleep, max_sleep;

					{
						unsigned long flags;

						spin_lock_irqsave(&kshrinkslabd_stats.lock, flags);
						if (slab_kb > kshrinkslabd_stats.slab_max)
							kshrinkslabd_stats.slab_max = slab_kb;
						if (slab_kb < kshrinkslabd_stats.slab_min)
							kshrinkslabd_stats.slab_min = slab_kb;
						spin_unlock_irqrestore(&kshrinkslabd_stats.lock, flags);
					}

					if (high_kb <= slab_kb) {
						base = 1000;
						if (freed == 0) {
							add = 5000 * kc.consec_low_count + 5000;
							goto combine;
						}
					} else if (low_kb < slab_kb) {
						base = 9000 * (high_kb - slab_kb) /
						       (high_kb - low_kb) + 1000;
						if (freed == 0) {
							add = 5000 * kc.consec_low_count + 5000;
							goto combine;
						}
					} else {
						base = 10000;
						if (freed == 0) {
							add = 5000 * kc.consec_low_count + 5000;
							goto combine;
						}
					}
					add = v64 ? (2000 * kc.consec_low_count + 2000) : 0;
combine:
					sleep = base + add;
					if (sleep <= 1000)
						sleep = 1000;
					max_sleep = READ_ONCE(max_sleep_time);
					if (sleep > max_sleep)
						sleep = max_sleep;
					kc.sleep_time = sleep;
					kc.should_increase_sleep_time = 1;
					kc.skip_app_start = 0;
				}
			}
		}
	}

	current->flags &= ~(PF_MEMALLOC | PF_KSWAPD);
	return 0;
}

static void mi_vh_shrink_slab_bypass(void *data, gfp_t gfp_mask, int nid,
				     struct mem_cgroup *memcg, int priority,
				     bool *bypass)
{
	if (current->pid == READ_ONCE(kshrinkslabd_pid)) {
		*bypass = false;
	} else if (memcg == root_mem_cgroup) {
		int v;

		*bypass = true;
		WRITE_ONCE(kc.should_increase_sleep_time, 0);
		v = READ_ONCE(max_priority);
		if (v >= priority)
			v = priority;
		WRITE_ONCE(max_priority, v);
		if (priority <= 2) {
			WRITE_ONCE(kc.skip_app_start, 1);
			WRITE_ONCE(kc.urgent, 1);
			if (time_after_eq(jiffies,
					  READ_ONCE(kc.last_wakeup_jiffies) + 500)) {
				WRITE_ONCE(kc.last_wakeup_jiffies, jiffies);
				wake_up(&kshrinkslabd_wait);
			}
		}
	} else {
		*bypass = true;
	}
}

static ssize_t ks_app_launch_scenario_show(struct kobject *kobj,
					   struct kobj_attribute *attr,
					   char *buf)
{
	return sysfs_emit(buf, "%u\n", (unsigned int)READ_ONCE(kc.app_start));
}

static ssize_t ks_app_launch_scenario_store(struct kobject *kobj,
					    struct kobj_attribute *attr,
					    const char *buf, size_t count)
{
	int val = 0, old;
	int ret;

	ret = kstrtoint(buf, 10, &val);
	if (ret)
		return ret;
	if (val < 0 || val >= 2) {
		pr_warn("mi_mtmr: kshrinkslabd: app_launch_scenario only accepts 0 or 1, got %d\n",
			val);
		return -EINVAL;
	}

	old = xchg(&kc.app_start, val);
	if (old != val) {
		if (val != 0) {
			unsigned long flags;

			spin_lock_irqsave(&kshrinkslabd_stats.lock, flags);
			kshrinkslabd_stats.cur_fg_dr_time = 0;
			kshrinkslabd_stats.cur_launch_has_fg_dr = 0;
			kshrinkslabd_stats.cur_wakeup_cnt = 0;
			kshrinkslabd_stats.app_launch_count++;
			kshrinkslabd_stats.cur_obj_num = 0;
			if (kshrinkslabd_tsk) {
				kshrinkslabd_stats.baseline_run =
					kshrinkslabd_tsk->se.sum_exec_runtime;
				kshrinkslabd_stats.baseline_runnable =
					kshrinkslabd_tsk->sched_info.run_delay;
			}
			kshrinkslabd_stats.app_launch_start_ts = ktime_get_ns();
			mi_dr_reset_fg_tracking();
			kshrinkslabd_stats.app_launch_active = 1;
			spin_unlock_irqrestore(&kshrinkslabd_stats.lock, flags);
			mod_timer(&ks_app_launch_timer, jiffies + 750);
		} else {
			kshrinkslabd_end_stats();
			timer_delete(&ks_app_launch_timer);
		}
	}
	return count;
}

static ssize_t ks_stats_show(struct kobject *kobj, struct kobj_attribute *attr,
			     char *buf)
{
	struct kshrinkslabd_stats *st = &kshrinkslabd_stats;
	unsigned long flags;
	unsigned long pages;
	u64 v;
	int pos;

	spin_lock_irqsave(&st->lock, flags);
	pos = sysfs_emit_at(buf, 0, "exp:\n");
	pos += sysfs_emit_at(buf, pos, "ShrinkslabdWakeupCnt: %llu (count)\n",
			     st->shrinkslabd_wakeup_cnt);
	pos += sysfs_emit_at(buf, pos, "ShrinkslabdObjNum: %llu (pages)\n",
			     st->shrinkslabd_obj_num);
	v = st->shrinkslabd_wakeup_cnt ?
	    st->shrinkslabd_obj_num / st->shrinkslabd_wakeup_cnt : 0;
	pos += sysfs_emit_at(buf, pos, "ShrinkSlabEff: %llu (pages/wakeup)\n", v);
	pos += sysfs_emit_at(buf, pos, "ShrinkslabRunningTime: %llu (us)\n",
			     st->shrinkslab_running_time);
	pos += sysfs_emit_at(buf, pos, "ShrinkslabRunnableTime: %llu (us)\n",
			     st->shrinkslab_runnable_time);
	pos += sysfs_emit_at(buf, pos, "FgDrCount: %llu (count)\n",
			     st->fg_dr_count_launch);
	pos += sysfs_emit_at(buf, pos, "FgDrTimeMaxPct: %llu.%02llu%%\n",
			     st->fg_dr_time_max_pct / 100,
			     st->fg_dr_time_max_pct % 100);
	v = st->fg_dr_count_launch ?
	    st->fg_dr_time_pct_sum / st->fg_dr_count_launch : 0;
	pos += sysfs_emit_at(buf, pos, "FgDrTimeAvgPct: %llu.%02llu%%\n",
			     v / 100, v % 100);
	pos += sysfs_emit_at(buf, pos, "SlabMaxSize: %lu (kb)\n",
			     st->slab_max);
	pos += sysfs_emit_at(buf, pos, "SlabMinSize: %lu (kb)\n",
			     st->slab_min == (unsigned long)-1 ? 0 : st->slab_min);
	pos += sysfs_emit_at(buf, pos, "fault:\n");
	pos += sysfs_emit_at(buf, pos, "AppLaunchCount: %d (count)\n",
			     (int)st->app_launch_count);
	pos += sysfs_emit_at(buf, pos, "KshrinkslabWakeupNum: %llu (count)\n",
			     st->kshrinkslab_wakeup_num);
	pages = ks_slab_pages();
	pos += sysfs_emit_at(buf, pos, "SlabSize: %lu (kb)\n", 4 * pages);
	spin_unlock_irqrestore(&st->lock, flags);
	return pos;
}

static ssize_t ks_sleep_time_show(struct kobject *kobj,
				  struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(kc.sleep_time));
}

static ssize_t ks_sleep_time_store(struct kobject *kobj,
				   struct kobj_attribute *attr,
				   const char *buf, size_t count)
{
	unsigned int v = 0;
	int ret;

	ret = kstrtouint(buf, 10, &v);
	if (ret)
		return ret;
	if (v < 1000 || v > 30000) {
		pr_warn("mi_mtmr: kshrinkslabd: sleep_time %u out of range [%u, %u] ms\n",
			v, 1000, 30000);
		return -EINVAL;
	}
	WRITE_ONCE(kc.sleep_time, v);
	return count;
}

static ssize_t ks_priority_show(struct kobject *kobj,
				struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(kc.priority));
}

static ssize_t ks_priority_store(struct kobject *kobj,
				 struct kobj_attribute *attr,
				 const char *buf, size_t count)
{
	unsigned int v = 0;
	int ret;

	ret = kstrtouint(buf, 10, &v);
	if (ret)
		return ret;
	if (v >= 13) {
		pr_warn("mi_mtmr: kshrinkslabd: priority %u out of range [0, %u]\n",
			v, 12);
		return -EINVAL;
	}
	WRITE_ONCE(kc.priority, (int)v);
	return count;
}

static ssize_t ks_max_sleep_time_show(struct kobject *kobj,
				      struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(max_sleep_time));
}

static ssize_t ks_max_sleep_time_store(struct kobject *kobj,
				       struct kobj_attribute *attr,
				       const char *buf, size_t count)
{
	unsigned int v = 0;
	int ret;

	ret = kstrtouint(buf, 10, &v);
	if (ret)
		return ret;
	if (v < 1000 || v > 120000) {
		pr_warn("mi_mtmr: kshrinkslabd: max_sleep_time %u out of range [%u, %u] ms\n",
			v, 1000, 120000);
		return -EINVAL;
	}
	WRITE_ONCE(max_sleep_time, v);
	return count;
}

static ssize_t ks_slab_pressure_high_mb_show(struct kobject *kobj,
					     struct kobj_attribute *attr,
					     char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(slab_pressure_high_mb));
}

static ssize_t ks_slab_pressure_high_mb_store(struct kobject *kobj,
					      struct kobj_attribute *attr,
					      const char *buf, size_t count)
{
	unsigned int v = 0, low;
	int ret;

	ret = kstrtouint(buf, 10, &v);
	if (ret)
		return ret;
	low = READ_ONCE(slab_pressure_low_mb);
	if (v <= low || v > 2048) {
		pr_warn("mi_mtmr: kshrinkslabd: slab_pressure_high_mb %u out of range (%u, %u]\n",
			v, low, 2048);
		return -EINVAL;
	}
	WRITE_ONCE(slab_pressure_high_mb, v);
	return count;
}

static ssize_t ks_slab_pressure_low_mb_show(struct kobject *kobj,
					    struct kobj_attribute *attr,
					    char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(slab_pressure_low_mb));
}

static ssize_t ks_slab_pressure_low_mb_store(struct kobject *kobj,
					     struct kobj_attribute *attr,
					     const char *buf, size_t count)
{
	unsigned int v = 0, high;
	int ret;

	ret = kstrtouint(buf, 10, &v);
	if (ret)
		return ret;
	high = READ_ONCE(slab_pressure_high_mb);
	if (v < 50 || v >= high) {
		pr_warn("mi_mtmr: kshrinkslabd: slab_pressure_low_mb %u out of range [%u, %u)\n",
			v, 50, high);
		return -EINVAL;
	}
	WRITE_ONCE(slab_pressure_low_mb, v);
	return count;
}

static struct kobj_attribute ks_app_launch_scenario_attr =
	__ATTR(app_launch_scenario, 0644, ks_app_launch_scenario_show,
	       ks_app_launch_scenario_store);
static struct kobj_attribute ks_stats_attr =
	__ATTR(stats, 0444, ks_stats_show, NULL);
static struct kobj_attribute ks_sleep_time_attr =
	__ATTR(sleep_time, 0644, ks_sleep_time_show, ks_sleep_time_store);
static struct kobj_attribute ks_priority_attr =
	__ATTR(priority, 0644, ks_priority_show, ks_priority_store);
static struct kobj_attribute ks_max_sleep_time_attr =
	__ATTR(max_sleep_time, 0644, ks_max_sleep_time_show,
	       ks_max_sleep_time_store);
static struct kobj_attribute ks_slab_pressure_high_mb_attr =
	__ATTR(slab_pressure_high_mb, 0644, ks_slab_pressure_high_mb_show,
	       ks_slab_pressure_high_mb_store);
static struct kobj_attribute ks_slab_pressure_low_mb_attr =
	__ATTR(slab_pressure_low_mb, 0644, ks_slab_pressure_low_mb_show,
	       ks_slab_pressure_low_mb_store);

static struct attribute *kshrinkslabd_attrs[] = {
	&ks_app_launch_scenario_attr.attr,
	&ks_stats_attr.attr,
	&ks_sleep_time_attr.attr,
	&ks_priority_attr.attr,
	&ks_max_sleep_time_attr.attr,
	&ks_slab_pressure_high_mb_attr.attr,
	&ks_slab_pressure_low_mb_attr.attr,
	NULL,
};

static const struct attribute_group kshrinkslabd_attr_group = {
	.attrs = kshrinkslabd_attrs,
};

static void kshrinkslabd_sysfs_exit(void)
{
	if (kshrinkslabd_sysfs_created && mi_kshrinkslabd_kobj) {
		sysfs_remove_group(mi_kshrinkslabd_kobj, &kshrinkslabd_attr_group);
		kobject_put(mi_kshrinkslabd_kobj);
		mi_kshrinkslabd_kobj = NULL;
		kshrinkslabd_sysfs_created = 0;
	}
}

int mi_kshrinkslabd_init(void)
{
	struct kobject *kobj;
	unsigned long total_mb;
	unsigned int high, low;
	int ret;

	if (!READ_ONCE(mi_kshrinkslabd_enable))
		return 0;
	if (kshrinkslabd_is_inited)
		return 0;

	memset(&kc, 0, sizeof(kc));
	kc.gfp_mask = GFP_KERNEL;
	kc.sleep_time = READ_ONCE(max_sleep_time);
	kc.nid = 0;
	kc.priority = 4;

	memset(&kshrinkslabd_stats, 0, sizeof(kshrinkslabd_stats));
	spin_lock_init(&kshrinkslabd_stats.lock);
	kshrinkslabd_stats.slab_min = (unsigned long)-1;

	total_mb = totalram_pages() / 256;
	high = (unsigned int)(totalram_pages() / 0xa00);
	low = (unsigned int)(total_mb * 3 / 100);
	if (low < 50)
		low = 50;
	if (low >= high)
		high = low + 100;
	slab_pressure_high_mb = high;
	slab_pressure_low_mb = low;
	pr_info("mi_mtmr: kshrinkslabd: slab pressure thresholds: low=%uMB high=%uMB (total_ram=%luMB)\n",
		low, high, total_mb);

	timer_setup(&ks_app_launch_timer, ks_app_launch_timer_cb, 0);
	init_waitqueue_head(&kshrinkslabd_wait);

	if (!mi_mtmr_kobj)
		return -EINVAL;
	kobj = kobject_create_and_add("kshrinkslabd", mi_mtmr_kobj);
	if (!kobj)
		return -ENOMEM;
	mi_kshrinkslabd_kobj = kobj;
	ret = sysfs_create_group(kobj, &kshrinkslabd_attr_group);
	if (ret) {
		kobject_put(kobj);
		mi_kshrinkslabd_kobj = NULL;
		return ret;
	}
	kshrinkslabd_sysfs_created = 1;
	pr_info("mi_mtmr: kshrinkslabd sysfs initialized\n");

	ret = register_trace_android_vh_shrink_slab_bypass(mi_vh_shrink_slab_bypass, NULL);
	if (ret) {
		pr_err("mi_mtmr: Failed to register %s hook: %d\n",
		       "shrink_slab_bypass", ret);
		kshrinkslabd_sysfs_exit();
		return ret;
	}

	kshrinkslabd_tsk = kthread_create_on_node(kshrinkslabd, NULL,
						  NUMA_NO_NODE, "kshrinkslabd");
	if (IS_ERR(kshrinkslabd_tsk)) {
		ret = PTR_ERR(kshrinkslabd_tsk);
		kshrinkslabd_tsk = NULL;
		pr_err("mi_mtmr: Failed to start shrink_slabd on node 0\n");
		unregister_trace_android_vh_shrink_slab_bypass(mi_vh_shrink_slab_bypass, NULL);
		kshrinkslabd_sysfs_exit();
		return ret;
	}
	WRITE_ONCE(kshrinkslabd_pid, kshrinkslabd_tsk->pid);
	wake_up_process(kshrinkslabd_tsk);
	kshrinkslabd_is_inited = 1;
	pr_info("mi_mtmr: kshrinkslabd init succeed!\n");
	return 0;
}

void mi_kshrinkslabd_exit(void)
{
	if (!kshrinkslabd_is_inited)
		return;

	timer_delete_sync(&ks_app_launch_timer);
	unregister_trace_android_vh_shrink_slab_bypass(mi_vh_shrink_slab_bypass, NULL);
	kshrinkslabd_sysfs_exit();
	if (kshrinkslabd_tsk) {
		kthread_stop(kshrinkslabd_tsk);
		kshrinkslabd_tsk = NULL;
	}
	kshrinkslabd_cpus_set = 0;
	kshrinkslabd_is_inited = 0;
	pr_info("mi_mtmr: kshrinkslabd exit succeed!\n");
}

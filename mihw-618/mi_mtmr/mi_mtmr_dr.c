// SPDX-License-Identifier: GPL-2.0
/*
 * mi_mtmr: direct reclaim tracking and scan balancing.
 */
#include "mi_mtmr.h"

static unsigned long limit_inactive_file_pages;
static unsigned long fg_dr_begin_ts;
static int fg_dr_pid;
static u8 mi_mtmr_dr_is_inited;

void mi_dr_reset_fg_tracking(void)
{
	WRITE_ONCE(fg_dr_begin_ts, 0);
	WRITE_ONCE(fg_dr_pid, 0);
}

void mi_dr_handle_tune_scan_type(enum scan_balance *scan_type)
{
	if (!READ_ONCE(mi_mtmr_dr_is_inited))
		return;
	if (!test_bit(MI_MTMR_TASK_FLAG_DR, mi_task_flags_ptr(current)))
		return;
	if (!is_qos_task(current))
		return;
	if (global_node_page_state(NR_INACTIVE_FILE) >
	    limit_inactive_file_pages)
		*(int *)scan_type = 3; /* SCAN_FILE */
}

static void mi_vh_direct_reclaim_begin(void *data, int *prio)
{
	char s[128] = {};
	unsigned long flags;
	int pid;

	set_bit(MI_MTMR_TASK_FLAG_DR, mi_task_flags_ptr(current));

	if (READ_ONCE(kshrinkslabd_stats.app_launch_active) &&
	    is_fg_main_process()) {
		WRITE_ONCE(fg_dr_pid, current->pid);
		WRITE_ONCE(fg_dr_begin_ts, (unsigned long)ktime_get_ns());
		spin_lock_irqsave(&kshrinkslabd_stats.lock, flags);
		kshrinkslabd_stats.cur_launch_has_fg_dr = 1;
		spin_unlock_irqrestore(&kshrinkslabd_stats.lock, flags);
	}

	pid = __task_pid_nr_ns(current, PIDTYPE_TGID, NULL);
	memset(s, 0, sizeof(s));
	snprintf(s, sizeof(s),
		 "I|%d| MTMR 06: %d %lu %lu %lu %lu %lu %lu %lu\n",
		 pid, is_qos_task(current) ? 1 : 0,
		 global_zone_page_state(NR_FREE_PAGES) >> 8,
		 global_node_page_state(NR_ACTIVE_ANON) >> 8,
		 global_node_page_state(NR_INACTIVE_ANON) >> 8,
		 global_node_page_state(NR_ACTIVE_FILE) >> 8,
		 global_node_page_state(NR_INACTIVE_FILE) >> 8,
		 mi_abs_long((long)mi_stat_global(MI_STAT_READAHEAD)) >> 8,
		 mi_abs_long((long)mi_stat_global(MI_STAT_NOMAP)) >> 8);
	tracing_mark_write(s);
}

static void mi_vh_direct_reclaim_end(void *data, int prio)
{
	unsigned long flags;

	clear_bit(MI_MTMR_TASK_FLAG_DR, mi_task_flags_ptr(current));

	if (READ_ONCE(kshrinkslabd_stats.app_launch_active) &&
	    current->pid == READ_ONCE(fg_dr_pid)) {
		unsigned long begin = READ_ONCE(fg_dr_begin_ts);

		if (begin) {
			u64 now = (u64)ktime_get_ns();

			if (now > begin) {
				spin_lock_irqsave(&kshrinkslabd_stats.lock, flags);
				kshrinkslabd_stats.cur_fg_dr_time += now - begin;
				spin_unlock_irqrestore(&kshrinkslabd_stats.lock, flags);
			}
		}
		WRITE_ONCE(fg_dr_begin_ts, 0);
		WRITE_ONCE(fg_dr_pid, 0);
	}
}

int mi_mtmr_dr_init(void)
{
	int ret;

	if (!READ_ONCE(mi_mtmr_dr_enabled))
		return 0;
	if (mi_mtmr_dr_is_inited)
		return 0;

	ret = mi_mtmr_hooks_init();
	if (ret)
		return ret;

	limit_inactive_file_pages = totalram_pages() >> 3;

	ret = register_trace_android_vh_direct_reclaim_begin(
		mi_vh_direct_reclaim_begin, NULL);
	if (ret) {
		pr_err("mi_mtmr: dr Failed to register %s hook: %d\n",
		       "direct_reclaim_begin", ret);
		return ret;
	}
	ret = register_trace_android_vh_direct_reclaim_end(
		mi_vh_direct_reclaim_end, NULL);
	if (ret) {
		pr_err("mi_mtmr: dr Failed to register %s hook: %d\n",
		       "direct_reclaim_end", ret);
		unregister_trace_android_vh_direct_reclaim_begin(
			mi_vh_direct_reclaim_begin, NULL);
		return ret;
	}
	mi_mtmr_dr_is_inited = 1;
	pr_info("mi_mtmr: dr init success, file_limit: %lu\n",
		limit_inactive_file_pages);
	return 0;
}

void mi_mtmr_dr_exit(void)
{
	if (!mi_mtmr_dr_is_inited)
		return;
	unregister_trace_android_vh_direct_reclaim_end(
		mi_vh_direct_reclaim_end, NULL);
	unregister_trace_android_vh_direct_reclaim_begin(
		mi_vh_direct_reclaim_begin, NULL);
	mi_mtmr_dr_is_inited = 0;
	pr_info("mi_mtmr: dr exit success\n");
}

// SPDX-License-Identifier: GPL-2.0
/*
 * mi_mtmr: DFX sysfs reporting.
 */
#include "mi_mtmr.h"

static u8 mi_mtmr_dfx_is_inited;
static struct kobject *dfx_kobj;

static ssize_t dfx_exp_show(struct kobject *kobj, struct kobj_attribute *attr,
			    char *buf)
{
	struct kshrinkslabd_stats *st = &kshrinkslabd_stats;
	unsigned long flags;
	unsigned long scan = (unsigned long)atomic_long_read(&nr_readahead_sysfs_scanned);
	unsigned long ratio;
	unsigned long nomap_scan =
		(unsigned long)atomic_long_read(&nomap_shrink_nr_to_scan_sum);
	unsigned long nomap_ratio;
	u64 max_pct, sum_pct, avg_pct;
	int pos;

	pos = sysfs_emit_at(buf, 0, "%-24s %10d\n", "CsMaxPages:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10d\n", "CsMaxFaultNum:", 2);
	pos += sysfs_emit_at(buf, pos, "%-24s %10lu\n", "RaMaxPages:",
			     (unsigned long)atomic_long_read(&nr_readahead_max));
	ratio = scan ? 100UL * (unsigned long)atomic_long_read(&nr_reclaim_from_sysfs) / scan : 0;
	pos += sysfs_emit_at(buf, pos, "%-24s %9lu%%\n",
			     "RaScanReclaimRatio:", ratio);
	pos += sysfs_emit_at(buf, pos, "%-24s %10lu\n", "NomapMaxPages:",
			     (unsigned long)atomic_long_read(&nr_nomap_max));
	nomap_ratio = nomap_scan ?
		100UL * (unsigned long)atomic_long_read(&nomap_shrink_reclaimed_sum) / nomap_scan : 0;
	pos += sysfs_emit_at(buf, pos, "%-24s %9lu%%\n",
			     "NomapScanReclaimRatio:", nomap_ratio);
	pos += sysfs_emit_at(buf, pos, "%-24s %10lu\n", "MaxLowCompPages:",
			     (unsigned long)atomic_long_read(&nr_noncompress_max));
	pos += sysfs_emit_at(buf, pos, "%-24s %10d\n", "AppStartCnt:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (ns)\n", "AppStartTime:", 1ULL);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (ns)\n",
			     "KcompressdRunningTime:", 1ULL);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (count)\n",
			     "KcompressdWakeupCnt:", 1ULL);

	spin_lock_irqsave(&st->lock, flags);
	pos += sysfs_emit_at(buf, pos, "%-24s %10lu (kb)\n", "SlabMaxSize:",
			     st->slab_max);
	pos += sysfs_emit_at(buf, pos, "%-24s %10lu (kb)\n", "SlabMinSize:",
			     st->slab_min == (unsigned long)-1 ? 0 : st->slab_min);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (us)\n", "ShrinkslabdTime:",
			     st->shrinkslabd_time);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (count)\n",
			     "ShrinkslabdWakeupCnt:", st->shrinkslabd_wakeup_cnt);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (pages)\n",
			     "ShrinkslabdObjNum:", st->shrinkslabd_obj_num);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (count)\n", "FgDrCount:",
			     st->fg_dr_count_launch);
	max_pct = st->fg_dr_time_max_pct;
	pos += sysfs_emit_at(buf, pos, "%-24s %llu.%02llu%%\n",
			     "FgDrTimeMaxPct:", max_pct / 100, max_pct % 100);
	sum_pct = st->fg_dr_count_launch ?
		  st->fg_dr_time_pct_sum / st->fg_dr_count_launch : 0;
	avg_pct = sum_pct;
	pos += sysfs_emit_at(buf, pos, "%-24s %llu.%02llu%%\n",
			     "FgDrTimeAvgPct:", avg_pct / 100, avg_pct % 100);
	spin_unlock_irqrestore(&st->lock, flags);
	return pos;
}

static ssize_t dfx_exp_reset_store(struct kobject *kobj,
				   struct kobj_attribute *attr,
				   const char *buf, size_t count)
{
	struct kshrinkslabd_stats *st = &kshrinkslabd_stats;
	unsigned long flags;
	int val = 0;
	int ret;

	ret = kstrtoint(buf, 10, &val);
	if (ret || val != 0)
		return -EINVAL;

	atomic_long_set(&nr_readahead_max, 0);
	atomic_long_set(&nr_readahead_kswapd_reclaimed, 0);
	atomic_long_set(&nr_reclaim_from_sysfs, 0);
	atomic_long_set(&nr_readahead_sysfs_scanned, 0);
	atomic_long_set(&nr_nomap_max, 0);
	atomic_long_set(&nomap_shrink_reclaimed_sum, 0);
	atomic_long_set(&nomap_shrink_nr_to_scan_sum, 0);
	atomic_long_set(&nr_noncompress_max, 0);

	spin_lock_irqsave(&st->lock, flags);
	st->slab_max = 0;
	st->slab_min = (unsigned long)-1;
	st->shrinkslabd_time = 0;
	st->shrinkslabd_wakeup_cnt = 0;
	st->shrinkslabd_obj_num = 0;
	st->shrinkslab_running_time = 0;
	st->shrinkslab_runnable_time = 0;
	st->fg_dr_count_launch = 0;
	st->cur_fg_dr_time = 0;
	st->fg_dr_time_max_pct = 0;
	st->fg_dr_time_pct_sum = 0;
	spin_unlock_irqrestore(&st->lock, flags);

	pr_info("mi_mtmr: dfx dfx_exp stats reset\n");
	return count;
}

static ssize_t dfx_fault_show(struct kobject *kobj, struct kobj_attribute *attr,
			      char *buf)
{
	struct kshrinkslabd_stats *st = &kshrinkslabd_stats;
	unsigned long flags;
	unsigned long slab_kb = 4 * global_node_page_state_pages(NR_SLAB_RECLAIMABLE_B);
	unsigned long ra_total = mi_stat_total(MI_STAT_READAHEAD);
	unsigned long nomap_total = mi_stat_total(MI_STAT_NOMAP);
	u64 eff, max_pct, sum_pct;
	int pos;

	pos = sysfs_emit_at(buf, 0, "%-24s %10d\n", "SysAnonEff:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10d\n", "SysFileEff:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10d\n", "ExtRaEff:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10d\n", "ExtNomapEff:", 1);

	spin_lock_irqsave(&st->lock, flags);
	eff = st->shrinkslabd_wakeup_cnt ?
	      st->shrinkslabd_obj_num / st->shrinkslabd_wakeup_cnt : 0;
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu\n", "ShrinkSlabEff:", eff);
	pos += sysfs_emit_at(buf, pos, "%-24s %10lu\n", "ExtRaNum:", ra_total);
	pos += sysfs_emit_at(buf, pos, "%-24s %10lu\n", "ExtNomapNum:", nomap_total);
	pos += sysfs_emit_at(buf, pos, "%-24s %10d\n", "PgScanAnonNum:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10d\n", "CsNotificationNum:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10d\n", "CsControlNum:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10d\n", "CsRecentNum:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10d\n",
			     "CsFaultNotificationNum:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10d\n", "CsFaultControlNum:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10d\n", "CsFaultRecentsNum:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10d (count)\n",
			     "KcompressdQuNum:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (pages)\n",
			     "KcompressdAddedNum:", 1ULL);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (pages)\n",
			     "KcompressdCompNum:", 1ULL);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (pages)\n",
			     "KswapdScanNum:", 1ULL);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (count)\n",
			     "KswapdWakeupNum:", 1ULL);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (count)\n",
			     "KcompressdWakeupNum:", 1ULL);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (count)\n",
			     "KshrinkslabWakeupNum:",
			     st->kshrinkslab_wakeup_num);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (ns)\n",
			     "KcompressdRunningTime:", 1ULL);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (ns)\n",
			     "KcompressdRunnableTime:", 1ULL);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (ns)\n",
			     "KswapdRunningTime:", 1ULL);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (ns)\n",
			     "KswapdRunnableTime:", 1ULL);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (us)\n",
			     "ShrinkslabRunningTime:",
			     st->shrinkslab_running_time);
	pos += sysfs_emit_at(buf, pos, "%-24s %10llu (us)\n",
			     "ShrinkslabRunnableTime:",
			     st->shrinkslab_runnable_time);
	pos += sysfs_emit_at(buf, pos, "%-24s %10d\n", "CsNotificationTime:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10d\n", "CsControlTime:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10d\n", "CsRecentTime:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10d\n", "AppStartTime:", 1);
	pos += sysfs_emit_at(buf, pos, "%-24s %10lu (kb)\n", "SlabSize:", slab_kb);
	spin_unlock_irqrestore(&st->lock, flags);
	return pos;
}

static struct kobj_attribute dfx_exp_attr =
	__ATTR(dfx_exp, 0444, dfx_exp_show, NULL);
static struct kobj_attribute dfx_exp_reset_attr =
	__ATTR(dfx_exp.reset, 0200, NULL, dfx_exp_reset_store);
static struct kobj_attribute dfx_fault_attr =
	__ATTR(dfx_fault, 0444, dfx_fault_show, NULL);

static struct attribute *dfx_attrs[] = {
	&dfx_exp_attr.attr,
	&dfx_exp_reset_attr.attr,
	&dfx_fault_attr.attr,
	NULL,
};

static const struct attribute_group dfx_attr_group = {
	.attrs = dfx_attrs,
};

int mi_mtmr_dfx_init(void)
{
	struct kobject *kobj;
	int ret;

	if (!READ_ONCE(mi_mtmr_dfx_enable))
		return 0;
	if (mi_mtmr_dfx_is_inited)
		return 0;
	if (!mi_mtmr_kobj)
		return -ENOMEM;

	kobj = kobject_create_and_add("dfx", mi_mtmr_kobj);
	if (!kobj) {
		pr_err("mi_mtmr: dfx sysfs init failed\n");
		return -ENOMEM;
	}
	dfx_kobj = kobj;
	ret = sysfs_create_group(kobj, &dfx_attr_group);
	if (ret) {
		kobject_put(kobj);
		dfx_kobj = NULL;
		pr_err("mi_mtmr: dfx sysfs init failed\n");
		return ret;
	}
	mi_mtmr_dfx_is_inited = 1;
	pr_info("mi_mtmr: dfx MTMR DFX init success\n");
	return 0;
}

void mi_mtmr_dfx_exit(void)
{
	if (!mi_mtmr_dfx_is_inited)
		return;
	if (dfx_kobj) {
		sysfs_remove_group(dfx_kobj, &dfx_attr_group);
		kobject_put(dfx_kobj);
		dfx_kobj = NULL;
	}
	mi_mtmr_dfx_is_inited = 0;
	pr_info("mi_mtmr: dfx MTMR DFX exit success\n");
}

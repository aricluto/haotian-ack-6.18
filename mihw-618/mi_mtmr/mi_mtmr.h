/* SPDX-License-Identifier: GPL-2.0 */
/*
 * mi_mtmr: Xiaomi multi-thread memory reclamation module, ported to
 * ACK 6.18.39 (SM8750 / haotian).
 */
#ifndef _MI_MTMR_H
#define _MI_MTMR_H

#include <linux/module.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/list.h>
#include <linux/mm.h>
#include <linux/mmzone.h>
#include <linux/mm_inline.h>
#include <linux/page-flags.h>
#include <linux/mm_types.h>
#include <linux/vmstat.h>
#include <linux/memcontrol.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/sched/sysctl.h>
#include <linux/kthread.h>
#include <linux/freezer.h>
#include <linux/wait.h>
#include <linux/timer.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/atomic.h>
#include <linux/string.h>
#include <linux/pid.h>
#include <linux/topology.h>
#include <linux/cpumask.h>
#include <linux/rcupdate.h>
#include <linux/cred.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/trace.h>
#include <trace/hooks/mm.h>
#include <trace/hooks/vmscan.h>
#include <asm/pgtable.h>
#include <asm/pgtable-hwdef.h>
#include <asm/pgtable-prot.h>

struct mem_cgroup;
extern bool is_qos_task(struct task_struct *task);
extern unsigned long shrink_slab(gfp_t gfp_mask, int nid,
				 struct mem_cgroup *memcg, int priority);
extern bool folio_isolate_lru(struct folio *folio);

/*
 * Folio flag mapping (stock 6.6 pageflags_ext bits 32..36):
 *   bit 32 PG_readahead_lru -> PG_oem_reserved_1
 *   bit 33 PG_noncompress   -> PG_oem_reserved_2
 *   bit 34 PG_nomap         -> PG_oem_reserved_3
 *   bit 35 PG_morechance    -> PG_oem_reserved_4
 *   bit 36 PG_pin           -> not mapped to a folio flag; CS pins
 *                              folios via PG_lru isolation + a ref.
 *
 * PG_oem_reserved_5 is used by ACK 6.18 itself (mm/readahead.c and
 * mm/vmscan.c forced-readahead workingset marker), so it is left alone.
 */
#define MI_FOLIO_FLAG_RA	PG_oem_reserved_1
#define MI_FOLIO_FLAG_NC	PG_oem_reserved_2
#define MI_FOLIO_FLAG_NOMAP	PG_oem_reserved_3
#define MI_FOLIO_FLAG_VIP	PG_oem_reserved_4

static_assert(PG_oem_reserved_1 < NR_PAGEFLAGS);
static_assert(PG_oem_reserved_2 < NR_PAGEFLAGS);
static_assert(PG_oem_reserved_3 < NR_PAGEFLAGS);
static_assert(PG_oem_reserved_4 < NR_PAGEFLAGS);
static_assert(PG_oem_reserved_4 != PG_oem_reserved_5);
/*
 * LRU_GEN/LRU_REFS use bits 53..57 and KASAN bits 58..61 on this config;
 * all four OEM bits live in 26..30, well below them.
 */
static_assert(PG_oem_reserved_4 < 32);

static inline bool mi_folio_test_flag(struct folio *folio, enum pageflags flag)
{
	return test_bit(flag, folio_flags(folio, 0));
}

static inline void mi_folio_set_flag(struct folio *folio, enum pageflags flag)
{
	set_bit(flag, folio_flags(folio, 0));
}

static inline void mi_folio_clear_flag(struct folio *folio, enum pageflags flag)
{
	clear_bit(flag, folio_flags(folio, 0));
}

static inline bool mi_folio_test_and_clear_flag(struct folio *folio,
						enum pageflags flag)
{
	return test_and_clear_bit(flag, folio_flags(folio, 0));
}

/*
 * Shared per-task flags word.  In stock 6.6 both mi_reclaim and mi_mtmr
 * used the same vendor task data word with disjoint bits (mi_reclaim:
 * bit0/bit2, mi_mtmr: bit3).  On 6.18 the same word maps to
 * android_vendor_data1[62] (walt uses slots 0..54, perf_helper slot 63).
 */
#define MI_MTMR_TASK_FLAGS_SLOT	62
#define MI_MTMR_TASK_FLAG_DR	3

static_assert(MI_MTMR_TASK_FLAGS_SLOT <
	      ARRAY_SIZE(((struct task_struct *)0)->android_vendor_data1));

static inline unsigned long *mi_task_flags_ptr(struct task_struct *p)
{
	return (unsigned long *)&p->android_vendor_data1[MI_MTMR_TASK_FLAGS_SLOT];
}

/*
 * Stock checked a Xiaomi per-memcg OEM control pointer stored in
 * mem_cgroup->android_oem_data1[0] (field at +72 had to be zero) before
 * inserting into the custom LRUs.  No module in this 6.18 tree populates
 * that slot, so the condition is always true here.
 */
static inline bool mi_memcg_ctrl_allows(struct folio *folio)
{
	return true;
}

static inline long mi_abs_long(long v)
{
	return v < 0 ? -v : v;
}

/* enums / structures shared across files */
enum mi_mtmr_wakeup_reason {
	MI_MTMR_WAKEUP_KSWAPD = 0,
	MI_MTMR_WAKEUP_THRESHOLD = 1,
};

enum page_attr {
	PAGE_FILE_VIP = 0,
	PAGE_FILE_FG = 1,
	PAGE_FILE_SYSTEM = 2,
	PAGE_FILE_BG = 3,
	PAGE_OTHERS = 4,
};

enum cs_type {
	CS_CONTROLCENTER = 0,
	CS_NOTIFICATION = 1,
	CS_NR = 2,
};

struct top_uid_info {
	unsigned int pid;
	unsigned int uid;
};

struct mi_readahead_lru {
	struct list_head head;
	unsigned long age_ts;
};

/* Exported ABI object: layout matches stock BTF (160 bytes). */
struct kshrinkslabd_stats {
	u32 app_launch_active;		/*   0 */
	u32 app_launch_count;		/*   4 */
	u64 shrinkslabd_time;		/*   8 (us) */
	u64 shrinkslabd_wakeup_cnt;	/*  16 */
	u64 shrinkslabd_obj_num;	/*  24 (pages) */
	unsigned long slab_max;		/*  32 (kB) */
	unsigned long slab_min;		/*  40 (kB) */
	u64 kshrinkslab_wakeup_num;	/*  48 */
	u64 shrinkslab_running_time;	/*  56 (us) */
	u64 shrinkslab_runnable_time;	/*  64 (us) */
	u64 fg_dr_count_launch;		/*  72 */
	u64 cur_fg_dr_time;		/*  80 (ns) */
	u64 fg_dr_time_max_pct;		/*  88 (pct * 100) */
	u64 fg_dr_time_pct_sum;		/*  96 (pct * 100) */
	u32 cur_launch_has_fg_dr;	/* 104 */
	u64 baseline_run;		/* 112 */
	u64 baseline_runnable;		/* 120 */
	u64 app_launch_start_ts;	/* 128 (ns) */
	u64 cur_wakeup_cnt;		/* 136 */
	u64 cur_obj_num;		/* 144 */
	spinlock_t lock;		/* 152 */
};

static_assert(sizeof(struct kshrinkslabd_stats) == 0xa0);
static_assert(offsetof(struct kshrinkslabd_stats, shrinkslabd_time) == 0x08);
static_assert(offsetof(struct kshrinkslabd_stats, slab_max) == 0x20);
static_assert(offsetof(struct kshrinkslabd_stats, cur_launch_has_fg_dr) == 0x68);
static_assert(offsetof(struct kshrinkslabd_stats, cur_wakeup_cnt) == 0x88);
static_assert(offsetof(struct kshrinkslabd_stats, lock) == 0x98);

extern struct kobject *mi_mtmr_kobj;
extern struct kshrinkslabd_stats kshrinkslabd_stats;

/* globals implemented in mi_mtmr_main.c */
extern u8 mi_readahead_lru_enable;
extern u8 noncompress_lru_enable;
extern u8 mi_nomap_lru_enable;
extern u8 mi_mtmr_trace_enable;
extern u8 mi_kshrinkslabd_enable;
extern u8 mi_vippagecache_enable;
extern u8 mi_mtmr_cs_enabled;
extern u8 mi_mtmr_dr_enabled;
extern u8 mi_mtmr_dfx_enable;

extern unsigned int mi_readahead_lru_count;
extern unsigned int mi_readahead_lru_age_ms;
extern unsigned int mi_mtmr_min_target_ratio;
extern unsigned int noncompress_ratio;
extern unsigned int max_sleep_time;
extern unsigned long mi_mtmr_min_target;
extern unsigned long mi_mtmr_max_target;

extern atomic_long_t nr_readahead_total;
extern atomic_long_t nr_noncompress;
extern atomic_long_t nr_nomap_inlist;
extern atomic_long_t nr_readahead_max;
extern atomic_long_t nr_reclaim_from_sysfs;
extern atomic_long_t nr_readahead_sysfs_scanned;
extern atomic_long_t nr_readahead_kswapd_reclaimed;
extern atomic_long_t nr_readahead_reclaimed;
extern atomic_long_t nr_noncompress_max;
extern atomic_long_t nr_noncompress_wp;
extern atomic_long_t nr_nomap_max;
extern atomic_long_t nomap_shrink_call_count;
extern atomic_long_t nomap_shrink_inlist_sum;
extern atomic_long_t nomap_shrink_nr_to_scan_sum;
extern atomic_long_t nomap_shrink_reclaimed_sum;
extern atomic_long_t nomap_shrink_failed_sum;
extern atomic_long_t nr_nomap_reclaimed;

extern int mi_mtmr_kswapd_pid;

enum mi_stat_kind {
	MI_STAT_READAHEAD = 0,
	MI_STAT_NONCOMPRESS = 1,
	MI_STAT_NOMAP = 2,
};

void mi_stat_add(enum mi_stat_kind kind, long delta);
unsigned long mi_stat_total(enum mi_stat_kind kind);
unsigned long mi_stat_global(enum mi_stat_kind kind);
void mi_stat_reset(enum mi_stat_kind kind);

void tracing_mark_write(const char *buf);

/* common hooks / reclaim */
int mi_mtmr_hooks_init(void);
void mi_mtmr_hooks_exit(void);
int mi_mtmr_reclaim_init(void);
void mi_mtmr_reclaim_exit(void);
void mi_mtmr_kswapd_wakeup_now(enum mi_mtmr_wakeup_reason reason);
bool mi_mtmr_is_in_cooldown(void);
extern unsigned long mi_mtmr_cooldown_expires;

/* sysfs */
int mi_mtmr_sysfs_init(void);
void mi_mtmr_sysfs_exit(void);

/* readahead / noncompress / nomap */
int mi_readahead_lru_init(void);
void mi_readahead_lru_exit(void);
int mi_noncompress_lru_init(void);
void mi_noncompress_lru_exit(void);
int mi_nomap_lru_init(void);
void mi_nomap_lru_exit(void);
int mi_readahead_lru_add_folio(struct folio *folio);
int mi_readahead_lru_del_folio(struct folio *folio);
void mi_noncompress_lru_add_folio(struct folio *folio);
void mi_noncompress_lru_del_folio(struct folio *folio);
void mi_nomap_lru_add_folio(struct folio *folio);
void mi_nomap_lru_del_folio(struct folio *folio);
bool mi_readahead_list_empty(void);

void mi_noncompress_add_folio(struct folio *folio);
unsigned long shrink_readahead(unsigned long nr_to_scan);
unsigned long shrink_nomap(unsigned long nr_to_scan);

/* vippagecache */
extern struct top_uid_info top_uids[5];
int mi_vippagecache_init(void);
void mi_vippagecache_exit(void);
enum page_attr get_folio_attr(struct folio *folio,
			      struct address_space *mapping);
void mi_shrink_folio_list_vip(struct folio *folio, bool dirty, bool writeback,
			      bool *keep);
bool find_top_pids(int pid);
bool is_fg_main_process(void);
bool is_game_scene(void);

/* kshrinkslabd */
int mi_kshrinkslabd_init(void);
void mi_kshrinkslabd_exit(void);

/* cs */
int mi_mtmr_cs_init(void);
void mi_mtmr_cs_exit(void);
void reclaim_cs_folio(enum cs_type type);

/* dfx */
int mi_mtmr_dfx_init(void);
void mi_mtmr_dfx_exit(void);

/* dr */
int mi_mtmr_dr_init(void);
void mi_mtmr_dr_exit(void);
void mi_dr_handle_tune_scan_type(enum scan_balance *scan_type);
void mi_dr_reset_fg_tracking(void);

#endif /* _MI_MTMR_H */

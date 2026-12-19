/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __SOC_QCOM_MI_DCVS_ARBI_H
#define __SOC_QCOM_MI_DCVS_ARBI_H

#include <linux/ktime.h>
#include <linux/spinlock.h>
#include <soc/qcom/dcvs.h>
#include <soc/qcom/pmu_lib.h>

#define MAX_MEMLAT_GRPS NUM_DCVS_HW_TYPES

enum common_ev_idx {
	INST_IDX,
	CYC_IDX,
	FE_STALL_IDX,
	BE_STALL_IDX,
	NUM_COMMON_EVS
};

enum grp_ev_idx {
	MISS_IDX,
	WB_IDX,
	ACC_IDX,
	NUM_GRP_EVS
};

struct cpu_ctrs {
	u64				common_ctrs[NUM_COMMON_EVS];
	u64				grp_ctrs[MAX_MEMLAT_GRPS][NUM_GRP_EVS];
};

struct cpu_stats {
	struct cpu_ctrs			prev;
	struct cpu_ctrs			curr;
	struct cpu_ctrs			delta;
	struct qcom_pmu_data		raw_ctrs;
	bool				idle_sample;
	ktime_t				sample_ts;
	ktime_t				last_sample_ts;
	spinlock_t			ctrs_lock;
	u32				freq_mhz;
	u32				fe_stall_pct;
	u32				be_stall_pct;
	u32				ipm[MAX_MEMLAT_GRPS];
	u32				wb_pct[MAX_MEMLAT_GRPS];
};

struct cpufreq_memfreq_map {
	unsigned int			cpufreq_mhz;
	unsigned int			memfreq_khz;
};

#if IS_ENABLED(CONFIG_MI_DCVS_ARBI)
void mi_record_pre_sampling_stats(struct cpu_stats *stats);
void mi_calculate_sampling_stats(struct cpu_stats *stats);
u32 mi_recalculate_freq_mhz(struct cpu_ctrs *delta, s64 delta_us, u32 freq_mhz);
void mi_cpufreq_to_memfreq(struct cpufreq_memfreq_map *map, u32 cpu_mhz);
u32 mi_calculate_mon_sampling_freq(u32 hw_type, u32 max_memfreq);
void mi_update_memlat_fp_vote(u32 max_freqs, int hw_type);
void mi_update_memlat_fp_vote_revert(u32 max_freqs, int hw_type);
#endif

#endif

/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _WALT_XIAOMI_H
#define _WALT_XIAOMI_H

#include <linux/types.h>

struct task_struct;
struct rq;
struct sched_entity;
struct cpufreq_policy;
struct workqueue_struct;
struct cpumask;
struct mutex;
struct mutex_waiter;
struct list_head;
struct metis_choose_cpu_args {
	unsigned long min_task_util;
	struct cpumask *skip_cpumask;
	struct cpumask *start_clus_cpumask;
	struct cpumask *render_clus_cpumask;
	struct cpumask *cpu_halt_cpumask;
	int order_index;
	int end_index;
};

/* Provided by mihw-618/vip_sched. */
extern void vip_init_task(struct task_struct *p);
extern void vip_init_rq(int cpu);
extern void vip_sched_enqueue_task_fair(struct rq *rq,
		struct task_struct *p, int flags);
extern void vip_sched_dequeue_task_fair(struct rq *rq,
		struct task_struct *p, int flags);
extern void vip_sched_check_preempt_wakeup(struct rq *rq,
		struct task_struct *p, bool *preempt, bool *nopreempt,
		int wake_flags, struct sched_entity *se, struct sched_entity *pse,
		int next_buddy_marked);
extern bool vip_sched_replace_next_task_fair_618(struct rq *rq,
		struct task_struct **p, struct task_struct *prev);
extern void vip_sched_schedule(struct task_struct *prev,
		struct task_struct *next, struct rq *rq);
extern void vip_sched_scheduler_tick(struct rq *rq);
extern int vip_sched_newidle_balance(struct rq *rq);
extern bool is_vip_task(struct task_struct *p);

/* Provided by mihw-618/plat_common. */
extern void plat_mi_game_task_fork(struct task_struct *p);
extern void plat_mi_game_scheduler_tick(struct rq *rq);
extern void plat_mi_game_schedule(struct task_struct *prev,
		struct task_struct *next, struct rq *rq);
extern void plat_get_wakeup_info(struct task_struct *p);
extern bool plat_game_should_skip_migrate(struct task_struct *p, int cpu);
extern void plat_mi_force_update_freq(unsigned int freq);
extern void plat_update_pkg_load(struct task_struct *p, int cpu, int b,
		u64 wallclock, u64 load);
extern void plat_update_frame_load(struct task_struct *p, struct rq *rq,
		unsigned int fstat, u64 wallclock, u64 irqtime, int event);
extern int plat_flt_enable(void);
extern void plat_game_get_ravg_window(unsigned int old_ravg_window);
extern void plat_mi_set_next_freq(void *nouse, unsigned long a,
		unsigned long b, unsigned long c, unsigned long *d,
		struct cpufreq_policy *policy, bool *e,
		unsigned int adaptive_low_freq,
		unsigned int adaptive_high_freq, unsigned int f);
extern int register_plat_func(unsigned int cmd, void *func);

/* Provided by mihw-618/rtg. */
extern bool os_cpu_is_task_prefer_cpu(struct task_struct *p, unsigned int cpu);
extern bool os_cpu_can_migrate_task(struct task_struct *p,
		unsigned int src_cpu, unsigned int dst_cpu);
extern void os_cpu_get_group_prefer_cpus(struct task_struct *p,
		struct cpumask *prefer_cpus);
extern unsigned long os_cpu_get_group_prefer_util(struct task_struct *p);
extern void os_cpu_init_rtg_grp_prefer_cpus(u8 prefer_cpus);

/* Provided by mihw-618/xr_qi. */
extern void os_cpu_android_vh_alter_mutex_list_add(void *unused,
		struct mutex *lock, struct mutex_waiter *waiter,
		struct list_head *list, bool *already_on_list);

/* Provided by mihw-618/mist. */
extern void mi_dflt_schedule_hook(void);
extern void trigger_mist_load_tracking(struct workqueue_struct *migt_wq);

/* Provided by mihw-618/plat_common. */
extern bool plat_game_skip_cpus(struct cpumask *mi_game_reserve_cpus);
extern bool plat_game_skip_cpus_rt(struct task_struct *p,
		struct cpumask *mi_game_reserve_cpus);
extern bool plat_game_should_skip_cpu_rt(struct task_struct *p, int cpu);
extern bool plat_game_check_rt(struct task_struct *p);
extern bool plat_game_vip_check(struct task_struct *p);
extern int plat_game_choose_exclusive_cpus(struct task_struct *p);
extern int plat_game_choose_cpu(struct task_struct *p);
extern void plat_mi_game_find_energy_hook(struct task_struct *p,
		bool *need_idle);
extern void plat_mi_game_walt_get_indicies(struct task_struct *p,
		int *order_index, int *end_index, int num_sched_clusters,
		bool *skip_walt_indicies, bool *energy_eval_needed);
extern int plat_game_choose_cpu_fastpath(struct task_struct *p,
		struct metis_choose_cpu_args *args, bool *should_skip);

/* Provided by walt-618/core_ctl.c and walt_cfs.c. */
extern void core_ctl_update(void);
extern unsigned long walt_get_capacity_orig_of(int cpu);

#endif /* _WALT_XIAOMI_H */

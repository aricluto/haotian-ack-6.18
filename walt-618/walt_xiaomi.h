/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _WALT_XIAOMI_H
#define _WALT_XIAOMI_H

#include <linux/types.h>

struct task_struct;
struct rq;
struct sched_entity;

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

#endif /* _WALT_XIAOMI_H */

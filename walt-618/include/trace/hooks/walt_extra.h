/* SPDX-License-Identifier: GPL-2.0 */
/* 7.3 port: vendor WALT hooks missing from the 7.3 vendor hook set */
#undef TRACE_SYSTEM
#define TRACE_SYSTEM walt_extra

#if !defined(_TRACE_HOOK_WALT_EXTRA_H) || defined(TRACE_HEADER_MULTI_READ)
#define _TRACE_HOOK_WALT_EXTRA_H

#include <trace/hooks/vendor_hooks.h>

struct rq;
struct task_struct;
struct sched_entity;
struct cpumask;

DECLARE_HOOK(android_rvh_preempt_disable,
	TP_PROTO(unsigned long ip, unsigned long parent_ip),
	TP_ARGS(ip, parent_ip));
DECLARE_HOOK(android_rvh_preempt_enable,
	TP_PROTO(unsigned long ip, unsigned long parent_ip),
	TP_ARGS(ip, parent_ip));
DECLARE_HOOK(android_rvh_irqs_disable,
	TP_PROTO(unsigned long ip, unsigned long parent_ip),
	TP_ARGS(ip, parent_ip));
DECLARE_HOOK(android_rvh_irqs_enable,
	TP_PROTO(unsigned long ip, unsigned long parent_ip),
	TP_ARGS(ip, parent_ip));

#endif /* _TRACE_HOOK_WALT_EXTRA_H */
/* This part must be outside protection */
#include <trace/define_trace.h>

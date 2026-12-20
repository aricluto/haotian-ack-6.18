#ifndef _HOSTTEST_PROBE_CPUMASK_H
#define _HOSTTEST_PROBE_CPUMASK_H

#include <linux/types.h>

#define HOSTTEST_NR_CPUS 64

struct cpumask {
	unsigned long bits[1];
};
typedef struct cpumask cpumask_t;

extern unsigned int nr_cpu_ids;
extern struct cpumask __cpu_possible_mask;
#define cpu_possible_mask ((const struct cpumask *)&__cpu_possible_mask)

static inline void cpumask_clear(struct cpumask *dst)
{
	dst->bits[0] = 0;
}

static inline void cpumask_copy(struct cpumask *dst,
				const struct cpumask *src)
{
	dst->bits[0] = src->bits[0];
}

static inline void cpumask_set_cpu(unsigned int cpu, struct cpumask *dst)
{
	if (cpu < HOSTTEST_NR_CPUS)
		dst->bits[cpu / 64] |= 1UL << (cpu % 64);
}

static inline bool cpumask_test_cpu(unsigned int cpu,
				    const struct cpumask *src)
{
	if (cpu >= HOSTTEST_NR_CPUS)
		return false;
	return (src->bits[cpu / 64] >> (cpu % 64)) & 1;
}

#endif

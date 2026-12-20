#ifndef _HOSTTEST_PROBE_IDR_H
#define _HOSTTEST_PROBE_IDR_H

struct idr {
	void *rt;
	unsigned int base;
	unsigned int next;
};

void idr_init(struct idr *idr);
void idr_destroy(struct idr *idr);

#endif

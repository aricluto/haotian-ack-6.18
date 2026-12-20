#ifndef _FAKE_COMPLETION_H
#define _FAKE_COMPLETION_H

struct completion { int done; };

void hosttest_wait_for_completion(struct completion *c) __attribute__((weak));

static inline void init_completion(struct completion *c) { c->done = 0; }
static inline void reinit_completion(struct completion *c) { c->done = 0; }
static inline void complete_all(struct completion *c) { c->done = 1; }
static inline void complete(struct completion *c) { c->done = 1; }
static inline void wait_for_completion(struct completion *c)
{
	if (hosttest_wait_for_completion)
		hosttest_wait_for_completion(c);
}
unsigned long hosttest_wait_for_completion_timeout(struct completion *c,
						   unsigned long timeout)
	__attribute__((weak));

static inline unsigned long wait_for_completion_timeout(struct completion *c,
							unsigned long timeout)
{
	if (hosttest_wait_for_completion_timeout)
		return hosttest_wait_for_completion_timeout(c, timeout);
	return 0;
}
#endif

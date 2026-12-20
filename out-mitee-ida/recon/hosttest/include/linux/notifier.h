#ifndef _FAKE_NOTIFIER_H
#define _FAKE_NOTIFIER_H
struct notifier_block { int (*notifier_call)(struct notifier_block *, unsigned long, void *); int priority; };
#endif

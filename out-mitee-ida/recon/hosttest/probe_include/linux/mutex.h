#ifndef _HOSTTEST_PROBE_MUTEX_H
#define _HOSTTEST_PROBE_MUTEX_H

#include_next <linux/mutex.h>

#ifndef DEFINE_MUTEX
#define DEFINE_MUTEX(name) struct mutex name = { .pad = { 0 } }
#endif

#endif

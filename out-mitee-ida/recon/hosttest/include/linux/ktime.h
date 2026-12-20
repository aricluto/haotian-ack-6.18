#ifndef _FAKE_KTIME_H
#define _FAKE_KTIME_H
struct timespec64 { long long tv_sec; long long tv_nsec; };
static inline void ktime_get_real_ts64(struct timespec64 *ts) { ts->tv_sec = 123456; ts->tv_nsec = 0; }
#endif

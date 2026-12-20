#ifndef _FAKE_DCACHE_H
#define _FAKE_DCACHE_H
struct path;
char *d_path(const struct path *path, char *buf, int buflen);
#endif

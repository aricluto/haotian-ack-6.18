#ifndef _HOSTTEST_PROBE_MODULE_H
#define _HOSTTEST_PROBE_MODULE_H

struct module;

#define THIS_MODULE ((struct module *)0)
#define __init
#define __exit

#define MODULE_DESCRIPTION(x)
#define MODULE_LICENSE(x)
#define MODULE_DEVICE_TABLE(type, name)

#define module_init(fn) int init_module(void) { return fn(); }
#define module_exit(fn) void cleanup_module(void) { fn(); }

#endif

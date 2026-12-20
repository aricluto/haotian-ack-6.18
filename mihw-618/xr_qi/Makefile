# SPDX-License-Identifier: GPL-2.0-only
ccflags-y += -I$(src) -I$(srctree)/kernel/sched -Wno-missing-prototypes -Wno-unused-function -Wno-unused-variable
obj-m += xr_qi.o
xr_qi-y := qi.o qi_hooks.o qi_percpu.o qi_rwsem.o qi_trace.o

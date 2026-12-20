# SPDX-License-Identifier: GPL-2.0-only
ccflags-y += -I$(src) -I$(srctree)/kernel/sched -I$(src)/../../walt-618/include -DCONFIG_SCHED_WALT=1 -Wno-missing-prototypes -Wno-unused-function -Wno-unused-variable
obj-m += mi_game.o
mi_game-y := params.o mi_game_load.o mi_game_ca.o flt.o

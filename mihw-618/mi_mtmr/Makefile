# SPDX-License-Identifier: GPL-2.0-only
ccflags-y += -I$(src) -Wno-missing-prototypes -Wno-unused-function -Wno-unused-variable

obj-m += mi_mtmr.o
mi_mtmr-y := mi_mtmr_main.o mi_mtmr_lru.o mi_mtmr_kshrinkslabd.o \
	mi_mtmr_vip.o mi_mtmr_cs.o mi_mtmr_dr.o mi_mtmr_dfx.o

# SPDX-License-Identifier: GPL-2.0
#
# Makefile for the linux kernel.
#

ccflags-y += -I$(srctree)/include/qcom-vendor

obj-$(CONFIG_QCOM_SCM)		+= qcom-scm.o
qcom-scm-objs += qcom_scm.o qcom_scm-smc.o qcom_scm-legacy.o
# QCOM_SCM selects QCOM_TZMEM; fold tzmem into qcom-scm to avoid a circular
# module dependency when CONFIG_QCOM_TZMEM_MODE_SHMBRIDGE=y (tzmem calls the
# exported qcom_scm_shm_bridge_* helpers in qcom_scm.c).
qcom-scm-objs += qcom_tzmem.o
obj-$(CONFIG_QCOM_QSEECOM)	+= qcom_qseecom.o
obj-$(CONFIG_QCOM_QSEECOM_UEFISECAPP) += qcom_qseecom_uefisecapp.o

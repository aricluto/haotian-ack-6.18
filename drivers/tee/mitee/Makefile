# SPDX-License-Identifier: GPL-2.0-only
ccflags-y += -I$(srctree)/include/qcom-vendor -I$(srctree)/drivers/tee/optee
obj-$(CONFIG_XIAOMI_MITEE) += mitee_dlkm.o

mitee_dlkm-y := mitee_queue.o mitee_smc_notify.o mitee_gunyah.o mitee_msgq_protocol.o mitee_msgq_replies.o mitee_msgq_transport.o mitee_msgq_control.o mitee_msgq_receiver.o mitee_msgq_notifier.o mitee_msgq_platform.o mitee_msgq_owner.o mitee_shm_pool.o mitee_msgq_device.o mitee_shm_message.o mitee_rpc_dispatch.o mitee_rpc_waitqueue.o mitee_yield.o mitee_tasks.o mitee_tui.o mitee_tui_shm.o mitee_tui_device.o \
	mitee_tee_params.o mitee_tee_memory.o mitee_tee_supp.o mitee_tee_ioctl.o \
	mitee_tee_session.o mitee_tee_rpc.o mitee_tee_platform.o

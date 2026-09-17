# SPDX-License-Identifier: GPL-2.0-only
# Copyright (C) 2024 Oplus. All rights reserved.

ccflags-y += -I$(srctree)/
ccflags-y += -I$(srctree)/block
ccflags-y += -I$(srctree)/drivers/md
ccflags-y += -I$(srctree)/../kernel_device_modules-6.6
obj-$(CONFIG_OPLUS_FEATURE_WQ_DYNPRIO) += oplus_wq_dynamic_priority.o
oplus_wq_dynamic_priority-y += oplus_wq_dynamic_priority_core.o oplus_wq_dynamic_priority_v1.o oplus_io_sched.o

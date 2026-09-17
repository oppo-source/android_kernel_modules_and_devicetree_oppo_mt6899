# SPDX-License-Identifier: GPL-2.0-only

ccflags-y += -I$(DEVICE_MODULES_PATH)/drivers/gpu/drm/mediatek/mediatek_v2
ccflags-y += -I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include/mt-plat

ccflags-y += -DCONFIG_OPLUS_IPS_FOR_MTK
ccflags-y += -DCONFIG_OPLUS_IPS_FOR_MTK_DDR

ccflags-y += -I$(srctree)/$(src)/..

obj-$(CONFIG_OPLUS_FEATURE_IPS) += oplus_pmu.o
obj-$(CONFIG_OPLUS_FEATURE_IPS) += oplus_ips.o
oplus_ips-objs := trace_ips.o ips_stats.o ips_governor.o ips_freqqos.o ips_core.o ips_memlat.o



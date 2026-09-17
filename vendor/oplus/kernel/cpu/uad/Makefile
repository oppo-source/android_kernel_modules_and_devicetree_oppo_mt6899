GCOV_PROFILE := y

obj-$(CONFIG_UA_KERNEL_CPU_IOCTL) += ua_cpu_ioctl.o
ua_cpu_ioctl-y += ua_ioctl/ua_ioctl_common.o
ua_cpu_ioctl-$(CONFIG_OPLUS_FEATURE_FRAME_BOOST) += ua_ioctl/frame_ioctl.o
ua_cpu_ioctl-y += ua_ioctl/touch_ioctl.o

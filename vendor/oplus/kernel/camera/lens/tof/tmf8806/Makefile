#
# Makefile for misc devices that really don't fit anywhere else.
#
ccflags-y += -I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/
oplus_camera_tmf8806-objs := ams_i2c.o tmf8806.o tmf8806_driver.o tmf8806_hex_interpreter.o tmf8806_image.o tmf8806_shim.o
obj-m += oplus_camera_tmf8806.o

# SPDX-License-Identifier: GPL-2.0-only
obj-m += accelp.o
accelp-y := dxgmodule.o hmgr.o misc.o dxgadapter.o ioctl.o dxgvmbus.o dxgprocess.o dxgsyncfile.o gpup_drm.o
ccflags-y += -I$(src)/include -D_MAIN_KERNEL_ -include linux/vmalloc.h

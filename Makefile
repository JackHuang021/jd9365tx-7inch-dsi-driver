# SPDX-License-Identifier: GPL-2.0
#
# Out-of-tree build for the Jadard JD9365TX I2C touchscreen driver.
#
# On the target board:
#   make
#   sudo make modules_install
#   make clean

ifneq ($(KERNELRELEASE),)

ccflags-y += -D__JADARD_KMODULE__
ccflags-y += -DCONFIG_TOUCHSCREEN_JADARD_DEBUG
ccflags-y += -I$(src)/jadard_touch

obj-m := jadard_touch.o
jadard_touch-objs := \
	jadard_touch/jadard_module.o \
	jadard_touch/jadard_ic_JD9365TX.o \
	jadard_touch/jadard_common.o \
	jadard_touch/jadard_platform.o \
	jadard_touch/jadard_debug.o

else

KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(shell pwd)

ifeq ($(wildcard $(KDIR)/Module.symvers),)
KBUILD_MODPOST_WARN := 1
export KBUILD_MODPOST_WARN
endif

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

modules_install: all
	$(MAKE) -C $(KDIR) M=$(PWD) modules_install

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean

.PHONY: all modules_install clean

endif

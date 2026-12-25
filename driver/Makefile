KDIR ?= /lib/modules/$(shell uname -r)/build
BACKPORTS ?=

ifeq ($(BACKPORTS),)
BP_ARGS :=
else
BP_ARGS := NOSTDINC_FLAGS="-nostdinc -I$(BACKPORTS)/backport-include/ -I$(BACKPORTS)/backport-include/uapi -I$(BACKPORTS)/include/ -I$(BACKPORTS)/include/uapi -include $(BACKPORTS)/backport-include/backport/backport.h" KBUILD_EXTRA_SYMBOLS="$(BACKPORTS)/Module.symvers.tmp"
endif

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) $(BP_ARGS) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean

# ==============================================================================
# BlockForge Out-of-Tree Linux Kernel Module Makefile
# ==============================================================================

obj-m += blockforge_mod.o

# Absolute path of this directory. Works in both passes: when invoked directly
# and when Kbuild re-reads this file from inside the kernel tree (where $(PWD)
# points at the kernel build directory, not here).
BF_MOD_DIR := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))

# Current kernel source / header directory
KDIR ?= /lib/modules/$(shell uname -r)/build

# Kbuild flags. ccflags-y replaces EXTRA_CFLAGS, which newer kernels ignore.
# -Wextra is not used: it trips on the kernel's own headers. Kernel warnings are
# fatal by default; build with BF_WERROR=0 to relax that on an untested kernel.
BF_WERROR ?= 1
ccflags-y += -I$(BF_MOD_DIR)/../include
ifeq ($(BF_WERROR),1)
ccflags-y += -Werror
endif

.PHONY: all clean load unload status

all:
	@if [ -d "$(KDIR)" ]; then \
		$(MAKE) -C $(KDIR) M=$(BF_MOD_DIR) modules; \
	else \
		echo ">>> [NOTICE] Linux kernel build directory not found at $(KDIR)."; \
		echo ">>> Install kernel headers via: sudo apt install linux-headers-\$$(uname -r)"; \
		echo ">>> (Skipping out-of-tree kernel binary compilation in userspace mode)"; \
	fi

clean:
	@if [ -d "$(KDIR)" ]; then \
		$(MAKE) -C $(KDIR) M=$(BF_MOD_DIR) clean; \
	fi
	@rm -f *.o *.ko *.mod.c *.mod *.symvers *.order .*.cmd

load:
	@if [ -f blockforge_mod.ko ]; then \
		sudo insmod blockforge_mod.ko && \
		sudo chmod 0666 /dev/blockforge_ctrl 2>/dev/null || true && \
		sudo chmod 0666 /dev/blockforge0 2>/dev/null || true; \
		echo "BlockForge module loaded successfully."; \
	else \
		echo "blockforge_mod.ko not built. Run 'make' first."; \
	fi

unload:
	@sudo rmmod blockforge_mod || true
	@echo "BlockForge module unloaded."

status:
	@lsmod | grep blockforge_mod || echo "Module not loaded."
	@ls -la /dev/blockforge_ctrl 2>/dev/null || true
	@ls -la /dev/blockforge0* 2>/dev/null || true

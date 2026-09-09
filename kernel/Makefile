# ==============================================================================
# BlockForge Out-of-Tree Linux Kernel Module Makefile
# ==============================================================================

obj-m += blockforge_mod.o

# Current kernel source / header directory
KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(shell pwd)
EXTRA_CFLAGS += -I$(PWD)/../include -Wall -Wextra -Werror

.PHONY: all clean load unload status

all:
	@if [ -d "$(KDIR)" ]; then \
		$(MAKE) -C $(KDIR) M=$(PWD) modules; \
	else \
		echo ">>> [NOTICE] Linux kernel build directory not found at $(KDIR)."; \
		echo ">>> Install kernel headers via: sudo apt install linux-headers-\$$(uname -r)"; \
		echo ">>> (Skipping out-of-tree kernel binary compilation in userspace mode)"; \
	fi

clean:
	@if [ -d "$(KDIR)" ]; then \
		$(MAKE) -C $(KDIR) M=$(PWD) clean; \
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

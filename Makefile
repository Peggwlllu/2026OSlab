.DEFAULT_GOAL := kernel

CC = riscv64-unknown-elf-gcc
LD = riscv64-unknown-elf-ld
OBJCOPY = riscv64-unknown-elf-objcopy
HOSTCC ?= cc
QEMU = qemu-system-riscv64
CFLAGS = -Wall -Werror -O -std=gnu99 -mcmodel=medany -ffreestanding \
         -nostdlib -fno-common -ggdb -march=rv64gc -fno-stack-protector -fno-pie \
         -msmall-data-limit=0 -mno-relax
LDFLAGS = -T kernel/kernel.ld -T kernel/bss.ld
LINK_SCRIPTS = kernel/kernel.ld kernel/bss.ld

LAB1_OBJS = kernel/entry.o kernel/start.o kernel/console.o kernel/printf.o kernel/main.o
OBJS = $(LAB1_OBJS) kernel/vectors.o kernel/trap.o kernel/trampoline.o \
       kernel/syscall.o kernel/proc.o kernel/userimg.o
KERNEL_DEPS = kernel/course_sid.h kernel/riscv.h kernel/types.h kernel/memlayout.h \
              kernel/defs.h kernel/lab2.h kernel/lab2_layout.h kernel/console_input.h

.PHONY: kernel test test-lab2 qemu clean clean-extra
.SECONDARY:

kernel: kernel/kernel

kernel/kernel: $(OBJS) $(LINK_SCRIPTS)
	$(LD) $(LDFLAGS) -o $@ $(OBJS)

kernel/%.o: kernel/%.c $(KERNEL_DEPS) Makefile
	$(CC) $(CFLAGS) -Ikernel -c -o $@ $<

kernel/%.o: kernel/%.S $(KERNEL_DEPS) Makefile
	$(CC) $(CFLAGS) -Ikernel -c -o $@ $<

# Assemble the course trampoline for Bare without editing its source.
# The original trampsec has no ELF allocation flags.
build/lab2/trampoline.o: kernel/trampoline.S $(KERNEL_DEPS) Makefile
	mkdir -p $(@D)
	sed '/^#include "memlayout.h"/a\#include "lab2_layout.h"\n#undef TRAPFRAME\n#define TRAPFRAME LAB2_TRAPFRAME' $< | \
	    $(CC) $(CFLAGS) -Ikernel -x assembler-with-cpp -c -o $@ -

kernel/trampoline.o: build/lab2/trampoline.o
	$(OBJCOPY) --set-section-alignment trampsec=4096 \
	    --rename-section trampsec=.text.trampoline,alloc,load,readonly,code,contents $< $@

# Course Makefile.upgrade build chain, with a fixed link address for Bare.
UPROGS = sh hi spin badecall bufstorm
TEST_PROGS = badecall bufstorm
UFLAGS = $(CFLAGS) -I. -Iuser
ULIB = user-flat/ulib.o user-flat/printf.o user-flat/usys.o
UDEPS = user/user.h kernel/syscall.h kernel/types.h kernel/stat.h kernel/fcntl.h \
        kernel/riscv.h kernel/vm.h Makefile
USER_BASE = $(shell awk '$$2 == "LAB2_USER_BASE" {print $$3}' kernel/lab2_layout.h)
STACK_BASE = $(shell awk '$$2 == "LAB2_STACK_BASE" {print $$3}' kernel/lab2_layout.h)

user/usys.S: user/usys.pl
	perl $< > $@

user-flat:
	mkdir -p $@

user-flat/%.o: user/%.c $(UDEPS) | user-flat
	$(CC) $(UFLAGS) -c -o $@ $<

user-flat/usys.o: user/usys.S $(UDEPS) | user-flat
	$(CC) $(UFLAGS) -c -o $@ $<

$(addprefix user-flat/,$(TEST_PROGS:=.o)): user-flat/%.o: support/tests/%.c $(UDEPS) | user-flat
	$(CC) $(UFLAGS) -c -o $@ $<

user-flat/%.elf: user-flat/%.o $(ULIB) user/user.ld user/lab2-bare.ld kernel/lab2_layout.h
	$(LD) --no-relax -T user/user.ld -T user/lab2-bare.ld -Ttext=$(USER_BASE) \
	    --defsym=__lab2_user_base=$(USER_BASE) --defsym=__lab2_stack_base=$(STACK_BASE) \
	    -o $@ $< $(ULIB)

user-flat/%.bin: user-flat/%.elf
	$(OBJCOPY) -O binary $< $@

# Each record contains start, end, name, then its aligned flat binary.
# The next record is at the previous binary end rounded up to 8 bytes.
kernel/userimg.S: Makefile $(addprefix user-flat/,$(UPROGS:=.bin))
	{ printf '.section .rodata\n .balign 8\n .global _uprog_table\n_uprog_table:\n'; \
	  for p in $(UPROGS); do \
	    printf ' .quad _uprog_%s_start\n .quad _uprog_%s_end\n .asciz "%s"\n .balign 8\n' \
	        "$$p" "$$p" "$$p"; \
	    printf ' .global _uprog_%s_start\n_uprog_%s_start:\n .incbin "user-flat/%s.bin"\n .global _uprog_%s_end\n_uprog_%s_end:\n .balign 8\n' \
	        "$$p" "$$p" "$$p" "$$p" "$$p"; \
	  done; \
	  printf ' .quad 0\n .quad 0\n'; \
	} > $@.tmp
	mv $@.tmp $@

LAB1_SOURCES = kernel/entry.S $(filter-out kernel/entry.c,$(LAB1_OBJS:.o=.c))

# Preserve the Lab 1 byte-for-byte and trap-free regressions in test images.
build/lab1-banner/kernel build/lab1-test/kernel: build/%/kernel: $(LINK_SCRIPTS) $(KERNEL_DEPS) \
                                                             $(LAB1_SOURCES) Makefile
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -DLAB1_ONLY $(if $(filter lab1-test,$*),-DLAB1_PRINTF_TEST) \
	    -Ikernel $(LDFLAGS) -o $@ $(LAB1_SOURCES)

test: build/lab1-banner/kernel build/lab1-test/kernel
	python3 tests/test_lab1.py --qemu $(QEMU)

LINE_OBJS = $(filter-out kernel/console.o,$(OBJS)) build/lab2-line/console.o
build/lab2-line/console.o: kernel/console.c $(KERNEL_DEPS) Makefile
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -DLAB2_TEST_LINE_MODE -Ikernel -c -o $@ $<

build/lab2-line/kernel: $(LINE_OBJS) $(LINK_SCRIPTS)
	$(LD) $(LDFLAGS) -o $@ $(LINE_OBJS)

build/lab2/test_console_input: tests/test_console_input.c kernel/console_input.h kernel/course_sid.h
	mkdir -p $(@D)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -I. -o $@ $<

test-lab2: kernel/kernel build/lab2-line/kernel build/lab2/test_console_input
	build/lab2/test_console_input
	python3 tests/test_lab2.py --qemu $(QEMU)

clean: clean-extra
	rm -f kernel/*.o kernel/kernel
	rm -rf build/lab1-banner build/lab1-test build/lab2 build/lab2-line

clean-extra:
	rm -rf user-flat kernel/userimg.S user/usys.S

# 验收环境固定(排雷环节禁止改动本行以下内容)
qemu: kernel/kernel
	$(QEMU) -machine virt -bios none -kernel kernel/kernel -nographic

.DEFAULT_GOAL := kernel

CC = riscv64-unknown-elf-gcc
LD = riscv64-unknown-elf-ld
OBJCOPY = riscv64-unknown-elf-objcopy
READELF = riscv64-unknown-elf-readelf
HOSTCC ?= cc
QEMU = qemu-system-riscv64
CPUS ?= 1
CFLAGS = -Wall -Werror -O -std=gnu99 -mcmodel=medany -ffreestanding \
         -nostdlib -fno-common -ggdb -march=rv64gc -fno-stack-protector -fno-pie \
         -msmall-data-limit=0 -mno-relax
LDFLAGS = -T kernel/kernel.ld -T kernel/bss.ld
LINK_SCRIPTS = kernel/kernel.ld kernel/bss.ld

LAB1_OBJS = kernel/entry.o kernel/start.o kernel/console.o kernel/printf.o kernel/main.o
OBJS = $(LAB1_OBJS) kernel/vectors.o kernel/trap.o kernel/trampoline.o \
       kernel/swtch.o kernel/spinlock.o kernel/kalloc.o kernel/vm.o \
       kernel/syscall.o kernel/proc.o kernel/userimg.o
KERNEL_DEPS = kernel/course_sid.h kernel/riscv.h kernel/types.h kernel/memlayout.h \
              kernel/defs.h kernel/spinlock.h kernel/param.h kernel/vm.h kernel/console_input.h

.PHONY: kernel test test-lab2 test-lab3 test-lab4 dump qemu clean clean-extra
.SECONDARY:

kernel: kernel/kernel

kernel/kernel: $(OBJS) $(LINK_SCRIPTS)
	$(LD) $(LDFLAGS) -o $@ $(OBJS)

kernel/%.o: kernel/%.c $(KERNEL_DEPS) Makefile
	$(CC) $(CFLAGS) -Ikernel -c -o $@ $<

kernel/%.o: kernel/%.S $(KERNEL_DEPS) Makefile
	$(CC) $(CFLAGS) -Ikernel -c -o $@ $<

# Derived user linker script: keeps user/user.ld untouched while separating
# read-only text/rodata from writable data/bss on a 4KB page boundary.
build/user-page.ld: user/user.ld Makefile
	mkdir -p $(@D)
	sed 's/^[[:space:]]*\.data[[:space:]]*:/  . = ALIGN(0x1000);\n  .data :/' $< > $@

# User programs linked at VA 0x0 and embedded with ELF segment boundaries.
UPROGS = sh hi spin badecall bufstorm badaccess memcap lab3test dumppagetable alt prio_test
UPROGS += bench lottery_test stride_test
TEST_PROGS = badecall bufstorm
UFLAGS = $(CFLAGS) -I. -Iuser -DSID=2024302111379
ULIB = user-flat/ulib.o user-flat/printf.o user-flat/usys.o user-flat/common.o
UDEPS = user/user.h user/common.h kernel/syscall.h kernel/types.h kernel/stat.h kernel/fcntl.h \
        kernel/riscv.h kernel/vm.h Makefile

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

user-flat/%.elf: user-flat/%.o $(ULIB) build/user-page.ld
	$(LD) --no-relax -T build/user-page.ld -o $@ $< $(ULIB)

user-flat/%.bin: user-flat/%.elf
	$(OBJCOPY) -O binary $< $@

kernel/userimg.S: support/gen_userimg.py Makefile $(addprefix user-flat/,$(UPROGS:=.elf)) $(addprefix user-flat/,$(UPROGS:=.bin))
	python3 support/gen_userimg.py --readelf $(READELF) --out $@ --bindir user-flat $(UPROGS)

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

SELFTEST_OBJS = $(patsubst kernel/%.o,build/lab3-selftest/%.o,$(OBJS))
build/lab3-selftest/%.o: kernel/%.c $(KERNEL_DEPS) Makefile
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -DLAB3_KERNEL_SELFTEST -Ikernel -c -o $@ $<

build/lab3-selftest/%.o: kernel/%.S $(KERNEL_DEPS) Makefile
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -DLAB3_KERNEL_SELFTEST -Ikernel -c -o $@ $<

build/lab3-selftest/kernel: $(SELFTEST_OBJS) $(LINK_SCRIPTS)
	$(LD) $(LDFLAGS) -o $@ $(SELFTEST_OBJS)

dump: kernel/kernel
	python3 tests/test_lab3.py --qemu $(QEMU) --dump-only

test-lab3: kernel/kernel build/lab3-selftest/kernel
	python3 tests/test_lab3.py --qemu $(QEMU)

test-lab4: kernel/kernel
	python3 tests/test_lab4.py --qemu $(QEMU)

clean: clean-extra
	rm -f kernel/*.o kernel/kernel
	rm -rf build/lab1-banner build/lab1-test build/lab2 build/lab2-line build/lab3-selftest build/user-page.ld

clean-extra:
	rm -rf user-flat kernel/userimg.S user/usys.S

# 验收环境固定(排雷环节禁止改动本行以下内容)
qemu: kernel/kernel
	$(QEMU) -machine virt -bios none -kernel kernel/kernel -smp $(CPUS) -nographic

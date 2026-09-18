# lab1 骨架 Makefile(课程提供;新增源文件时把它加进 OBJS)
CC   = riscv64-unknown-elf-gcc
LD   = riscv64-unknown-elf-ld
CFLAGS = -Wall -Werror -O -std=gnu99 -mcmodel=medany -ffreestanding \
         -nostdlib -fno-common -ggdb -march=rv64gc -fno-stack-protector -fno-pie \
         -msmall-data-limit=0 -mno-relax
QEMU = qemu-system-riscv64
LDFLAGS = -T kernel/bss.ld

OBJS = kernel/entry.o kernel/start.o kernel/console.o kernel/printf.o kernel/main.o

kernel/kernel: $(OBJS) kernel/kernel.ld kernel/bss.ld
	$(LD) -T kernel/kernel.ld $(LDFLAGS) -o $@ $(OBJS)

%.o: %.c kernel/riscv.h kernel/course_sid.h kernel/types.h kernel/memlayout.h kernel/defs.h Makefile
	$(CC) $(CFLAGS) -Ikernel -c -o $@ $<

%.o: %.S kernel/course_sid.h Makefile
	$(CC) $(CFLAGS) -Ikernel -c -o $@ $<

TEST_DIR = build/lab1-test
TEST_OBJS = $(patsubst kernel/%.o,$(TEST_DIR)/%.o,$(OBJS))

$(TEST_DIR):
	mkdir -p $@

$(TEST_DIR)/%.o: kernel/%.c kernel/riscv.h kernel/course_sid.h kernel/types.h kernel/memlayout.h kernel/defs.h Makefile | $(TEST_DIR)
	$(CC) $(CFLAGS) -DLAB1_PRINTF_TEST -Ikernel -c -o $@ $<

$(TEST_DIR)/%.o: kernel/%.S kernel/course_sid.h Makefile | $(TEST_DIR)
	$(CC) $(CFLAGS) -Ikernel -c -o $@ $<

$(TEST_DIR)/kernel: $(TEST_OBJS) kernel/kernel.ld kernel/bss.ld Makefile
	$(LD) -T kernel/kernel.ld $(LDFLAGS) -o $@ $(TEST_OBJS)

.PHONY: test qemu clean
test: kernel/kernel $(TEST_DIR)/kernel
	python3 tests/test_lab1.py --qemu $(QEMU)

# 验收环境固定(排雷环节禁止改动本行以下内容)
qemu: kernel/kernel
	$(QEMU) -machine virt -bios none -kernel kernel/kernel -nographic

clean:
	rm -f kernel/*.o kernel/kernel

# SPDX-License-Identifier: GPL-2.0-only
# 由Hermes Agent + DeepSeek-V4-Pro生成
#
# Reedx 内核构建脚本
#
# Copyright (C) 2026 Liu Chunyi
#
# 原理：
#   内核构建系统遵循 kbuild 的设计模式：
#
#   1. 顶层 Makefile 定义工具链、编译/链接标志
#   2. 每个源码目录的 Makefile 列出 obj-y（要编译的目标文件）
#   3. 使用 quiet_cmd_* / cmd_* 变量对和 $(call cmd,<name>) 宏
#      实现"短输出"（CC / LD / AR）+ 完整命令的双模输出
#   4. V=1 显示完整编译命令，默认显示简短状态行
#
#   构建流程：
#     .c 源文件  ──CC──▶  .o 目标文件  ──LD──▶  built-in.o（每目录）
#                                                  │
#                                          ┌───────┴───────┐
#                                          ▼               ▼
#                                     kernel.elf      kernel.elf
#                                   （ld -T 链接脚本）  （最终 ELF）
#
#   命名约定：
#     KBUILD_CFLAGS   — 内核 C 编译标志
#     KBUILD_LDFLAGS  — 内核链接标志
#     obj-y           — 子目录中列出要编译的目标文件
#     built-in.o      — 每目录的局部链接产物
#     srctree         — 源码树根目录
#

.DEFAULT_GOAL := all

# ========== 版本信息 ==========
VERSION = 0
PATCHLEVEL = 1
SUBLEVEL = 0
EXTRAVERSION =
KERNELRELEASE = $(VERSION).$(PATCHLEVEL).$(SUBLEVEL)$(EXTRAVERSION)

# ========== 架构与工具链 ==========
ARCH      ?= x86_64
CROSS_COMPILE ?= x86_64-linux-gnu-

CC         = $(CROSS_COMPILE)gcc
LD         = $(CROSS_COMPILE)ld
AR         = $(CROSS_COMPILE)ar
OBJCOPY    = $(CROSS_COMPILE)objcopy

# ========== 路径定义 ==========
srctree    := $(CURDIR)
objtree    := $(CURDIR)
build-dir  := build
script-dir := scripts

# ========== 包含路径与编译标志 ==========
# 探测编译器是否支持某选项
cc-option = $(shell if $(CC) $(1) -x c -c /dev/null -o /dev/null 2>/dev/null; then echo $(1); fi)
# -I 标志确保 #include <klib.h> 能从 $(srctree) 根目录和 $(srctree)/include 找到
KBUILD_CFLAGS := -I$(srctree) -I$(srctree)/include
# 内核基础标志
KBUILD_CFLAGS += -std=gnu99 -ffreestanding -fno-stack-protector -mno-red-zone
# 禁止内核生成 SIMD/x87 指令（中断/系统调用不保存用户 FPU 状态）
KBUILD_CFLAGS += $(call cc-option,-mno-sse) $(call cc-option,-mno-sse2)
KBUILD_CFLAGS += $(call cc-option,-mno-mmx) $(call cc-option,-mno-3dnow)
KBUILD_CFLAGS += $(call cc-option,-mno-avx) $(call cc-option,-mno-80387)
# 禁止未定义行为优化，与 Linux 内核保持一致
KBUILD_CFLAGS += $(call cc-option,-fno-strict-aliasing)
KBUILD_CFLAGS += $(call cc-option,-fno-common)
KBUILD_CFLAGS += $(call cc-option,-fno-strict-overflow)
KBUILD_CFLAGS += $(call cc-option,-fno-delete-null-pointer-checks)
KBUILD_CFLAGS += $(call cc-option,-fno-asynchronous-unwind-tables)
KBUILD_CFLAGS += $(call cc-option,-fno-tree-loop-distribute-patterns)
KBUILD_CFLAGS += -fno-builtin -nostdlib -m64 -g
KBUILD_CFLAGS += -Wall -Wno-unused-function -Wno-unused-variable -O2

# 链接标志
KBUILD_LDFLAGS := -nostdlib -static -T $(srctree)/kernel64.ld
KBUILD_LDFLAGS += -e KernelStart --gc-sections --build-id=none

# ========== 包含配置与构建辅助 ==========
# 生成的内核配置（由 make config 生成）
-include $(srctree)/include/config/auto.conf

# ========== 自动生成的编译信息 ==========
BUILD_NUM  := 1
BUILD_TIME := $(shell LC_ALL=C date -u '+%a %b %e %H:%M:%S UTC %Y')
BUILD_DEFS := -DREEDX_BUILD_NUM=$(BUILD_NUM) \
              -DREEDX_BUILD_TIME='"$(BUILD_TIME)"'

.PHONY: FORCE
FORCE:

# Kbuild 辅助宏（quiet_cmd_*, $(call cmd,...)）
include $(script-dir)/Kbuild.include

# ========== 源码目录列表（链接顺序即遍历顺序）==========
# 注意：init 必须在最前面，因为 KernelStart() 入口点在其中
core-dirs := init kernel lib drives mm fs

# ========== 读取各目录 Makefile 收集目标文件 ==========
# 每个子目录 Makefile 定义 obj-y := file1.o file2.o ...
# 这里通过 include + 前缀转换得到完整路径列表

obj-y :=
include init/Makefile
init-objs := $(addprefix $(build-dir)/init/, $(obj-y))

obj-y :=
include kernel/Makefile
kernel-objs := $(addprefix $(build-dir)/kernel/, $(obj-y))

obj-y :=
include lib/Makefile
lib-objs := $(addprefix $(build-dir)/lib/, $(obj-y))

obj-y :=
include drives/Makefile
drives-objs := $(addprefix $(build-dir)/drives/, $(obj-y))

obj-y :=
include mm/Makefile
mm-objs := $(addprefix $(build-dir)/mm/, $(obj-y))

obj-y :=
include fs/Makefile
fs-objs := $(addprefix $(build-dir)/fs/, $(obj-y))

# 所有目标文件
all-objs := $(init-objs) $(kernel-objs) $(lib-objs) $(drives-objs) $(mm-objs) $(fs-objs)

# 每个目录的 built-in.o（局部链接产物）
builtin-all := $(addprefix $(build-dir)/, \
                $(addsuffix /built-in.o, $(core-dirs)))

# ========== 默认目标 ==========
.PHONY: all
all: kernel.elf

# ========== 构建输出宏 ==========
# 每个构建步骤定义一对变量：
#   quiet_cmd_<name> — 短输出中显示的动作名（如 "CC", "LD"）
#   cmd_<name>       — 实际执行的命令
# 通过 $(call cmd,<name>) 调用

# --- C 编译 (.c → .o) ---
quiet_cmd_cc_o_c = CC
      cmd_cc_o_c = $(CC) $(KBUILD_CFLAGS) -c -o $@ $<

# --- 目录局部链接 (所有 .o → built-in.o) ---
quiet_cmd_ld_builtin = LD
      cmd_ld_builtin = $(LD) -r -o $@ $^

# --- 最终内核链接 (built-in.o... → kernel.elf) ---
quiet_cmd_ld_kernel = LD
      cmd_ld_kernel = $(LD) $(KBUILD_LDFLAGS) -o $@ $^

# --- 清理 ---
quiet_cmd_clean = CLEAN
      cmd_clean = rm -rf $(build-dir) kernel.elf

# --- 归档（备用） ---
quiet_cmd_ar = AR
      cmd_ar = rm -f $@; $(AR) cDPrST $@ $^

# ========== 模式规则：C 源文件 → 目标文件 ==========
# 使用静态模式规则，输出到 build/ 目录保持源码目录结构
# 例：init/main.c → build/init/main.o

$(all-objs): | $(build-dir)

# 编译信息每次都要刷新，入口文件跟着重编
$(build-dir)/init/main.o: KBUILD_CFLAGS += $(BUILD_DEFS)
$(build-dir)/init/main.o: FORCE

$(build-dir)/%.o: $(srctree)/%.c
	@mkdir -p $(dir $@)
	$(call cmd,cc_o_c)

# --- 汇编编译 (.S → .o) ---
quiet_cmd_as_s_S = AS
      cmd_as_s_S = $(CC) $(KBUILD_CFLAGS) -c -o $@ $<

$(build-dir)/%.o: $(srctree)/%.S
	@mkdir -p $(dir $@)
	$(call cmd,as_s_S)

# ========== 目录级链接规则 ==========
# 每个目录的 .o 文件通过 ld -r 合并为单个 built-in.o
# 原理：ld -r（部分链接/可重定位链接）将多个 .o 合并为一个，
#       符号重定位表仍然保留，最终链接时才解析所有符号

$(build-dir)/init/built-in.o: $(init-objs)
	$(call cmd,ld_builtin)

$(build-dir)/kernel/built-in.o: $(kernel-objs)
	$(call cmd,ld_builtin)

$(build-dir)/lib/built-in.o: $(lib-objs)
	$(call cmd,ld_builtin)

$(build-dir)/drives/built-in.o: $(drives-objs)
	$(call cmd,ld_builtin)

$(build-dir)/mm/built-in.o: $(mm-objs)
	$(call cmd,ld_builtin)

$(build-dir)/fs/built-in.o: $(fs-objs)
	$(call cmd,ld_builtin)

# ========== 最终链接：kernel.elf ==========
kernel.elf: $(builtin-all)
	$(call cmd,ld_kernel)

# ========== 确保 build/ 存在 ==========
$(build-dir):
	@mkdir -p $(build-dir)

# ========== make config：生成内核配置 ==========
# 解析 Kconfig 并生成 include/config/auto.conf
.PHONY: config
config:
	@echo "  CONF    include/config/auto.conf"
	@mkdir -p include/config
	@$(srctree)/scripts/kconfig.sh $(srctree) > include/config/auto.conf

# ========== make clean：清理构建产物 ==========
.PHONY: clean
clean:
	$(call cmd,clean)

# ========== 磁盘镜像与部署 ==========
MNT_DIR          := ./mnt
SYSTEM_DISK      := ./System.img
SYSTEM_DISK_SIZE := 400          #整盘大小(MiB)
ESP_SIZE_MIB     := 96           #ESP 大小, 剩下的全部给 ext2
ESP_TMP          := $(build-dir)/esp.img
EXT2_TMP         := $(build-dir)/ext2.img

# GPT 布局(512 字节扇区): p1 = ESP(FAT32) 从 1MiB 开始, p2 = ext2 接着排到盘尾
DISK_SECTORS     := $(shell expr $(SYSTEM_DISK_SIZE) \* 2048)
ESP_START        := 2048
ESP_COUNT        := $(shell expr $(ESP_SIZE_MIB) \* 2048)
EXT2_START       := $(shell expr $(ESP_START) + $(ESP_COUNT))
EXT2_COUNT       := $(shell expr $(DISK_SECTORS) - 33 - $(EXT2_START))
EXT2_END         := $(shell expr $(EXT2_START) + $(EXT2_COUNT) - 1)

.PHONY: disk
disk:
	@echo "  DISK    $(SYSTEM_DISK) (${SYSTEM_DISK_SIZE}MiB: FAT32 ESP ${ESP_SIZE_MIB}MiB + ext2)"
	@mkdir -p $(build-dir)
	@if [ -f $(SYSTEM_DISK) ]; then cp -f $(SYSTEM_DISK) $(SYSTEM_DISK).bak; \
		echo "  已备份旧镜像 -> $(SYSTEM_DISK).bak"; fi
	dd if=/dev/zero of=$(SYSTEM_DISK) bs=1M count=$(SYSTEM_DISK_SIZE) status=none
	sgdisk -Z $(SYSTEM_DISK) >/dev/null
	sgdisk -n 1:$(ESP_START):$(shell expr $(ESP_START) + $(ESP_COUNT) - 1) \
	       -t 1:ef00 -c 1:ESP $(SYSTEM_DISK) >/dev/null
	sgdisk -n 2:$(EXT2_START):$(EXT2_END) \
	       -t 2:8300 -c 2:REEDXEXT2 $(SYSTEM_DISK) >/dev/null
	@echo "  ESP     LBA $(ESP_START)+$(ESP_COUNT) -> FAT32"
	dd if=$(SYSTEM_DISK) of=$(ESP_TMP) bs=512 skip=$(ESP_START) count=$(ESP_COUNT) status=none
	mkfs.fat -F 32 -n ESP $(ESP_TMP)
	@set -e; L=$$(udisksctl loop-setup -f $(ESP_TMP)|grep -oP '/dev/loop\d+'); \
	udisksctl mount -b $$L >/dev/null; \
	MP=$$(grep "^$$L" /proc/mounts|awk '{print $$2}'); \
	mkdir -p $$MP/EFI/BOOT $$MP/SYS; \
	cp data/BOOTX64.EFI data/BOOTCFG.TXT $$MP/EFI/BOOT/; \
	sync; \
	udisksctl unmount -b $$L >/dev/null; \
	udisksctl loop-delete -b $$L >/dev/null
	dd if=$(ESP_TMP) of=$(SYSTEM_DISK) bs=512 seek=$(ESP_START) conv=notrunc status=none
	@echo "  EXT2    LBA $(EXT2_START)+$(EXT2_COUNT) -> ext2"
	dd if=$(SYSTEM_DISK) of=$(EXT2_TMP) bs=512 skip=$(EXT2_START) count=$(EXT2_COUNT) status=none
	mke2fs -q -t ext2 -b 1024 -I 128 -L REEDXEXT2 -F $(EXT2_TMP)
	dd if=$(EXT2_TMP) of=$(SYSTEM_DISK) bs=512 seek=$(EXT2_START) conv=notrunc status=none
	@rm -f $(ESP_TMP) $(EXT2_TMP)
	sgdisk -p $(SYSTEM_DISK)
	@echo "  完成: $(SYSTEM_DISK) (内核还没放进去, 用 make system)"

.PHONY: system
system: kernel.elf
	bash ./CopyToDisk.sh

update-disk: 
	sudo mount -o loop,offset=1048576 $(SYSTEM_DISK) $(MNT_DIR)
	sudo cp data/BOOTX64.EFI $(MNT_DIR)/EFI/BOOT/BOOTX64.EFI
	sudo cp data/BOOTCFG.TXT $(MNT_DIR)/EFI/BOOT/BOOTCFG.TXT
	sudo cp kernel.elf $(MNT_DIR)/SYS/KERNEL.ELF
	sudo umount $(MNT_DIR)
.PHONY: update-disk

# ========== QEMU 运行 ==========
.PHONY: run
run: system
# 	qemu-system-x86_64 -m 1G -bios ./OVMF.fd -drive file=$(SYSTEM_DISK),if=ide,format=raw -serial stdio -enable-kvm
# 	qemu-system-x86_64 -m 1G -bios ./OVMF.fd -drive id=my_disk,file=$(SYSTEM_DISK),if=none,format=raw -device ahci,id=ahci -device ide-hd,drive=my_disk,bus=ahci.0 -serial stdio -enable-kvm
	qemu-system-x86_64 -m 1G -bios ./OVMF.fd -drive id=my_disk,file=$(SYSTEM_DISK),if=none,format=raw -device nvme,serial=1234,drive=my_disk -serial stdio -enable-kvm
# 	qemu-system-x86_64 -m 1G -bios ./OVMF.fd -drive id=my_disk,file=$(SYSTEM_DISK),if=none,format=raw -device virtio-scsi,id=scsi -device scsi-hd,drive=my_disk,bus=scsi.0 -serial stdio -enable-kvm

.PHONY: run-debug
run-debug: system
	qemu-system-x86_64 -D qemu.log -d int -m 1G -bios ./OVMF.fd -drive file=$(SYSTEM_DISK),if=ide,format=raw -s -S -serial stdio

#帮助
.PHONY: help
help:
	@echo 'Reedx Kernel build system'
	@echo ''
	@echo 'Targets:'
	@echo '  all          - 构建kernel.elf (默认)'
	@echo '  clean        - 删除build/和kernel.elf'
	@echo '  config       - 由Kconfig生成include/config/auto.conf'
	@echo '  disk         - 重建启动盘(400MB: FAT32 ESP + ext2, 只放引导程序)'
	@echo '  system       - 复制kernel.elf内核到镜像'
	@echo '  run          - 编译并在QEMU中运行'
	@echo '  run-debug    - 编译并在QEMU中调试'
	@echo ''
	@echo 'Options:'
	@echo '  V=1          - 详细(显示完整的构建命令)'
	@echo '  ARCH=x86_64  - 目标架构(默认: x86_64)'

# 声明伪目标
.PHONY: all config clean distclean disk system run run-debug help FORCE
FORCE:

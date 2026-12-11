# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 shoui520

# Optional untracked local overrides (local.mk)
-include local.mk

VITASDK     ?= /usr/local/vitasdk
PAF_VITASDK ?= $(VITASDK)
FW_DIR      ?=
FW_365_DIR  ?= $(FW_DIR)
FW_360_DIR  ?=
MKFSELF     ?=
CXML_TOOL   ?= psp2cxml-tool

BIN         := $(VITASDK)/bin
PAF_BIN     := $(PAF_VITASDK)/bin
CC          := $(BIN)/arm-vita-eabi-gcc
OBJCOPY     := $(BIN)/arm-vita-eabi-objcopy

ROOT        := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
BUILD       := $(ROOT)/build
DIST        := $(ROOT)/dist

CMAKE       := VITASDK=$(VITASDK) PATH=$(BIN):$$PATH cmake
PAF_CMAKE   := VITASDK=$(PAF_VITASDK) FW_DIR=$(FW_365_DIR) CXML_TOOL=$(CXML_TOOL) PATH=$(PAF_BIN):$$PATH cmake

.PHONY: all trampoline load_trampoline savestate nsbl_hooks stubs_360 stubs_365 loader patch supervisor stubs net_ps_stub nid_check memtest sdk sdk_example manager dist clean

all: dist

trampoline: $(BUILD)/trampoline_bin.h
$(BUILD)/trampoline_bin.h: boot/trampoline/trampoline.S boot/trampoline/trampoline.ld
	@mkdir -p $(BUILD)
	$(CC) -mcpu=cortex-a9 -marm -nostdlib -T boot/trampoline/trampoline.ld boot/trampoline/trampoline.S -o $(BUILD)/trampoline.elf
	$(OBJCOPY) -O binary $(BUILD)/trampoline.elf $(BUILD)/trampoline.bin
	xxd -i -n trampoline_bin $(BUILD)/trampoline.bin > $(BUILD)/trampoline_bin.h

load_trampoline: $(BUILD)/load_state_trampoline_bin.h
$(BUILD)/load_state_trampoline_bin.h: boot/trampoline/load_state_trampoline.S boot/trampoline/trampoline.ld
	@mkdir -p $(BUILD)
	$(CC) -mcpu=cortex-a9 -marm -nostdlib -T boot/trampoline/trampoline.ld boot/trampoline/load_state_trampoline.S -o $(BUILD)/load_state_trampoline.elf
	$(OBJCOPY) -O binary $(BUILD)/load_state_trampoline.elf $(BUILD)/load_state_trampoline.bin
	xxd -i -n load_state_trampoline_bin $(BUILD)/load_state_trampoline.bin > $(BUILD)/load_state_trampoline_bin.h

SAVESTATE_SRCS := \
	boot/savestate/start.S \
	boot/savestate/main.c \
	boot/savestate/hw_syscon.c \
	boot/savestate/sdif1.c \
	boot/savestate/lz4_tiny.c \
	boot/savestate/ff_ro/ff.c \
	boot/savestate/ff_ro/diskio.c \
	boot/savestate/ff_ro/ff_ascii_uni.c

savestate: $(BUILD)/savestate_bin.h
$(BUILD)/savestate_bin.h: $(SAVESTATE_SRCS) boot/savestate/savestate.ld include/gameos_savestate.h \
                          boot/savestate/hw_syscon.h boot/savestate/sdif1.h boot/savestate/lz4_tiny.h \
                          boot/savestate/ff_ro/ffconf.h boot/savestate/ff_ro/diskio.h
	@mkdir -p $(BUILD)
	$(CC) -mcpu=cortex-a9 -marm -mgeneral-regs-only -O2 -ffreestanding -fno-builtin -fno-stack-protector \
	      -nostdlib -Wall -Wextra -Wno-unused-parameter -Iboot/savestate/ff_ro \
	      -T boot/savestate/savestate.ld $(SAVESTATE_SRCS) -lgcc -o $(BUILD)/savestate.elf
	$(OBJCOPY) -O binary $(BUILD)/savestate.elf $(BUILD)/savestate.bin
	xxd -i -n savestate_bin $(BUILD)/savestate.bin > $(BUILD)/savestate_bin.h
	@$(BIN)/arm-vita-eabi-size $(BUILD)/savestate.elf

nsbl_hooks: $(BUILD)/nsbl_hooks_360.bin $(BUILD)/nsbl_hooks_365.bin
$(BUILD)/nsbl_hooks_365.bin: boot/nsbl_hooks/nsbl_hooks.c boot/nsbl_hooks/nsbl_hooks.ld include/gameos_shared.h
	@mkdir -p $(BUILD)
	$(CC) -mcpu=cortex-a9 -mthumb -mgeneral-regs-only -Os -ffreestanding -fno-builtin -fno-stack-protector \
	      -fno-zero-initialized-in-bss -nostdlib -Wall -Wextra -DGAMEOS_BUILD_FW_365 \
	      -T boot/nsbl_hooks/nsbl_hooks.ld boot/nsbl_hooks/nsbl_hooks.c -o $(BUILD)/nsbl_hooks_365.elf
	$(OBJCOPY) -O binary $(BUILD)/nsbl_hooks_365.elf $(BUILD)/nsbl_hooks_365.bin

$(BUILD)/nsbl_hooks_360.bin: boot/nsbl_hooks/nsbl_hooks.c boot/nsbl_hooks/nsbl_hooks.ld include/gameos_shared.h
	@mkdir -p $(BUILD)
	$(CC) -mcpu=cortex-a9 -mthumb -mgeneral-regs-only -Os -ffreestanding -fno-builtin -fno-stack-protector \
	      -fno-zero-initialized-in-bss -nostdlib -Wall -Wextra -DGAMEOS_BUILD_FW_360 \
	      -T boot/nsbl_hooks/nsbl_hooks.ld boot/nsbl_hooks/nsbl_hooks.c -o $(BUILD)/nsbl_hooks_360.elf
	$(OBJCOPY) -O binary $(BUILD)/nsbl_hooks_360.elf $(BUILD)/nsbl_hooks_360.bin

stubs_365: $(BUILD)/stubs_365/libSceProcessmgrForDriver_365_stub.a
$(BUILD)/stubs_365/libSceProcessmgrForDriver_365_stub.a: include/stubs_365.yml
	@rm -rf $(BUILD)/stubs_365
	@mkdir -p $(BUILD)/stubs_365
	$(BIN)/vita-libs-gen include/stubs_365.yml $(BUILD)/stubs_365
	$(MAKE) -C $(BUILD)/stubs_365 ARCH=$(BIN)/arm-vita-eabi

stubs_360: $(BUILD)/stubs_360/libSceProcessmgrForDriver_stub.a
$(BUILD)/stubs_360/libSceProcessmgrForDriver_stub.a: include/stubs_360.yml
	@rm -rf $(BUILD)/stubs_360
	@mkdir -p $(BUILD)/stubs_360
	$(BIN)/vita-libs-gen include/stubs_360.yml $(BUILD)/stubs_360
	$(MAKE) -C $(BUILD)/stubs_360 ARCH=$(BIN)/arm-vita-eabi

loader: trampoline load_trampoline savestate
	$(CMAKE) -S boot/loader -B $(BUILD)/boot/loader
	$(CMAKE) --build $(BUILD)/boot/loader

patch: nsbl_hooks
	VITASDK=$(VITASDK) FW_VER=365 FW_DIR=$(FW_365_DIR) MKFSELF=$(MKFSELF) python3 tools/patch_365.py
	VITASDK=$(VITASDK) FW_VER=360 FW_DIR=$(FW_360_DIR) MKFSELF=$(MKFSELF) python3 tools/patch_365.py

stubs: stubs_360 stubs_365
	$(CMAKE) -S kernel/stubs -B $(BUILD)/kernel/stubs_365 -DGAMEOS_BUILD_DIR=$(BUILD) -DGAMEOS_FW=365
	$(CMAKE) --build $(BUILD)/kernel/stubs_365
	$(CMAKE) -S kernel/stubs -B $(BUILD)/kernel/stubs_360 -DGAMEOS_BUILD_DIR=$(BUILD) -DGAMEOS_FW=360
	$(CMAKE) --build $(BUILD)/kernel/stubs_360

supervisor: stubs savestate
	$(CMAKE) -S kernel/supervisor -B $(BUILD)/kernel/supervisor_365 -DGAMEOS_BUILD_DIR=$(BUILD) -DGAMEOS_FW=365
	$(CMAKE) --build $(BUILD)/kernel/supervisor_365
	$(CMAKE) -S kernel/supervisor -B $(BUILD)/kernel/supervisor_360 -DGAMEOS_BUILD_DIR=$(BUILD) -DGAMEOS_FW=360
	$(CMAKE) --build $(BUILD)/kernel/supervisor_360

net_ps_stub:
	$(CMAKE) -S kernel/net_ps_stub -B $(BUILD)/kernel/net_ps_stub
	$(CMAKE) --build $(BUILD)/kernel/net_ps_stub

nid_check: loader supervisor stubs net_ps_stub
	FW_VER=3.65 FW_DIR=$(FW_365_DIR) python3 tools/check_nids_365.py --allow-taihen \
		--extra-elf $(BUILD)/kernel/stubs_365/gameos_stubs.velf \
		$(BUILD)/boot/loader/gameos_loader.velf \
		$(BUILD)/kernel/supervisor_365/gameos.velf
	FW_VER=3.65 FW_DIR=$(FW_365_DIR) python3 tools/check_nids_365.py \
		$(BUILD)/kernel/stubs_365/gameos_stubs.velf \
		$(BUILD)/kernel/net_ps_stub/net_ps_stub.velf
	FW_VER=3.60 FW_DIR=$(FW_360_DIR) python3 tools/check_nids_365.py --allow-taihen \
		--extra-elf $(BUILD)/kernel/stubs_360/gameos_stubs.velf \
		$(BUILD)/boot/loader/gameos_loader.velf \
		$(BUILD)/kernel/supervisor_360/gameos.velf
	FW_VER=3.60 FW_DIR=$(FW_360_DIR) python3 tools/check_nids_365.py \
		$(BUILD)/kernel/stubs_360/gameos_stubs.velf \
		$(BUILD)/kernel/net_ps_stub/net_ps_stub.velf

memtest: stubs
	$(CMAKE) -S apps/memtest -B $(BUILD)/apps/memtest -DGAMEOS_BUILD_DIR=$(BUILD)
	$(CMAKE) --build $(BUILD)/apps/memtest

sdk:
	$(CMAKE) -S sdk -B $(BUILD)/sdk
	$(CMAKE) --build $(BUILD)/sdk

sdk_example: sdk
	$(CMAKE) -S sdk/example -B $(BUILD)/sdk_example
	$(CMAKE) --build $(BUILD)/sdk_example

manager: loader patch supervisor stubs net_ps_stub memtest
	$(PAF_CMAKE) -S apps/manager -B $(BUILD)/apps/manager \
		-DGAMEOS_ROOT=$(ROOT) -DGAMEOS_BUILD_DIR=$(BUILD) -DCXML_TOOL=$(CXML_TOOL)
	$(PAF_CMAKE) --build $(BUILD)/apps/manager

dist: nid_check memtest sdk sdk_example manager
	@mkdir -p $(DIST)/sdk/include $(DIST)/sdk/lib $(DIST)/sdk/example
	cp $(BUILD)/boot/loader/gameos_loader.skprx $(DIST)/gameos_loader.skprx
	cp $(BUILD)/apps/manager/GameOS.vpk         $(DIST)/GameOS.vpk
	cp sdk/include/gameos_sdk.h                 $(DIST)/sdk/include/gameos_sdk.h
	cp $(BUILD)/sdk/libgameos_sdk.a             $(DIST)/sdk/lib/libgameos_sdk.a
	cp sdk/example/main.c                       $(DIST)/sdk/example/main.c
	cp sdk/example/CMakeLists.txt               $(DIST)/sdk/example/CMakeLists.txt
	cp sdk/README.md                            $(DIST)/sdk/README.md
	@ls -lh $(DIST) $(DIST)/sdk/lib

clean:
	rm -rf $(BUILD) $(DIST)

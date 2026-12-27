# MIT License, see LICENSE
# Copyright (c) 2026 Charles Scott Bradley
# Unified C++23 build & verification Makefile for warpcc (MIT fork of rysana-os/ftlc 0.4.24).

BOOTSTRAP  ?= ./build/ftlc-bootstrap
TOOL_FLAGS := -std=c++23 -O3 -Wall -Wextra -Wno-unused-parameter
FLAGS      := $(TOOL_FLAGS) -Werror
PLUG_FLAGS := -DFTLC_PLUGINS -Iplugins

.PHONY: all mkembed macos linux-a64 linux-x64 test-macos

all: macos linux-a64 linux-x64

mkembed:
	@mkdir -p build
	$(BOOTSTRAP) $(TOOL_FLAGS) src/tools/mkembed.cpp -o build/mkembed

macos: mkembed
	@mkdir -p build/gen/a64-macos
	./build/mkembed src build/gen/a64-macos a64-macos
	$(BOOTSTRAP) $(TOOL_FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_A64 -DFTL_OS_MACOS -Isrc -Ibuild/gen/a64-macos src/tools/mkimage.cpp -o build/mkimage-a64-macos
	./build/mkimage-a64-macos build/gen/a64-macos/libimage.bin build/gen/a64-macos/libimage_embed.cpp
	$(BOOTSTRAP) $(FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_A64 -DFTL_OS_MACOS -Isrc -Ibuild/gen/a64-macos src/unity.cpp -o build/warpcc

linux-a64: macos
	@mkdir -p build/gen/a64-linux build/a64-linux
	./build/mkembed src build/gen/a64-linux a64-linux
	./build/warpcc $(TOOL_FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_A64 -DFTL_OS_LINUX -Isrc -Ibuild/gen/a64-linux src/tools/mkimage.cpp -o build/mkimage-a64-linux
	./build/mkimage-a64-linux build/gen/a64-linux/libimage.bin build/gen/a64-linux/libimage_embed.cpp
	./build/warpcc $(FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_A64 -DFTL_OS_LINUX -Isrc -Ibuild/gen/a64-linux src/unity.cpp -o build/cross-a64-linux
	./build/cross-a64-linux $(FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_A64 -DFTL_OS_LINUX -fsigned-char -Isrc -Ibuild/gen/a64-linux src/unity.cpp -o build/a64-linux/warpcc

linux-x64: macos
	@mkdir -p build/gen/x64-linux build/x64-linux
	./build/mkembed src build/gen/x64-linux x64-linux
	./build/warpcc $(TOOL_FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_X64 -DFTL_OS_LINUX -Isrc -Ibuild/gen/x64-linux src/tools/mkimage.cpp -o build/mkimage-x64-linux
	./build/mkimage-x64-linux build/gen/x64-linux/libimage.bin build/gen/x64-linux/libimage_embed.cpp
	./build/warpcc $(FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_X64 -DFTL_OS_LINUX -Isrc -Ibuild/gen/x64-linux src/unity.cpp -o build/cross-x64-linux
	./build/cross-x64-linux $(FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_X64 -DFTL_OS_LINUX -Isrc -Ibuild/gen/x64-linux src/unity.cpp -o build/x64-linux/warpcc

test-macos: macos
	./build/warpcc -std=c++23 -O3 tests_warpcc/run_suite.cpp -o tests_warpcc/run_suite
	./tests_warpcc/run_suite ./build/warpcc macos

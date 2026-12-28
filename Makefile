# MIT License, see LICENSE
# Copyright (c) 2026 Charles Scott Bradley
# Unified C++23 build & verification Makefile for warpcc (MIT fork of rysana-os/ftlc 0.5.0).

FTLC_BASE_TAG ?= 0.5.0
HOST_OS       := $(shell uname -s)
HOST_ARCH     := $(shell uname -m)

ifeq ($(HOST_OS):$(HOST_ARCH),Darwin:arm64)
  HOST_TARGET := a64-macos
  HOST_DEFS   := -DFTL_ARCH_A64 -DFTL_OS_MACOS
else ifeq ($(HOST_OS):$(HOST_ARCH),Linux:aarch64)
  HOST_TARGET := a64-linux
  HOST_DEFS   := -DFTL_ARCH_A64 -DFTL_OS_LINUX -fsigned-char
else ifeq ($(HOST_OS):$(HOST_ARCH),Linux:arm64)
  HOST_TARGET := a64-linux
  HOST_DEFS   := -DFTL_ARCH_A64 -DFTL_OS_LINUX -fsigned-char
else ifeq ($(HOST_OS):$(HOST_ARCH),Linux:x86_64)
  HOST_TARGET := x64-linux
  HOST_DEFS   := -DFTL_ARCH_X64 -DFTL_OS_LINUX
else
  HOST_TARGET := a64-macos
  HOST_DEFS   := -DFTL_ARCH_A64 -DFTL_OS_MACOS
endif

BOOTSTRAP  ?= ./build/ftlc-bootstrap
TOOL_FLAGS := -std=c++23 -O3 -Wall -Wextra -Wno-unused-parameter
FLAGS      := $(TOOL_FLAGS) -Werror
PLUG_FLAGS := -DFTLC_PLUGINS -Iplugins

.PHONY: host all bootstrap mkembed macos linux-a64 linux-x64 test-macos test-linux

# Default target: build native build/warpcc for the current host OS/arch
host: bootstrap mkembed
	@mkdir -p build/gen/$(HOST_TARGET)
	./build/mkembed src build/gen/$(HOST_TARGET) $(HOST_TARGET)
	$(BOOTSTRAP) $(TOOL_FLAGS) $(PLUG_FLAGS) $(HOST_DEFS) -Isrc -Ibuild/gen/$(HOST_TARGET) src/tools/mkimage.cpp -o build/mkimage-$(HOST_TARGET)
	./build/mkimage-$(HOST_TARGET) build/gen/$(HOST_TARGET)/libimage.bin build/gen/$(HOST_TARGET)/libimage_embed.cpp
	$(BOOTSTRAP) $(FLAGS) $(PLUG_FLAGS) $(HOST_DEFS) -Isrc -Ibuild/gen/$(HOST_TARGET) src/unity.cpp -o build/warpcc
	@if [ "$(HOST_TARGET)" = "x64-linux" ] && [ -d src/tools/train ]; then \
		digest=$$(cut -d '"' -f 2 build/gen/$(HOST_TARGET)/ftlc_src_digest.h); \
		if ! grep -q "rtmemo_digest\[\] = \"$$digest\"" build/gen/$(HOST_TARGET)/rtmemo.inc 2>/dev/null; then \
			rm -rf build/rtmemo && mkdir -p build/rtmemo && n=0; \
			for f in src/tools/train/*.c src/tools/train/*.cpp; do \
				for o in -O0 -O3; do \
					n=$$((n + 1)) && mkdir -p "build/rtmemo/$$n"; \
					(cd build/rtmemo && FTLC_RTMEMO_RECORD="$$PWD/$$n" FTLC_NOCACHE=1 "$(CURDIR)/build/warpcc" $$o "$(CURDIR)/$$f" -o /dev/null); \
				done; \
			done; \
			./build/mkembed --rtmemo build/rtmemo build/gen/$(HOST_TARGET); \
		fi; \
		memo="-DFTLC_RTMEMO_IMAGE=$$(sha256sum build/gen/$(HOST_TARGET)/rtmemo.inc | cut -c1-64)"; \
		./build/warpcc $(FLAGS) $$memo $(PLUG_FLAGS) $(HOST_DEFS) -Isrc -Ibuild/gen/$(HOST_TARGET) src/unity.cpp -o build/warpcc; \
	fi

all: macos linux-a64 linux-x64

bootstrap:
	@mkdir -p build
	@if [ ! -x "$(BOOTSTRAP)" ]; then \
		if command -v ftlc >/dev/null 2>&1; then \
			cp "$$(command -v ftlc)" "$(BOOTSTRAP)"; \
			chmod +x "$(BOOTSTRAP)"; \
			echo "Using PATH ftlc as $(BOOTSTRAP)"; \
		elif command -v warpcc >/dev/null 2>&1; then \
			cp "$$(command -v warpcc)" "$(BOOTSTRAP)"; \
			chmod +x "$(BOOTSTRAP)"; \
			echo "Using PATH warpcc as $(BOOTSTRAP)"; \
		else \
			URL="https://github.com/rysana-os/ftlc/releases/download/$(FTLC_BASE_TAG)/ftlc-$(HOST_TARGET)"; \
			echo "Downloading official FTLC $(FTLC_BASE_TAG) bootstrap -> $(BOOTSTRAP) ($$URL)"; \
			curl -fsSL "$$URL" -o "$(BOOTSTRAP)"; \
			chmod +x "$(BOOTSTRAP)"; \
		fi; \
	fi

mkembed: bootstrap
	@mkdir -p build
	$(BOOTSTRAP) $(TOOL_FLAGS) $(HOST_DEFS) src/tools/mkembed.cpp -o build/mkembed

macos: mkembed
	@mkdir -p build/gen/a64-macos
	./build/mkembed src build/gen/a64-macos a64-macos
	$(BOOTSTRAP) $(TOOL_FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_A64 -DFTL_OS_MACOS -Isrc -Ibuild/gen/a64-macos src/tools/mkimage.cpp -o build/mkimage-a64-macos
	./build/mkimage-a64-macos build/gen/a64-macos/libimage.bin build/gen/a64-macos/libimage_embed.cpp
	$(BOOTSTRAP) $(FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_A64 -DFTL_OS_MACOS -Isrc -Ibuild/gen/a64-macos src/unity.cpp -o build/warpcc

linux-a64: host
	@mkdir -p build/gen/a64-linux build/a64-linux
	./build/mkembed src build/gen/a64-linux a64-linux
	./build/warpcc $(TOOL_FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_A64 -DFTL_OS_LINUX -Isrc -Ibuild/gen/a64-linux src/tools/mkimage.cpp -o build/mkimage-a64-linux
	./build/mkimage-a64-linux build/gen/a64-linux/libimage.bin build/gen/a64-linux/libimage_embed.cpp
	./build/warpcc $(FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_A64 -DFTL_OS_LINUX -Isrc -Ibuild/gen/a64-linux src/unity.cpp -o build/cross-a64-linux
	./build/cross-a64-linux $(FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_A64 -DFTL_OS_LINUX -fsigned-char -Isrc -Ibuild/gen/a64-linux src/unity.cpp -o build/a64-linux/warpcc

linux-x64: host
	@mkdir -p build/gen/x64-linux build/x64-linux
	./build/mkembed src build/gen/x64-linux x64-linux
	./build/warpcc $(TOOL_FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_X64 -DFTL_OS_LINUX -Isrc -Ibuild/gen/x64-linux src/tools/mkimage.cpp -o build/mkimage-x64-linux
	./build/mkimage-x64-linux build/gen/x64-linux/libimage.bin build/gen/x64-linux/libimage_embed.cpp
	./build/warpcc $(FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_X64 -DFTL_OS_LINUX -Isrc -Ibuild/gen/x64-linux src/unity.cpp -o build/cross-x64-linux
	./build/cross-x64-linux $(FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_X64 -DFTL_OS_LINUX -Isrc -Ibuild/gen/x64-linux src/unity.cpp -o build/x64-linux/warpcc

test-macos: macos
	./build/warpcc -std=c++23 -O3 tests_warpcc/run_suite.cpp -o tests_warpcc/run_suite
	./tests_warpcc/run_suite ./build/warpcc macos

test-linux: host
	./build/warpcc -std=c++23 -O3 tests_warpcc/run_suite.cpp -o tests_warpcc/run_suite
	./tests_warpcc/run_suite ./build/warpcc linux

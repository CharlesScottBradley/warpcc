# MIT License, see LICENSE
# Copyright (c) 2026 Charles Scott Bradley
# Unified C++23 build & verification Makefile for warpcc (independent MIT fork of rysana-os/ftlc).

FTLC_BASE_TAG ?= $(shell sed -n 's/.*ftlc_public_version = "\([^"]*\)".*/\1/p' src/version.h)
PREFIX        ?= $(HOME)/.ftlc
HOST_OS       := $(shell uname -s)
HOST_ARCH     := $(shell uname -m)

ifeq ($(HOST_OS):$(HOST_ARCH),Darwin:arm64)
  HOST_TARGET := a64-macos
  HOST_DEFS   := -DFTL_ARCH_A64 -DFTL_OS_MACOS
  HOST_CHAR_FLAG :=
  HOST_CXX    ?= clang++
  LIBJIT_SO   := build/libwarpcc.dylib
  LIBJIT_LD   := -dynamiclib -install_name @rpath/libwarpcc.dylib
  LIBJIT_RPATH := -Wl,-rpath,@executable_path
else ifeq ($(HOST_OS):$(HOST_ARCH),Linux:aarch64)
  HOST_TARGET := a64-linux
  HOST_DEFS   := -DFTL_ARCH_A64 -DFTL_OS_LINUX -fsigned-char
  HOST_CHAR_FLAG := -fsigned-char
  HOST_CXX    ?= g++
  LIBJIT_SO   := build/libwarpcc.so
  LIBJIT_LD   := -shared -Wl,-soname,libwarpcc.so -ldl
  LIBJIT_RPATH := -Wl,-rpath,'$$ORIGIN'
else ifeq ($(HOST_OS):$(HOST_ARCH),Linux:arm64)
  HOST_TARGET := a64-linux
  HOST_DEFS   := -DFTL_ARCH_A64 -DFTL_OS_LINUX -fsigned-char
  HOST_CHAR_FLAG := -fsigned-char
  HOST_CXX    ?= g++
  LIBJIT_SO   := build/libwarpcc.so
  LIBJIT_LD   := -shared -Wl,-soname,libwarpcc.so -ldl
  LIBJIT_RPATH := -Wl,-rpath,'$$ORIGIN'
else ifeq ($(HOST_OS):$(HOST_ARCH),Linux:x86_64)
  HOST_TARGET := x64-linux
  HOST_DEFS   := -DFTL_ARCH_X64 -DFTL_OS_LINUX
  HOST_CHAR_FLAG :=
  HOST_CXX    ?= g++
  LIBJIT_SO   := build/libwarpcc.so
  LIBJIT_LD   := -shared -Wl,-soname,libwarpcc.so -ldl
  LIBJIT_RPATH := -Wl,-rpath,'$$ORIGIN'
else
  HOST_TARGET := a64-macos
  HOST_DEFS   := -DFTL_ARCH_A64 -DFTL_OS_MACOS
  HOST_CHAR_FLAG :=
  HOST_CXX    ?= clang++
  LIBJIT_SO   := build/libwarpcc.dylib
  LIBJIT_LD   := -dynamiclib -install_name @rpath/libwarpcc.dylib
  LIBJIT_RPATH := -Wl,-rpath,@executable_path
endif

BOOTSTRAP  ?= ./build/ftlc-bootstrap
TOOL_FLAGS := -std=c++23 -O3 -Wall -Wextra -Wno-unused-parameter
FLAGS      := $(TOOL_FLAGS) -Werror
PLUG_FLAGS := -DFTLC_PLUGINS -Iplugins

.PHONY: host all libjit ptx libcuda ftl-ts test-libjit test-libcuda bootstrap sync-ftlc install-local install-cuda clean mkembed macos linux-a64 linux-x64 test-macos test-linux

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

all: host macos linux-a64 linux-x64 libjit

libjit:
	@mkdir -p build
	$(HOST_CXX) -std=c++23 -O3 -fPIC -Wall -Wextra -Werror -Iinclude -Isrc -c src/jit/warpcc_jit.cpp -o build/warpcc_jit.o
	$(HOST_CXX) -std=c++23 -O3 -fPIC $(LIBJIT_LD) build/warpcc_jit.o -o $(LIBJIT_SO) -pthread
	ar rcs build/libwarpcc.a build/warpcc_jit.o

# Optional separate CUDA PTX device compiler & zygote library (Linux a64 & x64; zero impact on CPU warpcc/libwarpcc)
CUDA_FLAGS := -DFTLC_CUDA=1 -include src/cuda/core_includes.h
ptx: host
	@if [ "$(HOST_OS)" != "Linux" ]; then \
		echo "SKIP: warpcc-ptx targets Linux hosts (a64-linux, x64-linux)"; \
	else \
		mkdir -p build/gen/cuda; \
		./build/warpcc $(TOOL_FLAGS) $(HOST_CHAR_FLAG) $(CUDA_FLAGS) src/tools/mkembed.cpp -o build/mkembed-cuda; \
		./build/mkembed-cuda src build/gen/cuda; \
		./build/warpcc $(TOOL_FLAGS) $(HOST_CHAR_FLAG) $(CUDA_FLAGS) -Isrc -Ibuild/gen/cuda src/tools/mkimage.cpp -o build/mkimage-cuda; \
		./build/mkimage-cuda build/gen/cuda/libimage.bin build/gen/cuda/libimage_embed.cpp; \
		./build/warpcc $(FLAGS) $(HOST_CHAR_FLAG) $(CUDA_FLAGS) -Isrc -Ibuild/gen/cuda src/unity.cpp -static -o build/warpcc-ptx; \
	fi

libcuda:
	@if [ "$(HOST_OS)" != "Linux" ]; then \
		echo "SKIP: libwarpcc_cuda targets Linux hosts (a64-linux, x64-linux)"; \
	else \
		mkdir -p build; \
		$(HOST_CXX) -std=c++23 -O3 -fPIC -Wall -Wextra -Werror -Iinclude -Isrc -c src/jit/warpcc_cuda.cpp -o build/warpcc_cuda.o; \
		$(HOST_CXX) -std=c++23 -O3 -fPIC -shared -Wl,-soname,libwarpcc_cuda.so -ldl build/warpcc_cuda.o -o build/libwarpcc_cuda.so -pthread; \
		ar rcs build/libwarpcc_cuda.a build/warpcc_cuda.o; \
	fi

test-libcuda: ptx libcuda
	@if [ "$(HOST_OS)" = "Linux" ]; then \
		cc -std=c11 -O2 -Wall -Wextra -Werror -Iinclude tests_warpcc/test_warpcc_cuda.c -Lbuild -lwarpcc_cuda $(LIBJIT_RPATH) -pthread -o build/test_warpcc_cuda; \
		./build/test_warpcc_cuda ./build/warpcc-ptx; \
	fi

install-cuda: ptx libcuda
	@if [ "$(HOST_OS)" = "Linux" ]; then \
		mkdir -p "$(PREFIX)/bin" "$(PREFIX)/lib" "$(PREFIX)/include"; \
		install -m 755 build/warpcc-ptx "$(PREFIX)/bin/warpcc-ptx"; \
		install -m 755 build/libwarpcc_cuda.so "$(PREFIX)/lib/libwarpcc_cuda.so"; \
		install -m 644 build/libwarpcc_cuda.a "$(PREFIX)/lib/libwarpcc_cuda.a"; \
		install -m 644 include/warpcc_cuda.h "$(PREFIX)/include/warpcc_cuda.h"; \
		echo "Installed warpcc-ptx and libwarpcc_cuda into $(PREFIX)"; \
	fi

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
			./scripts/sync_ftlc.sh --version "$(FTLC_BASE_TAG)" --target "$(HOST_TARGET)" --out "$(BOOTSTRAP)"; \
		fi; \
	fi

sync-ftlc:
	./scripts/sync_ftlc.sh --version "$(FTLC_BASE_TAG)" --target "$(HOST_TARGET)" --out "$(PREFIX)/bin/ftlc"

ftl-ts: host
	@mkdir -p build/ts
	./build/warpcc -w -O3 -Its/src ts/src/cli/main.cpp -o build/ts/bare
	@if [ "$(HOST_TARGET)" = "x64-linux" ]; then \
		./build/warpcc -O3 ts/src/tools/layout.cpp -o build/ts/layout; \
		./build/ts/layout apply build/ts/bare ts/src/tools/order.bin build/ts/moved; \
		./build/ts/moved --embed-libs build/ftl-ts; \
	elif [ "$(HOST_TARGET)" = "a64-linux" ]; then \
		./build/ts/bare --embed-libs build/ftl-ts; \
	else \
		cp build/ts/bare build/ftl-ts; \
	fi
	@chmod +x build/ftl-ts

install-local: host libjit
	@mkdir -p "$(PREFIX)/bin" "$(PREFIX)/lib" "$(PREFIX)/include"
	install -m 755 build/warpcc "$(PREFIX)/bin/warpcc"
	install -m 755 $(LIBJIT_SO) "$(PREFIX)/lib/$(notdir $(LIBJIT_SO))"
	install -m 644 build/libwarpcc.a "$(PREFIX)/lib/libwarpcc.a"
	install -m 644 include/warpcc_jit.h "$(PREFIX)/include/warpcc_jit.h"
	@echo "Installed warpcc and libwarpcc into $(PREFIX)"

clean:
	rm -rf build

mkembed: bootstrap
	@mkdir -p build
	$(BOOTSTRAP) $(TOOL_FLAGS) $(HOST_DEFS) src/tools/mkembed.cpp -o build/mkembed

ifeq ($(HOST_TARGET),a64-macos)
macos: host
else
macos: host
	@mkdir -p build/gen/a64-macos build/a64-macos
	./build/mkembed src build/gen/a64-macos a64-macos
	./build/warpcc $(TOOL_FLAGS) $(PLUG_FLAGS) $(HOST_CHAR_FLAG) -DFTL_ARCH_A64 -DFTL_OS_MACOS -Isrc -Ibuild/gen/a64-macos src/tools/mkimage.cpp -o build/mkimage-a64-macos
	./build/mkimage-a64-macos build/gen/a64-macos/libimage.bin build/gen/a64-macos/libimage_embed.cpp
	./build/warpcc $(FLAGS) $(PLUG_FLAGS) $(HOST_CHAR_FLAG) -DFTL_ARCH_A64 -DFTL_OS_MACOS -Isrc -Ibuild/gen/a64-macos src/unity.cpp -o build/cross-a64-macos
	./build/cross-a64-macos $(FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_A64 -DFTL_OS_MACOS -Isrc -Ibuild/gen/a64-macos src/unity.cpp -o build/a64-macos/warpcc
endif

ifeq ($(HOST_TARGET),a64-linux)
linux-a64: host
else
linux-a64: host
	@mkdir -p build/gen/a64-linux build/a64-linux
	./build/mkembed src build/gen/a64-linux a64-linux
	./build/warpcc $(TOOL_FLAGS) $(PLUG_FLAGS) $(HOST_CHAR_FLAG) -DFTL_ARCH_A64 -DFTL_OS_LINUX -Isrc -Ibuild/gen/a64-linux src/tools/mkimage.cpp -o build/mkimage-a64-linux
	./build/mkimage-a64-linux build/gen/a64-linux/libimage.bin build/gen/a64-linux/libimage_embed.cpp
	./build/warpcc $(FLAGS) $(PLUG_FLAGS) $(HOST_CHAR_FLAG) -DFTL_ARCH_A64 -DFTL_OS_LINUX -Isrc -Ibuild/gen/a64-linux src/unity.cpp -o build/cross-a64-linux
	./build/cross-a64-linux $(FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_A64 -DFTL_OS_LINUX -fsigned-char -Isrc -Ibuild/gen/a64-linux src/unity.cpp -o build/a64-linux/warpcc
endif

ifeq ($(HOST_TARGET),x64-linux)
linux-x64: host
else
linux-x64: host
	@mkdir -p build/gen/x64-linux build/x64-linux
	./build/mkembed src build/gen/x64-linux x64-linux
	./build/warpcc $(TOOL_FLAGS) $(PLUG_FLAGS) $(HOST_CHAR_FLAG) -DFTL_ARCH_X64 -DFTL_OS_LINUX -Isrc -Ibuild/gen/x64-linux src/tools/mkimage.cpp -o build/mkimage-x64-linux
	./build/mkimage-x64-linux build/gen/x64-linux/libimage.bin build/gen/x64-linux/libimage_embed.cpp
	./build/warpcc $(FLAGS) $(PLUG_FLAGS) $(HOST_CHAR_FLAG) -DFTL_ARCH_X64 -DFTL_OS_LINUX -Isrc -Ibuild/gen/x64-linux src/unity.cpp -o build/cross-x64-linux
	./build/cross-x64-linux $(FLAGS) $(PLUG_FLAGS) -DFTL_ARCH_X64 -DFTL_OS_LINUX -Isrc -Ibuild/gen/x64-linux src/unity.cpp -o build/x64-linux/warpcc
endif

test-libjit: host libjit
	$(HOST_CXX) -std=c++23 -O2 -Wall -Wextra -Werror -Iinclude -Isrc tests_warpcc/test_libwarpcc_jit.cpp -Lbuild -lwarpcc $(LIBJIT_RPATH) -pthread -o build/test_libwarpcc_jit
	./build/test_libwarpcc_jit ./build/warpcc
	python3 tests_warpcc/test_libwarpcc_ctypes.py $(LIBJIT_SO) ./build/warpcc

test-macos: macos
	./build/warpcc -std=c++23 -O3 tests_warpcc/run_suite.cpp -o tests_warpcc/run_suite
	./tests_warpcc/run_suite ./build/warpcc macos

test-linux: host
	./build/warpcc -std=c++23 -O3 tests_warpcc/run_suite.cpp -o tests_warpcc/run_suite
	./tests_warpcc/run_suite ./build/warpcc linux

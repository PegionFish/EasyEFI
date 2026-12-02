# S22 GuiCoreLib 宿主测试（源自 tests/host/Makefile.template，参照 VolumeModelLib/TuiScreenLib）。
# 运行（在本目录内）: make -f host.mk test
# 纯逻辑库：输入全是 POD 契约结构（CONFIG / FS_ENTRY / MODEL_INFO），
# 不需要任何后端 mock；MemAlloc/MemFree 由 EfiCompatLib/host/EfiMemHost.c 提供。
ROOT := $(abspath ../../..)
CC ?= cc
CFLAGS := -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-omit-frame-pointer \
          -I$(ROOT)/EasyEfiPkg/Include -I$(ROOT)/tests/host
MODDIR := $(ROOT)/EasyEfiPkg/Library/GuiCoreLib
MODSRC := $(MODDIR)/GuiView.c
TESTS  := $(wildcard $(MODDIR)/tests/test_*.c)
COMPAT := $(ROOT)/EasyEfiPkg/Library/EfiCompatLib/host/EfiMemHost.c
BIN := $(MODDIR)/tests/run-tests

$(BIN): $(MODSRC) $(COMPAT) $(TESTS) $(ROOT)/EasyEfiPkg/Include/Contract/GuiView.h
	mkdir -p $(MODDIR)/tests
	$(CC) $(CFLAGS) -o $@ $(TESTS) $(MODSRC) $(COMPAT)

.PHONY: test clean
test: $(BIN)
	ASAN_OPTIONS=detect_leaks=0 $(BIN)
clean:
	rm -f $(BIN)
	rm -rf $(BIN).dSYM

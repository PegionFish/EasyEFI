#!/bin/bash
# Fedora aarch64 服务器原生构建单模块（无 Docker）。
# 用法: build-one.sh <module.inf 相对 WORKSPACE> <X64|AARCH64> [toolchain=GCC]
# AA64: -t GCC + GCC_AARCH64_PREFIX=""（原生 gcc 即目标编译器）
# X64:  -t CLANGDWARF（clang 交叉）
set -e
MOD="$1"; ARCH="$2"; TC="${3:-GCC}"; DSC="${4:-EasyEfiPkg/EasyEfiPkg.dsc}"
export WORKSPACE="$HOME/EasyEFI"
export PACKAGES_PATH="$HOME/.cache/easyefi/edk2"
export EDK_TOOLS_PATH="$HOME/.cache/easyefi/edk2/BaseTools"
export CONF_PATH="$HOME/EasyEFI/Conf"
mkdir -p "$CONF_PATH"
source "$PACKAGES_PATH/edksetup.sh" --reconfig >/dev/null 2>&1
export GCC_AARCH64_PREFIX=""
cd "$WORKSPACE"
build -p "$DSC" -m "$MOD" -a "$ARCH" -t "$TC" -b RELEASE

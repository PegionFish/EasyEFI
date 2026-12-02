#!/usr/bin/env bash
# 按模块构建（worktree 隔离）：容器优先，无容器时回落到宿主机原生构建。
#
# 用法: build-module.sh <module.inf 相对仓库根> <X64|AARCH64> [额外 build 参数...]
# 例:  build-module.sh EasyEfiPkg/Application/Launcher/Launcher.inf X64
#      build-module.sh EasyEfiPkg/Library/LvglLib/LvglLib.inf AARCH64        # 原生 → -t GCC
#      TC=CLANGDWARF build-module.sh EasyEfiPkg/Library/LvglLib/LvglLib.inf X64
#
# 环境变量:
#   EDK2_DIR              共享 edk2 树（默认 ~/.cache/easyefi/edk2；必须在仓库树外，
#                         否则 WORKSPACE 与 PACKAGES_PATH 重复发现包触发 case-mismatch 检查）
#   DSC                   平台 DSC（默认 EasyEfiPkg/EasyEfiPkg.dsc）
#   TC                    工具链标签。省略时：容器侧沿用 GCC（旧行为，镜像里只有 gcc），
#                         原生侧按架构取默认（X64=CLANGDWARF，AARCH64=GCC）
#   EASYEFI_NATIVE=1          强制走宿主机原生（转交 scripts/build-one.sh）
#   EASYEFI_REQUIRE_DOCKER=1  强制走容器，缺 Docker 直接报错（旧行为）
#
# 为什么要原生回落：S22 的构建机是 Fedora aarch64 物理机，没有 Docker 也没有外网拉镜像，
# 旧版这里 `docker run` 是唯一路径 → 那台机器上 build-recipe.md 的每流命令一步都跑不动。
# 两个后端语义一致（-p/-m/-a/-t/-b RELEASE + 透传额外参数），差异只在工具链与挂载；
# 原生侧的预检（-m 必须在 DSC [Components]、LVGL 镜像是否 fetch 等）都在 build-one.sh 里。
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODULE="${1:?usage: build-module.sh <module.inf> <X64|AARCH64> [args]}"
MODULE="${MODULE#./}"
ARCH="${2:?X64|AARCH64}"
shift 2
EDK2="${EDK2_DIR:-$HOME/.cache/easyefi/edk2}"
[[ -d "$EDK2" ]] || { echo "edk2 not found at $EDK2 (see docs/build-recipe.md)"; exit 1; }

NATIVE="${EASYEFI_NATIVE:-}"
if [[ -z "$NATIVE" && -z "${EASYEFI_REQUIRE_DOCKER:-}" ]] && ! command -v docker >/dev/null 2>&1; then
  NATIVE=1
  echo "!! 本机没有 docker，回落到原生构建（scripts/build-one.sh）。要固定后端：EASYEFI_NATIVE=1 / EASYEFI_REQUIRE_DOCKER=1" >&2
fi

if [[ -n "$NATIVE" ]]; then
  exec bash "$ROOT/scripts/build-one.sh" "$MODULE" "$ARCH" "${TC:-}" "${DSC:-EasyEfiPkg/EasyEfiPkg.dsc}" "$@"
fi

docker run --rm \
  -e MODULE="$MODULE" -e ARCH="$ARCH" -e EXTRA="$*" -e DSC="${DSC:-EasyEfiPkg/EasyEfiPkg.dsc}" -e TC="${TC:-}" \
  -v "$ROOT":/work -v "$EDK2":/edk2:ro \
  -w /work easyefi-build bash -c '
    set -e
    export WORKSPACE=/work
    export PACKAGES_PATH=/edk2
    export EDK_TOOLS_PATH=/edk2/BaseTools
    export CONF_PATH=/work/Conf
    mkdir -p /work/Conf
    source /edk2/edksetup.sh --reconfig >/dev/null 2>&1
    build -p "$DSC" -m "$MODULE" -a "$ARCH" -t "${TC:-GCC}" -b RELEASE $EXTRA
  '

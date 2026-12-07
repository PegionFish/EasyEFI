#!/bin/bash
# Fedora aarch64 服务器原生构建单模块（无 Docker）。
#
# 用法: build-one.sh <module.inf 相对仓库根> <X64|AARCH64> [toolchain] [dsc] [额外 build 参数...]
#   toolchain 省略时按架构取默认：X64 → CLANGDWARF，AARCH64 → GCC（AGENTS.md 既有约定）
#   架构写法会归一化：AA64|ARM64 → AARCH64，X86_64|AMD64 → X64
#   AA64: -t GCC；aarch64 宿主留 GCC_AARCH64_PREFIX=""（原生 gcc 即目标编译器），
#         x86_64 宿主交叉要 GCC_AARCH64_PREFIX=aarch64-linux-gnu-
#   X64 : -t CLANGDWARF（clang 交叉；需 llvm-ar/lld 在 PATH，可选 CLANG_BIN 前缀）
# 环境变量:
#   EASYEFI_WS   仓库根，默认 = 本脚本的上级目录（旧版硬编码 $HOME/EasyEFI，换 worktree 就指向别的树）
#   EDK2_DIR     edk2 树，默认 $HOME/.cache/easyefi/edk2（必须在仓库树外，见 docs/build-recipe.md）
#   GCC_AARCH64_PREFIX  AARCH64 交叉前缀；不设=空（aarch64 原生宿主），x86_64 宿主填 aarch64-linux-gnu-
#   EASYEFI_SKIP_COMPONENT_CHECK=1  跳过"-m 模块必须在 DSC [Components]"预检
#
# 为什么要这些预检（全部是读 BaseTools 源码得出的确定行为，不是猜测）：
#   1) -m 不绕过 DSC：build.py 只在 DSC 的 [Components] 模块表里匹配 -m 参数，
#      匹配不到就 EdkLogger.error("build", BUILD_ERROR, "Module for [...] is not a
#      component of active platform. ...")。所以"DSC 没接 !include 也能编"是不成立的，
#      预检把这条含糊报错换成可执行的修复建议。
#   2) LvglLib 的 [Sources] 是 ../../../third_party/lvgl/src/**：镜像没 fetch 时
#      INF 解析在 Processing meta-data 阶段就 error 4000 File not found，311 行刷屏。
#   3) X64 用 -t GCC 会在 aarch64 宿主上拿宿主 gcc 编 X64（GCC_X64_PREFIX 未设），
#      第一个 .c 就炸；默认值改成按架构取，避免漏写第三个参数。
# 详见 docs/build-recipe.md「S22 图形栈构建接线」。
#
# 注意：只加默认值与预检，build 命令行语义与旧版一致（-p/-m/-a/-t/-b RELEASE）。
set -e

MOD="${1:?usage: build-one.sh <module.inf> <X64|AARCH64> [toolchain] [dsc] [extra build args...]}"
MOD="${MOD#./}"
ARCH_RAW="${2:?usage: build-one.sh <module.inf> <X64|AARCH64> [toolchain] [dsc] [extra build args...]}"
TC="${3:-}"
DSC="${4:-EasyEfiPkg/EasyEfiPkg.dsc}"
EXTRA=""
if [ "$#" -ge 5 ]; then shift 4; EXTRA="$*"; fi

die()  { echo "!! $*" >&2; exit 1; }
note() { echo "-- $*"; }

# ---- 架构归一化 + 工具链默认值 ------------------------------------------------
ARCH="$(printf '%s' "$ARCH_RAW" | tr '[:lower:]' '[:upper:]')"
case "$ARCH" in
  AA64|ARM64)   ARCH=AARCH64 ;;
  X86_64|AMD64) ARCH=X64 ;;
  X64|AARCH64)  : ;;
  *) die "未知架构 '$ARCH_RAW'（期望 X64 或 AARCH64）" ;;
esac
if [ -z "$TC" ]; then
  case "$ARCH" in
    X64)     TC=CLANGDWARF ;;
    AARCH64) TC=GCC ;;
  esac
fi

# ---- 路径 --------------------------------------------------------------------
WS="$(cd "$(dirname "$0")/.." && pwd)"
WS="${EASYEFI_WS:-$WS}"
EDK2="${EDK2_DIR:-$HOME/.cache/easyefi/edk2}"
export WORKSPACE="$WS"
export PACKAGES_PATH="$EDK2"
export EDK_TOOLS_PATH="$EDK2/BaseTools"
export CONF_PATH="$WS/Conf"

[ -f "$WS/$MOD" ] || die "找不到 INF：$WS/$MOD（第 1 参数要相对仓库根；仓库根=$WS，可用 EASYEFI_WS 覆盖）"
MOD_BASE="$(basename "$MOD")"
[ -f "$WS/$DSC" ]  || die "找不到 DSC：$WS/$DSC"
[ -d "$EDK2" ]     || die "edk2 树不存在：$EDK2（用 EDK2_DIR 指定；见 docs/build-recipe.md）"
[ -f "$EDK2/edksetup.sh" ] || die "$EDK2 下没有 edksetup.sh（不像 edk2 根目录）"
# GenFw 的落点随 BaseTools 版本而变：老树编到 Bin/Linux<arch>/，stable202608 编到
# Source/C/bin/ 并用 BinWrappers/PosixLike/ 上 PATH。只认第一种会把已编好的树判成"未编译"，
# 构建在第一条命令前就 die（2026-12-03 在 Fedora aarch64 构建机上实测撞到）。
GENFW=""
for _cand in "$EDK2"/BaseTools/Bin/Linux*/GenFw \
             "$EDK2/BaseTools/Source/C/bin/GenFw" \
             "$EDK2/BaseTools/BinWrappers/PosixLike/GenFw"; do
  if [ -x "$_cand" ]; then GENFW="$_cand"; break; fi
done
[ -n "$GENFW" ] \
  || die "BaseTools 未编译（Bin/Linux*/GenFw、Source/C/bin/GenFw、BinWrappers/PosixLike/GenFw 三处都没有）：先 make -C $EDK2/BaseTools，否则报 Unable to find the real 'GenFw'"

# ---- 预检 1：-m 的模块必须在 DSC 的 [Components]（沿 !include 链找）------------
# 依据：build.py 只在 Pa.Platform.Modules（= DSC 解析出的组件表）里匹配 -m 参数，
# 匹配不到直接 EdkLogger.error(... "is not a component of active platform")。
# 只统计 [Components...] 段里的条目：带 '|' 的是 [LibraryClasses] 映射（不构成构建单元），
# 以 # 开头的是注释掉的占位（LvglFontCjkLib/module.dsc.inc 就是这种）。
# 局限：不展开 ${...} 宏，条目按字面路径比较（本仓库目前都是字面路径）。
dsc_chain() { # 输出 DSC 及其 !include（含碎片里的 !include，最多 3 轮）中真实存在的文件（相对仓库根）
  local queue="$1" lvl=0 next f inc
  while [ -n "$queue" ] && [ "$lvl" -lt 3 ]; do
    next=""
    for f in $queue; do
      echo "$f"
      while IFS= read -r inc; do
        [ -n "$inc" ] && [ -f "$WS/$inc" ] && next="$next $inc"
      done <<INC_LIST
$(sed -n 's/^[[:space:]]*!include[[:space:]]*//p' "$WS/$f" 2>/dev/null)
INC_LIST
    done
    queue="$(printf '%s' "$next" | tr -s ' ')"
    lvl=$((lvl+1))
  done
}
component_entries() { # 输出参数文件里 [Components...] 段的条目（去空白、去 '|' 行、去 !include 行）
  awk '
    /^[[:space:]]*#/ { next }
    /^[[:space:]]*!include/ { next }
    /^[[:space:]]*\[/ { insec = ($0 ~ /^[[:space:]]*\[[[:space:]]*Components/) ? 1 : 0; next }
    insec {
      line = $0
      sub(/[[:space:]]*#.*$/, "", line)
      gsub(/[[:space:]]/, "", line)
      if (line != "" && index(line, "|") == 0) print line
    }
  ' "$1" 2>/dev/null
}
if [ -z "${EASYEFI_SKIP_COMPONENT_CHECK:-}" ]; then
  FOUND_COMP=0
  for f in $(dsc_chain "$DSC"); do
    while read -r ent; do
      [ -z "$ent" ] && continue
      [ "$(basename "$ent")" = "$MOD_BASE" ] || continue
      if [ "$ent" = "$MOD" ] || [ "${MOD: -${#ent}}" = "$ent" ] || [ "${ent: -${#MOD}}" = "$MOD" ]; then
        FOUND_COMP=1; break
      fi
    done <<ENT_LIST
$(component_entries "$WS/$f")
ENT_LIST
    [ "$FOUND_COMP" = 1 ] && { note "[Components] 命中：$f"; break; }
  done
  if [ "$FOUND_COMP" = 0 ]; then
    die "$MOD 没有出现在 $DSC 的 [Components] 里（含 !include 链）。edk2 的 -m 只构建 DSC 组件，
   真跑会在几十秒后报：Module for [$ARCH] is not a component of active platform.
   修法（二选一）：在该模块的 module.dsc.inc 追加
     [Components]
       $MOD
   并确认 EasyEfiPkg.dsc 已 !include 该碎片；或设 EASYEFI_SKIP_COMPONENT_CHECK=1 强行尝试。"
  fi
fi

# ---- 预检 2：LVGL 镜像与 lv_conf.h（LvglLib / 任何 include <Library/LvglLib.h> 的模块）----
if grep -q 'third_party/lvgl' "$WS/$MOD" 2>/dev/null; then
  [ -f "$WS/third_party/lvgl/lvgl.h" ] \
    || die "LVGL 镜像未安装（缺 third_party/lvgl/lvgl.h）：bash third_party/lvgl/fetch.sh（离线用 --from-file，见 docs/pins/S22-lvgl.md）"
  [ -d "$WS/third_party/lvgl/src/core" ] \
    || die "LVGL 镜像未安装（缺 third_party/lvgl/src/）：bash third_party/lvgl/fetch.sh"
fi
if [ -f "$WS/EasyEfiPkg/Library/LvglLib/LvglLib.inf" ] && grep -q 'LvglLib.inf' <<<"$MOD"; then
  [ -f "$WS/EasyEfiPkg/Library/LvglLib/lv_conf.h" ] || die "缺 EasyEfiPkg/Library/LvglLib/lv_conf.h（LV_CONF_PATH 的目标）"
  # 逐条确认 INF 里的 ../ 源路径都能落进仓库（镜像不全时这里就抓到，免得 311 行 File not found 刷屏）
  # 用 INF 自己的目录做基准，让操作系统解析 ../（等价于 edk2 把 .. 规整到 common root 后再找文件）
  MISS="$(awk '{ if ($1 ~ /^\.\.\// && $1 ~ /\.(c|S|asm)$/) print $1 }' "$WS/EasyEfiPkg/Library/LvglLib/LvglLib.inf" \
          | while read -r rel; do
              [ -f "$WS/EasyEfiPkg/Library/LvglLib/$rel" ] || echo "$rel"
            done | head -3)"
  [ -z "$MISS" ] || die "LvglLib.inf 的 [Sources] 有文件不存在（镜像不完整？）：$MISS ..."
fi

# ---- 提示：BASE 模块在 AARCH64/GCC 下会被强制 -mgeneral-regs-only（浮点会炸）----
if [ "$ARCH" = AARCH64 ] && [ "$TC" = GCC ] \
   && grep -qE '^[[:space:]]*MODULE_TYPE[[:space:]]*=[[:space:]]*BASE' "$WS/$MOD" 2>/dev/null \
   && grep -qE '^[[:space:]]*\[Sources' "$WS/$MOD" 2>/dev/null; then
  note "提醒：MODULE_TYPE=BASE 的模块在 AARCH64/-t GCC 下走 build_rule [C-Code-File.BASE.AARCH64]，"
  note "      会额外加 \$(CC_XIPFLAGS) = -mstrict-align -mgeneral-regs-only（实证见 .build-launcher-aa64.log 里"
  note "      CompilerIntrinsicsLib 的编译行）。该模块若含浮点代码会直接编译失败——见 build-recipe.md 排查表第 2 行。"
fi
if [ "$ARCH" = X64 ] && [ "$TC" = CLANGDWARF ] && grep -q 'third_party/lvgl' "$WS/$MOD" 2>/dev/null; then
  note "提醒：CLANGDWARF 的 X64 公共 flag 含 -msoft-float -mno-implicit-float，LVGL/tiny_ttf 的 double 运算"
  note "      会编成 __adddf3/__muldf3/__divdf3 外部调用——库阶段能过，应用链接阶段才报 undefined symbol。"
  note "      处置见 build-recipe.md 排查表第 3 行。"
fi

# ---- 环境与构建 --------------------------------------------------------------
mkdir -p "$CONF_PATH"
SETUP_LOG="$CONF_PATH/.edksetup.log"
# 不吞错：edksetup 失败时旧版静默继续，最后报一个看不出根因的 build 错误
if ! source "$EDK2/edksetup.sh" --reconfig >"$SETUP_LOG" 2>&1; then
  head -20 "$SETUP_LOG" >&2 || true
  die "edksetup.sh --reconfig 失败（完整日志：$SETUP_LOG）"
fi
# 宿主是 aarch64 原生（旧 Fedora 构建机）时前缀为空，宿主 gcc 即目标编译器；
# 宿主是 x86_64 交叉到 AARCH64 时必须给三元组 aarch64-linux-gnu-（Arch/Debian 命名）。
# 原先这里无条件 `export GCC_AARCH64_PREFIX=""`，等于把"宿主架构是 aarch64"钉进脚本：
# 换到 x86_64 构建机后每条 AARCH64 流都会在第一个 .c 上以宿主 gcc 报"unknown argument"，
# 且报错看不出根因。改成只在未设置时给空默认，允许调用方按宿主架构覆盖。
: "${GCC_AARCH64_PREFIX:=}"
export GCC_AARCH64_PREFIX
cd "$WORKSPACE"

note "WORKSPACE=$WORKSPACE"
note "GenFw=$GENFW"
note "PACKAGES_PATH=$PACKAGES_PATH  EDK_TOOLS_PATH=$EDK_TOOLS_PATH"
note "CONF_PATH=$CONF_PATH  (edksetup --reconfig 每次会用 BaseTools/Conf 模板覆盖这里的 *.txt)"
note "module=$MOD  arch=$ARCH  toolchain=$TC  dsc=$DSC  target=RELEASE"
[ -n "$EXTRA" ] && note "extra build args: $EXTRA"

build -p "$DSC" -m "$MOD" -a "$ARCH" -t "$TC" -b RELEASE $EXTRA

# 产物位置（库只到 .lib，链接期未定义符号在这一步不会暴露）：
#   库 : Build/EasyEfiPkg/RELEASE_<TC>/<ARCH>/<模块路径>/<BASE_NAME>/<BASE_NAME>.lib 的 OUTPUT 目录
#   应用: 同上 OUTPUT/<BASE_NAME>.efi，另有 Build/EasyEfiPkg/RELEASE_<TC>/<ARCH>/<BASE_NAME>.efi 副本

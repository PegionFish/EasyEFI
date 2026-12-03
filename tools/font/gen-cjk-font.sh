#!/usr/bin/env bash
# gen-cjk-font.sh —— 用 lv_font_conv 烘焙 EasyEFI 中文位图字体（S22 中文字体管线，路线 A）
#
# 产出去向（三个文件，缺一即"烘焙层不存在"）：
#   EasyEfiPkg/Library/LvglFontCjkLib/generated/lv_font_cjk_<size>.c   每字号一份（符号定义）
#   EasyEfiPkg/Library/LvglFontCjkLib/generated/baked-fonts.inc        gCjkBakedFonts[] 表体
#   EasyEfiPkg/Library/LvglFontCjkLib/generated/LvglFontCjkBaked.h     **聚合头**：CjkFont.c
#                                                                      用 __has_include 找的就是它
#   docs/pins/S22-cjkfont.md                                           产物 SHA256 + 实测体积（标记块内自动更新）
#
# 产物如何进链接（两处接线，都必须做，否则要么链接期 undefined symbol、要么表里没有字号）：
#   A) 烘焙 .c 进 **LvglLib**（不是本库）：
#        python3 scripts/gen-lvgl-sources.py --add "../LvglFontCjkLib/generated/lv_font_cjk_16.c" \
#                                             --add "../LvglFontCjkLib/generated/lv_font_cjk_24.c"
#      注意 --add 只影响本次输出，不写回任何持久列表：**每次重跑 gen-lvgl-sources.py
#      都必须带上同样的 --add**，否则 LvglLib.inf 静默失去这些源文件，
#      链接期报 lv_font_cjk_16 undefined。脚本结束时会把完整命令打印出来照抄。
#   B) 聚合头/`.inc` **不要**写进 LvglFontCjkLib.inf 的 [Sources]：CjkFont.c 用
#      __has_include 探测，缺产物时整层编译为空表。列进 [Sources] 会让没跑过本脚本的
#      机器直接构建失败（BaseTools 报缺源文件）。
#
# 符号归属（防重复定义，改本脚本前先读）：
#   lv_font_cjk_<size> 只在 generated/*.c 里定义一次（LvglLib 编译）；
#   baked-fonts.inc 只 LV_FONT_DECLARE（extern）+ 定义 gCjkBakedFonts[]（只在
#   CjkFont.c 这一个翻译单元里，靠聚合头被 include 一次）。
#   因此**禁止**再新建 BakedFonts.c 去 include baked-fonts.inc：那会得到两份
#   gCjkBakedFonts（链接期 duplicate symbol，或同名库内遮蔽）。tools/font/check.sh 有硬检查。
#
# 为什么必须在"有 node 的机器"上跑（重要）：
#   lv_font_conv 是 Node 程序（opentype.js + WASM FreeType）。本项目两台机器里：
#     - 构建服务器（内网 Fedora，无外网）**没有 node**，也装不上（dnf 源无 nodejs 或版本过旧）；
#     - Windows 开发机有 Git Bash，但**当前也没有 node**（本脚本会如实报缺，不假装成功）。
#   所以烘焙是一次**开发者侧一次性动作**，产物（生成的 .c）随源码入库，服务器只编译。
#   这与上游 LVGL 自身做法一致：lv_font_simsun_16_cjk.c 就是生成物提交进 repo 的。
#
#   在有 node 的机器上装 lv_font_conv（Windows 需先走本机代理，见 AGENTS.md）：
#     set https_proxy=http://127.0.0.1:10808 & set http_proxy=http://127.0.0.1:10808   # cmd
#     export https_proxy=http://127.0.0.1:10808                                         # Git Bash
#     npm i -g lv_font_conv@1.5.3        # 锁定版本；1.5.3 = 本流核对的 CLI 选项集
#   或不安装直接跑（npx 会联网拉取，仍需代理）：
#     npx -y lv_font_conv@1.5.3 --version
#
# 用法示例：
#   # 0) 拉源字体（联网侧；脚本会写 third_party/fonts/.pin，本脚本据此校验 SHA256）
#   bash third_party/fonts/fetch.sh
#
#   # 1) 先看会生成什么、环境缺什么（不写任何文件，安全）
#   bash tools/font/gen-cjk-font.sh --list-only \
#        --font /d/EasyEFI/third_party/fonts/NotoSansSC-Regular.otf --sizes "16 24"
#
#   # 2) 真正生成（有 node 之后）
#   bash tools/font/gen-cjk-font.sh --force \
#        --font ~/Downloads/NotoSansSC-Regular.otf --sizes "16 24" \
#        --charset tools/font/charset/common-3500.txt --charset tools/font/charset/punct-cjk.txt
#
#   # 3) 只校验已有产物（聚合头/表体/.c/LvglLib.inf 四处一致性），服务器/QEMU 前跑
#   bash tools/font/gen-cjk-font.sh --check-only
#   bash tools/font/check.sh          # 更硬的静态门（含符号冲突与许可面）
#
# 幂等性判据（"重跑字节一致"）：--out-dir 指到两个临时目录各跑一次，
#   diff -r 只应报 0 项。产物里不含时间戳；时间戳只进 docs/pins（文档允许漂移）。
#
# 退出码：0 成功/纯查询 / 2 参数错误 / 3 环境缺依赖（node/lv_font_conv/gawk/iconv）
#         4 输入缺失或不锁（字体文件或字表；未登记的字体需 --allow-unpinned-font）
#         5 生成失败 / 6 校验失败（--check-only 的结论见打印的 BAKED= 一行）
set -u -o pipefail

PROG="gen-cjk-font.sh"
VERSION="1.1"
LFC_VERSION="1.5.3"

# 与运行时对齐的硬约束（改这里之前先看 CJK_FONT_* 宏，两边必须一致，check.sh 会核对）：
#   CJK_FONT_PX_MIN/CJK_FONT_PX_MAX  = 8/128（CjkFont.c 的 CjkFontGetSized 会 clamp，
#                                     但烘一个越界字号只会白占 flash）
#   CJK_FONT_MAX_BAKED_TIERS         = 4（Status.BakedSizes[4]；超过 4 档状态页显示不全）
#   CJK_FONT_BAKED_SLACK_PX          = 4（烘焙与 TTF 差 >4px 时让位给 TTF）
PX_MIN=8
PX_MAX=128
MAX_TIERS=4

# 源字体锁定表：与 third_party/fonts/fetch.sh 的 PIN_SHA256 同源。
# 为什么脚本里再抄一份：产物是**提交进仓库的位图**，源字体一旦换版本，字形
# 形状就变了，而 .c 的哈希会变、pin 文档里的"源字体 SHA256"是事后记录 ——
# 事前拦一道才不会把两次烘焙混进同一个提交。
# 追加条目用 "<basename>|<sha256>"，一行一个。
FONT_PINS="
NotoSansCJKsc-Regular.otf|2c76254f6fc379fddfce0a7e84fb5385bb135d3e399294f6eeb6680d0365b74b
"

# ---------- 默认值（与 docs/font-cjk-budget.md §4 推荐组合一致） ----------
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
FONT=""
SIZES="16 24"
SIZES_GIVEN=0          # --check-only 未显式给 --sizes 时，以产物表里的字号为准
CHARSETS=()
EXTRA_RANGES=()
BPP=4
OUT_DIR="$REPO_ROOT/EasyEfiPkg/Library/LvglFontCjkLib/generated"
NAME_PREFIX="lv_font_cjk"
PINS="$REPO_ROOT/docs/pins/S22-cjkfont.md"
PINS_BEGIN="<!-- BEGIN GENERATED gen-cjk-font.sh -->"
PINS_END="<!-- END GENERATED gen-cjk-font.sh -->"
LIST_ONLY=0
CHECK_ONLY=0
DO_COMPRESS=0
KERNING="none"          # CJK 等宽，kerning 收益极小；见 --kerning 说明
INCLUDE_ASCII=1
FORCE=0
ALLOW_UNPINNED=0       # 用未登记在 FONT_PINS 的字体时必须显式给出
ACCEPT_LFC_VERSION=0   # lv_font_conv 版本与 LFC_VERSION 不符时显式放行（产物会变）
FONT_SHA=""            # 实测源字体哈希（check_font_pin 填）
CP_DEGRADED=0          # 码位提取不完整（缺 iconv/od）：估算表里的数字就不能信
PIN_MATCH=""           # 命中的锁定条目；空 = 未登记
PIN_NAME_HINT=0        # 锁定表里有同名条目但哈希不同（换了版本）
LFC=""
LFC_CMD="${LFC_CMD:-}"  # 可用环境变量直接指定命令，例：LFC_CMD="npx -y lv_font_conv@1.5.3"

usage() {
  cat <<EOF
$PROG $VERSION —— lv_font_conv 中文位图字体烘焙（可复现）

必填:
  --font PATH            TTF/OTF/WOFF 字体文件（许可必须允许再分发，见
                         docs/font-cjk-budget.md §6：OFL/免费商用；**禁止微软 simsun.ttc**）

可选:
  --sizes "16 24"        字号列表（空格分隔；默认 "16 24"）
  --charset FILE         字表文件（可重复；UTF-8，'#' 注释行自动剔除）
                         默认：tools/font/charset/common-3500.txt + punct-cjk.txt
  --extra-range R        附加码位区间（可重复；如 0x1F600 或 0x2460-0x2473）
  --no-ascii             不自动附加 ASCII U+0020-U+007E（默认附加：菜单数字/路径必须可见）
  --bpp N                位深 1/2/4/8（默认 4；4 = 灰度抗锯齿，UI 可读性下限）
  --compress             生成 RLE 压缩位图（需 lv_conf.h 里 LV_USE_FONT_COMPRESSED=1；
                         默认关闭：解压是每字形一次的 CPU 成本，且调试期不宜省体积）
  --kerning MODE         none|normal（默认 none；CJK 不需要，拉丁文可选 normal 但会增大体积）
  --out-dir DIR          生成目录（默认 $OUT_DIR）
  --name-prefix NAME     符号前缀（默认 lv_font_cjk → lv_font_cjk_16 等）
  --pins FILE            pin 记录文件（默认 docs/pins/S22-cjkfont.md；标记块内更新）
  --no-pins              不写 pin 记录
  --list-only            只打印将要生成的东西（含逐档体积预测与环境检查结果），不写文件
  --check-only           只校验产物四处一致（.c / baked-fonts.inc / LvglFontCjkBaked.h /
                         LvglLib.inf 的 [Sources]），不跑 lv_font_conv；结论打印
                         BAKED=absent|present-ok|drift|incomplete 一行
  --force                允许覆盖已存在的产物（默认覆盖前提示并需 --force）
  --allow-unpinned-font  允许使用未登记在 FONT_PINS 锁定表的字体（会进 pin 记录，
                         但字形来源不再可追溯，提交前请在报告里说明许可与版本）
  --accept-lfc-version   允许 lv_font_conv 版本 ≠ $LFC_VERSION（产物字节会不同）
  -h, --help             本帮助
  -v, --version          版本

诚实性约束:
  - 环境缺 node/lv_font_conv 时本脚本**必定失败退出（3）**，不会写出占位 .c，
    也不会写 pin 记录 —— 避免"字体已生成"这类无法验证的假状态进入文档。
  - --list-only 里的体积数字是**公式估算**（docs/font-cjk-budget.md §2.1），
    生成完成后 pin 表里的数字才是实测（来自生成 .c 的 glyph_bitmap 字节计数）。
  - 本脚本**只**写 generated/ 与 docs/pins 标记块，不碰 .inf / .dsc（接线见下面
    打印的 gen-lvgl-sources.py --add 命令，那一步由人确认后执行）。
EOF
}

die()  { printf '%s: 错误: %s\n' "$PROG" "$*" >&2; exit "${2:-2}"; }
warn() { printf '%s: 警告: %s\n' "$PROG" "$*" >&2; }
info() { printf '%s\n' "$*" >&2; }

# ---------- 参数 ----------
while [ $# -gt 0 ]; do
  case "$1" in
    --font)        [ $# -ge 2 ] || die "--font 需要参数"; FONT="$2"; shift 2 ;;
    --sizes)       [ $# -ge 2 ] || die "--sizes 需要参数"; SIZES="$2"; SIZES_GIVEN=1; shift 2 ;;
    --charset)     [ $# -ge 2 ] || die "--charset 需要参数"; CHARSETS+=("$2"); shift 2 ;;
    --extra-range) [ $# -ge 2 ] || die "--extra-range 需要参数"; EXTRA_RANGES+=("$2"); shift 2 ;;
    --bpp)         [ $# -ge 2 ] || die "--bpp 需要参数"; BPP="$2"; shift 2 ;;
    --out-dir)     [ $# -ge 2 ] || die "--out-dir 需要参数"; OUT_DIR="$2"; shift 2 ;;
    --name-prefix) [ $# -ge 2 ] || die "--name-prefix 需要参数"; NAME_PREFIX="$2"; shift 2 ;;
    --pins)        [ $# -ge 2 ] || die "--pins 需要参数"; PINS="$2"; shift 2 ;;
    --kerning)     [ $# -ge 2 ] || die "--kerning 需要参数"; KERNING="$2"; shift 2 ;;
    --compress)    DO_COMPRESS=1; shift ;;
    --no-ascii)    INCLUDE_ASCII=0; shift ;;
    --no-pins)     PINS=""; shift ;;
    --list-only)   LIST_ONLY=1; shift ;;
    --check-only)  CHECK_ONLY=1; shift ;;
    --force)       FORCE=1; shift ;;
    --allow-unpinned-font) ALLOW_UNPINNED=1; shift ;;
    --accept-lfc-version)  ACCEPT_LFC_VERSION=1; shift ;;
    -h|--help)     usage; exit 0 ;;
    -v|--version)  printf '%s %s (lv_font_conv %s)\n' "$PROG" "$VERSION" "$LFC_VERSION"; exit 0 ;;
    --*)           die "未知选项: $1" ;;
    *)             die "多余参数: $1" ;;
  esac
done

case "$BPP" in (1|2|4|8) : ;; *) die "--bpp 只能是 1/2/4/8" ;; esac
case "$KERNING" in (none|normal) : ;; *) die "--kerning 只能是 none|normal" ;; esac

# 字号列表规范化：校验范围 → 去重 → 数值升序。
# 为什么要排序：表序直接决定 CjkBakedFind 的"并列取较小字号"结果与 baked-fonts.inc
# 的字节内容。同一组字号换个写法传进来就得到不同产物 = 不可复现。
normalize_sizes() {
  local s out=""
  for s in $SIZES; do
    case "$s" in (''|*[!0-9]*) die "--sizes 只接受正整数（得到: '$s'）" ;; esac
    if [ "$s" -lt "$PX_MIN" ] || [ "$s" -gt "$PX_MAX" ]; then
      die "--sizes 每项必须在 $PX_MIN..$PX_MAX（对齐 CjkFont.c 的 CJK_FONT_PX_MIN/PX_MAX），得到 $s"
    fi
    out="$out${out:+ }$s"
  done
  [ -n "$out" ] || die "--sizes 不能为空"
  SIZES="$(printf '%s\n' $out | LC_ALL=C sort -n -u | tr '\n' ' ')"
  SIZES="${SIZES% }"
  set -- $SIZES
  if [ "$#" -gt "$MAX_TIERS" ]; then
    warn "$# 个烘焙字号 > CJK_FONT_MAX_BAKED_TIERS=$MAX_TIERS：Status.BakedSizes 只列前 $MAX_TIERS 档，"
    warn "        诊断页会看不全（表本身仍有效，CjkBakedFind 会遍历整表）。建议只留 2–3 档。"
  fi
}
normalize_sizes

# gen-lvgl-sources.py 的 --add 串（每项相对 LvglLib.inf 所在目录，见该脚本 --add 的
# 说明 "extra [Sources] entry, INF-relative"）。产物名与符号名同源：
# ${NAME_PREFIX}_<size>.c ↔ ${NAME_PREFIX}_<size>，改名必须两处一起改。
ADD_HINT=""
for _sz in $SIZES; do
  ADD_HINT="$ADD_HINT --add \"../LvglFontCjkLib/generated/${NAME_PREFIX}_${_sz}.c\""
done
unset _sz

# ---------- 环境自检（先报缺，再干活） ----------
ENV_OK=1
ENV_MISSING=""
need() {  # $1=命令 $2=说明
  if ! command -v "$1" >/dev/null 2>&1; then
    ENV_OK=0; ENV_MISSING="$ENV_MISSING  - 缺 $1：$2\n"
    return 1
  fi
  return 0
}
need awk "且必须是 GNU awk（strtonum 依赖）——Git Bash/Fedora 默认即 gawk"
if [ "$ENV_OK" = "1" ] && ! awk --version 2>/dev/null | head -1 | grep -q 'GNU Awk'; then
  if ! { command -v gawk >/dev/null 2>&1 && gawk --version 2>/dev/null | head -1 | grep -q 'GNU Awk'; }; then
    ENV_OK=0; ENV_MISSING="$ENV_MISSING  - awk 不是 GNU Awk（strtonum 不可用）；请确保 gawk 在 PATH\n"
  fi
fi
need iconv "UTF-8 → UCS-4 以提取字表码位"
need od "配合 iconv 读码位"
need sha256sum "产物哈希（pin 记录）"

# lv_font_conv 解析：优先 $LFC_CMD，其次全局 lv_font_conv，最后 npx（联网）
resolve_lfc() {
  if [ -n "$LFC_CMD" ]; then printf '%s' "$LFC_CMD"; return 0; fi
  if command -v lv_font_conv >/dev/null 2>&1; then printf 'lv_font_conv'; return 0; fi
  if command -v node >/dev/null 2>&1 && command -v npx >/dev/null 2>&1; then
    printf 'npx -y lv_font_conv@%s' "$LFC_VERSION"; return 0
  fi
  return 1
}
if [ "$CHECK_ONLY" != "1" ]; then
  if ! LFC="$(resolve_lfc)"; then
    ENV_OK=0
    ENV_MISSING="$ENV_MISSING  - 缺 lv_font_conv（Node 程序）：本机无 node/npx，也无全局 lv_font_conv
    解决（任选其一，均需在能联网的机器上）：
      npm i -g lv_font_conv@$LFC_VERSION        # 推荐：一次装好，离线可复用
      npx -y lv_font_conv@$LFC_VERSION --version # 免安装（每次联网）
      # Windows 侧需先设代理：export https_proxy=http://127.0.0.1:10808
    或在已有 node 的机器生成后，把 generated/ 整个目录（*.c + baked-fonts.inc +
    LvglFontCjkBaked.h）拷进本仓库并提交。少拷聚合头 = 烘焙层静默不存在。"
  fi
fi

# ---------- lv_font_conv 版本核对（版本变了 → 位图布局可能变 → 产物不可复现） ----------
LFC_ACTUAL=""
if [ "$CHECK_ONLY" != "1" ] && [ -n "$LFC" ]; then
  # npx 路径会联网，--version 拿不到就只是"没锁住"，不拦（拦死会把离线机器挡在门外）
  LFC_ACTUAL="$($LFC --version 2>/dev/null | tr -d 'v \r' | head -1)" || LFC_ACTUAL=""
  if [ -z "$LFC_ACTUAL" ]; then
    warn "拿不到 lv_font_conv 版本（$LFC --version 无输出）。期望 $LFC_VERSION。"
  elif [ "$LFC_ACTUAL" != "$LFC_VERSION" ]; then
    warn "lv_font_conv 版本 $LFC_ACTUAL ≠ 锁定 $LFC_VERSION：不同版本的 -r 区间合并/位图对齐"
    warn "        可能不同，产物哈希会变。装回锁定版：npm i -g lv_font_conv@$LFC_VERSION"
    if [ "$LIST_ONLY" != "1" ] && [ "$ACCEPT_LFC_VERSION" != "1" ]; then
      die "版本不匹配，拒绝生成（确认过风险后加 --accept-lfc-version 放行）" 3
    fi
  else
    info "$PROG: lv_font_conv $LFC_ACTUAL ✓"
  fi
fi

# ---------- 源字体锁定 ----------
# 三级判定：内置 FONT_PINS → third_party/fonts/.pin（fetch.sh 写的）→ 未登记。
# 未登记不静默放行：烘焙产物是**提交进仓库的二进制等价物**，源字体不可追溯等于
# 把许可与字形来源都丢掉（docs/font-cjk-budget.md §6 的再分发前提是能指出用了哪个文件）。
check_font_pin() {
  local base e want pinf psha pfile magic
  base="$(basename "$FONT")"
  FONT_SHA="$(sha256sum "$FONT" | awk '{print $1}')"
  PIN_MATCH=""
  while IFS='|' read -r e want; do
    [ -n "$e" ] || continue
    if [ "$FONT_SHA" = "$want" ]; then
      PIN_MATCH="$e"
    elif [ "$base" = "$e" ]; then
      # 同名不同哈希 = 同一字体的另一个版本/另一处下载。刻意**不**当成已锁定：
      # 锁定要锁的是字形内容，不是文件名。
      PIN_NAME_HINT=1
    fi
  done <<EOF
$FONT_PINS
EOF
  pinf="$REPO_ROOT/third_party/fonts/.pin"
  if [ -z "$PIN_MATCH" ] && [ -f "$pinf" ]; then
    psha="$(sed -n 's/^sha256://p' "$pinf" | head -1 | tr -d ' \r')"
    pfile="$(sed -n 's/^file://p' "$pinf" | head -1 | tr -d ' \r')"
    if [ -n "$psha" ] && [ "$FONT_SHA" = "$psha" ]; then
      PIN_MATCH="${pfile:-third_party/fonts/.pin}(来自 .pin)"
    fi
  fi
  # 字体集合（.ttc）在运行时链路上是被刻意跳过的（只有第 0 面可用、体积普遍超标、
  # 且本镜像禁止再分发微软字体集合）：烘进镜像同样不该出现，这里直接拦。
  case "$base" in
    (*.ttc|*.TTC) die "拒绝用字体集合 .ttc 作烘焙源（$base）：运行时链路同样跳过 .ttc。" 4 ;;
  esac
  magic="$(od -An -tx1 -N4 "$FONT" 2>/dev/null | tr -d ' \n')"
  case "$magic" in
    (774f4646|774f4632)
      die "woff/woff2 容器拒用（magic=$magic）：运行时 stb_truetype 不认，请转成 .ttf/.otf" 4 ;;
    (74746366)
      die "内容其实是字体集合（ttcf）——即使扩展名是 .ttf 也拒用：$FONT" 4 ;;
    (00010000|4f54544f|74727565) : ;;
    (*) die "文件头不是 TrueType/OpenType（magic=$magic）：$FONT" 4 ;;
  esac
  if [ -n "$PIN_MATCH" ]; then
    info "$PROG: 源字体已锁定 → $PIN_MATCH  sha256=$FONT_SHA"
  else
    [ "$PIN_NAME_HINT" = "1" ] && warn "锁定表里有同名条目但哈希不同（换了版本？）：$base"
    warn "源字体未在锁定表中：$base sha256=$FONT_SHA"
    warn "        锁定表：本脚本 FONT_PINS，或先跑 third_party/fonts/fetch.sh 生成 .pin"
  fi
}
if [ -n "$FONT" ] && [ -f "$FONT" ] && command -v sha256sum >/dev/null 2>&1; then
  check_font_pin
fi

# ---------- 字表 → 码位 ----------
CP_TMP="$(mktemp 2>/dev/null)" || die "mktemp 失败"
RANGES_FILE="$(mktemp 2>/dev/null)" || die "mktemp 失败"
trap 'rm -f "$CP_TMP" "$RANGES_FILE"' EXIT
: > "$CP_TMP"
command -v iconv >/dev/null 2>&1 || CP_DEGRADED=1
command -v od    >/dev/null 2>&1 || CP_DEGRADED=1

charset_to_cp() {  # 文件 → 每行一个十进制码位（'#' 注释行剔除）
  local f="$1"
  # 先分清"没装 iconv"和"文件不是 UTF-8"：前者要交给环境自检报 rc=3，
  # 否则在 Windows 缺 iconv 的机器上会看到"字表不是合法 UTF-8"这种假结论。
  if ! command -v iconv >/dev/null 2>&1; then
    CP_DEGRADED=1
    warn "缺 iconv：无法提取 $f 的码位（环境自检会给出 rc=3）"
    return 0
  fi
  if ! iconv -f UTF-8 -t UTF-8 "$f" >/dev/null 2>&1; then
    die "字表不是合法 UTF-8: $f（lv_font_conv 只吃 UTF-8；请 iconv 转换后重试）" 4
  fi
  # tr -d '\n\r' 是**必需**的，不是美化：iconv -t UCS-4LE 把换行也变成 4 字节码元，
  # 于是 U+000A 混进码位表。实测（common-3500.txt 1118 行 + punct-cjk.txt）：
  #   不剥换行 → 8944 B UCS-4，去重码位 1371（应为 1370），区间表多出 -r 0xA；
  #   剥掉换行 → 5480 B，去重 1370（1118 汉字 + 252 标点），带 ASCII 1465。
  # 多一个 0xA 不只是数字难看：它让"同一字表两次烘焙"的位图数、以及 pin 表里的
  # 字形数与文档/代码里的计数对不上，且控制符字形本身画出来是空白或方框。
  grep -v '^[[:space:]]*#' "$f" \
    | tr -d '\n\r' \
    | iconv -f UTF-8 -t UCS-4LE -c \
    | od -An -v -tx4 | tr -s ' \n' '\n\n' | sed '/^$/d' \
    | awk '{ printf "%d\n", strtonum("0x" $1) }'
}

if [ ${#CHARSETS[@]} -eq 0 ]; then
  CHARSETS=("$REPO_ROOT/tools/font/charset/common-3500.txt" "$REPO_ROOT/tools/font/charset/punct-cjk.txt")
  info "$PROG: 未指定 --charset，使用默认：common-3500.txt + punct-cjk.txt"
fi
for cs in "${CHARSETS[@]}"; do
  [ -f "$cs" ] || die "字表不存在: $cs" 4
  charset_to_cp "$cs" >> "$CP_TMP"
done
[ "$INCLUDE_ASCII" = "1" ] && seq 32 126 >> "$CP_TMP"
for r in "${EXTRA_RANGES[@]:-}"; do
  [ -n "$r" ] || continue
  # 允许 0x1234 或 0x1234-0x1240 形式
  echo "$r" | awk -F- '{
      a = strtonum($1); b = (NF>1 ? strtonum($2) : a);
      for (i=a;i<=b;i++) print i
    }' >> "$CP_TMP"
done

# 码位 → 压缩区间字符串（升序去重，连续段合成 A-B）
LC_ALL=C sort -n -u "$CP_TMP" | awk '
  function flush() { if (lo != "") { out[++n] = (hi > lo ? sprintf("0x%X-0x%X", lo, hi) : sprintf("0x%X", lo)) } }
  { cp = $1
    if (lo == "") { lo = hi = cp; next }
    if (cp == hi + 1) { hi = cp; next }
    flush(); lo = hi = cp
  }
  END { flush()
        for (i = 1; i <= n; i++) print out[i] }' > "$RANGES_FILE"

RANGE_COUNT="$(wc -l < "$RANGES_FILE" | tr -d ' ')"
GLYPH_COUNT="$(wc -l < "$CP_TMP" | tr -d ' ')"
GLYPH_UNIQUE="$(LC_ALL=C sort -n -u "$CP_TMP" | wc -l | tr -d ' ')"
# 输入指纹 = 排序去重后的码位表哈希。它是"同一组输入 → 同一字节"的锚点：
# 字表文件的 mtime、路径、传参顺序都进不来，只有真正改了字形集合才会变。
# 刻意**不**把时间戳写进产物：带时间戳的产物永远无法用 diff 验证幂等。
CP_FINGERPRINT="$(LC_ALL=C sort -n -u "$CP_TMP" | sha256sum | awk '{print $1}')"

# 逐档体积估算（公式见 docs/font-cjk-budget.md §2.1）：
#   bitmap ≈ N × (size² × bpp / 8)；描述符 LARGE=0 → 8B/字；cmap 稀疏表 ≤ 2B/字
est_tier() {  # $1=size → "worst_kib scaled_kib dsc_kib large_required"
  local sz="$1"
  awk -v n="$GLYPH_UNIQUE" -v sz="$sz" -v bpp="$BPP" 'BEGIN {
    worst  = n * (sz * sz * bpp / 8.0);
    scaled = worst * 0.839;   # 上游 simsun_16 实测密度 107.4/128 B
    dsc    = n * 8;           # LV_FONT_FMT_TXT_LARGE = 0 → 8 B/字形
    large  = (worst > 1048575 || scaled > 1048575) ? 1 : 0;
    printf "%.0f %.0f %.0f %d", worst, scaled, dsc, large
  }'
}

# ---------- 计划打印 ----------
print_plan() {
  local sz line
  info "计划（$PROG $VERSION）"
  info "  字体文件 : ${FONT:-<未指定>}"
  if [ -n "$FONT_SHA" ]; then
    info "  源字体   : sha256=${FONT_SHA} 锁定=${PIN_MATCH:-未登记}"
  fi
  info "  字表     : ${#CHARSETS[@]} 个文件，去重后 $GLYPH_UNIQUE 码位（$RANGE_COUNT 个连续区间）"
  info "  字号     : $SIZES（升序去重；上限 $MAX_TIERS 档 = CJK_FONT_MAX_BAKED_TIERS）"
  info "  位深/字距: bpp=$BPP kerning=$KERNING compress=$([ "$DO_COMPRESS" = 1 ] && echo on || echo off)"
  info "  输出目录 : $OUT_DIR"
  info "  符号命名 : ${NAME_PREFIX}_<size>   文件 ${NAME_PREFIX}_<size>.c"
  info "  聚合头   : $OUT_DIR/LvglFontCjkBaked.h（CjkFont.c 的 __has_include 目标）"
  info "  lv_font_conv: ${LFC:-<不可用>} 期望版本 $LFC_VERSION"
  if [ "$ENV_OK" != "1" ]; then
    printf '%b' "$ENV_MISSING" >&2
  fi
  info ""
  if ! command -v awk >/dev/null 2>&1; then
    info "  （无 awk：跳过体积估算）"
    return
  fi
  if [ "$CP_DEGRADED" = "1" ]; then
    info "  （缺 iconv/od：码位表不完整 → 跳过体积估算，别拿残缺数做预算结论）"
    return
  fi
  info "  逐档预算（**估算**，公式见 docs/font-cjk-budget.md §2.1；单位 KiB）："
  info "    size  位图上界  位图估算(×0.839)  描述符  cmap  单档合计  LARGE"
  for sz in $SIZES; do
    line="$(est_tier "$sz")"
    awk -v l="$line" -v sz="$sz" -v n="$GLYPH_UNIQUE" 'BEGIN{split(l,a," ");
      printf "    %4d  %8.0f  %12.0f  %7.0f  %4.0f  %8.0f  %s\n",
      sz, a[1]/1024, a[2]/1024, a[3]/1024, n*2/1024, (a[2]+a[3]+n*2)/1024,
      (a[4] ? "必开（>1MiB 位图索引）" : "否") }'
  done
  info "  说明：'位图上界' = 字形数 × size² × bpp / 8（假设全角方形字形、无压缩、无 subpixel）；"
  info "        '×0.839' 按上游 lv_font_simsun_16_cjk 的实测密度折算"
  info "        （154035 B 位图 / 1434 字形 = 107.4 B/字 ÷ 128 B 理论值 = 0.839）。"
  info "        真实数字以生成后 pin 表里的 glyph_bitmap 字节计数（实测）为准。"
}

# ---------- 环境缺依赖时的行为 ----------
if [ "$ENV_OK" != "1" ]; then
  if [ "$CHECK_ONLY" = "1" ]; then
    # 校验路径只需要 sha256sum（比对哈希）——缺 lv_font_conv/iconv 不影响
    # "已有产物是否自洽"，否则无 node 的机器连"产物在不在"都问不出来（rc=3 假失败）。
    if ! command -v sha256sum >/dev/null 2>&1; then
      printf '%b' "$ENV_MISSING" >&2
      die "--check-only 需要 sha256sum" 3
    fi
    info "$PROG: 环境项不全（见下），但 --check-only 只需 sha256sum，继续校验已有产物。"
    printf '%b' "$ENV_MISSING" >&2
  else
    print_plan
    if [ "$LIST_ONLY" = "1" ]; then
      info ""
      info "$PROG: --list-only 完成（未写任何文件）。环境不齐，见上面缺失项。"
      exit 0
    fi
    die "环境缺少依赖，拒绝生成（绝不写占位产物）。详见上面的缺失项与安装指引。" 3
  fi
fi

# ---------- --check-only：产物四处自洽性 ----------
# 结论一行 BAKED=<值>，便于 CI/人快速判读：
#   absent        generated/ 什么都没有 → 降级链跳过 ①，仓库仍应能编译（这是**正常出厂态**，rc=0）
#   incomplete    产物不全：.c / baked-fonts.inc / LvglFontCjkBaked.h 三者缺一，或 .inc 与 .c 不同步，
#                 或 LvglLib.inf 没接上 .c（链接期 undefined symbol）
#   drift         产物齐但哈希与 pin 记录不符（未登记或被手改过）
#   present-ok    产物齐、接线对、pin 记录匹配
if [ "$CHECK_ONLY" = "1" ]; then
  rc=0
  HDR="$OUT_DIR/LvglFontCjkBaked.h"
  INCF="$OUT_DIR/baked-fonts.inc"

  if [ ! -f "$INCF" ] && [ ! -f "$HDR" ] && ! ls "$OUT_DIR"/${NAME_PREFIX}_*.c >/dev/null 2>&1; then
    info "BAKED=absent"
    info "  $OUT_DIR 无产物 → 降级链跳过 ① 烘焙层（缺产物也能起窗口，属预期状态）。"
    info "  生成：bash tools/font/gen-cjk-font.sh --font <OFL 字体> --sizes \"16 24\""
    exit 0
  fi

  # 未显式给 --sizes 时，以产物表为准（校验的是**已有产物**，不是默认值）
  if [ "$SIZES_GIVEN" != "1" ] && [ -f "$INCF" ]; then
    SIZES="$(awk '/^  \{ [0-9]+, &/ { gsub(/[^0-9 ]/,"",$2); print $2 }' "$INCF" | tr '\n' ' ')"
    SIZES="${SIZES% }"
    [ -n "$SIZES" ] && normalize_sizes
  fi

  verdict=present-ok
  note() { warn "$*"; verdict=incomplete; rc=6; }

  [ -f "$INCF" ] || note "缺 $INCF（表体）——聚合头 include 它会直接编译失败"
  [ -f "$HDR"  ] || note "缺 $HDR（聚合头）——CjkFont.c 的 __has_include 探不到，① 层静默消失"

  if [ -f "$HDR" ]; then
    # 生成器写的是 `# include "..."`（# 后带空格，见 emit_baked_header），
    # 这里若按 `#include` 紧挨着匹配就永远不中——--check-only 会对**正确**的
    # 产物连报三条"没有 include"，把 present-ok 误判成 incomplete（rc=6）。
    # 空格容错顺便也接受手写风格。
    grep -Eq '#[[:space:]]*include[[:space:]]+"baked-fonts\.inc"'      "$HDR" || note "$HDR 没有 include baked-fonts.inc"
    grep -Eq '#[[:space:]]*include[[:space:]]+"\.\./BakedFonts\.h"'    "$HDR" || note "$HDR 没有 include ../BakedFonts.h"
    grep -Eq '#[[:space:]]*include[[:space:]]+<Library/LvglLib\.h>'    "$HDR" || note "$HDR 没有 include <Library/LvglLib.h>（LV_FONT_DECLARE 需要 lv_font_t）"
    grep -Eq 'LVGL_FONT_CJK_BAKED_H'                                   "$HDR" || note "$HDR 缺 include guard"
  fi

  inc_syms=""
  if [ -f "$INCF" ]; then
    inc_syms="$(grep -o 'LV_FONT_DECLARE *([^)]*)' "$INCF" | tr -d ' ()' | sed 's/LV_FONT_DECLARE//' | LC_ALL=C sort -u)"
    [ -n "$inc_syms" ] || note "$INCF 里没有任何 LV_FONT_DECLARE（空表？）"
  fi

  LVL_INF="$REPO_ROOT/EasyEfiPkg/Library/LvglLib/LvglLib.inf"
  CJK_INF="$REPO_ROOT/EasyEfiPkg/Library/LvglFontCjkLib/LvglFontCjkLib.inf"
  # 本库 INF 里出现 generated/*.c = 干净树必炸（BaseTools 报缺源文件），硬拦。
  if [ -f "$CJK_INF" ] && grep -Eq '^[[:space:]]*(\.\./)?generated/.*\.c' "$CJK_INF"; then
    warn "LvglFontCjkLib.inf 的 [Sources] 里列了 generated/*.c → 缺产物的机器必构建失败"
    rc=6
  fi

  for sz in $SIZES; do
    f="$OUT_DIR/${NAME_PREFIX}_${sz}.c"
    if [ ! -f "$f" ]; then note "产物缺失: $f"; continue; fi
    if ! grep -q "LV_FONT_DECLARE *(${NAME_PREFIX}_${sz})" "$INCF" 2>/dev/null; then
      note "${NAME_PREFIX}_${sz}.c 存在但 baked-fonts.inc 未声明它（表与 .c 不同步）"
    fi
    defn="$(grep -Ec "^[[:space:]]*(const[[:space:]]+)?lv_font_t[[:space:]]+${NAME_PREFIX}_${sz}[[:space:]]*=" "$f")"
    if [ "$defn" != "1" ]; then
      note "$f 里 ${NAME_PREFIX}_${sz} 的定义行数=$defn（应为 1：LV_FONT_EXPORT 形式变了？）"
    fi
    if [ -f "$LVL_INF" ] && ! grep -q "LvglFontCjkLib/generated/${NAME_PREFIX}_${sz}\.c" "$LVL_INF"; then
      note "${NAME_PREFIX}_${sz}.c 未接进 LvglLib.inf（链接期 undefined symbol）→ 跑 scripts/gen-lvgl-sources.py --add"
    fi
    h="$(sha256sum "$f" | awk '{print $1}')"
    if [ -n "$PINS" ] && [ -f "$PINS" ] && grep -q "$h" "$PINS"; then
      info "OK    ${NAME_PREFIX}_${sz}.c  sha256=${h:0:16}…（pin 记录匹配）"
    else
      warn "DRIFT ${NAME_PREFIX}_${sz}.c sha256=${h:0:16}… 不在 pin 记录中（未登记或已漂移）"
      [ "$rc" = "0" ] && verdict=drift
      rc=6
    fi
  done

  # 反向：.inc 声明了但没有对应 .c（表引用未定义符号 → 链接失败）
  if [ -n "$inc_syms" ]; then
    while IFS= read -r sym; do
      [ -n "$sym" ] || continue
      case "$sym" in ("${NAME_PREFIX}_"*) : ;; (*) note "baked-fonts.inc 里 $sym 不符合 ${NAME_PREFIX}_<size> 命名"; continue ;; esac
      sz="${sym#"${NAME_PREFIX}_"}"
      [ -f "$OUT_DIR/${NAME_PREFIX}_${sz}.c" ] || note "baked-fonts.inc 声明 $sym 但 $OUT_DIR/${NAME_PREFIX}_${sz}.c 不存在"
    done <<EOF
$inc_syms
EOF
  fi

  if [ -n "$PINS" ] && [ ! -f "$PINS" ]; then
    warn "pin 记录不存在：$PINS（首次生成时会自动创建；现在无法判断哈希是否登记）"
    [ "$rc" = "0" ] && verdict=drift
  fi
  [ "$rc" = "0" ] || { [ "$verdict" = present-ok ] && verdict=incomplete; }
  info "BAKED=$verdict"
  [ "$verdict" = present-ok ] && info "  ① 烘焙层可用：字号 $SIZES（表体 + 聚合头 + LvglLib 接线 + pin 全部对上）"
  exit "$rc"
fi

# ---------- 输入校验 ----------
[ "$LIST_ONLY" = "1" ] && { print_plan; info ""; info "$PROG: --list-only 完成（未写任何文件）。"; exit 0; }
[ -n "$FONT" ] || die "缺 --font" 2
[ -f "$FONT" ] || die "字体文件不存在: $FONT" 4
[ -n "$FONT_SHA" ] || die "没能算出源字体 SHA256（sha256sum 不可用？）——可复现性的前提" 3
if [ -z "$PIN_MATCH" ] && [ "$ALLOW_UNPINNED" != "1" ]; then
  die "源字体未锁定：$(basename "$FONT") sha256=${FONT_SHA:0:16}…。
      三选一：① bash third_party/fonts/fetch.sh 拉取锁定字体（会写 .pin）；
              ② 把该字体的 sha256 追加进本脚本 FONT_PINS（并在报告里说明许可）；
              ③ 明确加 --allow-unpinned-font（字形与许可不再可追溯，不建议）。" 4
fi
if [ "$FORCE" != "1" ]; then
  for sz in $SIZES; do
    [ -e "$OUT_DIR/${NAME_PREFIX}_${sz}.c" ] && die "产物已存在：$OUT_DIR/${NAME_PREFIX}_${sz}.c（加 --force 覆盖）" 2
  done
fi

# ---------- 生成 ----------
mkdir -p "$OUT_DIR" || die "无法创建 $OUT_DIR" 5
INC_TMP=""   # 不再用临时片段文件：表体在结尾一次性写出
trap 'rm -f "$CP_TMP" "$RANGES_FILE"' EXIT
DECLS=""       # LV_FONT_DECLARE 行
ENTRIES=""     # 表项行

SUMMARY=""
for sz in $SIZES; do
  out_c="$OUT_DIR/${NAME_PREFIX}_${sz}.c"
  sym="${NAME_PREFIX}_${sz}"
  # 组装命令行：--font、--size、--bpp、--symbols 不用（改走 -r 码位，避免 argv 的
  # Unicode 传参在 Windows cmd/Git Bash 里被代码页改写）；-r 分块，每块 ≤ 24 区间。
  argv=( --font "$FONT" --size "$sz" --bpp "$BPP" --format lvgl
         --lv-font-name "$sym" )   # 不传 --relative-project-path：lv_font_conv 1.5.3 无此选项（实测 error: unrecognized arguments）
  if [ "$KERNING" = "none" ]; then argv+=( --no-kerning ); else argv+=( --force-fast-kern-format ); fi
  [ "$DO_COMPRESS" = "1" ] || argv+=( --no-compress --no-prefilter )
  chunk="" ; nchunk=0
  while IFS= read -r rg; do
    chunk="$chunk${chunk:+,}$rg"; nchunk=$((nchunk + 1))
    if [ "$nchunk" -ge 24 ]; then argv+=( -r "$chunk" ); chunk=""; nchunk=0; fi
  done < "$RANGES_FILE"
  [ -n "$chunk" ] && argv+=( -r "$chunk" )
  argv+=( -o "$out_c" )

  info "生成 $sym …"
  if ! $LFC "${argv[@]}"; then
    die "lv_font_conv 失败（size=$sz）。检查字体文件许可/格式、字表规模。" 5
  fi
  [ -f "$out_c" ] || die "lv_font_conv 未产出 $out_c" 5

  # 实测：glyph_bitmap 数组的字节数 + 字形描述符条数（= 字形数，含 1 个占位 0 号字形）
  read -r bmp dscs <<EOF
$(awk '
    /^static .* glyph_bitmap\[\] = \{/ { inb=1; next }
    inb && /^\};/ { inb=0; next }
    inb { b += gsub(/0x/, "0x") }
    /^static .* glyph_dsc\[\] = \{/ { ind=1; next }
    ind && /^\};/ { ind=0; next }
    ind { d += gsub(/adv_w/, "adv_w") }
    END { printf "%d %d\n", b, d }' "$out_c")
EOF
  sha="$(sha256sum "$out_c" | awk '{print $1}')"
  fsize="$(wc -c < "$out_c" | tr -d ' ')"
  info "  产物 $(basename "$out_c")：文件 $fsize B，位图 $bmp B，字形描述符 $dscs 条"
  DECLS="$DECLS$(printf 'LV_FONT_DECLARE (%s);\n' "$sym")\n"
  ENTRIES="$ENTRIES$(printf '  { %d, &%s, %d, %d },' "$sz" "$sym" "$dscs" "$bmp")\n"
  SUMMARY="$SUMMARY$(printf '%s|%s|%s|%s|%s|%s' "$sz" "$fsize" "$bmp" "$dscs" "${sha:0:64}" "$(basename "$out_c")")\n"
done

# ---------- 写 baked-fonts.inc（① 烘焙层的表体定义） ----------
# 本片段只被 CjkFont.c 经聚合头 include **一次** → gCjkBakedFonts 全镜像只有一个定义。
# 再建一个 BakedFonts.c 去 include 它 = duplicate symbol（tools/font/check.sh 有硬检查）。
{
  printf '/* 由 tools/font/gen-cjk-font.sh 生成，请勿手改（重跑脚本即可再生成）。\n'
  printf ' *\n'
  printf ' * 输入指纹（刻意**不含时间戳**：同一组输入必须逐字节相同，幂等判据见 tools/font/README.md）：\n'
  printf ' *   lv_font_conv : %s\n' "${LFC_ACTUAL:-$LFC_VERSION}"
  printf ' *   源字体 sha256: %s\n' "$FONT_SHA"
  printf ' *   码位指纹     : %s  （去重 %s 码位 / %s 个连续区间）\n' \
    "$CP_FINGERPRINT" "$GLYPH_UNIQUE" "$RANGE_COUNT"
  printf ' *   选项         : sizes=%s bpp=%s kerning=%s compress=%s ascii=%s\n' \
    "$SIZES" "$BPP" "$KERNING" "$DO_COMPRESS" "$INCLUDE_ASCII"
  printf ' *\n'
  printf ' * 被 CjkFont.c 通过 LvglFontCjkBaked.h 原样 include，include 顺序前提是：\n'
  printf ' *   <Library/LvglLib.h>（lv_font_t 与 LV_FONT_DECLARE）→ "../BakedFonts.h"（CJK_BAKED_FONT）\n'
  printf ' * 各 lv_font_cjk_<size> 的**定义**在 generated/*.c，由 scripts/gen-lvgl-sources.py --add\n'
  printf ' * 接进 LvglLib.inf；本片段只做 extern 声明 + 建表。空表 = 降级链跳过 ① 层。\n'
  printf ' */\n\n'
  printf '%b' "$DECLS"
  printf '\nCONST CJK_BAKED_FONT  gCjkBakedFonts[] = {\n'
  printf '%b' "$ENTRIES"
  printf '  { 0, NULL, 0, 0 }   /* 表尾哨兵，勿删 */\n};\n'
} > "$OUT_DIR/baked-fonts.inc" || die "写 baked-fonts.inc 失败" 5
info "已写 $OUT_DIR/baked-fonts.inc"

# ---------- 写聚合头 LvglFontCjkBaked.h（CjkFont.c __has_include 的目标） ----------
# 漏了这个文件 = 产物明明在库里但运行时看不见（静默退回 ③ simsun），
# 是"烘焙没生效"最难查的一种。头里对片段缺失的处理是**降级而不是 #error**：
# 本项目的第一原则是缺件也能起窗口，宁可少一层烘焙也不能让干净树编译失败。
{
  printf '/** @file\n'
  printf '  烘焙位图字体聚合头 —— 由 tools/font/gen-cjk-font.sh 生成，请勿手改。\n'
  printf '  指纹：码位 %s… / 源字体 %s…\n\n' "${CP_FINGERPRINT:0:16}" "${FONT_SHA:0:16}"
  printf '  CjkFont.c 用 __has_include 探测本文件：在 = ① 烘焙层在场。\n'
  printf '  本头**只能被 CjkFont.c include 一次**（baked-fonts.inc 里定义 gCjkBakedFonts[]，\n'
  printf '  第二次 include = duplicate symbol），因此禁止再建 BakedFonts.c 去 include 片段。\n'
  printf '  能 include 到本头的编译器必然支持 __has_include（CjkFont.c 的两处探测都在\n'
  printf '  defined(__has_include) 保护内），故下面直接用而不必再套一层。\n'
  printf '**/\n'
  printf '#ifndef LVGL_FONT_CJK_BAKED_H\n'
  printf '#define LVGL_FONT_CJK_BAKED_H\n\n'
  printf '#include <Library/LvglLib.h>   /* lv_font_t + LV_FONT_DECLARE */\n\n'
  printf '/* 引号形式按"本头所在目录"解析：正常生成位置是 generated/（→ ../BakedFonts.h），\n'
  printf '   若有人把头复制到库根目录（CjkFont.c 的第一个探测点），走后面的直接分支。 */\n'
  printf '#if __has_include("../BakedFonts.h")\n'
  printf '# include "../BakedFonts.h"\n'
  printf '#else\n'
  printf '# include "BakedFonts.h"\n'
  printf '#endif\n\n'
  printf '#if __has_include("baked-fonts.inc")\n'
  printf '# include "baked-fonts.inc"\n'
  printf '#elif __has_include("generated/baked-fonts.inc")\n'
  printf '# include "generated/baked-fonts.inc"\n'
  printf '#else\n'
  printf '/* 本分支刻意不用 #warning：构建机跑 -Wall -Werror（见 docs/build-recipe.md\n'
  printf '   的"词法类编译阻塞"一节），一条 #warning 就把"缺烘焙片段"从可降级变成\n'
  printf '   编译失败，而本分支存在的意义正是**照常编译、① 层按空表降级**。\n'
  printf '   缺件提示是工具的职责：bash tools/font/gen-cjk-font.sh --check-only\n'
  printf '   会打印 BAKED=incomplete 并逐条说明缺哪一处（表体/聚合头/接线/pin）。 */\n'
  printf 'CONST CJK_BAKED_FONT  gCjkBakedFonts[] = {\n'
  printf '  { 0, NULL, 0, 0 }\n'
  printf '};\n'
  printf '#endif\n\n'
  printf '#endif /* LVGL_FONT_CJK_BAKED_H */\n'
} > "$OUT_DIR/LvglFontCjkBaked.h" || die "写 LvglFontCjkBaked.h 失败" 5
info "已写 $OUT_DIR/LvglFontCjkBaked.h"

# ---------- 更新 pin 记录（时间戳只进文档，不进产物） ----------
BLOCK="$(mktemp 2>/dev/null)" || die "mktemp 失败" 5
{
  printf '%s\n' "$PINS_BEGIN"
  printf '自动生成于 %s（`bash tools/font/gen-cjk-font.sh`，勿手改本块）\n\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ')"
  printf -- '- 生成器：lv_font_conv %s（实际 %s，锁定 %s；`%s`）\n' \
    "$LFC_VERSION" "${LFC_ACTUAL:-未取到}" "$LFC_VERSION" "$LFC"
  printf -- '- 源字体：`%s`（SHA256 `%s`）锁定条目：`%s`\n' \
    "$FONT" "$FONT_SHA" "${PIN_MATCH:-—（--allow-unpinned-font 放行）}"
  printf -- '- 字表：%s（去重 %s 码位 / %s 区间）\n' "$(IFS=','; printf '%s' "${CHARSETS[*]}")" "$GLYPH_UNIQUE" "$RANGE_COUNT"
  printf -- '- 码位指纹：`%s`（重跑得到不同指纹 = 字表或 ASCII/区间选项变了）\n' "$CP_FINGERPRINT"
  printf -- '- 选项：sizes=%s bpp=%s kerning=%s compress=%s ascii=%s\n' "$SIZES" "$BPP" "$KERNING" \
    "$([ "$DO_COMPRESS" = 1 ] && echo yes || echo no)" "$([ "$INCLUDE_ASCII" = 1 ] && echo yes || echo no)"
  echo
  printf '| 字号 | 生成 .c 字节 | glyph_bitmap 字节 | 字形数 | 实测 B/字 | SHA256 |\n'
  printf '|---|---|---|---|---|---|\n'
  printf '%b' "$SUMMARY" | while IFS='|' read -r sz fsize bmp dscs sha base; do
    [ -n "$sz" ] || continue
    awk -v sz="$sz" -v f="$fsize" -v b="$bmp" -v d="$dscs" -v s="$sha" -v n="$base" 'BEGIN{
      printf "| %s | %s | %s | %s | %.1f | `%s` (%s) |\n", sz, f, b, d, (d>0?b/d:0), substr(s,1,64), n }'
  done
  echo
  printf -- '- 接线（**每次**重跑 gen-lvgl-sources.py 都要带上，否则 LvglLib.inf 静默掉源）：\n\n'
  printf '  ```\n'
  printf '  python3 scripts/gen-lvgl-sources.py%s\n' "$ADD_HINT"
  printf '  ```\n'
  printf '%s\n' "$PINS_END"
} > "$BLOCK" || die "写 pin 片段失败" 5

if [ -n "$PINS" ] && [ -f "$PINS" ]; then
  if grep -qF "$PINS_BEGIN" "$PINS"; then
    # 就地替换必须"先写临时文件、确认 awk 成功、再 mv"。直接 `awk ... > "$PINS"`
    # 或 mv 前不判返回值都不行：awk 中途失败会把 pin 记录截成半份，而那份记录是
    # "字形可复现 + 产物是否漂移"的唯一凭据，丢了 --check-only 就只会一律报 DRIFT。
    # mktemp 模板落在 $PINS 同目录：跨文件系统的 mv 不是原子替换。
    NEW="$(mktemp "${PINS}.XXXXXX")" || die "mktemp 失败（不敢改写 $PINS）" 5
    if awk -v b="$PINS_BEGIN" -v e="$PINS_END" -v blk="$BLOCK" '
      index($0, b) { keep=0; while ((getline l < blk) > 0) print l; close(blk); skip=1; next }
      index($0, e) { skip=0; next }
      !skip { print }' "$PINS" > "$NEW"; then
      mv "$NEW" "$PINS" || { rm -f "$NEW"; die "pin 记录替换失败：$PINS 未被改动" 5; }
    else
      rm -f "$NEW"
      die "改写 pin 记录失败，$PINS 保持原样未动" 5
    fi
  else
    printf '\n' >> "$PINS"
    cat "$BLOCK" >> "$PINS"
  fi
  info "已更新 pin：$PINS"
else
  # docs/ 下的文件归文档侧建立，脚本不代创建（--no-pins 时更不该碰仓库文档）。
  info "未写 pin 记录（$PINS 不存在或 --no-pins）。把下面整块粘进 docs/pins/S22-cjkfont.md："
  cat "$BLOCK"
fi
rm -f "$BLOCK"

info ""
info "完成。产物在 $OUT_DIR："
info "  ${NAME_PREFIX}_<size>.c × $(printf '%s\n' $SIZES | wc -l | tr -d ' ')、baked-fonts.inc、LvglFontCjkBaked.h"
info ""
info "下一步 1/3 —— 把烘焙 .c 接进 LvglLib（**这一步不做就是链接期 undefined symbol**）："
info "  python3 scripts/gen-lvgl-sources.py$ADD_HINT"
info "  注意：--add 不持久。以后任何一次重跑 gen-lvgl-sources.py 都必须带上同样这串"
info "        --add（建议把它抄进 docs/pins/S22-cjkfont.md，脚本已写入）；"
info "        校验：bash tools/font/gen-cjk-font.sh --check-only → 期望 BAKED=present-ok"
info "下一步 2/3 —— 静态门（无 node 也能跑）：bash tools/font/check.sh"
info "下一步 3/3 —— 编译与肉眼验收（见 docs/font-cjk-budget.md §7）："
info "  bash scripts/build-one.sh EasyEfiPkg/Library/LvglFontCjkLib/LvglFontCjkLib.inf AARCH64"
info "  集成镜像后 QEMU 看界面中文是否缺字；字体链路信息见 'EasyEFI → 关于/诊断' 页"
info "  （Status.ActiveSource 应为 baked，BakedSizes 应列出 $SIZES）"
exit 0

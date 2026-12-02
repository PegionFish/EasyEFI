#!/usr/bin/env bash
# gen-cjk-font.sh —— 用 lv_font_conv 烘焙 EasyEFI 中文位图字体（S22 中文字体管线，路线 A）
#
# 产出去向：
#   EasyEfiPkg/Library/LvglFontCjkLib/generated/lv_font_cjk_<size>.c   每字号一份
#   EasyEfiPkg/Library/LvglFontCjkLib/generated/baked-fonts.inc        BakedFonts.c 的 include 片段
#   docs/pins/S22-cjkfont.md                                           产物 SHA256 + 实测体积（标记块内自动更新）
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
#   # 1) 先看会生成什么、环境缺什么（不写任何文件，安全）
#   bash tools/font/gen-cjk-font.sh --list-only \
#        --font /d/EasyEFI/third_party/fonts/NotoSansSC-Regular.otf --sizes "16 24"
#
#   # 2) 真正生成（有 node 之后）
#   bash tools/font/gen-cjk-font.sh \
#        --font ~/Downloads/NotoSansSC-Regular.otf --sizes "16 24" \
#        --charset tools/font/charset/common-3500.txt --charset tools/font/charset/punct-cjk.txt
#
#   # 3) 只校验已有产物与 pins 记录是否一致（服务器/QEMU 前跑）
#   bash tools/font/gen-cjk-font.sh --check-only
#
# 退出码：0 成功/纯查询 / 2 参数错误 / 3 环境缺依赖（node/lv_font_conv/gawk/iconv）
#         4 输入缺失（字体文件或字表）/ 5 生成失败 / 6 校验失败
set -u -o pipefail

PROG="gen-cjk-font.sh"
VERSION="1.0"
LFC_VERSION="1.5.3"

# ---------- 默认值（与 docs/font-cjk-budget.md §4 推荐组合一致） ----------
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
FONT=""
SIZES="16 24"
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
  --check-only           只校验 out-dir 里的产物存在且与 pin 记录一致（不跑 lv_font_conv）
  --force                允许覆盖已存在的产物（默认覆盖前提示并需 --force）
  -h, --help             本帮助
  -v, --version          版本

诚实性约束:
  - 环境缺 node/lv_font_conv 时本脚本**必定失败退出（3）**，不会写出占位 .c，
    也不会写 pin 记录 —— 避免"字体已生成"这类无法验证的假状态进入文档。
  - --list-only 里的体积数字是**公式估算**（docs/font-cjk-budget.md §2.1），
    生成完成后 pin 表里的数字才是实测（来自生成 .c 的 glyph_bitmap 字节计数）。
EOF
}

die()  { printf '%s: 错误: %s\n' "$PROG" "$*" >&2; exit "${2:-2}"; }
warn() { printf '%s: 警告: %s\n' "$PROG" "$*" >&2; }
info() { printf '%s\n' "$*" >&2; }

# ---------- 参数 ----------
while [ $# -gt 0 ]; do
  case "$1" in
    --font)        [ $# -ge 2 ] || die "--font 需要参数"; FONT="$2"; shift 2 ;;
    --sizes)       [ $# -ge 2 ] || die "--sizes 需要参数"; SIZES="$2"; shift 2 ;;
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
    -h|--help)     usage; exit 0 ;;
    -v|--version)  printf '%s %s (lv_font_conv %s)\n' "$PROG" "$VERSION" "$LFC_VERSION"; exit 0 ;;
    --*)           die "未知选项: $1" ;;
    *)             die "多余参数: $1" ;;
  esac
done

case "$BPP" in (1|2|4|8) : ;; *) die "--bpp 只能是 1/2/4/8" ;; esac
case "$KERNING" in (none|normal) : ;; *) die "--kerning 只能是 none|normal" ;; esac
for s in $SIZES; do case "$s" in (''|*[!0-9]*) die "--sizes 只接受正整数（得到: '$s'）" ;; esac; done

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
LFC=""
if [ "$CHECK_ONLY" != "1" ]; then
  if ! LFC="$(resolve_lfc)"; then
    ENV_OK=0
    ENV_MISSING="$ENV_MISSING  - 缺 lv_font_conv（Node 程序）：本机无 node/npx，也无全局 lv_font_conv
    解决（任选其一，均需在能联网的机器上）：
      npm i -g lv_font_conv@$LFC_VERSION        # 推荐：一次装好，离线可复用
      npx -y lv_font_conv@$LFC_VERSION --version # 免安装（每次联网）
      # Windows 侧需先设代理：export https_proxy=http://127.0.0.1:10808
    或在已有 node 的机器生成后，把 generated/*.c + baked-fonts.inc 拷进本仓库并提交。"
  fi
fi

# ---------- 字表 → 码位 ----------
CP_TMP="$(mktemp 2>/dev/null)" || die "mktemp 失败"
RANGES_FILE="$(mktemp 2>/dev/null)" || die "mktemp 失败"
trap 'rm -f "$CP_TMP" "$RANGES_FILE"' EXIT
: > "$CP_TMP"

charset_to_cp() {  # 文件 → 每行一个十进制码位（'#' 注释行剔除）
  local f="$1"
  if ! iconv -f UTF-8 -t UTF-8 "$f" >/dev/null 2>&1; then
    die "字表不是合法 UTF-8: $f（lv_font_conv 只吃 UTF-8；请 iconv 转换后重试）" 4
  fi
  grep -v '^[[:space:]]*#' "$f" \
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
  info "  字表     : ${#CHARSETS[@]} 个文件，去重后 $GLYPH_UNIQUE 码位（$RANGE_COUNT 个连续区间）"
  info "  位深/字距: bpp=$BPP kerning=$KERNING compress=$([ "$DO_COMPRESS" = 1 ] && echo on || echo off)"
  info "  输出目录 : $OUT_DIR"
  info "  符号命名 : ${NAME_PREFIX}_<size>   文件 ${NAME_PREFIX}_<size>.c"
  info "  lv_font_conv: ${LFC:-<不可用>}"
  if [ "$ENV_OK" != "1" ]; then
    printf '%b' "$ENV_MISSING" >&2
  fi
  info ""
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
  print_plan
  if [ "$LIST_ONLY" = "1" ]; then
    info ""
    info "$PROG: --list-only 完成（未写任何文件）。环境不齐，见上面缺失项。"
    exit 0
  fi
  die "环境缺少依赖，拒绝生成（绝不写占位产物）。详见上面的缺失项与安装指引。" 3
fi

# ---------- --check-only：只核对已有产物 ----------
if [ "$CHECK_ONLY" = "1" ]; then
  rc=0
  for sz in $SIZES; do
    f="$OUT_DIR/${NAME_PREFIX}_${sz}.c"
    if [ ! -f "$f" ]; then warn "产物缺失: $f"; rc=6; continue; fi
    h="$(sha256sum "$f" | awk '{print $1}')"
    if [ -n "$PINS" ] && [ -f "$PINS" ] && grep -q "$h" "$PINS"; then
      info "OK   $(basename "$f")  sha256=${h:0:16}…（pin 记录匹配）"
    else
      warn "$(basename "$f") sha256=${h:0:16}… 未在 pin 记录中（产物未登记或已漂移）"
      rc=6
    fi
  done
  if [ ! -f "$OUT_DIR/baked-fonts.inc" ]; then warn "缺 $OUT_DIR/baked-fonts.inc（BakedFonts.c 需要）"; rc=6; fi
  exit "$rc"
fi

# ---------- 输入校验 ----------
[ "$LIST_ONLY" = "1" ] && { print_plan; info ""; info "$PROG: --list-only 完成（未写任何文件）。"; exit 0; }
[ -n "$FONT" ] || die "缺 --font" 2
[ -f "$FONT" ] || die "字体文件不存在: $FONT" 4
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
         --lv-font-name "$sym" --relative-project-path "$REPO_ROOT" )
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

# ---------- 写 baked-fonts.inc（BakedFonts.c 的数据表定义） ----------
{
  printf '/* 由 tools/font/gen-cjk-font.sh 生成，请勿手改（重跑脚本即可再生成）。\n'
  printf ' * lv_font_conv %s | 字表 %s 码位 | bpp %s | 生成于 %s\n' \
    "$LFC_VERSION" "$GLYPH_UNIQUE" "$BPP" "$(date -u '+%Y-%m-%dT%H:%M:%SZ')"
  printf ' *\n'
  printf ' * 本片段被 BakedFonts.c 原样 include，前提是它已 include 顺序：\n'
  printf ' *   <Library/LvglLib.h>（提供 lv_font_t 与 LV_FONT_DECLARE）→ "BakedFonts.h"（提供 CJK_BAKED_FONT）\n'
  printf ' * 空表 = 降级链跳过烘焙层（见 docs/font-cjk-budget.md §5）。\n'
  printf ' */\n\n'
  printf '%b' "$DECLS"
  printf '\nCONST CJK_BAKED_FONT  gCjkBakedFonts[] = {\n'
  printf '%b' "$ENTRIES"
  printf '  { 0, NULL, 0, 0 }   /* 表尾哨兵，勿删 */\n};\n'
} > "$OUT_DIR/baked-fonts.inc" || die "写 baked-fonts.inc 失败" 5
info "已写 $OUT_DIR/baked-fonts.inc"

# ---------- 更新 pin 记录 ----------
if [ -n "$PINS" ] && [ -f "$PINS" ]; then
  BLOCK="$(mktemp 2>/dev/null)"
  {
    printf '%s\n' "$PINS_BEGIN"
    printf '自动生成于 %s（`bash tools/font/gen-cjk-font.sh`，勿手改本块）\n\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ')"
    printf -- '- 生成器：lv_font_conv %s（`%s`）\n' "$LFC_VERSION" "$LFC"
    printf -- '- 源字体：`%s`（SHA256 `%s`）\n' "$FONT" "$(sha256sum "$FONT" | awk '{print $1}')"
    printf -- '- 字表：%s（去重 %s 码位 / %s 区间）\n' "$(IFS=','; printf '%s' "${CHARSETS[*]}")" "$GLYPH_UNIQUE" "$RANGE_COUNT"
    printf -- '- 选项：bpp=%s kerning=%s compress=%s ascii=%s\n' "$BPP" "$KERNING" \
      "$([ "$DO_COMPRESS" = 1 ] && echo yes || echo no)" "$([ "$INCLUDE_ASCII" = 1 ] && echo yes || echo no)"
    echo
    printf '| 字号 | 生成 .c 字节 | glyph_bitmap 字节 | 字形数 | 实测 B/字 | SHA256 |\n'
    printf '|---|---|---|---|---|---|\n'
    printf '%b' "$SUMMARY" | while IFS='|' read -r sz fsize bmp dscs sha base; do
      [ -n "$sz" ] || continue
      awk -v sz="$sz" -v f="$fsize" -v b="$bmp" -v d="$dscs" -v s="$sha" -v n="$base" 'BEGIN{
        printf "| %s | %s | %s | %s | %.1f | `%s` (%s) |\n", sz, f, b, d, (d>0?b/d:0), substr(s,1,64), n }'
    done
    printf '%s\n' "$PINS_END"
  } > "$BLOCK"
  if grep -qF "$PINS_BEGIN" "$PINS"; then
    NEW="$(mktemp)"
    awk -v b="$PINS_BEGIN" -v e="$PINS_END" -v blk="$BLOCK" '
      index($0, b) { keep=0; while ((getline l < blk) > 0) print l; close(blk); skip=1; next }
      index($0, e) { skip=0; next }
      !skip { print }' "$PINS" > "$NEW"
    mv "$NEW" "$PINS"
  else
    printf '\n' >> "$PINS"
    cat "$BLOCK" >> "$PINS"
  fi
  rm -f "$BLOCK"
  info "已更新 pin：$PINS"
else
  info "未写 pin 记录（$PINS 不存在或 --no-pins）。手动记录请粘贴下面的表："
  printf '%b' "$SUMMARY" >&2
fi

info ""
info "完成。下一步（服务器/QEMU 侧，见 docs/font-cjk-budget.md §7 验证清单）："
info "  1) bash scripts/build-one.sh EasyEfiPkg/Library/LvglFontCjkLib/LvglFontCjkLib.inf AARCH64"
info "  2) 集成镜像后 QEMU 看界面中文是否缺字（字体信息见 'EasyEFI → 关于'）"
exit 0

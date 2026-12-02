#!/usr/bin/env bash
# make-charset.sh —— 从 UTF-8 语料自动提取去重字表（S22 中文字体管线；纯 shell，
# 不需要 node / python / perl，只用 bash + coreutils + iconv）。
#
# 为什么需要它（docs/font-cjk-budget.md §2.3）：
#   烘焙字体的体积正比于**字形数**。"3500 常用字"是保守上界；EasyEFI 图形界面
#   真实用到的汉字远少于此（菜单/按钮/提示语），而且**可以从源码里精确提取**。
#   本脚本就是这个精确提取器：扫源码/文案里的 UTF-8 字面量 → 去重 → 按频次排序
#   → 产出字表。它产出的数字是可复现的（同输入同输出），因此可以在 pins 里记录
#   SHA256；而"默写常用字"做不到这一点。
#
# 典型用法：
#   # 1) 提取三应用 + TuiWidget 文案里出现过的全部汉字（UI 实测字表）
#   bash tools/font/make-charset.sh \
#        EasyEfiPkg/Application EasyEfiPkg/Library --cjk-only \
#        --out tools/font/charset/ui-observed.txt \
#        --out-hex tools/font/charset/ui-observed.hex.txt --report
#
#   # 2) 与权威字表种子取并集，交给 gen-cjk-font.sh（字表→-r 码位由 gen 脚本压缩）
#   bash tools/font/make-charset.sh --merge tools/font/charset/common-3500.txt \
#        some-corpus.txt --out /tmp/full.txt
#
# 输入语义（重要）：
#   - 位置参数是**文件或目录**。目录按 --include 的 glob 递归取文本文件。
#   - 语料文件里的 `#` 注释行默认**不**剔除（C 源码的 `#include`、`#define` 是
#     有效文本，剔除反而漏字）；`--merge` 进来的字表文件默认剔除 `#` 注释行。
#   - 非 UTF-8 文件（GBK/二进制）先被 iconv 校验拦下并 WARN 跳过，不静默吞掉。
#
# 退出码：0 成功 / 2 参数错误 / 3 环境缺依赖 / 4 无输入 / 5 输出已存在（未 --overwrite）
set -u -o pipefail

PROG="make-charset.sh"
VERSION="1.0"

OUT=""
OUT_HEX=""
MERGE_LIST=()
INPUTS=()
INCLUDES=("*.c" "*.h" "*.json" "*.nsh" "*.md" "*.txt")
CJK_ONLY=0
DROP_ASCII=0
STRIP_CTRL=1
LIMIT=0
REPORT=0
OVERWRITE=0
STRINGS=0
RANGES_KEEP=()
RANGES_DROP=()

usage() {
  cat <<EOF
$PROG $VERSION —— 从 UTF-8 语料提取去重字表（bash + coreutils + iconv）

用法: $PROG [选项] <文件或目录>...

输出:
  --out FILE            字符表（UTF-8，每行一字，按码位升序）
  --out-hex FILE        十六进制码位表（每行 'U+XXXX'，升序；gen-cjk-font.sh 可直接吃）
                        两者都不给时，字符表打到 stdout
  --overwrite           允许覆盖已存在的 --out/--out-hex（默认拒绝，防误覆盖字表）

输入裁剪:
  --include GLOB        目录递归时匹配的文件名模式（可重复；默认 .c/.h/.json/.nsh/.md/.txt）
  --strings             只取双引号字符串字面量内容（C 源码必用！否则注释里的汉字全被算进
                        字表：本仓库实测 954 字含注释，--strings 后才是界面真实用字）。
                        简化实现：不处理 \\" 转义、不合并相邻字符串拼接（够用，偏保守）
  --merge FILE          并入既有字表文件（可重复；该文件里的 '#' 注释行会被剔除）
  --cjk-only            仅保留 U+4E00-U+9FFF（CJK 统一表意文字基本区）
  --keep R1,R2          仅保留这些区间（如 0x3000-0x303F,0xFF00-0xFF5E；可重复）
  --drop R1,R2          剔除这些区间（可重复）
  --drop-ascii          剔除 U+0020-U+007E（gen-cjk-font.sh 总会自动附加 ASCII，写进字表是浪费）
  --keep-ctrl           保留控制字符（默认剔除 U+0000-U+001F 与 U+007F-U+009F）
  --limit N             按出现频次降序取前 N 个（并列时码位小者优先），再按码位升序输出

诊断:
  --report              统计写 stderr：总码位数、分区计数、 astral 计数、Top20 高频字
  -h, --help            本帮助
  -v, --version         版本

诚实性约束:
  本脚本只报告**它实际扫到的字符**。它不会为了凑数补字，也无法验证字表是否是
  某权威字表的前 N 字——那种断言必须由人工在用 --merge 并入时注明出处。
EOF
}

die() { printf '%s: 错误: %s\n' "$PROG" "$*" >&2; exit "${2:-2}"; }
warn() { printf '%s: 警告: %s\n' "$PROG" "$*" >&2; }

# ---------- 参数解析 ----------
while [ $# -gt 0 ]; do
  case "$1" in
    --out)        [ $# -ge 2 ] || die "--out 需要参数"; OUT="$2"; shift 2 ;;
    --out-hex)    [ $# -ge 2 ] || die "--out-hex 需要参数"; OUT_HEX="$2"; shift 2 ;;
    --merge)      [ $# -ge 2 ] || die "--merge 需要参数"; MERGE_LIST+=("$2"); shift 2 ;;
    --include)    [ $# -ge 2 ] || die "--include 需要参数"
                  if [ ${#INCLUDES[@]} -eq 6 ]; then INCLUDES=(); fi   # 首次显式指定即替换默认集
                  INCLUDES+=("$2"); shift 2 ;;
    --strings)    STRINGS=1; shift ;;
    --cjk-only)   CJK_ONLY=1; shift ;;
    --keep)       [ $# -ge 2 ] || die "--keep 需要参数"; RANGES_KEEP+=("$2"); shift 2 ;;
    --drop)       [ $# -ge 2 ] || die "--drop 需要参数"; RANGES_DROP+=("$2"); shift 2 ;;
    --drop-ascii) DROP_ASCII=1; shift ;;
    --keep-ctrl)  STRIP_CTRL=0; shift ;;
    --limit)      [ $# -ge 2 ] || die "--limit 需要参数"
                  case "$2" in (*[!0-9]*|'') die "--limit 需为正整数" ;; esac
                  LIMIT="$2"; shift 2 ;;
    --overwrite)  OVERWRITE=1; shift ;;
    --report)     REPORT=1; shift ;;
    -h|--help)    usage; exit 0 ;;
    -v|--version) printf '%s %s\n' "$PROG" "$VERSION"; exit 0 ;;
    --*)          die "未知选项: $1（--help 看用法）" ;;
    *)            INPUTS+=("$1"); shift ;;
  esac
done

# ---------- 依赖自检（宁可现在失败，也不要产出半截字表） ----------
for t in iconv od sort uniq awk tr find; do
  command -v "$t" >/dev/null 2>&1 || { warn "缺少工具 '$t'"; exit 3; }
done

TMPD="$(mktemp -d 2>/dev/null)" || { warn "mktemp 失败"; exit 3; }
cleanup() { rm -rf "$TMPD"; }
trap cleanup EXIT

# ---------- 收集输入文件 ----------
FILELIST="$TMPD/files"
: > "$FILELIST"
for it in "${INPUTS[@]:-}"; do
  [ -n "$it" ] || continue
  if [ -d "$it" ]; then
    args=( "$it" -type f '(' )
    for i in "${!INCLUDES[@]}"; do
      [ "$i" -gt 0 ] && args+=( -o )
      args+=( -name "${INCLUDES[$i]}" )
    done
    args+=( ')' -print )
    find "${args[@]}" >> "$FILELIST" || true
  elif [ -f "$it" ]; then
    printf '%s\n' "$it" >> "$FILELIST"
  else
    warn "跳过不存在的路径: $it"
  fi
done

# --merge 的字表单独走一条管线（剔除 '#' 注释行）
MERGELIST="$TMPD/merges"
: > "$MERGELIST"
for m in "${MERGE_LIST[@]:-}"; do
  [ -n "$m" ] || continue
  if [ -f "$m" ]; then printf '%s\n' "$m" >> "$MERGELIST"
  else warn "跳过不存在的 --merge 文件: $m"; fi
done

if [ ! -s "$FILELIST" ] && [ ! -s "$MERGELIST" ]; then
  usage >&2
  die "没有可用输入（目录里没有匹配 --include 的文件？）" 4
fi

# ---------- UTF-8 → 码位流（每行一个十进制码位） ----------
# 校验 → 转 UCS-4LE → od 出 32bit 十六进制 → 十进制。
# 依赖小端宿主（x86_64 / aarch64 皆小端）：od -tx4 按宿主字节序解释 UCS-4LE。
CPRAW="$TMPD/cp.raw"
: > "$CPRAW"

# 取双引号字面量内容（--strings 模式）。保守实现：跳过转义引号会导致漏字
# （本仓库字符串里无 \"），但绝不会多塞注释字符 —— 宁可少而准。
extract_strings() {
  awk '{
    line = $0
    while (match(line, /"[^"]*"/)) {
      print substr(line, RSTART + 1, RLENGTH - 2)
      line = substr(line, RSTART + RLENGTH)
    }
  }'
}

stream_cp() {  # $1=文件 $2=是否剔除 '#' 注释行(1/0)
  local f="$1" strip="$2"
  if ! iconv -f UTF-8 -t UTF-8 "$f" >/dev/null 2>&1; then
    warn "非 UTF-8，跳过: $f"
    return 0
  fi
  if [ "$STRINGS" = "1" ]; then
    extract_strings < "$f" | iconv -f UTF-8 -t UCS-4LE -c
  elif [ "$strip" = "1" ]; then
    grep -v '^[[:space:]]*#' "$f" 2>/dev/null | iconv -f UTF-8 -t UCS-4LE -c
  else
    iconv -f UTF-8 -t UCS-4LE -c < "$f"
  fi | od -An -v -tx4 | tr -s ' \n' '\n\n' | sed '/^$/d' \
     | awk '{ printf "%d\n", strtonum("0x" $1) }'
}

while IFS= read -r f; do
  [ -n "$f" ] || continue
  stream_cp "$f" 0 >> "$CPRAW"
done < "$FILELIST"
while IFS= read -r f; do
  [ -n "$f" ] || continue
  stream_cp "$f" 1 >> "$CPRAW"
done < "$MERGELIST"

CPFREQ="$TMPD/cp.freq"        # "频次 码位"
awk '{ c[$1]++ } END { for (k in c) printf "%d %d\n", c[k], k }' "$CPRAW" > "$CPFREQ"
[ -s "$CPFREQ" ] || die "输入里没有可解析的 UTF-8 字符" 4

# ---------- 区间过滤 ----------
KEEPSTR=""; DROPSTR=""
join() { local s="" a; for a in "$@"; do [ -n "$a" ] && s="$s${s:+,}$a"; done; printf '%s' "$s"; }
KEEPSTR="$(join "${RANGES_KEEP[@]:-}")"
DROPSTR="$(join "${RANGES_DROP[@]:-}")"
[ "$DROP_ASCII" = "1" ] && DROPSTR="$DROPSTR${DROPSTR:+,}0x20-0x7e"
[ "$STRIP_CTRL" = "1" ] && DROPSTR="$DROPSTR${DROPSTR:+,}0x0-0x1f,0x7f-0x9f"
[ "$CJK_ONLY" = "1" ] && KEEPSTR="$KEEPSTR${KEEPSTR:+,}0x4e00-0x9fff"

FILTERED="$TMPD/cp.filtered"
awk -v keep="$KEEPSTR" -v drop="$DROPSTR" '
function parse(r, arr,   n, i, p, a, b) {
  n = split(r, p, ","); delete arr; 
  for (i = 1; i <= n; i++) {
    if (p[i] == "") continue
    if (index(p[i], "-")) { split(p[i], q, "-"); a = strtonum(q[1]); b = strtonum(q[2]) }
    else { a = strtonum(p[i]); b = a }
    arr[int(a) " " int(b)] = 1
  }
}
function hit(cp, arr,   k, a, b) {
  for (k in arr) { split(k, ab, " "); if (cp >= ab[1] && cp <= ab[2]) return 1 }
  return 0
}
BEGIN { parse(keep, K); parse(drop, D); hask = (keep != ""); }
{ cp = $2; if (hask && !hit(cp, K)) next; if (hit(cp, D)) next; printf "%d %d\n", $1, cp }
' "$CPFREQ" > "$FILTERED"
[ -s "$FILTERED" ] || die "过滤后字表为空（检查 --keep/--drop/--cjk-only）" 4

# ---------- 排序 / 截断 ----------
ORDERED="$TMPD/cp.ordered"
if [ "$LIMIT" -gt 0 ]; then
  sort -k1,1nr -k2,2n "$FILTERED" | head -n "$LIMIT" | sort -k2,2n > "$ORDERED"
else
  sort -k2,2n "$FILTERED" > "$ORDERED"
fi

# ---------- 输出 ----------
emit_chars() {  # 码位 → UTF-8 字符（每行一字）。>U+FFFF 用 bash printf \u 不行，
                # 这里用 gawk 手写 UTF-8 编码（LC_ALL=C 下 %c 输出单字节），全码位安全。
  LC_ALL=C awk '{
    cp = $2
    if (cp < 0x80)            printf "%c", cp
    else if (cp < 0x800)      { printf "%c%c", 0xC0 + int(cp/0x40), 0x80 + (cp % 0x40) }
    else if (cp < 0x10000)    { printf "%c%c%c", 0xE0 + int(cp/0x1000), 0x80 + int(cp/0x40) % 0x40, 0x80 + (cp % 0x40) }
    else                      { printf "%c%c%c%c", 0xF0 + int(cp/0x40000), 0x80 + int(cp/0x1000) % 0x40, 0x80 + int(cp/0x40) % 0x40, 0x80 + (cp % 0x40) }
    printf "\n"
  }' "$ORDERED"
}
emit_hex() {
  awk '{ printf "U+%04X\n", $2 }' "$ORDERED"
}

if [ -n "$OUT" ]; then
  [ -e "$OUT" ] && [ "$OVERWRITE" != "1" ] && die "$OUT 已存在（用 --overwrite 覆盖）" 5
  mkdir -p "$(dirname "$OUT")" 2>/dev/null || true
  emit_chars > "$OUT"
fi
if [ -n "$OUT_HEX" ]; then
  [ -e "$OUT_HEX" ] && [ "$OVERWRITE" != "1" ] && die "$OUT_HEX 已存在（用 --overwrite 覆盖）" 5
  mkdir -p "$(dirname "$OUT_HEX")" 2>/dev/null || true
  emit_hex > "$OUT_HEX"
fi
if [ -z "$OUT" ] && [ -z "$OUT_HEX" ]; then
  emit_chars
fi

# ---------- 报告（只报事实，不报"权威"） ----------
if [ "$REPORT" = "1" ]; then
  {
    printf '%s: 输入文件 %d 个（+字表 %d 个）\n' "$PROG" "$(wc -l < "$FILELIST" | tr -d ' ')" "$(wc -l < "$MERGELIST" | tr -d ' ')"
    awk '
      { n++; cp = $2
        if (cp >= 0x4E00 && cp <= 0x9FFF) cjk++
        else if (cp >= 0x3000 && cp <= 0x303F) cjkp++
        else if (cp >= 0xFF00 && cp <= 0xFFEF) fw++
        else if (cp >= 0x20 && cp <= 0x7E) ascii++
        else if (cp > 0xFFFF) astral++
        else other++
        if (cp > max) max = cp }
      END { printf "  码位数=%d  ASCII=%d  CJK基本区=%d  CJK标点=%d  全角=%d  astral=%d  其他=%d  最大码位=U+%04X\n",
            n, ascii, cjk, cjkp, fw, astral, other, max }' "$ORDERED"
    printf '  Top20 高频: '
    sort -k1,1nr -k2,2n "$ORDERED" | head -20 | LC_ALL=C awk '
      function u8(cp) {
        if (cp < 0x80) return sprintf("%c", cp)
        if (cp < 0x800) return sprintf("%c%c", 0xC0+int(cp/0x40), 0x80+cp%0x40)
        return sprintf("%c%c%c", 0xE0+int(cp/0x1000), 0x80+int(cp/0x40)%0x40, 0x80+cp%0x40)
      }
      { printf "%s(%d) ", u8($2), $1 } END { printf "\n" }'
    printf '  提示: 频次来自本次扫描的语料，只代表"这些文件里谁出现得多"。\n'
  } >&2
fi

if [ -n "$OUT" ]; then
  printf '%s: 已写出 %s（%d 字，SHA256=%s）\n' "$PROG" "$OUT" \
    "$(wc -l < "$OUT" | tr -d ' ')" "$(sha256sum "$OUT" | awk '{print substr($1,1,16)}')…" >&2
fi
exit 0

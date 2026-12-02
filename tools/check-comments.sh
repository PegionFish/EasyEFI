#!/bin/bash
# 扫描 C/汇编源文件（.c/.h/.S，后者会被 PP 预处理，同样吃这套词法规则）里的"注释词法"缺陷
# （EDK2 构建机 -Wall -Werror 下这三类都是硬错误）：
#   NESTED /*      块注释里又出现 /*            → error: '/*' within block comment [-Werror,-Wcomment]
#   UNMATCHED */   块注释被提前闭合，剩下的注释文字变成代码 → 后面的 #define/声明失效
#   QUOTE-CLOSED   块注释在引号内的 */ 处结束（C 的词法不看引号）→ 同 UNMATCHED，最难人肉发现
#                  实证：EasyEfiPkg/Library/LvglLib/lv_conf.h:21 旧写法在注释里写了星号斜杠，
#                  服务器报 lv_conf.h:21:72: error: missing terminating " character [-Werror]；
#                  以及 Contract/LvglInput.h:18、LvglPort.h:16、GuiMini.c:724（已修，见 8a5ab1a）
#
# 用法：
#   bash tools/check-comments.sh                  # 默认扫 EasyEfiPkg 与 boot
#   bash tools/check-comments.sh <文件或目录>...   # 指定范围；目录展开为 .c/.h/.S
# 退出码：0 = 干净；1 = 有发现（可直接当门禁）；2 = 参数错。
#
# 已知局限（过了不等于能编）：
#   1) 状态按行推进，不跨行延续字符串字面量（C 本身也不允许跨行），
#      但宏续行 `\` 会让字符串状态在本行末保留；
#   2) 只报词法事实，看不见"注释提前结束后漏出来的那行代码"是否语义合法；
#      被合并到同一行的声明（DisplayGop.c:159 那种）需人工看；
#   3) 不解析预处理条件，`#if 0` 里的缺陷同样会报（这是好事：换配置就可能真编到）。
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TARGETS=("$@")
if [ "${#TARGETS[@]}" -eq 0 ]; then TARGETS=("$ROOT/EasyEfiPkg" "$ROOT/boot"); fi

FILES=()
SKIPPED=0
for t in "${TARGETS[@]}"; do
  if [ -d "$t" ]; then
    while IFS= read -r f; do FILES+=("$f"); done < <(find "$t" -type f \( -name '*.c' -o -name '*.h' -o -name '*.S' \) | sort)
  elif [ -f "$t" ]; then
    # 显式给文件也按扩展名过滤：把 docs/*.md 之类塞进来会得到一堆"markdown 代码块里的
    # 星号斜杠"这种无意义发现，故一律跳过并计数。
    case "$t" in
      *.c|*.h|*.S) FILES+=("$t") ;;
      *) SKIPPED=$((SKIPPED + 1)) ;;
    esac
  else
    echo "!! 不存在：$t" >&2; exit 2
  fi
done
if [ "${#FILES[@]}" -eq 0 ]; then echo "!! 没有可扫文件（.c/.h/.S；跳过了 $SKIPPED 个其它类型）"; exit 2; fi

export LC_ALL=C
OUT="$(mktemp)" || { echo "!! mktemp 失败" >&2; exit 2; }
trap 'rm -f "$OUT"' EXIT

awk '
BEGIN {
  DQ = sprintf("%c", 34)   # 双引号，避免在 shell 单引号里拼字面量
  SQ = sprintf("%c", 39)   # 单引号
  QCLOSE = DQ "*/" DQ      # 注释文本里出现 "星号斜杠" 的源码形态
}
{
  # 逐文件独立判定：新文件第一行前结算上一个文件的状态并清零
  if (FNR == 1) { if (prev != "" && inb) print prev ":  EOF-OPEN      文件结束时仍在块注释里（前面某行提前闭合）"; inb = 0; ins = 0; inq = 0 }
  prev = FILENAME
  line = $0; n = length(line); i = 1
  if (!inb && !ins && !inq && index(line, QCLOSE) > 0)
    print FILENAME ":" FNR "  QUOTE-CLOSED  注释文本里的 " QCLOSE " 会真的结束块注释（改用文字描述）"
  while (i <= n) {
    c = substr(line, i, 2)
    if (inb) {
      if (c == "*/") { inb = 0; i += 2; continue }
      if (c == "/*") { print FILENAME ":" FNR "  NESTED /*      块注释里又有 /*（-Werror,-Wcomment）"; i += 2; continue }
      i++; continue
    }
    if (ins) {
      if (c == "\\" DQ) { i += 2; continue }
      if (substr(line, i, 1) == DQ) { ins = 0; i++; continue }
      i++; continue
    }
    if (inq) {
      if (c == "\\" SQ) { i += 2; continue }
      if (substr(line, i, 1) == SQ) { inq = 0; i++; continue }
      i++; continue
    }
    if (c == "/*") { inb = 1; i += 2; continue }
    if (c == "*/") { print FILENAME ":" FNR "  UNMATCHED */    这里闭合格没有开着的块注释"; i += 2; continue }
    if (substr(line, i, 1) == DQ) { ins = 1; i++; continue }
    if (substr(line, i, 1) == SQ) { inq = 1; i++; continue }
    if (c == "//") { break }
    i++
  }
  if (substr(line, n, 1) != "\\" && !inb) { ins = 0; inq = 0 }
}
END { if (inb) print FILENAME ":  EOF-OPEN      文件结束时仍在块注释里（前面某行提前闭合）" }
' "${FILES[@]}" > "$OUT"
rc=$?
if [ "$rc" -ne 0 ]; then cat "$OUT"; exit 1; fi
if [ -s "$OUT" ]; then
  cat "$OUT"
  echo "-- 共 $(wc -l < "$OUT" | tr -d ' ') 处发现（扫了 ${#FILES[@]} 个文件，跳过非 .c/.h/.S $SKIPPED 个）"
  exit 1
fi
echo "-- OK：${#FILES[@]} 个文件，注释词法干净（NESTED /* / UNMATCHED */ / QUOTE-CLOSED 均无；跳过非 .c/.h/.S $SKIPPED 个）"
exit 0

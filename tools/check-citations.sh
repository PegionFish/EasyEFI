#!/usr/bin/env bash
# check-citations.sh —— docs/ 里"文件:行号"式代码引用的静态门（S22 卫生轮）
#
# 为什么要有它：本仓库的文档大量用 `GuiView.c:791-794` 这种**行号引用**当地图用。
# 行号是会漂的：2026-12-03 一天里我自己就撞了两次——GuiMini README 里的 DSC 行号量的是
# 工作区、HEAD 里根本没有那些行；给 `GuiView.h` 的三处声明补注释，会让 188 行以后整体
# 下移、一次打废 docs 里 83 行引用（那次改成了文末追加，见 GuiView.h "S22 契约补遗"）。
# 人记不住哪些行号还有效，所以把"引用还指着东西吗"变成一条命令。
#
# 用法：
#   bash tools/check-citations.sh              # 扫 docs/*.md 的全部 文件:行号 引用
#   bash tools/check-citations.sh --all-md     # 再加上仓库自己的模块 README / HANDOFF（不含 third_party、Build/）
#   bash tools/check-citations.sh <路径>…      # 只扫指定文件或目录（覆盖默认的 docs，可与 --all-md 并用）
#   bash tools/check-citations.sh --quiet      # 只打 FAIL/WARN
#   bash tools/check-citations.sh --strict     # 把 WARN 当 FAIL（新文档要求零 WARN 时用）
#   bash tools/check-citations.sh --self-test  # 造 fixture 证明分类器没静默失效；通过即 exit 2
#
# 退出码：0 全绿 / 1 有 FAIL / 2 只有 WARN 或 --self-test 通过 / 3 环境缺 git 或参数不认识
#
# 判级（单行引用与范围引用口径不同，这是刻意的）：
#   FAIL  行号超出文件长度；范围末尾越界；或范围整段是空白
#   WARN  **单行**引用落在空行上（多半是 off-by-one）；给出上下 ±3 行里第一个非空行的位置。
#         范围引用只要区间内有一行有内容就算 OK——作者常从段落上一行的空行起笔，那不是错。
#   SKIP  被引文件本机不存在（third_party/lvgl 未 fetch、AGENTS.md 不入库、Build/ 未同步）
#         ——**这不是错误**：这些引用按设计只在有该文件的机器上才可核
set -u -o pipefail

PROG="check-citations.sh"
QUIET=0; STRICT=0; SELFTEST=0; ALLMD=0; SCAN_ARG=""
for a in "$@"; do
  case "$a" in
    --quiet) QUIET=1 ;;
    --strict) STRICT=1 ;;
    --self-test) SELFTEST=1 ;;
    --all-md) ALLMD=1 ;;
    -h|--help) sed -n "2,25p" "${BASH_SOURCE[0]}"; exit 0 ;;
    -*) echo "$PROG: 未知参数 $a" >&2; exit 3 ;;
    # 位置参数 = 扫描根（不含空格；含空格请用 --all-md 或改在这里加引号处理）。
    *) SCAN_ARG="$SCAN_ARG $a" ;;
  esac
done

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PASS=0; WARN=0; FAIL=0; SKIP=0
say()  { [ "$QUIET" = "1" ] && return 0; printf '%s\n' "$*"; }
ok()   { PASS=$((PASS+1)); say "[PASS] $*"; }
# WARN/FAIL **不受 --quiet 抑制**：--quiet 的语义是"只打要处理的东西"。
warn() { WARN=$((WARN+1)); printf '[WARN] %s\n' "$*"; }
bad()  { FAIL=$((FAIL+1)); printf '[FAIL] %s\n' "$*"; }
skip() { SKIP=$((SKIP+1)); say "[SKIP] $*"; }

# 只给行号，不回显被引文件的源码内容：本仓库的文档引用同样受 D-22 约束。
classify() {  # $1=文件路径(已解析) $2=起始行 $3=结束行(可空)  → 打印 CLASS|详情，并 return 级别码
  local f="$1" n="$2" e="$3" tot line k hint
  tot="$(wc -l < "$f")"
  if [ "$n" -gt "$tot" ]; then echo "FAIL|行 $n 超出文件长度 $tot"; return 1; fi
  if [ -n "$e" ] && [ "$e" -gt "$tot" ]; then echo "FAIL|范围末尾 $e 超出文件长度 $tot"; return 1; fi
  line="$(sed -n "${n}p" "$f")"
  if [ -n "$e" ] && [ "$e" -ge "$n" ]; then
    # 范围引用：只要**区间里有一行有内容**就算指到了（作者常从段落上一行的空行开始写区间，
    # 那不是错；整段空白才是）。单行引用才严格到"这一行本身非空"。
    if [ -z "$(sed -n "${n},${e}p" "$f" | tr -d '[:space:]')" ]; then
      echo "FAIL|范围 $n-$e 整段是空白"; return 1
    fi
    echo "OK|"; return 0
  fi
  if [ -z "${line//[[:space:]]/}" ]; then
    hint=""
    for k in 1 2 3; do
      [ -z "$(sed -n "$((n-k))p" "$f" | tr -d '[:space:]')" ] || { hint="内容在 $((n-k))"; break; }
      [ -z "$(sed -n "$((n+k))p" "$f" | tr -d '[:space:]')" ] || { hint="内容在 $((n+k))"; break; }
    done
    echo "WARN|行 $n 是空行${hint:+（$hint）}"; return 2
  fi
  echo "OK|"; return 0
}

if [ "$SELFTEST" = "1" ]; then
  TMP="$(mktemp -d 2>/dev/null)" || { echo "$PROG: mktemp 失败" >&2; exit 3; }
  trap 'rm -rf "$TMP"' EXIT
  printf 'line1\nline2\n\n\nline5\n' > "$TMP/src.c"           # 5 行，第 3、4 行是空行
  cls() { case "$(classify "$TMP/src.c" "$1" "${2:-}")" in OK\|*) echo OK ;; WARN\|*) echo WARN ;; *) echo FAIL ;; esac; }
  n=0
  [ "$(cls 2)" = "OK" ]    && { n=$((n+1)); say "  fixture 命中正文行 → OK"; }   || bad "有内容的行被判成非 OK"
  [ "$(cls 3)" = "WARN" ]  && { n=$((n+1)); say "  fixture 单行落在空行 → WARN"; } || bad "空行没被判成 WARN"
  [ "$(cls 99)" = "FAIL" ] && { n=$((n+1)); say "  fixture 行号越界 → FAIL"; }   || bad "越界行号没被判成 FAIL"
  [ "$(cls 1 99)" = "FAIL" ] && { n=$((n+1)); say "  fixture 范围末尾越界 → FAIL"; } || bad "范围末尾越界没被判成 FAIL"
  [ "$(cls 3 4)" = "FAIL" ] && { n=$((n+1)); say "  fixture 范围整段空白 → FAIL"; } || bad "整段空白的范围没被判成 FAIL（区间检查失效）"
  [ "$(cls 3 5)" = "OK" ]  && { n=$((n+1)); say "  fixture 范围含正文行 → OK（端点是空行不误报）"; } || bad "范围里明明有内容却被判错"
  # classify 用**返回码**表示级别，pipefail 下 `classify | grep` 会把 classify 的非零码当成
  # 整条管道的状态，"命中"会被判成"没命中"。所以这条走命令替换 + case，不接管道。
  case "$(classify "$TMP/src.c" 3 '')" in
    *"内容在 2"*) n=$((n+1)); say "  fixture 空行提示了最近非空行" ;;
    *) bad "WARN 没给最近非空行的位置" ;;
  esac
  say ""; say "== --self-test: $n/7 条分类路径有效"
  [ "$FAIL" = "0" ] && { say "结论：分类器可用（exit 2 = 自测通过，不代表引用都有效）"; exit 2; }
  exit 1
fi

command -v git >/dev/null 2>&1 || { echo "$PROG: 需要 git" >&2; exit 3; }
cd "$REPO_ROOT" || exit 3

say "== 1. 建文件索引（tracked + 未跟踪但存在的源码，排除 Build/）"
IDX="$(mktemp -d 2>/dev/null)" || { echo "$PROG: mktemp 失败" >&2; exit 3; }
trap 'rm -rf "$IDX"' EXIT
{ git ls-files; git ls-files --others --exclude-standard; } | sort -u > "$IDX/all.txt"
find EasyEfiPkg third_party tools scripts docs boot tests -type f \
     \( -name '*.c' -o -name '*.h' -o -name '*.S' -o -name '*.inf' -o -name '*.dsc' \
        -o -name '*.dec' -o -name '*.inc' -o -name '*.nsh' -o -name '*.sh' -o -name '*.py' \
        -o -name '*.md' -o -name '*.json' -o -name '*.txt' \) 2>/dev/null | sed 's|^\./||' >> "$IDX/all.txt"
sort -u "$IDX/all.txt" -o "$IDX/all.txt"
say "  索引 $(wc -l < "$IDX/all.txt") 个文件"

say ""; say "== 2. 抽取扫描范围内的 文件:行号 引用"
# 路径段允许斜杠：否则 `GuiDemo/README.md:37`、`LvglPortLib/module.dsc.inc:2-7` 会被截成
# 最后一个文件名，解析到同名的另一个文件，报出**假死引用**（第一版就在这两处错了 6 条）。
REF_RE='[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)*\.(c|h|S|inf|dsc|dec|inc|nsh|sh|py|md|json|txt):[0-9]+(-[0-9]+)?'
# 扫描根：默认只有 docs/。位置参数覆盖它；--all-md 在其后追加"仓库自己写的 markdown"——
# third_party/ 与 Build/ 下的 .md 刻意排除（上游文档的行号不归我们维护，生成物更是每次构建都重写）。
: > "$IDX/scan.txt"
if [ -n "$SCAN_ARG" ]; then printf '%s\n' $SCAN_ARG >> "$IDX/scan.txt"
else printf 'docs\n' >> "$IDX/scan.txt"; fi
if [ "$ALLMD" = "1" ]; then
  { git ls-files -- '*.md'; git ls-files --others --exclude-standard -- '*.md'; } \
      | grep -v -e '^docs/' -e '^third_party/' -e '^Build/' >> "$IDX/scan.txt"
fi
sort -u "$IDX/scan.txt" -o "$IDX/scan.txt"
: > "$IDX/raw.txt"
while IFS= read -r root; do
  [ -e "$root" ] || { bad "扫描根不存在：$root"; continue; }
  grep -rhoE "$REF_RE" "$root" 2>/dev/null >> "$IDX/raw.txt"
done < "$IDX/scan.txt"
sort -u "$IDX/raw.txt" -o "$IDX/refs.txt"
say "  扫描根 $(wc -l < "$IDX/scan.txt") 个；唯一引用 $(wc -l < "$IDX/refs.txt") 条（总提及 $(wc -l < "$IDX/raw.txt") 处）"

say ""; say "== 3. 逐条判定"
missing_list="$IDX/missing.txt"; : > "$missing_list"
while IFS= read -r ref; do
  path="${ref%%:*}"; nums="${ref#*:}"; n="${nums%%-*}"; e=""
  case "$nums" in *-*) e="${nums#*-}" ;; esac
  esc="$(printf '%s' "$path" | sed 's/\./\\./g')"
  base="$(basename "$path")"; besc="$(printf '%s' "$base" | sed 's/\./\\./g')"
  if [ -f "$path" ]; then
    cands="$path"
  else
    # 先按整段后缀匹配（Contract/GuiView.h → EasyEfiPkg/Include/Contract/GuiView.h），
    # 再退到 basename，按路径长度排序（短的更像作者心里的那个）。
    cands="$(grep -E "(^|/)$esc$" "$IDX/all.txt" | head -5)"
    [ -n "$cands" ] || cands="$(grep -E "(^|/)$besc$" "$IDX/all.txt" \
                   | awk '{print length($0)"\t"$0}' | sort -n | cut -f2- | head -5)"
  fi
  if [ -z "$cands" ]; then
    printf '%s\n' "$ref" >> "$missing_list"
    continue
  fi
  # 同名文件可能不止一个：逐个试，取**最好**的那个结果（OK > WARN > FAIL），
  # 免得因为解析挑错，把有效引用报成死引用。
  cls="FAIL"; msg="无候选可核"; p=""; best=9
  while IFS= read -r cand; do
    [ -n "$cand" ] || continue
    [ -f "$cand" ] || continue
    out="$(classify "$cand" "$n" "$e")"
    case "${out%%|*}" in
      OK)   r=0 ;;
      WARN) r=1 ;;
      *)    r=2 ;;
    esac
    if [ "$r" -le "$best" ]; then best="$r"; cls="${out%%|*}"; msg="${out#*|}"; p="$cand"; fi
    [ "$r" = "0" ] && break
  done <<EOF
$cands
EOF
  case "$cls" in
    OK)   PASS=$((PASS+1)) ;;
    WARN) if [ "$STRICT" = "1" ]; then bad "$ref（$p）$msg"; else warn "$ref（$p）$msg"; fi ;;
    *)    bad "$ref（$p）$msg" ;;
  esac
done < "$IDX/refs.txt"
say "  有效 $PASS / 空行 $WARN / 死引用 $FAIL"

say ""; say "== 4. 本机不存在的被引文件（不算错，只在有它的机器上才核得了）"
if [ -s "$missing_list" ]; then
  awk -F: '{print $1}' "$missing_list" | sort | uniq -c | sort -rn | while read -r c f; do
    say "  $c 处引用 → $f（未入库/未 fetch/仅本机）"
  done
  SKIP="$(awk -F: '{print $1}' "$missing_list" | sort -u | wc -l)"
  say "  合计 $SKIP 个文件、$(wc -l < "$missing_list") 条引用"
else
  ok "所有被引文件都解析到了路径"
fi

say ""; say "== 汇总: $PASS PASS / $WARN WARN / $FAIL FAIL / $SKIP 个文件 SKIP"
if [ "$FAIL" != "0" ]; then say "结论：有死引用（行号超出文件长度），按上面逐条改引用或改文档"; exit 1; fi
if [ "$WARN" != "0" ]; then say "结论：无死引用；WARN 是落在空行上的 off-by-one，值得顺手修"; exit 2; fi
say "结论：扫描范围内的行号引用全部落在有内容的行上"
exit 0

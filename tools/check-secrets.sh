#!/usr/bin/env bash
# check-secrets.sh —— "公开仓库里不该出现的字符串"静态门（S22 卫生轮）
#
# 为什么要有它：本仓库是 **public**，而构建机在**内网**。2026-12-03 清点时发现
# `用户@内网IPv4` 曾以注释/help 文本的形式散落在 6 个文件 8 处（`git grep @{u}` 证实
# origin/main 从未含它 —— 差一次 push 就成公开泄漏）。人记不住"哪句是地址"，
# 所以把这条规矩变成一条命令；登记在 docs/architecture.md D-22。
#
# 用法：
#   bash tools/check-secrets.sh              # 扫 tracked 集合：A/B 扫工作区内容，C 扫索引路径，D 扫元文件头 3 字节
#   bash tools/check-secrets.sh --self-test  # 只验证这些检测器本身会红（门禁不会静默失效）
#   bash tools/check-secrets.sh --quiet      # 只打 FAIL/WARN
#
# 退出码：0 全绿 / 1 有 FAIL（阻塞提交）/ 2 只有 WARN 或 --self-test 通过 / 3 环境缺 git
#
# 注意：**本脚本任何分支都不打印被匹配到的原文**，只打印 `文件:行号` 与命中类型。
# 否则"运行安全检查"这件事本身就成了泄漏渠道（commit message 同理，见 D-22）。
set -u -o pipefail

PROG="check-secrets.sh"
QUIET=0
SELFTEST=0
for a in "$@"; do
  case "$a" in
    --quiet) QUIET=1 ;;
    --self-test) SELFTEST=1 ;;
    -h|--help) sed -n '2,17p' "${BASH_SOURCE[0]}"; exit 0 ;;
    *) echo "$PROG: 未知参数 $a" >&2; exit 3 ;;
  esac
done

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SELF_REL="tools/${PROG}"
PASS=0; WARN=0; FAIL=0

say()  { [ "$QUIET" = "1" ] && return 0; printf '%s\n' "$*"; }
ok()   { PASS=$((PASS+1)); say "[PASS] $*"; }
# WARN/FAIL **不受 --quiet 抑制**：--quiet 的语义是"只打要处理的东西"，不是"什么都不打"。
warn() { WARN=$((WARN+1)); printf '[WARN] %s\n' "$*"; }
bad()  { FAIL=$((FAIL+1)); printf '[FAIL] %s\n' "$*"; }

# 正则一律用字符类拼，避免本脚本自己的文本命中自己（19[0-9]+. 不是字面地址）。
RE_USERIP='[A-Za-z0-9_.+-]+@(19[0-9]|10|17[0-9])[.][0-9]{1,3}[.][0-9]{1,3}[.][0-9]{1,3}'
# 只把真正私有的段算泄漏：100.x 与 17x.x 里大量是公网地址/版本号，误报比漏报更烦。
RE_PRIVIP_STRICT='19[2-9][.][0-9]{1,3}[.][0-9]{1,3}|10[.][0-9]{1,3}[.][0-9]{1,3}[.][0-9]{1,3}|172[.](1[6-9]|2[0-9]|3[01])[.][0-9]{1,3}[.][0-9]{1,3}'
# 注意拼法：本文件里出现的是 'RIVATE KEY'，正则要匹配的才是完整的 PRIVATE KEY。
RE_KEY='BEGIN [A-Z0-9 -]*'"P"'RIVATE KEY'
RE_PWDASSIGN='^[[:space:]]*(PASS(WORD)?|SECRET|TOKEN)[[:space:]]*=[[:space:]]*[^[:space:]]{6,}'
# 本机机密路径：这些一旦被 git 跟踪就是泄漏（.gitignore 挡的是"新增"，挡不住"已入库"）
SECRET_PATHS='AGENTS.md .psacowork/ qwen-code-export*.html *.pem *.key id_rsa* *_askpass* .netrc'

have_git=0
command -v git >/dev/null 2>&1 && have_git=1

tracked_grep() {  # $1=扩展正则  $2=人类可读类型；有命中→打 FAIL 并 return 0；干净→ return 1
  local hits
  hits="$(git -C "$REPO_ROOT" grep -nI -E -e "$1" -- . ":(exclude)$SELF_REL" 2>/dev/null \
          | awk -F: '{print "    "$1":"$2}' | sort -u | head -20)"
  if [ -n "$hits" ]; then
    bad "$2：命中（只列 文件:行号，不回显原文）"
    printf '%s\n' "$hits"
    return 0
  fi
  return 1
}

if [ "$SELFTEST" = "1" ]; then
  TMP="$(mktemp -d 2>/dev/null)" || { echo "$PROG: mktemp 失败" >&2; exit 3; }
  trap 'rm -rf "$TMP"' EXIT
  printf 'ssh someone@192.168.7.53  # fixture\n'          > "$TMP/a.md"
  printf 'echo 10.1.2.3\n'                                > "$TMP/b.sh"
  printf -- '-----BEGIN OPENSSH PRIVATE KEY-----\nxxxx\n' > "$TMP/c.txt"
  printf 'PASSWORD=hunter2hunter2\n'                      > "$TMP/d.sh"
  printf '\xef\xbb\xbf## bom fixture\n'                   > "$TMP/e.inf"
  n=0
  for f in a.md b.sh c.txt d.sh; do
    if grep -qI -E -e "$RE_PRIVIP_STRICT" -e "$RE_KEY" -e "$RE_PWDASSIGN" "$TMP/$f"; then
      n=$((n+1)); say "  fixture $f → 检出"
    else
      bad "fixture $f **没被检出** ⇒ 检测器已失效，本门禁形同虚设"
    fi
  done
  head -c 3 "$TMP/e.inf" | od -An -tx1 | grep -qi 'ef bb bf' && { n=$((n+1)); say "  fixture e.inf → BOM 检出"; } \
    || bad "fixture e.inf 的 BOM 没被检出"
  # 反向：一个干净文件必须不报
  printf 'bash scripts/build-one.sh EasyEfiPkg/X.inf AARCH64  # 127.0.0.1 是回环，不算\n' > "$TMP/clean.txt"
  grep -qI -E -e "$RE_PRIVIP_STRICT" -e "$RE_KEY" "$TMP/clean.txt" \
    && bad "干净 fixture 被误报（回环/文档样例不该算泄漏）" \
    || { n=$((n+1)); say "  fixture clean.txt → 未误报"; }
  say ""; say "== --self-test: $n/6 条检测路径有效"
  [ "$FAIL" = "0" ] && { say "结论：检测器可用（exit 2 = 自测通过，不代表仓库内容干净）"; exit 2; }
  exit 1
fi

[ "$have_git" = "1" ] || { echo "$PROG: 需要 git" >&2; exit 3; }
cd "$REPO_ROOT" || exit 3

say "== A. tracked 文件里的内网痕迹"
for re in "$RE_USERIP|user@私有IP" "$RE_PRIVIP_STRICT|私有 IPv4 字面量"; do
  pat="${re%%|*}"; label="${re##*|}"
  tracked_grep "$pat" "$label" || ok "$label：tracked 文件 0 命中"
done
if git -C "$REPO_ROOT" grep -nI -E -e "$RE_KEY" -- . ":(exclude)$SELF_REL" >/dev/null 2>&1; then
  bad "私钥块：tracked 文件里有 PRIVATE KEY 块（只报文件:行号）"
  git -C "$REPO_ROOT" grep -nI -E -e "$RE_KEY" -- . ":(exclude)$SELF_REL" | awk -F: '{print "    "$1":"$2}' | sort -u | head
else
  ok "私钥块：0 命中"
fi

say ""; say "== B. 赋值型口令（值不回显）"
if git -C "$REPO_ROOT" grep -nI -E -e "$RE_PWDASSIGN" -- '*.sh' '*.cmd' '*.ps1' ':!'"$SELF_REL" >/dev/null 2>&1; then
  warn "看起来像明文口令赋值（多半是示例，但公开仓库里值得换成占位符）"
  git -C "$REPO_ROOT" grep -nI -E -e "$RE_PWDASSIGN" -- '*.sh' '*.cmd' '*.ps1' ':!'"$SELF_REL" \
    | awk -F: '{print "    "$1":"$2}' | sort -u | head -8
else
  ok "明文口令赋值：0 命中"
fi

say ""; say "== C. 机密路径是否被 git 跟踪"
# 用 git 自己的 pathspec 匹配（* 可跨 /），避免手写 glob→正则时把 "." 当量词、
# 目录尾巴 "/" 拼进 ^…$ 后永远匹配不上。
c_bad=0
for p in $SECRET_PATHS; do
  hit="$(git -C "$REPO_ROOT" ls-files -- "$p" 2>/dev/null | head -3)"
  if [ -n "$hit" ]; then
    bad "机密路径已被跟踪：$p"
    printf '    %s\n' "$hit"
    c_bad=$((c_bad+1))
  fi
done
[ "$c_bad" = "0" ] && ok "AGENTS.md / .psacowork/ / 私钥类路径均未被跟踪"

say ""; say "== D. 元文件编码（BaseTools 的唯一硬约束：无 BOM）"
bom=0; meta=0
while IFS= read -r f; do
  [ -f "$f" ] || continue
  meta=$((meta+1))
  # head 直接吃文件、不吃 git 的管道：pipefail 下 `git show | head -c 3` 会让 git
  # 收到 SIGPIPE（141），把"确实带 BOM"的那条判成假绿。
  if head -c 3 "$f" | od -An -tx1 | grep -qi 'ef bb bf'; then
    bad "带 UTF-8 BOM 的元文件：$f"; bom=$((bom+1))
  fi
done < <(git -C "$REPO_ROOT" ls-files | grep -E '\.(inf|dsc|dec|inc|nsh)$')
[ "$bom" = "0" ] && ok "$meta 个 .inf/.dsc/.dec/.inc/.nsh（工作区内容）均无 BOM"

say ""; say "== E. 本脚本自检"
if [ -f "$SELF_REL" ] && bash -n "$SELF_REL" 2>/dev/null; then
  ok "bash -n $SELF_REL"
else
  bad "$SELF_REL 语法检查失败"
fi
say "  提示：本门禁有效性由 \`bash tools/check-secrets.sh --self-test\` 证明（造 5 个脏 fixture + 1 个干净反例，看是否各就各位）。"

say ""; say "== 汇总: $PASS PASS / $WARN WARN / $FAIL FAIL"
if [ "$FAIL" != "0" ]; then say "结论：有内网痕迹/编码问题，**不要 push**（先按上面逐条处理）"; exit 1; fi
if [ "$WARN" != "0" ]; then say "结论：无阻塞项，但 WARN 要进报告"; exit 2; fi
say "结论：tracked 内容干净（本脚本不校验任何编译/链接/运行事实）"
exit 0

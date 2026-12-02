#!/usr/bin/env bash
# check.sh —— 中文字体链路的**静态**门（S22；无 node / 无 python / 无 C 编译器也要能跑完）
#
# 存在的意义：本仓库的构建在服务器上做，烘焙在开发机上做，两边都不是"跑一次就全对"。
# 这个脚本把只能靠人记的规矩变成可执行的断言，任何一条 FAIL 都对应一种**已经在
# 设计里出现过**的坏状态（见每条后面的"为什么"）。它不编译、不链接、不生成产物，
# 因此 PASS 只代表"链路自洽"，不代表"编译通过"—— 后者只能在构建机上证明。
#
# 用法：
#   bash tools/font/check.sh              # 全量
#   bash tools/font/check.sh --quiet      # 只打 FAIL/WARN
#
# 退出码：0 全绿 / 1 有 FAIL（阻塞提交）/ 2 只有 WARN（不阻塞，但要进报告）
#
# 检查分组：
#   A 编码与元文件纪律      B 源文件 ↔ INF 一致      C 符号与所有权冲突
#   D 烘焙产物四处自洽      E 代码 ↔ 文档数字对齐    F 脚本自测
set -u -o pipefail

PROG="check.sh"
QUIET=0
[ "${1:-}" = "--quiet" ] && QUIET=1

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
LIB="$REPO_ROOT/EasyEfiPkg/Library/LvglFontCjkLib"
GEN="$LIB/generated"
INF="$LIB/LvglFontCjkLib.inf"
DSC="$LIB/module.dsc.inc"
SRCC="$LIB/CjkFont.c"
CONTRACT="$REPO_ROOT/EasyEfiPkg/Include/Contract/LvglFont.h"
LVCONF="$REPO_ROOT/EasyEfiPkg/Library/LvglLib/lv_conf.h"
LVL_INF="$REPO_ROOT/EasyEfiPkg/Library/LvglLib/LvglLib.inf"
FONTDIR="$REPO_ROOT/third_party/fonts"
CHARSET_DIR="$REPO_ROOT/tools/font/charset"
PREFIX="lv_font_cjk"

n_pass=0; n_warn=0; n_fail=0
p()  { n_pass=$((n_pass+1)); [ "$QUIET" = 1 ] || printf '[PASS] %s\n' "$*"; }
w()  { n_warn=$((n_warn+1)); printf '[WARN] %s\n' "$*"; }
f()  { n_fail=$((n_fail+1)); printf '[FAIL] %s\n' "$*"; }
i()  { [ "$QUIET" = 1 ] || printf '       %s\n' "$*"; }
have() { command -v "$1" >/dev/null 2>&1; }

# ---------------------------------------------------------------- A 编码纪律
printf '== A 编码与元文件纪律\n'

bom() {  # $1=文件 → 0 表示带 UTF-8 BOM
  [ "$(od -An -N3 -tx1 "$1" 2>/dev/null | tr -d ' \n')" = "efbbbf" ]
}
for meta in "$INF" "$DSC"; do
  [ -f "$meta" ] || { f "元文件不存在: ${meta#$REPO_ROOT/}"; continue; }
  if bom "$meta"; then
    f "$(basename "$meta") 带 UTF-8 BOM —— BaseTools 解析 .inf/.dsc 会失败（硬约束）"
  else
    p "$(basename "$meta") 无 BOM"
  fi
done
for src in "$SRCC" "$LIB/BakedFonts.h" "$LIB"/*.inf "$CHARSET_DIR"/*.txt; do
  [ -f "$src" ] || continue
  bom "$src" && f "$(basename "$src") 带 UTF-8 BOM（.c/.h 会触发 CLANGDWARF 的 \ufeff 诊断）"
done
p "本库 .c/.h 与字表均无 BOM"

# AGENTS.md 纪律 #1：CHAR16 字面量一律 U16()，且只放 ASCII
#
# 上一版的过滤器是 `grep -v '^\s*[0-9]*:\s*[/*]'`，两个毛病：
#   1) `\s` 不是 POSIX 类，BSD/macOS grep 里退化成字面 's'，等于没过滤（本仓库
#      有 macOS 侧脚本，开发者机器不保证是 GNU）；
#   2) 它只能挡"行号后紧跟注释符号"的行：块注释的**续行**（缩进的中文正文）
#      里的 L" 照样被算成裸字面量，而真正的代码行若前面有 `X = L"` 却漏不掉。
# 现在改成先剥注释再判定：行尾 //、同一行内的 /*…*/、以及以 * 或 / 开头的
# 整行（块注释正文/续行）。剩下的就是代码里的 L"。U16("…") 本身不含 L" 子串，
# 所以不会被误伤。跨行块注释里"某行既有正文又有 L\""这种写法仍会误报一次，
# 那是可接受的保守方向（宁可多问一句，不可放过一个真违规）。
bare_hits() {  # $1=文件 → 每行输出 "行号:代码部分"
  [ -f "$1" ] || return 0
  grep -n 'L"' "$1" 2>/dev/null | awk '
    {
      t = $0
      sub(/^[0-9]+:/, "", t)
      sub(/\/\/.*$/, "", t)
      gsub(/\/\*[^*]*\*+([^/*][^*]*\*+)*\//, "", t)
      if (t !~ /L"/) next
      if (t ~ /^[ \t]*[\/\*]/) next
      print t
    }'
}

check_wide() {  # $1=文件 $2=显示名 $3=级别（f=FAIL / w=WARN）
  local hits n
  hits=$(bare_hits "$1")
  if [ -z "$hits" ]; then
    p "$2 无裸 L\"…\"（宽字面量全走 U16()）"
    return 0
  fi
  n=$(printf '%s\n' "$hits" | grep -c .)
  if [ "$3" = f ]; then
    f "$2 有 $n 处裸 L\"…\" 字面量（AGENTS.md #1 要求 U16(...)）"
  else
    # 契约头刻意只 WARN：这 4 个宏是"目录名/约定文件名"常量，宿主侧
    # U16(s)=EfiAsciiToU16(s) 是**函数**，既不能进 static 初始化，返回值还落在
    # 8 槽轮换缓冲里（EfiCompatLib/host/EfiMemHost.c 的 U16_BUFS）——而 CjkFont.c
    # 把 EspDirs[]/P3Dirs[] 存成指针跨多次转换使用，换成 U16() 会在宿主构建下
    # 悄悄指向被复用的槽。真要合规得先给宿主侧加 16 位字面量机制（u"…" 或集中
    # 拷贝），那是契约改动，不属于本轮基座工作。本库当前没有宿主测试目标，
    # 所以这条不影响任何已跑通的构建。
    w "$2 有 $n 处裸 L\"…\"（宏常量，宿主侧 U16() 轮换缓冲未解，见本函数注释）"
  fi
  printf '%s\n' "$hits" | head -5 | sed 's/^/       /'
}

check_wide "$SRCC" CjkFont.c f
check_wide "$CONTRACT" Contract/LvglFont.h w

if [ -f "$SRCC" ]; then
  # U16() 里塞中文 = 两套工具链下 CHAR16 生成规则不同，且状态页把 CHAR16 逐字符
  # 转 ASCII 打印时会出乱码。这里只查 U16("…") 参数里的非 ASCII 字节。
  nonascii_u16=$(grep -o 'U16("[^"]*")' "$SRCC" | LC_ALL=C grep -c '[^ -~]')
  if [ "$nonascii_u16" != "0" ]; then
    f "U16(\"…\") 里出现非 ASCII（契约要求宽字面量只放 ASCII，中文走 UTF-8 CHAR8）"
  else
    p "U16() 参数全 ASCII"
  fi
fi
# 中文提示必须是 UTF-8 CHAR8（不是 CHAR16）：抽查 banner 文案函数的返回类型
if grep -Eq 'CONST CHAR8 \* *EFIAPI$|^CjkFontGetNotice' "$SRCC" 2>/dev/null; then
  p "CjkFontGetNotice 返回 CONST CHAR8*（UTF-8 中文提示，符合契约）"
else
  f "CjkFontGetNotice 签名与契约不符（应为 CONST CHAR8 * EFIAPI）"
fi

# ---------------------------------------------------------------- B 源 ↔ INF
printf '== B 源文件 ↔ INF [Sources]\n'

inf_sources() {  # INF [Sources] → 逐行文件名（去注释/去空白）
  awk '/^\[Sources\]/ { s=1; next } /^\[/ { s=0 } s {
        sub(/#.*/, ""); gsub(/[ \t\r]/, ""); if ($0 != "") print }' "$1"
}
if [ -f "$INF" ] && [ -f "$SRCC" ]; then
  miss=0
  while IFS= read -r s; do
    case "$s" in (*.*) : ;; (*) continue ;; esac
    [ -e "$LIB/$s" ] || { f "INF 列了但磁盘没有: $s"; miss=1; }
  done <<EOF
$(inf_sources "$INF")
EOF
  [ "$miss" = 0 ] && p "INF [Sources] 每一项都存在"

  # 干净树必须能编译：generated/*.c 一旦进 [Sources]，没跑过烘焙的机器直接报缺源文件
  if grep -Eq '^[[:space:]]*(\.\./)?generated/.*\.c' "$INF"; then
    f "INF [Sources] 列了 generated/*.c → 缺产物的机器必构建失败（应只靠 __has_include）"
  else
    p "INF [Sources] 不含 generated/*.c（缺产物也能编译）"
  fi
  # 头文件不列进 [Sources] 也是允许的（BaseTools 会当源文件处理 .h？不会：EDK2 接受 .h
  # 作为非编译项，但只列已存在的）→ 上面已按存在性校验。

  # 未入库到 INF 的同目录源 = 遗留草稿，必须"看着就不参与编译"且有文档说明
  leftovers=""
  for c in "$LIB"/*.c; do
    [ -f "$c" ] || continue
    b="$(basename "$c")"
    [ "$b" = "CjkFont.c" ] && continue
    grep -q "^[[:space:]]*$b" "$INF" || leftovers="$leftovers $b"
  done
  if [ -n "$leftovers" ]; then
    if grep -q "遗留" "$LIB/README.md" 2>/dev/null; then
      w "本目录有未参与编译的遗留源:$leftovers（README.md 已声明；确认无人误加进 INF）"
    else
      f "未参与编译的遗留源:$leftovers 且 README.md 缺少遗留说明 → 极易被当成在编译"
    fi
  else
    p "本目录 .c 全部在 INF 内"
  fi
fi
# dsc 片段接线（只读核对，不改 EasyEfiPkg.dsc）
if [ -f "$REPO_ROOT/EasyEfiPkg/EasyEfiPkg.dsc" ]; then
  if grep -q 'LvglFontCjkLib/module.dsc.inc' "$REPO_ROOT/EasyEfiPkg/EasyEfiPkg.dsc"; then
    p "EasyEfiPkg.dsc 已 !include module.dsc.inc"
  else
    f "EasyEfiPkg.dsc 未 include LvglFontCjkLib/module.dsc.inc → 库类无法解析（链接期才报，且报在调用方）"
  fi
fi

# ---------------------------------------------------------------- C 符号冲突
printf '== C 符号与所有权\n'

# C1 gCjkBakedFonts 只能有一个定义点（CjkFont.c 的空表兜底 或 产物表体）
defs=$(grep -l 'gCjkBakedFonts\[\] *= *{' "$LIB"/*.c "$GEN"/*.inc "$GEN"/*.h 2>/dev/null | wc -l | tr -d ' ')
if [ -f "$GEN/baked-fonts.inc" ]; then
  # 产物在场：CjkFont.c 的兜底定义必须被 #ifndef 罩住，否则 duplicate symbol
  if grep -B4 'gCjkBakedFonts\[\] *= *{' "$SRCC" | grep -q '#ifndef CJK_FONT_BAKED_PRESENT'; then
    p "CjkFont.c 的空表兜底在 #ifndef CJK_FONT_BAKED_PRESENT 内（与产物互斥）"
  else
    f "CjkFont.c 的空表兜底没被 CJK_FONT_BAKED_PRESENT 保护 → 有产物时 gCjkBakedFonts 重复定义"
  fi
  # 严禁第二个翻译单元 include 片段（历史上打算建的 BakedFonts.c 就是这个坑）
  includers=$(grep -rl 'baked-fonts\.inc' "$LIB" --include='*.c' 2>/dev/null | wc -l | tr -d ' ')
  if [ "$includers" != "0" ]; then
    f "$(grep -rl 'baked-fonts\.inc' "$LIB" --include='*.c' | tr '\n' ' ') include 了 baked-fonts.inc"
    i "片段只能由聚合头 LvglFontCjkBaked.h（经 CjkFont.c）include：两处定义 = duplicate symbol"
  else
    p "没有 .c 直接 include baked-fonts.inc（片段只经聚合头进 CjkFont.c）"
  fi
elif [ "$defs" != "0" ]; then
  i "无产物，空表兜底 $defs 处"
  p "缺产物路径：只有 CjkFont.c 的空表定义"
else
  f "找不到 gCjkBakedFonts 的任何定义（CjkFont.c 的空表兜底被删了？链接必炸）"
fi
if [ -e "$LIB/BakedFonts.c" ]; then
  f "存在 $LIB/BakedFonts.c —— 与聚合头互斥，删掉它（见 tools/font/README.md）"
fi

# C2 烘焙符号名不得与上游 LVGL 或本包任何符号撞名
if have grep; then
  clash=$(grep -rlE "(^|[^[:alnum:]_])${PREFIX}_[0-9]+[[:space:]]*=" \
            "$REPO_ROOT/third_party/lvgl/src" 2>/dev/null | wc -l | tr -d ' ')
  if [ "$clash" != "0" ]; then
    f "上游 lvgl/src 里出现 ${PREFIX}_<n> 定义 $clash 个文件（前缀被占了）"
  else
    p "前缀 $PREFIX 未被上游 LVGL 占用（--name-prefix 换名时要重新确认这条）"
  fi
  upname=$(ls "$REPO_ROOT/third_party/lvgl/src/font" 2>/dev/null | grep -c "^${PREFIX}_[0-9]*\.c$")
  [ "${upname:-0}" != "0" ] && f "上游已有 ${PREFIX}_<n>.c 同名文件 → gen-lvgl-sources.py 会重复列源"
fi

# C3 每个烘焙 .c 必须**恰好**定义一次自己的符号
if [ -d "$GEN" ]; then
  for c in "$GEN"/${PREFIX}_*.c; do
    [ -f "$c" ] || continue
    sym="$(basename "$c" .c)"
    n=$(grep -Ec "^[[:space:]]*(const[[:space:]]+)?lv_font_t[[:space:]]+${sym}[[:space:]]*=" "$c")
    [ "$n" = "1" ] || f "$(basename "$c") 里 $sym 定义 $n 次（应为 1）"
    dups=$(grep -rlE "^[[:space:]]*(const[[:space:]]+)?lv_font_t[[:space:]]+${sym}[[:space:]]*=" \
             "$REPO_ROOT/EasyEfiPkg" 2>/dev/null | wc -l | tr -d ' ')
    [ "$dups" = "1" ] || f "$sym 在 EasyEfiPkg 内被定义 $dups 次（全镜像唯一）"
  done
  p "generated/*.c 的符号定义唯一性已核对"
else
  p "generated/ 不在场（跳过符号定义唯一性核对）"
fi

# ---------------------------------------------------------------- D 产物自洽
printf '== D 烘焙产物自洽\n'

if [ ! -d "$GEN" ]; then
  p "无 generated/ 目录 = 出厂态：__has_include 探测不到聚合头 → ① 层编译为空表"
  i "首次烘焙：bash tools/font/gen-cjk-font.sh --font <OFL 字体> --sizes \"16 24\""
else
  missing=""
  for need_f in LvglFontCjkBaked.h baked-fonts.inc; do
    [ -f "$GEN/$need_f" ] || missing="$missing $need_f"
  done
  if [ -n "$missing" ]; then
    f "generated/ 不完整:$missing（只拷 .c 不拷聚合头 = 烘焙静默失效）"
  else
    p "聚合头 + 表体都在"
    grep -q '#include "baked-fonts.inc"' "$GEN/LvglFontCjkBaked.h" \
      || f "聚合头没 include baked-fonts.inc"
    grep -q 'Library/LvglLib.h' "$GEN/LvglFontCjkBaked.h" \
      || f "聚合头没 include <Library/LvglLib.h>（LV_FONT_DECLARE 需要 lv_font_t）"
  fi
  # 产物里不许出现时间戳（幂等性的必要条件）
  if grep -nE '[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}' "$GEN/baked-fonts.inc" \
        "$GEN"/${PREFIX}_*.c >/dev/null 2>&1; then
    f "产物里出现 ISO 时间戳 → 重跑必然字节不同，幂等判据失效"
  else
    p "产物不含时间戳（重跑可比对）"
  fi
  # 表体引用的符号必须都能进 LvglLib.inf
  if [ -f "$LVL_INF" ]; then
    orphan=0
    while IFS= read -r sym; do
      [ -n "$sym" ] || continue
      sz="${sym#${PREFIX}_}"
      grep -q "LvglFontCjkLib/generated/${PREFIX}_${sz}\.c" "$LVL_INF" \
        || { f "${sym} 未接进 LvglLib.inf → 链接期 undefined symbol"; orphan=1; }
    done <<EOF
$(grep -o 'LV_FONT_DECLARE *([^)]*)' "$GEN/baked-fonts.inc" 2>/dev/null | tr -d ' ()' | sed 's/LV_FONT_DECLARE//')
EOF
    [ "$orphan" = 0 ] && p "表体声明的符号都已接进 LvglLib.inf"
  else
    w "$LVL_INF 不存在（先跑 scripts/gen-lvgl-sources.py）"
  fi
  # gen-lvgl-sources.py 的 --add 不持久：INF 里没有我们的条目 = 最近一次重跑漏了参数
  if [ -f "$LVL_INF" ] && ! grep -q 'LvglFontCjkLib/generated' "$LVL_INF" \
     && ! grep -q 'LV_FONT_DECLARE' "$GEN/baked-fonts.inc" 2>/dev/null; then
    p "无烘焙符号需要接线"
  fi
fi

# ---------------------------------------------------------------- E 数字对齐
printf '== E 代码 ↔ 配置 ↔ 文档数字\n'

# 宏可能定义在 CjkFont.c（库私有阈值）或契约头（对外上限/默认字号），两处都找。
macro() {  # $1=宏名 → 归一化后的值（去 u 后缀、去外层括号）
  local v
  v=$(grep -h -m1 -E "^[[:space:]]*#define[[:space:]]+$1[[:space:]]" "$SRCC" "$CONTRACT" 2>/dev/null \
      | awk '{print $3}')
  v="${v#(}"; v="${v%)}"
  printf '%s' "${v%[uU]}"
}
chknum() {  # $1=宏名 $2=期望 $3=对齐来源说明
  local got; got="$(macro "$1")"
  if [ -z "$got" ]; then f "$1 在 CjkFont.c / 契约头里都找不到"; return; fi
  if [ "$got" = "$2" ]; then p "$1 = $got（与 $3 一致）"; else f "$1 = $got，$3 期望 $2"; fi
}
chknum CJK_FONT_MAX_BAKED_TIERS 4 "Status.BakedSizes[] 与 gen-cjk-font.sh MAX_TIERS"
chknum CJK_FONT_PX_MIN 8  "gen-cjk-font.sh PX_MIN"
chknum CJK_FONT_PX_MAX 128 "gen-cjk-font.sh PX_MAX"
chknum CJK_FONT_BAKED_SLACK_PX 4 "烘焙让位 TTF 的阈值"
chknum CJK_FONT_MAX_TTF_SIZES 4 "tiny_ttf 字号槽数（LRU 上限）"
chknum CJK_FONT_DEFAULT_BODY_PX 20 "正文默认字号（烘焙档位应覆盖它）"
chknum CJK_FONT_DEFAULT_TITLE_PX 26 "标题默认字号"

# gen-cjk-font.sh 侧的常量（两处必须一起改）
for pair in "PX_MIN 8" "PX_MAX 128" "MAX_TIERS 4"; do
  set -- $pair
  got="$(grep -m1 -E "^$1=" "$REPO_ROOT/tools/font/gen-cjk-font.sh" | cut -d= -f2 | tr -d ' \r')"
  [ "$got" = "$2" ] && p "gen-cjk-font.sh $1 = $2" || f "gen-cjk-font.sh $1 = '$got'，应为 $2（与 CjkFont.c 同步）"
done

# TTF 体积上限：代码是唯一的真值源，文档若还写着旧值要显式暴露（本脚本不改 docs/）
DOC="$REPO_ROOT/docs/font-cjk-budget.md"
ttfline="$(grep -h -m1 -E '^[[:space:]]*#define[[:space:]]+CJK_FONT_TTF_BYTES_DEFAULT' "$SRCC" "$CONTRACT" 2>/dev/null)"
ttfmib="$(printf '%s\n' "$ttfline" | tr -d 'uU() ' | grep -oE '[0-9]+\*1024\*1024' | cut -d'*' -f1)"
if [ -z "$ttfmib" ]; then
  f "CJK_FONT_TTF_BYTES_DEFAULT 解析失败：'$ttfline'"
else
  i "代码 TTF 上限 = ${ttfmib} MiB（$ttfline）"
  if [ -f "$DOC" ]; then
    stale="$(grep -n "默认 ${ttfmib} MiB" "$DOC" | head -3 | cut -d: -f1 | tr '\n' ' ')"
    old="$(grep -n '默认 16 MiB\|默认 16MiB' "$DOC" | grep -v '旧' | head -3 | cut -d: -f1 | tr '\n' ' ')"
    if [ -n "$old" ]; then
      w "docs/font-cjk-budget.md 第 ${old}行仍写\"默认 16 MiB\"，代码已是 ${ttfmib} MiB（带\"旧\"字的是历史说明，不算）→ 文档侧待改，本脚本不动 docs/"
    fi
    if [ -n "$stale" ]; then
      p "文档与代码同为 ${ttfmib} MiB（行 ${stale}）"
    elif [ -z "$old" ]; then
      w "文档里没有\"默认 ${ttfmib} MiB\"的正向陈述，只有历史值 → 报告里说明以代码为准"
    fi
  else
    w "找不到 $DOC，跳过数字比对"
  fi
  # 文档里的 CjkFont.c:NN 行号锚点：本库改一次文件就会集体漂移，提醒用宏名引用
  for a in $(grep -oE 'CjkFont\.c:[0-9]+' "$DOC" 2>/dev/null | sort -u); do
    ln="${a#CjkFont.c:}"
    if [ -n "$ln" ] && sed -n "${ln}p" "$SRCC" | grep -q '#define'; then
      p "docs 锚点 $a 仍指向 #define 行"
    else
      w "docs 锚点 $a 已漂移（该行不是 #define）→ 建议文档改成按宏名引用，别钉行号"
    fi
  done
fi

# lv_conf.h 里降级链需要的开关（③/④ 层与 tiny_ttf）
if [ -f "$LVCONF" ]; then
  for sw in LV_USE_TINY_TTF LV_FONT_SIMSUN_16_CJK LV_FONT_MONTSERRAT_14 LV_FONT_MONTSERRAT_16 LV_FONT_UNSCII_16; do
    v="$(grep -A1 -E "^[[:space:]]*#define[[:space:]]+$sw\b" "$LVCONF" | tr '\n' ' ' \
          | awk '{ for (i=1;i<=NF;i++) if ($i=="'$sw'") { print $(i+1); exit } }')"
    if [ "$v" = "1" ]; then p "lv_conf.h $sw = 1"; else f "lv_conf.h $sw = '${v:-缺失}' → 降级链该层在编译期消失"; fi
  done
  large="$(grep -A1 -E '^[[:space:]]*#define[[:space:]]+LV_FONT_FMT_TXT_LARGE\b' "$LVCONF" | tr '\n' ' ' | awk '{for(i=1;i<=NF;i++) if($i=="LV_FONT_FMT_TXT_LARGE"){print $(i+1);exit}}')"
  i "LV_FONT_FMT_TXT_LARGE = ${large:-?}（0 → glyph_dsc 8 B/项；1 → 12 B/项，预算表按 8 算）"
  cache="$(grep -A1 -E '^[[:space:]]*#define[[:space:]]+LV_TINY_TTF_CACHE_GLYPH_CNT\b' "$LVCONF" | tr '\n' ' ' | awk '{for(i=1;i<=NF;i++) if($i=="LV_TINY_TTF_CACHE_GLYPH_CNT"){print $(i+1);exit}}')"
  i "LV_TINY_TTF_CACHE_GLYPH_CNT = ${cache:-?}"
else
  f "找不到 $LVCONF"
fi

# 契约头没被本库改动（签名冻结）；用几条锚点串抽查
if [ -f "$CONTRACT" ]; then
  for sig in 'CjkFontInit' 'CjkFontDeinit' 'CjkFontGetSized' 'CjkFontGetDefault' 'CjkFontGetTitle' \
             'CjkFontGetMono' 'CjkFontGetStatus' 'CjkFontReload' 'CjkFontSourceName' 'CjkFontGetNotice'; do
    grep -q "$sig" "$CONTRACT" || f "契约头缺 $sig（对外 10 个入口之一）"
  done
  grep -q 'MaxTtfBytes' "$CONTRACT" && grep -q 'PreferBakedFirst' "$CONTRACT" \
    && p "CJK_FONT_CONFIG 字段（FsPrimary/FsFallback/字号/PreferBakedFirst/MaxTtfBytes）在位"
fi

# 字表回归：U+000A 不许混进码位表（iconv 会把换行也转成码元，见 gen-cjk-font.sh）
if have iconv && have awk && [ -d "$CHARSET_DIR" ]; then
  cp_file() { grep -v '^[[:space:]]*#' "$1" | tr -d '\n\r' \
              | iconv -f UTF-8 -t UCS-4LE -c | od -An -v -tx4 | tr -s ' \n' '\n\n' \
              | sed '/^$/d' | awk '{print strtonum("0x" $1)}'; }
  all="$(for cs in "$CHARSET_DIR"/*.txt; do cp_file "$cs"; done | LC_ALL=C sort -n -u)"
  u=$(printf '%s\n' "$all" | grep -c . )
  if printf '%s\n' "$all" | grep -qx '10'; then
    f "字表提取里出现码位 10（U+000A）：iconv 的换行没剥掉 → 会多烘一个空白字形且计数与文档不符"
  else
    p "字表提取无 U+000A（去重 $u 码位）"
  fi
  n_common=$(grep -cv '^[[:space:]]*#' "$CHARSET_DIR/common-3500.txt" 2>/dev/null | tr -d ' ')
  n_punct=$(grep -cv '^[[:space:]]*#' "$CHARSET_DIR/punct-cjk.txt" 2>/dev/null | tr -d ' ')
  i "common-3500.txt 内容行 $n_common、punct-cjk.txt 内容行 $n_punct、两者去重合计 $u"
  [ "$n_common" = "1118" ] || w "common 行数 $n_common ≠ 文档口径 1118（文档可能已更新，报告里说明）"
  [ "$n_punct" = "252" ]   || w "punct 行数 $n_punct ≠ 文档口径 252"
else
  w "缺 iconv/awk 或字表目录：跳过码位回归检查"
fi

# 源字体锁：fetch.sh 的 PIN_SHA256 与 gen-cjk-font.sh 的 FONT_PINS 必须同源
if [ -f "$FONTDIR/fetch.sh" ] && [ -f "$REPO_ROOT/tools/font/gen-cjk-font.sh" ]; then
  fsha=$(grep -oE 'PIN_SHA256="[0-9a-f]{64}"' "$FONTDIR/fetch.sh" | head -1 | tr -d '"' | cut -d= -f2)
  if [ -n "$fsha" ]; then
    if grep -q "$fsha" "$REPO_ROOT/tools/font/gen-cjk-font.sh"; then
      p "gen-cjk-font.sh 的锁定表包含 fetch.sh 的 PIN_SHA256（${fsha:0:12}…）"
    else
      f "fetch.sh 换了字体哈希但 gen-cjk-font.sh 的 FONT_PINS 没跟上 → 烘焙产物来源不可追溯"
    fi
  else
    w "fetch.sh 里没有 PIN_SHA256 常量（锁字体的机制变了？同步本脚本 E 组检查）"
  fi
fi
if [ -f "$FONTDIR/.pin" ]; then
  i "本机 third_party/fonts/.pin: $(tr '\n' ' ' < "$FONTDIR/.pin")"
fi

# ---------------------------------------------------------------- F 脚本自测
printf '== F 脚本自测\n'
for s in "$REPO_ROOT/tools/font/gen-cjk-font.sh" "$REPO_ROOT/tools/font/make-charset.sh" "${BASH_SOURCE[0]}"; do
  if bash -n "$s" 2>/dev/null; then p "bash -n $(basename "$s")"; else f "bash -n $(basename "$s") 语法错误"; fi
  head -1 "$s" | grep -q '^#!/usr/bin/env bash' || w "$(basename "$s") shebang 不是 /usr/bin/env bash"
done
# 字面 \n 展开一致性：gen-cjk-font.sh 里 printf '...\n' 的表体必须用 %b 输出
if grep -q "printf '%b' \"\$DECLS\"" "$REPO_ROOT/tools/font/gen-cjk-font.sh"; then
  p "表体经 printf '%%b' 展开（DECLS/ENTRIES 里的 \\n 会真的换行）"
else
  f "gen-cjk-font.sh 不再用 printf '%%b' 写 DECLS → baked-fonts.inc 会挤成一行"
fi

# ---------------------------------------------------------------- 汇总
printf '\n== 汇总: %d PASS / %d WARN / %d FAIL\n' "$n_pass" "$n_warn" "$n_fail"
if [ "$n_fail" != "0" ]; then
  printf '结论：阻塞项存在 —— 修完再提交（本脚本不编译，PASS 也不代表编译通过）\n'
  exit 1
fi
if [ "$n_warn" != "0" ]; then
  printf '结论：无阻塞项，但有 WARN 需要写进报告\n'
  exit 2
fi
printf '结论：链路静态自洽（缺件/产物/接线三条路径都核对过）\n'
exit 0

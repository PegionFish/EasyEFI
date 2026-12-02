#!/usr/bin/env bash
# S22: 拉取**锁定**的中文字体源文件（SHA256 校验），落到 third_party/fonts/，
#      供 ① 烘焙（tools/font/gen-cjk-font.sh --font）与 ② 外置 TTF 实机验证使用。
#
# 为什么需要这个脚本（而不是"用户自己下个字体"）：
#   烘焙产物要可复现，就必须钉住**输入字体**。字库文件同名不同版（Noto Sans SC
#   1.004 与 2.004 的字形轮廓不同）会导致 glyph 数据逐字节不同，`--check-only`
#   永远对不上，pin 记录也失去意义。
#
# 用法:
#   fetch.sh                        正常拉取（已命中 SHA256 则跳过）
#   fetch.sh --force                忽略已有文件，强制重拉
#   fetch.sh --from-file <otf>      用本地副本安装（构建服务器无外网时的主路径）
#   fetch.sh --proxy <url>          curl 走代理（Windows 侧 socks5h://127.0.0.1:10808）
#   fetch.sh --list                 只打印候选字体与体积实测表（不联网、不写文件）
#   环境变量 FONTS_FETCH_PROXY 等价于 --proxy。
#
# 退出码: 0 成功/纯查询 / 1 校验或环境失败 / 2 参数错误
#
# 许可证：SIL OFL 1.1（可嵌入、可再分发，产物需保留版权声明）→ 与 fonts/ 一起入库
# 的只能是**生成的位图字体**；本 .otf 本身体积 15.7 MiB，走 .gitignore 不入库，
# 需要时由本脚本拉。依据与实测见 docs/font-cjk-budget.md §3/§6。
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

PIN_NAME="NotoSansCJKsc-Regular.otf"
PIN_URL="https://raw.githubusercontent.com/notofonts/noto-cjk/main/Sans/OTF/SimplifiedChinese/${PIN_NAME}"
PIN_SHA256="2c76254f6fc379fddfce0a7e84fb5385bb135d3e399294f6eeb6680d0365b74b"
PIN_BYTES=16437364                       # 15.67 MiB，实测（2026-12-02）
PIN_MAGIC="OTTO"                         # CFF-flavored OpenType；stb_truetype 走 CFF 分支

LICENSE_NAME="OFL.txt"
LICENSE_URL="https://raw.githubusercontent.com/google/fonts/main/ofl/notosanssc/OFL.txt"
LICENSE_SHA256="1c05c68c34f9708415aada51f17e1b0092d2cea709bf4a94cd38114f9e73d7d9"
LICENSE_BYTES=4388

PROXY="${FONTS_FETCH_PROXY:-}"
FORCE=0
FROM_FILE=""
LIST_ONLY=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --force) FORCE=1; shift ;;
    --from-file) FROM_FILE="${2:-}"; shift 2 ;;
    --proxy) PROXY="${2:-}"; shift 2 ;;
    --list) LIST_ONLY=1; shift ;;
    -h|--help) sed -n '2,22p' "${BASH_SOURCE[0]}"; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

if [[ $LIST_ONLY == 1 ]]; then
  cat <<EOF
候选字体（体积为 2026-12-02 实测，单位字节；上限 CJK_FONT_TTF_BYTES_DEFAULT = 32 MiB）：

  已锁定  ${PIN_NAME}
          ${PIN_BYTES}  (15.67 MiB)  CFF/OTTO  Regular，烘焙与外置都用它
  备选    NotoSansCJKsc-Bold.otf
          17002248  (16.22 MiB)  CFF/OTTO  加粗档；旧 16 MiB 上限会拒它
  备选    NotoSansSC[wght].ttf (google/fonts 可变字体)
          17772300  (16.95 MiB)  glyf      默认实例=Regular；可变轴 stb 不处理
  仅参考  Windows 本机 simsun.ttc 18316748 / msyh.ttc 19704352 / simhei.ttf 9745792
          —— **禁止再分发进镜像**（见 docs/font-cjk-budget.md §6），且 .ttc 不在扫描扩展名内

为什么不用 FreeType：LVGL 侧只开了 tiny_ttf（stb_truetype），CFF 分支确实存在
（stb_truetype_htcw.h:1597 找 "CFF " 表、:2542 按 info->cff.size 分派 ShapeT2），
但 stb 的 CFF 是子集实现，**必须在 QEMU/实机跑一次真字体**才算验证（§7 清单第 4 步）。
EOF
  exit 0
fi

if command -v sha256sum >/dev/null 2>&1; then SHA256=(sha256sum)
elif command -v shasum >/dev/null 2>&1; then SHA256=(shasum -a 256)
else echo "need sha256sum or shasum for integrity check" >&2; exit 1; fi

verify() {  # verify <file> <sha> <bytes> <label>
  echo "${2}  ${1}" | "${SHA256[@]}" -c - >/dev/null
  local size; size=$(wc -c < "$1" | tr -d ' ')
  [[ "$size" == "$3" ]] || { echo "$4 size mismatch: got $size, pin expects $3" >&2; exit 1; }
}

if [[ -f "$DIR/$PIN_NAME" ]] && verify "$DIR/$PIN_NAME" "$PIN_SHA256" "$PIN_BYTES" "$PIN_NAME" 2>/dev/null; then
  if [[ $FORCE == 0 && -z "$FROM_FILE" ]]; then
    echo "font already at pin (${PIN_NAME} @ ${PIN_SHA256:0:12}) — use --force to re-fetch"
    exit 0
  fi
fi

TMP="$(mktemp -d)"; trap 'rm -rf "$TMP"' EXIT

if [[ -n "$FROM_FILE" ]]; then
  [[ -f "$FROM_FILE" ]] || { echo "no such file: $FROM_FILE" >&2; exit 1; }
  cp "$FROM_FILE" "$DIR/$PIN_NAME"
  echo "installed from local file: $FROM_FILE"
else
  CURL=(curl -fSL --retry 3 --retry-delay 5 --max-time 900)
  [[ -n "$PROXY" ]] && CURL+=(--proxy "$PROXY")
  echo "fetching $PIN_URL"
  if ! "${CURL[@]}" -o "$TMP/$PIN_NAME" "$PIN_URL"; then
    cat >&2 <<EOF
download failed (no egress?). offline path:
  1) Windows side:  bash third_party/fonts/fetch.sh --proxy socks5h://127.0.0.1:10808
  2) copy it in:    scp $PIN_NAME <user>@<build-host>:~/   # 内网构建机，地址见本地 AGENTS.md（不入库）
  3) there:         bash third_party/fonts/fetch.sh --from-file ~/$PIN_NAME
  （服务器侧其实不需要 .otf：烘焙在有 node 的机器上做，产物 .c 才入库）
EOF
    exit 1
  fi
  verify "$TMP/$PIN_NAME" "$PIN_SHA256" "$PIN_BYTES" "$PIN_NAME"
  mv "$TMP/$PIN_NAME" "$DIR/$PIN_NAME"
fi

verify "$DIR/$PIN_NAME" "$PIN_SHA256" "$PIN_BYTES" "$PIN_NAME"

# 魔数自检：OTTO=CFF、\0\1\0\0=TrueType、ttcf=集合。换错文件（比如误存 .ttc 第 0 面）
# 在这里就报，不留到"满屏方框"才发现。
MAGIC=$(LC_ALL=C od -An -tx1 -N4 "$DIR/$PIN_NAME" | tr -d ' \n')
case "$MAGIC" in
  4f54544f) FLAVOR="OTTO/CFF" ;;
  00010000) FLAVOR="TrueType(glyf)" ;;
  74746366) FLAVOR="ttcf(collection,只有第 0 面可用)" ;;
  *) FLAVOR="unknown($MAGIC)"; echo "unexpected sfnt magic: $MAGIC" >&2; exit 1 ;;
esac
[[ "$FLAVOR" == OTTO/CFF ]] || echo "note: pin expects OTTO/CFF, got $FLAVOR (继续，但请核对来源)"

# 许可证：OFL 全文（4 KB），与字体同目录留档，产物入库时一并提交
DL=(curl -fSL --retry 3 --retry-delay 5 --max-time 120)
[[ -n "$PROXY" ]] && DL+=(--proxy "$PROXY")
if [[ ! -f "$DIR/$LICENSE_NAME" ]] || ! verify "$DIR/$LICENSE_NAME" "$LICENSE_SHA256" "$LICENSE_BYTES" "$LICENSE_NAME" 2>/dev/null; then
  if ! "${DL[@]}" -o "$TMP/$LICENSE_NAME" "$LICENSE_URL" 2>/dev/null || \
     ! verify "$TMP/$LICENSE_NAME" "$LICENSE_SHA256" "$LICENSE_BYTES" "$LICENSE_NAME" 2>/dev/null; then
    echo "license fetch skipped (offline) — 手工放 $DIR/$LICENSE_NAME（SIL OFL 1.1）" >&2
  else
    mv "$TMP/$LICENSE_NAME" "$DIR/$LICENSE_NAME"
  fi
fi

{
  echo "file: $PIN_NAME"
  echo "url: $PIN_URL"
  echo "sha256: $PIN_SHA256"
  echo "bytes: $PIN_BYTES"
  echo "flavor: $FLAVOR"
  echo "license: SIL OFL 1.1 ($LICENSE_NAME, sha256 ${LICENSE_SHA256:0:12})"
  echo "fetched_utc: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
} > "$DIR/.pin"

cat <<EOF
font ready: $DIR/$PIN_NAME (${PIN_BYTES} B, $FLAVOR)
next (在**有 node 的机器**上烘焙，服务器无 node):
  bash tools/font/gen-cjk-font.sh --list-only \\
       --font third_party/fonts/$PIN_NAME --sizes "16 24" \\
       --charset tools/font/charset/common-3500.txt --charset tools/font/charset/punct-cjk.txt
EOF

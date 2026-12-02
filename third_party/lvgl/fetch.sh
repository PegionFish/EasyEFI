#!/usr/bin/env bash
# S22: 拉取锁定 tag 的 lvgl/lvgl 上游源码（codeload tarball + SHA256 校验），
#      解包到 third_party/lvgl/{src,lvgl.h,lv_version.h}，供 EasyEfiPkg/Library/LvglLib 编译。
#      镜像保持上游目录形状（src 里有 "../../lvgl.h" 相对引用，不能只搬 src/）。
#
# 用法:
#   fetch.sh                        正常拉取（已有 src/.pin 命中则跳过）
#   fetch.sh --force                忽略已有 src/，强制重拉
#   fetch.sh --from-file <tar.gz>   用本地 tarball 副本安装（构建服务器无外网时的主路径）
#   fetch.sh --proxy <url>          curl 走代理（Windows 侧一般为 socks5h://127.0.0.1:10808）
#   环境变量 LVGL_FETCH_PROXY 等价于 --proxy。
#
# 锁定记录见 docs/pins/S22-lvgl.md：tag→commit SHA 为权威锁定，tarball SHA256
# 为完整性校验（GitHub 若重生成 tarball 导致哈希漂移，以 commit 为准并更新记录）。
# 幂等：src/.pin 命中锁定 commit 则直接退出；--force 重拉。
# 上游源码保持 PRISTINE（零补丁），需要改动时走 docs/pins 记录 + leader 评审。
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PIN_TAG="v9.2.2"
PIN_COMMIT="7f07a129e8d77f4984fff8e623fd5be18ff42e74"   # annotated tag 指向的 commit
PIN_TAG_OBJ="c98ab243621a2a948674da5339c15da88832f928"  # tag 对象本身（git cat-file 可核对）
TARBALL_SHA256="8a5e30223fd5b08cdeccb060f45b37a29868d6b1fdfc5bdbdf0dd89aaefb5a0e"
URL="https://codeload.github.com/lvgl/lvgl/tar.gz/refs/tags/${PIN_TAG}"
SRC_C_COUNT=311   # 锁定版本 src/ 下 .c 文件数，解包后自检（防止半截解包/树被手改）
PROXY="${LVGL_FETCH_PROXY:-}"
FORCE=0
FROM_FILE=""

while [[ $# -gt 0 ]]; do
  case "$1" in
    --force) FORCE=1; shift ;;
    --from-file) FROM_FILE="${2:-}"; shift 2 ;;
    --proxy) PROXY="${2:-}"; shift 2 ;;
    -h|--help) sed -n '2,15p' "${BASH_SOURCE[0]}"; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

if [[ -f "$DIR/src/.pin" ]] && grep -q "$PIN_COMMIT" "$DIR/src/.pin"; then
  if [[ $FORCE == 0 && -z "$FROM_FILE" ]]; then
    echo "src already at pin ${PIN_TAG} (${PIN_COMMIT:0:12}) — use --force to re-fetch"
    exit 0
  fi
fi

if command -v sha256sum >/dev/null 2>&1; then SHA256=(sha256sum)
elif command -v shasum >/dev/null 2>&1; then SHA256=(shasum -a 256)
else echo "need sha256sum or shasum for integrity check" >&2; exit 1; fi

# 归档成员清单先落到临时文件再查：set -o pipefail 下 `tar -tzf | head` 会让
# tar 收到 SIGPIPE 而以 141 退出，整脚本被 set -e 干掉（实测踩过）。
TMP="$(mktemp -d)"
cleanup() { [[ -n "$TMP" ]] && rm -rf "$TMP"; }
trap cleanup EXIT

TARBALL=""
if [[ -n "$FROM_FILE" ]]; then
  [[ -f "$FROM_FILE" ]] || { echo "no such tarball: $FROM_FILE" >&2; exit 1; }
  TARBALL="$FROM_FILE"
  echo "using local tarball: $TARBALL"
else
  TARBALL="$TMP/lvgl-${PIN_TAG}.tar.gz"
  CURL=(curl -fSL --retry 3 --retry-delay 5 --max-time 900)
  # --proxy 直接吃 curl 的 scheme 形式（socks5h:// 或 http://），不做字符串切割
  [[ -n "$PROXY" ]] && CURL+=(--proxy "$PROXY")
  echo "fetching $URL"
  if ! "${CURL[@]}" -o "$TARBALL" "$URL"; then
    cat >&2 <<EOF
download failed (no egress?). offline path:
  1) Windows side:  curl -L --socks5-hostname 127.0.0.1:10808 -o lvgl-${PIN_TAG}.tar.gz "$URL"
  2) upload it:     scp lvgl-${PIN_TAG}.tar.gz <user>@<build-host>:~/   # 内网构建机，地址见本地 AGENTS.md（不入库）
  3) here:          bash third_party/lvgl/fetch.sh --from-file ~/lvgl-${PIN_TAG}.tar.gz
EOF
    exit 1
  fi
fi

echo "${TARBALL_SHA256}  ${TARBALL}" | "${SHA256[@]}" -c -

rm -rf "$DIR/src"
rm -f "$DIR/lvgl.h" "$DIR/lv_version.h" "$DIR/lv_conf_template.h" "$DIR/LICENCE.txt"
# 只解编译所需的部分：src/ 整树 + 根 lvgl.h/lv_version.h（src 里有 ../../lvgl.h
# 与 ../../../lvgl.h 的相对引用，根 lvgl.h 又 include lv_version.h，缺一个就断链）
# + lv_conf_template.h/LICENCE.txt（宏名核对与许可证留档，几 KB）。
# tests/ demos/ examples/ docs/ 不解：体积大且会污染 *.c 统计。
# 注意 codeload 对 refs/tags/v9.2.2 会重定向到 commit 归档，顶层目录名是
# lvgl-<commit SHA> 而不是 lvgl-<tag>，所以从归档里取，别硬编码。
LIST="$TMP/list.txt"
tar -tzf "$TARBALL" > "$LIST"
TOP="$(head -n 1 "$LIST" | cut -d/ -f1)"
for m in src lvgl.h lv_version.h lv_conf_template.h LICENCE.txt; do
  # 目录成员在 -t 输出里带尾斜杠（lvgl-xxx/src/），所以同时接受 "$TOP/src" 与 "$TOP/src/"
  grep -qE "^$TOP/$m(/|\$)" "$LIST" || { echo "member missing in tarball: $m" >&2; exit 1; }
done
tar -xzf "$TARBALL" -C "$DIR" --strip-components=1 \
  "$TOP/src" "$TOP/lvgl.h" "$TOP/lv_version.h" "$TOP/lv_conf_template.h" "$TOP/LICENCE.txt"

FOUND=$(find "$DIR/src" -name '*.c' | wc -l | tr -d ' ')
if [[ "$FOUND" != "$SRC_C_COUNT" ]]; then
  echo "unexpected .c count under src/: $FOUND (pin expects $SRC_C_COUNT)" >&2
  echo "keep the tree for inspection: $DIR/src" >&2
  exit 1
fi

{
  echo "repo: https://github.com/lvgl/lvgl"
  echo "tag: $PIN_TAG"
  echo "tag_object: $PIN_TAG_OBJ"
  echo "commit: $PIN_COMMIT"
  echo "tarball_sha256: $TARBALL_SHA256"
  echo "src_c_files: $FOUND"
  echo "fetched_utc: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
} > "$DIR/src/.pin"

echo "source ready: $DIR/src (${PIN_TAG} @ ${PIN_COMMIT:0:12}, ${FOUND} .c)"
echo "next: python3 scripts/gen-lvgl-sources.py   # regenerate LvglLib.inf [Sources]"

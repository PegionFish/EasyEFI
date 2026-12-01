#!/usr/bin/env bash
# S16: 完整镜像流水线（design §3.1/§3.2/§8）。
# 用法: mkimage.sh --out <img> --staging <dir> [--size-mb MB] [--esp-mb MB] [--size GB]
#   staging/P1、staging/P2、staging/P3 目录树分别拷入对应分区。
#   布局：P1/P2 = FAT32 ESP（默认各 64MiB，--esp-mb 可调）；P3 = NTFS（0700）吃掉剩余空间。
#   默认模板 384MiB（64+64+256）；P3 真实容量由刷盘脚本按 U 盘容量自适应扩展。
# 尺寸校验：staging/P3 内容 + 最小余量 <= 镜像尺寸（design F06，见 mkimage-inner.sh）。
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT=""; STAGING=""; SIZE_MB=384; ESP_MB=64
while [[ $# -gt 0 ]]; do case "$1" in
  --out) OUT="$2"; shift 2;; --staging) STAGING="$2"; shift 2;;
  --size-mb) SIZE_MB="$2"; shift 2;; --esp-mb) ESP_MB="$2"; shift 2;;
  --size) SIZE_MB=$(( $2 * 1024 )); shift 2;;
  *) echo "unknown $1" >&2; exit 2;; esac; done
[[ -n "$OUT" && -n "$STAGING" ]] || { echo "need --out --staging" >&2; exit 2; }
[[ -d "$STAGING/P1" && -d "$STAGING/P2" && -d "$STAGING/P3" ]] || { echo "staging needs P1/P2/P3 dirs" >&2; exit 2; }
docker run --rm --privileged \
  -e OUT="$OUT" -e STAGING="$STAGING" -e SIZE_MB="$SIZE_MB" -e ESP_MB="$ESP_MB" \
  -v "$ROOT":/work -w /work easyefi-build bash /work/scripts/mkimage-inner.sh

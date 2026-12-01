#!/usr/bin/env bash
# mkimage 容器内执行体（由 mkimage.sh 调用）。偏移 loop（Docker VM 无 loop 分区节点）。
set -euo pipefail
cd "${WORKDIR:-/work}"
# 布局尺寸（MiB）：
#   ESP_MB    = 每个 EFI 分区（P1 BOOTX64 / P2 BOOTAA64）大小
#   SIZE_MB   = 模板镜像总大小；P3 TOOLKIT 吃掉剩下的全部空间
#   P3_MIN_MB = P3 内容之外的最小余量；资料区真实容量由刷盘阶段按 U 盘容量扩展
SIZE_MB="${SIZE_MB:-${SIZE_GB:+$((SIZE_GB * 1024))}}"
SIZE_MB="${SIZE_MB:-384}"
ESP_MB="${ESP_MB:-64}"
P3_MIN_MB="${P3_MIN_MB:-16}"
# 尺寸校验（F06）：P3 内容 + 最小余量 <= 总尺寸 - 2*ESP - GPT/对齐开销
P3_KB=$(du -sk "$STAGING/P3" | cut -f1)
NEED_MB=$(( P3_KB / 1024 + P3_MIN_MB ))
AVAIL_MB=$(( SIZE_MB - 2 * ESP_MB - 2 ))
if (( NEED_MB > AVAIL_MB )); then
  echo "ERROR: image ${SIZE_MB}MiB too small: P3 content $((P3_KB/1024))MiB + ${P3_MIN_MB}MiB margin needs ${NEED_MB}MiB, have ${AVAIL_MB}MiB (ESP ${ESP_MB}MiB x2)" >&2
  exit 1
fi
truncate -s "${SIZE_MB}M" "$OUT"
sgdisk -Z "$OUT" >/dev/null
sgdisk -n 1:1M:+"${ESP_MB}M" -t 1:EF00 -c 1:BOOTX64 \
       -n 2:0:+"${ESP_MB}M" -t 2:EF00 -c 2:BOOTAA64 \
       -n 3:0:0        -t 3:0700 -c 3:TOOLKIT "$OUT" >/dev/null
readarray -t PARTS < <(sgdisk -p "$OUT" | awk '/^ +[0-9]+ +[0-9]+/ {print $2, $3}')
mkloop() { # $1=partition index(0-based) -> echoes loop dev
  local st=${PARTS[$1]%% *} en=${PARTS[$1]##* }
  losetup -f --show -o $((st*512)) --sizelimit $(( (en-st+1)*512 )) "$OUT"
}
L1=$(mkloop 0); L2=$(mkloop 1); L3=$(mkloop 2)
cleanup() { for m in /mnt/p1 /mnt/p2 /mnt/p3; do umount $m 2>/dev/null || true; done
            for l in "$L1" "$L2" "$L3"; do losetup -d "$l" 2>/dev/null || true; done; }
trap cleanup EXIT
mkfs.vfat -F32 -n BOOTX64  "$L1" >/dev/null
mkfs.vfat -F32 -n BOOTAA64 "$L2" >/dev/null
mkfs.ntfs -f -L TOOLKIT    "$L3" >/dev/null
mkdir -p /mnt/p1 /mnt/p2 /mnt/p3
mount "$L1" /mnt/p1; mount "$L2" /mnt/p2; mount -t ntfs-3g "$L3" /mnt/p3
cp -r "$STAGING/P1/." /mnt/p1/
cp -r "$STAGING/P2/." /mnt/p2/
cp -r "$STAGING/P3/." /mnt/p3/
# .easyefi 卷标记（P3 发现用，design §5.2）
if [[ ! -f /mnt/p3/.easyefi ]]; then
  printf 'EasyEFI image v0.1\nbuild %s\n' "$(date -u +%Y%m%dT%H%M%SZ)" > /mnt/p3/.easyefi
fi
sync
umount /mnt/p1; umount /mnt/p2; umount /mnt/p3
echo "image ready: $OUT (${SIZE_MB}MiB, strict 3-partition, ESP ${ESP_MB}MiB x2, P3=$((P3_KB/1024))MiB content)"

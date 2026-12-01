#!/bin/bash
# flash-usb-macos.sh — EasyEFI 镜像写盘 + GPT 备份头迁移 + 分区级字节校验（macOS / 需 root）
# 用法: sudo /bin/bash flash-usb-macos.sh /dev/disk5
set -u
set -o pipefail

DEV="${1:-}"
[ "$DEV" = "/dev/disk5" ] || { echo "usage: $0 /dev/disk5"; exit 2; }
RAWDEV="/dev/rdisk5"
IMG="/Users/bob/EasyEFI/easyefi-integrated.img"
IMG_BYTES=""          # 实际大小由 stat 读取（模板尺寸可变）
IMG_SHA="${IMG_SHA:-}" # 可选：期望镜像 SHA-256，非空时强校验
LOG="/Users/bob/EasyEFI/.flash-usb.log"

log() { printf '[%s] %s\n' "$(date '+%H:%M:%S')" "$*" | tee -a "$LOG"; }
die() { log "FATAL: $*"; log "FLASH_RESULT=FAIL"; exit 1; }

: > "$LOG"
log "=== EasyEFI USB flash: dev=$DEV image=$IMG ==="

[ "$(id -u)" = "0" ] || die "must run as root (use sudo)"

info=$(diskutil info "$DEV" 2>/dev/null) || die "diskutil info $DEV failed"
printf '%s\n' "$info" | grep -qE 'Whole:.*Yes'          || die "target identity: not a whole disk"
printf '%s\n' "$info" | grep -qE 'Removable Media:.*Removable' || die "target identity: not removable"
printf '%s\n' "$info" | grep -qE 'Device Location:.*External'  || die "target identity: not external"
printf '%s\n' "$info" | grep -q 'USB' || die "target identity: not USB"
disk_bytes=$(printf '%s\n' "$info" | sed -n 's/.*Disk Size:.*(\([0-9][0-9]*\) Bytes).*/\1/p')
[ -n "${disk_bytes:-}" ] || die "cannot parse disk size"
log "OK: target $(printf '%s\n' "$info" | sed -n 's/^ *Disk Size: *//p') external USB ($DEV)"

[ -f "$IMG" ] || die "image missing: $IMG"
IMG_BYTES=$(stat -f %z "$IMG") || die "cannot stat image"
[ "$IMG_BYTES" -gt 0 ] || die "image empty: $IMG"
[ "$disk_bytes" -ge "$IMG_BYTES" ] || die "target too small: $disk_bytes bytes (image $IMG_BYTES)"
log "image $((IMG_BYTES / 1048576)) MiB"
if [ -n "$IMG_SHA" ]; then
  log "hashing image ($((IMG_BYTES / 1048576)) MiB)..."
  got=$(shasum -a 256 "$IMG" | awk '{print $1}') || die "sha256 failed"
  [ "$got" = "$IMG_SHA" ] || die "image sha256 mismatch: $got"
  log "OK: image sha256: $got"
else
  log "note: IMG_SHA not set, skip whole-image sha check"
fi

[ -c "$RAWDEV" ] || [ -b "$RAWDEV" ] || die "raw device $RAWDEV missing"

log "unmounting $DEV"
diskutil unmountDisk force "$DEV" >/dev/null 2>&1 || log "note: unmount reported failure (nothing mounted?)"

log "writing $IMG -> $RAWDEV ($((IMG_BYTES / 1048576)) MiB)"
dd if="$IMG" of="$RAWDEV" bs=4m || die "dd failed"
sync
log "OK: dd complete"

sleep 1
diskutil unmountDisk force "$DEV" >/dev/null 2>&1 || true
log "relocating backup GPT to end of disk"
printf 'x\ne\nw\ny\n' | gdisk "$RAWDEV" >/tmp/gdisk-flash.out 2>&1 || die "gdisk relocate failed"
tail -n 4 /tmp/gdisk-flash.out | sed 's/^/  /' | tee -a "$LOG"
log "OK: gdisk relocate done"

diskutil unmountDisk force "$DEV" >/dev/null 2>&1 || true
gt=$(gdisk -l "$RAWDEV" 2>&1) || die "gdisk -l failed"
printf '%s\n' "$gt" | tee -a "$LOG" | sed -n '1,25p'
want_last=$(( disk_bytes / 512 - 34 ))
printf '%s\n' "$gt" | grep -qE "last usable sector is $want_last" || die "backup GPT not at disk end (want $want_last)"
printf '%s\n' "$gt" | grep -q 'TOOLKIT'  || die "TOOLKIT partition missing"
printf '%s\n' "$gt" | grep -q 'BOOTX64'  || die "BOOTX64 partition missing"
printf '%s\n' "$gt" | grep -q 'BOOTAA64' || die "BOOTAA64 partition missing"
log "OK: GPT verified (last usable $want_last; BOOTX64/BOOTAA64/TOOLKIT present)"

# --- 分区级字节校验：dd 后各分区内容必须与镜像逐字节一致 ---
# 分区布局从镜像 GPT 现读（od 解析 LBA2 的分区项），不依赖固定模板尺寸。
img_part() {  # $1=镜像  $2=分区项索引(0-based) -> "first_sector last_sector"
  local img="$1" idx="$2" base=$(( 1024 + idx * 128 )) first last
  first=$(od -An -tu8 -j $(( base + 32 )) -N 8 "$img" 2>/dev/null | tr -d ' \n')
  last=$(od -An -tu8 -j $(( base + 40 )) -N 8 "$img" 2>/dev/null | tr -d ' \n')
  [ -n "$first" ] && [ -n "$last" ] || return 1
  printf '%s %s\n' "$first" "$last"
}
part_sha_bytes() {  # $1=文件或裸设备  $2=字节偏移  $3=字节长度
  dd if="$1" bs=512 skip=$(( $2 / 512 )) count=$(( $3 / 512 )) 2>/dev/null | shasum -a 256 | awk '{print $1}'
}

P_NAMES=(BOOTX64 BOOTAA64 TOOLKIT)
P_OFF=(); P_LEN=()
for i in 0 1 2; do
  spec=$(img_part "$IMG" "$i") || die "parse image GPT partition $((i+1)) failed"
  read -r fs_ fl_ <<< "$spec"
  P_OFF[$i]=$(( fs_ * 512 )); P_LEN[$i]=$(( (fl_ - fs_ + 1) * 512 ))
  log "image P$((i+1)) ${P_NAMES[$i]}: LBA $fs_..$fl_ (${P_LEN[$i]} bytes)"
done

# 注意：本脚本只把备份 GPT 迁到盘尾，不扩展 TOOLKIT 分区（macOS 本机没有 ntfsresize，
# 无法在线扩容 NTFS）。资料区要"吃满 U 盘"时请用 Windows 刷盘脚本
# .psacowork/flash-usb-win.ps1（扩展 P3 到盘尾 + Resize-Volume 在线扩容）。
p3_bytes=${P_LEN[2]:-0}
if [ "$p3_bytes" -gt 0 ] && [ $(( p3_bytes + 2097152 )) -lt "$disk_bytes" ]; then
  log "NOTE: TOOLKIT stays at $((p3_bytes / 1048576)) MiB (template size); use the Windows flash script for full-disk data partition"
fi

log "hashing image partitions (${P_NAMES[*]})..."
IMG_SHAS=()
for i in 0 1 2; do
  IMG_SHAS[$i]=$(part_sha_bytes "$IMG" "${P_OFF[$i]}" "${P_LEN[$i]}") || die "hash image P$((i+1)) failed"
done
log "OK: image partition sha256 ${IMG_SHAS[*]}"

for i in 0 1 2; do
  log "verifying partition $((i+1)) (${P_NAMES[$i]}) against image..."
  got=$(part_sha_bytes "$RAWDEV" "${P_OFF[$i]}" "${P_LEN[$i]}") || die "hash device P$((i+1)) failed"
  [ "$got" = "${IMG_SHAS[$i]}" ] || die "partition $((i+1)) (${P_NAMES[$i]}) MISMATCH: got $got want ${IMG_SHAS[$i]}"
  log "OK: partition $((i+1)) (${P_NAMES[$i]}) matches image"
done

log "=== ALL DONE ==="
diskutil list "$DEV" | tee -a "$LOG"
log "FLASH_RESULT=OK"

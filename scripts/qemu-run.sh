#!/usr/bin/env bash
# 原生 QEMU 运行器（macOS）。USB 挂盘走真实可移动介质 fallback 路径（design §9）。
# 用法: qemu-run.sh --arch x64|aa64 --image <img> [--timeout SEC] [--keys <file>]
#                   [--expect <patterns-file>] [--extra "qemu args"]
# serial 日志: <img>.serial.log；--expect 文件每行一个 grep -E 模式，全部命中=PASS。
# 固件: Homebrew QEMU 自带 edk2 blobs（x64=OVMF 分体 pflash；aa64=ArmVirtQemu）。
set -euo pipefail
ARCH=x64; IMG=""; TIMEOUT=180; KEYS=""; EXPECT=""; EXTRA=""
while [[ $# -gt 0 ]]; do case "$1" in
  --arch) ARCH="$2"; shift 2;; --image) IMG="$2"; shift 2;;
  --timeout) TIMEOUT="$2"; shift 2;; --keys) KEYS="$2"; shift 2;;
  --expect) EXPECT="$2"; shift 2;; --extra) EXTRA="$2"; shift 2;;
  *) echo "unknown arg: $1" >&2; exit 2;; esac; done
[[ -n "$IMG" && -f "$IMG" ]] || { echo "image required" >&2; exit 2; }
FW="${QEMU_FW_DIR:-/opt/homebrew/share/qemu}"
LOG="${IMG%.img}.serial.log"
: > "$LOG"
WORK=$(mktemp -d)
QMP="$WORK/qmp.sock"
cleanup() { [[ -n "${QPID:-}" ]] && kill "$QPID" 2>/dev/null || true; rm -rf "$WORK"; }
trap cleanup EXIT

if [[ "$ARCH" == x64 ]]; then
  # 固件文件名：macOS Homebrew（edk2-*）vs Fedora edk2-ovmf（OVMF_*）
  if [[ -f "$FW/edk2-x86_64-code.fd" ]]; then
    CODE="$FW/edk2-x86_64-code.fd"; VARSRC="$FW/edk2-i386-vars.fd"
  elif [[ -f "$FW/OVMF_CODE.fd" ]]; then
    CODE="$FW/OVMF_CODE.fd"; VARSRC="$FW/OVMF_VARS.fd"
  else
    FW=/usr/share/edk2/ovmf   # Fedora edk2-ovmf
    CODE="$FW/4M/OVMF_CODE_4M.fd"; VARSRC="$FW/4M/OVMF_VARS_4M.fd"
    [[ -f "$CODE" ]] || { CODE="$FW/OVMF_CODE.fd"; VARSRC="$FW/OVMF_VARS.fd"; }
  fi
  cp "$VARSRC" "$WORK/vars.fd"
  set -- qemu-system-x86_64 -machine q35 -m 2G -accel tcg,thread=multi \
    -drive if=pflash,format=raw,readonly=on,file="$CODE" \
    -drive if=pflash,format=raw,file="$WORK/vars.fd"
else
  # 固件：macOS Homebrew edk2-aarch64-code.fd vs Fedora edk2-aarch64 QEMU_EFI.fd
  [[ -d "$FW" ]] || FW=/usr/share/edk2/aarch64   # Fedora edk2-aarch64
  FWFILE="$FW/edk2-aarch64-code.fd"
  [[ -f "$FWFILE" ]] || FWFILE="$FW/QEMU_EFI.fd"
  # 加速器：Linux aarch64 宿主 KVM 优先，回退 TCG；macOS 用 hvf
  if [[ -w /dev/kvm ]]; then ACCEL="kvm"; CPU="host"; else ACCEL="tcg"; CPU="cortex-a57"; fi
  [[ -d /System/Library ]] && ACCEL="hvf"
  set -- qemu-system-aarch64 -machine virt -cpu "$CPU" -m 2G -accel "$ACCEL" \
    -bios "$FWFILE"
fi
set -- "$@" -drive id=stick,file="$IMG",format=raw,if=none \
  -device qemu-xhci -device usb-storage,drive=stick \
  -serial "file:$LOG" -qmp "unix:$QMP,server=on,wait=off" \
  -display none $EXTRA
# aa64 virt 无默认键盘（S07 实证），xhci 之后补 usb-kbd；x64 q35 自带 ps2-kbd 勿加
if [[ "$ARCH" != x64 ]]; then
  set -- "$@" -device usb-kbd
fi

"$@" & QPID=$!

if [[ -n "$KEYS" ]]; then
  python3 "$(dirname "$0")/qmp-keys.py" "$QMP" "$KEYS" &
fi

deadline=$(( $(date +%s) + TIMEOUT ))
ok=1
while (( $(date +%s) < deadline )); do
  if ! kill -0 "$QPID" 2>/dev/null; then break; fi
  if [[ -n "$EXPECT" ]]; then
    ok=1
    while IFS= read -r pat; do
      [[ -z "$pat" || "$pat" == \#* ]] && continue
      grep -Eq "$pat" "$LOG" || { ok=0; break; }
    done < "$EXPECT"
    (( ok )) && { echo "PASS: all expect patterns matched"; exit 0; }
  fi
  sleep 2
done
if [[ -n "$EXPECT" ]]; then
  echo "FAIL: timeout ${TIMEOUT}s; serial tail:" >&2
  tail -20 "$LOG" >&2
  exit 1
fi
echo "RUN COMPLETE (no expect file); serial: $LOG"

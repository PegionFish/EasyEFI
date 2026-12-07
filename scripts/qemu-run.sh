#!/usr/bin/env bash
# 原生 QEMU 运行器（macOS）。USB 挂盘走真实可移动介质 fallback 路径（design §9）。
# 用法: qemu-run.sh --arch x64|aa64 --image <img> [--timeout SEC] [--keys <file>]
#                   [--expect <patterns-file>] [--extra "qemu args"]
#                   [--mouse] [--gui] [--no-usb-kbd]
# serial 日志: <img>.serial.log；--expect 文件每行一个 grep -E 模式，全部命中=PASS。
# 固件: Homebrew QEMU 自带 edk2 blobs（x64=OVMF 分体 pflash；aa64=ArmVirtQemu）。
# --mouse: 追加 -device usb-mouse（默认不加，保持既有行为）；S22 GUI 指针注入用。
# --gui:   S22 图形 GUI 用——显式声明**一个**可 screendump 的帧缓冲
#          （x64=-vga std，aa64=-device ramfb），与 scripts/qemu-screenshot.py 的
#          已实证组合一致（docs/screenshots/*.png 即此组合抓的）。默认不加=旧行为。
# 环境变量（默认值即旧行为，仅为外部测试驱动服务）:
#   QEMU_QMP_SOCK  QMP socket 路径（默认 <mktemp>/qmp.sock）。设成固定路径后
#                  qemu-gui-smoke.sh / qemu-mouse.py 这类**旁路进程**才能连上注入；
#                  注意 QMP 是单客户端，别同时再传 --keys。
#   QEMU_DISPLAY   -display 取值（默认 none：QMP screendump 不依赖可见窗口；
#                  人肉盯屏用 gtk/sdl）。
set -euo pipefail
ARCH=x64; IMG=""; TIMEOUT=180; KEYS=""; EXPECT=""; EXTRA=""
MOUSE=0; USBKBD=1; GUI=0
while [[ $# -gt 0 ]]; do case "$1" in
  --arch) ARCH="$2"; shift 2;; --image) IMG="$2"; shift 2;;
  --timeout) TIMEOUT="$2"; shift 2;; --keys) KEYS="$2"; shift 2;;
  --expect) EXPECT="$2"; shift 2;; --extra) EXTRA="$2"; shift 2;;
  --mouse) MOUSE=1; shift;; --no-usb-kbd) USBKBD=0; shift;;
  --gui) GUI=1; shift;;
  *) echo "unknown arg: $1" >&2; exit 2;; esac; done
[[ -n "$IMG" && -f "$IMG" ]] || { echo "image required" >&2; exit 2; }
FW="${QEMU_FW_DIR:-/opt/homebrew/share/qemu}"
DPY="${QEMU_DISPLAY:-none}"
LOG="${IMG%.img}.serial.log"
: > "$LOG"
WORK=$(mktemp -d)
# QMP 路径可被外部驱动固定（QEMU_QMP_SOCK），否则沿用临时目录（旧行为）。
QMP="${QEMU_QMP_SOCK:-$WORK/qmp.sock}"
cleanup() { [[ -n "${QPID:-}" ]] && kill "$QPID" 2>/dev/null || true; rm -f "$QMP"; rm -rf "$WORK"; }
trap cleanup EXIT

if [[ "$ARCH" == x64 ]]; then
  # 固件文件名：macOS Homebrew（edk2-*）vs Fedora/Arch edk2-ovmf（OVMF_*）
  if [[ -f "$FW/edk2-x86_64-code.fd" ]]; then
    CODE="$FW/edk2-x86_64-code.fd"; VARSRC="$FW/edk2-i386-vars.fd"
  elif [[ -f "$FW/OVMF_CODE.fd" ]]; then
    CODE="$FW/OVMF_CODE.fd"; VARSRC="$FW/OVMF_VARS.fd"
  else
    # 分发版回退：Fedora（/usr/share/edk2/ovmf，4M 子目录可有可无）与
    # Arch（edk2-ovmf 包装在 /usr/share/edk2-ovmf/x64 与 /usr/share/edk2/x64，
    # 文件名带 .4m 后缀）。原先只列 Fedora，在 Arch 构建机上三条候选全不存在，
    # qemu 直接以 "Unable to change the VM state" 失败，看起来像镜像问题
    # （2026-12-08 x86_64 Arch 构建机 实测）。
    for cand in /usr/share/edk2-ovmf/x64 /usr/share/edk2/x64 /usr/share/edk2/ovmf /usr/share/edk2/ovmf/4M; do
      [[ -d "$cand" ]] || continue
      for cf in OVMF_CODE.4m.fd OVMF_CODE_4M.fd OVMF_CODE.fd OVMF.fd; do
        [[ -f "$cand/$cf" ]] || continue
        vf=${cf/CODE/VARS}; [[ "$cf" == OVMF.fd ]] && vf=OVMF_VARS.fd
        if [[ -f "$cand/$vf" ]]; then
          CODE="$cand/$cf"; VARSRC="$cand/$vf"; break 2
        elif [[ -f "$cand/OVMF_VARS.fd" ]]; then
          CODE="$cand/$cf"; VARSRC="$cand/OVMF_VARS.fd"; break 2
        fi
      done
    done
    [[ -n "${CODE:-}" && -f "$CODE" ]] || { echo "no x64 UEFI firmware found under the usual paths" >&2; exit 1; }
  fi
  cp "$VARSRC" "$WORK/vars.fd"
  # 加速器：x86_64 宿主且有 /dev/kvm 时用 KVM（启动从分钟级降到秒级），
  # 否则维持原有 tcg,thread=multi。两个条件都要：只判 -w /dev/kvm 不够——
  # 非 x86 宿主上 /dev/kvm 同样可写，但那个 kvm 模块不支持 x86 guest。
  # QEMU_DISPLAY=none 下 KVM 无窗口依赖，与原 tcg 路径行为一致。
  ACCEL64="tcg,thread=multi"
  [[ -w /dev/kvm && "$(uname -m)" == x86_64 ]] && ACCEL64="kvm"
  set -- qemu-system-x86_64 -machine q35 -m 2G -accel "$ACCEL64" \
    -drive if=pflash,format=raw,readonly=on,file="$CODE" \
    -drive if=pflash,format=raw,file="$WORK/vars.fd"
else
  # 固件：macOS Homebrew edk2-aarch64-code.fd vs 发行版 QEMU_EFI.fd
  # （Arch 的 edk2-aarch64 包装在 /usr/share/edk2/aarch64 与 /usr/share/edk2/aa64）。
  [[ -d "$FW" ]] || FW=/usr/share/edk2/aarch64
  FWFILE="$FW/edk2-aarch64-code.fd"
  [[ -f "$FWFILE" ]] || FWFILE="$FW/QEMU_EFI.fd"
  if [[ ! -f "$FWFILE" ]]; then
    for d in /usr/share/edk2/aarch64 /usr/share/edk2/aa64 /usr/share/qemu /usr/share/edk2-ovmf/aarch64; do
      for f in QEMU_EFI.fd edk2-aarch64-code.fd; do
        [[ -f "$d/$f" ]] && { FWFILE="$d/$f"; break 2; }
      done
    done
  fi
  [[ -f "$FWFILE" ]] || { echo "no aarch64 UEFI firmware found" >&2; exit 1; }
  # 加速器：KVM 只在**宿主本身就是 aarch64** 时可用于 aarch64 guest。
  # 旧判据只看 -w /dev/kvm，于是在 x86_64 构建机（/dev/kvm 存在且 666）上
  # 选成 `-accel kvm -cpu host`，qemu-system-aarch64 立刻失败；必须是
  # uname -m 双条件。回退 TCG 时 -cpu host 同样非法，得给 cortex-a57。
  if [[ -w /dev/kvm && "$(uname -m)" == aarch64 ]]; then ACCEL="kvm"; CPU="host"; else ACCEL="tcg"; CPU="cortex-a57"; fi
  [[ -d /System/Library ]] && ACCEL="hvf"
  set -- qemu-system-aarch64 -machine virt -cpu "$CPU" -m 2G -accel "$ACCEL" \
    -bios "$FWFILE"
fi
set -- "$@" -drive id=stick,file="$IMG",format=raw,if=none \
  -device qemu-xhci -device usb-storage,drive=stick \
  -serial "file:$LOG" -qmp "unix:$QMP,server=on,wait=off" \
  -display "$DPY" $EXTRA
# 输入/显示设备（必须排在 qemu-xhci 之后）。S22 修正旧注释：
#   * 键盘：x64 q35 的 PS/2 键盘在 OVMF 下**不驱动**（AGENTS.md「QEMU 按键注入要点」实证），
#     故两条架构路径统一加 usb-kbd；--no-usb-kbd 只用于回归定位。
#   * 鼠标：默认 -device usb-mouse（boot mouse），**不用 usb-tablet**——QEMU 侧
#     hid_mouse_handler 只发 REL，hid_tablet_handler 才发 ABS（QEMU v9.2.0 源码核实：
#     hw/input/hid.c hid_mouse_handler / hid_tablet_handler），而
#     ui/input.c qmp_input_send_event() 会先 qemu_input_find_handler(1<<type)，
#     无对应 handler 就整批报错且**一个都不发**。
#     ⇒ 只挂 usb-mouse 时 QMP 的 {"type":"abs"} 绝对定位不可用，指针注入必须
#       「先归零（送大负位移让 guest 夹到 0,0）再累加相对位移」；
#       scripts/qemu-mouse.py 用 query-input 探测能力，abs 可用走 abs、
#       否则自动退化为 rel 累加，故 --mouse 单设备即可跑通 G1–G4/G6；G5 才是对照实验。
#       若实测发现 OVMF 的 UsbMouseAbsolutePointerDxe 能认领 tablet（protocol=2）
#       并给出 0..1024 绝对窗口，可用 --extra "-device usb-tablet" 做对照实验；
#       该组合**未实测**，对照实验见 docs/gui-verification.md G5。
if (( USBKBD )); then
  set -- "$@" -device usb-kbd
fi
if (( MOUSE )); then
  set -- "$@" -device usb-mouse
fi
# 帧缓冲：arm virt 无默认 VGA（不挂设备则 OVMF 无 GOP，GUI 直接降级回 TUI）；
# x64 q35 默认即 std，显式声明保证**只有一个**可 screendump 的显示设备，
# 避免与 --extra 里再挂的 VGA 抢 GOP。--display none 不影响 QMP screendump
# （S18 的 docs/screenshots/*.png 就是 none + screendump 抓的）。
if (( GUI )); then
  if [[ "$ARCH" == x64 ]]; then
    set -- "$@" -vga std
  else
    set -- "$@" -device ramfb
  fi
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

#!/usr/bin/env bash
# S22: LVGL 图形 GUI 冒烟（服务器原生，需 sudo）——让「鼠标能点 + 中文能显示」有可重复证据。
#
# G1 流程：镜像副本 → 预置 launcher.json → QEMU(--gui --mouse) → 等引导标记 →
#          截屏 A → 指针归零 → 移到第 2 个条目 → 截屏 B → 点击 → 截屏 C →
#          QMP quit → 挂 P3 读 .easyefi/logs/easyefi-<N>.log → 断言命中项 →
#          合并证据转录 → 按 --expect 的 grep -E 模式判 PASS/FAIL。
#
# 用法: sudo bash scripts/qemu-gui-smoke.sh --arch aa64|x64 [--image IMG]
#          [--workdir DIR] [--timeout SEC] [--scene g0|g1] [--actions FILE]
#          [--expect FILE] [--keep]
#
# 前置（AGENTS.md 记录的服务器事实）:
#   * Fedora aarch64 构建机（内网地址见本地 AGENTS.md，不入库），qemu-system-{aarch64,x86_64} + edk2 固件 +
#     python3 + ntfs-3g + losetup；AA64 走 KVM（秒级），X64 走 TCG（约 2 分钟）。
#   * workdir **必须在 /home 下**（/tmp 被 AppImage 挂载占满）→ 默认 /home/bob/etest。
#   * QEMU 对镜像有**独占写锁**：先 killtest.sh 清残留，且**绝不**直接跑模板镜像
#     （污染日志 + 并发秒死）——本脚本一律先 cp 副本（qemu-itest.py 同款做法）。
#   * P3 是 NTFS，挂载/losetup 需 root；脚本假定整体以 sudo 运行（不逐个命令加 sudo）。
#   * QMP 单客户端：截屏/注入期间不要再跑 qemu-run.sh --keys 或 qemu-itest.py。
#
# 断言策略（为什么不是串口 grep）：GUI 是 GOP 自绘，图形模式下 ConOut 文本不再
#   反映屏幕内容，「串口有字」≠「屏幕对」。因此主判据 = 截屏像素统计
#   （非全屏同色 / 帧间脏区 / 区域墨量证明有 CJK 笔画 / 预期色块存在），
#   交叉判据 = P3 上的 LogLib 埋点（证明**点中的确实是第 2 项**）。
#   两类判据的证据行都由 qemu-mouse.py / 本脚本打印，合并进 evidence-<arch>.log，
#   tests/expect/gui-<arch>.txt 的模式就打在它上面。
#
# 已知不确定项（首次上服务器要实测微调，见 docs/gui-verification.md 第 4 节）:
#   * 条目坐标用**屏幕分数**（GUI_ROW0_Y/GUI_ROW_H/GUI_ITEM_X），需按实际 LVGL 布局校；
#   * 引导标记默认 "FS2:"（ntfs 驱动 load + map -r 后、Launcher 之前必然出现），
#     若 GUI 化后连这段文本都不走串口，用 --timeout/GUI_SETTLE 兜底或改 GUI_MARKER；
#   * 点击命中项的日志关键字取决于 LVGL 流的埋点约定（本脚本按 [EXEC]/[FM]/[S12]
#     与 S21 语义断言，并要求 GUI 流补一条 "GUI pointer" 行，未补则该项 FAIL 属预期）。
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ARCH=""; IMG=""; WORKDIR="${EASYEFI_TEST_WORKDIR:-/home/bob/etest}"; TIMEOUT=300
SCENE=g1; ACTIONS=""; EXPECT=""; KEEP=0
# 菜单条目几何（分数，待服务器按 LVGL 实际布局校准）
GUI_ITEM_X="${GUI_ITEM_X:-0.30}"
GUI_ROW0_Y="${GUI_ROW0_Y:-0.18}"
GUI_ROW_H="${GUI_ROW_H:-0.055}"
GUI_MARKER="${GUI_MARKER:-FS2:}"
GUI_SETTLE="${GUI_SETTLE:-}"

while [[ $# -gt 0 ]]; do case "$1" in
  --arch) ARCH="$2"; shift 2;; --image) IMG="$2"; shift 2;;
  --workdir) WORKDIR="$2"; shift 2;; --timeout) TIMEOUT="$2"; shift 2;;
  --scene) SCENE="$2"; shift 2;; --actions) ACTIONS="$2"; shift 2;;
  --expect) EXPECT="$2"; shift 2;; --keep) KEEP=1; shift;;
  -h|--help) sed -n '1,40p' "$0"; exit 0;;
  *) echo "unknown arg: $1" >&2; exit 2;; esac; done
[[ "$ARCH" == aa64 || "$ARCH" == x64 ]] || { echo "need --arch aa64|x64" >&2; exit 2; }
[[ -n "$IMG" ]] || IMG="$ROOT/easyefi-integrated.img"
[[ -f "$IMG" ]] || { echo "镜像不存在: $IMG" >&2; exit 2; }
[[ -z "$ACTIONS" || -f "$ACTIONS" ]] || { echo "动作脚本不存在: $ACTIONS" >&2; exit 2; }
[[ -n "$EXPECT" ]] || EXPECT="$ROOT/tests/expect/gui-$ARCH.txt"
EUID_OK=$(id -u); [[ "$EUID_OK" == 0 ]] || echo "WARN: 未以 root 运行（losetup/mount 会失败）——按 AGENTS.md 用 sudo 跑" >&2
for need in "qemu-system-$([[ $ARCH == x64 ]] && echo x86_64 || echo aarch64)" python3 losetup; do
  command -v "$need" >/dev/null 2>&1 || { echo "缺少工具: $need" >&2; exit 2; }
done
command -v ntfs-3g >/dev/null 2>&1 || command -v mount.ntfs-3g >/dev/null 2>&1 || \
  echo "WARN: 无 ntfs-3g，P3 日志交叉验证会被跳过（见 scripts/build-ntfs3g.sh）" >&2

WORK="$WORKDIR/gui-$ARCH"
[[ "$WORKDIR" == /* && ${#WORKDIR} -ge 4 && "$ARCH" == ???? ]] || {
  echo "FATAL: workdir 看着不对（$WORKDIR），拒绝 rm -rf" >&2; exit 2; }
rm -rf "$WORK"; mkdir -p "$WORK/shots"
IMGCPY="$WORK/gui-$ARCH.img"
SERIAL="$WORK/gui-$ARCH.serial.log"        # = qemu-run.sh 的 ${IMG%.img}.serial.log
QMP="$WORK/qmp.sock"
EV="$WORK/evidence-$ARCH.log"
ACT="$WORK/$SCENE.actions.txt"
[[ "$WORK" == /home/* || "$WORK" == /Users/* ]] || \
  echo "WARN: workdir 不在 /home 下（AGENTS.md 记录 /tmp 会被 AppImage 挂载占满）" >&2

echo "== EasyEFI GUI 冒烟 arch=$ARCH scene=$SCENE work=$WORK =="
# ---------- QEMU 独占写锁：先清残留（pkill -f 会自匹配 ssh 命令行 → 用 killtest.sh）
bash "$ROOT/scripts/killtest.sh" >/dev/null 2>&1 || true
[[ "${EASYEFI_SKIP_COPY:-0}" == 1 ]] || cp "$IMG" "$IMGCPY"
[[ -f "$IMGCPY" ]] || { echo "镜像副本失败: $IMGCPY（磁盘/权限？）" >&2; exit 2; }

# ---------- P3 挂载工具（同 qemu-itest.py mount_p3 语义） ----------
p3_mount() {   # $1=ro|rw
  local mode="$1" loop
  umount "$WORK/mnt" 2>/dev/null || true
  losetup -j "$IMGCPY" 2>/dev/null | cut -d: -f1 | xargs -r -n1 losetup -d 2>/dev/null
  loop=$(losetup -f --show -P "$IMGCPY") || { echo "losetup 失败" >&2; return 1; }
  local i=0; while [[ ! -b "${loop}p3" && $i -lt 20 ]]; do partprobe "$loop" 2>/dev/null; sleep 0.3; i=$((i+1)); done
  [[ -b "${loop}p3" ]] || { echo "分区节点 ${loop}p3 未出现（-P 未生效？）" >&2; losetup -d "$loop" 2>/dev/null; return 1; }
  mkdir -p "$WORK/mnt"
  local opts=""; [[ "$mode" == ro ]] && opts="-o ro"
  if ! mount -t ntfs-3g $opts "${loop}p3" "$WORK/mnt" >/dev/null 2>&1; then
    echo "挂载 P3 失败（ntfs-3g?）: ${loop}p3" >&2; losetup -d "$loop" 2>/dev/null; return 1
  fi
  P3LOOP="$loop"; return 0
}
p3_umount() {
  umount "$WORK/mnt" 2>/dev/null || true
  [[ -n "${P3LOOP:-}" ]] && losetup -d "$P3LOOP" 2>/dev/null
  P3LOOP=""
}

# ---------- 预置精简 launcher.json（1 个 probe 项 → 菜单行2=FileManager，行3=Editor） ----------
# 与 qemu-itest.py 的 TEST_JSON 同构：skip_timeout=0 免自动启动抢输入；probe 项让
# 行 1 是安全目标（boot:menu），真正被点击验证的是行 2 的 FileManager。
if p3_mount rw; then
  cat > "$WORK/mnt/launcher.json" <<'JSON'
{
  "title": "EasyEFI GUI Test",
  "version": "1.0.0",
  "skip_timeout": 0,
  "items": [
    { "id": "probe", "name": "Probe (boot menu)",
      "arch": ["x64", "aarch64"], "action": "boot", "path": "boot:menu" }
  ]
}
JSON
  sync; p3_umount
  echo "SEEDED launcher.json (probe item; row2=FileManager row3=Editor)"
else
  echo "FAIL: 无法写 launcher.json（P3 挂载失败）" | tee "$EV"
  exit 1
fi

# ---------- 动作脚本（交给 scripts/qemu-mouse.py 的命令语言） ----------
row_y() { awk -v r0="$GUI_ROW0_Y" -v rh="$GUI_ROW_H" -v n="$1" 'BEGIN{printf "%.3f", r0 + (n-1)*rh}'; }
R1=$(row_y 1); R2=$(row_y 2); R3=$(row_y 3)
if [[ -n "$ACTIONS" ]]; then
  cp "$ACTIONS" "$ACT"
elif [[ "$SCENE" == g0 ]]; then
  cat > "$ACT" <<EOF
# g0：只看画面（人工核字形/配色时用；证据仅一张 shot）
shot:SHOTS/g0-boot.ppm|boot
assert:nonuniform:g0,0.98
quit
EOF
else
  cat > "$ACT" <<EOF
# g1：启动进 GUI 菜单 → 截屏 → 鼠标点第 2 项 → 再截屏 →（脚本外）读 P3 日志
# 几何：x=$GUI_ITEM_X 行1 y=$R1 行2 y=$R2 行3 y=$R3（分数，待实测校准）
wait:1000
shot:SHOTS/g1-menu1.ppm|menu1           # A 帧：菜单已渲染
assert:nonuniform:g1-menu-nonuniform,0.98   # 非全屏同色 = GUI 真的在画
assert:ink:g1-title-cjk,0.04,0.02,0.70,0.10,1.0,8   # 标题/条目带区有笔画（中文渲染）
home                                    # rel 通道归零（无 abs 能力时的前提）
movep:$GUI_ITEM_X,$R2                   # 移到第 2 项（FileManager 行）
shot:SHOTS/g1-hover2.ppm|hover2         # B 帧：指针焦点/高亮应落在该行
assert:changed:g1-hover-dirty,0.05      # A→B 有脏区 = 指针事件进了应用
click:left,150                          # 点击
wait:4000                               # 等子应用启动（ExecEfi 全链路，X64 TCG 慢）
shot:SHOTS/g1-after-click.ppm|after2    # C 帧：应切到 FM 画面
assert:changed:g1-click-action,0.5      # B→C 大面积变化 = 点击真的触发跳转
quit                                    # 优雅停机：释放镜像写锁后才能挂 P3
EOF
fi
sed -i "s|SHOTS/|$WORK/shots/|g" "$ACT"
echo "-- actions ($ACT) --"; cat "$ACT"

: > "$EV"
{
  echo "GUI-SMOKE arch=$ARCH scene=$SCENE image=$IMGCPY expect=$EXPECT"
  echo "GUI-SMOKE geometry x=$GUI_ITEM_X row1=$R1 row2=$R2 row3=$R3 marker=$GUI_MARKER"
} >> "$EV"

# ---------- 起 QEMU（qemu-run.sh 负责固件/加速器/设备组合，QMP 路径固定便于旁路注入） ----------
QEMU_RUN_OUT="$WORK/qemu-run.out"
QEMU_QMP_SOCK="$QMP" bash "$ROOT/scripts/qemu-run.sh" \
    --arch "$ARCH" --image "$IMGCPY" --gui --mouse --timeout "$TIMEOUT" \
    > "$QEMU_RUN_OUT" 2>&1 &
RUNPID=$!
echo "qemu-run.sh pid=$RUNPID qmp=$QMP serial=$SERIAL"
sleep 3
if ! kill -0 "$RUNPID" 2>/dev/null; then
  echo "FAIL: qemu-run.sh 立刻退出（QEMU 抢不到镜像写锁？参数不被支持？）" | tee -a "$EV"
  tail -15 "$QEMU_RUN_OUT" 2>/dev/null | sed 's/^/QEMU-| /' | tee -a "$EV"
  exit 1
fi
grep -q "unknown arg" "$QEMU_RUN_OUT" 2>/dev/null && {
  echo "FAIL: qemu-run.sh 不认本脚本传的参数（--gui/--mouse 需要 S22 版脚本）" | tee -a "$EV"; exit 1; }

# ---------- 等引导标记（GUI 接管后 ConOut 文本不再反映屏幕，标记只用于「已过引导阶段」） ----------
deadline=$(( $(date +%s) + TIMEOUT ))
hit=0
while [[ $(date +%s) -lt $deadline ]]; do
  kill -0 "$RUNPID" 2>/dev/null || break
  [[ -f "$SERIAL" ]] && grep -q "$GUI_MARKER" "$SERIAL" 2>/dev/null && { hit=1; break; }
  sleep 2
done
if [[ $hit -ne 1 ]]; then
  echo "FAIL: ${TIMEOUT}s 内串口没出现标记 '$GUI_MARKER'（QEMU 或引导本身失败，非 GUI 问题）" | tee -a "$EV"
  tail -25 "${SERIAL:-/dev/null}" 2>/dev/null | sed 's/^/SERIAL| /' | tee -a "$EV"
  kill "$RUNPID" 2>/dev/null; bash "$ROOT/scripts/killtest.sh" >/dev/null 2>&1 || true
  echo "EVIDENCE $EV"; exit 1
fi
SETTLE="${GUI_SETTLE:-$([[ $ARCH == x64 ]] && echo 25 || echo 8)}"   # X64 TCG 慢：等 LVGL 首帧
echo "MARKER ok ('$GUI_MARKER'); settle ${SETTLE}s (LVGL 初始化/首帧)" | tee -a "$EV"
sleep "$SETTLE"

# ---------- 注入 + 截屏像素断言 ----------
python3 "$ROOT/scripts/qemu-mouse.py" --qmp "$QMP" --script "$ACT" \
    --outdir "$WORK/shots" --settle-ms "${GUI_SETTLE_MS:-60}" 2>&1 | tee "$WORK/mouse.out"
MOUSE_RC=${PIPESTATUS[0]}
grep -E '^(GUI-PLAN|GUI-EVIDENCE|GUI-STATS|GUI-ASSERT|GUI-SUMMARY)' "$WORK/mouse.out" >> "$EV"
echo "GUI-TOOL name=qemu-mouse ok=$([[ $MOUSE_RC -eq 0 ]] && echo 1 || echo 0) rc=$MOUSE_RC" >> "$EV"

# ---------- 等 QEMU 退出（动作脚本末尾的 quit；没退就 killtest 兜底） ----------
i=0; while kill -0 "$RUNPID" 2>/dev/null && [[ $i -lt 30 ]]; do sleep 1; i=$((i+1)); done
if kill -0 "$RUNPID" 2>/dev/null; then
  echo "WARN: qemu-run.sh 包装进程仍在（--timeout 未到期），强制清理" | tee -a "$EV"
  kill "$RUNPID" 2>/dev/null; bash "$ROOT/scripts/killtest.sh" >/dev/null 2>&1 || true
fi

# ---------- 串口侧引导事实（GUI 化后串口不再反映屏幕，只证明引导阶段本身走通） ----------
serial_has() { [[ -f "$SERIAL" ]] && grep -Eq "$1" "$SERIAL"; }
BOOT_ASSERTS='bds_start	BdsDxe: starting Boot
shell_banner	UEFI Interactive Shell
p3_mapped	MARKER ok'
while IFS=$'\t' read -r name pat; do
  [[ -z "${name:-}" ]] && continue
  if serial_has "$pat" || grep -q "$pat" "$EV"; then
    echo "BOOT-ASSERT name=$name ok=1 pattern=$pat" >> "$EV"
  else
    echo "BOOT-ASSERT name=$name ok=0 pattern=$pat" >> "$EV"
  fi
done <<< "$BOOT_ASSERTS"
tail -20 "${SERIAL:-/dev/null}" 2>/dev/null | tr -d '\r' | sed 's/^/SERIAL| /' >> "$EV"

# ---------- P3 日志交叉验证：到底点中了哪一项（主证据，串口文本已不可信） ----------
if p3_mount ro; then
  LOGDIR=""
  for cand in ".easyefi/logs" ".easyefi-logs"; do
    [[ -d "$WORK/mnt/$cand" ]] && { LOGDIR="$cand"; break; }
  done
  newest=$(ls -1 "$WORK/mnt/$LOGDIR" 2>/dev/null | grep -E '^easyefi-[0-9]+\.log$' | sort -t- -k2 -n | tail -1)
  if [[ -n "$newest" ]]; then
    cp "$WORK/mnt/$LOGDIR/$newest" "$WORK/p3-log.txt"
    echo "P3-LOG dir=$LOGDIR file=$newest bytes=$(wc -c < "$WORK/p3-log.txt")" >> "$EV"
    sed -n 's/^/P3LOG| /p' "$WORK/p3-log.txt" > "$WORK/p3-log.dump.txt"
    # name<TAB>ERE —— 与 GUI 流的埋点约定对齐（LogOps.h 行格式：[+s.ms][Tag] 消息）
    ASSERTS='port_ready	LVGLP.*port ready
gop_mode	LVGL.*gop ok
launcher_start	LAUNCH.*Launcher start
exec_chain	EXEC.*step4 LoadImage
fm_started	FM.*FM start
pointer_hit	(LVGLI|GUI).*pointer|pointer.*hit|LAUNCH.*GUI click'
    while IFS=$'\t' read -r name pat; do
      [[ -z "${name:-}" ]] && continue
      if grep -Eq "$pat" "$WORK/p3-log.txt"; then
        echo "LOG-ASSERT name=$name ok=1 line=$(grep -Em1 "$pat" "$WORK/p3-log.txt" | tr -d '\r')" >> "$EV"
      else
        echo "LOG-ASSERT name=$name ok=0 pattern=$pat" >> "$EV"
      fi
    done <<< "$ASSERTS"
  else
    echo "LOG-ASSERT name=any_log ok=0 note=无 easyefi-N.log（LogInit 失败或 P3 不可达）" >> "$EV"
  fi
  p3_umount
else
  echo "LOG-ASSERT name=mount ok=0 note=P3 挂载失败，日志交叉验证跳过" >> "$EV"
fi

# ---------- 汇总 + 期望断言（打在合并证据转录上） ----------
echo "GUI-SMOKE mouse_rc=$MOUSE_RC shots=$(ls -1 "$WORK/shots" | grep -c '\.ppm$')" >> "$EV"
{ echo "--- serial tail ---"; tail -15 "${SERIAL:-/dev/null}" 2>/dev/null; echo "--- qemu-run ---"; tail -5 "$QEMU_RUN_OUT" 2>/dev/null; } >> "$EV"
cp "$EV" "$WORK/../evidence-$ARCH.log" 2>/dev/null || true

rc=0
if [[ -f "$EXPECT" ]]; then
  echo "== expect $EXPECT =="
  while IFS= read -r pat; do
    [[ -z "$pat" || "$pat" == \#* ]] && continue
    if grep -Eq "$pat" "$EV"; then echo "  HIT  $pat"; else echo "  MISS $pat"; rc=1; fi
  done < "$EXPECT"
else
  echo "WARN: 期望文件不存在（$EXPECT），只输出证据不判 PASS"; rc=1
fi
[[ $rc -eq 0 ]] && echo "PASS: GUI $SCENE ($ARCH) 证据齐全 -> $EV" || echo "FAIL: GUI $SCENE ($ARCH)；看 $EV / $WORK/shots/*.ppm"
[[ $KEEP -eq 1 ]] && echo "(--keep) 中间产物留在 $WORK"
exit $rc

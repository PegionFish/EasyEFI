#!/usr/bin/env python3
"""EasyEFI QEMU 全功能交互测试驱动（服务器原生，sudo 运行）。

场景（单镜像副本上顺序执行）：
  T1  引导 + Launcher 菜单渲染（P3:OK）
  T2  ExecEfi 启动 FileManager（[S12] FileManager start = step1-5 全链路成功）
  T3  FM 卷列表 → 选卷 → 目录视图
  T4  F10 退出 FM → 回 Launcher（ConsoleRestore/TuiInvalidate）
  T5  ExecEfi 启动 Editor（[S13] Editor start）
  T6  ESC 退 Editor → 回 Launcher
  T7  QEMU 退出后 mount P3 验证 .easyefi/logs/easyefi-N.log 埋点

用法: sudo python3 qemu-itest.py --arch aa64 --image <img> [--timeout 240]
                                 [--workdir /home/bob/etest]
      S22 追加: --gui（挂鼠标+帧缓冲）/ --mouse-script <actions>
                （T1 后交给 scripts/qemu-mouse.py 做指针注入与截屏像素断言）
"""
import argparse, json, os, shutil, socket, subprocess, sys, time

PASS, FAIL = [], []

def mark(name, ok, note=""):
    (PASS if ok else FAIL).append(name)
    print(("PASS" if ok else "FAIL") + f" {name} {note}", flush=True)

# ---------- QMP ----------
class Qmp:
    def __init__(self, path):
        for _ in range(120):
            try:
                self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                self.s.connect(path)
                break
            except OSError:
                time.sleep(0.5)
        else:
            raise RuntimeError("QMP socket not ready")
        self.f = self.s.makefile("rb")
        json.loads(self.f.readline())          # greeting
        self.cmd("qmp_capabilities")

    def cmd(self, c, **args):
        self.s.sendall((json.dumps({"execute": c, "arguments": args}) + "\n").encode())
        while True:
            line = self.f.readline()
            if not line:
                raise RuntimeError("QMP closed")
            m = json.loads(line)
            if "return" in m or "error" in m:
                if "error" in m:
                    raise RuntimeError(m["error"])
                return m

    def key(self, *qcodes):
        self.cmd("send-key", keys=[{"type": "qcode", "data": k} for k in qcodes])

    def close(self):
        """释放 QMP 连接（QEMU 的 -qmp unix 同一时刻只接受一个客户端，
        旁路工具如 qemu-mouse.py 要用时必须先 close()，之后再 Qmp() 重连）。"""
        try:
            self.s.close()
        except OSError:
            pass

    def quit(self):
        try:
            self.cmd("quit")
        except Exception:
            pass

# ---------- 串口日志等待 ----------
def wait_log(log, patterns, timeout, offset):
    """等待 log 中 offset 之后出现全部 patterns；返回新 offset 或 -1。"""
    deadline = time.time() + timeout
    pats = [p.encode() for p in patterns]
    while time.time() < deadline:
        try:
            with open(log, "rb") as fh:
                fh.seek(offset)
                data = fh.read()
        except OSError:
            data = b""
        for p in pats:
            i = data.find(p)
            if i < 0:
                break
            offset += i + len(p)
            data = data[i + len(p):]
        else:
            return offset
        time.sleep(1)
    return -1

# ---------- 镜像 P3 挂载 ----------
def mount_p3(img, mnt):
    subprocess.run(["umount", mnt], capture_output=True)
    subprocess.run(["losetup", "-d", "/dev/loop-itest"], capture_output=True)
    r = subprocess.run(["losetup", "-f", "--show", "-P", img],
                       capture_output=True, text=True, check=True)
    loop = r.stdout.strip()          # 如 /dev/loop0
    os.makedirs(mnt, exist_ok=True)
    r = subprocess.run(["mount", "-t", "ntfs-3g", loop + "p3", mnt],
                       capture_output=True, text=True)
    if r.returncode != 0:
        subprocess.run(["losetup", "-d", loop], capture_output=True)
        raise RuntimeError("mount P3 failed: " + r.stderr)
    return loop

def umount_p3(mnt):
    subprocess.run(["umount", mnt], capture_output=True)
    r = subprocess.run(["losetup", "-j"], capture_output=True, text=True)
    for line in r.stdout.splitlines():
        if "loop-itest" in line or "easyefi-itest" in line:
            subprocess.run(["losetup", "-d", line.split(":")[0]], capture_output=True)

# ---------- QEMU 参数（对齐 qemu-run.sh） ----------
def qemu_args(arch, img, log, qmp_path, work, gui=False):
    if arch == "x64":
        fw = "/usr/share/edk2/ovmf"
        code, vars_ = f"{fw}/4M/OVMF_CODE_4M.fd", f"{fw}/4M/OVMF_VARS_4M.fd"
        if not os.path.isfile(code):
            code, vars_ = f"{fw}/OVMF_CODE.fd", f"{fw}/OVMF_VARS.fd"
        shutil.copy(vars_, f"{work}/vars.fd")
        base = ["qemu-system-x86_64", "-machine", "q35", "-m", "2G",
                "-accel", "tcg,thread=multi",
                "-drive", f"if=pflash,format=raw,readonly=on,file={code}",
                "-drive", f"if=pflash,format=raw,file={work}/vars.fd"]
    else:
        fw = "/usr/share/edk2/aarch64"
        fwfile = f"{fw}/edk2-aarch64-code.fd"
        if not os.path.isfile(fwfile):
            fwfile = f"{fw}/QEMU_EFI.fd"
        accel = "kvm" if os.access("/dev/kvm", os.W_OK) else "tcg"
        cpu = "host" if accel == "kvm" else "cortex-a57"
        base = ["qemu-system-aarch64", "-machine", "virt", "-cpu", cpu,
                "-m", "2G", "-accel", accel, "-bios", fwfile]
    dev = ["-device", "qemu-xhci", "-device", "usb-storage,drive=stick",
           "-device", "usb-kbd"]   # x64 q35 的 PS/2 OVMF 不驱动，统一走 USB 键盘
    if gui:
        # S22 GUI 场景（--gui / --mouse-script 隐含）：指针设备 + 可 screendump 的帧缓冲。
        #   * usb-mouse 而不是 usb-tablet：QEMU 侧只有 tablet 才发 ABS，OVMF 侧
        #     能认领绝对指针的前提未实测；qemu-mouse.py 探测到无 abs 通道时自动
        #     退化为「home + 相对位移累加」，故单挂 usb-mouse 即可注入。
        #   * 帧缓冲：arm virt 无默认 VGA（不挂则无 GOP，GUI 直接降级 TUI），挂
        #     ramfb（S18 的 docs/screenshots/*.png 即此组合抓的）；x64 q35 默认即
        #     std，这里显式声明保证**只有一个**显示设备。
        #   * 沿用 -display none：QMP screendump 不依赖可见窗口。
        dev += ["-device", "usb-mouse"]
        if arch == "x64":
            base += ["-vga", "std"]
        else:
            dev += ["-device", "ramfb"]
    return base + ["-drive", f"id=stick,file={img},format=raw,if=none"] + dev + \
        ["-serial", f"file:{log}", "-qmp", f"unix:{qmp_path},server=on,wait=off",
         "-display", "none"]

TEST_JSON = {
    "title": "EasyEFI Test", "version": "1.0.0", "skip_timeout": 0,
    "items": [{"id": "probe", "name": "Probe (boot menu)",
               "arch": ["x64", "aarch64"], "action": "boot", "path": "boot:menu"}],
}

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--arch", choices=["aa64", "x64"], required=True)
    ap.add_argument("--image", required=True)
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--workdir", default="/tmp/easyefi-itest")
    ap.add_argument("--gui", action="store_true",
                    help="S22: 挂 usb-mouse + 可截屏帧缓冲（配合 --mouse-script 自动开启）")
    ap.add_argument("--mouse-script", default=None,
                    help="S22: T1 之后把该动作脚本交给 scripts/qemu-mouse.py 跑"
                         "（指针注入 + screendump 像素断言），跑完再接回 T2..T6")
    a = ap.parse_args()

    work = a.workdir
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    img = f"{work}/test-{a.arch}.img"
    shutil.copy(a.image, img)
    log = f"{work}/serial-{a.arch}.log"
    qmp_path = f"{work}/qmp-{a.arch}.sock"
    mnt = f"{work}/mnt"
    gui = a.gui or bool(a.mouse_script)   # 有指针脚本就必须有帧缓冲/鼠标

    # 预置精简 launcher.json（1 个 probe 项 → FM=行2 / Editor=行3）
    dev = mount_p3(img, mnt)
    with open(f"{mnt}/launcher.json", "w") as fh:
        json.dump(TEST_JSON, fh, indent=2)
    subprocess.run(["sync"], check=True)
    umount_p3(mnt)

    open(log, "w").close()
    proc = subprocess.Popen(qemu_args(a.arch, img, log, qmp_path, work, gui))
    q = None
    off = 0
    try:
        q = Qmp(qmp_path)
        t = a.timeout

        # T1 菜单渲染
        off = wait_log(log, ["P3:OK"], t, off)
        mark("T1 boot+menu", off >= 0)
        if off < 0:
            raise RuntimeError("menu never rendered")
        time.sleep(8 if a.arch == "x64" else 2)   # X64 TCG 慢，等输入子系统就绪

        # S22 GUI 钩子：把指针注入 + 截屏像素断言交给 qemu-mouse.py。
        # QMP 是单客户端，必须先 close() 让出连接；脚本内若含 quit 则不再重连。
        if a.mouse_script:
            q.close()
            tool = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                "qemu-mouse.py")
            r = subprocess.run([sys.executable, tool, "--qmp", qmp_path,
                                "--script", a.mouse_script])
            mark("G0 mouse-script", r.returncode == 0, f"rc={r.returncode}")
            if proc.poll() is not None:          # 脚本里带了 quit：进程已退出
                raise RuntimeError("mouse-script 结束后 QEMU 已退出（含 quit？）")
            q = Qmp(qmp_path)

        # T2 ExecEfi → FileManager（Sel=0 probe → down=1 FM → ret）
        q.key("down"); time.sleep(1 if a.arch == "x64" else 0.5); q.key("ret")
        off = wait_log(log, ["[S12] FileManager start"], 180, off)
        mark("T2 exec FileManager", off >= 0)
        if off < 0:
            raise RuntimeError("FM not started")

        # T3 FM 目录视图 → down 光标移动（避开空目录 V 键守卫边界）
        off = wait_log(log, ["FS2:/"], 60, off)
        mark("T3a FM dir view", off >= 0)
        time.sleep(1)
        base = os.path.getsize(log)
        q.key("down"); time.sleep(2)
        grew = os.path.getsize(log) - base > 50
        mark("T3b FM cursor move", grew)

        # T4 V 回卷列表 → ESC 退出 FM（F10 在 USB 键盘路径不可靠）→ Launcher 重绘
        time.sleep(2); q.key("v"); time.sleep(3); q.key("esc")
        off = wait_log(log, ["P3:OK"], 180, off)
        mark("T4 back to launcher", off >= 0)
        if off < 0:
            raise RuntimeError("FM exit failed")
        time.sleep(8 if a.arch == "x64" else 2)

        # T5 ExecEfi → Editor（FM 退出后 Sel=1 FM 行 → down=2 Editor → ret）
        q.key("down"); time.sleep(1 if a.arch == "x64" else 0.5); q.key("ret")
        off = wait_log(log, ["[S13] Editor start"], 180, off)
        mark("T5 exec Editor", off >= 0)

        # T6 ESC 退 Editor → Launcher 重绘
        time.sleep(5); q.key("esc")
        off = wait_log(log, ["P3:OK"], 180, off)
        mark("T6 back to launcher", off >= 0)
        time.sleep(3)
    except Exception as e:
        mark("scenario-aborted", False, str(e))
    finally:
        if q:
            q.quit()
        try:
            proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            proc.kill()

    # T7 日志验证（设计路径 .easyefi/logs 或降级路径 .easyefi-logs）
    try:
        mount_p3(img, mnt)
        logdir = None
        for cand in (".easyefi/logs", ".easyefi-logs"):
            if os.path.isdir(f"{mnt}/{cand}"):
                logdir = cand
                break
        logs = sorted(os.listdir(f"{mnt}/{logdir}")) if logdir else []
        if logs:
            data = open(f"{mnt}/{logdir}/{logs[-1]}", "rb").read().decode("utf-8", "replace")
            has_exec = "ExecEfi" in data or "EXEC" in data
            has_launch = "LAUNCH" in data or "Launcher start" in data
            mark("T7a log exists", True, f"dir={logdir} file={logs[-1]} bytes={len(data)}")
            mark("T7b launcher log", has_launch)
            mark("T7c exec log", has_exec)
            shutil.copy(f"{mnt}/{logdir}/{logs[-1]}", f"{work}/easyefi-log-extract.log")
        else:
            mark("T7a log exists", False, "no log dir")
        umount_p3(mnt)
    except Exception as e:
        mark("T7 log verify", False, str(e))

    print(f"\n== RESULT {a.arch}: {len(PASS)} pass / {len(FAIL)} fail ==")
    if FAIL:
        print("FAILED:", ", ".join(FAIL))
        tail = open(log, "rb").read()[-3000:].decode("utf-8", "replace")
        print("--- serial tail ---\n" + tail)
        sys.exit(1)

if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""按键探针：FM 目录视图下逐键注入，对比串口反应，定位失效键。"""
import json, os, socket, subprocess, sys, time, shutil

WORK = "/tmp/easyefi-qprobe"
IMG = sys.argv[1] if len(sys.argv) > 1 else os.path.expanduser("~/EasyEFI/easyefi-integrated.img")

def qmp_cmd(s, f, cmd, **args):
    s.sendall((json.dumps({"execute": cmd, "arguments": args}) + "\n").encode())
    while True:
        m = json.loads(f.readline())
        if "return" in m or "error" in m:
            return m

def main():
    shutil.rmtree(WORK, ignore_errors=True)
    os.makedirs(WORK)
    log, qmp_path = f"{WORK}/serial.log", f"{WORK}/qmp.sock"
    open(log, "w").close()
    fw = "/usr/share/edk2/aarch64"
    fwfile = f"{fw}/edk2-aarch64-code.fd"
    if not os.path.isfile(fwfile):
        fwfile = f"{fw}/QEMU_EFI.fd"
    p = subprocess.Popen([
        "qemu-system-aarch64", "-machine", "virt", "-cpu", "host", "-m", "2G",
        "-accel", "kvm", "-bios", fwfile,
        "-drive", f"id=stick,file={IMG},format=raw,if=none",
        "-device", "qemu-xhci", "-device", "usb-storage,drive=stick",
        "-device", "usb-kbd",
        "-serial", f"file:{log}", "-qmp", f"unix:{qmp_path},server=on,wait=off",
        "-display", "none"])
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    for _ in range(120):
        try:
            s.connect(qmp_path); break
        except OSError: time.sleep(0.5)
    f = s.makefile("rb")
    json.loads(f.readline())
    qmp_cmd(s, f, "qmp_capabilities")

    # 等 FM 目录视图（手动导航：down+ret 进 FM）
    off = 0
    def wait(pat, timeout):
        nonlocal off
        dl = time.time() + timeout
        while time.time() < dl:
            data = open(log, "rb").read()[off:] if os.path.exists(log) else b""
            i = data.find(pat.encode())
            if i >= 0:
                off += i + len(pat.encode())
                return True
            time.sleep(1)
        return False

    wait("P3:OK", 180)
    time.sleep(2)
    qmp_cmd(s, f, "send-key", keys=[{"type": "qcode", "data": "down"}])
    time.sleep(0.5)
    qmp_cmd(s, f, "send-key", keys=[{"type": "qcode", "data": "ret"}])
    ok = wait("FS2:/", 60)
    print("FM dir view:", ok, flush=True)
    time.sleep(3)

    # 逐键探针
    for name in ["down", "v", "esc", "f10", "ret", "down"]:
        base = os.path.getsize(log)
        qmp_cmd(s, f, "send-key", keys=[{"type": "qcode", "data": name}])
        time.sleep(5)
        new = open(log, "rb").read()[base:]
        # 过滤纯空白/重复填充，取有信息量的尾部
        tail = new[-400:].decode("utf-8", "replace").replace("\r", "")
        print(f"=== key={name} newbytes={len(new)} ===", flush=True)
        print(tail[-200:], flush=True)

    qmp_cmd(s, f, "quit")
    p.wait(timeout=20)

if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""复刻 itest T3b+T4 精确序列：进 FM → ret 进 docs/ → v → esc，逐键 dump。"""
import json, os, socket, subprocess, sys, time, shutil

WORK = "/tmp/easyefi-qprobe2"
IMG = sys.argv[1]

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

    def key(name, dwell=4):
        base = os.path.getsize(log)
        qmp_cmd(s, f, "send-key", keys=[{"type": "qcode", "data": name}])
        time.sleep(dwell)
        new = open(log, "rb").read()[base:]
        tail = new[-350:].decode("utf-8", "replace").replace("\r", "")
        print(f"=== key={name} newbytes={len(new)} ===", flush=True)
        print(tail[-250:], flush=True)

    wait("P3:OK", 180)
    time.sleep(2)
    key("down", 1)
    key("ret", 4)          # 进 FM
    wait("FS2:/", 30)
    time.sleep(2)
    key("ret", 4)          # T3b: 进 docs/
    key("v", 4)            # T4: 卷列表
    key("esc", 4)          # T4: 退 FM
    key("down", 2)

    qmp_cmd(s, f, "quit")
    p.wait(timeout=20)

if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""X64 按键探针：OVMF + usb-kbd，Launcher 菜单逐键 dump。"""
import json, os, socket, subprocess, sys, time, shutil

WORK = "/tmp/easyefi-xprobe"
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
    fw = "/usr/share/edk2/ovmf"
    code, vars_ = f"{fw}/4M/OVMF_CODE_4M.fd", f"{fw}/4M/OVMF_VARS_4M.fd"
    if not os.path.isfile(code):
        code, vars_ = f"{fw}/OVMF_CODE.fd", f"{fw}/OVMF_VARS.fd"
    shutil.copy(vars_, f"{WORK}/vars.fd")
    p = subprocess.Popen([
        "qemu-system-x86_64", "-machine", "q35", "-m", "2G",
        "-accel", "tcg,thread=multi",
        "-drive", f"if=pflash,format=raw,readonly=on,file={code}",
        "-drive", f"if=pflash,format=raw,file={WORK}/vars.fd",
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
            time.sleep(2)
        return False

    def key(name, dwell=6):
        base = os.path.getsize(log)
        qmp_cmd(s, f, "send-key", keys=[{"type": "qcode", "data": name}])
        time.sleep(dwell)
        new = open(log, "rb").read()[base:]
        tail = new[-300:].decode("utf-8", "replace").replace("\r", "")
        print(f"=== key={name} newbytes={len(new)} ===", flush=True)
        print(tail[-220:], flush=True)

    ok = wait("P3:OK", 420)
    print("menu rendered:", ok, flush=True)
    time.sleep(5)          # 给 USB 键盘驱动充分时间
    key("down")
    key("down")
    key("ret", 10)

    qmp_cmd(s, f, "quit")
    p.wait(timeout=30)

if __name__ == "__main__":
    main()

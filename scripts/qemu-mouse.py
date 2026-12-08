#!/usr/bin/env python3
"""S22 GUI 指针注入 + 截屏像素断言（QMP 旁路客户端，纯 stdlib，服务器 sudo 运行）。

本脚本**不启动 QEMU**，只连接一个已在跑的 QEMU 的 QMP socket，做三件事：
  1) 指针/键盘注入（input-send-event / send-key）；
  2) 截屏（QMP screendump → PPM）+ 纯 stdlib 像素统计（色数 / 主色占比 /
     帧间脏区 / 区域墨量 / 指定色块计数）；
  3) 把判定打成机器可读的证据行，供 tests/expect/gui-*.txt 用 grep -E 断言。

为什么不再靠串口：LVGL GUI 是 GOP 自绘，图形模式下 ConOut 文本不再反映屏幕内容。
「鼠标点中了哪个条目」只能由 截屏像素（画了/变了）+ P3 上
`.easyefi\\logs\\easyefi-<N>.log` 埋点（点了什么）交叉证明；后者由
scripts/qemu-gui-smoke.sh 在 QEMU 退出后挂载读取。

典型用法（配合 qemu-run.sh --gui --mouse，QMP 路径用 QEMU_QMP_SOCK 固定）:
  QEMU_QMP_SOCK=/home/bob/etest/gui-aa64/qmp.sock bash scripts/qemu-run.sh \
      --arch aa64 --image /home/bob/etest/gui-aa64.img --gui --mouse --timeout 240 &
  sudo python3 scripts/qemu-mouse.py --qmp /home/bob/etest/gui-aa64/qmp.sock \
      --script /home/bob/etest/gui-aa64.actions.txt   # 或 --do 'home' --do 'movep:0.3,0.25'

命令语言（--script 文件每行一条 / --do 重复传参；行首 # 为注释；空行忽略）：
  home                      归零：连发大负位移让 guest 指针夹到 (0,0)——rel 累加定位的前提
  move:x,y                  像素坐标定位（abs 可用走 abs，否则 rel 累加）
  movep:fx,fy               同上，坐标是**屏幕分数** 0..1（分辨率无关，推荐）
  moveby:dx,dy              纯相对位移（仅 rel 通道）
  down:BTN / up:BTN         按下/抬起（left|middle|right|side|extra|front|back）
  click:BTN[,ms]            按下→ms（默认 --click-ms）→抬起
  drag:x1,y1>x2,y2[,BTN]    move → down → move → up
  wait:ms                   停 ms 毫秒
  key:NAME[+NAME...]        QMP send-key（GUI 里 ESC/RET 兜底，键名同 qmp-keys.py）
  shot:PATH[|LABEL]         screendump 存 PPM 并输出 GUI-STATS；记住分辨率与「上一帧」
  assert:nonuniform[:ID][,mindom]        非全屏同色：主色占比 < mindom（默认 0.98）
  assert:changed[:ID][,minpct]           与上一张 shot 比：脏区像素占比 > minpct（默认 0.5%）
  assert:ink[:ID],X0,Y0,X1,Y1[,minpct[,tol]]  矩形内非背景像素占比 > minpct（默认 1.0%，tol 8）
  assert:color[:ID],RRGGBB[,tol[,min]]   容差内该色像素数 >= min（默认 1）——预期色块存在
  quit                      QMP quit（优雅停机；镜像有独占写锁，退出后才能挂 P3）
  RECT/坐标里 <=1.5 的分量视为屏幕分数，否则视为像素。

证据行（grep 锚点）：
  GUI-PLAN / GUI-EVIDENCE / GUI-STATS / GUI-ASSERT id=<名> ok=0|1 / GUI-SUMMARY
退出码：0=全部断言通过，1=有断言失败，2=用法或环境错误（QMP 不可用等）。

QEMU 版本差异（本脚本自动探测 + 双向兜底，具体取值待服务器实测）：
  * input-send-event 参数形状：老版 `input`（单事件）/ 9.2+ `events`（批量）。
  * abs 事件载荷：老版复用 InputMoveEvent 的 dx/dy；新版用 axis/value。
  * 只挂 -device usb-mouse 时 QEMU 侧只有 REL handler，abs 发送必然被
    qemu_input_find_handler 拒（整批不发）——故 auto 模式探测到无 abs 能力时
    自动走「home + rel 累加」，这也是本脚本的默认可靠路径。
"""
import argparse
import json
import os
import socket
import sys
import tempfile
import time

BUTTONS = ("left", "middle", "right", "side", "extra", "front", "back")


def out(msg):
    print(msg, flush=True)


def die(msg, code=2):
    print("FATAL: " + msg, file=sys.stderr, flush=True)
    sys.exit(code)


class QmpError(Exception):
    pass


# ---------------------------------------------------------------- QMP 客户端
class Qmp:
    """最小 QMP 客户端：能力探测 + input-send-event 参数/载荷形状自适应。

    QEMU 的 `-qmp unix:...,server=on,wait=off` 同一时刻只接受**一个**客户端，
    所以 qemu-itest.py 这类长驻驱动必须在调用本脚本前先释放连接（见其
    --mouse-script 钩子）。断线重连在 _open()，命令级重试在 call()。
    """

    def __init__(self, path, connect_timeout=120.0, retries=3):
        self.path = path
        self.retries = max(1, int(retries))
        self.shape = "input"          # input-send-event 参数名：input | events
        self.abs_payload = "dxdy"     # abs 载荷：dxdy | axisvalue
        # rel 载荷：dxdy | axisvalue。**QEMU 11.1.4 实测**（2026-12-08，
        # x86_64 Arch 构建机）：`{"type":"rel","data":{"dx":..,"dy":..}}` 被 QAPI
        # 访问器拒掉——"Parameter 'events[0].data.axis' is missing"，即 rel 与 abs
        # 自 QEMU 10 起共用 axis/value 形态，rel 的 value 是**增量**。旧 dx/dy 形状
        # 保留为首次探测，失败即永久改用 axisvalue，避免每条位移都吃一次错误往返。
        self.rel_payload = "dxdy"
        self.has_abs = False
        self.version = "?"
        self.tables = None
        self.s = None
        self.f = None
        self._open(connect_timeout)
        self.probe()

    def _open(self, timeout):
        if not os.path.exists(self.path):
            raise QmpError(
                "QMP socket 不存在: %s\n"
                "  -> QEMU 必须以 -qmp unix:<path>,server=on,wait=off 启动；"
                "用 qemu-run.sh 时设 QEMU_QMP_SOCK=<path> 固定路径，"
                "否则 socket 落在它自己的 mktemp 目录里，旁路进程找不到。" % self.path)
        deadline = time.time() + timeout
        while True:
            try:
                s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                s.connect(self.path)
                self.s = s
                break
            except OSError:
                if time.time() >= deadline:
                    raise QmpError("QMP socket 连接超时 %.0fs: %s" % (timeout, self.path))
                time.sleep(0.5)
        self.s.settimeout(30.0)
        self.f = self.s.makefile("rb")
        hello = self.f.readline()
        if not hello:
            raise QmpError("QMP greeting 为空（%s 是 QMP 端口吗？）" % self.path)
        try:
            json.loads(hello)
        except ValueError:
            raise QmpError("QMP greeting 不可解析: %r" % hello[:120])
        self.call("qmp_capabilities")

    # ---- 底层调用 ----
    def call(self, cmd, **args):
        """执行一条 QMP 命令（跳过异步 event）；传输类异常重连重试。"""
        last = None
        for attempt in range(self.retries):
            try:
                return self._call_once(cmd, **args)
            except QmpError:
                raise                 # 协议级错误（命令不存在/参数不符）重试无意义
            except (OSError, ValueError) as e:
                last = e
                if attempt + 1 < self.retries:
                    print("WARN: QMP %s 传输失败(%s)，重连重试 %d/%d"
                          % (cmd, e, attempt + 1, self.retries), file=sys.stderr, flush=True)
                    self.close_quiet()
                    time.sleep(0.5)
                    self._open(30.0)
        raise QmpError("QMP %s 重试 %d 次后仍失败: %s" % (cmd, self.retries, last))

    def _call_once(self, cmd, **args):
        payload = {"execute": cmd}
        if args:
            payload["arguments"] = args
        self.s.sendall((json.dumps(payload) + "\n").encode())
        while True:
            line = self.f.readline()
            if not line:
                raise QmpError("QMP 连接被关闭（QEMU 已退出？）")
            try:
                msg = json.loads(line)
            except ValueError:
                continue
            if "return" in msg:
                return msg["return"]
            if "error" in msg:
                err = msg["error"]
                raise QmpError("%s -> %s: %s"
                               % (cmd, err.get("class"), err.get("desc")))

    def try_call(self, cmd, **args):
        """返回 (ok, 结果或错误文本)。"""
        try:
            return True, self.call(cmd, **args)
        except QmpError as e:
            return False, str(e)

    # ---- 能力探测 ----
    def probe(self):
        ok, ver = self.try_call("query-version")
        if ok:
            self.version = "%s.%s" % (ver.get("major"), ver.get("minor"))
        ok, cmds = self.try_call("query-commands")
        have = set(c.get("name") for c in cmds) if ok else set()
        for need in ("input-send-event", "screendump", "send-key"):
            if have and need not in have:
                raise QmpError("QMP 不支持 %s（QEMU 太旧或 monitor 不是 QMP）" % need)
        # input-send-event 的参数形状 + abs 载荷形状（query-qmp-schema 自省）
        ok, schema = self.try_call("query-qmp-schema")
        if ok:
            arg_type = None
            for ent in schema:
                if ent.get("meta-type") == "command" and ent.get("name") == "input-send-event":
                    arg_type = ent.get("arg-type")
                    break
            if arg_type:
                for ent in schema:
                    if ent.get("name") == arg_type and ent.get("meta-type") == "object":
                        names = [m.get("name") for m in ent.get("members", [])]
                        if "events" in names:
                            self.shape = "events"
                        elif "input" in names:
                            self.shape = "input"
                        break
            for ent in schema:
                if ent.get("meta-type") == "union" and ent.get("name") == "InputEvent":
                    for var in ent.get("variants", []):
                        if var.get("name") == "abs":
                            self.abs_payload = ("axisvalue"
                                                if "Axis" in (var.get("type") or "")
                                                else "dxdy")
        # abs 能力：query-input 的 handler 表里有没有 abs 消费者
        ok, tabs = self.try_call("query-input")
        self.tables = tabs if ok else None
        if ok:
            self.has_abs = any(k in json.dumps(tabs).lower()
                               for k in ("abs", "tablet", "touch"))
        out("GUI-EVIDENCE qmp=%s version=%s send_event_shape=%s abs_payload=%s "
            "abs_capable=%d"
            % (self.path, self.version, self.shape, self.abs_payload,
               1 if self.has_abs else 0))
        out("GUI-EVIDENCE query-input=%s"
            % (json.dumps(tabs, separators=(",", ":"))[:600] if ok
               else "unavailable: " + str(tabs)))

    # ---- 输入事件 ----
    def send_events(self, events):
        if self.shape == "events":
            self.call("input-send-event", events=events)
        else:
            for ev in events:
                self.call("input-send-event", input=ev)

    def abs_to(self, x, y):
        x, y = int(x), int(y)
        if self.abs_payload == "dxdy":
            evs = [{"type": "abs", "data": {"dx": x, "dy": y}}]
        else:
            evs = [{"type": "abs", "data": {"axis": "x", "value": x}},
                   {"type": "abs", "data": {"axis": "y", "value": y}}]
        try:
            self.send_events(evs)
        except QmpError as e:
            # schema 推断不符：换另一种载荷形状再试一次
            other = ({"type": "abs", "data": {"dx": x, "dy": y}}
                     if self.abs_payload == "axisvalue" else
                     [{"type": "abs", "data": {"axis": "x", "value": x}},
                      {"type": "abs", "data": {"axis": "y", "value": y}}])
            self.abs_payload = "axisvalue" if self.abs_payload == "dxdy" else "dxdy"
            out("GUI-EVIDENCE abs 载荷形状回退 -> %s (%s)" % (self.abs_payload, e))
            self.send_events([other] if isinstance(other, dict) else other)

    def rel_by(self, dx, dy):
        dx, dy = int(round(dx)), int(round(dy))
        # **单条 boot-mouse 报告的 dx/dy 是 int8**（QEMU hw/usb/dev-mouse.c 的
        # USBMousePacket 用 int8_t x/y；hid.c 的 rel 通道同样按字节上报）。
        # 直接发 -4096 会被截成 (-4096 & 0xFF) = 0 → 指针纹丝不动，或更糟：截成
        # 反方向的 ±128。2026-12-08 在 QEMU 11.1.4 + `-device usb-mouse` 实拍时
        # 撞到的就是这个（home/movep 全部 0 脏区）。⇒ 一律按 ±127 分片累加。
        for px, py in self._split_rel(dx, dy):
            self._rel_one(px, py)

    @staticmethod
    def _split_rel(dx, dy):
        step = 127
        out_ev = []
        while dx or dy:
            px = max(-step, min(step, dx)) if dx else 0
            py = max(-step, min(step, dy)) if dy else 0
            out_ev.append((px, py))
            dx -= px
            dy -= py
        return out_ev

    def _rel_one(self, dx, dy):
        if self.rel_payload == "dxdy":
            try:
                self.send_events([{"type": "rel", "data": {"dx": dx, "dy": dy}}])
                return
            except QmpError as e:
                # QEMU >= 10：rel 走 axis/value（value = 增量）。切过去后不再回头。
                self.rel_payload = "axisvalue"
                out("GUI-EVIDENCE rel 载荷形状回退 dxdy -> axisvalue (%s)" % e)
        evs = []
        if dx:
            evs.append({"type": "rel", "data": {"axis": "x", "value": dx}})
        if dy:
            evs.append({"type": "rel", "data": {"axis": "y", "value": dy}})
        if evs:
            self.send_events(evs)

    def btn(self, button, down):
        self.send_events([{"type": "btn", "data": {"button": button,
                                                   "down": bool(down)}}])

    def key(self, qcodes):
        self.call("send-key", keys=[{"type": "qcode", "data": k} for k in qcodes])

    def screendump(self, path):
        ok, err = self.try_call("screendump", filename=path, format="ppm")
        if not ok:                       # QEMU < 8.1 无 format 参数，默认即 ppm
            ok, err2 = self.try_call("screendump", filename=path)
            if not ok:
                raise QmpError("screendump 失败: %s | %s" % (err2, err))

    def quit(self):
        self.try_call("quit")

    def close_quiet(self):
        try:
            if self.s:
                self.s.close()
        except OSError:
            pass
        self.s = None
        self.f = None

    def close(self):
        self.close_quiet()


# ---------------------------------------------------------------- PPM 解析
def ppm_read(path):
    """读 PPM（P3 ASCII / P6 二进制）→ (w, h, RGB bytes)。非 PPM 直接报错。"""
    with open(path, "rb") as fh:
        data = fh.read()
    if data[:2] not in (b"P3", b"P6"):
        raise QmpError("截屏文件不是 PPM（头 %r）：本脚本只解析 QMP screendump 的 "
                       "ppm，不引入 png 解码依赖" % data[:2])
    if data[:2] == b"P6":
        idx, vals = 2, []
        while len(vals) < 3:
            while idx < len(data) and data[idx:idx + 1].isspace():
                idx += 1
            if idx < len(data) and data[idx:idx + 1] == b"#":
                while idx < len(data) and data[idx:idx + 1] != b"\n":
                    idx += 1
                continue
            start = idx
            while idx < len(data) and not data[idx:idx + 1].isspace():
                idx += 1
            if start == idx:
                raise QmpError("PPM 头部损坏")
            vals.append(int(data[start:idx]))
        w, h, maxval = vals[0], vals[1], vals[2]
        px = data[idx + 1:idx + 1 + w * h * 3]
    else:
        toks = data[2:].split()
        w, h, maxval = int(toks[0]), int(toks[1]), int(toks[2])
        px = bytes(int(t) for t in toks[3:3 + w * h * 3])
    if len(px) < w * h * 3:
        raise QmpError("PPM 数据不完整: %d/%d" % (len(px), w * h * 3))
    if maxval and maxval != 255:
        step = 255 // maxval or 1
        px = bytes(min(255, v * step) for v in px)
    return w, h, px


class Shot:
    """一帧截图 + 常用统计（色数直方图、主色占比）。像素全量驻留内存供断言复用。"""
    __slots__ = ("label", "path", "w", "h", "px", "colors", "dom_color", "dom_share")

    def __init__(self, label, path):
        self.label, self.path = label, path
        self.w, self.h, self.px = ppm_read(path)
        hist = {}
        b = self.px
        for i in range(0, len(b) - 2, 3):
            v = (b[i] << 16) | (b[i + 1] << 8) | b[i + 2]
            hist[v] = hist.get(v, 0) + 1
        n = len(b) // 3
        self.colors = len(hist)
        self.dom_color, dom_n = max(hist.items(), key=lambda kv: kv[1])
        self.dom_share = float(dom_n) / n if n else 1.0

    def rect(self, x0, y0, x1, y1):
        """RECT：分量 <=1.5 视为屏幕分数（整组按同一规则），否则像素；返回像素区间。"""
        if max(x0, y0, x1, y1) <= 1.5:
            x0, y0, x1, y1 = x0 * self.w, y0 * self.h, x1 * self.w, y1 * self.h
        x0 = max(0, min(self.w - 1, int(x0)))
        x1 = max(x0 + 1, min(self.w, int(x1)))
        y0 = max(0, min(self.h - 1, int(y0)))
        y1 = max(y0 + 1, min(self.h, int(y1)))
        return x0, y0, x1, y1

    def rect_hist(self, x0, y0, x1, y1):
        hist, tot = {}, 0
        b = self.px
        for y in range(y0, y1):
            base = y * self.w * 3
            for x in range(x0, x1):
                i = base + x * 3
                v = (b[i] << 16) | (b[i + 1] << 8) | b[i + 2]
                hist[v] = hist.get(v, 0) + 1
                tot += 1
        return hist, tot

    def count_color(self, rgb, tol):
        b = self.px
        r, g, bl = (rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255
        n = 0
        for i in range(0, len(b) - 2, 3):
            if abs(b[i] - r) <= tol and abs(b[i + 1] - g) <= tol and abs(b[i + 2] - bl) <= tol:
                n += 1
        return n


def diff_shots(prev, cur):
    """脏区：变化像素占比 + 外接框（分数坐标，分辨率无关）。"""
    if (prev.w, prev.h) != (cur.w, cur.h):
        return None, None
    a, b = prev.px, cur.px
    n, x0, y0, x1, y1 = 0, prev.w, prev.h, 0, 0
    for y in range(prev.h):
        base = y * prev.w * 3
        for x in range(prev.w):
            i = base + x * 3
            if a[i] != b[i] or a[i + 1] != b[i + 1] or a[i + 2] != b[i + 2]:
                n += 1
                if x < x0:
                    x0 = x
                if x > x1:
                    x1 = x
                if y < y0:
                    y0 = y
                if y > y1:
                    y1 = y
    total = prev.w * prev.h
    box = None
    if n:
        box = (x0 / float(prev.w), y0 / float(prev.h),
               x1 / float(prev.w), y1 / float(prev.h))
    return (float(n) / total if total else 0.0), box


def hexv(v):
    return "#%06x" % v


def unhex(s):
    s = s.strip().lstrip("#")
    if len(s) != 6:
        raise ValueError("颜色需 6 位十六进制 RRGGBB: %r" % s)
    return int(s, 16)


# ---------------------------------------------------------------- 执行器
class Runner:
    def __init__(self, qmp, opt):
        self.q, self.opt = qmp, opt
        self.cx = None            # 已知 guest 指针像素位置（rel 累加簿记）
        self.cy = None
        self.w = None             # 最近一次 shot 的分辨率
        self.h = None
        self.last_shot = None
        self.prev_shot = None
        self.shots = []
        self.results = []         # (id, ok, detail)
        self.abs_max = float(opt.abs_max)
        self.mode = opt.mode      # auto | abs | rel

    # ---- 指针通道 ----
    def use_abs(self):
        if self.mode == "abs":
            return True
        if self.mode == "rel":
            return False
        return self.q.has_abs

    def ensure_dims(self, why="move"):
        if self.w:
            return
        probe = os.path.join(self.opt.outdir, "dims-probe.ppm")
        out("GUI-PLAN note=auto-dims why=%s shot=%s" % (why, probe))
        self.take_shot(probe, "dims-probe")

    def to_pixels(self, x, y):
        if max(x, y) <= 1.5:
            self.ensure_dims("movep")
            return x * self.w, y * self.h
        return x, y

    def move(self, x, y):
        px, py = self.to_pixels(x, y)
        if self.use_abs():
            self.ensure_dims("move-abs")
            ax = px / max(1.0, self.w - 1.0) * self.abs_max
            ay = py / max(1.0, self.h - 1.0) * self.abs_max
            self.q.abs_to(ax, ay)
            self.cx, self.cy = px, py
            out("GUI-PLAN act=move mode=abs px=%.0f,%.0f raw=%.0f,%.0f"
                % (px, py, ax, ay))
            return
        if self.cx is None:
            die("rel 通道下未先 home：guest 指针起点未知，累加会整体偏移")
        dx, dy = px - self.cx, py - self.cy
        self.q.rel_by(dx, dy)
        self.cx, self.cy = px, py
        out("GUI-PLAN act=move mode=rel delta=%.0f,%.0f at=%.0f,%.0f"
            % (dx, dy, px, py))

    def home(self):
        if self.use_abs():
            self.ensure_dims("home-abs")
            self.q.abs_to(0, 0)
            out("GUI-PLAN act=home mode=abs")
        else:
            big = -int(self.opt.home_step)
            for _ in range(2):
                self.q.rel_by(big, big)
                time.sleep(self.opt.settle_ms / 1000.0)
            out("GUI-PLAN act=home mode=rel step=%d" % self.opt.home_step)
        self.cx, self.cy = 0.0, 0.0

    # ---- 截屏 ----
    def take_shot(self, path, label):
        path = os.path.abspath(path)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        self.q.screendump(path)
        if not os.path.exists(path) or os.path.getsize(path) == 0:
            raise QmpError("screendump 没产生文件 %s（QEMU 侧无帧缓冲？"
                           "qemu-run.sh 需 --gui，或 --extra '-device ramfb'）" % path)
        sh = Shot(label, path)
        self.prev_shot, self.last_shot = self.last_shot, sh
        self.w, self.h = sh.w, sh.h
        self.shots.append(sh)
        out("GUI-STATS label=%s file=%s w=%d h=%d colors=%d dominant=%.4f domcolor=%s"
            % (label, path, sh.w, sh.h, sh.colors, sh.dom_share, hexv(sh.dom_color)))
        return sh

    # ---- 断言 ----
    def record(self, rid, ok, detail):
        self.results.append((rid, ok, detail))
        out("GUI-ASSERT id=%s ok=%d %s" % (rid, 1 if ok else 0, detail))
        return ok

    def need_shot(self, rid):
        if self.last_shot is None:
            self.record(rid, False, "no shot taken yet")
            return None
        return self.last_shot

    def assert_nonuniform(self, rid, arg):
        lim = float(arg[0]) if arg else 0.98
        sh = self.need_shot(rid)
        if sh is None:
            return
        ok = sh.dom_share < lim and sh.colors > 2
        self.record(rid, ok, "kind=nonuniform dominant=%.4f limit=%.4f colors=%d"
                    % (sh.dom_share, lim, sh.colors))

    def assert_changed(self, rid, arg):
        lim = float(arg[0]) if arg else 0.5
        cur, prev = self.last_shot, self.prev_shot
        if cur is None or prev is None:
            self.record(rid, False, "kind=changed need=two-shots")
            return
        pct, box = diff_shots(prev, cur)
        if pct is None:
            self.record(rid, False, "kind=changed resolution-changed %s vs %s"
                        % ((prev.w, prev.h), (cur.w, cur.h)))
            return
        share = pct * 100.0
        self.record(rid, share > lim,
                    "kind=changed changed=%.3f%% limit=%.3f%% prev=%s cur=%s dirtybox=%s"
                    % (share, lim, prev.label, cur.label,
                       "-" if box is None else "%.3f,%.3f,%.3f,%.3f" % box))

    def assert_ink(self, rid, arg):
        if len(arg) < 4:
            die("assert:ink 需要 RECT 四元组：assert:ink[:ID]:x0,y0,x1,y1[,minpct[,tol]]")
        x0, y0, x1, y1 = [float(a) for a in arg[:4]]
        lim = float(arg[4]) if len(arg) > 4 else 1.0
        tol = int(float(arg[5])) if len(arg) > 5 else 8
        sh = self.need_shot(rid)
        if sh is None:
            return
        rx0, ry0, rx1, ry1 = sh.rect(x0, y0, x1, y1)
        hist, tot = sh.rect_hist(rx0, ry0, rx1, ry1)
        bg = max(hist.items(), key=lambda kv: kv[1])[0] if hist else 0
        ink = tot - hist.get(bg, 0)
        near = 0
        for v, c in hist.items():
            if (abs(((v >> 16) & 255) - ((bg >> 16) & 255)) <= tol and
                    abs(((v >> 8) & 255) - ((bg >> 8) & 255)) <= tol and
                    abs((v & 255) - (bg & 255)) <= tol):
                near += c
        pct = 100.0 * (tot - near) / tot if tot else 0.0
        self.record(rid, pct > lim,
                    "kind=ink ink=%.2f%% limit=%.2f%% rect=%d,%d,%d,%d bg=%s colors=%d"
                    % (pct, lim, rx0, ry0, rx1, ry1, hexv(bg), len(hist)))

    def assert_color(self, rid, arg):
        if not arg:
            die("assert:color 需要 RRGGBB：assert:color[:ID]:rrggbb[,tol[,min]]")
        try:
            want = unhex(arg[0])
        except ValueError as e:
            die(str(e))
        tol = int(float(arg[1])) if len(arg) > 1 else 12
        low = int(float(arg[2])) if len(arg) > 2 else 1
        sh = self.need_shot(rid)
        if sh is None:
            return
        n = sh.count_color(want, tol)
        self.record(rid, n >= low, "kind=color color=%s tol=%d pixels=%d min=%d"
                    % (hexv(want), tol, n, low))

    # ---- 动作分派 ----
    def run(self, actions):
        for idx, (kind, arg) in enumerate(actions):
            sleep = self.opt.settle_ms / 1000.0
            if kind == "wait":
                time.sleep(float(arg[0]) / 1000.0)
            elif kind == "home":
                self.home()
            elif kind in ("move", "movep"):
                self.move(float(arg[0]), float(arg[1]))
                time.sleep(sleep)
            elif kind == "moveby":
                if self.use_abs():
                    die("moveby 只在 rel 通道可用（--mode rel，或无 abs 能力时自动如此）")
                self.q.rel_by(float(arg[0]), float(arg[1]))
                if self.cx is not None:
                    self.cx += float(arg[0])
                    self.cy += float(arg[1])
                time.sleep(sleep)
            elif kind in ("down", "up"):
                btn = arg[0] if arg else "left"
                if btn not in BUTTONS:
                    die("未知按钮 %r（可用: %s）" % (btn, "|".join(BUTTONS)))
                self.q.btn(btn, kind == "down")
                time.sleep(sleep)
            elif kind == "click":
                btn = arg[0] if arg else "left"
                hold = float(arg[1]) if len(arg) > 1 else self.opt.click_ms
                if btn not in BUTTONS:
                    die("未知按钮 %r（可用: %s）" % (btn, "|".join(BUTTONS)))
                self.q.btn(btn, True)
                time.sleep(hold / 1000.0)
                self.q.btn(btn, False)
                out("GUI-PLAN act=click btn=%s hold_ms=%.0f" % (btn, hold))
                time.sleep(sleep)
            elif kind == "drag":
                if ">" not in arg[0]:
                    die("drag 语法: drag:x1,y1>x2,y2[,btn]")
                src, dst = arg[0].split(">", 1)
                sp = [float(v) for v in src.split(",") if v.strip()]
                dp = [v for v in dst.split(",") if v.strip()]
                btn = dp[2] if len(dp) > 2 else (arg[1] if len(arg) > 1 else "left")
                if btn not in BUTTONS:
                    die("未知按钮 %r（可用: %s）" % (btn, "|".join(BUTTONS)))
                self.move(sp[0], sp[1])
                self.q.btn(btn, True)
                time.sleep(sleep)
                self.move(float(dp[0]), float(dp[1]))
                self.q.btn(btn, False)
                out("GUI-PLAN act=drag btn=%s to=%s,%s"
                    % (btn, dp[0], dp[1]))
                time.sleep(sleep)
            elif kind == "key":
                keys = arg[0].replace("+", " ").split()
                self.q.key(keys)
                out("GUI-PLAN act=key keys=%s" % "+".join(keys))
                time.sleep(sleep)
            elif kind == "shot":
                label = arg[1] if len(arg) > 1 else "shot%02d" % idx
                self.take_shot(arg[0], label)
            elif kind == "assert":
                self.do_assert(idx, arg)
            elif kind == "quit":
                out("GUI-PLAN act=quit")
                self.q.quit()
            else:
                die("未知动作: %s" % kind)

    def do_assert(self, idx, arg):
        """arg[0] = <kind> 或 <kind>:<id>；其余按位置解释为该 kind 的参数。

        写法：assert:nonuniform[:ID][,mindom] / assert:changed[:ID][,minpct]
              assert:ink[:ID],x0,y0,x1,y1[,minpct[,tol]]
              assert:color[:ID],rrggbb[,tol[,min]]
        """
        kind_name, sep, idpart = arg[0].partition(":")
        kind_name = kind_name.lower()
        fields = ([idpart] if idpart else []) + list(arg[1:])
        if sep and idpart:
            rid = fields.pop(0)
        else:
            rid = "%s-%02d" % (kind_name, idx)
        if kind_name == "nonuniform":
            self.assert_nonuniform(rid, fields)
        elif kind_name == "changed":
            self.assert_changed(rid, fields)
        elif kind_name == "ink":
            self.assert_ink(rid, fields)
        elif kind_name == "color":
            self.assert_color(rid, fields)
        else:
            die("未知断言类型: %s（nonuniform|changed|ink|color）" % kind_name)

    def summary(self):
        n = len(self.results)
        bad = [r for r in self.results if not r[1]]
        out("GUI-SUMMARY shots=%d asserts=%d pass=%d fail=%d%s"
            % (len(self.shots), n, n - len(bad), len(bad),
               " ids_failed=" + ",".join(r[0] for r in bad) if bad else ""))
        return 1 if bad else 0


# ---------------------------------------------------------------- 命令语言
def parse_actions(lines, source):
    """文本行 → [(kind, [参数...])]，保持给出顺序。"""
    acts = []
    for lineno, raw in enumerate(lines, 1):
        line = raw.strip()
        if " #" in line:                     # 行内注释（`; x # 说明`）
            line = line.split(" #", 1)[0].rstrip()
        if not line or line.startswith("#"):
            continue
        head, _, tail = line.partition(":")
        kind = head.strip().lower()
        tail = tail.strip()
        if kind in ("home", "quit"):
            acts.append((kind, []))
            continue
        if kind == "wait":
            try:
                acts.append((kind, [float(tail)]))
            except ValueError:
                die("%s:%d wait 需要毫秒数: %r" % (source, lineno, line))
            continue
        if kind in ("drag", "key"):
            if not tail:
                die("%s:%d 动作缺参数: %r" % (source, lineno, line))
            acts.append((kind, [tail]))
            continue
        if kind == "shot":
            if not tail:
                die("%s:%d shot 需要落盘路径: %r" % (source, lineno, line))
            parts = [p.strip() for p in tail.split("|")]
            acts.append((kind, [p for p in parts if p]))
            continue
        if kind == "assert":
            if not tail:
                die("%s:%d assert 需要类型: %r" % (source, lineno, line))
            chunks = tail.replace(" ", ",").split(",")
            acts.append((kind, [c.strip() for c in chunks if c.strip()]))
            continue
        if kind in ("down", "up", "click"):
            chunks = tail.replace(" ", ",").split(",") if tail else ["left"]
            acts.append((kind, [c.strip() for c in chunks if c.strip()]))
            continue
        coords = [c.strip() for c in tail.split(",") if c.strip()]
        if kind in ("move", "movep", "moveby"):
            if len(coords) < 2:
                die("%s:%d %s 需要两个坐标分量: %r" % (source, lineno, kind, line))
            try:
                acts.append((kind, [float(coords[0]), float(coords[1])]))
            except ValueError:
                die("%s:%d 坐标不是数字: %r" % (source, lineno, line))
            continue
        die("%s:%d 未知动作 %r（见 --help）" % (source, lineno, kind))
    return acts


def main():
    ap = argparse.ArgumentParser(
        description="QMP 指针注入 + 截屏像素断言（EasyEFI S22 GUI 测试基建）")
    ap.add_argument("--qmp", default=os.environ.get("QEMU_QMP_SOCK", ""),
                    help="QMP unix socket 路径（默认 $QEMU_QMP_SOCK）")
    ap.add_argument("--script", action="append", default=[],
                    help="动作脚本文件，可重复；'-' 表示 stdin")
    ap.add_argument("--do", action="append", default=[],
                    help="单条动作，可重复（排在 --script 之后）")
    ap.add_argument("--outdir", default=os.environ.get("EASYEFI_GUI_OUT", ""),
                    help="shot 落盘目录 / 自动分辨率探针目录（默认系统临时目录）")
    ap.add_argument("--abs-max", type=float, default=1024.0,
                    help="abs 轴满量程，QEMU 输入层按设备量程缩放；取值待服务器实测")
    ap.add_argument("--mode", choices=["auto", "abs", "rel"], default="auto",
                    help="指针通道：auto=按 query-input 探测，abs/rel 强制")
    ap.add_argument("--settle-ms", type=float, default=40.0,
                    help="每个动作后的渲染等待（X64 TCG 慢，必要时加大）")
    ap.add_argument("--click-ms", type=float, default=150.0, help="click 按下时长")
    ap.add_argument("--home-step", type=int, default=4096,
                    help="home 时每次发出的负位移（rel 通道归零用）")
    ap.add_argument("--retries", type=int, default=3, help="QMP 传输级重试次数")
    ap.add_argument("--connect-timeout", type=float, default=120.0,
                    help="等待 QMP socket 可连的最长秒数（QEMU 还在启动时有用）")
    ap.add_argument("--dry-run", action="store_true",
                    help="只解析动作脚本并打印 GUI-PLAN，不连 QMP（本机静态检查用）")
    opt = ap.parse_args()

    if opt.outdir:
        os.makedirs(opt.outdir, exist_ok=True)
    else:
        opt.outdir = tempfile.gettempdir()

    lines = []
    sources = []
    for src in opt.script:
        if src == "-":
            lines += list(sys.stdin)
        else:
            if not os.path.isfile(src):
                die("动作脚本不存在: %s" % src)
            with open(src, "r") as fh:
                lines += list(fh)
        sources.append(src)
        lines.append("# --- end %s ---" % src)
    lines += list(opt.do)
    actions = parse_actions(lines, ",".join(sources) or "--do")
    for seq, (kind, arg) in enumerate(actions):
        out("GUI-PLAN seq=%02d kind=%s arg=%s" % (seq, kind, ",".join(str(a) for a in arg)))
    if not actions:
        die("没有可执行动作（--script/--do 至少给一个）")

    if opt.dry_run:
        out("GUI-SUMMARY dry-run=1 actions=%d outdir=%s" % (len(actions), opt.outdir))
        return 0

    if not opt.qmp:
        die("缺 QMP socket：给 --qmp <path>，或 export QEMU_QMP_SOCK=<path>"
            "（qemu-run.sh 用同名变量固定路径）")
    try:
        q = Qmp(opt.qmp, connect_timeout=opt.connect_timeout, retries=opt.retries)
    except QmpError as e:
        die(str(e))
    r = Runner(q, opt)
    rc = 0
    try:
        r.run(actions)
    except (QmpError, ValueError) as e:
        r.record("aborted", False, str(e))
        rc = 2
    finally:
        sm = r.summary()
        rc = rc or sm
        q.close()
    sys.exit(rc)


if __name__ == "__main__":
    sys.exit(main())

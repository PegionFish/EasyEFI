# S22 图形 GUI（LVGL）验证方案 —— 键盘优先（K1–K17）｜ 鼠标与中文（G1–G6）｜ 构建机核对（M 系列）

日期：2026-12-02（§1–§6）｜ 2026-12-03 追加 §7 键盘优先验收矩阵、§8 Fedora 构建机核对清单
｜ 流：S6 QEMU GUI 测试基建 ｜ 平台：Fedora aarch64 内网构建机（地址见本地 `AGENTS.md`，不入库），`/dev/kvm`
定位：本文只描述**如何证明** GUI 工作，不描述 GUI 本身（设计见 `docs/lvgl-gui-design.md`，
`EasyEfiPkg/Library/LvglPortLib/` 等实现属另一条流）。表内所有「未运行」都是字面意思：
本流交付物在 Windows 侧完成，**Windows 本机没有 qemu / 可用的 python3 / C 编译器 / edk2 / make，
未执行任何脚本、整个 S22 GUI 栈一次都没有编译过**，不存在任何绿色结论。
历史证据（S18 截图、S21 T1–T7、S18/S19 的 TUI 按键闭环）除外，且已标注为历史。
纯逻辑侧的宿主回归（`EasyEfiPkg/Library/GuiCoreLib/tests`）也**没跑过**（本机无 cc/make）；
已知的 5 条红逐条定责与最小修复见 `docs/guicore-host-test-triage.md`（登记为 `docs/architecture.md` D-23）。

## 1. 判据换轨：为什么不能再 grep 串口

| 事实 | 后果 |
|---|---|
| LVGL 走 GOP 自绘（`LvglPortLib/DisplayGop.c` 整屏后备缓冲 + 脏区 Blt） | 图形模式下 ConOut 文本不再反映屏幕；「串口有菜单文字」不再等于「屏幕上有菜单」 |
| `LogOps.h`/LogLib 只写 P3 的 `.easyefi\logs\easyefi-<N>.log`（不镜像到串口） | 想知道「点了哪一项」必须**挂 P3 读文件** |
| QEMU 对镜像有独占写锁（AGENTS.md S21） | 读日志必须在 QEMU 退出之后 → 截屏必须在 `quit` 之前做完 |
| QMP 单客户端（`-qmp unix:...,server=on,wait=off`） | 注入进程与 `qemu-itest.py` 不能同时持有连接（已加 `Qmp.close()` 让位） |

⇒ **主判据 = 截屏像素统计**（非全屏同色 / 帧间脏区 / 区域墨量 / 预期色块），
**交叉判据 = P3 日志埋点**（哪个条目被激活）。两者都由脚本打印成机器可读证据行，
`tests/expect/gui-*.txt` 的 grep -E 模式打在合并转录 `evidence-<arch>.log` 上（不再打在串口日志上）。

证据行契约（生成方 → 消费方）：

| 行前缀 | 生成者 | 含义 |
|---|---|---|
| `BOOT-ASSERT name=… ok=0\|1` | qemu-gui-smoke.sh | 引导阶段事实（Bds 起 Boot / Shell 横幅 / 过了 `FS2:` 标记） |
| `GUI-EVIDENCE qmp=… version=… send_event_shape=… abs_payload=… abs_capable=0\|1` | qemu-mouse.py | QMP 能力探测结果（决定 abs 还是 rel 通道） |
| `GUI-STATS label=… file=… w= h= colors= dominant= domcolor=` | qemu-mouse.py | 一帧的像素统计 |
| `GUI-ASSERT id=<脚本里给定的名字> ok=0\|1 kind=… …` | qemu-mouse.py | 一条像素断言（`id` 稳定，可 grep） |
| `LOG-ASSERT name=… ok=0\|1 line=…` | qemu-gui-smoke.sh | P3 日志埋点断言（`port_ready/gop_mode/launcher_start/exec_chain/fm_started/pointer_hit`） |
| `GUI-SUMMARY shots=… asserts=… pass=… fail=…` | qemu-mouse.py | 本轮汇总 |
| `P3LOG\| …` / `SERIAL\| …` | qemu-gui-smoke.sh | 原始转储，排障用，不进判据 |

## 2. QEMU 侧组合（脚本已按此实现，标注项需服务器实测）

| 项 | 取值 | 依据 / 状态 |
|---|---|---|
| 指针设备 | `-device usb-mouse`（双架构，排在 `qemu-xhci` 之后） | QEMU 侧 `hid_mouse_handler` 只发 REL；`input-send-event` 的 abs 事件若无 abs handler 会被 `qemu_input_find_handler` 整批拒发（QEMU v9.2.0 源码，S22 前流已核）。**未实测** |
| 不用 `usb-tablet` | 见 `--extra "-device usb-tablet"` 对照实验 | OVMF 是否有绝对指针路径（`UsbMouseAbsolutePointerDxe` 认领 protocol=2 → 0..1024 窗口）在 QEMU 上是 tablet、在 OVMF 上是绝对 boot mouse，**两侧都未实测** → 列为 G5 |
| 键盘 | `-device usb-kbd`（双架构） | AGENTS.md：x64 q35 的 PS/2 在 OVMF 下不驱动（S21 实证）。注意这使 `qemu-run.sh` 的 x64 分支相对旧版**多了 usb-kbd**，用 `--no-usb-kbd` 可回到旧组合 |
| 帧缓冲 | x64 `-vga std`（显式、单一）／aa64 `-device ramfb` | arm virt 无默认 VGA，不挂即无 GOP（GUI 会降级回 TUI）；ramfb 是 S18 截屏实拍用的组合。q35 默认已是 std，显式声明只为保证**只有一个**显示设备。**未实测** |
| 显示后端 | `-display none` | QMP `screendump` 不依赖可见窗口（S18 的 `docs/screenshots/*.png` 即 none + screendump 抓的）。人肉盯屏用 `QEMU_DISPLAY=gtk` |
| QMP 路径 | `QEMU_QMP_SOCK=<work>/qmp.sock` | 否则落在 `qemu-run.sh` 自己的 mktemp 目录，旁路注入进程找不到 |
| `screendump` 载荷 | 强制 `format="ppm"`（旧 QEMU 无该参数时回退不带参数，默认仍是 ppm） | qemu-mouse.py 只解析 PPM（不引第三方 PNG 解码）；S18 用的 `format="png"` 走的是外部看图，不参与断言 |
| 复用 `qemu-screenshot.py` | **复用其 screendump 手法**（同一 QMP 命令 + ramfb/VGA 组合），不重实现 | 该脚本 aa64 分支硬编码 `-accel hvf` + Homebrew 固件路径，**在 Fedora 服务器上跑不起来**（hvf 是 macOS 专有）。本流不改它；若要在服务器复现 S18 静态图，需把 `-accel hvf` 换成 `kvm` 回退并把 `FW` 指向 `/usr/share/edk2/*`（一行改动，属它的 owner） |

## 3. 场景矩阵

| # | 用例 | 目的 | 命令 | 通过判据 | 状态 |
|---|---|---|---|---|---|
| **G1** | GUI 菜单渲染 + 中文有墨 | 证明 LVGL 接管了屏幕（不是黑屏/文本残影），标题与条目带区有字形笔画 | `sudo bash scripts/qemu-gui-smoke.sh --arch aa64` | `g1-menu-nonuniform ok=1`（`dominant<0.98`）+ `g1-title-cjk ok=1`（带区 ink>1.0%，容差 8）+ 三帧 `GUI-STATS` 有真实 `w/h` | 未运行（脚本/判据已就位；坐标分数待实测校准） |
| **G2** | 鼠标可点 + 命中第 2 项 | 证明指针事件进了应用、且**点中的是 FileManager 行** | 同 G1（内置 g1 动作脚本：`home → movep → click:left`） | `g1-click-action ok=1`（hover2→after2 脏区>0.5%）+ `LOG-ASSERT name=exec_chain ok=1` + `fm_started ok=1` | 未运行。指针通道是 rel 累加（无 abs 时 `home`+大负位移归零），依赖 LVGL 端口对坐标做屏幕夹取——**该前提属 GUI 流，未核** |
| **G3** | 中文渲染终检 | 像素只能证「有墨」，证不了「是中文」；豆腐块同样有墨 | `--scene g0` 起一张 `g0-boot.ppm`，`convert x.ppm x.png` 后与 `docs/screenshots/launcher-aa64.png`（历史 TUI 图）并排人工判读；建议归档进 `docs/screenshots/gui-*` | 人眼确认 CJK 无乱码/无占位块；状态栏中文标签、条目名中文完整 | 未运行（**必须人工**，脚本判据不能替代） |
| **G4** | 脏区重绘不闪全屏 | LVGL 只应重绘局部，全屏重绘会表现为整帧脏区 | `--actions` 自定义脚本：`shot:a → home → movep:0.3,0.18 → shot:b → assert:changed:g4-move,0.02 → movep:0.3,0.29 → shot:c → assert:changed:g4-move2,0.02` | `g4-move/g4-move2 ok=1` 且 `dirtybox` 高度 < 屏高 20%（读 `GUI-ASSERT` 行的 `dirtybox=` 字段） | 未运行（动作脚本需按实际布局写；`assert:changed` 已支持 `dirtybox` 输出） |
| **G5** | 指针通道对照（abs vs rel） | 定论「能不能绝对定位」，决定文档与默认值 | 对照跑两次：`--extra "-device usb-tablet"`（+`qemu-mouse.py --mode abs --abs-max 1024`）vs 默认 `--mouse`（`--mode rel`） | 第一次 `GUI-EVIDENCE` 里 `abs_capable=1` 且 `movep` 后 `g4-move` 类脏区落在预期行；第二次 `abs_capable=0` 且走 `act=homedone mode=rel` 仍能命中第 2 项 | 未运行（**本表最需要实测的一行**：OVMF 绝对指针 / QEMU 量程 0..1024 两个假设都未经证实） |
| **G6** | 降级与回归保护 | 无 GOP / 无鼠标时不得把工具箱变成砖：LVGL 失败要回落 TUI，旧 S21 场景必须仍绿 | ① `bash scripts/qemu-run.sh --arch aa64 --image <copy> --expect tests/expect/integrated-aa64.txt --timeout 150`（不加 `--gui/--mouse`）；② `--gui` 但 `--extra "-device usb-mouse"` 且 `qemu-mouse.py --do 'shot:...'` 不注入点击 | ① 旧期望全 HIT（默认路径行为未变）；② `LOG-ASSERT name=gop_mode` 或 `port_ready` 允许 ok=0，但串口 `P3:OK` 仍出现 = 已回落 TUI | 未运行。①只是旧命令复跑，属**回归护栏**；S21 的 T1–T7 双架构 10 项全绿是**历史证据**，不是 G6 的结果 |

补充：`qemu-itest.py --mouse-script <actions>` 可把 g1 动作脚本插进既有 T1→T7 序列（T1 之后让出 QMP，
跑完再接回）。**注意**：GUI 版本下 T2–T6 依赖的 `[S12] FileManager start` 等串口文本可能不再出现，
`--mouse-script` 场景只适合「T1 + 鼠标脚本 + T7 日志」这条精简路径，别指望整条 T1–T7 全绿。

## 4. 服务器命令序列（本流的执行入口）

```bash
ssh <user>@<build-host>   # 内网构建机，地址见本地 AGENTS.md（不入库）；认证走 .psacowork/sshx.cmd 的 askpass 包装
cd ~/EasyEFI && git pull
# 0) 前置：已构建出双架构产物并生成集成镜像（AGENTS.md 配方）
#    NO_DOCKER=1 WORKDIR=$HOME/EasyEFI bash scripts/integrate.sh
bash scripts/killtest.sh                                   # QEMU 独占写锁，先清残留
sudo bash scripts/qemu-gui-smoke.sh --arch aa64 --workdir /home/bob/etest            # 秒级 KVM
sudo bash scripts/qemu-gui-smoke.sh --arch x64  --workdir /home/bob/etest --timeout 420   # TCG 慢
# 只看画面（G3 人工判读 / 首次校准条目几何分数）
sudo bash scripts/qemu-gui-smoke.sh --arch aa64 --scene g0
# 几何不对时不必改脚本，用环境变量覆盖（行高/起点是分数）
sudo GUI_ROW0_Y=0.22 GUI_ROW_H=0.06 GUI_ITEM_X=0.35 GUI_SETTLE=40 \
  bash scripts/qemu-gui-smoke.sh --arch aa64
# 首次上机建议先单独验截屏通道（不启动整条冒烟）：
#   终端 A: QEMU_QMP_SOCK=/home/bob/etest/q.sock bash scripts/qemu-run.sh \
#             --arch aa64 --image /home/bob/etest/gui-aa64.img --gui --mouse --timeout 300
#   终端 B: sudo python3 scripts/qemu-mouse.py --qmp /home/bob/etest/q.sock \
#             --do 'shot:/home/bob/etest/probe.ppm|probe' --do 'assert:nonuniform:g0,0.98'
# 产物：/home/bob/etest/gui-<arch>/{evidence-<arch>.log,shots/*.ppm,p3-log.txt,mouse.out,serial}
```

首轮实测需要定下来、然后**回写本文与 `tests/expect/gui-*.txt`** 的量：
菜单实际分辨率、`GUI_ROW0_Y/GUI_ROW_H/GUI_ITEM_X`、`abs_capable` 取值、`--abs-max` 满量程、
`assert:ink` 的带区矩形与 1.0% 阈值、X64 的 `GUI_SETTLE`（TCG 首帧多久）。

## 5. 需要 GUI 流配合的接口（不是本流能单方面通过的项）

1. **指针命中埋点**：`LOG("LVGLI", "pointer hit row=%lu id=%a", ...)` 或
   `LOG("LAUNCH", "GUI click row=%lu", ...)` 一条——只有它能证明「是鼠标点中的」而不是键盘/自动选中。
   本流已把 `LOG-ASSERT name=pointer_hit` 打进证据行，但在期望文件里**注释掉**（未实现前必红，不该由判据掩盖）。
2. **坐标夹取**：rel 通道依赖端口把指针钳在 `[0, screen)`，否则 `home`（连发大负位移）无法归零，
   所有 `movep` 绝对定位都会整体漂移。
3. **首帧时机**：`port ready` 与「第一帧真正 Blt 上屏」之间若有空窗，截屏会抓到上一屏文本残影
   （表现为 `colors` 偏低 / `dominant` 偏高）。需要时给 `qemu-mouse.py` 加大 `--settle-ms`。
4. **降级可观测**：`LvglPortInit` 失败回落 TUI 时，`port_ready`/`gop_mode` 之外的
   「已进入 TUI 兜底」标记要能被 `qemu-itest.py` 的旧断言看到（G6）。

## 6. 证据边界（诚实清单）

- **本流新增的一切 GUI 结论 = 未运行**。Windows 侧无 qemu、无可用的 python3，脚本只做静态自检：
  `bash -n` 通过（`qemu-run.sh` / `qemu-gui-smoke.sh`）、括号/引号/缩进结构自检通过、
  期望文件里的 ERE 用**合成** evidence 跑过 grep（只证明模式语法与行格式对齐，不证明 GUI 行为）。
- **历史证据（可引用，非本次结果）**：S18 `docs/screenshots/{launcher,filemanager,editor,degraded}-*.png`
  是 TUI 时代的 GOP 实拍，用于 G3 对比基线；S21 `qemu-itest.py` T1–T7 双架构各 10 项全绿（2026-11-30）
  是**串口文本 + P3 日志**体系下的结论，G6 的回归护栏以它为基线。
- **已知风险**：`assert:ink` 无法区分中文与豆腐块（必须 G3 人检）；rel 通道 `home` 归零失败会让
  G2 的整体偏移误判成「点不中」；`--expect` 模式若命中 `LOG-ASSERT ... ok=0` 行也会算 HIT，
  因此期望文件统一写 `ok=1` 全串（已如此）。

## 7. 键盘优先验收矩阵（K 系列，K-01…K-17）

**裁定出处**：`EasyEfiPkg/Include/Contract/GuiView.h` 的「键盘优先（S22 R6）」三条不变式——
① 只用键盘必须能完成全部功能；② 鼠标/触摸板/触摸屏只是 bonus，任何动作不得只有指针入口；
③ 列表必须打字直达（行首恒显十进制序号，数字 1-based 多位连跳、单按 `0` = 第 10 项，
字母做大小写无关前缀查找并在同前缀内轮转，1200ms 静默超时）。

**分工**：G1–G6 证「指针能用」，K 系列证「**没有指针也照样把活干完**」。K 系列是全篇的
主判据面，G 系列降为 bonus 面。任何依赖指针点击的断言都必须有一条键盘等价物（§7.5）。

**口径**：本节 17 条用例**全部未执行**，且它们所依赖的 GUI 栈**尚未编译过一次**（§8）。
「判据」列写的是**应当看到什么**；状态列只允许 `未运行` / `BLOCKED(缺 §7.1 的 Dx)`。

### 7.1 先摆缺口：补不上就是 BLOCKED，不算 GUI 失败

下表是 **2026-12-03 00:45 的本机静态快照**（无编译器、无 edk2，只有 grep/Read）：

| # | 缺口 | 取证位置 | 挡住哪些用例 |
|---|---|---|---|
| **D1** | **接线层（glue）与核心已不同源，静态即可看出一处必现编译错误**：`GuiLvgl.c` 的 `OnPanelKey`（≈:528）以 **3 个实参**调 `GuiDemoCoreKey (G->Core, Key, &Act)`，而头文件里唯一的 `GuiDemoCoreKey`（`GuiDemoCore.h:205`）是 **4 参**且第 2 参是 `CONST GUI_KEY_IN *`；旧的「语义键」入口已改名 `GuiDemoCoreKeyIntent`（:210），**全仓 `.c` 调用点 = 0** | `GuiLvgl.c` ≈:521-529 vs `GuiDemo/GuiDemoCore.h:205/210` | K-03…K-16 全部：这条修好之前键盘链路**连编译都过不去**（本机没编译器，所以只登记为"静态可核、未编译"） |
| **D2** | 键到不了核心：`MapKey`（≈`GuiLvgl.c:490-509`）只认 12 枚（↑↓←→ PgUp/PgDn Enter Esc r y n q），`GUI_DEMO_KEY` 枚举（`GuiDemoCore.h:58-70`）也只有这 12 个成员，**没有数字/字母/Tab/Home/End/F1 的表达位**；`OnPanelKey` 在 `MapKey` 返回 FALSE 时直接 return（≈:521-523）。输入层倒是齐的：`InputKeyboard.c:114-136` 把 SCAN_HOME/END/F1–F10 都映射成 LVGL 键值，`:138-149` 把 Tab(0x09)→`LV_KEY_NEXT`、Shift+Tab→`LV_KEY_PREV`、可打印字符透传。**但两边编码不通用**：契约表写的是 UEFI 扫描码（`SCAN_F1`/`SCAN_HOME`/`0x0D`/`0x09`），输入层交上来的是 LVGL 键值（`LV_KEY_HOME`、`LVGL_KEY_F1 = SCAN_F1 序 - 24` 之类的本地别名），glue 建 `GUI_KEY_IN` 时必须**原样换算回 UEFI 扫描码 + Unicode**，否则查表必然全 miss（`LVGL_KEY_F1 = 0x00FF0011` 一类的私有码空间见 `Include/Contract/LvglInput.h:86-91`，既不等于 `SCAN_F1`，也不等于 LVGL 自己的 `LV_KEY_*`） | 同上 | K-03…K-14（与 D1 是同一处断点的两面） |
| **D3** | 行首「`12. `」序号**上不了屏**：核心侧已实现（`GuiViewRowNumber` `GuiView.c:1271`、带序号文案 `GuiDemoCoreRowLabel` `GuiDemoCore.h:239`），但 glue 列表绘制只调 `GuiDemoCoreVolumeText`（`GuiLvgl.c:841`、`:283`），`GuiDemoCoreRowLabel` 在 `GuiLvgl.c` 里 **0 次调用** | 同上；对照 TUI 侧**有**（`TuiWidget.c:218-249` 右对齐绝对序号 + `. `） | K-03…K-07（契约明写"行首恒显序号"是打字直达的前提，前提不成立） |
| **D4** | Tab/Shift+Tab 被 LVGL 自己吃掉：keypad 路径里 `LV_KEY_NEXT/PREV` 直接 `lv_group_focus_next/prev()` 后 return，**不派发给对象**。而 group 里当时只有 `Panel` 一个对象（`GuiLvgl.c:685`）⇒ 按 Tab 既不会跨区移动焦点，应用也收不到这枚键。**同日现状已变**：kbd group 挂了**两个**对象（Panel `GuiLvgl.c:827` + UpBtn `:828`，摘除在 `:1284`、`:1287`），"≥2 个对象"这个前置已满足，D4 剩下的只有"keypad 路径吞键不派发对象"这半边 | `third_party/lvgl/src/indev/lv_indev.c:766-777`；`GuiLvgl.c:827-828` | K-10、K-11（焦点区环绕必须先把 ≥2 个对象挂进 group，或在 glue 里绕开 LVGL 自行分发） |
| **D5** | 集成镜像里没有 `GuiDemo.efi`（裁定 2：不许动 `scripts/integrate.sh` / `boot/startup.nsh`；本机 `grep -c GuiDemo scripts/integrate.sh` = 0） | `AGENTS.md` S22 节、`GuiDemo/README.md` | K-01…K-17 全部 → 用 §7.2 的**副本**手法绕过，不改仓库任何文件 |
| **D6** | ~~裸 `q` 直接退出，与契约 Ctrl+Q 不一致~~ → **已闭合**（记录口径以免有人按旧结论改代码）：`OnPanelKey` 对 `GUI_DEMO_KEY_QUIT` 要求 `LVGL_KBD_MOD_CTRL`，裸 Q 被 return 掉（`GuiLvgl.c:519-523`），与 `GuiView.h:207` 的注释一致。**残留风险**：`'r'/'y'/'n'` 仍是裸键映射（`:499-503`），而契约把 `'r'` 在菜单页=RELOAD、在列表页=SORT_REVERSE（见 D7′），glue 的裸键表**不区分页面** | — | 不再是阻塞项，但 K-07 的字母轮转必须避开命令字母 |
| **D7′** | 键位条这一环**已通**，帮助层与打字回显这一环**未通**：键位条文案由契约表生成（`GuiViewKeyBarBuild` `GuiView.c:756`；菜单页 `GuiView.c:1545` 填 `V->KeyBar`，glue `GuiLvgl.c:956` 画它；文案含「1-9 直跳 / a-z 查找 / F1 帮助」，见 `GuiView.h:285`）。但核心另有一条**带 type-ahead 回显**的 `GuiDemoCoreKeyBarText()`（`GuiDemoCore.c:1942`、`GuiDemoCore.h:227`）glue 从未调用；F1 帮助层更彻底：核心的 `HelpOpen`（`:1046`）填好 `C->HelpText` 并进模态，`GuiDemoCoreHelpVisible/HelpText` 在 `GuiLvgl.c` 里 grep `help` **零命中** | `GuiLvgl.c` 全文 | K-05/K-08/K-09 的「用户看得见自己打了字」判据、**K-12 整条**（帮助层在屏幕上今天画不出来） |
| **D8** | **零宿主单测**：`grep -rl GuiView tests/` 无结果，`tests/host/` 只有 `Mock{Exec,Fs,Tui}.c` 与 `selftest/test_framework.c` ⇒ 契约的 18 条键盘纯函数（`GuiView.c` 的 568/607/672/756/797/843/865/894/908/926/930/942/963/978/1042/1138/1221/1256/1293）**没有任何一条不依赖 QEMU 的断言** | `tests/`、`tests/host/` 目录列表 | K-14 的「`VisibleRows=0` 分支主判据在宿主单测」目前无处落地；也意味着 D1 那类签名漂移只能靠首次编译发现 |

> **行号会漂**：本表的取证快照取自 2026-12-03 00:45，而 `GuiLvgl.c`（00:44）/`GuiDemoCore.c`（00:44）/
> `GuiView.c`（00:40）此刻仍在被并行流改写。所以下文凡写 `≈:NNN` 的都是**当时行号 + 符号名**，
> 复现时请按符号名定位，别按行号。特别地：`GuiLvgl.c` 的**文件头注释已经按新契约改写**
> （`:29` 「所有键在 LV_EVENT_KEY 里翻译成契约 GUI_KEY_IN 交核心」、`:54-55` 「键位条/帮助层文案
> 一律取核心只读 API（GuiDemoCoreKeyBarText / GuiDemoCoreHelpText）」、`:66` 已 include
> `Contract/LvglPort.h` 取 `LvglTickGetMs`），但 `MapKey`/`OnPanelKey` 函数体仍是旧路径 ⇒
> **注释描述的是目标态，不是现状**。判 K 系列是否 BLOCKED 一律看函数体，不看注释。

> 好消息（同样**未编译**）：R6 三条不变式在**契约 + 核心**两层已经落地成代码——
> `GuiView.c` 有完整三张键位表（`:494/:518/:545`，含 Home/End/Tab/Shift+Tab/0-9/a-z/F1/Ctrl+Q），
> `GuiDemoCoreKey`（`GuiDemoCore.c:1477`）严格按「① `TypeAheadExpired(NowMs)`（:1490）→
> ② `KeysForPage` → ③ 模态则把查表区强制成 DIALOG（:1463）→ ④ `KeyLookup`（:1464）→
> ⑤ 只有 TYPE_* 动作才喂缓冲」的顺序分发，命令字母优先于 a-z 区间（函数上方 ≈:1440 的注释
> 就是为这条写的）。**断点在接线层**：契约 00:40、核心 00:44、glue 00:44 但 `MapKey`/`OnPanelKey`
> 函数体自 23:28 起没动过。所以 K 系列的 BLOCKED 应当记在接线层，不是记在契约设计。
> 本节只登记「验收需要它们」，不改任何代码；上表随代码漂移，落地后需回写。

### 7.2 K-P0 共同前置（服务器可直接粘贴；全程只动副本，不改仓库）

三条硬性组合：

1. **拔掉鼠标**：用 `bash scripts/qemu-run.sh --arch <a> --image <副本> --gui`，**绝不加 `--mouse`**。
   键盘是 `qemu-run.sh` 默认挂的 `-device usb-kbd`（X64 q35 的 PS/2 在 OVMF 下不驱动，
   AGENTS.md S21 实证，所以「无鼠标」不等于「无输入」；真·无输入对照用 `--no-usb-kbd`，见 K-02 备注）。
   鼠标设备**必须**是 `usb-mouse` 而不是 `usb-tablet`（绝对指针在 OVMF 侧丢帧/无驱动，见 §2 表）。
2. **GuiDemo 进副本**（绕 D5）：把 `GuiDemo.efi` 与一个 ≥12 行、含同前缀文件名的数据目录
   写进**镜像副本**的 ESP1，并改掉副本里的 `\EFI\BOOT\startup.nsh`（仓库里的 `boot/startup.nsh` 不动）。
3. **键盘数据面要够大**：菜单页只有内置 6 行（`GuiDemo/README.md` 口径），不足以验 12/999/0 的直跳，
   所以数字/字母类用例一律在**文件页**跑，目录里预置 14 个 `file_NN.txt` + 3 个 `twin_*.txt`。
   字母前缀用的种子**必须避开命令字母**：列表页键位表里 `r`=SORT_REVERSE、`s`=SORT_NEXT、
   `f`=FILTER 都是**精确单键**，而 `GuiViewKeyLookup` 第一趟只比精确绑定、第二趟才让 a-z 区间兜底
   （`GuiView.c:633-651`，修饰键精确相等闸门在 `:644`；`GuiView.c:518-536`）⇒ 在文件页按 `s` 是**翻转排序**，不是查找 `same_*`。
   故本用例改用 `t`（`twin_*`）；`y`/`n` 在列表页绑在 DIALOG 区（`Zones=Z_DLG`），落在 LIST 区时
   才会退化成 a-z 查找——这条差异本身就是 K-07 的子步骤。

```bash
# 全程 root（losetup/mount 需要），workdir 必须在 /home 下（AGENTS.md：/tmp 被 AppImage 占满）
bash scripts/killtest.sh                                   # QEMU 独占写锁，先清残留
W=/home/bob/etest; mkdir -p $W/shots
cp easyefi-integrated.img $W/k-aa64.img                    # 绝不直接跑模板（污染日志 + 并发秒死）
L=$(losetup -f --show -P $W/k-aa64.img)
mkdir -p $W/esp && mount -t vfat ${L}p1 $W/esp             # P1 = ESP(FAT32)，先于 P3 扫，不依赖 ntfs-3g
mkdir -p $W/esp/EFI/GuiDemo/kdata
cp Build/EasyEfiPkg/RELEASE_GCC/AARCH64/EasyEfiPkg/Application/GuiDemo/OUTPUT/GuiDemo.efi $W/esp/EFI/GuiDemo/
for i in $(seq -w 1 14); do : > $W/esp/EFI/GuiDemo/kdata/file_$i.txt; done
for n in a b c; do : > $W/esp/EFI/GuiDemo/kdata/twin_$n.txt; done   # K-07 同前缀轮转用（'t' 不是命令键）
cat > $W/esp/EFI/BOOT/startup.nsh <<'NSH'                 # 只改副本；语义照抄 boot/startup.nsh
echo -off
load %homefilesystem%\EFI\Drivers\ntfs.efi
map -r
%homefilesystem%\EFI\GuiDemo\GuiDemo.efi
NSH
sync; umount $W/esp; losetup -d $L

# 起 QEMU：--gui 给可 screendump 的帧缓冲，**不带 --mouse** ⇒ 拔掉鼠标的现场
QEMU_QMP_SOCK=$W/qk.sock bash scripts/qemu-run.sh --arch aa64 --image $W/k-aa64.img --gui --timeout 300 &
# 等串口出现 GUI_MARKER（默认 "FS2:"）后再 settle（AA64 KVM 约 8s，X64 TCG 约 25s），然后旁路注入：
cat > $W/k01.actions <<'ACT'
wait:8000
shot:$W/shots/k01-menu.ppm|k01a            # 菜单页
key:down
key:ret
wait:1500
shot:$W/shots/k01-vols.ppm|k01b
assert:changed:k01-page1,0.5               # 页面确实换了（像素）
key:ret                                    # 进第一个卷
wait:2500
shot:$W/shots/k01-files.ppm|k01c
assert:changed:k01-page2,0.5
key:down
key:down
key:ret                                    # 进文本预览
wait:2500
shot:$W/shots/k01-editor.ppm|k01d
assert:changed:k01-page3,0.5
key:page_down
key:page_down
shot:$W/shots/k01-edit-pg.ppm|k01e
assert:changed:k01-pgdn,0.05
key:esc
key:esc
key:esc
key:esc                                    # 回菜单（菜单页 Esc = 退出，见 GuiDemoCore.h:63）
quit
ACT
python3 scripts/qemu-mouse.py --qmp $W/qk.sock --script $W/k01.actions --outdir $W/shots
# QEMU 退出后才能读 P3（独占写锁）：losetup -f --show -P $W/k-aa64.img → mount -t ntfs-3g ${L}p3 →
#   cat .easyefi/logs/easyefi-<N>.log（或降级路径 .easyefi-logs/），把页面顺序按 §7.3 的判据逐条对
```

**为什么不能直接复用 `scripts/qemu-gui-smoke.sh`**：该脚本第 170 行**恒**传 `--gui --mouse`
（一定挂 usb-mouse），且 g1 动作脚本只发指针事件；它的 `--actions` 只能换动作、换不掉设备组合。
要做成一条 `--scene k1`（不挂鼠标 + `key:` 序列 + 合并 evidence）属 G 系列脚本 owner 的一行改动，
本流不改脚本，只在 `tests/expect/gui-*.txt` 里以注释登记（见 §7.6）。

**`key:` 动作的落地细节**（`scripts/qemu-mouse.py` 已支持，`run()` 的 `kind == "key"` 分支）：
`key:` 的参数按 `+` 与空格切分，整串走一次 QMP `send-key`（QEMU 语义是「依次按下、逆序抬起」，
所以组合键写 `key:ctrl+q`、`key:shift+tab`）。qcode 名与 `scripts/qmp-keys.py` 同源；
**仓库历史里实证用过的只有** `up/down/left/right/ret/esc/f10/单字符`（`scripts/v08-keys-aa64.txt`、
`scripts/v08b-keys-aa64.txt`、S21 T3/T4/T6），`tab/home/end/page_up/page_down/f1/shift_*` 的
**QKeyCode 拼写未在本仓库实测** → 首跑前用 `query-keymap` 核对，拼错时 QMP 直接回 `error`
（`qemu-mouse.py` 会把该动作打失败，不会静默）。

### 7.3 K 用例矩阵

证据来源列的取值：**A** = P3 日志 LOG 探针（`LogOps.h` 埋点，QEMU 退出后挂 P3 读）、
**S** = 串口证据（引导阶段/Shell 文本，GUI 接管后不再反映屏幕，见 §1）、
**B** = QMP `screendump` 像素比对（`scripts/qemu-mouse.py` 的 `assert:changed/ink/nonuniform/color`）、
**C** = 人工目测（`shots/*.ppm` 转 PNG 后人眼判读，字形正确性只有这条路，见 G3）。

| # | 用例 / 目的 | 前置条件 | 按键序列 | 期望屏幕或日志证据 | 判据（应当看到什么） | 来源 | 状态 |
|---|---|---|---|---|---|---|---|
| **K-01** | 无鼠标四页全流程（契约不变式 ① 的总闸） | §7.2 K-P0 完成；焦点默认在 LIST；**未挂** `usb-mouse` | ↓…到「文件管理器」→ `ret` → `ret` 选卷 → ↓ 到 `file_01.txt` → `ret` → `page_down`×2 → `esc`×4 | A：`LAUNCH.*Launcher start (GuiDemo GUI` → `GUI.*page menu -> volumes` → `FM.*FM start` → `GUI.*page volumes -> files` → `GUI.*page files -> editor` → `GUI.*page editor -> files` → `LAUNCH.*GuiDemo quit`；B：相邻两帧 `changed>0.5%`；S：退出后串口重新出现 `UEFI Interactive Shell` | 顺序完整且**页日志里 pointer 关键字计数 = 0**（证明没有任何指针事件参与）；只用 ↑↓/Enter/Esc 就走完 启动菜单→磁盘→文件→预览→返回→退出 | A + B + S + C | BLOCKED(D5)，其余未运行 |
| **K-02** | 无 GOP 时键盘路径不得变成砖（降级链） | aa64：**不传** `--gui`（arm virt 无默认 VGA ⇒ 无 GOP）；镜像副本里 TUI Launcher 在位 | 直接复用历史 TUI 闭环：`15 1` `17 ret` `19 y`（`scripts/v08b-keys-aa64.txt`） | S：旧期望 `tests/expect/integrated-aa64.txt` 全 HIT（`EasyEFI`/`P3:OK`/`Return to UEFI Shell`）；A：`LVGLP.*GuiDemo degraded to text: LvglPortInit=` | GUI 起不来就**原样落回 TUI**，键位语义与 GUI 一致（用户不必重学），不 ASSERT、不死循环 | S + A | 未运行（X64 的 q35 默认就有 std VGA，无 GOP 场景属真机项） |
| **K-03** | 单位数字直跳 1 与 9（1-based） | K-P0 + D1/D2/D3 已补；在**文件页**（14 行） | `key:1` `shot:` ；`key:9` `shot:` | B：高亮条外接框 `dirtybox` 落在第 1 / 第 9 行带（行 k 顶边分数 = (72+56k)/屏高，见 §7.4）；A/C：进预览后文件名 = `file_01.txt` / `file_09.txt` | 行首序号显示为 `1.` / `9.`（D3 前提），`1` → 第 **0** 个索引、`9` → 第 8 个索引；`Enter` 执行的是**同一行** | B + C + A(需探针) | BLOCKED(D1/D2/D3) |
| **K-04** | 多位数字连跳（"12" → 第 12 行） | 同 K-03；两次按键间隔 **< 1200ms** | `key:1` `key:2` `shot:` `key:ret` | B：脏区外接框落在第 12 行；A：进入的文件是 `file_12.txt` | 落第 12 行，**不是**第 2 行（首字符是数字即进数字模式，后续数字是追加而非重新开始） | B + C + A(需探针) | BLOCKED(D1/D2/D3) |
| **K-05** | 越界钳到末行（999） | 同 K-03（14 行） | `key:9` `key:9` `key:9` `shot:` | B：高亮落在**最后一行**；C：回显条带显示 `999`（回显文案在 `GuiDemoCoreKeyBarText` 里，glue 未画 → D7′，首跑按「像素位置」判，不按回显判） | 选中 = `TotalRows-1`（实现核对：`GuiViewTypeAheadLocate` 里 `Target >= Count → Target = Count-1`，`GuiView.c:1173-1176`，注释原话「越界钳到末行，而不是什么也不做」）；不得回绕到第 1 行。补两个子步骤：① `key:9`×9（9 位 > `GUI_TYPEAHEAD_MAX_CHARS=8`，`GuiView.h:311`）→ 缓冲满后**不再追加但仍算消费**（`GuiView.h:335`），期望停在末行；② 目标行灰显时**向后环绕**找第一个可用行（`GuiView.c:1177-1189`），全灰显则什么都不动。注意 TUI 侧是**忽略越界**（`TuiWidget.c:203` `Target >= L->Count → return EFI_SUCCESS`），两者行为不同，不许拿 TUI 结论代替 GUI 判据 | B + C | BLOCKED(D1/D2/D3) |
| **K-06** | 单按 `0` = 第 10 项；`00` 是非法序号 | 同 K-03 | ① `key:0` `shot:` ② 回到第 1 行锚定后 `key:0` `key:0` `shot:` | B：①高亮在第 10 行带；②高亮**原地不动**；C：①行首序号 `10.` | 实现核对：`T->Len == 1 && Buf[0]=='0' → Ord = 10`（`GuiView.c:1166-1168`），与 TUI 一致（`TuiWidget.c:198-199`）；`Ord == 0`（"00"/"000"）**刻意返回 EFI_NOT_FOUND 且不写 `*Row`**（`GuiView.c:1168-1170`）⇒ ②的判据是「无任何变化」而不是「跳到第 1 行」。③再验累积：`0`→`1` = 第 1 行（首位是数字即进数字模式） | B + C | BLOCKED(D1/D2/D3) |
| **K-07** | 字母前缀查找 + 同前缀连打轮转 + 命令字母优先 | 目录含 `twin_a/twin_b/twin_c`（按名称排序相邻，见 §7.2 第 3 条）；D1/D2/D3 已补 | ① `key:t` ×3，每次后 `shot:`；② `key:r`（或 `key:s`）一次 `shot:`；③ `key:shift+t`（大写）一次 | B：①三次高亮框依次落在三个 `twin_*` 行，第三次环绕回第一个；②高亮框**不跳行**（列表页 `r`=翻转排序 / `s`=换排序键，画面表现是**整个列表重排**，与查找是两种像素形态）；③命中与否都是结论 | ①同字符连打=轮转而不延长前缀（`GuiViewTypeAheadFeed` `GuiView.c:1113-1116`），落点「严格取 From 之后并环绕」（`GuiView.c:1206-1215`）；行号前缀不参与匹配（`GuiViewLabelSkipNumber`，`GuiView.c:1293`）。②验证「表序即优先级 + 精确单键优先于字符类」这条真实生效（命令字母若被 a-z 吞掉，说明有人把区间行提到了命令行前面）。③**待验证的行为分叉**：查表先按 `Mods` 精确相等（`GuiView.c:644`），a-z 区间行绑的是 `GUI_MOD_NONE`，而大写 `T` 是否带 `GUI_MOD_SHIFT` 取决于 glue 怎么从 `LVGL_KBD_MOD_SHIFT` 填 `GUI_KEY_IN.Mods`（输入层已上报，`InputKeyboard.c:79-91`）⇒ 带 SHIFT 就命中不了区间行，**大写查找可能失效**；首跑要把两种结果都记下来，别默认 PASS | B + C + A(需探针) | BLOCKED(D1/D2/D3)；③为分叉项 |
| **K-08** | 无命中不改选中 | 同上；先按 `key:1` 锚定第 1 行并 `shot:` 作基线 | `key:z` `key:z` `shot:` | B：`assert:changed` 的 `dirtybox` **只覆盖回显条带**（列表区 y 分数区间之外无变化） | 前缀无命中 → 选中行像素不变（契约：`EFI_NOT_FOUND` 时 `*Row` 不写）。现有 `assert:changed` 只有整帧占比 + 外接框，给不出「区域不变」的正面断言 ⇒ 靠 `dirtybox` 分数区间判，或等新探针 | B + C | BLOCKED(D1/D2) |
| **K-09** | 1200ms 静默超时后重新开始 | 同上 | `key:1` `wait:1300` `key:2` `shot:` | B：高亮在**第 2 行**（不是第 12 行）；C：回显条在超时后已消失 | 超时判静默后缓冲清空，下一次按键是全新的一轮（契约 `GuiViewTypeAheadExpired`；阈值 `GUI_TYPEAHEAD_TIMEOUT_MS=1200` 是编译期宏，DEC 里**没有**对应 PCD（见 `docs/lvgl-gui-design.md` §6.2 与 architecture.md R10）→ 将来若真把它提升为 PCD 并改了值，本用例的 `wait:` 要跟着改） | B + C | BLOCKED(D1/D2) |
| **K-10** | Tab / Shift+Tab 焦点区环绕（非模态页） | D1/D2 已补**且** group 内挂了 ≥2 个对象（否则 D4 让本用例无从成立） | `key:tab` ×3 → `key:shift+tab` ×3，每步 `shot:` | B：焦点环（LVGL 画在聚焦对象上）依次在 LIST→HEADER→TOOLBAR→LIST 之间移动；A：需要「焦点区变更」类新探针才能自动断言 | 契约侧是 `Z_NAV = LIST|HEADER|TOOLBAR` 上的 `GUI_KA_FOCUS_NEXT/PREV`（`GuiView.c:532-533`，菜单表同键在 `GuiView.c:507-508`），走 `GuiViewFocusMove`（定义 `GuiView.c:877`），在 `Present` 位集内前进/后退并**环绕**。**实测前必须知道的一个实现细节**：核心在模态时把查表区强制成 DIALOG（`GuiDemoCore.c:1496`），而 Tab 的 `Zones=Z_NAV` 不含 DIALOG ⇒ 模态期间按 Tab 的表现是**查表失败、什么都不动**（`GuiViewKeyLookup` 返回 EFI_NOT_FOUND → `EFI_NOT_READY`，状态零改动），不是「在对话框里轮转」。`GuiView.h:216` 写的「存在即抢占，Tab 出不去」正是这个意思，判据要按「无变化」写，别按「焦点环在按钮间移动」写。Shift+Tab 依赖 `SimpleTextInputEx`：若 A 里出现 `LVGLI.*keyboard: SimpleTextIn fallback`（`InputKeyboard.c:652`），本用例的 Shift+Tab 子步骤判「环境不支持」而非 FAIL | B + A(需探针) + C | BLOCKED(D4) |
| **K-11** | 模态确认框的抢占与还原 | 存在高危行（`GUI_ROW_RESET`，`Danger=TRUE`） | `key:ret`（触发确认）→ `key:n` → `key:tab` → `key:ret` → `key:y` | B：确认横幅出现/消失各一次；A：`GuiDemoCoreConfirm` 一侧的答复落地；退出时串口重新出现 Shell 横幅 | 进模态后 `esc` 只关模态不退出页面；`n` 撤销并**把焦点还原到进入前的区/行**（`GuiViewFocusExitModal`，定义 `GuiView.c:920`；核心在失败/取消路径也先解模态：`GuiDemoCore.c:1953` 注释「模态解除先于一切」），`y` 才执行。抢占的证据：确认框由 `GuiViewFocusEnterModal`（定义 `GuiView.c:906`，调用点 `GuiDemoCore.c:630`）建立，此后 Y/N 走 DIALOG 区（`GuiView.c:515-516`、`:544-545`），↑↓ 一类 `Z_LIST` 绑定应当**按不动**（子步骤：模态期间连按 `key:down`，期望高亮不变） | B + A(需探针) + C | BLOCKED(D1/D2) |
| **K-12** | F1 帮助层键盘进出 | D1/D2/D7′ 已补（**契约侧文案已就位**：`GuiViewKeyHelpBuild` `GuiView.c:797`、核心 `HelpOpen` `GuiDemoCore.c:1043` 原样拼表内容；缺的是 glue 把它画上屏） | `key:f1` `shot:` → `key:esc` `shot:` → 再 `key:f1` → `key:f1` | B：帮助层帧非全屏同色且与基线帧 `changed>2%`；C：帮助层是**键位表本身**（KeyText/DescZh 两列，含「1-9 / 0 序号直跳」「a-z 首字母查找」「Tab 切换焦点区」「F1 / ?」） | 帮助层可由键盘进、键盘出（`GUI_KA_HELP`，`Zones=Z_ANY` → 模态内也生效，`GuiView.c:509/536`）；再按一次 F1 = 关闭（同一枚键的两个方向）。**当前状态**：`GuiLvgl.c` 里 grep `help` 零命中 → 帮助层在屏幕上不存在，本用例首跑预期「按 F1 后帧无变化」，这是 D7′ 的取证而不是 GUI 缺陷 | B + C | BLOCKED(D2/D7′) |
| **K-13** | Home / End 跳首末 + 跳过灰显 | 列表里存在灰显行（`Enabled=FALSE`，菜单页的架构不匹配项） | `key:end` `shot:` → `key:home` `shot:` → `key:end` `key:down` `shot:` | B：高亮框落在末行带 / 首行带；C：灰显行序号前缀是 `-`（`GuiViewMarkerText`） | `End` 落**最后一个可用行**（不是最后一个行），`Home` 落第一个可用行；`End` 之后再按 ↓ 应环绕或停在边界（契约 `GuiViewMenuMove` 写的是**环绕**：末行 ↓ → 首行） | B + C | BLOCKED(D1/D2) |
| **K-14** | PgUp/PgDn 与 `VisibleRows=0` 的退化 | 正常视口（`VisibleRows≥6`）+ 一个刻意极短的视口 | `key:page_down` ×2 `shot:` → `key:page_up` `shot:` | B：每次翻页后高亮框跳到本页首/末行；A：TopRow 变化 | 整页滚动量 = `VisibleRows`，选中同步到本页首/末行，末尾页不露白（`GuiViewPageBy` 钳到 `TotalRows-1`）。**`VisibleRows=0` 分支**：`GuiViewScrollBy/PageBy` 的实现是**直接 return**（`GuiView.c:411/427`）⇒ 期望「按 PgUp/PgDn 什么都不动、不崩、不死循环」；该分支在 QEMU 里要屏高 ≤223px 才走得通，**主判据落在宿主单测**（`GuiViewListMetrics` 喂短矩形），QEMU 侧列为真机可选 | B + A + 宿主单测 | BLOCKED(D1/D2)；0 行分支未运行 |
| **K-15** | **键盘 ENTER 不得被当成指针点击**（已知高危回归点，单列） | 焦点在 Panel（默认聚焦 `GuiLvgl.c:829`；注意 kbd group 里是**两个**对象：Panel `:827` + UpBtn `:828`，"唯一对象"是旧说法）；`kdata/file_01.txt` 可见 | 在文件页锚定一行后**只按一次** `key:ret`，再 `shot:`×2 | A：**恰好一条**该行的进入/执行记录（现有埋点：`GUI.*page files -> editor` 出现 1 次；`EXEC.*step4 LoadImage` 计数 1）；B：只发生一次页面切换；C：预览页只前进一层 | 一次 Enter = 契约上的**一个**动作。LVGL keypad 路径对 ENTER 会派发 **`LV_EVENT_KEY` + `LV_EVENT_PRESSED`（`lv_indev.c:775-783`）+ 抬起时的 `RELEASED`/`SHORT_CLICKED`/`CLICKED`（`lv_indev.c:850-858`）共 5 个事件**；`GuiLvgl.c:438`（`OnPanelPressed` 定义 `:426`）的类型过滤只挡 PRESSED（`lv_indev_get_type != LV_INDEV_TYPE_POINTER` → return），Panel 只有 PRESSED + KEY 两个注册（`:818`、`:819`）；CLICKED 一族今天只有 `UpBtn` 注册（`GuiLvgl.c:802`），而 **UpBtn 是在 kbd group 里的**（`:828`，Panel `:827`，默认聚焦 Panel `:829`）⇒ 键盘回车会同时喂 `OnUpKey` 的 KEY 路径与被 lv_indev 模拟出的 CLICKED，拦住第二遍的是 `OnUpClicked`（定义 `:476`）开头那道**同样的**指针过滤（`:493`，`:486-490` 的注释把理由写明了：否则 Enter 走两遍 GoUp 且探针谎报鼠标）⇒ 现状**安全但脆**：安全靠"每个 CLICKED 回调自带 indev 类型过滤"这条纪律，将来任何进 group 的行对象新注册 CLICKED 而漏掉过滤，就会「回车 = 执行两遍」。判据必须是「恰好一次」，不能是「≥1 次」 | A(需新探针) + B + C | BLOCKED(D5)；过滤逻辑属静态可核、运行期未测 |
| **K-16** | 高危条目（重启）经键盘必须 Y/N 二次确认，不得一步执行 | 菜单页含 `GUI_ROW_RESET`（红 + `!`） | `key:end`（或 ↓ 到重启行）→ `key:ret` → `shot:` → 等 3s → `shot:` | B：确认横幅出现（文案 `确认要重启电脑？按 Y 执行，按 N 取消`，`GuiDemoCore.c:31`）；S：QEMU **没有**重启（串口不出现第二遍 `BdsDxe: starting Boot`）；A：`LAUNCH.*GuiDemo reset requested` 在此刻**不存在** | 第一次 `Enter` **绝不**直接 `Reset()`：必须停在模态确认。随后 `key:n` → 回列表且无 reset 记录；再走一遍 Enter + `key:y` → A 出现 `GuiDemo reset requested` 且串口出现第二次 `BdsDxe: starting Boot`（`reset_count=1`，与 TUI 侧 `v08-keys-aa64.txt` 的 `y` 语义一致） | B + S + A | BLOCKED(D1/D2) |
| **K-17** | 有鼠标时：点击与 Enter 是同一个动作（幂等对照） | K-P0 的副本 + **额外**挂一次 `--mouse`（`-device usb-mouse`，排在 `qemu-xhci` 之后；绝不 `usb-tablet`） | 两跑对照：① `home` `movep:x,y` `click:left,150`；② `key:ret`（同一行、同一页） | A：①产生 `GUI.*pointer hit page=… x=… y=…`（`GuiLvgl.c:468`）+ 一次页面切换；②产生 `GUI.*page … -> …` 但 **pointer 计数 0** + 一次页面切换；B：两条路径的最终帧应当**同构**（同页同行为基准，`assert:nonuniform` 通过 + 与对方末帧的差异只落在焦点环那几个像素） | 两条入口调用的动作枚举与落点行号**完全相同**（`GuiViewHitTestList` 与 `GuiViewMenuSelect/Move` 同一条代码路径，契约 `GUI_KA_ACTIVATE` 注释）；差别只允许是「有没有那行 pointer 埋点」。若 ②多切了一页或多执行一次动作 → K-15 的回归 | A + B | BLOCKED(D5)；`pointer_hit` 今天仍在期望文件里被注释（镜像无 GuiDemo，裁定 2） |

### 7.4 几何与分数：K/B 类判据的计算口径（别再用猜的分数）

`GuiDemoCore.c:780-785` 给出列表视口：`Y = GUI_TITLE_BAR_H = 72`，`Height = ScreenH - 72 - 56 - 48`，
`X = 24`，`Width = ScreenW - 48`。字号取 `GUI_FONT_PX_SMALL = 16`（`GuiLvgl.c:627`）⇒
`RowHeight = 48`、`RowPitch = 48 + GUI_ROW_GAP(8) = 56`、`VisibleRows = (Height + 8) / 56`。
于是第 k 行（0-based）的行首分数与中心分数是**可算的**：

| 屏 | 行 k 顶边分数 | 行中心分数 | VisibleRows（预期，未实测） |
|---|---|---|---|
| 1024x768（aa64 ramfb 常见） | `(72 + 56k) / 768` | `(72 + 56k + 24) / 768` | 10 |
| 1280x800 | `(72 + 56k) / 800` | `(72 + 56k + 24) / 800` | 11 |
| 3840x2160（4K 真机） | `(72 + 56k) / 2160` | `(72 + 56k + 24) / 2160` | 35 |

⇒ **本文 §2/§3 里 `GUI_ROW0_Y=0.18 / GUI_ROW_H=0.055` 的默认分数与契约几何对不上**
（768p 下应为 0.094 / 0.073，800p 下 0.090 / 0.070）。K-17 与 G2 的行定位在首跑前**必须**
按上表重算，否则会整体偏下 1–2 行，把「点不中」误判成 GUI 缺陷。这是判据侧的错，不是产品的错。

### 7.5 指针断言 ↔ 键盘等价（R6 的强制对照表）

| 现有断言（`tests/expect/gui-*.txt`） | 是否依赖指针 | 键盘等价（本流要求的写法） | 现状 |
|---|---|---|---|
| `GUI-ASSERT id=g1-click-action ok=1`（§3 的 G2/期望文件第 5 条） | **是**（`click:left` 后的 B→C 脏区） | `K-01` 的 `assert:changed:k01-page*`（`key:ret` 驱动的 A→B 脏区） | 键盘等价**尚未**进 PASS 门槛（缺不挂鼠标的场景），已在两个 expect 文件里以注释登记 |
| `LOG-ASSERT name=pointer_hit`（已注释） | **是**（唯一能证「是鼠标点中的」） | `K-15` 的「Enter 恰好一次动作」类断言（需要新探针 + 计数式断言） | 两条都在注释里，理由分别写在 expect 文件内 |
| `GUI-ASSERT id=g1-hover-dirty`（证据级，不进门槛） | **是**（hover 态） | `K-10`/`K-13` 的焦点环位置（键盘态的高亮） | 等价物依赖 D4，未运行 |
| `LOG-ASSERT name=fm_started ok=1` | 否（页面进入即可） | 同一条 | **但式样有歧义**：`FM.*FM start` 与 TUI 版 FileManager 的埋点同形（`FileManagerGlue.c:239` 也是这句），镜像里只有 TUI 时照样 HIT ⇒ 它证明「进了文件管理器」，不证明「在 GUI 里用键盘进的」。GUI 专属式样应是 `FM start \(GuiDemo GUI`，已在 expect 注释登记 |
| `LOG-ASSERT name=launcher_start ok=1` | 否 | 同一条 | 同样歧义：`LAUNCH.*Launcher start` 同时匹配 `LauncherGlue.c:594`（TUI）与 `GuiDemo/UefiMain.c:441`（GUI） |

### 7.6 判读纪律（防假绿）

- `LOG-ASSERT` 只判「存在」，不判「次数」。K-15 / K-16 的判据是「恰好一次」，现有原语给不出 ⇒
  要么新埋点自带计数（例如 `… fires=%u`），要么脚本加 `grep -c` 式断言。两者都由别的流实现，
  本流只在 expect 文件里以注释登记，**不写死名字未知的 ERE**。
- 「屏幕变了」不等于「变对了」：`assert:changed` 只看占比 + 外接框。数字直跳类用例（K-03…K-09）
  在无新探针前必须配一张 `shot` 人工判读（来源 C），否则任何一次重绘都算 HIT。
- 拔掉鼠标的现场**不挂** `usb-mouse`，但 `qemu-mouse.py` 的 `home`/`movep` 动作会因无 handler
  被 QEMU 拒发（§2 表）⇒ K 场景的动作脚本里不得混入指针动作（除 K-17 的对照跑）。
- X64 全场景 TCG：引导约 2 分钟、子应用启动慢 ⇒ K 用例的 `wait:` 至少给到 AA64 的 3 倍，
  并把 `GUI_SETTLE` 调到 25–40s（§3 G1/G2 的告诫同样适用）。
- **本节 17 条没有任何一条已经跑过。**首轮实测后要回写：D1–D7 是否已补、qcode 实际拼写、
  `VisibleRows` 实测值、分数几何表、以及被注释的 K 断言哪些可以放开。

## 8. Fedora 构建机核对清单（M 系列）

**这一节存在的全部理由**：S22 的 LVGL 栈在 Windows 侧写完，**从未编译、从未链接、从未运行**。
`AGENTS.md` 已写明「本机无 edk2/gcc/make/node/python，任何"已编译/已测试"的说法都不可信」——
本节把它变成可勾选、可执行、可回写的动作序列。所有「预期」都是**待验证**，不是结论。

环境事实（`AGENTS.md` 2026-11-30 起主力构建机）：内网 Fedora aarch64（地址只写在本地的 `AGENTS.md`，不入库），
**无外网、无 Docker、无 node**，有 `/dev/kvm`；edk2 树在仓库外 `~/.cache/easyefi/edk2`
（锁 SHA `2970e5699ba6267f3384ffab20f96647578aebc8`，见 `docs/pins/S00-edk2.md`）；
单模块构建 `bash scripts/build-one.sh <inf> <X64|AARCH64> [toolchain] [dsc]`，
**X64 = `CLANGDWARF`、AARCH64 = `GCC`**，`-b RELEASE`（`scripts/build-one.sh` 里写死）。

> **口径冲突先记下**（写下这条时本流不改这些文件，留给各自 owner；**2026-12-03 已按条处理，见各条注**）：
> ① `AGENTS.md`、`GuiDemo/README.md`、`docs/lvgl-gui-design.md` §8 写的是 `bash build-one.sh` /
> `bash ~/EasyEFI/build-one.sh`，而仓库里**只有 `scripts/build-one.sh`**（本机 `ls build-one.sh` = 不存在）；
> **2026-12-03 处理状态**：`docs/build-recipe.md`、`docs/font-cjk-budget.md`、`docs/lvgl-gui-design.md` §8、
> `LvglInputLib/README.md` 已统一为 `bash scripts/build-one.sh` 并在 build-recipe 里写明"裸写会命中
> 构建机 `$HOME/EasyEFI/build-one.sh` 那份没有 DSC 预检的老脚本"；仍未改的只有 `AGENTS.md`（gitignore，
> 不入库）；`GuiDemo/README.md` 已随下面的 ② 一并改成 `bash scripts/build-one.sh`。
> ② `GuiDemo/README.md:37` 的产物路径 `Build/EasyEfiPkg_<Arch>_*_DEBUG_GCC5/<Arch>/…/GuiDemo/GuiDemo/OUTPUT/`
> 与实际布局不符——`build-one.sh` 是 `-b RELEASE`，`scripts/integrate.sh:21` 用的路径是
> `Build/EasyEfiPkg/RELEASE_<TC>/<Arch>/EasyEfiPkg/<目录>/<模块>/OUTPUT/<模块>.efi`，且**只有一层**模块目录；
> **2026-12-03 已证实并修好**：本机 `Build/` 树里有
> `Build/EasyEfiPkg/RELEASE_GCC/AARCH64/EasyEfiPkg/Application/Editor/Editor/OUTPUT/Editor.efi`
> （同目录还有 `Editor.efi/.lib/.map/AutoGen.obj`），布局与上面那条完全一致；
> `GuiDemo/README.md` 的产物行已按此改写。
> ③ `docs/build-recipe.md` 整篇仍是「Docker 容器 easyefi-build + macOS HVF + `scripts/build-module.sh`」的旧口径，
> 与 AGENTS.md 的 Fedora 原生口径冲突（该文件里的 `S00 出口标准` 打勾项属旧环境历史，不是 S22 结论）。
> ④ `tests/expect/gui-*.txt` 由 `scripts/qemu-gui-smoke.sh` 消费（打在合并 evidence 上）；
> `scripts/qemu-itest.py` **不读期望文件**，它的 T1–T7 是硬编码 `mark()`，`--mouse-script` 只把动作脚本
> 交给 `qemu-mouse.py`。本清单与 §7 的命令一律按此口径写。

### M0 前置（树与源列表；全部本机已核过命令语法，服务器尚未跑过）

- [ ] **M0-1 edk2 树存在且 SHA 匹配**
  命令：`git -C ~/.cache/easyefi/edk2 rev-parse HEAD`
  预期：`2970e5699ba6267f3384ffab20f96647578aebc8`（**短 SHA 2970e569 的展开**，`docs/pins/S00-edk2.md:5`）。
  再核：`git -C ~/.cache/easyefi/edk2 status --porcelain` 应为空；
  `git -C ~/.cache/easyefi/edk2 submodule status` 里 `brotli`×2 / `mipisyst` / `jansson` **不得带前导 `-`**
  （浅克隆不填则 MdePkg.dec 无条件引 mipisyst 头 → error 000E，AGENTS.md 已记）。
  判据：任一不符就停在这里，别去猜编译失败的原因。
- [ ] **M0-2 BaseTools 在共享 edk2 树内编过**
  命令：`ls ~/.cache/easyefi/edk2/BaseTools/Source/C/bin/`
  预期：含 `GenFw`、`AutoGen` 等可执行文件；缺则报 `Unable to find the real 'GenFw'`（S00 实证踩坑）。
  注：服务器无 Docker，故**不存在**「:ro 挂载遮蔽镜像内预编译版本」那条坑，直接原地 `make`。
- [ ] **M0-3 LVGL 镜像在位（服务器无外网 → 用离线副本）**
  命令：`bash third_party/lvgl/fetch.sh --from-file ~/lvgl-9.2.2.tar.gz`
  预期：`sha256sum -c` 过（锁值 `8a5e3022…efb5a0e`，`docs/pins/S22-lvgl.md:12`），解出 `third_party/lvgl/src/`，
  并生成**镜像根**的 `lvgl.h / lv_version.h / lv_conf_template.h / LICENCE.txt`（与 `src/` 同级，
  上游 `#include "../../lvgl.h"` 依赖这个布局；66 个 TU 用这一句，本机已数）。
  判据：`ls third_party/lvgl/src/.pin third_party/lvgl/lvgl.h` 两个都在。
- [ ] **M0-4 生成物幂等（连跑两次无 diff）**
  命令：
  ```bash
  sha256sum EasyEfiPkg/Library/LvglLib/LvglLib.inf
  python3 scripts/gen-lvgl-sources.py; python3 scripts/gen-lvgl-sources.py
  sha256sum EasyEfiPkg/Library/LvglLib/LvglLib.inf     # 两行必须完全相同
  python3 scripts/gen-lvgl-sources.py --check          # 收尾必须成功退出
  ```
  预期：写入模式打印 `…/LvglLib.inf: 311 mirror sources + lv_conf.h`；
  `--check` 打印 `…/LvglLib.inf is up to date (311 mirror .c)` 且 rc=0。
  幂等的原因（脚本已核）：`open(..., newline="\n")` 写死 LF，且 `[Defines]` 的 `FILE_GUID`
  是脚本里的常量（改 GUID = EDK2 认成另一个模块）。
  判据：`--check` 另有两种失败文案——`is not pure ASCII`（该 INF 被要求**纯 ASCII**，
  顺带等于 BOM 检查）与 `differs from generated output (on-disk N lines vs generated M lines)`。
  出现第二种说明有人手改了生成物，回去改 `scripts/gen-lvgl-sources.py` 而不是改 INF。
- [ ] **M0-5 311 条目与磁盘逐一对得上**
  命令：
  ```bash
  awk '/^\[Sources\]/{f=1;next} /^\[/{f=0} f' EasyEfiPkg/Library/LvglLib/LvglLib.inf \
    | grep -o '[^ 	]*\.c' | sed 's|^\.\./\.\./\.\./||' > /tmp/inf.txt
  wc -l < /tmp/inf.txt                       # 预期 311
  find third_party/lvgl/src -name '*.c' | wc -l   # 预期 311
  while read -r f; do [ -f "$f" ] || echo "MISSING $f"; done < /tmp/inf.txt   # 预期空
  sort /tmp/inf.txt | uniq -d                # 预期空（无重复条目）
  ```
  判据：四个数分别是 311 / 311 / 空 / 空（本机 2026-12-03 已跑，**完全一致**；
  这条是唯一一条本流在 Windows 侧真跑过的——但它只证「清单与磁盘一致」，不证能编译）。
  `docs/pins/S22-lvgl.md:13` 的三方一致（fetch 计数 == 脚本收集数 == INF `[Sources]` 行数）以本条为准。

### M1 编译面（两个 toolchain 都要过）

- [ ] **M1-1 六个模块 × 两个架构全过**
  命令（**edk2 build 不可并发**，串行跑；AGENTS.md）：
  ```bash
  bash scripts/build-one.sh EasyEfiPkg/Library/LvglLib/LvglLib.inf            AARCH64 GCC
  bash scripts/build-one.sh EasyEfiPkg/Library/LvglLib/LvglLib.inf            X64     CLANGDWARF
  bash scripts/build-one.sh EasyEfiPkg/Library/LvglPortLib/LvglPortLib.inf    AARCH64 GCC
  bash scripts/build-one.sh EasyEfiPkg/Library/LvglInputLib/LvglInputLib.inf  AARCH64 GCC
  bash scripts/build-one.sh EasyEfiPkg/Library/LvglFontCjkLib/LvglFontCjkLib.inf AARCH64 GCC
  bash scripts/build-one.sh EasyEfiPkg/Application/GuiDemo/GuiDemo.inf        AARCH64 GCC
  bash scripts/build-one.sh EasyEfiPkg/Application/GuiDemo/GuiDemo.inf        X64     CLANGDWARF
  ```
  预期产物：`Build/EasyEfiPkg/RELEASE_GCC/AARCH64/EasyEfiPkg/Application/GuiDemo/OUTPUT/GuiDemo.efi`、
  `Build/EasyEfiPkg/RELEASE_CLANGDWARF/X64/…`（路径公式取自 `scripts/integrate.sh:18,21`，
  **不是** `GuiDemo/README.md:38` 写的那串 `DEBUG_GCC5` + 双层目录）。
  判据：`LvglFontCjkLib` 在**没有烘焙产物**时也必须过（`__has_include` 探不到 `generated/` 时
  ① 层整层编译为空；本机核到该库目录下现在只有 `BakedFonts.h`，无 `generated/`）。
  平台构建还需要 `EasyEfiPkg/EasyEfiPkg.dsc` 的 6 条 `!include`（本机核到已在 63-68 行）。
- [ ] **M1-2 告警面评估（不是消灭告警）**
  命令：`bash scripts/build-one.sh EasyEfiPkg/Library/LvglLib/LvglLib.inf AARCH64 GCC 2>&1 | tee ~/lvgl-aa64.log`
  预期：**首次编译出现大量 `warning:`**（上游 311 个 TU，`LvglLib.inf` 已窄化一批 `-Wno-`：
  `unused / unused-but-set-variable / unused-parameter / maybe-uninitialized / format /
  sign-compare / type-limits / stringop-overflow`，且两行都带 `-Wno-error`）。
  判据：`grep -c "error:" ~/lvgl-aa64.log` = 0 是硬门槛；告警数**不设**门槛，
  只要求 ① 每条 `-Wno-*` 在 INF 里有单行理由（脚本模板已写）② 新出现的告警用**新的窄 `-Wno-<name>`**
  收敛，**绝不 patch 上游**（`docs/pins/S22-lvgl.md:21` 的 PRISTINE 约定）。
  `CLANGDWARF` 那行额外带 `-Wno-unknown-warning-option`（若干 GCC-only 的 `-Wno-` 名 clang 不认识）——
  反向不成立：若 GCC 报 `unrecognized command-line option`，说明脚本往 GCC 行加了 clang-only 项。
- [ ] **M1-3 `..` 相对源路径能否被 BaseTools 解析**
  命令：`find Build -name 'lv_obj.o' -path '*LvglLib*'`
  预期：**恰好一处**，且路径里不含 `..`（obj 应落在模块自己的 OUTPUT 下）。
  依据（设计侧已核，仍未实测）：`Common/Misc.py` 的 `PathClass.__init__` 先调
  `MultipleWorkspace.getWs()`（"Remove any '.' and '..' in path"），`normpath` 后 `SubDir` 变成
  `third_party/lvgl/src`——前提是**构建机上该路径真实存在**（`getWs` 用 `os.path.exists` 判），
  所以 M0-3 必须先跑。失败征状：`sources do not exist` 或 0 个 obj。
  回退（备好未用）：把镜像复制/软链进 `EasyEfiPkg/Library/LvglLib/lvgl/`，
  改 `scripts/gen-lvgl-sources.py` 顶部 `SRC_REL_PREFIX = "lvgl/src/"` 后重跑脚本，INF/移植层代码不动。
- [ ] **M1-4 `-DLV_CONF_PATH=…` 的引号/转义在两条链上安全**
  当前值：`-DLV_CONF_PATH=../../../EasyEfiPkg/Library/LvglLib/lv_conf.h`（`LvglLib.inf` `[BuildOptions]`
  的 `GCC:*_*_*_CC_FLAGS` 与 `CLANGDWARF:*_*_*_CC_FLAGS` 各一份，值**不带引号**——
  `lv_conf_internal.h:52-54` 的 `__LV_TO_STR(x)` 会自己加引号，值里再带引号就变成 `#include ""…""`）。
  命令（在构建机上做的**单 TU 语法检查**，绕开 EDK2 只验引号链）：
  ```bash
  cd ~/EasyEFI
  gcc -fsyntax-only -w -DLV_CONF_PATH=../../../EasyEfiPkg/Library/LvglLib/lv_conf.h third_party/lvgl/src/core/lv_obj.c   # 预期：通过
  gcc -fsyntax-only -w third_party/lvgl/src/core/lv_obj.c    # 负例对照：不给宏 ⇒ 预期报找不到 ../../lv_conf.h
  ```
  判据：负例**必须**失败（本机核到 `third_party/lvgl/lv_conf.h` 不存在，回退分支 `#include "../../lv_conf.h"`
  指向的就是它）——负例失败 + 正例通过，才说明「配置真的被找到了」而不是被默认值蒙过。
  若正例还要额外 `-I`，只补 `-I third_party/lvgl/src`，**不要**给 `-D` 的值加引号或改成绝对路径。
  该宏值只含 `字母 / . / - / / =` 四种字符，对 bash 与 make 都无需转义（这是「两套 shell 安全」的判据本身）。
- [ ] **M1-5 `LV_DRAW_BUF_STRIDE_ALIGN=1` 对 DIRECT 渲染的必要性**
  命令：`grep -n "LV_DRAW_BUF_STRIDE_ALIGN\|LV_DRAW_BUF_ALIGN" EasyEfiPkg/Library/LvglLib/lv_conf.h`
  预期：`1` 与 `4`（本机核到 lv_conf.h:43/47）。
  为什么必需：`LvglPortLib/DisplayGop.c` 的 flush 把 `Delta` 直接算成
  `mHor * sizeof(EFI_GRAPHICS_OUTPUT_BLT_PIXEL)`（DIRECT）或 `Width * 4`（PARTIAL）（该文件 150/159 行），
  而 `lv_draw_buf.c` 的 `width_to_stride()` 会把行跨距向上补到 `LV_DRAW_BUF_STRIDE_ALIGN` 的倍数——
  ALIGN=1 时补齐是恒等操作 ⇒ stride 恰为 `w*4`，`Delta` 才成立。若改成 64，每行错位 → 斜切/花屏。
  判据（运行期，属 M2）：画一条**竖直线**，屏上必须不偏；或断言
  `lv_draw_buf_width_to_stride(hor, LV_COLOR_FORMAT_XRGB8888) == hor * 4`（宿主单测更便宜）。
- [ ] **M1-6 `CompilerIntrinsicsLib` 必须按「库名」映射**
  命令：`grep -n "CompilerIntrinsicsLib" EasyEfiPkg/Library/LvglLib/module.dsc.inc EasyEfiPkg/Library/LvglLib/LvglLib.inf`
  预期：两处都有——`.inf` 的 `[LibraryClasses]` 按名字消费，`.dsc.inc` 里
  `CompilerIntrinsicsLib|MdePkg/Library/CompilerIntrinsicsLib/CompilerIntrinsicsLib.inf` 显式给实例。
  为什么：`MdeLibs.dsc.inc` 只挂 **NULL 形式**，按名字引用的库必须自己映射（AGENTS.md S22 节）。
  判据：链接期无 `undefined reference to 'memcpy'/'memset'`（clang 与 gcc 都会为结构体拷贝/清零循环
  合成这两个调用，而 LVGL 自己的 `LV_USE_STDLIB_STRING=BUILTIN` 不提供 libc 版本）。
  任何新链 `LvglLib` 的 DSC（例如把 GUI 接进别的平台构建）都要重复这条映射。
- [ ] **M1-7 tiny_ttf 的数学后端 = 全仓第一个用 `double` 的 UEFI 模块**
  事实：`lv_conf.h` 把 stb_truetype 的 4 个 libm 依赖重定向到自实现
  `LvglPortLib/LvglMath.c`（`LvglStbPow/Fmod/Cos/Acos`），精度是**对 awk 抄本**实测的
  （cos/sin ≤3.9e-13、acos ≤5.5e-13、pow 相对 ≤9.4e-12、fmod 精确，见 `docs/pins/S22-lvgl.md:74-85`）——
  **不是对编译后的 C 测的**。
  命令（编译后核真实调用面）：
  ```bash
  o=$(find Build -name 'lv_tiny_ttf*.o' | head -1); nm -u "$o" | grep -Ei 'pow|fmod|cos|acos|__.*[df]3'
  ```
  预期：**空**（四个符号已被 `LvglMath.c` 吃掉，不该有 libm/软浮点 helper 残留）。
  X64 侧用 `llvm-nm`（CLANGDWARF）。浮点 ABI 判据：
  ```bash
  grep -RniE "general-regs-only|soft-float" ~/.cache/easyefi/edk2/Conf/tools_def* EasyEfiPkg 2>/dev/null
  grep -nE "undefined reference to '(__|.*(df3|sf3))'" ~/lvgl-aa64.log ~/lvgl-x64.log
  ```
  预期：两条都空 ⇒ AARCH64 没有 `-mgeneral-regs-only`（否则 FP 寄存器一用就报错），
  X64 没有软浮点 helper 缺失。风险登记：本仓库此前没有任何 UEFI 模块用 `double`，
  MdePkg 的 AARCH64 `CopyMem` 优化实例已用 q0/q1，说明环境不拦 FP（`docs/pins/S22-lvgl.md:87`）——
  但这是**推理**，不是本项目实测。兜底（已备好）：把 `lv_conf.h` 的 `LV_USE_TINY_TTF` 置 0，
  中文退回 LVGL 自带 simsun 位图，`LvglMath.c` 变死代码但不报错。
- [ ] **M1-8 元文件允许中文注释、禁止 UTF-8 BOM**
  口径出处：`docs/pins/S22-lvgl.md` 的「元文件编码」节——「必须纯 ASCII」那条流传的规则**不成立**
  （本仓库已入库并构建通过的 `.dsc/.inc` 本来就含中文，构建机是 Fedora/UTF-8）；
  唯一硬约束是**不带 BOM**。`LvglLib.inf` 例外地要求纯 ASCII，因为它是脚本生成物
  （`--check` 用 `encoding="ascii"` 读，见 M0-4）。
  命令（本机 2026-12-03 已跑，输出为空）：
  ```bash
  find EasyEfiPkg -type f \( -name '*.inf' -o -name '*.dsc' -o -name '*.inc' \) -print0 |
  while IFS= read -r -d '' f; do b=$(od -An -tx1 -N3 "$f" | tr -d ' \n'); [ "$b" = efbbbf ] && echo "BOM $f"; done
  ```
  预期：**无输出**（本机实测：仓库 53 个 `.inf/.dsc/.inc` 全部无 BOM）。
  判据：新流加进来的每个元文件都要重跑这条（写代码时顺手做，别等构建报 `unknown token`）。
  顺带记一条与 `docs/pins/S22-lvgl.md:59` 的小偏差：该节说「`LvglLib`/`LvglInputLib` 已是英文」，
  实测 `LvglInputLib.inf` 含 9 行非 ASCII、`LvglFontCjkLib.inf` 含 26 行（无 BOM，合规，只是口径描述过期）。

### M2 运行时（GOP / tick / 事件泵 / 字体 / 几何）

- [ ] **M2-1 XRGB8888 与 `EFI_GRAPHICS_OUTPUT_BLT_PIXEL` 字节同构**
  事实（已核到源码/注释）：`LV_COLOR_FORMAT_XRGB8888 = 0x11`，内存排列由低到高 B,G,R,X；
  `EFI_GRAPHICS_OUTPUT_BLT_PIXEL` 是 `{Blue, Green, Red, Reserved}` ⇒ **逐字节同序，GOP Blt 零转换**
  （`DisplayGop.c:10-16` 已论证；`lv_conf.h` 里 `LV_COLOR_DEPTH = 32`）。
  判据（QEMU 截屏，来源 B/C）：`assert:color:<rrggbb>` 用的是 **RGB** 顺序（`qemu-mouse.py` 的
  `unhex/count_color`），而 PPM 也是 RGB ⇒ 挑一个 LVGL 侧已知纯色块比色，**红蓝互换**是本类错误唯一症状；
  再加人工：状态栏/高亮条的颜色对不对（C）。
  未实测项：GOP 模式挑选策略（`PixelBlueGreenRed / PixelBltOnly` 都可接受，只走 `Gop->Blt`）。
- [ ] **M2-2 节拍源：X64 `AsmReadTsc()` / AARCH64 `CNTPCT_EL0`**
  命令：`grep -n "AsmReadTsc\|AArch64GetSystemCount" EasyEfiPkg/Library/LvglPortLib/TickTimer.c`；
  `grep -n "Sources.AARCH64" -A2 EasyEfiPkg/Library/LvglPortLib/LvglPortLib.inf`
  预期：X64 用 BaseLib 的 `AsmReadTsc()`；AARCH64 用 `AArch64GetSystemCount.S`
  （GCC 语法 `.S`，**只在 `[Sources.AARCH64]`** ⇒ CLANGDWARF/X64 根本不编它，无语法冲突）；
  频率用一次 `gBS->Stall(100000)` 标定。
  判据（运行期）：tick **不冻结在 0**、动画/焦点环会推进；`LvglTickGetMs()`（`Contract/LvglPort.h:100`，
  实现 `LvglPortLib/TickTimer.c:129`；**没有** `LvglPortTickMs()` 这个名字）在 1s 墙钟内增量约 1000ms。
  为什么不用 TimerLib：三个候选实例分别 `ASSERT(FALSE)` / 恒 0 / 约 4.7s 回绕（`TickTimer.c:5-14`）。
  这条需要一个「tick 读数」类 LOG 探针才能自动断言 → 已在两个 expect 文件里以注释登记（§7.6 同源）。
- [ ] **M2-3 事件泵：1ms `EVT_TIMER` + 只能在 `TPL_APPLICATION` 调 `LvglPortPoll()`**
  命令：`grep -n "EVT_TIMER\|WaitForEvent\|SetTimer" EasyEfiPkg/Library/LvglPortLib/LvglPort.c`
  预期：`CreateEvent(EVT_TIMER)` + 周期 1ms `SetTimer`，`LvglPortPoll()` 内 `WaitForEvent` 唤醒（该文件 141-189 行）。
  判据（承重墙）：这是「固件输入驱动在 `TPL_NOTIFY` 派发通知」的唯一触发方式——
  **纯 `Stall` 轮询收不到任何按键/指针**（AGENTS.md S22 节 + `LvglPort.c:22-26`）。
  可执行断言：K-01（全程键盘）+ K-13（连发 20 次 ↓ 走 20 行）；泵创建失败时代码走
  「退化为 `Stall`，输入失效」分支并打 `LVGLP pump CreateEvent failed` / `pump SetTimer failed`
  ——这两行若在 A 类证据里出现而界面仍「看起来正常」，那是假绿，必须查。
- [ ] **M2-4 `lv_init()` 之后再注册 tick**
  命令：`grep -n "lv_init ()\|lv_tick_set_cb" EasyEfiPkg/Library/LvglPortLib/LvglPort.c`
  预期顺序：`LvglTickInit()`（标定）→ `lv_init()` → `lv_tick_set_cb(LvglTickCb)`（该文件 116-123 行）——
  先挂会被 `LV_GLOBAL_INIT` 的 memzero 清掉，tick 冻结在 0（症状：所有动画/超时停摆，
  于是 `GUI_TYPEAHEAD_TIMEOUT_MS=1200` 永远不超时 → K-09 表现为「连打永远累积」）。
  同处另一条硬约束：**链接 `LvglLib` 的模块必须同时链 `LvglPortLib`**（`lv_mem_*_core` 符号在那里）。
- [ ] **M2-5 默认中文字体 = `lv_font_simsun_16_cjk`（1118 字子集，只有 16px）**
  命令：`grep -n "LV_FONT_SIMSUN_16_CJK\|LV_FONT_MONTSERRAT_16" EasyEfiPkg/Library/LvglLib/lv_conf.h`
  预期：两个都是 `1`。GuiDemo 默认**不链** `LvglFontCjkLib`，直接用上游 simsun（`GuiLvgl.c` 的
  `GuiLvglAcquireFonts()`；`GuiDemo/README.md` 中文字体节）。
  判据：看到生僻字方框、或「标题也是 16px」**不是 bug**，是这条默认路径的既定表现（AGENTS.md 明写）。
  自动判据只能是「该带有墨」（`assert:ink`），**豆腐块同样有墨** ⇒ 字形正确性一律走人工（G3/C）。
  另外 `lv_font_simsun_16_cjk.c` 目前**在** 311 个源里（脚本 `EXCLUDE_DEFAULTS = []`），
  将来接我们自己的烘焙字库时必须 `--exclude 'lv_font_simsun*'` + `--add`，否则重复符号。
- [ ] **M2-6 `GUI_DEMO_WITH_CJK_FONT` 可选构建（两种都要过）**
  命令（两处改动，`GuiDemo/README.md` 写明就这两处，别在代码里写 `__has_include`）：
  ① `GuiDemo.inf` 的 `[LibraryClasses]` 加 `LvglFontCjkLib`；② 同文件 `[BuildOptions]` 的
  `CC_FLAGS` 追加 `-DGUI_DEMO_WITH_CJK_FONT`。然后重跑 M1-1 的 GuiDemo 两条。
  预期：带宏时状态栏报 `GUI_FONT_CJK_BAKED`（走 `CjkFontInit/CjkFontGetDefault/CjkFontGetTitle`），
  不带宏时报 `GUI_FONT_CJK_VECTOR`。判据：两种构建都能编过、都能显示中文；
  **不带宏时不得把 `LvglFontCjkLib` 链进来**（库存在与否不该悄悄改变行为）。
  前置风险：烘焙产物需要 `lv_font_conv`（Node 程序），**构建机无 node 且无外网** →
  只能开发者侧一次性生成并入库（AGENTS.md）；现在 `LvglFontCjkLib/` 里没有 `generated/`，
  所以本条的「带宏」分支目前是**预期**，不是可跑项。
- [ ] **M2-7 真机 4K 与 1280x800 的可见行数 / 命中区实测（填表，别猜）**
  命令：`bash scripts/qemu-run.sh --arch aa64 --image <副本> --gui --extra "-device ramfb"` 起 GUI 后
  用 `python3 scripts/qemu-mouse.py --qmp … --do 'shot:…|probe'` 读 `GUI-STATS` 的 `w=/h=`，
  再按 §7.4 的公式算。`qemu-screenshot.py` 在服务器上**跑不起来**（硬编码 `-accel hvf` + Homebrew
  固件路径，AGENTS.md 末节已记），它的价值只在 macOS 侧抓 S18 那批静态图。
  判据（待填实测值）：行高 ≥ `GUI_HIT_MIN_HEIGHT=44`（16px 档算出 48 ✓，纯算术，无需实测）；
  `VisibleRows` 在 1280x800 上预期 11、4K 上预期 35；命中区**在真机上的物理尺寸**（4K 面板像素密度高，
  48px 可能只有 ~6mm）——这一格只有真机能填。
  同时记录帧缓冲分配路径：4K DIRECT 整屏缓冲约 31.8 MiB，分配失败要能自动降级 PARTIAL
  （`docs/lvgl-gui-design.md §7` 已登记为风险，未实测）。

### M3 回退（GUI 不是单点故障）

- [ ] **M3-1 GUI 起不来必须原样落回 TUI**
  已就位的事实：`UefiMain.c:479` 打 `LVGLP GuiDemo degraded to text: LvglPortInit=%r`；
  降级文案由契约 `GuiViewDegradedText(Reason, Out, Cap)` 生成（`GuiView.h:670`，实现见
  `GuiView.c:1644`，宿主用例 `tests/test_guiview.c:940-946` 已覆盖 NULL/短缓冲）。
  命令：aa64 用**不传 `--gui`** 的组合（arm virt 无默认 VGA ⇒ 无 GOP）跑 M0 的副本镜像。
  预期判据：GUI 不 ASSERT、不死循环，一行原因 + 回文本；`LvglPortInit` 失败时端口层已把 ConOut 复原。
  这条同时是 §3 G6 的键盘侧孪生。
- [ ] **M3-2 Launcher(TUI) 仍可用 + 入口决策未定**
  已定裁定：**GUI 为默认入口、Launcher(TUI) 保留可回退**；`GuiDemo.efi` **是否进 integrated 镜像暂缓**
  （不许动 `scripts/integrate.sh` / `boot/startup.nsh`）。核对命令（本机已跑，符合裁定）：
  `grep -c GuiDemo scripts/integrate.sh` → 0；`grep GuiDemo boot/startup.nsh` → 空；
  `tests/expect/gui-*.txt` 里 `pointer_hit` 仍注释（理由写在文件内）。
  判据：本节的 M 清单**不得**在 GuiDemo 未进镜像时被当成发布门槛；镜像里没有它 = 现状正确。
- [ ] **M3-3 TUI 侧键盘闭环的历史证据（可引用，非本次结果）**
  `scripts/v08-keys-aa64.txt` / `scripts/v08b-keys-aa64.txt` 证明 TUI 侧「数字直选 + Enter + `y` 确认 +
  逐字符输入 `exit`」在 QEMU send-key 下走通过（S18/S19 历史）；`AGENTS.md` 记 S21 T1–T7 双架构各 10 项全绿
  （2026-11-30）。这些是**换轨前的串口/文本体系结论**，只能用来证明「按键注入这套工具是好的」，
  不能当作 GUI 键盘优先已验收的证据。
- [ ] **M3-4 回退可观测性缺口（需要 GUI 流配合，与 §5 第 4 条同源）**
  现状：降级路径的 LOG 行**已有**，但 `qemu-gui-smoke.sh` 的 ASSERTS 表里没有对应名字
  （表内只有 port_ready/gop_mode/launcher_start/exec_chain/fm_started/pointer_hit），
  所以「已回落 TUI」在 evidence 里不可 grep。已在 `tests/expect/gui-*.txt` 以注释登记，
  脚本侧补表项属 G 系列 owner。

### M5 回写约定

跑完 M0–M3 之后**必须回写**这三处，否则下一轮又从零猜：
`docs/gui-verification.md` §2/§3 的分数几何与状态列、§7.1 的 D1–D7、`tests/expect/gui-*.txt` 里被注释的
K 系列断言（哪些放开、哪些仍必红）。产物目录：`/home/bob/etest/gui-<arch>/{evidence-<arch>.log,shots/*.ppm,p3-log.txt,mouse.out}`。

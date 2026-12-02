# GuiMini —— LVGL 移植层"四地基"最小可运行探针（S22）

一句话：**GuiMini 不是界面，是验收件。** 它存在的唯一目的，是在真机或 QEMU 上把
`Contract/LvglPort.h` + `Contract/LvglInput.h` 承诺的四条地基跑出**看得见、可 grep** 的证据：

| # | 地基 | Mini 里的证据 | 权威来源 |
|---|------|---------------|----------|
| 1 | GOP 显示 | 屏幕 `[1]` 行分辨率/像素格式；串口 `res=WxH`；`painted=`/`refr=` 两个计数 | `LvglPortGetResolution()`、`LV_EVENT_RENDER_READY`（`lv_refr.c:403`）、`LV_EVENT_REFR_READY`（`lv_refr.c:428`） |
| 2 | tick / 定时器 | `[2]` 行 `now=/since0=` 毫秒递增 + `lv_timer cbs=` 计数 | `LvglTickGetMs()`（`LvglPort.h:100`）、`lv_timer_create()`（`lv_timer.h:95`） |
| 3 | 内存分配 | `[7]` 行一次真实 `lv_malloc → lv_realloc(扩) → 回读 → lv_realloc(缩) → lv_free` 往返 | `lv_mem.h:69/82/91`，实现在 `LvglPortLib/MemAlloc.c` |
| 4 | 事件泵 | `[4]` 行 `LvglPortPoll xN` + `[5]` 行按键计数（**纯 Stall 轮询收不到键**，所以 keys>0 就是泵在工作的直接证据） | `LvglPortPoll()` = 一次 `lv_timer_handler()` |

刻意 **零上层依赖**：不 include `Contract/GuiView.h`、不链 `GuiCoreLib`、不链
`LvglFontCjkLib`、不引用 `GuiDemo` 的任何东西。理由：Mini 是基座验收件，如果它踩在上层上，
上层一改它的结论就跟着抖，验收价值归零。

**屏上文字全 ASCII**：字体链只有 LVGL 自带 `lv_font_montserrat_14/16/24`
（`EasyEfiPkg/Library/LvglLib/lv_conf.h`），没有中文字形。这里写中文会得到方框，
而方框会被误读成"移植层故障"——先例是 `LvglFontCjkLib` 的 ④ 层横幅同样刻意用英文。
**Mini 的通过结论必须与字体链路无关**，这正是它存在的意义（见下文"没证明什么"）。

---

## 1. 构建

### 1.1 前置：DSC 必须接线（否则 `-m` 一定失败）

`scripts/build-one.sh` 的注释第 1 条已实证：`build.py -m` **只在 DSC 的 `[Components]`
里匹配模块**，匹配不到就报 `Module for [...] is not a component of active platform`。
`EASYEFI_SKIP_COMPONENT_CHECK=1` 只跳过脚本的**预检**，不改变 build.py 的行为。
所以 Mini 必须先有 leader 的那一行 `!include`（见 1.2）。

另外两个已实证前置（同样来自 `build-one.sh` 头部注释）：

* `LvglLib` 的 `[Sources]` 指向 `../../../third_party/lvgl/src/**`，镜像没 fetch 时
  INF 解析阶段就 `error 4000 File not found`（311 行刷屏）→ 先
  `git -C third_party/lvgl checkout` / 重新拉子模块。
* 工具链按架构取：AARCH64 = `GCC`（服务器原生 gcc 即目标编译器），X64 = `CLANGDWARF`。

### 1.2 leader 需要加的那一行（唯一一处共享文件改动）

`EasyEfiPkg/EasyEfiPkg.dsc`，接在 line 68（GuiDemo 那条）之后：

```dsc
!include EasyEfiPkg/Application/GuiMini/module.dsc.inc
```

除此之外 Mini **不需要**任何 DSC/dec 改动：12 个 LibraryClass 全部已有映射（见
[接线检查表](#5-接线检查表inf-里写到的每个-libraryclass-都查过)），`EasyEfiPkg.dec` 也不用加 PCD。

### 1.3 单模块构建命令

```bash
# AARCH64（服务器原生 gcc）
bash scripts/build-one.sh EasyEfiPkg/Application/GuiMini/GuiMini.inf AARCH64 GCC

# X64（clang 交叉）
bash scripts/build-one.sh EasyEfiPkg/Application/GuiMini/GuiMini.inf X64 CLANGDWARF
```

> **必须带 `scripts/` 前缀**：仓库根**没有** `build-one.sh`（本机实测 `ls build-one.sh` 不存在），
> 裸写或写 `bash ~/EasyEFI/build-one.sh` 会命中构建机 `$HOME/EasyEFI/` 下那份**更短的老脚本**——
> 它没有 DSC `[Components]` 预检、也没有 `--record`，失败时报的是另一套错。服务器那份是否
> 与本仓库同源**未核实**，所以本文档一律只用仓库内路径。同样口径的冲突记录见
> `docs/gui-verification.md` 的"口径冲突先记下"①。

产物落在 `integrate.sh` 使用的规范位置：

```
Build/EasyEfiPkg/RELEASE_GCC/AARCH64/EasyEfiPkg/Application/GuiMini/GuiMini/OUTPUT/GuiMini.efi
Build/EasyEfiPkg/RELEASE_CLANGDWARF/X64/EasyEfiPkg/Application/GuiMini/GuiMini/OUTPUT/GuiMini.efi
```

`[BuildOptions]` 只有 `GCC:*_*_*_CC_FLAGS = -DUEFI_BUILD` 一行是必需的：
`Contract/EfiCompat.h` 按它切换分支，缺了就选宿主分支并与 `<Uefi.h>` 冲突。
X64 的 `CLANGDWARF` 也吃这一行——`BaseTools/Conf/tools_def.template:1135` 定义
`*_CLANGDWARF_*_*_FAMILY = GCC`，所以不必像 `LvglPortLib` 那样再重复写 `CLANGDWARF:`
（Launcher/FileManager/Editor/GuiDemo 也都是只写 `GCC:`）。

---

## 2. 放到 U 盘 / ESP 并手工启动（不改 `scripts/integrate.sh`）

`integrate.sh` 目前只复制 `Launcher / FileManager / Editor`（`for APP in ...` 那一行），
**不含 GuiMini**，也不含 `startup.nsh` 里的任何自动入口——这是有意的：Mini 是验收件，
不该进发布镜像的启动路径。下面三种放法都不需要改仓库脚本。

### 2.1 真机：可移动介质的 FAT32 分区（最简单）

```bash
# Linux 宿主，U 盘 = /dev/sdb，第 1 分区就是 ESP(FAT32)
sudo mount -o rw /dev/sdb1 /mnt
sudo mkdir -p /mnt/EFI/Apps
sudo cp Build/EasyEfiPkg/RELEASE_GCC/AARCH64/EasyEfiPkg/Application/GuiMini/GuiMini/OUTPUT/GuiMini.efi \
        /mnt/EFI/Apps/GuiMini.efi
# X64 机器换 RELEASE_CLANGDWARF/X64/... 那一条
sudo umount /mnt
```

固件 Shell 里：

```shell
fs0:
fs0:\EFI\Apps\GuiMini.efi                  # 交互模式：看屏、按 q 退出
fs0:\EFI\Apps\GuiMini.efi --selftest       # 自检模式：串口出一行判定
fs0:\EFI\Apps\GuiMini.efi --selftest --frames=60 --ms=8000
```

> `EFI/Apps/<App>.efi` 是 design §3.2 的规范布局（Launcher 端优先探测此路径），
> 所以将来要进 Launcher 菜单，只需把它加进 P3 的 `launcher.json`，不必改 integrate.sh。
> 直接启动时**不要**依赖 Loader 传参：`--selftest` 走
> `EFI_SHELL_PARAMETERS_PROTOCOL::Argv`，被 ExecEfi/裸启引导时走
> `EFI_LOADED_IMAGE_PROTOCOL::LoadOptions`，两条 Mini 都读（`MiniReadArgs`）。

### 2.2 已刷好的整镜像（临时挂进去，不动仓库）

```bash
sudo mkdir -p /tmp/esp && sudo mount -o loop,rw,offset=$((2048*512)) easyefi-integrated.img /tmp/esp
sudo cp .../OUTPUT/GuiMini.efi /tmp/esp/EFI/Apps/ ; sudo umount /tmp/esp
```
（分区偏移按 `mkimage-inner.sh` 的实际布局为准；拿不准就用 2.3，无需 root。）

### 2.3 独立 Mini 专用小盘（零 root，最适合反复跑）

```bash
M=dist/guimini-fat.img; rm -f $M; truncate -s 32M $M
mformat -i $M -F ::                                  # FAT32，无分区表，QEMU 直接当盘
printf 'echo -off\r\n@echo [GMINI] launch\r\nGuiMini.efi --selftest\r\n@echo [GMINI] rc=%lasterror%\r\n' > /tmp/gmini.nsh
mcopy -i $M Build/EasyEfiPkg/RELEASE_GCC/AARCH64/EasyEfiPkg/Application/GuiMini/GuiMini/OUTPUT/GuiMini.efi ::
mcopy -i $M Build/Shell/RELEASE_GCC/AARCH64/ShellPkg/Application/Shell/Shell/OUTPUT/Shell.efi ::/EFI/BOOT/BOOTAA64.EFI
mcopy -i $M /tmp/gmini.nsh ::/EFI/BOOT/startup.nsh
```
X64 换 `RELEASE_CLANGDWARF/X64/...` 与 `BOOTX64.EFI`。这样上电即自动跑
`--selftest`，判定行直接落进串口日志，不需要任何按键注入。

---

## 3. QEMU 验证

`scripts/qemu-run.sh` 的默认输入设备已经带 `-device usb-kbd`（`USBKBD=1`）；
`--gui` 给**唯一**一个可 screendump 的帧缓冲（x64 `-vga std`，aa64 `-device ramfb`）；
`--mouse` 追加 `-device usb-mouse`（**必须是 usb-mouse，不是 usb-tablet**：
无 abs 通道是已实证事实，`qemu-mouse.py` 就是按 home+rel 累加来注入的）。

```bash
# A) 2.3 的 Mini 专用盘（推荐：自动跑自检，零按键）
bash scripts/qemu-run.sh --arch aa64 --image dist/guimini-fat.img --gui --mouse --timeout 180
grep -E '^GUIMINI ' dist/guimini-fat.serial.log

# B) 整镜像 + 人工操作（真键盘/鼠标窗口里验交互路径）
bash scripts/qemu-run.sh --arch x64  --image easyefi-integrated.img --gui --mouse \
     --timeout 420 --extra "-display gtk"

# C) 不重刷镜像，把 Mini 作为第二块 U 盘热插进 QEMU
mkdir -p dist/gmini && cp .../OUTPUT/GuiMini.efi dist/gmini/
bash scripts/qemu-run.sh --arch aa64 --image easyefi-integrated.img --gui --mouse --timeout 300 \
     --extra "-drive id=mini,file=fat:ro:dist/gmini,format=raw,if=none -device usb-storage,drive=mini"
# 到 Shell 提示符后：fs1:  fs1:\GuiMini.efi --selftest      （fs1 是第二块盘）
```

按键注入（验交互键盘路径，`scripts/qmp-keys.py` 每行 = 一次 `send-key`，同行键**同时按下**）：

```bash
cat > /tmp/gmini-keys.txt <<'EOF'
25 f1          # 打开 [8]-[14] 详情区（证明 F1 与 group 焦点都活着）
30 ret         # 整屏 invalidate + lv_refr_now：full-redraw 计数 +1
35 q           # 纯键盘退出（"不靠鼠标"的自证）
EOF
bash scripts/qemu-run.sh --arch x64 --image dist/guimini-fat.img --gui --mouse --keys /tmp/gmini-keys.txt
```

截图（可选，与既有 GUI 冒烟同一组合）：`python3 scripts/qemu-screenshot.py`（QMP `screendump`，
需 `QEMU_QMP_SOCK` 固定 socket 路径，见 `qemu-run.sh` 头部注释）。

**X64/TCG 引导很慢**（AGENTS.md 已记录：光引导约 2 分钟），`--timeout` 要给足 420。

---

## 4. `--selftest` 输出契约

判定一律打在 `LvglPortDeinit()` **之后**：图形模式下 `Print()` 是否还镜像到串口取决于
固件 ConOut 里串口设备的排序（不可靠），而 Mini 的机器判据就是串口行。屏幕上的实时证据
在运行期已经画完，两者不冲突。

```
GUIMINI-ASSERT name=gop_res ok=1
GUIMINI-ASSERT name=display_ready ok=1
GUIMINI-ASSERT name=tick ok=1
GUIMINI-ASSERT name=timer ok=1
GUIMINI-ASSERT name=pump ok=1
GUIMINI-ASSERT name=frames ok=1
GUIMINI-ASSERT name=mem ok=1
GUIMINI-INFO arch=x64 keys=0 mouse=no moves=0 refr=43 polls=3901 exit=budget
GUIMINI OK arch=x64 res=1024x768 frames=42 tickms=4003 polls=3901 timers=16 keys=0 mem=ok
```

* 三态：`GUIMINI OK` / `GUIMINI FAIL ... reason=<首个失败断言名>` / `GUIMINI SKIP ... reason=port_init rc=%r`。
  `SKIP` 专用于 `LvglPortInit()` 返回 `EFI_UNSUPPORTED`（无 GOP / PixelBitMask 格式 / 零分辨率）
  或 `EFI_DEVICE_ERROR`（`lv_mem_test` 失败）——那是**环境问题，不是移植层坏了**，
  且 Mini 此时 `return EFI_SUCCESS` 让 Launcher 继续跑（不 ASSERT、不死循环）。
  把 SKIP 与 FAIL 混成一态会让不带 `--gui` 的旧回归把"没显卡"记成"GUI 故障"。
* 退出码：自检失败 → `EFI_ABORTED`；其余（含 SKIP、交互模式）→ `EFI_SUCCESS`。
* 预算：默认 `--frames=30 --ms=6000`（先满足者退），门槛 `tickms>=1500`、`polls>=20`、
  `frames>0`、`timers>0`；另有 `MINI_FUSE_POLLS=3000000` 保险丝，宁可退出也绝不把固件钉死。
* `reason` 取值：`gop_res | display_ready | tick | timer | pump | frames | mem | poll_fuse | ui_build | unknown`。

**建议的期望文件（`tests/**` 不在我的写权限内，请测试侧落盘）**
`tests/expect/gui-mini-x64.txt` / `gui-mini-aa64.txt`（每行一个 `grep -E`，全命中=PASS，
与 `gui-x64.txt` 同一格式）：

```
^GUIMINI OK arch=(x64|aa64) res=[1-9][0-9]{2,}x[1-9][0-9]{2,} frames=[1-9][0-9]* tickms=[1-9][0-9]{3} polls=[1-9][0-9]* timers=[1-9] keys=[0-9]+ mem=ok$
^GUIMINI-ASSERT name=gop_res ok=1$
^GUIMINI-ASSERT name=display_ready ok=1$
^GUIMINI-ASSERT name=tick ok=1$
^GUIMINI-ASSERT name=timer ok=1$
^GUIMINI-ASSERT name=pump ok=1$
^GUIMINI-ASSERT name=frames ok=1$
^GUIMINI-ASSERT name=mem ok=1$
^GUIMINI-INFO arch=
```

若只想快速判"环境没有 GOP"而不算失败，另加一条 `^GUIMINI SKIP arch=.* reason=port_init` 的
分支规则（由脚本决定 SKIP 是 PASS-with-note 还是 FAIL，Mini 自己不下这个结论）。

---

## 5. 接线检查表（INF 里写到的每个 LibraryClass 都查过）

> **行号口径（2026-12-03 补）**：下表与 §1.1 引用的 `DSC line 63-68`、"接在 line 68 之后"，
> 量的是**当时的工作树** `EasyEfiPkg/EasyEfiPkg.dsc`——那份文件里 S22 的六条 `!include`
> （GuiCoreLib/LvglLib/LvglPortLib/LvglInputLib/LvglFontCjkLib/GuiDemo）**尚未提交**。
> 已入库版本（`git show HEAD:EasyEfiPkg/EasyEfiPkg.dsc`，53 行）只有 line 13 与 line 49 两条相关映射，
> 63-68 这些行号在 HEAD 里**不存在**。因此"line 64 已 `!include` LvglLib 碎片"目前是**本地待接线状态，不是已入库事实**；LvglLib
> 编过之前这六行不进主 DSC（见 `docs/gui-verification.md`）。查表时先 `grep -n '!include' EasyEfiPkg/EasyEfiPkg.dsc` 重取行号。

| LibraryClass | 某个 `.dec` 声明? | DSC 映射（可直接 grep） | 结论 |
|---|---|---|---|
| `UefiApplicationEntryPoint` | MdePkg.dec `[LibraryClasses]` | `EasyEfiPkg.dsc:23` | OK |
| `UefiLib` | MdePkg.dec | `EasyEfiPkg.dsc:20` | OK |
| `UefiBootServicesTableLib` | MdePkg.dec | `EasyEfiPkg.dsc:21` | OK |
| `BaseLib` | MdePkg.dec | `EasyEfiPkg.dsc:16` | OK |
| `BaseMemoryLib` | MdePkg.dec | `EasyEfiPkg.dsc:17` | OK |
| `PrintLib` | MdePkg.dec | `EasyEfiPkg.dsc:18` | OK |
| `PcdLib` | MdePkg.dec | `EasyEfiPkg.dsc:27`（`BasePcdLibNull`） | OK，见下"PCD 说明" |
| `EfiCompatLib` | **无 .dec 声明** | `EasyEfiPkg.dsc:29` | OK（与 Editor/FileManager 同现状） |
| `LogLib` | **无 .dec 声明** | `Library/LogLib/module.dsc.inc:3`（DSC line 49 `!include`） | OK |
| `LvglLib` | **无 .dec 声明** | `Library/LvglLib/module.dsc.inc:7`（DSC line 64） | OK |
| `LvglPortLib` | **无 .dec 声明** | `Library/LvglPortLib/module.dsc.inc:4`（DSC line 65） | OK |
| `LvglInputLib` | **无 .dec 声明** | `Library/LvglInputLib/module.dsc.inc:4`（DSC line 66） | OK |

* **没有发现缺失映射的 LibraryClass。** 唯一成体系的缺口是"EasyEfiPkg 自己的库类不在任何
  `.dec` 里声明"。这在 BaseTools 下是**可用的**：EDK2 从 DSC 的 `[LibraryClasses]` 解析实例，
  头文件经 `EasyEfiPkg.dec [Includes] Include` 命中；本机实证——`Editor/FileManager` 已经带着
  `EfiCompatLib/TuiScreenLib/LogLib` 这类未声明库类成功构建
  （`Build/EasyEfiPkg/RELEASE_GCC/AARCH64/EasyEfiPkg/Library/EfiCompatLib/` 存在）。
  登记为 CER-3，**不在 Mini 里顺手改**（`EasyEfiPkg.dec` 是 leader 独占）。
* `CompilerIntrinsicsLib`：Mini 自己不写它，但**必须确认平台已按名字映射**——
  `MdeLibs.dsc.inc`（DSC line 13）只挂 NULL 实例，而 `LvglLib` 需要具名实例；
  `Library/LvglLib/module.dsc.inc:10` 已经补了
  `CompilerIntrinsicsLib|MdePkg/Library/CompilerIntrinsicsLib/CompilerIntrinsicsLib.inf`
  且该碎片已被 DSC line 64 `!include` ⇒ **链接 `LvglLib` 的 Mini 现在就能过**。
* `LvglLib` 与 `LvglPortLib` **必须成对**（`lv_mem_*_core`/tick 的实现在 PortLib）。
  Mini 两个都写了；只写 `LvglLib` 会 undefined symbol。
* `[Depex] TRUE` 是刻意的（与 `GuiDemo.inf` 同理由）：加了
  `gEfiGraphicsOutputProtocolGuid` 会让加载器在 `UefiMain` 之前就拒绝启动 Mini，
  把"干净降级 + `GUIMINI SKIP`"变成 Shell 报错——那正是本模块要避免的。

**PCD 说明**：`gEfiMdePkgTokenSpaceGuid.PcdDebugPrintErrorLevel` 在
`MdePkg.dec:2408`，落在 `[PcdsFixedAtBuild,PcdsPatchableInModule]`（该节自 2326 起，
下一节 2529）⇒ FIXED 类型走 AutoGen 的 `_PCD_VALUE_*` 宏路径，**与 PcdLib 实例无关**，
所以平台把它映射到 `BasePcdLibNull` 也能取到值。本机实证：
`Build/.../Launcher/DEBUG/AutoGen.c:126` 就有
`#define _PCD_VALUE_PcdDebugPrintErrorLevel  0x80000000U`。
Mini 只把它打印出来，用来区分"平台把 DEBUG() 屏蔽了"与"端口层根本没记日志"。

---

## 6. 键盘第一等：Mini 的全部操作只用键盘就能完成

| 操作 | 键 | 说明 |
|---|---|---|
| 退出 | `q` / `Q` / `Esc` / `Ctrl+Q` | **四条独立路径**，任一条可用即能退出 |
| 切换 `[8]-[14]` 详情区 | `F1` | 同时验证 `LVGL_KEY_F1`（扫描码路径）可用 |
| 整屏重绘 | `Enter` | `lv_obj_invalidate(lv_screen_active())` + `lv_refr_now(NULL)`，同步证明 flush→GOP Blt |
| （bonus）点 QUIT 按钮 | 鼠标 | **唯一**的鼠标路径，且**不是**任何操作的必要条件 |

QUIT 按钮刻意不加进 `lv_group`：LVGL 点击会把焦点挪到被点对象，按钮若在组里就会抢走键盘焦点。
让它当"只吃点击的局外人"，就不会出现"点了一下之后键盘失效"。

### 6.1 Ctrl+Q 的编码歧义与解法（必读）

* UEFI AT 翻译把 **Ctrl+Q 报成 `UnicodeChar=0x11`、`ScanCode=0`**；而 `lv_key_t` 把
  `17` 定义成 `LV_KEY_UP`（`third_party/lvgl/src/core/lv_group.h:26`）。同类相撞的还有
  `0x12/0x13/0x14`（DOWN/RIGHT/LEFT）与 `0x02/0x03/0x0B`（HOME/END/PREV）。
* **解法在输入层，不在应用层**：`InputKeyboard.c` 的 `MapUefiKey` 把 `0x01..0x1A`
  折成 `LVGL_KEY_CTRL` 私有码位（`Contract/LvglInput.h`），其中 `0x08/0x09/0x0A/0x0D`
  （BS/Tab/LF/CR）已有确定含义、保持原值优先。glue 用 `LVGL_KEY_IS_CTRL()` +
  `LVGL_KEY_CTRL_LETTER()` 还原"小写字母 + Ctrl"。于是 **Ctrl+Q 两条路径都可达**，
  不再依赖固件给修饰位——`[5]` 行里 `ctrl+letter<-folded` 就是这个证据。
* 遗留风险（本层无法根治，见输入库文件头第 5 条）：固件若不上报"纯修饰键抬起"，
  Ex 路径的位图会停在 CTRL，使**裸字母被读成组合键**。对 Mini 无影响（`q` 本身就是
  退出键），对 GuiDemo 会让裸字母撞上 Ctrl 绑定，故 GuiDemo 的键位表把命令键优先落在
  F 键与 `/` `?` 上。
* 屏上 `[5] … ex=yes/no` 暴露"修饰位是否曾经可信"（只要出现过非 0 修饰键就 yes）。
  **验收时不得以"Ctrl+Q 无响应"判定移植层失败**，应看 `ex=` 字段与 `q`/`Esc` 是否可用。
* 无鼠标（`--mouse` 未加 / 真机没指设备）时，`InputKeyboard.c:249-265` 会把方向键
  优先用于 group 焦点移动，Mini 的 `LV_EVENT_KEY` 可能收不到↑↓←→。
  `q/Q/Esc/F1/Enter` 不受影响，所以键盘自证链不依赖鼠标。

---

## 7. Mini 通过了证明什么 / 没证明什么

**证明**（`GUIMINI OK` 的字面含义）：

1. `LvglPortInit()` 能在该固件上建起 LVGL display 并把 `lv_color_format_t` 与 GOP
   `PixelBitMask` 对上（`[1]` 行 `fmt 0x11 XRGB8888==BLT` 是理想值）；
2. `LvglTickGetMs()` 随时间单调推进（`since0>=1500ms`），且 tick 能驱动 `lv_timer_handler()`
   里注册的周期回调；
3. `lv_malloc / lv_realloc / lv_free`（→ `LvglPortLib/MemAlloc.c`）能完成一次真实的
   扩容/收缩并保数据；
4. `LvglPortPoll()` 事件泵持续工作，且键/指针事件**只经这条泵**到达应用；
5. 装配/拆卸时序（`PortInit → InputInit → poll… → InputDeinit → PortDeinit`）可逆，
   回到文本模式后 Shell 仍可用（`deinit=clean`）。

**不证明**（这些必须由别的验收件负责）：

* **不证明 CJK 字形**——Mini 全程 ASCII，中文渲染是 `LvglFontCjkLib` + `GuiDemo`/G1 的事；
* **不证明 GuiView 键表**（`Contract/GuiView.h` 的按键映射/焦点表格语义）——Mini 不链 `GuiCoreLib`；
* **不证明视觉样式/布局体系**（主题、padding、flex、hover、滚动）——Mini 是绝对定位的裸 label；
* **不证明鼠标相对/绝对通道端到端可用**——`mouse=` 只是信息项，不进 PASS 门槛；
* **不证明多显示器 / 模式切换 / 分辨率自适应**，也不证明 `lv_mem_monitor()` 有数（端口是空实现，CER-2）；
* **不证明 `ReadKeyStrokeEx` 在真机上一定给修饰键**——`ex=no` 时 Mini 仍判 OK，这是有意区分"环境限制"与"移植层故障"。

---

## 8. 契约变更请求（Mini 只登记，不自己修）

* **CER-1（`Contract/LvglInput.h`）**：`MapUefiKey` 把 `EFI_INPUT_KEY{ScanCode,UnicodeChar}`
  折叠成单个 `uint32`，原始 **ScanCode 没有透传到应用层**。任务要求屏上显示"最后按键的
  Scan code + Unicode（hex）"，Mini 目前只能显示折叠后的键值 + 推断类别（`[5]` 行的
  `print<-unicode` / `func<-scan` / `nav<-scan-or-ctrl`），无法给出真扫描码。
  建议加 `EFI_STATUS LvglKbdGetLastKey (EFI_INPUT_KEY *Key);`（在 `LvglInputLib` 内部
  记录最后一次 `ReadKeyStrokeEx` 的原始值）。
  *Mini 绝不自建第二条键盘读取路径*：那会与 `LvglInputLib` 抢同一个
  `SimpleTextInput` 句柄，反而把事件泵验脏。
* **CER-2（`Library/LvglPortLib/MemAlloc.c:172-178`）**：`lv_mem_monitor_core()` 是刻意的
  空实现（`lv_mem_monitor()` 先 memset，故消费者拿到的全是 0）⇒ 屏上/日志拿不到堆水位。
  建议要么实现它（导出池总量/峰值），要么在 `Contract/LvglPort.h` 明确"堆统计不由端口提供"，
  免得后来者把 `total=0` 读成"内存耗尽"。
* **CER-3（`EasyEfiPkg/EasyEfiPkg.dec`）**：包内 LibraryClass（`EfiCompatLib/LogLib/LvglLib/
  LvglPortLib/LvglInputLib/…`）没有任何 `[LibraryClasses]` 声明。当前 BaseTools 能过（见检查表），
  但这是隐式依赖。若要正规化，请在 `.dec` 补一节；Mini 不逼这次改动。

---

## 9. 可调项

| 想调什么 | 怎么做 |
|---|---|
| 自检预算 | 命令行 `--frames=1..600` / `--ms=500..60000`（越界自动钳制） |
| 编译期默认值 | `[BuildOptions]` 追加 `-DMINI_ST_FRAMES_DEFAULT=60 -DMINI_ST_MS_DEFAULT=8000 -DMINI_TIMER_MS=100` |
| 字体 | `lv_conf.h` 已开 `montserrat_14/16/24/32` + `unscii_16`；Mini 只用 14/16/24，**不许**引 CJK 库 |

刻意**不走 PCD** 放阈值：`EasyEfiPkg.dec` 是 leader 独占，Mini 无权为验收件逼一次契约改动
（AGENTS.md 的"阈值走 PCD"在这里用 `-D` 覆盖等效满足，且零共享文件冲突）。

---

## 10. 本机（Windows，无编译器）做过的静态自检

见 `GuiMini.c` 里每条 LVGL 调用后的 `文件:行` 注记。核对方式与结论：

* `.inf` / `module.dsc.inc` / `README.md` 均 **无 UTF-8 BOM**（`od -c` 首三字节非 `ef bb bf`）；
* `[Sources]` 列的文件与磁盘一一对应（本目录只有 `GuiMini.c` 一个源文件）；
* 每个 `STATIC` 函数：定义在调用之前（无前置声明需求），且全部被引用（`-Wall` 的
  "defined but not used" 面已清）；
* 交给 LVGL 的回调（`MiniDispEvent/MiniTimerCb/MiniKeyEvent/MiniQuitBtnEvent`）
  **一律不带 `EFIAPI`**——`lv_event_cb_t`（`misc/lv_event.h:29`）与 `lv_timer_cb_t`
  （`misc/lv_timer.h:36`）都不是 EFIAPI，X64 上 `EFIAPI = ms_abi` 会参数错位；
  `GuiDemo/GuiLvgl.c` 通篇无 `EFIAPI`，同一结论；
* 本文件唯一的变参来源是 EDK2 自带的 `Print/AsciiSPrint/LogWrite`（`LogOps.h:41` 已声明
  `EFIAPI`），Mini 自己没有定义任何变参函数；
* 所有 `U16("...")` 字面量与所有 LVGL label 文本**纯 ASCII**；
* 未使用 `lv_obj_clear_flag`（v8 兼容宏，`lv_api_map_v8.h:119`），用的是 v9 正名
  `lv_obj_remove_flag`（`core/lv_obj.h:247`）。

**没有做**：编译、链接、运行——本机无 C 编译器、无 python、无 edk2 BaseTools。
**因此本文档不含任何"编译通过/测试通过"的断言**；上述内容全部是静态对照结论。

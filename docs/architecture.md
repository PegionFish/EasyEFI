# EasyEFI 架构基座：分层、模块边界与依赖方向

> 最后核对日期 **2026-12-03**；本仓库 **S22 图形栈尚未编译**，所有运行时行为断言均以源码取证为准。
> 本机（Windows 开发机）**没有 C 编译器、没有 python、没有 edk2/BaseTools**：本文不含任何"编译通过/测试通过"的结论，
> 凡依赖真实构建或实机才能成立的判断，一律标注 **未验证/待构建机确认**。

## 0. 本文的位置与文档分工

| 文档 | 负责什么 | 本文与它的边界 |
|---|---|---|
| `docs/lvgl-gui-design.md` | 为什么选 LVGL、决策表 D1–D16、逐页键位语义、里程碑与风险登记 | 本文**不重述选型与键位内容**；只把它的 §4 分层（`:67-107`）展开成"每个模块能依赖谁/禁止依赖谁/对外只暴露哪个头"的可执行边界，并补充 TUI 侧与镜像侧 |
| `docs/gui-verification.md` | 验收判据（K/G/M 系列）与 QEMU 取证手法 | 本文只引用它作为"某行为尚未实测"的证据，不重复判据 |
| `docs/font-cjk-budget.md` | 中文字体体积、字集、档位与决策 | 本文只写字体管线的**分层位置与读写边界** |
| `docs/pins/S22-lvgl.md` | 上游版本锁定、LVGL 内部事实（lv_conf 查找、内存钩子、tiny_ttf 数学） | 本文引用其结论作为"为什么必须有 LvglPortLib"的依据，不复制 pin 值 |
| `docs/design.md` / `AGENTS.md` | 产品设计与构建/编码纪律（AGENTS.md 本地文件，不入库） | 本文把 `AGENTS.md:30-37` 的编码纪律落到具体文件与具体违例上 |

取证方式：每条"某模块依赖某库 / 某头暴露某 API / 某文件在第几行"的断言均来自本轮 Read/Grep 实读，行号为盘上快照。
GuiDemo、GuiCoreLib、Lvgl* 正被并行编写，**分层结论取自契约头与 INF/DSC 声明**（较稳定），实现行号可能漂移。

## 1. 分层与模块边界

### 1.1 依赖方向图（唯一合法方向：自上而下）

```
L4 应用（MODULE_TYPE = UEFI_APPLICATION，各自一个 .efi）
   Launcher.efi      FileManager.efi   Editor.efi      GuiDemo.efi          GuiMini.efi
   （TUI，已入库）    （TUI，已入库）    （TUI，已入库）  （GUI，已入库未编译） （规划中，全仓 0 引用）
   Core(纯逻辑)+Glue(UEFI 装配) 同一模块内两个 .c；GuiDemo 亦为 Core+Lvgl+UefiMain 三段
        │  只向下依赖 L3/L1/L0 的契约与库，绝不横向依赖另一个应用
        ▼
L3 视图与逻辑（纯逻辑，宿主可测）
   GuiCoreLib ── 契约 Include/Contract/GuiView.h（几何/状态/文案/键位表/type-ahead/审计）
   EditorModelLib Utf8Lib VolumeModelLib ExecPathLib ConfigCoreLib
        │  只 include Contract/*.h；内存只走 MemAlloc/MemFree
        ▼
L2 LVGL 移植层（UEFI-only，LVGL 类型在这一层内部消化）
   LvglInputLib（键/鼠/光标）      LvglFontCjkLib（字体装配与 4 级降级链）
   契约 Include/Contract/LvglInput.h · LvglFont.h
        ▼
   LvglPortLib（GOP 显示 · 节拍 · lv_mem_* 钩子 · 1ms 事件泵）
   契约 Include/Contract/LvglPort.h；门面头 Include/Library/LvglLib.h
        ▼
   LvglLib（third_party/lvgl v9.2.2 上游 311 个 .c，生成式 INF，零补丁）
        ▼
L1 平台抽象（真正的固件协议与池只出现在这一层及以下）
   TuiScreenLib TuiInputLib TuiWidgetLib   ← 文本 UI 的 GOP/ConIn/ConOut 抽象
   ExecVolumeLib（FsOps/vtable + 卷枚举）  ExecImageLib（ExecOps：LoadImage/StartImage/嵌套 Shell/Reset/BootNext）
   LogLib（P3 资料区实机日志）             EfiCompatLib（MemAlloc/MemFree/MemRealloc UEFI 后端）
   外部：MdePkg BaseLib/BaseMemoryLib/PrintLib/MemoryAllocationLib/Uefi*TableLib/DevicePathLib/CompilerIntrinsicsLib、RedfishPkg JsonLib
        ▼
L0 契约层（不是编译单元，是边界本身）  EasyEfiPkg/Include/Contract/*.h（19 个）
   GuiView.h LvglPort.h LvglInput.h LvglFont.h | FsOps.h ExecOps.h ExecPath.h VolumeModel.h
   ConfigSchema.h JsonDom.h EditorModel.h Utf8.h LogOps.h EfiCompat.h EfiMem.h | Tui{Screen,Input,Widget,Theme}.h
```

箭头表示"允许依赖"。任何逆向依赖（L1 库 include `Contract/GuiView.h`、契约头 include lvgl.h、应用之间互相 include）
都属违例。

### 1.2 逐层职责与纪律

**L0 契约层 —— `EasyEfiPkg/Include/Contract/`**

- 职责：类型的唯一定义处 + 函数/对象签名 + 所有权与调用时序裁决。跨层通信只允许通过这里；它自己就是暴露面，
  每层"对外只暴露哪个契约头"由 §1.3 的表给出。
- 允许依赖：`EfiCompat.h`、`EfiMem.h` 以及同目录其它契约头（实测 include 面见 §2 R1）。
- 禁止依赖：`lvgl.h` / `Include/Library/LvglLib.h`、任何 `Protocol/*.h`、任何实现库的内部头。

**L1 平台抽象层**

- 职责：把固件协议（GOP、ConIn/ConOut、SimpleFileSystem、LoadedImage、BootServices 池与定时器、RT 变量/Reset）
  翻译成内部接口；`gBS/gRT/gST` 的直接使用者集中在这一层与 L4 glue。
- 允许依赖：L0 契约、MdePkg/RedfishPkg 库。既有向下链 `ExecImageLib → ExecVolumeLib → VolumeModelLib`
  （见两者 INF 的 `[LibraryClasses]`）。
- 禁止依赖：L2/L3/L4。一处刻意的重复：`LogLib` 不 include `FsOps.h`、不链 `ExecVolumeLib`，自己枚举
  SimpleFileSystem（`Contract/LogOps.h:14-15` 裁决），代价是第二套卷发现（§6 D-9），收益是卷缓存失效后日志仍可写。
- 对外契约头：`FsOps.h`、`ExecOps.h`、`Tui{Screen,Input,Widget}.h`、`LogOps.h`、`EfiMem.h`+`EfiCompat.h`。

**L2 LVGL 移植层**

- 职责：把 LVGL v9.2.2 的 HAL 落到 UEFI 上。`LvglPortLib`（`Contract/LvglPort.h:4-11`：GOP 整屏后备缓冲 +
  DIRECT 直渲、X64 TSC / AARCH64 CNTPCT_EL0 节拍、`lv_mem_*_core` 池后端、1ms 事件泵）、`LvglInputLib`
  （`Contract/LvglInput.h:4-13`：AbsolutePointer/SimplePointer、SimpleTextInputEx/In、24x24 箭头光标、无鼠标降级）、
  `LvglFontCjkLib`（`Contract/LvglFont.h:7-12`：烘焙位图 → 外置 TTF → `lv_font_simsun_16_cjk` → ASCII 四级降级链）。
- 允许依赖：`LvglLib`（上游）、L1（`LogLib`、`MemoryAllocationLib`）、L0。
- 禁止依赖：L3/L4；LVGL 类型不得进契约头，一律 `VOID *`（`Contract/LvglInput.h:140/147`、`LvglFont.h:136-149`）。
- 对外契约头：`LvglPort.h` / `LvglInput.h` / `LvglFont.h`。`Include/Library/LvglLib.h` 是**门面头**，只允许真要用
  LVGL 原生 API 的实现 .c include——实测消费方仅限 `LvglPortLib`（4 个 .c）、`LvglInputLib`（2 个 .c + `CursorArrow.h`）、
  `LvglFontCjkLib`（`CjkFont.c`/`LvFsDriver.c`）与 `GuiDemo/GuiLvgl.c`，见 R8 的逐文件抽查。

**L3 视图与逻辑层**

- 职责：与"怎么画"无关的可单测算术——几何命中区、滚动/分页、选中与过滤排序、type-ahead 缓冲、文案组装、降级文案。
  `Contract/GuiView.h:6-12` 的立论："glue 只把模型结果绝对定位到屏幕，宿主算出的命中索引与实机点中的行必然一致"。
- 允许依赖：L0 契约。实测 `GuiCoreLib/GuiView.c:20-21` 只 include `Contract/GuiView.h` + `Contract/EfiMem.h`，
  内存全走 `MemAlloc/MemFree`（`GuiView.c:1486/1490/2166/2170` 等），`GuiCoreLib.inf` 的 `[LibraryClasses]`
  只有 `EfiCompatLib`——全仓最干净的样本。
- 禁止依赖：L2/L1 的固件头、LVGL、另一个应用。
- 对外契约头：`GuiView.h`（视图模型 + 键位表）、`EditorModel.h`、`Utf8.h`、`ConfigSchema.h`、`ExecPath.h`、`VolumeModel.h`。

**L4 应用层**

- 职责：入口（`UefiMain`）、装配（把 L1/L2/L3 接起来）、生命周期（看门狗、TPL、事件循环、反序拆解）、退出码与环境变量。
  每个应用切 **Core（纯状态机，只吃 Ops 表 + 契约）/ Glue（UEFI 后端）** 两半。
- 允许依赖：L3 + L2 的契约头 + L1 的库。
- 禁止依赖：另一个应用（跨应用只允许 `ExecEfi`，见 §4）；Core 里不得出现 `gBS->` / `AllocatePool` / 协议头——
  实测无违规：`LauncherCore.c`/`FmCore.c`/`EditorCore.c`/`GuiDemoCore.c:13-14` 只 include 自身头 + `Contract/*`。
- 对外暴露：`.efi` 本身 + 命令行约定（Editor 取 `EFI_SHELL_PARAMETERS_PROTOCOL.Argv[1]`，`EditorGlue.c:127-135`；
  无 ShellParams 时回退 `LoadedImage->LoadOptions`）。

### 1.3 模块 → 唯一对外契约头（速查）

| 模块 | INF | 唯一对外契约头 | 备注 |
|---|---|---|---|
| GuiCoreLib | `Library/GuiCoreLib/GuiCoreLib.inf`（MODULE_TYPE=BASE） | `Contract/GuiView.h` | 宿主测试 `host.mk` + `tests/test_guiview.c` |
| LvglPortLib | `Library/LvglPortLib/LvglPortLib.inf` | `Contract/LvglPort.h` | 内部头 `LvglPortInternal.h` 不外露 |
| LvglInputLib | `Library/LvglInputLib/LvglInputLib.inf` | `Contract/LvglInput.h` | 依赖 LvglPortLib 的 display 守卫（`InputMouse.c:770`） |
| LvglFontCjkLib | `Library/LvglFontCjkLib/LvglFontCjkLib.inf` | `Contract/LvglFont.h` | **当前零消费者**（见 §6 D-6） |
| LvglLib | `Library/LvglLib/LvglLib.inf`（311 个上游 .c 全列，无通配） | `Include/Library/LvglLib.h`（门面头） | 由 `scripts/gen-lvgl-sources.py` 生成 |
| EfiCompatLib | `Library/EfiCompatLib/EfiCompatLib.inf` | `Contract/EfiMem.h` | UEFI 后端 `EfiMem.c:12-27` 带 16B 头 + canary |
| LogLib | `Library/LogLib/LogLib.inf` | `Contract/LogOps.h` | 宿主侧 `LOG()` 展开为空（`LogOps.h:50-57`） |
| ExecVolumeLib | `Library/ExecVolumeLib/ExecVolumeLib.inf` | `Contract/FsOps.h` | `FsOps.h:41-64` 同时是 vtable 与卷模型 |
| ExecImageLib | `Library/ExecImageLib/ExecImageLib.inf` | `Contract/ExecOps.h` | 跨应用启动的唯一通道 |
| TuiScreenLib / TuiInputLib / TuiWidgetLib | `Library/Tui*/Tui*Lib.inf` | `Contract/TuiScreen.h` / `TuiInput.h` / `TuiWidget.h` | GUI 回退目标 |

## 2. 依赖方向的硬规则

规则编号 R1…R10。"现状"列是本轮实读结论；违例进 §6 的债表。

**R1 契约头不得 include lvgl.h。** LVGL 类型一律以 `VOID *` 越过边界（`Contract/LvglPort.h:12-18`、`LvglInput.h:15-20`、
`LvglFont.h:16-21`、`Include/Library/LvglLib.h:28-31` 四处明文）。理由：契约头必须能被**不链 LVGL** 的编译单元安全
include（纯逻辑库、宿主单测）。现状**无违例**：19 个契约头的全部 `#include` 只有同目录契约 + `<Uefi.h>` /
`<Library/BaseLib.h>` / `<Library/JsonLib.h>`（末者受 `#ifdef UEFI_BUILD` 守卫，见 §6 D-12）。

**R2 契约头不得 include 另一个层的实现头。** include 闭包实测为：`EfiCompat.h`（根，`EfiCompat.h:11-12` 才碰 MdePkg）、
`EfiMem.h`、`FsOps.h`、`ExecOps.h→FsOps.h`、`ExecPath.h`、`VolumeModel.h`、`JsonDom.h`、`ConfigSchema.h`、`Utf8.h`、
`EditorModel.h`、`TuiTheme.h→TuiScreen.h→TuiInput.h→TuiWidget.h`、`LogOps.h`、
`GuiView.h→{ConfigSchema,FsOps,EditorModel,TuiInput}.h`、`Lvgl{Port,Input,Font}.h`——无环、无跨层。唯一值得盯的传染链：
`GuiView.h:43 → EditorModel.h:10 → TuiScreen.h → TuiTheme.h`，GUI 契约把 TUI 属性体系拉了进来（当前只用 `TUI_CELL`
类型，无害但焊死了，见 §6 D-11）。

**R3 纯逻辑库只 include `Contract/*.h`（带前缀），内存走 MemAlloc/MemFree**（出处 `AGENTS.md:33`）。现状：
`GuiCoreLib`/`EditorModelLib`/`Utf8Lib`/`VolumeModelLib` 完全合规；`ConfigCoreLib/ConfigCoreInternal.h:16` 在
`#ifdef UEFI_BUILD` 下 include `<Library/PcdLib.h>`（`CFG_SKIP_TIMEOUT_DEFAULT = PcdGet32 (PcdSkipTimeoutDefault)`，
宿主侧镜像常量 2u）——受控例外但未登记进规则文本（§6 D-12）。实测六个纯逻辑库无一处 `AllocatePool`/`FreePool`/`gBS->`。

**R4 应用 core 只依赖 Ops 表，glue 装配后端**（出处 `AGENTS.md:35`）。现状**部分成立且形态不统一**：
`LAUNCHER_PLATFORM_OPS`（`LauncherCore.h:84`）、`FM_PLATFORM_OPS`（`FmCore.h:64`）、`GUI_DEMO_OPS`
（`GuiDemoCore.h:86`）有显式 vtable；`Editor` 无 Ops 表，缝是"契约函数 + `FS_OPS` vtable"（`EditorCore.h:4-6`）；
Launcher core 还直调契约函数（`LauncherCore.c` 45 处 `Tui*` 调用），Ops 只覆盖"必须回 glue 取现场"的回调。→ 规则应改写为"core 不得出现
固件符号；需要固件现场时用 Ops，纯契约函数可直接调"（§6 D-3）。

**R5 链 `LvglLib` 的模块必须同时链 `LvglPortLib`。** `LV_STDLIB_CUSTOM`（`Library/LvglLib/lv_conf.h:74`）要求外部提供
`lv_malloc_core/lv_realloc_core/lv_free_core/lv_mem_init/lv_mem_deinit/lv_mem_add_pool/lv_mem_remove_pool/
lv_mem_monitor_core/lv_mem_test_core`（全集见 `AGENTS.md:88`，与 `LvglPortLib/MemAlloc.c:11-15` 一致），而这些符号
只在 `MemAlloc.c` 里 → 缺链 = undefined symbol。现状 `LvglPortLib.inf`、`LvglInputLib.inf`、`LvglFontCjkLib.inf`、
`GuiDemo.inf` 四者均同时列 `LvglLib` + `LvglPortLib`，**无违例**；v9.2.2 **不存在** `lv_memcpy_core`。

**R6 DSC 链 LvglLib 必须映射 `CompilerIntrinsicsLib`。** `MdeLibs.dsc.inc`（`EasyEfiPkg.dsc:13`）只以 NULL 形式挂它，
按名字消费必须显式映射（`Library/LvglLib/module.dsc.inc` 注释、`AGENTS.md:93`）。现状：映射写在
`Library/LvglLib/module.dsc.inc` 的 `[LibraryClasses]` 内，随 `EasyEfiPkg.dsc:64` 生效——**只要那条 !include 在，
规则自动成立**，这是把规则写进碎片而非 README 的正确做法。

**R7 `LV_CONF_PATH` 是唯一的 lv_conf 发现方式，且路径相对 `third_party/lvgl/src/` 书写。**
三处必须一致（`docs/pins/S22-lvgl.md:49`）：`Library/LvglLib/LvglLib.inf` 的
`-DLV_CONF_PATH=../../../EasyEfiPkg/Library/LvglLib/lv_conf.h`、门面头 `Include/Library/LvglLib.h:51-53` 的
`#ifndef` 守卫、`scripts/gen-lvgl-sources.py` 的模板。禁止 `LV_CONF_INCLUDE_SIMPLE`（依赖 BaseTools 是否把模块目录
前置进 IncludePathList，`docs/pins/S22-lvgl.md:45`）；也禁止退回默认配置——默认 `LV_COLOR_DEPTH=16` +
`LV_STDLIB_MALLOC=BUILTIN` 与 GOP Blt、我们的内存钩子都不匹配，而**编译照样"成功"**（`LvglLib.h:33-35`）。

**R8 门面头必须是该编译单元第一条 LVGL include**（`Include/Library/LvglLib.h:32-35`）；顺序错 = LV_CONF_PATH 未定义
= 静默用上游默认值。抽查：`LvglPort.c:33`、`DisplayGop.c:121`、`MemAlloc.c:24`、`LvglMath.c:77`、`InputMouse.c:52`、
`InputKeyboard.c:47`、`CjkFont.c:49`、`GuiLvgl.c:58` 均置于自身 include 前部，`GuiLvgl.c:624` 自述顺序合规。
**逐条机器校验未做**（本机无编译器）。

**R9 事件泵与 TPL 归属。** `LvglPortPoll()` 是全 GUI 唯一的事件泵（1ms `EVT_TIMER` + `gBS->WaitForEvent`，
`LvglPortLib/LvglPort.c:273-317`），只能在 `TPL_APPLICATION` 调用（`Contract/LvglPort.h:34-35/66-67`）；纯 `Stall`
轮询收不到任何键（S21 实机结论，`AGENTS.md:90`）。泵的通知级别是 `TPL_CALLBACK`（`LvglPort.c:234`），`TuiInputLib`
的兜底定时器同为 `TPL_CALLBACK`（`TuiInput.c:118`）。全仓**没有任何** `RaiseTPL/RestoreTPL/SetTpl` 调用点（实测）
→ "谁拥有 TPL" = 入口隐含的 `TPL_APPLICATION`，无人显式提升。**泵的实际行为未编译验证。**

**R10 阈值走 PCD。** `EasyEfiPkg.dec:11-15` 现有 4 个 token（`PcdEditorMaxFileSize`/`PcdPreviewMaxBytes`/
`PcdUndoDepth`/`PcdSkipTimeoutDefault`）**全部服务 TUI 时代，GUI 栈一个都没有**（实测 DEC 无 `PcdLvgl*`/`PcdCjk*`/`PcdGui*`）。
GUI 阈值现状全是编译期宏：`GuiView.h:329` `GUI_TYPEAHEAD_TIMEOUT_MS 1200`（注释同日已改成"纯逻辑层
不吃 PCD"，与该文件 `:162-164` 一致；DEC 无此 token
也没人覆盖）、`LvglFont.h:48-51` 四个 `CJK_FONT_*` 容量/档数、`LvglFont.h:58-59` 默认字号 20/26；`LvglPortLib.inf`
末尾把 DIRECT/PARTIAL 留成 `-DLVGL_PORT_RENDER_PARTIAL` 开关并注明"接线后可提升为 PCD"。→ 规则与现实不符（§6 D-5）。

## 3. TUI 与 GUI 并存策略

### 3.1 裁定的现状

裁定（`AGENTS.md:82`、`docs/lvgl-gui-design.md:62` D15）：**GUI 作为默认入口、Launcher(TUI) 保留可回退**。实测落点：

- 默认入口**尚未切换**：`boot/startup.nsh:12` 仍只启动 `EFI\Launcher\Launcher.efi`（TUI），`integrate.sh:36-47` 只搬
  Launcher/FileManager/Editor（不搬任何 GUI 产物），`EasyEfiPkg.dsc:60-62` 明写"GuiDemo 只'能被编出来'，进不进镜像由
  integrate.sh + startup.nsh 决定，本轮两处未改"。
- `Launcher.inf` 的 `[LibraryClasses]` 没有 `GuiCoreLib`/`Lvgl*`（实测）→ Launcher **完全不知道 GUI 存在**。
- 全仓唯一把 L2 接起来的应用是 `GuiDemo`：`UefiMain.c:474` → `LvglPortInit()`。

### 3.2 回退发生在哪一层

回退**只能发生在 L4 应用的 glue 段**（入口 `UefiMain`），不能发生在 L2/L3。固定顺序：`LvglPortInit()`（失败即降级
判定点，L2 内部已回滚 + 复位 ConOut）→ 契约给应用的第二个判据 `LvglPortDisplayReady()`（`LvglPort.h:102-110`）→
判降级则 `LvglInputDeinit() → LvglPortDeinit() → TuiInvalidate() → 走 TUI 主循环`。

- 判据 API：`LvglPortInit()==EFI_SUCCESS && LvglPortDisplayReady()`（`docs/lvgl-gui-design.md:112`）。**实测缺口**：
  `LvglPortDisplayReady()` 至今没有应用调用点，现有调用全在库内部当前置守卫（`InputMouse.c:770`、`CjkFont.c:1481/1670`）。
- `GuiDemo` 的"降级"其实是**退出**：`UefiMain.c:476-485` 打印 "graphics unavailable, staying in text mode" 后
  `LogShutdown()` + `return EFI_SUCCESS`，不进 TUI 菜单（GuiDemo.inf 不链 TuiScreenLib/TuiInputLib）→ 与裁定的
  "保留可回退"之间还差一条真实回退路径（§6 D-4）。
- 回退后 TUI **必须** `TuiInvalidate()`（`Contract/TuiScreen.h:22`）：`LvglPortDeinit()` 复位 ConOut 文本模式并清屏
  （`LvglPort.h:73-80`），而 TUI 是双缓冲差分重绘（`TuiScreen.c` 的 `mShadow`/`mValid`），不作废就白屏。同一手法已在
  TUI 内部固化：子镜像/嵌套 Shell 返回后 `LauncherCore.c:374/395`、`FmCore.c:397/745` 各调一次。

### 3.3 两套 UI 的共用与分裂

**共用（靠契约而非靠复制）**

- 扫描码与键值：`GuiView.h:164` 直接 `#include "TuiInput.h"` 取 `SCAN_*`，键位语义与 TUI 同源（`GuiView.h:155-158`
  的理由：降级回文本界面时用户不需要重学键位）。
- 行序号前缀与"数字直选"：`GuiViewRowNumber()` 注释明写"与 TUI ListDraw 同款前缀"（`GuiView.h:361-364`）。
- 数据源与执行：`CONFIG`（launcher.json 校验结果）、`FS_ENTRY`/`VOLUME_INFO`、`MODEL_INFO` 三家 TUI/GUI 通吃
  （`GuiView.h:41-43`、`16-20`）；`ExecOps.h` 的 `ExecEfi/ExecNsh/ExecBootNext/ExecReset` 两边同用。
- 日志与降级文案：`LogOps.h` 的 `LOG()`；`GuiViewDegradedText()`（`GuiView.h:675-679`）本就设计成"TUI 侧也可复用同一句话"。

**分裂（各自独立，刻意不合）**

- 渲染：`TuiScreenLib` 字符格 + 差分 OutputString vs `LvglPortLib` GOP 后备缓冲 + LVGL 重绘。
- 输入读取：`TuiWaitKey/TuiPollKey`（`gBS->WaitForEvent` on `WaitForKey`，S21 修复）vs `LvglPortPoll()` 事件泵 +
  LVGL indev 读回调。两者**不能同栈共存**（一个在等事件，一个在派发事件）。
- 导航实现：`TuiWidgetLib` 的 `ListHandleKey/ListDraw`（`TuiWidget.h:29-32`）vs `GuiCoreLib` 的
  `GuiViewMenuMove/GuiViewTypeAhead*`（`GuiView.h:468/324-358`）——语义对齐目前只靠注释维持（§6 D-10）。

### 3.4 收敛建议

建议抽成契约/库（收敛）：

1. **回退判据与回退动作**：新增契约头（暂名 `Contract/UiFallback.h`）声明 `UiEnterGraphics()/UiLeaveGraphicsToText()`，
   封装 `LvglPortInit` + `LvglPortDisplayReady` + 反序 Deinit + `TuiInvalidate()` 的固定顺序。这条顺序现在散落在两份
   契约头的注释里，写错就是"回 TUI 后白屏"，且必须能被第二个、第三个 GUI 应用复用。
2. **应用路径解析**：把"①`EFI/Apps/<App>.efi` ②`EFI/<App>/<App>.efi` ③`EFI/Apps/<App><SUFFIX>.efi`"的三布局探测从
   `LauncherGlue.c:184-217` 与 `FileManagerGlue.c:151-168` 的重复里提出（放 L1，契约进 `ExecPath.h` 或新头）。
3. **导航模型**：`GuiViewRowNumber`/type-to-jump 若要与 `ListHandleKey` 长期一致，要么让 TuiWidget 调 GuiView 纯函数，
   要么显式声明"两套并行、由宿主用例锁同一张期望表"。

故意不合并（保持分裂）：渲染后端与输入读取路径（合并等于让 TUI 依赖 LVGL，违反 R1/R2）；`TuiTheme` 的 4bit 前景/背景
属性（GUI 的"危险=红 + ASCII '!'"由 `GuiView.h:32` 与 `GuiViewMarkerText()` 单独表达，两侧不共享颜色枚举）；
`LogLib` 不并进 `ExecVolumeLib`（`Contract/LogOps.h:14-15` 既有裁决，理由成立）；字体降级链不并进视图层——
`CJK_FONT_STATUS` 经 `GUI_FONT_SOURCE` 折算后只交状态栏文案，保持 `GuiCoreLib` 零 LVGL 依赖。

## 4. 模块入口与启动链

### 4.1 冷启动控制流（实测）

```
固件 → ESP 的 \EFI\BOOT\BOOTX64.EFI / BOOTAA64.EFI（integrate.sh:29 放的是 UEFI Shell 本体）
    → Shell 自动执行 \startup.nsh（或 \EFI\BOOT\startup.nsh，两处同源：integrate.sh:30）
        load %homefilesystem%\EFI\Drivers\ntfs.efi → map -r → 有 noautorun 则停在 Shell
        （boot/startup.nsh:2-13，头注释把降级责任明确交给 Launcher）
    → EFI\Launcher\Launcher.efi                ← 当前唯一入口；GUI 不在链路上
        SetWatchdogTimer(0)（LauncherGlue.c:551）→ LoadedImage 取启动盘 DP（:567-589）→ LogInit（:593）
        → RefreshVolumes/ResolveAppPaths/LoadConfig（:597-601）→ TuiInit（:605）→ 事件循环（:643）
        → TuiShutdown（:669）→ SetEnv EASYEFI_RAN=yes（:670-672）
    → 菜单条目经 ExecOps 分叉：FileManager / Editor / 外部 EFI / NVRAM 启动项 / 嵌套 Shell / Reset
        （FileManagerGlue.c:213 / EditorGlue.c:98 各自是独立 EFI_APPLICATION）
```

兼容布局（双架构同盘）另有 trampoline 链：`boot/ShellRunner/ShellRunner.c:1-40` 作为 `\EFI\BOOT\BOOT{ARCH}.EFI`，
自己预加载 NTFS 驱动后以 file-name 参数启动 `\EFI\BOOT\Shell{X64|AA64}.efi` + `\EFI\BOOT\startup-{x64|aa64}.nsh`；
架构分流必须在 UEFI 层完成（脚本内启动异架构应用会中止 .nsh，见 `ShellRunner.c:9-11` 实证注释），所以
`startup-compat.nsh` 靠 `EASYEFI_RAN` 判架构而不是靠退出码。

### 4.2 生命周期边界

| 应用 | 事件循环在哪 | 输入等待 | 反序拆解 | 退出码 |
|---|---|---|---|---|
| Launcher | glue：`LauncherGlue.c:643` | `TuiWaitKey` / 倒计时段 `TuiPollKey`+`Stall(100ms)` | `LauncherCoreFree`→`TuiShutdown`→`GlueCleanup` | 恒 `EFI_SUCCESS`（:611/:639/:675），仅 OOM 前 `AllocateZeroPool` 失败返 `EFI_OUT_OF_RESOURCES` |
| FileManager | glue：`FileManagerGlue.c:268` | `TuiWaitKey` | `FmCoreFree`→`TuiShutdown`→`FreeVolumes`→`FreePool(BootPartDp)`（:278-281 注明不可用 `MemFree`） | 正常 `EFI_SUCCESS`；**`TuiInit` 失败直接 `return Status`（:244）** |
| Editor | **core**：`EdRun()`（`EditorCore.h:36`，glue 在 :194 调用） | core 内 `TuiWaitKey` | `EdFree`→`VolFree`→`P3Fs->Destroy`（所有权转移，:186-202） | `EdExitCode()` 非 0 → `EFI_LOAD_ERROR`（:207）；无卷/OOM 亦 `EFI_LOAD_ERROR`（:145/:189） |
| GuiDemo | glue：`UefiMain.c:580`（`LvglPortPoll()`+`GuiLvglRender()`） | LVGL indev（泵内派发） | `GuiLvglDestroy`→`GuiDemoCoreFree`→`ReleaseVolumes`→`LvglInputDeinit`→`LvglPortDeinit`→`LogShutdown`→`FreePool`（:588-596） | 全部路径 `EFI_SUCCESS`（含图形不可用 :484） |

三条边界结论：

1. **事件循环归 glue 是本仓惯例**（Launcher/FM/GuiDemo 三处），Editor 的 `EdRun` 把循环放进 core——"宿主测试驱动整个
   循环"的便利做法，代价是 core 里混合"渲染 + 等键 + 分发"三种职责（§6 D-2）。
2. **TPL 无人显式管理**：四个入口都跑在固件给的 `TPL_APPLICATION`，全仓无 `RaiseTPL`；`LvglPortPoll` 的前置条件因此
   靠"没人提升"成立，属**约定而非代码保护**（R9）。
3. **退出码没有统一约定**，而 `startup-compat.nsh` 依赖 `EASYEFI_RAN` 环境变量而非退出码；`EASYEFI_RAN=yes` 目前只有
   Launcher（3 处）和 Editor（:204）置位，**FileManager 与 GuiDemo 不置位**（实测 grep 全仓）→ 若把 GUI 或 FM 放进
   兼容布局链路，架构探测会误判（§6 D-7）。

### 4.3 GuiDemo / GuiMini / GUI-Launcher 的定位差别

| 目标 | 定位 | 盘上事实 | 是否进镜像 |
|---|---|---|---|
| `GuiDemo.efi` | 全链路验证件（4 页：菜单/卷/文件/预览），把 L2+L3 全部点亮 | `Application/GuiDemo/{UefiMain,GuiDemoCore,GuiLvgl}.c`；`EasyEfiPkg.dsc:68` 有 !include | **暂缓**（`AGENTS.md:82`；`EasyEfiPkg.dsc:60-62` 说明本轮不改 integrate.sh/startup.nsh） |
| `GuiMini.efi` | 规划中的最小图形件（预期用途：**未定义**） | 全仓 0 引用（实测 grep `EasyEfiPkg`/`docs`/`scripts`/`boot`/`tools`） | 未裁定 |
| GUI 化的 Launcher | 裁定的"默认入口"真正落点：`GuiCore` 视图接 `ConfigCoreLib`/launcher.json 数据、替换渲染层 | 不存在；`Launcher.inf` 无 Gui/Lvgl 依赖 | 未裁定（属 M4，`docs/lvgl-gui-design.md:116`） |

按任务边界，本文**不提议**修改 `scripts/integrate.sh` 或 `boot/startup.nsh`；上面三行只描述边界与待决点。

## 5. 镜像集成边界

### 5.1 分区布局（从 `integrate.sh` + `mkimage-inner.sh` 读出，非提议）

- 模板默认 `SIZE_MB=384`、`ESP_MB=64`（`scripts/integrate.sh:10`，注释 `:4`）：P1 BOOTX64 / P2 BOOTAA64 各 64 MiB
  FAT32，P3 TOOLKIT 吃剩余（模板内 256 MiB）。分区由 `sgdisk -n 1:1M:+${ESP_MB}M -t 1:EF00 -c 1:BOOTX64 ...` 建，
  文件系统 `mkfs.vfat -F32` ×2 + `mkfs.ntfs -f -L TOOLKIT`（`mkimage-inner.sh:23-37`）。
- P3 容量不锁死模板：刷盘时迁备份 GPT 到盘尾并在线扩容 NTFS（`AGENTS.md:20-23`，Windows 侧
  `.psacowork/flash-usb-win.ps1` 为当前主路径）。
- 尺寸防呆：`P3 内容 + 16 MiB 余量 <= SIZE_MB - 2*ESP_MB - 2`（`mkimage-inner.sh:12-18`）——
  **往 ESP 塞大文件（字体、lvgl 资源）会直接把这条校验挤爆**，是 GUI 进镜像的第一个硬边界。

### 5.2 落位与责任方

| 路径 | 内容 | 放置责任方（实测） |
|---|---|---|
| `P*/EFI/BOOT/BOOT{X64,AA64}.EFI` | UEFI Shell 本体 | `integrate.sh:29` |
| `P*/startup.nsh`、`P*/EFI/BOOT/startup.nsh` | 同一份脚本放两处 | `integrate.sh:30`（源 `boot/startup.nsh`） |
| `P*/EFI/Drivers/ntfs.efi` | ntfs-3g 驱动（按架构改名统一） | `integrate.sh:32-34` |
| `P*/EFI/{Launcher,FileManager,Editor}/<App>.efi` | 应用本体 | `integrate.sh:36-40` |
| `P*/EFI/Apps/<App>.efi` | 规范布局副本（design §3.2） | `integrate.sh:41-44` |
| `P*/EFI/Tools/` | 目录建了但**当前无写入方** | `integrate.sh:28` |
| `P3/launcher.json` | 由 `config/launcher.example.json` 复制 | `integrate.sh:51` |
| `P3/{scripts,entries,payloads,docs}/` | 预置目录；`scripts/fpt.nsh` 是占位 | `integrate.sh:50-52` |
| `P3/.easyefi` | 卷标记**文件**（非目录），P3 发现依据 | `mkimage-inner.sh:44-46` |
| `P*/EFI/Fonts/`、`P3/EFI/Fonts/` | **无任何脚本创建或放置**（实测 integrate.sh 的 mkdir 列表里没有 Fonts） | 无责任方 → 见 §5.3 |
| GuiDemo.efi / 字体烘焙产物 | 不在集成脚本里 | 无（§4.3 裁定暂缓） |

### 5.3 读/写边界

- **配置（只读）**：`launcher.json` 在 P3，由 `ConfigCoreLib` 校验；读不到即内置菜单（`LauncherGlue.c:600-603` 的
  `LoadConfig` 语义 + `GuiView.h:453-454` 的 `GUI_MENU_SOURCE.Cfg=NULL`）。
- **日志（只写）**：`P3` 的 `.easyefi\logs\easyefi-<N>.log` + 降级路径 `.easyefi-logs`（`LogLib.c:27-28`；根因是
  `.easyefi` 出厂是 42B 标记文件，其下建不了子目录，见 `AGENTS.md:68`）。每条立即 Flush，句柄跨 `StartImage` 存续
  （`Contract/LogOps.h:44-48`）。
- **字体（读）**：`Contract/LvglFont.h:64-67` 约定 `\EFI\Fonts`（P3 与 ESP 同一路径）+ 约定名 `easyefi-cjk.ttf`，
  另有 `\Fonts` 兜底目录；ESP 先于 P3 扫（FAT32 不依赖 ntfs-3g，`AGENTS.md:97`）。**出厂镜像里既没有目录也没有文件**
  → 外置 TTF 层在干净镜像上必然落空；叠加 §6 D-6（库无人链接）与 D-8（烘焙产物聚合头不匹配），中文字形只能落到末两层。
- **读写不得越界**：ESP 是 FAT32 且承载引导，运行时写 ESP 的路径都不应出现（现状：日志只写 P3；`FsOps` 的
  WRITE/CREATE 位（`FsOps.h:12-14`）在 FM 侧使用，卷选择由 FM core 决定——是否限制"可写卷 = P3"本文不下结论，
  见未决问题 Q-5）。

### 5.4 校验面的现状

`scripts/verify-image.sh:12-24` 只校验 GPT（三分区类型 `EF00/EF00/0700`、P1 起始 2048 即 1 MiB 对齐、`sgdisk -v`
无问题），**不校验任何文件存在性**；`integrate.sh:63-66` 的 QEMU 引导检查失败被 `|| echo "…check log"` 吞掉
（`AGENTS.md:75` 已登记）。即：镜像少放一个 .efi、字体目录不存在，现有校验一条都抓不到（§6 D-14）。

## 6. 已知架构债与优先级

| 编号 | 债项 | 证据（文件:行） | 影响（阻断=功能不成立 / 隐性=能跑但迟早踩 / 维护=只影响一致性） | 处置顺序 |
|---|---|---|---|---|
| D-1 | ~~契约注释引用**不存在的** API `LvglPortTickMs()`~~ **已修（76cd8ab）** | `Contract/GuiView.h:160-161` 现写明用 `LvglTickGetMs`（`Contract/LvglPort.h:100`、`LvglPortLib/TickTimer.c:129`），并把"本仓从未导出过 LvglPortTickMs"作为警示留在注释里；`docs/lvgl-gui-design.md:241`、`docs/gui-verification.md:516` 两处同源口径已跟改 | 已消除 | 完成 |
| D-2 | 事件循环归属不一致：3 个应用在 glue，Editor 在 core | `LauncherGlue.c:643`、`FileManagerGlue.c:268`、`GuiDemo/UefiMain.c:580` vs `EditorCore.h:36`（`EdRun`） | 维护 | 4 |
| D-3 | "core 只依赖 Ops 表"与现实不符：Editor 无 Ops 表，其余 core 也直调契约函数 | `EditorCore.h:4-6`、`LauncherCore.c`（45 处 `Tui*` 调用）、`LauncherCore.h:84` | 维护（规则文本需改写，不是代码改） | 3 |
| D-4 | GUI→TUI 回退路径**未实现**：`LvglPortDisplayReady()` 无应用调用点；GuiDemo 失败即退出 | `Contract/LvglPort.h:102-110`；`GuiDemo/UefiMain.c:476-485`；调用点仅 `InputMouse.c:770`、`CjkFont.c:1481/1670` | 阻断（裁定 1 的落空面） | 2 |
| D-5 | GUI 阈值未走 PCD，DEC 无 GUI token | `EasyEfiPkg.dec:11-15`（仅 4 个 TUI 时代 token）、`GuiView.h:312`、`LvglFont.h:48-59`、`LvglPortLib.inf` 注释 | 隐性 | 5 |
| D-6 | 中文可显示性目前只由 LVGL 自带的 `lv_font_simsun_16_cjk` 撑着：`LvglFontCjkLib` **零消费者**（两个应用的 INF 里只有注释，接线是刻意留的两行开关） | `Application/GuiDemo/GuiDemo.inf:46-49`（`# LvglFontCjkLib` + `-DGUI_DEMO_WITH_CJK_FONT`）、`Application/GuiMini/GuiMini.inf:6-10`（依赖策略：Mini 刻意不链，好让四层基座能单独定论）、`EasyEfiPkg.dsc:67` 只有映射 | 阻断（链路空转），但属**已知且刻意的解耦**，不是漏接——打开只需两行 | 2 |
| D-7 | `EASYEFI_RAN` 只由 Launcher/Editor 置位 | `LauncherGlue.c:608/636/672`、`EditorGlue.c:204`；FM/GuiDemo 无 | 隐性（兼容布局架构探测误判） | 4 |
| D-8 | ~~烘焙字体产物名与探测名不匹配~~ **已修（`d0ecb92` 一并核对，本行只留事实）**：脚本现在同时产 `generated/lv_font_cjk_<px>.c`、`generated/baked-fonts.inc` **和** `generated/LvglFontCjkBaked.h` 聚合头，`CjkFont.c:133-140` 双路径 `__has_include` 命中它；缺产物时 `gCjkBakedFonts[]` 退化成 `{0,NULL,0,0}` 空表哨兵，① 层在编译期整层消失 | `tools/font/gen-cjk-font.sh:5-7`（产物三件）+ 同文件 `--check-only` 校验（`:526-529` 四处一致性）、`CjkFont.c:133-140`；`generated/` 目录当前仍不存在 | 已不构成名字错配，只剩"这台机器没烘焙"（需 node + `lv_font_conv`） | 2（构建机有 node v22.23.1 但 npm registry 不可达，见 `docs/font-cjk-budget.md` §7 第 1 步） |
| D-9 | 第二套卷发现实现（LogLib 自带 SFS 枚举） | `Contract/LogOps.h:14-15`、`LogLib.c:56-70` | 维护（**有意为之**，不建议合并，只需登记例外） | 8 |
| D-10 | 列表/直跳语义双实现（TuiWidget vs GuiView），一致性靠注释 | `TuiWidget.h:29-32` vs `GuiView.h:151-153/361-364` | 维护 | 6 |
| D-11 | GUI 契约传递性依赖 TUI 契约（`GuiView.h→EditorModel.h→TuiScreen.h→TuiTheme.h`） | `GuiView.h:43`、`EditorModel.h:10` | 维护（当前只用类型；一旦 GUI 想换属性体系就卡住） | 7 |
| D-12 | 规则未登记的受控例外：纯逻辑库 include `<Library/PcdLib.h>`；契约头 include `<Library/JsonLib.h>` | `ConfigCoreLib/ConfigCoreInternal.h:16`、`Contract/JsonDom.h:34` | 维护 | 6 |
| D-13 | ~~元文件注释仍写"ASCII only：BaseTools 按宿主 locale 解析"~~ **已改完**：`LvglFontCjkLib` 那处随 `d0ecb92` 改，余下两处本轮卫生提交改；三处都换成"UTF-8 无 BOM 才是唯一硬约束 + 指向 `docs/pins/S22-lvgl.md` 的纠正" | `LvglPortLib/module.dsc.inc:2-7`、`LvglInputLib/module.dsc.inc:2-6`、`LvglFontCjkLib/module.dsc.inc:2-4`；三文件首 3 字节实测 `23 20 4c`（无 BOM） | 已消除（后续 agent 不会再被引导回改成纯 ASCII） | 完成 |
| D-14 | 镜像校验面只覆盖 GPT，文件缺失与字体目录缺失均不可见；QEMU 引导检查失败被吞 | `verify-image.sh:12-24`、`integrate.sh:63/66`、`AGENTS.md:75` | 隐性 | 5 |
| D-15 | X64 走 CLANGDWARF 时 `-DUEFI_BUILD` 是否生效**无法本机核实** | 平台侧只有 `EasyEfiPkg.dsc:36` 的 `GCC:*_*_*_CC_FLAGS = -DUEFI_BUILD`；28 个 INF 只有 `GCC:` 一行（EasyEfiPkg 内 27 个 + `boot/ShellRunner/ShellRunner.inf`），只有 4 个 LVGL 库补了 `CLANGDWARF:`（`LvglLib.inf` BuildOptions、`LvglPortLib.inf`、`LvglInputLib.inf`、`LvglFontCjkLib.inf`）；`LvglFontCjkLib.inf` 注释自述风险 | 阻断（若 tools_def 的 CLANGDWARF FAMILY≠GCC，则 `LOG()` 静默为空、`EfiCompat.h` 走宿主分支） | **1（构建机首查项）** |
| D-16 | PCD 读取宏不一致（`FixedPcdGet32` vs `PcdGet32`） | `EditorGlue.c:182` vs `FileManagerGlue.c:257`、`LauncherGlue.c:631`、`GuiDemo/UefiMain.c:471` | 维护 | 7 |
| D-17 | `GuiDemoCore`（约 144 处 `GuiView*` 调用的页面状态机）住在 `Application/GuiDemo/`，且该目录**没有 host.mk/tests** | `GuiDemoCore.c`/`GuiDemoCore.h`；对比 `GuiCoreLib/host.mk` + `tests/test_guiview.c` | 阻断（M1/M2 的核心逻辑进不了宿主回归） | 3 |
| D-18 | 三布局路径探测在两个应用各写一份 | `LauncherGlue.c:184-217`、`FileManagerGlue.c:151-168` | 维护 | 6 |
| D-19 | `LvglFontCjkLib` 目录内留有未参与编译的上轮草稿 | `LvglFontCjkLib.inf` 注释（`FontBindInternal.h` / `LvFsDriver.c` 不列入 `[Sources]`，保留备查） | 维护 | 9 |
| D-20 | 文档把 lvgl 的忽略规则归给根 `.gitignore`，实际在嵌套文件 | 根 `.gitignore` 无 `third_party/lvgl` 条目；`third_party/lvgl/.gitignore:2` 才是生效项（`git check-ignore -v` 实测） | 维护 | 9 |
| D-21 | GuiDemo 的渲染层占了 `LV_` 前缀：7 个**本模块私有**宏用了 LVGL 的命名空间 | `Application/GuiDemo/GuiLvgl.c:85-91`（`LV_MAX_ROWS`/`LV_TEXT_CAP`/`LV_HELP_CAP`/`LV_NAME_CACHE`/`LV_SUB_CACHE`/`LV_LINE_BYTES`/`LV_NUM_CHARS`）；实测 `third_party/lvgl/src` 现在**没有**同名宏 ⇒ 当前无冲突，是抢注而非碰撞 | 维护（升级 LVGL 时同名宏会变成静默改值，`-Wmacro-redefined` 不一定开） | 6（改成 `GDLV_*` 是纯本地替换，风险极低） |
| D-22 | 内网构建机地址（`用户@私有 IPv4`）曾写进 tracked 脚本/文档，仓库是**公开**的；本轮手工清干净，**现在有机器门禁**：`tools/check-secrets.sh` | 清理前 8 处 / 6 文件：`third_party/fonts/fetch.sh:105`、`third_party/lvgl/fetch.sh:72`、`scripts/qemu-gui-smoke.sh:14`、`docs/font-cjk-budget.md:235`、`docs/gui-verification.md:4/67/320`、`docs/lvgl-gui-design.md:372`（均为注释/help 文本，无功能耦合）。现在对 tracked 文件 grep 那台主机的 IPv4 字面量（含 `\.` 转义写法）无命中，`@{u}` 亦无命中 ⇒ **`origin/main` 从未含它**，这是防未来 push 泄漏而非补已泄漏。**本行刻意不复述那个地址**——上一版写了 grep 命令原文，等于把它又请回仓库。用户名 `bob` 仍在 20+ 个 tracked 文件里（`/home/bob/etest` 一类脚本默认 workdir、HANDOFF.md、旧 .log），那是有功能缺省的字符串，批量替换要动已入库脚本，本轮刻意不做 | 隐性（一次粘贴即公开泄漏；同目录另有 `.psacowork/tmp_askpass.cmd` 明文口令，靠 `.gitignore:33/34` 挡着） | 2（2026-12-03 已落机器门禁：`tools/check-secrets.sh`，用法/实测/局限见 `docs/build-recipe.md` 的"公开仓库卫生门"。**仍缺的是接线**——本仓库没有自建 `.git/hooks`，也没有 CI，所以它靠人在 push 前主动跑；`--self-test` 只能证明检测器没坏，证明不了有人跑过） |
| D-23 | ~~GuiCoreLib 的宿主回归还红着 5 条 ⇒ "核心视图逻辑有宿主锁"这个前提**目前不成立**~~ **已结案（2026-12-04 上机）：构建机 `make -f host.mk test` = 26 tests / 0 failed**，"核心视图逻辑有宿主锁"这个前提**现已成立**，`docs/gui-verification.md` 可以把它当既成前提引用 | 逐条定责见 `docs/guicore-host-test-triage.md`（①键位条 Cap 语义没进契约、且装不下时**整条绑定被静默丢弃**；②`GuiView.h:140-141` 与实现、与测试三方对 PgDn 口径不一致；③④测试期望与 `GuiView.h:134` 的"上越界→贴顶"、与 `GuiViewPathNormalize` 的分隔符分工互相矛盾；⑤缺一次带打印的重跑）。跑法：`cd EasyEfiPkg/Library/GuiCoreLib && make -f host.mk test`（需 cc + ASan/UBSan；本机 `gcc/cc/make` 全 MISSING，**本轮未跑过**）。同日**契约侧**已钉：`GuiView.h` 文末追加"S22 契约补遗"四条（① 的 Cap 语义、④ 的 Normalize 前置条件、② 标注"口径未决不要按字面实现"、以及读码新发现的 `GuiViewKeyHelpBuild` 半行不对称），纯注释且**只追加不插入**（同日唯一一次行内改动在 `GuiView.h:329` 的注释文字，总行数不变）⇒ docs 里 83 行 `GuiView.h:行号` 引用零漂移（做法与后续见 triage §4）；`GuiView.c` 与用例仍一行未动 | 已消除（① 抬容量、② 拍板整页翻页、③④ 改测试、⑤ 改实现；逐条见 triage §1 与 §6） | 完成 |
| D-24 | `docs/` 大量用 `文件:行号` 当地图，**行号会漂、且没人记得哪条还有效**；同日已落机器门禁 `tools/check-citations.sh` | 2026-12-03 一天内实撞两次：GuiMini README 的 DSC 行号量的是工作区、HEAD 里没有那些行；给 `GuiView.h` 三处声明**旁边**补注释会让 188 行以后整体下移 = 一次打废 docs 里 83 行引用（所以补遗改成文末追加，见 D-23）。首跑 425 条唯一引用（482 处提及）报 **2 FAIL + 5 WARN**，逐条查到真身后归零：`DisplayGop.c`（73→121）、`GuiDemoCore.c`（1046→1043）、`GuiView.c`（1256→1271）、`GuiView.h`（326→328）、`GuiLvgl.c`（435→438）、`boot/startup.nsh`（6-14→2-13，该文件只有 13 行）、顶层 DSC 的"全文区间"改成**不带行号**（leader 文件，`[Components]` 随并行流增删，写区间必漂）。顺手翻出**一条事实错**：K-15 原写"CLICKED 一族只有不在 group 里的 `UpBtn`"，实际 UpBtn **在** kbd group（`GuiLvgl.c:828`），拦住"回车执行两遍"的是 `OnUpClicked` 自己那道指针过滤（`:493`）⇒ 已就地改写 | 维护（死地图比没有地图更贵：按死行号读码会读到空行或不相干的函数，再把结论写进下一份文档） | 5（门禁已落，口径与局限见 `docs/build-recipe.md` 的"文档行号引用门"；同 D-22 一样**没接 hook/CI**，且它只判越界与空行，判不了"行指对了、事说错了"——K-15 那条正是它查不出来的类型） |

与 `docs/lvgl-gui-design.md:347`（风险登记）的关系：那张表记**技术/外部**风险（LVGL 告警面、BaseTools 相对路径、
真机固件差异）；本表只记**结构性**风险（边界、契约、命名、重复实现、接线缺口）。

> **leader 复核戳（2026-12-03）**：本表在六条流并行期间写成，落笔时其它流又动了同一批文件，所以"现状"是带时间戳的。
> 回读源码逐条重验后改了四行：D-1（契约头 `LvglPortTickMs` 假名字已在 `76cd8ab` 改掉，两处文档同步）、
> D-6（补上"零消费者是刻意解耦、打开只要两行"的现状）、D-8（烘焙脚本与探测名**已对齐**：
> `tools/font/gen-cjk-font.sh:5-7` 产 `generated/LvglFontCjkBaked.h` 聚合头，`CjkFont.c:133-140` 双路径
> `__has_include` 探测并在缺产物时退化成空表哨兵——剩下的只是"没烘焙"，不是名字错配）、
> D-13（复核为真：三个 `module.dsc.inc` 第 2 行仍写着 "ASCII only"，与 `docs/pins/S22-lvgl.md` 的裁决相反，待改）。
> **未逐条重验的行（D-2/D-3/D-4/D-5/D-7/D-9…D-20）按撰写时点保留**，引用前先自己 grep 一次证据行号。

> **同日卫生轮追补**：上面戳里的 D-13 "待改"已改掉（三处 `module.dsc.inc` 见该行新证据，D-13 不再属于"未逐条重验"名单），
> D-8 行按脚本现状重写。新增两行：**D-21**（`GuiLvgl.c` 抢注 `LV_` 前缀的 7 个私有宏）、
> **D-22**（内网构建机地址曾出现在 6 个 tracked 文件 8 处，已清；`origin/main` 从未含它，所以这是防未来 push 泄漏。机器门禁同日已落 = `tools/check-secrets.sh`，缺的变成"没人接进 hook/CI"）。

## 7. 架构层面的未决问题（需 leader / 用户拍板）

1. **D-15 的判定归属**：X64 走 CLANGDWARF 时 `-DUEFI_BUILD` 靠 `tools_def` 的 `CLANGDWARF→FAMILY=GCC` 继承，还是
   必须每个 INF 显式补一行？本机无 BaseTools 无法证明；若"必须显式"则是 28 个 INF 的批量改动，需 leader 定口径。
2. **默认入口的落地形态**：(a) Launcher 长出 GUI 视图层、(b) 新增 `GuiLauncher.efi` 并让 `startup.nsh` 指向它、
   (c) GuiDemo 转正——三者对 `EasyEfiPkg.dsc`/`integrate.sh`/`startup.nsh` 的影响面完全不同，且 (b)(c) 触碰 leader 独占文件。
3. **GuiMini 的定位**：要不要做、与 GuiDemo 的差别是什么、验证目标是什么（当前全仓 0 引用，等于只有名字）。
4. **回退是"应用级"还是"入口级"**：同进程退回 TUI 菜单（需 §3.4-1 的新契约），还是用 `ExecEfi` 重启 TUI
   Launcher.efi（一条链，但要定义退出码与 `EASYEFI_RAN` 语义）。
5. **中文可显示性的验收口径**：D-6 + D-8 修好前"GUI 中文可用"能不能说？建议写死为"烘焙位图与外置 TTF 未接线前，
   只承认内置 `lv_font_simsun_16_cjk` 的 1118 字子集 / 16px"（`docs/font-cjk-budget.md:52-62`、`docs/gui-verification.md:534`）。
6. **P3 可写边界**：除 `.easyefi-logs/` 外是否允许写用户配置、书签、临时文件？是否禁止写 ESP？这决定 `FsOps` 的
   WRITE/CREATE 位在哪一层被约束。
7. **纯逻辑库的 PCD 例外要不要合法化**：`ConfigCoreLib` 的 `#ifdef UEFI_BUILD + <Library/PcdLib.h>` 模式是好做法
   （宿主镜像常量、UEFI 走 PCD），但 `AGENTS.md:33` 的字面规则禁止它。改规则还是改代码？
8. **键位/导航两套实现的收敛边界**：把 TuiWidget 的数字直选改成调用 `GuiView*` 纯函数，还是承认"两套并行 +
   同一张期望表"并写进契约？前者要动已入库且实机验证过的 TUI 路径。
9. **ESP 容量预算归谁定**：`third_party/fonts/NotoSansCJKsc-Regular.otf` 是 16.4 MB 级，需明确"外置 TTF 只走 P3、
   ESP 只放烘焙位图 .c 产物"还是允许 ESP 放字体——涉及 `mkimage-inner.sh:12-18` 的尺寸防呆。

## 8. 取证索引

本轮实读并据此下结论的文件（只读、未修改）：

- 顶层与规则：`AGENTS.md:30-101`、`HANDOFF.md` 的 §0.5（故意不带行号：每轮都会在 §0.9/§0.95 插段，写区间必漂）、`.gitignore`、`EasyEfiPkg.dsc`（全文 68 行，`[Components]` 随并行流增删而变，故意不写行号区间）、`EasyEfiPkg.dec:11-17`；
  契约 `EasyEfiPkg/Include/Contract/` 全部 19 个头 + `Include/Library/LvglLib.h`。
- 构建声明：`Application/{Launcher,FileManager,Editor,GuiDemo}/*.inf` 与 `module.dsc.inc`、
  `Library/*/{*.inf,module.dsc.inc}`（18 个库目录全量）、`boot/ShellRunner/ShellRunner.inf`、
  `Library/LvglLib/{lv_conf.h:39-222,LvglLib.inf}`（311 个 `[Sources]` 条目实数核对）。
- 实现抽查：`GuiCoreLib/GuiView.c`、`LvglPortLib/{LvglPort,DisplayGop,MemAlloc,TickTimer,LvglPortInternal.h}`、
  `LvglInputLib/{InputMouse,InputKeyboard,CursorArrow.h}`、`LvglFontCjkLib/{CjkFont,BakedFonts.h,FontBindInternal.h}`、
  `Application/*/*Core.[ch]` 与 `*Glue.c`、`GuiDemo/UefiMain.c`、`LogLib/LogLib.c`、`EfiCompatLib/EfiMem.c`。
- 启动与镜像：`boot/{startup,startup-compat,startup-x64,startup-aa64}.nsh`、`boot/ShellRunner/ShellRunner.c`、
  `scripts/{integrate,mkimage-inner,verify-image,qemu-gui-smoke}.sh`、`tools/font/gen-cjk-font.sh`、
  `third_party/lvgl/.gitignore`；交叉核对 `docs/{lvgl-gui-design,pins/S22-lvgl,font-cjk-budget,gui-verification}.md`。
- 历史构建日志（**非**本轮结论依据）：`.build-launcher-x64.log` 是 2026-11-21 的 Docker + `GCC` tag 产物，与现行
  CLANGDWARF 配方不同，不能用来推断今天的 X64 行为。

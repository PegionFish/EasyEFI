# EasyEFI 图形 GUI 方案（LVGL + 中文 + 鼠标）设计文档

> 阶段：S22。状态：**代码与文档已产出，尚未经任何编译验证**（开发机是 Windows，本机没有 edk2 树、没有 gcc/make/node；真实构建在内网 Fedora aarch64 上，尚未执行）。本文档所有 LVGL 事实均已对照 `third_party/lvgl` 锁定的 v9.2.2 真实源码核对，核对清单见 §11。
>
> 三条已由用户裁定的前提（1–2 为 2026-12-02，3 为 2026-12-03）：
> 1. **首版 GUI 作为默认入口**，现有 Launcher（TUI）**保留可回退**，不是删除替代。
> 2. **GuiDemo.efi 是否进 integrated 镜像暂不决定**：等 Demo / UI 参考页的效果给用户看完再定；本轮不改 `scripts/integrate.sh` 与 `boot/startup.nsh`。
> 3. **键盘优先（长期原则）**：一切功能以"只用键盘就能完成全部操作"为第一设计约束；鼠标 / 触摸板 / 触摸屏只是 bonus feature；列表必须支持序号与首字母**打字直达**（type-to-jump）。详见 §6。

---

## 1. 背景与目标

现状是 ConOut 文本 UI（`TuiScreenLib` 80×25 网格 + `TuiInputLib` + `TuiWidgetLib`）。它在实机上撞到一个无法在文本层解决的墙：**固件 GraphicsConsole 固定 8×19 字符网格，`SetMode` 不改物理分辨率**，4K 屏上每个字形约 8px（AGENTS.md 已知风险，S19 的"可读优先选模式"只是缓解）。另外文本 UI 天然没有鼠标。

目标（按优先级）：

1. 摆脱字符网格，让 UI 尺寸与字号由我们自己决定（GOP 帧缓冲自绘）。
2. 中文可显示、可用鼠标操作，且**易用性优先**（看得清、点得准、按得到）。
3. 任何环节失败都能干净退回现有 TUI，不出现"既没有图形也没有文本"的死屏。
4. 不破坏既有纪律：纯逻辑层仍只依赖 `Contract/*.h`，应用仍是 Core（纯逻辑）+ Glue（UEFI）分层，宿主单测仍可跑。

非目标：不追求动画/主题切换/触摸手势；不在本轮做位图图标体系；不做 Secure Boot 签名；不把 GUI 塞进镜像（见裁定 2）。

---

## 2. 现状盘点（本轮已落盘 / 待补）

| 层 | 路径 | 状态 |
|---|---|---|
| 第三方镜像 | `third_party/lvgl/{fetch.sh,README.md}`、`docs/pins/S22-lvgl.md` | fetch/pin 就绪（tag v9.2.2 + tarball SHA256 实测值）；`src/` 不入库 |
| LVGL 构建 | `EasyEfiPkg/Library/LvglLib/{LvglLib.inf,module.dsc.inc}`、`scripts/gen-lvgl-sources.py` | INF 由脚本生成，[Sources] 311 个 .c 全列出，警告抑制与双工具链选项齐 |
| 移植层 | `EasyEfiPkg/Library/LvglPortLib/*` + `Include/Contract/LvglPort.h` | 齐（显示/节拍/内存/生命周期/事件泵 + INF） |
| 输入层 | `EasyEfiPkg/Library/LvglInputLib/*` + `Include/Contract/LvglInput.h` | 齐（鼠标双路径 + 键盘 + 光标 + INF） |
| 中文字体 | `tools/font/*`、`docs/font-cjk-budget.md`、`Library/LvglFontCjkLib/` | **实现已补齐（未编译）**：`CjkFont.c` 1576 行，契约 10 个入口全实现且签名与 `LvglFont.h` 对齐；INF 的 `[Sources]` 已收敛为真实存在的 `CjkFont.c + BakedFonts.h`（原先列出的 `FontLoad.c/FontBind.c/BakedFonts.c` 三个不存在文件已消除）。烘焙层用 `__has_include` 探测产物，**缺产物时整层编译为空**，所以生成的 `LvglFontCjkBaked.h` 刻意不入 INF。`docs/font-cjk-budget.md` 已按 9 处引用锚点（§2.1/2.2/2.3/4/4.2/5/5.3/6/7）写就，其中 1118 种子字用 §2.1 的 perl 命令**复现且逐字节相同**。**仍未解决**：`lv_font_conv` 是 Node 程序、服务器与本机都无 node → 烘焙产物不存在，① 层当前必然缺席（输入字体已锁定：`third_party/fonts/fetch.sh` 实测拉取校验 `NotoSansCJKsc-Regular.otf` 16,437,364 B / `OTTO`，字体本体 gitignore 不入库、`OFL.txt` 入库）。遗留 `LvFsDriver.c`/`FontBindInternal.h` 保留备查、不编译。 |
| GUI 契约+核心 | `Include/Contract/GuiView.h`、`Library/GuiCoreLib/{GuiView.c,host.mk,tests}` | 齐（纯几何命中/滚动/分页，可宿主单测）：`GuiView.c` 1656 行、括号配平、契约 **48 个入口逐个核到定义行**（无缺定义、无未声明导出）。`tests/test_guiview.c` 44,956 B / 14 个用例（`t22_1`…`t22_14`），`host.mk` 带 `-fsanitize=address,undefined`。**本机无 cc/make，一个都没跑过。** S5 临终记录的三个真实缺陷**已修**并各自留了带推理的注释：① `" · "`（U+00B7）分隔符改 `" \| "`（`GuiView.c:475`，双重理由：宿主 `U16()` 逐字节强转会把 UTF-8 两字节变两个乱码码点，且 `·` 在 montserrat_16/simsun_16_cjk 都不保证有字形 → 行宽与核心算出的长度分叉）；② `PathNormalize` 缺前导 `/`（`:957`，新增 `PathNeedsLead`，FM/RelPath 一律按绝对路径锚定）；③ 根目录 `Join` 出 `//`（`:902`，先吃掉 Name 的前导分隔符，全分隔符时保留一个 `/`）。 |
| Demo 应用 | `EasyEfiPkg/Application/GuiDemo/` | 齐（未编译）：`GuiDemoCore.c` 1211 行（纯逻辑四页 + Ops 函数表）、`GuiLvgl.c` 1056 行（渲染层）、`UefiMain.c` 593 行、`GuiDemo.inf` + `module.dsc.inc` + `README.md`；INF 的 5 个 `[Sources]` 与盘上一一对应，FILE_GUID 全仓唯一，三个 `.c` 括号配平。**字体解耦是本轮的一个新决定**：默认只用 LVGL 自带 `lv_font_simsun_16_cjk`（正文+标题都走它，否则标题中文变豆腐块），要接 `LvglFontCjkLib` 需在 INF 追加一条 `LibraryClass` + `-DGUI_DEMO_WITH_CJK_FONT`（`GuiLvgl.c:42/224`），且刻意**不用 `__has_include` 探测**——理由记在 `GuiLvgl.c:23`：库存在与否不该悄悄改变行为。已核 `lv_conf.h`：`LV_FONT_SIMSUN_16_CJK/MONTSERRAT_16|24|32/UNSCII_16` 全为 1，默认路径可链接。 |
| 测试基建 | `scripts/{qemu-run.sh,qemu-mouse.py,qemu-gui-smoke.sh,qemu-itest.py}`、`tests/expect/gui-*.txt`、`docs/gui-verification.md` | 齐（QMP 鼠标注入 + 像素断言），未运行 |
| 风格选型 | `docs/ui-mockups.html` | 交互原型，供用户选型 |
| 平台接线 | `EasyEfiPkg/EasyEfiPkg.dsc` 的 `!include` | **已接满 6 条**（GuiCoreLib / LvglLib / LvglPortLib / LvglInputLib / LvglFontCjkLib / **GuiDemo**，锚在 `!include boot/ShellRunner/module.dsc.inc` 之后）。回滚杠杆 = 注释掉这 6 行（注释里已写明行数，以免日后数错）。`LvglLib/module.dsc.inc` 里额外显式映射了 `CompilerIntrinsicsLib`（MdeLibs 只挂 NULL 形式，按名字消费必须自己映射）。**注意接 DSC ≠ 进镜像**：`scripts/integrate.sh` 与 `boot/startup.nsh` 本轮按用户裁决未动，所以完整构建会产出 `GuiDemo.efi` 但不会自动进 integrated 镜像、也不会改默认启动项。另已核实：本仓 `.dsc`/`module.dsc.inc` 的中文注释在 S20/S21 的服务器实建中一直存在且解析正常（ASCII-only 约束只针对 `.inf`）。 |

---

## 3. 决策表

| # | 议题 | 结论 | 依据 | 代价 | 可逆性 |
|---|---|---|---|---|---|
| D1 | LVGL 版本 | 锁 **v9.2.2**（commit `7f07a129`，tarball SHA256 `8a5e3022…`，MIT） | 上游最新 v9.6.0 把公共头重构到 `include/lvgl/`，旧 `src/` 头只剩 deprecated shim，移植层 include 路径要全部重写 | 少两个版本的特性与修复 | 高：升级只需重跑 `gen-lvgl-sources.py` + 改 include 根 |
| D2 | 源列表进 EDK2 | 生成式 INF（脚本扫 `third_party/lvgl/src` 写 `[Sources]`），镜像本身不入库 | EDK2 INF 不支持目录通配；LVGL 有 311 个 .c | 上游改动需重跑脚本；`--check` 模式防漂移 | 高 |
| D3 | 渲染路径 | `LV_DISPLAY_RENDER_MODE_DIRECT` + 单块整屏后备缓冲；分配失败**运行时**自动降级 `PARTIAL`（1/10 屏双缓冲） | `BLT_PIXEL` 与 `XRGB8888` 逐字节同序 → 零转换 Blt；DIRECT 只重绘脏区、只 Blt 脏区 | 4K 整屏缓冲 = 3840×2160×4 = 33,177,600 B ≈ 31.6 MiB（见 R5） | 高（`-DLVGL_PORT_RENDER_PARTIAL=1` 或未来 PCD） |
| D4 | tick 源 | X64 读 TSC、AARCH64 读 `CNTPCT_EL0`，用 `gBS->Stall(100000)` 标定一次 | MdePkg `TimerLib` 三个实例在 UEFI 应用环境分别 ASSERT / 恒 0 / 4.7s 回绕 | 多一段标定代码 | 低（是地基） |
| D5 | 内存后端 | `LV_USE_STDLIB_MALLOC = LV_STDLIB_CUSTOM`，钩子基于 `AllocatePool/FreePool` + 8 字节块头模拟 realloc；初始化即 `lv_mem_test()` 自检 | UEFI 池没有 realloc；内置 tlsf 要预留整块静态池 | 每块 8B 开销；碎片由固件池承担 | 中 |
| D6 | string/sprintf 后端 | 用 LVGL **BUILTIN**（不实现 `lv_memcpy_core` 等） | 9.2.2 的 CUSTOM string 要求我们自己提供 `lv_memcpy/lv_memset/…` 全套（无 `_core` 变体），收益为零 | 代码体积 +几十 KB | 高 |
| D7 | 事件泵 | 1ms `EVT_TIMER` + `WaitForEvent`（**承重墙**） | 固件输入驱动靠 `TPL_NOTIFY` 通知填队列；纯 `Stall` 轮询完全收不到按键/指针 | Poll 只能在 `TPL_APPLICATION` 跑 | 不可逆（设计基础） |
| D8 | 鼠标 | 优先 `AbsolutePointer`，回退 `SimplePointer`；按"句柄是否带 DevicePath"过滤 ConSplitter 虚拟实例 | 已核实 ConSplitter 会给出假的 Absolute 实例；`GetState` 无变化返回 `EFI_NOT_READY` 需缓存按钮态 | 代码两套路径 | 中 |
| D9 | 键盘 | `SimpleTextInputEx` 优先（唯一 Ctrl/Shift 来源），回退 `SimpleTextInput`；每次 PRESSED 后合成 RELEASED | LVGL keypad indev 只在上升沿派发 | 略多状态 | 中 |
| D10 | 中文 | 默认**烘焙位图**（16 + 24 两档，字表 = 1118 种子汉字 + 252 标点/符号 = 1370 码位），P3/ESP 上的 TTF 作为增强层（`LV_USE_TINY_TTF` + `lv_tiny_ttf_create_data_ex` 从内存建字体），最差退回 LVGL 自带 `simsun_16_cjk`（1435 字形，其中 U+4E00..9FFF 只有 1118）并显式提示降级 | 固件环境里 FreeType 太重；烘焙零运行时依赖、启动即可用；字表**可复现**（`font-cjk-budget.md` §2.1 的 perl 命令逐字节重现入库字表） | 体积（实测公式校验，非产物实测）：16px ≈ 187 KiB、24px ≈ 401 KiB、两档 ≈ **0.58 MiB**；烘焙输入字体已锁定 `NotoSansCJKsc-Regular.otf`（15.67 MiB，SHA256 `2c76254f…`），外置上限因此从 16 MiB 上调到 **32 MiB**。**烘焙本身仍被 node 缺失阻塞**（`lv_font_conv`），当前 ① 层必然缺席 | 高 |
| D11 | 断行 | 不指望上游：中文按**短标签 + 手动换行点**设计，长段落不进首版 UI | v9.2.2 的断行按空格分词，CJK 连续串会溢出/难看 | UI 文案要克制 | 中 |
| D12 | DPI/缩放 | LVGL 无自动缩放 → 移植层按 GOP 分辨率选**离散缩放档**（1x / 1.5x / 2x），字号与间距同倍放大；布局常量集中在 `GuiView.h`（`GUI_HIT_MIN_HEIGHT=44` 等） | 同一像素设计在 4K 上不放大就是"小" | 需要一次全量重排（LVGL 无 rem 概念） | 中 |
| D13 | 视觉取向 | 简单优先：高对比、≥44px 命中区、无图标依赖、无阴影、不用玻璃拟态（**LVGL v9.2 没有背景模糊**，只能半透明纯色） | 用户原话"简单、简洁，以易用性为最大优先"；先例与上游能力核实 | 观感朴素 | 高（后续可加皮肤） |
| D14 | QEMU 输入 | `-device usb-mouse`（**不能用 usb-tablet**，OVMF 无 tablet 驱动）；键盘仍需 `-device usb-kbd` | AGENTS.md S21 实证 + 本轮注释修正 | 相对鼠标 → 注入要累计位移 | 低 |
| D15 | GUI 与 TUI 关系 | **GUI 默认入口，TUI 保留可回退**（裁定 1） | 实机固件差异大，无图形能力/无鼠标时必须有出路 | 需一条"回退到文本"的稳定路径 | 中 |
| D16 | 构建接线 | 各模块自带 `module.dsc.inc`，由主 agent 在 `EasyEfiPkg.dsc` 统一 `!include`（leader 独占文件） | 仓库既有范式（S11 起） | 接线是一次集中改动 | 高 |

---

## 4. 架构分层

```
 应用（UEFI_APPLICATION）
   GuiDemo.efi  ──┐                         ← 已落地（未编译）
   Launcher.efi ──┤  Core(纯逻辑, 宿主可测) + Glue(UEFI)
                   │
        ┌──────────┴───────────┐
        │  Contract/GuiView.h  │  视图模型 + 纯几何命中/滚动（无 LVGL 依赖）
        └──────────┬───────────┘
        GuiCoreLib（纯逻辑：菜单/文件/编辑/状态视图）
                   │  只 include Contract/*.h
   ────────────────┼────────────────────────────────  抽象边界（LVGL 类型到此为止）
        LvglInputLib        LvglFontCjkLib(待补)
        鼠标/键盘/光标            字体装配与降级链
                   │                │
        LvglPortLib  ← 契约 Contract/LvglPort.h
        GOP 显示 · 节拍 · 内存钩子 · 1ms 事件泵
                   │
              LvglLib  = third_party/lvgl(v9.2.2, 生成式 INF)
                   │
   固件：EFI_GRAPHICS_OUTPUT_PROTOCOL / *_SIMPLE_POINTER / ABSOLUTE_POINTER /
        SIMPLE_TEXT_INPUT(_EX) / BootServices 池与定时器
```

装配与拆除时序（两侧都不得违反，`Contract/LvglPort.h` 头注释已锁）：

```
LvglPortInit()      tick 标定 → lv_init() → lv_tick_set_cb() → lv_mem_test()
                    → GopDisplayInit() → 创建 1ms 事件泵
  └ LvglInputInit() 键盘/鼠标 indev（外设缺失只告警，非致命）
  └ [字体装配]      CjkFontInit()（待补：烘焙优先，P3 TTF 增强）
loop { LvglPortPoll(); 应用自己的事件判定 }
LvglInputDeinit()   先摘 indev（其读定时器挂在 display/LVGL 堆上）
LvglPortDeinit()    关泵 → 释放 display/缓冲 → lv_deinit() → 复位 ConOut
```

链接约束：任何链接 `LvglLib` 的模块都必须同时链接 `LvglPortLib`——`lv_malloc_core/lv_free_core/lv_realloc_core/lv_mem_init/…` 这些 `LV_STDLIB_CUSTOM` 符号由 `LvglPortLib/MemAlloc.c` 提供，缺链接就是 undefined symbol。另外任何 DSC 链 `LvglLib` 都要映射 `CompilerIntrinsicsLib`（编译器会合成 memcpy/memset 调用）。

契约头纪律：`Contract/LvglPort.h`、`Contract/LvglInput.h`、`Contract/GuiView.h` 一律**不 include lvgl.h**，LVGL 类型用 `VOID *` 挡在实现里（例如 `LvglMouseGetIndev()`、`LvglInputGetKbdGroup()`）。这样不链接 LVGL 的模块（纯逻辑库、宿主测试、工具）也能安全 include。

---

## 5. GUI 与现有 TUI 的关系（按裁定 1 落地）

- 首版入口：应用启动后**先尝试 GUI**。判定条件——`LvglPortInit()==EFI_SUCCESS && LvglPortDisplayReady()`。字体与鼠标缺失**不**构成退回 TUI 的理由（它们各自有库内降级：烘焙字体链、键盘可完全替代鼠标）。
- 回退触发：无 GOP / PixelBitMask 像素格式 / display 建立失败 / 内存不足（两级缓冲都分配失败）→ 走现有 TUI 路径（`TuiInit` 的可读优先模式选择保持不动）。
- 人工回退：GUI 里保留一条明确的"切回文本界面"操作（键位与条目位置在 `ui-mockups.html` 评审时一起定），避免实机鼠标失灵时用户被困。
- 状态保持：`LvglPortDeinit()` 会复位 ConOut 文本模式并清屏，回到 TUI 前必须调 `TuiInvalidate()`（S19 契约）再重绘，否则差分重绘会把画面当成已画过。
- Launcher 的关系：本轮先做独立 `GuiDemo.efi` 验证全链路；"GUI 作为默认入口"的真正落地是把 `GuiCore` 视图接到 Launcher 的菜单数据（`ConfigCoreLib`/`launcher.json`）并替换其渲染层——这属于 M4，且**不触碰镜像脚本**（裁定 2）。

---

## 6. 键盘优先：键位表、焦点模型与回退策略

本节对应的裁定已冻结进契约：`EasyEfiPkg/Include/Contract/GuiView.h` 的"键盘优先（S22 R6）"一节（原则与三条不变式 `GuiView.h:143-162`，输入归一化与动作位 `:164-228`，绑定表与审计 `:230-282`，焦点区 `:284-299`，打字直达 `:301-358`）。**本节以契约头为准**；`GuiView.c` 里三张键位表（`GuiViewKeysMenu/List/Editor`，extern 在 `GuiView.h:245-251`）与 `GuiViewTypeAhead*` 的定义已落地（Menu 19 行 / List 23 行 / Editor 21 行），本节下面的表格就是按这三张表的 `KeyText`/`DescZh` 逐行对齐写的。**但"表在盘上"不等于"行为成立"：截至本次同步，这些表既没编译过也没跑过宿主单测、没上实机，本节描述的每一项行为仍属"待宿主用例 + 待实机验证"，没有任何一条是跑出来的结论。**

### 6.1 原则与不变式

三条裁定（`GuiView.h:146-153`）：

1. **键盘优先**：每个页面都要有一套覆盖 移动 / 执行 / 返回 / 切焦点 / 直跳 / 帮助 的键位，只用键盘必须能把该页全部功能做完。
2. **指针只是 bonus**：`GuiViewHitTestList()` 一类的命中测试只是快捷入口（`GuiView.h:149-150`），任何动作都不得只有指针入口。
3. **列表必须打字直达**：行首恒显示十进制序号（`GuiViewRowNumber()`，`GuiView.h:379-381`，与 TUI `ListDraw` 的 `"12. "` 前缀同族），数字键累积成序号直跳，字母键做大小写无关的前缀查找并在同前缀内轮转。

可检验的表述（这是本节唯一能被机器执行的部分）：

- **存在命中区却无等价键位 = 契约违约。** 校验函数是 `GuiViewKeyAudit(Tbl, Count, &MissingMask)`（`GuiView.h:271-275`）：`MissingMask` 返回本页键位表没覆盖到的 `GUI_KA_REQUIRED_COMMON` 位，**非 0 即违约，宿主用例断言它为 0**。
- 每页必须覆盖的动作位由 `GUI_KA_REQUIRED_COMMON` 列出（`GuiView.h:224-228`）：`MOVE_UP`、`MOVE_DOWN`、`ACTIVATE`、`BACK`、`FOCUS_NEXT`、`TYPE_NUMBER`、`TYPE_LETTER`、`HELP`。
- 注意这个最小集**刻意不含** `PAGE_UP/DOWN`、`HOME/END`、`MOVE_LEFT/RIGHT`、`TYPE_BACKSPACE`/`TYPE_CLEAR`、`SORT_*`、`FILTER`、`RELOAD`、`VIEW_NEXT/PREV`、`CONFIRM_*`、`QUIT`——它们是规范表（§6.2）要求的，但不审计；页面专属键位与本文表格的一致性目前只能靠评审 + "把三张表 dump 出来比对"（见 §6.8 第 5 条）。
- `ACTIVATE` 的定义本身就是不变式的一部分："Enter：执行焦点对象（与'单击该行'同一条代码路径）"（`GuiView.h:190`）——键盘与指针必须汇流到同一个动作函数，不允许"鼠标点行走 A 代码、回车走 B 代码"。

### 6.2 逐页键位表

规范键位表如下。**表的唯一事实来源是 `GuiViewKeysMenu[]` / `GuiViewKeysList[]` / `GuiViewKeysEditor[]` 三张契约表**（按页取用 `GuiViewKeysForPage()`，页种类常量 `GUI_VIEW_PAGE_MENU/LIST/EDITOR` 在 `GuiView.h:280-282`）：屏幕底部键位条由 `GuiViewKeyBarBuild()` 渲染（`GuiView.h:302-303`，摆放高度 `GUI_KEY_BAR_H=48`，`:57`；菜单视图的缓冲字段 `GUI_MENU_VIEW.KeyBar`，`:445`），F1 帮助层由 `GuiViewKeyHelpBuild()` 渲染（`GuiView.h:305-307`，每行 `键名\t中文说明`）。**键位条、帮助层、本节表格三处同源，谁都不许自带字面量**；下表是同一批 `KeyText`/`DescZh` 字段的人类可读形式。

三页共同（`GuiViewKeysMenu` / `GuiViewKeysList` / `GuiViewKeysEditor` 都必须含这些行）：

| 页面 | 键 | 语义（动作位） | 说明 |
|---|---|---|---|
| 全部 | ↑ / ↓ | `GUI_KA_MOVE_UP` / `MOVE_DOWN` | 移动选中，跳过灰显行（`SkipDisabled`，`GuiView.h:481-485`） |
| 全部 | PgUp / PgDn | `GUI_KA_PAGE_UP` / `PAGE_DOWN` | 整页翻；契约写的是 `GuiViewPageBy()` 把选中同步到本页首/末行（`GuiView.h:140-141`），**口径未决**：实现是"选中跳一页 + 视口最小滚动"，见该文件文末补遗第 4 条与 D-23，别按字面实现 |
| 全部 | Home / End | `GUI_KA_HOME` / `END` | 首/末行；契约另接受 Ctrl+↑ / Ctrl+↓（`GuiView.h:191-192`） |
| 全部 | Enter | `GUI_KA_ACTIVATE` | 执行焦点对象，与"单击该行"同一条代码路径 |
| 全部 | Esc | `GUI_KA_BACK` | 逐级退化：关模态框 → 返回上级 → 退出（`GuiView.h:194`） |
| 全部 | Tab / Shift+Tab | `GUI_KA_FOCUS_NEXT` / `FOCUS_PREV` | 在启用的焦点区之间环绕切换（§6.3） |
| 全部 | 0-9 | `GUI_KA_TYPE_NUMBER` | 序号直跳，**多位可连打**；单按 `0` = 第 10 项（§6.4） |
| 全部 | a-z / A-Z | `GUI_KA_TYPE_LETTER` | 首字母前缀查找，同前缀连打轮转，大小写无关，跳过行号前缀（§6.4） |
| 全部 | Backspace | `GUI_KA_TYPE_BACKSPACE` | 缩短 type-ahead 缓冲；缓冲为空时才落回该页的页面语义（`GuiView.h:200`） |
| 全部 | Ctrl+U | `GUI_KA_TYPE_CLEAR` | 清空刚打的字符但**不退出**查找/过滤态；旧 `SimpleTextInput` 路径没有修饰键通道时，glue 把控制码 `0x15` 还原成 `u`+Ctrl，实在拿不到 Ctrl 就由 Esc 退化链第一级代劳（清缓冲再退） |
| 全部 | F1（或 `?`） | `GUI_KA_HELP` | 帮助层，内容即本表（`GuiViewKeyHelpBuild()`，键盘可达的自解释） |
| 全部 | Ctrl+Q | `GUI_KA_QUIT` | 显式退出；**裸 Q 不踩**，防在预览页误退（`GuiView.h:214`） |

启动菜单页（`GuiViewKeysMenu`，在共同键之上）：

| 页面 | 键 | 语义（动作位） | 说明 |
|---|---|---|---|
| 菜单 | F2 | `GUI_KA_RELOAD` | 重读 `launcher.json`（`GuiView.h:208`）；**不再用裸 `R`**，也刻意不占 `F5`——F3–F8/F10 整段留给 FM/Editor 既有 TUI 绑定 |
| 菜单 | Y / N | `GUI_KA_CONFIRM_YES` / `CONFIRM_NO` | 高危条目二次确认；`Zones = GUI_FZ_BIT(GUI_FZ_DIALOG)`，只在对话框区生效，因此不吃掉列表区的字母前缀查找——**这是全表唯一允许裸字母作命令的地方** |

磁盘 / 文件管理器页（`GuiViewKeysList`，卷列表与文件浏览器共用一张表，`GuiView.h:273`）：

| 页面 | 键 | 语义（动作位） | 说明 |
|---|---|---|---|
| FM | F9 | `GUI_KA_SORT_NEXT` | 循环排序键：名称 → 大小 → 时间 → 扩展名（顺序即 `GUI_FM_SORT` 枚举序，`GuiView.h:540-544`） |
| FM | Ctrl+F9 | `GUI_KA_SORT_REVERSE` | 翻转升/降序；**不再有裸 `R`**（`R` 与菜单页重读撞名），无 `TextInputEx` 修饰键通道时改按工具栏排序按钮 |
| FM | `/` | `GUI_KA_FILTER` | 输入过滤关键字（`GuiViewFmSetFilter()`，`GuiView.h:584`）；标点做命令键是安全的——`GUI_KEY_CLASS_LETTER_CH='a'` 的区间只覆盖字母，不含标点 |
| FM | F2 | `GUI_KA_RELOAD` | 重扫目录 |
| FM | ← / →（HEADER 区） | `GUI_KA_MOVE_LEFT` / `RIGHT` | 焦点在 HEADER 区时用于卷切换条 / 面包屑选择，Enter 跳转 |

文本预览页（`GuiViewKeysEditor`）：

| 页面 | 键 | 语义（动作位） | 说明 |
|---|---|---|---|
| 预览 | ↑ ↓ ← → | `MOVE_UP/DOWN/LEFT/RIGHT` | 移光标；← → 兼做水平滚动（`GUI_KA_MOVE_LEFT` 注释，`GuiView.h:187`；水平滚动起点 `ColStart`，`:608`） |
| 预览 | 0-9 | `GUI_KA_TYPE_NUMBER` | 跳第 N 行（序号即行号，§6.4 数字模式） |
| 预览 | a-z | `GUI_KA_TYPE_LETTER` | 跳到以此字母开头的行 |
| 预览 | `/` | `GUI_KA_FILTER` | 查找（复用"打开输入"这个动作位，`GuiView.h:207`；查找串与命中数见 `FindText`/`FindCount`，`:613-614`） |
| 预览 | F9 | `GUI_KA_VIEW_NEXT` | 下一个命中（`GUI_KA_VIEW_NEXT` 的注释同时覆盖"同屏多视图切换"，`GuiView.h:212`） |
| 预览 | Ctrl+F9 | `GUI_KA_VIEW_PREV` | 上一个命中 |
| 预览 | Enter | `GUI_KA_ACTIVATE` | 执行源文件（`.efi`/`.nsh`），**必须走 Y/N 二次确认** |

命令键与 type-to-jump 抢同一批键位，这是本节最需要说清的代价，也是最终分配的根据。`GuiViewKeyLookup()` 做两遍匹配（`GuiView.h:287-289` 的"同键多义时表序即优先级"降级为防御性冗余）：**第一遍只比精确绑定行，第二遍才比 `0-9` / `a-z` 两个区间行**。落地后的硬性分配只有三类命令键：

1. **F1 / F2 / F9**——F1 帮助、F2 重读或重扫、F9 循环前进（FM 换排序键 / 预览换下一个命中）；
2. **Ctrl+Q / Ctrl+F9 / Ctrl+U**——退出、循环后退、清空输入；
3. **标点 `/` 与 `?`**——过滤/查找、帮助别名。标点是白拿的：字母区间行只覆盖 `a-z`/`A-Z`，标点天然落在 type-to-jump 之外。

**裸 a-z/0-9 一律留给直跳，页面命令不再占任何裸字母**（早期草案的 `R`/`S`/`F`/`N` 分配已废）。唯一例外是 `Y`/`N`，且只在 `GUI_FZ_DIALOG` 区生效，所以列表区的字母前缀查找不受影响。另一条冻结：**F3–F8、F10 整段留给 FM/Editor 已有的 TUI 绑定**（FM `F3` hex / `F4` edit / `F5` copy / `F6` ren / `F7` new / `F8` del / `F10` quit；Editor `F2` Save / `F3` Find / `F4` Prev / `F5` SaveAs / `F6` Goto / `F7` Undo / `F10` Quit），GUI 侧不与之抢义；`F2` 在 Editor 是"保存"、在 GUI 预览页是"重扫"，属不同页面的不同表，允许——但**同一张表内绝不允许同一键位两种含义**。剩下的收益是：既然不抢字母，每页都不存在"不能用作首字母"的字母，F1 帮助层（同源渲染）自然完整。

### 6.3 焦点模型

焦点区是"无指针时的唯一导航手段"（`GuiView.h:218-225`），同一时刻只有一个区接收按键：

| 焦点区 | 内容 | 键盘语义 |
|---|---|---|
| `GUI_FZ_LIST` | 主列表 / 编辑正文 | 页面默认焦点；↑↓ PgUp PgDn Home End Enter 0-9 a-z |
| `GUI_FZ_HEADER` | 面包屑 / 卷切换条 | ← → 选择、Enter 跳转（面包屑文案由 `GuiViewBreadcrumb()` 给，`GuiView.h:505-506`） |
| `GUI_FZ_TOOLBAR` | 排序、过滤、上一级等按钮 | ← → 选按钮、Enter 触发（按钮动作与键位表里的动作位一一对应） |
| `GUI_FZ_DIALOG` | 模态对话框（Y/N 确认、帮助层） | "存在即抢占，Tab 出不去"（`GuiView.h:223`） |

状态机与规则：

- `GUI_FOCUS_STATE{Present, Current, Modal}`（`GuiView.h:310-315`）。`Present` 是本页实际存在的区（`GUI_FZ_BASE_MASK` = LIST|HEADER|TOOLBAR，定义在 `:220-222` 与 `:229`），且恒含 `GUI_FZ_BIT(GUI_FZ_LIST)`（`:311`）——**没有主列表的页面不成立**。`GuiViewFocusInit()` 丢弃非法位并把 `Current` 落在第一个存在的区（通常是 LIST，`:316-318`）。
- **Tab 环绕**：`GuiViewFocusMove(F, ±1)` 在 `Present` 内前进/后退并环绕（`:319-320`）；Shift+Tab 传 `Dir=-1`。
- **模态抢占**：`GuiViewFocusEnterModal()` / `GuiViewFocusExitModal()` 进出（Y/N 确认框、F1 帮助层），Enter 时记住原区、Exit 时还原，键盘与指针共用同一套进出（`:321-323`）；模态期间 `GuiViewFocusMove()` 不动（Tab 出不去），`GuiViewFocusIsModal()` 为真时 Esc 优先关闭模态框而不是退页（`GUI_KA_BACK` 的"逐级退化"，`:194`）。
- LVGL 侧的对齐（v9.2.2 实测源码，非文档摘录）：键盘是 `LV_INDEV_TYPE_KEYPAD` indev，必须绑 group 才派发按键（`Library/LvglInputLib/InputKeyboard.c:379-383`，group 由 `LvglInputGetKbdGroup()` 暴露，`Include/Contract/LvglInput.h:147`）；LVGL 的 `LV_KEY_NEXT` 就是 `'\t'`（`third_party/lvgl/src/core/lv_group.h:34`），本仓把 Tab / Shift+Tab 映射为 `LV_KEY_NEXT` / `LV_KEY_PREV`（`InputKeyboard.c:142-143`）；`lv_group_create()` 的 `wrap` 默认为 1（`lv_group.c:68`，可 `lv_group_set_wrap()` 关，`:336`），`lv_group_focus_next/prev()`（`:256`/`:267`）经 `focus_next_core()` 环绕并跳过 `LV_STATE_DISABLED` 与隐藏对象（`:471`、`:481`）——**与契约的 Tab 环绕、灰显跳过语义天然一致**，不需要额外补偿。
- **对齐方式必须二选一，不能两边各转各的**：(a) 每个焦点区只放一个"代表对象"进 group，LVGL 的 next/prev 即区切换；(b) 表格把 Tab 解析成 `GUI_KA_FOCUS_NEXT` 后由 core 用 `GuiViewFocusMove()` 决定落点，再 `lv_group_focus_obj()` 摆位。若既让 LVGL 自己转 group、又让 core 转焦点区，一次 Tab 会跳两格。这是首版最容易踩的坑，评审时按 §6.8 第 2 条查。
- **坑 1（必须过滤指针类型）**：LVGL 在键盘 ENTER 落下时会**模拟一次** `LV_EVENT_PRESSED`（`third_party/lvgl/src/indev/lv_indev.c:777-783`），抬起时再补 `LV_EVENT_RELEASED` / `LV_EVENT_SHORT_CLICKED` / `LV_EVENT_CLICKED`（`:850-858`）；ESC 同理会派发 `LV_EVENT_CANCEL`（`:791`）。因此挂在 `LV_EVENT_CLICKED` 上的"点行"回调若不做类型过滤，**回车 = 执行两遍**。正确做法是指针回调开头按 `lv_indev_get_type() == LV_INDEV_TYPE_POINTER` 收口（`lv_indev_get_type()` 在 `lv_indev.c:328`，类型枚举 `lv_indev.h:32-35`）；GuiDemo 侧的落点在 `Application/GuiDemo/GuiLvgl.c:438`（`OnPanelPressed` 内；该流正在并行改，行号会漂，判定式不变）。
- **坑 2（修饰键不是白来的）**：Ctrl/Shift 只在 `EFI_SIMPLE_TEXT_INPUT_EX` 路径可得，兜底的 `SimpleTextInput` 路径恒 0（`Include/Contract/LvglInput.h:70-73`；`InputKeyboard.c:101-102` 记录 Shift+Tab 因此退化为 Tab）。所以：`Ctrl+Q`、`Shift+Tab`、`Ctrl+F9`、`Ctrl+U`、`Ctrl+↑/↓` **都必须有裸键退路**（`Esc` 逐级退化——第一级先清 type-ahead 缓冲再退页、Tab 单向环绕、F9 本身是循环的所以连按即等价于反向、Home/End 代替 Ctrl+↑↓、工具栏按钮代替 Ctrl+Q/Ctrl+F9）。另一条兜底通道：旧路径的 `Ctrl+字母` 会以控制码 `0x01..0x1A` 到达。**这条通道由输入层折算，不靠 glue 逐值特判**——`InputKeyboard.c` 的 `MapUefiKey` 把控制码映到 `Contract/LvglInput.h` 的 `LVGL_KEY_CTRL` 私有码位（`0x00FF0021..0x00FF003A`），glue 用 `LVGL_KEY_IS_CTRL()` + `LVGL_KEY_CTRL_LETTER()` 还原成 `小写字母 + GUI_MOD_CTRL`。**为什么必须折**：`0x11/0x12/0x13/0x14` 恰是 `LV_KEY_UP/DOWN/RIGHT/LEFT`，`0x02/0x03/0x0B` 恰是 `LV_KEY_HOME/END/PREV`，原样透传的后果不是"组合键没反应"而是"组合键执行了另一个动作"——`Ctrl+Q`（契约里的 `GUI_KA_QUIT`）会变成"上移"。`0x08/0x09/0x0A/0x0D`（BS/Tab/LF/CR）保留原值优先，不进本区间。键位表落地时若发现某动作只有组合键入口，按违约处理。

### 6.4 type-to-jump 算法（打字直达）

缓冲结构 `GUI_TYPEAHEAD`（`GuiView.h:331-339`）：`Buf[9]`（上限 `GUI_TYPEAHEAD_MAX_CHARS=8`，`:328`）、`Numeric`（首字符定模式）、`CycleFrom`（前缀轮转游标）、`LastRow`、`LastMs`、`Active`。三个入口配合使用：先 `GuiViewTypeAheadExpired(T, NowMs, TimeoutMs)` 判静默（`:344-345`），再 `GuiViewTypeAheadFeed(T, In, TimeoutMs, &Consumed)` 喂键（`:347-355`），最后 `GuiViewTypeAheadLocate(T, Labels, Count, Enabled, From, &Row, &Hits)` 求落点（`:357-372`）。`Consumed=TRUE` 表示该键被缓冲吸收，glue 不得再当页面键处理一遍。

数字模式：

- **1-based**：`'1'` → 第 0 行；单按 `'0'` → 第 10 行（`GuiView.h:359-360`）。
- 与 TUI 的一致性（逐个核到代码）：`Library/TuiWidgetLib/TuiWidget.c:195-205` 的 `ListHandleKey` `CMD_CHAR` 分支——`:196-197` 把 `'1'`-`'9'` 折成 `Target = Ch - '1'`（即 1-based），`:198-199` 把 `'0'` 折成 `Target = 9`（第 10 项）。GUI 沿用同一条编号约定，用户在两个界面看到同样的 `"12. "` 前缀、按同样的键到同样的行。
- **多位累积**是 GUI 新增：连打 `"1" "2"` 解成第 12 行，TUI 做不到（`TuiWidget.c:195-205` 每次只吃一个字符，非数字键直接 `EFI_NOT_READY`；Launcher 自己那份甚至只吃 `'1'`-`'9'`、**连 `'0'` 都没有**，见 `Application/Launcher/LauncherCore.c:641-647`）。
- **越界处理两处不同，必须按契约**：GUI 钳到最后一行（`GuiView.h:360`"越界钳到最后一行"）；TUI 是越界或命中灰显就**保持原选中**（`TuiWidget.c:203`）。本节按契约描述，并在 §6.5 差异③里标明，避免降级时"按 99 结果没反应 vs 跳到底"的行为落差。
- 灰显行由 `Locate` 的 `Enabled` 数组跳过（全被禁用 → `EFI_NOT_FOUND`，`GuiView.h:364`）。

字母模式：

- 大小写无关前缀匹配（绑定表的 `Ch` 就声明"字母按大小写无关匹配"，`GuiView.h:262`）；`-`、`_`、`.` 也计入字母集（`GUI_KA_TYPE_LETTER` 注释，`:198`）。
- 落点规则：优先 `From` 之后的第一个命中，**没有则环绕**；同前缀多命中时每次喂键向后轮转（`CycleFrom` 字段 `:335`，规则见 `:361-362`）；`From = GUI_TYPEAHEAD_NONE` 从首行起（`:362`、哨兵 `:369`）。
- **无命中不改选中**：返回 `EFI_NOT_FOUND` 且 `*Row` 不写（`:367`）。
- **行号前缀不参与匹配**：`"12. EFI"` 按 `"EFI"` 比，剥前缀用 `GuiViewLabelSkipNumber()`（`:383-384`，规则见 `:363`）。
- `Hits` 出参给当前前缀的命中总数（1 = 唯一命中），UI 可据此提示"还有 3 个同前缀"（`:365`）。

超时静默：

- 默认 `GUI_TYPEAHEAD_TIMEOUT_MS = 1200`（`GuiView.h:329`）；`GuiViewTypeAheadExpired()` 过期时**内部自行清空**并返回 TRUE，调用方因此总是"先判过期、再喂键"。
- 时间戳由调用方喂入，使整条判定仍是纯函数、宿主单测不需要真实时钟（`GuiView.h:160-161`）。**注意**：真实导出是 `LvglTickGetMs()`（`Include/Contract/LvglPort.h:100`，实现 `Library/LvglPortLib/TickTimer.c:129`），glue 取毫秒请用它；早期草案注释里的 `LvglPortTickMs()` 是本仓从未存在过的假名字，已在契约头改正。
- 阈值**不吃 PCD**（`GuiView.h:329` 与该文件 `:162-164` 同口径：纯逻辑层用编译期宏，要改就改宏重编，勿为它动 DEC）；`EasyEfiPkg/EasyEfiPkg.dec:11-15` 现有 4 条 PCD 里也**没有** GUI 超时项（`PcdEditorMaxFileSize`/`PcdPreviewMaxBytes`/`PcdUndoDepth`/`PcdSkipTimeoutDefault` 全部服务 TUI 时代）→ 真要外部可调得新增一条并在 INF 开 `[PcdsFixedAtBuild]`，本轮按裁定不做（另见 `docs/architecture.md` R10 与 D-5）。
- 缓冲满（8 位）后继续打不再追加但仍算 `Consumed`（`GuiView.h:328`、`:352`），避免"打错字把页面键吞了"变成"打错字触发别的动作"。

可见性前提（不可省）：

- 行首必须渲染 `GuiViewRowNumber(Row, Total, Out, Cap)` 的 `"12. "` 序号——宽度按 `Total` 的十进制位数右对齐补空格，与 TUI `ListDraw` 同族（`GuiView.h:381`；TUI 侧对应 `TuiWidget.c:223`（位数）、`:224`（`PrefixLen = Digits + 2`）、`:238-245`（右对齐 + `". "`））。契约写得很直白：**没有序号，数字键就是隐藏功能**（`GuiView.h:379`）。
- 用户自己打了什么要回显：`GuiViewTypeAheadEcho()` 输出 `"12"` / `"ef"`（`GuiView.h:348-349`），空缓冲输出空串；回显建议贴状态栏，别遮行内容。
- `GuiViewTypeAheadReset()`（`:316`）+ 动作位 `GUI_KA_TYPE_CLEAR`（"清空缓冲但不退出输入态的一次后悔药"，`:197`）负责打错重来。**键已定：`Ctrl+U`**（三张键位表都给了它，`GuiView.c` 的 Menu/List/Editor 表内与 `/`、`?` 同族；旧路径下由 `LVGL_KEY_CTRL` 折算保证可达，见 §6.3 坑 2）。裸 `u` 不能用作该动作——它会与 type-to-jump 的字母直达撞车，这也是选 `Ctrl+U` 而不是选某个字母的原因。

### 6.5 GUI ↔ Launcher(TUI) 键位映射

TUI 侧的键位事实来源（逐个核到代码，非推测）：扫描码 `Include/Contract/TuiInput.h:12-74`；抽象命令 `Include/Contract/TuiTheme.h:48-54`（`CMD_UP/DOWN/LEFT/RIGHT/PGUP/PGDN/HOME/END/ENTER/ESC/BACKSPACE/DELETE/TAB/F1..F10/CHAR`），映射实现 `Library/TuiInputLib/TuiInput.c:63-78`；列表控件 `Library/TuiWidgetLib/TuiWidget.c:163-211`；三个应用的自派发 `Application/Launcher/LauncherCore.c:627-768`、`Application/FileManager/FmCore.c:633-785`、`Application/Editor/EditorCore.c:370-459`。

| 功能 | TUI 键（核实位置） | GUI 键（§6.2） | 是否同一语义 |
|---|---|---|---|
| 上/下 | ↑↓（`TuiWidget.c:172-179`；菜单 `LauncherCore.c:632-633`） | ↑↓ | 是（端点行为不同，差异①） |
| 整页 | PgUp/PgDn（`TuiWidget.c:180-188`；`LauncherCore.c:634-635`） | PgUp/PgDn | 基本同（页内落点不同，差异②） |
| 首/末 | Home/End（`TuiWidget.c:189-194`；`LauncherCore.c:636-637`；FM `FmCore.c:640-641`） | Home/End（+ Ctrl+↑↓） | 是 |
| 执行选中 | Enter（`LauncherCore.c:638`；FM 进目录/执行 `FmCore.c:642-654`） | Enter | 是 |
| 返回/退出 | Esc：菜单页 = 直接退到 Shell（`LauncherCore.c:639`）；FM = 退上级/清过滤（`FmCore.c:656-675`） | Esc 逐级退化（模态 → 上级 → 退出） | 近似（差异④） |
| 数字直选 | 列表控件 `'1'`-`'9'` + `'0'`=第 10 项（`TuiWidget.c:196-199`）；菜单页只有 `'1'`-`'9'`（`LauncherCore.c:641-647`） | `0`-`9` 单键 + **多位连打** + 钳末行 | 编号约定同，能力是超集（差异③⑤） |
| 首字母直达 | 无（非数字键不消费，`TuiWidget.c:201`）；FM 是"键入即过滤"（`FmCore.c:715-725`，`/` 显式进入 `:707-714`） | a-z 前缀查找 + 同前缀轮转 | 否，**GUI 新增**（差异⑥） |
| 切焦点区 | 无此概念（`CMD_TAB` 存在但列表/菜单不用；Editor 查找态 TAB = 大小写切换，`EditorCore.c:759`） | Tab / Shift+Tab | 否，**GUI 新增** |
| 帮助 | 菜单页 `?` 进帮助（`LauncherCore.c:656-659`，帮助页键位条 `:995`）；**TUI 没有 F1** | F1 或 `?` | 兼容（`?` 沿用；F1 是**新增**） |
| 退出程序 | 菜单 `s`/`S`/`q`/`Q` = 退到 Shell（`LauncherCore.c:648-651`）；FM `F10`（`FmCore.c:779-781`）；Editor `F10`/Esc（`EditorCore.c:452-459`） | `Ctrl+Q` + Esc 退化 + 工具条退出项 | 近似（差异④：TUI 裸 q 即退，GUI 刻意不踩裸 q） |
| 高危二次确认 | Y/N，Enter = 默认项，ESC = 取消（`TuiWidget.c:303-322`；`LauncherCore.c:666-675`，键位条 `:903`） | Y/N（DIALOG 区）+ Enter/Esc | 是（刻意保持一致，学一次两边通用） |
| 菜单重读配置 | 菜单 `R`（`LauncherCore.c:652-655`） | 菜单 `F2` | 等价，键不同（GUI 不占裸字母） |
| FM 卷切换 | FM `v` 开卷列表（`FmCore.c:682-687`）；卷列表页 `R` 重扫（`:614-626`） | HEADER 区 ← → + Enter；或 `GUI_KA_VIEW_NEXT`（下一个卷） | 等价但路径不同 |
| FM 预览/十六进制 | FM `F3` 切 hex（`FmCore.c:727-729`） | `GUI_KA_VIEW_NEXT`（预览 ↔ 原始） | 等价 |
| FM 调编辑器 | FM `F4`（`FmCore.c:730-749`） | FM 页选中文件 → 预览页 Enter | 等价（键盘可达，无需组合键） |
| FM 复制/改名/新建/删除 | FM `F5`/`F6`/`F7`/`F8`（`FmCore.c:750-778`） | 首版键位表未收录（写操作仍由 TUI FM 承担） | **不在首版 GUI 键位表内**，见差异⑦ |
| Editor 保存/另存/转跳/撤销 | `F2`/`F5`/`F6`/`F7`（`EditorCore.c:409-451`） | 首版预览页为只读 + Enter 执行源文件 | 同上 |
| Editor 查找 / 下一命中 / 上一命中 | `F3` / `F3`+Enter / `F4`（`EditorCore.c:419-427`） | `/` / `F9` / `Ctrl+F9` | 等价，键不同（差异⑦） |

TUI 各页底部键位条原文（评审时和 GUI 键位条逐条对照，别凭印象）：菜单 `"Up/Dn/1-9:Select Enter:Run S:Shell R:Reload ?:Help"`（`LauncherCore.c:862`）、确认 `"Y:Yes  N/ESC/Enter:Cancel (default N)"`（`:903`）、启动项 `"Up/Dn/1-9:Select Enter:Boot ESC:Back"`（`:933`）、FM `"F3:hex F4:edit F5:copy F6:ren F7:new F8:del V:vol S:search R:refresh F10:quit"`（`FmCore.c:994`）、Editor `"F2 Save F3 Find F4 Prev F5 SaveAs F6 Goto F7 Undo F10 Quit"`（`EditorCore.c:764`）。

语义差异清单（降级时用户会真实感到别扭的地方，逐条给了出法）：

1. **端点行为**：TUI 上下移动**钳制不环绕**（`TuiWidget.c:173`/`:177`；Launcher 的 `MoveSel` 同，`LauncherCore.c:321-323`）；GUI 菜单导航**环绕**（`GuiView.h:482`"末行 ↓ → 首行"）。出法：环绕只会让用户"到不了另一端"变成"绕回去"，是能力超集，不需要 TUI 侧改动，但 F1 帮助层要写明。
2. **整页落点**：TUI PgDn = `Selected + VisibleRows` 再扫非灰显（`TuiWidget.c:184-188`）；GUI `GuiViewPageBy()` = 选中同步到**本页首/末行**（`GuiView.h:140-141`）。连续翻页时两者会分叉（TUI 可能停在半页）。属可接受差异，翻页后位置由 `GuiViewScrollTo()` 保证可见。
3. **越界数字**：TUI 忽略（保持原选中，`TuiWidget.c:203`）；GUI 钳到末行（`GuiView.h:334`）。
4. **Esc 的退化层数**：TUI 菜单页 Esc 直接退到 Shell（`LauncherCore.c:639`，误按即走）；GUI Esc 是模态 → 上级 → 退出三段（`GuiView.h:191`）。GUI 更保守，不会因一次 Esc 丢会话。
5. **同键跨页不同义**：收敛后不再有"命令字母"，跨页歧义只落在 F 键上——`F2` 在菜单页 = 重读 `launcher.json`、在 FM 页 = 重扫目录；`F9` 在 FM 页 = 循环排序键、在预览页 = 下一个命中。这是"表驱动 + 每页一张表"的必然结果，靠键位条与帮助层同源消解，**不允许**在同一张表里给同一键位两种含义（评审时逐表扫一遍 `Scan`/`Ch`+`Mods` 有无重复即可）。另外 TUI 的 `s` 是搜索（`FmCore.c:688-694`），GUI 的过滤入口换成了 `/`，别再拿裸字母对号入座。
6. **type-to-jump vs type-to-filter**：FM 的 TUI 键入是收窄列表（`FmCore.c:715-725`），GUI 的 a-z 是移动选中（列表不变）。降级回 TUI 时"打字后行数会变"是唯一需要重学的一点。
7. **写操作键族不进首版 GUI 表**：TUI 的 F5/F6/F7/F8（复制/改名/新建/删除）与 Editor 的 F2/F5/F7（保存/另存/撤销）在 GUI 侧还没有动作位（`GUI_KEY_ACTION` 里没有 COPY/RENAME/DELETE/SAVE，`GuiView.h:183-216`）。首版 GUI 定位为**只读 + 执行**；若要把写操作搬上来，必须先扩契约动作位（走契约变更），不能在 glue 里私接。
8. **扫描码名字**：契约用 `SCAN_PGUP`/`SCAN_PGDN`（`TuiInput.h:36-40`），MdePkg 用 `SCAN_PAGE_UP`/`SCAN_PAGE_DOWN`，`InputKeyboard.c:122-123` 取的是后者；两条注释解释了让位方式（`TuiInput.c:11-15`）。值同为 0x09/0x0A，不影响用户，但写键位表时别拼错。

结论（本节的设计意图，不是实测结论）：导航与选择类键位（↑↓ / PgUp PgDn / Home End / Enter / Esc / 数字 / Y / N / `?`）在 GUI 与 TUI 之间**逐条对齐**，降级回文本界面不需要重学；差异集中在 GUI 的新增能力（Tab 切焦点区、多位数字连打、字母前缀轮转、F1 帮助层）与上面 8 条明确列出的边角。

### 6.6 指针 = bonus 的边界

指针**专属但非必需**的交互（这些可以只有指针入口，因为它们不是任何功能的唯一出口）：

| 指针交互 | 是否必需 | 没有鼠标时的等价键盘路径 |
|---|---|---|
| 拖拽滚动条 / 拖动分栏 | 否 | `PgUp`/`PgDn` 整页、`Home`/`End` 首末、↑↓ 逐行（`GuiViewScrollBy()`/`GuiViewPageBy()`，`GuiView.h:137-141`） |
| 鼠标悬停看提示 | 否 | F1 帮助层（同源键位表）+ 状态栏（`GuiViewStatusBuild()`，`GuiView.h:653-661`）+ 详情页一行 `GuiViewMenuDetailText()`（`:461-462`） |
| 双击执行 | 否 | `Enter` 一次即执行；契约规定 Enter 与单击同一条路径（`:190`） |
| 点行间隙"什么都不发生" | 否（防误触设计） | 无需等价：键盘侧 ↑↓ 本就只在行上移动；`GuiViewHitTestList()` 把行间隙判为未命中（余数 ≥ `RowHeight` 时故意不命中，`GuiView.h:122-132`，间隙常量 `GUI_ROW_GAP=8` `:53`） |
| 点面包屑跳到某层 | 是（该功能本身必需，指针只是入口之一） | `Tab` 到 `GUI_FZ_HEADER` → `←`/`→` 选段 → `Enter` 跳转（`GuiView.h:221`、`:319`） |
| 点工具条按钮（排序/过滤/上一级） | 同上 | `Tab` 到 `GUI_FZ_TOOLBAR` → `←`/`→` → `Enter`；或直接用页面上的命令键 `F9`/`Ctrl+F9`/`/`/`F2`——拿不到修饰键时，工具栏按钮就是 `Ctrl+F9` 的正牌退路 |
| 点灰显条目看原因 | 同上 | ↑↓ 停在灰显行时副标题就是灰显原因（`GUI_MENU_ROW.Sub`，`GuiView.h:434`）；灰显行在键位层同样"选中不变"（`GuiViewMenuSelect()` 返回 `EFI_ACCESS_DENIED`，`:476-477`） |
| 拖拽选择文本 / 框选 | 否（首版不做） | 动作位表里没有选择/剪贴语义（`GuiView.h:183-216`）→ **首版 GUI 是只读预览**，任何"只有拖拽才能完成"的动作都属违约（连动作位都不存在，`GuiViewKeyAudit()` 抓不到它，所以靠评审） |

判定一条交互是否越界的操作性标准：**该动作能不能只用"焦点区 + 键位表里的一个动作位"完成**。能 → 指针是加速；不能 → 要么补动作位（改契约），要么砍掉该功能。

关于 44px：`GUI_HIT_MIN_HEIGHT = 44`（`GuiView.h:51`，行高由字号档位算出 `GuiViewRowHeightForFont()` 16→48 / 24→56 / 32→64，`:106-111`）的意义**只是指针 bonus 的质量底线**（宁可少显示几行也不做小按钮），**不是可达性前提**——没有指针时同一目标必须由 ↑/↓ + Enter 到达，这一点写在契约的常量注释里（`GuiView.h:27-29`）。所以"行高不够"永远不能当作"键盘也能用所以没事"的挡箭牌，反之"有键盘路径"也不能拿来给 30px 的小按钮放行。

### 6.7 回退策略

两条降级路径都要有屏幕文案，且**都不允许把工具箱变成砖**（§1 目标 3）。

| 场景 | 判据 | 行为 | 文案来源 |
|---|---|---|---|
| GUI 起不来 | `LvglPortInit() != EFI_SUCCESS` 或 `LvglPortDisplayReady()` 为假（无 GOP / 像素格式不认 / display 建立失败 / 两级缓冲都分配失败）——判据同 §5 | 顺序拆 GUI（`LvglInputDeinit()` → `LvglPortDeinit()`，时序锁在 `Contract/LvglPort.h` 头注释）→ `TuiInvalidate()`（`Include/Contract/TuiScreen.h:22`，S19 契约；漏调会把差分重绘当成已画过）→ 原样回 TUI，模式选择仍是 S19 的可读优先 | `GuiViewDegradedText(Reason, Out, Cap)`（`GuiView.h:666-670`）："图形界面不可用，已回到文本界面（原因：\<Reason\>）"；TUI 侧复用同一句 |
| 键盘探测失败（`KeyboardAvailable = FALSE`） | `GUI_STATUS_SOURCE.KeyboardAvailable`（`GuiView.h:635`） | **不回退**：指针仍必须能走完全部功能（§6.2 的每条键位都有 `GuiViewHitTest*` 对应入口，且 `ACTIVATE` 与同一条代码路径共享，`:190`）。状态栏必须明说少了什么 | 契约的 `GuiViewStatusBuild()` 现在只把 `Degraded` 置真（实现 `Library/GuiCoreLib/GuiView.c:1614-1616`），**没有对应文案**，`GUI_STATUS_VIEW` 也只有 `MouseText` 没有 `KeyboardText`（`GuiView.h:642-651`）→ 需 GuiCoreLib 流补一条与"鼠标: 不可用（用 ↑ / ↓ / Enter）"（`GuiView.h:657`、`GuiView.c:1609`）对称的话，建议：`键盘: 不可用（请用鼠标点击）` |
| 无鼠标（`MouseAvailable = FALSE`） | `LvglMouseAvailable()`（`Contract/LvglInput.h:133`；GuiDemo 已在 `Application/GuiDemo/UefiMain.c:535` 喂给状态栏） | 不回退；LvglInputLib 本身会把方向键升级为焦点导航（契约声明 `Contract/LvglInput.h:50-51`），键位表覆盖全部动作 | 已有：`鼠标: 不可用（用 ↑ / ↓ / Enter）`（`GuiView.c:1609`） |
| 无修饰键（只有 `SimpleTextInput`） | `LvglKbdGetModifiers()` 恒 0（`Contract/LvglInput.h:72-74`） | 不回退；`Ctrl+Q`/`Shift+Tab`/`Ctrl+F9`/`Ctrl+U` 走 §6.3 坑 2 的裸键退路 | 待裁定（建议走 `GUI_STATUS_SOURCE.Extra` 借指针字段，由 `GuiViewStatusBuild()` 拼进 `Line`，`GuiView.h:658`、`:687`） |
| 中文显示降级 | `GUI_FONT_ASCII_ONLY`（`GuiView.h:644-652`） | 不回退；键位条与帮助层刻意用 ASCII 键名 + 中文说明，中文丢失时**键名仍可读**，这是"帮助层同源"在降级下的附带收益 | 已有：`字体: 仅 ASCII（中文无法显示）`（`GuiView.c:2490`） |

`GuiDemo/UefiMain.c:536` 现在把 `Init.KeyboardAvailable` 写死 `TRUE`——键盘探测本身由 LvglInputLib 的 init 决策点决定（`Contract/LvglInput.h:46-51`：外设缺失只告警、仍返回 `EFI_SUCCESS`），所以 GUI 侧要真正知道键盘在不在，得由输入层补一个查询接口。**该接口在当前契约里没有**（`LvglInput.h` 只有 `LvglMouseAvailable()`），属需提的契约变更，不要凭 `Init.KeyboardAvailable = TRUE` 就认为降级文案已生效。

人工回退入口（§5 第三条的落地口径）：GUI 里必须有一条"切回文本界面"的可键达条目——位置在 `GUI_FZ_TOOLBAR`（Tab 可达），触发 `LvglInputDeinit()`/`LvglPortDeinit()` 后把控制权交回 Launcher 的 TUI 主循环。键位与条目文案随 `ui-mockups.html` 评审定，但**必须满足"只键盘可达"**（不允许做成只有鼠标能点的角落按钮），且需要与镜像/默认入口的裁定（裁定 2）一起验收。

### 6.8 新增功能的硬性检查清单

给后续开发与评审；每条都指向可核对的对象，别凭感觉勾。

1. **先动契约，再动界面**：新动作必须在 `GUI_KEY_ACTION` 里有动作位（`GuiView.h:183-216`），并在对应页的 `GuiViewKeys*` 表里有一条绑定；只在 glue/render 层加 `LV_EVENT_*` 回调而没有表项的，一律退回（`GuiViewKeyAudit()` 只能抓公共最小集，抓不到"页面专属功能没键"，所以要人查）。
2. **焦点区一致性**：新页面/新区必须走 `GuiViewFocusInit()` 的 `Present` 位掩码（`GuiView.h:311`），LVGL group 里的对象与契约焦点区是 1:1 或 1:0（不双向各转一次，§6.3 对齐方式二选一）；模态框进出只允许走 `GuiViewFocusEnterModal()/ExitModal()`。
3. **列表页三件套**：行首序号（`GuiViewRowNumber()`）、type-ahead 回显（`GuiViewTypeAheadEcho()`）、命中数（`Locate` 的 `Hits`）齐全才算"可打字直达"；宿主用例需覆盖：多位数字、`0`=第 10 项、越界钳末行、同前缀轮转、剥行号前缀、无命中不改选中、1200ms 超时静默。
4. **指针回调必须按 indev 类型收口**：任何 `LV_EVENT_PRESSED/CLICKED/RELEASED` 处理开头判 `lv_indev_get_type() == LV_INDEV_TYPE_POINTER`（§6.3 坑 1），否则回车执行两遍；键盘路径的唯一入口是 `GuiViewKeyLookup()` 的结果。
5. **三处同源不可破**：底部键位条、F1 帮助层、本节表格都由同一张契约表渲染（`GuiViewKeyBarBuild()` / `GuiViewKeyHelpBuild()`）。评审动作：在宿主用例里把三张表 dump 成文本（建议落 `tests/expect/`，与 `docs/gui-verification.md` 同一套比对机制）与 §6.2 逐行比对，漂移即改表或改文档，**不许改文案字符串**。两个 Cap 事实已钉进 `GuiView.h` 文末补遗第 1/2 条，dump 时必须知道：KeyBar 装不下是**整条绑定丢弃**（返回 `EFI_BUFFER_TOO_SMALL`，Out 仍是完整前缀），HelpBuild 则会**留下半行**且不计入 `Lines`——所以帮助层 dump 要在给足 Cap 的缓冲里跑，否则这条同源检查会因为截断而假绿。
6. **降级路径不许只有指针**：任何新增交互都要回答"没有鼠标时怎么走"（照 §6.6 表格补一行）；`Ctrl`/`Shift` 组合键必须同时给裸键退路（§6.3 坑 2）。
7. **未验证项的口径**：本节的键位行为、焦点模型、type-ahead 算法、44px 命中区、降级文案**均未编译、未跑宿主单测、未上实机**；`GuiViewKeys*` 三张表与 `GuiViewTypeAhead*` 在 GuiCoreLib 流的盘上还找不到定义。写进度时只用"待实机验证"。

---

## 7. 里程碑

| 里程碑 | 产出 | 通过判据 | 阻塞条件 |
|---|---|---|---|
| **M0 编译打通** | `LvglLib` 单模块先过（AARCH64 `-t GCC`，再 X64 `-t CLANGDWARF`），然后 `LvglPortLib`、`LvglInputLib` | 两个架构都产出 .efi/.lib 且无 error；新增警告抑制项逐条有注释 | 上游 311 个 .c 的告警面未知，可能要补 `-Wno-`；`../` 相对源路径若被 BaseTools 拒绝，改为把镜像软链/复制到 `EasyEfiPkg/Library/LvglLib/lvgl`（不入库） |
| **M1 黑屏点亮** | GuiDemo 显示纯色 + 一个 LVGL label（拉丁） | QEMU 截屏出现预期色块（`qemu-mouse.py` 的 `color`/`nonuniform` 判据） | GOP 模式选择/帧缓冲配置 |
| **M2 中文 + 鼠标** | 烘焙 16/24 字体上屏；`usb-mouse` 注入点击命中条目 | 截屏"有笔画"（`ink`）+ P3 日志 `exec_chain/fm_started` 证明命中 | 字体产物未生成（需在有 node 的机器上跑 `tools/font/gen-cjk-font.sh`）；条目几何常量需 `--scene g0` 校准 |
| **M3 三界面可用** | 启动器/文件管理/文本编辑 GUI 版可用，键盘全替代 | G1–G6 场景双架构绿 | — |
| **M4 默认入口切换** | Launcher 默认走 GUI，保留 TUI 回退（裁定 1） | 有 GOP 实机进 GUI；关掉 GOP/无鼠标时自动进 TUI | 需实机验证（用户 ARM PC） |
| **M5 进镜像** | `integrate.sh` + `startup.nsh` 发布 GuiDemo/新入口 | 集成镜像 QEMU 双架构绿 | **等用户看完效果后拍板**（裁定 2） |

---

## 8. 风险登记

| 风险 | 概率 | 影响 | 缓解 | 验证手段 |
|---|---|---|---|---|
| 代码从未编译（本机无工具链） | 已确定 | 高 | M0 静态优先、按库逐个编译；`gen-lvgl-sources.py --check` 防漂移 | 服务器 `build-one.sh` |
| EDK2 `-Wall/-Werror` vs 上游 311 个 .c 的告警 | 高 | 中 | 补丁不改上游，只在 `[BuildOptions]` 窄化 `-Wno-`（已列一批，需按实报补） | M0 首编译日志 |
| `[Sources] ../../../third_party/...` 相对路径被 BaseTools 拒绝 | 低（已降档） | 中 | S1 在 `gen-lvgl-sources.py` 头注释里给出了源码级论证：`Common/Misc.py` 的 `PathClass.__init__` 先调 `MultipleWorkspace.getWs()`（"Remove any '.' and '..' in path"），`normpath` 后 `SubDir` 变成不含 `..` 的 `third_party/lvgl/src`，obj 输出目录干净。前提是该路径**在构建机上真实存在**（`getWs` 用 `os.path.exists` 判断），所以 `fetch.sh` 必须先跑。回退方案仍备好：镜像复制进模块目录 + 改 `SRC_REL_PREFIX="lvgl/src/"` 重跑脚本 | M0 首编译 |
| OEM 固件无 SimplePointer / 行为差异（含 `Resolution=0`） | 中 | 中 | 双路径 + `LvglMouseAvailable()` 上报 + 键盘全替代（D9/D13） | 实机 + `--scene g4` |
| ConSplitter 虚拟指针实例骗人 | 中 | 高（鼠标完全无效） | 只认"带 DevicePath 的句柄"，四级挑选顺序 | 日志 `LVGLI` 埋点 |
| 4K 整屏缓冲 ~31.8 MiB（DIRECT）分配失败 | 中 | 中 | 运行时自动降级 PARTIAL（1/10 屏 ≈ 3.2 MiB×2） | 日志 + `--scene g0` |
| 中文断行/溢出（上游按空格分词） | 高 | 中 | UI 文案短标签 + 手动换行点（D11），长段落不进首版 | 截屏人检（G3） |
| 烘焙字库体积（16+24 两档 ≈ 1.5 MB） | 确定 | 低 | ESP 64 MiB、当前内容仅 ~1.4 MiB，余量充足；只打两档不打 32px | `docs/font-cjk-budget.md` |
| GOP 自绘与 GraphicsConsole 残留打架 | 中 | 中 | 建 display 时关 ConOut 光标、Deinit 时 `SetMode` 复位 + 清屏 | 退回 TUI 的画面完整性 |
| tick 回绕（UINT32 ms ≈ 49.7 天） | 低 | 低 | LVGL 按无符号差值处理，安全 | 代码审阅 |
| Secure Boot / 未签名 | 不变 | 低 | 现状就要求 SB 关闭 | 实机 |
| 测试断言依赖尚未存在的 GUI 埋点（`pointer_hit`） | 中 | 低 | 期望文件里先注释掉，M2 补齐埋点后启用 | `docs/gui-verification.md` |

---

## 9. 服务器验证清单（按序执行；服务器 = 本地 `AGENTS.md` 记的内网构建机，认证走 `.psacowork/sshx.cmd`，两者均不入库）

> 本节原为 §8（`docs/pins/S22-lvgl.md:106` 里的"§8"指的就是这里）；插入 §6 键盘优先后整体后移一位。

前置：`third_party/lvgl/src/` 必须由 Windows 侧拉好后上传（服务器无外网）——
`bash third_party/lvgl/fetch.sh`（Windows，需代理）或 `fetch.sh --from-file lvgl-922.tar.gz`，再整体同步；**edk2 build 不可并发**（共享 `Conf/Build`）。

```bash
cd ~/EasyEFI && git pull

# 0) 镜像同步 + 源列表防漂移
python3 scripts/gen-lvgl-sources.py --check

# 1) M0：LVGL 本体先过（静态优先）
bash scripts/build-one.sh EasyEfiPkg/Library/LvglLib/LvglLib.inf AARCH64 GCC
bash scripts/build-one.sh EasyEfiPkg/Library/LvglLib/LvglLib.inf X64 CLANGDWARF

# 2) 移植层 / 输入层 / 字体层（依赖 LvglLib 的 lv_mem_* 符号在此提供）
bash scripts/build-one.sh EasyEfiPkg/Library/LvglPortLib/LvglPortLib.inf AARCH64 GCC
bash scripts/build-one.sh EasyEfiPkg/Library/LvglInputLib/LvglInputLib.inf AARCH64 GCC
# 无烘焙产物时也必须过：__has_include 探测不到 generated/ 时 ① 层整层编译为空
bash scripts/build-one.sh EasyEfiPkg/Library/LvglFontCjkLib/LvglFontCjkLib.inf AARCH64 GCC

# 3) 纯逻辑层宿主单测（ASan/UBSan；先 rm tests/run-tests*）
( cd EasyEfiPkg/Library/GuiCoreLib && make -f host.mk test )

# 4) Demo 应用（已落地；默认不链 LvglFontCjkLib，见 GuiDemo/README.md 的两行开关）
bash scripts/build-one.sh EasyEfiPkg/Application/GuiDemo/GuiDemo.inf AARCH64 GCC
bash scripts/build-one.sh EasyEfiPkg/Application/GuiDemo/GuiDemo.inf X64 CLANGDWARF

# 5) M1/M2 冒烟：GUI 启动 + 鼠标注入 + 截屏像素断言（AA64 走 KVM，秒级）
bash scripts/killtest.sh
sudo bash scripts/qemu-gui-smoke.sh --arch aa64 --workdir /home/bob/etest
sudo bash scripts/qemu-gui-smoke.sh --arch aa64 --scene g0     # 先校准条目几何/人眼看中文
# X64 走 TCG，慢，放宽超时
sudo bash scripts/qemu-gui-smoke.sh --arch x64 --workdir /home/bob/etest --timeout 420
# 命中坐标偏了：用环境变量覆盖，不必改脚本
sudo GUI_ROW0_Y=0.22 GUI_ROW_H=0.06 GUI_ITEM_X=0.35 GUI_SETTLE=40 \
     bash scripts/qemu-gui-smoke.sh --arch aa64
```

产物在 `/home/bob/etest/gui-<arch>/`：`evidence-<arch>.log`、`shots/*.ppm`、`p3-log.txt`、`mouse.out`。**注意**：`scripts/qemu-screenshot.py` 硬编码 `-accel hvf` 与 Homebrew 固件路径，在服务器上跑不起来；GUI 截屏走 `qemu-mouse.py` 的 `shot`（QMP screendump，纯 stdlib 解析 PPM）。

---

## 10. 待办与未决问题

必须做（代码/接线，本机即可完成）：

1. ~~`LvglLib/{lv_conf.h,module.dsc.inc}` 与 `Include/Library/LvglLib.h`~~ **已完成**：lv_conf 由 S1 写就；lv_conf 的发现方式由主 agent 从 `LV_CONF_INCLUDE_SIMPLE` 改为 `LV_CONF_PATH=../../../EasyEfiPkg/Library/LvglLib/lv_conf.h`（上游三条查找全是引号 include，会先按 `third_party/lvgl/src/` 解析，不依赖 BaseTools 把模块目录放上 include 路径）；门面头与 `module.dsc.inc` 已补，含 `CompilerIntrinsicsLib` 按名映射（MdeLibs 只挂 NULL 形式）。字体档位已补 `MONTSERRAT_24/32` 以对齐 `GuiView.h` 的 16/24/32。
2. `Library/LvglFontCjkLib/` **已完成并复核**（`CjkFont.c` 1576 行 / 契约 10 入口 / INF `[Sources]` 只剩盘上真实存在的两个文件）。`EasyEfiPkg/Application/GuiDemo/` 也**已落地并复核**（渲染层 `GuiLvgl.c` 1056 行、`UefiMain.c` 593 行、`GuiDemo.inf` 5 个 `[Sources]` 与盘上一一对应、FILE_GUID 全仓唯一），其 `module.dsc.inc` 已接进 DSC；接手流同样在 150 轮上限处截断，但截断点是"改完三个缺陷之后"，盘上核对为完整文件（见上表"GUI 契约+核心"行的缺陷①②③行号）。**两个流的产物都是写完了、没编译过。**
3. ~~`docs/pins/S22-lvgl.md`~~ **已完成**：版本/对象/commit/tarball 大小与 SHA256/源文件数全记录，并纠正了"元文件必须纯 ASCII"这条误判（本仓库 `EasyEfiPkg.dsc`、`LogLib.inf` 早就带中文注释且构建正常，唯一硬约束是不带 BOM）。
4. `EasyEfiPkg.dsc` 接线 **已接满**：GuiCoreLib / LvglLib / LvglPortLib / LvglInputLib / LvglFontCjkLib / GuiDemo 六条 `!include`（锚点 `!include boot/ShellRunner/module.dsc.inc` 之后）。回滚杠杆：注释掉这 6 行即回到纯 TUI 平台构建（DSC 注释已同步写"6 行"）。`CompilerIntrinsicsLib` 的按名映射已写进 `LvglLib/module.dsc.inc`，但**服务器双架构构建前无法验证**。接 DSC 只让 `GuiDemo.efi` 被编出来，**不代表进镜像**（`integrate.sh`/`startup.nsh` 按裁定 2 未动）。
5. 契约交叉核对 + `LvglInputLib`/`GuiCoreLib` 的 INF 依赖闭包检查（含 §4 的"LvglLib 必须与 LvglPortLib 同时链接"）—— **日志面已核对完**：`tests/expect/gui-*.txt` 的 5 条 `LOG-ASSERT` 全部有真实发射点（`LvglPort.c:167 port ready`、`DisplayGop.c:483 gop ok`、`LauncherGlue.c:594`、`ExecImage.c:269 step4 LoadImage`、`FileManagerGlue.c:239`），`pointer_hit` 由 `GuiDemo/UefiMain.c` + `GuiLvgl.c` 的新埋点承接；INF 侧 `LvglFontCjkLib` 已声明 `LvglLib + LvglPortLib + EfiCompatLib`（`LvglPortDisplayReady()` 依赖核实存在于 `Contract/LvglPort.h:110`）。**`GuiDemo.inf` 依赖闭包已核**：`[Sources]` 5 项与盘上一一对应；`ExecEfi/ExecNsh/ExecReset` 确由 `ExecImageLib` 导出、`VolEnumerate/VolFree` 确由 `ExecVolumeLib` 导出（两条声明都真实被 `UefiMain.c:336/364/311/454/382` 调用，且 `Contract/ExecOps.h`+`FsOps.h` 已 include）；`PcdEditorMaxFileSize` 在 `.dec:12` 声明、`UefiMain.c:471` 真读；FILE_GUID 全仓唯一；四个元文件逐个查过无 UTF-8 BOM（`.gitignore` 之外的真实硬约束）；`%r` 走 `AsciiVSPrint`，与已入库并实建过的 `LauncherGlue.c` 同一用法。
6. ~~把 S22 结论并入 `AGENTS.md`~~ **已完成**（新增"LVGL 图形 GUI（S22）"一节：已核实事实 + 服务器上手命令序列 + 两条硬链接规则）。`HANDOFF.md` 仍停在 S19/`d070173`，待 GUI 首版编译通过后再刷新（现在写只会把"未编译"的事实固化成交接口径）。

待用户裁定：

| 问题 | 建议默认 |
|---|---|
| 首版做哪个视觉风格 | 见 `docs/ui-mockups.html`；我的建议是「高对比极简」为默认，「固件经典」为备选 |
| GUI 首版覆盖范围 | 只做启动器菜单（M2 门槛最低），FM/Editor 随后（M3） |
| 烘焙字库档位与体积 | 16 + 24 两档（≈1.5 MB），32px 只给标题按需再加 |
| 字体文件来源 | Noto Sans SC（OFL）烘焙入 .efi；P3 允许用户放自己的 TTF 覆盖 |
| GuiDemo 进镜像 | **暂缓**（裁定 2），效果评审后再定 |
| 实机验证窗口 | 需要用户那台 ARM PC（4K 屏）跑一次 M4 |

---

## 11. 附录：已对照 LVGL v9.2.2 真实源码核对的事实

以下不是文档摘录，是本轮在本地解包树（`third_party/lvgl` 同版本，`.qwen/tmp/lvgl922` 缓存）里 grep 确认的：

- 显示：`lv_display_create(int32_t,int32_t)`、`lv_display_delete`（**不是** `lv_display_remove`）、`lv_display_set_buffers(disp,buf1,buf2,uint32_t,render_mode)`、`lv_display_set_flush_cb`、`lv_display_flush_ready`、`lv_display_set_color_format`；flush 回调类型 `void(*)(lv_display_t*, const lv_area_t*, uint8_t*)`；`LV_DISPLAY_RENDER_MODE_PARTIAL/DIRECT/FULL`；`LV_COLOR_FORMAT_XRGB8888 = 0x11`，且 `LV_COLOR_FORMAT_NATIVE` 在 32bpp 下就是它。
- 节拍：`typedef uint32_t (*lv_tick_get_cb_t)(void);`、`void lv_tick_set_cb(lv_tick_get_cb_t)`。
- 初始化顺序：`lv_init()` 内部依次是 `LV_GLOBAL_INIT()` → `lv_mem_init()` → …（因此 **tick 回调必须后挂**、**不要重复调 `lv_mem_init`**）；`lv_deinit()` 会先 `lv_display_set_default(NULL)` 再清理。
- 自定义内存：`src/stdlib/lv_mem.h` 声明 `lv_mem_init/deinit/add_pool/remove_pool`、`lv_malloc_core/lv_free_core/lv_realloc_core`、`lv_mem_monitor_core/lv_mem_test_core`；`lv_malloc(0)` 返回内部 `zero_mem` 而不走 `lv_malloc_core`；`lv_mem_test()` 先校验 `zero_mem` 哨兵再调 `lv_mem_test_core()`。
- **不存在** `lv_memcpy_core/lv_memset_core`：走 CUSTOM string 后端要实现的是 `lv_memcpy/lv_memset/lv_memmove/lv_memcmp/lv_strlen/…`（`src/stdlib/lv_string.h`）。我们选 BUILTIN，所以这条只作为"为什么不选 CUSTOM string"的依据。
- 配置项名真实存在：`LV_USE_STDLIB_MALLOC`、`LV_USE_OS`、`LV_DEF_REFR_PERIOD`、`LV_DRAW_BUF_STRIDE_ALIGN`（模板默认就是 1）、`LV_DRAW_BUF_ALIGN`、`LV_THEME_DEFAULT_DARK`、`LV_USE_TINY_TTF` + `LV_TINY_TTF_FILE_SUPPORT` + `LV_TINY_TTF_CACHE_GLYPH_CNT`（默认 256）、`LV_FONT_SIMSUN_16_CJK`（注释即"1000 most common CJK radicals"）。
- tiny_ttf 可用 API：`lv_tiny_ttf_create_file/_file_ex/_data/_data_ex`、`lv_tiny_ttf_set_size`、`lv_tiny_ttf_destroy` —— 从内存建字体（`_create_data`）成立，意味着**读 P3 的 TTF 可以走我们自己的 FsOps，不必注册 lv_fs 驱动**，这是字体层可以简化的地方。
- 规模：`src/` 下 `.c` 共 311 个；tarball 71,181,752 字节，SHA256 `8a5e30223fd5b08cdeccb060f45b37a29868d6b1fdfc5bdbdf0dd89aaefb5a0e`。

尚未核对（需在服务器/真机确认，不能纸上定论）：LVGL 在 EDK2 `-Wall -Werror` 下的真实告警面；`[Sources]` 用 `../` 相对路径是否被该版本 BaseTools 接受；烘焙字体的真实体积与首帧渲染耗时；OEM 固件上 `AbsolutePointer/SimplePointer` 的实际可用性；`-vga std` + QMP screendump 在服务器 QEMU 版本上的组合。

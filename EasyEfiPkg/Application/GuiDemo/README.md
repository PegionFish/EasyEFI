# GuiDemo — S22 LVGL 图形 Demo

同一条 `GuiDemoCore` 决策流水线的**第四种宿主**（前三：TUI Launcher / FileManager / Editor）。
目的不是做一个新应用，而是把 S22 图形栈的四层接缝在实机上钉死：

```
UefiMain.c   接线层：卷枚举(FsOps) / 读文件 / 执行 / LogInit / LVGL 时序
GuiLvgl.c    渲染层：只用 LVGL 画 + 收事件，命中测试交给核心纯几何
GuiDemoCore  纯逻辑：屏幕切分、行序、焦点、二次确认、动作枚举（无 lvgl/无协议）
GuiCoreLib   视图模型：Contract/GuiView.h 的纯函数（宿主单测锁住）
```

页面：`启动菜单 → 选择磁盘 → 文件管理器 → 文本预览（只读）`，另有 上级按钮 / Y-N 二次确认 /
Ctrl+Q 退出。键位：`↑↓ ←→ PgUp/PgDn Enter Esc r y n q`。

## 这个 demo 具体验证什么

1. **命中测试可迁移**：行的矩形由 `GuiDemoCore*Rect` 算出（`GUI_HIT_MIN_HEIGHT=44` 兜底），
   指针坐标直接喂核心的 `GuiViewHitTestList`。容器自己吃掉所有点击（行 box 刻意去掉
   `LV_OBJ_FLAG_CLICKABLE`），所以"宿主单测里点第 k 行"在实机上还是第 k 行，不会被
   LVGL 的 padding/flex 改动。
2. **键盘 ENTER 不等于点击**：LVGL 的 group 在 ENTER 时会**模拟一次 `LV_EVENT_PRESSED`**
   （`third_party/lvgl/src/indev/lv_indev.c:755-798`）。`OnPanelPressed` 必须先判
   `lv_indev_get_type () == LV_INDEV_TYPE_POINTER`，否则回车 = 执行两遍。
3. **不重建对象树**：控件只在 `GuiLvglCreate` 建一次，之后靠文本/可见性缓存做增量刷新，
   每帧只 `GuiLvglRender` 比对；脏标记只在"决策点"（切页、动作）打。
4. **热路径无 LOG**：埋点只在用户动作与页面切换处，不在每帧/每键。
5. **降级可见**：`LvglPortInit` 失败（无 GOP / 像素格式不支持）时端口层已把 ConOut 复原，
   本应用打一行原因后 `return EFI_SUCCESS` —— 回文本、不 ASSERT、不死循环。

## 服务器单模块编译

```bash
# X64 用 CLANGDWARF，AARCH64 用 GCC（AGENTS.md 固定口径，别交叉）
# 必须带 scripts/ 前缀：仓库根没有 build-one.sh，裸写/写 $HOME 那份会命中更短的老脚本
bash scripts/build-one.sh EasyEfiPkg/Application/GuiDemo/GuiDemo.inf X64    CLANGDWARF
bash scripts/build-one.sh EasyEfiPkg/Application/GuiDemo/GuiDemo.inf AARCH64 GCC
# 产物（本地 Build/ 树实证，与 Editor 同布局；一层模块目录、RELEASE 而非 DEBUG_GCC5）：
#   Build/EasyEfiPkg/RELEASE_GCC/AARCH64/EasyEfiPkg/Application/GuiDemo/GuiDemo/OUTPUT/GuiDemo.efi
#   Build/EasyEfiPkg/RELEASE_CLANGDWARF/X64/EasyEfiPkg/Application/GuiDemo/GuiDemo/OUTPUT/GuiDemo.efi
```

平台构建还需要 leader 在 `EasyEfiPkg/EasyEfiPkg.dsc` 的 S22 碎片列表末尾加一行
（本模块不新增库类映射，只加 `[Components]`）：

```
!include EasyEfiPkg/Application/GuiDemo/module.dsc.inc
```

宿主纯逻辑侧的回归（无需 EDK2）：

```bash
cd EasyEfiPkg/Library/GuiCoreLib && make -f host.mk test    # 含 t22_8 路径助手、状态栏整串断言
```

## QEMU 怎么跑

```bash
sudo bash scripts/qemu-gui-smoke.sh --arch aa64 --workdir /home/bob/etest
sudo bash scripts/qemu-gui-smoke.sh --arch x64  --workdir /home/bob/etest
```

主证据是 QMP 注入鼠标 + `screendump` 的像素统计，交叉证据是 P3 上的
`.easyefi/logs/easyefi-<N>.log`。本模块落的埋点（与脚本 `ASSERTS` 表对齐）：

| 探针 | 正则 | 本模块输出 |
| --- | --- | --- |
| `port_ready` | `LVGLP.*port ready` | LvglPortLib 自带 |
| `gop_mode` | `LVGL.*gop ok` | LvglPortLib 自带 |
| `launcher_start` | `LAUNCH.*Launcher start` | `UefiMain` 入口一行（与文本版同句） |
| `fm_started` | `FM.*FM start` | 进入卷/文件页时 `LOG ("FM", "FM start (GuiDemo GUI page=%a vol=%a)")` |
| `pointer_hit` | `(LVGLI\|GUI).*pointer` | `LOG ("GUI", "pointer hit page=%a x=%d y=%d rc=%r")`；点空记 `pointer miss …`；上级按钮记 `x=up` |
| `exec_chain` | `EXEC.*step4 LoadImage` | ExecImageLib 自带 —— 见下面"未接线项" |

`tests/expect/gui-*.txt` 里 `LOG-ASSERT name=pointer_hit` 目前仍是注释状态：镜像里没有
GuiDemo（`boot/startup.nsh` 按用户裁定暂缓），现在放开会让**当前镜像**的冒烟判 FAIL。
等 GuiDemo 或图形版 Launcher 进镜像后，放开那一行即可，式样已对上。

## 中文字体接线（刻意解耦）

默认**不依赖** `LvglFontCjkLib`（该库由并行 agent 编写）：`GuiLvgl.c` 的
`GuiLvglAcquireFonts()` 直接用 LVGL 自带的 `lv_font_montserrat_16` /
`lv_font_simsun_16_cjk`，状态栏据此报 `GUI_FONT_CJK_VECTOR`。

要接真字库只需两步，别在代码里写 `__has_include`（宿主与 UEFI 两侧 include 路径不同，
探到的结果不一样，等于把行为交给构建顺序）：

1. `GuiDemo.inf` 的 `[LibraryClasses]` 加 `LvglFontCjkLib`；
2. 同文件 `[BuildOptions]` 的 `CC_FLAGS` 追加 `-DGUI_DEMO_WITH_CJK_FONT`
   （届时 `GuiLvgl.c` 改走 `CjkFontInit/CjkFontGetDefault/CjkFontGetTitle`，状态栏报
   `GUI_FONT_CJK_BAKED`）。

## 已知未接线项（留给 S23）

- **菜单源**：`GUI_MENU_SOURCE.Cfg = NULL` → 用核心内置默认 6 行，不读 `launcher.json`
  （接 JSON 要拖进 JsonLib/ConfigCoreLib/RedfishPkg，与"先让图形栈可编译"这条主线无关）。
  因此 `ACT_ITEM`（执行配置条目）与 `GUI_DEMO_ACT_RELOAD` 都只是记一行"已忽略"。
- **卷标签**：`fs0:/fs1:` 按枚举下标合成，没走 Shell `GetMap`（不同机器的映射序会变）。
- **启动菜单页**：`BootMenuAvailable = FALSE`，`ACT_REBOOT` 是唯一真的落到固件的动作为。
- **`exec_chain` 探针**：需要再点进 `.efi` 行才会触发 `ExecEfi step4 LoadImage`；
  现有 `g1` 动作脚本只点一次菜单，所以这条靠 Launcher 侧证据，不由本 demo 兜底。
- **编辑器**：只读预览（与 `Application/Editor` 的分工不变），字节缓冲由本模块自己切行，
  行文本经 `GUI_LVGL_LINE_CB` 回调取——`GuiDemoCore` 没有暴露缓冲指针，刻意不暴露，
  这样 `ReleaseEditor` 之后渲染层不可能读到野指针。
- **滚动条/分页**：卷页超过 `GUI_DEMO_MAX_VOLS=16` 只显前 16 个；文件页依赖核心
  `GuiViewScrollTo` 的视口镜像（`GuiLvgl.c` 里那份 mirror 与核心的 TopRow 同源，
  靠的是 `MoveOnPage` 只调一次幂等 `GuiViewScrollTo`，见该处注释）。

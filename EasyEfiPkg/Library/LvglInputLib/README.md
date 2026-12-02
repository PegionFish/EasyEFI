# LvglInputLib（S22/S3）

LVGL v9.2.2 输入层：键盘（SimpleTextInputEx/SimpleTextIn）+ 鼠标
（AbsolutePointer 首选 / SimplePointer 兜底）→ LVGL indev，自带箭头光标。

## 设计要点

- **装配顺序**：`LvglPortInit → LvglInputInit`，`LvglInputDeinit →
  LvglPortDeinit`。`LvglInputInit` 在 display 未就绪时返回
  `EFI_NOT_READY`（indev 读定时器挂在 display 上，早注册=静默死路）。
- **鼠标**：绝对模式映射 `x=(CurrentX-MinX)*W/(MaxX-MinX+1)`；位置由本
  模块持久化并从屏幕中心起步（不依赖 LVGL 预填的 0 值）。相对模式
  counts-per-pixel=`max(1,Resolution/16)`，跨回调保留亚像素余数。
- **ConSplitter 加固**：其虚拟 AbsolutePointer 协议存在但恒
  `EFI_NOT_READY`。按句柄遍历，优先带 DevicePath 的实例；择序
  真实 Abs → 真实 Simple → 兜底 Abs → 兜底 Simple。
- **键盘**：SimpleTextInputEx 是 Ctrl/Shift 的唯一来源（LV_KEY_* 编码
  不下发修饰键，经 `LvglKbdGetModifiers()` 读）；每次 PRESSED 必须
  合成 RELEASED（LVGL keypad 只在上升沿派发，否则点击永久卡死）。
  ESC 兼容 Unicode 0x1B 与 ScanCode 双路（TuiInput 实测教训）。
  read_cb 非阻塞：`continue_reading` 排空到 NOT_READY，固件队列由
  LvglPortLib 的 1ms WaitForEvent 泵保证填充。
- **方向键折算为移焦 = 显式 opt-in（默认关）**：`LvglInputSetArrowFocusNav (TRUE)`
  才把 ←/→/↑/↓ 在"有焦点对象且该对象不可编辑"时劫持为
  `lv_group_focus_prev/next`。默认态方向键**原样派发**给焦点对象，由上层
  `Contract/GuiView.h` 键位表决定语义（列表页 = 移动行、编辑页 = 移光标）。
  理由：无条件折算会让"无鼠标场景"里的 `GUI_KA_MOVE_UP/DOWN` 永远收不到键，
  而键盘第一等恰恰是主场景。Tab / Shift+Tab（`LV_KEY_NEXT/PREV`）与
  Enter/Esc 由 LVGL `indev_keypad_proc` 原生处理，本库不重复实现。
- **光标**：24x24 ARGB8888（直 alpha，B,G,R,A 字节序，stride=96），
  热像素在 (0,0)——`lv_indev_set_cursor` 把 image 左上角钉在指针点。
  运行时整数栅格化，无大数组字面量。

## 消费方接线

```c
LvglPortInit (...);  LvglInputInit ();
// 想让键盘导航的控件必须加入 group，否则 keypad indev 什么都不派发：
lv_group_add_obj ((lv_group_t *)LvglInputGetKbdGroup (), widget);
...
LvglInputDeinit ();  LvglPortDeinit ();
```

## 构建验证（无本机工具链 → 服务器执行）

```bash
# 脚本在 scripts/ 下（仓库根没有 build-one.sh；裸写会命中构建机 $HOME 那份没有预检的老脚本）
bash scripts/build-one.sh EasyEfiPkg/Library/LvglInputLib/LvglInputLib.inf AARCH64   # 工具链默认 GCC
bash scripts/build-one.sh EasyEfiPkg/Library/LvglInputLib/LvglInputLib.inf X64       # 工具链默认 CLANGDWARF
```

主 DSC 接线（leader 执行）：`!include EasyEfiPkg/Library/LvglInputLib/module.dsc.inc`。
**本轮不接**：`-m` 单模块构建本来就要求模块在 DSC `[Components]` 里
（`docs/build-recipe.md` 待裁决 1 已裁决），但接进去会让完整平台构建去编
`LvglLib`，而它在 AARCH64 + `LV_USE_TINY_TTF=1` 下必红——顺序是先定 tiny_ttf
取舍、双架构真编过六个模块，再单独一个 commit 接 DSC。

## 已知限制与影响清单

实机排障与验收按这张表判定，不要把固件限制误判成移植层 bug。

1. **修饰键没有"抬起"事件**（MdePkg `EFI_KEY_STATE` 只有
   `KeyShiftState`/`KeyToggleState`，无 `bKeyRelease`）。固件若不上报纯修饰键
   跳变，"按下 Ctrl → 松开 Ctrl → 按 q"会让位图停在 CTRL，裸字母被读成组合键。
   受影响绑定：`Ctrl+Q`（误退出）、`Shift+Tab`、`Ctrl+F9`、`Ctrl+↑/↓`。
   缓解：命令键优先落在 F 键与 `/` `?`；每条组合键都要有裸键退路（契约已这么要求）。
   可观测性：`LvglKeyboardModifiersAvailable()`（FALSE = 只有 SimpleTextIn，位图恒 0）。
2. **`Ctrl+字母` 不依赖修饰位**：旧路径的控制码 `0x01..0x1A` 由 `MapUefiKey`
   折成 `LVGL_KEY_CTRL` 私有码位（`Contract/LvglInput.h`），因为 17..20 与
   2/3/11 恰是 `LV_KEY_UP/DOWN/RIGHT/LEFT/HOME/END/PREV`——原样透传会让
   `Ctrl+Q` 变成"上移"而不是"没反应"。`0x08/0x09/0x0A/0x0D` 保留原义不进本区间。
   ⇒ 结论：**`LvglKeyboardModifiersAvailable()==FALSE` 时 `Ctrl+Q`/`Ctrl+U` 照样可达**。
3. **焦点真空兜底只投 `lv_screen_active()`**（`KbdDeliverOrphan`）。LVGL 里
   `lv_group_get_focused()==NULL` 时 keypad 全部蒸发，本库把键额外发给活动屏幕，
   因此**应用要把兜底按键处理挂在屏幕上**才受益；只挂在自己的子控件上不会收到。
   不投第二屏、不进 group，也不做 `lv_obj_is_valid()`（O(场景) 代价，见函数注释）。
4. **灰显焦点 = 键盘死锁**（焦点对象带 `LV_STATE_DISABLED` 时 LVGL 两支都跳过）。
   属应用侧不变式：灰显对象要么移出 group，要么别在带着焦点时 disable。
   本库不猜、不补偿。
5. **F11/F12 在 UEFI 里没有编码**（`SCAN_F1..F10` 为止），契约的
   `LVGL_KEY_F(11..12)` 是保留值、永不产出。命令键请落在 F1..F10。
6. **本轮已收编进 `Contract/LvglInput.h` 的原型**（原先只存在于 .c，消费方需自行
   extern）：`LvglKeyboardAvailable` / `LvglKeyboardModifiersAvailable` /
   `LvglMouseAlive` / `LvglInputSetKeyTap`（含 `LVGL_KEY_TAP` 类型）/
   `LvglInputSetArrowFocusNav`。其中 `LvglInputSetKeyTap` 是给上层的只读旁路，
   用来看见被 `indev_keypad_proc` 吃掉的 Tab/Shift+Tab；不调用则行为与本函数不存在时一致。

## QEMU 验证清单

用 `-device usb-mouse`，**不要 usb-tablet**（OVMF 无 tablet 驱动路径；
UsbMouseAbsolutePointerDxe 把 boot mouse 映射为 0..1024 绝对域）：

```bash
qemu-system-x86_64 -bios <OVMF> -drive if=pflash,... \
  -device usb-ehci -device usb-mouse -device usb-kbd ...
```

- [ ] 启动日志出现 `mouse: AbsolutePointer (device-path)`；
- [ ] 移动鼠标 → 箭头光标跟随，无 1px 热点偏移（尖端压住命中点）；
- [ ] HMP：`mouse_move 60 40`、`mouse_button 1 down` / `up` → 控件
      PRESSED/CLICKED 正常，松开后不再连发；
- [ ] QMP 相对运动：
      `{"execute":"input-send-event","arguments":{"events":[{"type":"rel","data":{"axis":"x","value":120}},{"type":"rel","data":{"axis":"y","value":80}}]}}`
      QMP 左键：
      `{"execute":"input-send-event","arguments":{"device":"mouse","events":[{"type":"btn","data":{"button":"left","down":true}}]}}`
- [ ] 拔鼠标场景（去掉 -device usb-mouse）：日志 `mouse: no pointer`，
      应用不崩；Tab 走 group 焦点导航，方向键按上层键位表生效
      （默认不折算；若应用调了 `LvglInputSetArrowFocusNav (TRUE)` 才移焦），
      Enter/Esc 可用；
- [ ] 键盘：Enter/Esc/Tab 在 OVMF USB 键盘上即时响应（验证 1ms 泵 +
      排空循环无 TuiInput 式丢键）；按住 Shift+Tab 反向焦点；
- [ ] Ctrl/Shift 组合：`LvglKbdGetModifiers()` 随按下/释放翻转
      （SimpleTextInputEx 路径）。
- [ ] **两条路径都要验 `Ctrl+Q`**：Ex 路径（键值 + 修饰位）与拔掉 Ex 的旧路径
      （控制码 0x11 → `LVGL_KEY_CTRL` 折算）。旧路径若把退出做成了"上移"，
      就是限制清单第 2 条回归了。
- [ ] `LvglInputDeinit(); LvglPortDeinit();` 后再启动一轮无 assert。

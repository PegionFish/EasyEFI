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
- **无鼠标降级**：Tab/←/→（上下同）在 read_cb 里劫持为
  `lv_group_focus_next/prev`（焦点控件不可编辑时），Enter 激活、
  Esc 取消——LVGL keypad 原生只发 NEXT/PREV/ENTER/ESC，故复用之。
  业务方向键需先 `lv_obj_is_editable` 判断（本库已做）。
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
bash ~/EasyEFI/build-one.sh EasyEfiPkg/Library/LvglInputLib/LvglInputLib.inf X64 CLANGDWARF
bash ~/EasyEFI/build-one.sh EasyEfiPkg/Library/LvglInputLib/LvglInputLib.inf AARCH64 GCC
```

主 DSC 接线（leader 执行，本流不改）：`[LibraryClasses]` 引入
`EasyEfiPkg/Library/LvglInputLib/module.dsc.inc`。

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
      应用不崩；Tab/方向键走 group 焦点导航，Enter/Esc 可用；
- [ ] 键盘：Enter/Esc/Tab 在 OVMF USB 键盘上即时响应（验证 1ms 泵 +
      排空循环无 TuiInput 式丢键）；按住 Shift+Tab 反向焦点；
- [ ] Ctrl/Shift 组合：`LvglKbdGetModifiers()` 随按下/释放翻转
      （SimpleTextInputEx 路径）。
- [ ] `LvglInputDeinit(); LvglPortDeinit();` 后再启动一轮无 assert。

/** @file
  LvglInputLib 输入层契约（S22 · S3 流；UEFI-only 实现，头文件双环境可 include）。

  把标准 UEFI 输入协议接到 LVGL v9.2.2 的 indev 抽象上：
    - 键盘：EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL 优先（唯一能拿到 Ctrl/Shift
      的 KeyShiftState 源），EFI_SIMPLE_TEXT_INPUT_PROTOCOL 兜底；
      UEFI 只上报按下而 LVGL keypad indev 只在上升沿派发，驱动内合成
      PRESSED → RELEASED 事件对，连续快打不丢键。
    - 鼠标：EFI_ABSOLUTE_POINTER_PROTOCOL 优先（绝对坐标线性映射到屏幕
      像素），EFI_SIMPLE_POINTER_PROTOCOL 兜底（相对位移从屏幕中心积分，
      counts-per-pixel = max(1, Resolution/16)，保留亚像素余数，钳制屏内）；
      对 ConSplitter 虚拟聚合实例做加固（真实设备句柄必有 DevicePath）。
      成功后经 lv_indev_set_cursor() 挂自带 24x24 箭头光标（CursorArrow.c）。

  本头的 include 约束（与 Contract/LvglPort.h 同规）
  --------------------------------------------------
  契约头**禁止 include lvgl.h**：不链接 LVGL 的模块也必须能安全 include。
  所有 LVGL 类型（lv_indev_t* 与 lv_group_t*）一律 void* 化挡在实现 .c 内，
  需要原生 LVGL API 的调用方另行 #include <Library/LvglLib.h>，把返回值
  转回 lv_indev_t* 与 lv_group_t* 使用。

  装配顺序（与 LvglPortLib 的时序契约，两侧都不得违反）
  ----------------------------------------------------
    LvglPortInit ()          -- LvglPortLib：tick/lv_init/内存自检/GOP/1ms 泵
      └─ LvglInputInit ()    -- 本库：键盘/鼠标 indev。**必须在 LvglPortInit
                                   成功之后**调用：lv_indev_create() 取
                                   default display，display 不存在时 indev
                                   没有读节拍与派发目标（LVGL 只 WARN 并留
                                   disp=NULL，表现为界面永远收不到输入）。
    while (!Quit) {
      LvglPortPoll ();       -- 泵固件事件 + lv_timer_handler()（indev 读回调
                                   在 lv_timer_handler 内部按周期被驱动）
    }
    LvglInputDeinit ()       -- 本库：先摘 indev/光标/group（它们挂在 LVGL
                                   堆与 display sys layer 上）。
    LvglPortDeinit ()        -- LvglPortLib：后释放 display/缓冲/lv_deinit。

  TPL 约束
  --------
  LvglInputInit()/LvglInputDeinit() 与轮询周期内的 read 回调都在
  TPL_APPLICATION 下执行（与 LvglPortPoll 同一线程/同一 TPL）。本库不做
  WaitForEvent 阻塞等待：输入队列由 LvglPortPoll 的 1ms 事件泵在 TPL 降级
  沿派发填充（纯 Stall 轮询永远收不到键——TuiInputLib S21 实机结论），
  read 回调只允许非阻塞 ReadKeyStroke/GetState 探测，空转即返回。

  外设缺失策略
  ------------
  键盘/鼠标是可选外设：任一路径定位失败只在初始化决策点 LOG/DEBUG 告警，
  LvglInputInit 仍返回 EFI_SUCCESS，GUI 照常跑（降级形态见各查询接口）。
  无鼠标时本库自动启用键盘焦点导航降级（Tab/Shift+Tab/方向键移焦、
  Enter 激活、Esc 取消），应用只需把可交互对象加进 LvglInputGetKbdGroup()。

  键值约定
  --------
  标准键映射到 LVGL 原生 lv_key_t 值（LV_KEY_ENTER/ESC/BACKSPACE/DEL/
  HOME/END/UP/DOWN/LEFT/RIGHT/NEXT/PREV），由本头透传 LVGL 语义说明但不
  include lvgl 头。LVGL 没有的固件键（PageUp/PageDown/F1..F12/Insert）映射
  到本库自定义键值（> Unicode 上限 0x10FFFF，绝不与任何可打印字符/
  surrogate 冲突）：焦点对象的 LV_EVENT_KEY 回调按下列常量识别，需在插入
  文本前拦截。ESC 双路径（TuiInput S21 实机经验）：部分 USB/串口固件
  的 ESC 不带 SCAN_ESC 而以 UnicodeChar=0x1B 到达，两者都映射为
  LV_KEY_ESC，应用层无需特判。
**/
#ifndef LVGL_INPUT_H
#define LVGL_INPUT_H

#include "EfiCompat.h"

//
// 修饰键位图（LvglKbdGetModifiers 返回值）。源为
// EFI_KEY_STATE.KeyShiftState（仅 SimpleTextInputEx 路径有效；兜底
// SimpleTextIn 路径恒 0——组合键不可用时应用据此提示）。
// 位值与本库实现约定一致，应用侧判 Ctrl+S 之类组合：
//   (LvglKbdGetModifiers () & LVGL_KBD_MOD_CTRL) && key == 's'
//
#define LVGL_KBD_MOD_CTRL   0x00000001u
#define LVGL_KBD_MOD_SHIFT  0x00000002u
#define LVGL_KBD_MOD_ALT    0x00000004u
#define LVGL_KBD_MOD_LOGO   0x00000008u

//
// 自定义键值（LVGL lv_key_t 只覆盖到 127 与可打印码位；以下区间高于
// Unicode 上限 0x10FFFF，只可能来自本库，聚焦控件在 LV_EVENT_KEY 里
// 先匹配这些常量再决定"功能键"或"插入字符"）。
//
#define LVGL_KEY_PAGE_UP   0x00FF0001u
#define LVGL_KEY_PAGE_DOWN 0x00FF0002u
#define LVGL_KEY_INSERT    0x00FF0003u
#define LVGL_KEY_F(n)      (0x00FF0010u + (UINT32)(n))   ///< n = 1..12
#define LVGL_KEY_F1        0x00FF0011u
#define LVGL_KEY_F12       0x00FF001Cu

/**
  初始化输入层：注册键盘 keypad indev（含 lv_group）与鼠标 pointer indev
  （含可见光标）。必须且只能由应用 glue 在 LvglPortInit() 成功之后调用
  （见文件头装配顺序）。
  幂等：重复调用返回 EFI_ALREADY_STARTED（不重复注册）。
  @retval EFI_SUCCESS           就绪（个别外设缺失时同样返回成功，
                                以 LvglMouseAvailable() 等查询降级形态）
  @retval EFI_ALREADY_STARTED   已初始化
  @retval EFI_NOT_READY         LvglPortInit 未成功或 display 未建立——
                                此时注册 indev 无意义，直接拒绝
  @retval EFI_OUT_OF_RESOURCES  indev/group/光标创建失败（LVGL 堆耗尽；
                                已在日志埋点，调用方按 LvglPortInit 的
                                内存自检失败路径同样处理即可）
**/
EFI_STATUS LvglInputInit (VOID);

/**
  反初始化：删除鼠标 indev 与光标对象、键盘 indev 与其 group。
  **必须先于 LvglPortDeinit() 调用**：indev 的读定时器引用 display，
  光标对象挂在 display 的 sys layer 上，lv_deinit 之后再碰即悬垂。
  幂等：未初始化时为空操作。
  指针协议实例以 OpenProtocol(GET_PROTOCOL, AgentHandle=NULL) 打开，
  接口归固件所有，无需（也不能）CloseProtocol 归还。
**/
VOID LvglInputDeinit (VOID);

/**
  读取最近一次按键事件携带的 Ctrl/Shift（及 Alt/Logo）修饰键状态。
  仅 SimpleTextInputEx 路径会更新；兜底路径与从未按下时返回 0。
  修饰键位随 PRESSED 派发前更新（read 回调内），应用可在事件回调里
  直接读取当前值而无需快照。
  @return LVGL_KBD_MOD_* 位图
**/
UINT32 LvglKbdGetModifiers (VOID);

/**
  鼠标（pointer indev）是否可用。无鼠标或绝对/相对两条协议路径都定位
  失败时为 FALSE，此时本库自动把键盘方向键升级为焦点导航键（无鼠标
  降级导航）。
**/
BOOLEAN LvglMouseAvailable (VOID);

/**
  返回鼠标 pointer indev（void* 化的 lv_indev_t*，供应用做
  lv_indev_get_point/事件挂接等原生操作）。未注册（无鼠标/未 Init）
  返回 NULL。
**/
VOID * LvglMouseGetIndev (VOID);

/**
  返回键盘焦点组（void* 化的 lv_group_t*）。应用把可交互控件
  lv_group_add_obj() 进来即可获得 Tab/Shift+Tab/方向键导航、Enter 激活、
  Esc 取消（LV_EVENT_CANCEL）的键盘降级。未 Init 或创建失败返回 NULL。
**/
VOID * LvglInputGetKbdGroup (VOID);

#endif /* LVGL_INPUT_H */

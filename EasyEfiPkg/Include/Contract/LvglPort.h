/** @file
  LVGL UEFI 移植层生命周期契约（S22；UEFI-only 实现，头文件双环境可 include）。

  把 LVGL v9.2.2 的 HAL（显示/节拍/内存）落到标准 UEFI 协议上：
    - 显示：GOP（GraphicsOutput）整屏后备缓冲 + DIRECT 直渲 + 脏区 Blt，
      零像素转换（XRGB8888 与 EFI_GRAPHICS_OUTPUT_BLT_PIXEL 内存序逐字节一致）；
    - 节拍：X64 TSC / AARCH64 CNTPCT_EL0，gBS->Stall 标定一次频率；
    - 内存：lv_mem_*_core 基于 AllocatePool/FreePool（8 字节块头模拟 realloc）；
    - 事件泵：1ms 周期定时器事件（WaitForEvent 派发固件输入驱动的 TPL_NOTIFY
      通知——纯 Stall 轮询循环永远收不到任何按键/指针输入）。

  本头的 include 约束（重要）
  ---------------------------
  本契约头**禁止 include lvgl.h**：不链接 LVGL 的模块（纯逻辑库、宿主测试、
  工具代码）也必须能安全 include 它（例如应用外壳只想查分辨率或判断降级）。
  因此所有 LVGL 类型（lv_display_t* 与 lv_indev_t* 等）一律挡在实现 .c 内，
  契约只暴露 EFI 原生类型；需要原生 LVGL API 的模块另行
  #include <Library/LvglLib.h>。

  调用时序（与 LvglInputLib 的装配顺序，两侧都不得违反）
  ------------------------------------------------------
    LvglPortInit ()            -- 本库：tick/lv_init/内存自检/GOP/1ms 泵
      └─ LvglInputInit ()      -- LvglInputLib：键盘/鼠标 indev（失败仅告警，
                                    非致命；必须在 LvglPortInit 成功之后——
                                    indev 注册需要已存在的 default display，
                                    且依赖 lv_tick 已挂接）
    while (!Quit) {
      LvglPortPoll ();         -- 泵固件事件 + lv_timer_handler()
    }
    LvglInputDeinit ()         -- 先摘 indev（indev 及其读定时器挂在 display/
                                    LVGL 堆上，必须在 lv_deinit 之前释放）
    LvglPortDeinit ()          -- 后释放 display/缓冲/lv_deinit，复位文本控制台

  TPL 约束：LvglPortPoll() 只能在 TPL_APPLICATION 下调用（gBS->WaitForEvent
  在更高 TPL 直接返回 EFI_UNSUPPORTED，且通知派发本就发生在 TPL 降级沿）。
**/
#ifndef LVGL_PORT_H
#define LVGL_PORT_H

#include "EfiCompat.h"

/**
  初始化 LVGL 移植层。内部装配顺序（不得调换，原因见实现注释）：
  标定 tick → lv_init() → lv_tick_set_cb()（lv_init 会 memzero 全局态，
  提前挂接会被清零）→ lv_mem_test() 内存钩子自检 → GOP display（含
  ConOut 光标关闭与模式选择）→ 创建 1ms 事件泵。
  幂等：重复调用返回 EFI_ALREADY_STARTED。
  @retval EFI_SUCCESS           就绪；随后可调 LvglInputInit() 并进入 Poll 循环
  @retval EFI_ALREADY_STARTED   已初始化
  @retval EFI_DEVICE_ERROR      内存钩子自检（lv_mem_test）失败——分配器不可信，
                                后续一切 LVGL 分配都可能踩内存，按致命错误处理
  @retval EFI_UNSUPPORTED       无 GOP / PixelBitMask 像素格式（变位宽 HDR 通道）/
                                零分辨率模式
  @retval EFI_OUT_OF_RESOURCES  display 或 PARTIAL 降级缓冲也分配失败
  @retval 其他                  GOP 定位失败等
  失败返回时内部已回滚（lv_deinit），调用方可直接降级回 TUI（见
  LvglPortDisplayReady）。
**/
EFI_STATUS LvglPortInit (VOID);

/**
  主循环单次迭代：等 1ms 事件泵（WaitForEvent 派发全部挂起的 TPL_NOTIFY
  通知——固件输入驱动靠它们把按键/指针填进队列，这是整个 GUI 能收到输入的
  承重墙），然后跑 lv_timer_handler()（indev 读、重绘、flush 都在其中）。
  非忙等：每次至多阻塞一个泵周期（~1ms）。泵事件创建失败时退化为
  Stall(1ms) 节拍（显示/定时器仍工作，但输入会失效）。
  约束：必须在 TPL_APPLICATION 下调用；未 Init 时为空操作。
**/
VOID LvglPortPoll (VOID);

/**
  反初始化，与 Init 反序：关事件泵 → 释放 display 与后备缓冲（须在
  lv_deinit 之前，lv_display_delete 走 LVGL 堆）→ lv_deinit() → 恢复
  ConOut 光标与文本模式（SetMode 复位，清除 LVGL 画面残留）。
  **前置条件**：调用方必须已先执行 LvglInputDeinit() 释放全部 indev，
  否则 lv_deinit 时 indev 读定时器仍引用已删除的 display（悬垂）。
  幂等：未初始化时直接返回 EFI_SUCCESS。
  注意：Deinit 会复位 ConOut 文本模式并清屏——之后若要回到 TUI，应用层
  须调 TuiInvalidate()（或重建 TuiScreen 状态）再重绘。
  @retval EFI_SUCCESS  已释放（含幂等空转）
**/
EFI_STATUS LvglPortDeinit (VOID);

/**
  读取当前 GOP 分辨率（LvglPortInit 时模式选择的结果）。
  未初始化/display 未建立时输出 0。供 LvglInputLib 的绝对指针坐标
  映射与应用布局使用。
  @param[out] Hor  水平像素数，可为 NULL
  @param[out] Ver  垂直像素数，可为 NULL
**/
VOID LvglPortGetResolution (UINT32 *Hor, UINT32 *Ver);

/**
  返回自 tick 标定起经过的毫秒数（UINT32 自然回绕 ~49.7 天，LVGL 的
  lv_tick_elaps 按无符号差值处理回绕，安全）。签名与 lv_tick_get_cb_t
  （uint32_t (*)(void)）兼容，由 LvglPortInit 内部经 lv_tick_set_cb 挂接；
  导出到契约供诊断/测试直接读取节拍源。
  未标定（LvglTickInit 未跑）时恒返回 0，绝不除零。
**/
UINT32 LvglTickGetMs (VOID);

/**
  查询 LVGL display 是否已就绪（GOP 定位成功且后备缓冲与 lv_display
  均已建立，DIRECT 或 PARTIAL 任一渲染路径都算就绪）。
  用途：应用在 LvglPortInit 失败（或未来支持"无显示降级"）时据此决定
  是否退回 TUI 菜单；也可在 Poll 循环前做防御性断言。
  @retval TRUE   display 可用
  @retval FALSE  未初始化或 display 建立失败
**/
BOOLEAN LvglPortDisplayReady (VOID);

#endif /* LVGL_PORT_H */

/** @file
  LvglPortLib 生命周期装配（S22）：tick → lv_init → lv_tick_set_cb → 内存自检
  → GOP display → 1ms 事件泵，以及与之严格反序的释放路径。

  本文件是移植层唯一的"顺序守卫"。以下每条顺序约束都来自实测结论（见
  .qwen/tmp/ref_README.md 与 Contract/LvglPort.h 头注释），调换即坏，改动前
  请先读懂注释：

  1) LvglTickInit() 必须最先：lv_init() 会经 LV_GLOBAL_INIT 把全局态清零，
     节拍源本身不依赖 LVGL 状态，但后续 lv_tick_set_cb 挂接的回调要能立即
     返回单调递增的毫秒值。
  2) lv_tick_set_cb() 必须在 lv_init() **之后**：同上，提前挂接会被清零，
     表现为 tick 永远为 0、LVGL 动画/重绘节拍冻结（不是崩溃，最难查）。
  3) lv_init() 内部会调用 lv_mem_init()（见 lvgl/src/lv_init.c），而
     LV_USE_STDLIB_MALLOC = LV_STDLIB_CUSTOM 时该符号由本库 MemAlloc.c 提供，
     因此**不要**在这里再调一次 lv_mem_init()。
  4) lv_mem_test() 紧随 lv_init()：内存钩子有缺陷时后续一切 LVGL 分配都不可信，
     按致命错误处理并回滚，让上层干净地降级回 TUI。
  5) GopDisplayInit() 在 lv_init() 之后（lv_display_create 依赖 LVGL 已初始化），
     并且必须在 LvglInputInit() 之前（indev 注册需要已存在 default display）——
     输入层由调用方（应用 glue）在本函数成功返回后自行装配。
  6) 事件泵最后创建：CreateEvent(EVT_TIMER) + SetTimer 周期 1ms，Poll 里
     WaitForEvent 唤醒。WaitForEvent 会把 TPL 降到通知级别，固件输入驱动
     （UsbBusDxe/ConSplitter）正是靠 TPL_NOTIFY 通知把按键/指针填进队列——
     用 Stall 轮询的循环永远收不到任何输入，这是整个 GUI 的承重墙。
     泵创建失败不致命：退化为 Stall(1ms)，显示与动画仍工作，仅输入失效，
     并在日志里明确记录降级（实机排障时一眼能看出来）。

  7) tick 接通自检紧跟 lv_tick_set_cb()：tick 冻结时 lv_display_create() 里
     的 lv_timer_ready() 仍会让重绘定时器跑出**第一帧**（lv_display_refr_timer
     结束时自行 pause，lv_timer_resume 又不重置 last_run），于是现场表现是
     "有画面、但永远停在第一帧"——比黑屏更难归因。自检用一次 Stall 量
     lv_tick_get() 的真实推进量，把"挂接是否生效/频率是否可信"变成日志里的
     数字；冻结默认致命（LVGL_PORT_TICK_VERIFY_FATAL=1 时退回 TUI），偏快只告警。
     详见 TickTimer.c 头注释的兜底链（标定失败的方向是**偏快**，不是偏慢）。

  幂等/回滚：Init 失败路径上已完成的步骤逐一撤销；重复 Init 返回
  EFI_ALREADY_STARTED；重复 Deinit 返回 EFI_SUCCESS。
**/

#include <Library/LvglLib.h>

#include "Contract/LvglPort.h"
#include "Contract/LogOps.h"
#include "LvglPortInternal.h"

#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>

/// 移植层已就绪（含 display 与事件泵状态）。
STATIC BOOLEAN   mPortReady       = FALSE;
/// 1ms 周期事件泵；NULL = 创建失败，Poll 退化为 Stall（输入会失效）。
STATIC EFI_EVENT mPumpEvent       = NULL;
/// 泵当前是否处于"无定时器驱动"的降级态（Init 建不起来，或运行期
/// WaitForEvent 失败）。仅用于诊断日志，不参与控制流。
STATIC BOOLEAN   mPumpDegraded    = FALSE;
/// WaitForEvent 失败日志的一次性抑制位：热路径禁 LOG（见 LogOps.h），
/// 但完全静默会让"输入莫名失灵"无法归因，故只在首次失败记一条。
/// 与 mPumpDegraded 分开：后者在 Init 期就可能是 TRUE，用它抑制会把
/// "运行期事件失效"这条关键证据吞掉。
STATIC BOOLEAN   mPumpWaitLogged  = FALSE;

/**
  LVGL 节拍回调适配。

  lv_tick_get_cb_t 是 `uint32_t (*)(void)`（lvgl/src/tick/lv_tick.h），
  LvglTickGetMs 的签名与之逐字相符，本函数只是把"挂接点"与契约导出符号
  解耦：契约头承诺 LvglTickGetMs 可被诊断/测试直接调用（EFIAPI 无关），
  而交给 LVGL 的函数指针必须是默认 C 调用约定，因此这里做一层薄封装。
**/
STATIC
UINT32
LvglTickCb (
  void
  )
{
  return LvglTickGetMs ();
}

/**
  撤销 Init 中已完成的步骤（与 Init 反序）。参数表示已推进到哪一步。
  内部使用，Init 的各失败分支调用。
**/
STATIC
VOID
PortRollback (
  UINTN  Stage
  )
{
  //
  // Stage：1=tick 已标定  2=lv_init 已完成  3=display 已建立  4=泵已创建
  //
  if (Stage >= 4) {
    if (mPumpEvent != NULL) {
      gBS->CloseEvent (mPumpEvent);
      mPumpEvent = NULL;
    }
  }

  if (Stage >= 3) {
    // display/后备缓冲的析构走 LVGL 堆，必须在 lv_deinit 之前。
    GopDisplayDeinit ();
  }

  if (Stage >= 2) {
    lv_deinit ();
  }

  mPortReady       = FALSE;
  mPumpDegraded    = FALSE;
  mPumpWaitLogged  = FALSE;
}

/**
  tick 接通自检（本文件头约束 7）。

  在 lv_tick_set_cb() 之后跑：Stall 一个已知时长，看 LVGL 自己的
  lv_tick_get() 推进了多少毫秒。这一步同时验证两件事，缺一不可：
    - **挂接生效**：若回调被 lv_global_init 的 memzero 抹掉（约束 2 的
      顺序写反），推进量恒 0；
    - **频率可信**：若 gBS->Stall 标定失败退到 1MHz 常量，推进量会是
      窗口毫秒数的成百倍（TickTimer.c 头注释）。

  判据：
    - 推进量 < LVGL_PORT_TICK_VERIFY_MIN_MS ⇒ tick 冻结 ⇒ 屏幕会永远停在
      第一帧（lv_display_create 里的 lv_timer_ready 保证至少画一次，
      lv_display_refr_timer 结束自行 pause，lv_timer_resume 又不重置
      last_run）。这种"有画面但不动"的状态最难归因，故默认致命，让上层
      干净退回 TUI（-DLVGL_PORT_TICK_VERIFY_FATAL=0 可放开做现场取证）。
    - 推进量 > LVGL_PORT_TICK_VERIFY_MAX_MS ⇒ 时钟跑快 ⇒ 每帧全量重绘 +
      按键自动重复，动画节奏失真但画面正常。**不致命**（退化的 GUI 仍比
      没有 GUI 好排查），只记 ERROR 级日志。

  @retval TRUE   tick 可用（可能偏快，已记日志）
  @retval FALSE  tick 冻结且 LVGL_PORT_TICK_VERIFY_FATAL 生效，调用方应回滚
**/
STATIC
BOOLEAN
LvglTickSelfCheck (
  VOID
  )
{
  uint32_t  Tick0;
  uint32_t  Tick1;
  UINT32    Advance;

  Tick0 = lv_tick_get ();
  gBS->Stall (LVGL_PORT_TICK_VERIFY_STALL_US);
  Tick1 = lv_tick_get ();

  // uint32 无符号差值：天然吸收 49.7 天回绕（本函数只在 Init 跑一次）。
  Advance = (UINT32)(Tick1 - Tick0);

  if (Advance < LVGL_PORT_TICK_VERIFY_MIN_MS) {
    LOG ("LVGLP", "tick FROZEN: %u ms advanced in %d us (calib=%a), gui would stick on frame 1",
         Advance, (INT32)LVGL_PORT_TICK_VERIFY_STALL_US,
         LvglTickCalibrated () ? "ok" : "fallback");
    DEBUG ((DEBUG_ERROR,
            "[LvglPort] lv_tick_get() advanced %u ms during a %d us stall -> tick hook "
            "is dead; LVGL timers never fire\n",
            Advance, (INT32)LVGL_PORT_TICK_VERIFY_STALL_US));
    return (BOOLEAN)(LVGL_PORT_TICK_VERIFY_FATAL == 0);
  }

  if (Advance > LVGL_PORT_TICK_VERIFY_MAX_MS) {
    LOG ("LVGLP", "tick runs FAST: %u ms advanced in %d us (calib=%a freq=%lu Hz)",
         Advance, (INT32)LVGL_PORT_TICK_VERIFY_STALL_US,
         LvglTickCalibrated () ? "ok" : "fallback", LvglTickGetFreqHz ());
    DEBUG ((DEBUG_WARN,
            "[LvglPort] lv_tick_get() advanced %u ms during a %d us stall -> LVGL timers "
            "expire every poll (full redraw + key auto-repeat)\n",
            Advance, (INT32)LVGL_PORT_TICK_VERIFY_STALL_US));
  } else {
    LOG ("LVGLP", "tick live: %u ms advanced in %d us", Advance,
         (INT32)LVGL_PORT_TICK_VERIFY_STALL_US);
  }

  return TRUE;
}

/**
  初始化 LVGL 移植层。顺序约束见本文件头注释 1)~7)。
**/
EFI_STATUS
LvglPortInit (
  VOID
  )
{
  EFI_STATUS  Status;
  lv_result_t LvResult;
  UINT32      Hor;
  UINT32      Ver;

  if (mPortReady) {
    return EFI_ALREADY_STARTED;
  }

  // 1) 节拍标定（含一次 100ms Stall，启动耗时可忽略）。
  LvglTickInit ();

  // 2) lv_init()：内部完成 LV_GLOBAL_INIT + lv_mem_init（本库 MemAlloc.c）。
  lv_init ();

  // 3) 挂 tick —— 必须晚于 lv_init（否则被 memzero，tick 冻结在 0）。
  lv_tick_set_cb (LvglTickCb);

  // 3b) 接通自检（约束 7）：冻结时立刻回滚，别让上层拿到"半条命"的 GUI。
  if (!LvglTickSelfCheck ()) {
    PortRollback (2);
    return EFI_DEVICE_ERROR;
  }

  // 4) 内存钩子自检：alloc/realloc 扩容/收缩三条路径 + 数据回读。
  LvResult = lv_mem_test ();
  if (LvResult != LV_RESULT_OK) {
    LOG ("LVGLP", "lv_mem_test failed (%d), abort port init", (INT32)LvResult);
    PortRollback (2);
    return EFI_DEVICE_ERROR;
  }

  // 5) GOP display（模式选择、后备缓冲、ConOut 光标关闭）。
  Status = GopDisplayInit ();
  if (EFI_ERROR (Status)) {
    LOG ("LVGLP", "GopDisplayInit failed: %r", Status);
    PortRollback (2);
    return Status;
  }

  // 6) 1ms 事件泵。通知函数为 NULL：WaitForEvent 唤醒即可，同时把 TPL
  //    降到通知级别，让固件输入驱动的排队通知真正派发出去。
  Status = gBS->CreateEvent (
                  EVT_TIMER,
                  TPL_CALLBACK,
                  NULL,
                  NULL,
                  &mPumpEvent
                  );
  if (EFI_ERROR (Status)) {
    LOG ("LVGLP", "pump CreateEvent failed: %r (degrade to Stall, input lost)", Status);
    mPumpEvent    = NULL;
    mPumpDegraded = TRUE;
  } else {
    Status = gBS->SetTimer (mPumpEvent, TimerPeriodic, LVGL_PORT_PUMP_PERIOD_100NS);
    if (EFI_ERROR (Status)) {
      // 定时器装不上就等于没有泵：关掉事件，走同一条 Stall 降级路径。
      LOG ("LVGLP", "pump SetTimer failed: %r (degrade to Stall, input lost)", Status);
      gBS->CloseEvent (mPumpEvent);
      mPumpEvent    = NULL;
      mPumpDegraded = TRUE;
    }
  }

  mPortReady = TRUE;
  GopDisplayGetResolution (&Hor, &Ver);
  LOG ("LVGLP", "port ready %ux%u pump=%a", Hor, Ver, mPumpDegraded ? "stall" : "timer");

  return EFI_SUCCESS;
}

/**
  主循环单次迭代：等一个泵周期，然后跑 LVGL 定时器（indev 读、重绘、flush）。
  见契约头约束：只能 in TPL_APPLICATION 调用。

  TPL 越界的防御手段（本函数返回 VOID、契约不允许 ASSERT，也无法在不改变
  中断屏蔽状态的前提下主动探测当前 TPL——RaiseTPL 反查是 UB，故用被动判据）：
    - 在 TPL_HIGH_LEVEL 下 WaitForEvent 按规范返回 EFI_UNSUPPORTED；
    - 在 TPL_NOTIFY/CALLBACK 下事件不会派发，表现为 WaitForEvent 永不返回
      （本函数无法自救，只能靠上层遵守约束）。
  两种情况都不让移植层卡死或崩溃：拿到错误码就退回 Stall，画面继续刷、
  输入失效，并把根因方向一次性写进日志。
**/
VOID
LvglPortPoll (
  VOID
  )
{
  EFI_STATUS  Status;
  UINTN       Fired;

  if (!mPortReady) {
    return;
  }

  if (mPumpEvent != NULL) {
    Status = gBS->WaitForEvent (1, &mPumpEvent, &Fired);
    if (EFI_ERROR (Status)) {
      //
      // 罕见：事件被固件/上层破坏。错误码即指纹——EFI_UNSUPPORTED 基本等价
      // 于"在 TPL_HIGH_LEVEL 下被调用"（契约违规），EFI_INVALID_PARAMETER 说明
      // 事件已被别处 CloseEvent。不致命：退回 Stall 维持显示节拍，输入失效。
      // 热路径禁 LOG（见 LogOps.h），故用一次性抑制位 mPumpWaitLogged。
      //
      if (!mPumpWaitLogged) {
        mPumpWaitLogged = TRUE;
        mPumpDegraded   = TRUE;
        LOG ("LVGLP", "WaitForEvent failed: %r (pump dead; check TPL_APPLICATION constraint), falling back to Stall, input lost", Status);
        DEBUG ((DEBUG_WARN,
                "[LvglPort] WaitForEvent returned %r -> event pump unusable, polling loop "
                "degrades to Stall (input notifications will not be dispatched)\n",
                Status));
      }

      gBS->Stall (1000);
    }
  } else {
    // 泵不可用的降级路径：显示仍工作，输入收不到（Init 时已记日志）。
    gBS->Stall (1000);
  }

  lv_timer_handler ();
}

/**
  反初始化。与 Init 反序：关泵 → 释放 display/缓冲 → lv_deinit → 复位文本控制台。
  调用方必须已先释放全部 indev（见契约头前置条件）。
**/
EFI_STATUS
LvglPortDeinit (
  VOID
  )
{
  if (!mPortReady) {
    return EFI_SUCCESS;
  }

  if (mPumpEvent != NULL) {
    // SetTimer 停止可省：CloseEvent 会一并注销定时器。
    gBS->CloseEvent (mPumpEvent);
    mPumpEvent = NULL;
  }

  // GopDisplayDeinit 内含 lv_display_delete（走 LVGL 堆）与 ConOut 复位，
  // 必须在 lv_deinit 之前完成。
  GopDisplayDeinit ();

  lv_deinit ();

  mPortReady       = FALSE;
  mPumpDegraded    = FALSE;
  mPumpWaitLogged  = FALSE;

  LOG ("LVGLP", "port deinit, text console restored");

  return EFI_SUCCESS;
}

/**
  读取当前 GOP 分辨率（供输入层坐标映射与应用布局）。
**/
VOID
LvglPortGetResolution (
  UINT32  *Hor,
  UINT32  *Ver
  )
{
  GopDisplayGetResolution (Hor, Ver);
}

/**
  display 是否已建立（应用据此决定图形界面还是退回 TUI）。
**/
BOOLEAN
LvglPortDisplayReady (
  VOID
  )
{
  return mPortReady && GopDisplayReady ();
}

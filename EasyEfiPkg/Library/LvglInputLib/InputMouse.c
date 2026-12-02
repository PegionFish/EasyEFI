/** @file
  LvglInputLib 装配 + 鼠标输入驱动（S22/S3）：
  - 对外契约（LvglInputInit/Deinit/LvglMouseAvailable/LvglMouseGetIndev）
    在本文件实现——装配顺序守卫集中于此（键盘侧内部函数在
    InputKeyboard.c，见文件尾 LvglInputInit 的注释）。
  - 鼠标：EFI_ABSOLUTE_POINTER_PROTOCOL（首选）/ EFI_SIMPLE_POINTER_PROTOCOL
    （兜底）→ LVGL LV_INDEV_TYPE_POINTER indev，并挂载自带箭头光标
    （CursorArrow.c）。

  坐标映射
  --------
  绝对模式（已定论事实，勿改公式）：
      x = (CurrentX - MinX) * 屏宽 / (MaxX - MinX + 1)
  OVMF 的 UsbMouseAbsolutePointerDxe 把 usb-mouse 适配成 0..1024 绝对
  窗口（初始居中），MinX=0/MaxX=1023 时分母即 MaxX+1，CurrentX 取满
  MaxX 时结果落在 Width-1，天然无越界；Min/Max 非 0 的设备同样正确。
  MaxX<MinX（异常固件）退化为屏宽中点。CurrentX<MinX 钳到 0。
  绝对设备"从未上报过状态"时（GetState 恒 NOT_READY）光标先放屏幕
  中心——不依赖 LVGL 内部 last_raw_point 的 0 初值（贴左上角既难看
  又易被误判为映射坏了）。
  相对模式：从屏幕中心起累加，counts-per-pixel = max(1, Resolution/16)
  （EDK2 UsbMouseDxe/Ps2MouseDxe 的 Resolution 为 8/4，两者都退化为
  1 count = 1px，与先例项目 QEMU/OVMF 实测一致），跨回调保留亚像素
  余数（高分辨率设备连续 1-count 微动不因逐次整除舍入永久丢失），
  累加值钳制在 [0, W-1]/[0, H-1]。

  多实例加固（ConSplitter 骗人问题）
  ----------------------------------
  ConSplitter 会提供"协议存在但永远读不到物理输入"的虚拟聚合实例
  （其 AbsolutePointer MaxX=MaxY=0x10000 且 GetState 恒 EFI_NOT_READY），
  LocateProtocol 只回第一个句柄、可能误中它。OpenBestPointerInstance
  遍历 LocateHandleBuffer 全部句柄，优先挑**同时装有 DevicePath 协议**
  的实例（真实设备子句柄按 UEFI 驱动模型必有设备路径，虚拟聚合句柄
  不是设备、没有）；全无设备路径才退回句柄 0 并 LOG 警告。MouseInit
  对两类协议各探一遍，按"真实 Absolute → 真实 Simple → 兜底 Absolute
  → 兜底 Simple"择一，避免 ConSplitter 虚拟 Absolute 抢占真实 USB
  相对鼠标。

  GetState/按键缓存
  -----------------
  两种指针协议 GetState 在状态自上次调用起无变化时返回 EFI_NOT_READY
  （UEFI 规范语义），因此按键状态缓存在 mPressed：NOT_READY/DEVICE_ERROR
  沿用缓存值，只在成功读到新状态时更新。绝对模式下 OVMF usb-mouse 的
  ActiveButtons bit0（EFI_ABSP_TouchActive，触屏语义"触点激活"）即 USB
  HID 报告左键位（UsbMouseAbsolutePointerDxe 直接搬运 Data[0]&7），鼠标
  语义下等价"左键按下"→ LV_INDEV_STATE_PRESSED。

  热路径纪律：MouseReadCb 无 LOG/DEBUG（逐帧回调，LogLib 写盘会拖垮
  UI）；埋点只在 MouseInit/LvglInputInit 的决策点。
**/

#include <Library/LvglLib.h>

#include "Contract/LvglInput.h"
#include "Contract/LvglPort.h"
#include "Contract/LogOps.h"
#include "CursorArrow.h"

#include <Uefi.h>
#include <Protocol/AbsolutePointer.h>
#include <Protocol/DevicePath.h>
#include <Protocol/SimplePointer.h>
#include <Protocol/GraphicsOutput.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/DebugLib.h>

//
// InputKeyboard.c 提供的内部接口（与先例 LvglUefiPort.c 的内部声明块
// 同构；不走契约头，避免键盘实现细节泄漏给消费方）。
//
EFI_STATUS  KbdInit  (VOID);
VOID        KbdDeinit (VOID);

STATIC EFI_ABSOLUTE_POINTER_PROTOCOL  *mAbs;        ///< 首选：绝对坐标
STATIC EFI_SIMPLE_POINTER_PROTOCOL    *mSimple;     ///< 兜底：相对位移
STATIC lv_indev_t                     *mMouseIndev; ///< POINTER indev
STATIC lv_obj_t                       *mCursorObj;  ///< 光标 image 对象
STATIC BOOLEAN                        mPressed;     ///< GetState 无变化时的按键缓存
STATIC INT32                          mPosX;        ///< 上报给 LVGL 的屏幕坐标（两种模式共用）
STATIC INT32                          mPosY;
STATIC INT64                          mRemainderX;  ///< 相对模式亚像素余数
STATIC INT64                          mRemainderY;
STATIC UINT32                         mHor;         ///< 分辨率快照（Init 时取）
STATIC UINT32                         mVer;
STATIC BOOLEAN                        mMouseReady;
STATIC BOOLEAN                        mInputReady;  ///< LvglInputInit 幂等守卫

typedef enum {
  PointerSourceNone,
  PointerSourceDevicePath,        ///< 带设备路径 → 真实硬件实例
  PointerSourceFallbackHandle0    ///< 只有虚拟聚合句柄（ConSplitter 嫌疑）
} POINTER_SOURCE;

/** 选中实例来源的诊断字符串（仅初始化日志用）。 */
STATIC
CONST CHAR8 *
PointerSourceName (
  IN POINTER_SOURCE  Source
  )
{
  switch (Source) {
    case PointerSourceDevicePath:
      return "device-path";
    case PointerSourceFallbackHandle0:
      return "fallback-handle0";
    default:
      return "none";
  }
}

/**
  读取屏幕分辨率快照：契约 LvglPortGetResolution 优先；万一返回 0
  （不应发生：本函数只在 LvglPortInit 成功后被调）再直查 GOP 兜底，
  只为诊断与初始定位，不参与逐帧映射。
**/
STATIC
VOID
InputGetScreenSize (
  OUT UINT32  *Hor,
  OUT UINT32  *Ver
  )
{
  EFI_STATUS                   Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop;

  LvglPortGetResolution (Hor, Ver);
  if ((*Hor != 0) && (*Ver != 0)) {
    return;
  }

  Gop = NULL;
  if ((gST != NULL) && (gST->ConsoleOutHandle != NULL)) {
    Status = gBS->HandleProtocol (
                    gST->ConsoleOutHandle,
                    &gEfiGraphicsOutputProtocolGuid,
                    (VOID **)&Gop
                    );
    if (EFI_ERROR (Status)) {
      Gop = NULL;
    }
  }

  if (Gop == NULL) {
    Status = gBS->LocateProtocol (
                    &gEfiGraphicsOutputProtocolGuid,
                    NULL,
                    (VOID **)&Gop
                    );
    if (EFI_ERROR (Status)) {
      Gop = NULL;
    }
  }

  if ((Gop != NULL) && (Gop->Mode != NULL) && (Gop->Mode->Info != NULL)) {
    *Hor = Gop->Mode->Info->HorizontalResolution;
    *Ver = Gop->Mode->Info->VerticalResolution;
  }
}

/**
  SimplePointer 设备 counts → 像素增量，跨回调保留余数。
  Resolution==0 表示该轴不存在（UEFI 规范），恒 0 位移只留按键。
**/
STATIC
INT32
ScaleSimpleDelta (
  IN     INT32   Delta,
  IN     UINT64  Resolution,
  IN OUT INT64   *Remainder
  )
{
  INT64  CountsPerPixel;
  INT64  Total;

  if (Resolution == 0) {
    *Remainder = 0;
    return 0;
  }

  CountsPerPixel = (INT64)(Resolution / 16U);
  if (CountsPerPixel <= 0) {
    CountsPerPixel = 1;
  }

  Total      = *Remainder + (INT64)Delta;
  *Remainder = Total % CountsPerPixel;
  return (INT32)(Total / CountsPerPixel);
}

/** 钳制到 [0, Size-1]；Size==0（display 异常）恒 0。 */
STATIC
INT32
ClampAxis (
  IN INT64   Value,
  IN UINT32  Size
  )
{
  INT64  Maximum;

  if ((Size == 0) || (Value <= 0)) {
    return 0;
  }

  Maximum = (INT64)Size - 1;
  if (Value >= Maximum) {
    return (INT32)Maximum;
  }

  return (INT32)Value;
}

/**
  LVGL pointer indev 读回调（热路径，零日志）。
  位置/按键全部来自本模块持久状态（mPosX/mPosY/mPressed）：绝对模式
  不依赖 LVGL 预填的 last_raw_point（初值 0 会把光标摁在左上角），
  相对模式更是必须自己积分。NOT_READY/DEVICE_ERROR 沿用缓存，语义
  "状态没变"正合 LVGL 每周期重读模型的胃口。
**/
STATIC
VOID
MouseReadCb (
  lv_indev_t      *Indev,
  lv_indev_data_t *Data
  )
{
  EFI_STATUS  Status;

  (VOID)Indev;

  if (mAbs != NULL) {
    EFI_ABSOLUTE_POINTER_STATE  State;
    UINT64                      MinX;
    UINT64                      MinY;
    UINT64                      RangeX;
    UINT64                      RangeY;

    Status = mAbs->GetState (mAbs, &State);
    if (!EFI_ERROR (Status)) {
      MinX = mAbs->Mode->AbsoluteMinimumX;
      MinY = mAbs->Mode->AbsoluteMinimumY;

      if (mAbs->Mode->AbsoluteMaxX >= MinX) {
        RangeX = mAbs->Mode->AbsoluteMaxX - MinX + 1;
      } else {
        RangeX = 0;   // 异常域：当作无该轴
      }

      if (mAbs->Mode->AbsoluteMaxY >= MinY) {
        RangeY = mAbs->Mode->AbsoluteMaxY - MinY + 1;
      } else {
        RangeY = 0;
      }

      if ((RangeX != 0) && (mHor != 0)) {
        UINT64  Raw = (State.CurrentX > MinX) ? (State.CurrentX - MinX) : 0;
        mPosX = ClampAxis ((INT64)((Raw * mHor) / RangeX), mHor);
      }

      if ((RangeY != 0) && (mVer != 0)) {
        UINT64  Raw = (State.CurrentY > MinY) ? (State.CurrentY - MinY) : 0;
        mPosY = ClampAxis ((INT64)((Raw * mVer) / RangeY), mVer);
      }

      mPressed = ((State.ActiveButtons & EFI_ABSP_TouchActive) != 0);
    }
    // EFI_NOT_READY：坐标与按键沿用上面的持久缓存。
  } else if (mSimple != NULL) {
    EFI_SIMPLE_POINTER_STATE  State;
    INT32                     DeltaX;
    INT32                     DeltaY;

    Status = mSimple->GetState (mSimple, &State);
    if (!EFI_ERROR (Status)) {
      mPressed = State.LeftButton ? TRUE : FALSE;

      DeltaX = ScaleSimpleDelta (
                 State.RelativeMovementX,
                 mSimple->Mode->ResolutionX,
                 &mRemainderX
                 );
      DeltaY = ScaleSimpleDelta (
                 State.RelativeMovementY,
                 mSimple->Mode->ResolutionY,
                 &mRemainderY
                 );

      mPosX = ClampAxis ((INT64)mPosX + DeltaX, mHor);
      mPosY = ClampAxis ((INT64)mPosY + DeltaY, mVer);
    }
  }

  Data->point.x         = mPosX;
  Data->point.y         = mPosY;
  Data->state           = mPressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
  Data->continue_reading = FALSE;
}

/**
  遍历 ProtocolGuid 全部句柄，优先打开带 DevicePath 的实例（真实设备），
  全无设备路径时退回句柄 0（保持单实例固件的原行为）。
  GET_PROTOCOL + AgentHandle=NULL：只读消费，不进驱动模型绑定。
  @retval EFI_SUCCESS    打开某实例（Interface/Source 有效）
  @retval EFI_NOT_FOUND  无任何实例，或全部 OpenProtocol 失败
**/
STATIC
EFI_STATUS
OpenBestPointerInstance (
  IN  EFI_GUID       *ProtocolGuid,
  OUT VOID           **Interface,
  OUT POINTER_SOURCE *Source
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  *Handles;
  UINTN       HandleCount;
  UINTN       Index;

  *Interface = NULL;
  *Source    = PointerSourceNone;
  Handles    = NULL;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  ProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (EFI_ERROR (Status)) {
    return EFI_NOT_FOUND;
  }

  if (HandleCount == 0) {
    // 规范未禁止"成功但零句柄"返回；Handles[0] 兜底路径会越界，先挡。
    FreePool (Handles);
    return EFI_NOT_FOUND;
  }

  //
  // 第一遍：真实设备（有 DevicePath）。OpenProtocol 失败时固件对
  // Interface 的输出无规范保证，每轮先显式清零再判 NULL。
  //
  for (Index = 0; Index < HandleCount; Index++) {
    VOID  *DevicePath;

    if (EFI_ERROR (gBS->HandleProtocol (
                         Handles[Index],
                         &gEfiDevicePathProtocolGuid,
                         &DevicePath
                         )))
    {
      continue;
    }

    *Interface = NULL;
    Status = gBS->OpenProtocol (
                    Handles[Index],
                    ProtocolGuid,
                    Interface,
                    NULL,
                    NULL,
                    EFI_OPEN_PROTOCOL_GET_PROTOCOL
                    );
    if (!EFI_ERROR (Status) && (*Interface != NULL)) {
      *Source = PointerSourceDevicePath;
      break;
    }

    *Interface = NULL;
  }

  //
  // 第二遍（兜底）：全无设备路径 → 句柄 0。可能是 ConSplitter 虚拟
  // 实例；调用方据此打 WARN 留取证痕迹。虚拟实例的坏情形只是
  // "GetState 永远 NOT_READY → 光标停在中心不动"，不产生错误事件。
  //
  if (*Interface == NULL) {
    Status = gBS->OpenProtocol (
                    Handles[0],
                    ProtocolGuid,
                    Interface,
                    NULL,
                    NULL,
                    EFI_OPEN_PROTOCOL_GET_PROTOCOL
                    );
    if (!EFI_ERROR (Status) && (*Interface != NULL)) {
      *Source = PointerSourceFallbackHandle0;
    } else {
      *Interface = NULL;
    }
  }

  FreePool (Handles);
  return (*Interface != NULL) ? EFI_SUCCESS : EFI_NOT_FOUND;
}

/**
  创建并挂载箭头光标 image 对象（LvglInputInit 流程内、display 已就绪时
  调用）。lv_indev_set_cursor 会把对象重挂到 display 的 sys layer 并每帧
  移到当前指针坐标，且自动摘掉 CLICKABLE/加 FLOATING——这里只需创建 +
  set_src + 交给 indev。失败不致命：无光标鼠标仍可用（触屏/调试场景）。
**/
STATIC
VOID
MouseCursorMount (
  VOID
  )
{
  lv_obj_t  *Screen;

  Screen = lv_screen_active ();
  if (Screen == NULL) {
    LOG ("LVGLI", "no active screen, cursor skipped");
    return;
  }

  mCursorObj = lv_image_create (Screen);
  if (mCursorObj == NULL) {
    LOG ("LVGLI", "cursor object alloc failed, mouse without cursor");
    DEBUG ((DEBUG_WARN, "[LvglInput] cursor create failed\n"));
    return;
  }

  lv_image_set_src (mCursorObj, (CONST void *)CursorArrowGetDsc ());
  lv_indev_set_cursor (mMouseIndev, mCursorObj);
}

/**
  鼠标 indev 初始化（由 LvglInputInit 装配调用）。协议探测 + 跨协议择优
  + indev 注册 + 光标挂载。
  @retval EFI_SUCCESS           POINTER indev 就绪（绝对或相对之一）
  @retval EFI_UNSUPPORTED       两种指针协议都定位不到（非致命）
  @retval EFI_OUT_OF_RESOURCES  lv_indev_create 失败（LVGL 堆）
**/
STATIC
EFI_STATUS
MouseInit (
  VOID
  )
{
  EFI_STATUS                    Status;
  EFI_ABSOLUTE_POINTER_PROTOCOL *AbsCandidate;
  EFI_SIMPLE_POINTER_PROTOCOL   *SimpleCandidate;
  POINTER_SOURCE                AbsSource;
  POINTER_SOURCE                SimpleSource;
  POINTER_SOURCE                SelectedSource;

  mAbs            = NULL;
  mSimple         = NULL;
  mMouseIndev     = NULL;
  mCursorObj      = NULL;
  mPressed        = FALSE;
  mMouseReady     = FALSE;
  AbsCandidate    = NULL;
  SimpleCandidate = NULL;

  OpenBestPointerInstance (
    &gEfiAbsolutePointerProtocolGuid,
    (VOID **)&AbsCandidate,
    &AbsSource
    );
  if ((AbsCandidate != NULL) && (AbsCandidate->Mode == NULL)) {
    // 规范保证协议带 Mode；异常固件防御性判空——无 Mode 无法做坐标域，
    // 按"没有绝对指针"处理继续兜底。
    DEBUG ((DEBUG_WARN, "[LvglInput] AbsolutePointer with NULL Mode, ignored\n"));
    AbsCandidate = NULL;
    AbsSource    = PointerSourceNone;
  }

  OpenBestPointerInstance (
    &gEfiSimplePointerProtocolGuid,
    (VOID **)&SimpleCandidate,
    &SimpleSource
    );
  if ((SimpleCandidate != NULL) && (SimpleCandidate->Mode == NULL)) {
    DEBUG ((DEBUG_WARN, "[LvglInput] SimplePointer with NULL Mode, ignored\n"));
    SimpleCandidate = NULL;
    SimpleSource    = PointerSourceNone;
  }

  //
  // 跨协议择优（已定论顺序，勿调换）：真实 Absolute → 真实 Simple →
  // 兜底 Absolute → 兜底 Simple。关键在第二级：ConSplitter 虚拟
  // Absolute（无设备路径）不得压住带设备路径的真实 USB 相对鼠标。
  //
  if ((AbsCandidate != NULL) && (AbsSource == PointerSourceDevicePath)) {
    mAbs           = AbsCandidate;
    SelectedSource = AbsSource;
  } else if ((SimpleCandidate != NULL) && (SimpleSource == PointerSourceDevicePath)) {
    mSimple        = SimpleCandidate;
    SelectedSource = SimpleSource;
  } else if (AbsCandidate != NULL) {
    mAbs           = AbsCandidate;
    SelectedSource = AbsSource;
  } else if (SimpleCandidate != NULL) {
    mSimple        = SimpleCandidate;
    SelectedSource = SimpleSource;
  } else {
    LOG ("LVGLI", "mouse: no AbsolutePointer/SimplePointer found");
    DEBUG ((DEBUG_WARN, "[LvglInput] no pointer protocol found\n"));
    return EFI_UNSUPPORTED;
  }

  if (SelectedSource == PointerSourceFallbackHandle0) {
    LOG ("LVGLI", "mouse: selected instance has no device path (ConSplitter virtual?)");
    DEBUG ((DEBUG_WARN, "[LvglInput] pointer instance without device path\n"));
  }

  InputGetScreenSize (&mHor, &mVer);
  mPosX = (INT32)(mHor / 2U);   // 两种模式都从屏幕中心起步
  mPosY = (INT32)(mVer / 2U);
  mRemainderX = 0;
  mRemainderY = 0;

  if (mAbs != NULL) {
    LOG ("LVGLI", "mouse: AbsolutePointer (%a) max=%ux%u",
         PointerSourceName (SelectedSource),
         (UINT32)mAbs->Mode->AbsoluteMaxX,
         (UINT32)mAbs->Mode->AbsoluteMaxY);
  } else {
    LOG ("LVGLI", "mouse: SimplePointer (%a) res=%ux%u relative-only",
         PointerSourceName (SelectedSource),
         (UINT32)mSimple->Mode->ResolutionX,
         (UINT32)mSimple->Mode->ResolutionY);
    if ((mSimple->Mode->ResolutionX == 0) && (mSimple->Mode->ResolutionY == 0)) {
      LOG ("LVGLI", "mouse: SimplePointer has no X/Y axis, buttons only");
    }
  }

  mMouseIndev = lv_indev_create ();
  if (mMouseIndev == NULL) {
    mAbs        = NULL;
    mSimple     = NULL;
    mHor        = 0;
    mVer        = 0;
    return EFI_OUT_OF_RESOURCES;
  }

  lv_indev_set_type (mMouseIndev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb (mMouseIndev, MouseReadCb);
  MouseCursorMount ();

  mMouseReady = TRUE;
  return EFI_SUCCESS;
}

/** 鼠标 indev/光标释放（LvglInputDeinit 内调用）。幂等。
  先删 indev（其 cursor 字段随 indev 消亡），再删光标对象——对象挂在
  display sys layer，必须赶在 lv_display_delete（LvglPortDeinit 内）
  之前显式释放，避免 sys layer 析构顺序上的悬垂引用。 */
STATIC
VOID
MouseShutdown (
  VOID
  )
{
  if (mMouseIndev != NULL) {
    lv_indev_delete (mMouseIndev);
    mMouseIndev = NULL;
  }

  if (mCursorObj != NULL) {
    lv_obj_delete (mCursorObj);
    mCursorObj = NULL;
  }

  mAbs        = NULL;
  mSimple     = NULL;
  mPressed    = FALSE;
  mPosX       = 0;
  mPosY       = 0;
  mRemainderX = 0;
  mRemainderY = 0;
  mHor        = 0;
  mVer        = 0;
  mMouseReady = FALSE;
}

/*** ---- 契约装配（顺序守卫；签名与 Contract/LvglInput.h 一致） ---- ***/

/**
  初始化输入层：先鼠标（决定 LvglMouseAvailable，键盘 read_cb 的降级
  导航策略依赖它），后键盘。两者对"设备缺失"都只告警；仅 LVGL 堆
  耗尽（OUT_OF_RESOURCES）视为致命并回滚——那意味着移植层内存钩子
  不可信，继续跑会踩内存。
**/
EFI_STATUS
LvglInputInit (
  VOID
  )
{
  EFI_STATUS  MouseStatus;
  EFI_STATUS  KbdStatus;

  if (mInputReady) {
    return EFI_ALREADY_STARTED;
  }

  //
  // 装配顺序守卫：indev 读定时器与派发目标都挂在 display 上，
  // LvglPortInit 未成功时注册 indev = 静默死路（LVGL 只 WARN 一次）。
  //
  if (!LvglPortDisplayReady ()) {
    LOG ("LVGLI", "LvglInputInit before LvglPortInit/display ready -> NOT_READY");
    return EFI_NOT_READY;
  }

  MouseStatus = MouseInit ();
  if ((MouseStatus == EFI_OUT_OF_RESOURCES) && (mMouseIndev == NULL)) {
    LOG ("LVGLI", "mouse indev OOM, abort input init");
    return EFI_OUT_OF_RESOURCES;
  }

  KbdStatus = KbdInit ();
  if (KbdStatus == EFI_OUT_OF_RESOURCES) {
    // 键盘 indev/group 建不起来：回滚鼠标，整体失败（内存钩子不可信）。
    LOG ("LVGLI", "keyboard indev OOM, rollback mouse");
    MouseShutdown ();
    return EFI_OUT_OF_RESOURCES;
  }

  mInputReady = TRUE;
  LOG ("LVGLI", "input ready kbd=%a mouse=%a",
       EFI_ERROR (KbdStatus) ? "absent" : "ok",
       EFI_ERROR (MouseStatus) ? "absent" : (mMouseReady ? "ok" : "absent"));

  // 外设缺失非致命（契约）：只有 OOM 才向上报错，已在上面处理。
  return EFI_SUCCESS;
}

/**
  反初始化：本库 indev/光标/group 必须先于 LvglPortDeinit 摘除
  （见契约头装配顺序注释；lv_deinit 后这些 LVGL 对象全部悬垂）。
**/
VOID
LvglInputDeinit (
  VOID
  )
{
  if (!mInputReady) {
    return;
  }

  MouseShutdown ();
  KbdDeinit ();

  mInputReady = FALSE;
  LOG ("LVGLI", "input deinit done");
}

/** 契约：鼠标 pointer indev 是否可用。 */
BOOLEAN
LvglMouseAvailable (
  VOID
  )
{
  return mMouseReady;
}

/** 契约：鼠标 indev 句柄（void* 化 lv_indev_t*），未注册返回 NULL。 */
VOID *
LvglMouseGetIndev (
  VOID
  )
{
  return (VOID *)mMouseIndev;
}

/** @file
  LVGL 的 GOP 显示驱动：定位 GraphicsOutput、可读优先选模式、创建
  lv_display 与后备缓冲、脏区 Blt 提交；并处理与固件 GraphicsConsole
  的"抢屏"共存（光标关闭/恢复、deinit 复位文本控制台）。

  色彩格式（零像素转换的依据，先例项目实机取证结论）
  --------------------------------------------------
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL 的内存字节序恒为 B,G,R,X（结构体字段依次
  Blue/Green/Red/Reserved）。LVGL v9.2.2 可渲染的 32bit 格式只有
  ARGB8888/XRGB8888（不存在 XBGR8888）；其 lv_color32_t 按内存地址从低到
  高排列为 {blue, green, red, alpha}，XRGB8888 表示忽略 alpha 字节——内存
  字节序同样是 B,G,R,X，与 BLT_PIXEL 逐字节吻合。因此后备缓冲按
  LV_COLOR_FORMAT_XRGB8888 原生渲染后可直接交 Gop->Blt，零逐像素转换
  （1080p 全屏提交 ~830 万像素，转换开销不可接受）。LV_COLOR_DEPTH=32 时
  XRGB8888 也正是 LVGL 的 NATIVE 格式，软件渲染器原生输出。
  PixelBitMask 模式（变位宽通道，如 30bit HDR）无法对应固定的 BGRX8888
  渲染契约，直接拒绝（EFI_UNSUPPORTED）。PixelRedGreenBlue /
  PixelBlueGreenRed / PixelBltOnly 都可接受：本驱动只经 Gop->Blt 提交，
  Blt 源恒为 BLT_PIXEL 格式，硬件排布差异由 Blt 内部消化；PixelBltOnly
  只是禁止 CPU 直访显存，而我们从不直访。

  渲染模式（DIRECT 为主，PARTIAL 降级）
  ------------------------------------
  默认 LV_DISPLAY_RENDER_MODE_DIRECT + 单块整屏后备缓冲：LVGL 只把脏区
  渲染到缓冲的绝对坐标处，flush 也只按脏区提交——菜单/编辑器场景（光标
  闪烁、单行改动）渲染量与 Blt 流量都远小于 FULL 模式。
  内存预算（4 字节/像素）：
    - 1080p (1920x1080)：8,294,400 B ≈ 7.9 MiB
    - 4K    (3840x2160)：33,177,600 B ≈ 31.6 MiB
    - 8K    (7680x4320)：132,710,400 B ≈ 126.6 MiB（DXE 堆通常吃不下，
      自然落入 PARTIAL 降级）
  整屏缓冲分配失败时运行时自动降级 PARTIAL + 1/10 屏双缓冲：
    - 1080p：2 x 829,440 B ≈ 1.6 MiB
    - 4K：   2 x 3,317,760 B ≈ 6.4 MiB
  也可用编译期开关 LVGL_PORT_RENDER_PARTIAL=1 直接选 PARTIAL（见
  LvglPortInternal.h；默认 DIRECT）。

  flush 回调的几何（两种模式不同，务必分清）
  ------------------------------------------
  DIRECT：px_map 恒指向整屏缓冲起点，area 为绝对屏幕坐标 → Blt 源起点
    = px_map + (area->y1 * mHor + area->x1) * 4，Delta = 整屏行跨距
    mHor * 4（不是脏区宽 * 4）。成立前提 LV_DRAW_BUF_STRIDE_ALIGN == 1
    （lv_conf 默认值，LvglLib 组维护）：LVGL 不为行跨距插对齐填充。
  PARTIAL：px_map 指向当前分片缓冲起点，脏区已渲染在分片 (0,0) 处 →
    源起点 = px_map，Delta = 脏区宽 * 4（同一 stride-align 前提）。
  Blt 失败也必须 lv_display_flush_ready()，否则 LVGL 刷新状态机停摆
  （后续帧永不再 flush，表现为画面冻结）。flush 路径禁止 LOG 埋点
  （每条日志写 NTFS 并 Flush，逐帧埋点会拖垮 UI），只走 DEBUG_WARN。

  与固件 GraphicsConsole 的抢屏共存
  ---------------------------------
  我们在 GraphicsConsole 正在使用的**同一 GOP 实例**上直绘（Blt 覆盖其
  帧缓冲），因此 init 时**不需要**动 ConOut 的文本模式（ConOut->SetMode）：
  文本画面随即被 LVGL 首帧覆盖；唯一必须做的是关掉 ConOut 光标，否则
  固件会持续在 GUI 上闪一个文本光标（GraphicsConsole 的光标闪烁定时器
  仍会 Blt）。文本控制台只在 deinit（以及应用启动子镜像前）需要复位：
  ConOut->SetMode(当前模式) 让 GraphicsConsole 重新编程 GOP 并清屏，
  顺带消除"我们改过 GOP 模式导致 GraphicsConsole 行列几何过期"的不一致
  ——GOP SetMode 后 GraphicsConsole 并不知情，其 Mode->Columns/Rows 仍是
  旧分辨率推导值；GUI 期间屏幕归 LVGL 独占所以无害，复位后文本侧自洽。

  模式选择（与 TuiScreenLib S19 的 4K 可读优先策略同语义）
  --------------------------------------------------------
  高分屏固件常把最大分辨率当默认，固定像素尺寸的 LVGL 字体在 4K 上
  只剩几分之一视觉大小（AGENTS.md 已知风险"高分屏字形"问题同源）。
  故：优先取满足 >= LVGL_PORT_MIN_HOR x LVGL_PORT_MIN_VER (1280x800，
  UI 布局设计基线) 的**最小面积**模式；没有达标模式（小屏/异常固件）
  才退回**面积最大**模式。目标即当前模式时不 SetMode（QEMU 1280x800
  取证零扰动的关键）；SetMode 失败保持当前模式（UEFI 规范保证失败不改
  当前模式），自然降级。
**/

#include <Library/LvglLib.h>

#include "Contract/LvglPort.h"
#include "Contract/LogOps.h"
#include "LvglPortInternal.h"

#include <Uefi.h>
#include <Protocol/GraphicsOutput.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/DebugLib.h>

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL  *mGop;               ///< 目标 GOP 实例
STATIC lv_display_t                  *mDisp;              ///< LVGL display
STATIC UINT8                         *mBuf1;              ///< 后备缓冲 1
STATIC UINT8                         *mBuf2;              ///< PARTIAL 双缓冲 2（DIRECT 恒 NULL）
STATIC UINT32                        mHor;                ///< 水平分辨率（像素）
STATIC UINT32                        mVer;                ///< 垂直分辨率（像素）
STATIC BOOLEAN                       mPartial;            ///< TRUE = PARTIAL 渲染路径
STATIC BOOLEAN                       mModeChanged;        ///< 我们执行过 Gop->SetMode（deinit 复位依据）
STATIC BOOLEAN                       mCursorSaved;        ///< 已记录 ConOut 原光标可见性
STATIC BOOLEAN                       mCursorWasVisible;   ///< ConOut 原光标可见性

/**
  复位文本控制台：ConOut->SetMode(当前模式) + 恢复光标可见性。
  SetMode(当前模式) 是 UEFI 合法调用，GraphicsConsole 借此重新编程 GOP、
  清屏并重建行列几何——既擦掉 LVGL 画面残留，也消除 GOP 模式被我们改动
  后的状态漂移。deinit 与"init 失败但已改过 GOP 模式"两条路径共用。
**/
STATIC
VOID
GopConOutReset (
  VOID
  )
{
  if ((gST == NULL) || (gST->ConOut == NULL)) {
    return;
  }

  if (gST->ConOut->Mode != NULL) {
    gST->ConOut->SetMode (gST->ConOut, gST->ConOut->Mode->Mode);
  }

  if (mCursorSaved) {
    gST->ConOut->EnableCursor (gST->ConOut, mCursorWasVisible);
    mCursorSaved = FALSE;
  }
}

/**
  LVGL flush 回调：把脏区经 Gop->Blt(BufferToVideo) 提交到屏幕。
  几何计算按渲染模式分流（见文件头）。Blt 同步返回，随后必须
  lv_display_flush_ready() 释放 LVGL 刷新状态机——失败也不例外。
**/
STATIC
VOID
GopFlushCb (
  lv_display_t    *disp,
  const lv_area_t *area,
  uint8_t         *px_map
  )
{
  EFI_STATUS  Status;
  UINTN       Width;
  UINTN       Height;
  UINT8       *Src;
  UINTN       Delta;

  Width  = (UINTN)(area->x2 - area->x1 + 1);
  Height = (UINTN)(area->y2 - area->y1 + 1);

  if (mPartial) {
    //
    // PARTIAL：脏区已渲染在分片缓冲 (0,0) 处，行距 = 脏区宽 * 4
    // （LV_DRAW_BUF_STRIDE_ALIGN == 1 前提，见文件头）。
    //
    Src   = px_map;
    Delta = Width * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL);
  } else {
    //
    // DIRECT：px_map 是整屏缓冲起点，脏区首像素在
    // (area->y1 * mHor + area->x1) 处；Delta 是相邻两行行首的字节距离
    // （整屏行跨距），**不是**脏区宽 * 4。
    //
    Src   = px_map + ((UINTN)area->y1 * mHor + (UINTN)area->x1)
                     * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL);
    Delta = (UINTN)mHor * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL);
  }

  Status = mGop->Blt (
                  mGop,
                  (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)Src,
                  EfiBltBufferToVideo,
                  0,
                  0,
                  (UINTN)area->x1,
                  (UINTN)area->y1,
                  Width,
                  Height,
                  Delta
                  );
  if (EFI_ERROR (Status)) {
    // 失败不阻塞 LVGL：仍必须 flush_ready，否则刷新状态机停摆（画面冻结）。
    // 高频路径禁止 LOG（NTFS 逐条 Flush），只走 DEBUG。
    DEBUG ((DEBUG_WARN, "[LvglPort] GOP Blt failed: %r\n", Status));
  }

  lv_display_flush_ready (disp);
}

/**
  可读优先选择 GOP 模式（语义见文件头；与 TuiScreenLib S19 策略对齐）。
  仅当目标模式 != 当前模式时才 SetMode；SetMode 失败保持当前模式（降级）。
  @retval EFI_SUCCESS  完成（含"保持当前模式"的情形）
**/
STATIC
EFI_STATUS
GopSelectMode (
  VOID
  )
{
  EFI_STATUS                            Status;
  UINTN                                 Mode;
  UINTN                                 Target;
  UINTN                                 InfoSize;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  *Info;
  UINT64                                Area;
  UINT64                                FitArea;      ///< 达标模式的最小面积
  UINT64                                MaxArea;      ///< 全部模式的最大面积
  UINTN                                 FitMode;      ///< 达标最小面积模式号
  UINTN                                 MaxAreaMode;  ///< 最大面积模式号

  //
  // 第一轮枚举：同时求"达标(>=1280x800)最小面积"与"全体最大面积"两个候选。
  // 单个 QueryMode 失败跳过该模式（异常固件常见）；QueryMode 返回的 Info
  // 由调用方 FreePool（先例此处泄漏，本实现修正）。
  //
  FitMode     = (UINTN)-1;
  FitArea     = (UINT64)-1;
  MaxAreaMode = (UINTN)-1;
  MaxArea     = 0;
  for (Mode = 0; Mode < mGop->Mode->MaxMode; Mode++) {
    Info     = NULL;
    InfoSize = 0;
    Status   = mGop->QueryMode (mGop, Mode, &InfoSize, &Info);
    if (EFI_ERROR (Status) || (Info == NULL)) {
      continue;
    }

    Area = (UINT64)Info->HorizontalResolution * (UINT64)Info->VerticalResolution;
    if ((Info->HorizontalResolution >= LVGL_PORT_MIN_HOR) &&
        (Info->VerticalResolution >= LVGL_PORT_MIN_VER))
    {
      if (Area < FitArea) {
        FitArea = Area;
        FitMode = Mode;
      }
    }

    if (Area > MaxArea) {
      MaxArea     = Area;
      MaxAreaMode = Mode;
    }

    FreePool (Info);
  }

  Target = (FitMode != (UINTN)-1) ? FitMode : MaxAreaMode;
  if ((Target == (UINTN)-1) || (Target == (UINTN)mGop->Mode->Mode)) {
    // 无可查询模式，或目标即当前模式：不动（QEMU 1280x800 取证零扰动）。
    return EFI_SUCCESS;
  }

  Status = mGop->SetMode (mGop, Target);
  if (EFI_ERROR (Status)) {
    // UEFI 规范：SetMode 失败不改当前模式 → 自然降级，只告警。
    LOG ("LVGL", "gop SetMode(%d) fail rc=%r keep %dx%d",
         (INT32)Target, Status,
         (INT32)mGop->Mode->Info->HorizontalResolution,
         (INT32)mGop->Mode->Info->VerticalResolution);
    DEBUG ((DEBUG_WARN, "[LvglPort] GOP SetMode(%u) failed: %r\n",
            (UINT32)Target, Status));
    return EFI_SUCCESS;
  }

  mModeChanged = TRUE;
  return EFI_SUCCESS;
}

/**
  按渲染路径分配后备缓冲并挂到 display：
  编译期默认 DIRECT（LVGL_PORT_RENDER_PARTIAL=0）；整屏缓冲分配失败
  自动运行时降级 PARTIAL（1/10 屏双缓冲）；两者都失败才致命。
  @retval EFI_SUCCESS           缓冲与渲染模式就绪
  @retval EFI_OUT_OF_RESOURCES  连 PARTIAL 双缓冲都分配失败
**/
STATIC
EFI_STATUS
GopDisplaySetupBuffers (
  VOID
  )
{
  UINT64   FullBytes;
  UINT64   PartBytes;
  UINT32   PartRows;
  BOOLEAN  TryDirect;

  FullBytes = (UINT64)mHor * (UINT64)mVer * sizeof (UINT32);
  PartRows  = (UINT32)(mVer / LVGL_PORT_PARTIAL_DIVISOR);
  if (PartRows == 0) {
    PartRows = 1;   // 极矮屏兜底：至少 1 行，仍满足 LVGL >=1/10 屏的下限语义
  }

  PartBytes = (UINT64)mHor * (UINT64)PartRows * sizeof (UINT32);

  //
  // 编译期开关只决定"是否尝试 DIRECT"；运行时分配失败仍会落到 PARTIAL
  // （两条路径恒可用，TryDirect 用运行时布尔而非 #if 包整段，保证
  // -DLVGL_PORT_RENDER_PARTIAL=1 时 FullBytes 等变量仍被引用，
  // 不触发 -Wall -Werror 的 unused/dead-store 告警）。
  //
#if (LVGL_PORT_RENDER_PARTIAL == 0)
  TryDirect = TRUE;
#else
  TryDirect = FALSE;
#endif

  //
  // DIRECT 路径：单块整屏缓冲。lv_display_set_buffers 的 buf_size 形参为
  // uint32_t——FullBytes 超 UINT32（>16K 宽/高的荒谬模式）时直接走降级。
  //
  if (TryDirect && (FullBytes <= (UINT64)MAX_UINT32)) {
    mBuf1 = AllocatePool ((UINTN)FullBytes);
    if (mBuf1 != NULL) {
      mPartial = FALSE;
      lv_display_set_buffers (
        mDisp,
        mBuf1,
        NULL,
        (uint32_t)FullBytes,
        LV_DISPLAY_RENDER_MODE_DIRECT
        );
      return EFI_SUCCESS;
    }

    LOG ("LVGL", "direct buf %lu B alloc fail, degrade PARTIAL", FullBytes);
    DEBUG ((DEBUG_WARN,
            "[LvglPort] full-screen buffer (%lu bytes) alloc failed, "
            "degrading to PARTIAL\n", FullBytes));
  }

  //
  // PARTIAL 路径（编译期直选，或 DIRECT 整屏缓冲分配失败的运行时降级）：
  // 1/10 屏双缓冲（LVGL 在两缓冲间轮换渲染；Blt 同步提交场景下第二块
  // 主要是 API 完整性与未来异步余量）。
  //
  if (PartBytes > (UINT64)MAX_UINT32) {
    return EFI_OUT_OF_RESOURCES;
  }

  mBuf1 = AllocatePool ((UINTN)PartBytes);
  mBuf2 = AllocatePool ((UINTN)PartBytes);
  if ((mBuf1 == NULL) || (mBuf2 == NULL)) {
    if (mBuf1 != NULL) {
      FreePool (mBuf1);
      mBuf1 = NULL;
    }

    if (mBuf2 != NULL) {
      FreePool (mBuf2);
      mBuf2 = NULL;
    }

    return EFI_OUT_OF_RESOURCES;
  }

  mPartial = TRUE;
  lv_display_set_buffers (
    mDisp,
    mBuf1,
    mBuf2,
    (uint32_t)PartBytes,
    LV_DISPLAY_RENDER_MODE_PARTIAL
    );
  return EFI_SUCCESS;
}

/**
  定位 GOP、可读优先选模式、创建 lv_display 与后备缓冲、关 ConOut 光标。
  @retval EFI_SUCCESS           就绪（GopDisplayReady() == TRUE）
  @retval EFI_UNSUPPORTED       无 GOP 可用 / PixelBitMask 像素格式 / 零分辨率
  @retval EFI_OUT_OF_RESOURCES  display 或（DIRECT+PARTIAL 两级）缓冲分配失败
  @retval 其他                  Gop->SetMode 之外的协议调用失败
  失败时内部已回滚（含 GOP 模式改过则复位 ConOut），调用方可直接降级 TUI。
**/
EFI_STATUS
GopDisplayInit (
  VOID
  )
{
  EFI_STATUS  Status;

  if (mDisp != NULL) {
    return EFI_ALREADY_STARTED;   // 幂等（LvglPortInit 已有防重入，此为防御）
  }

  //
  // GOP 定位：优先取 gST->ConsoleOutHandle 上的实例——保证与固件
  // GraphicsConsole 驱动的是同一块屏（抢屏共存的前提，见文件头）；
  // ConOut 无 GOP（纯串口控制台）时退回 LocateProtocol 全盘找。
  //
  mGop = NULL;
  if ((gST != NULL) && (gST->ConsoleOutHandle != NULL)) {
    Status = gBS->HandleProtocol (
                    gST->ConsoleOutHandle,
                    &gEfiGraphicsOutputProtocolGuid,
                    (VOID **)&mGop
                    );
    if (EFI_ERROR (Status)) {
      mGop = NULL;
    }
  }

  if (mGop == NULL) {
    Status = gBS->LocateProtocol (
                    &gEfiGraphicsOutputProtocolGuid,
                    NULL,
                    (VOID **)&mGop
                    );
    if (EFI_ERROR (Status)) {
      LOG ("LVGL", "locate GOP fail rc=%r", Status);
      DEBUG ((DEBUG_ERROR, "[LvglPort] LocateProtocol GOP failed: %r\n", Status));
      return Status;
    }
  }

  //
  // 模式选择先于一切校验：当前模式可能正是需要拒绝的 PixelBitMask/零分辨率，
  // 换到可用模式的概率最大化。
  //
  Status = GopSelectMode ();
  if (EFI_ERROR (Status)) {
    GopConOutReset ();
    return Status;
  }

  mHor = mGop->Mode->Info->HorizontalResolution;
  mVer = mGop->Mode->Info->VerticalResolution;

  //
  // PixelBitMask 的每通道位宽可变（如 30bit HDR），无法对应固定的
  // BGRX8888 渲染契约，直接拒绝（先例结论）。其余三种格式全部可接受：
  // 本驱动只经 Gop->Blt 提交，源恒为 BLT_PIXEL，转换由 Blt 内部完成。
  //
  if (mGop->Mode->Info->PixelFormat == PixelBitMask) {
    LOG ("LVGL", "GOP PixelBitMask unsupported");
    DEBUG ((DEBUG_ERROR, "[LvglPort] PixelBitMask GOP not supported\n"));
    GopConOutReset ();
    return EFI_UNSUPPORTED;
  }

  //
  // 零分辨率模式（异常固件/无显示器）下 lv_display_create(0,0) 的渲染
  // 语义崩塌，直接拒绝。
  //
  if ((mHor == 0) || (mVer == 0)) {
    LOG ("LVGL", "GOP zero resolution");
    DEBUG ((DEBUG_ERROR, "[LvglPort] zero GOP resolution\n"));
    GopConOutReset ();
    return EFI_UNSUPPORTED;
  }

  mDisp = lv_display_create ((int32_t)mHor, (int32_t)mVer);
  if (mDisp == NULL) {
    LOG ("LVGL", "lv_display_create fail %dx%d", (INT32)mHor, (INT32)mVer);
    GopConOutReset ();
    return EFI_OUT_OF_RESOURCES;
  }

  //
  // BGRX（内存序 B,G,R,X）== LV_COLOR_FORMAT_XRGB8888，与 BLT_PIXEL
  // 逐字节吻合（零转换契约）。color format 必须在 set_buffers 之前设置：
  // 缓冲尺寸校验按格式字节数计算。lv_display_create 创建的第一个 display
  // 自动成为 default（LVGL v9 内部 disp_refr 指向它），无需显式
  // lv_display_set_default。
  //
  lv_display_set_color_format (mDisp, LV_COLOR_FORMAT_XRGB8888);
  lv_display_set_flush_cb (mDisp, GopFlushCb);

  Status = GopDisplaySetupBuffers ();
  if (EFI_ERROR (Status)) {
    LOG ("LVGL", "buf alloc fail rc=%r %dx%d", Status, (INT32)mHor, (INT32)mVer);
    lv_display_delete (mDisp);
    mDisp = NULL;
    GopConOutReset ();
    return Status;
  }

  //
  // 抢屏处理：关掉 ConOut 光标（记录原状态，deinit 恢复），否则固件的
  // 光标闪烁定时器会持续往 GUI 上 Blt 一个文本光标。init 阶段不需要
  // ConOut->SetMode——同一 GOP 直绘，文本画面即被 LVGL 首帧覆盖（详见
  // 文件头"抢屏共存"）。
  //
  if ((gST != NULL) && (gST->ConOut != NULL) && (gST->ConOut->Mode != NULL)) {
    mCursorWasVisible = gST->ConOut->Mode->CursorVisible;
    mCursorSaved      = TRUE;
    gST->ConOut->EnableCursor (gST->ConOut, FALSE);
  }

  LOG ("LVGL", "gop ok %dx%d render=%a fmt=%d",
       (INT32)mHor, (INT32)mVer, mPartial ? "PARTIAL" : "DIRECT",
       (INT32)mGop->Mode->Info->PixelFormat);
  DEBUG ((DEBUG_INFO, "[LvglPort] GOP %ux%u fmt=%u render=%a\n",
          mHor, mVer, (UINT32)mGop->Mode->Info->PixelFormat,
          mPartial ? "PARTIAL" : "DIRECT"));
  return EFI_SUCCESS;
}

/**
  释放 display 与后备缓冲，恢复 ConOut 光标并复位文本模式。
  须在 lv_deinit() 之前调用（lv_display_delete 走 LVGL 堆）。幂等。
**/
VOID
GopDisplayDeinit (
  VOID
  )
{
  if (mDisp != NULL) {
    lv_display_delete (mDisp);
    mDisp = NULL;
  }

  if (mBuf1 != NULL) {
    FreePool (mBuf1);
    mBuf1 = NULL;
  }

  if (mBuf2 != NULL) {
    FreePool (mBuf2);
    mBuf2 = NULL;
  }

  //
  // 复位文本控制台：清掉 LVGL 残留画面 + 消除 GOP 模式漂移 + 恢复光标。
  // mModeChanged 仅用于诊断语义（复位本身无条件执行：即使模式未变，
  // 也需要 SetMode 清屏擦掉最后一帧 GUI）。
  //
  DEBUG ((DEBUG_INFO, "[LvglPort] display deinit (gop mode changed=%d)\n",
          (INT32)mModeChanged));
  GopConOutReset ();
  mModeChanged = FALSE;
  mPartial     = FALSE;
  mHor         = 0;
  mVer         = 0;
  mGop         = NULL;
}

/**
  读取当前 GOP 分辨率（LvglPortGetResolution 的底层）。
  未初始化时输出 0（静态零初始化）。
  @param[out] Hor  水平像素数，可为 NULL
  @param[out] Ver  垂直像素数，可为 NULL
**/
VOID
GopDisplayGetResolution (
  UINT32  *Hor,
  UINT32  *Ver
  )
{
  if (Hor != NULL) {
    *Hor = mHor;
  }

  if (Ver != NULL) {
    *Ver = mVer;
  }
}

/**
  display 是否已就绪（LvglPortDisplayReady 的底层）。
  DIRECT/PARTIAL 任一渲染路径都算就绪；mBuf1 一并检查防御
  "display 在而缓冲不在"的中间态。
**/
BOOLEAN
GopDisplayReady (
  VOID
  )
{
  return (BOOLEAN)((mDisp != NULL) && (mBuf1 != NULL));
}

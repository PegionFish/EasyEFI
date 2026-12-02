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
  内存预算（LV_DRAW_BUF_STRIDE_ALIGN=1 默认配置下 4 字节/像素；行跨距
  按 lv_draw_buf_width_to_stride() 实测，见上一节）：
    - 1080p (1920x1080)：8,294,400 B ≈ 7.9 MiB
    - 4K    (3840x2160)：33,177,600 B ≈ 31.6 MiB
    - 8K    (7680x4320)：132,710,400 B ≈ 126.6 MiB（DXE 堆通常吃不下，
      自然落入 PARTIAL 降级）
  整屏缓冲分配失败时运行时自动降级 PARTIAL + 1/10 屏双缓冲：
    - 1080p：2 x 829,440 B ≈ 1.6 MiB
    - 4K：   2 x 3,317,760 B ≈ 6.4 MiB
  也可用编译期开关 LVGL_PORT_RENDER_PARTIAL=1 直接选 PARTIAL（见
  LvglPortInternal.h；默认 DIRECT）。
  注意 lv_display_set_buffers 的 buf_size 形参是 **uint32_t**：>4GiB 的
  缓冲会在传参处静默截断，进而让 stride*h <= buf_size 变成"看着满足"的
  假象，所以分配前先做 UINT32 上限判定（GopDisplaySetupBuffers）。

  flush 回调的几何（两种模式不同，务必分清）
  ------------------------------------------
  DIRECT：px_map 恒指向整屏缓冲起点，area 为**绝对屏幕坐标**（LVGL v9.2.2
    core/lv_refr.c 里 refreshed_area 在两种模式下都是绝对坐标，别按 v8 的
    直觉改成相对坐标）→ Blt 源起点
    = px_map + area->y1 * mStrideBytes + area->x1 * 4，
    Delta = 整屏行跨距 mStrideBytes（**不是**脏区宽 * 4）。
  PARTIAL：px_map 指向当前分片缓冲起点，脏区已渲染在分片 (0,0) 处 →
    源起点 = px_map，Delta = 分片行跨距 = width_to_stride(脏区宽)。
  两者的 Delta 都取自 lv_draw_buf_width_to_stride()（见下节），与 LVGL
  渲染器实际写入缓冲时用的行跨距同源，因此不需要假设 ALIGN==1。
  Blt 失败也必须 lv_display_flush_ready()，否则 LVGL 刷新状态机停摆
  （后续帧永不再 flush，表现为画面冻结）。flush 路径禁止 LOG 埋点
  （每条日志写 NTFS 并 Flush，逐帧埋点会拖垮 UI），只走 DEBUG_WARN。

  为什么 stride 必须实测、面积/对齐必须先自检（本文件最重要的陷阱）
  ----------------------------------------------------------------
  lv_display_set_buffers() 内部有 4 个 **不受 LV_USE_ASSERT_* 开关控制**
  的断言（v9.2.2 display/lv_display.c:416 起）：buf1 非空、分辨率非 0、
  buf == lv_draw_buf_align(buf)、DIRECT 的 stride*h <= buf_size
  （PARTIAL 则断言 buf_size/stride != 0）。本移植的 lv_conf.h 里
  LV_ASSERT_HANDLER = while(1); 且 LV_USE_LOG=0，所以**任何一条不满足
  都是整机静默死循环**，不是返回错误：上层拿不到 EFI_DEVICE_ERROR，
  串口什么也不打印，表现为"启动后屏幕定住"。因此本文件在调用
  lv_display_set_buffers 之前必须自己把这 4 条全查一遍（GopBuffersAssertSafe），
  查不过就返回 EFI_UNSUPPORTED/EFI_DEVICE_ERROR 并留下可执行的日志。
  stride 一律走公开 API lv_draw_buf_width_to_stride()，而不是硬编码
  宽*4：这样 LvglLib 日后把 LV_DRAW_BUF_STRIDE_ALIGN 从 1 调到 64（NEON/
  AVX 优化的常规做法）时，本移植只是后备缓冲变大一点，而不会出现行错位
  或断言死循环。缓冲分配用实测 stride，对齐用 lv_draw_buf_align() 抬指针
  （EDK2 池分配只保证 8 字节对齐，LV_DRAW_BUF_ALIGN 若调大就会踩断言）。

  GOP 帧缓冲行跨距（PixelsPerScanLine）与本驱动无关的取证说明
  ----------------------------------------------------------
  固件的线性帧缓冲行距是 Mode->Info->PixelsPerScanLine，可能 > 
  HorizontalResolution（BIOS/显卡对齐填充）。本驱动**从不直接读写
  FrameBuffer**，一律经 Gop->Blt(EfiBltBufferToVideo) 提交，目标行距由
  Blt 内部处理；Delta 只描述**我们自己的后备缓冲**的行距。所以固件的
  padding 不会造成错位——init 日志同时打印 HorizontalResolution 与
  PixelsPerScanLine，两者不等即为"该固件有行填充"的现场证据（此时若
  画面错位，说明有人改成了直访显存，责任清楚）。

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
  判据（4K 面板上 QueryMode 通常会给出 800x600/1024x768/1280x1024/
  1920x1080/2560x1440/3840x2160 等十几个模式，必须有一条确定的排序）：
    - 主键：面积 >= LVGL_PORT_MIN_HOR*LVGL_PORT_MIN_VER (1280x800，UI 布局
      设计基线) 的候选里取**面积最小**者 → 字体视觉尺寸最大，且 Blt 像素
      总量最小（4K 整屏 Blt ~830 万像素 vs 1080p ~207 万，慢 4 倍）；
    - 次键（同面积，如 1920x1080 与 1440x1440）：取枚举序号**最小**者
      （`<` 严格比较，先枚举者胜出）——不追求宽高比最优，只要求跨固件
      可复现；
    - 无达标模式（小屏/异常固件）：退回**面积最大**者，同样按最小序号
      破平；
    - 一个都查不出来（MaxMode==0 或全部 QueryMode 失败）：不动模式，用
      固件当前模式（可能随后被零分辨率校验拒绝）。
  目标即当前模式时不 SetMode（QEMU 1280x800 取证零扰动的关键）；SetMode
  失败保持当前模式（UEFI 规范保证失败不改当前模式），自然降级。
  lv_display 尺寸一致性：mHor/mVer 一律在 SetMode **之后**从
  Mode->Info->HorizontalResolution/VerticalResolution 读，绝不复用枚举
  阶段缓存的候选 Info——否则"SetMode 静默未生效"的固件会让 lv_display 比
  实际帧缓冲大/小，DIRECT 模式下表现为整列错位或底部黑边（取证时先看
  init 日志里的 gop ok WxH 与固件菜单/OS 侧分辨率是否一致）。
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

//
// 编译期前提（改 lv_conf.h 前先读文件头"为什么 stride 必须实测"）：
//   - DIRECT 的 Blt 源像素偏移用 x*4，前提是 XRGB8888 每像素 4 字节
//     （LV_COLOR_DEPTH=32 下成立）；行跨距则不做假设，运行时实测。
//   - 4 字节像素 == sizeof(EFI_GRAPHICS_OUTPUT_BLT_PIXEL)，两者错位就是
//     整屏斜切 + 颜色错乱（而不是报错），所以宁可在编译期炸掉。
// 用 #error 而不是 ASSERT：LV_COLOR_DEPTH 是编译期常量，且本文件所在的
// UEFI 应用里 ASSERT 依赖 DebugLib 实例，未必会打印。
//
#if (LV_COLOR_DEPTH != 32)
#error "LvglPortLib requires LV_COLOR_DEPTH == 32: the GOP Blt path assumes 4 bytes/pixel (BGRX8888). See DisplayGop.c file header."
#endif

#if (LVGL_PORT_BYTES_PER_PIXEL != 4)
#error "LVGL_PORT_BYTES_PER_PIXEL must be 4 to match EFI_GRAPHICS_OUTPUT_BLT_PIXEL"
#endif

//
// sizeof(EFI_GRAPHICS_OUTPUT_BLT_PIXEL) == 4 的编译期校验（负长度数组 =
// 编译错误，不引入新头文件依赖）。结构体字段顺序变化（Blue,Green,Red,
// Reserved）是本移植"零像素转换"契约的地基。
//
typedef CHAR8 LVGL_PORT_BLT_PIXEL_SIZE_CHECK[
  (sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL) == LVGL_PORT_BYTES_PER_PIXEL) ? 1 : -1
  ];

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL  *mGop;               ///< 目标 GOP 实例
STATIC lv_display_t                  *mDisp;              ///< LVGL display
STATIC UINT8                         *mBuf1;              ///< 后备缓冲 1（已按 LVGL 规则对齐）
STATIC UINT8                         *mBuf2;              ///< PARTIAL 双缓冲 2（DIRECT 恒 NULL）
STATIC UINT8                         *mBuf1Raw;           ///< AllocatePool 原指针（FreePool 用）
STATIC UINT8                         *mBuf2Raw;           ///< 同上
STATIC UINT32                        mHor;                ///< 水平分辨率（像素）
STATIC UINT32                        mVer;                ///< 垂直分辨率（像素）
STATIC UINT32                        mStrideBytes;        ///< DIRECT 整屏行跨距（字节），实测自 LVGL
STATIC BOOLEAN                       mPartial;            ///< TRUE = PARTIAL 渲染路径
STATIC BOOLEAN                       mModeChanged;        ///< 我们执行过 Gop->SetMode（deinit 复位依据）
STATIC BOOLEAN                       mCursorSaved;        ///< 已记录 ConOut 原光标可见性
STATIC BOOLEAN                       mCursorWasVisible;   ///< ConOut 原光标可见性
STATIC BOOLEAN                       mBltRangeWarned;     ///< Blt 越界只告警一次（热路径禁 LOG）

/**
  复位文本控制台：ConOut->SetMode(当前模式) + 恢复光标可见性。
  SetMode(当前模式) 是 UEFI 合法调用，GraphicsConsole 借此重新编程 GOP、
  清屏并重建行列几何——既擦掉 LVGL 画面残留，也消除 GOP 模式被我们改动
  后的状态漂移。deinit 与"init 失败但已改过 GOP 模式"两条路径共用。

  幂等 + 只在"确实动过"时才动（Force=FALSE 的失败回滚路径）：
    - mModeChanged=FALSE 且 mCursorSaved=FALSE ⇒ 我们既没换过 GOP 模式、
      也没关过光标，屏幕上还是固件的文本画面。此时再调
      ConOut->SetMode 会无谓清屏（用户看到终端闪一下白），还可能触发
      GraphicsConsole 重建行列几何。故直接返回。
    - 正常 deinit 走 Force=TRUE：即使模式没变，也必须 SetMode 清掉
      LVGL 最后一帧（GraphicsConsole 不知道屏上被我们画过东西）。
  光标恢复单独用 mCursorSaved 兜住，重复调用不会把"原本不可见的光标"
  错误地打开。
**/
STATIC
VOID
GopConOutReset (
  BOOLEAN  Force
  )
{
  if (!Force && !mModeChanged && !mCursorSaved) {
    return;
  }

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

  area 恒为绝对屏幕坐标（v9.2.2 refr_area 把 buf_area/refreshed_area 都按
  屏幕坐标系维护），且 core/lv_refr.c 的 call_flush_cb 只在
  disp->offset_x/offset_y 上做平移——这两个字段只有调用
  lv_display_set_offset()（旋转屏用）才非 0，本移植不调用，故 area 直接
  可用作帧缓冲坐标。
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

  //
  // 越界防御：正常路径不可达（lv_inv_area 会把脏区夹到屏幕内，且
  // lv_display 尺寸在 init 时与 GOP 当前模式严格同步），但一旦上游改了
  // 分辨率来源或 display 尺寸与帧缓冲不符，Gop->Blt 会读到我们缓冲之外
  // 的内存（DXE 里是随机堆内容 → 屏幕雪花，甚至页错误）。这里只做
  // "跳过本次提交但照常 flush_ready"，既不崩也不冻结，并且只告警一次。
  //
  if ((px_map == NULL) || (Width == 0) || (Height == 0) ||
      ((UINTN)area->x1 >= mHor) || ((UINTN)area->y1 >= mVer) ||
      (((UINTN)area->x1 + Width) > (UINTN)mHor) ||
      (((UINTN)area->y1 + Height) > (UINTN)mVer))
  {
    if (!mBltRangeWarned) {
      mBltRangeWarned = TRUE;
      DEBUG ((DEBUG_WARN,
              "[LvglPort] flush area (%d,%d)-(%d,%d) out of %ux%u or null buffer -> Blt skipped\n",
              (INT32)area->x1, (INT32)area->y1, (INT32)area->x2, (INT32)area->y2,
              mHor, mVer));
    }

    lv_display_flush_ready (disp);
    return;
  }

  if (mPartial) {
    //
    // PARTIAL：脏区已渲染在分片缓冲 (0,0) 处；分片行跨距由 LVGL 自己按
    // 分片宽度算（lv_refr.c 用 LV_STRIDE_AUTO reshape），这里调同一个
    // 公开函数取同一值，**不要**改成 宽*4：那只在 ALIGN<=4 时成立。
    //
    Src   = px_map;
    Delta = (UINTN)lv_draw_buf_width_to_stride ((uint32_t)Width, LV_COLOR_FORMAT_XRGB8888);
  } else {
    //
    // DIRECT：px_map 是整屏缓冲起点，脏区首像素在
    // (area->y1 * mStrideBytes + area->x1 * 4) 处；Delta 是相邻两行行首的
    // 字节距离（整屏行跨距，init 时实测缓存），**不是**脏区宽 * 4。
    //
    Src   = px_map + ((UINTN)area->y1 * (UINTN)mStrideBytes)
                    + ((UINTN)area->x1 * LVGL_PORT_BYTES_PER_PIXEL);
    Delta = (UINTN)mStrideBytes;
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
  取 LVGL 认定的整屏行跨距（字节）。
  必须在 lv_init() 之后调用：lv_draw_buf_width_to_stride 走 default_handlers
  里的 width_to_stride_cb，而该 handler 由 lv_init → lv_draw_buf_init_handlers
  安装；未初始化时返回 0（lv_draw_buf.c:96 的 _ex 版本对 NULL cb 返回 0），
  调用方据此判失败。返回 0 也用于表达"宽度非法"。
**/
STATIC
UINT32
GopStrideOf (
  UINT32  Width
  )
{
  return (UINT32)lv_draw_buf_width_to_stride (Width, LV_COLOR_FORMAT_XRGB8888);
}

/**
  分配一块满足 LVGL 对齐要求的后备缓冲。
  lv_display_set_buffers 里有未受 LV_USE_ASSERT_* 控制的
  `buf1 == lv_draw_buf_align(buf1, cf)` 断言（见文件头），而 EDK2
  AllocatePool 只保证 8 字节对齐——当前 lv_conf 的 LV_DRAW_BUF_ALIGN=4
  恰好躲过，但那是巧合而不是契约。因此这里**多要 LVGL_PORT_ALIGN_SLACK
  字节**，用 LVGL 自己的 lv_draw_buf_align() 抬指针，原始指针另存用于
  FreePool。ALIGN_SLACK(64) >= 任何现实 LV_DRAW_BUF_ALIGN（NEON/AVX 常用
  32/64），抬完仍装得下。

  @param[in]   Bytes  需要的有效字节数（stride * 行数）
  @param[out]  Raw    原始指针（调用方保存，FreePool 用）
  @return 已对齐、可直接交给 LVGL 的缓冲首地址；NULL = 分配失败或对齐后越界
**/
STATIC
UINT8 *
GopAllocAligned (
  UINT64  Bytes,
  UINT8   **Raw
  )
{
  UINT8   *Base;
  UINT8   *Aligned;
  UINTN   Shift;

  *Raw = NULL;

  if ((Bytes == 0) || (Bytes > ((UINT64)MAX_UINT32 - LVGL_PORT_ALIGN_SLACK))) {
    return NULL;
  }

  Base = AllocatePool ((UINTN)(Bytes + LVGL_PORT_ALIGN_SLACK));
  if (Base == NULL) {
    return NULL;
  }

  Aligned = (UINT8 *)lv_draw_buf_align (Base, LV_COLOR_FORMAT_XRGB8888);
  if (Aligned == NULL) {
    // 只有 handlers 未初始化（lv_init 之前的契约违规）才会发生。
    // GopStrideOf 已在此之前挡掉该情形，这里保留兜底：不改用自造的对齐
    // 公式，因为断言比较的就是 LVGL 自己的 align 结果，公式漂移即假通过。
    FreePool (Base);
    return NULL;
  }

  //
  // lv_draw_buf_align 默认实现只向上取整；若哪天换成自定义 handler
  // （例如向下对齐 + 头部预留），Aligned < Base 会直接踩到池头元数据，
  // 所以位移必须落在 [0, SLACK] 内且剩余容量够 Bytes。
  //
  if (Aligned < Base) {
    FreePool (Base);
    return NULL;
  }

  Shift = (UINTN)(Aligned - Base);
  if (Shift > LVGL_PORT_ALIGN_SLACK) {
    FreePool (Base);
    return NULL;
  }

  *Raw    = Base;
  return Aligned;
}

/**
  交付前自检：把 lv_display_set_buffers 内部那几条**不受 LV_USE_ASSERT_*
  开关控制**的断言（v9.2.2 display/lv_display.c:416 起）提前查一遍，
  语义与 LVGL 逐条对应：
    1) buf1 != NULL                    —— LV_ASSERT_MSG("Null buffer")
    2) w != 0 && h != 0                —— LV_ASSERT_MSG("display resolution is 0")
       （第 2 条由 GopDisplayInit 的零分辨率校验挡住，这里查输入一致性）
    3) buf == lv_draw_buf_align(buf)   —— LV_ASSERT_FORMAT_MSG("buf1 is not aligned")
       注意：这条比较的是 LVGL 自己的 align 结果，所以这里必须调同一个
       函数复验，不能用"地址 % LV_DRAW_BUF_ALIGN == 0"代替（自定义 handler
       会假通过/假失败）。
    4) DIRECT: stride * h <= buf_size  —— LV_ASSERT_FORMAT_MSG("%s mode requires
       screen sized buffer(s)")
       PARTIAL: buf_size / stride != 0 —— LV_ASSERT_MSG("the buffer is too small")
  任何一条不过：本函数返回 FALSE，调用方释放缓冲并返回错误码，上层退回
  TUI。漏查的后果不是报错而是整机 while(1)（lv_conf 里 LV_ASSERT_HANDLER
  = while(1); 且 LV_USE_LOG=0），没有第三种结果。
**/
STATIC
BOOLEAN
GopBuffersAssertSafe (
  UINT8   *Buf,
  UINT8   *Buf2,
  BOOLEAN  Partial,
  UINT32   Stride,
  UINT32   Rows,
  UINT32   BufSize
  )
{
  if ((Buf == NULL) || (Stride == 0) || (Rows == 0) || (BufSize == 0)) {
    LOG ("LVGL", "assert-guard: bad buf=%p stride=%d rows=%d size=%d",
         Buf, (INT32)Stride, (INT32)Rows, (INT32)BufSize);
    return FALSE;
  }

  if (lv_draw_buf_align (Buf, LV_COLOR_FORMAT_XRGB8888) != Buf) {
    LOG ("LVGL", "assert-guard: buf1 %p not aligned per lv_draw_buf_align", Buf);
    DEBUG ((DEBUG_ERROR,
            "[LvglPort] LVGL would hit \"buf1 is not aligned\" (while(1) hang); "
            "buffer=%p align=%d\n", Buf, (INT32)LV_DRAW_BUF_ALIGN));
    return FALSE;
  }

  if ((Buf2 != NULL) &&
      (lv_draw_buf_align (Buf2, LV_COLOR_FORMAT_XRGB8888) != Buf2)) {
    LOG ("LVGL", "assert-guard: buf2 %p not aligned", Buf2);
    return FALSE;
  }

  if (!Partial) {
    // DIRECT：LVGL 用显示分辨率算 h，必须整屏装得下。
    if (((UINT64)Stride * (UINT64)Rows) > (UINT64)BufSize) {
      LOG ("LVGL", "assert-guard: DIRECT stride %d x rows %d > size %d",
           (INT32)Stride, (INT32)Rows, (INT32)BufSize);
      return FALSE;
    }
  } else if ((BufSize / Stride) == 0) {
    // PARTIAL：LVGL 把 h 反算成 buf_size/stride，为 0 即断言。
    LOG ("LVGL", "assert-guard: PARTIAL buf too small (%d < stride %d)",
         (INT32)BufSize, (INT32)Stride);
    return FALSE;
  }

  return TRUE;
}

/**
  按渲染路径分配后备缓冲并挂到 display：
  编译期默认 DIRECT（LVGL_PORT_RENDER_PARTIAL=0）；整屏缓冲分配失败
  自动运行时降级 PARTIAL（1/10 屏双缓冲）；两者都失败才致命。

  尺寸一律用**实测 stride**（GopStrideOf）而不是 宽*4：LVGL 在
  lv_display_set_buffers 里按同一 stride 校验 stride*h <= buf_size，
  少算一个字节就是 while(1) 死机，多算只是浪费几 KB。
  本函数返回前已完成 set_buffers 的全部断言前置条件自检，故
  lv_display_set_buffers 本身不可能挂死。

  @retval EFI_SUCCESS           缓冲与渲染模式就绪
  @retval EFI_UNSUPPORTED       stride 取不到（LVGL handlers 未初始化）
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
  UINT32   Stride;
  BOOLEAN  TryDirect;

  //
  // 运行期复核"每像素 4 字节"（与文件头的零转换契约同源）：取 LVGL 自己的
  // bpp 而不是信宏，因为 stride/偏移都由它决定。不一致时不做任何像素假设
  // 的 Blt 会画出一堆斜切垃圾，比拒绝启动更糟。
  //
  if (lv_color_format_get_bpp (LV_COLOR_FORMAT_XRGB8888) !=
      (8 * LVGL_PORT_BYTES_PER_PIXEL))
  {
    LOG ("LVGL", "XRGB8888 bpp=%d != BLT_PIXEL %d",
         (INT32)lv_color_format_get_bpp (LV_COLOR_FORMAT_XRGB8888),
         (INT32)(8 * LVGL_PORT_BYTES_PER_PIXEL));
    DEBUG ((DEBUG_ERROR,
            "[LvglPort] LV_COLOR_FORMAT_XRGB8888 is not %d bpp - zero-conversion "
            "contract broken\n", 8 * LVGL_PORT_BYTES_PER_PIXEL));
    return EFI_UNSUPPORTED;
  }

  Stride = GopStrideOf (mHor);
  if (Stride == 0) {
    LOG ("LVGL", "stride probe fail (lv_draw_buf handlers not init?) w=%d", (INT32)mHor);
    DEBUG ((DEBUG_ERROR,
            "[LvglPort] lv_draw_buf_width_to_stride(%u) returned 0 - LVGL draw handlers "
            "not initialized (lv_init ordering?)\n", mHor));
    return EFI_UNSUPPORTED;
  }

  mStrideBytes = Stride;

  //
  // 诊断锚点：默认 lv_conf（LV_DRAW_BUF_STRIDE_ALIGN=1, 32bpp）下 stride
  // 必等于 宽*4。不等说明 LvglLib 改过对齐粒度——本移植仍能工作（缓冲
  // 按实测 stride 放大），但 Blt 源缓冲不再是"紧密像素数组"，值得在日志里
  // 看到（build 机与实机取证都靠这一行）。
  //
  if (Stride != (mHor * LVGL_PORT_BYTES_PER_PIXEL)) {
    LOG ("LVGL", "gop stride=%d != w*%d (align padded), buf grows to %lu B",
         (INT32)Stride, (INT32)LVGL_PORT_BYTES_PER_PIXEL,
         (UINT64)Stride * (UINT64)mVer);
  }

  FullBytes = (UINT64)Stride * (UINT64)mVer;
  PartRows  = (UINT32)(mVer / LVGL_PORT_PARTIAL_DIVISOR);
  if (PartRows == 0) {
    PartRows = 1;   // 极矮屏兜底：至少 1 行，仍满足 LVGL >=1/10 屏的下限语义
  }

  //
  // PARTIAL 分片宽度 <= mHor，故分片 stride <= 整屏 stride（width_to_stride
  // 对宽度单调不减）；用整屏 stride 计数 = 上界，LVGL 侧
  // max_row = buf_size / 分片stride >= PartRows，reshape 校验恒通过。
  //
  PartBytes = (UINT64)Stride * (UINT64)PartRows;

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
  // DIRECT 路径：单块整屏缓冲（stride * 行数）。
  // lv_display_set_buffers 的 buf_size 形参为 uint32_t——FullBytes 超
  // UINT32（>16K 宽/高的荒谬模式）时直接走降级；GopAllocAligned 内部同样
  // 拒绝这种尺寸，避免"分配成功但传参截断"后 LVGL 按截断值断言失败。
  //
  if (TryDirect && (FullBytes <= (UINT64)MAX_UINT32)) {
    mBuf1 = GopAllocAligned (FullBytes, &mBuf1Raw);
    if ((mBuf1 != NULL) &&
        GopBuffersAssertSafe (mBuf1, NULL, FALSE, Stride, mVer, (UINT32)FullBytes))
    {
      mPartial = FALSE;
      lv_display_set_buffers (
        mDisp,
        mBuf1,
        NULL,
        (uint32_t)FullBytes,
        LV_DISPLAY_RENDER_MODE_DIRECT
        );
      LOG ("LVGL", "direct buf ok %lu B stride=%d", FullBytes, (INT32)Stride);
      return EFI_SUCCESS;
    }

    // 自检不过或分配失败：立刻收回已分配的块，再降级 PARTIAL。
    if (mBuf1Raw != NULL) {
      FreePool (mBuf1Raw);
      mBuf1Raw = NULL;
      mBuf1    = NULL;
    }

    LOG ("LVGL", "direct buf %lu B unusable, degrade PARTIAL", FullBytes);
    DEBUG ((DEBUG_WARN,
            "[LvglPort] full-screen buffer (%lu bytes) unavailable, "
            "degrading to PARTIAL\n", FullBytes));
  }

  //
  // PARTIAL 路径（编译期直选，或 DIRECT 整屏缓冲分配失败的运行时降级）：
  // 1/10 屏双缓冲（LVGL 在两缓冲间轮换渲染；Blt 同步提交场景下第二块
  // 主要是 API 完整性与未来异步余量）。
  // 回滚要点：任一块失败必须把**已分配的两块连同原始指针**一起还回去，
  // 否则 4K/8K 屏上每次 GUI 尝试都漏 ~6MiB（DXE 堆不会立刻爆，但反复
  // 进出 GUI 一定会），且 mBuf1 悬空会让 GopDisplayReady() 谎报就绪。
  //
  if (PartBytes > (UINT64)MAX_UINT32) {
    LOG ("LVGL", "partial buf %lu B over uint32, unusable", PartBytes);
    return EFI_OUT_OF_RESOURCES;
  }

  mBuf1 = GopAllocAligned (PartBytes, &mBuf1Raw);
  mBuf2 = GopAllocAligned (PartBytes, &mBuf2Raw);
  if ((mBuf1 == NULL) || (mBuf2 == NULL) ||
      !GopBuffersAssertSafe (mBuf1, mBuf2, TRUE, Stride, PartRows, (UINT32)PartBytes))
  {
    if (mBuf1Raw != NULL) {
      FreePool (mBuf1Raw);
    }

    if (mBuf2Raw != NULL) {
      FreePool (mBuf2Raw);
    }

    mBuf1    = NULL;
    mBuf2    = NULL;
    mBuf1Raw = NULL;
    mBuf2Raw = NULL;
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
  LOG ("LVGL", "partial buf ok %lu B x2 rows=%d stride=%d", PartBytes,
       (INT32)PartRows, (INT32)Stride);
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
  // Mode / Mode->Info 空指针防御：规范上 GOP 驱动必须填好，但实机固件里
  // "协议存在、Mode 为 NULL"是 GopDisplayInit 崩溃的头号原因（崩在 UEFI
  // 应用里 = 整机复位，比没有 GUI 严重得多）。这里一次性挡住后续所有
  // mGop->Mode->... 解引用（枚举 MaxMode、读 Info、读 PixelsPerScanLine）。
  //
  if ((mGop->Mode == NULL) || (mGop->Mode->Info == NULL)) {
    LOG ("LVGL", "GOP Mode/Info NULL (broken firmware?)");
    DEBUG ((DEBUG_ERROR, "[LvglPort] GOP protocol present but Mode/Info is NULL\n"));
    mGop = NULL;
    return EFI_UNSUPPORTED;
  }

  //
  // 模式选择先于一切校验：当前模式可能正是需要拒绝的 PixelBitMask/零分辨率，
  // 换到可用模式的概率最大化。
  //
  Status = GopSelectMode ();
  if (EFI_ERROR (Status)) {
    GopConOutReset (FALSE);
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
    GopConOutReset (FALSE);
    return EFI_UNSUPPORTED;
  }

  //
  // 零分辨率模式（异常固件/无显示器）下 lv_display_create(0,0) 的渲染
  // 语义崩塌，直接拒绝。
  //
  if ((mHor == 0) || (mVer == 0)) {
    LOG ("LVGL", "GOP zero resolution");
    DEBUG ((DEBUG_ERROR, "[LvglPort] zero GOP resolution\n"));
    GopConOutReset (FALSE);
    return EFI_UNSUPPORTED;
  }

  mDisp = lv_display_create ((int32_t)mHor, (int32_t)mVer);
  if (mDisp == NULL) {
    LOG ("LVGL", "lv_display_create fail %dx%d", (INT32)mHor, (INT32)mVer);
    GopConOutReset (FALSE);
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
    mDisp        = NULL;
    mStrideBytes = 0;
    GopConOutReset (FALSE);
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

  //
  // PixelsPerScanLine 与 HorizontalResolution 一并落日志：不等即"该固件
  // 帧缓冲有行填充"的现场证据。本驱动从不直访 FrameBuffer（只走 Gop->Blt），
  // 填充与我们无关，但画面若错位，这一行就是排除方向的第一现场。
  // stride 也落日志：默认 lv_conf 下应等于 宽*4，不等说明 ALIGN 被调过。
  //
  LOG ("LVGL", "gop ok %dx%d render=%a fmt=%d stride=%d ppl=%d",
       (INT32)mHor, (INT32)mVer, mPartial ? "PARTIAL" : "DIRECT",
       (INT32)mGop->Mode->Info->PixelFormat, (INT32)mStrideBytes,
       (INT32)mGop->Mode->Info->PixelsPerScanLine);
  DEBUG ((DEBUG_INFO, "[LvglPort] GOP %ux%u fmt=%u render=%a stride=%u ppl=%u fb=0x%lx\n",
          mHor, mVer, (UINT32)mGop->Mode->Info->PixelFormat,
          mPartial ? "PARTIAL" : "DIRECT", mStrideBytes,
          mGop->Mode->Info->PixelsPerScanLine, mGop->Mode->FrameBufferBase));
  return EFI_SUCCESS;
}

/**
  释放 display 与后备缓冲，恢复 ConOut 光标并复位文本模式。
  须在 lv_deinit() 之前调用（lv_display_delete 走 LVGL 堆）。幂等。

  顺序与指针纪律（改动前必读）：
    - 先 lv_display_delete 再 FreePool：display 内部持有指向我们缓冲的
      lv_draw_buf_t（_static_buf1/2），删除它才能保证不再有 flush 回调；
      反过来先释放缓冲就是 use-after-free（LVGL 不会报错，只会把垃圾
      Blt 上屏或踩堆）。
    - FreePool 的必须是 GopAllocAligned 返回的**原始**指针 mBufXRaw，
      不是交给 LVGL 的对齐指针 mBufX——后者可能偏移最多
      LVGL_PORT_ALIGN_SLACK 字节，FreePool 拿到非池首地址就是破坏池元数据
      （表现为下一次分配崩溃，现场离根因极远）。
    - 全部句柄成对清零，mStrideBytes/mBltRangeWarned 一并复位，保证
      再次进 GUI 时是干净的（重复 Init/Deinit 是本库的契约能力）。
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

  if (mBuf1Raw != NULL) {
    FreePool (mBuf1Raw);
    mBuf1Raw = NULL;
  }

  if (mBuf2Raw != NULL) {
    FreePool (mBuf2Raw);
    mBuf2Raw = NULL;
  }

  //
  // 交给 LVGL 的对齐指针随缓冲一起失效，绝不 FreePool。
  //
  mBuf1 = NULL;
  mBuf2 = NULL;

  //
  // 复位文本控制台：清掉 LVGL 残留画面 + 消除 GOP 模式漂移 + 恢复光标。
  // mModeChanged 仅用于诊断语义（复位本身无条件执行：即使模式未变，
  // 也需要 SetMode 清屏擦掉最后一帧 GUI）。
  //
  DEBUG ((DEBUG_INFO, "[LvglPort] display deinit (gop mode changed=%d)\n",
          (INT32)mModeChanged));
  GopConOutReset (TRUE);
  mModeChanged    = FALSE;
  mPartial        = FALSE;
  mHor            = 0;
  mVer            = 0;
  mStrideBytes    = 0;
  mBltRangeWarned = FALSE;
  mGop            = NULL;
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

/** @file
  LvglPortLib 内部接缝（仅本库各编译单元共享，不对外导出）。

  契约头 Contract/LvglPort.h 只暴露 EFI 原生类型；LVGL 类型与跨编译单元
  的内部函数（tick 标定、GOP display、汇编节拍源）都收敛在这里，保证
  契约头不 include lvgl.h、可被不链接 LVGL 的模块安全引用。
**/
#ifndef LVGL_PORT_INTERNAL_H
#define LVGL_PORT_INTERNAL_H

#include <Uefi.h>

//
// 渲染路径编译期开关：0（默认）= DIRECT 整屏直渲（一块全屏后备缓冲，
// LVGL 只渲染脏区、flush 只提交脏区，渲染量与 Blt 流量最小）；
// 1 = PARTIAL 1/10 屏双缓冲（内存预算 ~1/5 of DIRECT，代价是跨缓冲脏区
// 分片重绘、每次 flush 提交整块分片）。
// 说明：本应走 PCD，但 EasyEfiPkg.dec 为 leader 独占、S22 并行期间不可改，
// 故先用编译期宏（INF [BuildOptions] 加 -DLVGL_PORT_RENDER_PARTIAL=1 即可
// 切换）；主 agent 接线后可提升为 gEasyEfiPkgTokenSpaceGuid 下的 FixedAtBuild PCD。
// 另：无论开关取值，DIRECT 全屏缓冲分配失败时 DisplayGop.c 都会运行时
// 自动降级到 PARTIAL（见 GopDisplaySetupBuffers）。
//
#ifndef LVGL_PORT_RENDER_PARTIAL
#define LVGL_PORT_RENDER_PARTIAL  0
#endif

/// 事件泵定时器周期（100ns 单位）：1ms。
#define LVGL_PORT_PUMP_PERIOD_100NS  10000ULL

/// PARTIAL 模式单缓冲为 1/N 屏（双缓冲共 2/N 屏）。N=10 即 LVGL 文档下限。
#define LVGL_PORT_PARTIAL_DIVISOR  10

//
// 模式选择的分辨率下限（"可读优先"基线）：UI 布局按 >=1280x800 设计。
// 与 TuiScreenLib 的 S19 可读优先策略同语义——高分屏（4K/HiDPI）固件常把
// 最大分辨率当默认，8px 字形不可读（AGENTS.md 已知风险），故优先取
// "达标里最小"的模式让固件缩放/低分辨率面板输出大字形；没有任何模式
// 达标（小屏/异常固件）时才退回面积最大。
// 同样因 dec 独占暂不走 PCD（阈值 1280x800 与先例项目一致）。
//
#define LVGL_PORT_MIN_HOR  1280
#define LVGL_PORT_MIN_VER  800

//
// Blt 源缓冲的每像素字节数。LV_COLOR_DEPTH=32 时 LVGL 的 NATIVE/XRGB8888
// 与 EFI_GRAPHICS_OUTPUT_BLT_PIXEL（Blue,Green,Red,Reserved）逐字节同序同宽，
// 这是"零像素转换"的前提，DisplayGop.c 有编译期断言守住 sizeof(BLT_PIXEL)。
//
// **行跨距（stride）不写死为 宽*4**：DisplayGop.c 在 init 时用 LVGL 公开
// API lv_draw_buf_width_to_stride() 实测对齐粒度（LV_ROUND_UP(w*bpp/8,
// LV_DRAW_BUF_STRIDE_ALIGN)，且可被 draw unit handler 覆盖）。理由见该文件
// 头"为什么必须实测 stride"：若 LvglLib 把 LV_DRAW_BUF_STRIDE_ALIGN 从 1
// 调到 64（NEON/AVX 优化的常规做法），硬写 宽*4 会让 DIRECT 每行错位、
// PARTIAL 越界读，而且 lv_display_set_buffers 里的 stride*h <= buf_size
// 断言会先一步 while(1) 挂死整机。
//
#define LVGL_PORT_BYTES_PER_PIXEL  4

/// AllocatePool 返回值到 LV_DRAW_BUF_ALIGN 的最大补齐余量（字节）。
/// LVGL 的 lv_display_set_buffers 有一条**不受 LV_USE_ASSERT_* 控制**的
/// `buf1 == lv_draw_buf_align(buf1, cf)` 断言，而 EDK2 池分配只保证 8 字节
/// 对齐：当前 lv_conf 的 LV_DRAW_BUF_ALIGN=4 恰好躲过，但那是巧合。
/// DisplayGop.c 的 GopAllocAligned 因此按"多要这点余量 + 用 LVGL 自己的
/// lv_draw_buf_align() 抬指针"分配，原始指针另存用于 FreePool。
/// 64 >= 任何现实对齐粒度（NEON/AVX 常用 32/64），调大 lv_conf 也不会破。
///
#define LVGL_PORT_ALIGN_SLACK  64

/* ---- TickTimer.c / LvglPort.c：tick 接通自检阈值 ---- */

/// 自检窗口（微秒）：Stall 20ms，量一次 lv_tick_get() 的推进量。
/// 只在 LvglPortInit 跑一次；窗口太短会被 LVGL 的 UINT32 毫秒截断噪声吃掉。
#define LVGL_PORT_TICK_VERIFY_STALL_US  20000

/// 一个自检窗口内至少推进的毫秒数。为 0 = tick 冻结（LVGL 只画得出第一帧）。
#define LVGL_PORT_TICK_VERIFY_MIN_MS  1

/// 一个自检窗口内最多推进的毫秒数（= 窗口时长 × 8 倍容差，随 STALL_US 联动，
/// 免得调窗口后这里悄悄失配）。
/// 超界 = 频率标定失败退到 1MHz 常量而真实计数器远快于此（X64 TSC
/// 3GHz → 快 ~3000 倍），表现为每帧全量重绘 + 按键自动重复 + CPU 满载。
#define LVGL_PORT_TICK_VERIFY_MAX_MS  ((UINT32)(LVGL_PORT_TICK_VERIFY_STALL_US / 1000 * 8))

/// tick 自检失败是否致命。默认致命（1）：tick 冻结时屏幕卡在第一帧、
/// 所有动画/焦点/长按都死，比"根本没有 GUI"更难解释，故让上层干净退回
/// TUI。现场取证想看画面时把 INF 里加 -DLVGL_PORT_TICK_VERIFY_FATAL=0。
#ifndef LVGL_PORT_TICK_VERIFY_FATAL
#define LVGL_PORT_TICK_VERIFY_FATAL  1
#endif

/* ---- TickTimer.c：节拍标定（只读计数器 + Stall，不触 LVGL 状态） ---- */

/**
  标定节拍源频率并记录起始读数。必须在 lv_init() 与任何 LvglTickGetMs()
  之前、且 LvglPortInit() 内部调用（含一次 100ms Stall，启动耗时可忽略）。
**/
VOID LvglTickInit (VOID);

/** 标定得到的计数器频率（Hz）；未标定时为 0。供诊断日志读取。 */
UINT64 LvglTickGetFreqHz (VOID);

/**
  gBS->Stall 标定是否成功（TRUE）还是走了架构兜底（FALSE，见 TickTimer.c
  头注释的兜底链）。兜底时 tick 速率不可信（通常偏快），但不会为 0/除零。
**/
BOOLEAN LvglTickCalibrated (VOID);

/* ---- DisplayGop.c：GOP display 装配 ---- */

/**
  定位 GOP、选模式、建 lv_display 与后备缓冲、关 ConOut 光标。
  @retval EFI_SUCCESS/EFI_UNSUPPORTED/EFI_OUT_OF_RESOURCES 等（见实现）
**/
EFI_STATUS GopDisplayInit (VOID);

/**
  释放 display/缓冲，恢复 ConOut 光标并复位文本模式。
  须在 lv_deinit() 之前调用（display 析构走 LVGL 堆）。幂等。
**/
VOID GopDisplayDeinit (VOID);

/** 输出当前 GOP 分辨率；未初始化输出 0。参数可为 NULL。 */
VOID GopDisplayGetResolution (UINT32 *Hor, UINT32 *Ver);

/** display 与后备缓冲是否已建立（DIRECT/PARTIAL 任一均算就绪）。 */
BOOLEAN GopDisplayReady (VOID);

/* ---- AArch64GetSystemCount.S：AARCH64 汇编节拍源（GNU as 语法，ELF） ---- */
#if defined (MDE_CPU_AARCH64)

/** 读 CNTPCT_EL0 物理计数（64bit 单调；UEFI 应用跑在 EL1，EL1 读不受
    CNTKCTL_EL1.EL0PCTEN 门控——那位只管 EL0；也不会被 CNTHCTL_EL2.EL1PCTEN
    陷入 EL2——那条同样只 trap 低特权级访问）。 */
UINT64 AArch64GetSystemCount (VOID);

/** 读 CNTFRQ_EL0（系统计数器标称频率 Hz；标定失败时的兜底来源）。 */
UINT64 AArch64GetCounterFreq (VOID);

#endif

#endif /* LVGL_PORT_INTERNAL_H */

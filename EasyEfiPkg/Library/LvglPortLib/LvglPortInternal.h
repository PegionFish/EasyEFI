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

/* ---- TickTimer.c：节拍标定（只读计数器 + Stall，不触 LVGL 状态） ---- */

/**
  标定节拍源频率并记录起始读数。必须在 lv_init() 与任何 LvglTickGetMs()
  之前、且 LvglPortInit() 内部调用（含一次 100ms Stall，启动耗时可忽略）。
**/
VOID LvglTickInit (VOID);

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

/* ---- AArch64GetSystemCount.S：AARCH64 汇编节拍源（GCC 语法） ---- */
#if defined (MDE_CPU_AARCH64)

/** 读 CNTPCT_EL0 物理计数（64bit 单调；EL1 读不受 CNTKCTL_EL1.EL0PCTEN 门控）。 */
UINT64 AArch64GetSystemCount (VOID);

/** 读 CNTFRQ_EL0（系统计数器标称频率 Hz；标定失败时的兜底来源）。 */
UINT64 AArch64GetCounterFreq (VOID);

#endif

#endif /* LVGL_PORT_INTERNAL_H */

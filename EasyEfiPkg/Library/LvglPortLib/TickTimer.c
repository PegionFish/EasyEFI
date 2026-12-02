/** @file
  LVGL 毫秒节拍源：X64 直读 TSC（时间戳计数器），AARCH64 直读 CNTPCT_EL0
  系统计数器（汇编见 AArch64GetSystemCount.S），频率用一次 gBS->Stall()
  标定。

  为什么不走 MdePkg 的 TimerLib（三条路都是死路，先例项目实机取证结论）：
    - BaseTimerLibNullTemplate：GetPerformanceCounter 直接 ASSERT(FALSE)
      并返回 0，是占位空模板；
    - SecPeiDxeTimerLibCpu：读本地 APIC 定时器当前计数，而 DXE 阶段固件
      从不启动该定时器（TMICT 恒 0），读数恒 0；
    - AcpiTimerLib（OvmfPkg/PcAtChipsetPkg）：暴露的是原始 24bit PM 定时器
      （3.579545MHz），约 4.7 秒回绕一次，GUI 会话必然踩中。
  TSC/CNTPCT_EL0 都是 64bit 单调计数器（现代 CPU/QEMU/KVM 均 invariant），
  不回绕、不依赖任何定时器驱动：X64 用 BaseLib 的 AsmReadTsc()，AARCH64
  用 AArch64GetSystemCount()（UEFI 应用运行在 EL1，EL1 读 CNTPCT_EL0 不受
  CNTKCTL_EL1.EL0PCTEN 门控、不会 trap——该位只管 EL0 访问）。

  标定与换算的数值边界（照先例的推导水准，逐条写清）：
    - 标定窗口 100ms：X64 TSC 按 5GHz 上限差值 ~5e8，乘 1e6 后 ~5e14，
      距 2^64≈1.8e19 有五个数量级余量；AARCH64 计数器典型 24~64MHz
      （QEMU/KVM virt 为 62.5MHz），差值 ~6.25e6，乘后 ~6.25e12，同样安全。
      先乘后除（MultU64x32 → DivU64x32），不要求窗口整除 1e6。
    - 频率精度：Stall 基于固件定时器（OVMF x86 为 PM 定时器 ~0.28us 分辨、
      OVMF armvirt 为 arch timer），100ms 窗口下量化误差 ~3ppm；±1 计数的
      采样抖动在 3GHz TSC 下 ~3ppb。对 UI tick（33ms 刷新周期）完全无感。
    - 毫秒换算用 freq/1000（kHz）整除：任何现实频率（<4.3GHz）的 kHz 值
      都远小于 2^32；整除截断的相对误差 ~1/freq_khz（3GHz 时 0.3ppb）。
    - UINT32 毫秒自然回绕 ~49.7 天：LVGL 的 lv_tick_elaps() 按 uint32
      无符号差值处理回绕，无需在此消除。

  标定失败兜底（避免除零/冻结）——**方向是"偏快"，不是"偏慢"，别搞反**：
    - 兜底常量 1MHz 只是"保证除数非零、tick 仍在前进"，它跟真实计数器
      速率无关。tick 毫秒 = 计数差 / (假设频率/1000)，所以**假设值偏小 ⇒
      毫秒数偏大 ⇒ 时钟跑快**：
        * X64 真实 TSC ~2–5GHz 而兜底假设 1MHz ⇒ 快 ~2000–5000 倍；
        * AARCH64 真实 24–64MHz 而兜底假设 1MHz ⇒ 快 24–64 倍。
      表现：lv_timer_handler() 每轮都把所有定时器判为到期 → 每帧全量重绘
      + 整屏 Blt、按键/指针长按被读成连续重复、CPU 100%。画面仍可见，
      所以它不是"起不了窗口"，而是"窗口能起但用起来是坏的"。
    - AARCH64：Stall 失效时先退回读 CNTFRQ_EL0（固件上电写入，KVM/QEMU
      与真机都可靠）；只有 CNTFRQ 也不在 1MHz~1GHz 合理区间才落 1MHz。
    - X64：架构上没有可读的"当前 TSC 频率"寄存器（要 MSR/CPID 或 ACPI
      CTSC 表，UEFI 应用层拿不到），只能落 1MHz 常量。
    - 两条兜底路径都会 LOG 一条 ERROR（含实测频率与差值），并且
      LvglPortInit() 随后用 lv_tick_get() 做一次"20ms 真实时间 vs tick
      推进量"的接通自检（见 LvglPort.c 约束 7），把偏快/冻结都变成
      日志里一眼可见的数字，而不是留给现场猜。
    - 计数器倒读（Count1 < Count0：TSC 非 invariant / 跨核不同步 / CNTVOFF
      偏移）会让 Delta 无符号回绕成巨值；**不拿它去乘**（乘完会再折一次，
      理论上能伪装成合法频率），直接记 RawFreq=0 进兜底链，日志里的
      delta= 仍是回绕原值，便于区分"差值≈0"与"真的倒读"。
**/

#include "Contract/LvglPort.h"
#include "Contract/LogOps.h"
#include "LvglPortInternal.h"

#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>

/// 标定窗口：Stall 100ms（100000us）。窗口越长频率误差越小，100ms 对
/// 启动速度无感（先例同值）。
#define LV_TICK_CALIBRATION_US  100000

/// 标定结果的合理性下限（Hz）：低于此值视为 Stall 失效（差值≈0）。
#define LV_TICK_FREQ_SANITY_MIN  1000ULL

/// 标定结果的合理性上限（Hz）：现实中最快的 TSC 也远不到 10GHz。超界
/// 说明计数器倒读（无符号回绕）或 Stall 提前返回，标定不可信。
#define LV_TICK_FREQ_SANITY_MAX  10000000000ULL

/// 兜底频率（Hz）：仅保证 LvglTickGetMs 的除数非零、tick 单调前进。
/// 偏快倍数见文件头。
#define LV_TICK_FALLBACK_FREQ  1000000ULL

/// CNTFRQ_EL0 兜底的合理性区间（Hz）：现实系统计数器 1MHz~1GHz。
#define LV_TICK_CNTFRQ_MIN  1000000ULL
#define LV_TICK_CNTFRQ_MAX  1000000000ULL

STATIC UINT64   mTickStart;      ///< 标定完成时刻的计数器读数（毫秒零点）
STATIC UINT64   mTickFreq;       ///< 计数器频率（Hz），0 = 未标定
STATIC BOOLEAN  mTickCalibrated; ///< TRUE = Stall 标定成功；FALSE = 兜底值

/**
  读一次节拍计数器（按架构选择 TSC / CNTPCT_EL0）。
**/
STATIC
UINT64
TickReadCounter (
  VOID
  )
{
#if defined (MDE_CPU_AARCH64)
  return AArch64GetSystemCount ();
#else
  return AsmReadTsc ();
#endif
}

/**
  标定节拍源频率并记录毫秒零点。见文件头的数值边界推导与兜底链。
  必须在 lv_init() 与任何 LvglTickGetMs() 之前调用（LvglPortInit 第一步）。
  本函数不返回失败：**任何输入下 mTickFreq 都被置成一个非零、有限的合理
  值**，从而保证 LvglTickGetMs() 永不除零、tick 永不停在 0；"是否可信"
  由 LvglTickCalibrated() 与 LOG 出来的实测值表达，交给 LvglPortInit 的
  接通自检（约束 7）决定是否致命。
**/
VOID
LvglTickInit (
  VOID
  )
{
  UINT64  Count0;
  UINT64  Count1;
  UINT64  Delta;
  UINT64  RawFreq;
  UINT64  Freq;

  Count0 = TickReadCounter ();
  gBS->Stall (LV_TICK_CALIBRATION_US);
  Count1 = TickReadCounter ();

  //
  // 64bit 单调计数器不回绕，减法直接成立；若真被倒读（Count1 < Count0），
  // Delta 会回绕成巨值——这里**不靠**"巨值乘完还会超过上限"来兜底：
  // MultU64x32 只保留低 64 位（进位丢弃），把回绕值乘 1e6 会再折一次，
  // 落点不可控，理论上恰好能掉进 [SANITY_MIN, SANITY_MAX] 而被误判成
  // "标定成功"，于是 tick 按一个荒谬频率前进。倒读时直接把 RawFreq 记 0，
  // 让下面的兜底链确定性接管；Delta 仍按回绕原值打印，它本身就是证据。
  //
  Delta = Count1 - Count0;

  if (Count1 >= Count0) {
    // 频率 = 差值 * 1e6 / 窗口微秒数：先乘后除保精度，溢出余量见文件头。
    RawFreq = DivU64x32 (MultU64x32 (Delta, 1000000), LV_TICK_CALIBRATION_US);
  } else {
    RawFreq = 0;
  }

  mTickCalibrated = (BOOLEAN)((RawFreq >= LV_TICK_FREQ_SANITY_MIN) &&
                              (RawFreq <= LV_TICK_FREQ_SANITY_MAX));

  if (!mTickCalibrated) {
    //
    // Stall 标定不可信（差值≈0、倒读、或荒谬巨值）：按架构兜底一个非零
    // 频率，保证 LvglTickGetMs 的除法永不为零、tick 仍单调前进。
    // 兜底值偏小 ⇒ tick 偏快（倍数见文件头），因此这里**必须**留下日志：
    // 没有它，现场只会看到"UI 卡、CPU 满"，查不到根因。
    //
#if defined (MDE_CPU_AARCH64)
    Freq = AArch64GetCounterFreq ();
    if ((Freq < LV_TICK_CNTFRQ_MIN) || (Freq > LV_TICK_CNTFRQ_MAX)) {
      Freq = LV_TICK_FALLBACK_FREQ;
    }
#else
    Freq = LV_TICK_FALLBACK_FREQ;
#endif
    LOG ("LVGLT", "tick calib BAD delta=%lu raw=%lu Hz -> assume %lu Hz (tick runs fast)",
         Delta, RawFreq, Freq);
    DEBUG ((DEBUG_ERROR,
            "[LvglPort] tick calibration failed (delta=%lu, raw %lu Hz); using %lu Hz "
            "-> LVGL clock runs fast\n",
            Delta, RawFreq, Freq));
  } else {
    Freq = RawFreq;
    // 成功路径也记一条（只在 init 一次，不在热路径）：实机/QEMU 排障时
    // 这一行就是"tick 频率是否正确"的唯一证据（QEMU virt 应为 62500000，
    // OVMF x64 应为宿主 TSC 频率）。
    LOG ("LVGLT", "tick calib ok %lu Hz (delta=%lu / %d us)", Freq, Delta,
         (INT32)LV_TICK_CALIBRATION_US);
  }

  mTickFreq  = Freq;
  mTickStart = TickReadCounter ();
}

/**
  标定得到的计数器频率（Hz）；未标定时 0。仅诊断用。
**/
UINT64
LvglTickGetFreqHz (
  VOID
  )
{
  return mTickFreq;
}

/**
  Stall 标定是否成功。FALSE = mTickFreq 是架构兜底值，tick 速率不可信
  （通常偏快），但 tick 仍在前进。仅诊断用。
**/
BOOLEAN
LvglTickCalibrated (
  VOID
  )
{
  return mTickCalibrated;
}

/**
  返回自 LvglTickInit() 起经过的毫秒数。
  签名与 LVGL 的 lv_tick_get_cb_t（uint32_t (*)(void)）兼容，由
  LvglPortInit() 在 lv_init() **之后**经 lv_tick_set_cb() 挂接
  （lv_global_init 会 memzero 全局态，提前挂接会被清零、tick 冻结在 0）。
  @return 毫秒数（UINT32 自然回绕，LVGL 侧按无符号差值安全处理）；
          未标定时恒 0（绝不除零）。
**/
UINT32
LvglTickGetMs (
  VOID
  )
{
  UINT64  Elapsed;
  UINT32  FreqKhz;

  if (mTickFreq == 0) {
    // 未标定先被调用（契约违规/测试直调）：返回 0 而非除零崩溃。
    return 0;
  }

  Elapsed = TickReadCounter () - mTickStart;
  FreqKhz = (UINT32)DivU64x32 (mTickFreq, 1000);
  if (FreqKhz == 0) {
    // mTickFreq >= LV_TICK_FREQ_SANITY_MIN(1000) 保证不会走到这里；
    // 防御性兜底（如未来放宽 sanity 下限），仍不除零。
    FreqKhz = 1;
  }

  return (UINT32)DivU64x32 (Elapsed, FreqKhz);
}

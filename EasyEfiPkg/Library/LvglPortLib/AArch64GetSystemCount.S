/** @file
  AARCH64 节拍源汇编（GCC 语法，仅 [Sources.AARCH64] 参与构建）。

  为什么必须有这两个函数：
    - CNTPCT_EL0（物理计数器）与 CNTFRQ_EL0（标称频率）都是系统寄存器，
      C 里没有内建读法，必须 mrs 指令；MdePkg BaseLib 的 AARCH64 侧不提供
      对应封装（AsmReadTsc 只有 IA32/X64 版本）。
    - UEFI 应用运行在 EL1：EL1 读 CNTPCT_EL0 不受 CNTKCTL_EL1.EL0PCTEN
      门控（该位只控制 EL0 用户态访问），不会 trap，任何固件配置下可用。
    - 计数器为 64bit 单调递增（典型 24~64MHz，QEMU/KVM virt 为 62.5MHz），
      按 64MHz 连续计数需 ~9200 年才回绕，视为不回绕。

  工具链说明：本仓库 AARCH64 只走 -t GCC（原生 gcc，GNU as 语法）；
  X64 走 CLANGDWARF 用 BaseLib 的 AsmReadTsc()，不需要本文件。
  下方为纯 GNU as 语法（不依赖 AsmMacroIoLib.h 的 ASM_PFX——GCC 构建下
  符号无下划线前缀）；.S 扩展名会被 EDK2 GCC 以 assembler-with-cpp 编译。

  isb 的作用：CNTPCT_EL0 的读取允许被乱序执行提前（架构上 ISB 前自同步，
  但计数器读需要 ISB 建立顺序点）；标定窗口两端各一次 isb 保证 Stall 的
  起止与计数采样严格对齐，避免标定值系统性偏大/偏小。
**/

    .text
    .align  2

//
// UINT64 AArch64GetSystemCount (VOID)
//   读 CNTPCT_EL0 物理计数值，经 x0 返回。
//
    .global AArch64GetSystemCount
    .type   AArch64GetSystemCount, %function
AArch64GetSystemCount:
    isb
    mrs     x0, cntpct_el0
    ret
    .size   AArch64GetSystemCount, . - AArch64GetSystemCount

//
// UINT64 AArch64GetCounterFreq (VOID)
//   读 CNTFRQ_EL0 系统计数器标称频率（Hz），经 x0 返回。
//   Stall 标定失败时的兜底频率来源（固件上电即写，KVM/QEMU 与真机均可靠）。
//
    .global AArch64GetCounterFreq
    .type   AArch64GetCounterFreq, %function
AArch64GetCounterFreq:
    mrs     x0, cntfrq_el0
    ret
    .size   AArch64GetCounterFreq, . - AArch64GetCounterFreq

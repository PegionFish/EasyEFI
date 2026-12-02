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

  工具链可构建性取证（改动前请先读完，这里每条都有出处）：
    - 本仓库 AARCH64 只用 -t GCC（AGENTS.md 裁定），X64 用 CLANGDWARF 且
      走 BaseLib 的 AsmReadTsc()，所以本文件只在 GCC AARCH64 下参与构建
      （INF 里挂在 [Sources.AARCH64]，X64 不编译它，见 LvglPortLib.inf）。
    - **.S 会被预处理**：BaseTools/build_rule.template 的
      [Assembly-Code-File.COMMON.AARCH64] <Command.GCC> 先跑
      "$(PP) $(PP_FLAGS) -E -x assembler-with-cpp -include AutoGen.h"
      生成 .ii，再交给 "as"。所以下面用 // 行注释、块注释（星号加斜杠配对）、#define
      都是合法的——上游 ArmPkg/Library/ArmHvcLib/AArch64/ArmHvc.S 正是
      这么写的（// 注释 + #include <AsmMacroLib.h>），可直接对照。
    - CLANGDWARF 也**不会**遇到 COFF 语法问题：tools_def.template 里
      CLANGDWARF_AARCH64_TARGET = -target aarch64-linux-gnu，即 clang
      交叉编 AARCH64 时产物仍是 ELF（只有 CLANGPDB_* 才是
      -target aarch64-unknown-windows-msvc 的 COFF，本项目不用）。
      因此 .type/.size/%function 这些 GNU-as 专有指令在两条工具链下都成立，
      本文件**无需**按工具链拆分语法。
    - 不写 .note.GNU-stack：GCC AARCH64 链接带
      -Wl,--fatal-warnings -Wl,-z,noexecstack（tools_def.template:637），
      看起来"缺 note 就是 fatal"，但上游 61 个 .S 里没有任何一个写
      .note.GNU-stack（-z noexecstack 由命令行给出，链接器不会对缺 note
      告警），照抄上游写法最稳；凭空加 note 反而可能触发
      "section type mismatch" 一类的告警被 --fatal-warnings 放大成错误。
    - 符号名不加下划线前缀：GCC/ELF 约定（arm-none-efi-elf-gcc 无前缀），
      与 C 侧 LvglPortInternal.h 的声明逐字一致。若将来改用 CLANGPDB
      构建 AARCH64（COFF），才需要 ASM_PFX/`_` 前缀与 .globl 语法复核。

  isb 的作用：CNTPCT_EL0 的读取允许被乱序执行提前（架构上 ISB 前自同步，
  但计数器读需要 ISB 建立顺序点）；标定窗口两端各一次 isb 保证 Stall 的
  起止与计数采样严格对齐，避免标定值系统性偏大/偏小。
  AArch64GetCounterFreq 不加 isb：CNTFRQ_EL0 是只读常量寄存器，无时序语义。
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

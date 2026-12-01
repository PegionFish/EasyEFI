/** @file
  日志 Ops（实机 debug 用；S20 新增，非冻结契约——随实机诊断需求演进）。

  目标：把 Launcher/FM/Editor 运行日志实时写入 P3 资料区（NTFS 卷
  `.easyefi\logs\`），宿主拔盘即可分析，替代串口抓取。

  设计约束：
  - UEFI-only 实现（宿主测试不需要日志；LOG 宏在宿主编译为空，零侵入）。
  - 失败降级：LogInit 失败或未初始化时 LogWrite 静默丢弃，绝不影响主流程。
  - 追加写：每会话一个文件 easyefi-<N>.log（N 递增，无 RTC 依赖），
    SetPosition(EOF) 追加，每条立即 Flush（断电/复位不丢已写条目）。
  - 卷发现与 VolFindP3 语义一致（.easyefi 标记），但独立枚举 SFS 句柄，
    不依赖 ExecVolumeLib 缓存（日志须在任何卷缓存状态变化后仍可用）。

  埋点纪律：只在"决策点/失败出口/状态转换"埋点，禁止高频路径
  （逐键/逐帧/逐文件枚举项），避免 NTFS 小写入拖慢 UI。
**/
#ifndef LOG_OPS_H
#define LOG_OPS_H

#include "EfiCompat.h"

#ifdef UEFI_BUILD

/**
  初始化日志：发现资料区卷、创建 logs 目录、打开会话日志文件（追加）。
  幂等：已初始化时直接返回 EFI_SUCCESS。
  @param BootDp      启动盘设备路径（可 NULL；NULL 时全盘扫 .easyefi 标记）
  @param BootDpLen   BootDp 长度
  @retval EFI_SUCCESS 已就绪（LogWrite 可用）
  @retval 其他        日志不可用（LogWrite 静默丢弃；调用方无需处理）
**/
EFI_STATUS LogInit (CONST UINT8 *BootDp, UINTN BootDpLen);

/**
  写一条日志（实时 Flush）。未初始化/写入失败时静默丢弃。
  格式：[+<sec>.<ms>][<Tag>] <Fmt>\r\n
  @param Tag  模块标签（如 "EXEC"、"LAUNCH"、"FM"；建议 ≤8 字符）
  @param Fmt  AsciiSPrint 格式串（%a=ASCII、%r=EFI_STATUS 等）
**/
VOID EFIAPI LogWrite (CONST CHAR8 *Tag, CONST CHAR8 *Fmt, ...);

/**
  关闭日志（Flush + Close 文件句柄）。幂等；之后 LogWrite 静默丢弃。
  注意：ExecEfi/ExecNsh 启动子镜像前**不要**调用（日志须跨 StartImage 存续，
  文件句柄在子镜像运行期间保持打开是安全的——NTFS 驱动会话级缓存）。
**/
VOID LogShutdown (VOID);

/** 埋点宏：UEFI 下写日志；宿主（无 UEFI_BUILD）展开为空。 */
#define LOG(Tag, ...)  LogWrite ((Tag), __VA_ARGS__)

#else  /* !UEFI_BUILD：宿主编译零侵入 */

#define LOG(Tag, ...)  do { } while (0)

#endif /* UEFI_BUILD */

#endif /* LOG_OPS_H */

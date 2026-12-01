/** @file LogLib — 实机诊断日志真实后端（S20；UEFI-only，不参与宿主编译）。

  职责：把 LOG() 埋点实时写入 P3 资料区 `.easyefi\logs\easyefi-<N>.log`。
  实现要点：
  - 独立枚举 SimpleFileSystem 句柄，取含 `.easyefi` 标记的卷（与 VolFindP3
    语义一致但不依赖其缓存；BootDp 提供时优先同盘匹配，失败兜底全盘扫）。
  - 会话文件名 easyefi-<N>.log：枚举 logs 目录取最大 N+1（无 RTC 依赖；
    GetTime 仅用于每条日志的时间戳，失败降级为无时间戳）。
  - 追加写：Open(READ|WRITE|CREATE) 后 SetPosition(0xFFFFFFFFFFFFFFFF)=EOF；
    每条 Write 后立即 Flush（断电不丢已写条目）。
  - 全路径 fail-safe：任何失败 → mReady=FALSE → LogWrite 静默丢弃。
**/
#include <Uefi.h>
#include <Library/UefiLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/PrintLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/DevicePath.h>
#include <Library/DevicePathLib.h>
#include <Guid/FileInfo.h>

#include "Contract/LogOps.h"

#define LOG_MAX_LINE   512          /* 单条日志格式化上限（截断安全） */
#define LOG_DIR        L".easyefi\\logs"
#define LOG_DIR_FB     L".easyefi-logs"   /* .easyefi 为标记文件时的降级目录 */
#define LOG_PREFIX     L"easyefi-"
#define LOG_SUFFIX     L".log"
#define LOG_MAX_FILES  64           /* 序号上限：超过则复用 1（防目录无限膨胀） */

typedef struct {
  BOOLEAN                Ready;
  EFI_FILE_PROTOCOL      *File;      /* 会话日志文件（追加模式） */
  EFI_TIME               T0;         /* 会话起始时刻（相对时间戳基准） */
  BOOLEAN                HasClock;
} LOG_CTX;

STATIC LOG_CTX  gLog = { FALSE, NULL, {0}, FALSE };

/* ---------- 内部工具 ---------- */

/** 打开卷根的相对路径；Attr 仅 CREATE 时有意义（目录传 EFI_FILE_DIRECTORY）。 */
STATIC EFI_STATUS LogOpenOnRoot (
  IN  EFI_FILE_PROTOCOL      *Root,
  IN  CONST CHAR16           *Path,
  IN  UINT64                  OpenMode,
  IN  UINT64                  Attr,
  OUT EFI_FILE_PROTOCOL     **Out
  )
{
  return Root->Open (Root, Out, (CHAR16 *)Path, OpenMode, Attr);
}

/** 判断卷是否资料区：根下存在 `.easyefi` 标记（v0.1 镜像为文件，目录亦可）。 */
STATIC BOOLEAN LogIsToolkitVolume (IN EFI_FILE_PROTOCOL *Root)
{
  EFI_FILE_PROTOCOL  *Mark = NULL;
  EFI_STATUS          St;

  St = LogOpenOnRoot (Root, L".easyefi", EFI_FILE_MODE_READ, 0, &Mark);
  if (EFI_ERROR (St)) {
    return FALSE;
  }
  Mark->Close (Mark);
  return TRUE;
}

/** 枚举指定目录中 easyefi-<N>.log 的最大 N；目录不存在返回 0。 */
STATIC UINTN LogNextSessionIndex (IN EFI_FILE_PROTOCOL *Root, IN CONST CHAR16 *DirName)
{
  EFI_FILE_PROTOCOL  *Dir = NULL;
  EFI_STATUS          St;
  UINTN               Max = 0;
  UINTN               BufSize;
  UINT8               Buf[512];
  EFI_FILE_INFO      *Info;

  St = LogOpenOnRoot (Root, DirName, EFI_FILE_MODE_READ, 0, &Dir);
  if (EFI_ERROR (St)) {
    return 0;                            /* 目录尚不存在 → 从 1 开始 */
  }

  /* SetPosition(0) 回到目录头后逐项读 */
  Dir->SetPosition (Dir, 0);
  for ( ; ; ) {
    BufSize = sizeof (Buf);
    St = Dir->Read (Dir, &BufSize, Buf);
    if (EFI_ERROR (St) || BufSize == 0) {
      break;                             /* EOF 或错误 */
    }
    Info = (EFI_FILE_INFO *)Buf;
    /* 前缀 easyefi- + 数字 + .log → 取 N */
    if ((Info->Attribute & EFI_FILE_DIRECTORY) != 0) {
      continue;
    }
    if (StrnCmp (Info->FileName, LOG_PREFIX, StrLen (LOG_PREFIX)) != 0) {
      continue;
    }
    {
      CONST CHAR16  *P  = Info->FileName + StrLen (LOG_PREFIX);
      UINTN          N  = 0;
      BOOLEAN        Any = FALSE;
      while (*P >= L'0' && *P <= L'9') {
        N = N * 10 + (UINTN)(*P - L'0');
        Any = TRUE;
        P++;
      }
      if (Any && StrCmp (P, LOG_SUFFIX) == 0 && N > Max) {
        Max = N;
      }
    }
  }
  Dir->Close (Dir);
  return (Max >= LOG_MAX_FILES) ? 1 : Max + 1;
}

/** 在给定卷上打开会话日志文件（追加）。成功返回文件句柄并回填序号。

    目录候选依次尝试：LOG_DIR（设计路径，`.easyefi` 为目录时可用）→
    LOG_DIR_FB（v0.1 镜像 `.easyefi` 是 42B 标记文件，其下无法建子目录，
    降级到卷根同级目录）。目录创建必须带 EFI_FILE_DIRECTORY 属性，
    否则 Open(CREATE) 会建成普通文件。 */
STATIC EFI_FILE_PROTOCOL * LogOpenSessionFile (
  IN  EFI_FILE_PROTOCOL  *Root,
  OUT UINTN              *OutIndex
  )
{
  STATIC CONST CHAR16 * const Candidates[2] = { LOG_DIR, LOG_DIR_FB };
  EFI_FILE_PROTOCOL  *Dir  = NULL;
  EFI_FILE_PROTOCOL  *File = NULL;
  EFI_STATUS          St;
  UINTN               Idx;
  UINTN               d;
  CHAR16              Path[96];

  for (d = 0; d < 2; d++) {
    /* 确保日志目录存在（已存在时探测成功直接用） */
    St = LogOpenOnRoot (Root, Candidates[d], EFI_FILE_MODE_READ, 0, &Dir);
    if (EFI_ERROR (St)) {
      EFI_FILE_PROTOCOL  *Tmp = NULL;
      St = LogOpenOnRoot (Root, Candidates[d],
                          EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                          EFI_FILE_DIRECTORY,
                          &Tmp);
      if (EFI_ERROR (St)) {
        continue;                        /* 此候选不可用 → 试下一个 */
      }
      Tmp->Close (Tmp);
    } else {
      Dir->Close (Dir);
    }

    Idx = LogNextSessionIndex (Root, Candidates[d]);
    UnicodeSPrint (Path, sizeof (Path), L"%s\\%s%lu%s",
                   Candidates[d], LOG_PREFIX, (UINT64)Idx, LOG_SUFFIX);

    St = LogOpenOnRoot (Root, Path,
                        EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                        0,
                        &File);
    if (!EFI_ERROR (St)) {
      *OutIndex = Idx;
      return File;
    }
  }
  return NULL;
}

/* ---------- 契约实现 ---------- */

EFI_STATUS LogInit (CONST UINT8 *BootDp, UINTN BootDpLen)
{
  EFI_STATUS                   St;
  UINTN                        HandleCount = 0;
  EFI_HANDLE                  *Handles = NULL;
  UINTN                        i;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Sfs;
  EFI_FILE_PROTOCOL           *Root;
  EFI_FILE_PROTOCOL           *File = NULL;
  UINTN                        Idx = 0;
  CHAR16                      *BootTxt = NULL;

  if (gLog.Ready) {
    return EFI_SUCCESS;                  /* 幂等 */
  }

  /* 时钟尽力获取（失败不影响日志可用性） */
  gLog.HasClock = (gRT->GetTime (&gLog.T0, NULL) == EFI_SUCCESS);

  St = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid,
                                NULL, &HandleCount, &Handles);
  if (EFI_ERROR (St)) {
    return St;
  }

  /* 优先：与启动盘同盘的资料区卷（DevicePathFromText 仅用于日志对比，失败忽略） */
  if (BootDp != NULL && BootDpLen > 0) {
    BootTxt = ConvertDevicePathToText ((CONST EFI_DEVICE_PATH_PROTOCOL *)BootDp, FALSE, FALSE);
  }

  for (i = 0; i < HandleCount && File == NULL; i++) {
    St = gBS->HandleProtocol (Handles[i], &gEfiSimpleFileSystemProtocolGuid,
                              (VOID **)&Sfs);
    if (EFI_ERROR (St)) {
      continue;
    }
    St = Sfs->OpenVolume (Sfs, &Root);
    if (EFI_ERROR (St)) {
      continue;
    }
    if (!LogIsToolkitVolume (Root)) {
      Root->Close (Root);
      continue;
    }
    File = LogOpenSessionFile (Root, &Idx);
    Root->Close (Root);                  /* File 独立于 Root 生命周期 */
  }

  if (BootTxt != NULL) {
    FreePool (BootTxt);
  }
  FreePool (Handles);

  if (File == NULL) {
    return EFI_NOT_FOUND;                /* 无资料区卷：日志不可用（静默降级） */
  }

  /* 追加定位到 EOF（UEFI 规范：0xFFFFFFFFFFFFFFFF = seek to EOF） */
  St = File->SetPosition (File, 0xFFFFFFFFFFFFFFFFULL);
  if (EFI_ERROR (St)) {
    File->Close (File);
    return St;
  }

  gLog.File  = File;
  gLog.Ready = TRUE;

  {
    CHAR8  Hdr[128];
    AsciiSPrint (Hdr, sizeof (Hdr),
                 "EasyEFI session log #%lu start (clock=%d)\r\n",
                 (UINT64)Idx, (INT32)(gLog.HasClock ? 1 : 0));
    {
      UINTN  Len = AsciiStrLen (Hdr);
      gLog.File->Write (gLog.File, &Len, Hdr);
      gLog.File->Flush (gLog.File);
    }
  }
  return EFI_SUCCESS;
}

VOID EFIAPI LogWrite (CONST CHAR8 *Tag, CONST CHAR8 *Fmt, ...)
{
  VA_LIST  Args;
  CHAR8    Line[LOG_MAX_LINE];
  CHAR8    Stamp[40];
  UINTN    Len;
  UINTN    Off = 0;

  if (!gLog.Ready || gLog.File == NULL) {
    return;                              /* 静默降级 */
  }

  /* 相对时间戳 [+sec.mmm]；无时钟则空 */
  Stamp[0] = 0;
  if (gLog.HasClock) {
    EFI_TIME  Now;
    if (gRT->GetTime (&Now, NULL) == EFI_SUCCESS) {
      INT64  Ds = (INT64)(Now.Second) - (INT64)(gLog.T0.Second)
                + 60 * ((INT64)(Now.Minute) - (INT64)(gLog.T0.Minute)
                + 60 * ((INT64)(Now.Hour) - (INT64)(gLog.T0.Hour)));
      if (Ds < 0) {
        Ds = 0;                          /* 跨会话时钟回拨保护 */
      }
      AsciiSPrint (Stamp, sizeof (Stamp), "[+%ld.%03d] ",
                   (INT64)Ds, (INT32)Now.Nanosecond / 1000000);
    }
  }

  Off += AsciiSPrint (Line + Off, LOG_MAX_LINE - Off, "%a%a: ", Stamp, Tag);
  VA_START (Args, Fmt);
  Off += AsciiVSPrint (Line + Off, LOG_MAX_LINE - Off, Fmt, Args);
  VA_END (Args);
  if (Off > LOG_MAX_LINE - 3) {
    Off = LOG_MAX_LINE - 3;              /* 截断保护 */
  }
  Line[Off++] = '\r';
  Line[Off++] = '\n';

  Len = Off;
  if (EFI_ERROR (gLog.File->Write (gLog.File, &Len, Line))) {
    return;                              /* 写失败：本条丢弃，句柄保留重试 */
  }
  gLog.File->Flush (gLog.File);          /* 实时性：每条立即落盘 */
}

VOID LogShutdown (VOID)
{
  if (!gLog.Ready) {
    return;
  }
  if (gLog.File != NULL) {
    gLog.File->Flush (gLog.File);
    gLog.File->Close (gLog.File);
    gLog.File = NULL;
  }
  gLog.Ready = FALSE;
}

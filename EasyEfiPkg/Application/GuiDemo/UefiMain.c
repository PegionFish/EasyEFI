/** @file
  UefiMain.c — GuiDemo 应用入口与装配层（S22 收尾）。

  职责（与 Launcher 的 glue 同构：core 只吃 Ops 表，后端全部在这里接）
  ------------------------------------------------------------------
    1. 关看门狗、拿自身设备路径 → LogInit（P3 资料区日志，实机诊断的唯一通道）；
    2. VolEnumerate 枚举卷 → 填 GUI_DEMO_OPS（VolumeCount/Tag/Name/List/Read）；
    3. 按契约时序装配：LvglPortInit → LvglInputInit → 循环 LvglPortPoll →
       LvglInputDeinit → LvglPortDeinit；
    4. 把核心吐出的动作（执行 .efi/.nsh、重启、退出）落到 ExecOps 上。

  降级路径（重要）
  ----------------
  LvglPortInit 失败时**端口层已把 ConOut 复原成文本模式**（契约见 LvglPort.h），
  所以这里可以直接 Print 一行原因然后 return EFI_SUCCESS —— 不 ASSERT、不死循环、
  不把工具箱变成砖。图形起不来只是"这次没玩成"，不是系统故障。
  同理 LvglInputInit 失败不致命：键盘/鼠标是可选外设，缺哪个就在界面上少哪个能力
  （状态栏的降级文案由核心负责，见 GuiViewStatusBuild）。

  卷名与 fsN:
  -----------
  核心的 Ops 表用 "fsN:" 标签找卷，但 ExecEfi 的入参是 (FS_OPS*, 全限定路径)。
  本 Demo 的标签按枚举序号生成（fs0:/fs1:/…，显示用途），不查 Shell 的 GetMap：
  少一个 ShellPkg 协议依赖，代价是标签可能与 Shell 里的真实映射名不同 —— 记在
  README 的"未接线项"里（S23 若接真实映射，只需换 VolumeTag 实现）。
**/

#include <Uefi.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/PcdLib.h>
#include <Library/DevicePathLib.h>
#include <Protocol/LoadedImage.h>

#include "Contract/EfiMem.h"    /* MemFree：UefiMain.c:162/232 */
#include "Contract/FsOps.h"
#include "Contract/ExecOps.h"
#include "Contract/LogOps.h"
#include "Contract/LvglPort.h"
#include "Contract/LvglInput.h"

#include "GuiDemoCore.h"
#include "GuiLvgl.h"

#define DEMO_FONT_PX       GUI_FONT_PX_SMALL     /* 16 档：行高 48px ≥ GUI_HIT_MIN_HEIGHT */
#define DEMO_READ_SLACK    1u                    /* 多读 1 字节，让核心能识别"超限" */

typedef struct {
  VOLUME_INFO  *Vols;
  UINTN        VolCount;         /* 送给核心的上限（GUI_DEMO_MAX_VOLS） */
  UINTN        VolReal;          /* 枚举到的真实数量（VolFree 要用它） */
  CHAR16       Tag[GUI_DEMO_MAX_VOLS][GUI_VIEW_SMALL_CHARS];
  BOOLEAN      HasP3;
  UINTN        MaxRead;          /* PcdEditorMaxFileSize（预览上限，用于"越限可见"） */
  UINT8        *LastBytes;       /* 最近一次 Read 交出的缓冲（核心归还时清空） */
  UINTN        LastLen;
  BOOLEAN      Quit;
} DEMO_CTX;

STATIC DEMO_CTX        mCtx;
/* DemoLineText 要查行偏移表；核心指针在这里（装配层持有，无并发） */
STATIC GUI_DEMO_CORE   *mCoreForLines = NULL;

/* =======================================================================
   Ops 后端（GUI_DEMO_OPS 的 UEFI 实现）
   ======================================================================= */

STATIC UINTN DemoVolumeCount (VOID *Ctx) {
  DEMO_CTX *D = (DEMO_CTX *)Ctx;
  return (D == NULL) ? 0 : D->VolCount;
}

STATIC EFI_STATUS DemoVolumeTag (VOID *Ctx, UINTN Index, CHAR16 *Out, UINTN Cap) {
  DEMO_CTX *D = (DEMO_CTX *)Ctx;

  if ((D == NULL) || (Out == NULL) || (Cap == 0) || (Index >= D->VolCount)) {
    return EFI_INVALID_PARAMETER;
  }
  UnicodeSPrint (Out, Cap * sizeof (CHAR16), L"fs%u:", (UINT32)Index);
  return EFI_SUCCESS;
}

STATIC EFI_STATUS DemoVolumeName (VOID *Ctx, UINTN Index, CHAR16 *Out, UINTN Cap) {
  DEMO_CTX   *D = (DEMO_CTX *)Ctx;
  VOLUME_INFO *V;

  if ((D == NULL) || (Out == NULL) || (Cap == 0) || (Index >= D->VolCount)) {
    return EFI_INVALID_PARAMETER;
  }
  V = &D->Vols[Index];
  if (V->Label[0] != 0) {
    UnicodeSPrint (Out, Cap * sizeof (CHAR16), L"%s (%s)", V->Label,
                   (V->FsName[0] != 0) ? V->FsName : L"?");
  } else if (V->FsName[0] != 0) {
    UnicodeSPrint (Out, Cap * sizeof (CHAR16), L"未命名 (%s)", V->FsName);
  } else {
    UnicodeSPrint (Out, Cap * sizeof (CHAR16), L"卷 %u", (UINT32)Index);
  }
  return EFI_SUCCESS;
}

STATIC INTN TagToIndex (DEMO_CTX *D, CONST CHAR16 *VolTag) {
  UINTN i;

  if ((D == NULL) || (VolTag == NULL) || (VolTag[0] == 0)) {
    return 0;                       /* 没给标签就按首卷处理（Demo 场景：单盘） */
  }
  for (i = 0; i < D->VolCount; i++) {
    if (D->Tag[i][0] != 0 && StrCmp (D->Tag[i], VolTag) == 0) {
      return (INTN)i;
    }
  }
  return -1;
}

STATIC EFI_STATUS DemoList (
  VOID *Ctx, CONST CHAR16 *VolTag, CONST CHAR16 *Dir,
  FS_ENTRY **Entries, UINTN *Count, UINT64 *CapacityTotal, UINT64 *CapacityFree
  )
{
  DEMO_CTX   *D = (DEMO_CTX *)Ctx;
  INTN       Idx;
  EFI_STATUS S;

  if ((D == NULL) || (Entries == NULL) || (Count == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  *Entries = NULL;
  *Count   = 0;
  if (CapacityTotal != NULL) {
    *CapacityTotal = 0;
  }
  if (CapacityFree != NULL) {
    *CapacityFree = 0;
  }
  Idx = TagToIndex (D, VolTag);
  if ((Idx < 0) || (D->Vols[Idx].Fs == NULL)) {
    return EFI_NOT_FOUND;
  }
  S = D->Vols[Idx].Fs->Enum (D->Vols[Idx].Fs, (Dir != NULL) ? Dir : L"/", Entries, Count);
  if (EFI_ERROR (S)) {
    *Entries = NULL;
    *Count   = 0;
    return S;
  }
  if (CapacityTotal != NULL) {
    *CapacityTotal = D->Vols[Idx].Capacity;
  }
  if (CapacityFree != NULL) {
    *CapacityFree = D->Vols[Idx].Free;
  }
  return EFI_SUCCESS;
}

STATIC VOID DemoFreeList (VOID *Ctx, FS_ENTRY *Entries) {
  (VOID)Ctx;
  if (Entries != NULL) {
    MemFree (Entries);              /* FS_OPS.Enum = callee 分配，MemFree 归还 */
  }
}

/*
  读文件（预览用）。上限取 PcdEditorMaxFileSize，但**故意多读 1 字节**：
  核心靠 Len 与自己的 EditorMaxBytes 比较来决定是否给"文件太大"提示，
  截断到刚好上限会让"超限"这件事在界面上悄悄消失（用户以为打开的是全文件）。
*/
STATIC EFI_STATUS DemoRead (
  VOID *Ctx, CONST CHAR16 *VolTag, CONST CHAR16 *Path, UINT8 **Bytes, UINTN *Len
  )
{
  DEMO_CTX   *D = (DEMO_CTX *)Ctx;
  INTN       Idx;
  FS_OPS     *Fs;
  FS_HANDLE  *H;
  UINT8      *Buf;
  UINTN      Want, Got, Off;
  EFI_STATUS S;

  if ((D == NULL) || (Bytes == NULL) || (Len == NULL) || (Path == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  *Bytes = NULL;
  *Len   = 0;
  Idx    = TagToIndex (D, VolTag);
  if ((Idx < 0) || (D->Vols[Idx].Fs == NULL)) {
    return EFI_NOT_FOUND;
  }
  Fs = D->Vols[Idx].Fs;
  H  = NULL;
  S  = Fs->Open (Fs, Path, FS_MODE_READ, &H);
  if (EFI_ERROR (S) || (H == NULL)) {
    return S;
  }
  Want = (D->MaxRead == 0) ? 65536u : (D->MaxRead + DEMO_READ_SLACK);
  Buf  = (UINT8 *)AllocatePool (Want + 1);
  if (Buf == NULL) {
    Fs->Close (Fs, H);
    return EFI_OUT_OF_RESOURCES;
  }
  Off = 0;
  while (Off < Want) {
    Got = Want - Off;
    S   = Fs->Read (Fs, H, Buf + Off, &Got);
    if (EFI_ERROR (S) || (Got == 0)) {
      break;                        /* EOF 或读错：已读部分照样可看 */
    }
    Off += Got;
  }
  Buf[Off] = 0;                     /* 尾部 NUL：前端按 UTF-8 贴 label 时不会跑飞 */
  Fs->Close (Fs, H);
  *Bytes = Buf;
  *Len   = Off;
  D->LastBytes = Buf;
  D->LastLen   = Off;
  return EFI_SUCCESS;
}

STATIC VOID DemoFreeBytes (VOID *Ctx, UINT8 *Bytes) {
  DEMO_CTX *D = (DEMO_CTX *)Ctx;

  if (Bytes == NULL) {
    return;
  }
  if ((D != NULL) && (D->LastBytes == Bytes)) {
    D->LastBytes = NULL;            /* 缓冲已归还：行文本回调从此返回 0，绝不悬垂读 */
    D->LastLen   = 0;
  }
  MemFree (Bytes);
}

/*
  行文本回调（GuiLvgl 的预览页用）。
  核心只给了"第 i 行的偏移与长度"，字节在 Ops->Read 交出的缓冲里，
  而那块缓冲的生死只有本装配层知道 → 由这里回答内容。
  控制字符（含 NUL）替换成空格：位图字体没有这些字形，塞进去只会画乱。
*/
STATIC UINTN EFIAPI DemoLineText (VOID *Ctx, UINTN Line, CHAR8 *Utf8, UINTN Cap) {
  DEMO_CTX              *D = (DEMO_CTX *)Ctx;
  CONST GUI_DEMO_LINE   *L;
  UINTN                 i, n;

  if ((D == NULL) || (Utf8 == NULL) || (Cap == 0) || (D->LastBytes == NULL)) {
    return 0;
  }
  L = GuiDemoCoreLine (mCoreForLines, Line);
  if ((L == NULL) || (L->Start >= D->LastLen)) {
    return 0;
  }
  n = L->Len;
  if (L->Start + n > D->LastLen) {
    n = D->LastLen - L->Start;
  }
  if (n > Cap - 1) {
    n = Cap - 1;
  }
  for (i = 0; i < n; i++) {
    UINT8 c = D->LastBytes[L->Start + i];
    Utf8[i] = (CHAR8)((c < 0x20) ? ' ' : c);
  }
  Utf8[n] = 0;
  return n;
}

/* =======================================================================
   动作执行
   ======================================================================= */

/* 在指定卷上找一个能用的 Shell.efi（.nsh 要走嵌套 Shell）。 */
STATIC BOOLEAN FindShellEfi (DEMO_CTX *D, INTN Idx, CHAR16 *Out, UINTN Cap) {
  /* 不加 const：Fs->Info 的形参本来就是 CONST CHAR16 *，这里若把数组声明成
     CONST CHAR16 *const 再强转回 CHAR16 *，反而触发 -Wdiscarded-qualifiers。 */
  STATIC CHAR16 *Names[] = {
    L"/EFI/BOOT/Shell.efi", L"/EFI/BOOT/SHELL.EFI", L"/Shell.efi", L"/SHELL.EFI"
  };
  UINTN      i;
  FS_ENTRY   Ent;

  if ((D == NULL) || (Idx < 0) || (D->Vols[Idx].Fs == NULL)) {
    return FALSE;
  }
  for (i = 0; i < sizeof (Names) / sizeof (Names[0]); i++) {
    ZeroMem (&Ent, sizeof (Ent));
    if (!EFI_ERROR (D->Vols[Idx].Fs->Info (D->Vols[Idx].Fs, Names[i], &Ent)) && !Ent.IsDir) {
      UnicodeSPrint (Out, Cap * sizeof (CHAR16), L"%s%s", D->Tag[Idx], Names[i]);
      return TRUE;
    }
  }
  return FALSE;
}

STATIC EFI_STATUS EFIAPI DemoAction (VOID *Ctx, CONST GUI_DEMO_ACTION *Act) {
  DEMO_CTX   *D = (DEMO_CTX *)Ctx;
  INTN       Idx;
  EFI_STATUS S;

  if ((D == NULL) || (Act == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  switch (Act->Type) {
    case GUI_DEMO_ACT_QUIT:
      LOG ("LAUNCH", "GuiDemo quit");
      D->Quit = TRUE;
      return EFI_SUCCESS;

    case GUI_DEMO_ACT_REBOOT:
      LOG ("LAUNCH", "GuiDemo reset requested");
      return ExecReset ();

    case GUI_DEMO_ACT_RELOAD:
      /* 配置重读在 S23 接（本 Demo 用内置默认菜单，无 launcher.json） */
      LOG ("LAUNCH", "GuiDemo reload ignored (built-in menu)");
      return EFI_SUCCESS;

    case GUI_DEMO_ACT_ITEM:
      /* launcher.json 条目执行：本 Demo 不加载配置（Cfg=NULL），保留分支以防接线后落空 */
      LOG ("LAUNCH", "GuiDemo ACT_ITEM ignored (no launcher.json loaded, idx=%lu)",
           (UINT64)Act->RefIndex);
      return EFI_SUCCESS;

    case GUI_DEMO_ACT_EXEC_APP: {
      CHAR16 Full[GUI_VIEW_PATH_CHARS];
      EFI_STATUS Child;

      Idx = TagToIndex (D, Act->VolTag);
      if ((Idx < 0) || (D->Vols[Idx].Fs == NULL)) {
        LOG ("EXEC", "GuiDemo exec: volume tag unresolved rc=%r", EFI_NOT_FOUND);
        return EFI_NOT_FOUND;
      }
      /* 全限定路径 = "fsN:" + 卷相对路径（RelPath 恒以 '/' 开头，见 GuiViewPathJoin） */
      UnicodeSPrint (Full, sizeof (Full), L"%s%s", D->Tag[Idx], Act->Path);
      Child = EFI_SUCCESS;
      S = ExecEfi (D->Vols[Idx].Fs, Full, NULL, &Child);
      /* EXEC step4 LoadImage 由 ExecImageLib 自己埋；这里补一条"谁触发的" */
      LOG ("EXEC", "GuiDemo ExecEfi rc=%r child=%r", S, Child);
      return S;
    }

    case GUI_DEMO_ACT_EXEC_SCRIPT: {
      CHAR16 Full[GUI_VIEW_PATH_CHARS];
      CHAR16 Shell[GUI_VIEW_PATH_CHARS];
      UINTN  i;

      Idx = TagToIndex (D, Act->VolTag);
      if (Idx < 0) {
        return EFI_NOT_FOUND;
      }
      UnicodeSPrint (Full, sizeof (Full), L"%s%s", D->Tag[Idx], Act->Path);
      if (!FindShellEfi (D, Idx, Shell, GUI_VIEW_PATH_CHARS)) {
        /* 换卷再找一次（Shell 通常只在 ESP 上，用户点的脚本可能在资料区） */
        for (i = 0; i < D->VolCount; i++) {
          if (FindShellEfi (D, (INTN)i, Shell, GUI_VIEW_PATH_CHARS)) {
            break;
          }
        }
        if (i >= D->VolCount) {
          LOG ("EXEC", "GuiDemo ExecNsh: no Shell.efi found on %lu vols", (UINT64)D->VolCount);
          return EFI_NOT_FOUND;
        }
      }
      return ExecNsh (Shell, Full, NULL);
    }

    case GUI_DEMO_ACT_PAGE:
    case GUI_DEMO_ACT_MESSAGE:
    case GUI_DEMO_ACT_CONFIRM:
    case GUI_DEMO_ACT_NONE:
    default:
      return EFI_SUCCESS;           /* 纯状态变化，前端重绘即可 */
  }
}

/* =======================================================================
   入口
   ======================================================================= */

STATIC VOID ReleaseVolumes (DEMO_CTX *D) {
  if (D->Vols != NULL) {
    VolFree (D->Vols, D->VolReal);      /* 用真实数量，别把截断后的计数传下去 */
    D->Vols     = NULL;
    D->VolCount = 0;
    D->VolReal  = 0;
  }
}

STATIC BOOLEAN DetectP3 (DEMO_CTX *D) {
  UINTN i;
  for (i = 0; i < D->VolCount; i++) {
    if (D->Vols[i].IsP3) {
      return TRUE;
    }
  }
  return FALSE;
}

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  DEMO_CTX          *D = &mCtx;
  GUI_DEMO_OPS      Ops;
  GUI_MENU_SOURCE   MenuSrc;
  GUI_DEMO_INIT     Init;
  GUI_FONT_SOURCE   FontSource;
  EFI_STATUS        S;
  EFI_LOADED_IMAGE_PROTOCOL *Li;
  UINT8             *BootDp;
  UINTN             BootDpLen;
  VOID              *FontBody;
  VOID              *FontTitle;
  GUI_DEMO_CORE     *Core;
  GUI_LVGL          *View;
  UINT32            Hor, Ver;

  (VOID)SystemTable;
  gBS->SetWatchdogTimer (0, 0, 0, NULL);

  /* ---- 启动盘身份 + 日志（诊断链路必须最先立起来） ---- */
  BootDp    = NULL;
  BootDpLen = 0;
  Li        = NULL;
  if (!EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Li)) &&
      (Li != NULL) && (Li->FilePath != NULL)) {
    BootDpLen = GetDevicePathSize (Li->FilePath);
    if (BootDpLen != 0) {
      BootDp = AllocateCopyPool (BootDpLen, Li->FilePath);
    }
  }
  (VOID)LogInit (BootDp, BootDpLen);
  /*
    "LAUNCH ... Launcher start" 是 tests/expect/gui-{x64,aa64}.txt 的
    LOG-ASSERT name=launcher_start 判据（LAUNCH.*Launcher start）。图形路径的入口
    埋点必须与文本版 Launcher 同一句话，否则冒烟证据链在 GUI 下断掉。
  */
  LOG ("LAUNCH", "Launcher start (GuiDemo GUI, bootdp=%a, arch=%a)",
       (BootDp != NULL) ? "yes" : "no",
#if defined (MDE_CPU_X64)
       "x64"
#elif defined (MDE_CPU_AARCH64)
       "aa64"
#else
       "?"
#endif
       );

  /* ---- 卷枚举（GUI_DEMO_OPS 的数据源） ---- */
  D->VolReal = 0;
  S = VolEnumerate (&D->Vols, &D->VolReal);
  if (EFI_ERROR (S)) {
    D->Vols     = NULL;
    D->VolReal  = 0;
    LOG ("LAUNCH", "GuiDemo VolEnumerate failed rc=%r", S);
  }
  D->VolCount = D->VolReal;
  if (D->VolCount > GUI_DEMO_MAX_VOLS) {
    D->VolCount = GUI_DEMO_MAX_VOLS;   /* 卷页只显示前 N 个（分页属 S23） */
  }
  {
    UINTN i;
    for (i = 0; i < D->VolCount; i++) {
      UnicodeSPrint (D->Tag[i], sizeof (D->Tag[i]), L"fs%u:", (UINT32)i);
    }
  }
  D->HasP3   = DetectP3 (D);
  D->MaxRead = PcdGet32 (PcdEditorMaxFileSize);

  /* ---- 图形栈：严格按 LvglPort.h 冻结的时序 ---- */
  S = LvglPortInit ();
  if (EFI_ERROR (S)) {
    /* 端口层失败时已把 ConOut 复原并清屏（契约），这里只说明原因、干净退出 */
    Print (L"[GuiDemo] graphics unavailable (%r), staying in text mode\n", S);
    Print (L"[GuiDemo] LVGL port init failed - no GOP framebuffer or pixel format unsupported\n");
    LOG ("LVGLP", "GuiDemo degraded to text: LvglPortInit=%r", S);
    ReleaseVolumes (D);
    if (BootDp != NULL) {
      FreePool (BootDp);
    }
    LogShutdown ();
    return EFI_SUCCESS;
  }
  S = LvglInputInit ();
  if (EFI_ERROR (S)) {
    LOG ("LVGLI", "GuiDemo input init failed rc=%r (mouse/kbd absent)", S);
  }
  LvglPortGetResolution (&Hor, &Ver);
  if ((Hor == 0) || (Ver == 0)) {
    Hor = 1024;
    Ver = 768;
  }

  /*
    这里的 7 个实现刻意不加 EFIAPI：GUI_DEMO_OPS 的函数指针在 GuiDemoCore.h 里
    就是无标注的（FsUefiBackend 的实现同样不加，属仓库既有约定）。X64 上
    EFIAPI = __attribute__((ms_abi))，加了反而与成员类型不一致 → 指针类型告警。
  */
  ZeroMem (&Ops, sizeof (Ops));
  Ops.Ctx         = D;
  Ops.VolumeCount = DemoVolumeCount;
  Ops.VolumeTag   = DemoVolumeTag;
  Ops.VolumeName  = DemoVolumeName;
  Ops.List        = DemoList;
  Ops.FreeList    = DemoFreeList;
  Ops.Read        = DemoRead;
  Ops.FreeBytes   = DemoFreeBytes;

  GuiLvglAcquireFonts (&FontBody, &FontTitle, &FontSource);

  /* 本 Demo 不加载 launcher.json（Cfg=NULL → 核心给内置默认菜单，
     行序：外部介质/文件管理器/编辑器/启动项/返回Shell/重启）。 */
  ZeroMem (&MenuSrc, sizeof (MenuSrc));
#if defined (MDE_CPU_X64)
  MenuSrc.ArchBit = ARCH_X64_BIT;
#elif defined (MDE_CPU_AARCH64)
  MenuSrc.ArchBit = ARCH_AARCH64_BIT;
#else
  MenuSrc.ArchBit = 0xFF;
#endif
  MenuSrc.Cfg                  = NULL;  /* 内置默认菜单（见上） */
  MenuSrc.HasP3                = D->HasP3;
  MenuSrc.BootMenuAvailable    = FALSE;   /* NVRAM 启动项页 = S23 */
  MenuSrc.FileManagerAvailable = TRUE;    /* 内置页，不依赖外部 app */
  MenuSrc.EditorAvailable      = TRUE;

  ZeroMem (&Init, sizeof (Init));
  Init.ScreenWidth     = Hor;
  Init.ScreenHeight    = Ver;
  Init.FontPx          = DEMO_FONT_PX;
  Init.FontSource      = FontSource;
  Init.MouseAvailable  = LvglMouseAvailable ();
  /*
    R6 规则 6：键盘可用性如实上报（两种文本输入协议都没抓到 = FALSE）。
    这只影响状态栏里的提示口径——功能面键盘优先、指针是加速件；反过来
    "键盘缺失 ≠ GUI 不可用"：指针仍可完成全部四页流转（见 README）。
  */
  Init.KeyboardAvailable = (BOOLEAN)(LvglInputGetKbdGroup () != NULL);
  Init.P3Available     = D->HasP3;
  Init.EditorMaxBytes  = D->MaxRead;
  Init.Ops             = &Ops;
  Init.Menu            = &MenuSrc;

  Core = GuiDemoCoreNew (&Init);
  if (Core == NULL) {
    Print (L"[GuiDemo] core init failed (out of memory?)\n");
    LvglInputDeinit ();
    LvglPortDeinit ();
    ReleaseVolumes (D);
    if (BootDp != NULL) {
      FreePool (BootDp);
    }
    LogShutdown ();              /* 与成功路径同一套反序拆解，别把日志句柄漏在 P3 上 */
    return EFI_SUCCESS;
  }
  mCoreForLines = Core;

  View = GuiLvglCreate (Core, LvglInputGetKbdGroup (), FontBody, FontTitle, DemoLineText, D);
  if (View == NULL) {
    Print (L"[GuiDemo] UI build failed (no display?)\n");
    GuiDemoCoreFree (Core);
    LvglInputDeinit ();
    LvglPortDeinit ();
    ReleaseVolumes (D);
    if (BootDp != NULL) {
      FreePool (BootDp);
    }
    LogShutdown ();
    return EFI_SUCCESS;
  }
  GuiLvglSetActionCb (View, DemoAction, D);

  LOG ("LAUNCH", "GuiDemo ready %ux%u mouse=%a vols=%lu p3=%a", Hor, Ver,
       Init.MouseAvailable ? "yes" : "no", (UINT64)D->VolCount, D->HasP3 ? "yes" : "no");

  /* ---- 主循环：Poll 里跑 lv_timer_handler（indev 读 + 重绘 + flush），渲染只补脏 ---- */
  while (!GuiDemoCoreQuitRequested (Core) && !D->Quit) {
    LvglPortPoll ();
    GuiLvglRender (View);
  }

  /* ---- 反序拆解（indev 必须先于 port，见两份契约的头注释） ---- */
  mCoreForLines = NULL;
  GuiLvglDestroy (View);
  GuiDemoCoreFree (Core);
  ReleaseVolumes (D);
  LvglInputDeinit ();
  LvglPortDeinit ();           /* 之后 ConOut 已回到文本模式 */
  LogShutdown ();
  if (BootDp != NULL) {
    FreePool (BootDp);
  }
  Print (L"[GuiDemo] exited cleanly\n");
  return EFI_SUCCESS;
}

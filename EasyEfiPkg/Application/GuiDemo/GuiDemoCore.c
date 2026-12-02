/** @file
  GuiDemo 核心状态机实现（S22；纯逻辑，宿主可测）。

  纪律（AGENTS.md）：只 include Contract 目录下的 .h + 本模块头；内存一律 MemAlloc/MemFree；
  不触 gBS/gRT/LVGL；后端能力全走 GUI_DEMO_OPS。

  三条设计取向（产品原话："整体设计需要简单、简洁，以易用性为最大优先"）：
   1. 一层页 + Esc 返回，不做弹层/模态栈 —— 固件屏幕上"我在哪、怎么回去"必须一眼可答；
   2. 单击即执行，但高危条目（Danger/重启）强制二次确认 —— 少一步操作、不少一道保险；
   3. 所有用户可见文案在本文件里生成（含中文），glue 只贴字符串：
      文案能宿主断言，实机与测试显示同一句话。
**/
#include "GuiDemoCore.h"
#include "Contract/EfiMem.h"

#define GUI_DEMO_DEFAULT_MAX_BYTES  (256u * 1024u)   /* 与 PcdEditorMaxFileSize 默认一致 */

/* GUI_DEMO_HELP_CHARS 已挪到 GuiDemoCore.h（glue 的帮助层缓存同容量） */
/* 预览页 type-ahead 标签 = 每行前 32 个 UCS-2 单元（只认行头，省内存） */
#define GUI_DEMO_ED_PREFIX    32
/* 序号前缀缓冲："1234. " 足够（GUI_TYPEAHEAD_MAX_CHARS=8 位序号 + ". "） */
#define GUI_DEMO_NUM_CHARS    16

/* 页名/提示文案（UTF-8：宿主 U16() 是逐字节强转，中文必须走解码路径，见 GuiView.c 头注释） */
STATIC CONST CHAR8 *const kZhPageMenu    = "启动菜单";
STATIC CONST CHAR8 *const kZhPageVolumes = "选择磁盘";
STATIC CONST CHAR8 *const kZhPageFiles   = "文件管理器";
STATIC CONST CHAR8 *const kZhPageEditor  = "文本预览（只读）";
STATIC CONST CHAR8 *const kZhUpLabel     = "上一级";

STATIC CONST CHAR8 *const kMsgConfirmReset   = "确认要重启电脑？按 Y 执行，按 N 取消";
STATIC CONST CHAR8 *const kMsgConfirmItem    = "这是高危条目，确认执行？按 Y 执行，按 N 取消：";
STATIC CONST CHAR8 *const kMsgCancel         = "已取消";
STATIC CONST CHAR8 *const kMsgQuit           = "退出图形界面，返回 Shell";
STATIC CONST CHAR8 *const kMsgBootTodo       = "固件启动项页在 S23 接入，请先用文本版 Launcher";
STATIC CONST CHAR8 *const kMsgAutoTodo       = "外部介质发现在 S23 接入，请先用文本版 Launcher";
STATIC CONST CHAR8 *const kMsgEditHint       = "编辑请先在文件管理器里选一个文本文件";
STATIC CONST CHAR8 *const kMsgReadOnly       = "预览模式不修改文件（按 Esc 返回文件列表）";
STATIC CONST CHAR8 *const kMsgNoVolumes      = "没有可访问的卷";
STATIC CONST CHAR8 *const kMsgListErr        = "列出目录失败：";
STATIC CONST CHAR8 *const kMsgReadErr        = "读取文件失败：";
STATIC CONST CHAR8 *const kMsgTooBigPre      = "文件 ";
STATIC CONST CHAR8 *const kMsgTooBigMid      = " 字节，超过上限 ";
STATIC CONST CHAR8 *const kMsgTooBigTail     = " 字节，没打开（大文件请用 Shell 里的工具）";
STATIC CONST CHAR8 *const kMsgTooManyLines   = "文件行数过多，只预览前 ";
STATIC CONST CHAR8 *const kMsgLinesTail      = " 行";
STATIC CONST CHAR8 *const kMsgNotOpenable    = "这个文件 Demo 不打开（可执行的 .efi/.nsh 与文本文件以外）";

/* R6 键盘优先新增文案（UTF-8；键位清单本体来自契约表，这里只补模态框自己的话） */
STATIC CONST CHAR8 *const kZhHelpHead      = "键盘帮助 · 本页键位（Esc 或 Enter 关闭）\n";
STATIC CONST CHAR8 *const kZhKeyBarSep     = "   输入:";
STATIC CONST CHAR8 *const kZhFilterPrefix  = "筛选:";
STATIC CONST CHAR8 *const kZhFilterDone    = "已过滤：只显示包含输入的路径项（F 重新输入，Esc 撤销）";
STATIC CONST CHAR8 *const kZhFilterOff     = "已取消过滤";
STATIC CONST CHAR8 *const kZhFilterCancel  = "已撤销本次过滤输入";
STATIC CONST CHAR8 *const kZhSortName      = "排序：名称";
STATIC CONST CHAR8 *const kZhSortSize      = "排序：大小";
STATIC CONST CHAR8 *const kZhSortTime      = "排序：时间";
STATIC CONST CHAR8 *const kZhSortExt       = "排序：扩展名";
STATIC CONST CHAR8 *const kZhSortDesc      = "（降序）";
STATIC CONST CHAR8 *const kZhSortAsc       = "（升序）";

struct GUI_DEMO_CORE {
  CONST GUI_DEMO_OPS *Ops;
  GUI_DEMO_PAGE       Page;
  UINTN               ScreenW;
  UINTN               ScreenH;
  UINTN               FontPx;
  UINTN               EditorMaxBytes;
  GUI_RECT            ListRect;
  CHAR16              PageNames[4][GUI_VIEW_SMALL_CHARS];
  CHAR16              UpLabel[GUI_VIEW_SMALL_CHARS];

  /* 菜单页 */
  GUI_MENU_SOURCE     MenuSrc;
  GUI_MENU_VIEW      *Menu;

  /* 卷页（列表几何复用 GUI_LIST_VIEW，行文本来自下面两组数组） */
  CHAR16              VolTag[GUI_DEMO_MAX_VOLS][GUI_VIEW_SMALL_CHARS];
  CHAR16              VolLabel[GUI_DEMO_MAX_VOLS][GUI_VIEW_SMALL_CHARS];
  UINTN               VolCount;
  UINTN               VolSelected;
  GUI_LIST_VIEW       VolList;
  BOOLEAN             VolsReady;

  /* 文件页 */
  CHAR16              CurVol[GUI_VIEW_SMALL_CHARS];
  GUI_FM_VIEW        *Fm;

  /* 预览页 */
  GUI_EDITOR_VIEW     Editor;
  UINT8              *Bytes;
  UINTN               BytesLen;
  GUI_DEMO_LINE      *Lines;
  UINTN               LineCount;

  /* 状态栏 / 提示 / 二次确认 */
  GUI_FONT_SOURCE     FontSource;
  BOOLEAN             MouseAvailable;
  BOOLEAN             KeyboardAvailable;
  BOOLEAN             P3Available;
  CHAR16              Message[GUI_VIEW_STATUS_CHARS];
  BOOLEAN             MessageIsError;
  GUI_STATUS_VIEW     Status;
  BOOLEAN             Pending;
  GUI_DEMO_ACTION     PendingAct;
  BOOLEAN             Quit;

  /* R6 键盘优先状态（S22 R6 契约：焦点区 / 打字直达 / 帮助层 / 过滤草稿）。
     Focus.Type 只在模态（Pending 确认、HelpOn）时被 EnterModal/ExitModal 改动，
     页面切换统一 PageFocusInit 复位 —— glue 的 lv_group 对齐读的就是这里。 */
  GUI_FOCUS_STATE     Focus;
  GUI_TYPEAHEAD       Type;
  BOOLEAN             HelpOn;
  CHAR16              HelpText[GUI_DEMO_HELP_CHARS];
  BOOLEAN             FilterDrafting;          /* 文件页 'F' 后：逐键实时过滤 */
  CHAR16              FilterPrev[GUI_VIEW_SMALL_CHARS];
  CHAR16              KeyBarText[GUI_VIEW_STATUS_CHARS];

  /* type-ahead 标签收集用的可增长暂存（MemAlloc/MemFree 配对，Free 里归还） */
  CONST CHAR16      **LabelPtrs;               /* 每行一个裸标签指针 */
  BOOLEAN            *LabelEnabled;            /* 仅菜单页填（灰显行跳过） */
  UINTN              LabelCap;                 /* 上面两个数组的容量 */
  CHAR16            *EdLabelBuf;               /* 预览页行前缀（行主序定长块） */
  UINTN              EdLabelRows;              /* EdLabelBuf 已构建的行数 */
};

/* ---------------- 内部小助手 ---------------- */

STATIC VOID ActClear (GUI_DEMO_ACTION *A) {
  if (A == NULL) {
    return;
  }
  A->Type = GUI_DEMO_ACT_NONE;
  A->RefIndex = 0;
  A->VolTag[0] = 0;
  A->Path[0] = 0;
  A->Message[0] = 0;
}

STATIC VOID RefreshStatus (GUI_DEMO_CORE *C) {
  GUI_STATUS_SOURCE S;

  S.PageName          = C->PageNames[C->Page];
  S.ErrorBanner       = C->MessageIsError ? C->Message : NULL;
  S.Extra             = (C->MessageIsError || C->Message[0] == 0) ? NULL : C->Message;
  S.FontSource        = C->FontSource;
  S.MouseAvailable    = C->MouseAvailable;
  S.KeyboardAvailable = C->KeyboardAvailable;
  S.P3Available       = C->P3Available;
  S.Width             = C->ScreenW;
  S.Height            = C->ScreenH;
  S.FontPx            = C->FontPx;
  (VOID)GuiViewStatusBuild (&C->Status, &S);   /* 输出为内嵌结构，无失败路径 */
}

/* 提示：写进 Message（状态栏可见）同时填 Action（glue 可选择弹窗/横幅显示） */
STATIC VOID Say (GUI_DEMO_CORE *C, GUI_DEMO_ACTION *Act, BOOLEAN IsError,
                 CONST CHAR8 *Pre, CONST CHAR16 *Mid, CONST CHAR8 *Post) {
  GuiViewStrCopy (C->Message, GUI_VIEW_STATUS_CHARS, U16 (""));
  if (Pre != NULL) {
    GuiViewStrCatZh (C->Message, GUI_VIEW_STATUS_CHARS, Pre);
  }
  if (Mid != NULL) {
    GuiViewStrCat (C->Message, GUI_VIEW_STATUS_CHARS, Mid);
  }
  if (Post != NULL) {
    GuiViewStrCatZh (C->Message, GUI_VIEW_STATUS_CHARS, Post);
  }
  C->MessageIsError = IsError;
  RefreshStatus (C);
  if (Act != NULL) {
    ActClear (Act);
    Act->Type = GUI_DEMO_ACT_MESSAGE;
    GuiViewStrCopy (Act->Message, GUI_VIEW_STATUS_CHARS, C->Message);
  }
}

/* 后缀判定（不区分大小写，只看名字尾巴；GUI_FM_ROW 的 CanExec 已合并 .efi/.nsh） */
STATIC BOOLEAN EndsWithCi (CONST CHAR16 *Name, CONST CHAR8 *ExtLower) {
  UINTN N = EfiStrLen (Name), E = 0, i;
  while (ExtLower[E] != 0) {
    E++;
  }
  if (E == 0 || N < E) {
    return FALSE;
  }
  for (i = 0; i < E; i++) {
    CHAR16 c = Name[N - E + i];
    if (c >= (CHAR16)'A' && c <= (CHAR16)'Z') {
      c = (CHAR16)(c + 32);
    }
    if (c != (CHAR16)(UINT8)ExtLower[i]) {
      return FALSE;
    }
  }
  return TRUE;
}

STATIC VOID ReleaseEditor (GUI_DEMO_CORE *C) {
  if (C->Bytes != NULL && C->Ops != NULL && C->Ops->FreeBytes != NULL) {
    C->Ops->FreeBytes (C->Ops->Ctx, C->Bytes);
  }
  C->Bytes = NULL;
  C->BytesLen = 0;
  if (C->Lines != NULL) {
    MemFree (C->Lines);
  }
  C->Lines = NULL;
  C->LineCount = 0;
  /* 行前缀缓存与缓冲同生死（缓冲已归还，缓存里的字节不再存在） */
  if (C->EdLabelBuf != NULL) {
    MemFree (C->EdLabelBuf);
    C->EdLabelBuf = NULL;
  }
  C->EdLabelRows = 0;
}

STATIC VOID ReleaseFm (GUI_DEMO_CORE *C) {
  if (C->Fm != NULL) {
    GuiViewFmFree (C->Fm);
    C->Fm = NULL;
  }
}

/* ---------------- R6 键盘优先：前向声明（跨节使用，实现见"键盘优先"一节） ---------------- */

STATIC UINT32   PageKindOf (GUI_DEMO_PAGE Page);
STATIC VOID     RefreshKeyBar (IN OUT GUI_DEMO_CORE *C);
STATIC VOID     PageFocusInit (IN OUT GUI_DEMO_CORE *C);
STATIC VOID     PointerTouch (IN OUT GUI_DEMO_CORE *C);

/* ---------------- 卷页 ---------------- */

STATIC VOID RefreshVolumes (GUI_DEMO_CORE *C) {
  UINTN i, N = 0;

  C->VolCount = 0;
  C->VolsReady = FALSE;
  if (C->Ops == NULL || C->Ops->VolumeCount == NULL) {
    return;
  }
  N = C->Ops->VolumeCount (C->Ops->Ctx);
  if (N > GUI_DEMO_MAX_VOLS) {
    N = GUI_DEMO_MAX_VOLS;                     /* 视口最多也只显示这些；更多卷属 S23 分页 */
  }
  for (i = 0; i < N; i++) {
    C->VolTag[i][0] = 0;
    C->VolLabel[i][0] = 0;
    if (C->Ops->VolumeTag != NULL) {
      C->Ops->VolumeTag (C->Ops->Ctx, i, C->VolTag[i], GUI_VIEW_SMALL_CHARS);
    }
    if (C->Ops->VolumeName != NULL) {
      C->Ops->VolumeName (C->Ops->Ctx, i, C->VolLabel[i], GUI_VIEW_SMALL_CHARS);
    }
    if (C->VolTag[i][0] != 0) {
      C->VolCount++;
    }
  }
  GuiViewListInit (&C->VolList, &C->ListRect, C->FontPx, C->VolCount);
  C->VolSelected = 0;
  C->VolsReady = (BOOLEAN)(C->VolCount > 0);
}

/* ---------------- 文件页 ---------------- */

STATIC EFI_STATUS OpenDir (GUI_DEMO_CORE *C, CONST CHAR16 *Dir, GUI_DEMO_ACTION *Act) {
  FS_ENTRY    *Entries;
  UINTN        Count;
  UINT64       Total, Free;
  EFI_STATUS   S;
  CHAR16       Label[GUI_VIEW_SMALL_CHARS];
  UINTN        i;

  if (C->Ops == NULL || C->Ops->List == NULL) {
    Say (C, Act, TRUE, kMsgListErr, NULL, "后端未就绪");
    return EFI_UNSUPPORTED;
  }
  Entries = NULL;
  Count   = 0;
  Total   = 0;
  Free    = 0;
  S       = C->Ops->List (C->Ops->Ctx, C->CurVol, Dir, &Entries, &Count, &Total, &Free);
  if (EFI_ERROR (S) || Entries == NULL) {
    GuiViewStrCopy (Label, GUI_VIEW_SMALL_CHARS, C->CurVol);
    Say (C, Act, TRUE, kMsgListErr, Label, NULL);
    return (S == EFI_SUCCESS) ? EFI_DEVICE_ERROR : S;
  }
  ReleaseFm (C);
  /* 面包屑里的卷显示名："fs1: TOOLKIT (NTFS)" —— 用户靠标签认盘，不认 fsN: */
  Label[0] = 0;
  for (i = 0; i < C->VolCount; i++) {
    if (EfiStrCmp (C->VolTag[i], C->CurVol) == 0) {
      GuiViewStrCopy (Label, GUI_VIEW_SMALL_CHARS, C->VolLabel[i]);
      break;
    }
  }
  if (Label[0] == 0) {
    GuiViewStrCopy (Label, GUI_VIEW_SMALL_CHARS, C->CurVol);
  } else {
    GuiViewStrCat (Label, GUI_VIEW_SMALL_CHARS, U16 (" "));
    GuiViewStrCat (Label, GUI_VIEW_SMALL_CHARS, C->CurVol);
  }
  S = GuiViewFmBuild (&C->Fm, Entries, Count, Label, Dir, Total, Free, &C->ListRect, C->FontPx);
  if (C->Ops->FreeList != NULL) {
    C->Ops->FreeList (C->Ops->Ctx, Entries);
  }
  if (EFI_ERROR (S) || C->Fm == NULL) {
    C->Fm = NULL;
    Say (C, Act, TRUE, kMsgListErr, Dir, NULL);
    return S;
  }
  GuiViewStrCopy (C->Message, GUI_VIEW_STATUS_CHARS, U16 (""));
  C->MessageIsError = FALSE;
  /* 行集换了：序号/type-ahead 基准作废，键位条重算 */
  GuiViewTypeAheadReset (&C->Type);
  RefreshKeyBar (C);
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EnterVolume (GUI_DEMO_CORE *C, UINTN Index, GUI_DEMO_ACTION *Act) {
  if (Index >= C->VolCount) {
    return EFI_NOT_FOUND;
  }
  GuiViewStrCopy (C->CurVol, GUI_VIEW_SMALL_CHARS, C->VolTag[Index]);
  if (EFI_ERROR (OpenDir (C, U16 ("/"), Act))) {
    return EFI_NOT_FOUND;                      /* 提示已写进 Message/Act */
  }
  C->Page = GUI_DEMO_PAGE_FILES;
  PageFocusInit (C);                          /* 焦点回 LIST + 清 type-ahead/过滤草稿 */
  if (Act != NULL) {
    Act->Type = GUI_DEMO_ACT_PAGE;
  }
  return EFI_SUCCESS;
}

/* ---------------- 预览页 ---------------- */

/*
  按字节切行（LF / CRLF 都认，末行无换行也算一行）。
  为什么自己切而不链 EditorModelLib：Demo 只做只读预览，EditorModel 是"可编辑 +
  撤销 + 保存"的重型模型（S22 的 GUI Editor 页面才用它）；这里只需要
  "第 k 行从哪儿开始、多长"，纯算术，宿主可测。
*/
STATIC UINTN SplitLines (CONST UINT8 *B, UINTN Len, GUI_DEMO_LINE *Lines, UINTN Max) {
  UINTN n = 0, i = 0, start = 0;

  while (i < Len && n < Max) {
    if (B[i] == 0x0A) {
      Lines[n].Start  = start;
      Lines[n].HasCr  = (BOOLEAN)(i > start && B[i - 1] == 0x0D);
      Lines[n].Len    = i - start - (Lines[n].HasCr ? 1 : 0);
      n++;
      i++;
      start = i;
    } else {
      i++;
    }
  }
  if (i < Len && n < Max) {                    /* 末行没有换行符 */
    Lines[n].Start = start;
    Lines[n].HasCr = FALSE;
    Lines[n].Len   = i - start;
    n++;
  }
  return n;
}

STATIC EFI_STATUS LoadFile (GUI_DEMO_CORE *C, CONST CHAR16 *RelPath, GUI_DEMO_ACTION *Act) {
  UINT8       *Bytes;
  UINTN        Len, Count, i, CrLf = 0, Lf = 0;
  EFI_STATUS   S;
  MODEL_INFO   Info;
  CHAR16       Name[GUI_VIEW_NAME_CHARS];
  CHAR16       Full[GUI_VIEW_PATH_CHARS];

  if (C->Ops == NULL || C->Ops->Read == NULL) {
    Say (C, Act, TRUE, kMsgReadErr, RelPath, NULL);
    return EFI_UNSUPPORTED;
  }
  Bytes = NULL;
  Len   = 0;
  S     = C->Ops->Read (C->Ops->Ctx, C->CurVol, RelPath, &Bytes, &Len);
  if (EFI_ERROR (S) || Bytes == NULL) {
    Say (C, Act, TRUE, kMsgReadErr, RelPath, NULL);
    return (S == EFI_SUCCESS) ? EFI_DEVICE_ERROR : S;
  }
  if (Len > C->EditorMaxBytes) {
    if (C->Ops->FreeBytes != NULL) {
      C->Ops->FreeBytes (C->Ops->Ctx, Bytes);
    }
    GuiViewStrCopy (C->Message, GUI_VIEW_STATUS_CHARS, U16 (""));
    GuiViewStrCatZh (C->Message, GUI_VIEW_STATUS_CHARS, kMsgTooBigPre);
    GuiViewStrCatNum (C->Message, GUI_VIEW_STATUS_CHARS, Len);
    GuiViewStrCatZh (C->Message, GUI_VIEW_STATUS_CHARS, kMsgTooBigMid);
    GuiViewStrCatNum (C->Message, GUI_VIEW_STATUS_CHARS, C->EditorMaxBytes);
    GuiViewStrCatZh (C->Message, GUI_VIEW_STATUS_CHARS, kMsgTooBigTail);
    C->MessageIsError = TRUE;
    RefreshStatus (C);
    if (Act != NULL) {
      ActClear (Act);
      Act->Type = GUI_DEMO_ACT_MESSAGE;
      GuiViewStrCopy (Act->Message, GUI_VIEW_STATUS_CHARS, C->Message);
    }
    return EFI_BAD_BUFFER_SIZE;
  }

  ReleaseEditor (C);
  Count = 1;
  for (i = 0; i < Len; i++) {
    if (Bytes[i] == 0x0A) {
      Count++;
    }
  }
  if (Count > GUI_DEMO_MAX_LINES) {
    Count = GUI_DEMO_MAX_LINES;
  }
  C->Lines = (GUI_DEMO_LINE *)MemAlloc (sizeof (GUI_DEMO_LINE) * (Count + 1));
  if (C->Lines == NULL) {
    if (C->Ops->FreeBytes != NULL) {
      C->Ops->FreeBytes (C->Ops->Ctx, Bytes);
    }
    Say (C, Act, TRUE, NULL, NULL, "内存不足，没打开预览");
    return EFI_OUT_OF_RESOURCES;
  }
  C->Bytes     = Bytes;
  C->BytesLen  = Len;
  C->LineCount = SplitLines (Bytes, Len, C->Lines, GUI_DEMO_MAX_LINES);

  for (i = 0; i < C->LineCount; i++) {
    if (C->Lines[i].HasCr) {
      CrLf++;
    } else {
      Lf++;
    }
  }

  /* 文件名 = 路径尾段；标题面包屑 = 当前目录 + 文件名 */
  {
    UINTN L = EfiStrLen (RelPath), j = L;
    while (j > 0 && RelPath[j - 1] != (CHAR16)'/' && RelPath[j - 1] != (CHAR16)'\\') {
      j--;
    }
    GuiViewStrCopy (Name, GUI_VIEW_NAME_CHARS, RelPath + j);
  }
  GuiViewPathJoin (C->Fm != NULL ? C->Fm->Path : U16 ("/"), Name, Full, GUI_VIEW_PATH_CHARS);
  GuiViewEditorInit (&C->Editor, &C->ListRect, C->FontPx, 0, Name, Full);

  Info.LineCount   = C->LineCount;
  Info.CursorLine  = 0;
  Info.CursorCol   = 0;
  Info.HasBom      = (BOOLEAN)(Len >= 3 && Bytes[0] == 0xEF && Bytes[1] == 0xBB && Bytes[2] == 0xBF);
  Info.DominantEol = (UINT8)((CrLf > Lf) ? 1 : 0);
  Info.Modified    = FALSE;
  Info.ByteSize    = Len;
  GuiViewEditorSync (&C->Editor, &Info);

  C->Page = GUI_DEMO_PAGE_EDITOR;
  GuiViewStrCopy (C->Message, GUI_VIEW_STATUS_CHARS, U16 (""));
  C->MessageIsError = FALSE;
  if (C->LineCount >= GUI_DEMO_MAX_LINES) {
    GuiViewStrCatZh (C->Message, GUI_VIEW_STATUS_CHARS, kMsgTooManyLines);
    GuiViewStrCatNum (C->Message, GUI_VIEW_STATUS_CHARS, C->LineCount);
    GuiViewStrCatZh (C->Message, GUI_VIEW_STATUS_CHARS, kMsgLinesTail);
  }
  PageFocusInit (C);
  if (Act != NULL) {
    ActClear (Act);
    Act->Type = GUI_DEMO_ACT_PAGE;
    GuiViewStrCopy (Act->Path, GUI_VIEW_PATH_CHARS, RelPath);
    GuiViewStrCopy (Act->Message, GUI_VIEW_STATUS_CHARS, C->Message);
  }
  return EFI_SUCCESS;
}

/* ---------------- 动作编排 ---------------- */

/* 文件行的"执行"：目录进入 / .efi 启动 / .nsh 跑脚本 / 文本预览 / 其余提示 */
STATIC EFI_STATUS ActivateFile (GUI_DEMO_CORE *C, CONST GUI_FM_ROW *R, GUI_DEMO_ACTION *Act) {
  if (R == NULL) {
    return EFI_NOT_FOUND;
  }
  if (R->IsDir) {
    if (EFI_ERROR (OpenDir (C, R->RelPath, Act))) {
      return EFI_NOT_FOUND;                    /* 空目录/读失败：留在原页，提示已给出 */
    }
    if (Act != NULL) {
      Act->Type = GUI_DEMO_ACT_PAGE;
    }
    return EFI_SUCCESS;
  }
  if (R->CanExec && EndsWithCi (R->Name, "nsh")) {
    if (Act != NULL) {
      Act->Type = GUI_DEMO_ACT_EXEC_SCRIPT;
      GuiViewStrCopy (Act->VolTag, GUI_VIEW_SMALL_CHARS, C->CurVol);
      GuiViewStrCopy (Act->Path, GUI_VIEW_PATH_CHARS, R->RelPath);
    }
    return EFI_SUCCESS;
  }
  if (R->CanExec) {
    if (Act != NULL) {
      Act->Type = GUI_DEMO_ACT_EXEC_APP;
      GuiViewStrCopy (Act->VolTag, GUI_VIEW_SMALL_CHARS, C->CurVol);
      GuiViewStrCopy (Act->Path, GUI_VIEW_PATH_CHARS, R->RelPath);
    }
    return EFI_SUCCESS;
  }
  if (R->CanEdit) {
    return LoadFile (C, R->RelPath, Act);
  }
  Say (C, Act, FALSE, kMsgNotOpenable, NULL, NULL);
  return EFI_SUCCESS;
}

/* 菜单行的"执行"：内置项直接切页，工作项/重启转成动作（危险项先二次确认） */
STATIC EFI_STATUS ActivateMenuRow (GUI_DEMO_CORE *C, UINTN Row, GUI_DEMO_ACTION *Act) {
  CONST GUI_MENU_ROW *R;

  if (C->Menu == NULL || Row >= C->Menu->RowCount) {
    return EFI_NOT_FOUND;
  }
  R = &C->Menu->Rows[Row];
  if (!R->Enabled) {
    /* 灰显行点击不给执行，但把"为什么不行"顶到状态栏（用户不必再猜） */
    Say (C, Act, FALSE, NULL, R->Sub, NULL);
    return EFI_ACCESS_DENIED;
  }

  switch (R->Kind) {
    case GUI_ROW_FILE_MANAGER:
      RefreshVolumes (C);
      if (!C->VolsReady) {
        Say (C, Act, TRUE, kMsgNoVolumes, NULL, NULL);
        return EFI_NOT_FOUND;
      }
      C->Page = GUI_DEMO_PAGE_VOLUMES;
      PageFocusInit (C);
      if (Act != NULL) {
        Act->Type = GUI_DEMO_ACT_PAGE;
      }
      return EFI_SUCCESS;

    case GUI_ROW_EDITOR:
      Say (C, Act, FALSE, kMsgEditHint, NULL, NULL);
      RefreshVolumes (C);
      if (C->VolsReady) {
        C->Page = GUI_DEMO_PAGE_VOLUMES;       /* 顺手把用户带到能选文件的地方 */
        PageFocusInit (C);
      }
      return EFI_SUCCESS;

    case GUI_ROW_BOOT_MENU:
      Say (C, Act, FALSE, kMsgBootTodo, NULL, NULL);
      return EFI_SUCCESS;

    case GUI_ROW_DISCOVERY:
      Say (C, Act, FALSE, kMsgAutoTodo, NULL, NULL);
      return EFI_SUCCESS;

    case GUI_ROW_SHELL:
      C->Quit = TRUE;
      if (Act != NULL) {
        ActClear (Act);
        Act->Type = GUI_DEMO_ACT_QUIT;
        GuiViewStrCatZh (Act->Message, GUI_VIEW_STATUS_CHARS, kMsgQuit);
      }
      return EFI_SUCCESS;

    case GUI_ROW_RESET:
      if (Act != NULL) {
        ActClear (Act);
        Act->Type = GUI_DEMO_ACT_REBOOT;
      }
      return EFI_SUCCESS;

    case GUI_ROW_WORK:
    default:
      if (Act != NULL) {
        ActClear (Act);
        Act->Type     = GUI_DEMO_ACT_ITEM;
        Act->RefIndex = R->RefIndex;
        if (C->MenuSrc.Cfg != NULL && R->RefIndex < C->MenuSrc.Cfg->Count) {
          GuiViewAsciiToU16 (C->MenuSrc.Cfg->Items[R->RefIndex].Path,
                             Act->Path, GUI_VIEW_PATH_CHARS);
        }
      }
      return EFI_SUCCESS;
  }
}

/* 需要二次确认吗（design §5.5：高危条目 Y/N） */
STATIC BOOLEAN NeedsConfirm (GUI_DEMO_CORE *C, GUI_DEMO_PAGE Page, UINTN Row) {
  CONST GUI_MENU_ROW *R;

  if (Page != GUI_DEMO_PAGE_MENU || C->Menu == NULL || Row >= C->Menu->RowCount) {
    return FALSE;
  }
  R = &C->Menu->Rows[Row];
  if (R->Kind == GUI_ROW_RESET) {
    return TRUE;
  }
  if (R->Kind == GUI_ROW_WORK && R->Danger && C->MenuSrc.Cfg != NULL &&
      R->RefIndex < C->MenuSrc.Cfg->Count) {
    return TRUE;
  }
  return FALSE;
}

STATIC VOID AskConfirm (GUI_DEMO_CORE *C, GUI_DEMO_PAGE Page, UINTN Row, GUI_DEMO_ACTION *Act) {
  CONST GUI_MENU_ROW *R = &C->Menu->Rows[Row];

  C->Pending = TRUE;
  ActClear (&C->PendingAct);
  (VOID)ActivateMenuRow (C, Row, &C->PendingAct);       /* 先把真实动作备好，答复后再放行 */
  if (Act != NULL) {
    ActClear (Act);
    Act->Type     = GUI_DEMO_ACT_CONFIRM;
    Act->RefIndex = R->RefIndex;
    GuiViewStrCopy (Act->Path, GUI_VIEW_PATH_CHARS, C->PendingAct.Path);
    if (R->Kind == GUI_ROW_RESET) {
      GuiViewStrCatZh (Act->Message, GUI_VIEW_STATUS_CHARS, kMsgConfirmReset);
    } else {
      GuiViewStrCatZh (Act->Message, GUI_VIEW_STATUS_CHARS, kMsgConfirmItem);
      GuiViewStrCat (Act->Message, GUI_VIEW_STATUS_CHARS, R->Name);
    }
  }
  /* 提示同时进状态栏：glue 不做额外处理也能看见"在等什么" */
  GuiViewStrCopy (C->Message, GUI_VIEW_STATUS_CHARS, (Act != NULL) ? Act->Message : U16 (""));
  C->MessageIsError = TRUE;
  GuiViewFocusEnterModal (&C->Focus);           /* 确认框 = 模态：Tab 锁在对话框里（glue 同步冻结 group） */
  GuiViewTypeAheadReset (&C->Type);             /* 打字缓冲不得跨进确认态（防止"Y"既选行又答确认） */
  RefreshKeyBar (C);
  RefreshStatus (C);
}

STATIC EFI_STATUS ActivateSelected (GUI_DEMO_CORE *C, GUI_DEMO_ACTION *Act) {
  switch (C->Page) {
    case GUI_DEMO_PAGE_MENU:
      if (C->Menu == NULL) {
        return EFI_NOT_FOUND;
      }
      if (NeedsConfirm (C, C->Page, C->Menu->Selected)) {
        AskConfirm (C, C->Page, C->Menu->Selected, Act);
        return EFI_SUCCESS;
      }
      if (Act != NULL) {
        ActClear (Act);
      }
      return ActivateMenuRow (C, C->Menu->Selected, Act);

    case GUI_DEMO_PAGE_VOLUMES:
      if (Act != NULL) {
        ActClear (Act);
      }
      return EnterVolume (C, C->VolSelected, Act);

    case GUI_DEMO_PAGE_FILES:
      if (C->Fm == NULL) {
        return EFI_NOT_FOUND;
      }
      if (Act != NULL) {
        ActClear (Act);
      }
      return ActivateFile (C, GuiViewFmCurrent (C->Fm), Act);

    case GUI_DEMO_PAGE_EDITOR:
    default:
      Say (C, Act, FALSE, kMsgReadOnly, NULL, NULL);
      return EFI_SUCCESS;
  }
}

/* 列表页移动：Dir>0 下移；Wrap 只对菜单页开启（长文件列表环绕更迷路） */
STATIC EFI_STATUS MoveOnPage (GUI_DEMO_CORE *C, INTN Step, BOOLEAN PageJump) {
  switch (C->Page) {
    case GUI_DEMO_PAGE_MENU:
      if (C->Menu == NULL) {
        return EFI_NOT_FOUND;
      }
      if (PageJump) {
        INTN Dir = (Step > 0) ? 1 : -1;
        GuiViewPageBy (&C->Menu->List, Dir, &C->Menu->Selected);
        return EFI_SUCCESS;
      }
      return GuiViewMenuMove (C->Menu, Step, TRUE);

    case GUI_DEMO_PAGE_VOLUMES:
      if (C->VolCount == 0) {
        return EFI_NOT_FOUND;
      }
      {
        INTN T = (INTN)C->VolSelected + (PageJump ? Step * 4 : Step);
        if (T < 0) {
          T = 0;
        }
        if (T >= (INTN)C->VolCount) {
          T = (INTN)C->VolCount - 1;
        }
        C->VolSelected = (UINTN)T;
        GuiViewScrollTo (&C->VolList, C->VolSelected);
      }
      return EFI_SUCCESS;

    case GUI_DEMO_PAGE_FILES:
      if (C->Fm == NULL) {
        return EFI_NOT_FOUND;
      }
      if (PageJump) {
        INTN Dir = (Step > 0) ? 1 : -1;
        GuiViewPageBy (&C->Fm->List, Dir, &C->Fm->Selected);
        return EFI_SUCCESS;
      }
      return GuiViewFmMove (C->Fm, Step);

    case GUI_DEMO_PAGE_EDITOR:
    default:
      return EFI_NOT_FOUND;
  }
}

/* 编辑预览页光标移动（只读，故不做插入/删除） */
STATIC EFI_STATUS MoveCursor (GUI_DEMO_CORE *C, GUI_DEMO_KEY Key) {
  INTN T;

  if (C->LineCount == 0) {
    return EFI_NOT_FOUND;
  }
  switch (Key) {
    case GUI_DEMO_KEY_UP:
      T = (INTN)C->Editor.CursorLine - 1;
      C->Editor.CursorLine = (UINTN)((T < 0) ? 0 : T);
      break;
    case GUI_DEMO_KEY_DOWN:
      T = (INTN)C->Editor.CursorLine + 1;
      if (T >= (INTN)C->LineCount) {
        T = (INTN)C->LineCount - 1;
      }
      C->Editor.CursorLine = (UINTN)T;
      break;
    case GUI_DEMO_KEY_LEFT:
      T = (INTN)C->Editor.CursorCol - 1;
      C->Editor.CursorCol = (UINTN)((T < 0) ? 0 : T);
      break;
    case GUI_DEMO_KEY_RIGHT:
      C->Editor.CursorCol = C->Editor.CursorCol + 1;
      break;
    case GUI_DEMO_KEY_PGUP:
    case GUI_DEMO_KEY_PGDN:
      T = (INTN)C->Editor.CursorLine +
          ((Key == GUI_DEMO_KEY_PGDN) ? (INTN)C->Editor.List.M.VisibleRows
                                      : -(INTN)C->Editor.List.M.VisibleRows);
      if (T < 0) {
        T = 0;
      }
      if (T >= (INTN)C->LineCount) {
        T = (INTN)C->LineCount - 1;
      }
      C->Editor.CursorLine = (UINTN)T;
      break;
    default:
      return EFI_INVALID_PARAMETER;
  }
  return GuiViewEditorReveal (&C->Editor);
}

STATIC EFI_STATUS GoBack (GUI_DEMO_CORE *C, GUI_DEMO_ACTION *Act) {
  switch (C->Page) {
    case GUI_DEMO_PAGE_EDITOR:
      ReleaseEditor (C);
      C->Page = GUI_DEMO_PAGE_FILES;
      break;
    case GUI_DEMO_PAGE_FILES:
      ReleaseFm (C);
      ReleaseEditor (C);
      C->Page = GUI_DEMO_PAGE_VOLUMES;
      if (!C->VolsReady) {
        RefreshVolumes (C);
      }
      if (!C->VolsReady) {
        C->Page = GUI_DEMO_PAGE_MENU;          /* 卷没了就退回主菜单 */
      }
      break;
    case GUI_DEMO_PAGE_VOLUMES:
      C->Page = GUI_DEMO_PAGE_MENU;
      break;
    case GUI_DEMO_PAGE_MENU:
    default:
      C->Quit = TRUE;
      if (Act != NULL) {
        ActClear (Act);
        Act->Type = GUI_DEMO_ACT_QUIT;
        GuiViewStrCatZh (Act->Message, GUI_VIEW_STATUS_CHARS, kMsgQuit);
      }
      return EFI_SUCCESS;
  }
  GuiViewStrCopy (C->Message, GUI_VIEW_STATUS_CHARS, U16 (""));
  C->MessageIsError = FALSE;
  PageFocusInit (C);                          /* Esc 回上一级：焦点/缓冲/帮助层全部复位 */
  if (Act != NULL) {
    ActClear (Act);
    Act->Type = GUI_DEMO_ACT_PAGE;
  }
  return EFI_SUCCESS;
}

/* ---------------- R6 键盘优先：焦点区 / 打字直达 / 帮助层 / 排序 / 过滤 ---------------- */

/* 页面 → 契约键位表选择（GuiView.h::GUI_VIEW_PAGE_*）。菜单页吃 Menu 表，
   卷页与文件页共用 List 表，预览页吃 Editor 表。 */
STATIC UINT32 PageKindOf (GUI_DEMO_PAGE Page) {
  switch (Page) {
    case GUI_DEMO_PAGE_MENU:    return GUI_VIEW_PAGE_MENU;
    case GUI_DEMO_PAGE_VOLUMES:
    case GUI_DEMO_PAGE_FILES:   return GUI_VIEW_PAGE_LIST;
    case GUI_DEMO_PAGE_EDITOR:
    default:                    return GUI_VIEW_PAGE_EDITOR;
  }
}

/*
  键位条文案 = GuiViewKeyBarBuild(当前页表) + 打字直达回显。
  文案本体全部来自契约表（唯一事实来源，glue/文档/屏幕三处同源）；
  core 只在尾部追加"用户此刻打了什么"，让 type-ahead 可见可撤。
*/
STATIC VOID RefreshKeyBar (IN OUT GUI_DEMO_CORE *C) {
  CONST GUI_KEY_BINDING *Tbl = NULL;
  UINTN                  Count = 0;

  C->KeyBarText[0] = 0;
  if (!EFI_ERROR (GuiViewKeysForPage (PageKindOf (C->Page), &Tbl, &Count)) && (Count != 0)) {
    (VOID)GuiViewKeyBarBuild (Tbl, Count, C->KeyBarText, GUI_VIEW_STATUS_CHARS);
  }
  if (C->Type.Active || (C->Type.Len != 0)) {
    CHAR16 Echo[GUI_VIEW_SMALL_CHARS];

    Echo[0] = 0;
    (VOID)GuiViewTypeAheadEcho (&C->Type, Echo, GUI_VIEW_SMALL_CHARS);
    if (Echo[0] != 0) {
      if (C->FilterDrafting) {
        GuiViewStrCatZh (C->KeyBarText, GUI_VIEW_STATUS_CHARS, kZhFilterPrefix);
      } else {
        GuiViewStrCatZh (C->KeyBarText, GUI_VIEW_STATUS_CHARS, kZhKeyBarSep);
      }
      GuiViewStrCat (C->KeyBarText, GUI_VIEW_STATUS_CHARS, Echo);
    }
  }
}

/*
  页面级复位：焦点区（Present = LIST + 非菜单页的 HEADER）、type-ahead、帮助层、
  过滤草稿全部回到"这一页的默认形态"，然后刷键位条与状态栏。
  所有切页点（含 Esc 返回、重扫目录后的同页刷新走 OpenDir 尾部）都过这里，
  保证"换页 = 换键位表"与 GUI_KEY_BINDING.Zones 的语义一致。
*/
STATIC VOID PageFocusInit (IN OUT GUI_DEMO_CORE *C) {
  UINT32 Present = GUI_FZ_BIT (GUI_FZ_LIST);

  if (C->Page != GUI_DEMO_PAGE_MENU) {
    /* "上一级"按钮所在 = HEADER 区（Tab 可达 + Enter 触发，见 GuiLvgl.c 对齐注释） */
    Present |= GUI_FZ_BIT (GUI_FZ_HEADER);
  }
  (VOID)GuiViewFocusInit (&C->Focus, Present);
  GuiViewTypeAheadInit (&C->Type);
  C->HelpOn = FALSE;
  C->HelpText[0] = 0;
  C->FilterDrafting = FALSE;
  RefreshKeyBar (C);
  RefreshStatus (C);
}

/* 指针事件落地时的状态收敛：焦点回 LIST、清空 type-ahead（与键盘路径同一状态机）。 */
STATIC VOID PointerTouch (IN OUT GUI_DEMO_CORE *C) {
  if (!GuiViewFocusIsModal (&C->Focus)) {
    C->Focus.Current = GUI_FZ_LIST;           /* LIST 恒在 Present 里 */
  }
  GuiViewTypeAheadReset (&C->Type);
  RefreshKeyBar (C);
}

/* 标签/可用性暂存：容量单调增长（行数上量级 = 目录项数），Free 里归还。 */
STATIC EFI_STATUS EnsureLabelScratch (IN OUT GUI_DEMO_CORE *C, UINTN N) {
  CONST CHAR16 **Ptrs;
  BOOLEAN       *En;
  UINTN          Cap;

  if (N <= C->LabelCap) {
    return EFI_SUCCESS;
  }
  Cap = N + 32;
  Ptrs = (CONST CHAR16 **)MemAlloc (sizeof (CONST CHAR16 *) * Cap);
  En   = (BOOLEAN *)MemAlloc (sizeof (BOOLEAN) * Cap);
  if ((Ptrs == NULL) || (En == NULL)) {
    if (Ptrs != NULL) {
      MemFree (Ptrs);
    }
    if (En != NULL) {
      MemFree (En);
    }
    return EFI_OUT_OF_RESOURCES;
  }
  if (C->LabelPtrs != NULL) {
    MemFree (C->LabelPtrs);
  }
  if (C->LabelEnabled != NULL) {
    MemFree (C->LabelEnabled);
  }
  C->LabelPtrs = Ptrs;
  C->LabelEnabled = En;
  C->LabelCap = Cap;
  return EFI_SUCCESS;
}

/*
  预览页行前缀缓存：每行取前 GUI_DEMO_ED_PREFIX-1 字节（UTF-8 可能截出坏尾，
  GuiViewUtf8ToU16 按契约把非法字节换成 '?'，只影响匹配不影响显示主文本——
  正文渲染走 glue 的 LineCb，全量行内容不经过这里）。
  LineCount 变了就重建；缓冲归还时 ReleaseEditor 已把缓存清零。
*/
STATIC EFI_STATUS EnsureEditorLabels (IN OUT GUI_DEMO_CORE *C) {
  UINTN i;

  if ((C->EdLabelBuf != NULL) && (C->EdLabelRows == C->LineCount)) {
    return EFI_SUCCESS;
  }
  if (C->EdLabelBuf != NULL) {
    MemFree (C->EdLabelBuf);
    C->EdLabelBuf = NULL;
    C->EdLabelRows = 0;
  }
  if ((C->LineCount == 0) || (C->Bytes == NULL)) {
    return EFI_NOT_FOUND;
  }
  C->EdLabelBuf = (CHAR16 *)MemAlloc (sizeof (CHAR16) * GUI_DEMO_ED_PREFIX * C->LineCount);
  if (C->EdLabelBuf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  for (i = 0; i < C->LineCount; i++) {
    CHAR8   Tmp[GUI_DEMO_ED_PREFIX + 1];
    CHAR16 *Slot = &C->EdLabelBuf[i * GUI_DEMO_ED_PREFIX];
    UINTN   n, j;

    n = C->Lines[i].Len;
    if (C->Lines[i].Start + n > C->BytesLen) {
      n = C->BytesLen - C->Lines[i].Start;          /* 防御：偏移越过缓冲 */
    }
    if (n > GUI_DEMO_ED_PREFIX - 1) {
      n = GUI_DEMO_ED_PREFIX - 1;
    }
    for (j = 0; j < n; j++) {
      UINT8 b = C->Bytes[C->Lines[i].Start + j];
      Tmp[j] = (CHAR8)((b < 0x20) ? ' ' : b);       /* 控制字符（含 NUL）换成空格 */
    }
    Tmp[n] = 0;
    Slot[0] = 0;
    (VOID)GuiViewUtf8ToU16 (Tmp, Slot, GUI_DEMO_ED_PREFIX);
    Slot[GUI_DEMO_ED_PREFIX - 1] = 0;               /* 截断也要有终止符 */
  }
  C->EdLabelRows = C->LineCount;
  return EFI_SUCCESS;
}

/* 当前页"可跳转行"的裸标签数组（不带序号前缀；type-ahead 直接按标签匹配）。 */
STATIC EFI_STATUS CollectLabels (IN OUT GUI_DEMO_CORE *C,
                                 OUT CONST CHAR16 ***Labels, OUT UINTN *Count,
                                 OUT BOOLEAN **Enabled) {
  UINTN i, N;

  *Labels = NULL;
  *Count = 0;
  *Enabled = NULL;
  switch (C->Page) {
    case GUI_DEMO_PAGE_MENU:
      if ((C->Menu == NULL) || (C->Menu->RowCount == 0)) {
        return EFI_NOT_FOUND;
      }
      N = C->Menu->RowCount;
      if (EFI_ERROR (EnsureLabelScratch (C, N))) {
        return EFI_OUT_OF_RESOURCES;
      }
      for (i = 0; i < N; i++) {
        C->LabelPtrs[i] = C->Menu->Rows[i].Name;
        C->LabelEnabled[i] = C->Menu->Rows[i].Enabled;
      }
      *Labels = C->LabelPtrs;
      *Enabled = C->LabelEnabled;
      *Count = N;
      return EFI_SUCCESS;

    case GUI_DEMO_PAGE_VOLUMES:
      N = C->VolCount;
      if (N == 0) {
        return EFI_NOT_FOUND;
      }
      if (EFI_ERROR (EnsureLabelScratch (C, N))) {
        return EFI_OUT_OF_RESOURCES;
      }
      for (i = 0; i < N; i++) {
        C->LabelPtrs[i] = C->VolLabel[i];
      }
      *Labels = C->LabelPtrs;
      *Count = N;
      return EFI_SUCCESS;

    case GUI_DEMO_PAGE_FILES:
      if ((C->Fm == NULL) || (C->Fm->RowCount == 0)) {
        return EFI_NOT_FOUND;
      }
      N = C->Fm->RowCount;
      if (EFI_ERROR (EnsureLabelScratch (C, N))) {
        return EFI_OUT_OF_RESOURCES;
      }
      for (i = 0; i < N; i++) {
        C->LabelPtrs[i] = C->Fm->Rows[i].Name;
      }
      *Labels = C->LabelPtrs;
      *Count = N;
      return EFI_SUCCESS;

    case GUI_DEMO_PAGE_EDITOR:
    default:
      if (C->LineCount == 0) {
        return EFI_NOT_FOUND;
      }
      if (EFI_ERROR (EnsureEditorLabels (C))) {
        return EFI_NOT_FOUND;
      }
      N = C->EdLabelRows;
      if (EFI_ERROR (EnsureLabelScratch (C, N))) {
        return EFI_OUT_OF_RESOURCES;
      }
      for (i = 0; i < N; i++) {
        C->LabelPtrs[i] = &C->EdLabelBuf[i * GUI_DEMO_ED_PREFIX];
      }
      *Labels = C->LabelPtrs;
      *Count = N;
      return EFI_SUCCESS;
  }
}

/* 帮助层文案缓冲：单实例应用（core 全局唯一），省掉 2KB 栈；调用即填。 */
STATIC CHAR16 mHelpScratch[GUI_DEMO_HELP_CHARS];

STATIC VOID HelpOpen (IN OUT GUI_DEMO_CORE *C) {
  CONST GUI_KEY_BINDING *Tbl = NULL;
  UINTN                  Count = 0, Lines = 0;

  if (EFI_ERROR (GuiViewKeysForPage (PageKindOf (C->Page), &Tbl, &Count))) {
    return;
  }
  C->HelpText[0] = 0;
  GuiViewStrCatZh (C->HelpText, GUI_DEMO_HELP_CHARS, kZhHelpHead);
  mHelpScratch[0] = 0;
  if (!EFI_ERROR (GuiViewKeyHelpBuild (Tbl, Count, mHelpScratch, GUI_DEMO_HELP_CHARS, &Lines)) &&
      (Lines != 0)) {
    /* 表内容原样拼接：键位文案的唯一事实来源是契约表（F1 层/键位条/文档同源） */
    GuiViewStrCat (C->HelpText, GUI_DEMO_HELP_CHARS, mHelpScratch);
  }
  C->HelpOn = TRUE;
  (VOID)GuiViewFocusEnterModal (&C->Focus);
  RefreshKeyBar (C);
}

STATIC VOID HelpClose (IN OUT GUI_DEMO_CORE *C) {
  C->HelpOn = FALSE;
  C->HelpText[0] = 0;
  (VOID)GuiViewFocusExitModal (&C->Focus);
  RefreshKeyBar (C);
}

/* Home/End：跳到首/末行（菜单页跳过灰显行；与 type-ahead 共用 SyncFocus 落点）。 */
STATIC EFI_STATUS GoEdge (IN OUT GUI_DEMO_CORE *C, BOOLEAN First) {
  UINTN N, Target, d;

  switch (C->Page) {
    case GUI_DEMO_PAGE_MENU:
      if ((C->Menu == NULL) || (C->Menu->RowCount == 0)) {
        return EFI_NOT_FOUND;
      }
      N = C->Menu->RowCount;
      Target = First ? 0 : N - 1;
      for (d = 0; d < N; d++) {
        UINTN r = First ? ((Target + d) % N) : ((Target + N - d) % N);
        if (C->Menu->Rows[r].Enabled) {
          if (EFI_ERROR (GuiViewMenuSelect (C->Menu, r))) {
            return EFI_NOT_FOUND;
          }
          break;
        }
      }
      if (d >= N) {
        return EFI_NOT_FOUND;                       /* 全灰显 */
      }
      break;

    case GUI_DEMO_PAGE_VOLUMES:
      if (C->VolCount == 0) {
        return EFI_NOT_FOUND;
      }
      C->VolSelected = First ? 0 : C->VolCount - 1;
      GuiViewScrollTo (&C->VolList, C->VolSelected);
      break;

    case GUI_DEMO_PAGE_FILES:
      if ((C->Fm == NULL) || (C->Fm->RowCount == 0)) {
        return EFI_NOT_FOUND;
      }
      if (EFI_ERROR (GuiViewFmSelect (C->Fm, First ? 0 : C->Fm->RowCount - 1))) {
        return EFI_NOT_FOUND;
      }
      break;

    case GUI_DEMO_PAGE_EDITOR:
    default:
      if (C->LineCount == 0) {
        return EFI_NOT_FOUND;
      }
      C->Editor.CursorLine = First ? 0 : C->LineCount - 1;
      (VOID)GuiViewEditorReveal (&C->Editor);
      break;
  }
  GuiViewTypeAheadReset (&C->Type);
  RefreshKeyBar (C);
  return EFI_SUCCESS;
}

/* 当前排序键的中文文案（S 循环 / R 翻转后的状态栏反馈，UTF-8 常量）。 */
STATIC CONST CHAR8 *SortKeyText (UINT32 Key) {
  switch (Key) {
    case GUI_FM_SORT_SIZE: return kZhSortSize;
    case GUI_FM_SORT_TIME: return kZhSortTime;
    case GUI_FM_SORT_EXT:  return kZhSortExt;
    case GUI_FM_SORT_NAME:
    default:               return kZhSortName;
  }
}

STATIC EFI_STATUS SortCycle (IN OUT GUI_DEMO_CORE *C, OUT GUI_DEMO_ACTION *Act) {
  UINT32 K;

  if ((C->Page != GUI_DEMO_PAGE_FILES) || (C->Fm == NULL) || (C->Fm->RowCount == 0)) {
    return EFI_NOT_READY;
  }
  K = (UINT32)((C->Fm->SortKey + 1u) % 4u);
  if (EFI_ERROR (GuiViewFmSetSort (C->Fm, K, C->Fm->SortDesc))) {
    return EFI_NOT_READY;
  }
  GuiViewTypeAheadReset (&C->Type);
  RefreshKeyBar (C);
  Say (C, Act, FALSE, SortKeyText (K), NULL,
       C->Fm->SortDesc ? kZhSortDesc : kZhSortAsc);
  return EFI_SUCCESS;
}

STATIC EFI_STATUS SortReverse (IN OUT GUI_DEMO_CORE *C, OUT GUI_DEMO_ACTION *Act) {
  if ((C->Page != GUI_DEMO_PAGE_FILES) || (C->Fm == NULL) || (C->Fm->RowCount == 0)) {
    return EFI_NOT_READY;
  }
  if (EFI_ERROR (GuiViewFmSetSort (C->Fm, C->Fm->SortKey, (BOOLEAN)(!C->Fm->SortDesc)))) {
    return EFI_NOT_READY;
  }
  GuiViewTypeAheadReset (&C->Type);
  RefreshKeyBar (C);
  Say (C, Act, FALSE, SortKeyText (C->Fm->SortKey), NULL,
       C->Fm->SortDesc ? kZhSortDesc : kZhSortAsc);
  return EFI_SUCCESS;
}

/*
  过滤（F）：进入"草稿"态后，每敲一个键都把缓冲回显喂 GuiViewFmSetFilter 做
  **实时收窄**（纯键盘可用、所见即所得）；Enter 定稿当前草稿，Esc 撤销并恢复
  进入 F 之前的过滤串。GUI_TYPEAHEAD 在这里是输入缓冲，不是行跳转 —— 跳转
  在草稿结束后（Enter/Esc）立即回到普通模式。
*/
STATIC EFI_STATUS FilterBegin (IN OUT GUI_DEMO_CORE *C) {
  if ((C->Page != GUI_DEMO_PAGE_FILES) || (C->Fm == NULL)) {
    return EFI_NOT_READY;
  }
  C->FilterDrafting = TRUE;
  GuiViewStrCopy (C->FilterPrev, GUI_VIEW_SMALL_CHARS, C->Fm->Filter);
  GuiViewTypeAheadReset (&C->Type);
  (VOID)GuiViewFmSetFilter (C->Fm, U16 (""));       /* 从"无过滤"开始打 */
  RefreshKeyBar (C);
  return EFI_SUCCESS;
}

STATIC EFI_STATUS FilterCommit (IN OUT GUI_DEMO_CORE *C, OUT GUI_DEMO_ACTION *Act) {
  CHAR16 Echo[GUI_VIEW_SMALL_CHARS];

  Echo[0] = 0;
  (VOID)GuiViewTypeAheadEcho (&C->Type, Echo, GUI_VIEW_SMALL_CHARS);
  GuiViewTypeAheadReset (&C->Type);
  (VOID)GuiViewFmSetFilter (C->Fm, Echo);           /* 定稿（空串 = 取消过滤） */
  C->FilterDrafting = FALSE;
  RefreshKeyBar (C);
  Say (C, Act, FALSE, Echo[0] != 0 ? kZhFilterDone : kZhFilterOff, NULL, NULL);
  return EFI_SUCCESS;
}

STATIC EFI_STATUS FilterAbort (IN OUT GUI_DEMO_CORE *C, OUT GUI_DEMO_ACTION *Act) {
  GuiViewTypeAheadReset (&C->Type);
  (VOID)GuiViewFmSetFilter (C->Fm, C->FilterPrev);
  C->FilterDrafting = FALSE;
  RefreshKeyBar (C);
  Say (C, Act, FALSE, kZhFilterCancel, NULL, NULL);
  return EFI_SUCCESS;
}

/*
  打字直达：把键喂进缓冲；被吸收后求解目标行并同步选中/滚动。
  数字连打多位（"1""2" → 第 12 行；单按 0 → 第 10 行）与字母轮转（同前缀
  连打 CycleFrom 后移）的裁决全在 GuiViewTypeAheadLocate（契约），core 只
  负责把落点写回 CycleFrom/LastRow 并移动选中 —— 顺序：Locate 用喂键后的
  缓冲状态，From 用喂键前 core 维护的游标（contract 保证数字模式忽略 From）。
*/
STATIC EFI_STATUS TypeKey (IN OUT GUI_DEMO_CORE *C, CONST GUI_KEY_IN *In,
                           OUT GUI_DEMO_ACTION *Act) {
  BOOLEAN         Consumed = FALSE;
  CONST CHAR16  **Labels = NULL;
  BOOLEAN        *Enabled = NULL;
  UINTN           Count = 0, Row = GUI_TYPEAHEAD_NONE, Hits = 0, From;
  CHAR16          Echo[GUI_VIEW_SMALL_CHARS];

  (VOID)Act;                                        /* 纯状态变化：ACT_NONE 已由入口清零 */
  if (C->HelpOn || C->Pending) {
    return EFI_NOT_READY;                           /* 模态表里没有 TYPE_*，防御性兜底 */
  }
  From = C->Type.CycleFrom;
  if (EFI_ERROR (GuiViewTypeAheadFeed (&C->Type, In, GUI_TYPEAHEAD_TIMEOUT_MS, &Consumed)) ||
      !Consumed) {
    return EFI_NOT_READY;                           /* 缓冲没吃：等价于"未知键不改状态" */
  }

  if (C->FilterDrafting && (C->Page == GUI_DEMO_PAGE_FILES) && (C->Fm != NULL)) {
    Echo[0] = 0;
    (VOID)GuiViewTypeAheadEcho (&C->Type, Echo, GUI_VIEW_SMALL_CHARS);
    (VOID)GuiViewFmSetFilter (C->Fm, Echo);         /* 实时收窄 */
    RefreshKeyBar (C);
    return EFI_SUCCESS;
  }

  if (EFI_ERROR (CollectLabels (C, &Labels, &Count, &Enabled))) {
    RefreshKeyBar (C);                              /* 回显仍要更新（用户看得见自己打了字） */
    return EFI_NOT_FOUND;                           /* 空列表：保持原选中 */
  }
  if (!EFI_ERROR (GuiViewTypeAheadLocate (&C->Type, Labels, Count, Enabled, From, &Row, &Hits))) {
    C->Type.CycleFrom = Row;
    C->Type.LastRow = Row;
    (VOID)GuiDemoCoreSyncFocus (C, Row);            /* 选中 + 滚动同步（每页同一落点函数） */
  }
  RefreshKeyBar (C);
  return EFI_SUCCESS;
}

/*
  动作分发：查表得到 GUI_KEY_ACTION 之后"这个动作在当前页/当前区意味着什么"。
  未知/未接线动作一律 EFI_NOT_READY 且不改状态（调用方不重绘）。
*/
STATIC EFI_STATUS DispatchAction (IN OUT GUI_DEMO_CORE *C, UINT32 Action,
                                  OUT GUI_DEMO_ACTION *Act) {
  /*
    模态纪律（表里没有"模态"这个概念，语义由 core 把关）：
      确认框：只认 Y / N / Esc(BACK) / Ctrl+Q —— 旧入口"确认期吃掉其它键"的
              严格度原样保留（按着 ↓ 就重启是不可接受的）；
      帮助层：只认 Enter/BACK/F1 再按（关闭）与 Ctrl+Q —— 帮助是"读了就走"
              的浮层，底下页面的行操作在层后不可执行。
  */
  if (C->Pending &&
      (Action != (1u << GUI_KA_CONFIRM_YES)) &&
      (Action != (1u << GUI_KA_CONFIRM_NO)) &&
      (Action != (1u << GUI_KA_BACK)) &&
      (Action != (1u << GUI_KA_QUIT))) {
    return EFI_NOT_READY;
  }
  if (C->HelpOn &&
      (Action != (1u << GUI_KA_ACTIVATE)) &&
      (Action != (1u << GUI_KA_BACK)) &&
      (Action != (1u << GUI_KA_HELP)) &&
      (Action != (1u << GUI_KA_QUIT))) {
    return EFI_NOT_READY;
  }

  switch (Action) {
    case (1u << GUI_KA_MOVE_UP):
      if (C->Focus.Current != GUI_FZ_LIST) {
        return EFI_NOT_READY;                       /* HEADER 区只有一个对象，无上下 */
      }
      return MoveOnPage (C, -1, FALSE);

    case (1u << GUI_KA_MOVE_DOWN):
      if (C->Focus.Current != GUI_FZ_LIST) {
        return EFI_NOT_READY;
      }
      return MoveOnPage (C, 1, FALSE);

    case (1u << GUI_KA_MOVE_LEFT):
      if (C->Page == GUI_DEMO_PAGE_EDITOR) {
        return MoveCursor (C, GUI_DEMO_KEY_LEFT);
      }
      return EFI_NOT_READY;

    case (1u << GUI_KA_MOVE_RIGHT):
      if (C->Page == GUI_DEMO_PAGE_EDITOR) {
        return MoveCursor (C, GUI_DEMO_KEY_RIGHT);
      }
      return EFI_NOT_READY;

    case (1u << GUI_KA_PAGE_UP):
      if (C->Page == GUI_DEMO_PAGE_EDITOR) {
        return MoveCursor (C, GUI_DEMO_KEY_PGUP);
      }
      return MoveOnPage (C, -1, TRUE);

    case (1u << GUI_KA_PAGE_DOWN):
      if (C->Page == GUI_DEMO_PAGE_EDITOR) {
        return MoveCursor (C, GUI_DEMO_KEY_PGDN);
      }
      return MoveOnPage (C, 1, TRUE);

    case (1u << GUI_KA_HOME):
      return GoEdge (C, TRUE);

    case (1u << GUI_KA_END):
      return GoEdge (C, FALSE);

    case (1u << GUI_KA_ACTIVATE):                   /* Enter：执行"焦点对象" */
      if (C->Pending) {
        return EFI_NOT_READY;                       /* 确认期只认 Y/N/Esc（防按 Enter 就重启） */
      }
      if (C->HelpOn) {
        HelpClose (C);                              /* 帮助层自身键盘可进可出 */
        return EFI_SUCCESS;
      }
      if (C->FilterDrafting) {
        return FilterCommit (C, Act);
      }
      if ((C->Focus.Current == GUI_FZ_HEADER) || (C->Focus.Current == GUI_FZ_TOOLBAR)) {
        return GuiDemoCoreGoUp (C, Act);            /* HEADER 区的 Enter = 点"上一级" */
      }
      return ActivateSelected (C, Act);             /* 与鼠标单击同一函数 */

    case (1u << GUI_KA_BACK):                       /* Esc：对话框优先关闭 → 返回 → 退出 */
      if (C->HelpOn) {
        HelpClose (C);
        return EFI_SUCCESS;
      }
      if (C->Pending) {
        return GuiDemoCoreConfirm (C, FALSE, Act);
      }
      if (C->FilterDrafting) {
        return FilterAbort (C, Act);
      }
      /*
        退化链再插一级：type-ahead 缓冲非空时，Esc 先撤销"刚打的字母/数字"，
        不要一按就把人踢出当前页（打错行号是最常见的误触，Esc 的直觉是"取消"
        而不是"退出"）。缓冲空了才轮到返回上级。与 Ctrl+U（GUI_KA_TYPE_CLEAR）
        同一条复位路径， Esc 是它在没有修饰键通道时的裸键兜底。
      */
      if (C->Type.Active || (C->Type.Len != 0)) {
        GuiViewTypeAheadReset (&C->Type);
        RefreshKeyBar (C);
        return EFI_SUCCESS;
      }
      return GoBack (C, Act);

    case (1u << GUI_KA_FOCUS_NEXT):                 /* Tab（glue 里由 LVGL group 代走，见注释） */
      if (GuiViewFocusIsModal (&C->Focus)) {
        return EFI_NOT_READY;                       /* 模态出不去（契约不变式） */
      }
      (VOID)GuiViewFocusMove (&C->Focus, 1);
      GuiViewTypeAheadReset (&C->Type);
      RefreshKeyBar (C);
      return EFI_SUCCESS;

    case (1u << GUI_KA_FOCUS_PREV):
      if (GuiViewFocusIsModal (&C->Focus)) {
        return EFI_NOT_READY;
      }
      (VOID)GuiViewFocusMove (&C->Focus, -1);
      GuiViewTypeAheadReset (&C->Type);
      RefreshKeyBar (C);
      return EFI_SUCCESS;

    case (1u << GUI_KA_TYPE_NUMBER):
    case (1u << GUI_KA_TYPE_LETTER):
    case (1u << GUI_KA_TYPE_BACKSPACE):
      return EFI_NOT_READY;      /* TYPE_* 必须带原始按键走 TypeKey；到这说明调用方分流错了 */

    case (1u << GUI_KA_TYPE_CLEAR):
      GuiViewTypeAheadReset (&C->Type);
      RefreshKeyBar (C);
      return EFI_SUCCESS;

    case (1u << GUI_KA_SORT_NEXT):
      return SortCycle (C, Act);

    case (1u << GUI_KA_SORT_REVERSE):
      return SortReverse (C, Act);

    case (1u << GUI_KA_FILTER):
      return FilterBegin (C);

    case (1u << GUI_KA_RELOAD):
      if (C->Page == GUI_DEMO_PAGE_MENU) {
        Act->Type = GUI_DEMO_ACT_RELOAD;            /* 配置是 glue 读的文件：交回 glue */
        return EFI_SUCCESS;
      }
      if ((C->Page == GUI_DEMO_PAGE_FILES) && (C->Fm != NULL)) {
        CHAR16 Dir[GUI_VIEW_PATH_CHARS];
        GuiViewStrCopy (Dir, GUI_VIEW_PATH_CHARS, C->Fm->Path);
        if (EFI_ERROR (OpenDir (C, Dir, Act))) {
          return EFI_NOT_FOUND;                     /* 重扫失败：提示已进 Message/Act */
        }
        Act->Type = GUI_DEMO_ACT_PAGE;              /* 同页重建：glue 需要脏刷新 */
        return EFI_SUCCESS;
      }
      if (C->Page == GUI_DEMO_PAGE_VOLUMES) {
        RefreshVolumes (C);
        GuiViewTypeAheadReset (&C->Type);
        RefreshKeyBar (C);
        Act->Type = GUI_DEMO_ACT_PAGE;
        return EFI_SUCCESS;
      }
      return EFI_NOT_READY;

    case (1u << GUI_KA_HELP):
      if (C->Pending) {
        return EFI_NOT_READY;                       /* 高危确认不被帮助打断 */
      }
      if (C->HelpOn) {
        HelpClose (C);                              /* F1 幂等：再按一次关掉 */
      } else {
        HelpOpen (C);
      }
      return EFI_SUCCESS;

    case (1u << GUI_KA_CONFIRM_YES):
      if (!C->Pending) {
        return EFI_NOT_READY;
      }
      return GuiDemoCoreConfirm (C, TRUE, Act);

    case (1u << GUI_KA_CONFIRM_NO):
      if (!C->Pending) {
        return EFI_NOT_READY;
      }
      return GuiDemoCoreConfirm (C, FALSE, Act);

    case (1u << GUI_KA_VIEW_NEXT):
    case (1u << GUI_KA_VIEW_PREV):
      return EFI_NOT_READY;                         /* Demo 没有同屏多视图（预览↔原始属 S23） */

    case (1u << GUI_KA_QUIT):
      C->Quit = TRUE;
      Act->Type = GUI_DEMO_ACT_QUIT;
      GuiViewStrCatZh (Act->Message, GUI_VIEW_STATUS_CHARS, kMsgQuit);
      return EFI_SUCCESS;

    case (1u << GUI_KA_NONE):
    default:
      return EFI_NOT_READY;
  }
}

/* =======================================================================
   键盘优先主入口
   =======================================================================
   与任务书的"固定流程"对齐（顺序裁决说明）：
     Expired → **先查表** → TYPE_* 再喂缓冲。
   查表放在喂缓冲之前不是随意改动：GUI_KEY_BINDING 注释规定"表序即优先级"，
   页面命令键（F2 重扫 / F9 排序 / Ctrl+F9 反向 / `/` 过滤 / Ctrl+U 清空…）在表内
   排在 TYPE_LETTER 之前；若先喂缓冲，字母与数字会被 GuiViewTypeAheadFeed 全部吸走，
   命令键永远到不了页面语义 —— 那会让三张契约表里的命令列变成死配置。
   （键位分配现不含任何"裸字母命令"：裸 a-z / 0-9 全属 type-to-jump，命令只在
   F 键、Ctrl 组合与标点 `/`、`?` 上，见 Contract/GuiView.h 的硬性约定。）TYPE_* 动作仍然
   由 Feed 决定是否吸收（打错了退格等由缓冲裁决），与任务书的意图一致。
**/
EFI_STATUS GuiDemoCoreKey (IN OUT GUI_DEMO_CORE *C, CONST GUI_KEY_IN *In,
                           UINT64 NowMs, OUT GUI_DEMO_ACTION *Act) {
  CONST GUI_KEY_BINDING *Tbl = NULL;
  CONST GUI_KEY_BINDING *B = NULL;
  UINTN                  Count = 0;
  UINT32                 Zone;

  if ((C == NULL) || (In == NULL) || (Act == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  ActClear (Act);

  /* 1. 超时静默（glue 喂 LvglTickGetMs()，core 不摸时钟 → 宿主可测） */
  (VOID)GuiViewTypeAheadExpired (&C->Type, NowMs, GUI_TYPEAHEAD_TIMEOUT_MS);

  /* 2. 当前页键位表；模态时按 DIALOG 区查（对话框优先关） */
  if (EFI_ERROR (GuiViewKeysForPage (PageKindOf (C->Page), &Tbl, &Count)) || (Count == 0)) {
    return EFI_NOT_READY;                           /* 表没接上：状态零改动 */
  }
  Zone = GuiViewFocusIsModal (&C->Focus) ? (UINT32)GUI_FZ_DIALOG : C->Focus.Current;
  (VOID)GuiViewKeyLookup (Tbl, Count, In, Zone, &B);
  if ((B == NULL) && GuiViewFocusIsModal (&C->Focus)) {
    /*
      模态回退：Y/N/Esc 绑在 DIALOG 区（第一趟就中）；Enter 只绑在 LIST 区 ——
      帮助层的"Enter 关闭"必须回落到 LIST 才查得到（GuiView.c 的表由另一条流
      维护，本文件不改表；语义上"Enter 关闭浮层"正是任务书 R6 第三条）。
    */
    (VOID)GuiViewKeyLookup (Tbl, Count, In, (UINT32)GUI_FZ_LIST, &B);
  }
  if (B == NULL) {
    /*
      只剩一条 core 侧别名（表里没有、但任务书 R6 规则 5 要求）：
        Enter@HEADER/TOOLBAR：表把 KA_ACTIVATE 绑在 LIST 区，Tab 到"上一级"
              代理对象后按 Enter 必须等效点击，ACTIVATE 的区语义在 DispatchAction
              里分派（HEADER/TOOLBAR → GoUp）。
      '?' = F1 的别名**已收回契约表**（GuiView.c 三张表各有 {0,'?',…HELP} 行，
      KeyText 与 F1 行同字同义 → 键位条/帮助层经 KeyIsDup 去重，屏上仍只显示一条），
      不在这里私加，保持"键位唯一事实来源在表里"。
    */
    if ((In->Mods == GUI_MOD_NONE) && (In->Ch == 0x0D) &&
        !GuiViewFocusIsModal (&C->Focus) &&
        ((C->Focus.Current == GUI_FZ_HEADER) || (C->Focus.Current == GUI_FZ_TOOLBAR))) {
      return DispatchAction (C, 1u << GUI_KA_ACTIVATE, Act);
    }
    return EFI_NOT_READY;                           /* 未知键：不改状态（TUI ListHandleKey 纪律） */
  }

  /* 3. 打字直达类动作需要原始按键进缓冲；其余动作只依赖 Action 语义 */
  if ((B->Action == (1u << GUI_KA_TYPE_NUMBER)) ||
      (B->Action == (1u << GUI_KA_TYPE_LETTER)) ||
      (B->Action == (1u << GUI_KA_TYPE_BACKSPACE))) {
    return TypeKey (C, In, Act);
  }
  return DispatchAction (C, B->Action, Act);
}

/*
  兼容入口（S22 初版的意图枚举）：映射成契约动作后走**同一条** DispatchAction，
  避免两套分发漂移。确认期语义保持 R6 之前的行为（只吃 Y/N/Esc，其余键被吃掉
  且不改状态 —— 与旧宿主用例的期望一致）。
*/
EFI_STATUS GuiDemoCoreKeyIntent (IN OUT GUI_DEMO_CORE *C, GUI_DEMO_KEY Key,
                                 OUT GUI_DEMO_ACTION *Act) {
  UINT32 Action;

  if ((C == NULL) || (Act == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  ActClear (Act);

  if (C->Pending) {
    switch (Key) {
      case GUI_DEMO_KEY_YES: return GuiDemoCoreConfirm (C, TRUE, Act);
      case GUI_DEMO_KEY_NO:
      case GUI_DEMO_KEY_ESC: return GuiDemoCoreConfirm (C, FALSE, Act);
      default:               return EFI_NOT_FOUND;
    }
  }
  if (C->HelpOn && (Key != GUI_DEMO_KEY_ESC) && (Key != GUI_DEMO_KEY_ENTER) &&
      (Key != GUI_DEMO_KEY_QUIT)) {
    return EFI_NOT_FOUND;                           /* 帮助层打开时同样只吃关层/退出键 */
  }

  switch (Key) {
    case GUI_DEMO_KEY_UP:      Action = 1u << GUI_KA_MOVE_UP;      break;
    case GUI_DEMO_KEY_DOWN:    Action = 1u << GUI_KA_MOVE_DOWN;    break;
    case GUI_DEMO_KEY_LEFT:    Action = 1u << GUI_KA_MOVE_LEFT;    break;
    case GUI_DEMO_KEY_RIGHT:   Action = 1u << GUI_KA_MOVE_RIGHT;   break;
    case GUI_DEMO_KEY_PGUP:    Action = 1u << GUI_KA_PAGE_UP;      break;
    case GUI_DEMO_KEY_PGDN:    Action = 1u << GUI_KA_PAGE_DOWN;    break;
    case GUI_DEMO_KEY_ENTER:   Action = 1u << GUI_KA_ACTIVATE;     break;
    case GUI_DEMO_KEY_ESC:     Action = 1u << GUI_KA_BACK;         break;
    case GUI_DEMO_KEY_QUIT:    Action = 1u << GUI_KA_QUIT;         break;
    case GUI_DEMO_KEY_RELOAD:  Action = 1u << GUI_KA_RELOAD;       break;
    case GUI_DEMO_KEY_YES:     Action = 1u << GUI_KA_CONFIRM_YES;  break;
    case GUI_DEMO_KEY_NO:      Action = 1u << GUI_KA_CONFIRM_NO;   break;
    default:                   return EFI_NOT_FOUND;
  }
  return DispatchAction (C, Action, Act);
}

/* ---------------- 对外接口 ---------------- */

GUI_DEMO_CORE *GuiDemoCoreNew (CONST GUI_DEMO_INIT *Init) {
  GUI_DEMO_CORE *C;
  UINTN          H;

  if (Init == NULL || Init->ScreenWidth == 0 || Init->ScreenHeight == 0) {
    return NULL;
  }
  C = (GUI_DEMO_CORE *)MemAlloc (sizeof (*C));
  if (C == NULL) {
    return NULL;
  }
  /* Contract/EfiMem.h：MemAlloc 已保证零初始化（宿主侧 calloc，UEFI 侧 AllocateZeroPool），
     这里不再 ZeroMem —— 既为省一次全结构遍历，也让"未显式赋值的字段 = 0"成为可审计的约定。 */

  C->Ops             = Init->Ops;
  C->Page            = GUI_DEMO_PAGE_MENU;
  C->ScreenW         = Init->ScreenWidth;
  C->ScreenH         = Init->ScreenHeight;
  C->FontPx          = Init->FontPx;
  C->EditorMaxBytes  = (Init->EditorMaxBytes != 0) ? Init->EditorMaxBytes : GUI_DEMO_DEFAULT_MAX_BYTES;
  C->FontSource      = Init->FontSource;
  C->MouseAvailable  = Init->MouseAvailable;
  C->KeyboardAvailable = Init->KeyboardAvailable;
  C->P3Available     = Init->P3Available;

  /* 屏幕切分（见 GuiDemoCore.h 的布局说明）：视口高度不足时给 0，
     列表会退化成"无可见行"，命中测试全部不成立 —— 宁可不响应也不误触发。 */
  H = (C->ScreenH > (UINTN)(GUI_TITLE_BAR_H + GUI_STATUS_BAR_H + GUI_KEY_BAR_H))
      ? C->ScreenH - GUI_TITLE_BAR_H - GUI_STATUS_BAR_H - GUI_KEY_BAR_H : 0;
  C->ListRect.X      = GUI_EDGE_MARGIN;
  C->ListRect.Y      = GUI_TITLE_BAR_H;
  C->ListRect.Width  = (C->ScreenW > 2 * GUI_EDGE_MARGIN) ? C->ScreenW - 2 * GUI_EDGE_MARGIN : 0;
  C->ListRect.Height = H;

  GuiViewUtf8ToU16 (kZhPageMenu,    C->PageNames[GUI_DEMO_PAGE_MENU],    GUI_VIEW_SMALL_CHARS);
  GuiViewUtf8ToU16 (kZhPageVolumes, C->PageNames[GUI_DEMO_PAGE_VOLUMES], GUI_VIEW_SMALL_CHARS);
  GuiViewUtf8ToU16 (kZhPageFiles,   C->PageNames[GUI_DEMO_PAGE_FILES],   GUI_VIEW_SMALL_CHARS);
  GuiViewUtf8ToU16 (kZhPageEditor,  C->PageNames[GUI_DEMO_PAGE_EDITOR],  GUI_VIEW_SMALL_CHARS);
  GuiViewUtf8ToU16 (kZhUpLabel,     C->UpLabel,                          GUI_VIEW_SMALL_CHARS);

  if (Init->Menu != NULL) {
    C->MenuSrc = *Init->Menu;
  } else {
    C->MenuSrc.Cfg = NULL;
    C->MenuSrc.ArchBit = ARCH_X64_BIT;
    C->MenuSrc.HasP3 = FALSE;
    C->MenuSrc.BootMenuAvailable = TRUE;
    C->MenuSrc.FileManagerAvailable = TRUE;
    C->MenuSrc.EditorAvailable = TRUE;
    C->MenuSrc.OverrideTitle = NULL;
    C->MenuSrc.OverrideSubtitle = NULL;
  }
  if (EFI_ERROR (GuiViewMenuBuild (&C->Menu, &C->MenuSrc, &C->ListRect, C->FontPx))) {
    MemFree (C);
    return NULL;
  }
  GuiViewListInit (&C->VolList, &C->ListRect, C->FontPx, 0);
  GuiViewEditorInit (&C->Editor, &C->ListRect, C->FontPx, 0, NULL, NULL);
  PageFocusInit (C);                            /* 首页也要建焦点区 + 键位条（R6） */
  return C;
}

VOID GuiDemoCoreFree (GUI_DEMO_CORE *C) {
  if (C == NULL) {
    return;
  }
  if (C->Menu != NULL) {
    GuiViewMenuFree (C->Menu);
  }
  ReleaseFm (C);
  ReleaseEditor (C);                            /* EdLabelBuf 在这里随编辑器缓冲一起释放 */
  if (C->LabelPtrs != NULL) {
    MemFree (C->LabelPtrs);
    C->LabelPtrs = NULL;
  }
  if (C->LabelEnabled != NULL) {
    MemFree (C->LabelEnabled);
    C->LabelEnabled = NULL;
  }
  C->LabelCap = 0;
  MemFree (C);
}

EFI_STATUS GuiDemoCoreReload (IN OUT GUI_DEMO_CORE *C, CONST GUI_MENU_SOURCE *Src) {
  if (C == NULL || Src == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (C->Menu != NULL) {
    GuiViewMenuFree (C->Menu);
    C->Menu = NULL;
  }
  C->MenuSrc = *Src;
  if (EFI_ERROR (GuiViewMenuBuild (&C->Menu, &C->MenuSrc, &C->ListRect, C->FontPx))) {
    return EFI_OUT_OF_RESOURCES;
  }
  C->Page = GUI_DEMO_PAGE_MENU;
  C->Pending = FALSE;
  GuiViewStrCopy (C->Message, GUI_VIEW_STATUS_CHARS, U16 (""));
  C->MessageIsError = FALSE;
  PageFocusInit (C);
  return EFI_SUCCESS;
}

GUI_DEMO_PAGE GuiDemoCorePage (CONST GUI_DEMO_CORE *C) {
  return (C != NULL) ? C->Page : GUI_DEMO_PAGE_MENU;
}

CONST GUI_MENU_VIEW *GuiDemoCoreMenu (CONST GUI_DEMO_CORE *C) {
  return (C != NULL) ? C->Menu : NULL;
}

CONST GUI_FM_VIEW *GuiDemoCoreFm (CONST GUI_DEMO_CORE *C) {
  return (C != NULL) ? C->Fm : NULL;
}

CONST GUI_EDITOR_VIEW *GuiDemoCoreEditor (CONST GUI_DEMO_CORE *C) {
  return (C != NULL) ? &C->Editor : NULL;
}

CONST GUI_STATUS_VIEW *GuiDemoCoreStatus (CONST GUI_DEMO_CORE *C) {
  return (C != NULL) ? &C->Status : NULL;
}

CONST GUI_DEMO_LINE *GuiDemoCoreLine (CONST GUI_DEMO_CORE *C, UINTN Index) {
  if (C == NULL || C->Lines == NULL || Index >= C->LineCount) {
    return NULL;
  }
  return &C->Lines[Index];
}

UINTN GuiDemoCoreLineCount (CONST GUI_DEMO_CORE *C) {
  return (C != NULL) ? C->LineCount : 0;
}

BOOLEAN GuiDemoCorePendingConfirm (CONST GUI_DEMO_CORE *C) {
  return (BOOLEAN)(C != NULL && C->Pending);
}

BOOLEAN GuiDemoCoreQuitRequested (CONST GUI_DEMO_CORE *C) {
  return (BOOLEAN)(C != NULL && C->Quit);
}

UINTN GuiDemoCoreSelected (CONST GUI_DEMO_CORE *C) {
  if (C == NULL) {
    return 0;
  }
  switch (C->Page) {
    case GUI_DEMO_PAGE_MENU:    return (C->Menu != NULL) ? C->Menu->Selected : 0;
    case GUI_DEMO_PAGE_FILES:   return (C->Fm != NULL) ? C->Fm->Selected : 0;
    case GUI_DEMO_PAGE_EDITOR:  return C->Editor.CursorLine;
    case GUI_DEMO_PAGE_VOLUMES:
    default:                    return C->VolSelected;
  }
}

EFI_STATUS GuiDemoCorePageTitle (CONST GUI_DEMO_CORE *C, CHAR16 *Out, UINTN Cap) {
  if (C == NULL || Out == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  return GuiViewStrCopy (Out, Cap, C->PageNames[C->Page]);
}

VOID GuiDemoCoreListRect (CONST GUI_DEMO_CORE *C, GUI_RECT *Rect) {
  if (C == NULL || Rect == NULL) {
    return;
  }
  *Rect = C->ListRect;
}

VOID GuiDemoCoreKeyRect (CONST GUI_DEMO_CORE *C, GUI_RECT *Rect) {
  if (C == NULL || Rect == NULL) {
    return;
  }
  Rect->X = GUI_EDGE_MARGIN;
  Rect->Y = (INT32)((C->ScreenH > (UINTN)(GUI_STATUS_BAR_H + GUI_KEY_BAR_H))
                    ? C->ScreenH - GUI_STATUS_BAR_H - GUI_KEY_BAR_H : 0);
  Rect->Width  = (C->ScreenW > 2 * GUI_EDGE_MARGIN) ? C->ScreenW - 2 * GUI_EDGE_MARGIN : 0;
  Rect->Height = GUI_KEY_BAR_H;
}

VOID GuiDemoCoreUpRect (CONST GUI_DEMO_CORE *C, GUI_RECT *Rect) {
  if (C == NULL || Rect == NULL) {
    return;
  }
  /* 贴右上角：与标题文字分开，鼠标划过不会误选标题 */
  Rect->Width  = 176;
  Rect->Height = GUI_HIT_MIN_HEIGHT;
  Rect->X      = (INT32)((C->ScreenW > (UINTN)(GUI_EDGE_MARGIN + Rect->Width))
                         ? C->ScreenW - GUI_EDGE_MARGIN - Rect->Width : 0);
  Rect->Y      = (GUI_TITLE_BAR_H - GUI_HIT_MIN_HEIGHT) / 2;
}

EFI_STATUS GuiDemoCoreUpLabel (CONST GUI_DEMO_CORE *C, CHAR16 *Out, UINTN Cap) {
  if (C == NULL || Out == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  return GuiViewStrCopy (Out, Cap, C->UpLabel);
}

EFI_STATUS GuiDemoCoreVolumeText (CONST GUI_DEMO_CORE *C, UINTN Row, CHAR16 *Out, UINTN Cap) {
  if (C == NULL || Out == NULL || Cap == 0 || Row >= C->VolCount) {
    return EFI_INVALID_PARAMETER;
  }
  GuiViewStrCopy (Out, Cap, C->VolLabel[Row]);
  if (C->VolTag[Row][0] != 0) {
    GuiViewStrCat (Out, Cap, U16 ("  "));
    GuiViewStrCat (Out, Cap, C->VolTag[Row]);
  }
  return EFI_SUCCESS;
}

/* ---- 点击 ---- */

EFI_STATUS GuiDemoCoreMenuClick (IN OUT GUI_DEMO_CORE *C, INT32 X, INT32 Y, GUI_DEMO_ACTION *Act) {
  UINTN       Row;
  EFI_STATUS  S;

  if (C == NULL || Act == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  ActClear (Act);
  if (C->Page != GUI_DEMO_PAGE_MENU || C->Menu == NULL) {
    return EFI_NOT_FOUND;
  }
  if (C->Pending || C->HelpOn) {
    return EFI_NOT_FOUND;                       /* 模态层不吃点击：答复/关闭只能走键（R6 规则 2 的反向保障） */
  }
  S = GuiViewMenuHitTest (C->Menu, X, Y, &Row);
  if (EFI_ERROR (S)) {
    return S;                                  /* 点空白/间隙：什么都不做 */
  }
  PointerTouch (C);
  if (NeedsConfirm (C, C->Page, Row)) {
    GuiViewMenuSelect (C->Menu, Row);
    AskConfirm (C, C->Page, Row, Act);
    return EFI_SUCCESS;
  }
  S = GuiViewMenuSelect (C->Menu, Row);
  if (S == EFI_ACCESS_DENIED) {
    Say (C, Act, FALSE, NULL, C->Menu->Rows[Row].Sub, NULL);   /* 灰显原因直接顶到状态栏 */
    return EFI_ACCESS_DENIED;
  }
  if (EFI_ERROR (S)) {
    return S;
  }
  return ActivateMenuRow (C, Row, Act);
}

EFI_STATUS GuiDemoCoreVolumeClick (IN OUT GUI_DEMO_CORE *C, INT32 X, INT32 Y, GUI_DEMO_ACTION *Act) {
  UINTN       Row;
  EFI_STATUS  S;

  if (C == NULL || Act == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  ActClear (Act);
  if (C->Page != GUI_DEMO_PAGE_VOLUMES) {
    return EFI_NOT_FOUND;
  }
  if (C->Pending || C->HelpOn) {
    return EFI_NOT_FOUND;
  }
  S = GuiViewHitTestList (&C->VolList, X, Y, &Row);
  if (EFI_ERROR (S)) {
    return S;
  }
  PointerTouch (C);
  return EnterVolume (C, Row, Act);
}

EFI_STATUS GuiDemoCoreFileClick (IN OUT GUI_DEMO_CORE *C, INT32 X, INT32 Y, GUI_DEMO_ACTION *Act) {
  UINTN       Row;
  EFI_STATUS  S;

  if (C == NULL || Act == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  ActClear (Act);
  if (C->Page != GUI_DEMO_PAGE_FILES || C->Fm == NULL) {
    return EFI_NOT_FOUND;
  }
  if (C->Pending || C->HelpOn) {
    return EFI_NOT_FOUND;
  }
  S = GuiViewFmHitTest (C->Fm, X, Y, &Row);
  if (EFI_ERROR (S)) {
    return S;
  }
  PointerTouch (C);
  GuiViewFmSelect (C->Fm, Row);
  return ActivateFile (C, &C->Fm->Rows[Row], Act);
}

EFI_STATUS GuiDemoCoreEditorClick (IN OUT GUI_DEMO_CORE *C, INT32 X, INT32 Y, GUI_DEMO_ACTION *Act) {
  UINTN       Line, Col;
  EFI_STATUS  S;

  if (C == NULL || Act == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  ActClear (Act);
  if (C->Page != GUI_DEMO_PAGE_EDITOR) {
    return EFI_NOT_FOUND;
  }
  if (C->Pending || C->HelpOn) {
    return EFI_NOT_FOUND;
  }
  S = GuiViewEditorHitTest (&C->Editor, X, Y, &Line, &Col);
  if (EFI_ERROR (S)) {
    return S;
  }
  PointerTouch (C);
  C->Editor.CursorLine = Line;
  C->Editor.CursorCol  = Col;
  return GuiViewEditorReveal (&C->Editor);
}

EFI_STATUS GuiDemoCoreGoUp (IN OUT GUI_DEMO_CORE *C, GUI_DEMO_ACTION *Act) {
  CHAR16  Parent[GUI_VIEW_PATH_CHARS];

  if (C == NULL || Act == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  ActClear (Act);
  if (C->Pending || C->HelpOn) {
    return EFI_NOT_FOUND;                       /* "上一级"对指针也不穿越模态层 */
  }
  switch (C->Page) {
    case GUI_DEMO_PAGE_EDITOR:
      return GoBack (C, Act);
    case GUI_DEMO_PAGE_FILES:
      if (C->Fm == NULL) {
        return GoBack (C, Act);
      }
      if (EfiStrCmp (C->Fm->Path, U16 ("/")) == 0) {
        return GoBack (C, Act);                /* 已在根：直接回卷列表 */
      }
      GuiViewPathParent (C->Fm->Path, Parent, GUI_VIEW_PATH_CHARS);
      if (EFI_ERROR (OpenDir (C, Parent, Act))) {
        return EFI_NOT_FOUND;
      }
      if (Act != NULL) {
        Act->Type = GUI_DEMO_ACT_PAGE;
      }
      return EFI_SUCCESS;
    case GUI_DEMO_PAGE_VOLUMES:
      return GoBack (C, Act);
    case GUI_DEMO_PAGE_MENU:
    default:
      return EFI_NOT_FOUND;                     /* 主菜单没有"上一级" */
  }
}

EFI_STATUS GuiDemoCoreActivate (IN OUT GUI_DEMO_CORE *C, GUI_DEMO_ACTION *Act) {
  if (C == NULL || Act == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  ActClear (Act);
  if (C->Pending) {
    return EFI_NOT_FOUND;                       /* 先答复确认，再谈执行 */
  }
  return ActivateSelected (C, Act);
}

EFI_STATUS GuiDemoCoreConfirm (IN OUT GUI_DEMO_CORE *C, BOOLEAN Yes, GUI_DEMO_ACTION *Act) {
  if (C == NULL || Act == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  ActClear (Act);
  if (!C->Pending) {
    return EFI_NOT_FOUND;
  }
  C->Pending = FALSE;
  GuiViewFocusExitModal (&C->Focus);            /* 模态解除先于一切：失败/取消也不能把焦点锁死 */
  RefreshKeyBar (C);
  if (!Yes) {
    C->PendingAct.Type = GUI_DEMO_ACT_NONE;
    Say (C, Act, FALSE, kMsgCancel, NULL, NULL);
    return EFI_SUCCESS;
  }
  GuiViewStrCopy (C->Message, GUI_VIEW_STATUS_CHARS, U16 (""));
  C->MessageIsError = FALSE;
  RefreshStatus (C);
  *Act = C->PendingAct;
  C->PendingAct.Type = GUI_DEMO_ACT_NONE;
  return EFI_SUCCESS;
}

/* ---- 键盘（主入口 GuiDemoCoreKey / 兼容入口 GuiDemoCoreKeyIntent 均在上方
       "R6 键盘优先"一节；这里补齐只读访问器） ---- */

CONST GUI_FOCUS_STATE *GuiDemoCoreFocus (CONST GUI_DEMO_CORE *C) {
  return (C != NULL) ? &C->Focus : NULL;
}

EFI_STATUS GuiDemoCoreSetFocusZone (IN OUT GUI_DEMO_CORE *C, UINT32 Zone) {
  if (C == NULL || Zone >= GUI_FZ_COUNT) {
    return EFI_INVALID_PARAMETER;
  }
  if ((C->Focus.Present & GUI_FZ_BIT (Zone)) == 0) {
    return EFI_INVALID_PARAMETER;                   /* 本页没有这个区 */
  }
  if (GuiViewFocusIsModal (&C->Focus) && (Zone != C->Focus.Current)) {
    return EFI_NOT_READY;                           /* 模态期间 glue 冻结了 group，防御 */
  }
  C->Focus.Current = Zone;
  return EFI_SUCCESS;
}

BOOLEAN GuiDemoCoreHelpVisible (CONST GUI_DEMO_CORE *C) {
  return (BOOLEAN)(C != NULL && C->HelpOn);
}

CONST CHAR16 *GuiDemoCoreHelpText (CONST GUI_DEMO_CORE *C) {
  return (C != NULL) ? C->HelpText : NULL;
}

CONST CHAR16 *GuiDemoCoreKeyBarText (CONST GUI_DEMO_CORE *C) {
  return (C != NULL) ? C->KeyBarText : NULL;
}

UINTN GuiDemoCoreRowCount (CONST GUI_DEMO_CORE *C) {
  if (C == NULL) {
    return 0;
  }
  switch (C->Page) {
    case GUI_DEMO_PAGE_MENU:    return (C->Menu != NULL) ? C->Menu->RowCount : 0;
    case GUI_DEMO_PAGE_VOLUMES: return C->VolCount;
    case GUI_DEMO_PAGE_FILES:   return (C->Fm != NULL) ? C->Fm->RowCount : 0;
    case GUI_DEMO_PAGE_EDITOR:
    default:                    return C->LineCount;
  }
}

UINTN GuiDemoCoreTopRow (CONST GUI_DEMO_CORE *C) {
  if (C == NULL) {
    return 0;
  }
  switch (C->Page) {
    case GUI_DEMO_PAGE_MENU:    return (C->Menu != NULL) ? C->Menu->List.TopRow : 0;
    case GUI_DEMO_PAGE_VOLUMES: return C->VolList.TopRow;
    case GUI_DEMO_PAGE_FILES:   return (C->Fm != NULL) ? C->Fm->List.TopRow : 0;
    case GUI_DEMO_PAGE_EDITOR:
    default:                    return C->Editor.List.TopRow;
  }
}

EFI_STATUS GuiDemoCoreRowText (CONST GUI_DEMO_CORE *C, UINTN Row, CHAR16 *Out, UINTN Cap) {
  UINTN   i, n;
  CHAR8   Tmp[GUI_DEMO_ED_PREFIX * 3 + 4];          /* 行前缀字节的暂存（≤ 3×UCS-2 单元） */

  if ((C == NULL) || (Out == NULL) || (Cap == 0)) {
    return EFI_INVALID_PARAMETER;
  }
  Out[0] = 0;
  switch (C->Page) {
    case GUI_DEMO_PAGE_MENU:
      if ((C->Menu == NULL) || (Row >= C->Menu->RowCount)) {
        return EFI_INVALID_PARAMETER;
      }
      GuiViewStrCopy (Out, Cap, C->Menu->Rows[Row].Name);
      return EFI_SUCCESS;

    case GUI_DEMO_PAGE_VOLUMES:
      if (Row >= C->VolCount) {
        return EFI_INVALID_PARAMETER;
      }
      GuiViewStrCopy (Out, Cap, C->VolLabel[Row]);
      if (C->VolTag[Row][0] != 0) {
        GuiViewStrCat (Out, Cap, U16 ("  "));
        GuiViewStrCat (Out, Cap, C->VolTag[Row]);
      }
      return EFI_SUCCESS;

    case GUI_DEMO_PAGE_FILES:
      if ((C->Fm == NULL) || (Row >= C->Fm->RowCount)) {
        return EFI_INVALID_PARAMETER;
      }
      GuiViewStrCopy (Out, Cap, C->Fm->Rows[Row].Name);
      return EFI_SUCCESS;

    case GUI_DEMO_PAGE_EDITOR:
    default:
      if ((C->Lines == NULL) || (C->Bytes == NULL) || (Row >= C->LineCount)) {
        return EFI_INVALID_PARAMETER;
      }
      /* 预览页裸标签 = 行文本（UTF-8 → UCS-2，截到 RowText 调用方容量）：
         这里现场转一段小的，不依赖 EdLabelBuf（那份是 type-ahead 的缓存） */
      n = C->Lines[Row].Len;
      if (C->Lines[Row].Start + n > C->BytesLen) {
        n = C->BytesLen - C->Lines[Row].Start;
      }
      if (n > sizeof (Tmp) - 1) {
        n = sizeof (Tmp) - 1;
      }
      for (i = 0; i < n; i++) {
        UINT8 b = C->Bytes[C->Lines[Row].Start + i];
        Tmp[i] = (CHAR8)((b < 0x20) ? ' ' : b);
      }
      Tmp[n] = 0;
      return GuiViewUtf8ToU16 (Tmp, Out, Cap);
  }
}

BOOLEAN GuiDemoCoreRowEnabled (CONST GUI_DEMO_CORE *C, UINTN Row) {
  if (C == NULL) {
    return FALSE;
  }
  switch (C->Page) {
    case GUI_DEMO_PAGE_MENU:
      if ((C->Menu == NULL) || (Row >= C->Menu->RowCount)) {
        return FALSE;
      }
      return C->Menu->Rows[Row].Enabled;
    case GUI_DEMO_PAGE_VOLUMES:
      return (BOOLEAN)(Row < C->VolCount);
    case GUI_DEMO_PAGE_FILES:
      return (BOOLEAN)((C->Fm != NULL) && (Row < C->Fm->RowCount));
    case GUI_DEMO_PAGE_EDITOR:
    default:
      return (BOOLEAN)(Row < C->LineCount);          /* 预览页每行都能落光标 */
  }
}

EFI_STATUS GuiDemoCoreRowLabel (CONST GUI_DEMO_CORE *C, UINTN Row, CHAR16 *Out, UINTN Cap) {
  CHAR16  Num[GUI_DEMO_NUM_CHARS];

  if ((C == NULL) || (Out == NULL) || (Cap == 0)) {
    return EFI_INVALID_PARAMETER;
  }
  Out[0] = 0;
  Num[0] = 0;
  (VOID)GuiViewRowNumber (Row, GuiDemoCoreRowCount (C), Num, GUI_DEMO_NUM_CHARS);
  /* 序号前缀取不到（容量太小等）时退化为"行文本本身"，不让界面失去内容 */
  if (Num[0] != 0) {
    GuiViewStrCopy (Out, Cap, Num);
  }
  if (Num[0] != 0) {
    CHAR16  Raw[GUI_VIEW_SMALL_CHARS];
    Raw[0] = 0;
    if (EFI_ERROR (GuiDemoCoreRowText (C, Row, Raw, GUI_VIEW_SMALL_CHARS))) {
      return EFI_INVALID_PARAMETER;
    }
    /* 菜单页带 Marker（'!'/'-'），与旧版 RowText 的"标记+名字"同一顺序 */
    if (C->Page == GUI_DEMO_PAGE_MENU) {
      GuiViewStrCat (Out, Cap, C->Menu->Rows[Row].Marker);
    }
    GuiViewStrCat (Out, Cap, Raw);
    return EFI_SUCCESS;
  }
  return GuiDemoCoreRowText (C, Row, Out, Cap);
}

EFI_STATUS GuiDemoCoreSyncFocus (IN OUT GUI_DEMO_CORE *C, UINTN Row) {
  if (C == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  switch (C->Page) {
    case GUI_DEMO_PAGE_MENU:
      if (C->Menu == NULL) {
        return EFI_NOT_FOUND;
      }
      return GuiViewMenuSelect (C->Menu, Row);
    case GUI_DEMO_PAGE_VOLUMES:
      if (Row >= C->VolCount) {
        return EFI_NOT_FOUND;
      }
      C->VolSelected = Row;
      GuiViewScrollTo (&C->VolList, Row);
      return EFI_SUCCESS;
    case GUI_DEMO_PAGE_FILES:
      if (C->Fm == NULL) {
        return EFI_NOT_FOUND;
      }
      return GuiViewFmSelect (C->Fm, Row);
    case GUI_DEMO_PAGE_EDITOR:
      if (Row >= C->LineCount) {
        return EFI_NOT_FOUND;
      }
      C->Editor.CursorLine = Row;
      return GuiViewEditorReveal (&C->Editor);
    default:
      return EFI_INVALID_PARAMETER;
  }
}

EFI_STATUS GuiDemoCoreSetFlags (IN OUT GUI_DEMO_CORE *C, GUI_FONT_SOURCE FontSource,
                                BOOLEAN MouseAvailable, BOOLEAN KeyboardAvailable,
                                BOOLEAN P3Available) {
  if (C == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  C->FontSource       = FontSource;
  C->MouseAvailable   = MouseAvailable;
  C->KeyboardAvailable = KeyboardAvailable;
  C->P3Available      = P3Available;
  RefreshStatus (C);
  return EFI_SUCCESS;
}

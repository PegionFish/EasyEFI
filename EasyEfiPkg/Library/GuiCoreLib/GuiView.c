/** @file
  GuiCoreLib — GUI 视图模型纯逻辑实现（S22；宿主可测，UEFI 同码）。

  纪律（AGENTS.md 编码纪律）：
    - 只 include Contract 下的 .h，不触 gBS/gRT/LVGL；
    - 内存一律 MemAlloc/MemFree（宿主后端 = EfiCompatLib/host/EfiMemHost.c）；
    - 禁 wcs*；字符串操作全部走本文件的 bounded 助手。

  中文文案为什么写成 UTF-8 的 CHAR8 表、运行时解码，而不是 U16("中文")：
  宿主侧 U16(s) 展开为 EfiAsciiToU16(s)，其实现是**逐字节强转**
  （EfiMemHost.c：buf[i] = (CHAR16)(UINT8)S[i]），UTF-8 中文会变成一串乱码
  码点；UEFI 侧 L"中文" 却是正确的 UCS-2。两侧不一致 → 宿主测试锁不住文案。
  故中文常量写成 CHAR8 UTF-8 字面量（GCC/Clang 双环境字节一致），经
  GuiViewUtf8ToU16 严格解码，双环境逐码点相同（LauncherCore.c 的 Utf8ToU16
  是同族先例）。ASCII 文案仍用 U16("...")。

  命中测试为什么"行间隙不命中"：LVGL 侧行之间有可见留白，若把间隙归给最近行，
  用户点空白会误触发相邻（可能是"重启电脑"这种）条目。宁可 EFI_NOT_FOUND。
**/
#include "Contract/GuiView.h"
#include "Contract/EfiMem.h"

/* =======================================================================
   内部 CHAR16 bounded 助手
   ======================================================================= */

STATIC VOID U16Copy (CHAR16 *Dst, UINTN Cap, CONST CHAR16 *Src) {
  UINTN i;
  if (Cap == 0) {
    return;
  }
  for (i = 0; Src[i] != 0 && i + 1 < Cap; i++) {
    Dst[i] = Src[i];
  }
  Dst[i] = 0;
}

STATIC UINTN U16Len (CONST CHAR16 *S, UINTN Cap) {
  UINTN n = 0;
  while (n < Cap && S[n] != 0) {
    n++;
  }
  return n;
}

STATIC VOID U16Cat (CHAR16 *Dst, UINTN Cap, CONST CHAR16 *Src) {
  UINTN d, i;
  if (Cap == 0) {
    return;
  }
  d = U16Len (Dst, Cap);
  if (d >= Cap) {
    d = Cap - 1;                    /* 已满：只保证 NUL，绝不越界写 */
  }
  for (i = 0; Src[i] != 0 && d + i + 1 < Cap; i++) {
    Dst[d + i] = Src[i];
  }
  Dst[d + i] = 0;
}

STATIC VOID U16CatChar (CHAR16 *Dst, UINTN Cap, CHAR16 C) {
  CHAR16 One[2];
  One[0] = C;
  One[1] = 0;
  U16Cat (Dst, Cap, One);
}

STATIC VOID U16CatUint (CHAR16 *Dst, UINTN Cap, UINT64 Val) {
  CHAR16 Tmp[24];
  INTN   i = 0, j;
  do {
    Tmp[i++] = (CHAR16)('0' + (Val % 10));
    Val /= 10;
  } while (Val != 0 && i < 23);
  for (j = i - 1; j >= 0; j--) {
    U16CatChar (Dst, Cap, Tmp[j]);
  }
}

STATIC VOID U16CatPad2 (CHAR16 *Dst, UINTN Cap, UINTN Val) {   /* 日期/时间两位补零 */
  Val %= 100;
  U16CatChar (Dst, Cap, (CHAR16)('0' + Val / 10));
  U16CatChar (Dst, Cap, (CHAR16)('0' + Val % 10));
}

STATIC CHAR16 U16Lower (CHAR16 C) {   /* 仅 ASCII 大小写；其余按码点序，稳定可预测 */
  if (C >= (CHAR16)'A' && C <= (CHAR16)'Z') {
    return (CHAR16)(C + 32);
  }
  return C;
}

STATIC INTN U16CiCmp (CONST CHAR16 *A, CONST CHAR16 *B) {
  while (*A != 0 && *B != 0) {
    CHAR16 a = U16Lower (*A), b = U16Lower (*B);
    if (a != b) {
      return (INTN)a - (INTN)b;
    }
    A++;
    B++;
  }
  return (INTN)U16Lower (*A) - (INTN)U16Lower (*B);
}

/* 末尾追加一段 UTF-8 文案（SetZh = 覆盖式，CatZh = 追加式；分开可避免 offset 溢出） */
STATIC VOID SetZh (CHAR16 *Dst, UINTN Cap, CONST CHAR8 *Utf8) {
  if (Cap == 0) {
    return;
  }
  Dst[0] = 0;
  GuiViewUtf8ToU16 (Utf8, Dst, Cap);
}

STATIC VOID CatZh (CHAR16 *Dst, UINTN Cap, CONST CHAR8 *Utf8) {
  CHAR16 Tmp[192];
  SetZh (Tmp, sizeof (Tmp) / sizeof (Tmp[0]), Utf8);
  U16Cat (Dst, Cap, Tmp);
}

/* 取后缀（不含点）；无后缀返回 NULL。'/' 之前不扫，避免目录名里的点误判。 */
STATIC CONST CHAR16 *U16Ext (CONST CHAR16 *Name) {
  UINTN n = EfiStrLen (Name), i;
  for (i = n; i > 0; i--) {
    if (Name[i - 1] == (CHAR16)'.') {
      return Name + i;
    }
    if (Name[i - 1] == (CHAR16)'/' || Name[i - 1] == (CHAR16)'\\') {
      break;
    }
  }
  return NULL;
}

STATIC BOOLEAN U16ExtIs (CONST CHAR16 *Name, CONST CHAR8 *ExtLower) {
  CONST CHAR16 *E = U16Ext (Name);
  UINTN i;
  if (E == NULL) {
    return FALSE;
  }
  for (i = 0; ExtLower[i] != 0; i++) {
    if (U16Lower (E[i]) != (CHAR16)(UINT8)ExtLower[i]) {
      return FALSE;
    }
  }
  return E[i] == 0;
}

/* =======================================================================
   编码助手（导出）
   ======================================================================= */

EFI_STATUS GuiViewUtf8ToU16 (CONST CHAR8 *Src, CHAR16 *Dst, UINTN Cap) {
  CONST UINT8 *B = (CONST UINT8 *)Src;
  UINTN i = 0, o = 0;
  if (Dst == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  if (Src == NULL) {
    Dst[0] = 0;
    return EFI_SUCCESS;
  }
  while (B[i] != 0 && o + 1 < Cap) {
    UINT8  b0 = B[i];
    UINT32 Cp;
    UINTN  n;
    if (b0 < 0x80) {
      Cp = b0; n = 1;
    } else if (b0 >= 0xC2 && b0 <= 0xDF && (B[i + 1] & 0xC0) == 0x80) {
      Cp = ((UINT32)(b0 & 0x1F) << 6) | (B[i + 1] & 0x3F); n = 2;
    } else if (b0 >= 0xE0 && b0 <= 0xEF && (B[i + 1] & 0xC0) == 0x80 && (B[i + 2] & 0xC0) == 0x80 &&
               (b0 != 0xE0 || B[i + 1] >= 0xA0) && (b0 != 0xED || B[i + 1] <= 0x9F)) {
      Cp = ((UINT32)(b0 & 0x0F) << 12) | ((UINT32)(B[i + 1] & 0x3F) << 6) | (B[i + 2] & 0x3F); n = 3;
    } else if (b0 >= 0xF0 && b0 <= 0xF4 && (B[i + 1] & 0xC0) == 0x80 && (B[i + 2] & 0xC0) == 0x80 &&
               (B[i + 3] & 0xC0) == 0x80 && (b0 != 0xF0 || B[i + 1] >= 0x90) && (b0 != 0xF4 || B[i + 1] <= 0x8F)) {
      n = 4;
      Cp = ((UINT32)(b0 & 0x07) << 18) | ((UINT32)(B[i + 1] & 0x3F) << 12) |
           ((UINT32)(B[i + 2] & 0x3F) << 6) | (B[i + 3] & 0x3F);
      if (Cp > 0xFFFF) {
        Cp = '?';                   /* UCS-2 不可表示星面：占位而非丢弃 */
      }
    } else {
      Cp = '?'; n = 1;              /* 非法序列首字节：逐字节降级，不吞后续 */
    }
    Dst[o++] = (CHAR16)Cp;
    i += n;
  }
  Dst[o] = 0;
  return EFI_SUCCESS;
}

EFI_STATUS GuiViewU16ToUtf8 (CONST CHAR16 *Src, CHAR8 *Dst, UINTN Cap) {
  UINTN i = 0, o = 0;
  if (Dst == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  Dst[0] = 0;
  if (Src == NULL) {
    return EFI_SUCCESS;
  }
  while (Src[i] != 0 && o + 4 < Cap) {          /* 预留最长 3 字节 + NUL 的安全余量 */
    UINT32 Cp = Src[i++];
    if (Cp < 0x80) {
      Dst[o++] = (CHAR8)Cp;
    } else if (Cp < 0x800) {
      Dst[o++] = (CHAR8)(0xC0 | (Cp >> 6));
      Dst[o++] = (CHAR8)(0x80 | (Cp & 0x3F));
    } else {
      Dst[o++] = (CHAR8)(0xE0 | (Cp >> 12));
      Dst[o++] = (CHAR8)(0x80 | ((Cp >> 6) & 0x3F));
      Dst[o++] = (CHAR8)(0x80 | (Cp & 0x3F));
    }
  }
  Dst[o] = 0;
  return (Src[i] != 0) ? EFI_BUFFER_TOO_SMALL : EFI_SUCCESS;
}

EFI_STATUS GuiViewAsciiToU16 (CONST CHAR8 *Src, CHAR16 *Dst, UINTN Cap) {
  UINTN i;
  if (Dst == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  if (Src == NULL) {
    Dst[0] = 0;
    return EFI_SUCCESS;
  }
  for (i = 0; Src[i] != 0 && i + 1 < Cap; i++) {
    UINT8 b = (UINT8)Src[i];
    Dst[i] = (CHAR16)(b < 0x80 ? b : '?');      /* schema 保证 ASCII，越界字节防御性替换 */
  }
  Dst[i] = 0;
  return EFI_SUCCESS;
}

VOID GuiViewMarkerText (BOOLEAN Enabled, BOOLEAN Danger, CHAR16 *Out, UINTN Cap) {
  if (Out == NULL || Cap == 0) {
    return;
  }
  Out[0] = 0;
  if (!Enabled) {
    U16Cat (Out, Cap, U16 ("-"));               /* 灰显：减号，点下去不会执行 */
  } else if (Danger) {
    U16Cat (Out, Cap, U16 ("!"));               /* 危险：感叹号 + 红色（不依赖图标） */
  }
}

/*
  对外的 bounded 组装三件套：应用层（GuiDemo / S23 的三个 GUI 应用）拼提示文案时
  只需要这几个，不必再复制一份 U16Cat。返回值区分"完整"与"被截断"，方便调用方
  在截断时改用更短的文案（而不是静默显示半句话）。
  入参约定：追加类函数的 Dst 必须已是 NUL 结尾串（这些函数自身保证）。
*/
EFI_STATUS GuiViewStrCopy (CHAR16 *Dst, UINTN Cap, CONST CHAR16 *Src) {
  UINTN Need;
  if (Dst == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  if (Src == NULL) {
    Dst[0] = 0;
    return EFI_SUCCESS;
  }
  Need = EfiStrLen (Src);
  U16Copy (Dst, Cap, Src);
  return (Need <= Cap - 1) ? EFI_SUCCESS : EFI_BUFFER_TOO_SMALL;
}

EFI_STATUS GuiViewStrCat (CHAR16 *Dst, UINTN Cap, CONST CHAR16 *Src) {
  UINTN Before, Need;
  if (Dst == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  Before = U16Len (Dst, Cap);
  if (Cap > 1 && Src != NULL) {
    U16Cat (Dst, Cap, Src);
  } else if (Cap == 1) {
    Dst[0] = 0;
  }
  Need = Before + ((Src != NULL) ? EfiStrLen (Src) : 0);
  return (Need <= Cap - 1) ? EFI_SUCCESS : EFI_BUFFER_TOO_SMALL;
}

EFI_STATUS GuiViewStrCatZh (CHAR16 *Dst, UINTN Cap, CONST CHAR8 *Utf8) {
  CHAR16 Tmp[GUI_VIEW_STATUS_CHARS];
  UINTN  Before, Need;
  if (Dst == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  SetZh (Tmp, GUI_VIEW_STATUS_CHARS, Utf8);     /* 本仓库文案远短于 256 单元 */
  Before = U16Len (Dst, Cap);
  if (Cap > 1) {
    U16Cat (Dst, Cap, Tmp);
  } else {
    Dst[0] = 0;
  }
  Need = Before + U16Len (Tmp, GUI_VIEW_STATUS_CHARS);
  return (Need <= Cap - 1) ? EFI_SUCCESS : EFI_BUFFER_TOO_SMALL;
}

EFI_STATUS GuiViewStrCatNum (CHAR16 *Dst, UINTN Cap, UINT64 Val) {
  CHAR16 Tmp[24];
  UINTN  Before, Need;
  if (Dst == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  Tmp[0] = 0;
  U16CatUint (Tmp, sizeof (Tmp) / sizeof (Tmp[0]), Val);
  Before = U16Len (Dst, Cap);
  if (Cap > 1) {
    U16Cat (Dst, Cap, Tmp);
  } else {
    Dst[0] = 0;
  }
  Need = Before + U16Len (Tmp, sizeof (Tmp) / sizeof (Tmp[0]));
  return (Need <= Cap - 1) ? EFI_SUCCESS : EFI_BUFFER_TOO_SMALL;
}

/* =======================================================================
   几何（纯算术：坐标 → 行索引的唯一真相）
   ======================================================================= */

UINTN GuiViewRowHeightForFont (UINTN FontPx) {
  UINTN Step = GUI_FONT_PX_SMALL;
  UINTN H;
  if (FontPx == GUI_FONT_PX_MEDIUM || FontPx == GUI_FONT_PX_LARGE) {
    Step = FontPx;
  }
  H = Step + 2 * GUI_ROW_PAD_Y;                 /* 16→48  24→56  32→64 */
  return (H < GUI_HIT_MIN_HEIGHT) ? GUI_HIT_MIN_HEIGHT : H;
}

UINTN GuiViewRowPitchForFont (UINTN FontPx) {
  return GuiViewRowHeightForFont (FontPx) + GUI_ROW_GAP;
}

VOID GuiViewListMetrics (GUI_LIST_METRICS *M, CONST GUI_RECT *Vp, UINTN FontPx) {
  if (M == NULL || Vp == NULL) {
    return;
  }
  M->OriginX   = Vp->X;
  M->OriginY   = Vp->Y;
  M->Width     = Vp->Width;
  M->Height    = Vp->Height;
  M->FontPx    = (FontPx == GUI_FONT_PX_MEDIUM || FontPx == GUI_FONT_PX_LARGE)
                 ? FontPx : GUI_FONT_PX_SMALL;   /* 只认离散档位 */
  M->RowHeight = GuiViewRowHeightForFont (M->FontPx);
  M->RowPitch  = M->RowHeight + GUI_ROW_GAP;
  /* 只算"完整可见"的行：第 k 行底边 = (k-1)*pitch + rowHeight ≤ Height */
  M->VisibleRows = (Vp->Height >= M->RowHeight) ? (Vp->Height + GUI_ROW_GAP) / M->RowPitch : 0;
}

VOID GuiViewListInit (GUI_LIST_VIEW *L, CONST GUI_RECT *Vp, UINTN FontPx, UINTN TotalRows) {
  if (L == NULL) {
    return;
  }
  GuiViewListMetrics (&L->M, Vp, FontPx);
  L->TotalRows = TotalRows;
  L->TopRow    = 0;
}

EFI_STATUS GuiViewHitTestList (CONST GUI_LIST_VIEW *L, INT32 X, INT32 Y, UINTN *Row) {
  INTN  Rel;
  UINTN ViewIdx, Rem;
  if (L == NULL || Row == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (L->TotalRows == 0 || L->M.VisibleRows == 0 || L->M.RowPitch == 0 || L->M.Width == 0) {
    return EFI_NOT_FOUND;                       /* 空列表 / 视口装不下一行 */
  }
  if (X < L->M.OriginX || X >= L->M.OriginX + (INT32)L->M.Width) {
    return EFI_NOT_FOUND;                       /* 横向越界（边距/右侧留白） */
  }
  Rel = (INTN)Y - (INTN)L->M.OriginY;
  if (Rel < 0) {
    return EFI_NOT_FOUND;                       /* 首行之上（标题条区域） */
  }
  ViewIdx = (UINTN)Rel / L->M.RowPitch;
  Rem     = (UINTN)Rel % L->M.RowPitch;
  if (Rem >= L->M.RowHeight) {
    return EFI_NOT_FOUND;                       /* 行间隙：故意不命中 */
  }
  if (ViewIdx >= L->M.VisibleRows) {
    return EFI_NOT_FOUND;                       /* 视口下方（状态栏区域） */
  }
  if (L->TopRow + ViewIdx >= L->TotalRows) {
    return EFI_NOT_FOUND;                       /* 不足一屏时的尾部空白 */
  }
  *Row = L->TopRow + ViewIdx;
  return EFI_SUCCESS;
}

VOID GuiViewScrollTo (GUI_LIST_VIEW *L, UINTN Row) {
  UINTN LastTop;
  if (L == NULL || L->M.VisibleRows == 0 || L->TotalRows == 0) {
    return;
  }
  if (Row >= L->TotalRows) {
    Row = L->TotalRows - 1;
  }
  if (Row < L->TopRow) {
    L->TopRow = Row;                            /* 最小滚动：露一行滚一行 */
  } else if (Row >= L->TopRow + L->M.VisibleRows) {
    L->TopRow = Row - L->M.VisibleRows + 1;
  }
  LastTop = (L->TotalRows > L->M.VisibleRows) ? L->TotalRows - L->M.VisibleRows : 0;
  if (L->TopRow > LastTop) {
    L->TopRow = LastTop;                        /* 末行之后不留白 */
  }
}

VOID GuiViewScrollBy (GUI_LIST_VIEW *L, INTN Delta) {
  INTN Target, LastTop;
  if (L == NULL || L->M.VisibleRows == 0 || L->TotalRows == 0) {
    return;
  }
  LastTop = (INTN)((L->TotalRows > L->M.VisibleRows) ? L->TotalRows - L->M.VisibleRows : 0);
  Target  = (INTN)L->TopRow + Delta;
  if (Target < 0) {
    Target = 0;
  }
  if (Target > LastTop) {
    Target = LastTop;
  }
  L->TopRow = (UINTN)Target;
}

VOID GuiViewPageBy (GUI_LIST_VIEW *L, INTN Dir, UINTN *Selected) {
  UINTN Step;
  if (L == NULL || Selected == NULL || L->M.VisibleRows == 0
      || L->TotalRows == 0 || Dir == 0) {
    return;
  }
  /* 整页翻页（2026-12-04 拍板）：视口走整整 VisibleRows 行，两端由
     GuiViewScrollBy 钳制；选中落在新视口首行，两个方向同一条规则。
     刻意不再走 GuiViewScrollTo——它是"最小滚动"，一旦选中已落在新页内
     视口就原地不动，翻页退化成"选中跳、画面不跳"，正是那条红的根因。 */
  Step = L->M.VisibleRows;
  GuiViewScrollBy (L, (Dir > 0) ? (INTN)Step : -(INTN)Step);
  *Selected = L->TopRow;
}

/* =======================================================================
   键盘优先（S22 R6）：键位表 / 查找 / 审计 / 文案 / 焦点区 / 打字直达
   =======================================================================
   三张表是"这一屏接受哪些键"的唯一事实来源：屏幕底部键位条（KeyBar）、F1 帮助层、
   docs/lvgl-gui-design.md 的键位表全部由同一张表渲染，谁都不再自带字面量
   （本项目历来最容易烂的地方就是"文档写一套、代码做一套"）。

   表里有两个约定，GuiViewKeyLookup 的实现按此判定，改约定要先改这里：

   ① 字符类（区间）绑定：Scan==0 且 Ch 取哨兵值 '0' / 'a' 时，这一条代表**一整段
      字符区间**而不是单个键 —— '0' 覆盖 '0'..'9'，'a' 覆盖 'a'..'z' 与 'A'..'Z'。
      选这两个哨兵是因为它们恰是各自区间的首个可打印字符，且规范表里没有任何一条
      "单键"绑定用裸 'a' / 裸 '0'（'r'/'s'/'f'/'y'/'n'/'q' 都是单键，照旧精确匹配）。
      收益：数字与字母各只占表里一行，键位条与 F1 帮助才能渲染成
      "1-9 / 0 序号直跳"、"a-z 首字母查找"，而不是二十行噪声；
      代价：将来要加"裸 a"这类单键绑定时，必须先给 GUI_KEY_BINDING 加显式 Flags，
      不能直接写 Ch='a'（写了就会被当成区间）。本文件因此**不改结构体布局**，
      Demo/文档按现有 7 个字段初始化即可。

   ② 表序即优先级，但"精确单键"整段优先于"字符类区间"：契约头 GUI_KEY_BINDING 上方
      的硬性约定要求"命令键必须排在 TYPE_LETTER 之前"，所以本文件把两条区间行
      （0-9 / a-z）排在同页命令键（F2 / F9 / Ctrl+F9 / `/`）之后；查找再分两趟做兜底 ——
      第一趟只比精确绑定（扫描码 / 单字符），第二趟才让字符类兜底。这样即便将来有人
      把区间行插到命令行前面，F2 重读这类页面命令也不会被 a-z 悄悄吞掉。
      **本页已不再有"裸字母命令"**（R/S/F/N 那套旧分配违反裁定 3：裸 a-z 全部属于
      type-to-jump），两趟匹配因此从"救命机制"降级为"防御性冗余"，但仍保留 ——
      它是 GUI_KA_TYPE_* 与未来命令键争夺字母时的唯一护栏。
      同趟内仍按表序取第一条（同键多义时表序说了算）。

   ③ Mods 精确相等（裸键绑定不会被 Ctrl+字母 / Shift+字母 命中），字符大小写无关。
      glue 侧的编码约定（与 TuiInputLib/TuiKeyToCommand 同族，别自创）：
        Enter = Unicode 0x0D、Tab = 0x09、Backspace = 0x08（0x7F 也认）、
        Esc 走 SCAN_ESC，同时对 Unicode 0x1B 兜底（AGENTS.md 已实证 USB 路径无 SCAN_ESC）、
        Shift+Tab / Ctrl+F9 这类要靠修饰键区分子义的组合必须把 GUI_MOD_SHIFT /
        GUI_MOD_CTRL 放进 Mods，否则与裸键不可区分；Ctrl+字母一律送 **Ch=小写字母 +
        GUI_MOD_CTRL**（不要送控制码 0x11/0x15）——但旧 SimpleTextInput 路径只会送
        控制码，所以 glue 必须负责把 0x15 还原成 'u'+CTRL（GuiDemo/GuiLvgl.c 的 MapKeyIn）。
   ======================================================================= */

/* Action 位掩码：GUI_KEY_BINDING.Action = 1 << GUI_KEY_ACTION（本仓库只用单 bit） */
#define KA_BIT(A)                 (1u << (UINT32)(A))
/* 合法 Action 位集合：Audit 用它抓"填了 0 / 填了越界位 / 填了 NONE"的表笔误 */
#define GUI_KA_VALID_MASK         ((KA_BIT (GUI_KA_MAX) - 1u) & ~KA_BIT (GUI_KA_NONE))

/* 焦点区位掩码速写（可读性优先：Tab 必须能在三个基础区之间走通，否则"焦点区"
   本身就成了只有鼠标才出得去的陷阱） */
#define Z_LIST                    GUI_FZ_BIT (GUI_FZ_LIST)
#define Z_DLG                     GUI_FZ_BIT (GUI_FZ_DIALOG)
#define Z_PAGE                    (Z_LIST | Z_DLG)
#define Z_NAV                     GUI_FZ_BASE_MASK
#define Z_ANY                     0u      /* 0 = 所有区（含模态） */

/* 字符类（区间）绑定哨兵 —— 见本节开头约定① */
#define GUI_KEY_CLASS_DIGIT_CH    ((CHAR16)'0')   /* 覆盖 '0'..'9' */
#define GUI_KEY_CLASS_LETTER_CH   ((CHAR16)'a')   /* 覆盖 'a'..'z' 与 'A'..'Z' */

/* ---- 启动菜单页（Zones 默认 LIST；对话框项含 DIALOG） ---- */
/*  Scan,      Ch,     Mods,          Zones,  Action,                 KeyText,        DescZh */
CONST GUI_KEY_BINDING  GuiViewKeysMenu[] = {
  { SCAN_UP,   0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_MOVE_UP),   "↑/↓",        "上一条 / 下一条（跳过灰显）" },
  { SCAN_DOWN, 0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_MOVE_DOWN), "↑/↓",        "上一条 / 下一条（跳过灰显）" },
  { SCAN_PGUP, 0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_PAGE_UP),   "PgUp/PgDn",  "整页上下翻" },
  { SCAN_PGDN, 0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_PAGE_DOWN), "PgUp/PgDn",  "整页上下翻" },
  { SCAN_HOME, 0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_HOME),      "Home/End",   "首项 / 末项" },
  { SCAN_END,  0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_END),       "Home/End",   "首项 / 末项" },
  { 0,         0x0D,   GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_ACTIVATE),  "Enter",      "执行选中项" },
  { SCAN_ESC,  0,      GUI_MOD_NONE,  Z_PAGE, KA_BIT (GUI_KA_BACK),      "Esc",        "返回上级（菜单页=退出）" },
  { 0,         0x09,   GUI_MOD_NONE,  Z_NAV,  KA_BIT (GUI_KA_FOCUS_NEXT),"Tab",        "切换焦点区" },
  { 0,         0x09,   GUI_MOD_SHIFT, Z_NAV,  KA_BIT (GUI_KA_FOCUS_PREV),"Shift+Tab",  "反向切换焦点区" },
  { 0,         'u',    GUI_MOD_CTRL,  Z_LIST, KA_BIT (GUI_KA_TYPE_CLEAR), "Ctrl+U",    "清空输入（不退出查找态）" },
  { SCAN_F2,   0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_RELOAD),    "F2",         "重新读取 launcher.json（F3–F8/F10 留给 FM/Editor 既有 TUI 绑定）" },
  { 0,         GUI_KEY_CLASS_DIGIT_CH,  GUI_MOD_NONE, Z_LIST, KA_BIT (GUI_KA_TYPE_NUMBER), "1-9 / 0", "序号直跳（可连打多位，0=第10项）" },
  { 0,         GUI_KEY_CLASS_LETTER_CH, GUI_MOD_NONE, Z_LIST, KA_BIT (GUI_KA_TYPE_LETTER), "a-z",     "首字母查找（同前缀连打轮转）" },
  { SCAN_F1,   0,      GUI_MOD_NONE,  Z_ANY,  KA_BIT (GUI_KA_HELP),      "F1 / ?",     "显示本键位表" },
  { 0,         '?',    GUI_MOD_NONE,  Z_ANY,  KA_BIT (GUI_KA_HELP),      "F1 / ?",     "显示本键位表" },
  { 0,         'y',    GUI_MOD_NONE,  Z_DLG,  KA_BIT (GUI_KA_CONFIRM_YES), "Y",        "确认高危操作" },
  { 0,         'n',    GUI_MOD_NONE,  Z_DLG,  KA_BIT (GUI_KA_CONFIRM_NO), "N",         "取消高危操作" },
  { 0,         'q',    GUI_MOD_CTRL,  Z_ANY,  KA_BIT (GUI_KA_QUIT),      "Ctrl+Q",     "退出图形界面" },
};
CONST UINTN  GuiViewKeysMenuCount = sizeof (GuiViewKeysMenu) / sizeof (GuiViewKeysMenu[0]);

/* ---- 选择磁盘 / 文件管理器页：与菜单表同键同义，另加排序/过滤/退格（命令一律 F 键或标点，不占裸字母） ---- */
/*  Scan,      Ch,     Mods,          Zones,  Action,                  KeyText,        DescZh */
CONST GUI_KEY_BINDING  GuiViewKeysList[] = {
  { SCAN_UP,   0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_MOVE_UP),   "↑/↓",        "上一条 / 下一条（跳过灰显）" },
  { SCAN_DOWN, 0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_MOVE_DOWN), "↑/↓",        "上一条 / 下一条（跳过灰显）" },
  { SCAN_PGUP, 0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_PAGE_UP),   "PgUp/PgDn",  "整页上下翻" },
  { SCAN_PGDN, 0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_PAGE_DOWN), "PgUp/PgDn",  "整页上下翻" },
  { SCAN_HOME, 0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_HOME),      "Home/End",   "首项 / 末项" },
  { SCAN_END,  0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_END),       "Home/End",   "首项 / 末项" },
  { 0,         0x0D,   GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_ACTIVATE),  "Enter",      "执行选中项" },
  { SCAN_ESC,  0,      GUI_MOD_NONE,  Z_PAGE, KA_BIT (GUI_KA_BACK),      "Esc",        "返回上级（菜单页=退出）" },
  { 0,         0x09,   GUI_MOD_NONE,  Z_NAV,  KA_BIT (GUI_KA_FOCUS_NEXT), "Tab",        "切换焦点区" },
  { 0,         0x09,   GUI_MOD_SHIFT, Z_NAV,  KA_BIT (GUI_KA_FOCUS_PREV),"Shift+Tab",  "反向切换焦点区" },
  { SCAN_F9,   0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_SORT_NEXT),     "F9",       "循环排序键（名称→大小→时间→扩展名）" },
  { SCAN_F9,   0,      GUI_MOD_CTRL,  Z_LIST, KA_BIT (GUI_KA_SORT_REVERSE), "Ctrl+F9",   "翻转升序 / 降序（无 TextInputEx 时改按工具栏按钮）" },
  { 0,         '/',    GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_FILTER),        "/",        "输入过滤关键字" },
  { 0,         'u',    GUI_MOD_CTRL,  Z_LIST, KA_BIT (GUI_KA_TYPE_CLEAR),   "Ctrl+U",    "清空输入（不退出过滤态）" },
  { 0,         0x08,   GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_TYPE_BACKSPACE), "Backspace", "删掉刚打的字符" },
  { SCAN_F2,   0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_RELOAD),       "F2",       "重新扫描当前目录" },
  { 0,         GUI_KEY_CLASS_DIGIT_CH,  GUI_MOD_NONE, Z_LIST, KA_BIT (GUI_KA_TYPE_NUMBER), "1-9 / 0", "序号直跳（可连打多位，0=第10项）" },
  { 0,         GUI_KEY_CLASS_LETTER_CH, GUI_MOD_NONE, Z_LIST, KA_BIT (GUI_KA_TYPE_LETTER), "a-z",     "首字母查找（同前缀连打轮转）" },
  { SCAN_F1,   0,      GUI_MOD_NONE,  Z_ANY,  KA_BIT (GUI_KA_HELP),      "F1 / ?",     "显示本键位表" },
  { 0,         '?',    GUI_MOD_NONE,  Z_ANY,  KA_BIT (GUI_KA_HELP),      "F1 / ?",     "显示本键位表" },
  { 0,         'y',    GUI_MOD_NONE,  Z_DLG,  KA_BIT (GUI_KA_CONFIRM_YES), "Y",        "确认高危操作" },
  { 0,         'n',    GUI_MOD_NONE,  Z_DLG,  KA_BIT (GUI_KA_CONFIRM_NO), "N",         "取消高危操作" },
  { 0,         'q',    GUI_MOD_CTRL,  Z_ANY,  KA_BIT (GUI_KA_QUIT),      "Ctrl+Q",     "退出图形界面" },
};
CONST UINTN  GuiViewKeysListCount = sizeof (GuiViewKeysList) / sizeof (GuiViewKeysList[0]);

/* ---- 文本预览 / 编辑页：方向键四维 + 行内直跳 + 查找命中轮转 ---- */
/*  Scan,      Ch,     Mods,          Zones,  Action,                  KeyText,        DescZh */
CONST GUI_KEY_BINDING  GuiViewKeysEditor[] = {
  { SCAN_UP,   0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_MOVE_UP),    "方向键",     "移动光标（视口跟随）" },
  { SCAN_DOWN, 0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_MOVE_DOWN),  "方向键",     "移动光标（视口跟随）" },
  { SCAN_LEFT, 0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_MOVE_LEFT),  "方向键",     "移动光标（视口跟随）" },
  { SCAN_RIGHT,0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_MOVE_RIGHT), "方向键",     "移动光标（视口跟随）" },
  { SCAN_PGUP, 0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_PAGE_UP),    "PgUp/PgDn",  "整页滚动" },
  { SCAN_PGDN, 0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_PAGE_DOWN),  "PgUp/PgDn",  "整页滚动" },
  { SCAN_HOME, 0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_HOME),       "Home/End",   "文首 / 文末" },
  { SCAN_END,  0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_END),        "Home/End",   "文首 / 文末" },
  { 0,         0x0D,   GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_ACTIVATE),   "Enter",      "执行源文件（.efi/.nsh，走二次确认）" },
  { SCAN_ESC,  0,      GUI_MOD_NONE,  Z_PAGE, KA_BIT (GUI_KA_BACK),       "Esc",        "返回文件列表" },
  { 0,         0x09,   GUI_MOD_NONE,  Z_NAV,  KA_BIT (GUI_KA_FOCUS_NEXT), "Tab",        "切换焦点区" },
  { 0,         0x09,   GUI_MOD_SHIFT, Z_NAV,  KA_BIT (GUI_KA_FOCUS_PREV), "Shift+Tab",  "反向切换焦点区" },
  { 0,         '/',    GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_FILTER),     "/",          "查找文本" },
  { SCAN_F9,   0,      GUI_MOD_NONE,  Z_LIST, KA_BIT (GUI_KA_VIEW_NEXT),  "F9",         "下一个命中" },
  { SCAN_F9,   0,      GUI_MOD_CTRL,  Z_LIST, KA_BIT (GUI_KA_VIEW_PREV),  "Ctrl+F9",    "上一个命中" },
  { 0,         'u',    GUI_MOD_CTRL,  Z_LIST, KA_BIT (GUI_KA_TYPE_CLEAR), "Ctrl+U",     "清空输入（不退出查找态）" },
  { 0,         GUI_KEY_CLASS_DIGIT_CH,  GUI_MOD_NONE, Z_LIST, KA_BIT (GUI_KA_TYPE_NUMBER), "1-9 / 0", "跳转到第 N 行" },
  { 0,         GUI_KEY_CLASS_LETTER_CH, GUI_MOD_NONE, Z_LIST, KA_BIT (GUI_KA_TYPE_LETTER), "a-z",     "跳到下一行以此字母开头的行" },
  { SCAN_F1,   0,      GUI_MOD_NONE,  Z_ANY,  KA_BIT (GUI_KA_HELP),       "F1 / ?",     "显示本键位表" },
  { 0,         '?',    GUI_MOD_NONE,  Z_ANY,  KA_BIT (GUI_KA_HELP),       "F1 / ?",     "显示本键位表" },
  { 0,         'q',    GUI_MOD_CTRL,  Z_ANY,  KA_BIT (GUI_KA_QUIT),       "Ctrl+Q",     "退出图形界面" },
};
CONST UINTN  GuiViewKeysEditorCount = sizeof (GuiViewKeysEditor) / sizeof (GuiViewKeysEditor[0]);

EFI_STATUS GuiViewKeysForPage (UINT32 PageKind, CONST GUI_KEY_BINDING **Tbl, UINTN *Count) {
  if (Tbl == NULL || Count == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  *Tbl   = NULL;
  *Count = 0;
  switch (PageKind) {
    case GUI_VIEW_PAGE_MENU:
      *Tbl = GuiViewKeysMenu;  *Count = GuiViewKeysMenuCount;   return EFI_SUCCESS;
    case GUI_VIEW_PAGE_LIST:
      *Tbl = GuiViewKeysList;  *Count = GuiViewKeysListCount;   return EFI_SUCCESS;
    case GUI_VIEW_PAGE_EDITOR:
      *Tbl = GuiViewKeysEditor; *Count = GuiViewKeysEditorCount; return EFI_SUCCESS;
    default:
      return EFI_INVALID_PARAMETER;    /* 未知页面：宁可不发键表，也不要悄悄用菜单表 */
  }
}

/* 本条是否是"字符类（区间）"绑定 —— 见约定① */
STATIC BOOLEAN KeyIsCharClass (CONST GUI_KEY_BINDING *B) {
  return (BOOLEAN)(B->Scan == 0 &&
                   (B->Ch == GUI_KEY_CLASS_DIGIT_CH || B->Ch == GUI_KEY_CLASS_LETTER_CH));
}

/* 字符匹配：区间类按段，单键按大小写无关相等（约定③） */
STATIC BOOLEAN KeyChMatches (CONST GUI_KEY_BINDING *B, CHAR16 Ch) {
  if (Ch == 0) {
    return FALSE;
  }
  if (B->Scan == 0 && B->Ch == GUI_KEY_CLASS_DIGIT_CH) {
    return (BOOLEAN)(Ch >= (CHAR16)'0' && Ch <= (CHAR16)'9');
  }
  if (B->Scan == 0 && B->Ch == GUI_KEY_CLASS_LETTER_CH) {
    return (BOOLEAN)((Ch >= (CHAR16)'a' && Ch <= (CHAR16)'z') ||
                     (Ch >= (CHAR16)'A' && Ch <= (CHAR16)'Z'));
  }
  return (BOOLEAN)(U16Lower (Ch) == U16Lower (B->Ch));
}

EFI_STATUS GuiViewKeyLookup (CONST GUI_KEY_BINDING *Tbl, UINTN Count, CONST GUI_KEY_IN *In,
                             UINT32 Zone, CONST GUI_KEY_BINDING **Out) {
  GUI_KEY_IN  N;
  UINTN       Pass, i;

  if (Tbl == NULL || In == NULL || Out == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  *Out = NULL;                            /* 未命中也先把出参写实，调用方不会读到脏值 */
  if (Count == 0) {
    return EFI_NOT_FOUND;
  }
  if (Zone >= GUI_FZ_COUNT) {
    return EFI_INVALID_PARAMETER;         /* 焦点区越界：表里的 Zones 无从判定 */
  }

  /* Esc 兜底（约定③）：部分 USB/串口路径没有 SCAN_ESC，只有 Unicode 0x1B */
  N = *In;
  if (N.Scan == 0 && N.Ch == 0x1B) {
    N.Scan = SCAN_ESC;
    N.Ch   = 0;
  }
  if (N.Scan == 0 && N.Ch == 0x7F) {
    N.Ch   = 0x08;                        /* DEL → BS：键盘矩阵/终端两条路径都见过 */
  }

  for (Pass = 0; Pass < 2; Pass++) {
    for (i = 0; i < Count; i++) {
      CONST GUI_KEY_BINDING  *B = &Tbl[i];
      BOOLEAN                IsClass;

      if (B->Action == 0) {
        continue;                         /* 空槽/表笔误：不参与匹配 */
      }
      if (B->Zones != 0 && (B->Zones & GUI_FZ_BIT (Zone)) == 0) {
        continue;                         /* Zones=0 = 所有区都生效 */
      }
      if (B->Mods != N.Mods) {
        continue;                         /* 修饰键必须精确相等 */
      }
      IsClass = KeyIsCharClass (B);
      if (Pass == 0 && IsClass) {
        continue;                         /* 第一趟：只认精确键位（约定②） */
      }
      if (Pass == 1 && !IsClass) {
        continue;                         /* 第二趟：字符类兜底 */
      }
      if (B->Scan != 0) {
        if (N.Scan != B->Scan) {          /* Scan 优先于 Ch：功能键带脏 UnicodeChar 也认 */
          continue;
        }
      } else if (B->Ch != 0) {
        if (N.Scan != 0 || !KeyChMatches (B, N.Ch)) {
          continue;
        }
      } else {
        continue;                         /* Scan/Ch 全 0：无效绑定 */
      }
      *Out = B;
      return EFI_SUCCESS;
    }
  }
  return EFI_NOT_FOUND;                   /* 调用方保持原状态（不改选中、不清缓冲） */
}

EFI_STATUS GuiViewKeyAudit (CONST GUI_KEY_BINDING *Tbl, UINTN Count, UINT32 *MissingMask) {
  UINT32  Covered = 0;
  UINTN   i;

  if (Tbl == NULL || MissingMask == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  *MissingMask = 0;
  for (i = 0; i < Count; i++) {
    UINT32  A = Tbl[i].Action;
    /* 表笔误（空 Action / 越界位 / NONE）直接报错：静默漏检等于没有审计 */
    if (A == 0 || (A & ~GUI_KA_VALID_MASK) != 0) {
      return EFI_INVALID_PARAMETER;
    }
    Covered |= A;
  }
  *MissingMask = (UINT32)(GUI_KA_REQUIRED_COMMON & ~Covered);
  return EFI_SUCCESS;
}

/* 键位条只显示页面级键：DIALOG 专属键（Y/N）属于对话框本身，不进底部条 */
STATIC BOOLEAN KeyShownInBar (CONST GUI_KEY_BINDING *B) {
  return (BOOLEAN)(B->Zones == 0 || (B->Zones & Z_LIST) != 0);
}

/* UTF-8 串相等（UTF-8 的相等就是字节序列相等，无需解码；禁 wcs* 的同一纪律） */
STATIC BOOLEAN Utf8Same (CONST CHAR8 *A, CONST CHAR8 *B) {
  UINTN  i;
  if (A == B) {
    return TRUE;
  }
  if (A == NULL || B == NULL) {
    return FALSE;
  }
  for (i = 0; A[i] != 0; i++) {
    if (A[i] != B[i]) {
      return FALSE;
    }
  }
  return (BOOLEAN)(B[i] == 0);
}

/* 成对绑定（↑/↓、PgUp/PgDn、Home/End、方向键）共用同一段文案：渲染时只出现一次 */
STATIC BOOLEAN KeyIsDup (CONST GUI_KEY_BINDING *Tbl, UINTN Index) {
  UINTN  i;
  for (i = 0; i < Index; i++) {
    if (Utf8Same (Tbl[i].KeyText, Tbl[Index].KeyText) &&
        Utf8Same (Tbl[i].DescZh,  Tbl[Index].DescZh)) {
      return TRUE;
    }
  }
  return FALSE;
}

/*
  UTF-8 键名/说明 → UCS-2 写进 Dst。CutParen=TRUE 时在第一个括号（半角/全角）处
  截断并去掉尾随空格：键位条只有 48px 一行，括号里是补充语；F1 帮助层保留全句。
  （中文一律走 SetZh/GuiViewUtf8ToU16，绝不用宿主逐字节强转的 U16()，见文件头。）
*/
STATIC VOID KeyZh (CHAR16 *Dst, UINTN Cap, CONST CHAR8 *Utf8, BOOLEAN CutParen) {
  CHAR16  Tmp[96];
  UINTN   i, n;

  if (Dst == NULL || Cap == 0) {
    return;
  }
  Dst[0] = 0;
  SetZh (Tmp, sizeof (Tmp) / sizeof (Tmp[0]), Utf8);
  n = U16Len (Tmp, sizeof (Tmp) / sizeof (Tmp[0]));
  if (CutParen) {
    for (i = 0; i < n; i++) {
      if (Tmp[i] == (CHAR16)'(' || Tmp[i] == (CHAR16)0xFF08) {
        n = i;
        break;
      }
    }
    while (n > 0 && Tmp[n - 1] == (CHAR16)' ') {
      n--;
    }
    Tmp[n] = 0;
  }
  U16Copy (Dst, Cap, Tmp);
}

EFI_STATUS GuiViewKeyBarBuild (CONST GUI_KEY_BINDING *Tbl, UINTN Count, CHAR16 *Out, UINTN Cap) {
  CHAR16  Key[GUI_VIEW_SMALL_CHARS], Desc[GUI_VIEW_SMALL_CHARS];
  BOOLEAN Written = FALSE, Trunc = FALSE;
  UINTN   i;

  if (Out == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  Out[0] = 0;
  if (Tbl == NULL) {
    return EFI_SUCCESS;                   /* 无表 = 空条：调用方自己决定保留还是清屏 */
  }
  for (i = 0; i < Count; i++) {
    UINTN  Have, Need, Kl, Dl;

    if (!KeyShownInBar (&Tbl[i]) || KeyIsDup (Tbl, i)) {
      continue;
    }
    KeyZh (Key, GUI_VIEW_SMALL_CHARS, Tbl[i].KeyText, FALSE);
    KeyZh (Desc, GUI_VIEW_SMALL_CHARS, Tbl[i].DescZh, TRUE);
    if (Key[0] == 0) {
      continue;                           /* 没键名的行不该占屏幕 */
    }
    Kl   = U16Len (Key, GUI_VIEW_SMALL_CHARS);
    Dl   = (Desc[0] != 0) ? U16Len (Desc, GUI_VIEW_SMALL_CHARS) + 1 : 0;
    Have = U16Len (Out, Cap);
    Need = Have + Kl + Dl + (Written ? 3 : 0) + 1;             /* +1 = NUL */
    if (Need > Cap) {
      Trunc = TRUE;
      break;                              /* 整条丢下屏，也不留"上一条 / 下"这种半句话 */
    }
    if (Written) {
      (VOID) GuiViewStrCat (Out, Cap, U16 ("   "));
    }
    (VOID) GuiViewStrCat (Out, Cap, Key);
    if (Desc[0] != 0) {
      (VOID) GuiViewStrCat (Out, Cap, U16 (" "));
      (VOID) GuiViewStrCat (Out, Cap, Desc);
    }
    Written = TRUE;
  }
  return Trunc ? EFI_BUFFER_TOO_SMALL : EFI_SUCCESS;
}

EFI_STATUS GuiViewKeyHelpBuild (CONST GUI_KEY_BINDING *Tbl, UINTN Count,
                                CHAR16 *Out, UINTN Cap, UINTN *Lines) {
  CHAR16  Key[GUI_VIEW_SMALL_CHARS], Desc[GUI_VIEW_SMALL_CHARS];
  BOOLEAN Trunc = FALSE;
  UINTN   i;

  if (Out == NULL || Cap == 0 || Lines == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  Out[0]   = 0;
  *Lines   = 0;
  if (Tbl == NULL) {
    return EFI_SUCCESS;
  }
  for (i = 0; i < Count; i++) {
    UINTN  Before;
    if (KeyIsDup (Tbl, i)) {
      continue;                           /* 帮助层保留 DIALOG 键（Y/N 正是它要教的） */
    }
    KeyZh (Key, GUI_VIEW_SMALL_CHARS, Tbl[i].KeyText, FALSE);
    KeyZh (Desc, GUI_VIEW_SMALL_CHARS, Tbl[i].DescZh, FALSE);
    if (Key[0] == 0) {
      continue;
    }
    Before = U16Len (Out, Cap);
    if (*Lines != 0 && EFI_ERROR (GuiViewStrCat (Out, Cap, U16 ("\n")))) {
      Trunc = TRUE;
      break;
    }
    if (EFI_ERROR (GuiViewStrCat (Out, Cap, Key)) ||
        EFI_ERROR (GuiViewStrCat (Out, Cap, U16 ("\t"))) ||
        EFI_ERROR (GuiViewStrCat (Out, Cap, Desc))) {
      Trunc = TRUE;
      break;                              /* 半行不算一行：行数只统计完整写入的条目 */
    }
    if (U16Len (Out, Cap) == Before) {
      Trunc = TRUE;
      break;
    }
    (*Lines)++;
  }
  return Trunc ? EFI_BUFFER_TOO_SMALL : EFI_SUCCESS;
}

/* ---------------- 焦点区状态 ---------------- */

EFI_STATUS GuiViewFocusInit (GUI_FOCUS_STATE *F, UINT32 Present) {
  UINTN  z;

  if (F == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  /* 丢弃非法位（含 DIALOG：模态区由 EnterModal 临时占用，不属于页面固有区），
     并强制保留主区 LIST —— 焦点必须有落脚处，否则 Tab 无处可去。 */
  Present = (Present & GUI_FZ_BASE_MASK) | Z_LIST;
  F->Present      = Present;
  F->Modal        = FALSE;
  F->PreModalZone = GUI_FZ_LIST;
  F->Current      = GUI_FZ_LIST;
  for (z = 0; z < GUI_FZ_COUNT; z++) {    /* 落在第一个存在的区（LIST 恒在，故通常是 LIST） */
    if ((Present & GUI_FZ_BIT (z)) != 0) {
      F->Current = (UINT32)z;
      break;
    }
  }
  return EFI_SUCCESS;
}

EFI_STATUS GuiViewFocusMove (GUI_FOCUS_STATE *F, INTN Dir) {
  UINT32  Present, z;
  UINTN   Step, i;

  if (F == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (Dir == 0) {
    return EFI_SUCCESS;
  }
  if (F->Modal) {
    return EFI_SUCCESS;                   /* 模态抢占：Tab 出不去（设计如此，不是缺陷） */
  }
  Present = F->Present & GUI_FZ_BASE_MASK;   /* 只在基础区之间循环 */
  if (Present == 0) {
    return EFI_NOT_FOUND;
  }
  Step = (Dir > 0) ? 1u : (GUI_FZ_COUNT - 1);/* 反向 = 前进 N-1 步：同一套环绕逻辑 */
  z    = F->Current;
  for (i = 0; i < GUI_FZ_COUNT; i++) {
    z = (z + Step) % GUI_FZ_COUNT;
    if ((Present & GUI_FZ_BIT (z)) != 0) {
      F->Current = z;
      return EFI_SUCCESS;
    }
  }
  return EFI_NOT_FOUND;                   /* 只有一个区：原地不动（调用方给一次提示音/闪烁） */
}

EFI_STATUS GuiViewFocusEnterModal (GUI_FOCUS_STATE *F) {
  if (F == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (F->Modal) {
    return EFI_SUCCESS;                   /* 重入幂等：绝不把原区覆盖成 DIALOG */
  }
  F->PreModalZone = ((F->Current < GUI_FZ_COUNT && F->Current != GUI_FZ_DIALOG)
                     ? F->Current : GUI_FZ_LIST);
  F->Current      = GUI_FZ_DIALOG;
  F->Modal        = TRUE;
  return EFI_SUCCESS;
}

EFI_STATUS GuiViewFocusExitModal (GUI_FOCUS_STATE *F) {
  if (F == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (!F->Modal) {
    return EFI_SUCCESS;                   /* 没进过模态：幂等，不改动状态 */
  }
  F->Modal = FALSE;
  if (F->PreModalZone < GUI_FZ_COUNT && F->PreModalZone != GUI_FZ_DIALOG &&
      (F->Present & GUI_FZ_BIT (F->PreModalZone)) != 0) {
    F->Current = F->PreModalZone;         /* 还原：模态框是从哪个区开的就还回哪个区 */
  } else {
    F->Current = GUI_FZ_LIST;             /* 原区已不存在（页面换了）：退回主区 */
  }
  F->PreModalZone = GUI_FZ_LIST;
  return EFI_SUCCESS;
}

BOOLEAN GuiViewFocusIsModal (CONST GUI_FOCUS_STATE *F) {
  return (BOOLEAN)((F != NULL) && (F->Modal != FALSE));
}

BOOLEAN GuiViewFocusHas (CONST GUI_FOCUS_STATE *F, UINT32 Zone) {
  if (F == NULL || Zone >= GUI_FZ_COUNT) {
    return FALSE;
  }
  if (Zone == GUI_FZ_DIALOG) {
    return (BOOLEAN)((F->Present & Z_DLG) != 0 || (F->Modal != FALSE));
  }
  return (BOOLEAN)((F->Present & GUI_FZ_BIT (Zone)) != 0);
}

/* ---------------- 打字直达（type-to-jump） ---------------- */

VOID GuiViewTypeAheadInit (GUI_TYPEAHEAD *T) {
  UINTN  i;
  if (T == NULL) {
    return;
  }
  for (i = 0; i <= GUI_TYPEAHEAD_MAX_CHARS; i++) {
    T->Buf[i] = 0;
  }
  T->Len       = 0;
  T->Numeric   = FALSE;
  T->CycleFrom = GUI_TYPEAHEAD_NONE;
  T->LastRow   = GUI_TYPEAHEAD_NONE;
  T->LastMs    = 0;
  T->Active    = FALSE;
}

/*
  清空本轮输入：Buf/Len/Numeric/Active/CycleFrom 归位，LastRow 保留（它是
  "上一次跳到了哪"，超时后 UI 还要靠它保持高亮，见契约注释）；LastMs 清零
  等价于"下一次 Expired 重新打点"。
*/
VOID GuiViewTypeAheadReset (GUI_TYPEAHEAD *T) {
  UINTN  i;
  if (T == NULL) {
    return;
  }
  for (i = 0; i <= GUI_TYPEAHEAD_MAX_CHARS; i++) {
    T->Buf[i] = 0;
  }
  T->Len       = 0;
  T->Numeric   = FALSE;
  T->CycleFrom = GUI_TYPEAHEAD_NONE;
  T->LastMs    = 0;
  T->Active    = FALSE;
}

BOOLEAN GuiViewTypeAheadExpired (GUI_TYPEAHEAD *T, UINT64 NowMs, UINT64 TimeoutMs) {
  if (T == NULL) {
    return TRUE;                          /* 没有状态 = 没有待处理的输入 */
  }
  if (!T->Active) {
    return FALSE;                         /* 本来就没内容，谈不上过期 */
  }
  if (T->Len == 0) {
    GuiViewTypeAheadReset (T);
    return TRUE;
  }
  if (T->LastMs == 0) {
    T->LastMs = NowMs;                    /* 打点：窗口起点（NowMs=0 时留待下一帧再打） */
    return FALSE;
  }
  /*
    刻意**不滑动窗口**：起点只记一次，静默满 TimeoutMs 就作废本轮输入。
    两种调用纪律都能工作（契约的 Feed 签名没有 NowMs，只能由本函数打点）：
      - 每帧轮询（LVGL 刷新回调）：超时点 = 打点 + TimeoutMs，行为精确；
      - 只在按键时调用：首个按键后的那一格可能被"续"一次（多算一次追加），
        下一次轮询即纠正 —— 宁可宽限一格，也绝不能反向变成"永不过期"，
        否则回显会一直挂在屏上、后续按键全被折进一个早已过期的前缀里。
  */
  if (NowMs < T->LastMs || (NowMs - T->LastMs) >= TimeoutMs) {
    GuiViewTypeAheadReset (T);            /* 时钟回拨同样作废：UEFI 启动瞬间常见 tick=0 */
    return TRUE;
  }
  return FALSE;
}

/* 本键是否是"字母模式"可接受的字符（字母/数字/-/_/.，与契约注释一致） */
STATIC BOOLEAN TaIsLetterChar (CHAR16 Ch) {
  return (BOOLEAN)((Ch >= (CHAR16)'a' && Ch <= (CHAR16)'z') ||
                   (Ch >= (CHAR16)'A' && Ch <= (CHAR16)'Z') ||
                   (Ch >= (CHAR16)'0' && Ch <= (CHAR16)'9') ||
                   (Ch == (CHAR16)'-') || (Ch == (CHAR16)'_') || (Ch == (CHAR16)'.'));
}

STATIC BOOLEAN TaIsDigit (CHAR16 Ch) {
  return (BOOLEAN)(Ch >= (CHAR16)'0' && Ch <= (CHAR16)'9');
}

STATIC BOOLEAN TaIsAlpha (CHAR16 Ch) {
  return (BOOLEAN)((Ch >= (CHAR16)'a' && Ch <= (CHAR16)'z') ||
                   (Ch >= (CHAR16)'A' && Ch <= (CHAR16)'Z'));
}

STATIC BOOLEAN TaIsBackspace (CONST GUI_KEY_IN *In) {
  return (BOOLEAN)(In->Scan == 0 && (In->Ch == 0x08 || In->Ch == 0x7F) &&
                   (In->Mods & (GUI_MOD_CTRL | GUI_MOD_ALT)) == 0);
}

/* 追加一个字符（缓冲满时静默丢弃，但仍算"已吸收"） */
STATIC VOID TaAppend (GUI_TYPEAHEAD *T, CHAR16 Ch) {
  if (T->Len < GUI_TYPEAHEAD_MAX_CHARS) {
    T->Buf[T->Len]     = Ch;
    T->Buf[T->Len + 1] = 0;
    T->Len++;
  }
  T->Active = TRUE;
}

/*
  喂一个键。时间戳不在本函数参数里（契约签名没有 NowMs）：打点由
  GuiViewTypeAheadExpired 完成，调用纪律是"先 Expired 再 Feed"，因此
  TimeoutMs 在此不参与判定，保留是为了和 Expired 的调用点成对出现。
*/
EFI_STATUS GuiViewTypeAheadFeed (GUI_TYPEAHEAD *T, CONST GUI_KEY_IN *In,
                                 UINT64 TimeoutMs, BOOLEAN *Consumed) {
  CHAR16  Ch;
  BOOLEAN IsDigit, IsAlpha;

  if (T == NULL || In == NULL || Consumed == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  *Consumed = FALSE;
  (VOID) TimeoutMs;                       /* 见上方注释：判定在 Expired 侧，此处不拿时钟 */

  if (In->Scan != 0) {
    return EFI_SUCCESS;                   /* 方向键/功能键属于页面键位，不进缓冲 */
  }
  if ((In->Mods & (GUI_MOD_CTRL | GUI_MOD_ALT)) != 0) {
    return EFI_SUCCESS;                   /* Ctrl+Q 这类组合键永远优先于打字 */
  }
  Ch      = In->Ch;
  IsDigit = TaIsDigit (Ch);
  IsAlpha = TaIsAlpha (Ch);

  if (TaIsBackspace (In)) {
    if (T->Len == 0) {
      return EFI_SUCCESS;                 /* 缓冲空：退格落回页面语义（TYPE_BACKSPACE） */
    }
    T->Len--;
    T->Buf[T->Len] = 0;
    if (T->Len == 0) {
      T->Active    = FALSE;
      T->Numeric   = FALSE;
      T->CycleFrom = GUI_TYPEAHEAD_NONE;
      T->LastMs    = 0;
    }
    *Consumed = TRUE;
    return EFI_SUCCESS;
  }

  if (!IsDigit && !IsAlpha) {
    if (T->Numeric && TaIsLetterChar (Ch)) {
      IsAlpha = TRUE;                     /* 数字模式里打 '-'/'.'/'_'：改主意了，转字母模式 */
    } else {
      return EFI_SUCCESS;                 /* 其余（含空格/全角）不算打字，交回页面 */
    }
  }

  if (!T->Active || T->Len == 0) {        /* 本轮首字符决定模式 */
    T->Numeric   = IsDigit;
    T->CycleFrom = GUI_TYPEAHEAD_NONE;
    TaAppend (T, Ch);
    *Consumed  = TRUE;
    return EFI_SUCCESS;
  }

  if (T->Numeric) {
    if (IsDigit) {
      TaAppend (T, Ch);                   /* 多位序号：越精确越靠后 */
    } else {
      GuiViewTypeAheadReset (T);          /* 按字母 = 结束本轮并转入字母模式 */
      T->Numeric = FALSE;
      TaAppend (T, Ch);
    }
    *Consumed = TRUE;
    return EFI_SUCCESS;
  }

  /* 字母模式 */
  if (!IsDigit && !TaIsLetterChar (Ch)) {
    return EFI_SUCCESS;
  }
  if (IsAlpha && T->Len > 0 && U16Lower (Ch) == U16Lower (T->Buf[T->Len - 1])) {
    *Consumed = TRUE;                     /* 同字符连打 = 轮转，不延长前缀（见 Locate） */
    return EFI_SUCCESS;
  }
  TaAppend (T, Ch);
  *Consumed = TRUE;
  return EFI_SUCCESS;
}

/* 前缀命中判定：剥掉行号前缀后按大小写无关比较（"12. EFI" 按 "EFI" 比） */
STATIC BOOLEAN TaPrefixHit (CONST CHAR16 *CONST *Labels, UINTN Index,
                            CONST CHAR16 *Prefix, UINTN PrefixLen) {
  CONST CHAR16  *L;
  UINTN         k;

  L = GuiViewLabelSkipNumber (Labels[Index]);
  if (L == NULL) {
    return FALSE;                         /* NULL 标签视为空行，永不命中 */
  }
  for (k = 0; k < PrefixLen; k++) {
    if (L[k] == 0 || U16Lower (L[k]) != U16Lower (Prefix[k])) {
      return FALSE;
    }
  }
  return TRUE;
}

EFI_STATUS GuiViewTypeAheadLocate (CONST GUI_TYPEAHEAD *T, CONST CHAR16 *CONST *Labels,
                                   UINTN Count, CONST BOOLEAN *Enabled, UINTN From,
                                   UINTN *Row, UINTN *Hits) {
  UINTN   i, k, Ord, Target, Seen = 0;
  BOOLEAN Found;

  if (Labels == NULL || Row == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (Hits != NULL) {
    *Hits = 0;
  }
  if (T == NULL || !T->Active || T->Len == 0 || Count == 0) {
    return EFI_NOT_FOUND;                 /* *Row 刻意不写：调用方保持原选中 */
  }

  if (T->Numeric) {
    Ord = 0;
    for (i = 0; i < T->Len; i++) {
      if (!TaIsDigit (T->Buf[i])) {
        return EFI_NOT_FOUND;
      }
      Ord = Ord * 10 + (UINTN)(T->Buf[i] - (CHAR16)'0');
    }
    if (T->Len == 1 && T->Buf[0] == (CHAR16)'0') {
      Ord = 10;                           /* 单按 '0' = 第 10 项（与 TUI ListHandleKey 一致） */
    }
    if (Ord == 0) {
      return EFI_NOT_FOUND;               /* "00"/"000" 不是合法序号 */
    }
    Target = Ord - 1;                     /* 序号是 1-based */
    if (Target >= Count) {
      Target = Count - 1;                 /* 越界钳到末行，而不是什么也不做 */
    }
    if (Enabled != NULL && !Enabled[Target]) {
      Found = FALSE;
      for (k = 1; k < Count; k++) {       /* 目标灰显：向后环绕找第一个可用行 */
        i = (Target + k) % Count;
        if (Enabled[i]) {
          Target = i;
          Found  = TRUE;
          break;
        }
      }
      if (!Found) {
        return EFI_NOT_FOUND;             /* 全灰显：什么都不动 */
      }
    }
    *Row = Target;
    if (Hits != NULL) {
      *Hits = 1;                          /* 一个序号只有一个落点 */
    }
    return EFI_SUCCESS;
  }

  /* 字母模式：先数命中总数（Hits），再按 From 之后优先、环绕取落点 */
  for (i = 0; i < Count; i++) {
    if (Enabled != NULL && !Enabled[i]) {
      continue;
    }
    if (TaPrefixHit (Labels, i, T->Buf, T->Len)) {
      Seen++;
    }
  }
  if (Hits != NULL) {
    *Hits = Seen;
  }
  if (Seen == 0) {
    return EFI_NOT_FOUND;
  }
  for (k = 1; k <= Count; k++) {          /* From 无效 = 从首行起；有效 = 严格取 From 之后并环绕 */
    i = (From < Count) ? ((From + k) % Count) : (k - 1);
    if (Enabled != NULL && !Enabled[i]) {
      continue;
    }
    if (TaPrefixHit (Labels, i, T->Buf, T->Len)) {
      *Row = i;
      return EFI_SUCCESS;
    }
  }
  return EFI_NOT_FOUND;                   /* 到不了这里（Seen>0 保证有落点），留作兜底 */
}

EFI_STATUS GuiViewTypeAheadEcho (CONST GUI_TYPEAHEAD *T, CHAR16 *Out, UINTN Cap) {
  UINTN  n, i;

  if (Out == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  Out[0] = 0;
  if (T == NULL || T->Len == 0) {
    return EFI_SUCCESS;                   /* 空缓冲 = 空串，不是错误 */
  }
  n = T->Len;
  if (n > GUI_TYPEAHEAD_MAX_CHARS) {
    n = GUI_TYPEAHEAD_MAX_CHARS;          /* 结构被外部改坏时也不越界读 */
  }
  for (i = 0; i < n && i + 1 < Cap; i++) {
    Out[i] = T->Buf[i];
  }
  Out[i] = 0;
  return (i < n) ? EFI_BUFFER_TOO_SMALL : EFI_SUCCESS;
}

/* 十进制位数（≥1）：与 TuiWidgetLib/TuiWidget.c 的 DecDigits 同族 */
STATIC UINTN U16DecDigits (UINTN N) {
  UINTN  D = 1;
  while (N >= 10) {
    D++;
    N /= 10;
  }
  return D;
}

/*
  行号前缀："12. "，宽度按 Total 的位数右对齐补空格（ListDraw 里的 Pref 同款）。
  序号前缀是"数字直跳"能被用户发现的前提 —— 没有序号，数字键就是隐藏功能。
*/
EFI_STATUS GuiViewRowNumber (UINTN Row, UINTN Total, CHAR16 *Out, UINTN Cap) {
  CHAR16  Pref[24];                        /* UINTN 十进制 ≤ 20 位 + ". " */
  UINTN   Num, Digits, Pos, Need, i;

  if (Out == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  Out[0] = 0;
  Num    = Row + 1;
  if (Num == 0) {
    return EFI_INVALID_PARAMETER;          /* Row=~0：没有第 0 项也没有第 ~0 项 */
  }
  Digits = U16DecDigits (Total > 0 ? Total : 1);
  if (U16DecDigits (Num) > Digits) {
    Digits = U16DecDigits (Num);           /* 越界的行号也不许自截断（否则出现 "99. "→"9. "） */
  }
  Need = Digits + 2;                       /* 数字 + '.' + ' ' */
  if (Need > sizeof (Pref) / sizeof (Pref[0])) {
    return EFI_INVALID_PARAMETER;
  }
  Pos = Digits;
  do {
    Pref[--Pos] = (CHAR16)('0' + (Num % 10));
    Num /= 10;
  } while (Num > 0 && Pos > 0);
  while (Pos > 0) {
    Pref[--Pos] = (CHAR16)' ';
  }
  Pref[Digits]     = (CHAR16)'.';
  Pref[Digits + 1] = (CHAR16)' ';
  for (i = 0; i < Need && i + 1 < Cap; i++) {
    Out[i] = Pref[i];
  }
  Out[i] = 0;
  return (Need <= Cap - 1) ? EFI_SUCCESS : EFI_BUFFER_TOO_SMALL;
}

CONST CHAR16 *GuiViewLabelSkipNumber (CONST CHAR16 *Label) {
  UINTN         i = 0, Digits = 0;
  CONST CHAR16 *Start;

  if (Label == NULL) {
    return NULL;
  }
  while (Label[i] == (CHAR16)' ' || Label[i] == (CHAR16)'\t') {
    i++;                                  /* 行首留白是排版，不是标签内容 */
  }
  Start = Label + i;
  while (Label[i] >= (CHAR16)'0' && Label[i] <= (CHAR16)'9') {
    i++;
    Digits++;
  }
  if (Digits == 0 || Label[i] != (CHAR16)'.') {
    return Start;                           /* "3D.pdf"：数字后不是点 → 不是序号，原样保留 */
  }
  i++;
  while (Label[i] == (CHAR16)' ' || Label[i] == (CHAR16)'\t') {
    i++;
  }
  return Label + i;
}

/* =======================================================================
   菜单视图
   ======================================================================= */

/* 中文文案常量（UTF-8；见文件头纪律说明） */
STATIC CONST CHAR8 *const kZhTitle        = "EasyEFI 启动菜单";
/* 底部键位条不再手写：见 GuiViewMenuBuild 里的 GuiViewKeyBarBuild(GuiViewKeysMenu, ...)，
   屏幕条 / F1 帮助 / docs 键位表与键位表同源（S22 R6 键盘优先裁定）。 */
STATIC CONST CHAR8 *const kZhSubP3        = "菜单来自资料区 launcher.json";
STATIC CONST CHAR8 *const kZhSubDefault   = "未找到配置，使用内置菜单";
STATIC CONST CHAR8 *const kZhFileManager  = "文件管理器";
STATIC CONST CHAR8 *const kZhFileManagerS = "浏览各分区文件，可执行 EFI 与脚本";
STATIC CONST CHAR8 *const kZhEditor       = "文本编辑器";
STATIC CONST CHAR8 *const kZhEditorS      = "修改 launcher.json 与 .nsh 脚本（UTF-8 字节安全）";
STATIC CONST CHAR8 *const kZhBootMenu     = "固件启动项";
STATIC CONST CHAR8 *const kZhBootMenuS    = "读取 NVRAM 的 Boot#### 列表（BitLocker 机器请备好恢复密钥）";
STATIC CONST CHAR8 *const kZhBootMenuOff  = "无法读取固件启动项，此条目暂不可用";
STATIC CONST CHAR8 *const kZhShell        = "返回 Shell";
STATIC CONST CHAR8 *const kZhShellS       = "退出菜单，回到 UEFI Shell 提示符";
STATIC CONST CHAR8 *const kZhReset        = "重启电脑";
STATIC CONST CHAR8 *const kZhResetS       = "冷重启，会中断正在进行的写入";
STATIC CONST CHAR8 *const kZhDiscovery    = "外部介质系统";
STATIC CONST CHAR8 *const kZhDiscoveryS   = "在其它磁盘上查找可引导的 EFI 系统";
STATIC CONST CHAR8 *const kZhAppMissing   = "启动盘上未找到该程序文件";
STATIC CONST CHAR8 *const kZhActExecEfi   = "启动 EFI 程序";
STATIC CONST CHAR8 *const kZhActExecNsh   = "运行 Shell 脚本";
STATIC CONST CHAR8 *const kZhActShell     = "返回 Shell";
STATIC CONST CHAR8 *const kZhActBootMenu  = "固件启动项子菜单";
STATIC CONST CHAR8 *const kZhActBootNum   = "启动指定固件项";
STATIC CONST CHAR8 *const kZhActReset     = "重启电脑";
STATIC CONST CHAR8 *const kZhArchMismatch = "架构不适用（本机不是 ";
STATIC CONST CHAR8 *const kZhArchClose    = "）";
STATIC CONST CHAR8 *const kZhDangerSuffix = " | 高危操作，将二次确认";

/*
  S22 收尾缺陷①：文案分隔符原来是 " · "（U+00B7 中点）。
  它在两条构建路径上都不安全：
    - 编码：宿主 U16() 是逐字节强转（EfiAsciiToU16），U+00B7 的 UTF-8 两字节会
      变成两个乱码码点，而 UEFI 侧 L" · " 是一个码点 —— 宿主单测锁住的字符串
      与实机输出的字符串不是同一个东西（GuiViewStatusBuild 里的原注释正是为此而写）；
    - 宽度：U+00B7 既不在 lv_font_montserrat_16 的 ASCII 字集内，也不保证在
      LV_FONT_SIMSUN_16_CJK 的 1118 汉字子集内 —— LVGL 遇到缺字形是"占位/省略"，
      于是实机行宽与核心算出的文本长度分叉，状态栏与副标题的截断点两边不一致。
  改成纯 ASCII " | "：两侧逐码点一致，且 '|' 在两档字体里都有字形。
  注意仍走 CatZh 而不是 U16()：常量表本身是 UTF-8 源，走同一条解码路径最省心。
*/
STATIC CONST CHAR8 *const kSep = " | ";

/* ASCII 路径追加到副标题（超长时保留尾部更有辨识度：截头 + ".."） */
STATIC VOID CatPathShown (CHAR16 *Dst, UINTN Cap, CONST CHAR8 *AsciiPath) {
  CHAR16 Tmp[GUI_VIEW_SUB_CHARS];
  UINTN  Len = 0, Keep, i;
  while (AsciiPath[Len] != 0 && Len < sizeof (Tmp) / sizeof (Tmp[0]) - 1) {
    Len++;
  }
  if (EfiStrLen (Dst) + Len + 1 >= Cap) {
    /* 放不下：保留尾部 2/3，前面补 ".."（用户靠尾巴认文件，不靠 EFI/ 前缀） */
    Keep = (Len * 2) / 3;
    if (Keep > (sizeof (Tmp) / sizeof (Tmp[0])) - 4) {
      Keep = (sizeof (Tmp) / sizeof (Tmp[0])) - 4;
    }
    Tmp[0] = '.';
    Tmp[1] = '.';
    for (i = 0; i < Keep; i++) {
      Tmp[2 + i] = (CHAR16)(UINT8)AsciiPath[Len - Keep + i];
    }
    Tmp[2 + Keep] = 0;
    U16Cat (Dst, Cap, Tmp);
    return;
  }
  GuiViewAsciiToU16 (AsciiPath, Tmp, sizeof (Tmp) / sizeof (Tmp[0]));
  U16Cat (Dst, Cap, Tmp);
}

/*
  JSON 工作条目 → 菜单行。
  为什么可用性判定放在视图层：arch 过滤是 schema 之后的第一条业务规则
  （design §5.4：不匹配当前架构"灰显保留展示"），放 glue 会被三个应用各写一遍。
*/
STATIC VOID FillWorkRow (GUI_MENU_ROW *R, CONST CONFIG_ITEM *Item, UINTN Index, UINT8 ArchBit) {
  UINTN  CapN = sizeof (R->Name) / sizeof (R->Name[0]);
  UINTN  CapS = sizeof (R->Sub) / sizeof (R->Sub[0]);
  UINTN  CapM = sizeof (R->Marker) / sizeof (R->Marker[0]);
  CONST  CHAR8 *Act;
  BOOLEAN IsNsh = FALSE, IsBootMenu = FALSE;
  UINTN   i, n;

  R->Kind     = GUI_ROW_WORK;
  R->RefIndex = Index;
  R->Danger   = (BOOLEAN)(Item->Danger || Item->Confirm);
  SetZh (R->Sub, CapS, "");
  GuiViewAsciiToU16 (Item->Name, R->Name, CapN);

  /* 后缀/路径文法判定在 CHAR8 上做（Item->Path 已被 schema 保证 ASCII） */
  for (n = 0; Item->Path[n] != 0; n++) ; /* EfiStrLen 吃 CHAR16；Path 是 CHAR8 */
  if (n >= 4) {
    CHAR8 L[5];
    for (i = 0; i < 4; i++) {
      CHAR8 c = Item->Path[n - 4 + i];
      L[i] = (CHAR8)((c >= 'A' && c <= 'Z') ? c + 32 : c);
    }
    L[4]   = 0;
    IsNsh  = (BOOLEAN)(L[0] == '.' && L[1] == 'n' && L[2] == 's' && L[3] == 'h');
  }
  {
    CONST CHAR8 *P = Item->Path;
    IsBootMenu = (BOOLEAN)(Item->Action == ACTION_BOOT &&
                           P[0] == 'b' && P[1] == 'o' && P[2] == 'o' && P[3] == 't' &&
                           P[4] == ':' && P[5] == 'm' && P[6] == 'e' && P[7] == 'n' &&
                           P[8] == 'u' && P[9] == 0);
  }

  switch (Item->Action) {
    case ACTION_SHELL: Act = kZhActShell;    break;
    case ACTION_BOOT:  Act = IsBootMenu ? kZhActBootMenu : kZhActBootNum; break;
    case ACTION_RESET: Act = kZhActReset;    break;
    case ACTION_EXEC:
    default:           Act = IsNsh ? kZhActExecNsh : kZhActExecEfi; break;
  }

  R->Enabled = (BOOLEAN)(Item->ArchMask != 0 && (Item->ArchMask & ArchBit) != 0);
  R->Sub[0]  = 0;
  if (!R->Enabled) {
    CatZh (R->Sub, CapS, kZhArchMismatch);
    CatZh (R->Sub, CapS, ArchBit == ARCH_AARCH64_BIT ? "AA64" : "x64");
    CatZh (R->Sub, CapS, kZhArchClose);
  } else {
    CatZh (R->Sub, CapS, Act);
    CatZh (R->Sub, CapS, kSep);
    CatPathShown (R->Sub, CapS, Item->Path);
    if (R->Danger) {
      CatZh (R->Sub, CapS, kZhDangerSuffix);
    }
  }
  GuiViewMarkerText (R->Enabled, R->Danger, R->Marker, CapM);
}

/* 内置系统条目行（名称中文；可用性来自 glue 的探测结果） */
STATIC VOID FillSysRow (GUI_MENU_ROW *R, UINT32 Kind, BOOLEAN Enabled, BOOLEAN Danger,
                        CONST CHAR8 *NameUtf8, CONST CHAR8 *SubOkUtf8, CONST CHAR8 *SubOffUtf8) {
  R->Kind     = Kind;
  R->RefIndex = 0;
  R->Enabled  = Enabled;
  R->Danger   = Danger;
  SetZh (R->Name, sizeof (R->Name) / sizeof (R->Name[0]), NameUtf8);
  SetZh (R->Sub,  sizeof (R->Sub) / sizeof (R->Sub[0]), Enabled ? SubOkUtf8 : SubOffUtf8);
  GuiViewMarkerText (Enabled, Danger, R->Marker, sizeof (R->Marker) / sizeof (R->Marker[0]));
}

EFI_STATUS GuiViewMenuBuild (GUI_MENU_VIEW **Out, CONST GUI_MENU_SOURCE *Src,
                             CONST GUI_RECT *Vp, UINTN FontPx) {
  GUI_MENU_VIEW *V;
  UINTN          WorkCount, SysCount, Total, k, i;
  CONST CONFIG  *Cfg;

  if (Out == NULL || Src == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  *Out      = NULL;
  Cfg       = Src->Cfg;
  WorkCount = (Cfg != NULL) ? Cfg->Count : 0;
  SysCount  = (Cfg != NULL) ? 5 : 6;      /* 内置默认菜单多一条"外部介质系统" */
  Total     = WorkCount + SysCount;

  V = (GUI_MENU_VIEW *)MemAlloc (sizeof (*V));
  if (V == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  V->Rows = (GUI_MENU_ROW *)MemAlloc (sizeof (GUI_MENU_ROW) * (Total + 1));
  if (V->Rows == NULL) {
    MemFree (V);
    return EFI_OUT_OF_RESOURCES;
  }
  V->RowCount = Total;

  for (i = 0; i < WorkCount; i++) {
    FillWorkRow (&V->Rows[i], &Cfg->Items[i], i, Src->ArchBit);
  }

  k = WorkCount;
  if (Cfg == NULL) {
    FillSysRow (&V->Rows[k], GUI_ROW_DISCOVERY, TRUE, FALSE, kZhDiscovery, kZhDiscoveryS, kZhDiscoveryS);
    k++;
  }
  FillSysRow (&V->Rows[k], GUI_ROW_FILE_MANAGER, Src->FileManagerAvailable, FALSE,
              kZhFileManager, kZhFileManagerS, kZhAppMissing);
  k++;
  FillSysRow (&V->Rows[k], GUI_ROW_EDITOR, Src->EditorAvailable, FALSE,
              kZhEditor, kZhEditorS, kZhAppMissing);
  k++;
  FillSysRow (&V->Rows[k], GUI_ROW_BOOT_MENU, Src->BootMenuAvailable, FALSE,
              kZhBootMenu, kZhBootMenuS, kZhBootMenuOff);
  k++;
  FillSysRow (&V->Rows[k], GUI_ROW_SHELL, TRUE, FALSE, kZhShell, kZhShellS, kZhShellS);
  k++;
  /* 重启隐含二次确认（design §5.5 颜色语义：红=危险） */
  FillSysRow (&V->Rows[k], GUI_ROW_RESET, TRUE, TRUE, kZhReset, kZhResetS, kZhResetS);
  k++;

  /* 标题 / 副标题 / 键位条 */
  if (Src->OverrideTitle != NULL) {
    U16Copy (V->Title, GUI_VIEW_NAME_CHARS, Src->OverrideTitle);
  } else {
    SetZh (V->Title, GUI_VIEW_NAME_CHARS, kZhTitle);
    if (Cfg != NULL && Cfg->Version[0] != 0) {
      CHAR16 Ver[GUI_VIEW_SMALL_CHARS];
      CatZh (V->Title, GUI_VIEW_NAME_CHARS, " | v");
      SetZh (Ver, GUI_VIEW_SMALL_CHARS, "");
      GuiViewAsciiToU16 (Cfg->Version, Ver, GUI_VIEW_SMALL_CHARS);
      U16Cat (V->Title, GUI_VIEW_NAME_CHARS, Ver);
    }
  }
  V->Subtitle[0] = 0;
  if (Src->OverrideSubtitle != NULL) {
    U16Copy (V->Subtitle, GUI_VIEW_SUB_CHARS, Src->OverrideSubtitle);
  } else if (Cfg == NULL) {
    SetZh (V->Subtitle, GUI_VIEW_SUB_CHARS, kZhSubDefault);
  } else {
    SetZh (V->Subtitle, GUI_VIEW_SUB_CHARS, Src->HasP3 ? kZhSubP3 : kZhSubDefault);
  }
  /* 键位条与 GuiViewKeysMenu 同源（S22 R6）：屏幕上写的键 = 表里生效的键。
     缓冲区不够时 GuiViewKeyBarBuild 仍返回可用内容 + EFI_BUFFER_TOO_SMALL，
     这里刻意忽略返回码 —— 键位条是提示，不是数据，截断比整条消失好。 */
  (VOID) GuiViewKeyBarBuild (GuiViewKeysMenu, GuiViewKeysMenuCount,
                             V->KeyBar, GUI_VIEW_STATUS_CHARS);

  /* 默认选中第一个可用行：灰显行不该是回车目标（易用性优先） */
  V->Selected = 0;
  for (i = 0; i < Total; i++) {
    if (V->Rows[i].Enabled) {
      V->Selected = i;
      break;
    }
  }
  GuiViewListInit (&V->List, Vp, FontPx, Total);
  GuiViewScrollTo (&V->List, V->Selected);

  *Out = V;
  return EFI_SUCCESS;
}

VOID GuiViewMenuFree (GUI_MENU_VIEW *V) {
  if (V == NULL) {
    return;
  }
  if (V->Rows != NULL) {
    MemFree (V->Rows);
  }
  MemFree (V);
}

EFI_STATUS GuiViewMenuHitTest (CONST GUI_MENU_VIEW *V, INT32 X, INT32 Y, UINTN *Row) {
  if (V == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  return GuiViewHitTestList (&V->List, X, Y, Row);
}

EFI_STATUS GuiViewMenuSelect (GUI_MENU_VIEW *V, UINTN Row) {
  if (V == NULL || V->Rows == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (Row >= V->RowCount) {
    return EFI_NOT_FOUND;
  }
  if (!V->Rows[Row].Enabled) {
    return EFI_ACCESS_DENIED;           /* 高亮不挪到灰显行（点错也不改变当前目标） */
  }
  V->Selected = Row;
  GuiViewScrollTo (&V->List, Row);
  return EFI_SUCCESS;
}

EFI_STATUS GuiViewMenuMove (GUI_MENU_VIEW *V, INTN Step, BOOLEAN SkipDisabled) {
  UINTN Total, Steps, i, Next;
  INTN  Dir;
  BOOLEAN Moved = FALSE;
  if (V == NULL || V->Rows == NULL || V->RowCount == 0) {
    return EFI_INVALID_PARAMETER;
  }
  Total = V->RowCount;
  if (Step == 0) {
    return EFI_SUCCESS;
  }
  Dir   = (Step > 0) ? 1 : -1;
  Steps = (UINTN)((Step > 0) ? Step : -Step);
  Next  = V->Selected;
  for (i = 0; i < Steps; i++) {
    UINTN Tries = 0;
    BOOLEAN Landed = FALSE;
    do {
      Next = (Next + (UINTN)Dir + Total) % Total;   /* 环绕：末行 ↓ 回首行 */
      Tries++;
      if (!SkipDisabled || V->Rows[Next].Enabled) {
        Landed = TRUE;
        break;
      }
    } while (Tries < Total);
    if (!Landed) {
      break;                                        /* 整圈都灰显：原地不动 */
    }
    V->Selected = Next;
    Moved       = TRUE;
  }
  if (Moved) {
    GuiViewScrollTo (&V->List, V->Selected);
    return EFI_SUCCESS;
  }
  return EFI_NOT_FOUND;
}

EFI_STATUS GuiViewMenuDetailText (CONST GUI_MENU_VIEW *V, CHAR16 *Out, UINTN Cap) {
  if (V == NULL || Out == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  Out[0] = 0;
  if (V->RowCount == 0 || V->Selected >= V->RowCount) {
    U16Cat (Out, Cap, V->Subtitle);
    return (V->RowCount == 0) ? EFI_SUCCESS : EFI_NOT_FOUND;
  }
  U16Cat (Out, Cap, V->Rows[V->Selected].Sub);
  return EFI_SUCCESS;
}

/* =======================================================================
   路径 / 大小 / 时间 纯助手
   ======================================================================= */

/*
  是否需要补前导 '/'（绝对路径语义）：
  输入里先出现分隔符或根本没有分隔符 → 需要；先出现 ':'（"fs0:EFI/x"）→ 视为已带
  卷锚点，交给 GuiViewPathSplitVolume 处理，不硬加斜杠。
*/
STATIC BOOLEAN PathNeedsLead (CONST CHAR16 *In) {
  UINTN i;
  for (i = 0; In[i] != 0; i++) {
    CHAR16 c = In[i];
    if (c == (CHAR16)':') {
      return FALSE;
    }
    if (c == (CHAR16)'/' || c == (CHAR16)'\\') {
      return TRUE;
    }
  }
  return TRUE;
}

EFI_STATUS GuiViewPathNormalize (CONST CHAR16 *In, CHAR16 *Out, UINTN Cap) {
  UINTN i, o;
  if (In == NULL || Out == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  if (Cap == 1) {
    Out[0] = 0;                                   /* 1 个单元只放得下终止符 */
    return EFI_SUCCESS;
  }
  o = 0;
  if (PathNeedsLead (In)) {
    Out[o++] = (CHAR16)'/';                       /* FM 与 RelPath 一律按绝对路径锚定 */
  }
  for (i = 0; In[i] != 0; i++) {
    CHAR16 c = (In[i] == (CHAR16)'\\') ? (CHAR16)'/' : In[i];
    if (c == (CHAR16)'/') {
      if (o == 0 || Out[o - 1] != (CHAR16)'/') {   /* 折叠重复斜杠（含尾部） */
        if (o + 1 < Cap) {
          Out[o++] = (CHAR16)'/';
        } else {
          break;
        }
      }
    } else if (o + 1 < Cap) {
      Out[o++] = c;
    } else {
      break;
    }
  }
  while (o > 1 && Out[o - 1] == (CHAR16)'/') {     /* 去尾斜杠（根 "/" 除外） */
    Out[--o] = 0;
  }
  Out[o] = 0;
  return EFI_SUCCESS;
}

UINTN GuiViewPathCrumbs (CONST CHAR16 *Path, CHAR16 (*Crumbs)[GUI_VIEW_CRUMB_CHARS], UINTN Max) {
  UINTN n = 0, i = 0, start;
  if (Crumbs == NULL || Path == NULL) {
    return 0;
  }
  while (Path[i] != 0) {
    while (Path[i] == (CHAR16)'/') {
      i++;
    }
    start = i;
    while (Path[i] != 0 && Path[i] != (CHAR16)'/') {
      i++;
    }
    if (i > start) {
      UINTN j, Len = i - start;
      if (n >= Max || Len >= GUI_VIEW_CRUMB_CHARS) {
        break;                                    /* 段数/段长越限：保留已填部分 */
      }
      for (j = 0; j < Len; j++) {
        Crumbs[n][j] = Path[start + j];
      }
      Crumbs[n][Len] = 0;
      n++;
    }
  }
  return n;
}

EFI_STATUS GuiViewBreadcrumb (CONST CHAR16 *Volume, CONST CHAR16 *Path, CHAR16 *Out, UINTN Cap) {
  CHAR16 Crumbs[GUI_VIEW_CRUMB_MAX][GUI_VIEW_CRUMB_CHARS];
  UINTN  n, i;
  if (Out == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  Out[0] = 0;
  if (Volume != NULL && Volume[0] != 0) {
    U16Cat (Out, Cap, Volume);
  }
  n = GuiViewPathCrumbs ((Path != NULL) ? Path : U16 ("/"), Crumbs, GUI_VIEW_CRUMB_MAX);
  for (i = 0; i < n; i++) {
    if (Out[0] != 0) {
      U16Cat (Out, Cap, U16 (" / "));
    }
    U16Cat (Out, Cap, Crumbs[i]);
  }
  if (Out[0] == 0) {
    U16Cat (Out, Cap, U16 ("/"));
  }
  return EFI_SUCCESS;
}

EFI_STATUS GuiViewPathParent (CONST CHAR16 *Path, CHAR16 *Out, UINTN Cap) {
  CHAR16 Norm[GUI_VIEW_PATH_CHARS];
  INTN   i;
  if (Path == NULL || Out == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  GuiViewPathNormalize (Path, Norm, GUI_VIEW_PATH_CHARS);
  i = (INTN)EfiStrLen (Norm) - 1;
  while (i > 0 && Norm[i] != (CHAR16)'/') {
    i--;
  }
  if (i <= 0) {
    U16Copy (Out, Cap, U16 ("/"));                /* "/EFI" → "/"（根不再往上） */
    return EFI_SUCCESS;
  }
  Norm[i] = 0;
  U16Copy (Out, Cap, Norm);
  return EFI_SUCCESS;
}

EFI_STATUS GuiViewPathJoin (CONST CHAR16 *Base, CONST CHAR16 *Name, CHAR16 *Out, UINTN Cap) {
  CHAR16 Norm[GUI_VIEW_PATH_CHARS];
  UINTN  L;
  CONST CHAR16 *Tail;
  if (Out == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  Out[0] = 0;
  GuiViewPathNormalize ((Base != NULL) ? Base : U16 ("/"), Norm, GUI_VIEW_PATH_CHARS);
  U16Cat (Out, Cap, Norm);
  if (Name != NULL && Name[0] != 0) {
    /*
      S22 收尾缺陷③：Name 自带前导分隔符时（"fs1:" + "/foo"、"/EFI" + "/Apps"）下面会
      补一次斜杠、再原样拼接，得到 "fs1://foo" / "/EFI//Apps"。宿主单测只喂干净的名字，
      所以线上才露：卷锚点 Base（Normalize 保留 "fsN:"，不加前导斜杠）拼出来的
      RelPath 里 "//" 会让 FsOps 的 SplitVolume/面包屑多出一个空段，实机表现为根目录
      下的文件打不开。这里先把 Name 的前导分隔符吃掉，剩下的语义与"子项名"一致；
      全是分隔符（"/"、"\\"）时等价于回到根，保留一个 '/'。
    */
    Tail = Name;
    while ((*Tail == (CHAR16)'/') || (*Tail == (CHAR16)'\\')) {
      Tail++;
    }
    if (*Tail != 0) {
      /* 根目录 "/" 已经带分隔符：再补一个会变成 "//x"，实机能显示但面包屑/比对会脏 */
      L = U16Len (Out, Cap);
      if (L == 0 || Out[L - 1] != (CHAR16)'/') {
        U16Cat (Out, Cap, U16 ("/"));
      }
      U16Cat (Out, Cap, Tail);
    } else if (Out[0] == 0) {
      U16Cat (Out, Cap, U16 ("/"));
    }
  }
  return EFI_SUCCESS;
}

EFI_STATUS GuiViewPathSplitVolume (CONST CHAR16 *FullPath, CHAR16 *Volume, UINTN VolCap,
                                   CHAR16 *Rel, UINTN RelCap) {
  CONST CHAR16 *Sep, *B;
  UINTN        i;
  if (FullPath == NULL || Volume == NULL || Rel == NULL || VolCap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  Volume[0] = 0;
  Sep = EfiStrChr (FullPath, (CHAR16)'/');
  B   = EfiStrChr (FullPath, (CHAR16)'\\');
  if (B != NULL && (Sep == NULL || B < Sep)) {
    Sep = B;
  }
  if (Sep != NULL) {
    UINTN Lim = (UINTN)(Sep - FullPath);
    for (i = 0; i < Lim && FullPath[i] != (CHAR16)':'; i++) { }
    if (i < Lim) {                                /* 斜杠之前有 ':' → "fsN:" 前缀 */
      UINTN j, n = i + 1;
      if (n >= VolCap) {
        n = VolCap - 1;
      }
      for (j = 0; j < n; j++) {
        Volume[j] = FullPath[j];
      }
      Volume[n] = 0;
      return GuiViewPathNormalize (FullPath + i + 1, Rel, RelCap);
    }
  }

  /*
    S22 收尾缺陷②：契约写的是"剥离卷前缀，Rel = 卷内绝对路径（带前导 '/'）"，
    但上面那条分支要求 ':' 之后必须已经出现分隔符。输入恰好是卷根（"fs1:"，
    刚进文件管理器停在该卷根目录、或宿主直接拿 FsOps 的 FsName 拼出来的串）时
    Sep == NULL，于是跳到最后一行把整串当成相对路径规范化：Volume 漏成空串、
    Rel = "fs1:"（没有前导 '/'）。宿主单测的三组用例都带斜杠，锁不住这一种。
    补一条"只有卷锚点"的识别：Volume = "fsN:"，Rel = "/"（该卷根目录）。
    Normalize 本身仍然不给 "fsN:xxx" 加前导斜杠（t22_8 明确锁了那条语义），
    锚定的责任在 SplitVolume，这里就是它该兑现契约的地方。
  */
  for (i = 0; FullPath[i] != 0 && FullPath[i] != (CHAR16)':'; i++) { }
  if ((i > 0) && (FullPath[i] == (CHAR16)':')) {
    UINTN j;
    UINTN n = i + 1;
    if (n >= VolCap) {
      n = VolCap - 1;
    }
    for (j = 0; j < n; j++) {
      Volume[j] = FullPath[j];
    }
    Volume[n] = 0;
    return GuiViewPathNormalize (U16 ("/"), Rel, RelCap);
  }

  return GuiViewPathNormalize (FullPath, Rel, RelCap);
}

VOID GuiViewFormatSize (UINT64 Bytes, CHAR16 *Out, UINTN Cap) {
  STATIC CONST CHAR8 *const Unit[] = { " B", " KiB", " MiB", " GiB", " TiB" };
  UINTN  u = 0;
  UINT64 Div = 1;
  if (Out == NULL || Cap == 0) {
    return;
  }
  Out[0] = 0;
  while (u < 4 && Bytes >= Div * 1024) {
    Div *= 1024;
    u++;
  }
  if (u == 0) {
    U16CatUint (Out, Cap, Bytes);
    CatZh (Out, Cap, Unit[0]);
    return;
  }
  U16CatUint (Out, Cap, Bytes / Div);
  U16CatChar (Out, Cap, '.');
  U16CatChar (Out, Cap, (CHAR16)('0' + (UINTN)(((Bytes % Div) * 10) / Div)));
  CatZh (Out, Cap, Unit[u]);
}

/* Unix 秒 → UTC 日历（Howard Hinnant civil_from_days，纯整数，无 libc/无 64 位除法） */
STATIC VOID EpochToUtc (UINT64 Sec, UINTN *Year, UINTN *Mon, UINTN *Day, UINTN *Hour, UINTN *Min) {
  UINT32 Days = (UINT32)(Sec / 86400);
  UINT32 Sod  = (UINT32)(Sec % 86400);
  INT64  z    = (INT64)Days + 719468;
  INT64  era  = (z >= 0) ? (z / 146097) : ((z - 146096) / 146097);
  INT64  doe  = z - era * 146097;                           /* [0, 146096] */
  INT64  yoe  = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;  /* [0, 399] */
  INT64  y    = yoe + era * 400;
  INT64  doy  = doe - (365 * yoe + yoe / 4 - yoe / 100);   /* [0, 365] */
  INT64  mp   = (5 * doy + 2) / 153;                       /* [0, 11] */
  INT64  d    = doy - (306 * mp + 5) / 10 + 1;             /* [1, 31] */
  INT64  m    = mp + ((mp < 10) ? 3 : -9);                 /* [1, 12] */
  y          += (m <= 2);
  *Year = (UINTN)y;
  *Mon  = (UINTN)m;
  *Day  = (UINTN)d;
  *Hour = (UINTN)(Sod / 3600);
  *Min  = (UINTN)((Sod % 3600) / 60);
}

VOID GuiViewFormatMtime (UINT64 UnixSec, CHAR16 *Out, UINTN Cap) {
  UINTN Y, Mo, D, H, Mi;
  if (Out == NULL || Cap == 0) {
    return;
  }
  Out[0] = 0;
  /* 0 = 后端拿不到时间戳（FsOps 契约语义）→ 与 1970-01-01 明确区分 */
  if (UnixSec == 0 || UnixSec > 4102444800ULL) {
    U16Cat (Out, Cap, U16 ("----------"));
    return;
  }
  EpochToUtc (UnixSec, &Y, &Mo, &D, &H, &Mi);
  U16CatUint (Out, Cap, Y);
  U16CatChar (Out, Cap, '-');
  U16CatPad2 (Out, Cap, Mo);
  U16CatChar (Out, Cap, '-');
  U16CatPad2 (Out, Cap, D);
  U16CatChar (Out, Cap, ' ');
  U16CatPad2 (Out, Cap, H);
  U16CatChar (Out, Cap, ':');
  U16CatPad2 (Out, Cap, Mi);
}

VOID GuiViewCapacityText (UINT64 Total, UINT64 Free, CHAR16 *Out, UINTN Cap) {
  CHAR16 F[GUI_VIEW_SMALL_CHARS], T[GUI_VIEW_SMALL_CHARS];
  if (Out == NULL || Cap == 0) {
    return;
  }
  Out[0] = 0;
  if (Total == 0) {
    CatZh (Out, Cap, "容量未知");
    return;
  }
  GuiViewFormatSize (Free, F, GUI_VIEW_SMALL_CHARS);
  GuiViewFormatSize (Total, T, GUI_VIEW_SMALL_CHARS);
  CatZh (Out, Cap, "剩余 ");
  U16Cat (Out, Cap, F);
  CatZh (Out, Cap, " / ");
  U16Cat (Out, Cap, T);
}

/* =======================================================================
   文件浏览器视图
   ======================================================================= */

STATIC VOID FmFillRow (GUI_FM_ROW *R, CONST FS_ENTRY *E, CONST CHAR16 *Dir) {
  UINTN CapP = sizeof (R->RelPath) / sizeof (R->RelPath[0]);
  UINTN CapS = sizeof (R->Sub) / sizeof (R->Sub[0]);
  CHAR16 Time[GUI_VIEW_SMALL_CHARS];
  R->IsDir = E->IsDir;
  R->Size  = E->IsDir ? 0 : E->Size;              /* 目录无大小语义：排序键取 0 */
  R->Mtime = E->Mtime;
  U16Copy (R->Name, sizeof (R->Name) / sizeof (R->Name[0]), E->Name);
  GuiViewPathJoin (Dir, E->Name, R->RelPath, CapP);
  R->Sub[0] = 0;
  if (E->IsDir) {
    CatZh (R->Sub, CapS, "目录");
  } else {
    GuiViewFormatSize (E->Size, R->Sub, CapS);
  }
  CatZh (R->Sub, CapS, kSep);
  /* FormatMtime 是 setter（GuiView.h:530 的 OUT 语义，进函数先 Out[0]=0），
     直接给它 R->Sub 会把刚写好的"目录"/大小连 kSep 一起抹掉。 */
  GuiViewFormatMtime (E->Mtime, Time, sizeof (Time) / sizeof (Time[0]));
  U16Cat (R->Sub, CapS, Time);
  R->CanExec = (BOOLEAN)(!E->IsDir &&
                         (U16ExtIs (E->Name, "efi") || U16ExtIs (E->Name, "nsh")));
  R->CanEdit = (BOOLEAN)(!E->IsDir &&
                         (U16ExtIs (E->Name, "nsh") || U16ExtIs (E->Name, "txt") ||
                          U16ExtIs (E->Name, "json") || U16ExtIs (E->Name, "cfg") ||
                          U16ExtIs (E->Name, "inf") || U16ExtIs (E->Name, "md")));
}

STATIC BOOLEAN FmMatch (CONST CHAR16 *Name, CONST CHAR16 *Filter) {
  UINTN ni, fi;
  if (Filter[0] == 0) {
    return TRUE;
  }
  for (ni = 0; Name[ni] != 0; ni++) {
    for (fi = 0; TRUE; fi++) {
      if (Filter[fi] == 0) {
        return TRUE;
      }
      if (Name[ni + fi] == 0 || U16Lower (Name[ni + fi]) != U16Lower (Filter[fi])) {
        break;
      }
    }
  }
  return FALSE;
}

typedef struct {
  CONST GUI_FM_ROW *All;
  UINT32            Key;
  BOOLEAN           Desc;
} FM_CMP_CTX;

STATIC INTN FmRank (CONST FM_CMP_CTX *C, CONST GUI_FM_ROW *a, CONST GUI_FM_ROW *b) {
  INTN r = 0;
  /* 目录优先是硬规则（design §7.2），不随升降序翻转 */
  if (a->IsDir != b->IsDir) {
    return a->IsDir ? -1 : 1;
  }
  switch (C->Key) {
    case GUI_FM_SORT_SIZE:
      r = (a->Size < b->Size) ? -1 : ((a->Size > b->Size) ? 1 : 0);
      break;
    case GUI_FM_SORT_TIME:
      r = (a->Mtime < b->Mtime) ? -1 : ((a->Mtime > b->Mtime) ? 1 : 0);
      break;
    case GUI_FM_SORT_EXT:
      /* 找 .efi/.nsh 是 FM 的主用途：按扩展名聚合，同类相邻 */
      {
        CONST CHAR16 *ea = U16Ext (a->Name), *eb = U16Ext (b->Name);
        CHAR16 Na[16], Nb[16];
        SetZh (Na, sizeof (Na) / sizeof (Na[0]), "");
        SetZh (Nb, sizeof (Nb) / sizeof (Nb[0]), "");
        if (ea != NULL) {
          U16Copy (Na, sizeof (Na) / sizeof (Na[0]), ea);
        }
        if (eb != NULL) {
          U16Copy (Nb, sizeof (Nb) / sizeof (Nb[0]), eb);
        }
        r = U16CiCmp (Na, Nb);
      }
      break;
    case GUI_FM_SORT_NAME:
    default:
      r = U16CiCmp (a->Name, b->Name);
      break;
  }
  if (r == 0) {
    r = U16CiCmp (a->Name, b->Name);              /* 同键兜底按名，结果可预测 */
  }
  return C->Desc ? -r : r;
}

STATIC INTN FmCompareIdx (CONST FM_CMP_CTX *C, UINTN A, UINTN B) {
  return FmRank (C, &C->All[A], &C->All[B]);
}

/* 自底向上的归并排序（索引序）：目录条目可达数千，插入排序 O(n²) 实机卡手 */
STATIC VOID FmMerge (UINTN *Idx, UINTN *Tmp, UINTN Lo, UINTN Mid, UINTN Hi, CONST FM_CMP_CTX *C) {
  UINTN i = Lo, j = Mid, k = Lo;
  while (i < Mid && j < Hi) {
    if (FmCompareIdx (C, Idx[i], Idx[j]) <= 0) {
      Tmp[k++] = Idx[i++];
    } else {
      Tmp[k++] = Idx[j++];
    }
  }
  while (i < Mid) {
    Tmp[k++] = Idx[i++];
  }
  while (j < Hi) {
    Tmp[k++] = Idx[j++];
  }
  for (i = Lo; i < Hi; i++) {
    Idx[i] = Tmp[i];
  }
}

STATIC VOID FmMergeSort (UINTN *Idx, UINTN *Tmp, UINTN N, CONST FM_CMP_CTX *C) {
  UINTN width, lo;
  for (width = 1; width < N; width *= 2) {
    for (lo = 0; lo + width < N; lo += 2 * width) {
      UINTN hi = lo + 2 * width;
      if (hi > N) {
        hi = N;
      }
      FmMerge (Idx, Tmp, lo, lo + width, hi, C);
    }
  }
}

/*
  重算 Rows = 过滤 + 排序后的集合。
  KeepRelPath：排序切换后尽量把高亮留在"同一个文件"上（按 RelPath 认），
  否则用户每换一次排序都要重新找目标 —— 易用性优先。
*/
STATIC EFI_STATUS FmApply (GUI_FM_VIEW *V, CONST CHAR16 *KeepRelPath) {
  GUI_FM_ROW *Rows;
  UINTN      *Idx, *Tmp, n = 0, i;
  FM_CMP_CTX  C;
  CHAR16      Keep[GUI_VIEW_REL_CHARS];

  Keep[0] = 0;
  if (KeepRelPath != NULL) {
    U16Copy (Keep, GUI_VIEW_REL_CHARS, KeepRelPath);
  }

  Idx = (UINTN *)MemAlloc (sizeof (UINTN) * (V->AllCount + 1));
  Tmp = (UINTN *)MemAlloc (sizeof (UINTN) * (V->AllCount + 1));
  if (Idx == NULL || Tmp == NULL) {
    if (Idx != NULL) {
      MemFree (Idx);
    }
    if (Tmp != NULL) {
      MemFree (Tmp);
    }
    return EFI_OUT_OF_RESOURCES;
  }
  for (i = 0; i < V->AllCount; i++) {             /* Idx = 过滤后的 All 下标序列 */
    if (FmMatch (V->All[i].Name, V->Filter)) {
      Idx[n++] = i;
    }
  }
  C.All  = V->All;
  C.Key  = V->SortKey;
  C.Desc = V->SortDesc;
  if (n > 1) {
    FmMergeSort (Idx, Tmp, n, &C);
  }

  Rows = (GUI_FM_ROW *)MemAlloc (sizeof (GUI_FM_ROW) * (n + 1));
  if (Rows == NULL) {
    MemFree (Idx);
    MemFree (Tmp);
    return EFI_OUT_OF_RESOURCES;
  }
  for (i = 0; i < n; i++) {
    Rows[i] = V->All[Idx[i]];
  }
  MemFree (Idx);
  MemFree (Tmp);

  if (V->Rows != NULL) {
    MemFree (V->Rows);
  }
  V->Rows     = Rows;
  V->RowCount = n;
  V->Selected = 0;
  if (Keep[0] != 0) {
    for (i = 0; i < n; i++) {
      if (EfiStrCmp (Rows[i].RelPath, Keep) == 0) {
        V->Selected = i;
        break;
      }
    }
  }
  V->List.TotalRows = n;
  GuiViewScrollTo (&V->List, V->Selected);
  return EFI_SUCCESS;
}

EFI_STATUS GuiViewFmBuild (GUI_FM_VIEW **Out, CONST FS_ENTRY *Entries, UINTN Count,
                           CONST CHAR16 *Volume, CONST CHAR16 *Path,
                           UINT64 CapacityTotal, UINT64 CapacityFree,
                           CONST GUI_RECT *Vp, UINTN FontPx) {
  GUI_FM_VIEW *V;
  UINTN        i;
  EFI_STATUS   S;

  if (Out == NULL || (Entries == NULL && Count > 0)) {
    return EFI_INVALID_PARAMETER;
  }
  *Out = NULL;
  V = (GUI_FM_VIEW *)MemAlloc (sizeof (*V));
  if (V == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  V->All = (GUI_FM_ROW *)MemAlloc (sizeof (GUI_FM_ROW) * (Count + 1));
  if (V->All == NULL) {
    MemFree (V);
    return EFI_OUT_OF_RESOURCES;
  }
  V->AllCount = Count;
  U16Copy (V->Volume, GUI_VIEW_SMALL_CHARS, (Volume != NULL) ? Volume : U16 (""));
  GuiViewPathNormalize ((Path != NULL) ? Path : U16 ("/"), V->Path, GUI_VIEW_PATH_CHARS);

  for (i = 0; i < Count; i++) {
    FmFillRow (&V->All[i], &Entries[i], V->Path);
  }
  V->SortKey  = GUI_FM_SORT_NAME;
  V->SortDesc = FALSE;
  V->Filter[0] = 0;
  V->CrumbCount = GuiViewPathCrumbs (V->Path, V->Crumbs, GUI_VIEW_CRUMB_MAX);
  GuiViewBreadcrumb (V->Volume, V->Path, V->Breadcrumb, GUI_VIEW_STATUS_CHARS);
  GuiViewCapacityText (CapacityTotal, CapacityFree, V->CapacityText, GUI_VIEW_SMALL_CHARS);

  V->Rows     = NULL;
  V->RowCount = 0;
  V->Selected = 0;
  GuiViewListInit (&V->List, Vp, FontPx, 0);
  S = FmApply (V, NULL);
  if (EFI_ERROR (S)) {
    MemFree (V->All);
    MemFree (V);
    return S;
  }
  *Out = V;
  return EFI_SUCCESS;
}

VOID GuiViewFmFree (GUI_FM_VIEW *V) {
  if (V == NULL) {
    return;
  }
  if (V->Rows != NULL) {
    MemFree (V->Rows);
  }
  if (V->All != NULL) {
    MemFree (V->All);
  }
  MemFree (V);
}

EFI_STATUS GuiViewFmSetFilter (GUI_FM_VIEW *V, CONST CHAR16 *Filter) {
  if (V == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  U16Copy (V->Filter, GUI_VIEW_SMALL_CHARS, (Filter != NULL) ? Filter : U16 (""));
  V->List.TopRow = 0;
  return FmApply (V, NULL);
}

EFI_STATUS GuiViewFmSetSort (GUI_FM_VIEW *V, UINT32 Key, BOOLEAN Desc) {
  CHAR16 Keep[GUI_VIEW_REL_CHARS];
  if (V == NULL || Key > GUI_FM_SORT_EXT) {
    return EFI_INVALID_PARAMETER;
  }
  Keep[0] = 0;
  if (V->Rows != NULL && V->Selected < V->RowCount) {
    U16Copy (Keep, GUI_VIEW_REL_CHARS, V->Rows[V->Selected].RelPath);
  }
  V->SortKey     = Key;
  V->SortDesc    = Desc;
  V->List.TopRow = 0;
  return FmApply (V, Keep);
}

EFI_STATUS GuiViewFmHitTest (CONST GUI_FM_VIEW *V, INT32 X, INT32 Y, UINTN *Row) {
  if (V == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  return GuiViewHitTestList (&V->List, X, Y, Row);
}

EFI_STATUS GuiViewFmSelect (GUI_FM_VIEW *V, UINTN Row) {
  if (V == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (Row >= V->RowCount) {
    return EFI_NOT_FOUND;             /* 被过滤掉的条目不在 Rows 里，没有"灰显行"概念 */
  }
  V->Selected = Row;
  GuiViewScrollTo (&V->List, Row);
  return EFI_SUCCESS;
}

EFI_STATUS GuiViewFmMove (GUI_FM_VIEW *V, INTN Step) {
  INTN Target;
  if (V == NULL || V->RowCount == 0) {
    return EFI_INVALID_PARAMETER;
  }
  Target = (INTN)V->Selected + Step;
  if (Target < 0) {
    Target = 0;                     /* 长列表里环绕更迷路（与菜单相反，故分开两个函数） */
  }
  if (Target >= (INTN)V->RowCount) {
    Target = (INTN)V->RowCount - 1;
  }
  V->Selected = (UINTN)Target;
  GuiViewScrollTo (&V->List, V->Selected);
  return EFI_SUCCESS;
}

CONST GUI_FM_ROW *GuiViewFmCurrent (CONST GUI_FM_VIEW *V) {
  if (V == NULL || V->Rows == NULL || V->Selected >= V->RowCount) {
    return NULL;
  }
  return &V->Rows[V->Selected];
}

/* =======================================================================
   编辑器视图
   ======================================================================= */

EFI_STATUS GuiViewEditorInit (GUI_EDITOR_VIEW *V, CONST GUI_RECT *Vp, UINTN FontPx,
                              UINTN CellWidth, CONST CHAR16 *FileName, CONST CHAR16 *Path) {
  if (V == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  /* 编辑区一行 = 一个可点命中区（行高同样 ≥44px：鼠标点行不再需要像素级精确） */
  GuiViewListInit (&V->List, Vp, FontPx, 0);
  V->CellWidth   = (CellWidth > 0) ? CellWidth : (V->List.M.FontPx / 2);
  V->ColStart    = 0;
  V->CursorLine  = 0;
  V->CursorCol   = 0;
  V->LineCount   = 0;
  V->Modified    = FALSE;
  V->FindCount   = 0;
  V->FindCurrent = 0;
  V->CaseSensitive = FALSE;
  V->FindText[0]  = 0;
  V->TokenHint[0] = 0;
  SetZh (V->Eol, sizeof (V->Eol) / sizeof (V->Eol[0]), "LF");
  SetZh (V->Encoding, sizeof (V->Encoding) / sizeof (V->Encoding[0]), "UTF-8");
  U16Copy (V->FileName, GUI_VIEW_NAME_CHARS, (FileName != NULL) ? FileName : U16 (""));
  if (Path != NULL) {
    GuiViewPathNormalize (Path, V->Path, GUI_VIEW_PATH_CHARS);
    GuiViewBreadcrumb (NULL, V->Path, V->Breadcrumb, GUI_VIEW_STATUS_CHARS);
  } else {
    V->Path[0] = 0;
    V->Breadcrumb[0] = 0;
  }
  return EFI_SUCCESS;
}

EFI_STATUS GuiViewEditorSync (GUI_EDITOR_VIEW *V, CONST MODEL_INFO *Info) {
  if (V == NULL || Info == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  V->LineCount    = Info->LineCount;
  V->CursorLine   = Info->CursorLine;
  V->CursorCol    = Info->CursorCol;
  V->Modified     = Info->Modified;
  V->List.TotalRows = Info->LineCount;
  SetZh (V->Eol, sizeof (V->Eol) / sizeof (V->Eol[0]),
         (Info->DominantEol == 1) ? "CRLF" : "LF");
  SetZh (V->Encoding, sizeof (V->Encoding) / sizeof (V->Encoding[0]),
         Info->HasBom ? "UTF-8 BOM" : "UTF-8");
  return GuiViewEditorReveal (V);
}

EFI_STATUS GuiViewEditorHitTest (CONST GUI_EDITOR_VIEW *V, INT32 X, INT32 Y,
                                 UINTN *Line, UINTN *Col) {
  UINTN L;
  INTN  Dx;
  if (V == NULL || Line == NULL || Col == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (V->List.TotalRows == 0 || V->List.M.VisibleRows == 0) {
    return EFI_NOT_FOUND;
  }
  /* 行：复用列表几何（含行间隙不命中）；列：等宽字符格，无间隙 */
  if (Y < V->List.M.OriginY || X < V->List.M.OriginX) {
    return EFI_NOT_FOUND;
  }
  {
    UINTN Rel  = (UINTN)((INTN)Y - (INTN)V->List.M.OriginY);
    UINTN View = Rel / V->List.M.RowPitch;
    if (Rel % V->List.M.RowPitch >= V->List.M.RowHeight || View >= V->List.M.VisibleRows) {
      return EFI_NOT_FOUND;
    }
    L = V->List.TopRow + View;
    if (L >= V->List.TotalRows) {
      return EFI_NOT_FOUND;
    }
  }
  Dx   = (INTN)X - (INTN)V->List.M.OriginX;
  *Col = (Dx > 0 && V->CellWidth > 0) ? (V->ColStart + (UINTN)Dx / V->CellWidth) : V->ColStart;
  *Line = L;
  return EFI_SUCCESS;
}

EFI_STATUS GuiViewEditorReveal (GUI_EDITOR_VIEW *V) {
  if (V == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  GuiViewScrollTo (&V->List, V->CursorLine);
  if (V->List.M.Width != 0 && V->CellWidth != 0) {
    UINTN Cols = V->List.M.Width / V->CellWidth;
    if (Cols == 0) {
      Cols = 1;
    }
    if (V->CursorCol < V->ColStart) {
      V->ColStart = V->CursorCol;                 /* 光标滚出左边 */
    } else if (V->CursorCol >= V->ColStart + Cols) {
      V->ColStart = V->CursorCol - Cols + 1;      /* 光标滚出右边 */
    }
  }
  return EFI_SUCCESS;
}

EFI_STATUS GuiViewEditorStatusText (CONST GUI_EDITOR_VIEW *V, CHAR16 *Out, UINTN Cap) {
  if (V == NULL || Out == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  Out[0] = 0;
  if (V->FileName[0] != 0) {
    U16Cat (Out, Cap, V->FileName);
  }
  if (V->Modified) {
    U16CatChar (Out, Cap, '*');
  }
  CatZh (Out, Cap, "  行 ");
  U16CatUint (Out, Cap, V->CursorLine + 1);
  U16CatChar (Out, Cap, '/');
  U16CatUint (Out, Cap, V->LineCount);
  CatZh (Out, Cap, " 列 ");
  U16CatUint (Out, Cap, V->CursorCol + 1);
  if (V->Encoding[0] != 0) {
    U16Cat (Out, Cap, U16 ("  "));
    U16Cat (Out, Cap, V->Encoding);
  }
  if (V->Eol[0] != 0) {
    U16Cat (Out, Cap, U16 (" "));
    U16Cat (Out, Cap, V->Eol);
  }
  if (V->FindText[0] != 0) {
    CatZh (Out, Cap, "  匹配 ");
    if (V->FindCount == 0) {
      CatZh (Out, Cap, "无");
    } else {
      U16CatUint (Out, Cap, V->FindCurrent);
      U16CatChar (Out, Cap, '/');
      U16CatUint (Out, Cap, V->FindCount);
    }
  }
  if (V->TokenHint[0] != 0) {
    U16Cat (Out, Cap, U16 ("  "));
    U16Cat (Out, Cap, V->TokenHint);
  }
  return EFI_SUCCESS;
}

EFI_STATUS GuiViewEditorTitleText (CONST GUI_EDITOR_VIEW *V, CHAR16 *Out, UINTN Cap) {
  if (V == NULL || Out == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  Out[0] = 0;
  U16Cat (Out, Cap, V->FileName);
  if (V->Breadcrumb[0] != 0) {
    CatZh (Out, Cap, "（");
    U16Cat (Out, Cap, V->Breadcrumb);
    CatZh (Out, Cap, "）");
  }
  if (V->Modified) {
    U16CatChar (Out, Cap, '*');                  /* 脏标记进标题：未保存一眼可见 */
  }
  return EFI_SUCCESS;
}

/* =======================================================================
   状态栏 / 降级视图
   ======================================================================= */

VOID GuiViewStatusBarRect (GUI_RECT *Rect, UINTN ScreenWidth, UINTN ScreenHeight) {
  if (Rect == NULL) {
    return;
  }
  Rect->Width  = ScreenWidth;
  Rect->Height = GUI_STATUS_BAR_H;
  Rect->X      = 0;
  Rect->Y      = (INT32)((ScreenHeight > GUI_STATUS_BAR_H) ? ScreenHeight - GUI_STATUS_BAR_H : 0);
}

EFI_STATUS GuiViewStatusBuild (GUI_STATUS_VIEW *Out, CONST GUI_STATUS_SOURCE *Src) {
  if (Out == NULL || Src == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  Out->Degraded = FALSE;
  Out->Line[0]  = 0;
  Out->ErrorText[0] = 0;

  /* 分辨率常驻：历史上 4K 屏被选成 320x75，光看画面没法判断 GOP 模式对不对 */
  Out->ResText[0] = 0;
  if (Src->Width != 0 && Src->Height != 0) {
    U16CatUint (Out->ResText, GUI_VIEW_SMALL_CHARS, Src->Width);
    U16CatChar (Out->ResText, GUI_VIEW_SMALL_CHARS, 'x');
    U16CatUint (Out->ResText, GUI_VIEW_SMALL_CHARS, Src->Height);
  } else {
    SetZh (Out->ResText, GUI_VIEW_SMALL_CHARS, "分辨率未知");
  }
  U16Cat (Out->Line, GUI_VIEW_STATUS_CHARS, Out->ResText);

  switch (Src->FontSource) {
    case GUI_FONT_CJK_BAKED:  SetZh (Out->FontText, GUI_VIEW_SMALL_CHARS, "字体: 内置点阵中文"); break;
    case GUI_FONT_CJK_VECTOR: SetZh (Out->FontText, GUI_VIEW_SMALL_CHARS, "字体: LVGL 内建中文"); break;
    case GUI_FONT_ASCII_ONLY: SetZh (Out->FontText, GUI_VIEW_SMALL_CHARS, "字体: 仅 ASCII（中文无法显示）"); break;
    default:                  SetZh (Out->FontText, GUI_VIEW_SMALL_CHARS, "字体: 未知"); break;
  }
  if (Src->FontSource == GUI_FONT_ASCII_ONLY || Src->FontSource == GUI_FONT_UNKNOWN) {
    Out->Degraded = TRUE;
  }
  /* 分隔符统一走 CatZh + kSep（纯 ASCII " | "）。见本文件 kSep 上方注释：
     原来这里塞的是 U+00B7 中点，宿主 U16() 逐字节强转会把它的 UTF-8 两字节
     拆成两个乱码码点，而 UEFI 侧是码点 U+00B7，两侧字符串根本不相等。 */
  CatZh (Out->Line, GUI_VIEW_STATUS_CHARS, kSep);
  U16Cat (Out->Line, GUI_VIEW_STATUS_CHARS, Out->FontText);

  /* 无鼠标时必须把替代键位写在屏幕上，而不是让用户猜 */
  if (Src->MouseAvailable) {
    SetZh (Out->MouseText, GUI_VIEW_SMALL_CHARS, "鼠标: 可用");
  } else {
    SetZh (Out->MouseText, GUI_VIEW_SMALL_CHARS, "鼠标: 不可用（用 ↑ / ↓ / Enter）");
    Out->Degraded = TRUE;
  }
  CatZh (Out->Line, GUI_VIEW_STATUS_CHARS, kSep);
  U16Cat (Out->Line, GUI_VIEW_STATUS_CHARS, Out->MouseText);
  if (!Src->KeyboardAvailable) {
    Out->Degraded = TRUE;
  }

  if (Src->P3Available) {
    SetZh (Out->P3Text, GUI_VIEW_SMALL_CHARS, "资料区: 正常");
  } else {
    SetZh (Out->P3Text, GUI_VIEW_SMALL_CHARS, "资料区: 不可用（内置菜单）");
    Out->Degraded = TRUE;
  }
  CatZh (Out->Line, GUI_VIEW_STATUS_CHARS, kSep);
  U16Cat (Out->Line, GUI_VIEW_STATUS_CHARS, Out->P3Text);

  if (Src->PageName != NULL && Src->PageName[0] != 0) {
    CatZh (Out->Line, GUI_VIEW_STATUS_CHARS, kSep);
    U16Cat (Out->Line, GUI_VIEW_STATUS_CHARS, Src->PageName);
  }
  if (Src->Extra != NULL && Src->Extra[0] != 0) {
    CatZh (Out->Line, GUI_VIEW_STATUS_CHARS, kSep);
    U16Cat (Out->Line, GUI_VIEW_STATUS_CHARS, Src->Extra);
  }
  if (Src->ErrorBanner != NULL && Src->ErrorBanner[0] != 0) {
    SetZh (Out->ErrorText, GUI_VIEW_STATUS_CHARS, "错误: ");
    U16Cat (Out->ErrorText, GUI_VIEW_STATUS_CHARS, Src->ErrorBanner);
    Out->Degraded = TRUE;
  }
  GuiViewStatusBarRect (&Out->Rect, Src->Width, Src->Height);
  return EFI_SUCCESS;
}

EFI_STATUS GuiViewDegradedText (CONST CHAR16 *Reason, CHAR16 *Out, UINTN Cap) {
  if (Out == NULL || Cap == 0) {
    return EFI_INVALID_PARAMETER;
  }
  Out[0] = 0;
  SetZh (Out, Cap, "图形界面不可用，已回到文本界面");
  if (Reason != NULL && Reason[0] != 0) {
    CatZh (Out, Cap, "（原因：");
    U16Cat (Out, Cap, Reason);
    CatZh (Out, Cap, "）");
  }
  return EFI_SUCCESS;
}

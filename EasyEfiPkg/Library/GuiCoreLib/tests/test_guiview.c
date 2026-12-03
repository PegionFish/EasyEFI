/* S22 GuiCoreLib 宿主测试 — GUI 视图模型（几何/命中/滚动/数据/文案）。
 *
 * 覆盖任务书要求的四组边界：
 *   T22-1..4   坐标→索引：首行 / 末行 / 行间隙 / 越界（横、纵、上、下）/ 空列表 / 视口装不下一行
 *   T22-2,7    1280x800 与 4K(3840x2160) 两套分辨率下的命中区与可见行数
 *   T22-5..7   菜单构建（arch 灰显 / danger 标记 / 默认选中 / 环绕导航 / 滚动后的命中映射）
 *   T22-8..10  路径规范化、面包屑拼接、FM 目录优先排序与过滤、选中跟随
 *   T22-11     编辑器视口命中、脏标记 '*'、状态文案、查找计数
 *   T22-12     状态栏组合与降级文案（字体/鼠标/资料区/错误横幅）
 *   T22-13     UTF-8 ↔ UCS-2 往返与非法字节降级
 *   T23-1..4   三张键位表与任务书逐条一致、audit 必备动作 0 缺失、lookup 优先级（表序 /
 *              精确键位先于字符类 / Scan 先于 Ch / 修饰键精确）与 Zones 生效
 *   T23-5      焦点区：Tab/Shift+Tab 环绕、模态抢占与还原、非法区丢弃
 *   T23-6..9   打字直达：数字 1-based（单 '0'=第10项）/ 多位 / 越界钳制 / 灰显环绕、
 *              字母前缀轮转与环绕、无命中不改 *Row、缓冲超时与退格与写满、回显
 *   T23-10     行号前缀宽度与剥离（对齐 TuiWidgetLib 的 ListDraw）
 *   T23-11..12 底部键位条与 F1 帮助层同源（表驱动，手写常量已删；成对键只渲染一次）
 *
 * 关于中文断言：本文件**不对中文使用 U16()** —— 宿主 U16 是逐字节强转
 * （EfiMemHost.c: buf[i] = (CHAR16)(UINT8)S[i]），UTF-8 中文会变一串乱码码点，
 * 而 UEFI 侧 L"中文" 是正确的 UCS-2。所以期望值一律经 Z() 用 GuiViewUtf8ToU16
 * 解码，与被测代码走同一条路径；断言检查的是"码点序列相同"。
 *
 * Run: make -f host.mk test   (工作目录 EasyEfiPkg/Library/GuiCoreLib)
 */
#include "test.h"
#include "Contract/GuiView.h"

/* ---------------- 测试助手 ---------------- */

/* UTF-8 → UCS-2 期望值（8 槽轮转，避免同一条断言里互相覆盖） */
static const CHAR16 *Z (CONST CHAR8 *Utf8) {
  static CHAR16 Buf[8][256];
  static UINTN  Next = 0;
  CHAR16 *B = Buf[Next % 8];
  Next++;
  B[0] = 0;
  GuiViewUtf8ToU16 (Utf8, B, 256);
  return B;
}

/* 整串相等（中文期望值走 Z 解码） */
static BOOLEAN IsSame (CONST CHAR16 *Got, CONST CHAR8 *WantUtf8) {
  return (BOOLEAN)(EfiStrCmp (Got, Z (WantUtf8)) == 0);
}

/* 包含关系（中文期望值走 Z 解码） */
static BOOLEAN Has (CONST CHAR16 *Hay, CONST CHAR8 *NeedleUtf8) {
  CONST CHAR16 *N = Z (NeedleUtf8);
  UINTN         i, j;
  if (Hay == NULL) {
    return FALSE;
  }
  for (i = 0; Hay[i] != 0; i++) {
    for (j = 0; TRUE; j++) {
      if (N[j] == 0) {
        return TRUE;
      }
      if (Hay[i + j] == 0 || Hay[i + j] != N[j]) {
        break;
      }
    }
  }
  return FALSE;
}

/* 整串相等（纯 ASCII 期望值，逐单元比对） */
static BOOLEAN IsU16 (CONST CHAR16 *Hay, CONST CHAR8 *Ascii) {
  UINTN i;
  if (Hay == NULL) {
    return FALSE;
  }
  for (i = 0; TRUE; i++) {
    if (Ascii[i] == 0) {
      return (BOOLEAN)(Hay[i] == 0);
    }
    if (Hay[i] != (CHAR16)(UINT8)Ascii[i]) {
      return FALSE;
    }
  }
}

static VOID PutAscii (CHAR8 *Dst, UINTN Cap, CONST CHAR8 *Src) {
  UINTN i;
  for (i = 0; Src[i] != 0 && i + 1 < Cap; i++) {
    Dst[i] = Src[i];
  }
  Dst[i] = 0;
}

static VOID PutU16 (CHAR16 *Dst, UINTN Cap, CONST CHAR8 *Src) {
  UINTN i;
  for (i = 0; Src[i] != 0 && i + 1 < Cap; i++) {
    Dst[i] = (CHAR16)(UINT8)Src[i];
  }
  Dst[i] = 0;
}

/* 列表视口：1280x800 与 4K 各一套（屏幕切分见 glue：标题条 / 列表 / 键位条 / 状态栏） */
#define VP1280_X  24
#define VP1280_Y  72
#define VP1280_W  1232
#define VP1280_H  624
#define VP4K_X    48
#define VP4K_Y    72
#define VP4K_W    3744
#define VP4K_H    1984

STATIC CONST GUI_RECT G_Vp1280 = { VP1280_X, VP1280_Y, VP1280_W, VP1280_H };
STATIC CONST GUI_RECT G_Vp4K   = { VP4K_X,   VP4K_Y,   VP4K_W,   VP4K_H };

/* =======================================================================
   T22-1 行高/步距：字号只有 16/24/32 三档，命中区必须 ≥44px
   ======================================================================= */
TEST (t22_1_row_height_steps) {
  ASSERT_EQ (GuiViewRowHeightForFont (16), 48);
  ASSERT_EQ (GuiViewRowHeightForFont (24), 56);
  ASSERT_EQ (GuiViewRowHeightForFont (32), 64);
  /* 非法档位（"任意字号"的假设）退回最小档，而不是产生命中区 < 44 的矮行 */
  ASSERT_EQ (GuiViewRowHeightForFont (14), 48);
  ASSERT_EQ (GuiViewRowHeightForFont (0),  48);
  ASSERT_EQ (GuiViewRowHeightForFont (17), 48);
  ASSERT_EQ (GuiViewRowHeightForFont (25), 48);
  ASSERT_TRUE (GuiViewRowHeightForFont (16) >= GUI_HIT_MIN_HEIGHT);
  ASSERT_TRUE (GuiViewRowHeightForFont (24) >= GUI_HIT_MIN_HEIGHT);
  ASSERT_TRUE (GuiViewRowHeightForFont (32) >= GUI_HIT_MIN_HEIGHT);
  ASSERT_EQ (GuiViewRowPitchForFont (16), 56);    /* 步距 = 行高 + 行间隙 */
  ASSERT_EQ (GuiViewRowPitchForFont (24), 64);
  ASSERT_EQ (GuiViewRowPitchForFont (32), 72);
}

/* =======================================================================
   T22-2 视口度量：两套真实分辨率 + 视口过矮
   ======================================================================= */
TEST (t22_2_metrics_two_resolutions) {
  GUI_LIST_METRICS M;

  GuiViewListMetrics (&M, &G_Vp1280, 16);
  ASSERT_EQ (M.FontPx, 16);
  ASSERT_EQ (M.RowHeight, 48);
  ASSERT_EQ (M.RowPitch, 56);
  ASSERT_EQ (M.OriginX, VP1280_X);
  ASSERT_EQ (M.OriginY, VP1280_Y);
  ASSERT_EQ (M.Width, VP1280_W);
  ASSERT_EQ (M.VisibleRows, 11);        /* 11 行底边 10*56+48=608 ≤ 624；12 行 664 > 624 */

  GuiViewListMetrics (&M, &G_Vp4K, 16);
  ASSERT_EQ (M.VisibleRows, 35);        /* 35 行底边 34*56+48=1952 ≤ 1984；36 行 2008 > */

  /* 大字号在 4K 上：命中区更高、行数更少（布局必须接受这个取舍） */
  GuiViewListMetrics (&M, &G_Vp4K, 32);
  ASSERT_EQ (M.RowHeight, 64);
  ASSERT_EQ (M.VisibleRows, 27);        /* 27 行底边 26*72+64=1936 ≤ 1984；28 行 2008 > */

  /* 视口比一行还矮 → 0 可见行（后续命中测试必须全不命中） */
  {
    GUI_RECT Tiny = { 0, 0, 400, 40 };
    GuiViewListMetrics (&M, &Tiny, 16);
    ASSERT_EQ (M.VisibleRows, 0);
  }
}

/* =======================================================================
   T22-3 命中测试边界：首行 / 末行 / 间隙 / 越界 / 空列表
   ======================================================================= */
TEST (t22_3_hit_test_edges) {
  GUI_LIST_VIEW L;
  UINTN         Row, i;

  GuiViewListInit (&L, &G_Vp1280, 16, 30);
  ASSERT_EQ (L.TopRow, 0);

  /* 首行：起点闭区间，行高内每一点都命中第 0 行 */
  ASSERT_OK (GuiViewHitTestList (&L, VP1280_X, VP1280_Y, &Row));
  ASSERT_EQ (Row, 0);
  ASSERT_OK (GuiViewHitTestList (&L, VP1280_X, VP1280_Y + 47, &Row));
  ASSERT_EQ (Row, 0);

  /* 行间隙（偏移 48..55）故意不命中：点空白不得误触发相邻条目 */
  for (i = 48; i < 56; i++) {
    ASSERT_EQ (GuiViewHitTestList (&L, VP1280_X, (INT32)(VP1280_Y + i), &Row), EFI_NOT_FOUND);
  }
  ASSERT_OK (GuiViewHitTestList (&L, VP1280_X, VP1280_Y + 56, &Row));
  ASSERT_EQ (Row, 1);

  /* 每一行中心 → 对应索引（"坐标 → 条目索引"的核心断言） */
  for (i = 0; i < L.M.VisibleRows; i++) {
    INT32 Y = (INT32)(VP1280_Y + i * L.M.RowPitch + L.M.RowHeight / 2);
    ASSERT_OK (GuiViewHitTestList (&L, VP1280_X + 100, Y, &Row));
    ASSERT_EQ (Row, i);
  }

  /* 视口下方（状态栏区域）/ 首行之上（标题条）/ 横向越界 */
  ASSERT_EQ (GuiViewHitTestList (&L, VP1280_X, (INT32)(VP1280_Y + 11 * 56), &Row), EFI_NOT_FOUND);
  ASSERT_EQ (GuiViewHitTestList (&L, VP1280_X, VP1280_Y - 1, &Row), EFI_NOT_FOUND);
  ASSERT_EQ (GuiViewHitTestList (&L, VP1280_X, 0, &Row), EFI_NOT_FOUND);
  ASSERT_EQ (GuiViewHitTestList (&L, VP1280_X - 1, VP1280_Y, &Row), EFI_NOT_FOUND);
  ASSERT_OK (GuiViewHitTestList (&L, (INT32)(VP1280_X + VP1280_W - 1), VP1280_Y, &Row));
  ASSERT_EQ (Row, 0);
  ASSERT_EQ (GuiViewHitTestList (&L, (INT32)(VP1280_X + VP1280_W), VP1280_Y, &Row), EFI_NOT_FOUND);

  /* 不足一屏：末行之下的尾部空白不命中 */
  GuiViewListInit (&L, &G_Vp1280, 16, 3);
  ASSERT_OK (GuiViewHitTestList (&L, VP1280_X, VP1280_Y + 2 * 56, &Row));
  ASSERT_EQ (Row, 2);
  ASSERT_EQ (GuiViewHitTestList (&L, VP1280_X, (INT32)(VP1280_Y + 3 * 56), &Row), EFI_NOT_FOUND);

  /* 空列表 / 视口太矮：任何坐标都不命中 */
  GuiViewListInit (&L, &G_Vp1280, 16, 0);
  ASSERT_EQ (GuiViewHitTestList (&L, VP1280_X, VP1280_Y, &Row), EFI_NOT_FOUND);
  {
    GUI_RECT Tiny = { 0, 0, 400, 40 };
    GuiViewListInit (&L, &Tiny, 16, 10);
    ASSERT_EQ (GuiViewHitTestList (&L, 10, 10, &Row), EFI_NOT_FOUND);
  }

  /* 参数防御 */
  GuiViewListInit (&L, &G_Vp1280, 16, 30);
  ASSERT_EQ (GuiViewHitTestList (NULL, 0, 0, &Row), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewHitTestList (&L, 0, 0, NULL), EFI_INVALID_PARAMETER);
}

/* =======================================================================
   T22-4 滚动：最小滚动、末行钳制、分页
   ======================================================================= */
TEST (t22_4_scroll_and_page) {
  GUI_LIST_VIEW L;
  UINTN         Sel, Row;

  GuiViewListInit (&L, &G_Vp1280, 16, 60);        /* VisibleRows = 11 */
  ASSERT_EQ (L.M.VisibleRows, 11);

  GuiViewScrollTo (&L, 25);
  ASSERT_EQ (L.TopRow, 25 - 11 + 1);              /* 向下：刚好露出 25 */
  GuiViewScrollTo (&L, 2);
  ASSERT_EQ (L.TopRow, 2);                        /* 向上：刚好露出 2 */
  GuiViewScrollTo (&L, 59);
  ASSERT_EQ (L.TopRow, 60 - 11);                  /* 末行：底部不留白 */
  GuiViewScrollTo (&L, 5);
  ASSERT_EQ (L.TopRow, 5);                        /* 已在视口内：不抖 */

  GuiViewScrollBy (&L, -1000);
  ASSERT_EQ (L.TopRow, 0);
  GuiViewScrollBy (&L, 1000);
  ASSERT_EQ (L.TopRow, 49);

  /* 滚动之后命中必须跟着走 —— 否则点击会落到错误的条目上（安全相关） */
  GuiViewListInit (&L, &G_Vp1280, 16, 60);
  GuiViewScrollTo (&L, 25);
  ASSERT_OK (GuiViewHitTestList (&L, VP1280_X, VP1280_Y, &Row));
  ASSERT_EQ (Row, 15);
  ASSERT_OK (GuiViewHitTestList (&L, VP1280_X, (INT32)(VP1280_Y + 10 * 56), &Row));
  ASSERT_EQ (Row, 25);

  /* 分页：整页跳 + 同步滚动；两端钳制 */
  Sel = 5;
  GuiViewPageBy (&L, 1, &Sel);
  ASSERT_EQ (Sel, 26);                           /* 整页翻页：视口 15→26，选中落新页首行 */
  ASSERT_EQ (L.TopRow, 26);
  GuiViewPageBy (&L, 1, &Sel);
  GuiViewPageBy (&L, 1, &Sel);
  ASSERT_EQ (Sel, 48);                           /* 15→26→37→48（LastTop=49，还没到底） */
  GuiViewPageBy (&L, -1, &Sel);
  ASSERT_EQ (Sel, 37);                           /* 上页同规则：落新页首行，不是"回到 5" */
  GuiViewPageBy (&L, -1, &Sel);
  GuiViewPageBy (&L, -1, &Sel);
  GuiViewPageBy (&L, -1, &Sel);
  ASSERT_EQ (Sel, 4);                            /* 48→37→26→15→4 */
  GuiViewPageBy (&L, -1, &Sel);
  ASSERT_EQ (Sel, 0);                            /* 触顶钳制：4-11 → 0 */
  ASSERT_EQ (L.TopRow, 0);
}

/* =======================================================================
   T22-5 菜单构建：arch 灰显 / danger 标记 / 默认选中 / 标题文案
   ======================================================================= */
TEST (t22_5_menu_build) {
  CONFIG         C;
  CONFIG_ITEM    It[3];
  GUI_MENU_VIEW  *V;
  GUI_MENU_SOURCE Src;
  UINTN          i;

  C.Items = It;
  C.Count = 3;
  C.Title[0] = 0;
  PutAscii (C.Version, sizeof (C.Version), "0.1");
  C.SkipTimeout = 2;
  for (i = 0; i < 3; i++) {
    It[i].Id[0] = 0;
    It[i].Desc[0] = 0;
    It[i].Options[0] = 0;
    It[i].Action  = ACTION_EXEC;
    It[i].Danger  = FALSE;
    It[i].Confirm = FALSE;
    It[i].ArchMask = ARCH_X64_BIT;
    PutAscii (It[i].Id, sizeof (It[i].Id), "i");
  }
  PutAscii (It[0].Name, sizeof (It[0].Name), "WinPE Install");
  PutAscii (It[0].Path, sizeof (It[0].Path), "EFI/tools/winpe.efi");
  It[0].ArchMask = ARCH_X64_BIT | ARCH_AARCH64_BIT;
  PutAscii (It[1].Name, sizeof (It[1].Name), "FPT script");
  PutAscii (It[1].Path, sizeof (It[1].Path), "scripts/fpt.nsh");
  It[1].ArchMask = ARCH_X64_BIT;                       /* 仅 x64 */
  PutAscii (It[2].Name, sizeof (It[2].Name), "Erase BIOS");
  PutAscii (It[2].Path, sizeof (It[2].Path), "EFI/tools/erase.efi");
  It[2].ArchMask = ARCH_X64_BIT;
  It[2].Danger   = TRUE;

  Src.Cfg = &C;
  Src.ArchBit = ARCH_X64_BIT;
  Src.HasP3 = TRUE;
  Src.BootMenuAvailable = TRUE;
  Src.FileManagerAvailable = TRUE;
  Src.EditorAvailable = TRUE;
  Src.OverrideTitle = NULL;
  Src.OverrideSubtitle = NULL;

  /* --- 本机 x64：三条工作项全可用，顺序 = 工作项在前、系统项在后 --- */
  ASSERT_OK (GuiViewMenuBuild (&V, &Src, &G_Vp1280, GUI_FONT_PX_SMALL));
  ASSERT_EQ (V->RowCount, 3 + 5);
  ASSERT_EQ (V->Rows[0].Kind, GUI_ROW_WORK);
  ASSERT_EQ (V->Rows[0].RefIndex, 0);
  ASSERT_TRUE (IsU16 (V->Rows[0].Name, "WinPE Install"));
  ASSERT_TRUE (Has (V->Rows[0].Sub, "winpe.efi"));     /* 副标题带路径，认文件靠尾巴 */
  ASSERT_TRUE (Has (V->Rows[1].Sub, "Shell"));         /* .nsh → 运行 Shell 脚本 */
  ASSERT_TRUE (V->Rows[2].Danger);
  ASSERT_TRUE (IsU16 (V->Rows[2].Marker, "!"));        /* 危险 = ASCII 叹号 + 红色，不用图标 */
  ASSERT_EQ (V->Rows[3].Kind, GUI_ROW_FILE_MANAGER);
  ASSERT_EQ (V->Rows[4].Kind, GUI_ROW_EDITOR);
  ASSERT_EQ (V->Rows[5].Kind, GUI_ROW_BOOT_MENU);
  ASSERT_EQ (V->Rows[6].Kind, GUI_ROW_SHELL);
  ASSERT_EQ (V->Rows[7].Kind, GUI_ROW_RESET);
  ASSERT_TRUE (V->Rows[7].Danger);                     /* 重启隐含二次确认 */
  ASSERT_EQ (V->Selected, 0);                          /* 默认定位第一个可用行 */
  ASSERT_TRUE (Has (V->Title, "EasyEFI"));
  ASSERT_TRUE (Has (V->Title, "启动菜单"));
  ASSERT_TRUE (Has (V->Title, "0.1"));                 /* 版本号来自 CONFIG.Version */
  ASSERT_TRUE (Has (V->Subtitle, "launcher.json"));
  ASSERT_TRUE (Has (V->KeyBar, "Enter"));
  GuiViewMenuFree (V);

  /* --- 本机 AA64：仅 x64 的两条灰显，且把灰显原因写成中文（不是静默消失） --- */
  Src.ArchBit = ARCH_AARCH64_BIT;
  ASSERT_OK (GuiViewMenuBuild (&V, &Src, &G_Vp1280, GUI_FONT_PX_SMALL));
  ASSERT_EQ (V->RowCount, 8);                          /* 灰显仍占位，列表长度稳定 */
  ASSERT_TRUE (V->Rows[0].Enabled);
  ASSERT_FALSE (V->Rows[1].Enabled);
  ASSERT_FALSE (V->Rows[2].Enabled);
  ASSERT_TRUE (IsU16 (V->Rows[1].Marker, "-"));
  ASSERT_TRUE (Has (V->Rows[1].Sub, "架构不适用"));
  ASSERT_TRUE (Has (V->Rows[1].Sub, "AA64"));
  ASSERT_EQ (V->Selected, 0);
  GuiViewMenuFree (V);

  /* --- cfg = NULL：内置默认菜单（TUI 降级同语义）= 发现项 + 5 系统项 --- */
  Src.Cfg = NULL;
  Src.HasP3 = FALSE;
  ASSERT_OK (GuiViewMenuBuild (&V, &Src, &G_Vp1280, GUI_FONT_PX_SMALL));
  ASSERT_EQ (V->RowCount, 6);
  ASSERT_EQ (V->Rows[0].Kind, GUI_ROW_DISCOVERY);
  ASSERT_TRUE (Has (V->Subtitle, "内置菜单"));
  GuiViewMenuFree (V);

  /* --- 内置 app 缺失 → 灰显但仍展示，并说明原因 --- */
  Src.Cfg = &C;
  Src.FileManagerAvailable = FALSE;
  Src.BootMenuAvailable = FALSE;
  ASSERT_OK (GuiViewMenuBuild (&V, &Src, &G_Vp1280, GUI_FONT_PX_SMALL));
  ASSERT_FALSE (V->Rows[3].Enabled);
  ASSERT_TRUE (Has (V->Rows[3].Sub, "未找到"));
  ASSERT_FALSE (V->Rows[5].Enabled);
  ASSERT_TRUE (Has (V->Rows[5].Sub, "暂不可用"));
  GuiViewMenuFree (V);

  /* 参数防御：Out 为空不得崩 */
  ASSERT_EQ (GuiViewMenuBuild (NULL, &Src, &G_Vp1280, GUI_FONT_PX_SMALL), EFI_INVALID_PARAMETER);
}

/* =======================================================================
   T22-6 菜单选中与键盘导航（跳过灰显 + 环绕）
   ======================================================================= */
TEST (t22_6_menu_select_and_move) {
  CONFIG          C;
  CONFIG_ITEM     It[3];
  GUI_MENU_VIEW   *V;
  GUI_MENU_SOURCE Src;
  UINTN           Row, i;
  CHAR16          Dtl[GUI_VIEW_STATUS_CHARS];

  C.Items = It;
  C.Count = 3;
  C.Title[0] = 0;
  C.Version[0] = 0;
  C.SkipTimeout = 0;
  for (i = 0; i < 3; i++) {
    It[i].Id[0] = 0;
    It[i].Desc[0] = 0;
    It[i].Options[0] = 0;
    It[i].Action  = ACTION_EXEC;
    It[i].Danger  = FALSE;
    It[i].Confirm = FALSE;
    It[i].ArchMask = ARCH_X64_BIT;
    PutAscii (It[i].Id, sizeof (It[i].Id), "i");
    PutAscii (It[i].Name, sizeof (It[i].Name), "item");
    PutAscii (It[i].Path, sizeof (It[i].Path), "a.efi");
  }
  It[1].ArchMask = ARCH_AARCH64_BIT;                   /* 本机 x64 → 第 2 行灰显 */

  Src.Cfg = &C;
  Src.ArchBit = ARCH_X64_BIT;
  Src.HasP3 = TRUE;
  Src.BootMenuAvailable = TRUE;
  Src.FileManagerAvailable = TRUE;
  Src.EditorAvailable = TRUE;
  Src.OverrideTitle = NULL;
  Src.OverrideSubtitle = NULL;
  ASSERT_OK (GuiViewMenuBuild (&V, &Src, &G_Vp1280, GUI_FONT_PX_SMALL));
  ASSERT_FALSE (V->Rows[1].Enabled);

  /* 点灰显行：命中测试照常给行号（glue 才能把"你点的是灰行"反馈出来），
     但 Select 拒绝且高亮不动 —— 误点不改变执行目标。 */
  ASSERT_OK (GuiViewMenuHitTest (V, VP1280_X, VP1280_Y + 56, &Row));
  ASSERT_EQ (Row, 1);
  ASSERT_EQ (GuiViewMenuSelect (V, 1), EFI_ACCESS_DENIED);
  ASSERT_EQ (V->Selected, 0);
  ASSERT_EQ (GuiViewMenuSelect (V, V->RowCount), EFI_NOT_FOUND);
  ASSERT_EQ (GuiViewMenuSelect (NULL, 0), EFI_INVALID_PARAMETER);
  ASSERT_OK (GuiViewMenuSelect (V, 4));
  ASSERT_EQ (V->Selected, 4);

  /* ↓ 跳过灰显：0 → 2（不是 1） */
  ASSERT_OK (GuiViewMenuSelect (V, 0));
  ASSERT_OK (GuiViewMenuMove (V, 1, TRUE));
  ASSERT_EQ (V->Selected, 2);
  ASSERT_OK (GuiViewMenuMove (V, 1, TRUE));
  ASSERT_EQ (V->Selected, 3);
  ASSERT_OK (GuiViewMenuMove (V, -1, TRUE));
  ASSERT_EQ (V->Selected, 2);
  /* 不跳过灰显时逐步走（页面上箭头仍要能停在灰行上读原因） */
  ASSERT_OK (GuiViewMenuMove (V, 1, FALSE));
  ASSERT_EQ (V->Selected, 3);
  ASSERT_OK (GuiViewMenuMove (V, -2, FALSE));
  ASSERT_EQ (V->Selected, 1);
  /* 环绕：末行 ↓ → 首行；首行 ↑ → 末行（重启） */
  ASSERT_OK (GuiViewMenuSelect (V, V->RowCount - 1));
  ASSERT_OK (GuiViewMenuMove (V, 1, TRUE));
  ASSERT_EQ (V->Selected, 0);
  ASSERT_OK (GuiViewMenuMove (V, -1, TRUE));
  ASSERT_EQ (V->Selected, V->RowCount - 1);
  ASSERT_EQ (V->Rows[V->Selected].Kind, GUI_ROW_RESET);
  /* Step=0 是空操作 */
  ASSERT_OK (GuiViewMenuMove (V, 0, TRUE));
  ASSERT_EQ (V->Selected, V->RowCount - 1);

  /* 详情文案 = 当前行副标题（glue 直接贴，不再拼字符串） */
  ASSERT_OK (GuiViewMenuDetailText (V, Dtl, GUI_VIEW_STATUS_CHARS));
  ASSERT_TRUE (Has (Dtl, "冷重启"));
  GuiViewMenuFree (V);
}

/* =======================================================================
   T22-7 长菜单：滚动后的点击映射（1280x800 与 4K 各自核对）
   ======================================================================= */
#define ITEM_MAX 64
TEST (t22_7_long_menu_hit_after_scroll) {
  CONFIG          C;
  CONFIG_ITEM     It[ITEM_MAX];
  GUI_MENU_VIEW   *V;
  GUI_MENU_SOURCE Src;
  UINTN           i, Row, k;

  C.Items = It;
  C.Count = 60;
  C.Title[0] = 0;
  C.Version[0] = 0;
  C.SkipTimeout = 0;
  for (i = 0; i < 60; i++) {
    CHAR8 Nm[8];
    Nm[0] = 'e';
    Nm[1] = (CHAR8)('0' + (i / 10) % 10);
    Nm[2] = (CHAR8)('0' + i % 10);
    Nm[3] = 0;
    It[i].Id[0] = 0;
    It[i].Desc[0] = 0;
    It[i].Options[0] = 0;
    It[i].Action  = ACTION_EXEC;
    It[i].Danger  = FALSE;
    It[i].Confirm = FALSE;
    It[i].ArchMask = ARCH_X64_BIT | ARCH_AARCH64_BIT;
    PutAscii (It[i].Id, sizeof (It[i].Id), Nm);
    PutAscii (It[i].Name, sizeof (It[i].Name), Nm);
    PutAscii (It[i].Path, sizeof (It[i].Path), "EFI/x.efi");
  }
  Src.Cfg = &C;
  Src.ArchBit = ARCH_X64_BIT;
  Src.HasP3 = TRUE;
  Src.BootMenuAvailable = TRUE;
  Src.FileManagerAvailable = TRUE;
  Src.EditorAvailable = TRUE;
  Src.OverrideTitle = NULL;
  Src.OverrideSubtitle = NULL;

  /* 1280x800：65 行 / 11 可见 */
  ASSERT_OK (GuiViewMenuBuild (&V, &Src, &G_Vp1280, GUI_FONT_PX_SMALL));
  ASSERT_EQ (V->RowCount, 65);
  ASSERT_EQ (V->List.M.VisibleRows, 11);
  ASSERT_OK (GuiViewMenuSelect (V, 64));               /* 末行（重启） */
  ASSERT_EQ (V->List.TopRow, 65 - 11);
  ASSERT_OK (GuiViewMenuHitTest (V, VP1280_X, VP1280_Y, &Row));
  ASSERT_EQ (Row, 54);                                 /* 视口首行是 54，不是 0 */
  ASSERT_OK (GuiViewMenuHitTest (V, VP1280_X, (INT32)(VP1280_Y + 10 * 56), &Row));
  ASSERT_EQ (Row, 64);
  /* 末行下方的行间隙仍不命中（滚动不能把间隙算成最后一行） */
  ASSERT_EQ (GuiViewMenuHitTest (V, VP1280_X, (INT32)(VP1280_Y + 10 * 56 + 48), &Row), EFI_NOT_FOUND);
  ASSERT_OK (GuiViewMenuSelect (V, 30));               /* 中部选中：最小滚动 */
  ASSERT_EQ (V->List.TopRow, 30);                      /* 上越界→贴顶（GuiView.h:134），不是底行对齐 */
  GuiViewMenuFree (V);

  /* 4K + 24px 档：可见行数变多，同一索引的屏幕坐标随之改变 */
  ASSERT_OK (GuiViewMenuBuild (&V, &Src, &G_Vp4K, GUI_FONT_PX_MEDIUM));
  ASSERT_EQ (V->List.M.RowHeight, 56);
  ASSERT_EQ (V->List.M.RowPitch, 64);
  ASSERT_EQ (V->List.M.VisibleRows, (UINTN)((VP4K_H + GUI_ROW_GAP) / 64));
  ASSERT_OK (GuiViewMenuSelect (V, 64));
  for (k = 0; k < V->List.M.VisibleRows; k++) {
    INT32 Y = (INT32)(VP4K_Y + k * 64 + 28);
    ASSERT_OK (GuiViewMenuHitTest (V, VP4K_X, Y, &Row));
    ASSERT_EQ (Row, V->List.TopRow + k);
  }
  ASSERT_EQ (GuiViewMenuHitTest (V, VP4K_X - 1, VP4K_Y, &Row), EFI_NOT_FOUND);
  GuiViewMenuFree (V);
}

/* =======================================================================
   T22-8 路径助手：规范化 / 上级 / 拼接 / 卷前缀 / 面包屑
   ======================================================================= */
TEST (t22_8_path_helpers) {
  CHAR16 O[GUI_VIEW_PATH_CHARS];

  ASSERT_OK (GuiViewPathNormalize (U16 ("\\EFI\\\\Apps\\"), O, GUI_VIEW_PATH_CHARS));
  ASSERT_TRUE (IsU16 (O, "/EFI/Apps"));               /* 反斜杠 + 重复斜杠 + 尾斜杠 */
  ASSERT_OK (GuiViewPathNormalize (U16 ("EFI/Apps"), O, GUI_VIEW_PATH_CHARS));
  ASSERT_TRUE (IsU16 (O, "/EFI/Apps"));               /* 绝对路径锚定 */
  ASSERT_OK (GuiViewPathNormalize (U16 ("/"), O, GUI_VIEW_PATH_CHARS));
  ASSERT_TRUE (IsU16 (O, "/"));
  ASSERT_OK (GuiViewPathNormalize (U16 (""), O, GUI_VIEW_PATH_CHARS));
  ASSERT_TRUE (IsU16 (O, "/"));
  ASSERT_OK (GuiViewPathNormalize (U16 ("fs0:EFI/x"), O, GUI_VIEW_PATH_CHARS));
  ASSERT_TRUE (IsU16 (O, "fs0:EFI/x"));               /* 卷锚点不硬加斜杠 */
  ASSERT_EQ (GuiViewPathNormalize (NULL, O, GUI_VIEW_PATH_CHARS), EFI_INVALID_PARAMETER);
  {                                                   /* 截断必须保持 NUL 结尾 */
    CHAR16 Small[8];
    ASSERT_OK (GuiViewPathNormalize (U16 ("/EFI/TOOLS/LONG"), Small, 8));
    ASSERT_EQ (Small[7], 0);
    ASSERT_TRUE (IsU16 (Small, "/EFI/TO"));
  }

  ASSERT_OK (GuiViewPathParent (U16 ("/EFI/Apps"), O, GUI_VIEW_PATH_CHARS));
  ASSERT_TRUE (IsU16 (O, "/EFI"));
  ASSERT_OK (GuiViewPathParent (U16 ("/EFI"), O, GUI_VIEW_PATH_CHARS));
  ASSERT_TRUE (IsU16 (O, "/"));
  ASSERT_OK (GuiViewPathParent (U16 ("/"), O, GUI_VIEW_PATH_CHARS));
  ASSERT_TRUE (IsU16 (O, "/"));                       /* 根不再往上 */

  ASSERT_OK (GuiViewPathJoin (U16 ("/EFI"), U16 ("Apps"), O, GUI_VIEW_PATH_CHARS));
  ASSERT_TRUE (IsU16 (O, "/EFI/Apps"));
  ASSERT_OK (GuiViewPathJoin (U16 ("/"), U16 ("x.nsh"), O, GUI_VIEW_PATH_CHARS));
  ASSERT_TRUE (IsU16 (O, "/x.nsh"));                  /* 根不出现 "//" */
  ASSERT_OK (GuiViewPathJoin (U16 ("/EFI"), U16 (""), O, GUI_VIEW_PATH_CHARS));
  ASSERT_TRUE (IsU16 (O, "/EFI"));

  /* S22 缺陷③：子项名自带前导分隔符时不得出现 "//"（"fs1:" 卷锚点是最常见触发点） */
  ASSERT_OK (GuiViewPathJoin (U16 ("fs1:"), U16 ("/foo.efi"), O, GUI_VIEW_PATH_CHARS));
  ASSERT_TRUE (IsU16 (O, "fs1:/foo.efi"));
  ASSERT_OK (GuiViewPathJoin (U16 ("/EFI"), U16 ("/Apps"), O, GUI_VIEW_PATH_CHARS));
  ASSERT_TRUE (IsU16 (O, "/EFI/Apps"));
  ASSERT_OK (GuiViewPathJoin (U16 ("/EFI"), U16 ("/"), O, GUI_VIEW_PATH_CHARS));
  ASSERT_TRUE (IsU16 (O, "/EFI"));                  /* 名字被剥空 → 等价于只拷 Base */

  {
    CHAR16 Vol[16], Rel[GUI_VIEW_PATH_CHARS];
    ASSERT_OK (GuiViewPathSplitVolume (U16 ("fs0:\\EFI\\Apps"), Vol, 16, Rel, GUI_VIEW_PATH_CHARS));
    ASSERT_TRUE (IsU16 (Vol, "fs0:"));                /* 卷前缀单独留：FM 显示 + FsOps 打开都要 */
    ASSERT_TRUE (IsU16 (Rel, "/EFI/Apps"));
    Vol[0] = 0;
    ASSERT_OK (GuiViewPathSplitVolume (U16 ("/EFI/Apps"), Vol, 16, Rel, GUI_VIEW_PATH_CHARS));
    ASSERT_TRUE (IsU16 (Vol, ""));
    ASSERT_TRUE (IsU16 (Rel, "/EFI/Apps"));
    ASSERT_OK (GuiViewPathSplitVolume (U16 ("fs12:/a/b"), Vol, 16, Rel, GUI_VIEW_PATH_CHARS));
    ASSERT_TRUE (IsU16 (Vol, "fs12:"));
    ASSERT_TRUE (IsU16 (Rel, "/a/b"));

    /* S22 缺陷②：卷根（后面没有分隔符）也要剥出卷前缀，Rel 必须锚定成 "/" */
    Vol[0] = 0;
    ASSERT_OK (GuiViewPathSplitVolume (U16 ("fs1:"), Vol, 16, Rel, GUI_VIEW_PATH_CHARS));
    ASSERT_TRUE (IsU16 (Vol, "fs1:"));
    ASSERT_TRUE (IsU16 (Rel, "/"));
  }

  {
    CHAR16 Cr[GUI_VIEW_CRUMB_MAX][GUI_VIEW_CRUMB_CHARS];
    UINTN  n = GuiViewPathCrumbs (U16 ("/EFI/Apps/fpt.nsh"), Cr, GUI_VIEW_CRUMB_MAX);
    ASSERT_EQ (n, 3);
    ASSERT_TRUE (IsU16 (Cr[0], "EFI"));
    ASSERT_TRUE (IsU16 (Cr[2], "fpt.nsh"));
    ASSERT_EQ (GuiViewPathCrumbs (U16 ("/"), Cr, GUI_VIEW_CRUMB_MAX), 0);
  }
  {
    CHAR16 B[GUI_VIEW_STATUS_CHARS];
    ASSERT_OK (GuiViewBreadcrumb (Z ("fs1: TOOLKIT (NTFS)"), U16 ("/EFI/Apps"), B, GUI_VIEW_STATUS_CHARS));  /* Path 须已是 Normalize 形态 */
    ASSERT_TRUE (IsU16 (B, "fs1: TOOLKIT (NTFS) / EFI / Apps"));                 /* 反斜杠分段归 Normalize，不归 Breadcrumb */
    ASSERT_OK (GuiViewBreadcrumb (NULL, U16 ("/"), B, GUI_VIEW_STATUS_CHARS));
    ASSERT_TRUE (IsU16 (B, "/"));
    ASSERT_EQ (GuiViewBreadcrumb (NULL, U16 ("/a"), NULL, 8), EFI_INVALID_PARAMETER);
  }
}

/* =======================================================================
   T22-9 大小 / 时间 / 容量文案
   ======================================================================= */
TEST (t22_9_size_time_text) {
  CHAR16 S[GUI_VIEW_SMALL_CHARS];

  GuiViewFormatSize (0, S, GUI_VIEW_SMALL_CHARS);
  ASSERT_TRUE (IsU16 (S, "0 B"));
  GuiViewFormatSize (1023, S, GUI_VIEW_SMALL_CHARS);
  ASSERT_TRUE (IsU16 (S, "1023 B"));                  /* 1K 以内不出现小数 */
  GuiViewFormatSize (1024, S, GUI_VIEW_SMALL_CHARS);
  ASSERT_TRUE (IsU16 (S, "1.0 KiB"));
  GuiViewFormatSize (1536, S, GUI_VIEW_SMALL_CHARS);
  ASSERT_TRUE (IsU16 (S, "1.5 KiB"));
  GuiViewFormatSize (3ULL * 1024 * 1024, S, GUI_VIEW_SMALL_CHARS);
  ASSERT_TRUE (IsU16 (S, "3.0 MiB"));
  GuiViewFormatSize (4ULL * 1024 * 1024 * 1024, S, GUI_VIEW_SMALL_CHARS);
  ASSERT_TRUE (IsU16 (S, "4.0 GiB"));

  /* mtime 0 = 后端不可得（FsOps 语义）→ 必须显示"未知"而不是 1970-01-01 */
  GuiViewFormatMtime (0, S, GUI_VIEW_SMALL_CHARS);
  ASSERT_TRUE (IsU16 (S, "----------"));
  GuiViewFormatMtime (946684800ULL, S, GUI_VIEW_SMALL_CHARS);
  ASSERT_TRUE (IsU16 (S, "2000-01-01 00:00"));
  GuiViewFormatMtime (951782400ULL, S, GUI_VIEW_SMALL_CHARS);
  ASSERT_TRUE (IsU16 (S, "2000-02-29 00:00"));        /* 闰日：civil_from_days 的硬边界 */
  GuiViewFormatMtime (1700000000ULL, S, GUI_VIEW_SMALL_CHARS);
  ASSERT_TRUE (IsU16 (S, "2023-11-14 22:13"));
  GuiViewFormatMtime (1764000000ULL, S, GUI_VIEW_SMALL_CHARS);
  ASSERT_TRUE (Has (S, "2025-11-24"));
  GuiViewFormatMtime (4102444801ULL, S, GUI_VIEW_SMALL_CHARS);
  ASSERT_TRUE (IsU16 (S, "----------"));              /* 越界（>2100）视为脏时间戳 */

  GuiViewCapacityText (0, 0, S, GUI_VIEW_SMALL_CHARS);
  ASSERT_TRUE (IsSame (S, "容量未知"));
  GuiViewCapacityText (4ULL * 1024 * 1024 * 1024, 3ULL * 1024 * 1024 * 1024, S, GUI_VIEW_SMALL_CHARS);
  ASSERT_TRUE (IsSame (S, "剩余 3.0 GiB / 4.0 GiB")); /* FM 状态栏一眼看清还能放多大 */
}

/* =======================================================================
   T22-10 文件浏览器：目录优先排序、能力位、相对路径、过滤、选中跟随
   ======================================================================= */
TEST (t22_10_fm_build_sort) {
  FS_ENTRY        E[4];
  GUI_FM_VIEW     *V;
  UINTN           i, Row;
  CONST CHAR16    *Vol = Z ("fs1: TOOLKIT (NTFS)");

  for (i = 0; i < 4; i++) {
    E[i].Name[0] = 0;
    E[i].Size    = 0;
    E[i].Mtime   = 0;
    E[i].IsDir   = FALSE;
  }
  PutU16 (E[0].Name, sizeof (E[0].Name) / sizeof (E[0].Name[0]), "EFI");   /* 目录名带点也要按目录处理 */
  E[0].IsDir = TRUE;
  PutU16 (E[1].Name, sizeof (E[1].Name) / sizeof (E[1].Name[0]), "launcher.json");
  E[1].Size  = 1617;
  E[1].Mtime = 1700000000ULL;
  PutU16 (E[2].Name, sizeof (E[2].Name) / sizeof (E[2].Name[0]), "BOOTX64.EFI");
  E[2].Size  = 991232;
  E[2].Mtime = 1764000000ULL;
  PutU16 (E[3].Name, sizeof (E[3].Name) / sizeof (E[3].Name[0]), "fpt.nsh");
  E[3].Size  = 42;

  ASSERT_OK (GuiViewFmBuild (&V, E, 4, Vol, U16 ("\\EFI\\\\Apps\\"),
                             4ULL * 1024 * 1024 * 1024, 3ULL * 1024 * 1024 * 1024,
                             &G_Vp1280, GUI_FONT_PX_SMALL));
  ASSERT_EQ (V->RowCount, 4);
  ASSERT_EQ (V->AllCount, 4);
  ASSERT_TRUE (IsU16 (V->Path, "/EFI/Apps"));
  ASSERT_TRUE (IsU16 (V->Breadcrumb, "fs1: TOOLKIT (NTFS) / EFI / Apps"));
  ASSERT_EQ (V->CrumbCount, 2);
  ASSERT_TRUE (Has (V->CapacityText, "剩余"));
  ASSERT_EQ (V->List.M.VisibleRows, 11);

  /* 默认排序：目录优先 + 名称不区分大小写（BOOTX64 排在小写 fpt 前） */
  ASSERT_TRUE (IsU16 (V->Rows[0].Name, "EFI"));
  ASSERT_TRUE (V->Rows[0].IsDir);
  ASSERT_TRUE (IsU16 (V->Rows[1].Name, "BOOTX64.EFI"));
  ASSERT_TRUE (IsU16 (V->Rows[2].Name, "fpt.nsh"));
  ASSERT_TRUE (IsU16 (V->Rows[3].Name, "launcher.json"));
  /* RelPath 不含卷前缀：直接喂 FsOps/ExecOps，glue 不再拼字符串 */
  ASSERT_TRUE (IsU16 (V->Rows[1].RelPath, "/EFI/Apps/BOOTX64.EFI"));
  ASSERT_TRUE (V->Rows[1].CanExec);
  ASSERT_FALSE (V->Rows[1].CanEdit);
  ASSERT_TRUE (V->Rows[2].CanExec);                   /* .nsh 既能执行也能编辑 */
  ASSERT_TRUE (V->Rows[2].CanEdit);
  ASSERT_TRUE (V->Rows[3].CanEdit);
  ASSERT_FALSE (V->Rows[0].CanExec);                  /* 目录不可执行 */
  ASSERT_TRUE (Has (V->Rows[0].Sub, "目录"));
  ASSERT_TRUE (Has (V->Rows[1].Sub, "968.0 KiB"));
  ASSERT_TRUE (Has (V->Rows[1].Sub, "2025-11-24"));
  ASSERT_TRUE (Has (V->Rows[2].Sub, "----------"));

  /* 命中 + 选中（FM 不环绕：长列表里环绕更迷路） */
  ASSERT_OK (GuiViewFmHitTest (V, VP1280_X + 200, VP1280_Y + 56 + 20, &Row));
  ASSERT_EQ (Row, 1);
  ASSERT_OK (GuiViewFmSelect (V, 1));
  ASSERT_EQ (GuiViewFmSelect (V, 9), EFI_NOT_FOUND);
  ASSERT_OK (GuiViewFmMove (V, -5));
  ASSERT_EQ (V->Selected, 0);
  ASSERT_OK (GuiViewFmMove (V, 5));
  ASSERT_EQ (V->Selected, 3);                         /* 末行 launcher.json */

  /* 按大小升序：目录仍在前，文件 42 < 1617 < 991232；高亮跟着同一个文件 */
  ASSERT_OK (GuiViewFmSetSort (V, GUI_FM_SORT_SIZE, FALSE));
  ASSERT_TRUE (V->Rows[0].IsDir);
  ASSERT_TRUE (IsU16 (V->Rows[1].Name, "fpt.nsh"));
  ASSERT_TRUE (IsU16 (V->Rows[2].Name, "launcher.json"));
  ASSERT_TRUE (IsU16 (V->Rows[3].Name, "BOOTX64.EFI"));
  ASSERT_TRUE (IsU16 (V->Rows[V->Selected].Name, "launcher.json"));
  ASSERT_OK (GuiViewFmSetSort (V, GUI_FM_SORT_SIZE, TRUE));
  ASSERT_TRUE (IsU16 (V->Rows[1].Name, "BOOTX64.EFI"));
  ASSERT_TRUE (IsU16 (V->Rows[V->Selected].Name, "launcher.json"));
  ASSERT_EQ (V->List.TopRow, 0);

  /* 按时间降序（找最近改动的文件） */
  ASSERT_OK (GuiViewFmSetSort (V, GUI_FM_SORT_TIME, TRUE));
  ASSERT_TRUE (V->Rows[0].IsDir);
  ASSERT_TRUE (IsU16 (V->Rows[1].Name, "BOOTX64.EFI"));
  ASSERT_TRUE (IsU16 (V->Rows[2].Name, "launcher.json"));
  ASSERT_TRUE (IsU16 (V->Rows[3].Name, "fpt.nsh"));

  /* 按扩展名聚合（找 .efi / .nsh 更快） */
  ASSERT_OK (GuiViewFmSetSort (V, GUI_FM_SORT_EXT, FALSE));
  ASSERT_TRUE (V->Rows[0].IsDir);
  ASSERT_TRUE (IsU16 (V->Rows[1].Name, "BOOTX64.EFI"));
  ASSERT_TRUE (IsU16 (V->Rows[2].Name, "launcher.json"));
  ASSERT_TRUE (IsU16 (V->Rows[3].Name, "fpt.nsh"));
  ASSERT_EQ (GuiViewFmSetSort (V, 99, FALSE), EFI_INVALID_PARAMETER);

  /* 过滤：大小写无关子串；无命中时列表为空但视图仍可用 */
  ASSERT_OK (GuiViewFmSetFilter (V, U16 ("FPT")));
  ASSERT_EQ (V->RowCount, 1);
  ASSERT_EQ (V->AllCount, 4);                         /* 源快照不被破坏，取消过滤能回来 */
  ASSERT_TRUE (IsU16 (V->Rows[0].Name, "fpt.nsh"));
  ASSERT_EQ (V->Selected, 0);
  ASSERT_OK (GuiViewFmSetFilter (V, Z ("固件")));
  ASSERT_EQ (V->RowCount, 0);
  ASSERT_EQ (GuiViewFmHitTest (V, VP1280_X, VP1280_Y, &Row), EFI_NOT_FOUND);
  ASSERT_EQ (GuiViewFmCurrent (V), NULL);
  ASSERT_EQ (GuiViewFmMove (V, 1), EFI_INVALID_PARAMETER);
  ASSERT_OK (GuiViewFmSetFilter (V, U16 ("")));
  ASSERT_EQ (V->RowCount, 4);
  ASSERT_TRUE (IsU16 (GuiViewFmCurrent (V)->Name, "EFI"));
  GuiViewFmFree (V);

  /* 空目录 + 参数防御 */
  ASSERT_OK (GuiViewFmBuild (&V, NULL, 0, NULL, NULL, 0, 0, &G_Vp1280, GUI_FONT_PX_SMALL));
  ASSERT_EQ (V->RowCount, 0);
  ASSERT_TRUE (IsU16 (V->Path, "/"));
  ASSERT_TRUE (IsSame (V->CapacityText, "容量未知"));
  GuiViewFmFree (V);
  ASSERT_EQ (GuiViewFmBuild (&V, NULL, 3, NULL, NULL, 0, 0, &G_Vp1280, 16), EFI_INVALID_PARAMETER);
}

/* =======================================================================
   T22-11 编辑器视图：命中行列、脏标记、状态与查找文案
   ======================================================================= */
TEST (t22_11_editor_view) {
  GUI_EDITOR_VIEW V;
  MODEL_INFO      Info;
  UINTN           Line, Col;
  CHAR16          S[GUI_VIEW_STATUS_CHARS];

  ASSERT_OK (GuiViewEditorInit (&V, &G_Vp1280, GUI_FONT_PX_SMALL, 8,
                                U16 ("fpt.nsh"), U16 ("EFI/scripts/fpt.nsh")));
  ASSERT_TRUE (IsU16 (V.Path, "/EFI/scripts/fpt.nsh"));
  ASSERT_TRUE (IsU16 (V.Breadcrumb, "EFI / scripts / fpt.nsh"));   /* 面包屑是显示形态，带空格 */
  ASSERT_EQ (V.List.M.VisibleRows, 11);
  ASSERT_EQ (V.CellWidth, 8);

  Info.LineCount   = 240;
  Info.CursorLine  = 11;
  Info.CursorCol   = 4;
  Info.HasBom      = TRUE;
  Info.DominantEol = 1;
  Info.Modified    = TRUE;
  Info.ByteSize    = 4096;
  ASSERT_OK (GuiViewEditorSync (&V, &Info));
  ASSERT_EQ (V.List.TotalRows, 240);
  ASSERT_EQ (V.List.TopRow, 1);                       /* 光标在第 11 行 → 滚到视口末行 */
  ASSERT_EQ (V.Modified, TRUE);

  /* 点击 → 行/列：行复用列表几何，列 = ColStart + dx/字宽 */
  ASSERT_OK (GuiViewEditorHitTest (&V, VP1280_X, VP1280_Y, &Line, &Col));
  ASSERT_EQ (Line, 1);
  ASSERT_EQ (Col, 0);
  ASSERT_OK (GuiViewEditorHitTest (&V, VP1280_X + 40, VP1280_Y + 56 + 10, &Line, &Col));
  ASSERT_EQ (Line, 2);
  ASSERT_EQ (Col, 5);
  ASSERT_EQ (GuiViewEditorHitTest (&V, VP1280_X, VP1280_Y + 48, &Line, &Col), EFI_NOT_FOUND);
  ASSERT_EQ (GuiViewEditorHitTest (&V, VP1280_X, (INT32)(VP1280_Y + 11 * 56), &Line, &Col), EFI_NOT_FOUND);

  /* 状态栏：行列显示 1-based；编码/EOL 一并给出（改坏格式要看得见） */
  ASSERT_OK (GuiViewEditorStatusText (&V, S, GUI_VIEW_STATUS_CHARS));
  ASSERT_TRUE (Has (S, "行 12/240"));
  ASSERT_TRUE (Has (S, "列 5"));
  ASSERT_TRUE (Has (S, "UTF-8 BOM"));
  ASSERT_TRUE (Has (S, "CRLF"));
  ASSERT_TRUE (Has (S, "fpt.nsh*"));                  /* 脏标记紧跟文件名 */
  /* 标题也带 '*'：用户不看状态栏也不会漏掉未保存 */
  ASSERT_OK (GuiViewEditorTitleText (&V, S, GUI_VIEW_STATUS_CHARS));
  ASSERT_TRUE (Has (S, "scripts"));
  ASSERT_EQ (S[EfiStrLen (S) - 1], (CHAR16)'*');
  V.Modified = FALSE;
  ASSERT_OK (GuiViewEditorTitleText (&V, S, GUI_VIEW_STATUS_CHARS));
  ASSERT_FALSE (Has (S, "*"));

  /* 查找态 */
  PutU16 (V.FindText, GUI_VIEW_SMALL_CHARS, "flash");
  V.FindCount   = 7;
  V.FindCurrent = 3;
  ASSERT_OK (GuiViewEditorStatusText (&V, S, GUI_VIEW_STATUS_CHARS));
  ASSERT_TRUE (Has (S, "匹配 3/7"));                  /* 第几个/共几个：n/n 直读 */
  V.FindCount   = 0;
  V.FindCurrent = 0;
  ASSERT_OK (GuiViewEditorStatusText (&V, S, GUI_VIEW_STATUS_CHARS));
  ASSERT_TRUE (Has (S, "匹配 无"));
  V.FindText[0] = 0;
  ASSERT_OK (GuiViewEditorStatusText (&V, S, GUI_VIEW_STATUS_CHARS));
  ASSERT_FALSE (Has (S, "匹配"));
  PutU16 (V.TokenHint, GUI_VIEW_SMALL_CHARS, "U+4F60");
  ASSERT_OK (GuiViewEditorStatusText (&V, S, GUI_VIEW_STATUS_CHARS));
  ASSERT_TRUE (Has (S, "U+4F60"));                    /* 非 ASCII 字符码点提示（编辑脚本防坑） */
  V.TokenHint[0] = 0;

  /* 光标滚出可视区 → 纵横向自动跟随 */
  V.CursorLine = 300;
  V.CursorCol  = 200;
  ASSERT_OK (GuiViewEditorReveal (&V));
  ASSERT_EQ (V.List.TopRow, 239 - 11 + 1);            /* 行号越界按末行钳制 */
  ASSERT_EQ (V.ColStart, 200 - (VP1280_W / 8) + 1);
  V.CursorCol = 0;
  ASSERT_OK (GuiViewEditorReveal (&V));
  ASSERT_EQ (V.ColStart, 0);

  /* 空文件：一切命中都不成立 */
  Info.LineCount   = 0;
  Info.CursorLine  = 0;
  Info.CursorCol   = 0;
  Info.HasBom      = FALSE;
  Info.DominantEol = 0;
  Info.Modified    = FALSE;
  ASSERT_OK (GuiViewEditorSync (&V, &Info));
  ASSERT_EQ (GuiViewEditorHitTest (&V, VP1280_X, VP1280_Y, &Line, &Col), EFI_NOT_FOUND);
  ASSERT_OK (GuiViewEditorStatusText (&V, S, GUI_VIEW_STATUS_CHARS));
  ASSERT_TRUE (Has (S, "行 1/0"));
  ASSERT_EQ (GuiViewEditorInit (NULL, &G_Vp1280, 16, 8, NULL, NULL), EFI_INVALID_PARAMETER);
}

/* =======================================================================
   T22-12 状态栏组合与降级文案
   ======================================================================= */
TEST (t22_12_status_and_degraded) {
  GUI_STATUS_VIEW S;
  GUI_STATUS_SOURCE Src;

  Src.PageName = Z ("启动菜单");
  Src.ErrorBanner = NULL;
  Src.Extra = NULL;
  Src.FontSource = GUI_FONT_CJK_BAKED;
  Src.MouseAvailable = TRUE;
  Src.KeyboardAvailable = TRUE;
  Src.P3Available = TRUE;
  Src.Width  = 3840;
  Src.Height = 2160;
  Src.FontPx = 16;
  ASSERT_OK (GuiViewStatusBuild (&S, &Src));
  /* 整串相等：分辨率/字体/鼠标/资料区/页名 的顺序就是产品的读序。
     分隔符用纯 ASCII " | "（S22 缺陷①）：U+00B7 中点在宿主 U16() 逐字节强转下
     会变成两个码点，宿主串与实机串不等，这条断言就锁不住任何东西。 */
  ASSERT_TRUE (IsSame (S.Line, "3840x2160 | 字体: 内置点阵中文 | 鼠标: 可用 | 资料区: 正常 | 启动菜单"));
  ASSERT_FALSE (S.Degraded);
  ASSERT_EQ (S.Rect.Y, 2160 - GUI_STATUS_BAR_H);
  ASSERT_EQ (S.Rect.Width, 3840);
  ASSERT_EQ (S.Rect.Height, GUI_STATUS_BAR_H);

  /* 1280x800 + 无鼠标 + 无 P3 + 仅 ASCII 字体：三处降级同时出现，且给替代操作 */
  Src.Width  = 1280;
  Src.Height = 800;
  Src.MouseAvailable = FALSE;
  Src.P3Available = FALSE;
  Src.FontSource = GUI_FONT_ASCII_ONLY;
  Src.PageName = NULL;
  ASSERT_OK (GuiViewStatusBuild (&S, &Src));
  ASSERT_TRUE (S.Degraded);
  ASSERT_TRUE (Has (S.Line, "1280x800"));
  ASSERT_TRUE (Has (S.Line, "仅 ASCII"));
  ASSERT_TRUE (Has (S.FontText, "中文无法显示"));
  ASSERT_TRUE (Has (S.MouseText, "不可用（用 ↑ / ↓ / Enter）"));   /* 无鼠标时键位上屏 */
  ASSERT_TRUE (Has (S.P3Text, "资料区: 不可用"));
  ASSERT_FALSE (Has (S.Line, "启动菜单"));
  ASSERT_EQ (S.Rect.Y, 800 - GUI_STATUS_BAR_H);

  /* 键盘也没有 → 仍然算降级（glue 要提示"只能用鼠标"） */
  Src.MouseAvailable = TRUE;
  Src.KeyboardAvailable = FALSE;
  ASSERT_OK (GuiViewStatusBuild (&S, &Src));
  ASSERT_TRUE (S.Degraded);

  /* 错误横幅：最高优先，带"错误: "前缀（三界面颜色语义一致：红 = 错误） */
  Src.KeyboardAvailable = TRUE;
  Src.P3Available = TRUE;
  Src.FontSource = GUI_FONT_CJK_BAKED;
  Src.ErrorBanner = Z ("GOP 不可用");
  ASSERT_OK (GuiViewStatusBuild (&S, &Src));
  ASSERT_TRUE (Has (S.ErrorText, "错误: "));
  ASSERT_TRUE (Has (S.ErrorText, "GOP 不可用"));
  ASSERT_TRUE (S.Degraded);

  /* 无分辨率信息（LvglPortInit 之前就要能画状态栏） */
  Src.ErrorBanner = NULL;
  Src.Width  = 0;
  Src.Height = 0;
  ASSERT_OK (GuiViewStatusBuild (&S, &Src));
  ASSERT_TRUE (IsSame (S.ResText, "分辨率未知"));
  ASSERT_EQ (S.Rect.Y, 0);

  /* 附加信息位（Editor 用它带自己的状态行） */
  Src.Width  = 1280;
  Src.Height = 800;
  Src.Extra  = Z ("额外");
  ASSERT_OK (GuiViewStatusBuild (&S, &Src));
  ASSERT_TRUE (Has (S.Line, "额外"));

  /* GUI → TUI 降级总文案（TUI 侧复用同一句，避免两套说法） */
  ASSERT_OK (GuiViewDegradedText (Z ("无 GOP"), S.Line, GUI_VIEW_STATUS_CHARS));
  ASSERT_TRUE (Has (S.Line, "图形界面不可用"));
  ASSERT_TRUE (Has (S.Line, "文本界面"));
  ASSERT_TRUE (Has (S.Line, "无 GOP"));
  ASSERT_OK (GuiViewDegradedText (NULL, S.Line, GUI_VIEW_STATUS_CHARS));
  ASSERT_FALSE (Has (S.Line, "原因"));
  ASSERT_EQ (GuiViewDegradedText (NULL, NULL, 8), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewStatusBuild (NULL, &Src), EFI_INVALID_PARAMETER);
}

/* =======================================================================
   T22-13 编码助手：UTF-8 ↔ UCS-2 往返、非法字节、截断安全
   ======================================================================= */
TEST (t22_13_codec_edges) {
  CHAR16 U[64];
  CHAR8  A[256];

  /* glue 用 U16→UTF-8 喂 LVGL label，中文才会显示；往返必须恒等 */
  ASSERT_OK (GuiViewUtf8ToU16 ("你好，EasyEFI", U, 64));
  ASSERT_EQ (U[0], 0x4F60);
  ASSERT_EQ (U[1], 0x597D);
  ASSERT_EQ (U[2], 0xFF0C);
  ASSERT_OK (GuiViewU16ToUtf8 (U, A, sizeof (A)));
  ASSERT_TRUE (IsSame (U, "你好，EasyEFI"));
  ASSERT_MEM_EQ (A, "你好，EasyEFI", 16);             /* 3+3+3+7 字节 */

  /* 全角/生僻字与 ASCII 混排：长度与码点都不该漂 */
  ASSERT_OK (GuiViewUtf8ToU16 ("栅极 12 台", U, 64));
  ASSERT_EQ (U[0], 0x6805);
  ASSERT_TRUE (IsSame (U, "栅极 12 台"));

  /* 非法字节序列：逐字节 '?' 降级，不吞掉后续合法字符 */
  {
    CHAR8 Bad[4];
    Bad[0] = (CHAR8)0xC3;                             /* 2 字节引导，后继不是 0x80..0xBF */
    Bad[1] = (CHAR8)0x28;
    Bad[2] = 'A';
    Bad[3] = 0;
    ASSERT_OK (GuiViewUtf8ToU16 (Bad, U, 64));
    ASSERT_EQ (U[0], '?');
    ASSERT_EQ (U[1], '(');
    ASSERT_EQ (U[2], 'A');
    ASSERT_EQ (U[3], 0);
  }
  /* 截断安全：容量 4 装得下两个汉字 + NUL，且终止符位置固定 */
  {
    CHAR16 Small[4];
    Small[3] = (CHAR16)0xDEAD;
    ASSERT_OK (GuiViewUtf8ToU16 ("你好", Small, 4));
    ASSERT_EQ (Small[0], 0x4F60);
    ASSERT_EQ (Small[1], 0x597D);
    ASSERT_EQ (Small[2], 0);
    ASSERT_EQ (GuiViewUtf8ToU16 ("你好", Small, 0), EFI_INVALID_PARAMETER);
    ASSERT_EQ (GuiViewUtf8ToU16 (NULL, Small, 4), EFI_SUCCESS);
    ASSERT_EQ (Small[0], 0);
  }
  /* ASCII → UCS-2：≥0x80 替换 '?'（schema 已保证 ASCII，此处防御） */
  {
    CHAR8 M[3];
    M[0] = 'a';
    M[1] = (CHAR8)0x80;
    M[2] = 0;
    ASSERT_OK (GuiViewAsciiToU16 (M, U, 64));
    ASSERT_EQ (U[0], 'a');
    ASSERT_EQ (U[1], '?');
    ASSERT_EQ (U[2], 0);
  }
  ASSERT_EQ (GuiViewU16ToUtf8 (U, NULL, 0), EFI_INVALID_PARAMETER);
  ASSERT_OK (GuiViewU16ToUtf8 (NULL, A, sizeof (A)));
  ASSERT_EQ (A[0], 0); /* IsU16 首参是 CHAR16；A 是 CHAR8，原意即空串 */

  /* 标记文本：灰显 '-'、危险 '!'、正常空串（不依赖图标/字体） */
  {
    CHAR16 M[4];
    GuiViewMarkerText (TRUE, FALSE, M, 4);
    ASSERT_TRUE (IsU16 (M, ""));
    GuiViewMarkerText (FALSE, TRUE, M, 4);
    ASSERT_TRUE (IsU16 (M, "-"));                     /* 灰显优先：不可用就别暗示"危险" */
    GuiViewMarkerText (TRUE, TRUE, M, 4);
    ASSERT_TRUE (IsU16 (M, "!"));
    GuiViewMarkerText (TRUE, TRUE, NULL, 0);          /* 不崩 */
  }
}

/* =======================================================================
   T22-14 bounded 字符串组装（应用层拼提示文案的唯一入口）
   ======================================================================= */
TEST (t22_14_str_helpers) {
  CHAR16 D[16];

  ASSERT_OK (GuiViewStrCopy (D, 16, U16 ("abc")));
  ASSERT_TRUE (IsU16 (D, "abc"));
  ASSERT_EQ (GuiViewStrCopy (D, 4, Z ("一二三四五")), EFI_BUFFER_TOO_SMALL);
  ASSERT_EQ (D[3], 0);                                /* 截断后仍是合法串 */
  ASSERT_OK (GuiViewStrCopy (D, 16, NULL));
  ASSERT_TRUE (IsU16 (D, ""));

  ASSERT_OK (GuiViewStrCopy (D, 16, U16 ("a")));
  ASSERT_OK (GuiViewStrCat (D, 16, U16 ("b")));
  ASSERT_OK (GuiViewStrCatZh (D, 16, "文件"));
  ASSERT_TRUE (IsSame (D, "ab文件"));
  ASSERT_OK (GuiViewStrCatNum (D, 16, 1234));
  ASSERT_TRUE (IsSame (D, "ab文件1234"));
  ASSERT_EQ (GuiViewStrCat (D, 16, Z ("超长超长超长超长超长")), EFI_BUFFER_TOO_SMALL);
  ASSERT_EQ (D[15], 0);

  ASSERT_EQ (GuiViewStrCat (NULL, 16, U16 ("x")), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewStrCopy (D, 0, U16 ("x")), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewStrCatZh (D, 16, NULL), EFI_SUCCESS);   /* 空文案 = 空操作 */
}

/* =======================================================================
   T23 键盘优先（S22 R6）：三张键位表 / lookup 优先级 / 焦点区 / 打字直达 / 键位条
   ======================================================================= */

/* Action 位掩码（GuiView.c 里的 KA_BIT 是内部宏，用例自己展开） */
#define KAK(A)  (1u << (UINT32)(A))

/* UTF-8 文案精确比对：UTF-8 相等就是字节序列相等（与被宿主逐字节强转的 U16() 无关） */
static BOOLEAN IsUtf8 (CONST CHAR8 *A, CONST CHAR8 *B) {
  UINTN  i;
  if (A == NULL || B == NULL) {
    return (BOOLEAN)(A == B);
  }
  for (i = 0; A[i] != 0; i++) {
    if (A[i] != B[i]) {
      return FALSE;
    }
  }
  return (BOOLEAN)(B[i] == 0);
}

/* needle 在 Hay 里出现的次数（用来验"成对绑定只渲染一次"） */
static UINTN CountSub (CONST CHAR16 *Hay, CONST CHAR8 *NeedleUtf8) {
  CONST CHAR16  *N = Z (NeedleUtf8);
  UINTN         i, j, Hits = 0;
  if (Hay == NULL) {
    return 0;
  }
  for (i = 0; Hay[i] != 0; i++) {
    for (j = 0; TRUE; j++) {
      if (N[j] == 0) {
        Hits++;
        break;
      }
      if (Hay[i + j] == 0 || Hay[i + j] != N[j]) {
        break;
      }
    }
  }
  return Hits;
}

/* 按 Action 找表下标（同一 Action 多行时返回第一条）；找不到返回 (UINTN)-1 */
static UINTN KaIdx (CONST GUI_KEY_BINDING *Tbl, UINTN Count, UINT32 Action) {
  UINTN  i;
  for (i = 0; i < Count; i++) {
    if (Tbl[i].Action == Action) {
      return i;
    }
  }
  return (UINTN)-1;
}

/* 查一个键的 Action（未命中返回 0，越界 Zone 也返回 0） */
static UINT32 KaOf (CONST GUI_KEY_BINDING *Tbl, UINTN Count, UINT16 Scan, CHAR16 Ch,
                    UINT32 Mods, UINT32 Zone) {
  GUI_KEY_IN             In;
  CONST GUI_KEY_BINDING  *B = NULL;
  In.Scan = Scan;
  In.Ch   = Ch;
  In.Mods = Mods;
  if (EFI_ERROR (GuiViewKeyLookup (Tbl, Count, &In, Zone, &B)) || B == NULL) {
    return 0;
  }
  return B->Action;
}

/* 打字直达的测试标签：12 行，行号前缀 + 大小写混排 + 两位序号各占其一 */
static CHAR16        G_Lbl[12][32];
static CONST CHAR16  *G_LblP[12];
#define G_LBL_N  12

/* 宿主 U16() 只有 8 个轮转槽，>8 条标签必须自己落盘（PutU16） */
static VOID UseLabels (VOID) {
  static CONST CHAR8 *const  T[G_LBL_N] = {
    "1. BootX64.efi", "2. Shell.efi",   "3. memtest.efi", "4. Readme.txt",
    "5. tools",       "6. Setup",       "7. boot",        "8. backup",
    "9. data",        "10. EFI",        "11. efi",        "12. zz"
  };
  UINTN  i;
  for (i = 0; i < G_LBL_N; i++) {
    PutU16 (G_Lbl[i], 32, T[i]);
    G_LblP[i] = G_Lbl[i];
  }
}

/* 喂一个裸字符键，返回是否被缓冲吸收 */
static BOOLEAN FeedCh (GUI_TYPEAHEAD *T, CHAR16 Ch, UINT32 Mods) {
  GUI_KEY_IN  In;
  BOOLEAN     Con = FALSE;
  In.Scan = 0;
  In.Ch   = Ch;
  In.Mods = Mods;
  if (EFI_ERROR (GuiViewTypeAheadFeed (T, &In, GUI_TYPEAHEAD_TIMEOUT_MS, &Con))) {
    return FALSE;
  }
  return Con;
}

/* 喂一个扫描码键 */
static BOOLEAN FeedScan (GUI_TYPEAHEAD *T, UINT16 Scan) {
  GUI_KEY_IN  In;
  BOOLEAN     Con = FALSE;
  In.Scan = Scan;
  In.Ch   = 0;
  In.Mods = GUI_MOD_NONE;
  if (EFI_ERROR (GuiViewTypeAheadFeed (T, &In, GUI_TYPEAHEAD_TIMEOUT_MS, &Con))) {
    return FALSE;
  }
  return Con;
}

/* =======================================================================
   T23-1 三张键位表：行数/文案与任务书逐条一致，audit 缺失位为 0
   ======================================================================= */
TEST (t23_1_tables_verbatim_and_audit) {
  struct { CONST GUI_KEY_BINDING  *B; CONST CHAR8 *Key; CONST CHAR8 *Desc; }  Spec[] = {
    /* 菜单页 */
    { &GuiViewKeysMenu[0],   "↑/↓",       "上一条 / 下一条（跳过灰显）" },
    { &GuiViewKeysMenu[6],   "Enter",     "执行选中项" },
    { &GuiViewKeysMenu[7],   "Esc",       "返回上级（菜单页=退出）" },
    { &GuiViewKeysMenu[9],   "Shift+Tab", "反向切换焦点区" },
    { &GuiViewKeysMenu[10],  "Ctrl+U",    "清空输入（不退出查找态）" },
    { &GuiViewKeysMenu[11],  "F2",        "重新读取 launcher.json（F3–F8/F10 留给 FM/Editor 既有 TUI 绑定）" },
    { &GuiViewKeysMenu[12],  "1-9 / 0",   "序号直跳（可连打多位，0=第10项）" },
    { &GuiViewKeysMenu[13],  "a-z",       "首字母查找（同前缀连打轮转）" },
    { &GuiViewKeysMenu[14],  "F1 / ?",    "显示本键位表" },
    /* '?' 是 F1 的别名行：KeyText/DescZh 与 F1 行**完全相同**，靠 KeyIsDup 去重，
       屏上只显示一条，但 GuiViewKeyLookup 能真查到 —— 别名必须在表里，
       不许在 core 里私加 if（GuiDemoCore.c 已把那条 shim 删掉）。 */
    { &GuiViewKeysMenu[15],  "F1 / ?",    "显示本键位表" },
    { &GuiViewKeysMenu[18],  "Ctrl+Q",    "退出图形界面" },
    /* 列表页 */
    { &GuiViewKeysList[10],  "F9",        "循环排序键（名称→大小→时间→扩展名）" },
    { &GuiViewKeysList[11],  "Ctrl+F9",   "翻转升序 / 降序（无 TextInputEx 时改按工具栏按钮）" },
    { &GuiViewKeysList[12],  "/",         "输入过滤关键字" },
    { &GuiViewKeysList[13],  "Ctrl+U",    "清空输入（不退出过滤态）" },
    { &GuiViewKeysList[14],  "Backspace", "删掉刚打的字符" },
    { &GuiViewKeysList[15],  "F2",        "重新扫描当前目录" },
    { &GuiViewKeysList[22],  "Ctrl+Q",    "退出图形界面" },
    /* 编辑页 */
    { &GuiViewKeysEditor[0], "方向键",     "移动光标（视口跟随）" },
    { &GuiViewKeysEditor[4], "PgUp/PgDn", "整页滚动" },
    { &GuiViewKeysEditor[6], "Home/End",  "文首 / 文末" },
    { &GuiViewKeysEditor[8], "Enter",     "执行源文件（.efi/.nsh，走二次确认）" },
    { &GuiViewKeysEditor[9], "Esc",       "返回文件列表" },
    { &GuiViewKeysEditor[12], "/",        "查找文本" },
    { &GuiViewKeysEditor[13], "F9",       "下一个命中" },
    { &GuiViewKeysEditor[14], "Ctrl+F9",  "上一个命中" },
    { &GuiViewKeysEditor[15], "Ctrl+U",   "清空输入（不退出查找态）" },
    { &GuiViewKeysEditor[16], "1-9 / 0",  "跳转到第 N 行" },
    { &GuiViewKeysEditor[17], "a-z",      "跳到下一行以此字母开头的行" },
    { &GuiViewKeysEditor[20], "Ctrl+Q",   "退出图形界面" }
  };
  CONST GUI_KEY_BINDING  *Tabs[3];
  UINTN                   Cnts[3];
  UINT32                  Missing;
  UINTN                   i, n;

  /* 行数 = 键位表行数（改表必须同步 docs 与本用例）。
     19/23/21 的差值来自 S22 R6 收敛：裸字母命令（R/S/F/N）全部撤出键位表，
     换成 F2 / F9 / Ctrl+F9 / `/`，并给每页补 '?' 帮助别名与 Ctrl+U 清空。 */
  ASSERT_EQ (GuiViewKeysMenuCount,   19);
  ASSERT_EQ (GuiViewKeysListCount,   23);
  ASSERT_EQ (GuiViewKeysEditorCount, 21);

  /* 必备动作全覆盖：MissingMask 非 0 = 该页存在"只有鼠标才做得到"的功能 */
  Missing = 0xFFFFFFFFu;
  ASSERT_OK (GuiViewKeyAudit (GuiViewKeysMenu, GuiViewKeysMenuCount, &Missing));
  ASSERT_EQ (Missing, 0);
  ASSERT_OK (GuiViewKeyAudit (GuiViewKeysList, GuiViewKeysListCount, &Missing));
  ASSERT_EQ (Missing, 0);
  ASSERT_OK (GuiViewKeyAudit (GuiViewKeysEditor, GuiViewKeysEditorCount, &Missing));
  ASSERT_EQ (Missing, 0);

  Tabs[0] = GuiViewKeysMenu;   Cnts[0] = GuiViewKeysMenuCount;
  Tabs[1] = GuiViewKeysList;   Cnts[1] = GuiViewKeysListCount;
  Tabs[2] = GuiViewKeysEditor; Cnts[2] = GuiViewKeysEditorCount;
  for (n = 0; n < 3; n++) {
    for (i = 0; i < Cnts[n]; i++) {
      CONST GUI_KEY_BINDING  *B = &Tabs[n][i];
      ASSERT_TRUE (B->Action != 0);
      ASSERT_EQ (B->Action & (B->Action - 1), 0);            /* 单 bit：一行一个语义 */
      ASSERT_TRUE (B->Action < KAK (GUI_KA_MAX));            /* 不许造枚举外的动作 */
      ASSERT_TRUE (B->KeyText != NULL && B->KeyText[0] != 0);
      ASSERT_TRUE (B->DescZh != NULL && B->DescZh[0] != 0);
      ASSERT_TRUE (B->Scan != 0 || B->Ch != 0);              /* Scan/Ch 全 0 = 死键 */
      ASSERT_EQ (B->Zones & ~0xFu, 0);                       /* 只有 4 个焦点区 */
      if (B->Scan == 0 && (B->Ch == 'a' || B->Ch == '0')) {
        ASSERT_TRUE (B->Action == KAK (GUI_KA_TYPE_LETTER) ||
                     B->Action == KAK (GUI_KA_TYPE_NUMBER)); /* 区间哨兵只用于直跳行 */
      }
    }
    /* 三页都必须能纯键盘退出，且都带上下/执行/返回/切区/直跳/帮助 */
    ASSERT_TRUE (KaIdx (Tabs[n], Cnts[n], KAK (GUI_KA_QUIT)) != (UINTN)-1);
    ASSERT_TRUE (KaIdx (Tabs[n], Cnts[n], KAK (GUI_KA_TYPE_NUMBER)) != (UINTN)-1);
    ASSERT_TRUE (KaIdx (Tabs[n], Cnts[n], KAK (GUI_KA_TYPE_LETTER)) != (UINTN)-1);
  }

  for (i = 0; i < sizeof (Spec) / sizeof (Spec[0]); i++) {
    ASSERT_TRUE (IsUtf8 (Spec[i].B->KeyText, Spec[i].Key));   /* 键名逐字 */
    ASSERT_TRUE (IsUtf8 (Spec[i].B->DescZh,  Spec[i].Desc));  /* 中文说明逐字 */
  }

  /* 空 Action 的表笔误必须被抓出来（静默漏检等于没有审计） */
  {
    GUI_KEY_BINDING  Bad[] = { { SCAN_UP, 0, GUI_MOD_NONE, 0, 0, "x", "y" } };
    ASSERT_EQ (GuiViewKeyAudit (Bad, 1, &Missing), EFI_INVALID_PARAMETER);
    ASSERT_EQ (GuiViewKeyAudit (NULL, 1, &Missing), EFI_INVALID_PARAMETER);
    ASSERT_EQ (GuiViewKeyAudit (GuiViewKeysMenu, 1, NULL), EFI_INVALID_PARAMETER);
    ASSERT_OK (GuiViewKeyAudit (GuiViewKeysMenu, 0, &Missing));
    ASSERT_EQ (Missing, GUI_KA_REQUIRED_COMMON);               /* 空表 = 全缺 */
  }
}

/* =======================================================================
   T23-2 页面→键位表：三个页面各归位，未知页面宁可不发表
   ======================================================================= */
TEST (t23_2_keys_for_page) {
  CONST GUI_KEY_BINDING  *T = (CONST GUI_KEY_BINDING *)0x1;
  UINTN                   C = 999;

  ASSERT_OK (GuiViewKeysForPage (GUI_VIEW_PAGE_MENU, &T, &C));
  ASSERT_TRUE (T == GuiViewKeysMenu);
  ASSERT_EQ (C, GuiViewKeysMenuCount);

  ASSERT_OK (GuiViewKeysForPage (GUI_VIEW_PAGE_LIST, &T, &C));
  ASSERT_TRUE (T == GuiViewKeysList);
  ASSERT_EQ (C, GuiViewKeysListCount);

  ASSERT_OK (GuiViewKeysForPage (GUI_VIEW_PAGE_EDITOR, &T, &C));
  ASSERT_TRUE (T == GuiViewKeysEditor);
  ASSERT_EQ (C, GuiViewKeysEditorCount);

  ASSERT_EQ (GuiViewKeysForPage (3, &T, &C), EFI_INVALID_PARAMETER);
  ASSERT_TRUE (T == NULL);                                     /* 出错也要把出参写实 */
  ASSERT_EQ (C, 0);
  ASSERT_EQ (GuiViewKeysForPage (0xFFFFFFFFu, &T, &C), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewKeysForPage (GUI_VIEW_PAGE_MENU, NULL, &C), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewKeysForPage (GUI_VIEW_PAGE_MENU, &T, NULL), EFI_INVALID_PARAMETER);
}

/* =======================================================================
   T23-3 lookup 优先级：表序即优先级 + 精确键位先于字符类 + Scan 先于 Ch
   ======================================================================= */
TEST (t23_3_lookup_precedence) {
  /* 故意把 a-z 区间行排在命令键之前：两趟匹配仍须让命令键赢 */
  GUI_KEY_BINDING  Order[] = {
    { 0, 'a', GUI_MOD_NONE, 0, KAK (GUI_KA_TYPE_LETTER), "a-z", "首字母查找" },
    { 0, 'r', GUI_MOD_NONE, 0, KAK (GUI_KA_RELOAD),      "R",   "重新读取" },
    { 0, '0', GUI_MOD_NONE, 0, KAK (GUI_KA_TYPE_NUMBER), "1-9", "序号直跳" },
    { 0, '9', GUI_MOD_NONE, 0, KAK (GUI_KA_VIEW_NEXT),   "9",   "精确数字另有他用" }
  };
  /* Scan 与 Ch 同时给出的行：只有 Scan 匹配得上（Scan 优先） */
  GUI_KEY_BINDING  Scan[] = {
    { SCAN_DOWN, 'r', GUI_MOD_NONE, 0, KAK (GUI_KA_MOVE_DOWN), "↓", "下" },
    { 0,         'r', GUI_MOD_NONE, 0, KAK (GUI_KA_RELOAD),    "R", "重读" }
  };
  CONST GUI_KEY_BINDING  *B = NULL;
  GUI_KEY_IN             In;

  /* 页面表：Enter / Tab / F2 / F9 / '/' 这类命令键不得被 a-z、0-9 区间吞掉 */
  ASSERT_EQ (KaOf (GuiViewKeysMenu, GuiViewKeysMenuCount, 0, 0x0D, GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_ACTIVATE));
  ASSERT_EQ (KaOf (GuiViewKeysMenu, GuiViewKeysMenuCount, 0, 0x09, GUI_MOD_NONE, GUI_FZ_TOOLBAR),
             KAK (GUI_KA_FOCUS_NEXT));
  ASSERT_EQ (KaOf (GuiViewKeysMenu, GuiViewKeysMenuCount, 0, 0x09, GUI_MOD_SHIFT, GUI_FZ_LIST),
             KAK (GUI_KA_FOCUS_PREV));
  /* 命令键一律 F 键 / Ctrl 组合 / 标点：页面命令不再占用裸字母（S22 R6 收敛） */
  ASSERT_EQ (KaOf (GuiViewKeysMenu, GuiViewKeysMenuCount, SCAN_F2, 0, GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_RELOAD));
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, SCAN_F2, 0, GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_RELOAD));
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, SCAN_F9, 0, GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_SORT_NEXT));
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, SCAN_F9, 0, GUI_MOD_CTRL, GUI_FZ_LIST),
             KAK (GUI_KA_SORT_REVERSE));
  ASSERT_EQ (KaOf (GuiViewKeysEditor, GuiViewKeysEditorCount, SCAN_F9, 0, GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_VIEW_NEXT));
  ASSERT_EQ (KaOf (GuiViewKeysEditor, GuiViewKeysEditorCount, SCAN_F9, 0, GUI_MOD_CTRL, GUI_FZ_LIST),
             KAK (GUI_KA_VIEW_PREV));
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, 0, '/', GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_FILTER));
  ASSERT_EQ (KaOf (GuiViewKeysEditor, GuiViewKeysEditorCount, 0, '/', GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_FILTER));
  ASSERT_EQ (KaOf (GuiViewKeysMenu, GuiViewKeysMenuCount, 0, 'u', GUI_MOD_CTRL, GUI_FZ_LIST),
             KAK (GUI_KA_TYPE_CLEAR));
  /* '?' 别名必须在表里（Z_ANY → 模态框里也能召唤帮助），不许在 core 里私加 if */
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, 0, '?', GUI_MOD_NONE, GUI_FZ_DIALOG),
             KAK (GUI_KA_HELP));
  /* 回归护栏：被撤掉的旧裸字母命令（r 重读 / r 反序 / s 排序 / f 过滤）必须回到跳转 */
  ASSERT_EQ (KaOf (GuiViewKeysMenu, GuiViewKeysMenuCount, 0, 'r', GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_TYPE_LETTER));
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, 0, 'r', GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_TYPE_LETTER));
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, 0, 's', GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_TYPE_LETTER));
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, 0, 'f', GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_TYPE_LETTER));
  ASSERT_EQ (KaOf (GuiViewKeysEditor, GuiViewKeysEditorCount, 0, 'n', GUI_MOD_SHIFT, GUI_FZ_LIST),
             0);                       /* Shift+N 已撤：Mods 精确相等，裸 n 才落 a-z 区间 */
  /* 没被命令占用的裸字母 / 裸数字落到直跳 */
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, 0, 'x', GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_TYPE_LETTER));
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, 0, '7', GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_TYPE_NUMBER));

  /* 表序被打乱时：精确匹配仍然优先于字符类（两趟匹配的根据） */
  ASSERT_EQ (KaOf (Order, 4, 0, 'r', GUI_MOD_NONE, GUI_FZ_LIST), KAK (GUI_KA_RELOAD));
  ASSERT_EQ (KaOf (Order, 4, 0, '9', GUI_MOD_NONE, GUI_FZ_LIST), KAK (GUI_KA_VIEW_NEXT));
  ASSERT_EQ (KaOf (Order, 4, 0, '5', GUI_MOD_NONE, GUI_FZ_LIST), KAK (GUI_KA_TYPE_NUMBER));
  ASSERT_EQ (KaOf (Order, 4, 0, 'q', GUI_MOD_NONE, GUI_FZ_LIST), KAK (GUI_KA_TYPE_LETTER));

  /* Scan 优先：脏 UnicodeChar 不影响功能键；纯字符键也不会冒充扫描码行 */
  ASSERT_EQ (KaOf (Scan, 2, SCAN_DOWN, 'x', GUI_MOD_NONE, GUI_FZ_LIST), KAK (GUI_KA_MOVE_DOWN));
  ASSERT_EQ (KaOf (Scan, 2, 0, 'r', GUI_MOD_NONE, GUI_FZ_LIST), KAK (GUI_KA_RELOAD));

  /* 修饰键必须精确相等：Ctrl/Shift 混进来就是另一个键（或没有键） */
  ASSERT_EQ (KaOf (GuiViewKeysMenu, GuiViewKeysMenuCount, 0, 0x09, GUI_MOD_CTRL, GUI_FZ_LIST), 0);
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, 0, 'n', GUI_MOD_CTRL, GUI_FZ_LIST), 0);
  ASSERT_EQ (KaOf (GuiViewKeysMenu, GuiViewKeysMenuCount, 0, 'q', GUI_MOD_CTRL, GUI_FZ_TOOLBAR),
             KAK (GUI_KA_QUIT));
  ASSERT_EQ (KaOf (GuiViewKeysMenu, GuiViewKeysMenuCount, 0, 'q', GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_TYPE_LETTER));                          /* 裸 q 仍属查找 */

  /* 出参纪律：NULL 入参报参数错；未命中 *Out=NULL、返回 NOT_FOUND */
  In.Scan = SCAN_F2; In.Ch = 0; In.Mods = GUI_MOD_ALT;          /* ALT 不匹配表里的裸 F2 */
  B = (CONST GUI_KEY_BINDING *)0x2;
  ASSERT_EQ (GuiViewKeyLookup (GuiViewKeysMenu, GuiViewKeysMenuCount, &In, GUI_FZ_LIST, &B),
             EFI_NOT_FOUND);
  ASSERT_TRUE (B == NULL);
  ASSERT_EQ (GuiViewKeyLookup (NULL, 1, &In, GUI_FZ_LIST, &B), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewKeyLookup (GuiViewKeysMenu, GuiViewKeysMenuCount, NULL, GUI_FZ_LIST, &B),
             EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewKeyLookup (GuiViewKeysMenu, GuiViewKeysMenuCount, &In, GUI_FZ_LIST, NULL),
             EFI_INVALID_PARAMETER);
}

/* =======================================================================
   T23-4 Zones 生效：DIALOG 键只在模态区、Zones=0 全区、越界 Zone 报错
   ======================================================================= */
TEST (t23_4_lookup_zones) {
  CONST GUI_KEY_BINDING  *B = NULL;
  GUI_KEY_IN             In;

  /* Y/N 是模态专属：主列表里同一个字母属于首字母查找 */
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, 0, 'y', GUI_MOD_NONE, GUI_FZ_DIALOG),
             KAK (GUI_KA_CONFIRM_YES));
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, 0, 'n', GUI_MOD_NONE, GUI_FZ_DIALOG),
             KAK (GUI_KA_CONFIRM_NO));
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, 0, 'y', GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_TYPE_LETTER));
  /* 反向：a-z 的 Zones 不含 DIALOG，模态框里打字母不会被跳转抢走 */
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, 0, 'x', GUI_MOD_NONE, GUI_FZ_DIALOG), 0);
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, 0, '5', GUI_MOD_NONE, GUI_FZ_DIALOG), 0);
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, SCAN_UP, 0, GUI_MOD_NONE, GUI_FZ_DIALOG),
             0);                                                 /* ↑/↓ Zones=LIST */

  /* Zones=0 的 F1 在任何区都能召唤帮助（含模态框里） */
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, SCAN_F1, 0, GUI_MOD_NONE, GUI_FZ_TOOLBAR),
             KAK (GUI_KA_HELP));
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, SCAN_F1, 0, GUI_MOD_NONE, GUI_FZ_DIALOG),
             KAK (GUI_KA_HELP));

  /* Tab 的 Zones=三个基础区：模态框里 Tab 出不去（模态抢占的前提） */
  ASSERT_EQ (KaOf (GuiViewKeysMenu, GuiViewKeysMenuCount, 0, 0x09, GUI_MOD_NONE, GUI_FZ_HEADER),
             KAK (GUI_KA_FOCUS_NEXT));
  ASSERT_EQ (KaOf (GuiViewKeysMenu, GuiViewKeysMenuCount, 0, 0x09, GUI_MOD_NONE, GUI_FZ_DIALOG), 0);
  /* Esc 的 Zones=LIST|DIALOG（任务书指定）：HEADER/TOOLBAR 里要先 Tab 回主区 */
  ASSERT_EQ (KaOf (GuiViewKeysMenu, GuiViewKeysMenuCount, SCAN_ESC, 0, GUI_MOD_NONE, GUI_FZ_HEADER),
             0);

  /* 兜底编码：0x1B 当 Esc、0x7F 当退格（USB/串口两条实测路径） */
  ASSERT_EQ (KaOf (GuiViewKeysMenu, GuiViewKeysMenuCount, 0, 0x1B, GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_BACK));
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, 0, 0x08, GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_TYPE_BACKSPACE));
  ASSERT_EQ (KaOf (GuiViewKeysList, GuiViewKeysListCount, 0, 0x7F, GUI_MOD_NONE, GUI_FZ_LIST),
             KAK (GUI_KA_TYPE_BACKSPACE));

  /* 越界焦点区 / 空表：分别报参数错与 NOT_FOUND，都不许崩 */
  In.Scan = SCAN_UP; In.Ch = 0; In.Mods = GUI_MOD_NONE;
  B = (CONST GUI_KEY_BINDING *)0x3;
  ASSERT_EQ (GuiViewKeyLookup (GuiViewKeysMenu, GuiViewKeysMenuCount, &In, GUI_FZ_COUNT, &B),
             EFI_INVALID_PARAMETER);
  ASSERT_TRUE (B == NULL);
  ASSERT_EQ (GuiViewKeyLookup (GuiViewKeysMenu, 0, &In, GUI_FZ_LIST, &B), EFI_NOT_FOUND);
  ASSERT_TRUE (B == NULL);
}

/* =======================================================================
   T23-5 焦点区：Tab/Shift+Tab 环绕、模态抢占与还原、非法位丢弃
   ======================================================================= */
TEST (t23_5_focus_zones) {
  GUI_FOCUS_STATE  F;

  ASSERT_EQ (GuiViewFocusInit (NULL, GUI_FZ_BASE_MASK), EFI_INVALID_PARAMETER);
  ASSERT_OK (GuiViewFocusInit (&F, GUI_FZ_BASE_MASK));
  ASSERT_EQ (F.Present, GUI_FZ_BASE_MASK);
  ASSERT_EQ (F.Current, GUI_FZ_LIST);
  ASSERT_FALSE (F.Modal);
  ASSERT_EQ (F.PreModalZone, GUI_FZ_LIST);
  ASSERT_TRUE (GuiViewFocusHas (&F, GUI_FZ_TOOLBAR));
  ASSERT_FALSE (GuiViewFocusHas (&F, GUI_FZ_DIALOG));
  ASSERT_FALSE (GuiViewFocusHas (&F, GUI_FZ_COUNT));           /* 越界区：FALSE 而不是读脏 */
  ASSERT_FALSE (GuiViewFocusHas (NULL, GUI_FZ_LIST));

  /* Tab 前进 + 环绕（指针不存在时也必须走得通） */
  ASSERT_OK (GuiViewFocusMove (&F, 1));  ASSERT_EQ (F.Current, GUI_FZ_HEADER);
  ASSERT_OK (GuiViewFocusMove (&F, 1));  ASSERT_EQ (F.Current, GUI_FZ_TOOLBAR);
  ASSERT_OK (GuiViewFocusMove (&F, 1));  ASSERT_EQ (F.Current, GUI_FZ_LIST);
  ASSERT_OK (GuiViewFocusMove (&F, -1)); ASSERT_EQ (F.Current, GUI_FZ_TOOLBAR);
  ASSERT_OK (GuiViewFocusMove (&F, 0));  ASSERT_EQ (F.Current, GUI_FZ_TOOLBAR);  /* 原地 */

  /* 非法 Present：DIALOG 位丢弃（模态区只能由 EnterModal 占用），LIST 强制保留 */
  ASSERT_OK (GuiViewFocusInit (&F, 0xFFFFFFFFu));
  ASSERT_EQ (F.Present, GUI_FZ_BASE_MASK);
  /* 只有 HEADER 的页面：主区 LIST 被强制补上，否则 Tab 无处落脚 */
  ASSERT_OK (GuiViewFocusInit (&F, GUI_FZ_BIT (GUI_FZ_HEADER)));
  ASSERT_EQ (F.Present, GUI_FZ_BIT (GUI_FZ_LIST) | GUI_FZ_BIT (GUI_FZ_HEADER));
  ASSERT_EQ (F.Current, GUI_FZ_LIST);
  ASSERT_OK (GuiViewFocusMove (&F, 1));
  ASSERT_EQ (F.Current, GUI_FZ_HEADER);
  ASSERT_OK (GuiViewFocusMove (&F, 1));
  ASSERT_EQ (F.Current, GUI_FZ_LIST);                           /* 两区之间环绕 */
  /* 只有一个区的页面：Tab 绕一圈回到自己，不报错也不丢焦点 */
  ASSERT_OK (GuiViewFocusInit (&F, 0));
  ASSERT_EQ (F.Present, GUI_FZ_BIT (GUI_FZ_LIST));
  ASSERT_OK (GuiViewFocusMove (&F, 1));
  ASSERT_EQ (F.Current, GUI_FZ_LIST);
  ASSERT_OK (GuiViewFocusMove (&F, -1));
  ASSERT_EQ (F.Current, GUI_FZ_LIST);

  /* 模态：从 HEADER 开对话框 → Tab 出不去 → 关闭后还原 HEADER */
  ASSERT_OK (GuiViewFocusInit (&F, GUI_FZ_BASE_MASK));
  ASSERT_OK (GuiViewFocusMove (&F, 1));
  ASSERT_EQ (F.Current, GUI_FZ_HEADER);
  ASSERT_OK (GuiViewFocusEnterModal (&F));
  ASSERT_TRUE (GuiViewFocusIsModal (&F));
  ASSERT_EQ (F.Current, GUI_FZ_DIALOG);
  ASSERT_TRUE (GuiViewFocusHas (&F, GUI_FZ_DIALOG));            /* 模态在 = DIALOG 可用 */
  ASSERT_OK (GuiViewFocusMove (&F, 1));  ASSERT_EQ (F.Current, GUI_FZ_DIALOG);
  ASSERT_OK (GuiViewFocusMove (&F, -1)); ASSERT_EQ (F.Current, GUI_FZ_DIALOG);
  ASSERT_OK (GuiViewFocusEnterModal (&F));                      /* 重入幂等：原区不被覆盖 */
  ASSERT_EQ (F.PreModalZone, GUI_FZ_HEADER);
  ASSERT_OK (GuiViewFocusExitModal (&F));
  ASSERT_FALSE (GuiViewFocusIsModal (&F));
  ASSERT_EQ (F.Current, GUI_FZ_HEADER);
  ASSERT_OK (GuiViewFocusExitModal (&F));                       /* 二次退出幂等 */
  ASSERT_EQ (F.Current, GUI_FZ_HEADER);
  ASSERT_EQ (GuiViewFocusEnterModal (NULL), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewFocusExitModal (NULL), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewFocusMove (NULL, 1), EFI_INVALID_PARAMETER);
  ASSERT_FALSE (GuiViewFocusIsModal (NULL));

  /* 原区在模态期间消失（页面切换）：还原失败时退回主区，不许停在 DIALOG */
  ASSERT_OK (GuiViewFocusEnterModal (&F));
  F.Present = GUI_FZ_BIT (GUI_FZ_LIST);
  ASSERT_OK (GuiViewFocusExitModal (&F));
  ASSERT_EQ (F.Current, GUI_FZ_LIST);
  ASSERT_FALSE (F.Modal);
}

/* =======================================================================
   T23-6 数字直跳：1-based、单按 '0' = 第 10 项、多位与越界钳制
   ======================================================================= */
TEST (t23_6_typeahead_digits) {
  GUI_TYPEAHEAD  T;
  UINTN          R, H;

  UseLabels ();
  GuiViewTypeAheadInit (&T);

  ASSERT_TRUE (FeedCh (&T, '3', GUI_MOD_NONE));
  ASSERT_TRUE (T.Numeric);
  ASSERT_EQ (T.Len, 1);
  R = 777; H = 777;
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, &H));
  ASSERT_EQ (R, 2);                                             /* '3' → 第 3 项 = 下标 2 */
  ASSERT_EQ (H, 1);                                             /* 一个序号只有一个落点 */

  GuiViewTypeAheadReset (&T);
  ASSERT_TRUE (FeedCh (&T, '1', GUI_MOD_NONE));
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, &H));
  ASSERT_EQ (R, 0);

  /* 单按 '0' = 第 10 项（与 TUI ListHandleKey 一致）；多位 "10" 同样是第 10 项 */
  GuiViewTypeAheadReset (&T);
  ASSERT_TRUE (FeedCh (&T, '0', GUI_MOD_NONE));
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, &H));
  ASSERT_EQ (R, 9);
  ASSERT_TRUE (IsU16 (G_LblP[9], "10. EFI"));                    /* 标签确实在下标 9 */
  GuiViewTypeAheadReset (&T);
  ASSERT_TRUE (FeedCh (&T, '1', GUI_MOD_NONE));
  ASSERT_TRUE (FeedCh (&T, '0', GUI_MOD_NONE));
  ASSERT_EQ (T.Len, 2);
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, &H));
  ASSERT_EQ (R, 9);

  /* 越界钳到末行（而不是"什么也不做"），0 / "00" 不是合法序号 */
  GuiViewTypeAheadReset (&T);
  ASSERT_TRUE (FeedCh (&T, '9', GUI_MOD_NONE));
  ASSERT_TRUE (FeedCh (&T, '9', GUI_MOD_NONE));
  R = 777;
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, &H));
  ASSERT_EQ (R, G_LBL_N - 1);
  GuiViewTypeAheadReset (&T);
  ASSERT_TRUE (FeedCh (&T, '0', GUI_MOD_NONE));
  ASSERT_TRUE (FeedCh (&T, '0', GUI_MOD_NONE));
  R = 777;
  ASSERT_EQ (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, &H),
             EFI_NOT_FOUND);
  ASSERT_EQ (R, 777);

  /* 只有 5 行时按 '9' → 钳到末行（越界提示靠高亮，不靠拒绝） */
  GuiViewTypeAheadReset (&T);
  ASSERT_TRUE (FeedCh (&T, '9', GUI_MOD_NONE));
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, 5, NULL, GUI_TYPEAHEAD_NONE, &R, &H));
  ASSERT_EQ (R, 4);

  /* 目标灰显：向后环绕找第一个可用行；全灰显则不动 */
  {
    BOOLEAN  En[G_LBL_N];
    UINTN    i;
    for (i = 0; i < G_LBL_N; i++) {
      En[i] = TRUE;
    }
    En[7] = FALSE;
    GuiViewTypeAheadReset (&T);
    ASSERT_TRUE (FeedCh (&T, '8', GUI_MOD_NONE));                /* 序号 8 = 下标 7（灰显） */
    ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, En, GUI_TYPEAHEAD_NONE, &R, &H));
    ASSERT_EQ (R, 8);
    for (i = 0; i < G_LBL_N; i++) {
      En[i] = FALSE;
    }
    R = 777;
    ASSERT_EQ (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, En, GUI_TYPEAHEAD_NONE, &R, &H),
               EFI_NOT_FOUND);
    ASSERT_EQ (R, 777);
  }
}

/* =======================================================================
   T23-7 字母直跳：大小写无关前缀 + 同前缀连打轮转 + 环绕 + 前缀收窄
   ======================================================================= */
TEST (t23_7_typeahead_letters) {
  GUI_TYPEAHEAD  T;
  UINTN          R, H, i;

  UseLabels ();
  GuiViewTypeAheadInit (&T);

  /* 'b' 命中 3 行（0/6/7，行号前缀不参与匹配）；From 无效 → 从首行起 */
  ASSERT_TRUE (FeedCh (&T, 'b', GUI_MOD_NONE));
  ASSERT_FALSE (T.Numeric);
  ASSERT_EQ (T.Len, 1);
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, &H));
  ASSERT_EQ (H, 3);
  ASSERT_EQ (R, 0);

  /* 轮转：From 严格取"之后"，到底环绕回第一条（同前缀连打 = 下一个命中） */
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, 0, &R, &H));
  ASSERT_EQ (R, 6);
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, 6, &R, &H));
  ASSERT_EQ (R, 7);
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, 7, &R, &H));
  ASSERT_EQ (R, 0);
  ASSERT_EQ (H, 3);
  /* 落在末行之后也环绕（From 越界 = 从头数） */
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, G_LBL_N + 3, &R, &H));
  ASSERT_EQ (R, 0);

  /* 大写 'B' 与小写同义（大小写无关） */
  GuiViewTypeAheadReset (&T);
  ASSERT_TRUE (FeedCh (&T, 'B', GUI_MOD_NONE));
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, &H));
  ASSERT_EQ (H, 3);

  /* 同字符连打不延长缓冲（否则永远轮转不起来） */
  for (i = 0; i < 3; i++) {
    ASSERT_TRUE (FeedCh (&T, 'b', GUI_MOD_NONE));
  }
  ASSERT_EQ (T.Len, 1);
  ASSERT_EQ (T.Buf[0], 'B');                 /* 缓冲存实际敲入的字符；大小写无关只作用于匹配 */

  /* 换一个字母 = 前缀变长，命中集收窄："bo" → 0/6；"ba" → 7 */
  ASSERT_TRUE (FeedCh (&T, 'o', GUI_MOD_NONE));
  ASSERT_EQ (T.Len, 2);
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, &H));
  ASSERT_EQ (H, 2);
  ASSERT_TRUE (R == 0 || R == 6);
  GuiViewTypeAheadReset (&T);
  ASSERT_TRUE (FeedCh (&T, 'b', GUI_MOD_NONE));
  ASSERT_TRUE (FeedCh (&T, 'a', GUI_MOD_NONE));
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, &H));
  ASSERT_EQ (R, 7);
  ASSERT_EQ (H, 1);

  /* 两位序号前缀的行也能按正文命中（"10. EFI" 按 "E" 比） */
  GuiViewTypeAheadReset (&T);
  ASSERT_TRUE (FeedCh (&T, 'e', GUI_MOD_NONE));
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, &H));
  ASSERT_EQ (H, 2);
  ASSERT_EQ (R, 9);
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, 9, &R, &H));
  ASSERT_EQ (R, 10);
  /* 大小写混合的 "efi" 前缀：EFI / efi 两行都算命中 */
  GuiViewTypeAheadReset (&T);
  ASSERT_TRUE (FeedCh (&T, 'e', GUI_MOD_NONE));
  ASSERT_TRUE (FeedCh (&T, 'f', GUI_MOD_NONE));
  ASSERT_TRUE (FeedCh (&T, 'i', GUI_MOD_NONE));
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, &H));
  ASSERT_EQ (H, 2);

  /* Enabled 过滤掉全部命中 → NOT_FOUND，Hits=0 */
  {
    BOOLEAN  En[G_LBL_N];
    for (i = 0; i < G_LBL_N; i++) {
      En[i] = (BOOLEAN)(i != 0 && i != 6 && i != 7);
    }
    GuiViewTypeAheadReset (&T);
    ASSERT_TRUE (FeedCh (&T, 'b', GUI_MOD_NONE));
    R = 777;
    ASSERT_EQ (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, En, GUI_TYPEAHEAD_NONE, &R, &H),
               EFI_NOT_FOUND);
    ASSERT_EQ (H, 0);
    ASSERT_EQ (R, 777);
  }
}

/* =======================================================================
   T23-8 无命中不改状态：*Row 不写、Hits 归零、空缓冲/NULL 入参各有明确行为
   ======================================================================= */
TEST (t23_8_typeahead_no_hit) {
  GUI_TYPEAHEAD  T;
  UINTN          R, H;

  UseLabels ();
  GuiViewTypeAheadInit (&T);
  R = 4242; H = 4242;

  /* 空缓冲：NOT_FOUND 且 *Row / *Hits 不被写成"看起来有效"的值 */
  ASSERT_EQ (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, &H),
             EFI_NOT_FOUND);
  ASSERT_EQ (R, 4242);
  ASSERT_EQ (H, 0);

  /* 'q' 开头的标签不存在 */
  ASSERT_TRUE (FeedCh (&T, 'q', GUI_MOD_NONE));
  ASSERT_EQ (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, &H),
             EFI_NOT_FOUND);
  ASSERT_EQ (R, 4242);
  ASSERT_EQ (H, 0);

  /* NULL 标签行视为空行，永不命中（数据源缺项时不许崩） */
  {
    CONST CHAR16  *L[3];
    L[0] = NULL;
    L[1] = G_LblP[0];
    L[2] = NULL;
    GuiViewTypeAheadReset (&T);
    ASSERT_TRUE (FeedCh (&T, 'b', GUI_MOD_NONE));
    R = 4242;
    ASSERT_OK (GuiViewTypeAheadLocate (&T, L, 3, NULL, GUI_TYPEAHEAD_NONE, &R, &H));
    ASSERT_EQ (R, 1);
    ASSERT_EQ (H, 1);
    GuiViewTypeAheadReset (&T);
    ASSERT_TRUE (FeedCh (&T, 'z', GUI_MOD_NONE));
    R = 4242;                                  /* 哨兵重挂：上一次 'b' 命中已把 R 写成 1 */
    ASSERT_EQ (GuiViewTypeAheadLocate (&T, L, 3, NULL, GUI_TYPEAHEAD_NONE, &R, &H), EFI_NOT_FOUND);
    ASSERT_EQ (R, 4242);
  }

  /* 空列表 / NULL 参数 / T=NULL：都是"别动视图" */
  GuiViewTypeAheadReset (&T);
  ASSERT_TRUE (FeedCh (&T, 'b', GUI_MOD_NONE));
  R = 4242;
  ASSERT_EQ (GuiViewTypeAheadLocate (&T, G_LblP, 0, NULL, GUI_TYPEAHEAD_NONE, &R, &H),
             EFI_NOT_FOUND);
  ASSERT_EQ (R, 4242);
  R = 4242;
  ASSERT_EQ (GuiViewTypeAheadLocate (&T, NULL, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, &H),
             EFI_INVALID_PARAMETER);
  R = 4242;
  ASSERT_EQ (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, NULL, &H),
             EFI_INVALID_PARAMETER);
  R = 4242;
  ASSERT_EQ (GuiViewTypeAheadLocate (NULL, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, NULL),
             EFI_NOT_FOUND);
  ASSERT_EQ (R, 4242);
  /* Hits 可 NULL（只要落点、不关心计数） */
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &R, NULL));
  ASSERT_EQ (R, 0);
  /* NULL 状态指针的助手不崩 */
  GuiViewTypeAheadInit (NULL);
  GuiViewTypeAheadReset (NULL);
}

/* =======================================================================
   T23-9 缓冲生命周期：超时清空、退格缩短、缓冲满静默丢弃、回显
   ======================================================================= */
TEST (t23_9_typeahead_buffer) {
  GUI_TYPEAHEAD  T;
  UINTN          i, H;
  CHAR16         E[32];
  BOOLEAN        En;

  UseLabels ();
  GuiViewTypeAheadInit (&T);

  /* NULL 状态 = 没有待处理输入；空缓冲谈不上过期 */
  ASSERT_TRUE (GuiViewTypeAheadExpired (NULL, 1000, GUI_TYPEAHEAD_TIMEOUT_MS));
  ASSERT_FALSE (GuiViewTypeAheadExpired (&T, 1000, GUI_TYPEAHEAD_TIMEOUT_MS));

  /* 打点 → 窗口内不 expired → 静默满 1200ms 清空（起点只记一次，不滑动） */
  ASSERT_TRUE (FeedCh (&T, 'b', GUI_MOD_NONE));
  ASSERT_TRUE (T.Active);
  ASSERT_FALSE (GuiViewTypeAheadExpired (&T, 1000, 1200));
  ASSERT_EQ (T.LastMs, 1000);
  ASSERT_FALSE (GuiViewTypeAheadExpired (&T, 2199, 1200));
  ASSERT_EQ (T.LastMs, 1000);                                   /* 窗口起点不许被推走 */
  T.LastRow = 5;
  ASSERT_TRUE (GuiViewTypeAheadExpired (&T, 2200, 1200));
  ASSERT_EQ (T.Len, 0);
  ASSERT_FALSE (T.Active);
  ASSERT_FALSE (T.Numeric);
  ASSERT_EQ (T.Buf[0], 0);
  ASSERT_EQ (T.CycleFrom, GUI_TYPEAHEAD_NONE);
  ASSERT_EQ (T.LastRow, 5);                                     /* 落点刻意保留供高亮 */
  /* 时钟回拨（tick=0 起步 / 计数器复位）：当作过期，不许卡在"永远窗口内" */
  ASSERT_TRUE (FeedCh (&T, 'e', GUI_MOD_NONE));
  ASSERT_FALSE (GuiViewTypeAheadExpired (&T, 5000, 1200));
  ASSERT_TRUE (GuiViewTypeAheadExpired (&T, 4000, 1200));
  ASSERT_FALSE (T.Active);

  /* 退格：缩短缓冲；退到空则本轮结束（再退格交回页面语义） */
  GuiViewTypeAheadInit (&T);
  ASSERT_TRUE (FeedCh (&T, 'b', GUI_MOD_NONE));
  ASSERT_TRUE (FeedCh (&T, 'a', GUI_MOD_NONE));
  ASSERT_TRUE (FeedCh (&T, 'c', GUI_MOD_NONE));
  ASSERT_EQ (T.Len, 3);
  ASSERT_OK (GuiViewTypeAheadEcho (&T, E, 32));
  ASSERT_TRUE (IsU16 (E, "bac"));
  ASSERT_TRUE (FeedCh (&T, 0x08, GUI_MOD_NONE));
  ASSERT_EQ (T.Len, 2);
  ASSERT_EQ (T.Buf[2], 0);
  ASSERT_TRUE (FeedCh (&T, 0x7F, GUI_MOD_NONE));                /* DEL 与 BS 同义 */
  ASSERT_EQ (T.Len, 1);
  ASSERT_TRUE (FeedCh (&T, 0x08, GUI_MOD_NONE));
  ASSERT_EQ (T.Len, 0);
  ASSERT_FALSE (T.Active);
  ASSERT_FALSE (FeedCh (&T, 0x08, GUI_MOD_NONE));               /* 空缓冲：退格归页面 */

  /* 缓冲满 8 字符：后续键不追加但仍算吸收（不许吞掉用户按键） */
  GuiViewTypeAheadInit (&T);
  for (i = 0; i < 10; i++) {
    ASSERT_TRUE (FeedCh (&T, (CHAR16)('a' + i), GUI_MOD_NONE));
  }
  ASSERT_EQ (T.Len, GUI_TYPEAHEAD_MAX_CHARS);
  ASSERT_EQ (T.Buf[GUI_TYPEAHEAD_MAX_CHARS], 0);                /* 永远留得下 NUL */
  ASSERT_OK (GuiViewTypeAheadEcho (&T, E, 32));
  ASSERT_TRUE (IsU16 (E, "abcdefgh"));

  /* 回显：空缓冲是空串不是错误；装不下时截断仍 NUL 结尾 */
  GuiViewTypeAheadInit (&T);
  ASSERT_OK (GuiViewTypeAheadEcho (&T, E, 32));
  ASSERT_EQ (E[0], 0);
  ASSERT_EQ (GuiViewTypeAheadEcho (&T, NULL, 32), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewTypeAheadEcho (&T, E, 0), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewTypeAheadEcho (NULL, E, 32), EFI_SUCCESS);
  ASSERT_EQ (GuiViewTypeAheadEcho (&T, E, 1), EFI_SUCCESS);      /* 空缓冲：1 单元就够写 NUL */
  ASSERT_TRUE (FeedCh (&T, 'z', GUI_MOD_NONE));
  ASSERT_EQ (GuiViewTypeAheadEcho (&T, E, 1), EFI_BUFFER_TOO_SMALL);
  ASSERT_EQ (E[0], 0);                                          /* 装不下 → 空串而非脏数据 */
  ASSERT_OK (GuiViewTypeAheadEcho (&T, E, 2));
  ASSERT_EQ (E[0], 'z');
  ASSERT_EQ (E[1], 0);

  /* 不喂进缓冲的键：扫描码、组合键、空格（交回页面处理） */
  GuiViewTypeAheadInit (&T);
  ASSERT_FALSE (FeedScan (&T, SCAN_UP));
  ASSERT_FALSE (FeedScan (&T, SCAN_ESC));
  ASSERT_FALSE (FeedCh (&T, ' ', GUI_MOD_NONE));
  ASSERT_FALSE (FeedCh (&T, 'q', GUI_MOD_CTRL));
  ASSERT_FALSE (FeedCh (&T, 0x4E2D, GUI_MOD_NONE));             /* 全角/中文不入缓冲 */
  ASSERT_EQ (T.Len, 0);
  ASSERT_EQ (GuiViewTypeAheadFeed (NULL, NULL, 1200, &En), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewTypeAheadFeed (&T, NULL, 1200, &En), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewTypeAheadFeed (&T, NULL, 1200, NULL), EFI_INVALID_PARAMETER);

  /* 首字符定模式：数字后打字母 → 结束本轮转字母；数字模式里打 '-' 也转字母 */
  GuiViewTypeAheadInit (&T);
  ASSERT_TRUE (FeedCh (&T, '1', GUI_MOD_NONE));
  ASSERT_TRUE (T.Numeric);
  ASSERT_TRUE (FeedCh (&T, 'b', GUI_MOD_NONE));
  ASSERT_FALSE (T.Numeric);
  ASSERT_EQ (T.Len, 1);
  ASSERT_EQ (T.Buf[0], 'b');
  GuiViewTypeAheadInit (&T);
  ASSERT_TRUE (FeedCh (&T, '2', GUI_MOD_NONE));
  ASSERT_TRUE (FeedCh (&T, '3', GUI_MOD_NONE));
  ASSERT_TRUE (T.Numeric);
  ASSERT_EQ (T.Len, 2);
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &i, &H));
  ASSERT_EQ (i, G_LBL_N - 1);                                   /* "23" 越界 → 钳到末行 */
  GuiViewTypeAheadInit (&T);
  ASSERT_TRUE (FeedCh (&T, '2', GUI_MOD_NONE));
  ASSERT_TRUE (FeedCh (&T, '0', GUI_MOD_NONE));
  ASSERT_OK (GuiViewTypeAheadLocate (&T, G_LblP, G_LBL_N, NULL, GUI_TYPEAHEAD_NONE, &i, &H));
  ASSERT_EQ (i, G_LBL_N - 1);                                   /* "20" 越界钳到末行 */
}

/* =======================================================================
   T23-10 序号前缀：宽度按 Total 位数右对齐（TUI ListDraw 的 Pref 同款）+ 剥离
   ======================================================================= */
TEST (t23_10_row_number_prefix) {
  CHAR16        A[24];
  CONST CHAR16  *S;

  ASSERT_EQ (GuiViewRowNumber (0, 9, NULL, 16), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewRowNumber (0, 9, A, 0), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewRowNumber ((UINTN)-1, 9, A, 16), EFI_INVALID_PARAMETER);
  ASSERT_EQ (A[0], 0);                                       /* 非法行号也要把出参写干净 */

  ASSERT_OK (GuiViewRowNumber (0, 9, A, 24));
  ASSERT_TRUE (IsU16 (A, "1. "));                            /* 一位数：无前导空格 */
  ASSERT_EQ (A[3], 0);
  ASSERT_OK (GuiViewRowNumber (8, 9, A, 24));
  ASSERT_TRUE (IsU16 (A, "9. "));
  ASSERT_OK (GuiViewRowNumber (0, 12, A, 24));
  ASSERT_TRUE (IsU16 (A, " 1. "));                           /* 两位数：右对齐补空格 */
  ASSERT_EQ (A[4], 0);
  ASSERT_OK (GuiViewRowNumber (9, 12, A, 24));
  ASSERT_TRUE (IsU16 (A, "10. "));
  ASSERT_OK (GuiViewRowNumber (11, 12, A, 24));
  ASSERT_TRUE (IsU16 (A, "12. "));
  ASSERT_OK (GuiViewRowNumber (4, 100, A, 24));
  ASSERT_TRUE (IsU16 (A, "  5. "));                          /* 三位数：两格缩进 */
  ASSERT_OK (GuiViewRowNumber (99, 100, A, 24));
  ASSERT_TRUE (IsU16 (A, "100. "));
  /* Total=0（空目录）也要给出可对齐的前缀，不许产 "" 或 ". " */
  ASSERT_OK (GuiViewRowNumber (0, 0, A, 24));
  ASSERT_TRUE (IsU16 (A, "1. "));
  /* 行号超出 Total：按行号自身宽度，不许自截断成 "9. " */
  ASSERT_OK (GuiViewRowNumber (9, 9, A, 24));
  ASSERT_TRUE (IsU16 (A, "10. "));

  /* 缓冲不足：截断但仍是合法串 */
  ASSERT_OK (GuiViewRowNumber (0, 12, A, 5));
  ASSERT_TRUE (IsU16 (A, " 1. "));
  ASSERT_EQ (GuiViewRowNumber (0, 12, A, 4), EFI_BUFFER_TOO_SMALL);
  ASSERT_EQ (A[3], 0);
  ASSERT_EQ (GuiViewRowNumber (0, 12, A, 1), EFI_BUFFER_TOO_SMALL);
  ASSERT_EQ (A[0], 0);

  /* 剥前缀：数字后必须是点才算序号；"3D.pdf" 这种要原样保留 */
  S = GuiViewLabelSkipNumber (U16 ("10. EFI"));
  ASSERT_TRUE (IsU16 (S, "EFI"));
  S = GuiViewLabelSkipNumber (U16 ("  3. Shell"));
  ASSERT_TRUE (IsU16 (S, "Shell"));
  S = GuiViewLabelSkipNumber (U16 ("1.\tEFI"));
  ASSERT_TRUE (IsU16 (S, "EFI"));
  S = GuiViewLabelSkipNumber (U16 ("12.EFI"));               /* 无空格也剥 */
  ASSERT_TRUE (IsU16 (S, "EFI"));
  S = GuiViewLabelSkipNumber (U16 ("007. x"));
  ASSERT_TRUE (IsU16 (S, "x"));
  {
    CONST CHAR16  *L = U16 ("3D.pdf");
    ASSERT_TRUE (GuiViewLabelSkipNumber (L) == L);           /* 数字后不是点 → 原样 */
  }
  {
    CONST CHAR16  *L = U16 ("notes.txt");
    ASSERT_TRUE (GuiViewLabelSkipNumber (L) == L);
  }
  {
    CONST CHAR16  *L = U16 (".hidden");
    ASSERT_TRUE (GuiViewLabelSkipNumber (L) == L);           /* 隐藏文件名不是序号 */
  }
  ASSERT_TRUE (GuiViewLabelSkipNumber (NULL) == NULL);
  ASSERT_EQ (GuiViewLabelSkipNumber (U16 ("   "))[0], 0);    /* 纯空白 → 空标签 */
  ASSERT_EQ (GuiViewLabelSkipNumber (U16 ("1. "))[0], 0);    /* 只有序号 → 空标签 */
  ASSERT_EQ (GuiViewLabelSkipNumber (U16 (""))[0], 0);
}

/* =======================================================================
   T23-11 键位条同源：屏幕底部条 = GuiViewKeyBarBuild(GuiViewKeysMenu, ...)
   ======================================================================= */
TEST (t23_11_keybar_single_source) {
  CONFIG          Cfg;
  CONFIG_ITEM     It[1];
  GUI_MENU_VIEW   *V;
  GUI_MENU_SOURCE Src;
  CHAR16          Bar[GUI_VIEW_STATUS_CHARS];
  CHAR16          Sm[48];
  UINTN           L;

  /* 菜单表 → 键位条：常见键与中文说明都在，括号补充语不进条 */
  ASSERT_OK (GuiViewKeyBarBuild (GuiViewKeysMenu, GuiViewKeysMenuCount, Bar, GUI_VIEW_STATUS_CHARS));
  ASSERT_TRUE (Has (Bar, "Enter"));
  ASSERT_TRUE (Has (Bar, "Esc"));
  ASSERT_TRUE (Has (Bar, "Tab"));
  ASSERT_TRUE (Has (Bar, "Shift+Tab"));
  ASSERT_TRUE (Has (Bar, "PgUp/PgDn"));
  ASSERT_TRUE (Has (Bar, "Home/End"));
  ASSERT_TRUE (Has (Bar, "1-9 / 0"));
  ASSERT_TRUE (Has (Bar, "a-z"));
  ASSERT_TRUE (Has (Bar, "F1 / ?"));
  ASSERT_TRUE (Has (Bar, "Ctrl+Q"));
  ASSERT_TRUE (Has (Bar, "退出图形界面"));
  ASSERT_TRUE (Has (Bar, "重新读取"));
  ASSERT_TRUE (Has (Bar, "上一条 / 下一条"));
  ASSERT_FALSE (Has (Bar, "跳过灰显"));                        /* 括号里是补充语，48px 一条放不下 */
  ASSERT_FALSE (Has (Bar, "可连打多位"));
  ASSERT_EQ (CountSub (Bar, "上一条 / 下一条"), 1);            /* ↑/↓ 成对绑定只渲染一次 */
  ASSERT_EQ (CountSub (Bar, "整页上下翻"), 1);
  ASSERT_EQ (CountSub (Bar, "首项 / 末项"), 1);
  ASSERT_FALSE (Has (Bar, "确认高危操作"));                     /* DIALOG 专属键不进底部条 */
  ASSERT_FALSE (Has (Bar, "取消高危操作"));

  /* 列表表：排序 / 过滤 / 退格 / 重扫 都要能在条上看得到（纯键盘才找得到）。
     注意 250/256 单元 —— 这张表已经快把 KeyBar 字段撑满，再加键就得加宽字段
     或让 glue 分两行画（换页/滚动条式），不能再靠截断蒙过去。 */
  ASSERT_OK (GuiViewKeyBarBuild (GuiViewKeysList, GuiViewKeysListCount, Bar, GUI_VIEW_STATUS_CHARS));
  ASSERT_TRUE (Has (Bar, "Backspace"));
  ASSERT_TRUE (Has (Bar, "翻转升序"));
  ASSERT_TRUE (Has (Bar, "循环排序键"));
  ASSERT_TRUE (Has (Bar, "输入过滤关键字"));
  ASSERT_TRUE (Has (Bar, "重新扫描当前目录"));
  ASSERT_FALSE (Has (Bar, "确认高危操作"));

  /* 编辑表：四向键共用文案 → 只出现一次 */
  ASSERT_OK (GuiViewKeyBarBuild (GuiViewKeysEditor, GuiViewKeysEditorCount, Bar, GUI_VIEW_STATUS_CHARS));
  ASSERT_EQ (CountSub (Bar, "方向键"), 1);
  ASSERT_TRUE (Has (Bar, "移动光标"));
  ASSERT_FALSE (Has (Bar, "视口跟随"));
  ASSERT_TRUE (Has (Bar, "Ctrl+F9"));
  ASSERT_TRUE (Has (Bar, "下一个命中"));
  ASSERT_TRUE (Has (Bar, "跳转到第 N 行"));
  ASSERT_TRUE (Has (Bar, "文首 / 文末"));
  ASSERT_FALSE (Has (Bar, "确认高危操作"));                     /* 编辑表本就没有 Y/N 行 */

  /* 边界：NULL 表 / 0 行 = 空条（不是错误）；Cap=0 与 Out=NULL 报参数错 */
  ASSERT_OK (GuiViewKeyBarBuild (NULL, 0, Bar, GUI_VIEW_STATUS_CHARS));
  ASSERT_EQ (Bar[0], 0);
  ASSERT_OK (GuiViewKeyBarBuild (GuiViewKeysMenu, 0, Bar, GUI_VIEW_STATUS_CHARS));
  ASSERT_EQ (Bar[0], 0);
  ASSERT_EQ (GuiViewKeyBarBuild (GuiViewKeysMenu, 1, Bar, 0), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewKeyBarBuild (GuiViewKeysMenu, 1, NULL, 16), EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewKeyBarBuild (GuiViewKeysMenu, 1, Sm, 2), EFI_BUFFER_TOO_SMALL);
  ASSERT_EQ (Sm[0], 0);                                      /* 连一条都放不下 → 空串，不是脏数据 */
  /* 放不下的是"下一条"，不是"半句话"：已写完整的条目必须整条留着 */
  ASSERT_EQ (GuiViewKeyBarBuild (GuiViewKeysMenu, GuiViewKeysMenuCount, Sm, 40),
             EFI_BUFFER_TOO_SMALL);
  ASSERT_TRUE (Has (Sm, "上一条 / 下一条"));
  ASSERT_TRUE (Has (Sm, "整页上下翻"));
  ASSERT_FALSE (Has (Sm, "首项 / 末项"));
  L = EfiStrLen (Sm);
  ASSERT_TRUE (L > 0 && L < 40);                             /* 写入不越界且以 NUL 收尾 */

  /* 屏幕上的条必须由表渲染（手写常量已删除） */
  Cfg.Items = It;
  Cfg.Count = 1;
  Cfg.Title[0] = 0;
  PutAscii (Cfg.Version, sizeof (Cfg.Version), "0.1");
  Cfg.SkipTimeout = 0;
  It[0].Id[0] = 0;
  It[0].Desc[0] = 0;
  It[0].Options[0] = 0;
  It[0].Action  = ACTION_EXEC;
  It[0].Danger  = FALSE;
  It[0].Confirm = FALSE;
  It[0].ArchMask = ARCH_X64_BIT;
  PutAscii (It[0].Name, sizeof (It[0].Name), "Shell script");
  PutAscii (It[0].Path, sizeof (It[0].Path), "scripts/x.nsh");
  Src.Cfg = &Cfg;
  Src.ArchBit = ARCH_X64_BIT;
  Src.HasP3 = FALSE;
  Src.BootMenuAvailable = FALSE;
  Src.FileManagerAvailable = FALSE;
  Src.EditorAvailable = FALSE;
  Src.OverrideTitle = NULL;
  Src.OverrideSubtitle = NULL;
  ASSERT_OK (GuiViewMenuBuild (&V, &Src, &G_Vp1280, GUI_FONT_PX_SMALL));
  ASSERT_OK (GuiViewKeyBarBuild (GuiViewKeysMenu, GuiViewKeysMenuCount, Bar,
                                 GUI_VIEW_STATUS_CHARS));
  ASSERT_TRUE (EfiStrCmp (V->KeyBar, Bar) == 0);
  ASSERT_TRUE (Has (V->KeyBar, "Enter"));                       /* t22_5 既有断言同源后仍成立 */
  GuiViewMenuFree (V);
}

/* =======================================================================
   T23-12 F1 帮助层：每行 "键名\t全句说明"，半行不算一行
   ======================================================================= */
TEST (t23_12_key_help_text) {
  CHAR16  H[1024];
  CHAR16  Sm[24];
  UINTN   Lines;

  ASSERT_EQ (GuiViewKeyHelpBuild (GuiViewKeysMenu, GuiViewKeysMenuCount, H, 1024, NULL),
             EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewKeyHelpBuild (GuiViewKeysMenu, GuiViewKeysMenuCount, NULL, 1024, &Lines),
             EFI_INVALID_PARAMETER);
  ASSERT_EQ (GuiViewKeyHelpBuild (GuiViewKeysMenu, GuiViewKeysMenuCount, H, 0, &Lines),
             EFI_INVALID_PARAMETER);
  Lines = 99;
  ASSERT_OK (GuiViewKeyHelpBuild (NULL, 0, H, 1024, &Lines));   /* 无表 = 空帮助，不是错误 */
  ASSERT_EQ (Lines, 0);
  ASSERT_EQ (H[0], 0);

  /* 菜单页：19 行表去掉 4 对重复（↑↓ / PgUp PgDn / Home End / F1 与 '?'）= 15 行帮助 */
  ASSERT_OK (GuiViewKeyHelpBuild (GuiViewKeysMenu, GuiViewKeysMenuCount, H, 1024, &Lines));
  ASSERT_EQ (Lines, 15);
  ASSERT_EQ (CountSub (H, "\t"), Lines);                        /* 每行恰一个制表符 */
  ASSERT_EQ (CountSub (H, "\n"), Lines - 1);                    /* 行间换行，末尾不多补 */
  ASSERT_TRUE (Has (H, "Ctrl+Q"));
  ASSERT_TRUE (Has (H, "退出图形界面"));
  ASSERT_TRUE (Has (H, "跳过灰显"));                            /* 帮助层保留全句 */
  ASSERT_TRUE (Has (H, "可连打多位，0=第10项"));
  ASSERT_TRUE (Has (H, "同前缀连打轮转"));
  ASSERT_TRUE (Has (H, "确认高危操作"));                        /* DIALOG 键正是帮助要教的 */
  ASSERT_TRUE (Has (H, "取消高危操作"));
  ASSERT_TRUE (Has (H, "反向切换焦点区"));
  ASSERT_EQ (CountSub (H, "显示本键位表"), 1);

  /* 列表页 23 → 19 行（↑↓ / PgUp PgDn / Home End / F1 与 '?' 别名各去重一次）；
     排序/过滤/退格/重扫逐条在案 */
  ASSERT_OK (GuiViewKeyHelpBuild (GuiViewKeysList, GuiViewKeysListCount, H, 1024, &Lines));
  ASSERT_EQ (Lines, 19);
  ASSERT_TRUE (Has (H, "翻转升序 / 降序"));
  ASSERT_TRUE (Has (H, "循环排序键（名称→大小→时间→扩展名）"));
  ASSERT_TRUE (Has (H, "输入过滤关键字"));
  ASSERT_TRUE (Has (H, "删掉刚打的字符"));
  ASSERT_TRUE (Has (H, "清空输入（不退出过滤态）"));
  ASSERT_TRUE (Has (H, "重新扫描当前目录"));

  /* 编辑页 21 → 15 行（四向键共一行、PgUp/PgDn 共一行、Home/End 共一行、F1/'?' 共一行） */
  ASSERT_OK (GuiViewKeyHelpBuild (GuiViewKeysEditor, GuiViewKeysEditorCount, H, 1024, &Lines));
  ASSERT_EQ (Lines, 15);
  ASSERT_EQ (CountSub (H, "方向键"), 1);
  ASSERT_TRUE (Has (H, "移动光标（视口跟随）"));
  ASSERT_TRUE (Has (H, "执行源文件（.efi/.nsh，走二次确认）"));
  ASSERT_TRUE (Has (H, "返回文件列表"));
  ASSERT_TRUE (Has (H, "上一个命中"));
  ASSERT_TRUE (Has (H, "跳到下一行以此字母开头的行"));
  ASSERT_TRUE (Has (H, "整页滚动"));
  ASSERT_TRUE (Has (H, "文首 / 文末"));

  /* 装不下：返回 BUFFER_TOO_SMALL，行数只统计写完整的条目，串仍合法 */
  Lines = 99;
  ASSERT_EQ (GuiViewKeyHelpBuild (GuiViewKeysMenu, GuiViewKeysMenuCount, Sm, 24, &Lines),
             EFI_BUFFER_TOO_SMALL);
  ASSERT_TRUE (Lines >= 1 && Lines < 15);
  ASSERT_EQ (Sm[23], 0);
  Lines = 99;
  ASSERT_EQ (GuiViewKeyHelpBuild (GuiViewKeysMenu, GuiViewKeysMenuCount, Sm, 8, &Lines),
             EFI_BUFFER_TOO_SMALL);
  ASSERT_EQ (Lines, 0);                                         /* 连一行都放不下 = 0 行 */
  ASSERT_EQ (Sm[7], 0);
}

int main (void) {
  RUN_TEST (t22_1_row_height_steps);
  RUN_TEST (t22_2_metrics_two_resolutions);
  RUN_TEST (t22_3_hit_test_edges);
  RUN_TEST (t22_4_scroll_and_page);
  RUN_TEST (t22_5_menu_build);
  RUN_TEST (t22_6_menu_select_and_move);
  RUN_TEST (t22_7_long_menu_hit_after_scroll);
  RUN_TEST (t22_8_path_helpers);
  RUN_TEST (t22_9_size_time_text);
  RUN_TEST (t22_10_fm_build_sort);
  RUN_TEST (t22_11_editor_view);
  RUN_TEST (t22_12_status_and_degraded);
  RUN_TEST (t22_13_codec_edges);
  RUN_TEST (t22_14_str_helpers);
  /* S22 R6 键盘优先（裁定 1/2/3）：键位表 → 查找 → 焦点区 → 打字直达 → 文案 */
  RUN_TEST (t23_1_tables_verbatim_and_audit);
  RUN_TEST (t23_2_keys_for_page);
  RUN_TEST (t23_3_lookup_precedence);
  RUN_TEST (t23_4_lookup_zones);
  RUN_TEST (t23_5_focus_zones);
  RUN_TEST (t23_6_typeahead_digits);
  RUN_TEST (t23_7_typeahead_letters);
  RUN_TEST (t23_8_typeahead_no_hit);
  RUN_TEST (t23_9_typeahead_buffer);
  RUN_TEST (t23_10_row_number_prefix);
  RUN_TEST (t23_11_keybar_single_source);
  RUN_TEST (t23_12_key_help_text);
  RUN_TESTS_END ();
}

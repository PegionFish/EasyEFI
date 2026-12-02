/** @file
  GuiLvgl.c — 视图模型 → LVGL 对象树的渲染与事件层（S22 收尾）。

  三条硬规则（都是为了让"宿主算出的第 k 行"在实机上还是第 k 行）
  ----------------------------------------------------------------
  1. **绝对定位**：所有坐标一律从 GuiDemoCore/GuiView 的矩形与列表度量照抄
     （lv_obj_set_pos），不开 flex/grid，padding 归零，LVGL 不许自己挪行；
  2. **命中由纯几何决定**：列表容器上挂 LV_EVENT_PRESSED，取 lv_indev_get_point
     的屏幕坐标交给 GuiDemoCore*Click → GuiViewHitTestList。行对象本身
     去掉 LV_OBJ_FLAG_CLICKABLE，不参与命中，所以命中高度只由
     GUI_HIT_MIN_HEIGHT/字号档位决定，与控件实际绘制尺寸无关；
  3. **不每帧重建对象树**：行控件在 Create 时一次建满（VisibleRows 个），
     渲染只比文本/选中/滚动缓存，变了才 lv_label_set_text。热路径禁 LOG
     （AGENTS.md 埋点纪律）——日志只在"点击决策点/页面切换/动作执行"三处。

  字体解耦（与并行的 LvglFontCjkLib 流不撞车）
  --------------------------------------------
  默认（未定义 GUI_DEMO_WITH_CJK_FONT）只用 LVGL 自带字体：
      正文/标题 &lv_font_montserrat_16（ASCII）+ 中文回落 &lv_font_simsun_16_cjk
  —— lv_conf.h 已把这两个符号编进库里，QEMU 里能直接显示中文。
  只有 define 了 GUI_DEMO_WITH_CJK_FONT 才走 Contract/LvglFont.h 的
  CjkFontInit/CjkFontGet*（INF 需同时追加 LvglFontCjkLib 依赖，见 README）。
  本文件不用 __has_include 探测：那条路会让"库存在与否"悄悄改变行为。

  键盘
  ----
  LVGL 9.2 的 keypad indev（src/indev/lv_indev.c:755-798）只截 NEXT/PREV 移焦，
  ENTER 会**先**把 LV_KEY_ENTER 作为 LV_EVENT_KEY 发给焦点对象、**再**模拟一次
  LV_EVENT_PRESSED。所以：所有键在 LV_EVENT_KEY 里翻译成契约 GUI_KEY_IN 交核心；
  PRESSED 回调必须按 indev 类型过滤掉键盘模拟的那一次，否则 Enter 会执行两遍。

  键盘优先（S22 R6）：lv_group ↔ 核心焦点区对齐
  ----------------------------------------------
  核心的 GUI_FOCUS_STATE 是**唯一事实来源**；LVGL 的 group 只当"Tab 轮询器 +
  事件路由器"。对齐规则（三处，缺一不可）：
    1. 每个焦点区恰好一个代理对象：Panel = GUI_FZ_LIST，UpBtn = GUI_FZ_HEADER。
       Tab（LV_KEY_NEXT）/Shift+Tab（LV_KEY_PREV）被 lv_group 原生消费，**不会**
       作为 LV_EVENT_KEY 到达核心 —— 核心区移动由焦点事件反向驱动：
       LV_EVENT_FOCUSED → GuiDemoCoreSetFocusZone。代价是"Tab 语义"分散在
       LVGL（决定焦点对象）与 core（决定区语义）两处，收益是不重复实现轮询。
       模态期间（帮助层/确认框）core 冻结区移动，glue 同步
       lv_group_focus_freeze(TRUE) 并隐藏 UpBtn（focus 遍历跳过 hidden 对象），
       两层都出不去 —— 契约不变式"模态出不去"在视图层的镜像。
    2. 渲染时反向镜像：核心区（GuiDemoCoreFocus）→ 期望对象；group 当前焦点
       不等于期望对象就 lv_group_focus_obj 纠正（页面切换/HelpClose 后区回到
       LIST，但 LVGL 焦点可能还留在 UpBtn 上）。
    3. Panel 用**自定义 editable 子类**（mPanelClass）：LvglInputLib 在无鼠标时
       会把方向键折算成移焦并吞键（InputKeyboard.c:254，判定 lv_obj_is_editable）。
       焦点代理若不"可编辑"，无鼠标降级形态下 ↑↓ 就废了 —— 这违背 R6 规则 1。
       editable 是**类属性**（lv_obj_class_private.h 的 editable:2 位域，经
       lvgl.h → src/lvgl_private.h → core/lv_obj_class_private.h 可见），
       所以必须走 lv_obj_class_create_obj + lv_obj_class_init_obj 自建，
       不能给 lv_obj_create 的实例打补丁。
  键位条/帮助层文案一律取核心只读 API（GuiDemoCoreKeyBarText /
  GuiDemoCoreHelpText），源头是契约表 —— 本文件不手写任何键位中文。
**/

#include <Library/LvglLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>

#include "Contract/LogOps.h"
#include "Contract/GuiView.h"
#include "Contract/LvglInput.h"
#include "Contract/LvglPort.h"   /* LvglTickGetMs：type-ahead 超时用的毫秒源 */

#ifdef GUI_DEMO_WITH_CJK_FONT
#include "Contract/LvglFont.h"   /* 只暴露 VOID*，不 include lvgl.h，安全 */
#endif

#include "GuiLvgl.h"

/* ---- 调色板（深色主题；不依赖图标/阴影，危险只用颜色 + '!' 字符） ---- */
#define COL_TITLE    0xF2F5F8u
#define COL_SUB      0x9AA5B1u
#define COL_MAIN     0xE6EAF0u
#define COL_DIM      0x6B7280u
#define COL_DANGER   0xE06C6Cu
#define COL_SEL      0x2D5FD3u
#define COL_SEL_WARN 0x9B591Cu
#define COL_BANNER   0xE74C3Cu
#define COL_OK       0x7FB3D5u

#define LV_MAX_ROWS      32                                     /* 视口行数上限（16px 档 1024x768 约 12 行） */
#define LV_TEXT_CAP      (GUI_VIEW_STATUS_CHARS * 3 + 4)        /* UTF-8 最坏 3 字节/单元 */
#define LV_HELP_CAP      (GUI_DEMO_HELP_CHARS * 3 + 4)          /* 帮助层全文（UCS-2 → UTF-8） */
#define LV_NAME_CACHE    (GUI_VIEW_NAME_CHARS * 3 + 8)
#define LV_SUB_CACHE     (GUI_VIEW_SUB_CHARS * 3 + 4)
#define LV_LINE_BYTES    512                                    /* 预览行截断宽度（像素够，内存省） */
#define LV_NUM_CHARS     16                                     /* GuiViewRowNumber 前缀缓冲 */

typedef struct {
  lv_obj_t  *Box;
  lv_obj_t  *Main;
  lv_obj_t  *Sub;
  CHAR8     CacheMain[LV_NAME_CACHE];
  CHAR8     CacheSub[LV_SUB_CACHE];
  BOOLEAN   CacheVisible;
  BOOLEAN   CacheHasSub;
  BOOLEAN   CacheSel;
  BOOLEAN   CacheDim;
  BOOLEAN   CacheDanger;
} GUI_LV_ROW;

struct GUI_LVGL {
  GUI_DEMO_CORE   *Core;
  lv_group_t      *Group;

  lv_obj_t        *Title;
  lv_obj_t        *Sub;
  lv_obj_t        *Banner;
  lv_obj_t        *Panel;
  lv_obj_t        *KeyBar;
  lv_obj_t        *Status;
  lv_obj_t        *UpBtn;
  lv_obj_t        *UpText;
  lv_obj_t        *HelpPanel;   /* 帮助层底板（模态时盖住列表区；Create 时只建一次） */
  lv_obj_t        *HelpLabel;

  GUI_LV_ROW      Row[LV_MAX_ROWS];
  UINTN           RowsBuilt;
  UINTN           RowHeight;
  UINTN           RowPitch;
  UINTN           VisibleRows;
  UINTN           PanelW;
  UINTN           FontPx;

  CHAR8           CacheTitle[LV_NAME_CACHE];
  CHAR8           CacheSub[LV_TEXT_CAP];
  CHAR8           CacheBanner[LV_TEXT_CAP];
  CHAR8           CacheKey[LV_TEXT_CAP];
  CHAR8           CacheStatus[LV_TEXT_CAP];
  CHAR8           CacheUp[LV_NAME_CACHE];
  CHAR8           CacheHelp[LV_HELP_CAP];   /* 帮助层全文（与 SetU16ToLabelBig 比较） */
  BOOLEAN         CacheBannerOn;
  BOOLEAN         CacheUpOn;
  BOOLEAN         CacheHelpOn;

  GUI_DEMO_PAGE   CachePage;
  UINTN           CacheTop;
  UINTN           CacheCount;
  UINTN           CacheSel;

  const lv_font_t *FontBody;
  const lv_font_t *FontTitle;

  GUI_LVGL_ACTION_CB ActCb;
  VOID             *ActCtx;
  GUI_LVGL_LINE_CB   LineCb;
  VOID             *LineCtx;
};

/* =======================================================================
   小工具
   ======================================================================= */

STATIC VOID ZeroAscii (CHAR8 *S, UINTN Cap) {
  if (Cap != 0) {
    S[0] = 0;
  }
}

/* 有界赋值（不用 AsciiStrnCpyS：本仓库对 safe 字符串函数没有统一约定，
   自己写循环在双环境下行为最可控） */
STATIC VOID PutAscii (CHAR8 *Dst, UINTN Cap, CONST CHAR8 *Src) {
  UINTN i;
  if (Cap == 0) {
    return;
  }
  if (Src == NULL) {
    Dst[0] = 0;
    return;
  }
  for (i = 0; (i + 1 < Cap) && (Src[i] != 0); i++) {
    Dst[i] = Src[i];
  }
  Dst[i] = 0;
}

STATIC BOOLEAN SameAscii (CONST CHAR8 *A, CONST CHAR8 *B) {
  return (BOOLEAN)(AsciiStrCmp (A, B) == 0);
}

/*
  核心的 *Click 与 *Key 入口第一件事就是 ActClear，但失败返回路径不只一条；
  这里兜一层零初始化，保证任何情况下都不会把脏 Type 当动作分发。
*/
STATIC VOID ActClearLocal (GUI_DEMO_ACTION *A) {
  ZeroMem (A, sizeof (*A));
}

/*
  CHAR16 文案 → LVGL 的 UTF-8 label，带"变了才写"的比较。
  转换用 GuiViewU16ToUtf8（GuiCoreLib 已链，无需再拖 Utf8Lib 进来）。
  返回 TRUE 表示本次真的下发了新文本。
*/
STATIC BOOLEAN SetU16ToLabel (lv_obj_t *Label, CHAR8 *Cache, UINTN Cap, CONST CHAR16 *Src) {
  CHAR8 Utf[LV_TEXT_CAP];

  if ((Label == NULL) || (Cache == NULL) || (Cap == 0) || (Cap > sizeof (Utf))) {
    return FALSE;
  }
  ZeroAscii (Utf, sizeof (Utf));
  if (Src != NULL) {
    /* 直接按缓存容量截断：下发与比较的是同一份文本，否则长文案会每帧都"变脏" */
    GuiViewU16ToUtf8 (Src, Utf, Cap);
  }
  if (SameAscii (Cache, Utf)) {
    return FALSE;
  }
  lv_label_set_text (Label, Utf);
  PutAscii (Cache, Cap, Utf);
  return TRUE;
}

/* 已经是 UTF-8 的行文本（预览页直接来自磁盘字节） */
#if 0 /* U7：当前无调用方（clang -Werror,-Wunused-function）。预览接回此助手时删除本 #if/#endif */
STATIC BOOLEAN SetUtf8ToLabel (lv_obj_t *Label, CHAR8 *Cache, UINTN Cap, CONST CHAR8 *Utf) {
  if (SameAscii (Cache, Utf)) {
    return FALSE;
  }
  lv_label_set_text (Label, Utf);
  PutAscii (Cache, Cap, Utf);
  return TRUE;
}
#endif

/*
  帮助层专用：容量到 LV_HELP_CAP（SetU16ToLabel 的栈上 Utf[LV_TEXT_CAP] 装不下）。
  转换走静态 scratch（UEFI 单线程；调用即填）。契约产物里的 '\t' 在这里折算成
  空格 —— lv_label 不解释制表位，留着会渲染成块字符。
  返回 TRUE = 本次真的下发了新文本。
*/
STATIC BOOLEAN SetU16ToLabelBig (lv_obj_t *Label, CHAR8 *Cache, UINTN Cap, CONST CHAR16 *Src) {
  STATIC CHAR8 Scratch[LV_HELP_CAP];
  UINTN        i;

  if ((Label == NULL) || (Cache == NULL) || (Cap == 0) || (Cap > sizeof (Scratch))) {
    return FALSE;
  }
  ZeroMem (Scratch, sizeof (Scratch));
  if (Src != NULL) {
    GuiViewU16ToUtf8 (Src, Scratch, Cap);
    for (i = 0; (i + 1 < Cap) && (Scratch[i] != 0); i++) {
      if (Scratch[i] == '\t') {
        Scratch[i] = ' ';
      }
    }
  }
  if (SameAscii (Cache, Scratch)) {
    return FALSE;
  }
  lv_label_set_text (Label, Scratch);
  PutAscii (Cache, Cap, Scratch);
  return TRUE;
}

STATIC VOID SetVisible (lv_obj_t *Obj, BOOLEAN Show) {
  if (Obj == NULL) {
    return;
  }
  if (Show) {
    lv_obj_remove_flag (Obj, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_add_flag (Obj, LV_OBJ_FLAG_HIDDEN);
  }
}

/* =======================================================================
   字体
   ======================================================================= */

VOID
GuiLvglAcquireFonts (
  OUT VOID             **FontBody,
  OUT VOID             **FontTitle,
  OUT GUI_FONT_SOURCE  *Source
  )
{
  CONST lv_font_t *Body  = NULL;
  CONST lv_font_t *Title = NULL;
  GUI_FONT_SOURCE Src    = GUI_FONT_ASCII_ONLY;

#ifdef GUI_DEMO_WITH_CJK_FONT
  {
    VOID *F = NULL;
    if (!EFI_ERROR (CjkFontInit (NULL)) ) {
      if (!EFI_ERROR (CjkFontGetTitle (&F)) && (F != NULL)) {
        Title = (CONST lv_font_t *)F;
      }
      if (!EFI_ERROR (CjkFontGetDefault (&F)) && (F != NULL)) {
        Body = (CONST lv_font_t *)F;
      }
      Src = GUI_FONT_CJK_BAKED;
    } else {
      Src = GUI_FONT_ASCII_ONLY;
    }
  }
#else
  /*
    LVGL 自带：montserrat_16 覆盖 ASCII，simsun_16_cjk 覆盖常用汉字。
    lv_conf.h 里 LV_FONT_DEFAULT 已是 montserrat_16，这里只是让"中文优先"这条
    选择显式可见——标题也走 simsun（ASCII 字形它同样有），否则标题栏中文变豆腐块。
  */
  Body  = &lv_font_simsun_16_cjk;
  Title = &lv_font_simsun_16_cjk;
  Src   = GUI_FONT_CJK_VECTOR;
#endif

  if (Body == NULL) {
    Body = &lv_font_montserrat_16;
  }
  if (Title == NULL) {
    Title = Body;
  }
  if (FontBody != NULL) {
    *FontBody = (VOID *)Body;
  }
  if (FontTitle != NULL) {
    *FontTitle = (VOID *)Title;
  }
  if (Source != NULL) {
    *Source = Src;
  }
}

/* =======================================================================
   页面数据取值（把四页的"行数/滚动/选中/行文本"抹平成一套接口）
   ======================================================================= */

/*
  R6：卷页 TopRow 由核心只读 API GuiDemoCoreTopRow 给出，旧版 VolMirror
  （glue 里再养一份 GUI_LIST_VIEW）退役 —— 少一处"两份滚动状态悄悄漂移"的机会。
  四页统一走 (RowCount, TopRow) 一对访问器，PageData 只剩夹取视口的工作。
*/
STATIC VOID PageData (
  IN  GUI_LVGL  *G,
  OUT UINTN     *Count,
  OUT UINTN     *Top,
  OUT UINTN     *Visible
  )
{
  *Count   = GuiDemoCoreRowCount (G->Core);
  *Top     = GuiDemoCoreTopRow (G->Core);
  *Visible = G->VisibleRows;

  if (*Visible > LV_MAX_ROWS) {
    *Visible = LV_MAX_ROWS;
  }
}

/* =======================================================================
   动作分发
   ======================================================================= */

STATIC CONST CHAR8 *PageTag (GUI_DEMO_PAGE Page) {
  switch (Page) {
    case GUI_DEMO_PAGE_MENU:    return "menu";
    case GUI_DEMO_PAGE_VOLUMES: return "volumes";
    case GUI_DEMO_PAGE_FILES:   return "files";
    case GUI_DEMO_PAGE_EDITOR:
    default:                    return "editor";
  }
}

/* 页面切换是"状态转换"，属允许的埋点（不是每帧）。
   fm_started 这条同时喂 tests/expect/gui-{x64,aa64}.txt 的 FM.*FM start。 */
STATIC VOID OnPageChanged (GUI_LVGL *G, GUI_DEMO_PAGE Prev) {
  GUI_DEMO_PAGE Now = GuiDemoCorePage (G->Core);

  if (Now == Prev) {
    return;
  }
  LOG ("GUI", "page %a -> %a", PageTag (Prev), PageTag (Now));
  if ((Now == GUI_DEMO_PAGE_VOLUMES) || (Now == GUI_DEMO_PAGE_FILES)) {
    CHAR16 Vol[GUI_VIEW_SMALL_CHARS];
    CHAR8  Utf[LV_TEXT_CAP];

    Vol[0] = 0;
    if (Now == GUI_DEMO_PAGE_FILES) {
      CONST GUI_FM_VIEW *Fv = GuiDemoCoreFm (G->Core);
      if ((Fv != NULL) && (Fv->Volume[0] != 0)) {
        GuiViewStrCopy (Vol, GUI_VIEW_SMALL_CHARS, Fv->Volume);
      }
    }
    GuiViewU16ToUtf8 (Vol, Utf, sizeof (Utf));
    LOG ("FM", "FM start (GuiDemo GUI page=%a vol=%a)", PageTag (Now), Utf);
  }
}

STATIC VOID ApplyAction (GUI_LVGL *G, GUI_DEMO_ACTION *Act) {
  GUI_DEMO_PAGE Was = GuiDemoCorePage (G->Core);

  switch (Act->Type) {
    case GUI_DEMO_ACT_EXEC_APP:
    case GUI_DEMO_ACT_EXEC_SCRIPT:
    case GUI_DEMO_ACT_ITEM:
    case GUI_DEMO_ACT_REBOOT:
    case GUI_DEMO_ACT_RELOAD:
    case GUI_DEMO_ACT_QUIT:
      /* 交给装配层；子镜像返回后整屏像素已不可信 → MarkDirty 全量重绘 */
      if (G->ActCb != NULL) {
        (VOID)G->ActCb (G->ActCtx, Act);
      }
      break;

    case GUI_DEMO_ACT_PAGE:
    case GUI_DEMO_ACT_MESSAGE:
    case GUI_DEMO_ACT_CONFIRM:
    case GUI_DEMO_ACT_NONE:
    default:
      break;
  }

  GuiLvglMarkDirty (G);
  /* 页面可能已在核心里换掉（也可能没有）：只在真变了时打一条状态转换日志 */
  OnPageChanged (G, Was);
}

/* =======================================================================
   事件
   ======================================================================= */

/* 容器命中：坐标是屏幕绝对值，直接交给核心的纯几何命中测试。 */
STATIC VOID OnPanelPressed (lv_event_t *E) {
  GUI_LVGL   *G = (GUI_LVGL *)lv_event_get_user_data (E);
  lv_indev_t *In;
  lv_point_t Pt;
  GUI_DEMO_ACTION Act;
  EFI_STATUS S;

  if (G == NULL) {
    return;
  }
  ActClearLocal (&Act);
  In = (lv_indev_t *)lv_event_get_indev (E);
  if ((In == NULL) || (lv_indev_get_type (In) != LV_INDEV_TYPE_POINTER)) {
    /*
      键盘 ENTER 时 LVGL 会模拟一次 PRESSED（lv_indev.c:783）。那次已经由
      LV_EVENT_KEY 路径处理过了，这里必须忽略，否则回车 = 执行两遍。
    */
    return;
  }
  lv_indev_get_point (In, &Pt);

  switch (GuiDemoCorePage (G->Core)) {
    case GUI_DEMO_PAGE_MENU:    S = GuiDemoCoreMenuClick (G->Core, Pt.x, Pt.y, &Act);   break;
    case GUI_DEMO_PAGE_VOLUMES: S = GuiDemoCoreVolumeClick (G->Core, Pt.x, Pt.y, &Act); break;
    case GUI_DEMO_PAGE_FILES:   S = GuiDemoCoreFileClick (G->Core, Pt.x, Pt.y, &Act);   break;
    case GUI_DEMO_PAGE_EDITOR:
    default:                    S = GuiDemoCoreEditorClick (G->Core, Pt.x, Pt.y, &Act); break;
  }

  if (S == EFI_NOT_FOUND) {
    /*
      行间隙/空白：故意不命中（防误触相邻条目）。但"点空了"同样是指针链路的证据，
      静默吞掉一次点击在现场只能靠猜；这行同样匹配 pointer_hit 探针的
      "(LVGLI|GUI).*pointer" 式样，且只在用户点击时打，不在每帧/每键热路径。
    */
    LOG ("GUI", "pointer miss page=%a x=%d y=%d", PageTag (GuiDemoCorePage (G->Core)),
         (INT32)Pt.x, (INT32)Pt.y);
    return;
  }
  /*
    指针命中埋点 = docs/gui-verification.md §5.1 要求的那一条，也是
    tests/expect/gui-*.txt 里注释掉的 LOG-ASSERT name=pointer_hit 的落地：
    只有它能证明"是鼠标点中的"，而不是键盘或自动选中。像素给不出这个结论。
    频率 = 每次用户点击，不在每帧/每键热路径。
  */
  LOG ("GUI", "pointer hit page=%a x=%d y=%d rc=%r", PageTag (GuiDemoCorePage (G->Core)),
       (INT32)Pt.x, (INT32)Pt.y, S);
  ApplyAction (G, &Act);
}

STATIC VOID OnUpClicked (lv_event_t *E) {
  GUI_LVGL        *G = (GUI_LVGL *)lv_event_get_user_data (E);
  lv_indev_t      *In;
  GUI_DEMO_ACTION Act;
  EFI_STATUS      S;

  if (G == NULL) {
    return;
  }
  /*
    与 OnPanelPressed 同一手法（R6 规则 5，不许回退）：UpBtn 进了 kbd group 之后，
    键盘 Enter 也会被 lv_indev 模拟成 PRESSED→CLICKED。那一遍由 OnUpKey 的
    LV_EVENT_KEY 路径处理（核心侧 ACTIVATE@HEADER → GoUp，与点击同一执行体），
    这里必须只放行真指针 —— 否则 Enter 走两遍 GoUp，且 "pointer hit x=up"
    探针会谎报"是鼠标点的"。
  */
  In = (lv_indev_t *)lv_event_get_indev (E);
  if ((In == NULL) || (lv_indev_get_type (In) != LV_INDEV_TYPE_POINTER)) {
    return;
  }
  ActClearLocal (&Act);
  S = GuiDemoCoreGoUp (G->Core, &Act);
  LOG ("GUI", "pointer hit page=%a x=up y=up rc=%r", PageTag (GuiDemoCorePage (G->Core)), S);
  ApplyAction (G, &Act);
}

/*
  LVGL 键值 + 修饰键 → 契约 GUI_KEY_IN（编码裁决，与 GuiView.c 键位表的写法配对）：
    - 方向/Home/End/PgUp/PgDn/F1/F5：走 Scan 字段（TuiInput.h 的 SCAN_*，
      lv 键值与 UEFI 扫描码是两个命名空间，glue 负责翻译）；
    - Enter Ch=0x0D、Backspace Ch=0x08、Tab Ch=0x09（Shift+Tab 再带 GUI_MOD_SHIFT；
      LV_KEY_NEXT/PREV 平时被 lv_group 消费，能到这里说明 group 被冻结/缺席，兜底）；
    - Esc 按 TUI 同规走 SCAN_ESC（契约表就是这么绑的）；
    - 可打印字符：Ch 统一小写（表内小写，不依赖查表端再折叠），
      修饰键只保留 CTRL —— SHIFT 折叠进大小写、ALT 组合本应用没有，
      这样 '?'（Shift+/ 产物）与裸字母都不因修饰位错配；Ctrl+Q 与裸 q 就此分开。
  认不出的 lv 键值返回 FALSE：glue 丢弃，不喂核心（核心侧对应 EFI_NOT_READY 零改动）。
*/
STATIC BOOLEAN MapKeyIn (UINT32 Raw, OUT GUI_KEY_IN *In) {
  UINT32 Mods;

  if (In == NULL) {
    return FALSE;
  }
  Mods         = LvglKbdGetModifiers ();
  In->Scan     = 0;
  In->Ch       = 0;
  In->Mods     = GUI_MOD_NONE;

  switch (Raw) {
    case LV_KEY_UP:    In->Scan = SCAN_UP;    return TRUE;
    case LV_KEY_DOWN:  In->Scan = SCAN_DOWN;  return TRUE;
    case LV_KEY_LEFT:  In->Scan = SCAN_LEFT;  return TRUE;
    case LV_KEY_RIGHT: In->Scan = SCAN_RIGHT; return TRUE;
    case LV_KEY_HOME:  In->Scan = SCAN_HOME;  return TRUE;
    case LV_KEY_END:   In->Scan = SCAN_END;   return TRUE;
    case LV_KEY_ESC:   In->Scan = SCAN_ESC;   return TRUE;
    case LVGL_KEY_PAGE_UP:   In->Scan = SCAN_PGUP; return TRUE;
    case LVGL_KEY_PAGE_DOWN: In->Scan = SCAN_PGDN; return TRUE;
    case LVGL_KEY_F1:  In->Scan = SCAN_F1;    return TRUE;
    /* 键位表（GuiView.c）只用 F1 / F2 / F9 + Ctrl 组合；F3–F8/F10 冻结给
       FM/Editor 的既有 TUI 绑定。F5 保留翻译（历史绑定，表里已不用）。
       LV_KEY_* 里没有功能键码位（lv_group.h:25-38 只有 UP/DOWN/RIGHT/LEFT/
       ESC/DEL/BS/ENTER/NEXT/PREV/HOME/END），故本仓用 Contract/LvglInput.h:86-91
       的 LVGL_KEY_* 私有码位；键位表加 F 键时这里必须同步补一行。 */
    case LVGL_KEY_F(2):  In->Scan = SCAN_F2;    return TRUE;
    case LVGL_KEY_F(5):  In->Scan = SCAN_F5;    return TRUE;
    case LVGL_KEY_F(9):  In->Scan = SCAN_F9;    return TRUE;
    case LV_KEY_ENTER: In->Ch = 0x0D;         return TRUE;
    case LV_KEY_BACKSPACE: In->Ch = 0x08;     return TRUE;
    case LV_KEY_NEXT:  In->Ch = 0x09;         return TRUE;
    case LV_KEY_PREV:  In->Ch = 0x09; In->Mods = GUI_MOD_SHIFT; return TRUE;
    default: break;
  }

  /*
    Ctrl+字母：旧 SimpleTextInput 路径没有修饰键通道，固件只给控制码；契约要求
    glue 统一还原成"小写字母 + GUI_MOD_CTRL"（GuiView.c 本节约定③）。
    本库已把控制码折算成 LVGL_KEY_CTRL 私有码位（Contract/LvglInput.h），
    所以这里不再需要逐值特判——**也不要**改回按 0x01..0x1A 原值判：17..20 是
    lv_key_t 的 UP/DOWN/RIGHT/LEFT、2/3/11 是 HOME/END/PREV，原值判等于把
    Ctrl+Q 交成"上移"。上面的 switch 里那些 LV_KEY_* 分支拦的是真方向键
    （由 ScanCode 产出），与本区间互不相干。
    Ex 路径同时给修饰位，两条路径到这里收敛成同一个表示。
  */
  if (LVGL_KEY_IS_CTRL (Raw)) {
    In->Ch   = (CHAR16) LVGL_KEY_CTRL_LETTER (Raw);
    In->Mods = GUI_MOD_CTRL;
    return TRUE;
  }

  if ((Raw >= (UINT32)'A') && (Raw <= (UINT32)'Z')) {
    In->Ch = (CHAR16)(Raw - 'A' + 'a');
  } else if ((Raw >= (UINT32)' ') && (Raw <= (UINT32)'~')) {
    In->Ch = (CHAR16)Raw;
  } else {
    return FALSE;
  }
  if ((Mods & LVGL_KBD_MOD_CTRL) != 0) {
    In->Mods = GUI_MOD_CTRL;
  }
  return TRUE;
}

/* 一次按键的完整生命周期：core 判语义（含 type-ahead 超时喂 ms），glue 只负责脏标记 */
STATIC VOID FeedKey (GUI_LVGL *G, CONST GUI_KEY_IN *In) {
  GUI_DEMO_ACTION Act;

  ActClearLocal (&Act);
  if (EFI_ERROR (GuiDemoCoreKey (G->Core, In, (UINT64)LvglTickGetMs (), &Act))) {
    /*
      失败 = 未知键/模态锁定，核心状态零改动；但 GuiViewTypeAheadExpired 可能已经
      悄悄清掉了缓冲（键位条回显变旧），仍标一次脏。每键一次，不在每帧路径。
    */
    GuiLvglMarkDirty (G);
    return;
  }
  ApplyAction (G, &Act);
}

STATIC VOID OnPanelKey (lv_event_t *E) {
  GUI_LVGL   *G = (GUI_LVGL *)lv_event_get_user_data (E);
  GUI_KEY_IN In;

  if (G == NULL) {
    return;
  }
  if (!MapKeyIn (lv_event_get_key (E), &In)) {
    return;
  }
  FeedKey (G, &In);
}

/* UpBtn 上的键盘 Enter（LV_KEY_ENTER 先于模拟 PRESSED 到达）→ 与点击同一条核心路径 */
STATIC VOID OnUpKey (lv_event_t *E) {
  GUI_LVGL   *G = (GUI_LVGL *)lv_event_get_user_data (E);
  GUI_KEY_IN In;

  if (G == NULL) {
    return;
  }
  if (!MapKeyIn (lv_event_get_key (E), &In)) {
    return;
  }
  FeedKey (G, &In);
}

/*
  lv_group 焦点挪动 → 同步核心焦点区。Tab/Shift+Tab 被 indev_keypad_proc 消费，
  从不以按键形式到达应用，核心区移动只能靠这里反向驱动（对齐说明见文件头）。
  "哪个对象 = 哪个区"是静态映射：Panel = LIST，UpBtn = HEADER。
*/
STATIC VOID OnZoneFocus (lv_event_t *E) {
  GUI_LVGL *G   = (GUI_LVGL *)lv_event_get_user_data (E);
  lv_obj_t *Obj = (lv_obj_t *)lv_event_get_target (E);

  if (G == NULL) {
    return;
  }
  (VOID)GuiDemoCoreSetFocusZone (G->Core,
            (Obj == G->UpBtn) ? (UINT32)GUI_FZ_HEADER : (UINT32)GUI_FZ_LIST);
}

/* =======================================================================
   建树 / 渲染
   ======================================================================= */

/*
  焦点代理 Panel 的类（R6）：lv_obj 的直接子类，只改 editable=TRUE ——
  LvglInputLib 无鼠标时按 lv_obj_is_editable 决定是否劫持方向键移焦
  （InputKeyboard.c:254），Panel 作为 LIST 区代理必须让 ↑↓ 原样到达
  LV_EVENT_KEY。字段名/枚举已从 core/lv_obj_class_private.h 与
  core/lv_obj_class.h 核对（lvgl.h → src/lvgl_private.h 链路可见，
  本文件先 include <Library/LvglLib.h> 再 include 契约头，顺序合规）。
  不新增字段 → instance_size 留 0，实例尺寸即 lv_obj 本体；
  其余回调 NULL = 全部继承基类。
*/
STATIC const lv_obj_class_t mPanelClass = {
  .base_class = &lv_obj_class,
  .editable   = LV_OBJ_CLASS_EDITABLE_TRUE,
  .name       = "guidemo_panel",
};

STATIC lv_obj_t * NewPanelObj (lv_obj_t *Parent) {
  lv_obj_t *O;

  O = lv_obj_class_create_obj (&mPanelClass, Parent);
  if (O == NULL) {
    return NULL;
  }
  lv_obj_class_init_obj (O);
  return O;
}

STATIC lv_obj_t *NewLabel (lv_obj_t *Parent, CONST lv_font_t *Font, UINT32 Color) {
  lv_obj_t *L;

  L = lv_label_create (Parent);
  if (L == NULL) {
    return NULL;
  }
  lv_obj_remove_style_all (L);
  lv_obj_set_style_text_font (L, Font, 0);
  lv_obj_set_style_text_color (L, lv_color_hex (Color), 0);
  lv_label_set_long_mode (L, LV_LABEL_LONG_CLIP);
  lv_obj_remove_flag (L, LV_OBJ_FLAG_CLICKABLE);
  return L;
}

STATIC lv_obj_t *NewRowBox (GUI_LVGL *G, UINTN Index) {
  GUI_LV_ROW *R = &G->Row[Index];
  lv_obj_t   *Box;

  Box = lv_obj_create (G->Panel);
  if (Box == NULL) {
    return NULL;
  }
  lv_obj_remove_style_all (Box);
  /* 行不参与命中：命中由容器 + GuiViewHitTestList 决定（见文件头规则 2） */
  lv_obj_remove_flag (Box, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_pos (Box, 0, (INT32)(Index * G->RowPitch));
  lv_obj_set_size (Box, (int32_t)G->PanelW, (int32_t)G->RowHeight);
  lv_obj_set_style_bg_opa (Box, LV_OPA_TRANSP, 0);

  R->Box = Box;
  R->Main = NewLabel (Box, G->FontBody, COL_MAIN);
  R->Sub  = NewLabel (Box, G->FontBody, COL_SUB);
  if ((R->Main == NULL) || (R->Sub == NULL)) {
    return NULL;
  }
  lv_obj_set_pos (R->Main, 12, 3);
  lv_obj_set_size (R->Main, (int32_t)(G->PanelW - 24), (int32_t)(G->FontPx + 6));
  lv_obj_set_pos (R->Sub, 12, (INT32)(G->FontPx + 9));
  lv_obj_set_size (R->Sub, (int32_t)(G->PanelW - 24), (int32_t)(G->FontPx + 6));

  ZeroAscii (R->CacheMain, sizeof (R->CacheMain));
  ZeroAscii (R->CacheSub, sizeof (R->CacheSub));
  R->CacheVisible = TRUE;
  R->CacheHasSub  = TRUE;
  R->CacheSel     = FALSE;
  R->CacheDim     = FALSE;
  R->CacheDanger  = FALSE;
  lv_label_set_text (R->Main, "");
  lv_label_set_text (R->Sub, "");
  return Box;
}

GUI_LVGL *
GuiLvglCreate (
  IN GUI_DEMO_CORE     *Core,
  IN VOID              *KbdGroup OPTIONAL,
  IN VOID              *FontBody OPTIONAL,
  IN VOID              *FontTitle OPTIONAL,
  IN GUI_LVGL_LINE_CB  LineCb OPTIONAL,
  IN VOID              *LineCtx OPTIONAL
  )
{
  GUI_LVGL       *G;
  lv_obj_t       *Screen;
  GUI_RECT       Rect;
  GUI_LIST_VIEW  Probe;
  UINTN          i;

  if (Core == NULL) {
    return NULL;
  }
  Screen = lv_screen_active ();
  if (Screen == NULL) {
    return NULL;                       /* display 没建起来（LvglPortInit 失败） */
  }

  G = AllocateZeroPool (sizeof (*G));
  if (G == NULL) {
    return NULL;
  }
  G->Core      = Core;
  G->Group     = (lv_group_t *)KbdGroup;
  G->LineCb    = LineCb;
  G->LineCtx   = LineCtx;
  G->FontBody  = (FontBody != NULL) ? (const lv_font_t *)FontBody : &lv_font_montserrat_16;
  G->FontTitle = (FontTitle != NULL) ? (const lv_font_t *)FontTitle : G->FontBody;

  GuiDemoCoreListRect (Core, &Rect);
  G->PanelW  = Rect.Width;
  G->FontPx  = GUI_FONT_PX_SMALL;
  {
    CONST GUI_MENU_VIEW *Mv = GuiDemoCoreMenu (Core);
    if ((Mv != NULL) && (Mv->List.M.FontPx != 0)) {
      G->FontPx = Mv->List.M.FontPx;
    }
  }
  /* 行度量与核心同一套算术（同一个 Rect + 同一档位） */
  GuiViewListInit (&Probe, &Rect, G->FontPx, 0);
  G->RowHeight   = Probe.M.RowHeight;
  G->RowPitch    = Probe.M.RowPitch;
  G->VisibleRows = Probe.M.VisibleRows;
  if (G->VisibleRows > LV_MAX_ROWS) {
    G->VisibleRows = LV_MAX_ROWS;
  }

  /* ---- 标题条 ---- */
  G->Title = NewLabel (Screen, G->FontTitle, COL_TITLE);
  G->Sub   = NewLabel (Screen, G->FontBody, COL_SUB);
  if ((G->Title == NULL) || (G->Sub == NULL)) {
    goto Failed;
  }
  lv_obj_set_pos (G->Title, GUI_EDGE_MARGIN, 8);
  lv_obj_set_size (G->Title, (int32_t)(Rect.Width - 200), (int32_t)(G->FontPx + 8));
  lv_obj_set_pos (G->Sub, GUI_EDGE_MARGIN, (INT32)(GUI_TITLE_BAR_H - G->FontPx - 12));
  lv_obj_set_size (G->Sub, (int32_t)(Rect.Width - 200), (int32_t)(G->FontPx + 6));

  /* ---- "上一级"按钮（矩形由核心给，命中区 ≥ GUI_HIT_MIN_HEIGHT） ---- */
  GuiDemoCoreUpRect (Core, &Rect);
  G->UpBtn = lv_button_create (Screen);
  if (G->UpBtn == NULL) {
    goto Failed;
  }
  lv_obj_set_pos (G->UpBtn, Rect.X, Rect.Y);
  lv_obj_set_size (G->UpBtn, (int32_t)Rect.Width, (int32_t)Rect.Height);
  lv_obj_set_style_radius (G->UpBtn, 6, 0);
  G->UpText = NewLabel (G->UpBtn, G->FontBody, COL_MAIN);
  if (G->UpText == NULL) {
    goto Failed;
  }
  lv_obj_remove_flag (G->UpText, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_center (G->UpText);
  lv_obj_add_event_cb (G->UpBtn, OnUpClicked, LV_EVENT_CLICKED, G);
  /* R6：UpBtn 进 kbd group（见下），键盘 Enter 走 OnUpKey；焦点事件回写核心区 */
  lv_obj_add_event_cb (G->UpBtn, OnUpKey, LV_EVENT_KEY, G);
  lv_obj_add_event_cb (G->UpBtn, OnZoneFocus, LV_EVENT_FOCUSED, G);

  /* ---- 列表容器：命中面 + GUI_FZ_LIST 的焦点代理（editable 子类，见上） ---- */
  GuiDemoCoreListRect (Core, &Rect);
  G->Panel = NewPanelObj (Screen);
  if (G->Panel == NULL) {
    goto Failed;
  }
  lv_obj_remove_style_all (G->Panel);
  lv_obj_set_pos (G->Panel, Rect.X, Rect.Y);
  lv_obj_set_size (G->Panel, (int32_t)Rect.Width, (int32_t)Rect.Height);
  lv_obj_remove_flag (G->Panel, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag (G->Panel, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb (G->Panel, OnPanelPressed, LV_EVENT_PRESSED, G);
  lv_obj_add_event_cb (G->Panel, OnPanelKey, LV_EVENT_KEY, G);
  lv_obj_add_event_cb (G->Panel, OnZoneFocus, LV_EVENT_FOCUSED, G);
  if (G->Group != NULL) {
    /*
      入组顺序 = Tab 轮询顺序：Panel → UpBtn → Panel。菜单页 UpBtn 是 hidden，
      focus_next_core 自动跳过 hidden/disabled 对象（lv_group.c），Tab 只在
      Panel 上循环 —— 与核心 Present 位集（菜单页只有 LIST）天然一致。
    */
    lv_group_add_obj (G->Group, G->Panel);
    lv_group_add_obj (G->Group, G->UpBtn);
    lv_group_focus_obj (G->Panel);
  }

  for (i = 0; i < G->VisibleRows; i++) {
    if (NewRowBox (G, i) == NULL) {
      goto Failed;
    }
    G->RowsBuilt = i + 1;
  }

  /* ---- 键位条 / 状态栏 / 错误横幅 ---- */
  GuiDemoCoreKeyRect (Core, &Rect);
  G->KeyBar = NewLabel (Screen, G->FontBody, COL_OK);
  G->Status = NewLabel (Screen, G->FontBody, COL_SUB);
  G->Banner = NewLabel (Screen, G->FontBody, COL_BANNER);
  if ((G->KeyBar == NULL) || (G->Status == NULL) || (G->Banner == NULL)) {
    goto Failed;
  }
  lv_obj_set_pos (G->KeyBar, Rect.X, Rect.Y + 10);
  lv_obj_set_size (G->KeyBar, (int32_t)Rect.Width, (int32_t)(G->FontPx + 6));
  {
    CONST GUI_STATUS_VIEW *St = GuiDemoCoreStatus (Core);
    lv_obj_set_pos (G->Status, St->Rect.X, St->Rect.Y + 12);
    lv_obj_set_size (G->Status, (int32_t)St->Rect.Width, (int32_t)(G->FontPx + 6));
    lv_obj_set_pos (G->Banner, Rect.X, (INT32)(Rect.Y - G->FontPx - 18));
    lv_obj_set_size (G->Banner, (int32_t)Rect.Width, (int32_t)(G->FontPx + 6));
  }
  G->CacheBannerOn = FALSE;
  G->CacheUpOn     = TRUE;   /* UpBtn 建出来是 visible：置 TRUE 让首帧比对必然纠正 */
  SetVisible (G->Banner, FALSE);

  /* ---- 帮助层浮板（F1/? 打开：盖住列表区；Create 建一次，渲染只管可见性与文案） ---- */
  GuiDemoCoreListRect (Core, &Rect);
  G->HelpPanel = lv_obj_create (Screen);
  G->HelpLabel = NULL;
  if (G->HelpPanel == NULL) {
    goto Failed;
  }
  lv_obj_remove_style_all (G->HelpPanel);
  lv_obj_set_pos (G->HelpPanel, Rect.X, Rect.Y);
  lv_obj_set_size (G->HelpPanel, (int32_t)Rect.Width, (int32_t)Rect.Height);
  lv_obj_set_style_bg_color (G->HelpPanel, lv_color_hex (0x151A22u), 0);
  lv_obj_set_style_bg_opa (G->HelpPanel, LV_OPA_COVER, 0);
  lv_obj_set_style_radius (G->HelpPanel, 8, 0);
  lv_obj_remove_flag (G->HelpPanel, LV_OBJ_FLAG_CLICKABLE);   /* 模态层不接指针（点击也进不去，core 侧同样拦） */
  G->HelpLabel = NewLabel (G->HelpPanel, G->FontBody, COL_MAIN);
  if (G->HelpLabel == NULL) {
    goto Failed;
  }
  lv_label_set_long_mode (G->HelpLabel, LV_LABEL_LONG_WRAP);
  lv_obj_set_pos (G->HelpLabel, 14, 12);
  lv_obj_set_size (G->HelpLabel, (int32_t)(Rect.Width - 28), (int32_t)(Rect.Height - 24));
  lv_label_set_text (G->HelpLabel, "");
  SetVisible (G->HelpPanel, FALSE);
  G->CacheHelpOn = FALSE;
  ZeroAscii (G->CacheHelp, sizeof (G->CacheHelp));

  G->CachePage   = (GUI_DEMO_PAGE)0xFFFFFFFFu;
  G->CacheSel    = (UINTN)-1;
  G->CacheTop    = (UINTN)-1;
  G->CacheCount  = (UINTN)-1;
  ZeroAscii (G->CacheTitle, sizeof (G->CacheTitle));
  ZeroAscii (G->CacheSub, sizeof (G->CacheSub));
  ZeroAscii (G->CacheBanner, sizeof (G->CacheBanner));
  ZeroAscii (G->CacheKey, sizeof (G->CacheKey));
  ZeroAscii (G->CacheStatus, sizeof (G->CacheStatus));
  ZeroAscii (G->CacheUp, sizeof (G->CacheUp));
  return G;

Failed:
  GuiLvglDestroy (G);
  return NULL;
}

VOID
GuiLvglSetActionCb (
  IN OUT GUI_LVGL           *G,
  IN GUI_LVGL_ACTION_CB     Cb,
  IN VOID                   *CbCtx OPTIONAL
  )
{
  if (G != NULL) {
    G->ActCb  = Cb;
    G->ActCtx = CbCtx;
  }
}

VOID
GuiLvglMarkDirty (
  IN OUT GUI_LVGL  *G
  )
{
  UINTN i;

  if (G == NULL) {
    return;
  }
  G->CachePage  = (GUI_DEMO_PAGE)0xFFFFFFFFu;
  G->CacheSel   = (UINTN)-1;
  G->CacheTop   = (UINTN)-1;
  G->CacheCount = (UINTN)-1;
  ZeroAscii (G->CacheTitle, sizeof (G->CacheTitle));
  ZeroAscii (G->CacheSub, sizeof (G->CacheSub));
  ZeroAscii (G->CacheBanner, sizeof (G->CacheBanner));
  ZeroAscii (G->CacheKey, sizeof (G->CacheKey));
  ZeroAscii (G->CacheStatus, sizeof (G->CacheStatus));
  ZeroAscii (G->CacheUp, sizeof (G->CacheUp));
  ZeroAscii (G->CacheHelp, sizeof (G->CacheHelp));
  /* UpBtn/HelpPanel 的可见性是"每帧与核心状态比对"，脏标记时翻一下缓存强制复位 */
  G->CacheUpOn   = !G->CacheUpOn;
  G->CacheHelpOn = !G->CacheHelpOn;
  for (i = 0; i < G->RowsBuilt; i++) {
    ZeroAscii (G->Row[i].CacheMain, sizeof (G->Row[i].CacheMain));
    ZeroAscii (G->Row[i].CacheSub, sizeof (G->Row[i].CacheSub));
    G->Row[i].CacheSel    = (BOOLEAN)!G->Row[i].CacheSel;
    G->Row[i].CacheDim    = (BOOLEAN)!G->Row[i].CacheDim;
    G->Row[i].CacheDanger = (BOOLEAN)!G->Row[i].CacheDanger;
    G->Row[i].CacheHasSub = (BOOLEAN)!G->Row[i].CacheHasSub;
  }
  /*
    子镜像/复位失败返回后帧缓冲已被别人涂过，LVGL 的对象树却"看起来没变"，
    不整屏 invalidate 就永远留残影（docs/gui-verification.md §5.3 说的那类）。
    只在决策点调到这里，不在每帧路径。
  */
  lv_obj_invalidate (lv_screen_active ());
}

/*
  取第 Index（全量索引）这一行的主/副文案。返回 FALSE = 该行没有副文案。
  R6"序号可见化"：菜单/卷/文件三页的主文案一律走 GuiDemoCoreRowLabel
  （GuiViewRowNumber 的 "NN. " 前缀 + 原始标签，菜单页另含 Marker）——
  用户看得见编号，数字直跳才可发现；type-ahead 匹配用的是核心缓存里的
  裸标签（CollectLabels），前缀不参与匹配（GuiViewLabelSkipNumber 同规）。
  预览页不走 RowLabel（那是行文本截断版），改为 Here 拼接行号前缀 + LineCb 原文。
*/
STATIC BOOLEAN RowText (
  IN  GUI_LVGL  *G,
  IN  UINTN     Index,
  OUT CHAR16    *Main,
  OUT UINTN     MainCap,
  OUT CONST CHAR16 **Sub
  )
{
  *Sub = NULL;

  switch (GuiDemoCorePage (G->Core)) {
    case GUI_DEMO_PAGE_MENU: {
      CONST GUI_MENU_VIEW *Mv = GuiDemoCoreMenu (G->Core);
      if ((Mv == NULL) || (Index >= Mv->RowCount)) {
        return FALSE;
      }
      if (EFI_ERROR (GuiDemoCoreRowLabel (G->Core, Index, Main, MainCap))) {
        return FALSE;
      }
      *Sub = Mv->Rows[Index].Sub;
      return TRUE;
    }

    case GUI_DEMO_PAGE_FILES: {
      CONST GUI_FM_VIEW *Fv = GuiDemoCoreFm (G->Core);
      if ((Fv == NULL) || (Index >= Fv->RowCount)) {
        return FALSE;
      }
      if (EFI_ERROR (GuiDemoCoreRowLabel (G->Core, Index, Main, MainCap))) {
        return FALSE;
      }
      *Sub = Fv->Rows[Index].Sub;
      return TRUE;
    }

    case GUI_DEMO_PAGE_EDITOR: {
      CONST GUI_DEMO_LINE *L = GuiDemoCoreLine (G->Core, Index);
      CHAR8               Num[LV_NUM_CHARS];
      CHAR8               Utf[LV_LINE_BYTES];
      CHAR8               Both[LV_NUM_CHARS + LV_LINE_BYTES];
      UINTN               N;

      Utf[0] = 0;
      Num[0] = 0;
      /* 行号前缀（纯 ASCII）+ 原文字节（已是 UTF-8，直接贴） */
      {
        CHAR16 NumW[LV_NUM_CHARS];
        NumW[0] = 0;
        if (!EFI_ERROR (GuiViewRowNumber (Index, GuiDemoCoreRowCount (G->Core),
                                          NumW, LV_NUM_CHARS))) {
          GuiViewU16ToUtf8 (NumW, Num, sizeof (Num));
        }
      }
      if (L != NULL) {
        if (G->LineCb != NULL) {
          N = G->LineCb (G->LineCtx, Index, Utf, sizeof (Utf));
          if (N == 0) {
            Utf[0] = 0;
          }
        } else {
          PutAscii (Utf, sizeof (Utf), "(no line source)");
        }
      }
      PutAscii (Both, sizeof (Both), Num);
      {                                   /* 前缀 + 正文（有界拼接，不用 strncat） */
        UINTN a = AsciiStrLen (Both), b;
        for (b = 0; (a + b + 1 < sizeof (Both)) && (Utf[b] != 0); b++) {
          Both[a + b] = Utf[b];
        }
        Both[a + b] = 0;
      }
      GuiViewUtf8ToU16 (Both, Main, MainCap);
      return FALSE;
    }

    case GUI_DEMO_PAGE_VOLUMES:
    default:
      if (EFI_ERROR (GuiDemoCoreRowLabel (G->Core, Index, Main, MainCap))) {
        return FALSE;
      }
      return TRUE;
  }
}

STATIC BOOLEAN RowFlagsOf (GUI_LVGL *G, UINTN Index, BOOLEAN *Dim, BOOLEAN *Danger) {
  *Dim    = FALSE;
  *Danger = FALSE;

  switch (GuiDemoCorePage (G->Core)) {
    case GUI_DEMO_PAGE_MENU: {
      CONST GUI_MENU_VIEW *Mv = GuiDemoCoreMenu (G->Core);
      if ((Mv == NULL) || (Index >= Mv->RowCount)) {
        return FALSE;
      }
      *Dim    = (BOOLEAN)(!Mv->Rows[Index].Enabled);
      *Danger = (BOOLEAN)(Mv->Rows[Index].Danger);
      return TRUE;
    }
    case GUI_DEMO_PAGE_FILES: {
      CONST GUI_FM_VIEW *Fv = GuiDemoCoreFm (G->Core);
      if ((Fv == NULL) || (Index >= Fv->RowCount)) {
        return FALSE;
      }
      *Dim = (BOOLEAN)(!Fv->Rows[Index].CanExec && !Fv->Rows[Index].CanEdit && !Fv->Rows[Index].IsDir);
      return TRUE;
    }
    default:
      return TRUE;
  }
}

VOID
GuiLvglRender (
  IN OUT GUI_LVGL  *G
  )
{
  GUI_DEMO_PAGE          Page;
  UINTN                  Count, Top, Visible, Sel, k;
  CONST GUI_STATUS_VIEW  *St;
  CONST GUI_MENU_VIEW    *Mv;
  CONST GUI_FOCUS_STATE  *Fs;
  BOOLEAN                Modal, UpDesired, HelpOn;
  lv_obj_t               *Want;
  CHAR16                 Main[GUI_VIEW_NAME_CHARS + 8];
  CHAR16                 Buf[GUI_VIEW_STATUS_CHARS];

  if ((G == NULL) || (lv_screen_active () == NULL)) {
    return;
  }

  Page = GuiDemoCorePage (G->Core);
  St   = GuiDemoCoreStatus (G->Core);
  Mv   = GuiDemoCoreMenu (G->Core);
  Sel  = GuiDemoCoreSelected (G->Core);
  Fs   = GuiDemoCoreFocus (G->Core);
  Modal    = (BOOLEAN)((Fs != NULL) && Fs->Modal);
  PageData (G, &Count, &Top, &Visible);

  /* ---- 页面差异（切页要换的东西一次做完） ---- */
  if (Page != G->CachePage) {
    G->CachePage = Page;
    SetVisible (G->Panel, (BOOLEAN)(Visible != 0));
  }

  /*
    ---- R6 焦点代理与模态（顺序不能调，两步都为了绕开 LVGL 自己的坑）----
    a) lv_group_focus_obj 在 frozen 时直接 return（lv_group.c:229），所以
       "把焦点拉回期望对象"必须先临时解冻，做完再按核心模态态上锁；
    b) 隐藏一个正被聚焦的对象时 lv_obj_add_flag(HIDDEN) 会就地调
       lv_group_focus_next（lv_obj.c:244）—— 冻结中它同样空转，焦点会卡在
       hidden 对象上。故 UpBtn 的隐藏（进模态）安排在纠焦之后。
    期望对象：模态 → Panel（帮助层/确认框的键都从 Panel 的 LV_EVENT_KEY 进）；
    非模态 → 核心区 Current（HEADER 且 UpBtn 在场 = UpBtn，否则 Panel）。
  */
  UpDesired = (BOOLEAN)((Page != GUI_DEMO_PAGE_MENU) && !Modal);
  if (G->Group != NULL) {
    lv_group_focus_freeze (G->Group, FALSE);
    if (Modal) {
      Want = G->Panel;
    } else if ((Fs != NULL) && (Fs->Current == (UINT32)GUI_FZ_HEADER) && UpDesired) {
      Want = G->UpBtn;
    } else {
      Want = G->Panel;
    }
    if (lv_group_get_focused (G->Group) != Want) {
      lv_group_focus_obj (Want);      /* 触发 OnZoneFocus；模态下 SetFocusZone 会拒改，无害 */
    }
  }
  if (UpDesired != G->CacheUpOn) {
    SetVisible (G->UpBtn, UpDesired);
    G->CacheUpOn = UpDesired;
  }
  if (G->Group != NULL) {
    lv_group_focus_freeze (G->Group, Modal);   /* 模态：Tab 出不去（与 core 同一不变式） */
  }

  /* ---- 文本条 ---- */
  Buf[0] = 0;
  (VOID)GuiDemoCorePageTitle (G->Core, Buf, GUI_VIEW_STATUS_CHARS);
  SetU16ToLabel (G->Title, G->CacheTitle, sizeof (G->CacheTitle), Buf);

  Buf[0] = 0;
  switch (Page) {
    case GUI_DEMO_PAGE_FILES: {
      CONST GUI_FM_VIEW *Fv = GuiDemoCoreFm (G->Core);
      if (Fv != NULL) {
        GuiViewStrCopy (Buf, GUI_VIEW_STATUS_CHARS, Fv->Breadcrumb);
        if (Fv->CapacityText[0] != 0) {
          GuiViewStrCat (Buf, GUI_VIEW_STATUS_CHARS, U16 ("  "));
          GuiViewStrCat (Buf, GUI_VIEW_STATUS_CHARS, Fv->CapacityText);
        }
      }
      break;
    }
    case GUI_DEMO_PAGE_EDITOR: {
      CONST GUI_EDITOR_VIEW *Ev = GuiDemoCoreEditor (G->Core);
      if (Ev != NULL) {
        GuiViewStrCopy (Buf, GUI_VIEW_STATUS_CHARS, Ev->Breadcrumb);
        GuiViewStrCat (Buf, GUI_VIEW_STATUS_CHARS, U16 ("  "));
        GuiViewStrCat (Buf, GUI_VIEW_STATUS_CHARS, Ev->Encoding);
        GuiViewStrCat (Buf, GUI_VIEW_STATUS_CHARS, U16 (" "));
        GuiViewStrCat (Buf, GUI_VIEW_STATUS_CHARS, Ev->Eol);
      }
      break;
    }
    default:
      if (Mv != NULL) {
        GuiViewStrCopy (Buf, GUI_VIEW_STATUS_CHARS, Mv->Subtitle);
      }
      break;
  }
  SetU16ToLabel (G->Sub, G->CacheSub, sizeof (G->CacheSub), Buf);

  /* 错误横幅：状态栏之外再顶一行，红字（用户不必去状态栏里找错误） */
  {
    BOOLEAN On = (BOOLEAN)((St != NULL) && (St->ErrorText[0] != 0));
    if (On) {
      SetU16ToLabel (G->Banner, G->CacheBanner, sizeof (G->CacheBanner), St->ErrorText);
    }
    if (On != G->CacheBannerOn) {
      SetVisible (G->Banner, On);
      G->CacheBannerOn = On;
    }
  }

  /* 键位条 = 核心只读文案（契约表 KeyBarBuild + type-ahead 回显），不再抄 Mv->KeyBar */
  SetU16ToLabel (G->KeyBar, G->CacheKey, sizeof (G->CacheKey), GuiDemoCoreKeyBarText (G->Core));
  if (St != NULL) {
    SetU16ToLabel (G->Status, G->CacheStatus, sizeof (G->CacheStatus), St->Line);
  }
  if (UpDesired) {
    Buf[0] = 0;
    (VOID)GuiDemoCoreUpLabel (G->Core, Buf, GUI_VIEW_STATUS_CHARS);
    SetU16ToLabel (G->UpText, G->CacheUp, sizeof (G->CacheUp), Buf);
  }

  /* ---- 帮助层（模态浮板）：文案来自 GuiViewKeyHelpBuild，本层零手写中文 ---- */
  HelpOn = GuiDemoCoreHelpVisible (G->Core);
  if (HelpOn != G->CacheHelpOn) {
    SetVisible (G->HelpPanel, HelpOn);
    G->CacheHelpOn = HelpOn;
  }
  if (HelpOn) {
    SetU16ToLabelBig (G->HelpLabel, G->CacheHelp, sizeof (G->CacheHelp),
                      GuiDemoCoreHelpText (G->Core));
  }

  /* ---- 行 ---- */
  for (k = 0; k < G->RowsBuilt; k++) {
    GUI_LV_ROW       *R = &G->Row[k];
    UINTN            Index = Top + k;
    BOOLEAN          HasSub, Dim, Danger, Sel2, Vis;
    CONST CHAR16     *SubTxt;

    Vis = (BOOLEAN)((k < Visible) && (Index < Count));
    if (!Vis) {
      if (R->CacheVisible) {
        SetVisible (R->Box, FALSE);
        R->CacheVisible = FALSE;
      }
      continue;
    }
    if (!R->CacheVisible) {
      SetVisible (R->Box, TRUE);
      R->CacheVisible = TRUE;
    }

    Main[0] = 0;
    HasSub  = RowText (G, Index, Main, sizeof (Main) / sizeof (Main[0]), &SubTxt);
    /*
      副文案行只有菜单页/文件页有（卷页与预览页只有一列文本）。
      不显示空 label：48px 行高里挂一条空行会把主文案挤偏。
    */
    HasSub = (BOOLEAN)(HasSub && (SubTxt != NULL) && (Page != GUI_DEMO_PAGE_EDITOR));
    SetU16ToLabel (R->Main, R->CacheMain, sizeof (R->CacheMain), Main);
    if (HasSub) {
      SetU16ToLabel (R->Sub, R->CacheSub, sizeof (R->CacheSub), SubTxt);
    }
    if (HasSub != R->CacheHasSub) {
      SetVisible (R->Sub, HasSub);
      R->CacheHasSub = HasSub;
    }

    Sel2 = (BOOLEAN)(Index == Sel);
    (VOID)RowFlagsOf (G, Index, &Dim, &Danger);
    if (Sel2 != R->CacheSel) {
      R->CacheSel = Sel2;
      if (Sel2) {
        lv_obj_set_style_bg_opa (R->Box, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color (R->Box, lv_color_hex (Danger ? COL_SEL_WARN : COL_SEL), 0);
      } else {
        lv_obj_set_style_bg_opa (R->Box, LV_OPA_TRANSP, 0);
      }
    }
    if ((Dim != R->CacheDim) || (Danger != R->CacheDanger)) {
      R->CacheDim    = Dim;
      R->CacheDanger = Danger;
      lv_obj_set_style_text_color (R->Main,
        lv_color_hex (Danger ? COL_DANGER : (Dim ? COL_DIM : COL_MAIN)), 0);
    }
  }
}

VOID
GuiLvglDestroy (
  IN OUT GUI_LVGL  *G
  )
{
  UINTN i;

  if (G == NULL) {
    return;
  }
  /*
    注意顺序：group 里的对象要先摘，否则 lv_group 仍持有悬垂指针
    （LvglInputDeinit 会删 group，但本层可能在它之前就被调用）。
    对象本身交给 LvglPortDeinit 里的 lv_deinit 统一回收。
  */
  if (G->Group != NULL) {
    if (G->Panel != NULL) {
      lv_group_remove_obj (G->Panel);
    }
    if (G->UpBtn != NULL) {
      lv_group_remove_obj (G->UpBtn);   /* R6：UpBtn 也在组里，同样先摘再交给 lv_deinit */
    }
  }
  for (i = 0; i < G->RowsBuilt; i++) {
    G->Row[i].Box  = NULL;
    G->Row[i].Main = NULL;
    G->Row[i].Sub  = NULL;
  }
  G->RowsBuilt = 0;
  G->Panel     = NULL;
  G->UpBtn     = NULL;
  G->UpText    = NULL;
  G->HelpPanel = NULL;
  G->HelpLabel = NULL;
  G->Title     = NULL;
  G->Sub       = NULL;
  G->Banner    = NULL;
  G->KeyBar    = NULL;
  G->Status    = NULL;
  FreePool (G);
}

/** @file
  GUI 视图模型契约（S22；纯 EFI 类型，双环境可 include，**绝不依赖 LVGL**）。

  为什么要有这一层
  ----------------
  LVGL 是"怎么画"，本契约是"画什么、点在哪里"。把三件事从渲染后端里拽出来
  变成纯函数，是本项目 GUI 能用宿主单测锁住的前提：
    1. **几何**：屏幕被切成哪些命中区、每个区对应哪个条目 —— 纯算术；
    2. **状态**：选中/滚动/分页/过滤/排序/脏标记 —— 纯状态机；
    3. **文案**：中文标签、面包屑、容量、状态栏、降级提示 —— 纯字符串。
  glue（LVGL 后端）只把本模型的结果"绝对定位"地摆到屏幕上，不再让 LVGL 的
  flex/padding 决定行位置 —— 这样宿主里算出的命中索引与实机点中的行必然一致。

  与既有契约的关系
  ----------------
  GUI_MENU_SOURCE 吃 ConfigSchema.h 的 CONFIG（launcher.json 校验结果），
  GUI_FM_VIEW 吃 FsOps.h 的 FS_ENTRY/VOLUME_INFO，GUI_EDITOR_VIEW 吃
  EditorModel.h 的 MODEL_INFO；执行动作仍走 ExecOps.h，降级路径仍走
  TuiScreen.h/TuiInput.h（GUI 起不来时应用原样回到 TUI）。本头不 include
  任何 LVGL/固件头。

  易用性常量（产品要求：简单、简洁、易用性最大优先）
  --------------------------------------------------
  - **键盘优先（S22 R6 裁定，长期原则）**：一切功能以"只用键盘即可完成"为
    第一设计约束，指针（鼠标/触摸板/触摸屏）只是加速手段；键位表、焦点区、
    打字直达见下方"键盘优先"一节，违约由 GuiViewKeyAudit 在宿主用例里抓；
  - 命中区最小高度 GUI_HIT_MIN_HEIGHT = 44px（移动/固件指针都算偏大的目标，
    宁可少显示几行也不做小按钮）——注意这是**指针 bonus 的下限**，不是
    可达性的前提；无指针时同一目标必须由 ↑/↓ + Enter 到达；
  - 字号只有离散三档 16/24/32（中文默认字体是烘焙位图，没有任意缩放），
    所以行高/行距必须由档位算出，不能假设"任意字号 + 任意行高"；
  - 不依赖图标、阴影、渐变：危险用 ASCII '!' + 颜色，不可用用灰显 + 原因文案。

  内存约定：Build/New 系列在内部 MemAlloc，调用方必须用配对的 Free 释放
  （与仓库 callee 分配、caller MemFree 纪律一致）。
**/
#ifndef GUI_VIEW_H
#define GUI_VIEW_H

#include "EfiCompat.h"
#include "ConfigSchema.h"   /* CONFIG / CONFIG_ITEM：菜单视图数据源 */
#include "FsOps.h"          /* FS_ENTRY / VOLUME_INFO：文件浏览器数据源 */
#include "EditorModel.h"    /* MODEL_INFO：编辑器视图数据源 */

/* ---- 离散字号档位（烘焙位图字体，无任意缩放） ---- */
#define GUI_FONT_PX_SMALL    16
#define GUI_FONT_PX_MEDIUM   24
#define GUI_FONT_PX_LARGE    32

/* ---- 命中区与留白（像素；易用性优先，见文件头） ---- */
#define GUI_HIT_MIN_HEIGHT   44   /* 任何可点行的最小高度，硬下限 */
#define GUI_ROW_PAD_Y        16   /* 行内上下留白（每侧）：行高 = 字号 + 2×此值 */
#define GUI_ROW_GAP          8    /* 行与行的间隙：步距 = 行高 + 此值（间隙不命中） */
#define GUI_EDGE_MARGIN      24   /* 屏幕四边留白 */
#define GUI_TITLE_BAR_H      72   /* 顶部标题条高度 */
#define GUI_STATUS_BAR_H     56   /* 底部状态栏高度 */
#define GUI_KEY_BAR_H        48   /* 底部键位条高度 */

/* ---- 字符串容量（UCS-2 单元数，含终止 NUL） ---- */
#define GUI_VIEW_NAME_CHARS    48
#define GUI_VIEW_SUB_CHARS    128
#define GUI_VIEW_PATH_CHARS   256
/* FM 行数量级可达数千（U 盘根目录/固件包目录），故相对路径单独取小容量，
   控制每行字节数（All + Rows 两份快照）。 */
#define GUI_VIEW_REL_CHARS    192
#define GUI_VIEW_STATUS_CHARS 288   /* 键位表最长得 268（List），256 会整条丢掉 Ctrl+Q 退出 */
#define GUI_VIEW_SMALL_CHARS   48
#define GUI_VIEW_CRUMB_MAX     16
#define GUI_VIEW_CRUMB_CHARS   48

/* =======================================================================
   几何：矩形 / 列表度量 / 滚动状态
   ======================================================================= */

/** 绝对像素矩形（视口坐标系，原点 = 屏幕左上角）。 */
typedef struct {
  INT32 X;
  INT32 Y;
  UINTN Width;
  UINTN Height;
} GUI_RECT;

/**
  列表度量：一行条目在屏幕上占多大、占在哪儿、一屏放得下几行。
  由字号档位唯一决定行高（见 GuiViewRowHeightForFont），因此同一份模型
  在 4K 与 1280x800 上的"可点区域"是可枚举、可单测的。
**/
typedef struct {
  INT32 OriginX;          /* 首行命中区左上角 X */
  INT32 OriginY;          /* 首行命中区左上角 Y */
  UINTN Width;            /* 命中区宽度 */
  UINTN Height;           /* 视口高度（可容纳行的总空间） */
  UINTN FontPx;           /* 生效字号档位（16/24/32） */
  UINTN RowHeight;        /* 命中区高度 ≥ GUI_HIT_MIN_HEIGHT */
  UINTN RowPitch;         /* 行步距 = RowHeight + GUI_ROW_GAP */
  UINTN VisibleRows;      /* 视口内完整可见行数（可能为 0 = 视口太矮） */
} GUI_LIST_METRICS;

/** 列表视图公共状态 = 度量 + 滚动偏移（TopRow 是"视口首行"的全量索引）。 */
typedef struct {
  GUI_LIST_METRICS M;
  UINTN            TotalRows;
  UINTN            TopRow;
} GUI_LIST_VIEW;

/**
  字号档位 → 行高。只接受 16/24/32（其余值按 16 处理，防御非法档位），
  结果 = max(GUI_HIT_MIN_HEIGHT, FontPx + 2×GUI_ROW_PAD_Y)：
    16 → 48，24 → 56，32 → 64（全部 ≥ 44px 命中下限）。
**/
UINTN GuiViewRowHeightForFont (UINTN FontPx);

/** 由字号档位算行步距（= 行高 + 行间隙）。 */
UINTN GuiViewRowPitchForFont (UINTN FontPx);

/** 由视口 + 字号算列表度量；VisibleRows 向下取整且不含被裁切的半行。 */
VOID GuiViewListMetrics (OUT GUI_LIST_METRICS *M, CONST GUI_RECT *Vp, UINTN FontPx);

/** 初始化列表视图状态（TotalRows 后填；TopRow=0）。 */
VOID GuiViewListInit (IN OUT GUI_LIST_VIEW *L, CONST GUI_RECT *Vp, UINTN FontPx, UINTN TotalRows);

/**
  纯几何命中测试：点击坐标 → 行索引（本契约的核心可测函数）。
  判定顺序（每步都是宿主用例覆盖的边界）：
    横向越界 → 首行之上 → 行间隙（余数 ≥ RowHeight，故意不命中，防误触相邻行）
    → 视口下方（整行数外）→ 尾部空白（TopRow + 视口行 > TotalRows）。
  @param Row  命中时写入全量行索引（非视口内偏移）
  @retval EFI_SUCCESS           命中
  @retval EFI_INVALID_PARAMETER 参数为空
  @retval EFI_NOT_FOUND         未命中任何行（*Row 不写）
**/
EFI_STATUS GuiViewHitTestList (CONST GUI_LIST_VIEW *L, INT32 X, INT32 Y, OUT UINTN *Row);

/** 最小滚动：让 Row 进入视口（上越界→贴顶，下越界→贴底，中间不动）。 */
VOID GuiViewScrollTo (IN OUT GUI_LIST_VIEW *L, UINTN Row);

/** 相对滚动 Delta 行（钳制到 [0, TotalRows-VisibleRows]，尾部不露白）。 */
VOID GuiViewScrollBy (IN OUT GUI_LIST_VIEW *L, INTN Delta);

/** 整页翻页：视口移动整整 VisibleRows 行（两端钳制）；选中落在新视口首行，两向同规则。 */
VOID GuiViewPageBy (IN OUT GUI_LIST_VIEW *L, INTN Dir, IN OUT UINTN *Selected);

/* =======================================================================
   键盘优先（S22 R6）—— 用户裁定的长期原则，不是某个版本的选项
   =======================================================================
   三条不变式（第三条由 GuiViewKeyAudit 做机器校验，违约即宿主用例失败）：
     1. **只用键盘必须能完成全部功能**：每个页面都要有一套覆盖
        移动 / 执行 / 返回 / 切焦点 / 直跳 / 帮助 的键位；
     2. **鼠标、触摸板、触摸屏只是 bonus**：GuiViewHitTest* 只是快捷入口，
        任何动作都不得只有指针入口——有命中区却无等价键位 = 契约违规；
     3. **列表必须"打字直达"**：行首恒显示十进制序号（GuiViewRowNumber，
        与 TUI ListDraw 同款前缀），数字键累积成序号做直跳，字母键做
        大小写无关的前缀查找并在同前缀内轮转（type-to-jump）。

   与 TUI 的关系：扫描码直接复用 TuiInput.h 的 SCAN_*（同一份 UEFI Spec
   2.10 §12.2 定义），因此 GUI 与 Launcher/TUI 的键位语义天然对齐，降级
   回文本界面时用户不需要重学键位。LVGL 的 LV_KEY_* 由 glue 翻译成
   GUI_KEY_IN，契约层与本文件**永不 include lvgl**。

   时间戳由调用方喂入（glue 用 Contract/LvglPort.h 的 LvglTickGetMs()，**不是**
   某个 LvglPortTickMs——本仓从未导出过那个名字），使 type-ahead 的超时判定仍是
   纯函数：宿主单测里不需要真实时钟。阈值是编译期宏 GUI_TYPEAHEAD_TIMEOUT_MS：
   纯逻辑层不吃 PCD（本仓惯例——只有 Application 与 ConfigCoreLib 的 INF 有
   [Pcd] 段），要改就改宏重编，勿为它动 EasyEfiPkg.dec。
**/

#include "TuiInput.h"   /* SCAN_* / TUI_KEY：GUI 与 TUI 共用同一份扫描码定义 */

/* ---- 修饰键（glue 从 LvglKbdGetModifiers() 折算） ---- */
#define GUI_MOD_NONE   0x0000u
#define GUI_MOD_CTRL   0x0001u
#define GUI_MOD_ALT    0x0002u
#define GUI_MOD_SHIFT  0x0004u

/** 一次按键的归一化输入（与 TUI_KEY 同形，多一个修饰键字段）。 */
typedef struct {
  UINT16  Scan;     /* SCAN_*，0 = 可打印字符键 */
  CHAR16  Ch;       /* UnicodeChar；Scan!=0 时为 0 */
  UINT32  Mods;     /* GUI_MOD_* 位掩码 */
} GUI_KEY_IN;

/** 键位语义动作：表里的 Action，也是 core/glue 的分发依据。 */
typedef enum {
  GUI_KA_NONE = 0,
  GUI_KA_MOVE_UP,        /* ↑ */
  GUI_KA_MOVE_DOWN,      /* ↓ */
  GUI_KA_MOVE_LEFT,      /* ← （编辑器水平滚动 / 上一页） */
  GUI_KA_MOVE_RIGHT,     /* → */
  GUI_KA_PAGE_UP,        /* PgUp */
  GUI_KA_PAGE_DOWN,      /* PgDn */
  GUI_KA_HOME,           /* Home / Ctrl+↑ */
  GUI_KA_END,            /* End  / Ctrl+↓ */
  GUI_KA_ACTIVATE,       /* Enter：执行焦点对象（与"单击该行"同一条代码路径） */
  GUI_KA_BACK,           /* Esc：关对话框 → 返回上级 → 退出，逐级退化 */
  GUI_KA_FOCUS_NEXT,     /* Tab：在启用焦点区之间前进（指针不存在时也走得通） */
  GUI_KA_FOCUS_PREV,     /* Shift+Tab */
  GUI_KA_TYPE_NUMBER,    /* 0-9：进 type-ahead 数字缓冲（序号直跳） */
  GUI_KA_TYPE_LETTER,    /* A-Z / a-z：进 type-ahead 前缀查找（区间行只覆盖字母，
                            标点不属本类，因此 `/`、`?` 可安全用作命令键） */
  GUI_KA_TYPE_BACKSPACE, /* 退格：缩短 type-ahead 缓冲（缓冲空时才落回页面语义） */
  GUI_KA_TYPE_CLEAR,     /* 清空缓冲但不退出输入态（用户打错时的一次后悔药）；
                            键位 = Ctrl+U（旧 SimpleTextInput 路径的 0x15 由 glue
                            还原成 'u'+CTRL）；无修饰键通道的兜底 = Esc 退化链
                            第一级会清缓冲（见 Application/GuiDemo/GuiDemoCore.c）*/
  GUI_KA_SORT_NEXT,      /* 循环排序键（名称→大小→时间→扩展名）；键位 = F9 */
  GUI_KA_SORT_REVERSE,   /* 同键升降序翻转；键位 = Ctrl+F9（无修饰键时改走工具栏按钮） */
  GUI_KA_FILTER,         /* 打开过滤输入；键位 = `/` */
  GUI_KA_RELOAD,         /* 重读数据（菜单页重读 launcher.json / FM 重扫目录）；键位 = F2 */
  GUI_KA_HELP,           /* F1 或 '?'：帮助层，内容即本键位表（键盘可达的自解释） */
  GUI_KA_CONFIRM_YES,    /* 高危二次确认（'Y'） */
  GUI_KA_CONFIRM_NO,     /* 高危二次确认撤销（'N'） */
  GUI_KA_VIEW_NEXT,      /* 同屏多视图切换（预览↔原始 / 下一个卷）；预览页键位 = F9 */
  GUI_KA_VIEW_PREV,      /* 预览页键位 = Ctrl+F9（上一个命中） */
  GUI_KA_QUIT,           /* 显式退出（Ctrl+Q；裸 Q 不踩，防在预览页误退） */
  GUI_KA_MAX
} GUI_KEY_ACTION;

/** 焦点区：同一时刻只有一个区接收按键（无指针时的唯一导航手段）。 */
typedef enum {
  GUI_FZ_LIST = 0,    /* 主列表 / 编辑正文（页面默认焦点） */
  GUI_FZ_HEADER,      /* 面包屑 / 卷切换条（← → 选择、Enter 跳转） */
  GUI_FZ_TOOLBAR,     /* 排序、过滤、上一级等工具按钮 */
  GUI_FZ_DIALOG,      /* 模态对话框（存在即抢占，Tab 出不去） */
  GUI_FZ_COUNT
} GUI_FOCUS_ZONE;

#define GUI_FZ_BIT(z)      (1u << (UINT32)(z))
/** 页面必须有焦点可落脚的"主区"；DIALOG 只由模态框临时占用。 */
#define GUI_FZ_BASE_MASK   (GUI_FZ_BIT (GUI_FZ_LIST) | GUI_FZ_BIT (GUI_FZ_HEADER) | GUI_FZ_BIT (GUI_FZ_TOOLBAR))

/** 每个区至少要有上下/执行/返回/切焦点/直跳/帮助，否则判定为"指针专属"缺陷。 */
#define GUI_KA_REQUIRED_COMMON \
  ( (1u << GUI_KA_MOVE_UP) | (1u << GUI_KA_MOVE_DOWN) | (1u << GUI_KA_ACTIVATE) \
  | (1u << GUI_KA_BACK) | (1u << GUI_KA_FOCUS_NEXT) | (1u << GUI_KA_TYPE_NUMBER) \
  | (1u << GUI_KA_TYPE_LETTER) | (1u << GUI_KA_HELP) )

/**
  一条键位绑定 = 表驱动的唯一事实来源：屏幕底部键位条、F1 帮助层、
  docs/lvgl-gui-design.md 的键位表三处文案全部由同一张表渲染，
  避免"文档写一套、代码做一套"（本项目历来最容易烂的地方）。

  **键位分配的硬性约定（否则与裁定 3 直接冲突）**：
    - LIST / TOOLBAR 区里，裸 a-z **全部保留给 type-to-jump**（GUI_KA_TYPE_LETTER），
      裸 0-9 全部保留给序号直跳（GUI_KA_TYPE_NUMBER）；
    - 因此**页面命令一律不得占用裸字母**。可用的命令键只有三类：
        F 键：F1=帮助、F2=重扫/重读、F9=前进类（FM 排序循环 / 预览下一个命中）；
        Ctrl 组合：Ctrl+Q=退出、Ctrl+F9=反向类（翻转排序 / 上一个命中）、Ctrl+U=清空缓冲；
        标点（不在字母区间内，安全）：`/`=过滤/查找、`?`=帮助别名；
    - **F3–F8 与 F10 已被冻结的 TUI 绑定占用，GUI 不得另作他用**：FM 的
      F3 hex / F4 edit / F5 copy / F6 ren / F7 new / F8 del / F10 quit，以及
      Editor 的 F2 Save / F3 Find / F4 Prev / F5 SaveAs / F6 Goto / F7 Undo /
      F10 Quit（见 Application/FileManager/FmCore.c 与 Editor 的键位条）。
      同一功能在 TUI/GUI 里保持同键是"降级回文本界面不用重学"的前提；
      注意 F2 在菜单/FM 页=重扫、在 Editor 页=保存，**跨页不同义是允许的**
      （每张表独立），但绝不在同一张表里给同一个键两种含义；
    - 裸键命令的唯一例外是**模态区内**的 Y/N（确认/取消）；
    - 表序即优先级（GuiViewKeyLookup 取第一条匹配）：命令键必须排在 TYPE_LETTER
      之前，且 TYPE_LETTER 的 Zones 不应包含 DIALOG，模态框内 Y/N 才不会被字母跳转吃掉。
**/
typedef struct {
  UINT16       Scan;      /* 0 = 不按扫描码匹配 */
  CHAR16       Ch;        /* 0 = 不按字符匹配；字母按大小写无关匹配 */
  UINT32       Mods;      /* 必须精确等于该修饰键集合（GUI_MOD_NONE = 裸键） */
  UINT32       Zones;     /* 生效焦点区位掩码；0 = 所有区 */
  UINT32       Action;    /* 1 << GUI_KEY_ACTION */
  CONST CHAR8  *KeyText;  /* UTF-8 键名，例："↑/↓"、"1-9"、"Shift+Tab" */
  CONST CHAR8  *DescZh;   /* UTF-8 中文说明，例："选择上一条" */
} GUI_KEY_BINDING;

/* 三张页面键位表（定义在 GuiView.c；Demo/Launcher 都从这里取，不再自带字面量） */
extern CONST GUI_KEY_BINDING  GuiViewKeysMenu[];   /* 菜单页 */
extern CONST UINTN            GuiViewKeysMenuCount;
extern CONST GUI_KEY_BINDING  GuiViewKeysList[];   /* 卷列表 / 文件浏览器页 */
extern CONST UINTN            GuiViewKeysListCount;
extern CONST GUI_KEY_BINDING  GuiViewKeysEditor[]; /* 文本预览 / 编辑页 */
extern CONST UINTN            GuiViewKeysEditorCount;

/** 页面种类（选键位表用；刻意与 GUI_ROW_KIND 解耦：行类别是"这一行是什么"，
    页面类别是"这一屏接受哪些键"。GuiDemoCore 负责把页面映射成这三个值）。 */
#define GUI_VIEW_PAGE_MENU    0u
#define GUI_VIEW_PAGE_LIST    1u   /* 卷列表 / 文件浏览器 */
#define GUI_VIEW_PAGE_EDITOR  2u   /* 文本预览 / 编辑器 */

/** 当前页面应使用的键位表（glue/core 统一入口，避免各处硬选）。 */
EFI_STATUS GuiViewKeysForPage (UINT32 PageKind, OUT CONST GUI_KEY_BINDING **Tbl, OUT UINTN *Count);

/**
  按键 → 绑定：按表序取**第一条**匹配项（同键多义时表序即优先级）。
  Zone 传入当前焦点区；绑定的 Zones=0 表示所有区都生效。
  @retval EFI_SUCCESS     *Out 写入匹配项
  @retval EFI_NOT_FOUND   无匹配（调用方应保持原状态）
**/
EFI_STATUS GuiViewKeyLookup (CONST GUI_KEY_BINDING *Tbl, UINTN Count, CONST GUI_KEY_IN *In,
                             UINT32 Zone, OUT CONST GUI_KEY_BINDING **Out);

/**
  键盘优先不变式校验：MissingMask 返回 GUI_KA_REQUIRED_COMMON 里没被该表覆盖的位。
  非 0 = 该页面存在"只有鼠标能做到"的功能，属契约违约（宿主用例断言 0）。
**/
EFI_STATUS GuiViewKeyAudit (CONST GUI_KEY_BINDING *Tbl, UINTN Count, OUT UINT32 *MissingMask);

/** 键位条文案（底部 KeyBar）："↑↓ 选择   Enter 执行   1-9 直跳   A-Z 查找   F1 帮助   Esc 返回"。 */
EFI_STATUS GuiViewKeyBarBuild (CONST GUI_KEY_BINDING *Tbl, UINTN Count, OUT CHAR16 *Out, UINTN Cap);

/** 帮助层文案：每行 "键名\t中文说明"，末尾补 NUL；Lines 返回行数（0 = 无内容）。 */
EFI_STATUS GuiViewKeyHelpBuild (CONST GUI_KEY_BINDING *Tbl, UINTN Count,
                                OUT CHAR16 *Out, UINTN Cap, OUT UINTN *Lines);

/* ---- 焦点区状态 ---- */
typedef struct {
  UINT32  Present;    /* 本页面存在的区（位掩码，恒含 GUI_FZ_BIT(GUI_FZ_LIST)） */
  UINT32  Current;    /* 当前焦点区（GUI_FOCUS_ZONE） */
  BOOLEAN Modal;      /* TRUE = 模态框占用焦点，Tab 只在模态区内循环 */
  UINT32  PreModalZone; /* EnterModal 记住的原区，ExitModal 还原它（FocusInit 置 LIST） */
} GUI_FOCUS_STATE;

/** 初始化：Present 里不合法的位被丢弃；Current 落在第一个存在的区（通常是 LIST）。 */
EFI_STATUS GuiViewFocusInit (IN OUT GUI_FOCUS_STATE *F, UINT32 Present);
/** Tab/Shift+Tab：在 Present 内前进/后退并环绕；模态时只在 DIALOG 内不动。 */
EFI_STATUS GuiViewFocusMove (IN OUT GUI_FOCUS_STATE *F, INTN Dir);
/** 模态框进出（Y/N 确认、帮助层）：Enter 时记住原区，Exit 时还原，指针/键盘同一套。 */
EFI_STATUS GuiViewFocusEnterModal (IN OUT GUI_FOCUS_STATE *F);
EFI_STATUS GuiViewFocusExitModal (IN OUT GUI_FOCUS_STATE *F);
BOOLEAN    GuiViewFocusIsModal (CONST GUI_FOCUS_STATE *F);
BOOLEAN    GuiViewFocusHas (CONST GUI_FOCUS_STATE *F, UINT32 Zone);

/* ---- 打字直达（type-to-jump） ---- */
#define GUI_TYPEAHEAD_MAX_CHARS   8      /* 数字最多 8 位（行数量级远小于此） */
#define GUI_TYPEAHEAD_TIMEOUT_MS  1200   /* 默认静默超时；纯逻辑层不吃 PCD，见上文 type-ahead 段——勿为它动 DEC */

typedef struct {
  CHAR16  Buf[GUI_TYPEAHEAD_MAX_CHARS + 1];
  UINTN   Len;
  BOOLEAN Numeric;    /* TRUE = 序号直跳模式（首字符是数字）；FALSE = 前缀查找 */
  UINTN   CycleFrom;  /* 前缀模式：下一次从该行之后找同前缀的下一个命中 */
  UINTN   LastRow;    /* 最近一次成功跳转落点（超时后不清，供 UI 保持高亮） */
  UINT64  LastMs;     /* 最后一次喂键的时间戳 */
  BOOLEAN Active;
} GUI_TYPEAHEAD;

VOID GuiViewTypeAheadInit (IN OUT GUI_TYPEAHEAD *T);
VOID GuiViewTypeAheadReset (IN OUT GUI_TYPEAHEAD *T);

/** 超时判静默：过期则内部清空并返回 TRUE（调用方先调它再喂键）。 */
BOOLEAN GuiViewTypeAheadExpired (IN OUT GUI_TYPEAHEAD *T, UINT64 NowMs, UINT64 TimeoutMs);

/**
  喂一个键进缓冲。数字与字母互不混合（首字符定模式）：
    - 数字模式：再按数字 = 追加（更精确的序号）；按字母 = 结束本轮并转入字母模式；
    - 字母模式：字母/数字/'-'/''_'/''.' 追加，退格缩短。
  Consumed=TRUE 表示该键被缓冲吸收，glue 不应再把它当页面键处理。
  缓冲满（GUI_TYPEAHEAD_MAX_CHARS）时后续键不再追加但仍算 Consumed。
**/
EFI_STATUS GuiViewTypeAheadFeed (IN OUT GUI_TYPEAHEAD *T, CONST GUI_KEY_IN *In,
                                 UINT64 TimeoutMs, OUT BOOLEAN *Consumed);

/**
  求解目标行（纯函数，不碰视图）：
    - 数字模式：序号按 **1-based** 解释（'1' → 第 0 行，'0' 单按 → 第 10 行，
      与 TUI ListHandleKey 一致；多位数 "12" → 第 12 行），越界钳到最后一行；
    - 字母模式：对 Labels 做大小写无关前缀匹配，优先 From 之后的第一个命中
      （环绕），命中多个则每次喂键向后轮转；From=GUI_TYPEAHEAD_NONE 时从首行起。
    - 行号前缀不参与匹配（"12. EFI" 按 "EFI" 比）——见 GuiViewRowNumber。
  @param Enabled  可 NULL；非 NULL 时跳过 FALSE 行，全被禁用则 EFI_NOT_FOUND
  @param Hits     可 NULL；写入当前前缀的命中总数（1 = 唯一命中）
  @retval EFI_SUCCESS     *Row 有效
  @retval EFI_NOT_FOUND   无命中（*Row 不写，调用方保持原选中）
**/
#define GUI_TYPEAHEAD_NONE  ((UINTN)~0ull)
EFI_STATUS GuiViewTypeAheadLocate (CONST GUI_TYPEAHEAD *T, CONST CHAR16 *CONST *Labels,
                                   UINTN Count, CONST BOOLEAN *Enabled, UINTN From,
                                   OUT UINTN *Row, OUT UINTN *Hits);

/** 缓冲回显（"12" / "ef"）：让用户看得见自己打了什么；空缓冲输出空串。 */
EFI_STATUS GuiViewTypeAheadEcho (CONST GUI_TYPEAHEAD *T, OUT CHAR16 *Out, UINTN Cap);

/**
  行号前缀文案："12. "（宽度按 Total 位数右对齐补空格，与 TUI ListDraw 同族）。
  这是"数字直跳"可被用户发现的前提——没有序号，数字键就是隐藏功能。
**/
EFI_STATUS GuiViewRowNumber (UINTN Row, UINTN Total, OUT CHAR16 *Out, UINTN Cap);

/** 剥掉行首的序号/空白，返回指向有效标签的指针（前缀匹配用，不拷贝）。 */
CONST CHAR16 *GuiViewLabelSkipNumber (CONST CHAR16 *Label);

/* =======================================================================
   文案编码助手（glue 需要把 CHAR16 喂给 LVGL 的 UTF-8 接口）
   ======================================================================= */

/** UCS-2 → UTF-8（严格编码；0 长度安全；截断时保证 NUL 结尾）。 */
EFI_STATUS GuiViewU16ToUtf8 (CONST CHAR16 *Src, OUT CHAR8 *Dst, UINTN Cap);

/** UTF-8 → UCS-2（严格解码；非法字节与星面 → '?'；Cap=0 安全）。 */
EFI_STATUS GuiViewUtf8ToU16 (CONST CHAR8 *Src, OUT CHAR16 *Dst, UINTN Cap);

/** ASCII → UCS-2（≥0x80 字节替换 '?'；launcher.json 的 name/desc 已被 schema 保证 ASCII）。 */
EFI_STATUS GuiViewAsciiToU16 (CONST CHAR8 *Src, OUT CHAR16 *Dst, UINTN Cap);

/** 条目左侧标记文本（不依赖图标）：危险 '!'、不可用 '-'、其余空串。 */
VOID GuiViewMarkerText (BOOLEAN Enabled, BOOLEAN Danger, OUT CHAR16 *Out, UINTN Cap);

/*
  bounded 字符串组装（视图层的文案本来就是"拼出来的"：状态栏、确认提示、面包屑
  都靠这几个函数，应用侧不再各写一套 strcat 风格的危险代码）。
  一律保证输出 NUL 结尾；容量不足则截断并返回 EFI_BUFFER_TOO_SMALL（内容仍可用）。
*/
/** 覆盖式拷贝（Src 为 NULL 视为空串）。 */
EFI_STATUS GuiViewStrCopy (OUT CHAR16 *Dst, UINTN Cap, CONST CHAR16 *Src);
/** 追加一段 UCS-2。 */
EFI_STATUS GuiViewStrCat (OUT CHAR16 *Dst, UINTN Cap, CONST CHAR16 *Src);
/** 追加一段 UTF-8 文案（中文常量走这条路：宿主 U16() 是逐字节强转，两侧语义不一致）。 */
EFI_STATUS GuiViewStrCatZh (OUT CHAR16 *Dst, UINTN Cap, CONST CHAR8 *Utf8);
/** 追加十进制数（阈值/计数提示用）。 */
EFI_STATUS GuiViewStrCatNum (OUT CHAR16 *Dst, UINTN Cap, UINT64 Val);

/* =======================================================================
   菜单视图（Launcher 语义：工作条目 + 内置系统条目）
   ======================================================================= */

/** 行的业务类别：glue/core 据此把"点第 N 行"翻译成动作（视图本身不执行）。 */
typedef enum {
  GUI_ROW_WORK = 0,       /* launcher.json 条目（RefIndex = CONFIG.Items 下标） */
  GUI_ROW_FILE_MANAGER,   /* 内置：FileManager */
  GUI_ROW_EDITOR,         /* 内置：Editor */
  GUI_ROW_BOOT_MENU,      /* 内置：NVRAM 启动项子菜单 */
  GUI_ROW_SHELL,          /* 内置：返回 Shell */
  GUI_ROW_RESET,          /* 内置：重启 */
  GUI_ROW_DISCOVERY,      /* 内置默认菜单（cfg 缺失/损坏）：auto: 外部介质发现 */
  GUI_ROW_CUSTOM          /* 应用自备条目（Demo 附加页等） */
} GUI_ROW_KIND;

typedef struct {
  CHAR16  Name[GUI_VIEW_NAME_CHARS];  /* 主文案（中文） */
  CHAR16  Sub[GUI_VIEW_SUB_CHARS];    /* 副标题：动作说明 / 路径 / 灰显原因 */
  CHAR16  Marker[4];                  /* '!' / '-' / 空（不依赖图标） */
  UINT32  Kind;                       /* GUI_ROW_KIND */
  UINTN   RefIndex;                   /* WORK: Items 下标；其余 0 */
  BOOLEAN Enabled;                    /* FALSE = 灰显（点击返回 EFI_ACCESS_DENIED） */
  BOOLEAN Danger;                     /* TRUE = 需二次确认（红 + '!'） */
} GUI_MENU_ROW;

typedef struct GUI_MENU_VIEW {
  CHAR16        Title[GUI_VIEW_NAME_CHARS];  /* 中文标题（含版本/架构） */
  CHAR16        Subtitle[GUI_VIEW_SUB_CHARS];/* 一行说明（配置来源/降级） */
  CHAR16        KeyBar[GUI_VIEW_STATUS_CHARS];/* 底部键位条（中文） */
  GUI_MENU_ROW  *Rows;                       /* MemAlloc，GuiViewMenuFree 释放 */
  UINTN         RowCount;
  UINTN         Selected;                    /* 当前选中索引（RowCount>0 时有效） */
  GUI_LIST_VIEW List;                        /* 视口几何 + TopRow */
} GUI_MENU_VIEW;

/** 菜单数据源：全部是借用指针（glue 持有生命周期），Build 内部完成拷贝。 */
typedef struct {
  CONST CONFIG  *Cfg;                  /* NULL = 内置默认菜单（DEGRADED） */
  UINT8          ArchBit;              /* ARCH_X64_BIT / ARCH_AARCH64_BIT */
  BOOLEAN        HasP3;                /* FALSE = 资料区不可用（副标题写明） */
  BOOLEAN        BootMenuAvailable;    /* FALSE = NVRAM 枚举失败 → 灰显 */
  BOOLEAN        FileManagerAvailable; /* 内置 app 路径探测结果 */
  BOOLEAN        EditorAvailable;
  CONST CHAR16  *OverrideTitle;        /* 可 NULL（默认 "EasyEFI 启动菜单"） */
  CONST CHAR16  *OverrideSubtitle;     /* 可 NULL */
} GUI_MENU_SOURCE;

/**
  从 ConfigSchema 数据构建菜单视图：JSON 工作条目在前（按 arch 过滤灰显、
  danger 标记），系统条目在后；Vp 决定视口与可见行数（不裁 Rows）。
  失败（参数非法/内存不足）时 *Out 保持调用方的原值不写。
**/
EFI_STATUS GuiViewMenuBuild (OUT GUI_MENU_VIEW **Out, CONST GUI_MENU_SOURCE *Src,
                             CONST GUI_RECT *Vp, UINTN FontPx);
VOID       GuiViewMenuFree (GUI_MENU_VIEW *V);

/** 便捷封装：菜单命中测试（等价于 GuiViewHitTestList(&V->List, ...)）。 */
EFI_STATUS GuiViewMenuHitTest (CONST GUI_MENU_VIEW *V, INT32 X, INT32 Y, OUT UINTN *Row);

/** 选中某行：越界 EFI_NOT_FOUND；灰显行 EFI_ACCESS_DENIED（选中保持不变）。 */
EFI_STATUS GuiViewMenuSelect (IN OUT GUI_MENU_VIEW *V, UINTN Row);

/**
  键盘导航：Step=±1（或 ±VisibleRows 由调用方决定）。
  SkipDisabled=TRUE 时沿方向跳过灰显行（与 TUI ListHandleKey 一致）；
  全灰显时保持原选中并返回 EFI_NOT_FOUND。环绕（末行 ↓ → 首行）。
  结束时自动把选中行滚入视口。
**/
EFI_STATUS GuiViewMenuMove (IN OUT GUI_MENU_VIEW *V, INTN Step, BOOLEAN SkipDisabled);

/** 状态栏外的一行"当前条目详情"（副标题 + 路径），glue 直接贴文本。 */
EFI_STATUS GuiViewMenuDetailText (CONST GUI_MENU_VIEW *V, OUT CHAR16 *Out, UINTN Cap);

/* =======================================================================
   路径 / 大小 / 时间 纯助手（文件浏览器与状态栏共用）
   ======================================================================= */

/**
  规范化：'\\'→'/'、折叠重复斜杠、去尾斜杠、补前导 '/'；空串 → "/"。
  唯一例外：输入里先出现 ':'（"fs0:EFI/x"）视为已带卷锚点，不硬加前导斜杠；
  锚定由 GuiViewPathSplitVolume 负责（S22 缺陷②）。
**/
EFI_STATUS GuiViewPathNormalize (CONST CHAR16 *In, OUT CHAR16 *Out, UINTN Cap);

/** 拆面包屑段（不含卷前缀），返回段数；空/根 → 0 段。 */
UINTN      GuiViewPathCrumbs (CONST CHAR16 *Path, OUT CHAR16 (*Crumbs)[GUI_VIEW_CRUMB_CHARS], UINTN Max);

/** 面包屑显示文本："fs1: TOOLKIT / EFI / Apps"（Volume 可 NULL/空）。 */
EFI_STATUS GuiViewBreadcrumb (CONST CHAR16 *Volume, CONST CHAR16 *Path,
                              OUT CHAR16 *Out, UINTN Cap);

/** 上级目录（"/EFI/Apps" → "/EFI"；"/EFI" → "/"）。 */
EFI_STATUS GuiViewPathParent (CONST CHAR16 *Path, OUT CHAR16 *Out, UINTN Cap);

/**
  拼接子项（自动补斜杠；Name 为空/全是分隔符时等价于拷贝 Base）。
  Name 自带的 '/' '\\' 前缀会先吃掉，因此不会拼出 "fs1://foo"、"/EFI//Apps"
  （S22 缺陷③）。
**/
EFI_STATUS GuiViewPathJoin (CONST CHAR16 *Base, CONST CHAR16 *Name, OUT CHAR16 *Out, UINTN Cap);

/**
  剥离卷前缀："fs0:\\EFI\\Apps" → Volume="fs0:"、Rel="/EFI/Apps"。
  卷根（"fs1:"，':' 后没有分隔符）→ Volume="fs1:"、Rel="/"（S22 缺陷②）。
  无 "xxx:" 前缀时 Volume 输出空串、Rel = 规范化后的输入（必带前导 '/'）。
**/
EFI_STATUS GuiViewPathSplitVolume (CONST CHAR16 *FullPath, OUT CHAR16 *Volume, UINTN VolCap,
                                   OUT CHAR16 *Rel, UINTN RelCap);

/** 字节数 → 人类可读（二进制单位）："0 B" / "1.5 KiB" / "4.0 MiB" / "3.2 GiB"。 */
VOID       GuiViewFormatSize (UINT64 Bytes, OUT CHAR16 *Out, UINTN Cap);

/** Unix 秒 → UTC "YYYY-MM-DD hh:mm"；0 或越界 → "----------"（不可得 ≠ 1970）。 */
VOID       GuiViewFormatMtime (UINT64 UnixSec, OUT CHAR16 *Out, UINTN Cap);

/** 剩余容量文案："剩余 12.4 GiB / 64.0 GiB"；Total=0 → "容量未知"。 */
VOID       GuiViewCapacityText (UINT64 Total, UINT64 Free, OUT CHAR16 *Out, UINTN Cap);

/* =======================================================================
   文件浏览器视图
   ======================================================================= */

typedef enum {
  GUI_FM_SORT_NAME = 0,   /* 目录优先 + 名称（不区分大小写） */
  GUI_FM_SORT_SIZE,       /* 目录优先 + 大小 */
  GUI_FM_SORT_TIME,       /* 目录优先 + 修改时间 */
  GUI_FM_SORT_EXT         /* 目录优先 + 扩展名（找 .efi/.nsh 快） */
} GUI_FM_SORT;

typedef struct {
  CHAR16  Name[GUI_VIEW_NAME_CHARS];   /* 显示名（原样大小写） */
  CHAR16  RelPath[GUI_VIEW_REL_CHARS]; /* 卷相对路径（不含 fsN:），执行/编辑用 */
  CHAR16  Sub[GUI_VIEW_SUB_CHARS];     /* "1.5 MiB | 2026-11-30 12:04" */
  UINT64  Size;                        /* 排序键（目录恒 0） */
  UINT64  Mtime;                       /* 排序键；0 = 后端不可得 */
  BOOLEAN IsDir;
  BOOLEAN CanExec;                     /* .efi / .nsh（大小写无关） */
  BOOLEAN CanEdit;                     /* 文本类后缀 */
} GUI_FM_ROW;

typedef struct GUI_FM_VIEW {
  CHAR16       Volume[GUI_VIEW_SMALL_CHARS];   /* "fs1: TOOLKIT (NTFS)" */
  CHAR16       Path[GUI_VIEW_PATH_CHARS];      /* 规范化后的当前目录 */
  CHAR16       Breadcrumb[GUI_VIEW_STATUS_CHARS];
  CHAR16       Crumbs[GUI_VIEW_CRUMB_MAX][GUI_VIEW_CRUMB_CHARS];
  UINTN        CrumbCount;
  CHAR16       CapacityText[GUI_VIEW_SMALL_CHARS];
  GUI_FM_ROW   *All;  UINTN AllCount;          /* 源快照（过滤/重排的基准） */
  GUI_FM_ROW   *Rows; UINTN RowCount;          /* 过滤 + 排序后的可见集 */
  UINTN        Selected;
  GUI_LIST_VIEW List;
  UINT32       SortKey;                        /* GUI_FM_SORT */
  BOOLEAN      SortDesc;
  CHAR16       Filter[GUI_VIEW_SMALL_CHARS];
} GUI_FM_VIEW;

/**
  由 FS_ENTRY 数组建 FM 视图（目录优先排序 + 相对路径 + 大小/时间副标题）。
  Entries 为借用；Volume/Path 可为 NULL（显示层降级为未知）。
**/
EFI_STATUS GuiViewFmBuild (OUT GUI_FM_VIEW **Out, CONST FS_ENTRY *Entries, UINTN Count,
                           CONST CHAR16 *Volume, CONST CHAR16 *Path,
                           UINT64 CapacityTotal, UINT64 CapacityFree,
                           CONST GUI_RECT *Vp, UINTN FontPx);
VOID       GuiViewFmFree (GUI_FM_VIEW *V);

/** 改过滤子串（空串 = 取消过滤）：重算 Rows，选中复位到 0 并滚回顶部。 */
EFI_STATUS GuiViewFmSetFilter (IN OUT GUI_FM_VIEW *V, CONST CHAR16 *Filter);

/** 改排序：保持选中"同一个条目"（按 RelPath 认，被过滤掉则退回首行）。 */
EFI_STATUS GuiViewFmSetSort (IN OUT GUI_FM_VIEW *V, UINT32 Key, BOOLEAN Desc);

EFI_STATUS GuiViewFmHitTest (CONST GUI_FM_VIEW *V, INT32 X, INT32 Y, OUT UINTN *Row);
EFI_STATUS GuiViewFmSelect (IN OUT GUI_FM_VIEW *V, UINTN Row);
EFI_STATUS GuiViewFmMove (IN OUT GUI_FM_VIEW *V, INTN Step);

/** 当前选中行（NULL 安全）；无行返回 NULL。 */
CONST GUI_FM_ROW *GuiViewFmCurrent (CONST GUI_FM_VIEW *V);

/* =======================================================================
   编辑器视图
   ======================================================================= */

typedef struct GUI_EDITOR_VIEW {
  CHAR16       FileName[GUI_VIEW_NAME_CHARS];
  CHAR16       Path[GUI_VIEW_PATH_CHARS];        /* 卷相对路径（面包屑尾段） */
  CHAR16       Breadcrumb[GUI_VIEW_STATUS_CHARS];
  BOOLEAN      Modified;                          /* 脏标记 → 标题后缀 '*' */
  UINTN        LineCount;
  UINTN        CursorLine;                        /* 0-based */
  UINTN        CursorCol;                         /* 0-based token 索引 */
  UINTN        ColStart;                          /* 水平滚动起点（token 列） */
  UINTN        CellWidth;                         /* 单格像素宽（glue 按字体实测） */
  GUI_LIST_VIEW List;                             /* TopLine + 可见行复用列表几何 */
  CHAR16       Encoding[GUI_VIEW_SMALL_CHARS];    /* "UTF-8" / "UTF-8 BOM" / "ASCII" */
  CHAR16       Eol[8];                            /* "LF" / "CRLF" / "混合" */
  CHAR16       FindText[GUI_VIEW_SMALL_CHARS];    /* 查找串（空=无查找） */
  UINTN        FindCount;                         /* 命中总数，0=无 */
  UINTN        FindCurrent;                       /* 1-based 第几个命中，0=无 */
  BOOLEAN      CaseSensitive;
  CHAR16       TokenHint[16];                     /* 光标处 "U+XXXX"（非 ASCII） */
} GUI_EDITOR_VIEW;

/**
  初始化编辑器视口（不持有缓冲；行内容渲染由 EditorModel 负责）。
  CellWidth=0 时按"字号档位 / 2"给保守估计（位图拉丁半宽），仅影响列命中。
**/
EFI_STATUS GuiViewEditorInit (OUT GUI_EDITOR_VIEW *V, CONST GUI_RECT *Vp, UINTN FontPx,
                              UINTN CellWidth, CONST CHAR16 *FileName, CONST CHAR16 *Path);

/** 从 MODEL_INFO 同步状态（行数/光标/脏标记/EOL/编码），并把光标滚入视口。 */
EFI_STATUS GuiViewEditorSync (IN OUT GUI_EDITOR_VIEW *V, CONST MODEL_INFO *Info);

/** 点击 → 行/列（行用列表几何，列 = ColStart + (X-OriginX)/CellWidth）。 */
EFI_STATUS GuiViewEditorHitTest (CONST GUI_EDITOR_VIEW *V, INT32 X, INT32 Y,
                                 OUT UINTN *Line, OUT UINTN *Col);

/** 让光标可见（纵向滚行 + 横向滚列），编辑器每次光标变化后调用。 */
EFI_STATUS GuiViewEditorReveal (IN OUT GUI_EDITOR_VIEW *V);

/** 状态栏一行："name * | 行 12/240 列 5 | UTF-8 LF | 匹配 3/7"。 */
EFI_STATUS GuiViewEditorStatusText (CONST GUI_EDITOR_VIEW *V, OUT CHAR16 *Out, UINTN Cap);

/** 标题栏文本："文件名 *"（脏标记进标题，用户一眼看到未保存）。 */
EFI_STATUS GuiViewEditorTitleText (CONST GUI_EDITOR_VIEW *V, OUT CHAR16 *Out, UINTN Cap);

/* =======================================================================
   状态栏 / 降级视图
   ======================================================================= */

/** 字体来源（决定"中文能不能显示"，是降级文案的核心变量）。 */
typedef enum {
  GUI_FONT_UNKNOWN = 0,
  GUI_FONT_CJK_BAKED,     /* 烘焙点阵中文字体：中文完整可用 */
  GUI_FONT_CJK_VECTOR,    /* LVGL 内建 CJK（如 simsun_16_cjk）：字集有限 */
  GUI_FONT_ASCII_ONLY     /* 仅 ASCII：中文显示为占位 —— 明确降级 */
} GUI_FONT_SOURCE;

typedef struct {
  CONST CHAR16 *PageName;        /* 当前页中文名，可 NULL */
  CONST CHAR16 *ErrorBanner;     /* 错误横幅（非空即显示，最高优先），可 NULL */
  CONST CHAR16 *Extra;           /* 页面自定义附加信息，可 NULL */
  GUI_FONT_SOURCE FontSource;
  BOOLEAN        MouseAvailable; /* 指针 indev 是否建立 */
  BOOLEAN        KeyboardAvailable;
  BOOLEAN        P3Available;    /* 资料区是否挂载 */
  UINTN          Width;
  UINTN          Height;
  UINTN          FontPx;         /* 生效字号档位（状态栏通常 16） */
} GUI_STATUS_SOURCE;

typedef struct {
  CHAR16  Line[GUI_VIEW_STATUS_CHARS];   /* 组合好的整条状态栏（含降级文案） */
  CHAR16  FontText[GUI_VIEW_SMALL_CHARS];
  CHAR16  MouseText[GUI_VIEW_SMALL_CHARS];
  CHAR16  ResText[GUI_VIEW_SMALL_CHARS];
  CHAR16  P3Text[GUI_VIEW_SMALL_CHARS];
  CHAR16  ErrorText[GUI_VIEW_STATUS_CHARS];
  BOOLEAN Degraded;                      /* 字体降级 / 无鼠标 / 无 P3 任一 */
  GUI_RECT Rect;                         /* 状态栏在屏幕上的位置（glue 直接摆） */
} GUI_STATUS_VIEW;

/**
  组合状态栏文本：分辨率 → 字体来源 → 鼠标 → 资料区 → 页名 → 附加 → 错误。
  降级文案是这里的第一公民（用户必须一眼看出"现在少了什么能力"）：
    字体 ASCII_ONLY → "字体: 仅 ASCII（中文无法显示）"
    无鼠标          → "鼠标: 不可用（用 ↑ / ↓ / Enter）"
    无 P3           → "资料区: 不可用（内置菜单）"
  Out 为调用方栈/静态缓冲，无分配。
**/
EFI_STATUS GuiViewStatusBuild (OUT GUI_STATUS_VIEW *Out, CONST GUI_STATUS_SOURCE *Src);

/** 状态栏矩形（贴屏幕底边，键位条在其上）。 */
VOID       GuiViewStatusBarRect (OUT GUI_RECT *Rect, UINTN ScreenWidth, UINTN ScreenHeight);

/**
  降级总文案（GUI 起不来时 TUI 侧也可复用同一句话）：
  "图形界面不可用，已回到文本界面（原因：<Reason>）"。
**/
EFI_STATUS GuiViewDegradedText (CONST CHAR16 *Reason, OUT CHAR16 *Out, UINTN Cap);

/* =======================================================================
   S22 契约补遗（2026-12-03）—— 四条"实现早已如此、契约却没写"的口径

   为什么堆在文末而不是各声明旁边：本文件的**行号**被 docs/ 里 83 行引用所依赖
   （98 处提及，分布在 lvgl-gui-design.md 55 / architecture.md 15 /
   guicore-host-test-triage.md 8 / gui-verification.md 5，最大被引行号 675；
   代码注释里 0 处）。在声明之间插注释会让 188 行以后整体下移，把那批引用一次打废，
   所以补遗追加在此处；将来要把哪条挪回对应声明，必须与引用号一起改。
   引用本文件优先写**符号名**，行号只当便利。

   1) GuiViewKeyBarBuild 的 Cap 语义（宿主回归①的根；实现见 GuiView.c:791-794、:806）：
      长度按 已写入 + 键名 + (说明+1) + (已有内容 ? 3 : 0) + 1(NUL) 估算，装不下就把
      **那一条绑定整条丢弃**，绝不写半句，因此 Out 永远是"若干条完整绑定"的前缀，
      同时返回 EFI_BUFFER_TOO_SMALL；Tbl 为 NULL 时是 EFI_SUCCESS + 空条。
      后果要认账：GUI_VIEW_STATUS_CHARS（256）小于某张表的正文长度时，最后一条提示
      永远不显示，而 GuiViewMenuBuild 用 (VOID) 忽略该返回码（GuiView.c:1554-1556）
      ⇒ 表现为静默。抬常量还是按 Cap 自适应省分隔符，要先量各表正文的字符数；
      这条属用户可见，见 D-23 与 docs/guicore-host-test-triage.md ①。

   2) GuiViewKeyHelpBuild 与上面**不对称**（GuiView.c:833-850）：帮助层是逐段拼接的，
      装不下时 Out 里会留下半行（键名 + 制表符 + 说明的前半截），那一行不计入 Lines。
      即"整条丢弃"只对 KeyBar 成立；帮助层要干净前缀，得由调用方给足 Cap。

   3) GuiViewBreadcrumb 的前置条件（宿主回归④）：Path 必须已是 GuiViewPathNormalize
      之后的形态。反斜杠转斜杠是 Normalize 的职责（GuiView.c:1694），
      GuiViewPathCrumbs 只按斜杠切段（GuiView.c:1716-1739）。FM 的两条生产调用链都是
      Normalize 再到这里（GuiView.c:2188 → :2196-2197、:2320-2321），全仓没有第二个
      调用点。不给 Breadcrumb 加一次内部 Normalize 是有意的：它每帧被调，且这种分工
      与 GuiViewPathSplitVolume 单独扛卷锚点是同一个写法。

   4) GuiViewPageBy 的口径**已拍板（2026-12-04）：整页翻页**。视口走整整
      VisibleRows 行（两端由 GuiViewScrollBy 钳制），选中落在新视口首行，
      上页下页同一条规则；不再复用 GuiViewScrollTo 的最小滚动——那正是
      "选中跳、画面不跳"这条红的根因。契约 :140、GuiView.c 的 GuiViewPageBy、
      用例 t22_4 已同批改齐（本文件行数不变，:140 那句是就地改写）。
      已知手感残留：翻到底后连按 PgDn，选中停在末屏首行，末行要用方向键。
   ======================================================================= */

#endif /* GUI_VIEW_H */

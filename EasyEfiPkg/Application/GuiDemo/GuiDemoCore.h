/** @file
  GuiDemo 应用核心（S22）—— 页面导航状态机 + "事件 → 动作"映射，**宿主可测**。

  为什么再分一层
  --------------
  GuiCoreLib 提供的是"视图"（几何、命中、文案），它不知道"点第 3 行之后该干什么"。
  本文件把 Demo 的业务编排（四页导航、二次确认、FM 进入/返回、编辑器载入）做成
  纯状态机，后端能力全部经 GUI_DEMO_OPS 表注入（AGENTS.md：core 只依赖 Ops 表，
  glue 负责装配后端）。这样：
    1. 服务器上没有 LVGL/GOP/鼠标也能把交互流程跑一遍（tests/test_guidemo.c）；
    2. 实机 glue 只剩"摆控件 + 转事件"，出问题时容易定位是渲染还是逻辑。

  本文件绝对不 include lvgl / UEFI 协议头：只吃 Contract 目录下的 .h。
**/
#ifndef GUI_DEMO_CORE_H
#define GUI_DEMO_CORE_H

#include "Contract/GuiView.h"
#include "Contract/FsOps.h"

/* 页面：菜单（主页）→ 卷列表 → 文件列表 → 文本预览。
   刻意做成"一层页"而不是弹层/标签页：固件屏幕上层级越深越难自处（易用性优先）。 */
typedef enum {
  GUI_DEMO_PAGE_MENU = 0,
  GUI_DEMO_PAGE_VOLUMES,
  GUI_DEMO_PAGE_FILES,
  GUI_DEMO_PAGE_EDITOR
} GUI_DEMO_PAGE;

/* 核心交给 glue 执行的动作类型。
   为什么不在 core 里直接调 ExecOps：core 要在宿主跑，且"执行"是后端能力。 */
typedef enum {
  GUI_DEMO_ACT_NONE = 0,     /* 只改了状态（滚动/选中），glue 重画即可 */
  GUI_DEMO_ACT_PAGE,         /* 页面已切换：glue 需要重建控件树 */
  GUI_DEMO_ACT_ITEM,         /* 启动 launcher.json 条目：RefIndex 有效（已过二次确认） */
  GUI_DEMO_ACT_EXEC_APP,     /* 文件浏览器：.efi → glue 走 ExecEfi */
  GUI_DEMO_ACT_EXEC_SCRIPT,  /* 文件浏览器：.nsh → glue 走 ExecNsh */
  GUI_DEMO_ACT_REBOOT,       /* glue 走 ExecReset（已过二次确认） */
  GUI_DEMO_ACT_QUIT,         /* 退出应用（返回 Shell 由 glue 决定方式） */
  GUI_DEMO_ACT_RELOAD,       /* 菜单页 'R'：glue 重读 launcher.json 后调 GuiDemoCoreReload */
  GUI_DEMO_ACT_CONFIRM,      /* 高危动作等待 Y/N：Message 即提示文案，glue 高亮显示 */
  GUI_DEMO_ACT_MESSAGE       /* 仅提示：Path/Message 里是给用户的说明 */
} GUI_DEMO_ACTION_TYPE;

typedef struct {
  UINT32  Type;                 /* GUI_DEMO_ACTION_TYPE */
  UINTN   RefIndex;             /* ACT_ITEM：CONFIG.Items 下标 */
  CHAR16  VolTag[GUI_VIEW_SMALL_CHARS];  /* 执行时的卷前缀 "fs1:"（无卷则空） */
  CHAR16  Path[GUI_VIEW_PATH_CHARS];     /* 卷相对路径（FM 行）或条目路径 */
  CHAR16  Message[GUI_VIEW_STATUS_CHARS];
} GUI_DEMO_ACTION;

/* 键位意图（S22 初版，R6 之前的入口）。保留做兼容：宿主旧用例与 glue 的
   "已知意图"路径仍可用；**键盘优先主入口是下面的 GuiDemoCoreKey(GUI_KEY_IN)**，
   它吃契约语义键，由契约表（GuiViewKeysMenu/List/Editor）决定动作，
   本枚举不再新增成员。 */
typedef enum {
  GUI_DEMO_KEY_UP = 0,
  GUI_DEMO_KEY_DOWN,
  GUI_DEMO_KEY_LEFT,
  GUI_DEMO_KEY_RIGHT,
  GUI_DEMO_KEY_PGUP,
  GUI_DEMO_KEY_PGDN,
  GUI_DEMO_KEY_ENTER,
  GUI_DEMO_KEY_ESC,             /* 返回上一级（菜单页 = 退出） */
  GUI_DEMO_KEY_QUIT,            /* 显式退出（Ctrl+Q 之类，glue 判定） */
  GUI_DEMO_KEY_RELOAD,          /* 菜单页 'R'：重读配置 */
  GUI_DEMO_KEY_YES,             /* 二次确认答复（'Y' 或对话框按钮） */
  GUI_DEMO_KEY_NO               /* 二次确认撤销（'N' / 'Esc' 之外仍可显式给） */
} GUI_DEMO_KEY;

/* 后端能力表（glue 实现；宿主测试用 tests/MockGuiOps.c 记录调用）。
   约定：*List 与 *Read 系列由 callee 分配，core 用配对的 Free 归还。 */
typedef struct {
  VOID       *Ctx;
  UINTN      (*VolumeCount)  (VOID *Ctx);
  EFI_STATUS (*VolumeTag)    (VOID *Ctx, UINTN Index, OUT CHAR16 *Out, UINTN Cap);  /* "fs1:" */
  EFI_STATUS (*VolumeName)   (VOID *Ctx, UINTN Index, OUT CHAR16 *Out, UINTN Cap);  /* "TOOLKIT (NTFS)" */
  EFI_STATUS (*List)         (VOID *Ctx, CONST CHAR16 *VolTag, CONST CHAR16 *Dir,
                              OUT FS_ENTRY **Entries, OUT UINTN *Count,
                              OUT UINT64 *CapacityTotal, OUT UINT64 *CapacityFree);
  VOID       (*FreeList)     (VOID *Ctx, FS_ENTRY *Entries);
  EFI_STATUS (*Read)         (VOID *Ctx, CONST CHAR16 *VolTag, CONST CHAR16 *Path,
                              OUT UINT8 **Bytes, OUT UINTN *Len);
  VOID       (*FreeBytes)    (VOID *Ctx, UINT8 *Bytes);
} GUI_DEMO_OPS;

typedef struct {
  UINTN                  ScreenWidth;
  UINTN                  ScreenHeight;
  UINTN                  FontPx;              /* 16/24/32 三档之一 */
  GUI_FONT_SOURCE        FontSource;          /* 决定状态栏的中文/降级文案 */
  BOOLEAN                MouseAvailable;
  BOOLEAN                KeyboardAvailable;
  BOOLEAN                P3Available;
  UINTN                  EditorMaxBytes;      /* glue 传 PcdGet32(PcdEditorMaxFileSize)，0=内置默认 */
  CONST GUI_DEMO_OPS    *Ops;
  CONST GUI_MENU_SOURCE *Menu;                /* 初始菜单数据源（可 NULL = 内置默认） */
} GUI_DEMO_INIT;

/* 编辑器一行原始字节的位置（read-only 预览够用，渲染由 glue 做 UTF-8 拷贝） */
typedef struct {
  UINTN   Start;      /* 缓冲内偏移 */
  UINTN   Len;        /* 不含行尾 CR/LF */
  BOOLEAN HasCr;      /* CRLF 行（状态栏 EOL 判定用） */
} GUI_DEMO_LINE;

typedef struct GUI_DEMO_CORE GUI_DEMO_CORE;   /* 不透明（Launcher 同款纪律） */

/*
  屏幕切分（坐标一律由 core 计算，glue 只照抄 lv_obj_set_pos —— 这样宿主里
  验证过的"点第 k 行"在实机上还是第 k 行，不被 LVGL 的 padding/flex 改动）：
    y ∈ [0, GUI_TITLE_BAR_H)                             标题条（含"上一级"按钮）
    y ∈ [GUI_TITLE_BAR_H, H - GUI_STATUS_BAR_H - GUI_KEY_BAR_H)   列表 / 编辑区视口
    y ∈ [H - STATUS - KEY, H - STATUS)                   键位条（中文操作提示）
    y ∈ [H - GUI_STATUS_BAR_H, H)                        状态栏（分辨率/字体/鼠标/资料区）
  两侧留出 GUI_EDGE_MARGIN 空白，避免 4K 上贴边、1280x800 上互相挤压。
*/
#define GUI_DEMO_MAX_VOLS  16     /* 卷页行数上限（实机常见 4~10） */
#define GUI_DEMO_MAX_LINES 4000   /* 预览行数上限：超出只读前若干行并提示 */
/* R6 帮助层文案容量（键位表每行 "键名 说明" ≈ 40 单元 × ~20 行；glue 缓存同容量） */
#define GUI_DEMO_HELP_CHARS 1024

/* ---- 生命周期 ---- */
/**
  建立核心：算好四页共用的视口几何（标题条/列表/键位条/状态栏），并构建菜单视图。
  失败（参数非法/内存不足）返回 NULL。
**/
GUI_DEMO_CORE *GuiDemoCoreNew (CONST GUI_DEMO_INIT *Init);
VOID           GuiDemoCoreFree (GUI_DEMO_CORE *C);

/* ---- 只读访问（glue 渲染用） ---- */
GUI_DEMO_PAGE             GuiDemoCorePage (CONST GUI_DEMO_CORE *C);
CONST GUI_MENU_VIEW      *GuiDemoCoreMenu (CONST GUI_DEMO_CORE *C);
CONST GUI_FM_VIEW        *GuiDemoCoreFm (CONST GUI_DEMO_CORE *C);
CONST GUI_EDITOR_VIEW    *GuiDemoCoreEditor (CONST GUI_DEMO_CORE *C);
CONST GUI_STATUS_VIEW    *GuiDemoCoreStatus (CONST GUI_DEMO_CORE *C);
/**
  当前页标题（"启动菜单 / 选择磁盘 / 文件管理器 / 文本预览（只读）"）。
  中文文案只在 core 里出现一次，glue 与状态栏同源，避免两套说法。
**/
EFI_STATUS GuiDemoCorePageTitle (CONST GUI_DEMO_CORE *C, OUT CHAR16 *Out, UINTN Cap);
/** 列表/编辑区视口矩形（glue 照抄坐标摆控件，命中区与宿主测试同一套几何）。 */
VOID GuiDemoCoreListRect (CONST GUI_DEMO_CORE *C, OUT GUI_RECT *Rect);
/** 键位条矩形（状态栏矩形在 GuiDemoCoreStatus()->Rect；标题条 = [0, GUI_TITLE_BAR_H)）。 */
VOID GuiDemoCoreKeyRect (CONST GUI_DEMO_CORE *C, OUT GUI_RECT *Rect);
/** "上一级"按钮矩形（标题条内，glue 摆控件 + 命中区都够大）。 */
VOID GuiDemoCoreUpRect (CONST GUI_DEMO_CORE *C, OUT GUI_RECT *Rect);
/** "上一级"按钮的中文文案（与 core 内部同源）。 */
EFI_STATUS GuiDemoCoreUpLabel (CONST GUI_DEMO_CORE *C, OUT CHAR16 *Out, UINTN Cap);
/** 卷页第 Row 行的显示文本（"TOOLKIT (NTFS) fs1:"）。 */
EFI_STATUS GuiDemoCoreVolumeText (CONST GUI_DEMO_CORE *C, UINTN Row, OUT CHAR16 *Out, UINTN Cap);
CONST GUI_DEMO_LINE      *GuiDemoCoreLine (CONST GUI_DEMO_CORE *C, UINTN Index);
UINTN                     GuiDemoCoreLineCount (CONST GUI_DEMO_CORE *C);
BOOLEAN                   GuiDemoCorePendingConfirm (CONST GUI_DEMO_CORE *C);
BOOLEAN                   GuiDemoCoreQuitRequested (CONST GUI_DEMO_CORE *C);
UINTN                     GuiDemoCoreSelected (CONST GUI_DEMO_CORE *C);   /* 当前页高亮行 */

/* ---- 后端/环境变化 ---- */
/** 输入外设或字体探测结果变化后刷新状态栏（glue 在 LvglInputInit 之后调一次）。 */
EFI_STATUS GuiDemoCoreSetFlags (IN OUT GUI_DEMO_CORE *C, GUI_FONT_SOURCE FontSource,
                                BOOLEAN MouseAvailable, BOOLEAN KeyboardAvailable,
                                BOOLEAN P3Available);
/** 重读菜单（菜单页 'R'）：Src 为借用指针，core 内部重建视图。 */
EFI_STATUS GuiDemoCoreReload (IN OUT GUI_DEMO_CORE *C, CONST GUI_MENU_SOURCE *Src);

/* ---- 输入：点击（指针 = bonus 快捷入口；R6 裁定下每个动作都有等价键位） ---- */
/**
  单击 = 选中并执行该条目（固件鼠标做双击不可靠：绝对指针丢帧、SimplePointer
  没有稳定的双击时序）。危险条目不会在这里执行，而是转成 GUI_DEMO_ACT_CONFIRM。
  模态期间（待确认 / 帮助层打开）一律 EFI_NOT_READY：指针也不能穿透模态。
  成功的点击同时把焦点区拉回 LIST 并清空 type-ahead 缓冲（与键盘同一条状态机）。
**/
EFI_STATUS GuiDemoCoreMenuClick (IN OUT GUI_DEMO_CORE *C, INT32 X, INT32 Y, OUT GUI_DEMO_ACTION *Act);
EFI_STATUS GuiDemoCoreVolumeClick (IN OUT GUI_DEMO_CORE *C, INT32 X, INT32 Y, OUT GUI_DEMO_ACTION *Act);
EFI_STATUS GuiDemoCoreFileClick (IN OUT GUI_DEMO_CORE *C, INT32 X, INT32 Y, OUT GUI_DEMO_ACTION *Act);
EFI_STATUS GuiDemoCoreEditorClick (IN OUT GUI_DEMO_CORE *C, INT32 X, INT32 Y, OUT GUI_DEMO_ACTION *Act);
/** 面包屑"上一级"按钮（glue 把标题条区域的点击转到这里，无坐标依赖）。 */
EFI_STATUS GuiDemoCoreGoUp (IN OUT GUI_DEMO_CORE *C, OUT GUI_DEMO_ACTION *Act);
/** 当前页高亮项的"执行"（键盘 Enter 与焦点对象上的 LV_EVENT_CLICKED 同一条路径）。 */
EFI_STATUS GuiDemoCoreActivate (IN OUT GUI_DEMO_CORE *C, OUT GUI_DEMO_ACTION *Act);
/** 二次确认答复（Y/N 键或对话框上的两个按钮）。Yes=FALSE 则撤销待执行动作。 */
EFI_STATUS GuiDemoCoreConfirm (IN OUT GUI_DEMO_CORE *C, BOOLEAN Yes, OUT GUI_DEMO_ACTION *Act);

/* ---- 输入：键盘 ---- */

/*
  主入口（S22 R6，键盘优先）：吃契约的归一化按键 GUI_KEY_IN（Scan/Ch/Mods），
  core 内部按当前页面取契约键位表（GuiViewKeysForPage）→ GuiViewKeyLookup
  解析成 GUI_KEY_ACTION 再分发。唯一事实来源是契约表，Demo 不再自带键位字面量。

  流程（固定，见 GuiDemoCore.c 注释）：
    1. GuiViewTypeAheadExpired()   —— 超时即静默清空缓冲；
    2. GuiViewKeyLookup()          —— 查不到绑定 → EFI_NOT_READY，状态零改动
       （与 TUI ListHandleKey "非本域键不消费"纪律一致）；
    3. TYPE_* 动作 → GuiViewTypeAheadFeed()，被吸收则 GuiViewTypeAheadLocate()
       + 选中/滚动同步；未被吸收同样 EFI_NOT_READY；
    4. 其余动作按 GUI_KEY_ACTION 分发。
  查表放在喂缓冲**之前**：契约表"表序即优先级"（GuiView.h::GUI_KEY_BINDING 注释），
  字母命令键（R/S/F…）在表内排在 TYPE_LETTER 之前，若先喂缓冲命令键就永远到不了。
  NowMs 由 glue 喂（LvglTickGetMs()），core 内部不摸时钟（宿主可测）。

  焦点区：core 持有 GUI_FOCUS_STATE。Present：菜单页 = LIST；其余页 = LIST |
  HEADER（"上一级"）。Tab/Shift+Tab → GuiViewFocusMove；确认框与帮助层走
  GuiViewFocusEnterModal/ExitModal（模态期间 Tab 被锁在对话框内）。
*/
EFI_STATUS GuiDemoCoreKey (IN OUT GUI_DEMO_CORE *C, CONST GUI_KEY_IN *In,
                           UINT64 NowMs, OUT GUI_DEMO_ACTION *Act);

/* 兼容入口（S22 初版语义键）：把旧意图映射成契约动作后走同一条分发路径。
   新代码一律用上面的 GuiDemoCoreKey。 */
EFI_STATUS GuiDemoCoreKeyIntent (IN OUT GUI_DEMO_CORE *C, GUI_DEMO_KEY Key, OUT GUI_DEMO_ACTION *Act);

/* ---- 焦点区 / 打字直达 / 帮助层（glue 渲染与 lv_group 对齐用，全只读） ---- */

/** 当前焦点区状态（NULL 安全；Present/Current/Modal）。 */
CONST GUI_FOCUS_STATE * GuiDemoCoreFocus (CONST GUI_DEMO_CORE *C);
/**
  glue 的 lv_group 焦点挪到某区对象时同步过来（Tab 在 LVGL 层被 indev 消化，
  不会以按键形式到达 core，见 GuiLvgl.c "group 与焦点区对齐"注释）。
  不在 Present 里的区返回 EFI_INVALID_PARAMETER 且不改状态。
**/
EFI_STATUS GuiDemoCoreSetFocusZone (IN OUT GUI_DEMO_CORE *C, UINT32 Zone);
/** 帮助层是否打开（模态；glue 据此显示浮层并冻结 lv_group）。 */
BOOLEAN    GuiDemoCoreHelpVisible (CONST GUI_DEMO_CORE *C);
/** 帮助层文案（GuiViewKeyHelpBuild 生成，含"如何关闭"一行；未打开时为空串）。 */
CONST CHAR16 * GuiDemoCoreHelpText (CONST GUI_DEMO_CORE *C);
/** 当前页键位条文案 = GuiViewKeyBarBuild(页表) + 打字直达回显（无分配）。 */
CONST CHAR16 * GuiDemoCoreKeyBarText (CONST GUI_DEMO_CORE *C);

/* ---- 序号可见化（"数字直跳"能被用户发现的前提） ---- */

/** 当前页总行数（菜单/卷/文件 = 行数；预览 = 行数）。 */
UINTN      GuiDemoCoreRowCount (CONST GUI_DEMO_CORE *C);
/** 当前页视口首行全量索引（glue 渲染起点，含卷页——旧版 VolMirror 由此退役）。 */
UINTN      GuiDemoCoreTopRow (CONST GUI_DEMO_CORE *C);
/**
  第 Row 行的**带序号**显示文案："12. TOOLKIT (NTFS)"（GuiViewRowNumber 前缀 +
  原始标签；菜单页还含 Marker）。行越界 EFI_INVALID_PARAMETER。
**/
EFI_STATUS GuiDemoCoreRowLabel (CONST GUI_DEMO_CORE *C, UINTN Row, OUT CHAR16 *Out, UINTN Cap);
/**
  第 Row 行的**裸标签**（无序号；喂给 GuiViewTypeAheadLocate / 渲染兜底用）。
  预览页返回该行前 32 个可打印字符的 UCS-2 前缀。越界 EFI_INVALID_PARAMETER。
**/
EFI_STATUS GuiDemoCoreRowText (CONST GUI_DEMO_CORE *C, UINTN Row, OUT CHAR16 *Out, UINTN Cap);
/** 第 Row 行是否可用（灰显行：type-ahead 要跳过；预览页恒 TRUE）。 */
BOOLEAN    GuiDemoCoreRowEnabled (CONST GUI_DEMO_CORE *C, UINTN Row);

/* ---- 焦点同步（无鼠标时的降级导航） ---- */
/**
  LVGL 的 group 自己把焦点挪到了第 Row 行（Tab/方向键），把模型选中对齐过去。
  灰显行/越界行返回 EFI_NOT_FOUND 且不改状态。
**/
EFI_STATUS GuiDemoCoreSyncFocus (IN OUT GUI_DEMO_CORE *C, UINTN Row);

#endif /* GUI_DEMO_CORE_H */

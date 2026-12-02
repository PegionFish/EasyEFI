/** @file
  GuiMini.c — LVGL 移植层"四地基"最小可运行探针（S22 技术基座）。

  本应用只做一件事：把 Contract/LvglPort.h 与 Contract/LvglInput.h 承诺的四条
  地基在真机/QEMU 上跑出**可观测的证据**，并画到屏幕、打到串口、落进 P3 日志。
    1. GOP 显示     —— LvglPortInit 建起 display + DIRECT 后备缓冲。本文件用
                       LV_EVENT_RENDER_READY / LV_EVENT_REFR_READY 两个计数器区分
                       "真画了脏区"和"跑了一轮刷新"（语义见 MiniDispEvent 注释）。
    2. tick/定时器  —— LvglTickGetMs() 递增 + 一个 lv_timer_create() 周期回调计数。
                       回调只在 lv_timer_handler 里跑，而 lv_timer_handler 只在
                       LvglPortPoll 里跑 → 一条链同时验两处。
    3. 内存分配     —— Mini 自己跑一次真实往返：lv_malloc → 写模式 → lv_realloc
                       扩容 → 回读 → lv_realloc 收缩 → 回读 → lv_free。四个符号都
                       来自 LvglPortLib/MemAlloc.c（stdlib/lv_mem.c:70 确认
                       LV_USE_STDLIB_MALLOC=CUSTOM 时 lv_malloc 转 lv_malloc_core）。
    4. 事件泵       —— 计 LvglPortPoll() 迭代数；按键只可能经 1ms 泵到达（纯 Stall
                       轮询收不到任何键，AGENTS.md S21/S22 实证），所以
                       "keys>0" 就是"泵在工作"的直接证据，不需要额外后端。

  **刻意零上层依赖**：不 include Contract/GuiView.h、不链 GuiCoreLib、不链
  LvglFontCjkLib、不引用 GuiDemo 的任何符号。Mini 是基座验收件，界面越笨越好；
  上层怎么改都不该让"地基通没通"的结论跟着抖。

  文字全 ASCII（含 U16("...") 字面量）：Mini 的字体链只有 LVGL 自带
  lv_font_montserrat_14/16/24（EasyEfiPkg/Library/LvglLib/lv_conf.h:148-150），
  没有中文字形。若在这里写中文，屏幕上是方框，而方框会被误读成"移植层故障"——
  先例是 LvglFontCjkLib 的 ④ 层横幅同样刻意用英文。Mini 的通过结论必须与
  字体链路无关，这是它存在的意义。

  装配时序（Contract/LvglPort.h:20-36 冻结，两侧都不得违反）：
      LvglPortInit() → LvglInputInit() → while(!quit) LvglPortPoll() →
      LvglInputDeinit() → LvglPortDeinit()

  降级（硬性要求）：LvglPortInit 返回 EFI_UNSUPPORTED（无 GOP / PixelBitMask
  像素格式 / 零分辨率）或 EFI_DEVICE_ERROR（lv_mem_test 失败）时，只 Print 一行
  ASCII 诊断然后 return —— 不 ASSERT、不 CpuDeadLoop、不 stall 固件，Launcher
  必须还能继续跑。此时打 **GUIMINI SKIP**（而不是 FAIL）：让冒烟脚本能把
  "这台机器没有可用 GOP" 与 "移植层坏了" 分成两类结论，前者不是 Mini 的失败。

  调用约定纪律（易踩，已核过源）：
    * UefiMain 是 EFIAPI（UefiApplicationEntryPoint 的入口要求）。
    * 交给 LVGL 的回调（lv_event_cb_t / lv_timer_cb_t）**必须不带 EFIAPI**：
      它们由 LVGL 经函数指针调用，而声明处（src/misc/lv_event.h:29、
      src/misc/lv_timer.h:36）没有 EFIAPI；X64 上 EFIAPI = ms_abi，与实际
      调用约定不一致会导致参数寄存器错位。GuiDemo/GuiLvgl.c 通篇无 EFIAPI，
      同一结论。
    * 本文件唯一的变参函数是自己的 MiniLogWrap？没有——日志一律直接用
      LogOps.h 的 LOG()（LogLib 的 LogWrite 已在契约头声明 EFIAPI）✓。
**/

#include <Library/LvglLib.h>      /* 必须是第一条 LVGL include：定义 LV_CONF_PATH */

#include <Uefi.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/PrintLib.h>
#include <Library/PcdLib.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/ShellParameters.h>

#include "Contract/EfiCompat.h"   /* U16() */
#include "Contract/LvglPort.h"    /* LvglPortInit/Poll/Deinit/GetResolution/GetMs/Ready */
#include "Contract/LvglInput.h"   /* LvglInputInit/Deinit, KbdGetModifiers, Mouse*, KbdGroup */
#include "Contract/LogOps.h"      /* LOG()/LogInit/LogShutdown —— P3 日志，非致命 */

/* =======================================================================
   常量
   ======================================================================= */

#define MINI_PAD          12              /* 屏边留白（像素） */
#define MINI_TITLE_H      34              /* 标题行占高（montserrat_24） */
#define MINI_LINE_H       25              /* 正文行高：montserrat_16 行高≈19 + line_space 6 */
#define MINI_BODY_LINES   11              /* 常显区行数（MiniBuildBody 的 \n 数） */
#define MINI_DET_LINE_H   20              /* 详情行高：montserrat_14 行高≈16 + line_space 4 */
#define MINI_DET_LINES    11              /* F1 详情区行数（MiniBuildDetail 的 \n 数） */
#define MINI_HINT_H       30              /* 底部键位提示条占高 */
#define MINI_BTN_W        120             /* QUIT 按钮：鼠标 bonus 路径，非唯一路径 */
#define MINI_BTN_H        44              /* 命中高 ≥ 44px，鼠标点得到 */

#define MINI_TXT_CAP      1024            /* 常显区文本缓冲 */
#define MINI_DET_CAP      1024            /* 详情区文本缓冲 */
#define MINI_ARG_CAP      256             /* 命令行文本缓冲（CHAR16） */
#define MINI_ASCII_CAP    48              /* CHAR16 → ASCII 降采样缓冲 */

#define MINI_TIMER_MS     250             /* lv_timer 周期：证明 tick→lv_timer 通了 */
#define MINI_TEXT_MS      120             /* 屏幕文本重装配最小间隔（省无谓脏区） */

/*
  自检预算。刻意**不走 PCD**：EasyEfiPkg.dec 是 leader 独占，Mini 无权逼契约改动；
  要改就加 BuildOptions：-DMINI_ST_FRAMES_DEFAULT=60 -DMINI_ST_MS_DEFAULT=8000
  （README 的"可调项"节给了确切写法），命令行 --frames=N/--ms=N 也能覆盖。
*/
#define MINI_ST_FRAMES_DEFAULT  30        /* 至少 paint 这么多帧 */
#define MINI_ST_MS_DEFAULT      6000      /* 或最多跑这么久 */
#define MINI_ST_MIN_TICK_MS     1500      /* tick 必须至少推进这么多 */
#define MINI_ST_MIN_POLLS       20        /* 泵必须至少跑这么多轮 */
#define MINI_FUSE_POLLS         3000000u  /* 保险丝：泵 ~1ms/轮 ⇒ 约 50 分钟上限 */

#define MINI_EXIT_USER          0         /* 用户按键/按钮退出（交互模式正常收尾） */
#define MINI_EXIT_SELFTEST      1         /* 自检预算到点 */
#define MINI_EXIT_FUSE          2         /* 撞上 MINI_FUSE_POLLS 保险丝 */

/*
  Ctrl+Q 的可达性由输入层保证，不在本应用里做编码考古：
  UEFI SimpleTextInput 把 Ctrl+Q 报成 UnicodeChar=0x11 且 ScanCode=0，而
  lv_key_t 把 17 定义成 LV_KEY_UP（src/core/lv_group.h:26）⇒ 单看键值无法区分。
  LvglInputLib 的 MapUefiKey 已把 0x01..0x1A 折成 LVGL_KEY_CTRL 私有码位，
  本文件只需 LVGL_KEY_IS_CTRL + LVGL_KEY_CTRL_LETTER，**不必**再叠加
  LvglKbdGetModifiers() 的 CTRL 位（旧写法还会让 Ctrl+↑ 误判成退出）。
*/

/* =======================================================================
   状态
   ======================================================================= */

typedef struct {
  /* 地基 1：GOP 显示 */
  UINT32              Hor;                /* LvglPortGetResolution 原值（断言用） */
  UINT32              Ver;
  UINT32              LayW;               /* 布局用：Hor==0 时兜底 1024，不污染断言 */
  UINT32              LayH;
  lv_color_format_t   ColorFmt;
  BOOLEAN             DispReady;
  BOOLEAN             BufActive;
  UINT32              RefrRounds;         /* LV_EVENT_REFR_READY */
  UINT32              PaintedFrames;      /* LV_EVENT_RENDER_READY（真有脏区） */
  UINT32              FullRedraws;

  /* 地基 2：tick / 定时器 */
  UINT32              Tick0;
  UINT32              TickLast;
  UINT32              TimerCbs;
  UINT32              TimerPeriod;

  /* 地基 3：内存 */
  BOOLEAN             MemProbeOk;
  UINT32              MemProbeStep;

  /* 地基 4：事件泵 / 输入后端 */
  UINT32              Polls;
  UINT32              Keys;
  UINT32              LastKey;
  UINT32              LastMods;
  BOOLEAN             ModsEverSeen;       /* 曾出现非 0 修饰键 → Ex 协议路径活着 */
  BOOLEAN             MouseAvail;
  INT32               MouseX;
  INT32               MouseY;
  UINT32              MouseMoves;

  /* 控制流 */
  BOOLEAN             Quit;
  UINT32              QuitWhy;
  BOOLEAN             DetailVisible;
  BOOLEAN             ForceFullRedraw;
  BOOLEAN             SelfTest;
  UINT32              WantFrames;
  UINT32              WantMs;
  UINTN               ArgSelftest;        /* 1 = 命令行显式要求，0 = 没要求 */
  BOOLEAN             InputInitFailed;

  /* 固件/PCD 诊断 */
  UINT32              FwVersion;
  UINT32              FwRevision;
  UINT32              DbgLevel;
  CHAR8               VendorAscii[MINI_ASCII_CAP];

  /* LVGL 对象（挂在 LVGL 全局态上，由 lv_deinit 统一回收；Deinit 后置 NULL） */
  lv_display_t        *Disp;
  lv_obj_t            *Title;
  lv_obj_t            *Body;
  lv_obj_t            *Detail;
  lv_obj_t            *Hint;
  lv_obj_t            *Focus;
  lv_obj_t            *QuitBtn;
  lv_timer_t          *Timer;
  lv_group_t          *Group;
  lv_indev_t          *Mouse;

  /* 文本缓存（同内容不重复 set_text，免得白置脏区、污染刷屏统计） */
  CHAR8               BodyCache[MINI_TXT_CAP];
  CHAR8               DetCache[MINI_DET_CAP];
  CHAR8               HintCache[192];
  CHAR8               Scratch[MINI_TXT_CAP];
  CHAR16              ArgText[MINI_ARG_CAP];
} MINI_STATE;

STATIC MINI_STATE  mSt;

/* =======================================================================
   小工具
   ======================================================================= */

/**
  架构名：编译期宏，权威（与 GuiDemo/UefiMain.c:443-449 同一写法）。
  不查 SMBIOS、不查 Protocol —— Mini 要能在任何降级形态下都答得出这一项。
**/
STATIC
CONST CHAR8 *
MiniArchName (
  VOID
  )
{
#if defined (MDE_CPU_X64)
  return "x64";
#elif defined (MDE_CPU_AARCH64)
  return "aa64";
#else
  return "unknown";
#endif
}

/**
  CHAR16 token 与 ASCII 字面量做大小写无关相等比较。
  刻意不用 BaseLib 的 StriCmp：该符号在 MdePkg 各版本间的存在性我不在本机核过
  （无 edk2 树），而这里只需要比几个短 ASCII token，自己写 20 行零风险。
**/
STATIC
BOOLEAN
MiniTokenIs (
  IN CONST CHAR16  *Tok,
  IN CONST CHAR8   *Ascii
  )
{
  UINTN  i;

  for (i = 0; ; i++) {
    CHAR16  A = Tok[i];
    CHAR16  B = (CHAR16)Ascii[i];

    if ((A >= U16("a")[0]) && (A <= U16("z")[0])) {
      A = (CHAR16)(A - 32);
    }
    if ((B >= U16("a")[0]) && (B <= U16("z")[0])) {
      B = (CHAR16)(B - 32);
    }
    if (A != B) {
      return FALSE;
    }
    if (A == 0) {
      return TRUE;
    }
  }
}

/**
  CHAR16 十进制 → UINT32（只吃数字，越界饱和）。
  同上：不依赖 StrDecimalToUintn，避免"本机无法验证的 BaseLib 符号"。
**/
STATIC
UINT32
MiniParseDec (
  IN CONST CHAR16  *S
  )
{
  UINT32  V;

  V = 0;
  while ((*S >= U16("0")[0]) && (*S <= U16("9")[0])) {
    if (V > 0x0FFFFFFFu) {                  /* 防溢出：饱和即可，值随后还有钳制 */
      return 0x0FFFFFFFu;
    }
    V = (V * 10u) + (UINT32)(*S - U16("0")[0]);
    S++;
  }
  return V;
}

/**
  把 LVGL 键值归类成一个 ASCII 词。
  **注意这不是 ScanCode**：Contract/LvglInput.h 的 MapUefiKey 把
  EFI_INPUT_KEY{ScanCode,UnicodeChar} 折叠成一个 uint32 键值，原始扫描码
  没有透传到应用层（已登记为 CER-1 契约缺口）。这里的分类只是"最可能的来源"，
  依据是 Contract/LvglInput.h:53-62 与 InputKeyboard.c:232-294 的映射表：
  LVGL_KEY_PAGE_UP/…/F12 与 Home/End/Del 只可能来自 ScanCode；可打印码位
  只可能来自 UnicodeChar；ESC/Enter/方向键两条路都可能。
**/
STATIC
CONST CHAR8 *
MiniKeyClass (
  UINT32  Key
  )
{
  if (LVGL_KEY_IS_CTRL (Key)) {
    return "ctrl+letter<-folded";   /* 输入层已把控制码折进私有码位 */
  }
  if ((Key >= LVGL_KEY_PAGE_UP) && (Key <= LVGL_KEY_F12)) {
    return "func<-scan";
  }
  if ((Key == LV_KEY_UP) || (Key == LV_KEY_DOWN) ||
      (Key == LV_KEY_LEFT) || (Key == LV_KEY_RIGHT) ||
      (Key == LV_KEY_HOME) || (Key == LV_KEY_END) ||
      (Key == LV_KEY_DEL))
  {
    return "nav<-scan";   /* 只可能来自 ScanCode：控制码已在上面分流 */
  }
  if (Key == LV_KEY_ESC) {
    return "esc<-scan-or-0x1B";
  }
  if ((Key == LV_KEY_ENTER) || (Key == LV_KEY_BACKSPACE) ||
      (Key == LV_KEY_NEXT) || (Key == LV_KEY_PREV))
  {
    return "edit<-unicode";
  }
  if ((Key >= 0x20u) && (Key <= 0x7Eu)) {
    return "print<-unicode";
  }
  if (Key == 0u) {
    return "none";
  }
  return "other";
}

/**
  CHAR16 → ASCII（非可打印 ASCII 一律 '?'）。
  LVGL label 吃 UTF-8，但本文件只用 ASCII，所以这里做有损降采样而不是转码：
  固件厂商串是 CHAR16，塞进 LVGL 会出现字体无字形的方框，不如直接折成 '?'。
**/
STATIC
VOID
MiniU16ToAscii (
  IN  CONST CHAR16  *S,
  OUT CHAR8         *D,
  IN  UINTN         Cap
  )
{
  UINTN  i;

  if ((D == NULL) || (Cap == 0)) {
    return;
  }
  D[0] = 0;
  if ((S == NULL) || (Cap < 2)) {
    return;
  }
  for (i = 0; (i < Cap - 1) && (S[i] != 0); i++) {
    D[i] = (CHAR8)((S[i] < 0x20u) || (S[i] > 0x7Eu) ? '?' : S[i]);
  }
  D[i] = 0;
}

/**
  只在文本真的变了时才 lv_label_set_text：LVGL 的 set_text 无条件置脏，
  否则每 120ms 都会白刷一整屏，paint 帧计数就失去了"脏区在变"的含义。
**/
STATIC
VOID
MiniSetLabel (
  IN lv_obj_t   *Label,
  IN OUT CHAR8  *Cache,
  IN UINTN      Cap,
  IN CONST CHAR8  *New
  )
{
  UINTN  N;

  if ((Label == NULL) || (New == NULL) || (Cache == NULL) || (Cap < 2)) {
    return;
  }
  N = AsciiStrLen (New);
  if (N > Cap - 1) {
    N = Cap - 1;
  }
  if ((AsciiStrLen (Cache) == N) && (CompareMem (Cache, New, N) == 0)) {
    return;                               /* 内容没变：不置脏 */
  }
  CopyMem (Cache, New, N);
  Cache[N] = 0;
  lv_label_set_text (Label, Cache);        /* LVGL 内部复制，缓冲可复用 */
}

/* =======================================================================
   LVGL 回调（一律**不带 EFIAPI**，理由见文件头"调用约定纪律"）
   ======================================================================= */

/**
  display 事件计数。两种"帧"必须分开看：
    LV_EVENT_RENDER_READY —— src/core/lv_refr.c:403，仅当 inv_p != 0（真有脏区
                             被画出来）才发；这是"渲染帧数"。
    LV_EVENT_REFR_READY   —— src/core/lv_refr.c:428，刷新轮次的收尾（含因
                             inv_p==0 走 goto refr_finish 的空轮）。
  刷新定时器每跑一轮就 lv_timer_pause（lv_refr.c:359），只有再次置脏才被
  lv_timer_resume（display/lv_display.c:1128）⇒ refr 计数 ≈ 真实重绘轮次，
  而**不是** LvglPortPoll 次数的下界。两者一起才说明"泵在跑 + 画面在变"。
**/
STATIC
VOID
MiniDispEvent (
  lv_event_t  *e
  )
{
  switch (lv_event_get_code (e)) {         /* misc/lv_event.h:161 */
    case LV_EVENT_RENDER_READY:
      mSt.PaintedFrames++;
      break;

    case LV_EVENT_REFR_READY:
      mSt.RefrRounds++;
      break;

    default:
      break;                                /* 含 LV_EVENT_DELETE（Deinit 时发） */
  }
}

/**
  周期 lv_timer 回调。tick → lv_timer_handler() → 本回调，这条链就是
  "定时器地基"的直接证据（LvglPortPoll 之外没有任何手工驱动）。
  顺带在这里采样指针坐标（lv_indev_get_point 纯读，不改 indev 状态）。
**/
STATIC
VOID
MiniTimerCb (
  lv_timer_t  *tmr
  )
{
  lv_point_t  Pt;

  (VOID)tmr;
  mSt.TimerCbs++;

  if (mSt.Mouse != NULL) {
    Pt.x = 0;
    Pt.y = 0;
    lv_indev_get_point (mSt.Mouse, &Pt);   /* indev/lv_indev.c:457（NULL/类型安全） */
    if ((Pt.x != mSt.MouseX) || (Pt.y != mSt.MouseY)) {
      mSt.MouseX = Pt.x;
      mSt.MouseY = Pt.y;
      mSt.MouseMoves++;
    }
  }
}

/**
  键盘事件。焦点对象 = mSt.Focus（由 LvglInputLib 的 keypad indev 经
  lv_indev_set_group(InputKeyboard.c:688) 绑定的那个 group 派发 LV_EVENT_KEY）。
  这里**只记录状态 + 置标志**，一切改文本/改对象的动作都回主循环做：
  回调运行在 lv_timer_handler 内部，就地重排对象树是给自己埋雷。
**/
STATIC
VOID
MiniKeyEvent (
  lv_event_t  *e
  )
{
  UINT32  Key;
  UINT32  Mods;

  Key  = lv_event_get_key (e);             /* core/lv_obj_event.h:129 */
  Mods = LvglKbdGetModifiers ();           /* 契约：PRESSED 派发前已更新 */

  mSt.Keys++;
  mSt.LastKey  = Key;
  mSt.LastMods = Mods;
  if (Mods != 0) {
    mSt.ModsEverSeen = TRUE;               /* 只有 SimpleTextInputEx 会给非 0 */
  }

  /*
    退出有 4 条纯键盘路径（q / Q / Esc / Ctrl+Q），鼠标按钮只是 bonus，
    所以"鼠标坏掉"永远不会把人困在 Mini 里。

    Ctrl+Q 的可辨识性由输入层负责（见文件头 MINI_FUSE_POLLS 下方的说明）：
    LvglInputLib 已把旧路径的控制码折成 LVGL_KEY_CTRL 私有码位，故本应用
    不再读修饰位图来猜"这个 0x11 到底是 Ctrl+Q 还是 ↑"。q/Q/Esc 三条裸键
    退路仍然保留——键盘第一等不等于"只有一条路径"。
  */
  if (LVGL_KEY_IS_CTRL (Key)) {
    if (LVGL_KEY_CTRL_LETTER (Key) == 'q') {
      mSt.Quit    = TRUE;
      mSt.QuitWhy = MINI_EXIT_USER;
    }
  }

  switch (Key) {
    case (UINT32)'q':
    case (UINT32)'Q':
    case LV_KEY_ESC:
      mSt.Quit    = TRUE;
      mSt.QuitWhy = MINI_EXIT_USER;
      break;

    case LVGL_KEY_F1:                       /* 0x00FF0011，Contract/LvglInput.h:93 */
      mSt.DetailVisible = !mSt.DetailVisible;
      break;

    case LV_KEY_ENTER:
      mSt.ForceFullRedraw = TRUE;          /* 主循环里整屏 invalidate + lv_refr_now */
      break;

    default:
      break;
  }
}

/**
  鼠标 bonus 路径：QUIT 按钮。
  刻意**不加进 lv_group**：LVGL 点击会把焦点挪到被点对象上，若按钮也在 group 里，
  点一下之后键盘就会打到按钮而不是焦点承接对象。让它当"只吃点击的局外人"。
**/
STATIC
VOID
MiniQuitBtnEvent (
  lv_event_t  *e
  )
{
  (VOID)e;
  mSt.Quit    = TRUE;
  mSt.QuitWhy = MINI_EXIT_USER;
}

/* =======================================================================
   地基 3：内存钩子往返探针
   ======================================================================= */

/**
  @param Step  失败在哪一步：1=malloc 2=扩容 3=扩容回读 4=收缩 5=收缩回读
  @return TRUE = 全过
  lv_realloc 失败时原块仍有效（MemAlloc.c 的注释与 C 契约一致），所以每条
  失败路径都按"当前持有的那个指针"去 lv_free；lv_free_core(NULL) 容忍 NULL。
**/
STATIC
BOOLEAN
MiniMemProbe (
  OUT UINT32  *Step
  )
{
  UINT8   *A;
  UINT8   *B;
  UINT8   *C;
  UINTN   i;
  BOOLEAN Pass;

  *Step = 0;
  Pass  = FALSE;
  A     = NULL;
  B     = NULL;
  C     = NULL;

  A = (UINT8 *)lv_malloc (64);             /* stdlib/lv_mem.h:69 */
  if (A == NULL) {
    *Step = 1;
    goto Done;
  }
  for (i = 0; i < 64; i++) {
    A[i] = (UINT8)(0xA5 ^ (i & 0x1Fu));
  }

  B = (UINT8 *)lv_realloc (A, 512);        /* stdlib/lv_mem.h:91 */
  if (B == NULL) {
    *Step = 2;
    goto Done;
  }
  A = NULL;                                /* 旧块已被 lv_realloc_core FreePool */
  for (i = 0; i < 64; i++) {
    if (B[i] != (UINT8)(0xA5 ^ (i & 0x1Fu))) {
      *Step = 3;
      break;
    }
  }
  if (*Step != 0) {
    goto Done;
  }

  C = (UINT8 *)lv_realloc (B, 16);
  if (C == NULL) {
    *Step = 4;
    goto Done;
  }
  B = NULL;
  for (i = 0; i < 16; i++) {
    if (C[i] != (UINT8)(0xA5 ^ (i & 0x1Fu))) {
      *Step = 5;
      break;
    }
  }
  if (*Step != 0) {
    goto Done;
  }

  Pass = TRUE;

Done:
  lv_free (C);                             /* stdlib/lv_mem.h:82 */
  lv_free (B);
  lv_free (A);
  return Pass;
}

/* =======================================================================
   文本装配（全 ASCII；每行 ≤ 76 字符，800x600 下也不折行）

   分片追加而不是一次 25 参 AsciiSPrint：EDK2 BasePrintLib 对单次调用的替换项个数
   有上限，而本机没有 MdePkg 源码可核（仓库内既有 Print/LOG 调用最多 9 项）。
   与其赌它够大，不如每片 ≤ 4 参 —— 顺带让每行长度可控。游标长度一律用
   AsciiStrLen 回读，不依赖 AsciiSPrint 的返回值截断语义。
   ======================================================================= */

STATIC UINTN  mScrLen;                     /* mSt.Scratch 写游标（仅本 TU、非回调内用） */

#define MINI_LINE(...)                                          \
  do {                                                          \
    if (mScrLen + 1 < sizeof (mSt.Scratch)) {                   \
      AsciiSPrint (                                             \
        &mSt.Scratch[mScrLen],                                  \
        sizeof (mSt.Scratch) - mScrLen,                         \
        __VA_ARGS__                                             \
        );                                                      \
      mScrLen = AsciiStrLen (mSt.Scratch);                      \
    }                                                           \
  } while (FALSE)

/**
  标题行：一眼确认"这是 Mini、哪个架构、哪版 LVGL"。
**/
STATIC
VOID
MiniBuildTitle (
  VOID
  )
{
  mScrLen = 0;
  MINI_LINE (
    "EasyEFI GuiMini  LVGL %d.%d.%d  [%a]",
    LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR, LVGL_VERSION_PATCH, MiniArchName ()
    );
  lv_label_set_text (mSt.Title, mSt.Scratch);   /* 一次性：不参与变化检测 */
}

/**
  常显区：四地基各一行 + 输入后端两行 + 内存一行。
**/
STATIC
VOID
MiniBuildBody (
  VOID
  )
{
  CONST CHAR8  *CfName;

  CfName = (mSt.ColorFmt == LV_COLOR_FORMAT_XRGB8888) ? "XRGB8888==BLT"
           : (mSt.ColorFmt == LV_COLOR_FORMAT_ARGB8888) ? "ARGB8888"
           : "OTHER";

  mScrLen = 0;
  MINI_LINE ("[1] GOP     %ux%u fmt 0x%02x %a\n",
             mSt.Hor, mSt.Ver, (UINT32)mSt.ColorFmt, CfName);
  MINI_LINE ("      bltbuf=%a ready=%a\n",
             mSt.BufActive ? "yes" : "no", mSt.DispReady ? "yes" : "no");
  MINI_LINE ("[2] tick    now=%u since0=%u ms\n",
             mSt.TickLast, (mSt.TickLast - mSt.Tick0));
  MINI_LINE ("      lv_timer cbs=%u period=%u ms\n",
             mSt.TimerCbs, mSt.TimerPeriod);
  MINI_LINE ("[3] draw    painted=%u refr=%u full=%u\n",
             mSt.PaintedFrames, mSt.RefrRounds, mSt.FullRedraws);
  MINI_LINE ("[4] pump    LvglPortPoll x%u\n", mSt.Polls);
  MINI_LINE ("      keys arrive ONLY via pump\n");
  MINI_LINE ("[5] kbd     keys=%u last=0x%08x\n", mSt.Keys, mSt.LastKey);
  MINI_LINE ("      %a mods=0x%02x ex=%a\n",
             MiniKeyClass (mSt.LastKey), mSt.LastMods,
             mSt.ModsEverSeen ? "yes" : "no");
  MINI_LINE ("[6] mouse   avail=%a pos=%d,%d mv=%u\n",
             mSt.MouseAvail ? "yes" : "no",
             (INT32)mSt.MouseX, (INT32)mSt.MouseY, mSt.MouseMoves);
  MINI_LINE ("[7] mem     malloc/realloc/free=%a step=%u",
             mSt.MemProbeOk ? "OK" : "FAIL", mSt.MemProbeStep);

  MiniSetLabel (mSt.Body, mSt.BodyCache, sizeof (mSt.BodyCache), mSt.Scratch);
}

/**
  F1 详情区：固件、参数、PCD、堆、线束、键位歧义，以及"Mini 没证明什么"。
  最后一行是给人看的护栏：Mini 的 OK 只代表四条地基通了。
**/
STATIC
VOID
MiniBuildDetail (
  VOID
  )
{
  mScrLen = 0;
  MINI_LINE ("[8]  fw     vendor=%a\n",
             (mSt.VendorAscii[0] != 0) ? mSt.VendorAscii : "-");
  MINI_LINE ("      fw=0x%08x systbl=0x%08x\n", mSt.FwVersion, mSt.FwRevision);
  MINI_LINE ("[9]  args   selftest=%a frames=%u ms=%u\n",
             mSt.SelfTest ? "yes" : "no", mSt.WantFrames, mSt.WantMs);
  MINI_LINE ("[10] pcd    DbgErrLvl=0x%08x DEBUG=%a\n",
             mSt.DbgLevel, ((mSt.DbgLevel & 0x80000000u) != 0) ? "on" : "masked");
  MINI_LINE ("[11] heap   monitor=port stub (CER-2)\n");
  MINI_LINE ("      probe=%a step=%u\n",
             mSt.MemProbeOk ? "ok" : "FAIL", mSt.MemProbeStep);
  MINI_LINE ("[12] wire   kbd_group=%a pointer=%a\n",
             (mSt.Group != NULL) ? "attached" : "NULL",
             (mSt.Mouse != NULL) ? "attached" : "absent");
  MINI_LINE ("      input_init=%a\n", mSt.InputInitFailed ? "degraded" : "ok");
  MINI_LINE ("[13] keys   ctrl+letter via LVGL_KEY_CTRL\n");
  MINI_LINE ("[14] scope  4 foundations only\n"
             "      NOT CJK / GuiView / style");

  MiniSetLabel (mSt.Detail, mSt.DetCache, sizeof (mSt.DetCache), mSt.Scratch);
}

/**
  键位提示条：证明"只用键盘就能完成 Mini 的全部操作"这条承诺写在屏上。
**/
STATIC
VOID
MiniBuildHint (
  VOID
  )
{
  mScrLen = 0;
  MINI_LINE ("q/Q/Esc/Ctrl+Q quit  F1 detail %a  Enter redraw",
             mSt.DetailVisible ? "ON " : "off");
  MiniSetLabel (mSt.Hint, mSt.HintCache, sizeof (mSt.HintCache), mSt.Scratch);
}

/* =======================================================================
   结论输出
   ======================================================================= */

/**
  打一条 GUIMINI-ASSERT（PASS/FAIL 都打，脚本按 name 定位），并把**首个失败项名**
  记进 Reason，作为结论行 reason= 的取值。
  格式对齐 tests/expect 目录下既有 .txt 风格（BOOT-ASSERT/LOG-ASSERT 都是
  "标签 + 空格分隔的 k=v"，qemu-run.sh 逐行 grep -E 整行匹配）。
**/
STATIC
VOID
MiniAssert (
  IN OUT BOOLEAN      *All,
  IN OUT CONST CHAR8  **Reason,
  IN     CONST CHAR8  *Name,
  IN     BOOLEAN      Pass
  )
{
  Print (U16("GUIMINI-ASSERT name=%a ok=%d\n"), Name, Pass ? 1 : 0);
  LOG ("GUIMINI", "assert %a ok=%a", Name, Pass ? "yes" : "no");
  if (!Pass) {
    if (*All && (Reason != NULL)) {
      *Reason = Name;                      /* 只记第一条：它就是最小可修原因 */
    }
    *All = FALSE;
  }
}

/**
  判定行 —— QEMU 冒烟脚本抓的就是这一行：
      GUIMINI OK   arch=aa64 res=1024x768 frames=42 tickms=4003 polls=3901 timers=16 keys=0 mem=ok
      GUIMINI FAIL arch=... reason=tick_stalled
      GUIMINI SKIP arch=... reason=port_init        （无 GOP / 内存自检失败）
  三态是有意的：把"环境没图形"与"移植层坏了"分开，否则 X64 不带 --gui 的
  旧回归会把它记成 GUI 故障。
**/
STATIC
VOID
MiniPrintConclusion (
  BOOLEAN      Ok,
  CONST CHAR8  *Reason
  )
{
  UINT32  Dtm;

  Dtm = mSt.TickLast - mSt.Tick0;

  if (Ok) {
    Print (
      U16("GUIMINI OK arch=%a res=%ux%u frames=%u tickms=%u polls=%u timers=%u keys=%u mem=ok\n"),
      MiniArchName (), mSt.Hor, mSt.Ver, mSt.PaintedFrames, Dtm, mSt.Polls,
      mSt.TimerCbs, mSt.Keys
      );
    LOG ("GUIMINI", "OK res=%ux%u frames=%u refr=%u tickms=%u polls=%u timers=%u keys=%u",
         mSt.Hor, mSt.Ver, mSt.PaintedFrames, mSt.RefrRounds, Dtm, mSt.Polls,
         mSt.TimerCbs, mSt.Keys);
  } else {
    Print (
      U16("GUIMINI FAIL arch=%a res=%ux%u frames=%u tickms=%u polls=%u timers=%u keys=%u reason=%a\n"),
      MiniArchName (), mSt.Hor, mSt.Ver, mSt.PaintedFrames, Dtm, mSt.Polls,
      mSt.TimerCbs, mSt.Keys, (Reason != NULL) ? Reason : "unknown"
      );
    LOG ("GUIMINI", "FAIL reason=%a res=%ux%u frames=%u tickms=%u polls=%u timers=%u",
         (Reason != NULL) ? Reason : "unknown", mSt.Hor, mSt.Ver,
         mSt.PaintedFrames, Dtm, mSt.Polls, mSt.TimerCbs);
  }
}

/* =======================================================================
   命令行
   ======================================================================= */

/**
  按空白切 token，识别 --selftest / --frames=N / --ms=N。
  @return 是否要求自检
**/
STATIC
BOOLEAN
MiniParseArgText (
  IN CONST CHAR16  *Text
  )
{
  BOOLEAN  SelfTest;
  UINTN    i, j, Start, Len;
  CHAR16   Tok[40];

  SelfTest = FALSE;
  if ((Text == NULL) || (Text[0] == 0)) {
    return FALSE;
  }

  i = 0;
  while (Text[i] != 0) {
    while ((Text[i] == U16(" ")[0]) || (Text[i] == 0x09u) ||
           (Text[i] == 0x0Du) || (Text[i] == 0x0Au) || (Text[i] == 0x22u)) {
      i++;
    }
    Start = i;
    while ((Text[i] != 0) && (Text[i] != U16(" ")[0]) && (Text[i] != 0x09u)) {
      i++;
    }
    Len = i - Start;
    if (Len == 0) {
      continue;                            /* 只剩分隔符/串尾：外层条件会收工 */
    }
    if (Len >= sizeof (Tok) / sizeof (Tok[0])) {
      Len = (sizeof (Tok) / sizeof (Tok[0])) - 1;
    }
    CopyMem (Tok, &Text[Start], Len * sizeof (CHAR16));
    Tok[Len] = 0;

    if (MiniTokenIs (Tok, "--selftest") || MiniTokenIs (Tok, "-selftest") ||
        MiniTokenIs (Tok, "selftest"))
    {
      SelfTest = TRUE;
      continue;
    }

    /*
      --frames=N / --ms=N：需要"名=值"切分，故自己数到 '='（BaseLib 没有跨版本
      稳定又零风险的 token 拆分助手，这里 8 行自己写，宁土不险）。
      值再走 MiniParseDec，越界后面统一钳制。
    */
    j = 0;
    while ((Tok[j] != 0) && (Tok[j] != U16("=")[0])) {
      j++;
    }
    if (Tok[j] != U16("=")[0]) {
      continue;
    }
    Tok[j] = 0;
    if (MiniTokenIs (Tok, "--frames")) {
      mSt.WantFrames = MiniParseDec (&Tok[j + 1]);
      if (mSt.WantFrames < 1) {
        mSt.WantFrames = 1;
      }
      if (mSt.WantFrames > 600) {
        mSt.WantFrames = 600;
      }
    } else if (MiniTokenIs (Tok, "--ms")) {
      mSt.WantMs = MiniParseDec (&Tok[j + 1]);
      if (mSt.WantMs < 500) {
        mSt.WantMs = 500;
      }
      if (mSt.WantMs > 60000) {
        mSt.WantMs = 60000;
      }
    }
  }

  return SelfTest;
}

/**
  读命令行：优先 EFI_SHELL_PARAMETERS_PROTOCOL（Shell 提示符启动，Argv[0] 是
  镜像名），回退 EFI_LOADED_IMAGE_PROTOCOL::LoadOptions（ExecEfi/直接启动时
  LoadOptions 就是参数串）。与 Editor/EditorGlue.c:123-135 同一思路；差别是
  Mini 要扫多个 token，所以先把它们拼成一段文本再切。
**/
STATIC
VOID
MiniReadArgs (
  IN EFI_HANDLE  ImageHandle
  )
{
  EFI_STATUS                    S;
  EFI_SHELL_PARAMETERS_PROTOCOL *Sp;
  EFI_LOADED_IMAGE_PROTOCOL     *Li;
  UINTN                         i, Off, N;

  mSt.ArgText[0] = 0;

  Sp = NULL;
  S  = gBS->HandleProtocol (ImageHandle, &gEfiShellParametersProtocolGuid, (VOID **)&Sp);
  if (!EFI_ERROR (S) && (Sp != NULL) && (Sp->Argc >= 2) && (Sp->Argv != NULL)) {
    Off = 0;
    for (i = 1; (i < (UINTN)Sp->Argc) && (Off < MINI_ARG_CAP - 2); i++) {
      if (Sp->Argv[i] == NULL) {
        continue;
      }
      N = StrLen (Sp->Argv[i]);
      if (N > (MINI_ARG_CAP - 2 - Off)) {
        N = MINI_ARG_CAP - 2 - Off;
      }
      CopyMem (&mSt.ArgText[Off], Sp->Argv[i], N * sizeof (CHAR16));
      Off += N;
      mSt.ArgText[Off] = U16(" ")[0];
      Off++;
    }
    mSt.ArgText[Off] = 0;
  } else {
    Li = NULL;
    S  = gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Li);
    if (!EFI_ERROR (S) && (Li != NULL) && (Li->LoadOptions != NULL)) {
      N = StrLen ((CONST CHAR16 *)Li->LoadOptions);
      if (N > (MINI_ARG_CAP - 1)) {
        N = MINI_ARG_CAP - 1;
      }
      CopyMem (mSt.ArgText, Li->LoadOptions, N * sizeof (CHAR16));
      mSt.ArgText[N] = 0;
    }
  }

  mSt.ArgSelftest = MiniParseArgText (mSt.ArgText) ? 1u : 0u;
  mSt.SelfTest    = (mSt.ArgSelftest != 0);
}

/* =======================================================================
   对象树
   ======================================================================= */

/**
  建对象树。返回 FALSE = 关键对象建不出来（LVGL 堆耗尽 → 与 lv_mem_test
  失败同性质，干净退出）。
  绝对定位、不开 flex：与 GuiDemo 同一纪律，截图脚本才量得到坐标。
**/
STATIC
BOOLEAN
MiniBuildUi (
  VOID
  )
{
  lv_obj_t  *Scr;
  lv_obj_t  *BtnLabel;
  INT32     W;
  INT32     H;
  INT32     BodyY;
  INT32     BodyH;
  INT32     HintY;
  INT32     DetY;
  INT32     DetH;

  Scr = lv_screen_active ();               /* display/lv_display.h:394 */
  if (Scr == NULL) {
    return FALSE;
  }

  W = (INT32)mSt.LayW;
  H = (INT32)mSt.LayH;

  /*
    焦点承接对象：一块透明全屏 lv_obj，唯一的用途是"成为 group 里那个
    被 LVGL 派发 LV_EVENT_KEY 的对象"。lv_obj 默认可滚动不可点击
    （core/lv_obj.c:501 只 |= LV_OBJ_FLAG_SCROLLABLE），所以它既不抢
    鼠标命中，也不会自己画一个面板底。
  */
  mSt.Focus = lv_obj_create (Scr);
  if (mSt.Focus == NULL) {
    return FALSE;
  }
  lv_obj_remove_style_all (mSt.Focus);              /* core/lv_obj_style.h:94 */
  lv_obj_set_pos (mSt.Focus, 0, 0);
  lv_obj_set_size (mSt.Focus, W, H);
  lv_obj_remove_flag (mSt.Focus, LV_OBJ_FLAG_SCROLLABLE);  /* core/lv_obj.h:247 */
  lv_obj_add_event_cb (mSt.Focus, MiniKeyEvent, LV_EVENT_KEY, NULL);

  mSt.Group = (lv_group_t *)LvglInputGetKbdGroup (); /* 契约：void* 化的 lv_group_t* */
  if (mSt.Group != NULL) {
    lv_group_add_obj (mSt.Group, mSt.Focus);         /* core/lv_group.h:85 */
    lv_group_focus_obj (mSt.Focus);                  /* core/lv_group.h:110 */
  }

  mSt.Title  = lv_label_create (Scr);
  mSt.Body   = lv_label_create (Scr);
  mSt.Detail = lv_label_create (Scr);
  mSt.Hint   = lv_label_create (Scr);
  if ((mSt.Title == NULL) || (mSt.Body == NULL) ||
      (mSt.Detail == NULL) || (mSt.Hint == NULL))
  {
    return FALSE;
  }

  lv_obj_set_style_text_font (mSt.Title, &lv_font_montserrat_24, 0);
  lv_obj_set_style_text_color (mSt.Title, lv_color_hex (0xF2F5F8), 0);
  lv_label_set_long_mode (mSt.Title, LV_LABEL_LONG_CLIP);   /* widgets/label/lv_label.h */
  lv_obj_set_pos (mSt.Title, MINI_PAD, MINI_PAD);
  lv_obj_set_size (mSt.Title, W - 2 * MINI_PAD - MINI_BTN_W, MINI_TITLE_H);

  /*
    布局全部由 LayW/LayH 推导，且**绝不让详情区压到提示条**：屏幕太矮时让
    label 自己裁掉超出的一行（CLIP），而不是重叠 —— Mini 的判据在屏幕之外
    （串口结论行 + P3 日志），画面只是给人看的证据，排版坏不该影响结论。
  */
  BodyY  = MINI_PAD + MINI_TITLE_H;
  BodyH  = MINI_BODY_LINES * MINI_LINE_H;
  HintY  = H - MINI_HINT_H - MINI_PAD;
  if (BodyY + BodyH + 4 > HintY) {
    BodyH = (HintY - BodyY - 4) / 2;                 /* 极矮屏：两区平分剩余高度 */
    if (BodyH < MINI_LINE_H) {
      BodyH = MINI_LINE_H;
    }
  }
  DetY = BodyY + BodyH + 4;
  DetH = HintY - DetY - 2;
  if (DetH > MINI_DET_LINES * MINI_DET_LINE_H) {
    DetH = MINI_DET_LINES * MINI_DET_LINE_H;        /* 不给用不到的空高度 */
  }
  if (DetH < 0) {
    DetH = 0;
  }

  lv_obj_set_style_text_font (mSt.Body, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color (mSt.Body, lv_color_hex (0xE6EAF0), 0);
  lv_obj_set_style_text_line_space (mSt.Body, 6, 0);
  lv_label_set_long_mode (mSt.Body, LV_LABEL_LONG_CLIP);
  lv_obj_set_pos (mSt.Body, MINI_PAD, BodyY);
  lv_obj_set_size (mSt.Body, W - 2 * MINI_PAD, BodyH);

  lv_obj_set_style_text_font (mSt.Detail, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color (mSt.Detail, lv_color_hex (0x9AA5B1), 0);
  lv_obj_set_style_text_line_space (mSt.Detail, 4, 0);
  lv_label_set_long_mode (mSt.Detail, LV_LABEL_LONG_CLIP);
  lv_obj_set_pos (mSt.Detail, MINI_PAD, DetY);
  lv_obj_set_size (mSt.Detail, W - 2 * MINI_PAD, DetH);
  lv_obj_add_flag (mSt.Detail, LV_OBJ_FLAG_HIDDEN);  /* F1 打开 */

  lv_obj_set_style_text_font (mSt.Hint, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color (mSt.Hint, lv_color_hex (0x7FB3D5), 0);
  lv_label_set_long_mode (mSt.Hint, LV_LABEL_LONG_CLIP);
  lv_obj_set_pos (mSt.Hint, MINI_PAD, HintY);
  lv_obj_set_size (mSt.Hint, W - 2 * MINI_PAD, MINI_HINT_H);

  /* 鼠标 bonus 路径（键盘已能完成全部操作） */
  mSt.QuitBtn = lv_button_create (Scr);              /* widgets/button/lv_button.h:36 */
  if (mSt.QuitBtn != NULL) {
    lv_obj_set_style_bg_color (mSt.QuitBtn, lv_color_hex (0x2D5FD3), 0);
    lv_obj_set_pos (mSt.QuitBtn, W - MINI_BTN_W - MINI_PAD, MINI_PAD);
    lv_obj_set_size (mSt.QuitBtn, MINI_BTN_W, MINI_BTN_H);
    lv_obj_add_event_cb (mSt.QuitBtn, MiniQuitBtnEvent, LV_EVENT_CLICKED, NULL);
    BtnLabel = lv_label_create (mSt.QuitBtn);
    if (BtnLabel != NULL) {
      lv_label_set_text (BtnLabel, "QUIT");
      lv_obj_center (BtnLabel);                      /* core/lv_obj_pos.h:198 */
    }
  }

  mSt.Disp = lv_display_get_default ();              /* display/lv_display.h:112 */
  if (mSt.Disp != NULL) {
    lv_display_add_event_cb (mSt.Disp, MiniDispEvent, LV_EVENT_ALL, NULL);
    mSt.BufActive = (lv_display_get_buf_active (mSt.Disp) != NULL);  /* :527 */
    mSt.ColorFmt  = lv_display_get_color_format (mSt.Disp);          /* :294 */
  }

  mSt.Mouse      = (lv_indev_t *)LvglMouseGetIndev ();
  mSt.MouseAvail = LvglMouseAvailable ();

  mSt.TimerPeriod = MINI_TIMER_MS;
  mSt.Timer = lv_timer_create (MiniTimerCb, MINI_TIMER_MS, NULL);  /* misc/lv_timer.h:95 */

  MiniBuildTitle ();
  MiniBuildBody ();
  MiniBuildDetail ();
  MiniBuildHint ();

  return TRUE;
}

/* =======================================================================
   自检判定
   ======================================================================= */

/**
  逐条打 GUIMINI-ASSERT 并汇总，首个失败项名即结论行的 reason。
  键/指针**不进门槛**：headless 冒烟可能根本没人碰外设，把外设算成失败会把
  "移植层 OK"误判成"移植层坏了"；它们只进 GUIMINI-INFO。
**/
STATIC
BOOLEAN
MiniSelfTestVerdict (
  IN OUT CONST CHAR8  **Reason
  )
{
  UINT32  Dtm;
  BOOLEAN Ok;

  Dtm = mSt.TickLast - mSt.Tick0;
  Ok  = TRUE;

  MiniAssert (&Ok, Reason, "gop_res",       (mSt.Hor != 0) && (mSt.Ver != 0));
  MiniAssert (&Ok, Reason, "display_ready", mSt.DispReady);
  MiniAssert (&Ok, Reason, "tick",          (Dtm >= MINI_ST_MIN_TICK_MS));
  MiniAssert (&Ok, Reason, "timer",         (mSt.TimerCbs > 0));
  MiniAssert (&Ok, Reason, "pump",          (mSt.Polls >= MINI_ST_MIN_POLLS));
  MiniAssert (&Ok, Reason, "frames",        (mSt.PaintedFrames > 0));
  MiniAssert (&Ok, Reason, "mem",           mSt.MemProbeOk);

  Print (U16("GUIMINI-INFO arch=%a keys=%u mouse=%a moves=%u refr=%u polls=%u exit=%a\n"),
         MiniArchName (), mSt.Keys, mSt.MouseAvail ? "yes" : "no",
         mSt.MouseMoves, mSt.RefrRounds, mSt.Polls,
         (mSt.QuitWhy == MINI_EXIT_FUSE) ? "fuse" : "budget");

  return Ok;
}

/* =======================================================================
   入口
   ======================================================================= */

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS   S;
  UINT32       LastTextMs;
  BOOLEAN      Ok;
  CONST CHAR8  *Reason;

  gBS->SetWatchdogTimer (0, 0, 0, NULL);

  ZeroMem (&mSt, sizeof (mSt));
  mSt.WantFrames = MINI_ST_FRAMES_DEFAULT;
  mSt.WantMs     = MINI_ST_MS_DEFAULT;

  MiniReadArgs (ImageHandle);
  if (SystemTable->FirmwareVendor != NULL) {
    MiniU16ToAscii (SystemTable->FirmwareVendor, mSt.VendorAscii,
                    sizeof (mSt.VendorAscii));
  }
  mSt.FwVersion  = SystemTable->FirmwareRevision;
  mSt.FwRevision = SystemTable->Hdr.Revision;
  mSt.DbgLevel   = PcdGet32 (PcdDebugPrintErrorLevel);   /* [Pcd] CONSUMES */

  Print (U16("[GuiMini] LVGL port foundation probe arch=%a selftest=%a\n"),
         MiniArchName (), mSt.SelfTest ? "yes" : "no");

  /*
    P3 日志：LogInit(NULL, 0) 走契约允许的"全盘扫 .easyefi"路径，因此 Mini
    **不需要** DevicePathLib / 读 LoadedImage::FilePath（少两个依赖，见 INF 注释）。
    失败静默（Contract/LogOps.h:9），所以后面所有 LOG() 在非日志卷上也无害。
  */
  (VOID)LogInit (NULL, 0);
  LOG ("GUIMINI", "start arch=%a selftest=%a want_frames=%u want_ms=%u",
       MiniArchName (), mSt.SelfTest ? "yes" : "no", mSt.WantFrames, mSt.WantMs);

  /* ---- 地基 1+2+3 的装配（严格按契约时序） ---- */
  S = LvglPortInit ();
  if (EFI_ERROR (S)) {
    /*
      干净降级：端口层在失败路径上自己回滚并把 ConOut 复原成文本模式
      （Contract/LvglPort.h 的失败回滚 + Deinit 复位语义），所以这一行一定看得见。
        EFI_UNSUPPORTED = 无 GOP / PixelBitMask 像素格式 / 零分辨率
        EFI_DEVICE_ERROR = lv_mem_test 失败（分配器不可信）
      两种都不是 Mini 的 bug，也不许升级成 ASSERT 或死循环：工具箱别的模块还得跑。
      SKIP（而非 FAIL）让冒烟脚本能把"这台机器没有可用 GOP"与"移植层坏了"分开。
    */
    Print (U16("GUIMINI SKIP arch=%a reason=port_init rc=%r\n"), MiniArchName (), S);
    Print (U16("[GuiMini] no usable GOP/pixel format - staying in text mode\n"));
    LOG ("GUIMINI", "SKIP LvglPortInit rc=%r (text mode; env, not this app)", S);
    LogShutdown ();
    return EFI_SUCCESS;                    /* 让 Launcher 继续跑，别把工具箱变砖 */
  }

  S = LvglInputInit ();
  if (EFI_ERROR (S)) {
    /* 契约：外设缺失时仍返回 SUCCESS，所以走到这里说明是装配故障而非"没键盘"。
       非致命：tick/gop/timer/内存三块仍可验证，键盘那一路在界面上标 degraded。 */
    mSt.InputInitFailed = TRUE;
    Print (U16("[GuiMini] LvglInputInit rc=%r (keyboard/pointer unavailable)\n"), S);
    LOG ("GUIMINI", "LvglInputInit rc=%r degraded", S);
  }

  LvglPortGetResolution (&mSt.Hor, &mSt.Ver);           /* Contract/LvglPort.h:91 */
  mSt.DispReady = LvglPortDisplayReady ();              /* Contract/LvglPort.h:110 */
  mSt.LayW = (mSt.Hor != 0) ? mSt.Hor : 1024;           /* 布局兜底，断言仍看原值 */
  mSt.LayH = (mSt.Ver != 0) ? mSt.Ver : 768;

  mSt.Tick0    = LvglTickGetMs ();                      /* Contract/LvglPort.h:100 */
  mSt.TickLast = mSt.Tick0;

  mSt.MemProbeOk = MiniMemProbe (&mSt.MemProbeStep);
  if (!mSt.MemProbeOk) {
    Print (U16("[GuiMini] lv_mem probe FAILED at step %u\n"), mSt.MemProbeStep);
  }

  if (!MiniBuildUi ()) {
    LOG ("GUIMINI", "ui build failed (lv_malloc exhausted)");
    LvglInputDeinit ();
    LvglPortDeinit ();      /* 先回文本模式：结论行一定要能进串口（见尾部同一注释） */
    Print (U16("GUIMINI FAIL arch=%a reason=ui_build\n"), MiniArchName ());
    LogShutdown ();
    return EFI_ABORTED;
  }

  /* 首帧立刻铺脏，别让"前 33ms 黑屏"被误读成没起来 */
  lv_obj_invalidate (lv_screen_active ());              /* core/lv_obj_pos.h:383 */

  LastTextMs = 0;
  Ok         = TRUE;
  Reason     = "ok";

  LOG ("GUIMINI", "enter loop res=%ux%u ready=%a pump_polls_start",
       mSt.Hor, mSt.Ver, mSt.DispReady ? "yes" : "no");

  /* ---- 主循环。LvglPortPoll 只能在 TPL_APPLICATION 调（契约硬约束） ---- */
  while (!mSt.Quit) {
    LvglPortPoll ();                                    /* 泵 + lv_timer_handler() */
    mSt.Polls++;
    mSt.TickLast = LvglTickGetMs ();

    if (mSt.ForceFullRedraw) {
      /*
        Enter：整屏置脏 + 立刻强制一轮刷新。lv_refr_now(NULL) 会遍历所有
        display 直接跑 lv_display_refr_timer（src/core/lv_refr.c:83-98）；
        这里是在主循环里调用（不在任何 LVGL 回调栈内），无重入风险。
        返回后 PaintedFrames 必然 +N —— 这是 flush→GOP Blt 的同步证据。
      */
      lv_obj_invalidate (lv_screen_active ());
      lv_refr_now (NULL);                               /* core/lv_refr.h:51 */
      mSt.ForceFullRedraw = FALSE;
      mSt.FullRedraws++;
      mSt.TickLast = LvglTickGetMs ();
    }

    /* 文本按 MINI_TEXT_MS 节流；F1 可见性同一节拍切换 */
    if ((mSt.TickLast - LastTextMs) >= MINI_TEXT_MS) {
      LastTextMs = mSt.TickLast;
      MiniBuildBody ();
      if (mSt.DetailVisible) {
        lv_obj_remove_flag (mSt.Detail, LV_OBJ_FLAG_HIDDEN);
        MiniBuildDetail ();
      } else {
        lv_obj_add_flag (mSt.Detail, LV_OBJ_FLAG_HIDDEN);
      }
      MiniBuildHint ();
    }

    if (mSt.SelfTest) {
      if (mSt.PaintedFrames >= mSt.WantFrames) {
        mSt.Quit    = TRUE;
        mSt.QuitWhy = MINI_EXIT_SELFTEST;
      } else if ((mSt.TickLast - mSt.Tick0) >= mSt.WantMs) {
        mSt.Quit    = TRUE;
        mSt.QuitWhy = MINI_EXIT_SELFTEST;
      } else if (mSt.Polls >= MINI_FUSE_POLLS) {
        mSt.Quit    = TRUE;
        mSt.QuitWhy = MINI_EXIT_FUSE;
      }
    } else if (mSt.Polls >= MINI_FUSE_POLLS) {
      /* 交互模式也要有保险丝：宁可退出，绝不把固件钉死在 GUI 里 */
      mSt.Quit    = TRUE;
      mSt.QuitWhy = MINI_EXIT_FUSE;
    }
  }

  /* ---- 反序拆解：indev 必须先于 port（两份契约头都写了这条前置条件） ---- */
  mSt.Timer   = NULL;
  mSt.Title   = NULL;
  mSt.Body    = NULL;
  mSt.Detail  = NULL;
  mSt.Hint    = NULL;
  mSt.Focus   = NULL;
  mSt.QuitBtn = NULL;
  mSt.Group   = NULL;
  mSt.Mouse   = NULL;
  mSt.Disp    = NULL;      /* 对象/定时器由 lv_deinit 统一回收，不手工 delete */

  LvglInputDeinit ();
  LvglPortDeinit ();       /* 之后 ConOut 回到文本模式（并已清屏） */

  /*
    ---- 结论一律打在文本模式恢复之后 ----
    LvglPortInit 把控制台切到 GOP 图形模式后，Print() 是否还镜像到串口取决于
    固件 ConOut 里串口设备的排序（不可靠，且不在本模块控制范围）。Mini 的**机器
    判据就是串口行**，所以 GUIMINI-ASSERT / GUIMINI OK|FAIL 全部等 Deinit 之后
    再发；屏幕上的实时证据在运行期已经画出来了，两者不冲突。
    LOG() 走 P3 文件（与 ConOut 无关），放在 LogShutdown 之前仍然有效。
  */
  if (mSt.SelfTest) {
    Ok = MiniSelfTestVerdict (&Reason);
    if (!Ok && (mSt.QuitWhy == MINI_EXIT_FUSE)) {
      Reason = "poll_fuse";                /* 撞保险丝优先于单条断言名 */
    }
    MiniPrintConclusion (Ok, Reason);
  } else {
    Print (
      U16("GUIMINI RUN arch=%a res=%ux%u frames=%u tickms=%u polls=%u timers=%u keys=%u quit=%u\n"),
      MiniArchName (), mSt.Hor, mSt.Ver, mSt.PaintedFrames,
      (mSt.TickLast - mSt.Tick0), mSt.Polls, mSt.TimerCbs, mSt.Keys, mSt.QuitWhy
      );
    LOG ("GUIMINI", "interactive exit why=%u", mSt.QuitWhy);
  }

  LogShutdown ();

  Print (U16("[GuiMini] deinit clean (selftest=%a ok=%a)\n"),
         mSt.SelfTest ? "yes" : "no", (mSt.SelfTest && Ok) ? "yes" : "n/a");

  return (mSt.SelfTest && !Ok) ? EFI_ABORTED : EFI_SUCCESS;
}

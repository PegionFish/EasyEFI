/** @file
  键盘输入驱动（LvglInputLib · S22/S3）：SimpleTextInEx（首选）/
  SimpleTextIn（兜底）→ LVGL LV_INDEV_TYPE_KEYPAD indev + lv_group 焦点组。

  协议选择
  --------
  优先 EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL：KeyShiftState 是 UEFI 里读
  Ctrl/Shift 的唯一途径（LvglKbdGetModifiers 的位图源）。定位顺序：
  gST->ConsoleInHandle 上的实例（ConSplitter 把 Ex 装在同一句柄）→
  LocateProtocol 全盘找。都拿不到才退回 gST->ConIn 的
  EFI_SIMPLE_TEXT_INPUT_PROTOCOL：按键可用但组合键不可用，初始化时
  LOG 一次告警（read 热路径禁止再提）。

  事件模型与 TuiInputLib 实机经验的对应（S21 取证，务必读懂再改）
  --------------------------------------------------------------
  1) OVMF USB 键盘路径 WaitForKey 事件可能永不 signal（实机固件同病），
     TuiWaitKey 因此做了 WaitForKey + 100ms 定时器双事件等待 + 前置
     PollKey。本库**结构性地绕开了这个坑**：read 回调由 LVGL indev 读
     定时器（lv_timer_handler，LvglPortPoll 内周期驱动）以纯轮询方式
     调用，从不 WaitForEvent(WaitForKey)。固件按键能进队列的前提由
     LvglPortPoll 的 1ms 事件泵保证（WaitForEvent 在 TPL 降级沿派发
     TPL_NOTIFY 通知，UsbBusDxe/ConSplitter 靠它填队列）——事件泵是
     承重墙，本库是它的下游，绝不可在 read 回调里再阻塞等事件。
  2) "前置 PollKey"的经验落成 drain 语义：一次回调至多产出一个事件，
     用 continue_reading=TRUE 让 LVGL 在同周期内反复回调，直到队列
     读出 NOT_READY —— 快速连打时按键按序全部派发，不挤掉积压键。
  3) ESC 兼容坑（TuiInput 同结论）：部分 USB/串口固件的 ESC 不带
     SCAN_ESC 而以 UnicodeChar=0x1B 到达，映射表对两种形态统一产出
     LV_KEY_ESC（值即 0x1B，LVGL 侧行为一致），应用无需特判。
  4) PRESSED→RELEASED 合成：ReadKeyStroke(Ex) 只上报按下；LVGL keypad
     indev 只在上升沿（PRESSED after RELEASED）派发按键，两次连续
     PRESSED 中间没有 RELEASED 会被当作同一次长按重复 —— 快打必丢键。
     本驱动每产出一个 PRESSED 就挂起一个同键值 RELEASED，下一次回调
     先补发（见 mAwaitRelease 状态机）。ENTER 的 CLICKED、ESC 的
     CANCEL 事件都发生在 RELEASED 沿，必须成对。
     （LVGL 自己在 RELEASED 沿也会用 prev_key 兜回键值
     lv_indev.c:845-847，mPendingKey 是双保险，不是唯一依赖。）
  5) 修饰键的**硬事实**：MdePkg 的 `EFI_KEY_STATE` 只有
     {UINT32 KeyShiftState; UINT8 KeyToggleState;} 两个字段，
     **没有 bKeyRelease**——UEFI 不上报"抬起"。故：
       - Ctrl/Shift/Alt 的状态只能在**下一次按下**时随 KeyShiftState 刷新；
         纯修饰键跳变是否会进队列，取决于固件实现（EDK2 的 USB/串口键盘
         路径通常会带一条 ScanCode=0/UnicodeChar=0 的记录，MapUefiKey 的
         case 0x00 就是为它准备的——它更新位图但不产键）。
       - 若固件**不**上报纯修饰键跳变，则"按下 Ctrl、松开 Ctrl、再按 Q"
         会让位图停在 CTRL：裸 q 被读成 Ctrl+Q。GUI_KA_QUIT 正是 Ctrl+Q，
         后果是误退出。这是**无法在本层根治**的固件依赖型退化，
         缓解手段见 README"已知限制与影响清单"第 1 条（首选 F 键承载命令）。
  6) 排空配额（KBD_DRAIN_BUDGET）：LVGL 的读循环是
     `do { read_cb } while (continue_reading)`（lv_indev.c:228-262），
     **没有迭代上限**。固件队列被刷爆（键盘连打、串口回显风暴、驱动 bug
     恒返回 EFI_SUCCESS）时，无上限 drain 会把 lv_timer_handler 整个冻住
     = 画面僵死 + 键鼠全灭。故每个读周期最多消费 KBD_DRAIN_BUDGET 次，
     超配额以 continue_reading=FALSE 收尾，欠账与剩余键留到下个周期
     （indev 读定时器周期 = LV_DEF_REFR_PERIOD，默认 33ms，人眼无感）。

  type-to-jump（打字直达）不归本库
  --------------------------------
  输入层只负责交出**原始键流 + 修饰键位**：可打印键按 UnicodeChar 原值透传
  （'0'..'9'、字母大小写按固件给的原样），前缀匹配、多位累积、同前缀轮转、
  1200ms 静默超时全部是 GuiCoreLib 的 `GuiViewTypeAhead*` 职责（时间戳由
  调用方用 `LvglTickGetMs()` 喂入，保持纯函数可单测）。本库为此需要的
  通道已经齐备：每次 LV_EVENT_KEY 给一键 + `LvglKbdGetModifiers()` 给当时
  的修饰键位 + 全局毫秒节拍。**唯一结构性缺口**是"被 LVGL 吃掉的键"
  （Tab/Shift+Tab）到不了上层——本库补了一条只读旁路 `LvglInputSetKeyTap`
  （见下）；另有"键盘在不在/修饰键可不可信/鼠标真不真"三个查询
  （LvglKeyboardAvailable / LvglKeyboardModifiersAvailable / LvglMouseAlive）。
  这四处原型本轮已收编进 Contract/LvglInput.h，消费方不再需要自行 extern。

  Ctrl+字母的编码约定（改映射前必读，落点在 MapUefiKey）：旧路径没有修饰键
  通道，固件把 Ctrl+字母报成控制码 0x01..0x1A，而这些值与 lv_key_t 的
  UP/DOWN/RIGHT/LEFT/HOME/END/PREV 逐字相撞（17..20、2/3/11）。原样透传的代价
  不是"组合键没反应"，而是"组合键执行了另一个动作"——Ctrl+Q 变上移，而 Ctrl+Q
  正是契约里 GUI_KA_QUIT 的绑定键。故本库把控制码折算成 LVGL_KEY_CTRL 私有码位，
  glue 再还原成"小写字母 + GUI_MOD_CTRL"。

  键盘第一等的边界（本库只管"把键送达"，不管"键是什么意思"）
  ----------------------------------------------------------
  本驱动是**语义中性**的键流搬运工：EFI_INPUT_KEY → LVGL 键值 → 焦点对象
  的 LV_EVENT_KEY。"某个键等于什么动作"由 `Contract/GuiView.h` 的
  GUI_KEY_BINDING 表 + `GuiViewKeyLookup()` 产出 GUI_KEY_ACTION，属
  GuiCoreLib/应用职责。据此划线：
    - 归本库：LV_KEY_NEXT/PREV（Tab/Shift+Tab）——这是**设备级焦点移动**，
      LVGL indev_keypad_proc 原生消费（lv_indev.c:764-777，吃掉后**不再**
      以 LV_EVENT_KEY 下发）。上层要感知 Tab 有两条路：观察
      LV_EVENT_FOCUSED（GuiDemo 即此法），或注册 `LvglInputSetKeyTap`
      只读旁路（本库已实现，契约已声明 LvglInputSetKeyTap）。
    - 归上层：↑↓←→ / PgUp/PgDn / Home/End / Enter / Esc / 字母数字——
      同一个 ↑ 在列表页是 MOVE_UP、在编辑页是光标上移、在滚动容器里是
      翻页，本库无权替页面决定。故**不再**无条件把方向键折算成
      lv_group_focus_next/prev（那会让无鼠标场景下 GUI_KA_MOVE_UP/DOWN
      永远收不到键——键盘第一等的主场景反而被堵死）。该折算保留为
      **显式 opt-in**：`LvglInputSetArrowFocusNav (TRUE)`（默认关）。

  静默丢键的三个 LVGL 前置条件（都在 indev_keypad_proc 里，实机排障必看）
  ----------------------------------------------------------------------
  1) `i->group == NULL` → 直接 return：所以 KbdInit 必须 lv_indev_set_group；
  2) `lv_group_get_focused(g) == NULL` → 直接 return，且 **keypad.last_state
     不更新**：group 里没有对象被聚焦时**所有键全部蒸发**，连 Esc 都退不出去。
     本驱动对这一情形做兜底投递（见 KbdDeliverOrphan），保证"最小可运行
     窗口"在没有焦点对象时键盘仍然活着；
  3) 焦点对象带 LV_STATE_DISABLED → `is_enabled == FALSE`，PRESSED/RELEASED
     两支全部跳过：灰显焦点 = 键盘死锁，属应用侧不变式（要么移出 group，
     要么别 disable 还留着焦点）。本库不猜、不补偿，只在 README 记档。

  无鼠标降级导航（契约头声明，实现已改为 opt-in）
  ----------------------------------------------
  开启 mArrowFocusNav 后：方向键在"聚焦对象存在且不可编辑"的前提下被本驱动
  直接折算成 lv_group_focus_prev/next（不进 LVGL 派发）；聚焦对象可编辑
  （lv_obj_is_editable，如 textarea）时方向键原样透传，文本光标移动不受损。
  未开启时（默认）方向键一律透传。Tab/Shift+Tab（LV_KEY_NEXT/PREV）、
  Enter（LV_EVENT_CLICKED）、Esc（LV_EVENT_CANCEL）由 indev_keypad_proc
  原生处理，本库不重复实现。

  滚轮不存在（定论事实，勿再找）
  ------------------------------
  `lv_indev_data_t` 只有 point/key/btn_id/enc_diff/state/continue_reading，
  **没有 wheel 字段**；UEFI 侧也没有滚轮协议（AbsolutePointer/SimplePointer
  的 ActiveButtons 只有左/右/中）。因此整屏滚动只有三条路：键盘
  PgUp/PgDn（本库映射为 LVGL_KEY_PAGE_UP/DOWN）、LVGL 滚动条对象、
  指针拖拽手势。任何"滚动鼠标滚轮"的设计都是空中楼阁。
**/

#include <Library/LvglLib.h>

#include "Contract/LvglInput.h"
#include "Contract/LogOps.h"

#include <Uefi.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextInEx.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>   // KbdCountHandles 的 LocateHandleBuffer 缓冲
#include <Library/DebugLib.h>

STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *mTextEx;   ///< 首选：带修饰键
STATIC EFI_SIMPLE_TEXT_INPUT_PROTOCOL     *mText;     ///< 兜底：无修饰键
STATIC lv_indev_t                         *mIndev;    ///< KEYPAD indev
STATIC lv_group_t                         *mGroup;    ///< 键盘焦点组
STATIC UINT32                             mModifiers; ///< LVGL_KBD_MOD_* 位图
STATIC BOOLEAN                            mAwaitRelease; ///< 已派发 PRESSED，欠一个 RELEASED
STATIC uint32_t                           mPendingKey;   ///< 待补 RELEASED 的键值
STATIC BOOLEAN                            mKbdReady;     ///< indev+group 已就绪
STATIC BOOLEAN                            mHasEx;        ///< 走的是 SimpleTextInEx
STATIC UINTN                              mDrainLeft;    ///< 本读周期剩余取键配额
//
// 应用级策略开关，**刻意不随 KbdInit/KbdDeinit 复位**：它是"本页想让
// 方向键当移焦键"的意愿，与设备生命周期无关，复位会让"先设策略后 Init"
// 的调用顺序静默失效。默认 FALSE（语义中性，见文件头边界划线）。
//
STATIC BOOLEAN                            mArrowFocusNav;

/**
  按键观察器（契约：Contract/LvglInput.h 的 LVGL_KEY_TAP + LvglInputSetKeyTap）。

  存在理由：`indev_keypad_proc` 会**吃掉** LV_KEY_NEXT/PREV（Tab/Shift+Tab，
  lv_indev.c:765-777）——设备级移焦之后不再下发 LV_EVENT_KEY。于是上层
  GuiView 键位表里的 `GUI_KA_FOCUS_NEXT/PREV`（页面级焦点区切换）在 LVGL
  路径上永远命不中，MapKeyIn 里那两条 `case LV_KEY_NEXT/PREV` 实为死代码。
  本库不能改动 LVGL（third_party 零补丁），也不该为了一个键放弃 group 导航，
  故给上层一条**只读旁路**：每个即将派发 PRESSED 的键，先同步回调观察器。

  约束（写死在这里，违约的后果是 LVGL 内部状态被踩）：
    - 在 lv_timer_handler 栈内被调用，**只许记账/置脏**：不得增删控件、
      不得 lv_obj_invalidate 之外的场景重入 LVGL、不得阻塞（无 LOG 纪律
      同样适用——逐键调用）；
    - 只对 PRESSED 触发一次（RELEASED 补账周期不触发），与 LV_EVENT_KEY
      的可见性互补而非重复；
    - 传参是本库折算后的 LVGL 键值 + 当时的修饰键位（与
      `LvglKbdGetModifiers()` 同值，省得回调里再取一次全局）。
**/
STATIC LVGL_KEY_TAP                         mKeyTap;

/**
  单个 indev 读周期内允许消费的键数上限。见文件头第 6 条：LVGL 的
  drain 循环无迭代上限，这里给本驱动自带一个。取 16 的依据：一次读周期
  约 33ms，人手连打上限约 10 键/秒，16 已是"整队列一次清完"的量级，
  同时把最坏回调次数钉死，异常固件下画面不会僵住。
**/
#define KBD_DRAIN_BUDGET  16

/**
  把 KeyShiftState 翻译成 LVGL_KBD_MOD_* 位图。
  EFI_SHIFT_STATE_VALID 未置位表示驱动给不出修饰键（规范语义），
  此时保持上次的值不猜。
**/
STATIC
UINT32
TranslateShiftState (
  IN  UINT32  UefiShiftState
  )
{
  UINT32  Mods;

  Mods = 0;
  if ((UefiShiftState & (EFI_LEFT_CONTROL_PRESSED | EFI_RIGHT_CONTROL_PRESSED)) != 0) {
    Mods |= LVGL_KBD_MOD_CTRL;
  }

  if ((UefiShiftState & (EFI_LEFT_SHIFT_PRESSED | EFI_RIGHT_SHIFT_PRESSED)) != 0) {
    Mods |= LVGL_KBD_MOD_SHIFT;
  }

  if ((UefiShiftState & (EFI_LEFT_ALT_PRESSED | EFI_RIGHT_ALT_PRESSED)) != 0) {
    Mods |= LVGL_KBD_MOD_ALT;
  }

  if ((UefiShiftState & (EFI_LEFT_LOGO_PRESSED | EFI_RIGHT_LOGO_PRESSED)) != 0) {
    Mods |= LVGL_KBD_MOD_LOGO;
  }

  return Mods;
}

/**
  EFI_INPUT_KEY → LVGL 键值。返回 0 表示该键丢弃（纯修饰键按下/抬起、
  未映射扫描码）。HaveShift 仅 Ex 路径可信（兜底路径恒 FALSE，Shift+Tab
  退化为 Tab 下一焦点 —— 兜底本来就没有修饰键信息）。

  键位覆盖度（对照 Contract/GuiView.h 三张键位表实际用到的键）：
    Enter(0x0D) Esc(双路) Backspace Tab/Shift+Tab 方向四键 Home End
    PgUp PgDn Delete Insert F1..F10 + 全部可打印字符 —— 均已覆盖，
    上层 GUI_KEY_ACTION 无一是"只能靠鼠标"的入口。
  两条**结构性**退化（非本库可实现缺失，实机取证时不要误判为 bug）：
    - F11/F12：UEFI 扫描码表（Spec 2.10 §12.2 / MdePkg SimpleTextIn.h）
      只定义到 SCAN_F1..SCAN_F10（0x0B..0x14），F11/F12 在 UEFI 里
      **根本没有编码**，键盘驱动不会上报。故契约头的 LVGL_KEY_F(11..12)
      与 LVGL_KEY_F12 是保留值、永不产出——键位表（GuiView.c）也只用到
      F1/F5，与此一致。命令键请优先落在 F1..F10。
    - Ctrl/Alt 组合：依赖固件上报纯修饰键跳变，见文件头第 5 条。
**/
STATIC
uint32_t
MapUefiKey (
  IN  CONST EFI_INPUT_KEY  *Key,
  IN  BOOLEAN              HaveShift,
  IN  UINT32               Mods
  )
{
  if (Key->ScanCode != 0) {
    switch (Key->ScanCode) {
      case SCAN_UP:       return LV_KEY_UP;
      case SCAN_DOWN:     return LV_KEY_DOWN;
      case SCAN_RIGHT:    return LV_KEY_RIGHT;
      case SCAN_LEFT:     return LV_KEY_LEFT;
      case SCAN_HOME:     return LV_KEY_HOME;
      case SCAN_END:      return LV_KEY_END;
      case SCAN_INSERT:   return LVGL_KEY_INSERT;
      case SCAN_DELETE:   return LV_KEY_DEL;
      case SCAN_PAGE_UP:  return LVGL_KEY_PAGE_UP;
      case SCAN_PAGE_DOWN:return LVGL_KEY_PAGE_DOWN;
      case SCAN_ESC:      return LV_KEY_ESC;
      case SCAN_F1:       return LVGL_KEY_F1;
      case SCAN_F2:       return LVGL_KEY_F1 + 1;
      case SCAN_F3:       return LVGL_KEY_F1 + 2;
      case SCAN_F4:       return LVGL_KEY_F1 + 3;
      case SCAN_F5:       return LVGL_KEY_F1 + 4;
      case SCAN_F6:       return LVGL_KEY_F1 + 5;
      case SCAN_F7:       return LVGL_KEY_F1 + 6;
      case SCAN_F8:       return LVGL_KEY_F1 + 7;
      case SCAN_F9:       return LVGL_KEY_F1 + 8;
      case SCAN_F10:      return LVGL_KEY_F1 + 9;
      default:            return 0;   // 未收录扫描码（UEFI 未定义 F11+）：丢弃
    }
  }

  //
  // Ctrl+字母（旧路径唯一证据是控制码；Ex 路径也会走到这里，键值与修饰位自洽）。
  // 不能原样透传：17..20 恰是 lv_key_t 的 UP/DOWN/RIGHT/LEFT，2/3/11 是
  // HOME/END/PREV，透传的结果不是"组合键没反应"而是"执行了另一个动作"
  // （Ctrl+Q 变上移 = 契约里的 GUI_KA_QUIT 键盘不可达且误触发滚动）。
  // 折算到 Contract/LvglInput.h 的 LVGL_KEY_CTRL 私有码位，由 glue 还原成
  // "小写字母 + GUI_MOD_CTRL"。0x08/0x09/0x0A/0x0D 在下面 switch 里已有确定
  // 含义（BS/Tab/LF/ENTER），故排除在外，保持原值优先。
  // 方向键真身不受影响：它们由 ScanCode 分支产出，进不到这里。
  //
  if ((Key->UnicodeChar >= 0x01) && (Key->UnicodeChar <= 0x1A) &&
      (Key->UnicodeChar != 0x08) && (Key->UnicodeChar != 0x09) &&
      (Key->UnicodeChar != 0x0A) && (Key->UnicodeChar != 0x0D))
  {
    return LVGL_KEY_CTRL (Key->UnicodeChar);
  }

  switch (Key->UnicodeChar) {
    case 0x0D:  return LV_KEY_ENTER;                 // CR → LVGL ENTER(0x0A)
    case 0x08:  return LV_KEY_BACKSPACE;
    case 0x7F:  return LV_KEY_BACKSPACE;             // Rubout：Terminal/串口路径的退格
    case 0x09:  return ((HaveShift) && ((Mods & LVGL_KBD_MOD_SHIFT) != 0))
                         ? LV_KEY_PREV : LV_KEY_NEXT; // Tab / Shift+Tab
    case 0x1B:  return LV_KEY_ESC;   // ESC 以 Unicode 0x1B 到达（无 SCAN_ESC）
    case 0x00:  return 0;            // 纯修饰键事件或功能键空字符：丢弃
    default:    return Key->UnicodeChar;   // 可打印字符直接透传
  }
}

/**
  读一个按键事件。Ex 优先。输出：键数据；Ex 路径同时刷新 mModifiers。
  @retval EFI_SUCCESS    读到一键
  @retval EFI_NOT_READY  队列空
  @retval 其他           设备错误（按"无键"处理，不致命）
**/
STATIC
EFI_STATUS
ReadOneKey (
  OUT EFI_INPUT_KEY  *Key,
  OUT BOOLEAN        *HaveShift
  )
{
  EFI_STATUS      Status;
  EFI_KEY_DATA    KeyData;

  if (mTextEx != NULL) {
    Status = mTextEx->ReadKeyStrokeEx (mTextEx, &KeyData);
    if (!EFI_ERROR (Status)) {
      //
      // 修饰键先于派发更新：应用在 LV_EVENT_KEY 回调里读
      // LvglKbdGetModifiers() 拿到的就是本键按下瞬间的状态。
      //
      if ((KeyData.KeyState.KeyShiftState & EFI_SHIFT_STATE_VALID) != 0) {
        mModifiers = TranslateShiftState (KeyData.KeyState.KeyShiftState);
      }

      *HaveShift = TRUE;
      *Key       = KeyData.Key;
    }

    return Status;
  }

  if (mText != NULL) {
    *HaveShift = FALSE;
    return mText->ReadKeyStroke (mText, Key);
  }

  return EFI_NOT_READY;
}

/**
  排空配额的唯一出口。**只**动 continue_reading 与配额，不动 Data->state
  与 Data->key——调用方已把本步语义写好。
  配额耗尽时按"本轮结束"收尾：欠的 RELEASED 由 mAwaitRelease 记住、
  剩余的键还躺在固件队列里，下个读周期照常消费，一个事件都不丢。
**/
STATIC
VOID
KbdWantMore (
  IN OUT lv_indev_data_t  *Data,
  IN     BOOLEAN          More
  )
{
  if ((More) && (mDrainLeft != 0)) {
    mDrainLeft--;
    Data->continue_reading = TRUE;
    return;
  }

  Data->continue_reading = FALSE;
  mDrainLeft             = KBD_DRAIN_BUDGET;
}

/**
  焦点真空兜底：group 里没有任何被聚焦对象时，indev_keypad_proc 会在
  lv_indev.c:747-748 直接 return，**所有键静默蒸发**（连 Esc 都退不出去）。
  对"最小可运行窗口"这类还没往 group 里放控件的形态，键盘是第一等输入，
  故这里把同一键值补投给活动屏幕对象，应用照常能在 LV_EVENT_KEY 里拿到。
  调用条件严格限定为 Focused == NULL，与 LVGL 自身的派发互斥，不会重复杂交。

  悬垂注意：lv_obj_send_event 是同步派发，处理器里允许删对象——删的若是
  应用自己的对象，本函数返回后不再触碰任何对象指针（调用方此刻 Focused
  恒为 NULL，不会复用旧指针）；删的若是本库的 mGroup/mIndev，属**禁止用法**
  （Deinit 只由应用在主循环退出后调用）。

  为什么这里只做 NULL 判断、不调 lv_obj_is_valid()：v9.2.2 的
  lv_obj_is_valid()（src/core/lv_obj.c）要遍历所有 display 的所有 screen
  并递归下探子树，是 O(场景) 代价，而本函数在"空 group"形态下**每个键**都会
  进来一次；且 lv_screen_active() 取的是 display->act_scr，只要 display 存在
  它就由 LVGL 自己维护有效（屏幕删除路径会同步回退 act_scr），NULL 已足够。
  另注：本仓库 lv_conf 的 LV_USE_ASSERT_OBJ==0，LVGL 内部的 obj 有效性断言
  根本没编进来，运行时并不存在 LV_OBJ_ID 式的自检机制可依赖。
**/
STATIC
VOID
KbdDeliverOrphan (
  IN  uint32_t  LvKey
  )
{
  lv_obj_t  *Screen;

  Screen = lv_screen_active ();
  if (Screen == NULL) {
    return;
  }

  (VOID)lv_obj_send_event (Screen, LV_EVENT_KEY, &LvKey);
}

/**
  LVGL keypad indev 读回调。**热路径：禁止 LOG/DEBUG**（LogLib 每条写
  NTFS 并 Flush，逐键埋点会拖垮 UI），只在返回值上做文章。
  一次调用至多产出 PRESSED 或 RELEASED 之一；continue_reading 让 LVGL
  在同一个 lv_timer_handler 周期内反复回调，受 KBD_DRAIN_BUDGET 约束。
  观察器 mKeyTap 每个 PRESSED 至多一次，同样受预算约束（RELEASED 补账
  周期不触发）。
**/
STATIC
VOID
KbdReadCb (
  lv_indev_t      *Indev,
  lv_indev_data_t *Data
  )
{
  EFI_STATUS     Status;
  EFI_INPUT_KEY  Key;
  BOOLEAN        HaveShift;
  uint32_t       LvKey;
  lv_obj_t       *Focused;

  (VOID)Indev;

  //
  // 防御：group 是 keypad 派发的必要条件（LVGL 里 g==NULL 直接 return），
  // 正常装配下不可能为空。若未来有人调整装配顺序，这里静默而不崩。
  //
  if (mGroup == NULL) {
    Data->state = LV_INDEV_STATE_RELEASED;
    KbdWantMore (Data, FALSE);
    return;
  }

  //
  // 1) 欠账优先：上一次派发了 PRESSED，本次同键值补 RELEASED。
  //    ENTER→CLICKED / ESC→CANCEL 都发生在 RELEASED 沿，不成对即失效。
  //
  if (mAwaitRelease) {
    Data->key     = mPendingKey;
    Data->state   = LV_INDEV_STATE_RELEASED;
    mAwaitRelease = FALSE;
    KbdWantMore (Data, TRUE);
    return;
  }

  Status = ReadOneKey (&Key, &HaveShift);
  if (EFI_ERROR (Status)) {
    //
    // NOT_READY（常态）/ DEVICE_ERROR：本周期无事可做。key 保持 LVGL
    // 预填的上次值、state 显式 RELEASED，结束 drain。
    //
    Data->state = LV_INDEV_STATE_RELEASED;
    KbdWantMore (Data, FALSE);
    return;
  }

  LvKey = MapUefiKey (&Key, HaveShift, mModifiers);
  if (LvKey == 0) {
    // 被丢弃的键（纯 Ctrl/Shift 跳变等，修饰键位已在 ReadOneKey 更新）。
    Data->state = LV_INDEV_STATE_RELEASED;
    KbdWantMore (Data, TRUE);      // 继续找下一个有效键
    return;
  }

  //
  // 2) 焦点真空兜底投递。放在这里（而不是派发之后）：此刻 Focused 恒为
  //    NULL，下面的移焦分支条件不成立，本键既投给屏幕又照常交给 LVGL
  //    （LVGL 会因无焦点对象而 return，实际只生效一次）。
  //
  Focused = lv_group_get_focused (mGroup);
  if (Focused == NULL) {
    KbdDeliverOrphan (LvKey);
  }

  //
  // 3) 方向键折算为 group 移焦——**仅在显式开启且无鼠标**时生效（默认关，
  //    理由见文件头"键盘第一等的边界"）。判定每键做一次，无缓存——鼠标
  //    可用性 Init 后定型，聚焦对象却随导航变化，故 Focused 不缓存到下次。
  //
  if (mArrowFocusNav && !LvglMouseAvailable () && (Focused != NULL)) {
    if (((LvKey == LV_KEY_LEFT) || (LvKey == LV_KEY_RIGHT) ||
         (LvKey == LV_KEY_UP)   || (LvKey == LV_KEY_DOWN)) &&
        !lv_obj_is_editable (Focused))
    {
      if ((LvKey == LV_KEY_LEFT) || (LvKey == LV_KEY_UP)) {
        lv_group_focus_prev (mGroup);
      } else {
        lv_group_focus_next (mGroup);
      }

      Data->state = LV_INDEV_STATE_RELEASED;
      KbdWantMore (Data, TRUE);    // 吃掉此键，继续 drain
      return;
    }
  }

  //
  // 4) 正常派发 PRESSED，挂起配对的 RELEASED。
  //    观察器在 LVGL 决策**之前**拿到键：Tab/Shift+Tab 这类会被
  //    indev_keypad_proc 吃掉的键，上层唯有在此处看得见。
  //
  if (mKeyTap != NULL) {
    mKeyTap (LvKey, mModifiers);
  }

  Data->key     = LvKey;
  Data->state   = LV_INDEV_STATE_PRESSED;
  mPendingKey   = LvKey;
  mAwaitRelease = TRUE;
  KbdWantMore (Data, TRUE);
}

/**
  数一下某协议有几个句柄（仅初始化诊断用，热路径禁调）。
  多实例本身就是排障线索：SimpleTextIn 通常有 N 个（每块键盘/串口一个），
  而 gST->ConIn 是 ConSplitter 聚合后的那一个。
**/
STATIC
UINTN
KbdCountHandles (
  IN  EFI_GUID  *ProtocolGuid
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  *Handles;
  UINTN       Count;

  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (
                   ByProtocol,
                   ProtocolGuid,
                   NULL,
                   &Count,
                   &Handles
                   );
  if (!EFI_ERROR (Status) && (Handles != NULL)) {
    FreePool (Handles);
  } else {
    Count = 0;
  }

  return Count;
}

/**
  键盘 indev 初始化（由 InputMouse.c 的 LvglInputInit 装配调用，顺序：
  LvglPortInit 已成功 → default display 存在 → lv_indev_create 可用）。
  @retval EFI_SUCCESS           KEYPAD indev + group 就绪
  @retval EFI_UNSUPPORTED       两种文本输入协议都定位不到
  @retval EFI_OUT_OF_RESOURCES  group/indev 创建失败（LVGL 堆）
**/
EFI_STATUS
KbdInit (
  VOID
  )
{
  EFI_STATUS    Status;
  CONST CHAR8   *KbdSource;
  UINTN         ExHandles;
  UINTN         PlainHandles;

  mTextEx    = NULL;
  mText      = NULL;
  mIndev     = NULL;
  mGroup     = NULL;
  mModifiers = 0;
  mAwaitRelease = FALSE;
  mPendingKey   = 0;
  mKbdReady  = FALSE;
  mHasEx     = FALSE;
  mDrainLeft = KBD_DRAIN_BUDGET;
  KbdSource   = "none";

  //
  // Ex 协议：优先 ConsoleInHandle（ConSplitter 聚合句柄上同时装了
  // SimpleTextIn 与 SimpleTextInEx）；再 LocateProtocol 兜住 ConIn 句柄
  // 缺 Ex 但别处存在的异常固件。
  //
  if ((gST != NULL) && (gST->ConsoleInHandle != NULL)) {
    Status = gBS->HandleProtocol (
                    gST->ConsoleInHandle,
                    &gEfiSimpleTextInputExProtocolGuid,
                    (VOID **)&mTextEx
                    );
    if (EFI_ERROR (Status)) {
      mTextEx = NULL;
    } else {
      KbdSource = "ConsoleInHandle";
    }
  }

  if (mTextEx == NULL) {
    Status = gBS->LocateProtocol (
                    &gEfiSimpleTextInputExProtocolGuid,
                    NULL,
                    (VOID **)&mTextEx
                    );
    if (EFI_ERROR (Status)) {
      mTextEx = NULL;
    } else {
      KbdSource = "LocateProtocol";
    }
  }

  //
  // 初始化期取证（实机唯一抓手）：固件到底装了几个文本输入实例、
  // 最终用的是哪一路。Ex 恒 0 的固件上 Ctrl/Shift 全废，只能靠这行
  // 日志把责任定位到固件而不是怀疑移植层。
  //
  ExHandles    = KbdCountHandles (&gEfiSimpleTextInputExProtocolGuid);
  PlainHandles = KbdCountHandles (&gEfiSimpleTextInProtocolGuid);
  LOG ("LVGLI", "keyboard: probe ExHandles=%u PlainHandles=%u",
       (UINT32)ExHandles, (UINT32)PlainHandles);

  if (mTextEx != NULL) {
    mHasEx = TRUE;
    LOG ("LVGLI", "keyboard: SimpleTextInEx via %a (modifiers available)", KbdSource);
  } else {
    //
    // 兜底 SimpleTextIn：句柄法与 gST->ConIn 双路（后者在 ConInHandle
    // 未安装 SimpleTextIn 的固件里仍可用）。
    //
    if ((gST != NULL) && (gST->ConsoleInHandle != NULL)) {
      Status = gBS->HandleProtocol (
                      gST->ConsoleInHandle,
                      &gEfiSimpleTextInProtocolGuid,
                      (VOID **)&mText
                      );
      if (EFI_ERROR (Status)) {
        mText = NULL;
      } else {
        KbdSource = "ConsoleInHandle";
      }
    }

    if ((mText == NULL) && (gST != NULL)) {
      mText = gST->ConIn;   // 直接取系统表指针（只读用法，无归还义务）
      if (mText != NULL) {
        KbdSource = "gST->ConIn";
      }
    }

    if (mText == NULL) {
      LOG ("LVGLI", "keyboard: no SimpleTextIn(Ex) protocol");
      DEBUG ((DEBUG_WARN, "[LvglInput] no keyboard protocol found\n"));
      return EFI_UNSUPPORTED;
    }

    //
    // 兜底路径=修饰位图不可用：Shift+Tab、Shift+N、Ctrl+方向键这类"只能靠
    // KeyShiftState 表达"的组合命不中。Ctrl+字母**不受影响**——MapUefiKey 把
    // 控制码折成 LVGL_KEY_CTRL 私有码位，GUI_KA_QUIT(Ctrl+Q) 在这条路上照样可达。
    // 上层用 LvglKeyboardModifiersAvailable() 查这件事，如实提示"部分组合键不可用"。
    //
    LOG ("LVGLI", "keyboard: SimpleTextIn fallback via %a (no Ctrl/Shift state)",
         KbdSource);
    DEBUG ((DEBUG_WARN, "[LvglInput] SimpleTextInEx missing, "
                        "modifier keys unavailable\n"));
  }

  mGroup = lv_group_create ();
  if (mGroup == NULL) {
    mTextEx = NULL;
    mText   = NULL;
    LOG ("LVGLI", "keyboard: lv_group_create failed (LVGL heap)");
    return EFI_OUT_OF_RESOURCES;
  }

  mIndev = lv_indev_create ();
  if (mIndev == NULL) {
    lv_group_delete (mGroup);
    mGroup  = NULL;
    mTextEx = NULL;
    mText   = NULL;
    LOG ("LVGLI", "keyboard: lv_indev_create failed (LVGL heap)");
    return EFI_OUT_OF_RESOURCES;
  }

  //
  // 顺序有讲究：lv_indev_set_group 只在 type 已是 KEYPAD/ENCODER 时才落
  // （lv_indev.c:443-448），先 set_type 再 set_group，否则 group 绑不上、
  // 表现为"键盘接了但一个键都不派发"。
  //
  lv_indev_set_type (mIndev, LV_INDEV_TYPE_KEYPAD);
  lv_indev_set_read_cb (mIndev, KbdReadCb);
  //
  // keypad indev 未绑 group 时 indev_keypad_proc 直接 return（什么都不
  // 派发）——group 是键盘通路的必要条件，不是"降级才用"的可选件。
  // lv_group_create 默认 wrap=1：Tab 循环移焦天然成立。
  //
  lv_indev_set_group (mIndev, mGroup);

  mKbdReady = TRUE;
  LOG ("LVGLI", "keyboard: keypad indev + group bound, drain budget=%u",
       (UINT32)KBD_DRAIN_BUDGET);

  return EFI_SUCCESS;
}

/**
  键盘 indev 释放。顺序：indev 先删（读定时器引用 group/display），
  group 后删；两者都走 LVGL 堆，必须早于 lv_deinit（LvglPortDeinit 内）。
  协议实例 GET_PROTOCOL 打开、接口归固件，无需归还。
**/
VOID
KbdDeinit (
  VOID
  )
{
  //
  // 删除顺序不可调换：indev->group 是裸指针，group 先删会让 indev 的读
  // 定时器在下一个周期解引用已释放的 group（lv_indev.c:744 取 i->group）。
  // lv_indev_delete 内部先删 read_timer（lv_indev.c:152-153），所以
  // "indev 先、group 后"同时保证了不再有回调进来。
  //
  if (mIndev != NULL) {
    lv_indev_delete (mIndev);
    mIndev = NULL;
  }

  if (mGroup != NULL) {
    lv_group_delete (mGroup);
    mGroup = NULL;
  }

  mTextEx       = NULL;
  mText         = NULL;
  mModifiers    = 0;
  mAwaitRelease = FALSE;
  mPendingKey   = 0;
  mKbdReady     = FALSE;
  mHasEx        = FALSE;
  mDrainLeft    = KBD_DRAIN_BUDGET;
  //
  // 观察器随会话作废（与 mArrowFocusNav 相反）：它指向调用方的静态函数，
  // 但其操作的是那一轮 GUI 的会话状态，Deinit 后保留=跨会话野指针调用。
  //
  mKeyTap       = NULL;
}

/**
  契约：读取修饰键位图（未 Init / 兜底路径恒 0）。
**/
UINT32
LvglKbdGetModifiers (
  VOID
  )
{
  return mModifiers;
}

/**
  契约：键盘焦点组（void* 化 lv_group_t*），应用把控件 lv_group_add_obj
  进来即获得键盘降级导航。未初始化返回 NULL。
**/
VOID *
LvglInputGetKbdGroup (
  VOID
  )
{
  return (VOID *)mGroup;
}

/**
  以下查询/开关的原型已收编进 Contract/LvglInput.h（本轮补齐，消费方
  不再需要自行 extern）：LvglKeyboardAvailable、LvglKeyboardModifiersAvailable、
  LvglInputSetArrowFocusNav、LvglInputSetKeyTap；鼠标侧的 LvglMouseAlive
  在 InputMouse.c。

  行为变更提示：默认态（不调用 SetArrowFocusNav）与本轮之前**不同**——
  方向键不再被本库折算成移焦，改为原样交给上层 GuiView 键位表，
  这是"键盘第一等"的修正，不是回归。
**/

/**
  键盘链路是否真的可用：keypad indev + group 已绑定，且至少一条文本输入
  协议在手。契约头此前只有 LvglMouseAvailable()，应用侧（GuiDemo 的
  Init.KeyboardAvailable）只能写死 TRUE，无法如实降级提示。
**/
BOOLEAN
LvglKeyboardAvailable (
  VOID
  )
{
  return mKbdReady;
}

/**
  修饰键位是否可信：仅当 SimpleTextInEx 在手才 TRUE。FALSE 时
  LvglKbdGetModifiers() 恒 0，此时**仍可用**的是 Ctrl+字母（控制码已由
  MapUefiKey 折算成 LVGL_KEY_CTRL 私有码位，不依赖修饰位图），命不中的是
  Ctrl+方向键 / Shift+Tab / Alt 组合这类只有修饰位能表达的键。
  应用据此提示"部分组合键不可用"并保留裸键退路即可，不必把 Ctrl+Q 也
  当成不可用。
**/
BOOLEAN
LvglKeyboardModifiersAvailable (
  VOID
  )
{
  return mHasEx;
}

/**
  打开/关闭"方向键折算为 group 移焦"（无鼠标形态的便利行为，默认关）。
  关闭态（默认）方向键原样派发给焦点对象，由上层 GuiView 键位表决定语义。
  @param Enable  TRUE = 折算；FALSE = 透传
  @return 之前的取值（便于应用成对保存/恢复）
**/
BOOLEAN
LvglInputSetArrowFocusNav (
  IN BOOLEAN  Enable
  )
{
  BOOLEAN  Previous;

  Previous        = mArrowFocusNav;
  mArrowFocusNav  = (BOOLEAN)(Enable != FALSE);
  return Previous;
}

/**
  注册/清除按键观察器（契约：Contract/LvglInput.h）。传 NULL 清除。
  Init 前后均可调用；LvglInputDeinit() 会清成 NULL——控件树随 display
  销毁后，残留回调会打到悬垂对象，故宁可在反初始化时丢掉观察器。
**/
VOID
LvglInputSetKeyTap (
  IN LVGL_KEY_TAP  Tap
  )
{
  mKeyTap = Tap;
}

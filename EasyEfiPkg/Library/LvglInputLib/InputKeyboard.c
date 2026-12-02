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

  无鼠标降级导航（契约头声明）
  ----------------------------
  LvglMouseAvailable()==FALSE 时，方向键在"聚焦对象不可编辑"的前提下
  被本驱动直接折算成 lv_group_focus_prev/next（不进 LVGL 派发），
  等价于把鼠标能点的界面用键盘走通；聚焦对象可编辑（lv_obj_is_editable，
  如 textarea）时方向键原样透传，文本光标移动不受损。Tab/Shift+Tab
  （LV_KEY_NEXT/PREV）、Enter（LV_EVENT_CLICKED）、Esc（LV_EVENT_CANCEL）
  由 LVGL indev_keypad_proc 原生处理，本库不重复实现。
**/

#include <Library/LvglLib.h>

#include "Contract/LvglInput.h"
#include "Contract/LogOps.h"

#include <Uefi.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextInEx.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/DebugLib.h>

STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *mTextEx;   ///< 首选：带修饰键
STATIC EFI_SIMPLE_TEXT_INPUT_PROTOCOL     *mText;     ///< 兜底：无修饰键
STATIC lv_indev_t                         *mIndev;    ///< KEYPAD indev
STATIC lv_group_t                         *mGroup;    ///< 键盘焦点组
STATIC UINT32                             mModifiers; ///< LVGL_KBD_MOD_* 位图
STATIC BOOLEAN                            mAwaitRelease; ///< 已派发 PRESSED，欠一个 RELEASED
STATIC uint32_t                           mPendingKey;   ///< 待补 RELEASED 的键值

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
      default:            return 0;   // 未收录扫描码（F11+ 等）：丢弃
    }
  }

  switch (Key->UnicodeChar) {
    case 0x0D:  return LV_KEY_ENTER;                 // CR → LVGL ENTER(0x0A)
    case 0x08:  return LV_KEY_BACKSPACE;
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
  LVGL keypad indev 读回调。**热路径：禁止 LOG/DEBUG**（LogLib 每条写
  NTFS 并 Flush，逐键埋点会拖垮 UI），只在返回值上做文章。
  一次调用至多产出 PRESSED 或 RELEASED 之一；continue_reading 让 LVGL
  在同一个 lv_timer_handler 周期内反复回调直至队列读干。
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
  // 1) 欠账优先：上一次派发了 PRESSED，本次同键值补 RELEASED。
  //    ENTER→CLICKED / ESC→CANCEL 都发生在 RELEASED 沿，不成对即失效。
  //
  if (mAwaitRelease) {
    Data->key             = mPendingKey;
    Data->state           = LV_INDEV_STATE_RELEASED;
    Data->continue_reading = TRUE;    // 继续 drain 队列
    mAwaitRelease         = FALSE;
    return;
  }

  Status = ReadOneKey (&Key, &HaveShift);
  if (EFI_ERROR (Status)) {
    //
    // NOT_READY（常态）/ DEVICE_ERROR：本周期无事可做。key 保持 LVGL
    // 预填的上次值、state 显式 RELEASED，结束 drain。
    //
    Data->state            = LV_INDEV_STATE_RELEASED;
    Data->continue_reading = FALSE;
    return;
  }

  LvKey = MapUefiKey (&Key, HaveShift, mModifiers);
  if (LvKey == 0) {
    // 被丢弃的键（纯 Ctrl/Shift 按下等，修饰键位已在 ReadOneKey 更新）。
    Data->state            = LV_INDEV_STATE_RELEASED;
    Data->continue_reading = TRUE;    // 继续找下一个有效键
    return;
  }

  //
  // 2) 无鼠标降级：方向键在不可编辑的聚焦对象上折算为移焦（本驱动
  //    直接动 group，不把键交给 LVGL 派发）。判定每键做一次，无缓存
  //    ——鼠标可用性运行期不会变化（Init 后定型），聚焦对象却随导航变。
  //
  if (!LvglMouseAvailable ()) {
    if ((LvKey == LV_KEY_LEFT) || (LvKey == LV_KEY_RIGHT) ||
        (LvKey == LV_KEY_UP)   || (LvKey == LV_KEY_DOWN))
    {
      Focused = lv_group_get_focused (mGroup);
      if ((Focused != NULL) && !lv_obj_is_editable (Focused)) {
        if ((LvKey == LV_KEY_LEFT) || (LvKey == LV_KEY_UP)) {
          lv_group_focus_prev (mGroup);
        } else {
          lv_group_focus_next (mGroup);
        }

        Data->state            = LV_INDEV_STATE_RELEASED;
        Data->continue_reading = TRUE;   // 吃掉此键，继续 drain
        return;
      }
    }
  }

  //
  // 3) 正常派发 PRESSED，挂起配对的 RELEASED。
  //
  Data->key              = LvKey;
  Data->state            = LV_INDEV_STATE_PRESSED;
  Data->continue_reading = TRUE;
  mPendingKey            = LvKey;
  mAwaitRelease          = TRUE;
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
  EFI_STATUS  Status;

  mTextEx    = NULL;
  mText      = NULL;
  mIndev     = NULL;
  mGroup     = NULL;
  mModifiers = 0;
  mAwaitRelease = FALSE;
  mPendingKey   = 0;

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
    }
  }

  if (mTextEx != NULL) {
    LOG ("LVGLI", "keyboard: SimpleTextInEx (modifiers available)");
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
      }
    }

    if ((mText == NULL) && (gST != NULL)) {
      mText = gST->ConIn;   // 直接取系统表指针（只读用法，无归还义务）
    }

    if (mText == NULL) {
      LOG ("LVGLI", "keyboard: no SimpleTextIn(Ex) protocol");
      DEBUG ((DEBUG_WARN, "[LvglInput] no keyboard protocol found\n"));
      return EFI_UNSUPPORTED;
    }

    LOG ("LVGLI", "keyboard: SimpleTextIn fallback (no Ctrl/Shift state)");
    DEBUG ((DEBUG_WARN, "[LvglInput] SimpleTextInEx missing, "
                        "modifier keys unavailable\n"));
  }

  mGroup = lv_group_create ();
  if (mGroup == NULL) {
    mTextEx = NULL;
    mText   = NULL;
    return EFI_OUT_OF_RESOURCES;
  }

  mIndev = lv_indev_create ();
  if (mIndev == NULL) {
    lv_group_delete (mGroup);
    mGroup  = NULL;
    mTextEx = NULL;
    mText   = NULL;
    return EFI_OUT_OF_RESOURCES;
  }

  lv_indev_set_type (mIndev, LV_INDEV_TYPE_KEYPAD);
  lv_indev_set_read_cb (mIndev, KbdReadCb);
  //
  // keypad indev 未绑 group 时 indev_keypad_proc 直接 return（什么都不
  // 派发）——group 是键盘通路的必要条件，不是"降级才用"的可选件。
  // lv_group_create 默认 wrap=1：Tab 循环移焦天然成立。
  //
  lv_indev_set_group (mIndev, mGroup);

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

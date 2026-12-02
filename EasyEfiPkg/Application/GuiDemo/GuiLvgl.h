/** @file
  GuiLvgl.h — GuiDemo 的 LVGL 前端（渲染 + 事件）对外接口（S22 收尾）。

  分工（与 Launcher 的 Core+Glue 分层同构）
  -----------------------------------------
    GuiDemoCore.c  纯逻辑：页面状态机 + 几何命中 + 文案（宿主可测，不碰 LVGL）
    GuiLvgl.c      本层：视图模型 → LVGL 对象树；指针/键盘事件 → 核心动作枚举
    UefiMain.c     装配层：卷/FS 后端、执行动作（ExecEfi/ExecNsh/Reset）、生命周期时序

  为什么行文本要由调用方给回调
  ---------------------------
  核心的只读预览页只暴露 GUI_DEMO_LINE（缓冲内偏移），**没有暴露字节缓冲本身**
  （GuiDemoCore.h 的公开 API 里没有 Bytes 访问器）。而缓冲是 Ops->Read 分配、由核心
  持有并经 Ops->FreeBytes 归还的——前端若自己存一份指针，在 ReleaseEditor 之后就是
  悬垂指针。所以这里用"取第 i 行的 UTF-8 文本"回调：谁分配缓冲，谁负责回答内容，
  缓冲一旦被归还，回调返回 0（该行显示为空）而绝不越界读。
**/
#ifndef GUI_LVGL_H
#define GUI_LVGL_H

#include <Uefi.h>
#include "GuiDemoCore.h"

typedef struct GUI_LVGL GUI_LVGL;

/**
  动作回调：核心产出的 GUI_DEMO_ACTION 里需要后端能力的那些（执行 .efi/.nsh、
  重启、退出、重读配置）转给应用层做。回调可能长时间不返回（子镜像运行期间），
  返回后本层会强制整屏重绘一次。
**/
typedef
EFI_STATUS
(EFIAPI *GUI_LVGL_ACTION_CB) (IN VOID *Ctx, IN CONST GUI_DEMO_ACTION *Act);

/**
  行文本回调：把预览页第 Line 行拷成 UTF-8 写入 Utf8（NUL 结尾，Cap 含终止符），
  返回写入字节数；缓冲已归还/行越限返回 0。
**/
typedef
UINTN
(EFIAPI *GUI_LVGL_LINE_CB) (IN VOID *Ctx, IN UINTN Line, OUT CHAR8 *Utf8, IN UINTN Cap);

/**
  取字体（薄封装，见 GuiLvgl.c 的"字体解耦"注释）。
  未定义 GUI_DEMO_WITH_CJK_FONT 时只用 LVGL 自带字体，不依赖 LvglFontCjkLib。
  两类出参都是 `const lv_font_t *`（VOID* 化，本头不 include lvgl.h）。
**/
VOID GuiLvglAcquireFonts (OUT VOID **FontBody, OUT VOID **FontTitle, OUT GUI_FONT_SOURCE *Source);

/**
  建立对象树。Core 必须已 GuiDemoCoreNew；KbdGroup 是 LvglInputGetKbdGroup() 的
  返回值（可 NULL：无键盘 indev 时只跑鼠标）。失败返回 NULL。
**/
GUI_LVGL * GuiLvglCreate (
  IN GUI_DEMO_CORE            *Core,
  IN VOID                     *KbdGroup OPTIONAL,
  IN VOID                     *FontBody OPTIONAL,
  IN VOID                     *FontTitle OPTIONAL,
  IN GUI_LVGL_LINE_CB         LineCb OPTIONAL,
  IN VOID                     *LineCtx OPTIONAL
  );

VOID GuiLvglSetActionCb (IN OUT GUI_LVGL *G, IN GUI_LVGL_ACTION_CB Cb, IN VOID *CbCtx OPTIONAL);

/** 脏比对后重绘（每帧调用；无变化时不碰 LVGL 样式/文本，也不打日志）。 */
VOID GuiLvglRender (IN OUT GUI_LVGL *G);

/** 强制下一帧全量重绘（页面切换/子镜像返回后用）。 */
VOID GuiLvglMarkDirty (IN OUT GUI_LVGL *G);

VOID GuiLvglDestroy (IN OUT GUI_LVGL *G);

#endif /* GUI_LVGL_H */

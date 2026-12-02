/** @file
  LvglInputLib 内部接缝：自带箭头光标位图（仅本库编译单元共享，不对外导出）。

  光标数据是手写的 24x24 ARGB8888 位图（见 CursorArrow.c 布局推导注释），
  以真实 lv_image_dsc_t 字段布局描述，供 lv_indev_set_cursor() 直接接受。
  本头 include lvgl——它只在 LvglInputLib 内部使用，契约头
  Contract/LvglInput.h 保持 lvgl-free。
**/
#ifndef LVGL_INPUT_CURSOR_ARROW_H
#define LVGL_INPUT_CURSOR_ARROW_H

#include <Library/LvglLib.h>

/**
  返回箭头光标的 LVGL image 描述符（指向库内静态缓冲区，首次调用时按
  掩码展开生成，之后幂等）。永不为 NULL；数据生命周期与本模块一致，
  不需要也不允许 FreePool / lv 堆释放。
**/
CONST lv_image_dsc_t * CursorArrowGetDsc (VOID);

#endif /* LVGL_INPUT_CURSOR_ARROW_H */

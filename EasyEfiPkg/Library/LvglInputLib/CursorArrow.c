/** @file
  自带 24x24 箭头光标位图（LvglInputLib 内部，S22）：手写掩码 → ARGB8888
  静态缓冲 → lv_image_dsc_t，供 lv_indev_set_cursor() 挂载。

  为什么选 32bpp ARGB8888（而不是 1/4/8bpp indexed）
  --------------------------------------------------
  - v9.2.2 的 indexed 格式（LV_COLOR_FORMAT_I1/I4/I8）要求调色板内嵌在
    data 起始若干字节里，且软件渲染器对 indexed 的支持随版本波动，手写
    出错面广；ARGB8888 是 sw renderer 原生逐像素混合的格式（入口
    lv_draw_sw_blend_image_to_argb8888，内部 static inline
    lv_color_32_32_mix 做直 alpha（非预乘）src-over 混合，符号只存在于
    src/draw/sw/blend/lv_draw_sw_blend_to_argb8888.c，别处 grep 不到），
    仓库内上游 demo 资源（multilang avatars）即是 ARGB8888 + 每像素
    B,G,R,A 字节序，可直接对照。
  - 光标是 sys layer 上唯一的小面积逐帧移动对象，2304 字节的内存与
    混合代价都可忽略；换来的是描边/本体/透明三种语义无需调色板间接层。
  - LVGL v9 的 32bit 真彩只有 ARGB8888/XRGB8888（无 XBGR8888）；光标需要
    alpha（箭头外圈要透出背景），故唯一合理选择是 ARGB8888。

  lv_image_dsc_t 字段布局推导（对照 lvgl/src/draw/lv_image_dsc.h，小端）
  ---------------------------------------------------------------------
  header.magic  : LV_IMAGE_HEADER_MAGIC (0x19)。lv_image_set_src 用它把
                  指针识别为 LV_IMAGE_SRC_VARIABLE，写错即按文件名解析失败。
  header.cf     : LV_COLOR_FORMAT_ARGB8888。
  header.flags  : 0（非预乘、未压缩；直 alpha 由混合器处理）。
  header.w/h    : 24/24。
  header.stride : 96 = 24 像素 x 4 字节。lv_conf 的
                  LV_DRAW_BUF_STRIDE_ALIGN==1（本仓库 lv_conf 现状）下
                  期望值即 w*4，无填充。
  header 的 uint32 位域排布：{magic:8, cf:8, flags:16}、{w:16, h:16}、
  {stride:16, reserved_2:16}，全部小端按声明序打包，用指定初始化器逐域
  赋值，不裸写 uint32，避免位域打包顺序陷阱。
  data_size     : sizeof(像素缓冲) = 2304。
  data          : 像素缓冲指针，行主序，每像素 4 字节内存序 **B,G,R,A**
                  （lv_color32_t {blue,green,red,alpha} 与 GOP XRGB8888
                  同序，DisplayGop.c 的零转换契约同源）。

  形状推导（热区 = 图像左上角像素 (0,0)）
  ---------------------------------------
  lv_indev_set_cursor 后 LVGL 每帧 lv_obj_set_pos(cursor, point.x, point.y)
  —— 图像**左上角**被钉在指针坐标上，因此可见箭尖必须落在像素 (0,0)。
  轮廓多边形（顶点，屏幕坐标 y 向下）：
      (0,0) (0,18) (3,14) (7,23) (10,22) (6,12) (11,12)
  依次是：箭尖 → 左侧竖边 → 头底左角 → 尾左下 → 尾右下（斜切尾端）→
  尾内凹 → 头底右角 → 回到箭尖的斜边。像素中心 (x+0.5,y+0.5) 做偶奇
  内部测试；内部且四邻任一像素中心在形外 → 描边 K，否则本体 W。
  尖部两近边夹角过窄导致像素 (0,0) 中心恰在形外（经典 1px 偏移坑），
  故强制 (0,0) 为描边像素——可见箭尖与热区像素重合，点击零偏差。
  配色：本体 #FFFFFF、描边 #101014、外圈全透明，深/浅背景均高对比。
**/

#include "CursorArrow.h"

/// 24 行像素掩码：'.'=透明，'W'=白本体，'K'=深色描边（含箭尖 (0,0)）。
STATIC CONST CHAR8  *mCursorMask[24] = {
  "K.......................",
  "K.......................",
  "KK......................",
  "KWK.....................",
  "KWWK....................",
  "KWWWK...................",
  "KWWWWK..................",
  "KWWWWWK.................",
  "KWWWWWWK................",
  "KWWWWWWWK...............",
  "KWWWWWWWWK..............",
  "KWWWWWKKKKK.............",
  "KWWWWK..................",
  "KWWWWWK.................",
  "KWKKWWK.................",
  "KK..KWK.................",
  "K...KWWK................",
  ".....KWK................",
  ".....KWK................",
  ".....KWWK...............",
  "......KWK...............",
  "......KWWK..............",
  ".......KK...............",
  "........................"
};

#define CURSOR_W       24
#define CURSOR_H       24
#define CURSOR_PITCH   (CURSOR_W * 4)   ///< 字节行跨距（stride）

/// 像素缓冲（.bss 静态，2304B，非 LVGL 堆，生命周期=模块，无需释放）。
STATIC UINT8    mCursorPx[CURSOR_H * CURSOR_PITCH];
STATIC BOOLEAN  mCursorBuilt = FALSE;
STATIC CONST lv_image_dsc_t  mCursorDsc = {
  {                                          // header（位域逐域命名初始化）
    LV_IMAGE_HEADER_MAGIC,                   // magic
    LV_COLOR_FORMAT_ARGB8888,                // cf
    0,                                       // flags（非预乘、未压缩）
    CURSOR_W,                                // w
    CURSOR_H,                                // h
    CURSOR_PITCH,                            // stride = w * 4
    0                                        // reserved_2
  },
  sizeof (mCursorPx),                        // data_size
  mCursorPx,                                 // data（B,G,R,A 内存序）
  NULL                                       // reserved
};

/**
  掩码 → ARGB8888 展开（一次性，纯整数，无浮点/无分配）。
  'W' -> FF FF FF FF；'K' -> 14 10 10 FF（#101014）；其余 -> 00 00 00 00。
  重复调用幂等（mCursorBuilt 短路），供 CursorArrowGetDsc 内部使用。
**/
STATIC
VOID
CursorArrowBuild (
  VOID
  )
{
  UINTN  Row;
  UINTN  Col;
  UINTN  Off;
  CHAR8  Ch;

  if (mCursorBuilt) {
    return;
  }

  for (Row = 0; Row < CURSOR_H; Row++) {
    for (Col = 0; Col < CURSOR_W; Col++) {
      Off = Row * CURSOR_PITCH + Col * 4;
      Ch  = mCursorMask[Row][Col];
      if (Ch == 'W') {
        // 白本体（不透明）
        mCursorPx[Off + 0] = 0xFF;   // B
        mCursorPx[Off + 1] = 0xFF;   // G
        mCursorPx[Off + 2] = 0xFF;   // R
        mCursorPx[Off + 3] = 0xFF;   // A
      } else if (Ch == 'K') {
        // 深色描边（不透明）
        mCursorPx[Off + 0] = 0x14;   // B
        mCursorPx[Off + 1] = 0x10;   // G
        mCursorPx[Off + 2] = 0x10;   // R
        mCursorPx[Off + 3] = 0xFF;   // A
      } else {
        // 透明外圈（ARGB 混合按 A=0 直通目标像素）
        mCursorPx[Off + 0] = 0x00;
        mCursorPx[Off + 1] = 0x00;
        mCursorPx[Off + 2] = 0x00;
        mCursorPx[Off + 3] = 0x00;
      }
    }
  }

  mCursorBuilt = TRUE;
}

/**
  返回光标 image 描述符（首次调用完成掩码展开）。
**/
CONST lv_image_dsc_t *
CursorArrowGetDsc (
  VOID
  )
{
  CursorArrowBuild ();
  return &mCursorDsc;
}

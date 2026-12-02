/** @file
  烘焙位图字体表（库内私有头；S22）。

  数据来源是 tools/font/gen-cjk-font.sh 生成的
  generated/baked-fonts.inc，它**定义** gCjkBakedFonts[]。未生成时该片段是
  空表（仅哨兵），于是降级链自然跳过 ① 烘焙层——INF 与本头都不需要随产物改动。

  本头不 include lvgl.h：Font 用 CONST VOID* 承载，实际类型 `const lv_font_t *`
  （与 Contract/LvglFont.h 同一规矩，便于纯逻辑层做"有没有烘焙档"的判断）。
**/
#ifndef BAKED_FONTS_H
#define BAKED_FONTS_H

#include <Contract/LvglFont.h>

/// 一档烘焙字体（一个像素高度）。
typedef struct {
  UINT32      PixelSize;    ///< 请求字号（lv_font_conv --size）
  CONST VOID  *Font;        ///< `const lv_font_t *`，LV_FONT_DECLARE 的符号地址
  UINTN       GlyphCount;   ///< 生成产物里 glyph_dsc[] 条数（实测，脚本统计）
  UINTN       BitmapBytes;  ///< 生成产物里 glyph_bitmap[] 字节数（实测，脚本统计）
} CJK_BAKED_FONT;

/// 字号升序；以 PixelSize == 0 结尾。空表 = 无烘焙层。
extern CONST CJK_BAKED_FONT  gCjkBakedFonts[];

/**
  烘焙表里最接近 WantPx 的一档（|差| 最小；并列取较小字号，避免突然变大撑爆布局）。
  @return 表项指针；表为空时 NULL

  库内私有函数不加 EFIAPI（见 FontBindInternal.h 的调用约定说明）：
  只有 Contract/LvglFont.h 里的对外 API 用 EFIAPI。
**/
CONST CJK_BAKED_FONT * CjkBakedFind (IN UINT32 WantPx);

/** 烘焙表档数（0 = 未生成产物）。 */
UINTN CjkBakedCount (VOID);

#endif /* BAKED_FONTS_H */

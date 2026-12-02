/** @file
  库内分层缝（S22，私有头）：FontLoad.c（纯逻辑）↔ FontBind.c / LvFsDriver.c（LVGL 侧）。

  为什么要有这一层
  ----------------
  任务约束"纯逻辑层不得 include lvgl.h"：FontLoad.c 只做"扫盘 → 读字体进内存 →
  决定用哪一层 → 记账"，宿主测试（tests/host，无 LVGL）因此可以直接跑它。
  所有触碰 lv_font_t 的动作都下沉到 FontBind.c，通过本头的钩子被调用。

  调用约定（重要，接 X64 时会踩）
  --------------------------------
  - 对外（Contract/LvglFont.h）用 EFIAPI：与本仓库其它契约一致，调用方与实现同树同 ABI。
  - **本头的内部钩子不加 EFIAPI**：X64 下 EDK2 的 EFIAPI = `__attribute__((ms_abi))`，
    而 LVGL 的 .c 是用编译器默认约定（SysV）编进 LvglLib 的。任何**交给 LVGL 回调的
    函数指针**（LvFsDriver.c 里的 *_cb、以及将来交给 lv_binfont/lv_imgset 的钩子）
    一旦误加 EFIAPI，X64 上会表现为参数错位/栈损坏级别的随机崩溃，且 AARCH64 上
    （AAPCS 与 EFIAPI 同形）测不出来 —— 只能靠约定挡住。
  - 变参函数（若将来出现）必须 EFIAPI（EDK2 纪律 #3）。

  所有权
  ------
  - TTF 原始字节缓冲：FontLoad.c 用 MemAlloc 持有，**永远不交给 LVGL 释放**
    （已核对 lv_tiny_ttf.c：create_data 只记指针，destroy 不 free data）。
  - lv_font_t 对象：FontBind.c 创建（lv_tiny_ttf_create_data → LVGL 堆），
    也必须由 FontBind.c 销毁；FontLoad.c 只保存 `VOID *` 并保证顺序：
    **先 FontBindTtfDestroy()，后 MemFree(TtfData)**（反过来会让字体对象悬垂在
    已释放的 data 上，下一次绘制即 UAF）。
**/
#ifndef FONT_BIND_INTERNAL_H
#define FONT_BIND_INTERNAL_H

#include <Contract/LvglFont.h>
#include <Contract/FsOps.h>

/* 允许被 FontLoad 探测/创建的最短与最长字号（越界直接 EFI_INVALID_PARAMETER，
   避免 tiny_ttf 在 px<8 时算出 0 宽高导致除零/空位图）。 */
#define FONT_BIND_PX_MIN  8
#define FONT_BIND_PX_MAX  128

/* ---- 烘焙层（BakedFonts.c 提供表，FontBind.c 查表） -------------------- */

/**
  取最接近 Px 的烘焙档。
  @param Px        期望字号
  @param Font      输出 `const lv_font_t *`（以 VOID* 传出，避免本头依赖 lvgl.h）
  @param UsedPx    输出实际字号（可与 Px 不同；调用方据此设 Status.NearestSize）
  @retval EFI_SUCCESS     命中
  @retval EFI_NOT_FOUND   generated/baked-fonts.inc 是空表（未跑 gen-cjk-font.sh）
**/
EFI_STATUS FontBindBakedGet (IN UINT32 Px, OUT VOID **Font, OUT UINT32 *UsedPx);

/* ---- 运行时 TTF 层 ---------------------------------------------------- */

/**
  用内存里的 TTF 建一个字号为 Px 的 lv_font_t（内部 lv_tiny_ttf_create_data_ex，
  kerning = LV_FONT_KERNING_NONE，cache = LV_TINY_TTF_CACHE_GLYPH_CNT）。
  @param Data  调用方持有的 TTF 镜像，**必须在 FontBindTtfDestroy 之前保持有效**
  @retval EFI_SUCCESS / EFI_OUT_OF_RESOURCES / EFI_UNSUPPORTED(LV_USE_TINY_TTF=0)
**/
EFI_STATUS FontBindTtfCreate (IN CONST VOID *Data, IN UINTN Size, IN UINT32 Px, OUT VOID **Font);

/** 销毁 FontBindTtfCreate 建出的对象（传 NULL 安全）。 */
VOID FontBindTtfDestroy (IN VOID *Font);

/* ---- 内置兜底层 ------------------------------------------------------- */

/**
  取编译进 LvglLib 的兜底字体（③ LVGL simsun_16_cjk 或 ④ 纯 ASCII）。
  纯取静态符号地址，不分配内存 → 可安全用于"这层到底有没有"的探测。
  @param Px      期望字号（simsun 只有 16px；Px > 18 时直接给 ASCII 层）
  @param Font    输出
  @param Source  输出实际命中的层（CjkFontSourceLvglSimsun / CjkFontSourceAscii）
  @retval EFI_SUCCESS / EFI_NOT_FOUND（lv_conf.h 里 LV_FONT_SIMSUN_16_CJK 与
          LV_FONT_UNSCII_16、LV_FONT_MONTSERRAT_* 全为 0 —— 需主 agent 打开）
**/
EFI_STATUS FontBindBuiltinGet (IN UINT32 Px, OUT VOID **Font, OUT CJK_FONT_SOURCE *Source);

/** 等宽位图字体（lv_font_unscii_16），给 FM 的字节数列等对齐场景。 */
EFI_STATUS FontBindMonoGet (OUT VOID **Font);

/* ---- lv_fs 盘符桥（LvFsDriver.c） ------------------------------------- */

/**
  注册（或更新）'E' 盘背后挂的卷。幂等：重复调用只替换 FS_OPS 指针。
  @param Esp  FAT32 系统分区（必给；NTFS 驱动挂了也读得到，是字体首选落点）
  @param P3   资料区（可 NULL）
  @note  搜索顺序固定为 Esp → P3（确定性优先，见 docs/font-cjk-budget.md §4.2）。
**/
EFI_STATUS FontFsBindVolumes (IN FS_OPS *Esp, IN FS_OPS *P3 OPTIONAL);

/**
  解除挂载（把 ready_cb 变成"永远不可用"）。
  **注意 9.2.2 没有 lv_fs_drv_unregister**（已核对 src/misc/lv_fs.c：只有
  lv_fs_drv_init/register/get_drv，register 是往 lv_ll 头部插一个指针）。
  因此本函数不会把驱动从链表里摘掉，只让 open/ready 立刻失败；
  注册动作由 FontFsBindVolumes 用 lv_fs_get_drv() 查重守卫，重复 Init 不会重复插链表。
**/
VOID FontFsUnbind (VOID);

/** 已注册的盘符；未注册返回 0。LVGL 侧拼路径用："%c:/EFI/Fonts/xxx.ttf"。 */
CHAR8 FontFsLetter (VOID);

#endif /* FONT_BIND_INTERNAL_H */

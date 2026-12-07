/** @file
  CJK 字体装配（S22；LvglFontCjkLib 主体，UEFI-only）。

  本文件实现 Include/Contract/LvglFont.h 承诺的 9 个入口，把"中文能不能显示、
  用哪一档字号、当前降到哪一层"收敛成一条降级链：

    ① CjkFontSourceBaked      烘焙位图（tools/font/gen-cjk-font.sh 产物，链接进 .efi）
    ② CjkFontSourceTtf        外置 TTF/OTF：FsOps 读进 AllocatePool → lv_tiny_ttf_create_data
    ③ CjkFontSourceLvglSimsun LVGL 自带 lv_font_simsun_16_cjk（实测仅 1118 汉字）
    ④ CjkFontSourceAscii      montserrat_14/16 或 unscii_16（中文必为占位方框）

  四个关键设计决定（改动前请先读完理由）
  ------------------------------------
  1) **为什么不用 lv_tiny_ttf_create_file()**：它要求先 lv_fs_drv_register 一个盘符
     驱动，而本仓库 lv_conf.h 把 LV_USE_FS_* 全置 0（POSIX/STDIO/WIN32 都不该进
     UEFI）。更重要的是文件访问在本项目必须走 FsOps 契约（卷缓存统一、NTFS/FAT32
     后端可换、日志可追踪）。所以这里是 Fs->Info 探尺寸 → AllocatePool → Fs->Read
     整份读入 → lv_tiny_ttf_create_data_ex。**TTF 原始字节由本库拥有**（已核对
     third_party/lvgl/src/libs/tiny_ttf/lv_tiny_ttf.c:151-169 的 destroy：只关文件流、
     只 lv_free(cache/dsc/font)，**绝不 free data**），因此释放顺序必须是
     "先 destroy 字体对象，后 FreePool 数据缓冲"；反过来就是绘制期 UAF。
     （同目录 LvFsDriver.c 是路线 A′ 的 lv_fs 桥预留，本文件不依赖它，INF 也未编译它。）

  2) **为什么烘焙层用 __has_include 探测**：位图产物由 lv_font_conv（Node 程序）生成，
     构建机（内网 Fedora）与本机都没有 node，产物**可能不存在**。用约定的聚合头
     LvglFontCjkBaked.h 探测：不存在时 gCjkBakedFonts[] 是本文件里的空表，① 层整层
     编译为空、链自动从 ② 开始；存在时零改动启用，INF 不需要随产物改一行。
     聚合头的写法与放置位置见本目录 README.md。

  3) **为什么 ESP 先于 P3 扫**：ESP 是 FAT32，只依赖固件自带的 SimpleFileSystem；
     P3 是 NTFS，依赖 ntfs-3g 驱动在位。字体放 ESP 时"NTFS 驱动没加载"也不会降级。
     同一卷内再按 目录（\EFI\Fonts → \Fonts）× 文件名（约定名 easyefi-cjk.ttf 优先，
     其次目录里名字序第一个 .ttf/.otf）扫，顺序完全确定，实机可复现。

  4) **为什么 CjkFontGetSized 里不打日志**：它是每帧可能调 N 次的热路径（AGENTS.md
     埋点纪律：禁止高频路径写日志；且 LogLib 每条都 Flush 到 NTFS，一次小写即毫秒级）。
     本函数只查一张 8 项结果缓存，未命中才走一次链解析（也只在"某字号第一次出现"时
     才分配内存）；所有日志点集中在 Init/Reload/Deinit 三个顶层入口，
     失败细节写进 mFont.LastError 由 Status 暴露给 UI 与诊断页。

  调用时序（契约已冻结，不可颠倒）
  --------------------------------
    LvglPortInit() → CjkFontInit(&Cfg) → 绘制循环 → CjkFontDeinit() → LvglPortDeinit()
  本库在 Init/Reload 入口用 LvglPortDisplayReady() 守卫这个前置条件：LVGL 未初始化时
  建 tiny_ttf 对象会往未就绪的全局态上挂缓存，属于"能跑但迟早炸"，因此直接返回
  EFI_NOT_READY 让调用方把顺序摆正，而不是悄悄少载一层字体。
**/

#include <Library/LvglLib.h>           /* 必须是第一条 LVGL include（门面头，见其注释） */

#include "Contract/LvglFont.h"
#include "Contract/FsOps.h"
#include "Contract/EfiMem.h"
#include "Contract/LogOps.h"
#include "Contract/LvglPort.h"

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>   /* INF 与 LvglPortLib/LvglInputLib 对齐；本文件不直接用 gBS */

#include "BakedFonts.h"

/* ============================================================================
 * 编译期配置（EasyEfiPkg.dec 为 leader 独占，故先走编译期宏，接线后可提升为 PCD）
 * ==========================================================================*/

/* Cfg->MaxTtfBytes == 0 时的默认上限：**32 MiB**（2026-12-02 实测后从 16 MiB 上调）。
   16 MiB 是拍脑袋的，实测下来会挡掉用户最可能拷进来的字体：
     NotoSansCJKsc-Regular.otf 16,437,364 B（15.67 MiB，勉强过）
     NotoSansCJKsc-Bold.otf    17,002,248 B（16.22 MiB，挡）
     NotoSansSC[-VF].ttf       17,772,300/17,773,244 B（16.95 MiB，挡）
     simsun.ttc                18,316,748 B（17.47 MiB，挡）
     msyh.ttc                  19,704,352 B（18.79 MiB，挡）
   32 MiB 仍然保住本来的防呆目的（吃光 UEFI 堆）：Windows 最大的 CJK 文件
   mingliub.ttc = 37,112,128 B（35.4 MiB）依旧被拒。参照系：4K 下 DIRECT 后备缓冲
   单份就要 31.6 MiB，所以 32 MiB 不是新增量级的开销。详见 docs/font-cjk-budget.md §3。 */
#define CJK_FONT_TTF_BYTES_DEFAULT  (32u * 1024u * 1024u)

/* 允许建 tiny_ttf 对象的字号区间。下限来自渲染质量与 stb 的行为：px 太小时
   scale 逼近 0，box_w/box_h 算成 0/1，行高与对齐全部失真；上限是堆/显存预算。
   越界请求一律**夹到区间内**并在 Status.NearestSize 标注——UI 传个 200 的标题字号，
   应该是"给你 128"，而不是"没有字体"。 */
#define CJK_FONT_PX_MIN  8u
#define CJK_FONT_PX_MAX  128u

/* CjkFontInit 的入参合法性上限（契约明文：字号 > 256 → EFI_INVALID_PARAMETER）。
   与上面的 CJK_FONT_PX_MAX 是两件事：256 意味着"调用方明显写错了"，
   128 意味着"本库最多给你这么大"。 */
#define CJK_FONT_PX_CONFIG_MAX  256u

/* simsun_16_cjk 的固有字号（③ 层，永远会写 NearestSize）。 */
#define CJK_FONT_SIMSUN_PX  16u

/* 烘焙档与请求字号的可接受偏差。烘焙位图只有几档硬编码字号（脚本默认 16/24），
   请求 20 而只有 16 档时位图放大不了、只能糊；偏差 ≤ 4px 时，糊的程度小于
   tiny_ttf 首帧抖动带来的视觉跳变，故仍用烘焙（确定性优先）。偏差更大且 TTF
   在位时让给 TTF 取精确字号。 */
#define CJK_FONT_BAKED_SLACK_PX  4u

/* CjkFontGetSized 的结果缓存项数。典型界面只用 3–6 种字号（正文/标题/状态栏/
   路径列/帮助行），8 项足够整屏不抖动；淘汰策略 LRU（LastUse 记逻辑 tick）。 */
#define CJK_FONT_RESULT_CACHE  8u

/* 每卷扫描的候选目录数（\EFI\Fonts 与兜底 \Fonts）。 */
#define CJK_FONT_SCAN_DIRS  2u

/* 降级链层数（与 CJK_FONT_SOURCE 的 ①~④ 对应，None 不参与）。 */
#define CJK_FONT_TIERS  4u

#define CJK_FONT_LOG_TAG  "LVGLF"

/* 契约里的字体句柄是 VOID*，实际类型是 const lv_font_t*（见 Contract/LvglFont.h）。
   经整数过一道，既显式表达"这里刻意丢掉 const"，也免掉工具链对 (void*)const T* 的
   限定符告警级别差异。 */
#define CJK_FONT_TO_VOID(FontPtr)  ((VOID *)(UINTN)(FontPtr))

/* ============================================================================
 * ① 烘焙层：产物探测（约定聚合头，见 README.md）
 * ==========================================================================*/

/*
 * 聚合头只做三件事：
 *   include <Library/LvglLib.h>  → lv_font_t / LV_FONT_DECLARE
 *   include "BakedFonts.h"       → CJK_BAKED_FONT 类型
 *   include "generated/baked-fonts.inc" → 脚本产物：声明各符号并**定义** gCjkBakedFonts[]
 * 探测不到时下面这张空表让 ① 层在编译期消失（表尾哨兵 PixelSize==0）。
 */
#if defined(__has_include)
# if __has_include("LvglFontCjkBaked.h")
#  include "LvglFontCjkBaked.h"
#  define CJK_FONT_BAKED_PRESENT  1
# elif __has_include("generated/LvglFontCjkBaked.h")
#  include "generated/LvglFontCjkBaked.h"
#  define CJK_FONT_BAKED_PRESENT  1
# endif
#endif

#ifndef CJK_FONT_BAKED_PRESENT
CONST CJK_BAKED_FONT  gCjkBakedFonts[] = {
  { 0, NULL, 0, 0 }
};
#endif

/* ============================================================================
 * 库内状态（单实例：整个固件会话只有一套字体装配）
 * ==========================================================================*/

typedef struct {
  UINT32           PixelSize;   /* 该槽当前渲染的字号 */
  const lv_font_t  *Font;       /* tiny_ttf 对象（LVGL 堆）；NULL = 空槽 */
  UINTN            LastUse;     /* LRU 逻辑 tick */
} CJK_TTF_SLOT;

typedef struct {
  UINT32            WantPx;     /* 缓存键：请求字号 */
  UINT32            UsedPx;     /* 实际给出字号（可能 ≠ WantPx） */
  const lv_font_t   *Font;      /* 不持有所有权（槽位/静态符号） */
  CJK_FONT_SOURCE   Source;
  UINTN             LastUse;
} CJK_RES_ENTRY;

STATIC struct {
  BOOLEAN          Ready;
  BOOLEAN          PreferBaked;
  UINT32           BodyPx;
  UINT32           TitlePx;
  UINTN            MaxTtfBytes;
  FS_OPS           *FsPrimary;      /* 借用，不 Destroy（FsOps 所有权裁决见契约头） */
  FS_OPS           *FsFallback;     /* 借用，同上 */
  UINT8            *TtfData;        /* AllocatePool，本库拥有 */
  UINTN            TtfBytes;
  CJK_FONT_SOURCE  ActiveSource;    /* 正文档实际命中的层 */
  CJK_FONT_SOURCE  BestAvailable;   /* 链上最高可用层（可能未被选中） */
  UINT32           NearestSize;     /* 最近一次 GetSized 的就近取档结果 */
  EFI_STATUS       LastError;       /* 链上最后一个失败码 */
  UINTN            BakedTierCount;
  UINTN            BakedGlyphCount; /* 各档 glyph_dsc 条数的最大值 */
  UINT32           BakedSizes[CJK_FONT_MAX_BAKED_TIERS];
  CJK_TTF_SLOT     Slots[CJK_FONT_MAX_TTF_SIZES];
  CJK_RES_ENTRY    Cache[CJK_FONT_RESULT_CACHE];
  UINTN            Tick;
  CHAR16           Location[CJK_FONT_PATH_CHARS_MAX];
  CHAR16           DisplayName[CJK_FONT_NAME_CHARS_MAX];
} mFont;

/* ============================================================================
 * 小工具
 * ==========================================================================*/

/**
  CHAR16 → CHAR8 的**有损**拷贝，仅用于日志。
  刻意不用 BaseLib 的 UnicodeStrToAsciiStrS：它对 >0x7F 的行为随实现而异，而字体
  文件名完全可能是中文；这里统一成 '?'，绝不 ASSERT、绝不越界。
**/
STATIC
VOID
CjkPathToAscii (
  IN  CONST CHAR16  *Src,
  OUT CHAR8         *Dst,
  IN  UINTN         DstChars
  )
{
  UINTN  i;

  if ((Src == NULL) || (Dst == NULL) || (DstChars == 0)) {
    return;
  }
  for (i = 0; (i + 1) < DstChars; i++) {
    CHAR16  c = Src[i];
    if (c == 0) {
      break;
    }
    Dst[i] = (c < 0x80) ? (CHAR8)c : '?';
  }
  Dst[i] = 0;
}

/** 扩展名是否等于 ExtLower（小写、不含点），大小写不敏感。 */
STATIC
BOOLEAN
CjkExtIs (
  IN CONST CHAR16  *Name,
  IN CONST CHAR8   *ExtLower
  )
{
  UINTN  Len;
  UINTN  ExtLen;
  UINTN  i;
  CHAR16 c;

  if ((Name == NULL) || (ExtLower == NULL)) {
    return FALSE;
  }
  Len    = StrLen (Name);
  // AsciiStrLen, not "StrLenAscii": the latter exists in neither MdePkg nor any
  // Contract header (grep across EasyEfiPkg finds this one use and no
  // declaration), so the module compiled only ever as an implicit function
  // declaration -- clang turns that into a hard error (ISO C99), which is how
  // it surfaced on the first real build, 2026-12-08. BaseLib.h is already
  // included above; AsciiStrLen is the MdePkg name and returns UINTN.
  ExtLen = (UINTN)(1 + AsciiStrLen (ExtLower));       /* 点 + 扩展名 */
  if (Len <= ExtLen) {
    return FALSE;
  }
  if (Name[Len - ExtLen] != L'.') {
    return FALSE;
  }
  for (i = 0; i + 1 < ExtLen; i++) {
    c = Name[Len - ExtLen + 1 + i];
    if ((c >= L'A') && (c <= L'Z')) {
      c = (CHAR16)(c - L'A' + L'a');
    }
    if ((CHAR8)c != ExtLower[i]) {
      return FALSE;
    }
  }
  return TRUE;
}

/** 取路径最后一段（'\' 与 '/' 都算分隔符）。空/纯分隔符 → NULL。 */
STATIC
CONST CHAR16 *
CjkBaseName (
  IN CONST CHAR16  *Path
  )
{
  UINTN  Len;
  UINTN  i;

  if ((Path == NULL) || (Path[0] == 0)) {
    return NULL;
  }
  Len = StrLen (Path);
  while ((Len > 0) && ((Path[Len - 1] == L'\\') || (Path[Len - 1] == L'/'))) {
    Len--;
  }
  if (Len == 0) {
    return NULL;
  }
  for (i = Len; i > 0; i--) {
    if ((Path[i - 1] == L'\\') || (Path[i - 1] == L'/')) {
      return &Path[i];
    }
  }
  return Path;
}

/**
  由文件名推导展示名：去扩展名、截到 CJK_FONT_NAME_CHARS_MAX-1。
  取舍：**不解析 TTF 的 name 表**拿真正的家族名（"Noto Sans SC"）。tiny_ttf 不导出
  name 表接口，要拿就得自己写一个 sfnt 目录 + platform/encoding 解码器，为 UI 里
  一行展示名引入字体二进制解析器不划算。文件名即用户自己的命名，够用。
**/
STATIC
VOID
CjkFillDisplayName (
  IN CONST CHAR16  *FileName
  )
{
  UINTN  i;

  ZeroMem (mFont.DisplayName, sizeof (mFont.DisplayName));
  if (FileName == NULL) {
    return;
  }
  for (i = 0; (i < (CJK_FONT_NAME_CHARS_MAX - 1)) && (FileName[i] != 0) && (FileName[i] != L'.'); i++) {
    mFont.DisplayName[i] = FileName[i];
  }
  mFont.DisplayName[i] = 0;
}

/** 把请求字号夹到本库支持的区间（对外语义：夹到边界 + NearestSize 标注）。 */
STATIC
UINT32
CjkClampPx (
  IN UINT32  Px
  )
{
  if (Px < CJK_FONT_PX_MIN) {
    return CJK_FONT_PX_MIN;
  }
  if (Px > CJK_FONT_PX_MAX) {
    return CJK_FONT_PX_MAX;
  }
  return Px;
}

/* ============================================================================
 * 烘焙表查询（BakedFonts.h 声明的两个库内函数在此实现）
 * ==========================================================================*/

/** 烘焙表档数（0 = 未生成产物）。表以 PixelSize==0 哨兵结尾，不设长度上限。 */
UINTN
CjkBakedCount (
  VOID
  )
{
  UINTN  n = 0;

  while (gCjkBakedFonts[n].PixelSize != 0) {
    n++;
  }
  return n;
}

/**
  最接近 WantPx 的一档；|差| 并列时取**较小**字号（布局只会变小，不会撑爆面板）。
  @return 表项指针；空表返回 NULL
**/
CONST CJK_BAKED_FONT *
CjkBakedFind (
  IN UINT32  WantPx
  )
{
  CONST CJK_BAKED_FONT  *Best = NULL;
  UINTN                 i;

  for (i = 0; gCjkBakedFonts[i].PixelSize != 0; i++) {
    UINTN  want = WantPx;
    UINTN  have = gCjkBakedFonts[i].PixelSize;
    UINTN  diff = (have > want) ? (have - want) : (want - have);
    UINTN  bdiff;

    if (Best == NULL) {
      Best = &gCjkBakedFonts[i];
      continue;
    }
    bdiff = (Best->PixelSize > want) ? (Best->PixelSize - want) : (want - Best->PixelSize);
    if ((diff < bdiff) || ((diff == bdiff) && (have < Best->PixelSize))) {
      Best = &gCjkBakedFonts[i];
    }
  }
  return Best;
}

/* ============================================================================
 * ② 层内部：tiny_ttf 字号槽（LRU）
 * ==========================================================================*/

/**
  结果缓存里凡指向该字体对象的条目全部作废。
  **必须**在 lv_tiny_ttf_destroy 之前调用：缓存存的是裸指针，槽位被淘汰后指针即
  悬垂，下一帧绘制直接踩已释放的 LVGL 堆。
**/
STATIC
VOID
CjkCachePurgeFont (
  IN CONST VOID  *Font
  )
{
  UINTN  i;

  if (Font == NULL) {
    return;
  }
  for (i = 0; i < CJK_FONT_RESULT_CACHE; i++) {
    if (mFont.Cache[i].Font == (CONST lv_font_t *)Font) {
      ZeroMem (&mFont.Cache[i], sizeof (mFont.Cache[i]));
    }
  }
}

/** 销毁全部 tiny_ttf 对象（不动 TtfData —— 释放顺序由调用方保证）。 */
STATIC
VOID
CjkSlotsDestroyAll (
  VOID
  )
{
  UINTN  i;

  for (i = 0; i < CJK_FONT_MAX_TTF_SIZES; i++) {
    if (mFont.Slots[i].Font != NULL) {
#if LV_USE_TINY_TTF
      CjkCachePurgeFont (mFont.Slots[i].Font);
      lv_tiny_ttf_destroy ((lv_font_t *)mFont.Slots[i].Font);
#endif
      mFont.Slots[i].Font = NULL;
    }
    mFont.Slots[i].PixelSize = 0;
    mFont.Slots[i].LastUse   = 0;
  }
}

/**
  取（或建）一个 Px 字号的 tiny_ttf 字体。
  淘汰策略：**LRU（最近最少使用）**。理由——
    - UI 字号高度稳定（一屏就那几种），FIFO/LFU 都可能把正在用的正文档踢掉；
    - 淘汰的代价是 destroy + create，即该字号下次首帧要重新缓存字形；
      CJK_FONT_RESULT_CACHE 已把"每帧重复请求同一字号"挡在缓存层，
      所以只有"来回切 >CJK_FONT_MAX_TTF_SIZES 种字号"才会真的触发重建。
  共享一份镜像：每个槽都用同一个 mFont.TtfData（create_data 只记指针不拷贝），
  4 个字号 = 1 份字体内存 + 4 份字形缓存，这是 UEFI 堆能承受的前提。
**/
STATIC
EFI_STATUS
CjkSlotAcquire (
  IN  UINT32            Px,
  OUT CONST lv_font_t   **Out
  )
{
  UINTN  i;
  UINTN  victim   = 0;
  UINTN  oldest   = (UINTN)-1;
  INTN   freeSlot = -1;

  *Out = NULL;
  if ((mFont.TtfData == NULL) || (mFont.TtfBytes == 0)) {
    return EFI_NOT_FOUND;                /* 没有 TTF 镜像：本层不适用 */
  }

  for (i = 0; i < CJK_FONT_MAX_TTF_SIZES; i++) {
    if ((mFont.Slots[i].Font != NULL) && (mFont.Slots[i].PixelSize == Px)) {
      mFont.Slots[i].LastUse = ++mFont.Tick;
      *Out = mFont.Slots[i].Font;
      return EFI_SUCCESS;
    }
    if ((mFont.Slots[i].Font == NULL) && (freeSlot < 0)) {
      freeSlot = (INTN)i;
    }
    if ((mFont.Slots[i].Font != NULL) && (mFont.Slots[i].LastUse < oldest)) {
      oldest = mFont.Slots[i].LastUse;
      victim = i;
    }
  }

#if !LV_USE_TINY_TTF
  (VOID)i;
  (VOID)victim;
  (VOID)freeSlot;
  mFont.LastError = EFI_UNSUPPORTED;     /* lv_conf.h 关掉了 tiny_ttf（当前配置不会） */
  return EFI_UNSUPPORTED;
#else
  if (freeSlot < 0) {
    /* 槽位全满：先清缓存再 destroy（顺序不可换，见 CjkCachePurgeFont 注释） */
    CjkCachePurgeFont (mFont.Slots[victim].Font);
    lv_tiny_ttf_destroy ((lv_font_t *)mFont.Slots[victim].Font);
    mFont.Slots[victim].Font      = NULL;
    mFont.Slots[victim].PixelSize = 0;
    i = victim;
  } else {
    i = (UINTN)freeSlot;
  }

  {
    lv_font_t  *f;

    f = lv_tiny_ttf_create_data_ex (
          mFont.TtfData,
          mFont.TtfBytes,
          (int32_t)Px,
          LV_FONT_KERNING_NONE,              /* CJK 近等宽，kerning 表查了也白查 */
          LV_TINY_TTF_CACHE_GLYPH_CNT
          );
    if (f == NULL) {
      mFont.LastError = EFI_OUT_OF_RESOURCES;
      return EFI_OUT_OF_RESOURCES;
    }
    mFont.Slots[i].Font      = f;
    mFont.Slots[i].PixelSize = Px;
    mFont.Slots[i].LastUse   = ++mFont.Tick;
    *Out = f;
    return EFI_SUCCESS;
  }
#endif
}

/* ============================================================================
 * 四层各自的取字体实现（UsedPx 一律输出"实际字号"，供 NearestSize 判定）
 * ==========================================================================*/

STATIC
EFI_STATUS
CjkTierBaked (
  IN  UINT32           WantPx,
  OUT CONST lv_font_t  **Out,
  OUT UINT32           *UsedPx
  )
{
  CONST CJK_BAKED_FONT  *b = CjkBakedFind (WantPx);

  *Out = NULL;
  if ((b == NULL) || (b->Font == NULL) || (b->PixelSize == 0)) {
    return EFI_NOT_FOUND;
  }
  *Out     = (CONST lv_font_t *)b->Font;
  *UsedPx  = b->PixelSize;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
CjkTierTtf (
  IN  UINT32           WantPx,
  OUT CONST lv_font_t  **Out,
  OUT UINT32           *UsedPx
  )
{
  EFI_STATUS  st;

  *Out = NULL;
  if (mFont.TtfData == NULL) {
    return EFI_NOT_FOUND;
  }
  st = CjkSlotAcquire (WantPx, Out);
  if (EFI_ERROR (st) || (*Out == NULL)) {
    *Out = NULL;
    if (!EFI_ERROR (st)) {
      mFont.LastError = EFI_NOT_FOUND;
    }
    return EFI_NOT_FOUND;                /* st 已由 CjkSlotAcquire 记进 LastError */
  }
  *UsedPx = WantPx;                      /* TTF 任意字号精确命中 */
  return EFI_SUCCESS;
}

/** ③ LVGL 自带 simsun_16_cjk（固定 16px：任何请求都会标 NearestSize）。 */
STATIC
EFI_STATUS
CjkTierSimsun (
  IN  UINT32           WantPx,
  OUT CONST lv_font_t  **Out,
  OUT UINT32           *UsedPx
  )
{
  (VOID)WantPx;
  *Out = NULL;
#if LV_FONT_SIMSUN_16_CJK
  *Out    = &lv_font_simsun_16_cjk;
  *UsedPx = CJK_FONT_SIMSUN_PX;
  return EFI_SUCCESS;
#else
  return EFI_NOT_FOUND;
#endif
}

/** ④ 纯 ASCII：在已编译进 LvglLib 的位图字体里挑高度最接近的一档。 */
STATIC
EFI_STATUS
CjkTierAscii (
  IN  UINT32           WantPx,
  OUT CONST lv_font_t  **Out,
  OUT UINT32           *UsedPx
  )
{
  *Out = NULL;

#if LV_FONT_MONTSERRAT_16
  if ((WantPx >= 16) || (LV_FONT_MONTSERRAT_14 == 0)) {
    *Out    = &lv_font_montserrat_16;
    *UsedPx = 16;
    return EFI_SUCCESS;
  }
#endif
#if LV_FONT_MONTSERRAT_14
  *Out    = &lv_font_montserrat_14;
  *UsedPx = 14;
  return EFI_SUCCESS;
#endif
#if LV_FONT_UNSCII_16
  *Out    = &lv_font_unscii_16;
  *UsedPx = 16;
  return EFI_SUCCESS;
#endif
  return EFI_NOT_FOUND;                  /* lv_conf.h 把 ASCII 字体也关了 */
}

/* ============================================================================
 * 链解析（唯一的降级决策点；被 Init 预热与 GetSized 未命中时调用）
 * ==========================================================================*/

/* 两种链序（PreferBakedFirst）。静态表避免每次调用栈上初始化。 */
STATIC CONST CJK_FONT_SOURCE  mOrderBakedFirst[CJK_FONT_TIERS] = {
  CjkFontSourceBaked, CjkFontSourceTtf, CjkFontSourceLvglSimsun, CjkFontSourceAscii
};
STATIC CONST CJK_FONT_SOURCE  mOrderTtfFirst[CJK_FONT_TIERS] = {
  CjkFontSourceTtf, CjkFontSourceBaked, CjkFontSourceLvglSimsun, CjkFontSourceAscii
};

/**
  按当前偏好顺序解析一个字号（WantPx 须已夹好）。
  @retval EFI_SUCCESS    *Out、*UsedPx、*Src 有效
  @retval EFI_NOT_FOUND  四层全空（仅 lv_conf.h 把字体开关全关时可能）
**/
STATIC
EFI_STATUS
CjkResolve (
  IN  UINT32           WantPx,
  OUT CONST lv_font_t  **Out,
  OUT UINT32           *UsedPx,
  OUT CJK_FONT_SOURCE  *Src
  )
{
  CONST CJK_FONT_SOURCE  *Order;
  UINTN                  i;

  Order = mFont.PreferBaked ? mOrderBakedFirst : mOrderTtfFirst;

  *Out  = NULL;
  *UsedPx = WantPx;

  for (i = 0; i < CJK_FONT_TIERS; i++) {
    CONST lv_font_t  *f   = NULL;
    UINT32           used = WantPx;
    EFI_STATUS       st;

    switch (Order[i]) {
      case CjkFontSourceBaked:
        st = CjkTierBaked (WantPx, &f, &used);
        if (!EFI_ERROR (st) && (mFont.TtfData != NULL)) {
          UINTN  diff = (used > WantPx) ? (used - WantPx) : (WantPx - used);
          if (diff > CJK_FONT_BAKED_SLACK_PX) {
            st = EFI_NOT_FOUND;          /* 能用但太糊，且 TTF 能精确命中 → 让位 */
            f  = NULL;
          }
        }
        break;
      case CjkFontSourceTtf:
        st = CjkTierTtf (WantPx, &f, &used);
        break;
      case CjkFontSourceLvglSimsun:
        st = CjkTierSimsun (WantPx, &f, &used);
        break;
      default:
        st = CjkTierAscii (WantPx, &f, &used);
        break;
    }

    if (!EFI_ERROR (st) && (f != NULL)) {
      *Out    = f;
      *UsedPx = used;
      *Src    = Order[i];
      return EFI_SUCCESS;
    }
  }

  mFont.LastError = EFI_NOT_FOUND;
  return EFI_NOT_FOUND;
}

/** 结果缓存写入（LRU 淘汰；缓存项不持有所有权，淘汰时无需释放）。 */
STATIC
VOID
CjkCachePut (
  IN UINT32           WantPx,
  IN CONST lv_font_t  *Font,
  IN UINT32           UsedPx,
  IN CJK_FONT_SOURCE  Src
  )
{
  UINTN  i;
  UINTN  victim = 0;
  UINTN  oldest = (UINTN)-1;

  for (i = 0; i < CJK_FONT_RESULT_CACHE; i++) {
    if (mFont.Cache[i].Font == NULL) {
      victim = i;
      break;
    }
    if (mFont.Cache[i].LastUse < oldest) {
      oldest = mFont.Cache[i].LastUse;
      victim = i;
    }
  }
  mFont.Cache[victim].WantPx  = WantPx;
  mFont.Cache[victim].Font    = Font;
  mFont.Cache[victim].UsedPx  = UsedPx;
  mFont.Cache[victim].Source  = Src;
  mFont.Cache[victim].LastUse = ++mFont.Tick;
}

/**
  链解析 + 结果缓存，CjkFontGetSized/GetDefault/GetTitle 的公共内核。
  **热路径**：不加日志，不做与缓存/槽位无关的分配。
  @param RawPx  调用方的原始请求：0 = 正文档；越界会被**夹到 [8,128]**后再解析
                （不报错：UI 传 200 想要的是"尽量大"，不是"没有字体"）
  @param Src    可 NULL：命中的层（GetDefault 用它刷新 ActiveSource）
  NearestSize 按原始请求判定，所以"要 200 给 128"与"要 20 只有 16 档"都会被如实标注。
**/
STATIC
EFI_STATUS
CjkFontAcquire (
  IN  UINT32         RawPx,
  OUT CONST lv_font_t **Out,
  OUT CJK_FONT_SOURCE *Src
  )
{
  UINTN            i;
  UINT32           req  = (RawPx == 0) ? mFont.BodyPx : RawPx;   /* 0 = 正文档 */
  UINT32           want = CjkClampPx (req);
  CONST lv_font_t  *f   = NULL;
  UINT32           used = want;
  CJK_FONT_SOURCE  src  = CjkFontSourceNone;
  EFI_STATUS       st;

  mFont.Tick++;
  for (i = 0; i < CJK_FONT_RESULT_CACHE; i++) {
    if ((mFont.Cache[i].Font != NULL) && (mFont.Cache[i].WantPx == want)) {
      mFont.Cache[i].LastUse = mFont.Tick;
      /* NearestSize 按**调用方原始请求**判定（要 200 而只给 128 也得如实标注），
         而不是按夹取后的 want */
      mFont.NearestSize = (mFont.Cache[i].UsedPx != req) ? mFont.Cache[i].UsedPx : 0;
      if (Src != NULL) {
        *Src = mFont.Cache[i].Source;
      }
      *Out = mFont.Cache[i].Font;
      return EFI_SUCCESS;
    }
  }

  st = CjkResolve (want, &f, &used, &src);
  if (EFI_ERROR (st) || (f == NULL)) {
    *Out = NULL;
    return EFI_NOT_FOUND;
  }
  CjkCachePut (want, f, used, src);
  mFont.NearestSize = (used != req) ? used : 0;
  if (Src != NULL) {
    *Src = src;
  }
  *Out = f;
  return EFI_SUCCESS;
}

/* ============================================================================
 * ② 层：外置字体读入与扫盘
 * ==========================================================================*/

/* Info 不报尺寸时的测长/扩容步长。256 KiB：一次 SFS 读在本项目实测是亚毫秒级，
   步长再小就变成"读几百次小块"的 IO 放大；再大则在 4 MiB 的小字体上浪费池。 */
#define CJK_FONT_IO_STEP  (256u * 1024u)

/**
  Fs->Info 不给尺寸（Size 恒 0，个别后端的行为）时的**测长通道**。
  为什么不能直接用"边读边 realloc"：那会让峰值内存 = 2× 文件大小，而且
  32 MiB 预算下要做约 2 GiB 的 CopyMem（128 次 realloc）——在 UEFI 上是分钟级
  卡顿，比读盘本身慢两个数量级。这里用固定 256 KiB 暂存走一遍只计数，
  代价是多读一遍文件（ESP FAT32 上 16 MiB ≈ 亚秒级），换到的是
  **峰值 = 实际尺寸 + 256 KiB**，与 Info 正常时报到的一模一样。
  @retval EFI_SUCCESS            *OutBytes = 文件字节数（<= MaxBytes）
  @retval EFI_SECURITY_VIOLATION 实际字节数超过 MaxBytes（上限防呆仍然生效）
  @retval 其他                   打开/读失败，原样返回
**/
STATIC
EFI_STATUS
CjkMeasureFile (
  IN  FS_OPS       *Fs,
  IN  CONST CHAR16 *Path,
  IN  UINTN        MaxBytes,
  OUT UINTN        *OutBytes
  )
{
  EFI_STATUS  st;
  FS_HANDLE   *h     = NULL;
  UINT8       *probe = NULL;
  UINTN       total  = 0;

  *OutBytes = 0;

  probe = AllocatePool (CJK_FONT_IO_STEP);
  if (probe == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  st = Fs->Open (Fs, Path, FS_MODE_READ, &h);
  if (EFI_ERROR (st)) {
    if (h != NULL) {
      Fs->Close (Fs, h);
    }
    FreePool (probe);
    return st;
  }
  if (h == NULL) {
    FreePool (probe);
    return EFI_DEVICE_ERROR;
  }

  for (;;) {
    UINTN  want = CJK_FONT_IO_STEP;

    st = Fs->Read (Fs, h, probe, &want);
    if (EFI_ERROR (st)) {
      Fs->Close (Fs, h);
      FreePool (probe);
      return st;
    }
    if (want == 0) {
      break;                             /* EOF（FsOps 约定：出参 0 = 读到尾） */
    }
    total += want;
    if (total > MaxBytes) {              /* 边量边防呆：超大文件不陪它跑完 */
      Fs->Close (Fs, h);
      FreePool (probe);
      return EFI_SECURITY_VIOLATION;
    }
  }

  Fs->Close (Fs, h);
  FreePool (probe);
  *OutBytes = total;
  return EFI_SUCCESS;
}

/**
  整份读一个文件到池内存（调用方 FreePool）。
  先 Fs->Info 拿尺寸：省掉边读边 realloc，也顺带完成存在性探测与上限防呆。
  Info 报 0（某些后端不填尺寸）时走 CjkMeasureFile 先量长度，**不**用 realloc 猜。
  >2 GiB：FS_ENTRY.Size 是 UINT64，与 UINTN 的 MaxBytes 比较按 64 位做，
  超过上限即在 Info 阶段返回 EFI_SECURITY_VIOLATION，绝不做 (UINTN) 截断后再比。
  目录：Info 报 IsDir → EFI_UNSUPPORTED（"Fonts.ttf" 是个目录这种现场情形）。
  @retval EFI_SUCCESS            *OutData、*OutLen 有效
  @retval EFI_NOT_FOUND          路径不存在
  @retval EFI_UNSUPPORTED        是目录，或实测/实读不足 16 B（连 sfnt 头都放不下）
  @retval EFI_SECURITY_VIOLATION 存在但超过 MaxBytes（与"读不到"区分开，便于文案）
  @retval 其他                   打开/读失败
**/
STATIC
EFI_STATUS
CjkReadWholeFile (
  IN  FS_OPS       *Fs,
  IN  CONST CHAR16 *Path,
  IN  UINTN        MaxBytes,
  OUT UINT8        **OutData,
  OUT UINTN        *OutLen
  )
{
  EFI_STATUS  st;
  FS_HANDLE   *h = NULL;
  UINT8       *buf = NULL;
  FS_ENTRY    info;
  UINTN       cap = 0;
  UINTN       got = 0;

  if ((Fs == NULL) || (Path == NULL) || (OutData == NULL) || (OutLen == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  *OutData = NULL;
  *OutLen  = 0;

  if (MaxBytes < 4096) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (&info, sizeof (info));
  st = Fs->Info (Fs, Path, &info);
  if (EFI_ERROR (st)) {
    return st;
  }
  if (info.IsDir) {
    return EFI_UNSUPPORTED;              /* 目录名撞上了字体名（例如某人的 Fonts.ttf/） */
  }
  if (info.Size > MaxBytes) {
    return EFI_SECURITY_VIOLATION;
  }
  if (info.Size == 0) {                  /* 尺寸未知：量一遍，别拿 realloc 猜 */
    UINTN  measured = 0;

    st = CjkMeasureFile (Fs, Path, MaxBytes, &measured);
    if (EFI_ERROR (st)) {
      return st;                         /* 含 EFI_SECURITY_VIOLATION：上限防呆一致 */
    }
    if (measured < 16) {
      return EFI_UNSUPPORTED;            /* 空文件/只卷标桩：不是字体，直接不试 */
    }
    info.Size = (UINT64)measured;
  }

  st = Fs->Open (Fs, Path, FS_MODE_READ, &h);
  if (EFI_ERROR (st)) {
    if (h != NULL) {                     /* 后端"失败但给了句柄"时不泄漏 */
      Fs->Close (Fs, h);
    }
    return st;
  }
  if (h == NULL) {
    return EFI_DEVICE_ERROR;
  }

  cap = (UINTN)info.Size;
  if (cap > MaxBytes) {
    cap = MaxBytes;
  }
  buf = AllocatePool (cap);
  if (buf == NULL) {
    Fs->Close (Fs, h);
    return EFI_OUT_OF_RESOURCES;
  }

  for (;;) {
    UINTN  want = cap - got;

    if (want == 0) {
      /* 只有在"Info 报的尺寸比实际小"（文件正被写/后端不准）时才会走到这里：
         正常路径上面已经把尺寸钉准了，所以这不是主通道，**不要**把它当默认策略
         ——靠它读大文件会退化成 2× 峰值 + 平方级拷贝（见 CjkMeasureFile 注释）。 */
      UINTN   ncap = cap + CJK_FONT_IO_STEP;
      UINT8   *nb;

      if (ncap > MaxBytes) {
        ncap = MaxBytes;
      }
      if (ncap <= cap) {                 /* 实际比声明尺寸大且已顶到上限 */
        FreePool (buf);
        Fs->Close (Fs, h);
        return EFI_SECURITY_VIOLATION;
      }
      nb = AllocatePool (ncap);
      if (nb == NULL) {
        FreePool (buf);
        Fs->Close (Fs, h);
        return EFI_OUT_OF_RESOURCES;
      }
      CopyMem (nb, buf, got);
      FreePool (buf);
      buf  = nb;
      cap  = ncap;
      want = cap - got;
    }

    st = Fs->Read (Fs, h, buf + got, &want);
    if (EFI_ERROR (st)) {
      FreePool (buf);
      Fs->Close (Fs, h);
      return st;
    }
    if (want == 0) {
      break;                             /* EOF（FsOps 约定：出参 0 = 读到尾） */
    }
    got += want;
    if (got >= MaxBytes) {
      break;                             /* 顶到上限，停止读取（尺寸防呆生效） */
    }
  }

  Fs->Close (Fs, h);

  if (got < 16) {                        /* 连最小 sfnt 头都装不下 → 垃圾文件 */
    FreePool (buf);
    return EFI_UNSUPPORTED;
  }
  *OutData = buf;
  *OutLen  = got;
  return EFI_SUCCESS;
}

/**
  粗筛字体魔数，避免把明显不是字体的文件喂给 stb（那会在 LVGL 侧刷 LV_LOG_ERROR，
  还白建一次 cache 对象）。接受：00 01 00 00（TTF）/ OTTO（CFF）/ true（Apple）/
  ttcf（TrueType 集合，stbtt_GetFontOffsetForIndex(…,0) 只取第 0 面）。
**/
STATIC
BOOLEAN
CjkLooksLikeFont (
  IN CONST UINT8  *Data,
  IN UINTN        Len
  )
{
  if ((Data == NULL) || (Len < 4)) {
    return FALSE;
  }
  if ((Data[0] == 0x00) && (Data[1] == 0x01) && (Data[2] == 0x00) && (Data[3] == 0x01)) {
    return TRUE;
  }
  if ((Data[0] == 'O') && (Data[1] == 'T') && (Data[2] == 'T') && (Data[3] == 'O')) {
    return TRUE;
  }
  if ((Data[0] == 't') && (Data[1] == 'r') && (Data[2] == 'u') && (Data[3] == 'e')) {
    return TRUE;
  }
  if ((Data[0] == 't') && (Data[1] == 't') && (Data[2] == 'c') && (Data[3] == 'f')) {
    return TRUE;
  }
  return FALSE;
}

/**
  用小字号 + 极小缓存（8 项）试建一次，确认 stb 能解析这份镜像，随即销毁。
  为什么必须探测：坏字体如果留到绘制期才暴露，症状是"中文全是方框"，
  用户无法区分"字体文件坏了"和"这个字库里没这个字"。
  （8 项缓存 → 只分配几 KB，不会为一次校验吃掉 LV_TINY_TTF_CACHE_GLYPH_CNT 的量。）
**/
STATIC
BOOLEAN
CjkProbeTtf (
  IN CONST UINT8  *Data,
  IN UINTN        Len
  )
{
#if LV_USE_TINY_TTF
  lv_font_t  *f;

  f = lv_tiny_ttf_create_data_ex (Data, Len, 12, LV_FONT_KERNING_NONE, 8);
  if (f == NULL) {
    return FALSE;
  }
  lv_tiny_ttf_destroy (f);
  return TRUE;
#else
  (VOID)Data;
  (VOID)Len;
  return FALSE;
#endif
}

/** 提交一份已验证的镜像到状态（Location/DisplayName 一并填）。 */
STATIC
VOID
CjkAdoptTtf (
  IN UINT8        *Data,
  IN UINTN        Len,
  IN CONST CHAR16 *VolTag,
  IN CONST CHAR16 *Path
  )
{
  mFont.TtfData  = Data;
  mFont.TtfBytes = Len;
  UnicodeSPrint (mFont.Location, sizeof (mFont.Location), U16("%s:%s"), VolTag, Path);
  CjkFillDisplayName (CjkBaseName (Path));
}

/**
  大小写不敏感的 CHAR16 名字比较（只折叠 ASCII A-Z，与 CjkExtIs 同一口径，
  不引 Locale/unicode 折叠表）。存在的理由只有一个：FAT32 固件经常把目录项
  返回成大写（SIMHEI.TTF），而 CJK_FONT_FILE_PREFERRED 是小写常量——拿
  EfiStrCmp 精确比会让"约定名已经读过、目录扫描别再重读一遍"这块挡板静默
  失效。失效不影响正确性（后面照样会判它坏文件），但白吃一次整份读，
  在 16 MiB 字体上是几十到几百毫秒的可见卡顿，正是本模块最想省掉的开销。
**/
STATIC
BOOLEAN
CjkNameSameIgnoringCase (
  IN CONST CHAR16  *A,
  IN CONST CHAR16  *B
  )
{
  UINTN   i;
  CHAR16  Ca;
  CHAR16  Cb;

  if ((A == NULL) || (B == NULL)) {
    return FALSE;
  }

  for (i = 0; ; i++) {
    Ca = A[i];
    Cb = B[i];

    if ((Ca >= L'A') && (Ca <= L'Z')) {
      Ca = (CHAR16)(Ca - L'A' + L'a');
    }

    if ((Cb >= L'A') && (Cb <= L'Z')) {
      Cb = (CHAR16)(Cb - L'A' + L'a');
    }

    if (Ca != Cb) {
      return FALSE;
    }

    if (Ca == 0) {
      return TRUE;
    }
  }
}

/**
  把"看到但没用上的文件"写进 Status.Location（可诊断性的最低要求：没有这条，
  用户只能看到"没有中文"，无法知道是自己没放文件、放错格式、还是放到别卷）。
  只记第一次命中 —— 扫描序（卷 × 目录 × 名序）固定，所以报告可复现；
  真正 adopt 成功的文件由 CjkAdoptTtf 覆盖，超标分支由调用点直接覆盖。
  DisplayName 刻意不动：它表示"当前生效字体的展示名"，不是"某个看过的文件"。
**/
STATIC
VOID
CjkNoteRejected (
  IN CONST CHAR16  *VolTag,
  IN CONST CHAR16  *Path
  )
{
  if (mFont.Location[0] != 0) {
    return;
  }
  UnicodeSPrint (mFont.Location, sizeof (mFont.Location), U16("%s:%s"), VolTag, Path);
}

/**
  在单个卷上按 目录 ×（约定名 → 目录扫描）顺序找一个可用字体并读入。
  @param VolTag  诊断标签（U16("ESP") / U16("P3")），也是 Status.Location 的前缀
  @retval EFI_SUCCESS            已载入（mFont.Ttf* 有效）
  @retval EFI_SECURITY_VIOLATION 找到但超过 MaxTtfBytes（Location 已指向它）
  @retval EFI_NOT_FOUND          该卷没有候选
**/
STATIC
EFI_STATUS
CjkScanVolume (
  IN FS_OPS       *Fs,
  IN CONST CHAR16 *VolTag,
  IN CONST CHAR16 *Dirs[CJK_FONT_SCAN_DIRS]
  )
{
  EFI_STATUS  st;
  UINTN       d;
  UINTN       i;

  if ((Fs == NULL) || (VolTag == NULL) || (Dirs == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  for (d = 0; d < CJK_FONT_SCAN_DIRS; d++) {
    CHAR16  Path[CJK_FONT_PATH_CHARS_MAX];
    UINT8   *Data = NULL;
    UINTN   Len = 0;
    BOOLEAN PreferredBad = FALSE;

    if ((StrLen (Dirs[d]) + StrLen (CJK_FONT_FILE_PREFERRED) + 2) >= CJK_FONT_PATH_CHARS_MAX) {
      continue;                          /* 拼不进缓冲：跳过而不是让 SPrint 截出怪路径 */
    }

    /* 1) 约定名优先：用户只需记住一个文件名，且结果与目录内容无关（确定性） */
    UnicodeSPrint (Path, sizeof (Path), U16("%s\\%s"), Dirs[d], CJK_FONT_FILE_PREFERRED);
    st = CjkReadWholeFile (Fs, Path, mFont.MaxTtfBytes, &Data, &Len);
    if (st == EFI_SECURITY_VIOLATION) {
      /* 文件在但超标 —— 这是"用户放错了字体"的明确事实，记下来并**停止本卷扫描**：
         继续找只会反复吃掉 IO 并且把 simsun.ttc 换成另一个同样超标的文件 */
      mFont.LastError = st;
      UnicodeSPrint (mFont.Location, sizeof (mFont.Location), U16("%s:%s"), VolTag, Path);
      CjkFillDisplayName (CjkBaseName (Path));
      return st;
    }
    if (!EFI_ERROR (st)) {
      if (!CjkLooksLikeFont (Data, Len) || !CjkProbeTtf (Data, Len)) {
        mFont.LastError = EFI_UNSUPPORTED;
        CjkNoteRejected (VolTag, Path);
        FreePool (Data);
        PreferredBad = TRUE;               /* 别再在目录扫描里重读同一个坏文件 */
      } else {
        CjkAdoptTtf (Data, Len, VolTag, Path);
        return EFI_SUCCESS;
      }
    }

    /* 2) 目录扫描：约定名不在时，取该目录里**名字序第一个** .ttf/.otf
       （FsOps 契约保证 Enum 已按名排序 → 与用户在文件管理器里看到的顺序一致）。
       刻意不收 .ttc：集合只有第 0 面可用、体积普遍超 MaxTtfBytes，
       而且本镜像明确禁止再分发 simsun.ttc（见 gen-cjk-font.sh 头注释）。 */
    {
      FS_ENTRY  *Entries = NULL;
      UINTN     Count = 0;

      if (EFI_ERROR (Fs->Enum (Fs, Dirs[d], &Entries, &Count))) {
        continue;                        /* 目录不存在（出厂态）不算失败 */
      }
      for (i = 0; i < Count; i++) {
        if (Entries[i].IsDir) {
          continue;
        }
        if (!CjkExtIs (Entries[i].Name, "ttf") && !CjkExtIs (Entries[i].Name, "otf")) {
          continue;
        }
        if (PreferredBad && CjkNameSameIgnoringCase (Entries[i].Name, CJK_FONT_FILE_PREFERRED)) {
          continue;                      /* 上面已整份读过一次并判为坏文件，别再吃一遍 IO */
        }
        if ((StrLen (Dirs[d]) + StrLen (Entries[i].Name) + 2) >= CJK_FONT_PATH_CHARS_MAX) {
          continue;                      /* 名字太长拼不进 Location：跳过，不 ASSERT */
        }
        UnicodeSPrint (Path, sizeof (Path), U16("%s\\%s"), Dirs[d], Entries[i].Name);
        st = CjkReadWholeFile (Fs, Path, mFont.MaxTtfBytes, &Data, &Len);
        if (st == EFI_SECURITY_VIOLATION) {
          mFont.LastError = st;
          UnicodeSPrint (mFont.Location, sizeof (mFont.Location), U16("%s:%s"), VolTag, Path);
          CjkFillDisplayName (CjkBaseName (Path));
          MemFree (Entries);
          return st;
        }
        if (EFI_ERROR (st)) {
          continue;
        }
        if (!CjkLooksLikeFont (Data, Len) || !CjkProbeTtf (Data, Len)) {
          mFont.LastError = EFI_UNSUPPORTED;
          CjkNoteRejected (VolTag, Path);
          FreePool (Data);
          continue;
        }
        CjkAdoptTtf (Data, Len, VolTag, Path);
        MemFree (Entries);               /* Enum 数组是 callee 分配（MemAlloc）→ MemFree */
        return EFI_SUCCESS;
      }
      MemFree (Entries);
    }
  }

  return EFI_NOT_FOUND;
}

/**
  扫两份卷：ESP 先（FAT32，不依赖 ntfs-3g 驱动）、P3 后。
  所有失败都只反映在 mFont.LastError/Location 里，**不向上报错**——
  出厂镜像的 P3 上本来就没有字体文件。
**/
STATIC
VOID
CjkScanAllVolumes (
  VOID
  )
{
  CONST CHAR16  *EspDirs[CJK_FONT_SCAN_DIRS];
  CONST CHAR16  *P3Dirs[CJK_FONT_SCAN_DIRS];

  if ((mFont.FsFallback == NULL) && (mFont.FsPrimary == NULL)) {
    return;                              /* Cfg 没给卷 = 明确不扫盘 */
  }
  /* 契约里 DIR_ESP 与 DIR_P3 同值（\EFI\Fonts），但两卷各自取用：将来任一改动
     （比如 P3 换成 .easyefi\fonts）都不需要重排循环 */
  EspDirs[0] = CJK_FONT_DIR_ESP;
  EspDirs[1] = CJK_FONT_DIR_LEGACY;
  P3Dirs[0]  = CJK_FONT_DIR_P3;
  P3Dirs[1]  = CJK_FONT_DIR_LEGACY;

  /* ESP 先：FAT32 只依赖固件自带的 SimpleFileSystem，ntfs-3g 不在位时也能命中 */
  if ((mFont.TtfData == NULL) && (mFont.FsFallback != NULL)) {
    (VOID)CjkScanVolume (mFont.FsFallback, U16("ESP"), EspDirs);
  }
  if ((mFont.TtfData == NULL) && (mFont.FsPrimary != NULL)) {
    (VOID)CjkScanVolume (mFont.FsPrimary, U16("P3"), P3Dirs);
  }
}

/* ============================================================================
 * 装配 / 拆解（Init 与 Reload 共用）
 * ==========================================================================*/

/**
  释放本库建立的一切（字体对象 → 镜像 → 状态）。幂等。
  顺序铁律：先 destroy tiny_ttf 对象（它们引用 TtfData），后 FreePool 镜像。
  反过来 = 字体对象指向已释放内存，下一次 lv_label 重绘即 UAF。
**/
STATIC
VOID
CjkTeardown (
  IN BOOLEAN  LogIt
  )
{
  UINTN  WasBytes = mFont.TtfBytes;
  CHAR8  Asic[CJK_FONT_PATH_CHARS_MAX + 8];

  CjkSlotsDestroyAll ();
  ZeroMem (mFont.Cache, sizeof (mFont.Cache));

  if (mFont.TtfData != NULL) {
    FreePool (mFont.TtfData);
    mFont.TtfData = NULL;
  }
  mFont.TtfBytes = 0;

  if (LogIt) {
    CjkPathToAscii (mFont.Location, Asic, sizeof (Asic));
    LOG (CJK_FONT_LOG_TAG, "font: teardown (ttf %u B @ %a)", WasBytes,
         (WasBytes != 0) ? (CONST CHAR8 *)Asic : (CONST CHAR8 *)"-");
  }
  ZeroMem (&mFont, sizeof (mFont));      /* Ready 一并清掉 */
}

/** 从 gCjkBakedFonts 填状态的烘焙字段，返回"有没有烘焙层"。 */
STATIC
BOOLEAN
CjkCollectBakedInfo (
  VOID
  )
{
  UINTN  n = CjkBakedCount ();
  UINTN  i;

  mFont.BakedTierCount = n;
  ZeroMem (mFont.BakedSizes, sizeof (mFont.BakedSizes));
  for (i = 0; i < n; i++) {
    if (i < CJK_FONT_MAX_BAKED_TIERS) {
      mFont.BakedSizes[i] = gCjkBakedFonts[i].PixelSize;
    }
    if (gCjkBakedFonts[i].GlyphCount > mFont.BakedGlyphCount) {
      mFont.BakedGlyphCount = gCjkBakedFonts[i].GlyphCount;
    }
  }
  return (BOOLEAN)(n > 0);
}

/** 把当前状态反向导出成配置，供 CjkFontReload 复用（契约：Reload 保留 Cfg 其余字段）。 */
STATIC
VOID
CjkMakeCfg (
  OUT CJK_FONT_CONFIG  *Cfg
  )
{
  Cfg->FsPrimary        = mFont.FsPrimary;
  Cfg->FsFallback       = mFont.FsFallback;
  Cfg->BodyPixelSize    = mFont.BodyPx;
  Cfg->TitlePixelSize   = mFont.TitlePx;
  Cfg->PreferBakedFirst = mFont.PreferBaked;
  Cfg->MaxTtfBytes      = (UINT32)mFont.MaxTtfBytes;
}

/**
  Init 的实体：校验后的配置快照 → 烘焙信息 → 扫盘载 TTF → 预热正文/标题两档 →
  记 ActiveSource/BestAvailable → 日志。
  前提：调用方已完成 LvglPortInit()（由 CjkFontInit/CjkFontReload 守卫）。
**/
STATIC
EFI_STATUS
CjkStart (
  IN CONST CJK_FONT_CONFIG  *Cfg
  )
{
  EFI_STATUS       st;
  CONST lv_font_t  *BodyFont = NULL;
  CJK_FONT_SOURCE  BodySrc = CjkFontSourceNone;
  BOOLEAN          HasBaked;
  CHAR8            LocAscii[CJK_FONT_PATH_CHARS_MAX + 8];

  ZeroMem (&mFont, sizeof (mFont));

  /* --- 1. 配置快照（0 一律展开成默认值） --- */
  mFont.BodyPx      = (Cfg->BodyPixelSize  == 0) ? CJK_FONT_DEFAULT_BODY_PX  : Cfg->BodyPixelSize;
  mFont.TitlePx     = (Cfg->TitlePixelSize == 0) ? CJK_FONT_DEFAULT_TITLE_PX : Cfg->TitlePixelSize;
  mFont.PreferBaked = Cfg->PreferBakedFirst;
  mFont.MaxTtfBytes = (Cfg->MaxTtfBytes == 0) ? CJK_FONT_TTF_BYTES_DEFAULT : (UINTN)Cfg->MaxTtfBytes;
  mFont.FsPrimary   = Cfg->FsPrimary;
  mFont.FsFallback  = Cfg->FsFallback;
  mFont.LastError   = EFI_SUCCESS;

  /* --- 2. ① 层信息（无产物时 BakedTierCount=0，链自动跳过） --- */
  HasBaked = CjkCollectBakedInfo ();

  /* --- 3. ② 层：扫盘 + 读入 + 校验 --- */
  CjkScanAllVolumes ();

  /* --- 4. 置位 Ready：CjkResolve → CjkSlotAcquire 建对象时需要它是 TRUE --- */
  mFont.Ready = TRUE;

  /* --- 5. 预热正文档（同时确定 ActiveSource） --- */
  st = CjkFontAcquire ((UINT32)mFont.BodyPx, &BodyFont, &BodySrc);
  if (EFI_ERROR (st) || (BodyFont == NULL)) {
    /* 连 ④ ASCII 层都空 = lv_conf.h 把 MONTSERRAT/UNSCII 全关了，
       此时 GUI 无法渲染任何文字，调用方应降级回 TUI */
    mFont.LastError = EFI_NOT_FOUND;
    CjkPathToAscii (mFont.Location, LocAscii, sizeof (LocAscii));
    LOG (
      CJK_FONT_LOG_TAG,
      "font: init FAILED, no tier at all (baked=%u ttf=%u B loc=%a) -> check lv_conf.h fonts",
      mFont.BakedTierCount, (UINTN)mFont.TtfBytes,
      (mFont.TtfBytes != 0) ? (CONST CHAR8 *)LocAscii : (CONST CHAR8 *)"-"
      );
    CjkTeardown (FALSE);
    return EFI_OUT_OF_RESOURCES;
  }
  mFont.ActiveSource = BodySrc;

  /* --- 6. 预热标题档（首帧不抖动的关键：标题字号第一次出现时对象已在） --- */
  {
    CONST lv_font_t  *TitleFont = NULL;
    CJK_FONT_SOURCE  TitleSrc   = CjkFontSourceNone;

    /* 失败不致命：链上还有更低的层兜底，真正请求该字号时会再走一次解析 */
    (VOID)CjkFontAcquire ((UINT32)mFont.TitlePx, &TitleFont, &TitleSrc);
  }
  /* NearestSize 只描述"最近一次对外请求"的就近取档结果；预热是内部行为，
     不能让 Status 在 UI 第一次 GetSized 之前就报出一个没人请求过的字号 */
  mFont.NearestSize = 0;

  /* --- 7. BestAvailable：链上本可以到的最高层，与用户偏好无关（诊断页要用） --- */
  mFont.BestAvailable = CjkFontSourceAscii;
#if LV_FONT_SIMSUN_16_CJK
  mFont.BestAvailable = CjkFontSourceLvglSimsun;
#endif
  if (mFont.TtfData != NULL) {
    mFont.BestAvailable = CjkFontSourceTtf;
  }
  if (HasBaked) {
    mFont.BestAvailable = CjkFontSourceBaked;
  }

  CjkPathToAscii (mFont.Location, LocAscii, sizeof (LocAscii));
  LOG (
    CJK_FONT_LOG_TAG,
    "font: init ok active=%a best=%a body=%u title=%u baked_tiers=%u baked_glyphs=%u ttf=%u B loc=%a lasterr=%r",
    CjkFontSourceName (mFont.ActiveSource),
    CjkFontSourceName (mFont.BestAvailable),
    (UINTN)mFont.BodyPx,
    (UINTN)mFont.TitlePx,
    mFont.BakedTierCount,
    mFont.BakedGlyphCount,
    (UINTN)mFont.TtfBytes,
    (mFont.TtfBytes != 0) ? (CONST CHAR8 *)LocAscii : (CONST CHAR8 *)"-",
    mFont.LastError
    );
  return EFI_SUCCESS;
}

/* ============================================================================
 * 契约实现（Contract/LvglFont.h 声明的全部 10 个入口，签名逐字一致）
 * ==========================================================================*/

/**
  初始化（幂等）。
  @retval EFI_SUCCESS           至少一层可用（含 ④ ASCII：GUI 仍能跑）
  @retval EFI_ALREADY_STARTED   已初始化（不重复建对象、不重复读盘）
  @retval EFI_INVALID_PARAMETER 字号 > 256，或 MaxTtfBytes 落在 (0,4096)
  @retval EFI_NOT_READY         LvglPortInit() 尚未成功（契约的调用时序前置）
  @retval EFI_OUT_OF_RESOURCES  四层全空（lv_conf.h 字体开关被关）
  读盘失败**不是错误**：只反映在 Status/Notice 里。
**/
EFI_STATUS EFIAPI
CjkFontInit (
  IN CONST CJK_FONT_CONFIG  *Cfg OPTIONAL
  )
{
  CJK_FONT_CONFIG  Effective;

  if (mFont.Ready) {
    return EFI_ALREADY_STARTED;
  }
  if (Cfg == NULL) {
    /* 全默认：不扫盘（没给卷）、烘焙优先、内置兜底、TTF 上限走默认 */
    ZeroMem (&Effective, sizeof (Effective));
    Effective.PreferBakedFirst = TRUE;
    Cfg = &Effective;
  }

  if ((Cfg->BodyPixelSize  > CJK_FONT_PX_CONFIG_MAX) ||
      (Cfg->TitlePixelSize > CJK_FONT_PX_CONFIG_MAX)) {
    LOG (
      CJK_FONT_LOG_TAG,
      "font: init rejected, px body=%u title=%u (max %u)",
      (UINTN)Cfg->BodyPixelSize, (UINTN)Cfg->TitlePixelSize, (UINTN)CJK_FONT_PX_CONFIG_MAX
      );
    return EFI_INVALID_PARAMETER;
  }
  if ((Cfg->MaxTtfBytes != 0) && (Cfg->MaxTtfBytes < 4096)) {
    return EFI_INVALID_PARAMETER;        /* 小于 4 KiB 连最小字体头都放不下 */
  }

  /* 契约时序：lv_init 之后才能建 lv_font_t 对象。这里选择硬失败而不是"少载一层"：
     顺序写错的症状（内存破坏）会在几十分钟后才出现，定位成本远高于一次
     EFI_NOT_READY。修法：先调 LvglPortInit()。 */
  if (!LvglPortDisplayReady ()) {
    LOG (CJK_FONT_LOG_TAG, "font: init rejected, LvglPortInit() must run first");
    return EFI_NOT_READY;
  }

  return CjkStart (Cfg);
}

/**
  反初始化（幂等）：destroy 全部字体对象 → FreePool 镜像 → 清状态。
  必须在 LvglPortDeinit() 之前调用（tiny_ttf 对象挂在 LVGL 堆上）。
**/
VOID EFIAPI
CjkFontDeinit (
  VOID
  )
{
  if (!mFont.Ready) {
    ZeroMem (&mFont, sizeof (mFont));    /* 未初始化：空转，顺带抹掉可能的脏残留 */
    return;
  }
  CjkTeardown (TRUE);
}

/**
  取一个字号的字体（热路径，禁止日志）。
  @param PixelSize  0 = 正文档；越界夹到 [8,128] 并在 Status.NearestSize 标注
  @param Font       实际类型 `const lv_font_t *`（契约用 VOID* 以免 include lvgl.h）
**/
EFI_STATUS EFIAPI
CjkFontGetSized (
  IN  UINT32  PixelSize,
  OUT VOID    **Font
  )
{
  CONST lv_font_t  *f = NULL;
  EFI_STATUS       st;

  if (Font == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  *Font = NULL;
  if (!mFont.Ready) {
    return EFI_NOT_READY;
  }

  /* 0 与越界都由 CjkFontAcquire 归一（0=正文档、夹到 [8,128] 并标 NearestSize） */
  st = CjkFontAcquire (PixelSize, &f, NULL);
  if (EFI_ERROR (st) || (f == NULL)) {
    return EFI_NOT_FOUND;                /* 理论上不会发生：④ ASCII 兜底 */
  }
  *Font = CJK_FONT_TO_VOID (f);
  return EFI_SUCCESS;
}

/** 正文字体（= CjkFontGetSized(BodyPx)，并同步 ActiveSource）。 */
EFI_STATUS EFIAPI
CjkFontGetDefault (
  OUT VOID  **Font
  )
{
  CONST lv_font_t  *f = NULL;
  CJK_FONT_SOURCE  src = CjkFontSourceNone;
  EFI_STATUS       st;

  if (Font == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  *Font = NULL;
  if (!mFont.Ready) {
    return EFI_NOT_READY;
  }

  st = CjkFontAcquire ((UINT32)mFont.BodyPx, &f, &src);
  if (EFI_ERROR (st) || (f == NULL)) {
    return EFI_NOT_FOUND;
  }
  mFont.ActiveSource = src;              /* 契约：ActiveSource == 正文档实际给的层 */
  *Font = CJK_FONT_TO_VOID (f);
  return EFI_SUCCESS;
}

/** 标题字体（= CjkFontGetSized(TitlePx)）。不改 ActiveSource（那是正文档的层）。 */
EFI_STATUS EFIAPI
CjkFontGetTitle (
  OUT VOID  **Font
  )
{
  CONST lv_font_t  *f = NULL;
  EFI_STATUS       st;

  if (Font == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  *Font = NULL;
  if (!mFont.Ready) {
    return EFI_NOT_READY;
  }

  st = CjkFontAcquire ((UINT32)mFont.TitlePx, &f, NULL);
  if (EFI_ERROR (st) || (f == NULL)) {
    return EFI_NOT_FOUND;
  }
  *Font = CJK_FONT_TO_VOID (f);
  return EFI_SUCCESS;
}

/**
  等宽位图字体（FM 的字节数列/路径列对齐用）。
  它只是静态符号地址、不依赖本库状态，因此**不加 Ready 守卫**：调用方在字体链
  没搭成时也可能需要等宽拉丁文。未开 LV_FONT_UNSCII_16 → EFI_NOT_FOUND
  （契约要求调用方回退 CjkFontGetDefault，接受不等宽）。
**/
EFI_STATUS EFIAPI
CjkFontGetMono (
  OUT VOID  **Font
  )
{
  if (Font == NULL) {
    return EFI_INVALID_PARAMETER;
  }
#if LV_FONT_UNSCII_16
  *Font = CJK_FONT_TO_VOID (&lv_font_unscii_16);
  return EFI_SUCCESS;
#else
  *Font = NULL;
  return EFI_NOT_FOUND;
#endif
}

/**
  状态快照。
  未初始化时**仍然填好结构体**（Ready=FALSE、ActiveSource/BestAvailable=None、其余
  清零）再返回 EFI_NOT_READY：UI 可以无条件按 Status 画横幅，不必为返回值分叉。
**/
EFI_STATUS EFIAPI
CjkFontGetStatus (
  OUT CJK_FONT_STATUS  *Status
  )
{
  UINTN  i;

  ASSERT (Status != NULL);
  if (Status == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  ZeroMem (Status, sizeof (*Status));

  Status->Ready           = mFont.Ready;
  Status->ActiveSource    = mFont.ActiveSource;
  Status->BestAvailable   = mFont.BestAvailable;
  Status->BodyPixelSize   = mFont.BodyPx;
  Status->TitlePixelSize  = mFont.TitlePx;
  Status->BakedGlyphCount = mFont.BakedGlyphCount;
  Status->TtfBytes        = mFont.TtfBytes;
  Status->NearestSize     = mFont.NearestSize;
  Status->LastError       = mFont.LastError;
  for (i = 0; (i < CJK_FONT_MAX_BAKED_TIERS); i++) {
    Status->BakedSizes[i] = mFont.BakedSizes[i];
  }
  for (i = 0; (i < (CJK_FONT_PATH_CHARS_MAX - 1)) && (mFont.Location[i] != 0); i++) {
    Status->Location[i] = mFont.Location[i];
  }
  Status->Location[i] = 0;
  for (i = 0; (i < (CJK_FONT_NAME_CHARS_MAX - 1)) && (mFont.DisplayName[i] != 0); i++) {
    Status->DisplayName[i] = mFont.DisplayName[i];
  }
  Status->DisplayName[i] = 0;

  return mFont.Ready ? EFI_SUCCESS : EFI_NOT_READY;
}

/**
  重扫外置字体（用户插盘 / 复制新字体 / 切卷后调用）。
  实现 = 用快照的 Cfg（替换卷指针）跑一遍 CjkTeardown + CjkStart，
  语义即契约写的"Deinit + Init(旧 Cfg 换卷)"，但保证旧对象先释放再重扫。
  未 Init 过时返回 EFI_NOT_READY（不偷偷 Init：那会绕过调用方对 Cfg 的选择）。
**/
EFI_STATUS EFIAPI
CjkFontReload (
  IN FS_OPS  *FsPrimary OPTIONAL,
  IN FS_OPS  *FsFallback OPTIONAL
  )
{
  CJK_FONT_CONFIG  Cfg;

  if (!mFont.Ready) {
    return EFI_NOT_READY;
  }
  if (!LvglPortDisplayReady ()) {
    return EFI_NOT_READY;                /* 同 Init 的前置守卫 */
  }

  CjkMakeCfg (&Cfg);
  if (FsPrimary != NULL) {
    Cfg.FsPrimary = FsPrimary;           /* NULL = 沿用（契约约定） */
  }
  if (FsFallback != NULL) {
    Cfg.FsFallback = FsFallback;
  }

  LOG (
    CJK_FONT_LOG_TAG,
    "font: reload (p3=%a esp=%a)",
    (Cfg.FsPrimary != NULL) ? "yes" : "no",
    (Cfg.FsFallback != NULL) ? "yes" : "no"
    );
  /* 先彻底释放旧镜像与旧对象：换字体后若旧 data 还在，新字体建槽位失败时会
     混用两份镜像（同 pool 大小不同 → 越界读），归零最省心 */
  CjkTeardown (TRUE);

  return CjkStart (&Cfg);
}

/**
  来源层名（UTF-8 静态串，可直接给 lv_label_set_text）。永不 NULL。
  注意：④ 层的中文名在 ASCII 字体下显示不出——所以 Status 页应把本串与
  CjkFontGetNotice() 配套使用（横幅文案在 ④ 层刻意用 ASCII，见下面）。
**/
CONST CHAR8 * EFIAPI
CjkFontSourceName (
  IN CJK_FONT_SOURCE  Source
  )
{
  switch (Source) {
    case CjkFontSourceBaked:      return "内置位图";
    case CjkFontSourceTtf:        return "外置 TTF";
    case CjkFontSourceLvglSimsun: return "LVGL 自带";
    case CjkFontSourceAscii:      return "仅 ASCII";
    case CjkFontSourceNone:
    default:                      return "无字体";
  }
}

/**
  降级横幅文案（契约：非 NULL 时画一条一次性横幅，不弹窗、不阻塞、任意键消除）。
  文案自带"怎么修"——这条提示往往出现在现场没有其它帮助手段的时候。

  两套语言不是随意选的：降到 ④ 纯 ASCII 层时，界面正在用的字体本身就是拉丁字体，
  中文提示会显示成一串方框 = 等于没提示。于是
    ① 烘焙 / ② 外置 TTF → NULL（中文正常，无需打扰）
    ③ simsun          → 中文（这些常用字 simsun 覆盖得到）
    ④ ASCII / 未就绪   → 纯 ASCII 英文（用当前字体一定显示得出来）

  ③/④ 内部再按"为什么会降到这一层"分流（都是静态串，契约要求"静态常量"）。
  分支顺序 = 判据的排他性从高到低，前面的分支命中后不再看后面的：
    1) mFont.TtfBytes != 0        镜像已读进内存，但 lv_tiny_ttf_create_data* 建不出
                                  对象 → LVGL 堆不足 / 字号过大
    2) LastError==SECURITY_VIOLATION 找到了但超过 MaxTtfBytes（不写这一条，症状与 5)
       完全相同，是现场最难归因的一类）
    3) 编译期 LV_USE_TINY_TTF==0  文件找到了也注定用不上，别把它说成"文件坏了"
    4) LastError==EFI_UNSUPPORTED 且 Location 非空 → 签名/试建没过（改名 .ttc、
       woff2、被截断）；Location 为空时不进这一支，避免把"没开 TTF"误报成"文件坏"
    5) 兜底：该卷压根没有候选文件
  判据全部来自 mFont 已有字段（Ready/ActiveSource/TtfBytes/LastError/Location），
  不额外分配、不打日志（横幅可能在绘制路径上被反复问）。
**/
CONST CHAR8 * EFIAPI
CjkFontGetNotice (
  VOID
  )
{
  BOOLEAN  CjkRenderable;                /* 当前字体画得出中文吗（③ 能，④ 不能） */

  if (!mFont.Ready) {
    return "Font engine not ready. Fix: call LvglPortInit() before CjkFontInit(), "
           "and check lv_conf.h font switches (LV_FONT_SIMSUN_16_CJK, "
           "LV_FONT_MONTSERRAT_14/16, LV_USE_TINY_TTF).";
  }

  if (mFont.ActiveSource == CjkFontSourceBaked) {
    return NULL;                          /* ① 烘焙：中文正常，不打扰 */
  }
  if (mFont.ActiveSource == CjkFontSourceTtf) {
    return NULL;                          /* ② 外置 TTF：同上 */
  }

  /* 现在只剩 ③ simsun / ④ ASCII。CjkRenderable = 当前字体画得出中文吗；
     ④ 层正在用拉丁字体，中文提示本身会变成方框 = 等于没提示，故走英文分支。 */
  CjkRenderable = (BOOLEAN)(mFont.ActiveSource == CjkFontSourceLvglSimsun);

  if (mFont.TtfBytes != 0) {
    /* ② 层的镜像确实在内存里，只是 lv_tiny_ttf_create_data* 没建出对象：
       症状与"没放字体"一模一样，不分开写就永远归因错 */
    return CjkRenderable
      ? "中文字体已读入内存，但创建字号对象失败（LVGL 堆不足或字号过大），"
        "当前退回 LVGL 自带 simsun（约 1118 汉字）。处理：调小正文/标题字号，"
        "或下调 lv_conf.h 的 LV_TINY_TTF_CACHE_GLYPH_CNT；诊断页看 Status.LastError。"
      : "CJK font was loaded but its font object could not be created (LVGL heap "
        "exhausted or the requested size too large). Falling back to LVGL's built-in "
        "simsun (about 1118 glyphs). Fix: use a smaller body/title pixel size, or "
        "lower LV_TINY_TTF_CACHE_GLYPH_CNT in lv_conf.h. See Status.LastError.";
  }

  if (mFont.LastError == EFI_SECURITY_VIOLATION) {
    return CjkRenderable
      ? "找到中文字体文件，但它超过大小上限（默认 32 MiB，可由 "
        "CJK_FONT_CONFIG.MaxTtfBytes 调整），已拒绝载入并退回 LVGL 自带 simsun。"
        "处理：换用单字重的 Noto Sans SC / Source Han Sans（约 16 MiB），"
        "不要拷 Windows 的字体集合（.ttc，如 mingliub.ttc 35 MiB）。"
        "被拒绝的完整路径见诊断页 Status.Location。"
      : "A CJK font file was found but exceeds the size limit (default 32 MiB, "
        "tunable via CJK_FONT_CONFIG.MaxTtfBytes), so it was not loaded. "
        "Fix: use a single-weight Noto Sans SC / Source Han Sans (about 16 MiB) "
        "instead of a Windows font collection (.ttc, e.g. mingliub.ttc, 35 MiB). "
        "The rejected path is shown as Status.Location.";
  }

#if !LV_USE_TINY_TTF
  if (mFont.Location[0] != 0) {
    /* 编译期就把 TTF 关了（lv_conf 改动 / 精简配置）：此时任何外置字体都注定用不上，
       却会一路落到"解析失败"那支被说成"你的文件坏了"—— 会让人重拷一整天的假归因。 */
    return CjkRenderable
      ? "已找到中文字体文件，但本镜像的 lv_conf.h 把 LV_USE_TINY_TTF 设为 0，"
        "外置 TTF/OTF 不会被解析，当前退回 LVGL 自带 simsun（约 1118 汉字）。"
        "处理：把 LV_USE_TINY_TTF 改回 1 重新编译，或用 tools/font/gen-cjk-font.sh "
        "把字形烘焙进镜像。"
      : "A CJK font file was found, but LV_USE_TINY_TTF is 0 in this build, so "
        "external TTF/OTF files are never parsed. Falling back to LVGL's built-in "
        "simsun (about 1118 glyphs). Fix: set LV_USE_TINY_TTF back to 1 and rebuild, "
        "or bake glyphs into the image with tools/font/gen-cjk-font.sh.";
  }
#endif

  if ((mFont.LastError == EFI_UNSUPPORTED) && (mFont.Location[0] != 0)) {
    /* 文件在、读得动，但签名/试建没过 —— 典型是把 .ttc 改名成 .ttf、拷了
       woff2/位图字体、或传输中被截断。跟"没放文件"那条的区别必须写出来：用户
       "明明放了文件"，却被告知没找到，只会去怀疑路径，然后反复重拷同一个坏文件。 */
    return CjkRenderable
      ? "找到中文字体文件，但它无法解析为 TrueType/OpenType（可能是改名后的 .ttc "
        "字体集合、woff/woff2、或传输中被截断的文件），已退回 LVGL 自带 simsun"
        "（约 1118 汉字）。处理：改用原始单字重 .ttf/.otf，被拒绝的路径见 "
        "Status.Location，替换后重载字体。"
      : "A CJK font file was found but could not be parsed as TrueType/OpenType "
        "(a renamed .ttc collection, a woff/woff2 file, or a truncated copy). "
        "Falling back to LVGL's built-in simsun (about 1118 glyphs). "
        "Fix: use a plain single-weight .ttf/.otf file; the rejected path is shown "
        "as Status.Location, then reload fonts.";
  }

  return CjkRenderable
    ? "中文当前由 LVGL 自带 simsun 渲染，只覆盖约 1118 个常用汉字，"
      "生僻字与特殊符号会显示为方框。修复：把一个可再分发（OFL 等）的中文字体"
      "复制为 ESP 或资料区的 EFI Fonts 目录下的 easyefi-cjk.ttf"
      "（放 ESP 更稳：FAT32 不依赖 NTFS 驱动），然后重载字体。"
    : "CJK glyphs unavailable: Chinese is shown as boxes. "
      "Fix: copy a redistributable (OFL) Chinese font to "
      "\\EFI\\Fonts\\easyefi-cjk.ttf on the ESP (FAT32, no NTFS driver needed), "
      "then reload fonts (CjkFontReload). "
      "Alternative: bake fonts into the image with tools/font/gen-cjk-font.sh.";
}

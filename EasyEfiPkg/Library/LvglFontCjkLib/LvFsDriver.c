/** @file
  FsOps → lv_fs_drv 适配（S22，LVGL 侧）。

  盘符 'E'（EasyEFI）。注册后 LVGL 侧任何"按路径读文件"的能力都走本仓库
  已有的 FsOps（= SimpleFileSystem 后端），例如：
    lv_tiny_ttf_create_file ("E:/EFI/Fonts/easyefi-cjk.ttf", 20)
    lv_binfont_create       ("E:/EFI/Fonts/lv_font_cjk_24.fnt")   ← 路线 A′
    lv_img_set_src          ("E:/icons/folder.bmp")                ← 后续流
  不注册也不影响本库的 TTF 主路径（走 lv_tiny_ttf_create_data，内存直给）。

  与 9.2.2 真实结构体的对应关系（已核对 src/misc/lv_fs.h:69-86，成员名带 _cb 后缀；
  旧版 LVGL 的同名 open/read/seek 成员在本版本不存在，照抄旧教程会编译失败）：
    letter / cache_size / ready_cb
    open_cb / close_cb / read_cb / write_cb / seek_cb / tell_cb
    dir_open_cb / dir_read_cb / dir_close_cb / user_data
  另注：lv_fs_mode_t 的实际值是 **WR=0x01、RD=0x02**（src/misc/lv_fs.h:53-56），
  与直觉相反——本文件只用枚举名，不用数值。

  三条实现约束（都来自上游事实，不是本地偏好）
  ------------------------------------------
  1) **FsOps 契约没有 Seek**（v1 vtable：Open/Read/Write/Close/Flush/Delete/
     Rename/MkDir/Enum/Info/Destroy，见 Include/Contract/FsOps.h）。因此文件位置
     由本驱动记账：前跳 = 读并丢弃；回跳 = 重开 + 从头前跳（故 Ctx 里存了打开路径）。
     配合 drv.cache_size（本文件取 16 KiB，块缓存在 LVGL 侧，见 lv_fs.c:121-133）
     才不至于退化成"每字节一次 ReadBlocks"。**耗时待 QEMU 实测**：
     docs/font-cjk-budget.md §7。
  2) LV_FS_DEFAULT_DRIVE_LETTER = '\0'（本仓库 lv_conf.h 未定义它，
     src/lv_conf_internal.h:2371 默认 '\0'），于是 lv_fs_resolve_path 只是
     "吃掉 path[0]，若紧跟 ':' 再吃掉它"（src/misc/lv_fs.c:509-536）。
     后果："EFI/foo" 这种**没写盘符**的路径会被解析成盘符 'E' + 余下 "FI/foo"——
     静默错位。故调用方必须始终写 "E:/..."；本驱动另把无引导分隔符的路径补 '\\'。
  3) dir_read_cb 的输出约定与上游保持一致（src/libs/fsdrv/lv_fs_fatfs.c:261-284）：
     目录名以 '/' 开头，普通文件只给裸文件名，结束时 *fn = '\0' 且返回 OK。

  调用约定：本文件所有回调**禁止加 EFIAPI**（见 FontBindInternal.h 头注释——
  X64 下 EFIAPI = ms_abi，而 LvglLib 是默认 SysV 约定编出来的）。
**/

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>

#include <Contract/EfiCompat.h>
#include <Contract/EfiMem.h>
#include <Contract/FsOps.h>
#include <Contract/LogOps.h>

#include <Library/LvglLib.h>

#include "FontBindInternal.h"

#define FONT_FS_LETTER        'E'
#define FONT_FS_READ_CACHE    16384u   /* drv.cache_size：LVGL 侧每文件的块缓存 */
#define FONT_FS_SKIP_CHUNK    512u     /* 模拟 seek 前跳时丢弃读的块大小 */

typedef struct {
  FS_OPS     *Fs;       /* 该句柄来自哪个卷（借用，不拥有） */
  FS_HANDLE  *H;        /* FsOps 句柄 */
  UINT64      Pos;      /* 本驱动记账的逻辑位置（FsOps 无 Seek） */
  UINT64      Size;     /* 打开时的文件大小（SEEK_END 用） */
  CHAR16      Path[CJK_FONT_PATH_CHARS_MAX];  /* 回跳时重开要用 */
} FONT_FS_CTX;

typedef struct {
  FS_ENTRY   *Entries;  /* Fs->Enum 的输出（callee 分配，本驱动 MemFree） */
  UINTN      Count;
  UINTN      Index;
} FONT_DIR_CTX;

/* 两个挂载点。顺序即搜索顺序：ESP 在前（FAT32，NTFS 驱动挂了也能读）。 */
STATIC FS_OPS     *mRoot[2];
STATIC lv_fs_drv_t mDrv;
STATIC BOOLEAN     mRegistered = FALSE;
STATIC BOOLEAN     mMounted    = FALSE;

/* ---------------------------------------------------------------- 编码 -- */

/**
  UTF-8（LVGL 侧路径）→ UCS-2（FsOps 侧路径）。
  只做 BMP；4 字节（astral）与非法字节一律丢弃——固件文件系统路径不可能出现
  astral 字符，出现即为坏输入，宁可报错也不要拼出错路径。
  @return TRUE 成功（含"空路径"）；FALSE 溢出或一个字符都没解出来
**/
STATIC
BOOLEAN
FsUtf8ToUtf16 (
  IN  CONST CHAR8  *Utf8,
  OUT CHAR16       *Utf16,
  IN  UINTN        MaxChars              /* 含 NUL */
  )
{
  UINTN  i;
  UINTN  o;

  if ((Utf8 == NULL) || (Utf16 == NULL) || (MaxChars == 0)) {
    return FALSE;
  }

  i = 0;
  o = 0;
  while ((Utf8[i] != '\0') && (o + 1 < MaxChars)) {
    UINT8   Head  = (UINT8)Utf8[i];
    UINT32  Cp    = 0;
    UINTN   Len   = 0;
    UINTN   k;
    BOOLEAN Bad   = FALSE;

    if (Head < 0x80) {
      Cp  = Head;
      Len = 1;
    } else if ((Head & 0xE0) == 0xC0) {
      Cp  = Head & 0x1F;
      Len = 2;
    } else if ((Head & 0xF0) == 0xE0) {
      Cp  = Head & 0x0F;
      Len = 3;
    } else if ((Head & 0xF8) == 0xF0) {
      Cp  = Head & 0x07;
      Len = 4;
    } else {
      i++;                                   /* 0x80-0xBF 开头或 0xF8+：丢弃 */
      continue;
    }

    for (k = 1; k < Len; k++) {
      if (((UINT8)Utf8[i + k] & 0xC0) != 0x80) {
        Bad = TRUE;
        break;
      }
      Cp = (Cp << 6) | ((UINT8)Utf8[i + k] & 0x3F);
    }

    if (Bad) {
      i++;
      continue;
    }

    if (Cp < 0x10000) {
      Utf16[o] = (CHAR16)Cp;
      o++;
    }

    i += Len;
  }

  Utf16[o] = L'\0';
  return (BOOLEAN)((o > 0) || (Utf8[0] == '\0'));
}

/**
  UCS-2（FsOps 目录项名）→ UTF-8（交给 LVGL）。代理对合成 4 字节序列；
  容量不足时截断并返回 TRUE（调用方据此报 LV_FS_RES_FULL）。
**/
STATIC
BOOLEAN
FsUtf16ToUtf8 (
  IN  CONST CHAR16  *Utf16,
  OUT CHAR8         *Utf8,
  IN  UINTN         MaxBytes,             /* 含 NUL */
  OUT BOOLEAN       *Truncated
  )
{
  UINTN  i;
  UINTN  o;

  *Truncated = FALSE;
  if ((Utf16 == NULL) || (Utf8 == NULL) || (MaxBytes == 0)) {
    return FALSE;
  }

  i = 0;
  o = 0;
  while (Utf16[i] != L'\0') {
    UINT32  Cp = Utf16[i];

    if ((Cp >= 0xD800) && (Cp <= 0xDBFF) &&
        (Utf16[i + 1] >= 0xDC00) && (Utf16[i + 1] <= 0xDFFF))
    {
      Cp = 0x10000 + (((Cp - 0xD800) << 10) | (UINT32)(Utf16[i + 1] - 0xDC00));
      i += 2;
    } else {
      i++;
    }

    /* 最多 4 字节（含 NUL 预留） */
    if (o + 4 >= MaxBytes) {
      *Truncated = TRUE;
      break;
    }

    if (Cp < 0x80) {
      Utf8[o] = (CHAR8)Cp;
      o++;
    } else if (Cp < 0x800) {
      Utf8[o] = (CHAR8)(0xC0 | (Cp >> 6));
      Utf8[o + 1] = (CHAR8)(0x80 | (Cp & 0x3F));
      o += 2;
    } else if (Cp < 0x10000) {
      Utf8[o] = (CHAR8)(0xE0 | (Cp >> 12));
      Utf8[o + 1] = (CHAR8)(0x80 | ((Cp >> 6) & 0x3F));
      Utf8[o + 2] = (CHAR8)(0x80 | (Cp & 0x3F));
      o += 3;
    } else {
      Utf8[o] = (CHAR8)(0xF0 | (Cp >> 18));
      Utf8[o + 1] = (CHAR8)(0x80 | ((Cp >> 12) & 0x3F));
      Utf8[o + 2] = (CHAR8)(0x80 | ((Cp >> 6) & 0x3F));
      Utf8[o + 3] = (CHAR8)(0x80 | (Cp & 0x3F));
      o += 4;
    }
  }

  Utf8[o] = '\0';
  return TRUE;
}

/**
  LVGL 给的卷内路径 → FsOps 要的绝对路径（'/' 一律换 '\\'，缺引导符补 '\\'）。
  见文件头约束 2。
**/
STATIC
VOID
FsNormalizePath (
  IN  CONST CHAR16  *Src,
  OUT CHAR16        *Dst,
  IN  UINTN         DstChars
  )
{
  UINTN  i;
  UINTN  o;

  if ((Dst == NULL) || (DstChars == 0)) {
    return;
  }

  Dst[0] = L'\0';
  if ((Src == NULL) || (DstChars < 2)) {
    return;
  }

  o = 0;
  if ((Src[0] != L'/') && (Src[0] != L'\\')) {
    Dst[o] = L'\\';
    o++;
  }

  for (i = 0; (Src[i] != L'\0') && (o + 1 < DstChars); i++) {
    Dst[o] = (CHAR16)((Src[i] == L'/') ? L'\\' : Src[i]);
    o++;
  }

  Dst[o] = L'\0';
}

/** 打开路径并复制到 Ctx（回跳时要重开）。复制而非引用：入参可能是栈缓冲。 */
STATIC
VOID
FsPathCopy (
  OUT CHAR16    *Dst,
  IN  UINTN      DstChars,
  IN  CONST CHAR16  *Src
  )
{
  UINTN  i;

  for (i = 0; (i + 1 < DstChars) && (Src[i] != L'\0'); i++) {
    Dst[i] = Src[i];
  }
  Dst[i] = L'\0';
}

/** FAT/POSIX 目录枚举可能带回来的自引用项。 */
STATIC
BOOLEAN
FsNameIsSelfRef (
  IN CONST CHAR16  *Name
  )
{
  if ((Name[0] == L'\0') || (Name[0] == L'.')) {
    if ((Name[0] == L'\0') || (Name[1] == L'\0')) {
      return TRUE;                       /* "" / "." */
    }
    if ((Name[1] == L'.') && (Name[2] == L'\0')) {
      return TRUE;                       /* ".." */
    }
    if ((Name[0] == L'.') && (Name[1] == L'/')) {
      return TRUE;                       /* "./…" 归一化后仍可能残留 */
    }
  }
  return FALSE;
}

/* --------------------------------------------------------- 打开/位置辅助 -- */

/** 在挂载点上打开 Path（按 Mode），成功时填 Ctx。 */
STATIC
FONT_FS_CTX *
FontFsOpenOn (
  IN FS_OPS       *Fs,
  IN CONST CHAR16 *Path,
  IN UINT32       FsMode
  )
{
  FONT_FS_CTX  *Ctx;
  FS_HANDLE    *H;
  FS_ENTRY     Info;

  if (EFI_ERROR (Fs->Open (Fs, Path, FsMode, &H))) {
    return NULL;
  }

  Ctx = MemAlloc (sizeof (FONT_FS_CTX));
  if (Ctx == NULL) {
    Fs->Close (Fs, H);
    return NULL;
  }

  Ctx->Fs   = Fs;
  Ctx->H    = H;
  Ctx->Pos  = 0;
  Ctx->Size = 0;
  FsPathCopy (Ctx->Path, ARRAY_DIM (Ctx->Path), Path);

  /* 尺寸给 SEEK_END 用；拿不到就留 0（此时 SEEK_END 一律失败，见 FontFsSeek） */
  ZeroMem (&Info, sizeof (Info));
  if (!EFI_ERROR (Fs->Info (Fs, Path, &Info))) {
    Ctx->Size = Info.Size;
  }

  return Ctx;
}

/** 前跳：读并丢弃。到不了 Target 返回 FALSE（EOF/IO 错）。 */
STATIC
BOOLEAN
FontFsSkip (
  IN FONT_FS_CTX  *Ctx,
  IN UINT64       Target
  )
{
  UINT8  Scratch[FONT_FS_SKIP_CHUNK];

  while (Ctx->Pos < Target) {
    UINTN  Want = (UINTN)((Target - Ctx->Pos) > sizeof (Scratch)
                          ? sizeof (Scratch) : (Target - Ctx->Pos));
    UINTN  Got  = Want;

    if (EFI_ERROR (Ctx->Fs->Read (Ctx->Fs, Ctx->H, Scratch, &Got)) || (Got == 0)) {
      return FALSE;
    }
    Ctx->Pos += Got;
  }

  return TRUE;
}

/* ------------------------------------------------------------- 文件回调 -- */

STATIC
BOOLEAN
FontFsReady (
  IN lv_fs_drv_t  *Drv
  )
{
  (VOID)Drv;
  return (BOOLEAN)(mMounted && ((mRoot[0] != NULL) || (mRoot[1] != NULL)));
}

/**
  依次尝试挂载点（ESP 优先，P3 次之），命中即返回句柄指针。
  失败返回 NULL（lv_fs_open 会转成 LV_FS_RES_UNKNOWN，见 lv_fs.c:114-118）。
**/
STATIC
VOID *
FontFsOpen (
  IN lv_fs_drv_t  *Drv,
  IN CONST CHAR8  *Path,
  IN lv_fs_mode_t  Mode
  )
{
  CHAR16        Rel[CJK_FONT_PATH_CHARS_MAX];
  CHAR16        Full[CJK_FONT_PATH_CHARS_MAX];
  FONT_FS_CTX  *Ctx;
  UINTN         k;
  UINT32        FsMode;

  (VOID)Drv;

  if (!FsUtf8ToUtf16 (Path, Rel, ARRAY_DIM (Rel))) {
    return NULL;
  }

  FsNormalizePath (Rel, Full, ARRAY_DIM (Full));

  FsMode = ((Mode & LV_FS_MODE_RD) != 0) ? FS_MODE_READ : 0;
  if ((Mode & LV_FS_MODE_WR) != 0) {
    FsMode |= FS_MODE_WRITE;
  }

  for (k = 0; k < ARRAY_DIM (mRoot); k++) {
    if (mRoot[k] == NULL) {
      continue;
    }

    Ctx = FontFsOpenOn (mRoot[k], Full, FsMode);
    if (Ctx != NULL) {
      return Ctx;
    }
  }

  return NULL;
}

STATIC
lv_fs_res_t
FontFsClose (
  IN lv_fs_drv_t  *Drv,
  IN VOID         *FileP
  )
{
  FONT_FS_CTX  *Ctx = (FONT_FS_CTX *)FileP;

  (VOID)Drv;
  if (Ctx == NULL) {
    return LV_FS_RES_INV_PARAM;
  }

  Ctx->Fs->Close (Ctx->Fs, Ctx->H);
  MemFree (Ctx);
  return LV_FS_RES_OK;
}

STATIC
lv_fs_res_t
FontFsRead (
  IN  lv_fs_drv_t  *Drv,
  IN  VOID         *FileP,
  OUT VOID         *Buf,
  IN  UINT32       Btr,
  OUT UINT32       *Br
  )
{
  FONT_FS_CTX  *Ctx = (FONT_FS_CTX *)FileP;
  UINTN         Len;

  (VOID)Drv;

  if (Br != NULL) {
    *Br = 0;
  }

  if ((Ctx == NULL) || (Buf == NULL) || (Br == NULL)) {
    return LV_FS_RES_INV_PARAM;
  }

  Len = Btr;
  if (Ctx->Fs->Read (Ctx->Fs, Ctx->H, Buf, &Len)) {
    return LV_FS_RES_HW_ERR;
  }

  /* *Len == 0 且返回成功 = EOF（FsOps 契约），LVGL 侧按 br < btr 自行判定 */
  *Br = (UINT32)Len;
  Ctx->Pos += Len;
  return LV_FS_RES_OK;
}

STATIC
lv_fs_res_t
FontFsWrite (
  IN lv_fs_drv_t    *Drv,
  IN VOID           *FileP,
  IN CONST VOID     *Buf,
  IN UINT32         Btw,
  OUT UINT32        *Bw
  )
{
  FONT_FS_CTX  *Ctx = (FONT_FS_CTX *)FileP;
  UINTN         Len;

  (VOID)Drv;

  if ((Ctx == NULL) || (Buf == NULL) || (Bw == NULL)) {
    return LV_FS_RES_INV_PARAM;
  }

  Len = Btw;
  if (Ctx->Fs->Write (Ctx->Fs, Ctx->H, Buf, &Len)) {
    *Bw = 0;
    return LV_FS_RES_DENIED;
  }

  *Bw = (UINT32)Len;
  Ctx->Pos += Len;
  return LV_FS_RES_OK;
}

STATIC
lv_fs_res_t
FontFsSeek (
  IN lv_fs_drv_t    *Drv,
  IN VOID           *FileP,
  IN UINT32         Pos,
  IN lv_fs_whence_t  Whence
  )
{
  FONT_FS_CTX  *Ctx = (FONT_FS_CTX *)FileP;
  FONT_FS_CTX  *Re;
  UINT64        Target;

  (VOID)Drv;

  if (Ctx == NULL) {
    return LV_FS_RES_INV_PARAM;
  }

  switch (Whence) {
    case LV_FS_SEEK_SET: Target = Pos;                 break;
    case LV_FS_SEEK_CUR: Target = Ctx->Pos + Pos;      break;
    case LV_FS_SEEK_END:
      if (Ctx->Size < Pos) {
        return LV_FS_RES_INV_PARAM;                   /* Size 未知或越界 */
      }
      Target = Ctx->Size - Pos;
      break;
    default: return LV_FS_RES_INV_PARAM;
  }

  if (Target > Ctx->Size) {
    return LV_FS_RES_FS_ERR;
  }

  if (Target < Ctx->Pos) {
    /* 回跳：FsOps 无 Seek → 重开再前跳（约束 1）。 */
    Re = FontFsOpenOn (Ctx->Fs, Ctx->Path, FS_MODE_READ);
    if (Re == NULL) {
      return LV_FS_RES_HW_ERR;
    }
    if (!FontFsSkip (Re, Target)) {
      Re->Fs->Close (Re->Fs, Re->H);
      MemFree (Re);
      return LV_FS_RES_FS_ERR;
    }
    Ctx->Fs->Close (Ctx->Fs, Ctx->H);
    Ctx->H   = Re->H;
    Ctx->Pos = Re->Pos;
    Ctx->Size = Re->Size;
    MemFree (Re);
    return LV_FS_RES_OK;
  }

  if (!FontFsSkip (Ctx, Target)) {
    return LV_FS_RES_FS_ERR;
  }

  return LV_FS_RES_OK;
}

STATIC
lv_fs_res_t
FontFsTell (
  IN  lv_fs_drv_t  *Drv,
  IN  VOID         *FileP,
  OUT UINT32       *PosP
  )
{
  FONT_FS_CTX  *Ctx = (FONT_FS_CTX *)FileP;

  (VOID)Drv;

  if ((Ctx == NULL) || (PosP == NULL)) {
    return LV_FS_RES_INV_PARAM;
  }

  *PosP = (UINT32)Ctx->Pos;
  return LV_FS_RES_OK;
}

/* ------------------------------------------------------------- 目录回调 -- */

STATIC
VOID *
FontFsDirOpen (
  IN lv_fs_drv_t  *Drv,
  IN CONST CHAR8  *Path
  )
{
  CHAR16         Rel[CJK_FONT_PATH_CHARS_MAX];
  CHAR16         Full[CJK_FONT_PATH_CHARS_MAX];
  FONT_DIR_CTX  *Dir;
  FS_ENTRY      *Entries;
  UINTN          Count;
  UINTN          k;

  (VOID)Drv;

  if (!FsUtf8ToUtf16 (Path, Rel, ARRAY_DIM (Rel))) {
    return NULL;
  }

  FsNormalizePath (Rel, Full, ARRAY_DIM (Full));

  for (k = 0; k < ARRAY_DIM (mRoot); k++) {
    if (mRoot[k] == NULL) {
      continue;
    }

    Entries = NULL;
    Count   = 0;
    if (mRoot[k]->Enum (mRoot[k], Full, &Entries, &Count)) {
      continue;
    }

    Dir = MemAlloc (sizeof (FONT_DIR_CTX));
    if (Dir == NULL) {
      MemFree (Entries);
      return NULL;
    }

    Dir->Entries = Entries;
    Dir->Count   = Count;
    Dir->Index   = 0;
    return Dir;
  }

  return NULL;
}

STATIC
lv_fs_res_t
FontFsDirRead (
  IN  lv_fs_drv_t  *Drv,
  IN  VOID         *DirP,
  OUT CHAR8        *Name,
  IN  UINT32       NameLen
  )
{
  FONT_DIR_CTX  *Dir = (FONT_DIR_CTX *)DirP;
  BOOLEAN        Truncated;
  UINTN          Prefix;

  (VOID)Drv;

  if ((Dir == NULL) || (Name == NULL) || (NameLen == 0)) {
    return LV_FS_RES_INV_PARAM;
  }

  Name[0] = '\0';

  while (Dir->Index < Dir->Count) {
    FS_ENTRY  *E = &Dir->Entries[Dir->Index];
    CHAR16    *Raw = E->Name;

    Dir->Index++;

    if ((EfcStrIsDot (Raw))) {
      continue;
    }

    Prefix = 0;
    if (E->IsDir) {                       /* 约定：目录以 '/' 开头（同 fatfs 驱动） */
      if (NameLen < 2) {
        return LV_FS_RES_FULL;
      }
      Name[0] = '/';
      Prefix  = 1;
    }

    if (!FsUtf16ToUtf8 (Raw, Name + Prefix, NameLen - Prefix, &Truncated)) {
      Name[0] = '\0';
      return LV_FS_RES_FS_ERR;
    }
    if (Truncated) {
      Name[0] = '\0';
      return LV_FS_RES_FULL;
    }

    if (Name[Prefix] == '\0') {
      continue;                           /* 名字全被丢弃（异常编码） */
    }

    return LV_FS_RES_OK;
  }

  return LV_FS_RES_OK;                    /* 结束：Name[0] == '\0'（上游约定） */
}

STATIC
lv_fs_res_t
FontFsDirClose (
  IN lv_fs_drv_t  *Drv,
  IN VOID         *DirP
  )
{
  FONT_DIR_CTX  *Dir = (FONT_DIR_CTX *)DirP;

  (VOID)Drv;

  if (Dir == NULL) {
    return LV_FS_RES_INV_PARAM;
  }

  MemFree (Dir->Entries);
  MemFree (Dir);
  return LV_FS_RES_OK;
}

/* ----------------------------------------------------------------- 装配 -- */

EFI_STATUS
FontFsBindVolumes (
  IN FS_OPS  *Esp,
  IN FS_OPS  *P3  OPTIONAL
  )
{
  if (Esp == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  mRoot[0] = Esp;
  mRoot[1] = P3;
  mMounted = TRUE;

  if (mRegistered) {
    /* 已注册（重复 CjkFontInit / Reload）：只换挂载点，绝不二次插链表。
       lv_fs_drv_register 无幂等保护（lv_fs.c:396 只是 lv_ll_ins_head），
       重复注册会让旧节点永久滞留在 LVGL 堆里。 */
    return EFI_SUCCESS;
  }

  lv_fs_drv_init (&mDrv);
  mDrv.letter       = FONT_FS_LETTER;
  mDrv.cache_size   = FONT_FS_READ_CACHE;
  mDrv.ready_cb     = FontFsReady;
  mDrv.open_cb      = FontFsOpen;
  mDrv.close_cb     = FontFsClose;
  mDrv.read_cb      = FontFsRead;
  mDrv.write_cb     = FontFsWrite;
  mDrv.seek_cb      = FontFsSeek;
  mDrv.tell_cb      = FontFsTell;
  mDrv.dir_open_cb  = FontFsDirOpen;
  mDrv.dir_read_cb  = FontFsDirRead;
  mDrv.dir_close_cb = FontFsDirClose;
  mDrv.user_data    = NULL;

  lv_fs_drv_register (&mDrv);
  mRegistered = TRUE;

  LOG ("FONT", "lv_fs '%c:' mounted esp=%p p3=%p cache=%u",
       FONT_FS_LETTER, (VOID *)Esp, (VOID *)P3, (UINTN)FONT_FS_READ_CACHE);

  return EFI_SUCCESS;
}

VOID
FontFsUnbind (
  VOID
  )
{
  mMounted = FALSE;
  mRoot[0] = NULL;
  mRoot[1] = NULL;
  /* 注册项留在 LVGL 链表里（9.2.2 没有 lv_fs_drv_unregister）；
     mMounted=FALSE 后 ready_cb 直接返回 FALSE，lv_fs_open 得到
     LV_FS_RES_HW_ERR（lv_fs.c:92-97），不会触达任何悬空 FS_OPS。 */
}

CHAR8
FontFsLetter (
  VOID
  )
{
  return mRegistered ? (CHAR8)FONT_FS_LETTER : 0;
}

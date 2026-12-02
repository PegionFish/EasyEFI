/** @file
  CJK 字体装配契约（S22 中文字体管线；头文件双环境可 include，实现 UEFI-only）。

  职责：把"中文能不能显示、用哪一档字号、当前降级到哪一层"这三件事收敛到一个库里，
  让 UI（S5/S7）只问一句话——"给我一个 N 像素的字体"——而不必关心字体从哪来。

  降级链（顺序可由 CJK_FONT_CONFIG.PreferBakedFirst 切换，默认烘焙优先）：
    ① 烘焙位图  lv_font_cjk_<px>        —— 链接进 .efi，零运行时成本，永远可用（若已生成）
    ② 外置 TTF  lv_tiny_ttf_create_data —— ESP/P3 上的 .ttf/.otf，用户可自行替换
    ③ LVGL 自带 lv_font_simsun_16_cjk   —— 仅 1118 汉字（本流实测统计，见
        docs/font-cjk-budget.md §2.2），需 lv_conf.h 打开 LV_FONT_SIMSUN_16_CJK
    ④ 纯 ASCII  lv_font_montserrat_14 / lv_font_unscii_16 —— 中文必然缺字（方框占位）
  命中的层由 CjkFontGetStatus/CjkFontGetNotice 报告，UI 必须把降级事实显示给用户
  （"字体降级"提示策略见 docs/font-cjk-budget.md §5.3）。

  本头的 include 约束（与 Contract/LvglPort.h 同规矩）
  --------------------------------------------------
  **禁止 include lvgl.h**：不链接 LVGL 的模块（纯逻辑库、宿主测试、诊断工具）
  也必须能安全 include 它。因此所有 LVGL 类型（lv_font_t*）在本契约里一律以
  `VOID *` 出现，实际类型是 `const lv_font_t *`；需要原生 LVGL API 的模块请
  #include <Library/LvglLib.h> 后自行转型。

  调用时序
  --------
    LvglPortInit ()            -- 必须先成功（lv_init 之后才能建 lv_font_t 对象）
      └─ CjkFontInit (&Cfg)    -- 本库：扫盘 → 载 TTF 进内存 → 建运行时字体对象
         while (Gui) { CjkFontGetDefault (&Font); lv_obj_set_style_text_font (...) }
       CjkFontDeinit ()        -- 必须在 LvglPortDeinit() **之前**：tiny_ttf 字体
                                    对象挂在 LVGL 堆上，lv_deinit 之后释放会踩内存
  CjkFontInit 幂等：已初始化时返回 EFI_ALREADY_STARTED（不重复建对象、不重复读盘）。
  CjkFontDeinit 幂等：未初始化时空转返回 EFI_SUCCESS。

  与 FsOps 的所有权约定（重要）
  ----------------------------
  CJK_FONT_CONFIG 里的 FsOps 指针是**借用**（与 VOLUME_INFO.Fs 同一裁决，见
  Include/Contract/FsOps.h 注释）：本库不调用 Destroy，也不得在卷缓存被销毁后
  继续使用。CjkFontReload() 用于"用户插盘/换字体后重扫"，会先释放旧字体对象。
**/
#ifndef LVGL_FONT_H
#define LVGL_FONT_H

#include "EfiCompat.h"
#include "FsOps.h"       /* FS_OPS（同目录契约；只用指针，不依赖其成员布局） */

/* 烘焙字体的字号档数上限 / 运行时字体对象缓存上限（超出即按需重建）。
   EasyEfiPkg.dec 为 leader 独占，故这三个阈值先走编译期宏（与 LvglPortLib 的
   LVGL_PORT_RENDER_PARTIAL 同一处置），接线后可提升为 PCD。 */
#define CJK_FONT_MAX_BAKED_TIERS   4
#define CJK_FONT_MAX_TTF_SIZES     4
#define CJK_FONT_PATH_CHARS_MAX    128     /* 命中路径的 CHAR16 容量（含 NUL） */
#define CJK_FONT_NAME_CHARS_MAX    48      /* 展示名（如 "Noto Sans SC"）容量 */

/* 默认字号：正文 20px、标题 26px。
   依据 design.md §3.6/AGENTS.md "高分屏 8px 字形不可读" 的教训：GUI 以
   "可读优先"取偏大字号；20px 是 4bpp 汉字保持笔画可辨的下限，再小就糊。
   烘焙档位若与请求字号不符，CjkFontGetSized 返回**最接近的可用档**并在
   Status.NearestSize 里如实标注。 */
#define CJK_FONT_DEFAULT_BODY_PX   20
#define CJK_FONT_DEFAULT_TITLE_PX  26

/* 外置字体搜索目录（卷内绝对路径，'\\' 与 '/' 皆可，FsOps 会规范化）。
   为什么 ESP 也搜（不只是 P3）：ESP 是 FAT32，**不依赖 ntfs-3g 驱动**即可读——
   字体放 ESP 时 P3 不可达也不会降级（docs/font-cjk-budget.md §4.2 决策依据）。 */
#define CJK_FONT_DIR_P3            L"\\EFI\\Fonts"
#define CJK_FONT_DIR_ESP           L"\\EFI\\Fonts"
#define CJK_FONT_DIR_LEGACY        L"\\Fonts"            /* 用户手工建目录的兜底 */
#define CJK_FONT_FILE_PREFERRED    L"easyefi-cjk.ttf"    /* 约定名，优先级最高 */

/** 当前生效的字体来源层（降级链的层号）。 */
typedef enum {
  CjkFontSourceNone = 0,     /* 未初始化或全部层都失败（UI 需显示致命提示） */
  CjkFontSourceBaked,        /* ① 烘焙位图（静态进 .efi） */
  CjkFontSourceTtf,          /* ② 外置 TTF/OTF，tiny_ttf 运行时渲染 */
  CjkFontSourceLvglSimsun,   /* ③ LVGL 自带 lv_font_simsun_16_cjk */
  CjkFontSourceAscii         /* ④ 仅 ASCII（中文显示为占位方框） */
} CJK_FONT_SOURCE;

/** CjkFontInit 入参。全 0/NULL 即"只用编译进来烘焙的字体 + 内置兜底"。 */
typedef struct {
  FS_OPS   *FsPrimary;       /* P3 资料区（用户可放替换字体）；NULL = 跳过该卷 */
  FS_OPS   *FsFallback;      /* 启动 ESP（FAT32，NTFS 挂了也能读）；NULL = 跳过 */
  UINT32    BodyPixelSize;   /* 0 → CJK_FONT_DEFAULT_BODY_PX */
  UINT32    TitlePixelSize;  /* 0 → CJK_FONT_DEFAULT_TITLE_PX */
  BOOLEAN   PreferBakedFirst;/* TRUE(默认)=烘焙优先（确定性、零首帧抖动）；
                                FALSE=TTF 优先（字形更全、任意字号，代价见下） */
  UINT32    MaxTtfBytes;     /* 外置字体文件大小上限，0 → 默认 32 MiB（防呆：
                                误放超大"全家桶"字体会吃光 UEFI 堆。实测各候选字体
                                体积与取值依据见 docs/font-cjk-budget.md §3——
                                曾定 16 MiB，会挡掉 Noto Sans SC Bold/可变字体与
                                msyh.ttc 等现实选择，2026-12-02 上调） */
} CJK_FONT_CONFIG;

/** 状态快照（UI 画"字体降级"横幅、诊断页、日志埋点都用它）。 */
typedef struct {
  BOOLEAN         Ready;
  CJK_FONT_SOURCE ActiveSource;                 /* CjkFontGetDefault 实际给的层 */
  CJK_FONT_SOURCE BestAvailable;                /* 链上最高可用层（可能未被选中） */
  UINT32          BodyPixelSize;
  UINT32          TitlePixelSize;
  UINT32          BakedSizes[CJK_FONT_MAX_BAKED_TIERS]; /* 已烘焙字号，0 填充 */
  UINTN           BakedGlyphCount;              /* 烘焙字形的最大 glyph_dsc 条数 */
  UINTN           TtfBytes;                     /* 已载入内存的 TTF 字节数；0=无 */
  UINT32          NearestSize;                  /* 请求字号 vs 实际字号不等时非 0 */
  EFI_STATUS      LastError;                    /* 链上最后一个失败码；成功为 EFI_SUCCESS */
  CHAR16          Location[CJK_FONT_PATH_CHARS_MAX];  /* 命中位置（"fs0:\EFI\Fonts\x.ttf" 风格） */
  CHAR16          DisplayName[CJK_FONT_NAME_CHARS_MAX];
} CJK_FONT_STATUS;

/**
  初始化字体装配。幂等。
  @param Cfg  配置；NULL = 全默认（不扫盘，仅烘焙 + 内置兜底）
  @retval EFI_SUCCESS          至少有一层可用（含 ④ 纯 ASCII——GUI 仍能跑）
  @retval EFI_ALREADY_STARTED  已初始化
  @retval EFI_INVALID_PARAMETER Cfg 字段非法（如字号 > 256）
  @retval EFI_OUT_OF_RESOURCES 连 ASCII 层都建不出来（LVGL 堆崩了，调用方应降级回 TUI）
  注：**读盘失败不是错误**（P3 上没有字体是正常出厂状态），只反映在 Status 里。
**/
EFI_STATUS EFIAPI CjkFontInit (IN CONST CJK_FONT_CONFIG *Cfg OPTIONAL);

/**
  反初始化：销毁本库建立的全部 lv_font_t 对象（tiny_ttf），再释放 TTF 内存池。
  顺序不可颠倒（tiny_ttf 对象内部缓存引用该内存；见 lv_tiny_ttf.c 的
  dsc->stream 不拥有 data 的语义——反过来也成立：先 free data 会让字体悬垂）。
  必须在 LvglPortDeinit() 之前调用。幂等。
**/
VOID EFIAPI CjkFontDeinit (VOID);

/**
  取一份字体给 UI。Font 的**实际类型是 `const lv_font_t *`**（见文件头说明）。
  @param PixelSize 期望像素高；0 = 正文档
  @param Font      输出，永不为 NULL（除非返回失败）
  @retval EFI_SUCCESS          已取到（Status.NearestSize 标注是否就近取档）
  @retval EFI_NOT_READY        未 Init
  @retval EFI_NOT_FOUND        该字号任何一层都拿不到（理论上不会发生：ASCII 层兜底）
**/
EFI_STATUS EFIAPI CjkFontGetSized (IN UINT32 PixelSize, OUT VOID **Font);

/** 正文字体（= CjkFontGetSized(Cfg.BodyPixelSize)）。 */
EFI_STATUS EFIAPI CjkFontGetDefault (OUT VOID **Font);

/** 标题字体（= CjkFontGetSized(Cfg.TitlePixelSize)）。 */
EFI_STATUS EFIAPI CjkFontGetTitle (OUT VOID **Font);

/**
  取 LVGL 等宽位图字体 lv_font_unscii_16 用于**路径/偏移量列**（编辑器式对齐）。
  未开 LV_FONT_UNSCII_16 时返回 EFI_NOT_FOUND（调用方回退 CjkFontGetDefault，
  接受不等宽）。存在的理由：FM 的字节数列要右对齐，比例字体下会抖。
**/
EFI_STATUS EFIAPI CjkFontGetMono (OUT VOID **Font);

/** 状态快照。未初始化时 Ready=FALSE、ActiveSource=None，其余清零。 */
EFI_STATUS EFIAPI CjkFontGetStatus (OUT CJK_FONT_STATUS *Status);

/**
  重扫外置字体（用户插盘 / 复制新字体 / 切换卷后调用）。
  等价于 Deinit + Init(旧 Cfg 换卷)，但保留 Cfg 其余字段。
  @param FsPrimary   新 P3（NULL = 沿用上次的 FsPrimary）
  @param FsFallback  新 ESP（NULL = 沿用）
  @retval EFI_SUCCESS / EFI_NOT_INITIALIZED(EFI_NOT_READY) / 同 Init 的失败码
**/
EFI_STATUS EFIAPI CjkFontReload (IN FS_OPS *FsPrimary OPTIONAL, IN FS_OPS *FsFallback OPTIONAL);

/**
  来源层名（UTF-8，可直接塞 lv_label_set_text）。
  @param Source 层号
  @return 静态字符串，永不 NULL：如 "内置位图" / "外置 TTF" / "LVGL 自带" / "仅 ASCII"
**/
CONST CHAR8 * EFIAPI CjkFontSourceName (IN CJK_FONT_SOURCE Source);

/**
  降级提示文案（UTF-8，静态常量；NULL = 一切正常无需提示）。
  UI 策略（docs/font-cjk-budget.md §5.3）：非 NULL 时在窗口标题栏下方画一条
  一次性横幅（不弹窗、不阻塞、任意键消除），文案已含"怎么修"。
**/
CONST CHAR8 * EFIAPI CjkFontGetNotice (VOID);

#endif /* LVGL_FONT_H */

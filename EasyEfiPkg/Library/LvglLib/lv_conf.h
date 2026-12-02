/**
 * @file lv_conf.h
 * EasyEFI 的 LVGL v9.2.2 配置（EDK2 / UEFI DXE 环境，X64 + AARCH64）。
 *
 * 本文件是 lv_conf_template.h 的**精简派生**：只写与固件环境有关的项，
 * 其余全部由 lv_conf_internal.h 的上游默认值兜底（上游默认已是
 * "无 libc / 无日志 / 无重型库" 取向）。刻意不做整份拷贝——拷贝越多，
 * 升级 9.x 时"配置里留着上游已删除的宏"这种隐性漂移越难发现。
 *
 * 宏名核对方法（改动前必跑，本机或服务器都可，只读）：
 *     SRC=third_party/lvgl
 *     grep -oE '^ *#define +LV_[A-Z0-9_]+' $SRC/src/lv_conf_internal.h | awk '{print $2}' | sort -u > /tmp/up.txt
 *     grep -oE '^ *#define +LV_[A-Z0-9_]+' $SRC/lv_conf_template.h      | awk '{print $2}' | sort -u > /tmp/tp.txt
 *     grep -oE '^ *#define +LV_[A-Z0-9_]+' EasyEfiPkg/Library/LvglLib/lv_conf.h | awk '{print $2}' | sort -u \
 *       | while read m; do grep -qxF "$m" /tmp/up.txt /tmp/tp.txt || echo "NOT IN UPSTREAM: $m"; done
 *   注意上游模板里带 Tab 的行（如 LV_USE_PRIVATE_API）需要 awk 按空白切分，
 *   上面命令已覆盖；grep 结果为空即表示全部宏名真实存在。
 *
 * 编码与行尾：UTF-8、**无 BOM**、LF。本项目 X64 走 CLANGDWARF、AARCH64 走
 * GCC，两者默认按 UTF-8 解码源文件，中文注释安全。若将来改用 MSVC/VS20xx
 * 编译本模块，必须给该模块加 /utf-8（否则 cp936 解码三字节汉字后紧跟的星号+斜杠
 * 两个字符会被当成注释结束符，把这段注释从中间截断，导致紧随其后的 #define 失效
 * ——先例项目在 Windows 上踩过。本行就是活例子：那两个字符直接写进来会立刻闭合
 * 本注释，所以这里只用文字描述，不写原文）。
 *
 * 本文件被 lv_conf_internal.h include，因此**不要**在这里 include 任何头文件
 * （上游模板同一告诫）；需要类型时用 `LV_CONF_SKIP` 场景之外的做法：只在宏里
 * 惰性引用符号名（展开发生在调用点，声明由其所在 TU 负责）。
 */

#ifndef LV_CONF_H
#define LV_CONF_H

/* ========================================================================
 * 1. 颜色与渲染契约（与 LvglPortLib/DisplayGop.c 成对，勿单独改）
 * ====================================================================== */

/* 32bpp => LV_COLOR_FORMAT_XRGB8888，内存字节序 B,G,R,X，与
 * EFI_GRAPHICS_OUTPUT_BLT_PIXEL 逐字节一致：GOP Blt 零像素转换。
 * 16bpp（上游默认）需要逐像素转换，1080p 下不可接受。 */
#define LV_COLOR_DEPTH 32

/* flush 源行跨距必须恰为 屏宽×4，DisplayGop.c 直接用 pitch 作为 Blt 的
 * SourceStride；一旦 stride 被插对齐填充，脏区会画歪。保持上游默认 1。 */
#define LV_DRAW_BUF_STRIDE_ALIGN 1

/* 缓冲起始对齐：上游默认 4。移植层后备缓冲来自 AllocatePool
 * （8 字节对齐），无论取 4 还是 8 都满足，故沿用 4 不改行为。 */
#define LV_DRAW_BUF_ALIGN 4

/* 软件渲染器：上游默认 NONE，但显式钉住——AARCH64 上若被 Kconfig/环境
 * 翻成 NEON/HELIUM，会去包含平台汇编头，EDK2 环境里没有。 */
#define LV_USE_DRAW_SW_ASM LV_DRAW_SW_ASM_NONE

/* DXE 阶段单线程，软件渲染单元固定 1（>1 需要 OS 抽象与真线程）。 */
#define LV_DRAW_SW_DRAW_UNIT_CNT 1

/* 无操作系统：LVGL 的 osal 走 LV_OS_NONE 空实现（互斥量为 no-op）。 */
#define LV_USE_OS LV_OS_NONE

/* 33ms ≈ 30fps 重绘周期；LvglPortPoll() 以 1ms 周期定时器泵事件，
 * lv_timer_handler() 内部按本值节流，无需额外帧率控制。 */
#define LV_DEF_REFR_PERIOD 33

/* ========================================================================
 * 2. stdlib 后端（关键选型，见 docs/pins/S22-lvgl.md）
 * ====================================================================== */

/* MALLOC = CUSTOM：UEFI 池没有 realloc 语义，且内置 tlsf 需要预留一整块
 * 静态池。LvglPortLib/MemAlloc.c 提供 9.2.2 要求的完整 core 符号集：
 *   lv_mem_init / lv_mem_deinit / lv_mem_add_pool / lv_mem_remove_pool
 *   lv_malloc_core / lv_realloc_core / lv_free_core
 *   lv_mem_monitor_core / lv_mem_test_core
 * （对照 src/stdlib/lv_mem.h；BUILTIN 的 LV_MEM_POOL_INCLUDE/SIZE/ALLOC 三项
 * 因此不需要配置。） */
#define LV_USE_STDLIB_MALLOC LV_STDLIB_CUSTOM

/* STRING / SPRINTF = BUILTIN（结论，不是默认值巧合）：
 *  - 固件里没有 libc，CLIB 分支会包含 <string.h>/<stdio.h> 并调 libc 符号；
 *  - CUSTOM 分支要求适配层自己实现 lv_string.h 声明的**全部 12 个**函数
 *    （lv_memcpy/lv_memset/lv_memmove/lv_memcmp/lv_strlen/lv_strlcpy/
 *     lv_strncpy/lv_strcpy/lv_strcmp/lv_strdup/lv_strcat/lv_strncat，
 *     见 src/stdlib/lv_string.h；v9.2.2 **不存在** lv_memcpy_core 这类
 *     *_core 命名），收益只有"少编 1 个 .c"，却要移植层背 12 个函数的
 *    正确性与测试；
 *  - BUILTIN 版是纯 C、只用 lv_malloc/lv_free，因而自动落到我们的
 *    AllocatePool 钩子上，无额外符号需求。
 * SPRINTF 同理：BUILTIN 自带 lv_snprintf 实现，不碰 <stdio.h>。 */
#define LV_USE_STDLIB_STRING LV_STDLIB_BUILTIN
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_BUILTIN

/* ========================================================================
 * 3. 主题 / 日志 / 断言
 * ====================================================================== */

#define LV_USE_THEME_DEFAULT 1
/* 默认主题的浅色配色在深色 GUI 上不可读（先例结论）；本项目 UI 走深色。 */
#define LV_THEME_DEFAULT_DARK 1

/* 固件无 stdout；诊断走 LogLib（写 P3 资料区日志文件）。 */
#define LV_USE_LOG 0
#define LV_LOG_PRINTF 0

/* 断言在 RELEASE 关闭：EDK2 的 RELEASE 构建会定义 MDEPKG_NDEBUG
 * （已在 Build/EasyEfiPkg/RELEASE_GCC 的 .i 预处理输出里实测到该宏），
 * 正好用它区分 DEBUG/NOOPT 与 RELEASE。DEBUG 只保留代价极小的
 * NULL / MALLOC 两项；STYLE/OBJ/MEM_INTEGRITY 恒关（慢、且移植层
 * 在 LvglPortInit() 里已显式跑 lv_mem_test()）。 */
#ifndef MDEPKG_NDEBUG
    #define LV_USE_ASSERT_NULL 1
    #define LV_USE_ASSERT_MALLOC 1
#else
    #define LV_USE_ASSERT_NULL 0
    #define LV_USE_ASSERT_MALLOC 0
#endif
#define LV_USE_ASSERT_STYLE 0
#define LV_USE_ASSERT_OBJ 0
#define LV_USE_ASSERT_MEM_INTEGRITY 0

/* 断言触发后的行为：上游默认 while(1) 停机。GUI 起不来时"整机冻住"
 * 是最难诊断的形态，故留一个可选钩子：给模块加
 *   -DLVGL_PORT_ASSERT_HOOK=1
 * 并由 LvglPortLib 实现 LvglAssertFail()（先 LogLib 落盘再 CpuDeadLoop）。
 * 默认不开，避免引入未定义符号。 */
#ifdef LVGL_PORT_ASSERT_HOOK
    #define LV_ASSERT_HANDLER  LvglAssertFail(__FILE__, __LINE__)
#else
    #define LV_ASSERT_HANDLER  while(1);
#endif
/* LV_ASSERT_HANDLER_INCLUDE 保持上游默认 <stdint.h>（freestanding 可得）。 */

/* 向消费方开放 lvgl_private.h（控件私有结构，如 lv_dropdown_t）：
 * LVGL v9 没有公开的"清除选中/读取控件内部态"API，GUI 层需要读这些字段。
 * 只影响头文件可见性，不改变库行为（lvgl.h 第 123 行的开关）。 */
#define LV_USE_PRIVATE_API 1

/* ========================================================================
 * 4. 字体（中文可读是本阶段的核心目标）
 * ====================================================================== */

/* 高分屏 8px 字形不可读（AGENTS.md 已知风险）→ 西文最小可用取 14/16。
 * 24/32 两档是 GUI 契约的字号体系要求的：Contract/GuiView.h 定义
 * GUI_FONT_PX_SMALL=16 / MEDIUM=24 / LARGE=32，且 UI 的 DPI 离散缩放档
 * （1x/1.5x/2x）会把正文推到 24。上游 montserrat_*.c 全部在 [Sources] 里
 * （EXCLUDE_DEFAULTS 为空），未开启的字号被各自文件头的 #if 编空，所以
 * 开这一档不需要动 INF；单档体积约 1–3 KB（95 字形 4bpp），可忽略。
 * 中文 24/32 由 LvglFontCjkLib 的烘焙档或 tiny_ttf 提供，与这里无关。 */
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_16 1
#define LV_FONT_MONTSERRAT_24 1
#define LV_FONT_MONTSERRAT_32 1

/* 等宽位图字体：文件管理器/编辑器的列对齐用它（先例同用途）。 */
#define LV_FONT_UNSCII_16 1

/* 临时过渡：上游 simsun 16px CJK 只含 1000 个常用字形，够把菜单/提示的
 * 中文跑通；正式中文覆盖由 S22 的 CJK 字体流（重生成字库）替换。
 * 替换时：把 lv_font_simsun* 从 gen-lvgl-sources.py 的排除清单加入，
 * 并用 --add 挂上我们自己的 lv_font_simsun_16_cjk.c，避免重复符号。 */
#define LV_FONT_SIMSUN_16_CJK 1

/* 默认字号取 16：菜单/列表在 1080p 上直接可读，避免"进 GUI 还是小字"。 */
#define LV_FONT_DEFAULT &lv_font_montserrat_16

/* 恒关（上游默认 0）：位图字体的 range/letter_count 打包宽度与此相关，
 * 打开后按非 LARGE 生成的字库数据会被错读。CJK 字体流若单字区超过
 * 256 个连续码位再打开，并且必须与字库生成参数一致（成对改动）。 */
#define LV_FONT_FMT_TXT_LARGE 0

/* ========================================================================
 * 5. TTF 运行时渲染（LV_USE_TINY_TTF）
 * ====================================================================== */

/* 打开理由：中文覆盖无法靠 1000 字位图字库长期解决，运行时按字号光栅化
 * TTF（含系统字体文件）是长期路径。注意：本项会引入 stb_truetype，而
 * stb 原版依赖 <math.h>/<string.h>/<assert.h> 与 libm —— 见下方覆盖块。
 * 如果暂时不想背这 4 个 double 函数，把本行改 0：中文退回
 * LV_FONT_SIMSUN_16_CJK，LvglLib 仍可编译（静态库阶段不解析符号）。 */
#define LV_USE_TINY_TTF 1

/* 支持从 lv_fs 读字体文件（UEFI 侧由自定义 fs 驱动注册盘符后再用）；
 * lv_fs 核心不依赖任何 LV_USE_FS_*，POSIX/STDIO/WIN32 三个都关。 */
#define LV_TINY_TTF_FILE_SUPPORT 1

/* 字形缓存槽数。16px CJK 位图约 16*16=256 像素 × 0.5B/px（4bpp）≈128B，
 * 加元数据 256 槽约几十 KB，走 AllocatePool 可接受；实机若内存吃紧下调。 */
#define LV_TINY_TTF_CACHE_GLYPH_CNT 256

/* ---- stb_truetype（src/libs/tiny_ttf）依赖收敛 --------------------------
 * stb 的每个 libc/libm 依赖都被自己的 #ifndef 包着，所以在这里先定义即可
 * 让它不去 #include <math.h>/<string.h>/<assert.h>。上游 LVGL 没做这层，
 * 是 EDK2 环境下必须补的一环（否则预处理直接找不到头文件）。
 * 前 8 项零成本：memcpy/memset/strlen 用 LVGL 自带实现（BUILTIN string），
 * assert 去掉（固件里停机不如继续渲染），floor/ceil/fabs/sqrt 用编译器
 * 内建（X64 roundsd/sqrtsd、AARCH64 frintm/fsqrt，都是指令级、不产生
 * libm 调用；显式写 __builtin_ 形式，-fno-builtin 也仍然有效）。
 * 后 4 项（pow/fmod/cos/acos）没有指令支持，stb 在三次曲线求解
 * （stbtt__solve_cubic / stbtt__compute_crossings_x / stbtt__cuberoot）里
 * 确实会调——必须由移植层提供实现：
 *   待接线：在 EasyEfiPkg/Library/LvglPortLib 增加一个 .c（如 LvglMath.c）
 *   实现下列 4 个符号，或引入带浮点数学的库；否则 Launcher 的最终链接会
 *   报这 4 个未定义符号（LvglLib 本身是静态库，不解析符号，仍能编过）。
 * 约定：返回 double、参数 double，不做 errno，精度按光栅化需求即可。 */
#if LV_USE_TINY_TTF
    #define STBTT_assert(x)      do {} while(0)
    #define STBTT_memcpy(d, s, n) lv_memcpy((d), (s), (n))
    #define STBTT_memset(d, v, n) lv_memset((d), (v), (n))
    #define STBTT_strlen(s)       lv_strlen(s)
    #define STBTT_ifloor(x)       ((int) __builtin_floor(x))
    #define STBTT_iceil(x)        ((int) __builtin_ceil(x))
    #define STBTT_fabs(x)         ((float) __builtin_fabs(x))
    #define STBTT_sqrt(x)         ((float) __builtin_sqrt(x))
    #define STBTT_pow(x, y)       LvglStbPow((double)(x), (double)(y))
    #define STBTT_fmod(x, y)      LvglStbFmod((double)(x), (double)(y))
    #define STBTT_cos(x)          LvglStbCos((double)(x))
    #define STBTT_acos(x)         LvglStbAcos((double)(x))

    /* 声明放在 lv_conf.h：每个含 tiny_ttf 的 TU 都会经过这里。
     * （模板告诫"别在 lv_conf.h 里 include 头文件"，纯原型不受此限。） */
    double LvglStbPow(double x, double y);
    double LvglStbFmod(double x, double y);
    double LvglStbCos(double x);
    double LvglStbAcos(double x);
#endif /* LV_USE_TINY_TTF */

/* ========================================================================
 * 6. 显式关闭的重型/无关组件
 * ====================================================================== */

/* 上游默认多为 0，这里钉死是防止 lv_conf_internal.h 的 Kconfig 分支
 * （CONFIG_LV_*）或将来 lv_conf 拷贝片段把体积大、依赖外部库的项带进来。 */

/* 矢量/动画：thorvg 是 C++（~90 个 .cpp）+ rapidjson；rlottie 亦然。 */
#define LV_USE_THORVG_INTERNAL 0
#define LV_USE_THORVG_EXTERNAL 0
#define LV_USE_RLOTTIE 0

/* 字体后端二选一：tiny_ttf 已开，freetype 需要目标平台编译 FreeType。 */
#define LV_USE_FREETYPE 0

/* 图像解码：文件管理器只显示 BMP/PNG？先只用 LVGL 原生格式，
 * 外部解码库（libpng/libjpeg/lodepng/tjpgd/gif/qrcode/barcode/ffmpeg）全关。
 * 注：lodepng/tjpgd/qrcode/barcode 上游默认即 0，仍显式写出以便评审。 */
#define LV_USE_GIF 0
#define LV_USE_QRCODE 0
#define LV_USE_BARCODE 0
#define LV_USE_LODEPNG 0
#define LV_USE_TJPGD 0
#define LV_USE_LIBPNG 0
#define LV_USE_LIBJPEG_TURBO 0
#define LV_USE_FFMPEG 0
#define LV_USE_LZ4_INTERNAL 0
#define LV_USE_LZ4_EXTERNAL 0

/* 文件系统后端：UEFI 用自定义 lv_fs_drv（后续流），POSIX/STDIO/WIN32/
 * FATFS/LITTLEFS/MEMFS 都不需要。 */
#define LV_USE_FS_STDIO 0
#define LV_USE_FS_POSIX 0
#define LV_USE_FS_WIN32 0
#define LV_USE_FS_FATFS 0
#define LV_USE_FS_LITTLEFS 0
#define LV_USE_FS_MEMFS 0

/* 运行时自监测（FPS/内存表）会往屏幕上画东西；诊断走 LogLib。 */
#define LV_USE_SYSMON 0
#define LV_USE_PERF_MONITOR 0
#define LV_USE_MEM_MONITOR 0

/* 其它非必需、且会拉入额外代码路径的项。 */
#define LV_USE_SNAPSHOT 0
#define LV_USE_OBJ_PROPERTY 0
#define LV_USE_OBJ_PROPERTY_NAME 0
#define LV_USE_IMGFONT 0
#define LV_USE_FLOAT 0

/* 控件：全部沿用上游默认（绝大多数默认 1）。文件管理器/编辑器需要的
 * label/button/list/table/textarea/dropdown/checkbox/slider/switch/... 均在
 * 默认集合内；若首体积过大再在这里逐个关（关一个 = 少编一个 widgets 目录下的 .c，
 * 但 [Sources] 由脚本全量列出，LVGL 的 #if 会把实现编空，链接不会报错）。 */

#endif /* LV_CONF_H */

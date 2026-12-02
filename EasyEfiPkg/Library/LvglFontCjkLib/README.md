# LvglFontCjkLib — 中文字体装配（S22）

一句话：**UI 只问"给我一个 N 像素的字体"，本库负责回答"从哪来、降到哪一层、怎么修"。**

契约（签名/类型/宏一律以 `../../Include/Contract/LvglFont.h` 为准，已冻结）：
`CjkFontInit/Deinit/GetSized/GetDefault/GetTitle/GetMono/GetStatus/Reload/SourceName/GetNotice`。
实现是单文件 `CjkFont.c`（本仓库第一个把"决策 + I/O + LVGL 对象生命周期"放在同一
编译单元的字体库，理由见下"为什么不再分 FontLoad/FontBind"）。

## 1. 降级链

| 层 | 来源 | 谁拥有内存 | 特点 |
|---|---|---|---|
| ① `CjkFontSourceBaked` | `tools/font/gen-cjk-font.sh` 烘焙的 `lv_font_cjk_<px>`，静态进 .efi | 链接期 | 零运行时成本、零首帧抖动；字号只有脚本那几档 |
| ② `CjkFontSourceTtf` | ESP/P3 上的 `.ttf/.otf`，FsOps 读进 `AllocatePool` → `lv_tiny_ttf_create_data_ex` | **本库**（4 个字号槽共享同一份镜像） | 任意字号、字形最全；代价是读盘 + 每字号一份字形缓存 |
| ③ `CjkFontSourceLvglSimsun` | `lv_font_simsun_16_cjk`（仅 16px，**实测 1118 汉字**） | LVGL 静态 | 永远在，但生僻字是方框 |
| ④ `CjkFontSourceAscii` | `lv_font_montserrat_16/14`（更小的请求给 14） | LVGL 静态 | 中文必为占位方框 |

顺序由 `CJK_FONT_CONFIG.PreferBakedFirst` 决定（出厂建议 `TRUE`：确定性优先）。
一个例外写死在 `CjkResolve()` 里：烘焙档与请求字号相差 **>4px** 且 TTF 在位时让给
TTF——"给你 16px 去填 24px 的位置"糊得比首帧抖动更难看。夹取边界：
`[CJK_FONT_PX_MIN=8, CJK_FONT_PX_MAX=128]`，越界不报错，就近给并在
`Status.NearestSize` 如实标注。

时序（契约已写明，不可颠倒）：

```
LvglPortInit() → CjkFontInit(&Cfg) → 绘制循环 → CjkFontDeinit() → LvglPortDeinit()
```

`Init/Reload` 入口用 `LvglPortDisplayReady()` 守这个前置条件，不满足直接
`EFI_NOT_READY`（LVGL 没初始化就建 tiny_ttf 对象 = 往未就绪的全局态挂缓存）。
`CjkFontDeinit` 的释放顺序是**先 destroy 全部字体对象、后 FreePool 镜像**——已核对
`third_party/lvgl/src/libs/tiny_ttf/lv_tiny_ttf.c:151-169`：destroy 不释放 `data`，
所以 `data` 悬垂比字体对象悬垂更致命，顺序反了就是绘制期 UAF。

## 2. 烘焙层为什么用 `__has_include` 探测

位图产物要 `lv_font_conv`（Node 程序）才能生成，而**两台构建机都没有 node**
（内网 Fedora 装不上，Windows 侧也没有）。如果 INF 里写死
`generated/lv_font_cjk_16.c`，没跑过脚本的机器直接构建失败；如果写个空 .c 占位，
又会造出"字体已烘焙"的假状态。

所以 `CjkFont.c` 只做一件事：

```c
#if defined(__has_include)
# if __has_include("LvglFontCjkBaked.h")        // 也接受 generated/ 下同名文件
#  include "LvglFontCjkBaked.h"
# elif __has_include("generated/LvglFontCjkBaked.h")
#  include "generated/LvglFontCjkBaked.h"
# endif
#endif
```

探测不到时，本文件里那张 `gCjkBakedFonts[] = { {0,NULL,0,0} }` 空表让 ① 层在编译期
整层消失，链从 ② 开始（`Status.BakedSizes[]` 全 0、`BakedGlyphCount` 为 0），**INF 不用动**。

### 有 node 的机器上怎么启用 ①（3 步，聚合头由脚本一起生成）

```bash
cd D:/EasyEFI
# 1) 生成（需 export https_proxy=http://127.0.0.1:10808；脚本缺依赖时拒绝写占位产物）
#    产物三件：generated/lv_font_cjk_<px>.c ×N、generated/baked-fonts.inc、
#              generated/LvglFontCjkBaked.h（聚合头，脚本自己写，含 include guard）
bash tools/font/gen-cjk-font.sh --font /d/path/NotoSansSC-Regular.otf --sizes "16 24"
# 2) 把 .c 接进 LvglLib.inf 的 [Sources]（脚本最后一行会把这条命令原样打出来，照抄即可）。
#    漏这步 = 聚合头有 extern 声明、表有指针，但符号没人定义 → 链接期 undefined symbol。
python3 scripts/gen-lvgl-sources.py --add "../LvglFontCjkLib/generated/lv_font_cjk_16.c" \
                                    --add "../LvglFontCjkLib/generated/lv_font_cjk_24.c"
# 3) 重新构建；Status.BakedSizes 出现 16/24 即生效
bash scripts/build-one.sh EasyEfiPkg/Library/LvglFontCjkLib/LvglFontCjkLib.inf AARCH64
```

第 2 步那个脚本会**整份重写** `LvglLib.inf`（文件头 `LvglLib.inf:5-9` 自己声明 "GENERATED
FILE - every part of it, including the [Sources] list, is rewritten"），所以**以后每次**重跑
`gen-lvgl-sources.py` 都得把同样的 `--add` 带上，否则烘焙源静默掉出清单（改完可用
`python3 scripts/gen-lvgl-sources.py --check` 只比对不写盘）；`gen-cjk-font.sh:16` 与
`:556-558` 就是为这种情况留的告警。**反向约束**：`LvglFontCjkLib.inf` 自己的 `[Sources]`
**不能**列 `generated/*.c`（没跑过脚本的机器会 BaseTools 报缺源文件直接炸；脚本 `:540-544`
会拦这条，命中即 `rc=6`）。

**不要再手写 `LvglFontCjkBaked.h`**：上面那段预处理探测的顺序是"与本文件平级"优先于
`generated/`，手写一份就等于把脚本产物盖掉，之后
换字号/换字重时新 `generated/` 会被静默忽略 —— 这类"烘焙了但没生效"最难归因。
确实需要手写（例如把聚合头放到别处）时，先 `bash tools/font/gen-cjk-font.sh --check-only`：
它校验产物四处自洽（`lv_font_cjk_<px>.c` / `baked-fonts.inc` / `LvglFontCjkBaked.h` /
`LvglLib.inf` 的 `[Sources]`，见脚本 `:141-143`、`:489-495`），其中对聚合头查的就是那三处
include（`<Library/LvglLib.h>`、`../BakedFonts.h`、`baked-fonts.inc`）加 include guard
（`tools/font/gen-cjk-font.sh:526-529`）。

前提：`generated/baked-fonts.inc`（脚本产物）**定义** `gCjkBakedFonts[]`，条目形如
`{ 16, &lv_font_cjk_16, 字形数, 位图字节 }`，表尾 `{0,NULL,0,0}` 哨兵——脚本已是这个
格式，本库只消费。许可约束照 `gen-cjk-font.sh` 头部：**禁止把微软 simsun.ttc 烘焙进镜像**。

## 3. 外置字体放哪里（给用户的"怎么修"）

扫描顺序完全确定，先命中的胜出：

```
ESP(FAT32) → P3(NTFS)                     ← ESP 先：FAT32 不依赖 ntfs-3g 驱动在位
  \EFI\Fonts\easyefi-cjk.ttf               ← 约定名，优先级最高
  \EFI\Fonts\<名字序第一个>.ttf|.otf
  \Fonts\easyefi-cjk.ttf                   ← 用户手工建目录的兜底
  \Fonts\<名字序第一个>.ttf|.otf
```

* 为什么 **ESP 优先**：P3 是 NTFS，靠第三方驱动；驱动没在位时若字体只在 P3，界面
  直接降到 ③/④。放 ESP 就没这个耦合——这也是 `Status.Location` 里 `ESP:` / `P3:`
  前缀存在的原因（实机排障时一眼看出命中的是哪块盘）。
* 为什么**不收 `.ttc`**：集合只有第 0 面可用（`stbtt_GetFontOffsetForIndex(data, 0)`），
  而 Windows 的 `.ttc` 基本都是不允许再分发的厂用字体（simsun.ttc 18,316,748 B、
  msyh.ttc 19,704,352 B、msjh.ttc 21,404,172 B —— 2026-12-02 实测）。
  `CjkLooksLikeFont()` 仍接受 `ttcf` 魔数（万一用户手工把第 0 面另存出来），但目录扫描按扩展名挡掉。
* 上限：`Cfg->MaxTtfBytes`，传 0 → 默认 **32 MiB**（2026-12-02 从 16 MiB 上调：
  旧值会挡掉 Noto Sans SC Bold 17,002,248 B、可变字体 17,773,244 B 这些现实选择；
  实测表与依据见 `docs/font-cjk-budget.md` §3。防呆目的仍在——Windows 上最大的
  CJK 文件 mingliub.ttc 37,112,128 B 依旧被拒）。
  超标是 `EFI_SECURITY_VIOLATION` 语义：不是"找不到"，`Status.LastError` 里能区分。
* 载入后还会做一次 `CjkProbeTtf()`（小字号试建 → 立即 destroy）：坏文件在 Init
  阶段就被拒，不会拖到绘制期变成"满屏方框"这种无法归因的现象。
* 换了字体文件后调 `CjkFontReload(NULL, NULL)`（或带新卷指针）即可，无需重启。

## 4. 运行时结构

* **字号槽**：`CJK_FONT_MAX_TTF_SIZES = 4` 个，同一份 `TtfData` 喂多个 `PixelSize`
  （tiny_ttf 的 `create_data` 只记指针不拷贝）。槽满时按 **LRU** 淘汰
  （先 `CjkCachePurgeFont` 再 `lv_tiny_ttf_destroy`）——UI 字号稳定，LFU/FIFO 都可能
  把正在用的正文档踢掉。
* **结果缓存**：`CjkFontGetSized` 查一张 8 项 `{WantPx → font, usedPx, source}` 表，
  命中即返回，**不分配、不打日志**（AGENTS.md 的 hot-path 禁令；LogLib 每条都 Flush
  到 NTFS，一次小写就是毫秒级）。日志只在 `Init/Reload/Deinit`，失败细节走 `LastError`。
* **内存预算**（② 层，需在实机/QEMU 复核）：`TtfBytes ≤ 32 MiB` + 每槽字形缓存
  `LV_TINY_TTF_CACHE_GLYPH_CNT = 256` 项（26px 4bpp 字形约 0.4 KB/项 → 单槽最坏
  ~100 KB，4 槽 ~400 KB）。若实机 UEFI 堆吃紧，先调小 lv_conf.h 的 CACHE_GLYPH_CNT，
  再考虑减 `CJK_FONT_MAX_TTF_SIZES`。

## 5. 状态与横幅

`CjkFontGetStatus` 在**未初始化时也填结构体**（Ready=FALSE、Source=None、其余清零）
再返回 `EFI_NOT_READY`，所以 UI 可以无条件按 `Status` 画横幅，不必为返回值分叉。

`CjkFontGetNotice()` 的语言是刻意分开的：降到 ④（只剩拉丁字体）时，中文提示本身
就会渲染成方框 = 等于没提示。因此
①② → `NULL`；③ → 中文（simsun 覆盖这些字）；④/未就绪 → 纯 ASCII 英文。
每条都自带"放哪个文件、然后重载"。

`CjkFontGetMono()` 返回 `&lv_font_unscii_16`（等宽，给 FM 的字节数列右对齐）。
它不依赖 `Ready`——静态符号，没 Init 也能给。

## 6. 遗留文件（不参与编译）

* `FontBindInternal.h` + 计划中的 `FontLoad.c/FontBind.c`：上一轮被截断时的
  "纯逻辑层不 include lvgl" 分层方案。本轮把主体收敛为 `CjkFont.c` 单文件后，
  这个缝没有实际收益（本库必须自己读盘建对象，宿主侧没有可复用的调用方），
  且分文件会带来"缓存/槽位状态跨编译单元"的真实风险，故未采用。**未从 INF 移除
  说明**：见 INF `[Sources]` 注释。
* `LvFsDriver.c`：FsOps → `lv_fs_drv` 的 'E' 盘桥（路线 A′，给
  `lv_binfont_create` / `lv_img_set_src("E:/…")` 用）。本库主路径走 `create_data`，
  用不到它；文件本身保留待后续图标/位图字体流启用（其头注释也写明"不注册也不影响
  本库的 TTF 主路径"）。

## 7. 状态

本机（Windows，无 edk2 树、无 gcc/make/node/python）**未编译、未测试**，只做了符号级
核对：`lv_tiny_ttf_create_data_ex/destroy`、`LV_FONT_KERNING_NONE`、
`lv_font_simsun_16_cjk / lv_font_montserrat_14|16 / lv_font_unscii_16`、
`LvglPortDisplayReady`、FILE_GUID 唯一性，均已对照
`third_party/lvgl` 与仓库内 `.inf` 核实存在。首编由 leader 在构建服务器接线后完成。

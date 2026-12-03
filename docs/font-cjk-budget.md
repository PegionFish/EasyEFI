# EasyEFI 中文字体管线：体积预算与决策依据（S22）

被这些文件引用（章节号即引用锚点，改动时请保持编号稳定）：
`EasyEfiPkg/Include/Contract/LvglFont.h`（§2.2、§4.2、§5.3）、
`EasyEfiPkg/Library/LvglFontCjkLib/{LvglFontCjkLib.inf,FontBindInternal.h,LvFsDriver.c}`（§2.1、§4、§7）、
`tools/font/gen-cjk-font.sh`（§5、§6、§7）、`tools/font/make-charset.sh`（§2.3）、
`tools/font/charset/common-3500.txt`（§2.1）。

**本文的数据分两类，标注得很清楚**：`实测` = 本轮在 `D:\EasyEFI` 用命令跑出来的（命令一并给出，任何人可复现）；
`估算` = 由实测常量推出来的算术结果，**不是**跑过 lv_font_conv 得到的产物体积。
本机（Windows）**没有 node**，`lv_font_conv` 跑不了，所以烘焙产物至今不存在，这一点在 §8 列为未决。

---

## 1. 结论

| 项 | 决定 | 依据 |
|---|---|---|
| 首版字号档 | **16px + 24px** 两档烘焙；32px 只给标题，按需再加 | §3 体积、`Contract/GuiView.h` 的 `GUI_FONT_PX_SMALL/MEDIUM/LARGE = 16/24/32` |
| 中文长期路径 | 外置 TTF（`lv_tiny_ttf`）为主，烘焙位图为"确定性兜底" | §4.1 |
| 首版默认顺序 | **烘焙优先**（`PreferBakedFirst = TRUE`） | §4.1：首帧不抖动、不依赖读盘 |
| 字体文件位置 | `\EFI\Fonts\easyefi-cjk.ttf`，**ESP 与 P3 都搜** | §4.2 |
| 字体许可证 | OFL / 免费商用（Noto Sans SC）；**禁止 simsun.ttc** | §6 |
| 字体源文件 | `third_party/fonts/fetch.sh` 锁定 `NotoSansCJKsc-Regular.otf`（15.67 MiB，SHA256 校验，不入库） | §6 |
| 外置字体上限 | `MaxTtfBytes` 默认 **32 MiB**（原 16 MiB 会拒掉现实候选） | §3 |
| 西文 | `montserrat_14/16/24/32` + `unscii_16`（等宽列对齐） | `lv_conf.h` §4 已置 1 |

---

## 2. 字表（烘焙字符集）

两份字表在 `tools/font/charset/`，都是**逐行一字 + `#` 注释头**的格式（`FsOps`/`lv_font_conv` 都用码位列表，不解析富格式）。

### 2.1 种子字表的提取命令（可复现）

`common-3500.txt` 不是权威字表，它是从上游 `lv_font_simsun_16_cjk.c` 第 4 行的
`Opts: … --symbols （），盗提…` 参数里按 U+4E00..U+9FFF 过滤、去重、按码位升序提取出来的：

```bash
perl -CSD -ne 'if($.==4&&/--symbols (.*?) --font FontAwesome/){$s=$1;%u=();
  for $c (split //,$s){$o=ord($c); next unless $o>=0x4E00&&$o<=0x9FFF; $u{$c}=1}
  for $c (sort{ord($a)<=>ord($b)} keys %u){printf "%s\n",$c}}' \
  third_party/lvgl/src/font/lv_font_simsun_16_cjk.c > /tmp/seed.txt
diff <(grep -v '^#' tools/font/charset/common-3500.txt) /tmp/seed.txt && echo IDENTICAL
```

实测（2026-12-02，Windows Git Bash，perl 5.x）：`/tmp/seed.txt` = **1118 行**，与入库的
`common-3500.txt` 非注释部分**逐字节相同**。也就是说这个字表是**可再生的**，不是手抄的。

### 2.2 "1118 汉字"这个数从哪来

`Contract/LvglFont.h` 说 simsun 层"仅 1118 汉字"，指的就是 §2.1 的提取结果，实测口径：

```
grep -vc '^#' tools/font/charset/common-3500.txt   → 1118     # 实测：汉字种子
grep -vc '^#' tools/font/charset/punct-cjk.txt     →  252     # 实测：标点/全角/单位/UI 符号
cat 两表非注释行 | sort -u | wc -l                  → 1370     # 实测：并集
comm -12 两表                                      →    0     # 实测：两表无交集
```

对照上游字体本体的规模（实测，awk 数 `lv_font_simsun_16_cjk.c` 的数组元素）：
`glyph_dsc` **1435** 条、`glyph_bitmap` **154,035** 字节 —— 即 1435 个字形里 U+4E00..U+9FFF 只有 1118 个，
其余是 ASCII(96)、假名、标点、FontAwesome 图标。**结论：simsun 层能覆盖"菜单/提示"级中文，覆盖不了人名、
生僻地名、专业术语。** 这是"必须有 TTF 层"的唯一理由，别把 ③ 层当成可用产品。

文件名 `common-3500.txt` 带 3500 是**历史命名**（原计划对齐《通用规范汉字表》一级 3500 字），
当前内容 1118 字，文件头已写诚实声明。改名会牵动 `gen-cjk-font.sh` 默认值，暂不改，以文件头为准。

### 2.3 为什么需要 make-charset.sh

`tools/font/make-charset.sh` 存在的理由不是"再抄一份字表"，而是**从真实语料推字表**：
它只用 bash + coreutils + iconv（**不需要 node/python/perl**，见其第 5 行），把 EasyEFI 自己的
文案（`config/launcher.example.json`、Launcher/FileManager/Editor 的 UI 字符串、日志文案）
按码位统计频次，再按 `--keep/--drop` 档位裁剪。这样做的关键收益：**烘焙集由产品实际要显示的字决定**，
而不是由某个"常用 3500 字"的抽象清单决定 —— 菜单里出现一次的字没烘进去，就是实机上一个方框，
这种 bug 在评审时看不出来，只在现场出现。种子表（§2.1）是起点，`make-charset.sh` 是让字表跟着
UI 文案走的机制；两者产物同格式，可叠加 `--charset` 多次传入。

---

## 3. 体积预算

4bpp 位图字体的每字形字节数 = `box_h × ceil(box_w × 4 / 8)`，满框（方格字）即 `size × size/2`：

| 档位 | 每字形（满框，估算） | 实测校验 |
|---|---|---|
| 16px | 128 B | simsun 实测 154035/1435 = **107.3 B/字形**（含大量窄 ASCII，故低于满框值）→ 公式对 CJK 方格字成立 |
| 24px | 288 B | — |
| 32px | 512 B | — |

`glyph_dsc` 每条 12 B（`bitmap_index` u32 + `adv_w` u16 + `box_w/box_h` u8×2 + `ofs_x/ofs_y` i8×2），
`unicode_list`/cmap 开销按千字级规模在几 KB 量级，下表不计入（保守起见结果偏低）。

**1370 字（§2.2 并集）烘焙体积（估算）**：

| 方案 | bitmap | +dsc | 合计 |
|---|---|---|---|
| 仅 16px | 171.2 KiB | 16.1 KiB | **187 KiB** |
| 仅 24px | 385.3 KiB | 16.1 KiB | **401 KiB** |
| 16 + 24（首版） | 556.5 KiB | 32.2 KiB | **≈ 589 KiB（0.58 MiB）** |
| 16 + 24 + 32 | 941.8 KiB | 48.3 KiB | ≈ 990 KiB（0.97 MiB） |

参照系（实测/算术）：
- 上游 simsun 16px 一份 = 150 KiB 静态数据（实测），已经在 `LvglLib` 里，**开 `LV_FONT_SIMSUN_16_CJK=1` 就是这笔钱**。
- 西文 montserrat 实测：16px = 11,090 B、24px = 23,884 B、32px = 41,096 B（各 158 字形）；unscii_16 = 1,727 B（97 字形）。
  → 西文四档全开不到 78 KiB，**中文是西文的 8~15 倍**，字号预算的矛盾全在中文。
- 分区容量：ESP 64 MiB（AGENTS.md 2026-12-01 裁定），实际内容 ~1.4 MiB → 放 10 MiB 字体毫无压力。
- **真正的压力是运行时内存，不是 ROM**：DIRECT 全屏后备缓冲 1080p = 7.9 MiB、4K = **31.6 MiB**（算术）；
  `LV_TINY_TTF_CACHE_GLYPH_CNT = 256` 槽在 24px 下上限约 88 KiB（估算）。UEFI 堆在 DXE 阶段通常几百 MiB，
  所以 4K 一屏缓冲 + TTF 载入 10 MiB 字体是可行的，但 `MaxTtfBytes` 默认 32 MiB 上限必须留着（防呆：
  有人会把 40 MiB 全家桶字体拷进 `\EFI\Fonts`）。

**外置字体文件实测（② 层，2026-12-02，单位字节）** —— 这批数字直接决定了 `MaxTtfBytes` 默认值：

| 文件 | 字节 | MiB | 32 MiB 上限 | 备注 |
|---|---|---|---|---|
| `NotoSansCJKsc-Regular.otf` | 16,437,364 | 15.67 | 通过（旧 16 MiB 也通过，但只剩 2% 余量） | **已锁定**，§6 |
| `NotoSansCJKsc-Bold.otf` | 17,002,248 | 16.22 | 通过 | 旧 16 MiB 上限**会拒它** |
| `NotoSansSC[wght].ttf`（google/fonts 可变） | 17,772,300 | 16.95 | 通过 | 旧上限**会拒它**；stb 不处理可变轴，落到默认实例 |
| `simsun.ttc` | 18,316,748 | 17.47 | 通过 | 禁止再分发；`.ttc` 不在扫描扩展名内 |
| `msyh.ttc` | 19,704,352 | 18.79 | 通过 | 同上 |
| `simhei.ttf` | 9,745,792 | 9.29 | 通过 | 单字重黑体 |
| `mingliub.ttc` | 37,112,128 | 35.40 | **拒绝** | 防呆目的仍成立 |

因此 `CJK_FONT_TTF_BYTES_DEFAULT` 从 16 MiB **上调到 32 MiB**（`CjkFont.c` 顶部 `CJK_FONT_TTF_BYTES_DEFAULT`，契约头同步）。
旧值是拍脑袋的：它挡不住任何"合法但大"的字体，反而把用户最可能拷进来的三种现实选择
（Bold OTF、可变 TTF、微软雅黑）全部拒之门外（`Status.LastError = EFI_SECURITY_VIOLATION`）—— 那种失败在屏幕上
只表现为"我明明放了字体为什么还是方框"，是最难归因的一类现场问题。参照系：4K 下 DIRECT
后备缓冲单份就要 31.6 MiB，所以 32 MiB 不是新增量级的开销。

**首版建议**：16 + 24 两档（0.58 MiB）进 `.efi`；32px 标题档**不烘**，标题用 24px 或走 TTF。
理由：0.58 MiB 换"任何机器开机就有中文、零首帧抖动"，性价比成立；再加 32px 是 +0.39 MiB 换一档
只有标题用得上的字号，收益边际。

---

## 4. 来源分层与优先级

### 4.1 烘焙优先 vs TTF 优先（`CJK_FONT_CONFIG.PreferBakedFirst`）

| | ① 烘焙位图优先（默认） | ② 外置 TTF 优先 |
|---|---|---|
| 确定性 | 高：不依赖读盘，字集与体积编译期固定 | 低：取决于用户放了什么文件 |
| 首帧 | 无抖动（数据在 ROM） | 首次遇到某字形要光栅化，**逐字抖动**（缓存 256 槽后消失） |
| 覆盖 | 只有字表内 1370 字 | 字体文件全量（Noto Sans SC ≈ 2 万+ 字） |
| 字号 | 只有烘过的档位，`CjkFontGetSized` 就近取档并标 `NearestSize` | 任意字号 |
| 成本 | .efi +0.58 MiB（§3） | 运行时：TTF 读盘进 AllocatePool + stb 光栅化 + 4 个 double 数学函数（`LvglPortLib/LvglMath.c`） |

裁定：**默认烘焙优先**，TTF 作为"更全/任意字号"的升级层。翻成 TTF 优先是运行时配置（不是编译期宏），
`LvglFontCjkLib.inf` 的 BuildOptions 已说明为什么不留 `-DCJK_FONT_PREFER_BAKED` —— 避免编译期值悄悄盖掉调用方配置。

一条例外写在 `CjkFont.c` 的 `CJK_FONT_BAKED_SLACK_PX = 4`：请求字号与最近烘焙档**相差 > 4px 且 TTF 在位**时，
让给 TTF 而不是硬塞一个差太远的位图档 —— 字号错 6px 的中文在屏幕上比"稍慢一点的光栅化"难看得多。

### 4.2 为什么 ESP 也搜（不只 P3）

`CJK_FONT_DIR_ESP` 与 `CJK_FONT_DIR_P3` 同为 `\EFI\Fonts`，理由是**驱动依赖**：
ESP 是 FAT32，UEFI 侧 `SimpleFileSystem` 原生可读；P3 是 NTFS，要靠镜像里带的 NTFS 驱动
（本项目 `third_party/ntfs-3g`）挂上才能读。如果只搜 P3，那么"P3 驱动没起来 / 盘被重格成 exFAT /
用户在 Windows 侧把资料区弄坏"任一情况都会让字体降级到 ③/④ —— 而字体恰恰是诊断这类问题时最需要
屏幕能正常显示中文的东西。**放 ESP 的字体在 P3 不可达时仍然有效**，这是把同一份文件写两个位置的全部动机。
代价：ESP 只有 64 MiB（AGENTS.md 2026-12-01 裁定），而锁定的 Regular OTF 实测 15.67 MiB、
当前 ESP 内容约 1.4 MiB —— 放得下，且还能再放一个 Bold 档。

顺序（`CjkFont.c` 实现）：ESP → P3 × `\EFI\Fonts` → `\Fonts` × 约定名 `easyefi-cjk.ttf` → 目录名字序首个 `.ttf/.otf`。
约定名优先级最高，是为了让用户"改名即换字体"，不必猜我们的搜索逻辑。

### 4.3 CFF/OTF 到底能不能渲染（② 层的成立前提）

`LV_USE_FREETYPE = 0`，运行时 TTF 走的是 tiny_ttf 里的 **stb_truetype（htcw 分支）**。已核对 vendored 源码：

- `stb_truetype_htcw.h:1447` `if(stbtt_tag(font,"OTTO")) return 1; // OpenType with CFF` —— OTTO 被认。
- `:1597` `cff = stbtt__find_table(data, fontstart, "CFF ")` → `:1606/1609` 填 `info->cff`。
- `:2542` `if(!info->cff.size) return stbtt__GetGlyphShapeTT(...) else return stbtt__GetGlyphShapeT2(...)` —— **有 Type2 轮廓解释器**，`:2245` 还实现了 CFF 子程序解析。
- tiny_ttf 实际用到的入口是 `stbtt_FindGlyphIndex / GetGlyphBitmapBox / MakeGlyphBitmap / GetGlyphHMetrics / GetGlyphKernAdvance / ScaleForMappingEmToPixels / GetFontVMetrics / GetFontOffsetForIndex`，都在 CFF 分支里有实现；`GetFontOffsetForIndex` 意味着 `.ttc` 第 0 面也能读（但我们不按扩展名收它，理由见该库 README）。

**但**：stb 的 CFF 是子集实现，且 `:1808` 一带有 `STBTT_assert(!info->cff.size)` 这类"此函数只该用于 TrueType"的检查——我们的 `STBTT_assert` 是空操作（`lv_conf.h` 里为固件刻意关的），所以走错分支不会停机，只会**静默出怪字形**。结论：锁定 OTF 在编译层面成立，**渲染正确性必须靠 §7 第 4 步的 QEMU 截屏 + 实机核对**，不能靠代码审查宣布通过。

---

## 5. 降级链与状态上报

### 5.1 四层（`CJK_FONT_SOURCE`，与 `Contract/LvglFont.h` 一致）

①`CjkFontSourceBaked` 烘焙位图 → ②`CjkFontSourceTtf` 外置 TTF → ③`CjkFontSourceLvglSimsun`
上游 simsun 16px → ④`CjkFontSourceAscii` 仅 montserrat/unscii。
`BakedFonts.h` 用 `__has_include` 探测产物聚合头：**没有跑过 `gen-cjk-font.sh` 时整层编译为空**，
即 ① 自动缺席（`gen-cjk-font.sh:364` 生成的"空表"占位就是这个语义），库照常编译、链照常降级。

### 5.2 `CJK_FONT_STATUS` 的用法

`ActiveSource` = `CjkFontGetDefault` 实际给出去的层；`BestAvailable` = 链上最高可用层。
两者不等时说明用户配置（`PreferBakedFirst`）压过了可用性，诊断页要显示这一差异。
`NearestSize` 非 0 = 请求字号被就近取档；`LastError` 只保留链上最后一个失败码（读盘失败**不是**
`CjkFontInit` 的错误返回值，只进这里）。

### 5.3 降级提示策略

原则：**提示必须用"当前字体一定显示得出来"的语言**。降到 ④ 层时界面正在用的就是拉丁字体，
此时中文提示本身会渲染成一串方框 = 等于没提示。所以 `CjkFontGetNotice()` 的文案分两套：

| 命中层 | Notice | 语言 |
|---|---|---|
| ① 烘焙 / ② TTF | `NULL`（中文正常，不打扰） | — |
| ③ simsun | 中文（这些常用字 simsun 覆盖得到） | 中文 |
| ④ ASCII / 未就绪 | 纯 ASCII 英文，自带"怎么修" | ASCII |

UI 形态：窗口标题栏下方一条**一次性横幅**，不弹窗、不阻塞、任意键消除；诊断页与 `LogLib`
埋点各留一份完整状态（`LvglFontCjkLib` 的 `GetSized` 热路径**不打日志**，见其 §"8 项结果缓存"）。
文案里必须包含可操作路径：`把 easyefi-cjk.ttf 放到 U 盘 EFI 分区的 \EFI\Fonts\ 目录后重新插盘`。

---

## 6. 许可证（硬约束）

烘焙与外置字体都必须是 **OFL / 免费商用**，例如 Noto Sans SC（SIL OFL 1.1，可嵌入、可再分发，
产物需保留许可证与版权声明）。**禁止把微软 `simsun.ttc` 放进镜像**：`lv_font_simsun_16_cjk.c`
是 LVGL 上游自己生成并提交的位图数据，不等于我们有权再分发 simsun 的 TTF。
落点在脚本里看得见的两处：`tools/font/gen-cjk-font.sh:123-124` 的 `--font` 帮助直接写"许可必须允许再分发"并指回本节；`:599-600` 对未登记（unpinned）字体给出"许可不再可追溯"的告警。更硬的静态门是 `tools/font/check.sh`（含许可面与符号冲突）。
产物入库时同步把字体上游的 `OFL.txt` 放进 `third_party/fonts/`（与 `third_party/lvgl/`、
`third_party/ntfs-3g/` 的"上游 + 许可证 + fetch 脚本"惯例一致）。

**已落地的锁定**（2026-12-02）：`third_party/fonts/fetch.sh` 拉取并校验——

| 文件 | 来源 | SHA256 | 入库 |
|---|---|---|---|
| `NotoSansCJKsc-Regular.otf` | `notofonts/noto-cjk@main` `Sans/OTF/SimplifiedChinese/` | `2c76254f6fc379fddfce0a7e84fb5385bb135d3e399294f6eeb6680d0365b74b` | **不入库**（15.7 MiB，`.gitignore`） |
| `OFL.txt` | `google/fonts@main` `ofl/notosanssc/OFL.txt` | `1c05c68c34f9708415aada51f17e1b0092d2cea709bf4a94cd38114f9e73d7d9` | 入库（4,388 B） |

脚本自检 sfnt 魔数（`OTTO`/`\0\1\0\0`/`ttcf`）并写 `third_party/fonts/.pin`；`--list` 打印上表候选，
`--from-file` 是服务器无外网时的离线路径。实测在 Windows 侧跑通（`--proxy socks5h://127.0.0.1:10808`）。

---

## 7. 验证清单（按序；服务器 = 内网 Fedora 构建机，地址与认证见本地 `AGENTS.md` / `.psacowork/sshx.cmd`，两者都不入库）

本机没有 node/edk2/gcc，以下**全部未执行**，任何"字体已可用"的说法在跑完本节前都不成立。

```bash
# 1) 烘焙（构建机**有** node v22.23.1，旧记录"服务器无 node"错；但 lv_font_conv 装不上——npm registry 实测 20s 超时，需先在有代理的机器取 tarball 再离线装）
npm i -g lv_font_conv@1.5.3                      # Windows 侧先走代理 127.0.0.1:10808
bash tools/font/gen-cjk-font.sh --list-only \
     --font third_party/fonts/NotoSansSC-Regular.otf --sizes "16 24" \
     --charset tools/font/charset/common-3500.txt --charset tools/font/charset/punct-cjk.txt
bash tools/font/gen-cjk-font.sh --check-only     # 产物与 docs/pins/S22-cjkfont.md 记录一致

# 2) 单模块编译（字体库依赖 LvglLib/LvglPortLib 先过）
bash scripts/build-one.sh EasyEfiPkg/Library/LvglLib/LvglLib.inf AARCH64 GCC
bash scripts/build-one.sh EasyEfiPkg/Library/LvglPortLib/LvglPortLib.inf AARCH64 GCC
bash scripts/build-one.sh EasyEfiPkg/Library/LvglFontCjkLib/LvglFontCjkLib.inf AARCH64 GCC

# 3) 体积核对（对比烘焙前后 .efi 尺寸，验证 §3 的 0.58 MiB 估算）
ls -l Build/EasyEfiPkg/RELEASE_GCC/AARCH64/EasyEfiPkg/Application/GuiDemo/GuiDemo.efi

# 4) QEMU：中文渲染 + 截屏像素核对（AA64 走 KVM，秒级）
bash scripts/killtest.sh && sudo bash scripts/qemu-gui-smoke.sh --arch aa64 --workdir /home/bob/etest

# 5) 降级路径实测：把 \EFI\Fonts 里的 ttf 改名/删掉，验证 ③/④ 层横幅文案与语言切换（§5.3）
```

实机项（需用户那台 4K ARM PC）：4K 下 DIRECT 缓冲 31.6 MiB 是否分配成功、失败时是否按
`DisplayGop.c` 的运行时降级走 PARTIAL、以及 24px 汉字在真实面板上的可读性。

---

## 8. 未决与依赖（截至本文写作时）

1. **烘焙产物仍不存在**（2026-12-02 已推进一半）：`third_party/fonts/fetch.sh` 已写好并实测跑通，
   锁定的 `NotoSansCJKsc-Regular.otf`（15.67 MiB，SHA256 校验 + `OTTO` 魔数自检）与 `OFL.txt` 已就位，
   字体本体按 `.gitignore` 不入库。**剩下的唯一硬阻塞是 `lv_font_conv` 需要 node，本机与服务器都没有**
   → ① 烘焙层当前必然缺席（库靠 `__has_include` 照常编译），需要一次开发者侧 `npm i -g lv_font_conv@1.5.3`。
2. **`LvglFontCjkLib` 未编译**：`CjkFont.c` 1576 行、契约 10 个入口已实现并与 `LvglFont.h` 签名对齐，
   `LvglPortDisplayReady()` 依赖已核实真实存在（`Contract/LvglPort.h:110` + `LvglPort.c:364`），
   但**一行都没编译过**。
3. **遗留文件不参与编译**：同目录 `FontBindInternal.h` / `LvFsDriver.c` 是上一轮分层草稿（路线 A′，
   给 `lv_binfont`/`lv_img` 按路径读盘用），INF 已注明刻意不列、保留备查，见该库 `README.md`。
4. `docs/pins/S22-cjkfont.md` 将在第一次真正烘焙后由脚本生成（当前不存在，属正常）。
5. 阈值（字号上下限 8/128/256、`MaxTtfBytes` 默认 32 MiB、结果缓存 8 项、TTF 字号槽 4、
   烘焙容差 4px）目前是编译期宏（`CjkFont.c` 顶部的 `CJK_FONT_*` 一组），`EasyEfiPkg.dec` 归 leader 独占，
   接线后提升为 PCD（AGENTS.md 编码纪律第 5 条）。
6. **`.ttc` 不在扫描扩展名内**：stb 的 `GetFontOffsetForIndex` 其实能读集合第 0 面，
   但目录扫描按 `.ttf/.otf` 过滤（该库 README 给了理由）。若现场出现"用户拷了 msyh.ttc 却没生效"，
   解法是一行扩展名 + 一次 `--list` 文案更新，不是 bug 修复。

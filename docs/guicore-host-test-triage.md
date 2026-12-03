# GuiCoreLib 宿主回归的 5 条红：静态定责（未跑，只读码）

一句话：**这 5 条不是"实现有问题、等着改"，而是"契约有缺文 / 测试自相矛盾 / 缺一次带打印的重跑"三类**。
判定口径按用户裁定：`EasyEfiPkg/Include/Contract/GuiView.h` 是视图层的唯一事实来源，
文档与测试都是它的副本；测试文件内部打架时，以**已经通过**的那条同源断言为准。

本机（Windows）**没有 cc/gcc/make**，所以：

```bash
cd EasyEfiPkg/Library/GuiCoreLib && make -f host.mk test   # 需要 gcc + ASan/UBSan（host.mk:8-9）
```

这条命令**一次都没在这台机器上跑过**。下面每条的"现象"来自并行流上报的失败清单，
"判定"全部来自读 `GuiView.c` / `GuiView.h` / `test_guiview.c` 的原文，标注了可复跑的行号。
任何一条在真跑之后与本文判定不符，以实跑为准并回改本文。

## 0. 先看会撞到的三个约定

| 约定 | 原文位置 | 内容 |
|---|---|---|
| 最小滚动 | `GuiView.h:134-135` | `GuiViewScrollTo`：让 Row 进入视口，**上越界→贴顶**，下越界→贴底，中间不动 |
| 整页滚动 | `GuiView.h:140-141` | `GuiViewPageBy`："按整页滚动（Dir>0 下页）：选中同步到**本页**首/末行" |
| 键位条缓冲不够 | `GuiView.c:792-794`、`:806` | 装不下的那**一条绑定整条丢弃**（不留半句话），并返回 `EFI_BUFFER_TOO_SMALL`，`Out` 仍是可用的完整前缀 |

第三条在**契约头里没有**（`GuiView.h:301-303` 只给了文案示例，没说 Cap 语义）——这就是
①号红的根，见下。

## 1. 逐条定责

| # | 断言（test_guiview.c） | 现象 | 实现/契约原文 | 判定 | 最小修复 |
|---|---|---|---|---|---|
| ① | `:1955`、`:2041` `ASSERT_OK (GuiViewKeyBarBuild (…, Bar, 256))` | 返回 `EFI_BUFFER_TOO_SMALL`，期望 EFI_OK；上报口径"键位条正文需要 257，缓冲 256" | `GuiView.c:791` 的 `Need = Have + Kl + Dl + (Written?3:0) + 1`（**+1 是 NUL**），`:792` 一旦 `Need > Cap` 就 `break` 丢整条；`GuiView.h:66` `GUI_VIEW_STATUS_CHARS 256`；结构体字段 `KeyBar[GUI_VIEW_STATUS_CHARS]`（`GuiView.h:445`） | **契约缺文**（实现行为是有意的：`GuiView.c:1554-1556` 明确 `(VOID)` 忽略该码）。但后果是**用户可见**的：键位条最后一条绑定永远不显示，而 `GuiViewMenuBuild` 里没人发现 | 两处一起做：(a) `GuiView.h:301-303` 补 `@retval EFI_BUFFER_TOO_SMALL` 的语义（"整条丢弃，Out 仍是完整前缀"）；(b) 把 `GUI_VIEW_STATUS_CHARS` 抬到有零头的值（288 或 320），或在 `GuiViewKeyBarBuild` 里按 `Cap` 自适应省略分隔符——先测出各表正文实际长度再选 |
| ② | `:259` `ASSERT_EQ (L.TopRow, 6)` | 实际 15，期望 6 | 前置：`:230` `GuiViewListInit (…, 16, 60)` ⇒ `VisibleRows=11`（`:231` 断言过）；`:233` `ScrollTo(25)` ⇒ TopRow=15（`:234` 断言过）。`GuiViewPageBy`（`GuiView.c`）= `Sel += VisibleRows` → 16，再 `GuiViewScrollTo(16)`，而 16 已落在视口 `[15,25]` 内 ⇒ **最小滚动不动**（`GuiView.c` 的 `ScrollTo` 分支 `Row < TopRow` / `Row >= TopRow+VisibleRows` 都不成立） | **契约自相矛盾**，不是谁的错：`:141` 说"整页滚动/选中同步到本页首行"，实现却是"选中跳一页 + 视口最小滚动"；测试的 6 = `Sel-VisibleRows+1`（把选中钉在视口**底行**），又与 `:134` 的"上越界→贴顶"相反，且与**同文件已通过的 `:235-236`（`ScrollTo(2)` ⇒ TopRow=2，贴顶）**直接打架 | 先定口径再改码（属用户可见的 PgDn 手感）：建议 `:140-141` 写实为"视口整页移动 `TopRow=clamp(TopRow±VisibleRows)`；`Sel`=新视口首行（Dir>0）/末行（Dir<0）"——那么本页应得 TopRow=26 / Sel=26，实现与测试**都要改**。次选：承认实现的"选中跳页 + 最小滚动"，则改测试为 15。**不要**采纳测试现在的 6 |
| ③ | `:517` `ASSERT_EQ (V->List.TopRow, 20)` | 实际 30，期望 20 | 前置：`:505-509` 65 行、`VisibleRows=11`、`MenuSelect(64)` ⇒ TopRow=54（已过）；`MenuSelect(30)` 走 `ScrollTo(30)`：`30 < 54` ⇒ **贴顶** `TopRow=30`（`GuiView.h:134` 的字面行为）。20 = `30-11+1` 又是"底行对齐" | **测试期望错**（与 `:134` 矛盾、与同文件已通过的 `:236` 矛盾） | 改测试：`:517` → `ASSERT_EQ (V->List.TopRow, 30)`，注释写"上越界贴顶（GuiView.h:134）"。零实现改动 |
| ④ | `:611-612` `GuiViewBreadcrumb (Z("fs1: TOOLKIT (NTFS)"), U16 ("EFI\\Apps"), …)` 期望 `"… / EFI / Apps"` | 反斜杠没被拆段 | `GuiViewPathCrumbs`（`GuiView.c:1716-1739`）只按 `'/'` 切；`'\\'→'/'` 的活明确在 `GuiViewPathNormalize`（`GuiView.c:1694`）。而 FM 侧的真实调用链是**先 Normalize 再 Breadcrumb**（`GuiView.c:2192` → `:2200-2201`、`:2324-2325`） | **测试越界**：它绕过 Normalize 直接喂原始路径，把归一化的职责算到了 Breadcrumb 头上。全仓没有第二个这样的调用点（grep `GuiViewBreadcrumb` 只有 `GuiView.c:2201/2325` 两个生产调用） | 两处：(a) `GuiView.h:504` 补前置条件"Path 必须是 `GuiViewPathNormalize` 之后的形态"；(b) 测试改成喂 `U16("/EFI/Apps")`，另留一条断言"`\\` 由 Normalize 负责、Breadcrumb 不认"，把这个分工钉住。**不建议**给 Breadcrumb 加一次内部 Normalize：它被 FM 每帧调用，且职责分离是刻意的（同 `GuiView.h:496-497` 把卷锚点划给 `GuiViewPathSplitVolume` 的写法） |
| ⑤ | `:709` `Has (V->Rows[0].Sub, "目录")`、`:710` `Has (V->Rows[1].Sub, "968.0 KiB")` | 上报口径"Sub 里没有大小 / 没有目录标记" | 代码侧**看不出缺口**：`FmFillRow`（`GuiView.c:1978-1988`）先写 `"目录"`（IsDir）或 `GuiViewFormatSize`，再 `CatZh (kSep=" \| ")`，再 `GuiViewFormatMtime`；`GUI_VIEW_SUB_CHARS=128`（`GuiView.h:61`）远够用；`GuiViewFormatSize` 对 `968*1024≤Size<969*1024` 恰好产出 `968.0 KiB`（`GuiView.c` 的整数位 + `'.'` + `((Bytes%Div)*10)/Div` + `" KiB"`）；期望值用的 `Has()` 走 `Z()` 解码 UTF-8（`test_guiview.c:48-49`），与实现的 `GuiViewUtf8ToU16`（`GuiView.c`，标准 2/3/4 字节解码器）同一套口径 | **未定，缺一次带打印的重跑**。两个候选解释：(a) 行序——`Rows[0]` 未必是目录（排序是"目录优先 + 名称"，`GuiView.h:540`，若 fixture 的 Name 序与断言下标不符，就会表现为 `:709` 与 `:710` 成对红）；(b) fixture 的 `Size`/`Mtime` 数值与期望文案不匹配（`968.0 KiB` 与 `2025-11-24` 都是硬编码） | 别先动实现。在 `t22_*` FM 用例里临时打印 `Rows[i].Name / IsDir / Size / Mtime / Sub`（5 行 `printf`），跑一次即可分辨 (a)/(b)。若是 (a)，改断言下标或让 fixture 显式给出期望行号；若是 (b)，改 fixture 数值 |

## 2. 为什么这轮不改代码

按"每块编过再 commit"的口径，①②③④ 的修复都会动 `GuiView.c` / `GuiView.h` /
`test_guiview.c`，而本机没有 C 编译器、也没有 ASan——**改完无法证明没改坏**。
③④ 虽已判定为测试侧问题，也仍要跑一次 `make -f host.mk test` 才知道全绿。
所以本轮只登记定责与最小修复，代码改动等能跑宿主回归的机器（有 gcc15 的那台——
`12509e3` 的 message 就是以"gcc15 下宿主编译会直接报错"为前提写的）一次做完。

## 3. 重跑后要回填的东西

1. ①：各键位表正文的**实际字符数** → 已用静态模拟量出（见 §5），真跑一次只是复核；仍要抬的
   是 `GUI_VIEW_STATUS_CHARS`（或改成自适应）。
2. ②：用户拍板的 PgDn 口径（视口整页翻 vs 选中跳页），然后同步改 `GuiView.h:140-141` 原文。
3. ⑤：打印出的 `Rows[].Sub` 原文。
4. 全绿后：`docs/architecture.md` 的 D-23 行状态改成"宿主回归绿"，
   `docs/gui-verification.md` 才能把"核心逻辑有宿主锁"当成已成立的前提来引用。

## 4. 同日进展（下一轮）：契约侧那一半已落地，代码与用例仍一行未动

`EasyEfiPkg/Include/Contract/GuiView.h` 末尾新增"S22 契约补遗"四条，覆盖本文 ①④② 的契约缺口，
外加一条读码时新发现的不对称：

| 本文 | 补遗做了什么 | 还缺什么 |
|---|---|---|
| ① KeyBar 装不下 | 把"整条绑定丢弃 + 返回 `EFI_BUFFER_TOO_SMALL` + Out 仍是完整前缀"写成契约原文（实现一直是这个行为，缺的是文字） | `GUI_VIEW_STATUS_CHARS` 抬到多少要量正文长度才知道；`GuiViewMenuBuild` 继续 `(VOID)` 吞码是否可接受，是产品判断 |
| ② PgDn | 就地标注"**口径未决**"，并明写"不要按契约字面实现，也不要按用例的 6 改实现" | 用户拍板；之后契约/`GuiView.c`/用例三处一起改 |
| ④ Breadcrumb | 补前置条件"Path 必须已是 Normalize 之后的形态"，并说明不给它加内部 Normalize 的理由（每帧调用 + 与卷锚点同一个分工写法） | 用例改喂 `U16("/EFI/Apps")`，另加一条"`\` 由 Normalize 负责、Breadcrumb 不认"的断言 |
| 附带发现 | 补遗第 2 条：`GuiViewKeyHelpBuild` 与 KeyBar **不对称**——它逐段拼接，装不下会留下半行，但不计入 `Lines`（`GuiView.c:833-850`） | §6.8 那类"dump 帮助层比对"的用例必须给足 Cap，否则同源检查会因截断假绿 |

补遗写在**文末**而不是各声明旁边，是因为 `GuiView.h` 的行号被 `docs/` 里 83 行引用依赖
（98 处提及，最大被引行号 675；代码注释 0 处）。插在 `:140` / `:302` / `:504` 旁边会让 188 行
以后整体下移，一次打废那批引用。那次改法实测**前 696 行与 HEAD 逐字节相同**
（`diff <(git show HEAD:$F | head -n 696) <(head -n 696 $F)` 空输出）⇒ 引用零漂移。
**同日后续**：`:329` 那句"glue 可用 PCD 覆盖"与本文件 `:162-164`（"纯逻辑层不吃 PCD……勿为它动
EasyEfiPkg.dec"）互相打架，且 `EasyEfiPkg.dec:11-15` 里确实没有对应 PCD（`GuiDemoCore.c:1228/1490`
直接用宏）⇒ 已把 `:329` 的注释改成与 `:162-164` 一致。**行内替换、总行数仍 736**，上面那条
逐字节 diff 现在只剩 `329c329` 一处，引用依旧零漂移。

校验口径：`tools/check-comments.sh EasyEfiPkg/Include/Contract/GuiView.h` 0 发现、首 3 字节无 BOM、
`tools/check-secrets.sh` 全绿。**没有编译**——本机无 cc/gcc/make，改动虽只涉及注释文本，
仍要在有工具链的机器上过一次 `make -f host.mk test` 才算闭环。

## 5. ①号红的量级：键位条到底差几个字符（静态模拟，不跑 C）

本机没有 C 编译器，但 ① 的**大小问题**不需要跑 C 就能定量：`GuiViewKeyBarBuild` 的占用完全由
三张契约表的字面量决定。`tools/keybar-length.pl` 照抄了 C 的四条判据（`KeyShownInBar` / `KeyIsDup` /
`KeyZh(CutParen)` / `Need` 递推），每次重新解析 `GuiView.c`，所以表格一改数字就跟着改：

```bash
perl tools/keybar-length.pl                                    # CAP 自动读契约头（现 288），读 EasyEfiPkg/Library/GuiCoreLib/GuiView.c
perl tools/keybar-length.pl <GuiView.c> 288                    # 换 CAP 看会不会截断
```

单位是 **UCS-2 字符**（C 侧 `U16Len`），不是 UTF-8 字节——中文说明按字符计，这正是 256 这个
容量当初显得够用的原因。2026-12-03 的实测（`GuiView.c` 工作区版本，三张表 19/23/21 条）：

| 表 | 条数 | Zones 过滤 | 成对去重 | 候选 | 全上屏需要（截括号） | 256 下实际 | 结果 |
|---|---|---|---|---|---|---|---|
| `GuiViewKeysMenu` | 19 | 2 | 4 | 13 | 212 | 13 条 / 212 | **不截断** |
| `GuiViewKeysList` | 23 | 2 | 4 | 17 | **268** | 16 条 / 250 | **截断**：第 17 条要 268 > 256 |
| `GuiViewKeysEditor` | 21 | 0 | 6 | 15 | 237 | 15 条 / 237 | 不截断（差 19 就到顶） |

三条结论：

1. **只有 List 溢出，溢出 12 字符**（268 vs 256）。上报口径"需要 257"偏小 11 字符，
   且"257"听起来像"再加一个字符就好"，会让人误选"抬 1 个字符"这种没零头的修法。
2. **被丢掉的那一条恰好是 `Ctrl+Q 退出图形界面`**（List 表最后一条）。按键盘优先的裁定，
   这是最不该在底部条消失的键——①的用户可见后果不是"少一条提示"，而是**退出键在 FM 页的
   键位条上不出现**（Enter/Esc 仍能用，所以 QEMU 手测容易漏）。
3. 抬到 **288** 三张表全部零截断（2026-12-03 复核：List 17 条 / 正文 267 / 含 NUL 268，
   剩 20 字符 ≈ 还能塞一条典型键位；`perl tools/keybar-length.pl <GuiView.c> 288` 可复跑）；
   抬到 320 则连"说明不截括号"的 375 也还差 55，**不要**为 375 抬容量——`KeyZh` 的截括号是
   刻意的（键位条只有一行 48px），保留截断、把容量抬到 288 才是对齐设计意图的最小改动。
   另一个更省 flash 的选项是"装不下时省略 3 字符分隔符"，但那会让相邻键粘在一起，不如抬容量直白。
   **抬容量的代价要认账**：`GUI_VIEW_STATUS_CHARS` 不只是 `KeyBar[]`（`GuiView.h:445`），它同时是
   `Breadcrumb`（`:560`、`:603`）、状态栏 `Line`（`:669`）与 `ErrorText`（`:674`）、核心的
   `Message`/`KeyBarText`（`GuiDemoCore.h:50`、`GuiDemoCore.c:102`、`:118`）的尺寸，还经
   `GuiLvgl.c:86` 的 `LV_TEXT_CAP = ×3+4` 决定 UTF-8 暂存，并出现在栈上（`GuiView.c:282` 的
   `Tmp[]`、`GuiLvgl.c:1088` 的 `Buf[]`）⇒ 256→288 是"每个这样的数组各 +64 字节"，不是一处 +64。
   静态算下来仍然很小，但这条要在真机上用 `SizeOf`/map 复核，别只看本文就下结论。

顺带钉掉一条**曾被怀疑、其实不成立**的矛盾：`test_guiview.c` 的 `t23_11_keybar_single_source`
断言底部条里出现 `Tab` 与 `Shift+Tab`，看起来像 `KeyShownInBar` 的"页面级键"过滤会把它们挡掉——
实际不会：`Z_NAV = GUI_FZ_BASE_MASK`（`GuiView.c:489`）= LIST|HEADER|TOOLBAR，**含 LIST 位**，
而 `KeyShownInBar` 判的是 `Zones & Z_LIST`（`GuiView.c:703`）⇒ Z_NAV 的行照旧进条。被挡的只有
`Z_DLG`（Y/N）。所以那条断言与实现一致，**不要"顺手修测试"**。

## 6. 2026-12-03 上机复跑：5 红 → 2 红（⑤ 的定责要改，是实现缺陷）

构建机原生 `make -f host.mk test`（gcc 16.2.1 + ASan/UBSan，先 `rm -f tests/run-tests*`）
**首跑 26 tests / 5 failed**，五条现象与 §1 逐字吻合（② 实测 15、③ 实测 30、
① 返回 `0x8000000000000005` = `EFI_BUFFER_TOO_SMALL`）。§1 的定责口径由此从
"读码推断"升级为"实跑确认"，只有一处要改：

**⑤ 不是"未定"，是实现缺陷。** 按 §1 建议在 `t22_10_*` 里加了 dump，`Rows[].Sub` 实测：

| 行 | Name | Sub 实测 | 期望 |
|---|---|---|---|
| 0 | `EFI` | `----------` | 含 `目录` |
| 1 | `BOOTX64.EFI` | `2025-11-24 16:00` | 含 `968.0 KiB` |
| 2 | `fpt.nsh` | `----------` | `----------`（本来就过） |
| 3 | `launcher.json` | `2023-11-14 22:13` | — |

§1 给的两个候选**都不成立**：(a) 行序——紧邻的 `:696-698` 行序断言本来就过，
`Rows[0]` 确实是目录；(b) fixture 数值——`2025-11-24` 与 `----------` 都如实出现，
缺的是**大小/"目录" 连 `kSep` 整段**。真因：`GuiViewFormatMtime` 是 setter
（`GuiView.h:530` 的 `OUT` 语义，进函数先 `Out[0] = 0`，见 `GuiView.c:1929`），
`FmFillRow` 却按 appender 调它 ⇒ 第三步把前两步写的字整体抹掉。修法在调用点
（`GuiView.c:1985-1988`：先格式化进 `Time[]` 再 `U16Cat`），**不动契约**——
`GuiViewFormatMtime` 的其它调用者全在 tests 里按 setter 语义使用，改函数反而扩大影响面。
⇒ §1 那句"代码侧看不出缺口"是错的，本文按实跑更正。

**① 的断言行号要改**：真身是 `test_guiview.c:1980`（`GuiViewKeysList`）。§1 写的
`:1955` 与 `:2041` 那两行**确实各有内容、也确实是 `GuiViewKeyBarBuild`**，只是它们是
`GuiViewKeysMenu` 的那两条、而且是通过的——引用门只判"行非空"，这一条是
`docs/build-recipe.md` 限制 ② 的又一个实例（门绿 ≠ 引用对）。

**收尾状态 26 tests / 2 failed**，剩下两条恰好就是 HANDOFF §0.95 第 3 步要拍板的两条，
本轮刻意不动：

| 红 | 断言 | 等的拍板 |
|---|---|---|
| ② | `:259 ASSERT_EQ (L.TopRow, 6)` 实测 15 | 拍板 1：PgDn 是"整页翻视口"还是"选中跳页 + 最小滚动" |
| ① | `:1980 ... (GuiViewKeysList, …, 256)` = `EFI_BUFFER_TOO_SMALL` | 拍板 2：`GUI_VIEW_STATUS_CHARS` 256→288（§5 已算出 List 全上屏要 268） |

③④ 按 §1 判定只改测试期望、`GuiView.c` 与契约一字未动，且刻意保持
`test_guiview.c` **2147 行不变**（行内替换），避免再打废一批对 `:709/:710/:1980` 的引用。

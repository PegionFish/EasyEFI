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
| ④ | `:611-612` `GuiViewBreadcrumb (Z("fs1: TOOLKIT (NTFS)"), U16 ("EFI\\Apps"), …)` 期望 `"… / EFI / Apps"` | 反斜杠没被拆段 | `GuiViewPathCrumbs`（`GuiView.c:1716-1739`）只按 `'/'` 切；`'\\'→'/'` 的活明确在 `GuiViewPathNormalize`（`GuiView.c:1694`）。而 FM 侧的真实调用链是**先 Normalize 再 Breadcrumb**（`GuiView.c:2188` → `:2196-2197`、`:2320-2321`） | **测试越界**：它绕过 Normalize 直接喂原始路径，把归一化的职责算到了 Breadcrumb 头上。全仓没有第二个这样的调用点（grep `GuiViewBreadcrumb` 只有 `GuiView.c:2197/2321` 两个生产调用） | 两处：(a) `GuiView.h:504` 补前置条件"Path 必须是 `GuiViewPathNormalize` 之后的形态"；(b) 测试改成喂 `U16("/EFI/Apps")`，另留一条断言"`\\` 由 Normalize 负责、Breadcrumb 不认"，把这个分工钉住。**不建议**给 Breadcrumb 加一次内部 Normalize：它被 FM 每帧调用，且职责分离是刻意的（同 `GuiView.h:496-497` 把卷锚点划给 `GuiViewPathSplitVolume` 的写法） |
| ⑤ | `:709` `Has (V->Rows[0].Sub, "目录")`、`:710` `Has (V->Rows[1].Sub, "968.0 KiB")` | 上报口径"Sub 里没有大小 / 没有目录标记" | 代码侧**看不出缺口**：`FmFillRow`（`GuiView.c:1977-1984`）先写 `"目录"`（IsDir）或 `GuiViewFormatSize`，再 `CatZh (kSep=" \| ")`，再 `GuiViewFormatMtime`；`GUI_VIEW_SUB_CHARS=128`（`GuiView.h:61`）远够用；`GuiViewFormatSize` 对 `968*1024≤Size<969*1024` 恰好产出 `968.0 KiB`（`GuiView.c` 的整数位 + `'.'` + `((Bytes%Div)*10)/Div` + `" KiB"`）；期望值用的 `Has()` 走 `Z()` 解码 UTF-8（`test_guiview.c:48-49`），与实现的 `GuiViewUtf8ToU16`（`GuiView.c`，标准 2/3/4 字节解码器）同一套口径 | **未定，缺一次带打印的重跑**。两个候选解释：(a) 行序——`Rows[0]` 未必是目录（排序是"目录优先 + 名称"，`GuiView.h:540`，若 fixture 的 Name 序与断言下标不符，就会表现为 `:709` 与 `:710` 成对红）；(b) fixture 的 `Size`/`Mtime` 数值与期望文案不匹配（`968.0 KiB` 与 `2025-11-24` 都是硬编码） | 别先动实现。在 `t22_*` FM 用例里临时打印 `Rows[i].Name / IsDir / Size / Mtime / Sub`（5 行 `printf`），跑一次即可分辨 (a)/(b)。若是 (a)，改断言下标或让 fixture 显式给出期望行号；若是 (b)，改 fixture 数值 |

## 2. 为什么这轮不改代码

按"每块编过再 commit"的口径，①②③④ 的修复都会动 `GuiView.c` / `GuiView.h` /
`test_guiview.c`，而本机没有 C 编译器、也没有 ASan——**改完无法证明没改坏**。
③④ 虽已判定为测试侧问题，也仍要跑一次 `make -f host.mk test` 才知道全绿。
所以本轮只登记定责与最小修复，代码改动等能跑宿主回归的机器（有 gcc15 的那台——
`7084951` 的 message 就是以"gcc15 下宿主编译会直接报错"为前提写的）一次做完。

## 3. 重跑后要回填的东西

1. ①：各键位表正文的**实际字符数**（决定 `GUI_VIEW_STATUS_CHARS` 抬到多少，或要不要自适应省略分隔符）。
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
以后整体下移，一次打废那批引用。本轮改法已实测**前 696 行与 HEAD 逐字节相同**
（`diff <(git show HEAD:$F | head -n 696) <(head -n 696 $F)` 空输出）⇒ 引用零漂移。

校验口径：`tools/check-comments.sh EasyEfiPkg/Include/Contract/GuiView.h` 0 发现、首 3 字节无 BOM、
`tools/check-secrets.sh` 全绿。**没有编译**——本机无 cc/gcc/make，改动虽只涉及注释文本，
仍要在有工具链的机器上过一次 `make -f host.mk test` 才算闭环。

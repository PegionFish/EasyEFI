# EasyEFI 交接文档（两条线：S19 镜像/工具链已提交 `d070173`；S22 图形栈基座进行中，接手先读 §0.95）

> 一句话现状（2026-12-04）：**两条线并存**。S19 —— 镜像已修好并重建（SHA 2aed1d10…），但 U 盘里还是旧镜像，下一步是重刷并让用户在 ARM PC（4K 屏）复验（§1、§5）。S22 —— 图形栈**已在构建机上真编真链**（GuiDemo/GuiMini/三个 TUI 应用在 AARCH64+CLANGDWARF 与 X64+CLANGDWARF 下全绿，见 §0.96），宿主单测 **26 tests / 0 failed**（D-23 结案），四条拍板里 1/2/3 已落地、4 待解释；协作口径为**逐步 commit 且 push 到 GitHub**。新 Session 从 §0.95 读，但必须先读 §0.96 的改号与改线。

---

## 0. 项目是什么

EasyEFI = 双架构 UEFI 工具箱镜像（x64 + ARM64）：

```
固件 → ESP 上的 BOOTX64.EFI / BOOTAA64.EFI（EDK2 UEFI Shell）
     → startup.nsh（load NTFS 驱动 → map -r → 启动 Launcher.efi）
     → Launcher 菜单（读 P3 NTFS 卷里的 launcher.json）
     → FileManager / Editor / 外部 EFI / NVRAM 启动项 / Shell / Reboot
```

镜像布局（4 GiB，GPT）：

| 分区 | 大小 | 内容 |
|---|---|---|
| P1 `BOOTX64` (EFI, 512 MiB) | x64 ESP | Shell 991232 B、startup.nsh、ntfs_x64.efi 196608 B、Launcher 69632 B、FileManager 49152 B、Editor 45056 B、`EFI/Apps/*.efi`（规范布局，新增）|
| P2 `BOOTAA64` (EFI, 512 MiB) | ARM64 ESP | 同上 AA64 版（Shell 925696、ntfs_aa64 188416、FM 53248）|
| P3 `TOOLKIT` (Basic Data, 3 GiB, NTFS) | 数据区 | `launcher.json` 1617 B、`scripts/fpt.nsh` 占位、`.easyefi` 标记、空的 `docs/ entries/ payloads/` |

设计文档：`docs/design.md`（§3.2 规定应用布局为 `EFI/Apps/<App>.efi`）；构建/集成：`docs/build-recipe.md`；用户指南：`docs/user-guide.md`；S18 评估：`docs/final-evaluation.md`。

---

## 0.5 协作约定（2026-12-03 起长期有效：小步提交）

1. **一个 commit 只做一件事**，完成且自洽就提交，不攒大提交；目标是任何一步都能单独回滚。
2. **提交前该步校验通过**。Windows 开发机没有 C 编译器、没有 python，因此本地能做的校验只有 `bash -n`、`node --check`（经 node-repl）和静态一致性 grep（契约声明↔定义、INF `[Sources]`↔磁盘文件、元文件无 UTF-8 BOM）。**真正的编译/单测由 Fedora 构建机补做**（`bash scripts/build-module.sh <inf> <ARCH>`、`( cd <模块> && make -f host.mk test )`）。commit message 必须写清"已校验/未校验"，**不得声称编译通过或测试全绿**。
3. message 格式：`pkg/module: 做了什么、为什么`。
4. 仓库已是 git（分支 `main`）。`.gitignore` 已排除构建产物与二进制：`Build/`、`*.img`、`third_party/fonts/*.otf|ttf|ttc`（上游字体经 `third_party/fonts/fetch.sh` 按需拉）、`third_party/lvgl/src`（上游 LVGL 经 `third_party/lvgl/fetch.sh` 拉，只入库脚本与 pin）、`AGENTS.md`（本地协作上下文，含内网信息，永不入库）、`.psacowork/`。
5. 失败尝试不硬提：用 `git revert` 或特性分支；未验证的占位改动单独成 commit，便于精确回滚。
6. 阶段性回报附 commit 摘要（前 7 位 + 标题）。**Windows 侧的恒脏文件**：8 个 `*.sh` / `*.command` / `fetch.sh` 会因 NTFS 无执行位显示 `mode change 100755 => 100644`，属本地假象，**不得提交**（提交会让构建机丢执行位）——`git add` 一律点名路径，禁止 `git add -A` / `git add .`。
7. **2026-12-04 起改为：小步 commit 并 push 到 GitHub**（用户指令，覆盖此前"只本地 commit 不 push"）。公开仓库的前提条件必须先满足：`tools/check-secrets.sh` rc=0，且**提交历史**（不只是工作树）也不含内网地址——本轮已为此改写历史（见 §0.96）。push 前 GitHub 需本机代理在跑。
8. **开发任务拆成多个 subagent 并发执行**（提效）。每批开工前先切成互不依赖的工作单元（按模块/目录），并明确**文件所有权**：禁止两个 agent 同时改同一文件 / 同一 INF / 同一 `module.dsc.inc`。`EasyEfiPkg/EasyEfiPkg.dsc`、`scripts/integrate.sh`、`boot/startup.nsh` 为 **leader 独占**，子任务只提需求不直接改。共享接口先定契约（`Include/Contract/*.h`）再并行；子任务互不等待，靠契约与文档对齐，真有串行依赖的单独排后。汇合后逐块验证、逐块 commit；回报时说明拆分方式、并行路数、各自产出与 commit 摘要。

---

## 0.9 S22 图形 GUI 技术基座（2026-12-03 快照）

本轮范围按用户裁定收敛为**架构分层与技术基座**，不做界面风格选型（A/B/C/D）、不迭代 mockup、不打磨控件外观。`docs/ui-mockups.html`（键盘优先参考页，已实证）与 `docs/lvgl-gui-design.md` 保留不动，作为后续前端讨论素材。

**已入库（逐模块 commit）**：`241b4b8` LVGL 上游获取与 pin → `56c5582` LvglLib（lv_conf.h + 311 TU 源清单 + 门面头）→ `bc8afdd` LvglPortLib（GOP 显示 / tick / 内存钩子 / 1ms 事件泵）→ `4aa608f` LvglInputLib（键盘第一等、指针可选）→ `77fe0d3` 字体管线（fetch.sh + LvglFontCjkLib 四级降级 + tools/font）→ `a5e36c2` QEMU 指针注入与像素断言 → `df1ba23` 设计文档 → `b1885f0`/`08ad18d` 文档修正 → **`76cd8ab` GuiCoreLib + `Contract/GuiView.h`（键位表收敛为 F1/F2/F9 + Ctrl 组合 + 标点，19/23/21 行）→ `6849e15` §6.2 同源同步 → `8ba0e33` gui-verification 验收矩阵 + `tests/expect/gui-*.txt` → `ebddeeb` `docs/architecture.md` 架构债 D-1…D-20 → `e15ea6e` build-recipe 的 S22 接线章节**。以上除 `76cd8ab` 之后的三笔是文档外，代码块**全部仍未编译验证**（本机无编译器）。

**仍未提交的工作树**：`Application/GuiDemo/**`、`Application/GuiMini/**`、`Library/Lvgl{Port,Input,FontCjk}Lib/**`、`tools/font/{gen-cjk-font.sh,check.sh}`、`scripts/{build-one.sh,build-module.sh}`、`EasyEfiPkg.dsc` 的 6 行 `!include`、`docs/ui-mockups.html`；另有 9 个纯权限位（100755→100644、0 行内容差异）的假变更长期存在，任何 `git add -A` 都会误吞。

**报告可信度（本轮踩到的坑，长期有效）**：并行 subagent 的"服务器实测"结论有相当比例与仓库实况矛盾——声称给 `build-one.sh` 加了 `--record` 并生成 `tests/expect`（仓内脚本查无此参数）、声称写了 `docs/build-recipe.md` 的 GUI 章节（该文件当时零改动）、声称"三个 LvglPortLib 消费者都没链 BaseLib"（两个 INF 都列了）、把构建日志里的 `FVFREE`（剩余空间）读成"需要 3.8 MB"、且多条流并发跑 edk2 build（明确禁止，会产生假错）。**下一个人引用任何"已实测"前先自己 grep 一遍。** 六条流里有五条在 150 轮上限处中断，盘上的代码是"改到一半"的状态，需逐 diff 复核后才能提交。

**本轮实测的两条接线事实（省得下一个人再查）**：

- 本仓惯例是**库类不在 `EasyEfiPkg.dec` 声明**（DEC 里没有 `[LibraryClasses]` 段），类名只出现在模块 INF 的 `[LibraryClasses]` 与各 `module.dsc.inc` 的 `[LibraryClasses]` 映射里；既有 TuiWidgetLib/EfiCompatLib 等一直这么编，S22 新库沿用同一写法，不需要动 DEC。
- 交叉检查通过（2026-12-03，静态 grep）：凡在 INF 里消费 `LvglLib` 的模块（LvglPortLib / LvglInputLib / LvglFontCjkLib / GuiDemo）**都同时列了 `LvglPortLib`**（`lv_mem_*_core` 符号在那里）；`CompilerIntrinsicsLib|MdePkg/...` 的显式映射在 `EasyEfiPkg/Library/LvglLib/module.dsc.inc:14`，DSC 侧不缺。

**DSC 接线状态（原来的"待裁决"已结案为"待上机"）**：`-m` 到底要不要模块列在 DSC `[Components]` 里 —— **要**。2026-12-03 服务器实证：GuiMini 未列入时直接 `error F002: Module for [X64] is not a component of active platform`，所以 `docs/build-recipe.md:84` 的 S00 老记录与 `scripts/build-one.sh` 的预检 1 都成立，而"没有 S22 include 时 `-m` 照样走到链接"那两条流报作废（复验命令见 build-recipe「待裁决」第 1 条）。但 `EasyEfiPkg/EasyEfiPkg.dsc` 工作树里那 6 行 `!include`（GuiCoreLib + 四个 LVGL 库 + GuiDemo）**仍不提交**：提交后完整平台构建就会去编 `LvglLib` 的 311 个上游 .c，而 AARCH64 在 `LV_USE_TINY_TTF=1` 下从没编过（见同文件 1b 条，属产品取舍、待拍板）。顺序是：定 tiny_ttf 取舍 → 双架构把 6 个模块真编过 → 再单独一个 commit 接 DSC；GuiMini 同规则（先手工 `build-one.sh` 编过才进，编不过就不进）。GuiDemo **只"能被编出来"**（还待实测）——是否进 integrated 镜像由 `scripts/integrate.sh` + `boot/startup.nsh` 决定，那两处本轮按裁定保持未改。

**本轮文档体检（2026-12-03，纯静态，未编译）**：引用门 `tools/check-citations.sh` 只保证"被引行非空"，管不住"被引行讲的是不是那件事"。按"整行只有一个反引号标识符 ⇒ 它应出现在被引行 ±3 内"的高信号口径复核，首轮 61 条可判引用里 43 条不合格，逐条读到真身后**行内**改正；改完复跑又挑出第二批、第三批，共 **4 份文档 55 行**：`docs/lvgl-gui-design.md` 43 行（含 `GuiView.h:179-209`→`183-216`、`Sub` 408→434、`GuiViewRowNumber` 351-355→379-381）（§6.2–§6.4 键位/焦点/type-ahead）、`docs/gui-verification.md` 7 行 8 处（含 D4 那条已被现状推翻的"kbd group 只有一个对象"前提）、`docs/font-cjk-budget.md` 1 处（原引的 `LICENSE` 检查在脚本里并不存在）、`docs/architecture.md` 4 行（含把 tick 同源口径从 `gui-verification.md:506` 改到真身 **516**）。四份都是行内替换，总行数一字未动（454/593/430/283）。收尾复跑剩下的告警抽读后都是"一行两引用被交叉配对"的噪声⇒这口径是筛子不是门，且一轮扫不干净。唯一没验的是 `docs/architecture.md:335` 对 `AGENTS.md:68` 的引用：那文件不入库、含内网地址，本机不去读它。根因是 `GuiView.h` 在契约演进中往注释里插过行 ⇒ 同一篇文档里 +3/+4/+7/+25 并存，**没有一个固定偏移可套**，只能逐条读；改完契约头不要指望门会拦下这类错。① 号红的量级另有 `tools/keybar-length.pl`（照抄 `GuiViewKeyBarBuild` 四条判据的静态模拟，表换写法会 `die` 而不是给一个悄悄算错的数）：只有 List 溢出、溢出 12 字符，被 `break` 丢掉的是 **Ctrl+Q 退出**；数字与抬容量的数组代价清单见 `docs/guicore-host-test-triage.md` §5，门的局限记录见 `docs/build-recipe.md` 限制 ②′。

**里程碑目标**：先在真机或 QEMU 上起一个最小可运行窗口（GOP + tick + 内存 + 事件泵四地基），再谈界面。

---

## 0.95 S22 接手清单（2026-12-03 收尾；**新 Session 从这一节开始读**）

### 第 0 步 · 跑三门（串行，约 2–3 分钟，本机就能跑）

```bash
cd /d/EasyEFI
bash tools/check-citations.sh --all-md --strict --quiet; echo "rc=$?"   # 期望 rc=0（本轮收尾 0 WARN / 0 FAIL / 7 个文件 SKIP；PASS 数随引用多少浮动）
bash tools/check-secrets.sh --quiet; echo "rc=$?"                       # 期望 0；自检：bash tools/check-secrets.sh --self-test
perl tools/keybar-length.pl                                             # ① 的量级；CAP 自动读契约头（现 288 ⇒ 三表零截断），传 256 可复现旧溢出
git status --porcelain | grep -v '^ M'                                  # 期望空：出现 ?? 就是临时文件没清；` M` 的应当只有 DSC + 8 个权限位假变更
```

三门任一非 0 先修门再动内容：这个仓库的错误会顺着 `文件:行号` 引用传染给下一个 Session。
改过 `.c/.h/.S` 的话再加 `bash tools/check-comments.sh`（它只扫这三种，改 docs 时必报"没有可扫文件"，属正常）。

### 第 1 步 · 读四份东西（顺序有意义）

本节 §0.9（现状快照与红线）→ `docs/guicore-host-test-triage.md` §1 逐条定责 + §4 契约侧进展 + §5 ① 的量级 →
`docs/build-recipe.md` 的「S22 图形栈构建接线」与「待裁决」第 1 条（已结案为**待上机**）→ `docs/architecture.md`
的债表 D-1…D-24（本轮新增 D-21 `LV_` 前缀、D-22 内网地址出库、D-23 宿主红、D-24 行号引用）。

### 第 2 步 · 工具链：本机仍没有，但构建机已经跑通了（照这段做，别再自己摸）

- **本机（Windows）**：无 cc/make/node，`python3` 是 WindowsApps 占位。能做的只有 `bash -n`、
  `perl` 静态量测、三门、契约与文档。**任何时候不许写"编译通过 / 测试全绿"**——但这句话现在
  只约束本机，下面的构建机实证除外。
- **构建机可用且已建立工作树**：经 `.psacowork/sshx.cmd`（askpass 包装）登录，工作树在
  **`~/es22`**（由 `git bundle` 同步，与仓库 HEAD 逐提交一致；`third_party/lvgl` 是**真实副本**，
  不是软链——软链会让 `LV_CONF_PATH=../../../…` 穿透到被链目录的兄弟树，读到错的 `lv_conf.h`）。
  `~/EasyEFI` 那份是废弃陈旧副本（已放 `README.NOT-SOURCE.md`，且它的 `lv_conf.h` 私改已还原），
  **不要拿它当事实来源**，但它压着 18 GB 的 `Build/` 与三个 `.img`，删前要人确认。
- **单模块**：`bash scripts/build-one.sh <inf> <X64|AARCH64> [toolchain]`，串行。注意
  `LvglPortLib`/`LvglInputLib`/`LvglFontCjkLib` 的碎片只有 `[LibraryClasses]`，**`-m` 单编必 die**；
  验证它们要走上层 `GuiDemo`/`GuiMini`，让 edk2 把库当依赖拉进来（顺带也就验到了链接）。
- **全量平台构建**（= 接了 DSC 之后 `integrate.sh` 真正会跑的东西）：先 export
  `WORKSPACE/PACKAGES_PATH/EDK_TOOLS_PATH/CONF_PATH` 再 `source edksetup.sh`（顺序反了会
  `build: command not found`），然后 `build -p EasyEfiPkg/EasyEfiPkg.dsc -a AARCH64 -t CLANGDWARF -b RELEASE -j 16`。
- **两个测量口径坑（本轮踩过）**：① `nm -u OUTPUT/*.efi` 只会得到 "no symbols"（GenFw 剥了符号表），
  要证明"无未定义符号"得看 **`DEBUG/*.dll`**；② `pgrep -f 'build -p EasyEfiPkg'` 会自匹配当前
  命令行，得出假的 "RUNNING"（`scripts/killtest.sh` 用短模式就是为这个）。
- **宿主单测**：`( cd EasyEfiPkg/Library/GuiCoreLib && rm -f tests/run-tests* && make -f host.mk test )`
  —— 现在应当是 **26 tests / 0 failed**；若又变红，先读 `docs/guicore-host-test-triage.md` §6，别顺手改测试。

### 第 3 步 · 这 4 件事等用户拍板（没拍板就改代码 = 越权）

| # | 待决 | 状态（2026-12-04 用户拍板） |
|---|---|---|
| 1 | PgDn 语义三方不一致：契约 `GuiView.h:140`、实现、用例各说一套 | **已拍板并落地（`9fac836`）**：整页翻页——视口走整整 `VisibleRows` 行、两端钳制，选中落在新视口首行（两向同规则）；契约/实现/用例三处同批改齐 |
| 2 | 键位条装不下时：整条丢弃 + `EFI_BUFFER_TOO_SMALL` 被上层 `(VOID)` 吞掉 | **已拍板并落地（`9fac836`）**：`GUI_VIEW_STATUS_CHARS` 256→**288**（"现代 64 位机器没理由用不起"）；用例里 5 处硬编码 `256` 一并改成宏，否则抬容量不生效 |
| 3 | AARCH64 要不要 `LV_USE_TINY_TTF=1` | **已拍板：换 clang 保矢量中文**。实测 AARCH64+CLANGDWARF 下 `-mgeneral-regs-only` 根本不出现（那是 GCC 的 `CC_XIPCOMMON`），GuiDemo/GuiMini/Launcher/FileManager/Editor 全链 rc=0；用户另表示 x86 也可统一 clang 以简化依赖链（x86 本来就是 CLANGDWARF，真正待定的是**要不要把平台默认与 `integrate.sh` 的 tcdir 映射一起换**） |
| 4 | DSC 接线与 GuiDemo/GuiMini 进镜像的时机 | **已解释并实测（2026-12-04），未实施——因为它和 leader 文件耦合**。那 6 行 `!include` 唯一的行为差别是让 `build -p EasyEfiPkg.dsc`（= `integrate.sh` 跑的那条）开始编 GUI 栈；`-m` 单模块不受影响。实测：**AARCH64+CLANGDWARF 全量清空重建 = `- Done -`、0 error、29 s**（GuiDemo 540,672 B / Launcher 86,016 / FM 53,248 / Editor 45,056）；**AARCH64+GCC 全量 = rc=1**，死在 `LvglLib` 的 `-mgeneral-regs-only`。而 `scripts/integrate.sh:18` 的 `tcdir()` 把 AARCH64 写死成 `RELEASE_GCC` ⇒ **只接 DSC 不改 tcdir() 会让镜像构建当场红**；更阴的是 `efi()` 找不到产物时 `echo ""` 返回空串、调用方静默跳过，可能"构建成功但镜像少装东西"。建议顺序：改 `tcdir()`（需授权）→ `NO_DOCKER=1 bash scripts/integrate.sh` 出真镜像 → QEMU 冒烟 → 最后单独一笔接 DSC。GuiMini 只差顶层第 7 行（碎片已含 `[Components]`，实测补一行即编过）；是否进镜像仍由 `integrate.sh`+`boot/startup.nsh` 决定，两处本轮未动。容量不是问题：应用是拷进 FAT ESP（64 MiB，现约 1.4 MiB），全量日志里没有 FV 空间输出——"3.8 MB 装不下"是把 `FVFREE` 读反了 |

### 红线（不可协商，任何 Session 都有效）

仓库是**公开**的（`PegionFish/EasyEFI`）⇒ 内网构建机地址、`.psacowork/` 下的明文凭据、`AGENTS.md` 的原文内容
一律不得出现在任何 tracked 文件、commit message、构建日志或对本会话的回复里（机器门：`tools/check-secrets.sh`）。
**逐步 commit 并 push**（2026-12-04 起，取代旧的"只本地 commit 不 push"）——但 push 的自检面比
`check-secrets.sh` 宽：它只查**当前 tracked 集合**，查不到历史 blob。本轮实测 `git log --all -S<地址>`
揪出 6 个提交（含那笔"地址出库"的清理提交，它的 diff 自己就带着被删掉的地址），已改写历史后才 push
（§0.96）。**从本机 SSH 到构建机是允许且既定的**（`AGENTS.md` 的 `.psacowork/sshx.cmd` askpass 包装，
本轮就是靠它把 S22 第一次编过的），旧条目里那句"不从本机 SSH"与 `AGENTS.md` 自相矛盾，作废。
不使用破坏性 git（`reset --hard`、`clean -f`、`branch -D`、`checkout --`）；`git add` 永远写显式路径，
**不要 `git add -A`**（会吞掉那 8 个 `100755 => 100644` 的权限位假变更）。改写历史另有一条硬账：
40 个提交全部换号，tracked 文档里的短 SHA 引用会集体变成死引用，必须同轮修（本轮 26 个，见 §0.96）。
`EasyEfiPkg/EasyEfiPkg.dsc`（工作树里还有 6 行未提交的 `!include`）、`scripts/integrate.sh`、`boot/startup.nsh`
是 **leader 文件**：本轮只读不写。唯一的内容硬规则是**文件不带 BOM**。

### 本轮已入库 / 未入库（对账用）

`scripts`/`tools`/`docs`/契约四块的本地链：`d4f2c1c` → `68dd9a4` → `6f35eb1` → `2332382` → `57f128c` →
`112e4b6`（docs 引用体检 51 行）→ `9971db6`（门 `--all-md` + `tools/keybar-length.pl`）→ `fca7981`（契约
`:329` 注释 + architecture）→ `47e2a7e`（triage §5 量级 + HANDOFF 结案）。
**本段旧版列的"仍未提交"清单已全部过时**：`Application/GuiMini/**`（`69b7baf`）、
`Application/GuiDemo/**`（`8700c9a`）、`Library/Lvgl{Port,Input,FontCjk}Lib/**`、`tools/font/*`、
`scripts/{build-one,build-module}.sh`、`docs/ui-mockups.html` 均**已入库**，且经 2026-12-04 上机
真编真链（见 §0.96），不再是"改到一半、未经编译器证明"的状态。**当前唯一仍未提交的**是
`EasyEfiPkg/EasyEfiPkg.dsc` 里那 6 行 `!include`（leader 文件，按裁定等双架构编过 + 拍板之后再单独
一笔接），以及本轮新建的 `EasyEfiPkg/Include/LvglTinyTtfCompat.h`（只在构建机上验证过，等拍板 3）。

### 0.96 S22 上机轮（2026-12-04）：第一次真编真链 + 历史改写

**构建机是可用的**（`AGENTS.md` 那台 Fedora aarch64，经 `.psacowork/sshx.cmd`）：gcc 16.2.1、clang 23.1.6、
lld/llvm-ar、make、node v22.23.1、edk2 树与 BaseTools（已编译，GenFw 在 `Source/C/bin/`）。

**同步**：构建机上那个 `~/EasyEFI` 是**非 git 的老副本**（`lv_conf.h` 被私改成 `LV_USE_TINY_TTF 0`，
无 `third_party/fonts/`），别拿它当事实来源。本轮用 `git bundle` 另建 `~/es22`（HEAD 与本机一致），
`third_party/lvgl` 用本机 tar 覆盖成**真实副本**——注意软链会让 `LV_CONF_PATH=../../../…` 穿透到
被链目录的兄弟树，实验时会读到错的 `lv_conf.h`（本轮踩过，第一次"tiny_ttf=0 也报 float"的结论就是这么废的）。

**编译结论**（串行，逐模块日志）：

| 组合 | 结果 |
|---|---|
| `LvglLib` AARCH64/GCC + `TINY_TTF=1` | 失败：6 处 `-mgeneral-regs-only`（`stb_truetype_htcw.h` 2193/2959/3013/3033/4095/4115），且 gcc **不认** `-mno-general-regs-only` |
| `LvglLib` AARCH64/GCC + `TINY_TTF=0` | **rc=0**（其余 310 TU 全绿） |
| `LvglLib` AARCH64/**CLANGDWARF** + `TINY_TTF=1` + compat 头 | **rc=0**（clang/AARCH64 不加该 flag，`tools_def.template:1299`） |
| `GuiDemo` 全链 X64/CLANGDWARF | **rc=0**，`GuiDemo.efi` 552,960 B，nm 无未定义符号 |
| `GuiDemo`/`GuiMini` AARCH64/GCC + `TINY_TTF=0` | **rc=0**，540,672 B / GuiMini 链接通过 |
| `GuiDemo`/`GuiMini` AARCH64/CLANGDWARF + `TINY_TTF=1` | **rc=0**，GuiMini 356,352 B |

**上机才暴露的、此前所有文档都没记的真错误**（都已修并入库）：`build-one.sh` 的 GenFw 预检认错路径
（导致"仓库版从未真跑"）；`lv_tiny_ttf.c` 裸用 `memcpy`/`floor` 缺 include（三组合通用，不能用
`-Wno-error` 压）；`InputMouse.c` 的 `AbsoluteMinimumX/Y` 拼错（真名 `AbsoluteMinX/MinY`）+ 一个
没人读的 `Status`；`LvglPort.c` 用了 `DEBUG()` 却没 include `DebugLib.h`。另：**UEFI_DRIVER 不吃
XIP flag**，所以"移植层第一个用 double 的模块编不过"这个担心对 `LvglMath.c` 不成立。

**宿主回归 5 红 → 2 红 → 0 红**：⑤ 改判为实现缺陷（`GuiViewFormatMtime` 是 setter，被 `FmFillRow` 当
appender 用），③④ 按定责只改测试；剩下 `:259`（PgDn）与 `:1980`（键位条容量）由用户 2026-12-04 拍板后
在 `9fac836` 落地（整页翻页 + `GUI_VIEW_STATUS_CHARS` 256→288），构建机复跑 **26 tests / 0 failed**，
D-23 结案。取证细节与新行号见 `docs/guicore-host-test-triage.md` §6。

**历史改写**：`main` 由 `283ae04` 改写为当前 tip（HEAD 的 **tree 逐字节不变**，100755 条目 8=8，
工作树未被触碰，备份在 `refs/backup/pre-scrub-main`）。代价是 40 个提交全部换号，tracked 文档里
26 个短 SHA 已同轮改指新号。**下一个 Session 若再做历史改写，必须连这笔账一起收尾。**
（该备份已于 push 验证后删除并 `gc --prune=now`，本地不再残留含地址的对象。）

**字体烘焙（拍板 6）现状**：烘焙链路第一次真跑通了工具侧——构建机 npm 不可达，但
`lv_font_conv@1.5.3` 的 tarball **自带依赖闭包**，本机 `curl` 取包传上去解包、用脚本已有的
`LFC_CMD` 指过去即可离线跑（实测 `--version` = 1.5.3，与锁定版本一致）。过程中修掉一个
从未真跑过的 bug：脚本传的 `--relative-project-path` 在 1.5.3 里不存在（`ab89185`）。
**卡点是内容不是工具**：`punct-cjk.txt` 里有 **24 个码位 Noto Sans CJK SC 根本没有**
（U+201B U+203D U+2120 U+21D3 U+25CD U+2611 ☑ U+2618 U+263A U+263B U+26AA U+26AB U+26C4
U+26D4 U+26E9 U+26F3 U+26F5 U+270D U+2714 U+2715 U+2716 U+2717 U+2718 U+2764 U+2794），
而 lv_font_conv 对"区间内一个字符都没有"是 **fatal**，所以烘焙零产物退出。三条出路待定：
给脚本加"按字体覆盖过滤码位"、从那两个字表里删掉这 24 个、或换/加一个含符号的字源。
另外 `docs/font-cjk-budget.md` §7 的 runbook 写的字文件名是 `NotoSansSC-Regular.otf`，
实际 pin 的是 `NotoSansCJKsc-Regular.otf`（16,437,364 B / sha `2c76254f6fc3…`，已上传构建机核对一致）。

**顺手结掉的一条一级债**：D-15（"X64 走 CLANGDWARF 时 `-DUEFI_BUILD` 是否生效无法本机核实"）
已用构建机日志证实生效（`Conf/tools_def.txt:1135` 的 `*_CLANGDWARF_*_*_FAMILY = GCC` +
X64 编译行实测带 `-DUEFI_BUILD`）⇒ 那 28 个只写 `GCC:` 行的 INF **不需要**批量补行。
详见 `docs/architecture.md` D-15。

**下一手（按价值排序，均未动）**

1. 拍板 4 那串（改 `tcdir()` → 出真镜像 → QEMU → 接 DSC），需要用户授权动 leader 文件。
2. 烘焙那 24 个码位的处理方式（倾向：给 `gen-cjk-font.sh` 加"按字体覆盖过滤"并记录丢弃项）。
3. **S19 那条线的镜像对不上**：构建机 `~/EasyEFI/easyefi-integrated.img` 是
   `3ed247c3…`（12-01 构建），而 §5 要求刷的是 `2aed1d10…`（11-27 在 macOS 侧产出）。
   刷盘脚本的硬校验会直接拒绝，先确认要哪一份再刷。
4. 本机 `refs/backup/pre-scrub-main` 已删、旧 tip 已 gc；构建机上留有 `~/es22`（工作树，含
   Build/ 产物）、`~/lvfc`（离线 lv_font_conv）、`~/chain.sh`（串行构建 runner）、`~/logs/`。
   `~/es22` 的工作树是**脏的**（我 scp 进去的实验文件 + 那 6 行 DSC），不要拿它的
   `git status` 当仓库状态读。

---

### 本机环境事实（省得重新试错）

`perl` 可用（本轮的引用体检与键位条量测都靠它）；`python3` 是 WindowsApps 占位、不可用；无 cc/make/node/ASan；
Git Bash 没有 `rev`。每次 Bash 调用结束都会把 cwd 复位到会话目录 ⇒ 命令要写成 `cd /d/EasyEFI && …`。
提交身份不在配置里：`git -c user.name=PegionFish -c user.email=<见本地 git 配置或 AGENTS.md> commit -- <路径>`。
LF→CRLF 的 warning 是 autocrlf 的正常噪音，不是改动。

---

## 1. 当前状态（**这是 S19 那条线**，2026-11-27；S22 图形栈见 §0.9 / §0.95）

### 已修复 + 已验证（QEMU 双架构 + 宿主单测）

1. **4K 屏字体极小**（用户实机：4K 固件默认 320x75 → 每字符约 12px）
   - `TuiInit` 模式选择改为“可读性优先”：候选按 `(Cols 升序, Rows 降序, Mode 升序)` 排序；第一轮选 **Cols>=80 && Rows>=25** 的第一个可寻址模式；第二轮才退回旧“面积最大”策略兜底；全失败保底 80x25。
   - 效果：4K 固件不再选 320x75，而是能用字最大的 80 列模式（通常 80x25 或 80x50）。
2. **按键时光标逐行爬、很慢**（旧实现每帧 `TuiClear()` 把全屏置脏 → 每次按键重绘 320x75=24000 格）
   - `TuiFlush` 改为**双缓冲差分**：`mShadow` + `mValid`，只输出“脏且与上次屏幕不同”的格；无变化的帧 0 次 OutputString。
   - 每行只输出 `[First..Last]` 需求区间（区间内空格也输出，保证串口/终端输出连续可读、expect 可匹配）。
   - 新增契约 `TuiInvalidate()`：外部镜像（子 EFI、嵌套 Shell）改写屏幕后调用，下次 Flush 全量重绘；Launcher 两处 Exec 后、FM 两处 Exec 后已调用。
3. **FileManager 菜单项 `Exec Failed 0x8000000000000E`**（EFI_NOT_FOUND）
   - 根因：Launcher 只找 `EFI/Apps/FileManager.efi`，而 integrate.sh 产出的镜像是 `EFI/FileManager/FileManager.efi` → 探测失败。
   - 修复：Launcher 按 ①`EFI/Apps/<App>.efi` ②`EFI/<App>/<App>.efi` ③`EFI/Apps/<App><SUFFIX>.efi` 依次探测；integrate.sh 现在**同时**产出两种布局。
   - FM 内部 F4 编辑器路径同类 bug 一并修复（BootFs + 卷相对路径 + 三布局探测）。
   - QEMU 验证：aa64 菜单 Down×4 + Enter 进入 FileManager 成功（截图见 `evidence/fm-aa64.png`）。

### 尚未验证 / 未完成

- **U 盘仍是旧镜像**（SHA 1c64c4ab…，无以上修复）→ 必须重刷（§5）。
  **但 §5 这一节整体已经过时，先核对再动手**：构建机 `~/EasyEFI/easyefi-integrated.img` 实测
  **402,653,184 B（≈384 MiB，SHA `3ed247c3…`）**，是 12-01 按新模板（两个 EFI 分区各 64 MiB、
  总模板 384 MiB）产的；而 §5/§8 描述的是 11-27 的 **4 GiB** 镜像 `2aed1d10…`。所以 §5 的
  `last usable sector is 61439966` 断言、§0 表格与 §6.4 的"镜像固定 4 GiB / P3 只有 3 GiB"
  都与现行模板不符——`check-citations.sh` 只验行号有效性，验不出这种**跨节口径过期**。
  另外 AGENTS.md 已把主力刷盘路径改为 Windows 侧 `.psacowork/flash-usb-win.ps1`（盘身份硬校验 +
  从镜像 GPT 现读布局 + P3 在线扩到盘尾 + 分区级 SHA 比对），§5 的 macOS 流程只在 macOS 适用
  且**不扩 P3**。
- 实机 4K 字体与按键流畅度未复验（需用户在新镜像上测）。
- Editor 菜单项、FM 内 F4 打开文件未在 QEMU 专门验证。
- **ARM PC 上 startup.nsh 没有自动执行**（用户进 Shell 后手动启动 EasyEFI 可用）——根因未查清，见 §6。
- S19 改动已提交 `d070173`（见 §4）。
- `docs/final-evaluation.md` 未更新 S19 变化。

---

## 2. 用户反馈原文（实机测试）

- `"ARM PC，进Shell之后手动进入EasyEFI可用，在4K屏上默认到320*75导致字体极小"` (m00261)
- `"而且每次按键盘光标都要爬过每一行，很慢"` (m00304)
- `"进入文件管理器显示Exec Failed 0x8000000000000E"` (m00439)
- 更早：`"你这个image里面包东西了吗？怎么只有EFI Shell？"` (m00225) —— 解释：BOOT*.EFI 是原版 UEFI Shell（引导器），菜单由 startup.nsh → Launcher.efi 提供；镜像本身不含 OS 安装介质/FPT/AFU 二进制（payloads 为空是设计）。

---

## 3. 环境

- macOS 27.2.1（arm64，Apple Silicon）；用户另一台测试机是 **ARM PC（4K 屏）**。
- Docker Desktop + 镜像 `easyefi-build:latest`（775 MB，Dockerfile 在 `docker/Dockerfile`）。
- edk2 源码缓存：`~/.cache/easyefi/edk2`（版本锁定见 `docs/pins/S00-edk2.md`），容器内只读挂载到 `/edk2`。
- QEMU（Homebrew）：`/opt/homebrew/bin/qemu-system-{x86_64,aarch64}`，固件在 `/opt/homebrew/share/qemu/edk2-*.fd`（QEMU 11.1.3）。
- U 盘：`/dev/disk5`，F503 32GB，USB/External/Removable，31457280000 B；已验证可被固件识别为 EFI 启动项。
- 构建产物路径（注意目录名重复）：`Build/EasyEfiPkg/RELEASE_GCC/<ARCH>/EasyEfiPkg/Application/<App>/<App>/OUTPUT/<App>.efi`。

---

## 4. 代码改动清单（S19，已提交 `d070173`；交接包内 `S19-uncommitted.patch` 为提交前快照）

`git diff --stat`（11 文件，+321/−91）：

| 文件 | 改动 |
|---|---|
| `EasyEfiPkg/Include/Contract/TuiScreen.h` | +`TuiInvalidate`；注释更新为差分重绘/可读优先 |
| `EasyEfiPkg/Library/TuiScreenLib/TuiScreen.c` | +184/−?：`ModeLess()` 排序、`TuiInit` 两轮模式选择、`mShadow`/`mValid`、`CellNeeds()`、`TuiFlush` 行内区间差分、`TuiInvalidate()` |
| `EasyEfiPkg/Library/TuiScreenLib/tests/test_tuiscreen.c` | t06_1 a/d/e、t06_5、t06_9 期望更新；新增 t06_10（差分无变化=0 输出）、t06_11（Invalidate 后全量）、t06_12（{80x25,100x31,160x50,320x75}→80x25） |
| `EasyEfiPkg/Library/TuiScreenLib/tests/MockConOut.h` | `MOCK_CONOUT_MAX_ROWS 128→256`、`_COLS 256→512`（原 mock 装不下 320x75，UBSan OOB） |
| `tests/host/mocks/MockTui.c` | +`TuiInvalidate` 空实现 |
| `EasyEfiPkg/Application/Launcher/LauncherCore.c` | `DoExecEfi`/`DoExecNsh` 成功后 `TuiInvalidate();` |
| `EasyEfiPkg/Application/Launcher/LauncherGlue.c` | 新增 `ResolveAppPath()` 三布局探测，`ResolveAppPaths` 改用 |
| `EasyEfiPkg/Application/FileManager/FileManagerGlue.c` | `FM_GLUE.BootFs`（ESP 匹配时记录）、`FM_INIT.BootFs`、EditorPath 三布局卷相对探测 |
| `EasyEfiPkg/Application/FileManager/FmCore.h` | `FM_INIT` +`FS_OPS *BootFs`；EditorPath 注释改卷相对 |
| `EasyEfiPkg/Application/FileManager/FmCore.c` | F4 用 `BootFs`（否则 cur_fs）；Exec 后 `TuiInvalidate()` |
| `scripts/integrate.sh` | app 复制后追加 `EFI/Apps/<App>.efi` 规范布局副本 |
| `scripts/flash-usb-macos.sh`（新增） | 更新 `IMG_SHA=2aed1d10…`；校验从“挂载+逐文件 shasum”改为**分区级裸设备 SHA 对比**（见 §5）；`set -o pipefail` |

本次新增并入库的文件：`scripts/flash-usb-macos.sh`、`scripts/flash-usb.command`、`scripts/shot-fm-keys.txt`；本地不入库的产物：`*.serial.log`、`.flash-usb.log*`、`dist/`（已写入 `.gitignore`）。`docs/design-review.md`、`docs/parallel-tasks.md` 为历史未跟踪文档，本次一并提交。

**已使用的 commit message**：`S19: 4K 可读优先模式选择 + TUI 差分重绘 + EFI/Apps 布局探测`（sha `d070173`）

---

## 5. 写盘流程（关键：macOS TCC 权限墙）

### 为什么只能用 Terminal + sudo

- 本机写可移除盘受 **TCC `SystemPolicyRemovableVolumes`** 门控。DeepSeek Harness（bundle id `com.deepseek.dsh`）的用户进程被拒；`osascript ... with administrator privileges` 得到的是 **authtrampoline 合成会话（auid=-1）**，TCC 无法归属/弹窗 → root 下 `dd` 仍 `Operation not permitted`；`launchctl submit` 起的 daemon 无 bundle id，同样被拒；`chmod 666 /dev/rdisk5` 也被系统策略 EPERM。
- 唯一可靠路径：**Terminal.app + sudo**（Terminal 是正常 GUI App，TCC 归属有效；sudo 给出 root 身份过 DAC）。用户只需输一次密码。
- 完整排查记录在 `.flash-usb.log.failed-2003`（本包 evidence 内）。

### 重刷命令（下一步就要做）

```bash
# 双击也行：open -a Terminal /Users/bob/EasyEFI/scripts/flash-usb.command
docker 无关，直接：
sudo /bin/bash /Users/bob/EasyEFI/scripts/flash-usb-macos.sh /dev/disk5
```

脚本行为（`scripts/flash-usb-macos.sh`）：

1. root 检查 → `diskutil info /dev/disk5` 硬校验（Whole/Removable/External/USB、尺寸 ≥ 4 GiB）
2. 镜像大小 + **SHA-256 必须等于 `2aed1d10f69d3e5341709e6f8ff287e45c3f8c7939f3b0c01c293d5f9b416b31`**
3. `diskutil unmountDisk force` → `dd if=easyefi-integrated.img of=/dev/rdisk5 bs=4m`（约 140 s）
4. `printf 'x\ne\nw\ny\n' | gdisk /dev/rdisk5` 把备份 GPT 迁到盘尾（4 GiB 镜像烧到 31.5 GB 盘后备份头原本在 4 GiB 处）
5. `gdisk -l` 断言 `last usable sector is 61439966` + 存在 TOOLKIT/BOOTX64/BOOTAA64
6. **分区级字节校验**：对镜像与磁盘各自计算 P1(1 MiB,512 MiB)/P2(513 MiB,512 MiB)/P3(1025 MiB,3072 MiB) 的 `dd | shasum -a 256` 并比对（不挂载，避开 bob 挂不了 ESP 的问题）
7. 打印 `FLASH_RESULT=OK`；日志 `/Users/bob/EasyEFI/.flash-usb.log`

失败排障看日志；若“目标盘身份”不过，多半是 disk5 变了（换口/换盘/挂载状态），先 `diskutil list` 确认。

### 已废弃/不要用

- `/tmp/easyefi-ref-p{1,2,3}.sha256`：旧镜像（19:41）的逐文件哈希，**已过期**（新脚本不再使用）。
- 旧镜像 SHA `1c64c4ab564beea8c4f645cfd00f70fe00386606d0bb6ac320df9d6c873e35c4`（U 盘里现在就是它）。
- `scripts/fix-gpt.sh` 是 Linux-only（sgdisk/losetup），macOS 上用 gdisk 交互序列。
- 本机 `/usr/local/bin/sgdisk` 损坏（缺 libpopt），不要用。

---

## 6. 已知问题 / 风险（交接后要处理或解释）

1. **ARM PC 上 startup.nsh 未自动执行**（用户进 Shell 后手动 `fs0:\EFI\Launcher\Launcher.efi` 才进菜单）。
   - 可能原因：用户在 “Press ESC in 3 seconds to skip startup.nsh” 时按了 ESC；或启动的是固件自带 UEFI Shell 而不是 U 盘项；或该固件/Shell 版本对 auto-run 的处理不同。
   - 排查建议：让用户确认屏幕是否出现 “Press ESC in 3 seconds to skip startup.nsh…”；在 Shell 里 `map -r`、`ls fs0:\EFI\Launcher\`、`fs0:\startup.nsh`。若确认是 ESC 误按，告知不要按 ESC。
2. **Secure Boot**：所有 EFI 均未签名，SB 必须关闭；开着 SB 时连我们的 Shell 都不会跑（用户能进 Shell 说明 SB 已关或该固件放行）。
3. **Windows 安装器提示** “partition start sector / sectors per track / heads 未设置”（mkimage 输出）——GPT 分区未按 4K 对齐/CHS 未填，不影响 UEFI 引导；若后续要做 Windows 安装盘需处理。
4. **镜像固定 4 GiB**（P3 只有 3 GiB）。扩容：Linux 下 `scripts/fix-gpt.sh --grow`（或 gdisk 调整 + ntfsresize），macOS 本机没有 ntfsresize。
5. 菜单 5/6（FPT/AFU）是**占位脚本**，不随镜像分发厂商工具；`entries/ payloads/` 需用户自备内容。
6. 文字 UI 依赖 ConOut 文本模式；若固件只支持极少数模式，新策略会退到 80x25（可接受）。

---

## 7. 构建 / 测试 / 集成命令（全部已验证可用）

```bash
cd /Users/bob/EasyEFI

# 1) 宿主单元测试（clang + ASan/UBSan）
( cd EasyEfiPkg/Library/TuiScreenLib && make -f host.mk test )   # 12/12
( cd EasyEfiPkg/Application/Launcher   && make -f host.mk test ) # 18/18
( cd EasyEfiPkg/Application/FileManager&& make -f host.mk test ) # 11/11
( cd EasyEfiPkg/Application/Editor     && make -f host.mk test ) # 12/12

# 2) 双架构编译（docker，需先启动 Docker Desktop）
bash scripts/build-module.sh EasyEfiPkg/Application/Launcher/Launcher.inf X64
bash scripts/build-module.sh EasyEfiPkg/Application/Launcher/Launcher.inf AARCH64
# FileManager / Editor 同理（.inf 在各自目录下）

# 3) 重新生成镜像（含 verify + 双架构 QEMU boot 检查）
bash scripts/integrate.sh --size 4
# 期望输出：image ready: easyefi-integrated.img (4GiB) / VERIFY PASS / AA64 PASS / x64 PASS

# 4) QEMU 截图（可选）
python3 scripts/qemu-screenshot.py --arch aa64 --image easyefi-integrated.img \
  --out /tmp/shot.png --marker "EasyEFI Work Toolkit" --keys scripts/shot-fm-keys.txt --post-delay 6
```

注意：
- `scripts/build-module.sh` 必须用 `bash` 前缀执行（直接 `./` 可能 Permission denied）。
- `integrate.sh` 需要 Docker 在跑；若 `easyefi-build` 镜像丢了：`docker build -t easyefi-build docker/`（然后确认 edk2 缓存 `~/.cache/easyefi/edk2` 存在）。
- 集成测试的 expect 匹配“原始 serial”，所以 TuiFlush 输出必须保持连续文案（当前实现已处理：行内 `[First..Last]` 整段输出）。

---

## 8. 证据 / 产物路径

| 内容 | 路径 |
|---|---|
| 新镜像（4 GiB） | 本包 `easyefi-integrated.img`，SHA-256 `2aed1d10f69d3e5341709e6f8ff287e45c3f8c7939f3b0c01c293d5f9b416b31` |
| 新 FM 实机截图（QEMU，800x600） | 本包 `evidence/fm-aa64.png`（“EasyEFI FileManager [TOOLKIT] P3” + 文件列表） |
| 集成测试 serial（x64，21:32） | 本包 `evidence/easyefi-integrated.serial.log` |
| 其他历史 serial | 本包 `evidence/serial-logs/` |
| 上次成功写盘日志（旧镜像，20:07 FLASH_RESULT=OK） | 本包 `evidence/flash-usb-old-image.log` |
| TCC 排查日志（失败尝试） | 本包 `evidence/flash-usb-failed-2003.log` |
| 旧截图（S18） | `repo/docs/screenshots/`（launcher-x64/aa64、degraded、filemanager、editor） |
| S19 完整 diff | 本包 `S19-uncommitted.patch`；`git-status.txt` |

---

## 9. 交接后 TODO（按优先级，S19 口径；S22 的待拍板见 §0.95 第 3 步）

1. **重刷 U 盘**（§5 命令，需要用户在 Terminal 输一次密码），确认 `FLASH_RESULT=OK`；然后请用户在 ARM PC + 4K 屏上复验：字体大小、按键是否流畅、FileManager/Editor 是否正常。
2. 若仍进 Shell 不自动进菜单 → 按 §6.1 排查 startup.nsh（先问用户是否按了 ESC）。
3. QEMU 补测 Editor 菜单项（11）与 FM 内 F4。
4. 更新 `docs/final-evaluation.md`（S19：可读优先模式、差分重绘、EFI/Apps 布局）。
5. 可选优化：Shell auto-run 倒计时 3 s 可配置；把 launcher 入口直接做成 Boot 应用以绕开 startup.nsh；补 Windows 对齐。
6. 如还要实机测：当前 U 盘写入的是旧镜像（1c64c4ab），先完成第 1 步。

---

## 10. 时间线（2026-11-27）

- 19:36 U 盘插入 → 19:42 首次写盘失败（脚本用 `-b` 检查字符设备）；TCC 权限墙排查；20:04 走 Terminal+sudo 写盘成功（dd 140 s，FLASH_RESULT=OK）。
- 21:08 用户实机反馈“只有 EFI Shell”→ 解释镜像内容；用户手动进菜单。
- 21:14 用户报 4K 320x75 字体极小 + 按键慢 → 定位 TuiInit 选最大面积、TuiClear 每帧全屏置脏。
- 21:20–21:31 实现修复 + 宿主 12/18/11/12 单测全绿 + 双架构重建。
- 21:24 用户报 FM `Exec Failed 0x…0E` → 定位 EFI/Apps 布局不一致。
- 21:31 重新集成（AA64 PASS / x64 PASS）；QEMU 按键进 FileManager 截图验证。
- 21:32 新镜像 SHA 2aed1d10…；21:45 交接打包；21:40 代码提交 `d070173`。

# EasyEFI 构建配方（S00 实证版，所有流适用）

## 环境模型（macOS 适配）

- **构建/打包**：Docker 容器 `easyefi-build`（Ubuntu 22.04 arm64 + 双交叉工具链 + edk2 BaseTools 预编译）。
  设计与任务书中的 WSL2/Linux 命令在容器内原样可用（losetup/sgdisk/mkfs.ntfs 需 `--privileged`）。
- **QEMU 测试**：macOS 原生（aa64 用 HVF 加速；x64 为 TCG 模拟，启动较慢属预期）。
- **宿主单测**：macOS 原生 clang + ASan/UBSan，不依赖容器。
- edk2 共享只读：**`~/.cache/easyefi/edk2`**（锁定 SHA 见 docs/pins/S00-edk2.md）。
  **必须在仓库树外**：edk2 若在 WORKSPACE 内会被重复发现，触发 edk2 的包路径 case-mismatch
  检查（S00 实证踩坑）。worktree 经 PACKAGES_PATH=/edk2（容器挂载）引用，不做 submodule。
  镜像重建时上下文需含 edk2/：`docker build -f docker/Dockerfile ~/.cache/easyefi`。

## 每流 worktree 配方

```bash
# 主仓库先有 S00 基建提交（worktree 只带已提交内容）
git -C /Users/bob/EasyEFI worktree add /Users/bob/EasyEFI/.worktrees/Sxx -b stream/Sxx-name
cd /Users/bob/EasyEFI/.worktrees/Sxx
# 构建（容器内 WORKSPACE=本 worktree，Conf/Build 独立；edk2 默认 ~/.cache/easyefi/edk2）：
bash scripts/build-module.sh EasyEfiPkg/Library/XxxLib/XxxLib.inf X64
bash scripts/build-module.sh EasyEfiPkg/Library/XxxLib/XxxLib.inf AARCH64
# 宿主测试（模块目录内）：
make -f host.mk test
# 最小镜像冒烟：
bash scripts/mktestimage.sh --arch X64 --variant fat --out test.img \
  --shell <Shell.efi路径> --app Xxx=<被测.efi路径>
bash scripts/qemu-run.sh --arch x64 --image test.img --expect expect.txt --timeout 180
```

注意：
- edk2 在 `~/.cache/easyefi/edk2`（仓库树外）；`EDK2_DIR` 可覆盖。
- 容器挂载：worktree → /work，共享 edk2 → /edk2:ro。每流独立 Conf/Build，互不干扰。
- **CONF_PATH 必须显式设为 /work/Conf 且预先 mkdir**（build-module.sh 已内置）：edksetup.sh 默认把
  Conf 放进 edk2 树（$EDK_TOOLS_PATH/../Conf），只读挂载下会静默失败（S00 实证踩坑）。
- **工具链标签 = GCC（不是 GCC5）**：edk2-stable202608 已移除 GCC5（tools_def 3.06）。
  前缀环境变量：X64=`GCC_BIN`，AA64=`GCC_AARCH64_PREFIX`（镜像已设）。上游文档里的
  `-t GCC5`/`GCC5_*_PREFIX` 一律按此替换（含 ntfs-3g 构建）。
- **BaseTools 必须在共享 edk2 内编译**（运行时 :ro 挂载会遮蔽镜像内预编译版本）：
  一次性 `docker run --rm -v ~/.cache/easyefi/edk2:/edk2 easyefi-build make -C /edk2/BaseTools`。
  缺 GenFw 等工具时报 "Unable to find the real 'GenFw'"（S00 实证踩坑）。
- **edk2 子模块按需填充**（浅克隆不含）：brotli×2 + mipisyst，锁定 commit 见 docs/pins/S00-edk2.md；
  MdePkg.dec 无条件引用 mipisyst 头文件路径，缺则 error 000E。
- 并发 QEMU ≤4（各 2GB）；宿主测试不限。
- 设计文档/任务书在主仓库 `docs/`（未入库），worktree 内用绝对路径引用。

## 编码纪律（宿主/UEFI 双环境）

1. **CHAR16 字面量一律 `U16("...")`**（EfiCompat.h 宏）：UEFI 展开 `L"..."`，宿主运行时转换。
   裸 `L""` 在宿主是 32 位 wchar_t，必炸（S00 自检实证）。纯 UEFI glue 可用裸 L""。
2. **CHAR16 字符串操作用 EfiStrLen/EfiStrCmp/EfiStrnCmp/EfiStrChr**，禁止 wcs*（宿主 wchar_t 4 字节）。
3. 纯逻辑库只 include Contract/*.h；内存走 MemAlloc/MemRealloc/MemFree；禁止 gBS/gST/MdePkg 协议头。
4. 应用 core 只依赖 Ops 表；glue 装配后端。core 宿主测试用 tests/host/mocks（MockTui/MockExec/MockFs）。
5. 阈值走 PCD（EasyEfiPkg.dec：PcdEditorMaxFileSize/PcdPreviewMaxBytes/PcdUndoDepth/PcdSkipTimeoutDefault）。

## 契约与 stub

- 契约头：`EasyEfiPkg/Include/Contract/`（S00 冻结，leader 独占；变更走任务书 §4 流程）。
- 各模块目录含 S00 stub（`<Name>Stub.c` + .inf + module.dsc.inc）；流负责人以真实实现替换 Sources，
  保持 .inf BASE_NAME/LIBRARY_CLASS 不变。
- 应用 stub 打印 `[STUB] <Name> <arch>` 并置 EASYEFI_RAN=yes —— S15 启动链冒烟直接用 stub Launcher，
  无需单独 TestLauncherStub（任务书 S00 交付物第 2 条的简化，已实证等价）。

## 冒烟断言约定

- 被测应用经 `Print()`/`DEBUG()` 输出标记到 ConOut；OVMF/ArmVirtQemu 的 ConOut 含 serial，
  `qemu-run.sh` 以 `-serial file:` 捕获，`--expect` 文件每行一个 grep -E 模式，全部命中=PASS。
- 按键注入：`--keys` 文件（`<延迟秒> <qcode键名>...`），经 QMP send-key。
- 若个别固件 ConOut 不含 serial（实机阶段），改用 `-debugcon` 或截图人工核验（集成矩阵注明）。

## S00 出口标准（验收记录）

- [x] 宿主框架自检 4/4 通过（ASan/UBSan 干净）
- [x] easyefi-build 镜像构建成功（BaseTools 含 brotli；共享 edk2 内 BaseTools 已编译）
- [x] 双 worktree 并行构建两个不同模块成功（wt-A Utf8Lib.lib / wt-B TuiScreenLib.lib，独立 Conf/Build）
- [x] Shell X64/AA64 构建成功（ShellPkg，GCC）
- [x] stub Launcher X64/AA64 构建成功
- [x] 最小 fat 镜像 QEMU 双架构引导 → `[STUB] Launcher <arch>` 标记命中（2026-11-22 双 PASS）

**S00 验收通过，Wave 1 派发就绪。**

## 追加踩坑记录（S00 实证）

- 库模块要用 `-m` 构建，须同时列入 DSC `[Components]`（MdePkg.dsc 模式）；
  `-p <lib.inf>` 独立构建在 stable202608 的 build.py 会崩溃（error C0DE）。碎片已含双段。
- `EFI_STATUS`/`EFI_UNSUPPORTED` 定义在 `<Uefi.h>`（UefiBaseTypes.h），不在 `<Base.h>`；
  EfiCompat.h UEFI 分支已改 include Uefi.h。

## S22 图形栈构建接线（2026-12-03）

本节只写**本机读文件即可核实**的事实；凡需上机才能定论的，一律列进最后的"待裁决"，
不写成结论。原因：本轮多条并行流各自给了互相矛盾的"服务器实测"口径，其中至少两条
经回读仓库证伪（详见下）。

### 命令入口（Fedora 原生，无 Docker）

```bash
# 0) LVGL 镜像：third_party/lvgl/src 被嵌套 .gitignore 排除，构建机上必须先取
bash third_party/lvgl/fetch.sh            # 服务器无外网 → --from-file <tar>，见 docs/pins/S22-lvgl.md

# 1) 自下而上单模块；工具链按架构取默认（AARCH64=GCC 原生、X64=CLANGDWARF），第三参数可省
bash scripts/build-one.sh EasyEfiPkg/Library/LvglLib/LvglLib.inf            AARCH64
bash scripts/build-one.sh EasyEfiPkg/Library/LvglPortLib/LvglPortLib.inf    AARCH64
bash scripts/build-one.sh EasyEfiPkg/Library/LvglInputLib/LvglInputLib.inf  AARCH64
bash scripts/build-one.sh EasyEfiPkg/Library/LvglFontCjkLib/LvglFontCjkLib.inf AARCH64  # 无烘焙产物也要过
bash scripts/build-one.sh EasyEfiPkg/Application/GuiDemo/GuiDemo.inf        X64
bash scripts/build-one.sh EasyEfiPkg/Application/GuiMini/GuiMini.inf        AARCH64
# 必须带 scripts/ 前缀：**仓库根没有 build-one.sh**（实测 ls 无此文件），裸写 `bash build-one.sh`
# 要么报 No such file，要么在构建机上命中 $HOME/EasyEFI/build-one.sh —— 那是另一份更短的老脚本
# （无 DSC [Components] 预检），正是下面"已核事实"警告过的混淆源。

# 2) 纯逻辑层宿主单测（最便宜的一层，别跳过；旧 run-tests 二进制要先 rm）
cd EasyEfiPkg/Library/GuiCoreLib && rm -f tests/run-tests* && make -f host.mk test

# 3) GUI 冒烟：判据打在合并证据转录上，不是串口（docs/gui-verification.md §1）
sudo bash scripts/qemu-gui-smoke.sh --arch aa64                    # 默认 --expect tests/expect/gui-aa64.txt
sudo bash scripts/qemu-gui-smoke.sh --arch x64 --timeout 420       # X64 走 TCG，光引导约 2 分钟
```

### 已核事实（读仓内文件得出）

- `scripts/build-one.sh`（仓库版，`bash -n` 通过；**2026-12-03 起已在构建机上真跑过**——
  此前只在 `/tmp/fakeedk2/edksetup.sh` 这棵假树上干跑过参数归一化与预检分支，证据是
  `Conf/.edksetup.log` 里那行 `fake edksetup --reconfig`）：架构名归一化
  （AA64/ARM64→AARCH64、X86_64/AMD64→X64）、工具链按架构取默认、`EASYEFI_WS`/`EDK2_DIR`
  可覆盖、`edksetup.sh --reconfig` 失败不再被静默吞掉、第 5 个参数起原样追加给 `build`。
  它**没有** `--record`，也不会写 `tests/expect/`。构建机上的 `~/EasyEFI/build-one.sh`
  是另一份更短的老脚本，两者别再混为一谈（有流把后者的行为记成了前者）。
  **真跑暴露的第一个问题**：GenFw 预检只认 `BaseTools/Bin/Linux*/GenFw`，而 stable202608
  把可执行文件放在 `BaseTools/Source/C/bin/`（实测 `GenFw` 在，构建机 2026-11-30 编的）
  并经 `BinWrappers/PosixLike/` 上 PATH ⇒ 一棵**已经编好**的树被判成"BaseTools 未编译"，
  任何模块在第一条命令前就 die。这正是"仓库版从未真跑"的直接原因。已改成三处并查
  （`Bin/Linux*/` → `Source/C/bin/` → `BinWrappers/PosixLike/`），修完 AARCH64/X64
  两条链才第一次真正走到编译器。
- 平台 DSC 的聚合方式是 `!include <模块>/module.dsc.inc`（HEAD 已有 16 条）；S22 的 6 条
  `!include` 目前只在本地工作树、**未提交**。`LvglLib`/`GuiCoreLib`/`GuiDemo`/`GuiMini`
  四个碎片含 `[Components]`（GuiMini 已入库、只是顶层 DSC 没 !include 它，实测补一行就能编），
  `LvglPortLib`/`LvglInputLib`/`LvglFontCjkLib` 只含 `[LibraryClasses]`
  ——**后三者因此根本无法用 `-m` 单编**（预检直接 die，实测），要验证它们只能走上层的
  `GuiDemo`/`GuiMini`，让 edk2 把库当依赖拉进来；这反而是更强的证据，因为它一路走到链接。
- `EasyEfiPkg.dec` 没有 `[LibraryClasses]` 段（库类靠 INF 自列 + 碎片映射）；任何链 `LvglLib`
  的模块必须同时链 `LvglPortLib`（`lv_mem_*_core`），`CompilerIntrinsicsLib` 的具名映射在
  `EasyEfiPkg/Library/LvglLib/module.dsc.inc:14`。
- 字体层"没有烘焙产物也必须编译过"是硬要求：`CjkFont.c:133-140` 用 `__has_include` 探测
  `LvglFontCjkBaked.h` / `generated/LvglFontCjkBaked.h`，探测不到就让 ① 层退化成空表哨兵；
  烘焙脚本 `tools/font/gen-cjk-font.sh:5-7` 产出的正是这三个名字（`.c` / `baked-fonts.inc` /
  聚合头），另有 `--check-only` 与 `tools/font/check.sh` 做四处一致性校验。

### 词法类编译阻塞（`-Wall -Werror` 下必炸，2026-12-03 已整机清干净）

构建机 `Conf/tools_def.txt:590`（GCC）与 `:1157`（CLANGDWARF 继承）都带 `-Wall -Werror`，
所以下面三类不是风格问题，是硬错误。服务器实证样本：
`lv_conf.h:21:72: error: missing terminating " character [-Werror]`、
`GuiMini.c:724:28: error: '/*' within block comment [-Werror,-Wcomment]`。

1. **块注释里不能出现 `*/`，即使在引号内**：C 的词法分析在第一个 `*/` 处结束注释，
   注释后半段会变成代码。典型形态是注释里写 `lv_indev_t*/lv_group_t*` 或 `"*/"`。
2. **块注释里不能出现嵌套 `/*`**：`-Wcomment` + `-Werror` = 编译失败。典型形态是
   注释里提到文件名通配 `tests/expect/*.txt` 或 `widgets/*.c`。
3. **`#warning` 在 `-Werror` 下是错误**，不能用来实现"缺件也能编译"的软告警。

自查（只读，本机/服务器都可；按字符状态推进，比 grep 可靠，且把 `.S` 一起扫——
`.S` 经 PP 预处理，同样吃这套规则）：

```bash
bash tools/check-comments.sh                      # 默认扫 EasyEfiPkg + boot（118 个文件），有发现即 exit 1
bash tools/check-comments.sh <文件或目录>…          # 指定范围；目录展开为 .c/.h/.S
```

本机 2026-12-03 实跑：修完 `8a5ab1a` 三处，再修 `AArch64GetSystemCount.S:20`（注释里写了
星号斜杠配对的块注释示例 → 1 处 NESTED + 1 处 UNMATCHED，后果是第 22 行那句
`#include <AsmMacroLib.h>` 从注释文字变成真 include）之后，全树 **0 发现**。
**这脚本查不到的两类要人工看**：注释提前结束后"漏出来"的那行代码（表现为大片注释变成代码），
以及被合并到同一行的声明（`DisplayGop.c:159` 的 `*mGop;…STATIC lv_display_t *mDisp;`
就是这种，`mDisp` 后续被用 13 次）。

### 公开仓库卫生门（tracked 内容里不该出现的字符串）

"记不住哪句是内网地址"和"记不住哪行注释有星号斜杠"是同一类问题，所以同样落成一条命令。
背景见 `docs/architecture.md` D-22：`用户@私有IP` 曾在 6 个 tracked 文件出现 8 处，而 `origin/main`
从未含它 ⇒ 这是**防未来 push 泄漏**的门，不是补已泄漏。

```bash
bash tools/check-secrets.sh                # A 内网痕迹 / B 口令赋值 / C 机密路径 / D 元文件 BOM / E 自检
bash tools/check-secrets.sh --self-test    # 造 fixture 证明检测器没静默失效，通过即 exit 2
bash tools/check-secrets.sh --quiet        # 只打 FAIL/WARN 与它们的 文件:行号
```

退出码：0 全绿 / 1 有 FAIL（**不要 push**）/ 2 只有 WARN 或 `--self-test` 通过 / 3 环境缺 git。
脚本任何分支都**不回显被匹配到的原文**，只打 `文件:行号` 与命中类型——否则"运行安全检查"这件事
本身就成了泄漏渠道（commit message 同理）。

本机 2026-12-03 实跑：`--self-test` **6/6 条检测路径有效**（含"127.0.0.1 不算泄漏"那条反向用例）；
全仓 **7 PASS / 0 WARN / 0 FAIL**（exit 0，70 个 `.inf/.dsc/.dec/.inc/.nsh` 无 BOM）。
另在临时 git 库里做过正对照：塞进私有 IP、私钥块（`-----BEGIN … PRIVATE KEY-----`，此处用省略号
正是为了让本门禁的 `RE_KEY` 匹配不上自己）、`PASSWORD=`、带 BOM 的 `.inf` 各一条，
脚本如实翻红 `2 FAIL / 1 WARN`（exit 1），且它自己的输出里 grep 不到那几句原文。

**它查不到的**：跨行拼接的字符串、编码/压缩后的地址、非 `PASS(WORD)|SECRET|TOKEN =` 形态的口令、
以及"已经 push 出去的历史"（只看当前 tracked 集合）；用户名 `bob` 作为脚本默认 workdir 有功能耦合，
也不在检测范围（见 D-22）。

### 文档行号引用门（docs 里的 文件:行号 还指着东西吗）

"记不住哪句是内网地址"和"记不住哪条行号还有效"是同一类问题，所以同样落成一条命令。
背景见 `docs/architecture.md` D-24：本仓库文档大量用行号当地图，而 2026-12-03 一天内实撞两次——
GuiMini README 的 DSC 行号量的是工作区、HEAD 里根本没有那些行；给契约头的三处声明**旁边**补注释
会让 188 行以后整体下移，一次打废 docs 里 83 行 `GuiView.h` 引用（因此补遗改成文末追加）。

```bash
bash tools/check-citations.sh              # 扫 docs/*.md 的全部 文件:行号 引用
bash tools/check-citations.sh --all-md     # 再扫仓库自己写的 markdown（模块 README / HANDOFF.md；排除 third_party、Build/）
bash tools/check-citations.sh <路径>…      # 只扫指定文件或目录（覆盖默认的 docs）
bash tools/check-citations.sh --quiet      # 只打 FAIL/WARN
bash tools/check-citations.sh --strict     # 把 WARN 当 FAIL（新文档要求零 WARN 时用）
bash tools/check-citations.sh --self-test  # 造 fixture 证明分类器没静默失效，通过即 exit 2
```

退出码与 `tools/check-secrets.sh` 同口径：0 全绿 / 1 有 FAIL / 2 只有 WARN 或 `--self-test` 通过 / 3 环境缺 git。
**判级对单行引用与范围引用刻意不同**：FAIL = 行号或范围末尾超出文件长度、或范围整段是空白；
WARN = **单行**引用落在空行上（多半 off-by-one，脚本会在 ±3 行里给出第一个非空行的位置）；
范围引用只要区间里有一行有内容就算 OK（作者常从段落上一行的空行起笔写区间，那不是错）；
SKIP = 被引文件本机不存在（`third_party` 未 fetch、`AGENTS.md` 不入库、edk2 上游 .c）——**按设计不是错误**，
那些引用只在有该文件的机器上才核得了。同名文件有多个候选时取**最好**的那个结果（OK > WARN > FAIL），
解析顺序是"整段路径后缀 → basename（短路径优先）"。和 secrets 门一样，它**不回显被引文件的源码内容**（D-22 约束）。

本机 2026-12-03 实跑：`--self-test` **7/7 条分类路径有效**（含"范围里有一行正文就不能判错"那条反向用例）；
首扫 425 条唯一引用 / 482 处提及，报 **2 FAIL + 5 WARN**，逐条读到真身后改成：`DisplayGop.c`（73→121，
门面头 `#include <Library/LvglLib.h>` 的真位置）、`GuiDemoCore.c`（1046→1043，`HelpOpen`）、
`GuiView.c`（1256→1271，`GuiViewRowNumber`）、`GuiView.h`（326→328，`GUI_TYPEAHEAD_MAX_CHARS`）、
`GuiLvgl.c`（435→438，`OnPanelPressed` 的指针过滤）、`boot/startup.nsh`（6-14→2-13，该文件只有 13 行）、
顶层 DSC 改成**不带行号**引用（`[Components]` 是 leader 文件、随并行流增删，写区间必漂）。
改完复跑：**420 PASS / 0 WARN / 0 FAIL / 5 个文件 SKIP**（exit 0），`--strict --quiet` 亦 exit 0。

**它查不到的四类**（写文档时要自己兜）：① 裸 `:818` 这种"继承上一句文件名"的引用——正则只认
`文件:行号`；② 行号指到了有内容的行、但**说的不是那件事**（只判越界与空行，不判语义）——这条不是
假想：同步 PCD 说法时实测两份文档把 `GUI_TYPEAHEAD_TIMEOUT_MS` 指到 `GuiView.h` 的 303 与 312 行，
两行都各有内容、都不是那个宏（真身在 329），门一路绿灯，是读码读出来的；②′ 这条同日又被放大成一次
系统性体检——用"整行只有一个反引号标识符 ⇒ 那个标识符应出现在被引行 ±3 内"的口径过一遍 `docs/`：首轮
61 条可判引用里 43 条不合格，逐条读到真身后行内改正，**改完复跑又挑出第二批、第三批**（`GuiView.h:179-209`
→`183-216`、`Sub` 408→434、`Present` 292→311、`GuiViewRowNumber` 351-355→379-381、`GUI_FONT_ASCII_ONLY`
622-627→644-652、`architecture.md` 把 tick 同源口径指到 `gui-verification.md:506`（真身 **516**）等），最终
4 份文档共 55 行（`lvgl-gui-design.md` 43、`gui-verification.md` 7、`architecture.md` 4、`font-cjk-budget.md` 1；
全是**行内替换**，总行数 454/593/430/283 一字未动）。收尾复跑剩下的告警抽读后全是"一行两个引用被脚本
交叉配对"的噪声（例：`lvgl-gui-design.md:303` 的 `Sub`↔`:434` 与 `EFI_ACCESS_DENIED`↔`:476-477` 都是对的，
只是脚本按第一个标识符配第一个行号）⇒ **它是筛子不是门**：能把人引到可疑行，判真伪仍要读真身，而且
**一轮扫不干净**。根因是 `GuiView.h` 在契约演进中往 type-ahead/键位表注释里插过行，于是"枚举成员"这一类
引用整体下移了几个到二十几个不等：+3、+4、+7、+25 在同一段里同时出现，**没有一个固定偏移可套**，只能逐条读。③ 本文档这种"记录某条引用
曾经过期"的写法本身就会被当成引用，所以旧号→新号要写成 `文件名`（旧→新）而不是 `文件名:旧号`；
④ 默认只扫 `docs/`——模块 README 与 `HANDOFF.md` 要显式加 `--all-md`（同日首跑 35 条引用
**33 PASS / 0 FAIL / 2 SKIP**，SKIP 的是 `MdePkg.dec` 与 `Build/…/AutoGen.c`，本机不入库），而
**代码注释里的行号引用任何模式都不扫**（实测 `GuiView.h`/`GuiView.c` 注释里 0 处，所以暂时够用）。
⇒ 它是"引用还指着东西吗"的**下界**，不是"引用说对了事吗"的证明；接线状态同 D-22：无 `.git/hooks`、无 CI，靠人主动跑。

**文档里的数字也要有出处**：`tools/keybar-length.pl` 不是门禁，是配套工具——`docs/guicore-host-test-triage.md`
§5 那句"`GuiViewKeysList` 全上屏要 268 个字符、`Ctrl+Q` 那条被挤掉"就是它算的： perl 照抄
`GuiViewKeyBarBuild` 的四条判据（区过滤 / 成对去重 / 截括号 / `Need` 递推）重新解析 `GuiView.c`，
表一改数就跟着改，`perl tools/keybar-length.pl` 可复算。它的失效方式写在脚本头注释里（表换写法会
`die` 而不是给一个悄悄算错的数）。之所以要有这么个东西：本机没有 cc/make，而 ① 号红的修法（容量抬到
多少）在没有编译器时只能靠静态模拟给量级，靠拍脑袋写进文档就又是一条查不出来的假引用。

### 待裁决（必须上机，且**串行**跑——edk2 build 不可并发）

1. ~~**`-m` 到底要不要模块在 DSC `[Components]` 里。**~~ **已裁决（2026-12-03 服务器实证）：
   要。** 未列入平台 DSC 的模块走 `-m` 直接报
   `error F002: Module for [X64] is not a component of active platform`（GuiMini 不在 DSC 时
   实测；该轮为拿到后面的真实编译错误，用的是服务器上一次性副本
   `EasyEfiPkg.u8probe.dsc`，跑完即删，仓库 DSC 未动）。因此：S00 第 84 行那条记录正确、
   `scripts/build-one.sh` 预检 1 保留、两条"DSC 没 include 也能编"的流报作废。
   **但 6 行 `!include` 仍不提交**：一旦提交，完整平台构建就会去编 `LvglLib` 的 311 个上游
   .c，而 AARCH64 在 `LV_USE_TINY_TTF=1` 下从没编过（见下条），等于把一个已知会红的模块
   接进 `integrate.sh` 的路径。顺序应为：先定 tiny_ttf 取舍 → 双架构把 6 个模块真编过 →
   再单独一个 commit 接 DSC。复验命令（保留备查）：
   ```bash
   grep -n "LvglPortLib.inf" EasyEfiPkg/EasyEfiPkg.dsc EasyEfiPkg/Library/LvglPortLib/module.dsc.inc
   bash scripts/build-one.sh EasyEfiPkg/Library/LvglPortLib/LvglPortLib.inf AARCH64; echo rc=$?
   ```
1b. **`LV_USE_TINY_TTF` 的 AARCH64 阻塞：根因是 GCC 工具链，不是 AARCH64。**（2026-12-03
   构建机实证，取代本文旧记录）四条事实：
   - 那个 flag 来自 `tools_def.template:594` 的
     `DEFINE GCC_AARCH64_CC_XIPCOMMON = -mstrict-align -mgeneral-regs-only`，**只加给
     `MODULE_TYPE = BASE`**。`LvglLib` 是 BASE ⇒ 中招；`LvglPortLib`/`LvglInputLib`/
     `LvglFontCjkLib` 是 UEFI_DRIVER ⇒ 不吃（实测 `LvglMath.c` 的编译行里没有该 flag，
     而它是全仓第一个在 UEFI 目标用 double 的文件——所以"double 在 AARCH64 编不过"
     这个说法对移植层是**错的**，只对 LVGL 库成立）。
   - 报的站点是 `stb_truetype_htcw.h` 的 **2193 / 2959 / 3013 / 3033 / 4095 / 4115 六处**，
     不是旧记录写的单一 `:2959`；`float` 也触发，不只是 `double`。
   - **`CLANGDWARF` 在 AARCH64 下根本不加这个 flag**（`tools_def.template:1299`：
     `*_CLANGDWARF_AARCH64_CC_XIPFLAGS = -mstrict-align`）⇒ AARCH64 换 clang 即可保留
     tiny_ttf。反方向的路是死的：gcc 16.2.1 **不认** `-mno-general-regs-only`
     （实测 `unrecognized command-line option`），所以没法靠追加反向开关摘掉它。
   - 旧记录说 U7 拿到的"GuiDemo 双架构通过"来自 `LV_USE_TINY_TTF=0` + 私改
     `lv_tiny_ttf.c` 三行，**这两处没回传本机树**——本次核对：构建机上那棵
     非 git 的 `~/EasyEFI` 里 `lv_conf.h` 至今是 `LV_USE_TINY_TTF 0`。

   **另有一个与架构无关、旧记录完全没提的硬阻塞**：`lv_tiny_ttf.c` 用了裸 `memcpy`
   （`:186`）和裸 `floor`（`:244/:280/:469/:473`）却没有 `#include <string.h>/<math.h>`，
   而 EDK2 的 include 路径里没有 `math.h`（只有 `RedfishPkg/PrivateInclude/Crt/math.h`，
   不在路径上）。三个组合实测都因此炸：X64/CLANGDWARF 5 条、AARCH64/GCC 混在 73 条里、
   AARCH64/CLANGDWARF 5 条。**不能靠 `-Wno-error` 压**——隐式声明会按返回 `int` 编译，
   `memcpy`/`floor` 直接错语义；`lv_conf.h` 现有的 `STBTT_*` 覆盖只盖到 stb，
   没盖到 LVGL 自己这层。**可用解**（实测有效、且不动 third_party 镜像）：在
   `EasyEfiPkg/Include/LvglTinyTtfCompat.h` 放 `#include <string.h>` +
   `#define floor/ceil → __builtin_*`，由 `LvglLib.inf` 的 `[BuildOptions]` 用
   `-include LvglTinyTtfCompat.h` 全局前置（走 `EasyEfiPkg/Include` 这条已在路径上的
   目录；写成 workspace 相对路径不行——编译器从 Build 目录起跑，实测
   `'EasyEfiPkg/.../TinyTtfCompat.h' file not found`）。按本文件既有纪律，这个改动要落进
   **`scripts/gen-lvgl-sources.py`**（INF 是生成物，别手改 `LvglLib.inf`）。

   **三条实测全绿的路径**（都到了"链接出 .efi、nm 无未定义符号"这一步）：

   | 路径 | 配置 | GuiDemo.efi | 代价 |
   |---|---|---|---|
   | X64 | CLANGDWARF + `LV_USE_TINY_TTF=1` + compat | 552,960 B | 需要 compat 头 |
   | AARCH64 | **GCC**（原生）+ `LV_USE_TINY_TTF=0` | 540,672 B（clang 同档） | ARM 侧失去运行时 TTF，中文只剩 ① 烘焙 / ④ simsun |
   | AARCH64 | **CLANGDWARF** + `LV_USE_TINY_TTF=1` + compat | 链接通过 | 违反"ARM64 = 原生 gcc"的既有约定，且要确认整套 TUI 应用也换 clang 的后果 |

   取舍仍是产品决定（拍板 3），但决定空间比旧记录宽：**"AARCH64 要矢量中文"和
   "AARCH64 用原生 gcc"二者只能择一**，不是"AARCH64 一定没有矢量中文"。

2. **构建日志里 `FVFREE` 的读法。** 它是 FV 的**剩余**字节数，不是需求字节数；有流把它当成
   "GuiDemo 需要 3.8 MB 所以放不下 3 MiB 区"，据此断言 GUI 进镜像会溢出。要判断 GuiDemo 装不装得下，
   要看 `.efi` 实际大小与 `FVFREE` 的变化量，别只读一个数：
   ```bash
   grep -nE "FVFREE|Space Size|GuiDemo.efi" .build-GuiDemo-aa64.log | tail -20
   ```
3. **GuiDemo/GuiMini 进不进镜像**：按裁定本轮 `scripts/integrate.sh` 与 `boot/startup.nsh`
   不改，所以两者都不会出现在镜像里；`tests/expect/gui-{aa64,x64}.txt` 里的
   `LOG-ASSERT name=pointer_hit`、`GUI-ASSERT id=g1-hover-dirty` 因此是注释状态，放开必红。


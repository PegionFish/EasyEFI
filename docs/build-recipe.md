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

- `scripts/build-one.sh`（仓库版，`bash -n` 通过；**真实 edk2 构建从未跑过**——2026-12-03 01:08
  只在 `/tmp/fakeedk2/edksetup.sh` 这棵假树上干跑过参数归一化与预检分支，证据是
  `Conf/.edksetup.log` 里那行 `fake edksetup --reconfig`）：架构名归一化
  （AA64/ARM64→AARCH64、X86_64/AMD64→X64）、工具链按架构取默认、`EASYEFI_WS`/`EDK2_DIR`
  可覆盖、`edksetup.sh --reconfig` 失败不再被静默吞掉、第 5 个参数起原样追加给 `build`。
  它**没有** `--record`，也不会写 `tests/expect/`。构建机上的 `~/EasyEFI/build-one.sh`
  是另一份更短的老脚本，两者别再混为一谈（有流把后者的行为记成了前者）。
- 平台 DSC 的聚合方式是 `!include <模块>/module.dsc.inc`（HEAD 已有 16 条）；S22 的 6 条
  `!include` 目前只在本地工作树、**未提交**。`LvglLib`/`GuiCoreLib`/`GuiDemo` 三个碎片含
  `[Components]`，`LvglPortLib`/`LvglInputLib`/`LvglFontCjkLib` 只含 `[LibraryClasses]`。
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
1b. **`LV_USE_TINY_TTF` 在 AARCH64 下必挂（未拍板，属产品行为）。** 实证：
   `stb_truetype_htcw.h:2959:17: error: '-mgeneral-regs-only' is incompatible with the use
   of floating-point types`——`LvglLib` 是 BASE 模块，AARCH64/GCC 对它加 `CC_XIPFLAGS`，
   任何 double 都编不过；服务器两条"GuiDemo 双架构通过"的记录，是 U7 把
   `lv_conf.h` 的 `LV_USE_TINY_TTF` 改成 0（并私改 `lv_tiny_ttf.c` 三行）之后拿到的，
   **这两处改动没有回传本机树**。取舍影响的是"运行时读 TTF 出中文"的能力
   （`CjkFont.c` 的 ②/③ 层），关掉只剩 ① 烘焙位图 + ④ LVGL 自带 simsun，
   所以不自行拍板；`build-one.sh` 的 BASE/AARCH64 提醒就是为这条留的。

2. **构建日志里 `FVFREE` 的读法。** 它是 FV 的**剩余**字节数，不是需求字节数；有流把它当成
   "GuiDemo 需要 3.8 MB 所以放不下 3 MiB 区"，据此断言 GUI 进镜像会溢出。要判断 GuiDemo 装不装得下，
   要看 `.efi` 实际大小与 `FVFREE` 的变化量，别只读一个数：
   ```bash
   grep -nE "FVFREE|Space Size|GuiDemo.efi" .build-GuiDemo-aa64.log | tail -20
   ```
3. **GuiDemo/GuiMini 进不进镜像**：按裁定本轮 `scripts/integrate.sh` 与 `boot/startup.nsh`
   不改，所以两者都不会出现在镜像里；`tests/expect/gui-{aa64,x64}.txt` 里的
   `LOG-ASSERT name=pointer_hit`、`GUI-ASSERT id=g1-hover-dirty` 因此是注释状态，放开必红。


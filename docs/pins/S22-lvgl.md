# S22 依赖锁定记录（LVGL 图形底座）

## 锁定值（权威）

| 项 | 值 | 取证方式 |
|---|---|---|
| 仓库 | `https://github.com/lvgl/lvgl` | — |
| tag | `v9.2.2`（annotated） | `api.github.com/repos/lvgl/lvgl/git/ref/tags/v9.2.2` |
| tag 对象 | `c98ab243621a2a948674da5339c15da88832f928` | 同上（type=tag） |
| commit | `7f07a129e8d77f4984fff8e623fd5be18ff42e74` | `git/tags/<tag_object>` 解引用后的 `object.sha`（**不取 ref 里的 tag 对象 SHA**） |
| tarball | `https://codeload.github.com/lvgl/lvgl/tar.gz/refs/tags/v9.2.2` | 71,181,752 字节 |
| tarball SHA256 | `8a5e30223fd5b08cdeccb060f45b37a29868d6b1fdfc5bdbdf0dd89aaefb5a0e` | 本机 `CertUtil -hashfile` 与 `fetch.sh` 的 `sha256sum -c` 双向一致 |
| `src/**/*.c` | 311 | `fetch.sh` 解包后计数 == `gen-lvgl-sources.py` 收集数 == `LvglLib.inf [Sources]` 行数 |
| 许可 | MIT，`LICENCE.txt` 随包保留 | 镜像根 |
| 落盘时间 | 2026-12-02T14:58:22Z（`src/.pin`） | 本机已实际解包核对（非"仅记录"） |

下载通道：Windows 侧经本机 socks5 代理 `127.0.0.1:10808`（GitHub 直连受阻，见 AGENTS.md）；离线副本 `.qwen/tmp/lvgl-922.tar.gz` + `.qwen/tmp/lvgl-922.sha256.txt` 仍在，服务器无外网时用 `fetch.sh --from-file` 安装。

镜像位置：`third_party/lvgl/`，**只有 `fetch.sh` / `README.md` / `.gitignore` 入库**，`src/` 与镜像根的 `lvgl.h / lv_version.h / lv_conf_template.h / LICENCE.txt` 全部 gitignored（`.gitignore` 已写）。镜像根的这几个文件必须与 `src/` 同级：上游 `src/**` 里的 `#include "../../lvgl.h"` 依赖这个布局。

上游源码 **PRISTINE（零补丁）**。所有适配只发生在：`lv_conf.h` 配置、`Include/Library/LvglLib.h` 包装头、`EasyEfiPkg/Library/LvglPortLib|LvglInputLib|LvglFontCjkLib` 钩子。若将来必须打补丁，在本文件下方"补丁清单"节登记（当前：**空**）。

## 为什么锁 9.2.2 而不是 9.6.0

版本选择、四点依据与重新 pin 的命令级步骤见 `third_party/lvgl/README.md`（同一结论，不重复维护）。一句话：v9.6.0 把公共头重构到 `include/lvgl/`，本移植层依赖的 `src/**` 相对 include 语义与 `lv_conf_internal.h` 查找逻辑全部失效，升级=重写。

## 构建接线（本轮定稿的两处非显然决定）

### 1. `lv_conf.h` 的发现方式：`LV_CONF_PATH`，不是 `LV_CONF_INCLUDE_SIMPLE`

`third_party/lvgl/src/lv_conf_internal.h`（已读原文）的配置查找顺序是：

```c
#if defined(LV_CONF_PATH)
    #include __LV_TO_STR(LV_CONF_PATH)
#elif defined(LV_CONF_INCLUDE_SIMPLE)
    #include "lv_conf.h"
#else
    #include "../../lv_conf.h"
#endif
```

三条分支都是**带引号**的 include。GCC/clang 对引号 include 先按"指令所在文件所在目录"查找，即 `third_party/lvgl/src/`，**然后**才退到 `-I` 列表。因此：

- `LV_CONF_INCLUDE_SIMPLE` 需要 EDK2 把 `EasyEfiPkg/Library/LvglLib`（模块目录）放进 include 路径。该行为依赖 BaseTools 版本（`ModuleAutoGen` 是否把 `MetaFile.Dir` 前置到 IncludePathList），**不能作为构建前提**；
- `../../lv_conf.h` 会把配置指向 `third_party/lvgl/lv_conf.h`——那是 gitignored 的 fetch 产物区，且与"配置是仓库资产"的事实相反；
- 定为 `LV_CONF_PATH`，值**相对 `src/` 书写**：`../../../EasyEfiPkg/Library/LvglLib/lv_conf.h`（src→lvgl→third_party→仓库根，三级）。这样零 `-I` 依赖，且对任何消费模块成立。

落地位置（三处必须一致）：`scripts/gen-lvgl-sources.py` 的 BuildOptions 模板 → 生成物 `LvglLib.inf`（上游 311 个 TU 自己不 include 包装头，只能靠命令行）→ `EasyEfiPkg/Include/Library/LvglLib.h`（消费方，`#ifndef` 守卫）。

### 2. `[Sources]` 用 `../../../third_party/lvgl/src/...` 相对路径

EDK2 INF 不支持目录通配，311 个 .c 由脚本全量列出。若某版本 BaseTools 拒绝模块目录之外的源文件（**未在本机验证**，本机无 BaseTools），回退方案已在脚本顶部常量处备好：把镜像复制/软链到 `EasyEfiPkg/Library/LvglLib/lvgl/` 并将 `SRC_REL_PREFIX` 改为 `"lvgl/src/"`，重跑脚本即可，INF/移植层代码都不用动。

## 元文件编码（纠正一条本轮流传的"规则"）

多个子任务在 INF/`module.dsc.inc` 注释里写了"必须纯 ASCII，因为 BaseTools 用宿主 locale（cp936）读元文件"。**本仓库不成立**：`EasyEfiPkg.dsc`、`LogLib/module.dsc.inc`、`Launcher.inf`、`TuiScreenLib.inf` 等**已入库且构建通过的**元文件本来就含中文注释（实测各文件 1–3 行非 ASCII）。构建在 Fedora（UTF-8）上进行，Windows 侧只编辑不编译。

裁决：新文件**沿用目标目录既有风格**即可（`LvglLib`/`LvglInputLib` 已是英文，保持一致；`LvglPortLib`/`GuiCoreLib` 已有中文，继续中文）。不必为"ASCII 纯净"回改已存在的中文注释——那属于无收益 churn。真正的硬约束只有一条：`.inf/.dsc` 文件不得带 UTF-8 BOM。

## tiny_ttf 的数学后端对拍（本机实测，非估算）

`lv_conf.h` 把 stb_truetype 的 libc/libm 依赖逐个用宏覆盖，其中 4 个没有指令级等价物，由 `EasyEfiPkg/Library/LvglPortLib/LvglMath.c` 实现（`LvglStbPow/Fmod/Cos/Acos`）。stb 的调用点是固定的：

| 钩子 | stb 调用位置（`src/libs/tiny_ttf/stb_truetype_htcw.h`） |
|---|---|
| `STBTT_fmod` | :4888 `y_frac = STBTT_fmod(y, 1.0f)` |
| `STBTT_pow` | :4952/4954 `stbtt__cuberoot` 的 ±立方根 |
| `STBTT_acos` | :4976 `stbtt__solve_cubic` 三实根三角法 |
| `STBTT_cos` | :4977/4978 同上 |

实现方法（每项都选了"无库依赖且收敛有界"的那条）：exp 用 `k·ln2+r` + 10 阶 Taylor + 直接构造 IEEE754 指数域；log 用 `log(m)=2·Σ s^(2n+1)/(2n+1)`，`s=(m-1)/(m+1)`，|s|≤1/3 ⇒ 14 项残差 <1e-14；sin/cos 折到 |r|≤π/4（折到 π/2 边界的话截断误差会退化到 7e-10）；asin 用**牛顿迭代**（幂级数在 |y|→1 收敛过慢），定义域夹在 |y|≤0.87 以保证 `cos θ ≥ 0.5` 不除零；acos 三段式，送进 asin 的参数被限制在 |t|≤0.866。

**对拍结果**（把 C 公式逐行抄成 awk——同为 IEEE754 double——与 awk 内建 `sin/cos/exp/log/sqrt/atan2` 比较，2026-12-02 本机跑）：

| 函数 | 取样 | 最大误差 |
|---|---|---|
| cos / sin | x∈[-6.3, 6.3]，步长 1e-3 | 3.88e-13 / 3.89e-13 |
| acos | x∈[-1, 1]，步长 2e-6 | 5.50e-13 |
| pow | x∈[1e-6, 1e6] 对数均布 2000 点 × y∈{1/3, 0.5, 2, 5, −0.5} | 9.43e-12（相对） |
| fmod | x∈[-1000, 1000]，y=1 | 0（逐点一致） |
| 定点 | `pow(27,1/3)=2.999999999996`（期望 3） | 3.6e-12 |
| 越界 | `acos(±1.0000002)` → `0` / `π`（夹取，不产 NaN） | — |

精度目标是"字形栅格优于 1e-7"（LVGL 子像素精度 1/64px ≈ 1.6e-2），实测余量约六个数量级。注意这是对 **awk 抄本** 的实测，不是对编译后的 C；两者差异只可能来自常量折叠与 FFMA，量级 1e-16。真实 C 的验证归入 M0（服务端）。

浮点在 UEFI 侧可用性：本仓库此前**没有任何 UEFI 目标模块使用 double/float**（`float|double` 只出现在宿主测试里），LvglMath.c 是第一例。依据：本仓库 DSC/INF 未设 `-mgeneral-regs-only`/`-msoft-float`（已 grep），且 MdePkg 的 AARCH64 `CopyMem` 优化实例本就使用 q0/q1 SIMD 寄存器，说明 EDK2 AARCH64 DXE/应用环境不拦 FP。若服务端 X64/AARCH64 任一构建在 FP 上出问题，兜底是把 `lv_conf.h` 的 `LV_USE_TINY_TTF` 置 0（中文退回 LVGL 自带 simsun 位图，`LvglMath.c` 变成死代码但不报错）。

## lv_conf.h 的宏名核对方法（改配置前必跑，只读）

`lv_conf.h` 头注释里那段三行命令即为本轮所用方法：从 `src/lv_conf_internal.h` 与 `lv_conf_template.h` 各抽出 `#define LV_*` 名单，再逐个反查本文件的宏名是否真实存在，输出为空即通过。当前 `lv_conf.h` 全部条目通过（含 `LV_USE_DRAW_SW_ASM`、`LV_DRAW_SW_DRAW_UNIT_CNT`、`LV_USE_PRIVATE_API`、`LV_FONT_FMT_TXT_LARGE`、`LV_TINY_TTF_*`）。

同名核对还确认了两条容易踩的坑，已写进配置注释：
- `LV_FONT_FMT_TXT_LARGE` 必须与字库生成参数成对改动（range/letter_count 打包宽度依赖它）；
- 上游模板存在带 Tab 分隔的 `#define`（如 `LV_USE_PRIVATE_API`），核对脚本必须按空白切分，否则漏判。

## 尚未验证（必须由服务端/真机确认，不在此文里下结论）

1. LVGL 311 个 TU 在 EDK2 `-Wall -Werror` 下的真实告警面（`-Wno-*` 清单是否够、是否过宽）。
2. BaseTools 是否接受 `[Sources]` 的 `../` 相对路径（回退方案见上）。
3. `-D LV_CONF_PATH=...` 在本项目 Makefile 变量拼接下是否被正确引号化（`__LV_TO_STR` 要求值不带引号）。
4. 烘焙 CJK 位图字体的真实体积与首帧渲染耗时（`docs/font-cjk-budget.md` 里的 448 KB / 1008 KB 是 4bpp 全宽**估算**，非实测）。
5. 实机固件上 `AbsolutePointer`/`SimplePointer` 与 `SimpleTextInputEx` 的可用性分布。
6. 服务器 QEMU 版本上 `-vga std` + QMP `screendump` 的组合是否可用（本机无法验证）。

按序执行清单见 `docs/lvgl-gui-design.md` §9（服务器验证清单）与 `docs/gui-verification.md`。

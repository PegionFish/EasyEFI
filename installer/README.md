# EasyEFI 安装器 — 使用说明

一个 **单一 EXE** 的 Windows 工具：插好 U 盘，双击，选中它，敲 `ERASE`，就把 EasyEFI 双架构
（x64 + ARM64）UEFI 启动环境完整刷进 U 盘。不需要装 .NET，不需要另外下载镜像文件，不需要
命令行——固件镜像已经压好嵌在 exe 里面。

> 使用者看本页即可；实现取舍与验证状态见 [`../docs/installer.md`](../docs/installer.md)。

---

## 1. 准备什么

| 项目 | 要求 |
|---|---|
| U 盘 | **USB 总线**的物理盘，容量 **≥ 1 GiB**（镜像本身 384 MiB；剩余空间会被自动扩成资料区，32 GiB 的盘就得到 32 GiB 可用资料区）。 |
| 数据 | U 盘**整盘擦除**。里面的东西先自己拷走——安装器不备份、不撤销。 |
| 权限 | 需要**管理员**（要直接写 `\\.\PhysicalDriveN`），UAC 弹窗请允许。 |
| 电脑 | Windows 10/11 x64。刷写过程中不要拔盘、不要让机器睡眠。 |

## 2. 双击之后，每一步在做什么

界面文案以程序实现为准，流程骨架如下。每步在界面上都有进度与可展开日志，同时写入
`%LOCALAPPDATA%\EasyEFI\installer.log`。

1. **枚举磁盘（只读）** — 列出所有 USB 总线的盘：盘号、型号、容量、现有分区。这一步不改任何
   东西；拔插后点"刷新"重扫即可。
2. **选择目标盘** — 选中后显示它的分区表与盘上卷的盘符，让你确认"就是这块盘"。
3. **手打 `ERASE`** — 必须在输入框里**逐字敲入**大写 `ERASE`，"开始刷写"按钮才会亮。粘贴、
   默认填好、只点"确定"都不算。
4. **卸卷 / 清盘** — 让 Windows 放弃对这块盘的占用（`Clear-Disk` 等价操作，失败回落
   `diskpart clean`），否则裸设备写不进去。
5. **写镜像** — 从 exe 内部把 gzip 压缩的固件**边解压边写盘**，8 MiB 一块，全程不落地、不在
   临时目录留半个镜像。这是最慢的一步，进度按已写字节走。
6. **把备份 GPT 迁到盘尾** — 镜像只有 384 MiB，它的"备份分区表"原本落在 384 MiB 处；装进
   32 GiB 的盘上必须搬到盘的真实末尾，否则固件按备份表找分区会读错位置。
7. **扩资料区** — 把第 3 分区（TOOLKIT，NTFS）的结束位置推到盘尾最后一个可用扇区，再在线扩容
   文件系统，让整块盘容量都可用。
8. **逐分区 SHA-256 校验** — 挂载之前直接读裸盘，把 P1/P2/P3 每个分区的内容哈希与镜像里对应
   分区比对。三个全对才算成功；任何一项不符即判 FAILED 并指名是哪个分区。

成功后：直接重启，开机启动菜单选这块 U 盘即进 EasyEFI（x64 与 ARM64 机器都能引导）。

## 3. 刷完的 U 盘长什么样

| 分区 | 卷标 | 类型 | 容量 | 内容 |
|---|---|---|---|---|
| P1 | `BOOTX64` | EFI System (EF00) / FAT32 | 64 MiB | `EFI/BOOT/BOOTX64.EFI`（UEFI Shell）、`startup.nsh`、`EFI/Drivers/ntfs.efi`、`EFI/Launcher/Launcher.efi`、`EFI/Apps/{FileManager,Editor}.efi` |
| P2 | `BOOTAA64` | EFI System (EF00) / FAT32 | 64 MiB | 同上，ARM64 版 |
| P3 | `TOOLKIT` | Basic Data (0700) / NTFS | **刷盘时扩到盘尾** | `launcher.json`、`scripts/`、`entries/`、`payloads/`、`docs/`、`.easyefi` 卷标记；运行日志在 `.easyefi\logs\` |

两个 EFI 分区各 64 MiB 由镜像模板固定；**资料区不锁容量**——盘多大扩多大。

## 4. 安全机制

- **只列 USB**：非 USB 总线（SATA/NVMe/SD/虚拟盘）默认不出现在列表里。想刷非 USB 必须显式
  放宽策略参数，界面上没有"我就试一下"的旁路。
- **系统盘硬拒绝**：目标盘只要命中 `IsBoot` / `IsSystem` / 页面文件（`HasPageFile`）任一条，
  直接拒绝且**不提供任何"我确定"按钮**。这不是确认框能绕过的。
- **手打 `ERASE`**：见上第 3 步。
- **刷完逐分区哈希**：不是"写完就报成功"，而是从盘上读回来算 SHA-256，确保写下去的正是构建机
  产出的那份镜像。
- **不自动回滚**：失败时**不会**尝试恢复原分区表。原因：GPT 已被覆盖，"猜原布局还原"极可能把
  盘上其他还在用的分区一并写坏，伤害比保留现场更大。正确处置见下一节。
- **不碰别的盘**：全程只对选定盘号做写操作；日志不记录任何凭据。

## 5. 刷到一半失败了怎么办（半刷状态）

典型症状：进度停在中间、报"写盘失败 / 卸卷失败 / 扩容失败"，或 Windows 弹出"使用前需要格式化"。
此时盘上是不完整的 GPT + 部分写入的内容，可能能引导也可能不能。按顺序处理：

1. **排除物理原因**：换 USB 口（优先主板后置口，别经过 hub）、换线、重插 U 盘。
2. **再刷一次**：安装器每次都会先整盘清理再重写，**重复执行是安全的**——这是首选修复手段。
3. **连清盘都失败**（卷被占用、盘进只读态）：管理员终端 `diskpart` → `list disk` →
   `select disk N`（**逐字确认 N**）→ `clean`，然后回到安装器重刷。
4. **换盘试**：反复失败且换盘就好，说明原盘主控进了写保护（闪存寿命到点的典型表现），报废它。
5. **只有 P3 提示格式化、P1/P2 能引导**：别格式化。校验步骤会把这种不一致报成 FAILED，重刷一次
   即可。真要手工恢复资料区，可在 Windows 下格式化成 NTFS 并重建 `.easyefi` 标记文件——但会丢掉
   launcher 配置，不推荐。
6. 失败时的日志（`%LOCALAPPDATA%\EasyEFI\installer.log`）是排查依据，报问题时请附上。

## 6. 常见问题

**Q：SmartScreen / 杀毒软件报警？**
exe 未做代码签名，首次运行 Windows 会拦"Windows 已保护你的电脑 → 仍要运行"；部分杀软会对
"直接写物理盘 + 单文件自解压"这个组合报 heuristic。处理：先核对文件的 SHA-256 与发布说明一致
再放行，或加临时白名单。**不要**用"关掉杀软"来解决——它拦的是写盘行为，关掉之后你的系统盘也
少了保护。

**Q：U 盘开了 BitLocker / BitLocker To Go？**
未解锁或正在加密的卷会导致卸卷失败，写盘那步直接报错。请先在"管理 BitLocker"里**完整解密**
（不是暂停保护），或换一块没加密的盘。安装器不会替你解密——那等于拿你的数据换一个启动盘。
（此场景本机未做实验，行为以实际报错为准。）

**Q：U 盘比镜像小（比如 256 MiB 的祖传盘）？**
会被拒绝：默认筛选要求 ≥ 1 GiB，且 384 MiB 的镜像塞不进更小的盘。换 ≥ 1 GiB 的盘。也别指望
"只刷 ESP 不要资料区"——`startup.nsh` 与运行日志都依赖 P3。

**Q：一定要管理员吗？**
要。写 `\\.\PhysicalDriveN` 与卸卷都需要提权；非管理员运行会在环境检查阶段失败并给出提示。

**Q：32 GiB 以上的大盘能用吗？**
能。两个 EFI 分区固定各 64 MiB，其余容量全部划给资料区，盘越大资料区越大。

**Q：为什么资源管理器里只看到一个可写盘符？**
正常。P1/P2 是 EFI 系统分区，Windows 默认不给它们分配盘符（那是固件用的）；你能读写的就是
TOOLKIT 资料区，容量应接近整块盘。

**Q：命令行能干什么？**
`EasyEFI-Installer.exe --selftest` 是不需要 U 盘的自检（GPT 解析/改布局/迁备份头/CRC、payload
gzip 解压哈希往返），全部通过退出码 0。日常刷盘请用图形界面。

**Q：刷完怎么自己复核？**
最省事的是看安装器那三行 `MATCH`。人工复核：开机进 EasyEFI 的 Launcher，菜单能出来、
`FileManager` 能浏览 P3 就基本正常；进一步可把盘插回 Windows 看 `E:\.easyefi\logs\easyefi-1.log`
有没有写出来。

## 7. 从源码构建（给打包的人）

```powershell
# 1) 压镜像 + 出 manifest（产物在 installer\payload\，不入 git）
powershell -NoProfile -ExecutionPolicy Bypass -File installer\tools\pack-payload.ps1 `
         -ImagePath G:\EasyEFI\dist\easyefi-integrated.img

# 2) 编译（注意解决方案文件是 .slnx）
dotnet build installer\EasyEFI.Installer.slnx -c Release

# 3) 自包含单文件 exe
dotnet publish installer\src\EasyEFI.App\EasyEFI.App.csproj -c Release -r win-x64 `
         --self-contained -p:PublishSingleFile=true
```

发布产物体积 = **.NET 10 自包含运行时约 70–120 MB** + **压缩后的镜像 payload**。384 MiB 的
raw 镜像里绝大部分是未分配空间与空闲簇，gzip 压得很狠（全零的 384 MiB 只占 383 KiB；一份含
约 14 MiB 有效内容的合成镜像压出 11.1 MiB），所以最终 exe 的量级是**百 MB 出头**，不是半 GB。
准确数字请在真镜像上跑完 `pack-payload.ps1`（看控制台 `ratio:` 行）并以 publish 后的 exe 实际
大小为准，一并写进发布说明。

## 8. 当前交付状态

- 打包链（压缩 → manifest → .NET 10 解码回读 → 与 GNU gzip 互操作）已在本机用**合成镜像**端到端
  跑通，数据与命令见 [`../docs/installer.md`](../docs/installer.md) 的"验证记录"。
- 尚未验证：真镜像的 payload、单文件 exe 的实际体积、真 U 盘端到端刷写、BitLocker 场景、
  杀软/SmartScreen 的实际拦截表现。这些在本文档里都按"待验证"处理，不是承诺。

# EasyEFI Windows 安装器 — 设计说明

面向开发者。使用者说明见 [`../installer/README.md`](../installer/README.md)，接口契约的
唯一事实来源是 [`../installer/CORE-API.md`](../installer/CORE-API.md)（本文件不重复签名，
只讲取舍）。

## 1. 目标与非目标

**目标**：让 Windows 用户用一个 EXE 把 EasyEFI 双架构固件刷进任意一块 U 盘，且刷完的盘与
构建机产出的 `easyefi-integrated.img` 在分区内容层面**逐字节可证一致**。

**非目标**：
- 不做"任意磁盘写入器"。目标是 USB，非 USB 一律要显式放宽策略。
- 不做失败回滚。理由见 §6.4。
- 不做现场固件定制（选模块、调分区尺寸）。镜像就是构建机的产物，安装器只是搬运工。

## 2. 为什么是"内嵌 raw 镜像 + 现场 GPT 迁移"

备选方案是安装器现场建分区、现场格式化、逐文件拷贝。不选它的原因：

1. **验证面不同**。`scripts/integrate.sh` 的产物已经过 `scripts/verify-image.sh`（GPT 结构、
   EF00/EF00/0700、1 MiB 对齐）和 QEMU 冒烟。安装器内嵌这张镜像，等于把"已验证的整体"搬上盘；
   现场建分区拷文件则是把验证过的整体拆成一串**没验证过**的新步骤（对齐、簇大小、卷标、
   文件属性、NTFS 元数据布局），每步都是新的失败模式。
2. **Windows 没有可控的 NTFS 现场格式化工具**。`format /FS:NTFS` 的簇大小/对齐/卷标行为不可
   编程细调，且与构建机 `mkfs.ntfs -f -L TOOLKIT` 的结果不一致；`ntfsresize`/`ntfs-3g` 不是
   Windows 自带。而刷盘后扩容走的是 `Resize-Partition`/`Resize-Volume`（WMI
   `MSFT_Partition`/`MSFT_Volume`），这是被 `scripts/flash-usb-win.ps1` 实测跑通的路径。
3. **交叉架构文件复制是坑**。P1/P2 各自要放 x64 与 AARCH64 两套 `.efi`，路径、大小写、
   FAT 8.3 名称、`startup.nsh` 位置都得到处对齐；镜像里这些都是死的，复制即可。
4. **分发简单**：单 exe，无旁挂资源文件，不会出现"用户只拷了 exe 没拷 img"。

代价：exe 体积增大（见 §5.4），以及**必须在刷盘后迁备份 GPT**——模板 384 MiB，它的备份头落在
384 MiB 处，装进 32 GiB 的盘上那就是盘中间，固件按备份表找分区会读错位置。迁移逻辑与
`flash-usb-win.ps1` 第 5 步同源：备份分区数组写到 `totalSectors-33`、备份头写到
`totalSectors-1`、`AlternateLBA`/`PartitionEntryLBA` 改写、头 CRC32 重算。

## 3. 磁盘布局（事实来源）

模板由 `scripts/mkimage-inner.sh` 生成，默认 `SIZE_MB=384`、`ESP_MB=64`：

| | 起点 | 类型 | 文件系统 | 说明 |
|---|---|---|---|---|
| P1 BOOTX64 | 1 MiB（LBA 2048） | EF00 | FAT32 | 64 MiB |
| P2 BOOTAA64 | 紧随 P1 | EF00 | FAT32 | 64 MiB |
| P3 TOOLKIT | 紧随 P2 | 0700 | NTFS | 模板里 256 MiB；真实容量由刷盘阶段推到盘尾 |

P1/P2 内容见 `scripts/integrate.sh`（`EFI/BOOT/BOOTX64.EFI` 实为 UEFI Shell，由
`boot/startup.nsh` 拉起 `EFI/Launcher/Launcher.efi`；`EFI/Apps/` 是 design §3.2 的规范布局）。
P3 内容：`launcher.json` + `scripts/ entries/ payloads/ docs/` + `.easyefi` 卷标记（design.md §5.2）。

**代码里不许出现这些数字**。分区数组一律从镜像字节现读（`flash-usb-win.ps1:103-126` 的裁定，
`pack-payload.ps1` 与 CORE 的 `GptLayout` 都守这条），这样 `--size-mb/--esp-mb` 改尺寸时
安装器不用跟着改。

## 4. 模块划分

| 路径 | 所有者 | 职责 |
|---|---|---|
| `installer/src/EasyEFI.Core/` | CORE 单元 | 磁盘枚举、GPT 解析/改写、裸设备写盘、NTFS 扩容、分区哈希校验、`SelfTest`。零 NuGet，全 P/Invoke。 |
| `installer/src/EasyEFI.App/` | APP 单元 | WinForms 界面、ERASE 确认门槛、进度与日志面板、`--selftest` 入口。 |
| `installer/payload/` | PAYLOAD 单元 | `easyefi-integrated.img.gz` + `payload-manifest.json`（构建产物，已 gitignore）。 |
| `installer/tools/pack-payload.ps1` | PAYLOAD 单元 | 压缩 + manifest + 自检。 |
| `installer/EasyEFI.Installer.slnx` | APP 单元 | 解决方案。**注意**：`CORE-API.md` 里写的是 `.sln`，仓库实际是 `.slnx`（SDK 10 支持），命令请照 `.slnx` 写。 |

## 5. payload 打包

### 5.1 为什么是 gzip

`.NET` 自带 `System.IO.Compression.GZipStream`，零依赖；构建机与开发机都没有 zstd CLI，
为了压缩率引入第三方解码器不划算。raw 镜像里未分配区与 FAT32/NTFS 空闲簇全是零，gzip
的 32 KiB 窗口足够吃掉这些游程。实测：全零 384 MiB → 391 KiB。

### 5.2 命令与产物

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File installer\tools\pack-payload.ps1 `
         -ImagePath G:\EasyEFI\dist\easyefi-integrated.img
```

产物：`installer/payload/easyefi-integrated.img.gz`、`installer/payload/payload-manifest.json`。

可选参数：`-OutDir <dir>`（默认 `installer\payload`）、`-SkipVerify`（跳过 gzip 回读自检）、
`-AllowNonGpt`（自测用放行）。

### 5.3 校验判据

| 判据 | 失败动作 | 来源 |
|---|---|---|
| 镜像文件存在且不是目录 | 拒绝，退出码 1 | 本脚本自守 |
| `length >= 64 MiB` | 拒绝 | 与 `flash-usb-win.ps1:136` 一致 |
| `length % 512 == 0` | 拒绝 | 与 `flash-usb-win.ps1:137` 一致 |
| LBA1 是 `EFI PART` | 拒绝（`-AllowNonGpt` 才放行） | 安装器靠 GPT 现读布局 |
| gzip 回读解压后的 SHA-256 == 镜像 SHA-256 | 拒绝并保留诊断 | 防止半成品/坏盘塞进 exe |

`.gz` 先写 `*.gz.tmp` 再改名，任何中途失败都不会在交付路径留下半截 payload。
产物与 manifest 都已被 `installer/.gitignore`（`payload/*.img.gz`、`payload/payload-manifest.json`）
覆盖，仓库根 `.gitignore` 本轮**未作改动**——ignore 规则只留一个事实来源。

manifest 只含契约规定的 5 个字段，不加私货（多余字段会让 APP 侧的严格反序列化踩坑）：

```json
{ "imageBytes": 402653184, "sha256": "<未压缩镜像>", "compressed": "gzip",
  "builtAt": "2026-12-07T16:03:27Z", "git": "ac13086" }
```

写入用**无 BOM 的 UTF-8 + LF**：`System.Text.Json` 读到 BOM 会抛；`ConvertTo-Json` 在
Windows PowerShell 上默认吐 CRLF，脚本显式换回 LF 以对齐 `.gitattributes` 的 `*.json eol=lf`。
脚本本体保留 UTF-8 **BOM**（与 `scripts/flash-usb-win.ps1` 一致）——Windows PowerShell 5.1
在 ANSI 代码页非 UTF-8 的机器上会把 BOM-less UTF-8 的中文注释读成乱码甚至解析失败。

### 5.4 体积

| 输入 | 镜像 | gzip 后 | 比例 |
|---|---|---|---|
| 全零（`truncate -s 384M`） | 384 MiB | 391,390 B | 0.10 % |
| 合成镜像（见 §8，14 MiB 有效内容 + 370 MiB 零） | 384 MiB | 11,644,472 B | 2.89 % |

真实交付镜像的 gz 大小由 P1/P2 的 `.efi` 与 P3 的文件净决定（`integrate.sh` 的 ESP 实际内容
约 1.4 MiB/分区），量级预期**几 MiB 到几十 MiB**；`pack-payload.ps1` 的 `ratio:` 行会给出准确值。

exe 总体积 = .NET 10 自包含单文件运行时（经验值 70–120 MB）+ 上面的 gz。**这个数字必须以
真机 publish 结果为准**（本轮 publish 未做，见 §9）。

## 6. 关键取舍

1. **流式解压，绝不落地**。APP 通过 `IPayloadSource.OpenDecompressed()` 拿解压流直接进 8 MiB
   分块写盘循环。把 384 MiB 先解到 `%TEMP%` 再写的做法被明令禁止：多一倍磁盘占用、多一个
   失败点、还会在用户系统盘留下固件明文副本。
2. **布局现读**，见 §3。
3. **危险度分级**：`IsBoot`/`IsSystem`/`HasPageFile` 命中即拒绝且不给覆盖按钮；`ERASE` 必须手打。
   与 PS 脚本"钉死型号+SN"的硬校验相比，安装器面向任意 U 盘，所以改成"**展示**盘身份 +
   用户确认"，把判断责任交还用户但把判断材料给足。
4. **不做回滚**：写一半失败时盘上 GPT 已被覆盖，任何"自动还原"都要猜原布局，猜错的代价是
   把盘上其他还活着的分区也写坏。宁可不自动做，让用户重插/重刷（幂等）或手工 `diskpart clean`。
5. **日志**：`%LOCALAPPDATA%\EasyEFI\installer.log` + UI 面板，不得出现凭据。

## 7. 与 `scripts/flash-usb-win.ps1` 的关系

PS 脚本是**前身与并行保留物**：它是已实测跑通的刷盘路径（AGENTS.md 里 Windows 主路径），
安装器的 GPT 偏移、CRC32、清盘回落 `diskpart clean`、8 MiB 分块写、扩容顺序与 P3 容量下限
断言都从它那里抄来的已验证事实。两者并存，不互相调用。

| 维度 | `scripts/flash-usb-win.ps1` | 安装器 |
|---|---|---|
| 镜像来源 | `-ImagePath` 指向磁盘上的 `.img` | exe 内嵌 gzip payload，流式解压 |
| 目标盘识别 | 硬校验 `BusType=USB` **且** 尺寸/SN/型号必须等于参数（默认钉死某块 ERAZER F503） | 只要求 USB + 非系统盘 + ≥1 GiB；尺寸/SN/型号**展示**给用户确认 |
| 交互 | 控制台，输出 `FLASH_RESULT=OK/FAILED` | WinForms 进度/日志，`--selftest` 走控制台 |
| 实现 | PowerShell + `Add-Type` + `Clear-Disk`/`Resize-Partition`/`Resize-Volume` | C# + P/Invoke（IOCTL）+ WMI `Root\Microsoft\Windows\Storage` |
| 日志默认位置 | 仓库根 `.flash-usb-win.log`（原先写死 `D:\EasyEFI\`，已改为按脚本自身位置推导） | `%LOCALAPPDATA%\EasyEFI\installer.log` |
| 用途 | 开发机救砖、回归参照、安装器的行为基线 | 最终用户交付物 |

**读 PS 脚本时的两个坑**：它的文件头注释还写着"4 GiB raw 镜像 / ESP 各 512 MiB"，第 7 步上方
的注释写着 `P1: LBA 2048 +512MiB` —— 都是旧布局的残留，代码本身并不依赖这些数字（分区区间全部
由 `Get-ImageLayout` 从镜像字节现读）。引用它当依据时以代码为准，别抄注释。

## 8. 验证记录（本机，2026-12-08）

写这节时真镜像还没到位（`dist/easyefi-integrated.img` 当时不存在），故用合成镜像验链路。

合成镜像构造（384 MiB，GPT 三个分区与真实模板同 LBA：2048-133119 / 133120-264191 /
264192-786398；内容 = 6 MiB 高熵块模拟 `.efi`（几乎不可压）+ 8 MiB 低熵文本块模拟
`docs/scripts/json` 与文件系统元数据（约 2:1 可压），其余 370 MiB 是零）：

```bash
IMG=dist/synthetic-384.img
truncate -s 384M $IMG
for off in 4 68 140; do dd if=/dev/urandom of=$IMG bs=1M count=2 seek=$off conv=notrunc status=none; done
head -c 40000000 /dev/urandom | LC_ALL=C tr -dc '0-9a-f \n' | head -c 8388608 > hex.bin
for off in 1 65 130 150 160 170 180 190; do
  dd if=hex.bin of=$IMG bs=1M count=1 seek=$off conv=notrunc status=none; done
rm -f hex.bin
# 再写 GPT：保护性 MBR + LBA1 头 + LBA2 起 128×128 分区数组 + 盘尾备份数组/头，CRC32 现场算
# （字段偏移见 CORE-API.md「GPT 层」；本轮用一段临时 PowerShell 完成，未入库）
```

注意 `dd` 的 `seek` 单位要与 `bs` 一致且必须带 `conv=notrunc`，否则会把镜像顶到 384 MiB 之外
（本轮就踩过一次，`truncate -s 384M` 收回去即可）。

跑通的结果：

| 检查 | 结果 |
|---|---|
| `pack-payload.ps1` 全流程 | 5.2 s 完成（SHA 0.5 s / 压缩 2.1 s @ ~170 MiB/s / 回读自检 1.2 s），退出码 0 |
| 产物 | `easyefi-integrated.img.gz` = 11,644,472 B（2.89 %） |
| manifest | `imageBytes=402653184`，`sha256=573c78ac4dbfed2edbf91ecbe1697bc8669755e0463ae2483fda70fdc302ebd9`，`compressed=gzip`，`git=ac13086`，无 BOM/LF |
| GNU gzip 互操作 | `gzip -t` 通过；`gzip -dc \| sha256sum` == manifest 的 sha；`gzip -9` 参照产物 11,666,296 B（.NET Optimal 略小 0.2 %） |
| **.NET 10 `GZipStream` 解码**（APP 实际用的解码器） | 独立小程序解压得 402,653,184 B、SHA 与 manifest 一致，耗时 0.2 s → 解压不会成为写盘瓶颈 |
| 拒绝路径 | 不存在的路径 / 32 MiB 小镜像 / 402,653,185 B（非 512 倍数）/ 无 GPT 的 384 MiB 镜像：4 条全部 `PACK_FAILED` + 退出码 1 |
| GPT 解析 | 打印出 3 个分区的名字与 LBA 区间，与真实模板布局一致 |

## 9. 未验证项清单

- [ ] **真镜像的 payload**：`dist/easyefi-integrated.img` 到位后重跑 `pack-payload.ps1`，
      以它的 `ratio:` 行与 manifest 的 sha 覆盖当前合成产物（当前 `installer/payload/` 里
      是合成镜像的产物，sha 见 §8，**不可交付**）。
- [ ] **`dotnet publish` 单文件体积**：本轮没做 publish（CORE 单元 `Util.cs` 正在改，
      构建处于中间态），README 里的 70–120 MB 是经验值而非实测。
- [ ] **真 U 盘端到端**：写盘→迁备份 GPT→扩 P3→逐分区哈希，需要用户当面确认盘号。
- [ ] **BitLocker / To Go 卷的卸卷行为**、**杀软与 SmartScreen 的实际拦截表现**：未做实验。
- [ ] **大于 2 TiB 或 4K 扇区（`SectorSize != 512`）的盘**：PS 前身脚本按 512 硬编码，
      CORE 是否改用 `IOCTL_DISK_GET_LENGTH_INFO` + 实际扇区尺寸待确认。
- [ ] **`GZipStream` 在 ARM64 Windows 上的解压吞吐**：只测了 win-x64。
- [ ] **.ps1 在 Windows PowerShell 5.1 之外的运行时**（pwsh 7）：脚本刻意避开了
      `(type)` C 风格强制转换与 4 参数 `GZipStream` 重载差异，但 pwsh 7 未实测。

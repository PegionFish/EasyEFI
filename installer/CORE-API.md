# EasyEFI Installer — 模块契约（并行开工的唯一对齐点）

本文件是 `installer/` 下各并行单元的**接口事实来源**。改签名必须先改本文件并通知 leader，
不要在实现里私自扩参数——两个 agent 同时改同一签名是本轮唯一被明令禁止的冲突面。

## 目录所有权

| 路径 | 所有者 | 说明 |
|---|---|---|
| `installer/src/EasyEFI.Core/**` | CORE 单元 | 磁盘/分区/GPT/写盘/扩容/校验的纯逻辑，无 UI 依赖 |
| `installer/src/EasyEFI.App/**` | APP 单元 | WinForms 界面、菜单、进度、日志面板、危险确认 |
| `installer/payload/**` | PAYLOAD 单元 | 内嵌镜像与 manifest 产物（.gitignore 已忽略 img） |
| `installer/tools/pack-payload.ps1` | PAYLOAD 单元 | 压缩镜像 + 生成 manifest |
| `installer/EasyEFI.Installer.sln` | APP 单元 | 解决方案，两个 csproj 都挂它 |

## Core 公开 API（APP 只准用这些）

```csharp
namespace EasyEFI.Core;

/// 目标盘身份。Number 是 Windows 物理盘号，用于 \\.\PhysicalDrive{Number}。
public sealed record DiskInfo(
    int Number,
    string FriendlyName,      // 型号，可能含中文/空格
    string? SerialNumber,
    string BusType,           // "USB" / "ATA" / "NVMe" / "SD" ...
    long Size,                // 字节
    bool IsBoot,
    bool IsSystem,
    bool IsReadOnly,
    bool IsOffline,
    bool HasPageFile,         // 命中的页面文件/系统保留卷，任一为真即永久拒绝
    PartitionStyle Style,
    IReadOnlyList<VolumeBrief> Volumes);

public sealed record VolumeBrief(string Name, char? DriveLetter, string FileSystem, long Size);

public enum PartitionStyle { Unknown, GPT, MBR, Raw }

/// 目标筛选。默认 MustBeUsb=true —— 安装器面向 U 盘，不是任意磁盘。
public sealed record TargetPolicy(bool MustBeUsb = true, long MinSizeBytes = 1L * 1024 * 1024 * 1024)
{
    // 开发自测用：显式构造才放宽
    public static TargetPolicy ForTesting(bool mustBeUsb, long minSize) => new(mustBeUsb, minSize);
}

public static class DiskScanner
{
    /// 只读枚举，绝不改写任何盘。Enumerate 失败要抛，不要返回空列表冒充"没插 U 盘"。
    public static IReadOnlyList<DiskInfo> Enumerate(TargetPolicy policy);
    public static DiskInfo Get(int number, TargetPolicy policy);
}

/// 一次刷盘的全部输入。ImagePath 与 Payload 二选一（Payload = 内嵌资源的解压流来源）。
public sealed record FlashRequest(
    int DiskNumber,
    string? ImagePath,
    IPayloadSource? Payload,
    bool WriteBackupGptToDiskEnd = true,   // 模板只有 384MiB，备份头必须迁盘尾
    bool GrowToolkitToDiskEnd = true,      // TOOLKIT 结束 LBA 扩到 last usable LBA
    bool ExtendNtfsFilesystem = true,      // Resize-Volume 等价物
    bool VerifyPartitionHashes = true,
    bool SkipContentVerify = false,
    string? ExpectedImageSha256 = null,
    long ExpectedDiskSize = 0,             // 0 = 不校验（用户自选盘，不能钉死型号/序列号）
    string? ExpectedSerial = null,
    string? ExpectedModel = null);

public sealed record FlashReport(
    bool Ok,
    string? Failure,            // 失败原因；Ok=true 时为 null
    IReadOnlyList<FlashStep> Steps,
    string ImageSha256,
    long DiskSize,
    IReadOnlyList<PartitionResult> Partitions);

public sealed record FlashStep(string Name, StepStatus Status, string? Detail, TimeSpan Elapsed);
public enum StepStatus { Pending, Running, Ok, Failed, Skipped }
public sealed record PartitionResult(string Name, long FirstLba, long LastLba, long Bytes,
                                    string? ImageHash, string? DiskHash, bool Matched);

public interface IFlashObserver
{
    void OnStep(FlashStep step);
    void OnBytesWritten(long done, long total);
    void OnLog(string line);
}

public static class Flasher
{
    /// 全流程同步执行（调用方自己放后台线程）。任何一步失败立即 return，
    /// 已经写下的 GPT 不做"回滚"——半截盘由用户重插或再刷一次修复，
    /// 回滚逻辑会误伤已经在盘上的其他分区，宁可不自动做。
    /// 抛出的异常必须被 FlashReport 包住，不能让 UI 收到裸异常。
    public static FlashReport Run(FlashRequest req, IFlashObserver observer, CancellationToken cancel);
}

/// 内嵌 payload 的抽象：APP 传 EmbeddedPayload，自测传 FilePayload。
public interface IPayloadSource
{
    long UncompressedLength { get; }
    string UncompressedSha256 { get; }
    Stream OpenDecompressed();
}
```

## GPT 层（Core 内部，但要有独立可测入口）

`EasyEFI.Core.Gpt.GptLayout` —— 从镜像文件或裸设备解析分区数组，返回每项
`{ Name, FirstLba, LastLba, TypeGuid, Attributes }`。**必须从字节现读，禁止硬编码 LBA**
（沿用 `scripts/flash-usb-win.ps1:103-126` 的裁定；模板改尺寸时代码不用动）。

CRC32 用现成实现移植：`scripts/flash-usb-win.ps1:43-62` 的 `GptCrc32`（多项式 0xEDB88320）。
GPT 头字段偏移（已在 PS 里验证过的）：`MyLBA@24`、`AlternateLBA@32`、`LastUsableLBA@48`、
`PartitionEntryLBA@72`、`NumEntries@80`、`EntrySize@84`、`EntryArrayCRC32@88`、`HeaderCRC@16`、
签名 `"EFI PART"@0`、`HeaderSize` 按头里 `@64` 读（通常 92）。分区项偏移：
`TypeGuid@0`、`FirstLba@32`、`LastLba@40`、`Attributes@48`、`Name@56`（UTF-16LE，72 字节）。

## 关键不变量（CORE 与 APP 都必须守）

1. **打开裸设备**：`\\.\PhysicalDrive{N}`，`FileShare.None`，写前必须
   `FSCTL_LOCK_VOLUME`/卸卷或走 `Clear-Disk` 等价物；PS 版实测 Clear-Disk 失败要回落
   `diskpart clean`（`flash-usb-win.ps1:167-178`）。
2. **写盘要 `FlushViewOfFile` + `FlushFileBuffers`**，8 MiB 分块（`:182-209`）。
3. **危险度分级**：`IsBoot`/`IsSystem`/`HasPageFile` → 直接拒绝，不给"我确定"按钮；
   非 USB 且用户没显式放宽 → 拒绝并要求二次确认文案。
4. **APP 侧确认门槛（2026-12-08 用户改定）**：勾选"我确认该盘数据将全部清除"（勾选文案里
   动态写入目标盘的盘号/型号/容量）才能激活"开始刷写"；点击后再弹一次二次确认窗，
   列出盘号 / 型号 / 容量 / 序列号 / 将被清除的分区与盘符，用户点"仍然抹除并刷写"才真正开始。
   原设计的"手打 ERASE"已被用户否掉，不要实现成输入框。
   界面要显示目标盘的型号/容量/现有分区（沿用 PS 里"盘身份硬校验"的思路，
   但把钉死的 SN/型号改成"展示 + 让用户确认"，因为安装器面向任意 U 盘）。
   **Core 侧的硬拒绝不变**：`IsBoot`/`IsSystem`/`HasPageFile` 仍然不给任何绕过入口。
5. **NTFS 扩容顺序**：`Update-HostStorageCache` → 等分区可见（最多 30s，`:379-385`）→
   `Resize-Partition` → `Resize-Volume`（`:388-413`）。C# 侧走 WMI
   `MSFT_Partition`/`MSFT_Volume` 的 `Resize` 方法（`Root\Microsoft\Windows\Storage`）。
6. **P3 容量下限断言**：`volGiB >= diskGiB - 1.2` 否则判失败（`:419-420`）。
7. 全程写日志到 `%LOCALAPPDATA%\EasyEFI\installer.log` + UI 面板；
   日志里**不得**出现任何凭据。

## payload 约定

压缩算法**定为 gzip**：`.NET` 自带 `System.IO.Compression.GZipStream`，零 NuGet 依赖，
本机也没装 zstd CLI；raw 镜像里大量连续零块，gzip 压得动，不必为压缩率引入第三方解码器。

- `installer/payload/easyefi-integrated.img.gz`
- `installer/payload/payload-manifest.json`：
  `{ "imageBytes": 402653184, "sha256": "<未压缩镜像的 sha256>", "compressed": "gzip", "builtAt": "...", "git": "75f4338" }`
- APP 用 `<EmbeddedResource>` 把 `.gz` 嵌进 exe，运行时经 `IPayloadSource.OpenDecompressed()`
  流式解压直接喂写盘循环，**绝不允许**先把 384 MiB 解压到 %TEMP% 再写盘。
- `IPayloadSource` 的两个实现归 CORE：`EmbeddedPayload`（读 exe 内资源）与 `FilePayload`（读磁盘上的 .gz / 裸 .img）。

## SelfTest 入口（不需要真 U 盘的验收路径）

CORE 额外导出，APP 的 `--selftest` 调它（WinExe 要 `AttachConsole(ATTACH_PARENT_PROCESS)` 才有终端输出）：

```csharp
public static class SelfTest { public static int Run(TextWriter log); }  // 0 = 全过
```

覆盖：合成一个内存里/临时文件里的小 GPT（头 + 分区数组 + CRC）→ 解析 → 改 TOOLKIT 结束 LBA
→ 迁备份头 → 重算 CRC → 再解析断言；GptCrc32 对已知向量的自检；payload gzip 往返 SHA 一致。

## 构建纪律（本轮 fleet 专用）

1. **子任务一律不许 `git commit`**，只改文件并回报清单——由 leader 逐块验证后分片提交，
   避免两个 agent 抢 `.git/index.lock`。
2. 只准动自己名下的目录；`installer/CORE-API.md`、`EasyEfiPkg/**`、`scripts/integrate.sh`、
   `boot/startup.nsh`、`EasyEfiPkg/EasyEfiPkg.dsc` 归 leader。
3. 每个单元**必须真跑 `dotnet build installer/EasyEFI.Installer.sln -c Release`**（本机 SDK 10.0.403 可用），
   不许交"应该能编"的代码。App 侧 `TreatWarningsAsErrors` 已开在 Core，别留警告。
4. 已知待办：`app.manifest` 里的 `dpiAware`/`dpiAwareness` 会触发 WinForms 的
   `WFO0003` 警告——从 manifest 删掉这两项，改用 `ApplicationHighDpiMode` 项目属性或
   `Application.SetHighDpiMode`。归 APP 单元。

## 验收

- `dotnet build installer/EasyEFI.Installer.sln -c Release` 通过（本机有 .NET SDK 10.0.403，**必须真编译**）。
- `dotnet publish -r win-x64 --self-contained -p:PublishSingleFile=true` 出单 exe。
- `EasyEFI-Installer.exe --selftest` 退出码 0。
- 真 U 盘刷写**不是**默认验收路径；要做必须先得到用户当面确认盘号。


using System.Collections.Generic;

namespace EasyEFI.Core;

// 类型定义 = installer/CORE-API.md 的落地。改签名先改那份文档。
// 本文件由 leader 建立，作为 CORE / APP 两个并行单元的编译基线；
// 实现体在各自的文件里，不要往这个文件里塞逻辑。

public enum PartitionStyle { Unknown, GPT, MBR, Raw }

public enum StepStatus { Pending, Running, Ok, Failed, Skipped }

public sealed record VolumeBrief(string Name, char? DriveLetter, string FileSystem, long Size);

public sealed record DiskInfo(
    int Number,
    string FriendlyName,
    string? SerialNumber,
    string BusType,
    long Size,
    bool IsBoot,
    bool IsSystem,
    bool IsReadOnly,
    bool IsOffline,
    bool HasPageFile,
    PartitionStyle Style,
    IReadOnlyList<VolumeBrief> Volumes);

public sealed record TargetPolicy(bool MustBeUsb = true, long MinSizeBytes = 1L * 1024 * 1024 * 1024)
{
    public static TargetPolicy ForTesting(bool mustBeUsb, long minSize) => new(mustBeUsb, minSize);
}

public sealed record FlashRequest(
    int DiskNumber,
    string? ImagePath,
    IPayloadSource? Payload,
    bool WriteBackupGptToDiskEnd = true,
    bool GrowToolkitToDiskEnd = true,
    bool ExtendNtfsFilesystem = true,
    bool VerifyPartitionHashes = true,
    bool SkipContentVerify = false,
    string? ExpectedImageSha256 = null,
    long ExpectedDiskSize = 0,
    string? ExpectedSerial = null,
    string? ExpectedModel = null);

public sealed record FlashStep(string Name, StepStatus Status, string? Detail, TimeSpan Elapsed);

public sealed record PartitionResult(
    string Name, long FirstLba, long LastLba, long Bytes,
    string? ImageHash, string? DiskHash, bool Matched);

public sealed record FlashReport(
    bool Ok,
    string? Failure,
    IReadOnlyList<FlashStep> Steps,
    string ImageSha256,
    long DiskSize,
    IReadOnlyList<PartitionResult> Partitions);

public interface IFlashObserver
{
    void OnStep(FlashStep step);
    void OnBytesWritten(long done, long total);
    void OnLog(string line);
}

public interface IPayloadSource
{
    long UncompressedLength { get; }
    string UncompressedSha256 { get; }
    Stream OpenDecompressed();
}

// ---- 入口：实现见 Flasher.cs（CORE 单元所有）----
public static class DiskScanner
{
    public static IReadOnlyList<DiskInfo> Enumerate(TargetPolicy policy) => NotImplemented.Go<IReadOnlyList<DiskInfo>>(nameof(Enumerate));
    public static DiskInfo Get(int number, TargetPolicy policy) => NotImplemented.Go<DiskInfo>(nameof(Get));
}

public static class Flasher
{
    public static FlashReport Run(FlashRequest req, IFlashObserver observer, CancellationToken cancel)
        => NotImplemented.Go<FlashReport>(nameof(Run));
}

internal static class NotImplemented
{
    public static T Go<T>(string member) =>
        throw new System.NotImplementedException($"EasyEFI.Core.{member} 尚未实现（见 installer/CORE-API.md）");

    public static void Go(string member) =>
        throw new System.NotImplementedException($"EasyEFI.Core.{member} 尚未实现（见 installer/CORE-API.md）");
}

using System.Buffers.Binary;
using System.Globalization;
using System.Text;
using Microsoft.Win32.SafeHandles;

namespace EasyEFI.Core;

/// <summary>
/// 刷盘全流程。语义 1:1 对应 scripts/flash-usb-win.ps1（已在真 U 盘跑通）：
///   盘身份硬校验(:140-153) → 镜像哈希(:155-165) → 解除卷占用(:167-178) →
///   8 MiB 分块写(:182-209) → 备份 GPT 迁盘尾 + TOOLKIT 扩盘尾 + 头字段/CRC 重写(:211-298) →
///   逐项读回校验(:302-338) → 分区级 SHA-256(:340-370) →
///   Update-HostStorageCache→Resize-Partition→Resize-Volume(:375-420) → 文件抽查(:422-447)。
/// 半途取消不回滚（契约裁定）：回滚会误伤盘上其他分区，日志与 FlashReport 里如实写明。
/// </summary>
public static partial class Flasher
{
    private const int PeekBytes = 2 << 20;            // 前 2 MiB 缓存：够装主头 + 128×128 分区数组
    private const long MinImageBytesDisk = 64L << 20; // PS:136 的防呆线，只对真盘生效
    private const string ToolkitName = "TOOLKIT";

    internal sealed class Ctx
    {
        internal int DiskNumber = -1;                 // -1 = 文件目标（自测）
        internal string? ImagePath;
        internal IPayloadSource? Payload;
        internal string? FilePath;
        internal bool WriteBackup = true;
        internal bool GrowToolkit = true;
        internal bool ExtendNtfs = true;
        internal bool VerifyHashes = true;
        internal bool SkipContentVerify;
        internal string? ExpectedImageSha256;
        internal long ExpectedDiskSize;
        internal string? ExpectedSerial;
        internal string? ExpectedModel;
        internal TargetPolicy Policy = new();
        internal int PartitionWaitSeconds = 30;
    }

    // ================= 公开入口 =================

    public static FlashReport Run(FlashRequest req, IFlashObserver observer, CancellationToken cancel)
    {
        ArgumentNullException.ThrowIfNull(req);
        ArgumentNullException.ThrowIfNull(observer);
        var ctx = new Ctx
        {
            DiskNumber = req.DiskNumber,
            ImagePath = req.ImagePath,
            Payload = req.Payload,
            WriteBackup = req.WriteBackupGptToDiskEnd,
            GrowToolkit = req.GrowToolkitToDiskEnd,
            ExtendNtfs = req.ExtendNtfsFilesystem,
            VerifyHashes = req.VerifyPartitionHashes,
            SkipContentVerify = req.SkipContentVerify,
            ExpectedImageSha256 = req.ExpectedImageSha256,
            ExpectedDiskSize = req.ExpectedDiskSize,
            ExpectedSerial = req.ExpectedSerial,
            ExpectedModel = req.ExpectedModel,
        };
        return Guard(ctx, observer, cancel);
    }

    /// <summary>把镜像刷进一个"当盘用的文件"：SelfTest 的写路径真跑这条（同一套 Execute）。
    /// public 而非 internal：App 的 --target-file 自测开关要用，不该靠反射绕。</summary>
    public static FlashReport RunToFile(string imagePath, string targetPath, long targetSize,
        IFlashObserver observer, CancellationToken cancel, bool growToolkit = true, bool writeBackup = true)
    {
        var ctx = new Ctx
        {
            DiskNumber = -1,
            ImagePath = imagePath,
            FilePath = targetPath,
            GrowToolkit = growToolkit,
            WriteBackup = writeBackup,
            ExtendNtfs = false,
            VerifyHashes = true,
            Policy = TargetPolicy.ForTesting(false, 1),
        };
        File.WriteAllBytes(targetPath, new byte[targetSize]);
        return Guard(ctx, observer, cancel);
    }

    /// <summary>同上，但来源是 IPayloadSource（SelfTest 用它验"写到一半被取消"）。</summary>
    public static FlashReport RunPayloadToFile(IPayloadSource payload, string targetPath, long targetSize,
        IFlashObserver observer, CancellationToken cancel)
    {
        var ctx = new Ctx
        {
            DiskNumber = -1,
            Payload = payload,
            FilePath = targetPath,
            GrowToolkit = true,
            WriteBackup = true,
            ExtendNtfs = false,
            VerifyHashes = true,
            Policy = TargetPolicy.ForTesting(false, 1),
        };
        File.WriteAllBytes(targetPath, new byte[targetSize]);
        return Guard(ctx, observer, cancel);
    }

    /// <summary>最外层保险：任何漏网异常都变成 FlashReport，调用方拿不到裸异常。</summary>
    private static FlashReport Guard(Ctx ctx, IFlashObserver observer, CancellationToken cancel)
    {
        var steps = new List<FlashStep>();
        var sink = new Sink(observer);
        try
        {
            return Execute(ctx, observer, cancel, sink, steps);
        }
        catch (Exception ex)
        {
            sink.Log("UNCAUGHT: " + ex.GetType().Name + ": " + ex.Message);
            InstallerLog.Write("==== flash UNCAUGHT: " + ex.Message + " ====");
            return new FlashReport(false, ex.GetType().Name + ": " + ex.Message, steps, "", 0, []);
        }
    }

    // ================= 主流程 =================

    private static FlashReport Execute(Ctx ctx, IFlashObserver observer, CancellationToken cancel, Sink sink, List<FlashStep> steps)
    {
        var run = new StepRunner(sink, steps);
        bool isDisk = ctx.DiskNumber >= 0;
        string imageSha = "";
        long diskSize = 0, written = 0, imageBytes = 0;
        int toolkitPartition = 0;
        var partitions = new List<PartitionResult>();
        var regions = new List<(string Name, long Offset, long Length)>();
        var imageHashes = new Dictionary<string, (long Fed, string? Hex, bool Complete)>(StringComparer.OrdinalIgnoreCase);
        Gpt.GptLayout layout = null!;
        Gpt.GptLayout.BackupPlan? plan = null;
        RawTarget? opened = null;

        try
        {
            InstallerLog.Write("==== flash start target=" + (isDisk
                ? @"\\.\PhysicalDrive" + ctx.DiskNumber.ToString(CultureInfo.InvariantCulture) : ctx.FilePath) + " ====");

            run.Step("env.admin", () =>
            {
                (bool admin, string detail) = Elevation.Check();
                if (!admin && isDisk) throw new InvalidOperationException("写物理盘需要管理员：" + detail);
                if (!admin) sink.Log("非管理员，但目标是文件（自测路径），继续：" + detail);
                return detail;
            });

            run.Step(isDisk ? "target.identity" : "target.file", () =>
            {
                if (!isDisk)
                {
                    if (ctx.FilePath is null) throw new InvalidOperationException("内部错误：文件目标没给出路径");
                    var fi = new FileInfo(ctx.FilePath);
                    if (!fi.Exists) throw new FileNotFoundException("文件目标不存在", ctx.FilePath);
                    diskSize = fi.Length;
                    return "文件目标 " + ctx.FilePath + "（" + IoUtil.Human(diskSize) + "）";
                }
                DiskInfo d = ResolveTarget(ctx, sink);
                diskSize = d.Size;
                int sector = d.SectorSizeOf();
                if (sector != Gpt.GptOffsets.Sector)
                    throw new InvalidOperationException(
                        "目标盘扇区尺寸 " + sector + " 字节，非 512。raw 镜像按 512 字节 LBA 编排，" +
                        "搬到 4Kn 设备需要整体重写 GPT 布局，本版拒绝执行（宁可拒绝也不要误伤）");
                if (ctx.ExpectedDiskSize > 0 && d.Size != ctx.ExpectedDiskSize)
                    throw new InvalidOperationException($"目标盘尺寸不符: {d.Size} != {ctx.ExpectedDiskSize}");
                if (ctx.ExpectedSerial is { Length: > 0 } es &&
                    !(d.SerialNumber ?? "").Trim().Equals(es.Trim(), StringComparison.OrdinalIgnoreCase))
                    throw new InvalidOperationException($"目标盘序列号不符: '{d.SerialNumber}' != '{es}'");
                if (ctx.ExpectedModel is { Length: > 0 } em &&
                    !d.FriendlyName.Contains(em, StringComparison.OrdinalIgnoreCase))
                    throw new InvalidOperationException($"目标盘型号不符: '{d.FriendlyName}' 不含 '{em}'");
                return $"#{d.Number} '{d.FriendlyName}' SN={d.SerialNumber ?? "-"} bus={d.BusType} " +
                       $"{IoUtil.Human(d.Size)} style={d.Style} 卷 {d.Volumes.Count} 个";
            });

            run.Step("payload.inspect", () =>
            {
                if ((ctx.ImagePath is null) == (ctx.Payload is null))
                    throw new InvalidOperationException("ImagePath 与 Payload 必须二选一（不能都空、不能都给）");
                imageBytes = ctx.Payload is not null ? ctx.Payload.UncompressedLength : new FileInfo(ctx.ImagePath!).Length;
                string sourceLabel = ctx.Payload is not null ? "payload:" + ctx.Payload.GetType().Name : "file:" + ctx.ImagePath;
                if (imageBytes <= 0) throw new InvalidOperationException("镜像长度未知或为 0: " + sourceLabel);
                if (imageBytes % Gpt.GptOffsets.Sector != 0)
                    throw new InvalidOperationException($"镜像不是 {Gpt.GptOffsets.Sector} 字节整数倍: {imageBytes}"); // PS:137
                if (isDisk && imageBytes < MinImageBytesDisk)
                    throw new InvalidOperationException(
                        $"镜像 {imageBytes} 字节过小（真盘要求 >= {MinImageBytesDisk}），疑似截断: {sourceLabel}"); // PS:136
                long capacity = isDisk ? diskSize : new FileInfo(ctx.FilePath!).Length;
                if (imageBytes > capacity)
                    throw new InvalidOperationException(
                        $"镜像 {IoUtil.Human(imageBytes)} 大于目标 {IoUtil.Human(capacity)}，写下去必然截尾，拒绝");

                using Stream s = OpenSource(ctx);
                int want = (int)Math.Min(PeekBytes, imageBytes);
                byte[] peek = IoUtil.ReadExact(s, 0, want, "镜像头部");
                byte[] entries = PeekEntries(peek)
                    ?? throw new InvalidOperationException("前 " + IoUtil.Human(PeekBytes) +
                        " 里取不到完整分区数组（entryLba/numEntries/entrySize 越界），镜像布局异常");
                layout = Gpt.GptLayout.ReadFromBytes(
                    Slice(peek, Gpt.GptOffsets.Sector, Gpt.GptOffsets.Sector), entries, Gpt.GptOffsets.Sector);

                foreach (Gpt.GptEntry e in layout.Entries)
                {
                    long off = e.ByteOffset(Gpt.GptOffsets.Sector), len = e.ByteLength(Gpt.GptOffsets.Sector);
                    if (off + len > imageBytes)
                        throw new InvalidOperationException($"分区 {e.Name} 区间 [{off},{off + len}) 超出镜像长度 {imageBytes}");
                    regions.Add((e.Name, off, len));
                }
                if (regions.Count == 0) throw new InvalidOperationException("镜像 GPT 里没有任何已使用分区，不敢写");

                Gpt.GptEntry? tk = layout.FindByName(ToolkitName);
                if (tk is null && (ctx.GrowToolkit || ctx.WriteBackup))
                    throw new InvalidOperationException("分区表里找不到 " + ToolkitName + " 分区（PS:256 同款硬失败）");
                if (tk is not null) toolkitPartition = tk.Index + 1;  // 分区号由表下标推出，不硬编码

                string names = string.Join(", ", layout.Entries.Select(e => $"{e.Name}(LBA {e.FirstLba}..{e.LastLba})"));
                sink.Log($"image GPT: guid={layout.DiskGuid} entries={layout.NumberOfPartitionEntries}x{layout.SizeOfPartitionEntry}" +
                         $"@LBA{layout.PartitionEntryLba} firstUsable={layout.FirstUsableLba} lastUsable={layout.LastUsableLba}");
                return $"{IoUtil.Human(imageBytes)}，分区 {regions.Count} 个：{names}";
            });

            run.Step("gpt.toolkit", () =>
            {
                if (toolkitPartition == 0) return "未启用扩容/迁备份，跳过 TOOLKIT 定位";
                return $"{ToolkitName} = GPT 项 #{(toolkitPartition - 1).ToString(CultureInfo.InvariantCulture)} → Windows 分区 {toolkitPartition}";
            });

            run.Step("image.hash", () =>
            {
                if (ctx.SkipContentVerify) return "跳过（SkipContentVerify）";
                using Stream s = OpenSource(ctx);
                using var hasher = new StreamHasher(regions);
                byte[] buf = new byte[IoUtil.HashBuf];
                int n;
                while ((n = s.Read(buf, 0, buf.Length)) > 0) hasher.Append(buf, 0, n);
                imageSha = hasher.FinishTotal();
                foreach ((string rn, long fed, long len, string? hex) in hasher.RegionSummary())
                    imageHashes[rn] = (fed, hex, fed == len);
                sink.Log("image sha256 = " + imageSha);
                if (ctx.ExpectedImageSha256 is { Length: > 0 } want &&
                    !imageSha.Equals(want.Trim(), StringComparison.OrdinalIgnoreCase))
                    throw new InvalidOperationException("镜像 SHA-256 不符期望，拒绝写盘: " + imageSha + " != " + want);
                // 与清单交叉核对（刻意不读 FilePayload 的惰性哈希，免得白跑一趟解压）
                string? declared = ctx.Payload switch
                {
                    EmbeddedPayload ep => ep.Manifest.Sha256,
                    FilePayload fp => fp.DeclaredSha256,
                    _ => null,
                };
                if (declared is { Length: 64 } dsh && !imageSha.Equals(dsh.Trim(), StringComparison.OrdinalIgnoreCase))
                    throw new InvalidOperationException("payload 实际 SHA 与清单不符（内嵌资源损坏或解压出错）: " + imageSha + " != " + dsh);
                return "sha256=" + imageSha;
            });

            run.Step("disk.unlock", () =>
            {
                if (!isDisk)
                {
                    opened = RawTarget.OpenFile(ctx.FilePath!, writable: true);
                    diskSize = opened.Length;
                    return "文件目标已独占打开（" + IoUtil.Human(diskSize) + "）";
                }
                VolumeOps.Result ul = VolumeOps.LockAndDismount(VolumeInventory.Build(), ctx.DiskNumber);
                foreach (string note in ul.Notes) sink.Log("  卸卷: " + note);
                sink.Log($"  锁定 {ul.Locked} 个卷、卸载 {ul.Dismounted} 个卷");

                if (!TryOpenDisk(ctx, sink, out RawTarget? t, out string how))
                    throw new InvalidOperationException("目标盘无法独占打开（卷仍被占用？）: " + how);
                opened = t;
                RawTarget tg = t!;
                if (tg.Length != diskSize && diskSize > 0) sink.Log($"  盘容量读数变化 {IoUtil.Human(diskSize)} → {IoUtil.Human(tg.Length)}");
                diskSize = tg.Length;

                if (!VolumeOps.DeleteLayout(tg.DiskHandle!, out string del))
                {
                    sink.Log("  " + del + " → 回落 Clear-Disk");
                    (int code, string psOut) = SystemTools.Ps(
                        "try { Clear-Disk -Number " + ctx.DiskNumber.ToString(CultureInfo.InvariantCulture) +
                        " -RemoveData -RemoveOEM -Confirm:$false -ErrorAction Stop; 'CLEARED=1' } " +
                        "catch { 'CLEAR_ERR=' + $_.Exception.Message }", 120_000);
                    sink.Log("  Clear-Disk: " + IoUtil.OneLine(psOut) + " exit=" + code.ToString(CultureInfo.InvariantCulture));
                    if (code != 0 || !psOut.Contains("CLEARED=1", StringComparison.Ordinal))
                    {
                        sink.Log("  Clear-Disk 未成 → 回落 diskpart clean（PS:173-178 同款）");
                        tg.Dispose();
                        if (!SystemTools.DiskpartClean(ctx.DiskNumber, out string dpLog))
                            throw new InvalidOperationException("清布局三级手段全失败（IOCTL / Clear-Disk / diskpart），放弃写盘。diskpart: " + dpLog);
                        if (!TryOpenDisk(ctx, sink, out t, out how))
                            throw new InvalidOperationException("diskpart clean 后仍无法独占打开: " + how);
                        opened = t;
                        tg = t!;
                        del = "diskpart clean";
                    }
                    else del += "（后续 Clear-Disk 已清布局）";
                }
                VolumeOps.UpdateProperties(tg.DiskHandle!, out string up);
                return $"{how}; {del}; {up}; 容量 {IoUtil.Human(tg.Length)} / 扇区 {tg.SectorSize}B";
            });

            RawTarget target = opened ?? throw new InvalidOperationException("内部错误：目标未打开就进入了写阶段");

            run.Step("image.write", () =>
            {
                using Stream s = OpenSource(ctx);
                using StreamHasher? during = ctx.SkipContentVerify ? new StreamHasher(regions) : null;
                byte[] buf = new byte[IoUtil.WriteChunk];
                long nextLog = 512L << 20;
                try
                {
                    target.Io.Seek(0, SeekOrigin.Begin);
                    while (true)
                    {
                        cancel.ThrowIfCancellationRequested();
                        int n = s.Read(buf, 0, buf.Length);
                        if (n <= 0) break;
                        target.Io.Write(buf, 0, n);
                        during?.Append(buf, 0, n);
                        written += n;
                        sink.Bytes(written, imageBytes);
                        if (written >= nextLog)
                        {
                            sink.Log($"  写入 {IoUtil.Human(written)} / {IoUtil.Human(imageBytes)}");
                            nextLog += 512L << 20;
                        }
                        if (written >= imageBytes) break;
                    }
                }
                catch (OperationCanceledException)
                {
                    // 用户取消要区别于设备错误：先落盘已写部分，再把 OCE 原样交给 StepRunner，
                    // 报告里写清"取消在第几字节 + 盘为半刷状态 + 不做自动回滚"。
                    try { target.Flush(); } catch { }
                    throw;
                }
                catch (Exception ex)
                {
                    try { target.Flush(); } catch { }
                    throw new IOException(
                        $"写盘在第 {written.ToString(CultureInfo.InvariantCulture)}/{imageBytes.ToString(CultureInfo.InvariantCulture)} 字节处中止" +
                        $"（已落盘 {IoUtil.Human(written)}；底层: {ex.Message}）。" +
                        "按契约不做自动回滚：盘现为半刷状态，请重插或再刷一次。", ex);
                }
                target.Flush();
                if (written != imageBytes)
                    throw new IOException($"写入字节数不符: {written.ToString(CultureInfo.InvariantCulture)} != 镜像 {imageBytes.ToString(CultureInfo.InvariantCulture)}");
                if (during is not null)
                {
                    imageSha = during.FinishTotal();
                    foreach ((string rn, long fed, long len, string? hex) in during.RegionSummary())
                        imageHashes[rn] = (fed, hex, fed == len);
                }
                return $"{IoUtil.Human(written)} → {target.Label}; sha256={(string.IsNullOrEmpty(imageSha) ? "(未算)" : imageSha)}";
            });

            run.Step("gpt.relocate", () =>
            {
                // 全部从目标现读（不是用镜像缓存），这一步校验的是"真的落盘了"
                Gpt.GptLayout onDisk = Gpt.GptLayout.Read(target.Io, Gpt.GptOffsets.Sector, Gpt.GptOffsets.Sector);
                if (!onDisk.MasterHeaderCrcOk()) throw new Gpt.GptException("落盘主 GPT 头 CRC 不符");
                if (!onDisk.EntriesCrcOk()) throw new Gpt.GptException("落盘分区数组 CRC 不符");

                ulong totalSectors = (ulong)(target.Length / Gpt.GptOffsets.Sector);
                var log = new StringBuilder($"盘上 GPT: myLba={onDisk.MyLba} altLba={onDisk.AlternateLba} " +
                    $"lastUsable={onDisk.LastUsableLba} entries={onDisk.NumberOfPartitionEntries}x{onDisk.SizeOfPartitionEntry}" +
                    $"@LBA{onDisk.PartitionEntryLba} totalSectors={totalSectors}");

                if (ctx.GrowToolkit)
                {
                    Gpt.GptLayout.GrowResult g = onDisk.GrowPartition(ToolkitName, totalSectors - 34UL);
                    log.Append(g.Changed
                        ? $"; {g.Name} 结束 LBA {g.OldLastLba}→{g.NewLastLba} (+{IoUtil.Human(g.GainedBytes)})"
                        : $"; {g.Name} 已覆盖到盘尾（{g.OldLastLba}），跳过扩容");
                }

                if (ctx.WriteBackup)
                {
                    plan = onDisk.PrepareBackupAtDiskEnd(totalSectors);
                    // 写顺序 = PS:270-297：主数组 → 备份数组 → 备份头 → 主头。
                    // 主头最后写，中途断电不会留下"主头指向没写过的备份位置"的悬空布局。
                    WriteAt(target, (long)onDisk.PartitionEntryLba * Gpt.GptOffsets.Sector, onDisk.EntryBlob);
                    WriteAt(target, plan.BackupEntryOffset, onDisk.EntryBlob);
                    WriteAt(target, plan.BackupHeaderOffset, plan.BackupHeaderSector);
                    WriteAt(target, Gpt.GptOffsets.Sector, onDisk.HeaderSector);
                    log.Append($"; 备份头@LBA{plan.BackupHeaderLba} 备份数组@LBA{plan.BackupEntryLba} " +
                        $"lastUsable={plan.LastUsableLba} entriesCrc=0x{plan.EntryArrayCrc32:X8}");
                }
                else
                {
                    WriteAt(target, (long)onDisk.PartitionEntryLba * Gpt.GptOffsets.Sector, onDisk.EntryBlob);
                    log.Append("; 未迁备份头（WriteBackupGptToDiskEnd=false）");
                }
                target.Flush();
                layout = onDisk;
                return log.ToString();
            });

            run.Step("gpt.verify", () =>
            {
                if (!ctx.WriteBackup) return "未迁移备份头，跳过读回校验";
                Gpt.GptLayout.BackupPlan p = plan ?? throw new InvalidOperationException("内部错误：没有备份计划却要做读回校验");
                var notes = new List<string>();

                Gpt.GptLayout m = Gpt.GptLayout.Read(target.Io, Gpt.GptOffsets.Sector, Gpt.GptOffsets.Sector);
                if (m.SignatureText != Gpt.GptOffsets.SignatureText) throw new Gpt.GptException("读回主 GPT 签名不符");
                if (m.AlternateLba != p.BackupHeaderLba) throw new Gpt.GptException($"读回主 GPT AlternateLBA={m.AlternateLba} != {p.BackupHeaderLba}");
                if (m.LastUsableLba != p.LastUsableLba) throw new Gpt.GptException($"读回主 GPT LastUsableLBA={m.LastUsableLba} != {p.LastUsableLba}");
                if (m.EntryArrayCrc32 != p.EntryArrayCrc32) throw new Gpt.GptException("读回主 GPT 分区数组 CRC 字段不符");
                notes.Add("主头 CRC/AlternateLBA/LastUsable 一致");

                Gpt.GptLayout b = Gpt.GptLayout.Read(target.Io, p.BackupHeaderOffset, Gpt.GptOffsets.Sector);
                if (b.SignatureText != Gpt.GptOffsets.SignatureText) throw new Gpt.GptException("读回备份 GPT 签名不符");
                if (b.MyLba != p.BackupHeaderLba) throw new Gpt.GptException($"读回备份 GPT MyLBA={b.MyLba} != {p.BackupHeaderLba}");
                if (b.AlternateLba != 1) throw new Gpt.GptException($"读回备份 GPT AlternateLBA={b.AlternateLba} != 1");
                if (b.PartitionEntryLba != p.BackupEntryLba) throw new Gpt.GptException($"读回备份 GPT EntryLBA={b.PartitionEntryLba} != {p.BackupEntryLba}");
                if (b.EntryArrayCrc32 != p.EntryArrayCrc32) throw new Gpt.GptException("读回备份 GPT 分区数组 CRC 字段不符");
                if (!b.EntriesCrcOk()) throw new Gpt.GptException("读回备份分区数组 CRC 不符");
                notes.Add("备份头 CRC/MyLBA/EntryLBA 一致");

                Gpt.GptEntry? tkM = m.FindByName(ToolkitName), tkB = b.FindByName(ToolkitName);
                if (tkM is null || tkB is null) throw new Gpt.GptException("读回后找不到 " + ToolkitName + " 分区");
                if (tkM.LastLba != tkB.LastLba) throw new Gpt.GptException($"主/备份 TOOLKIT 结束 LBA 不一致: {tkM.LastLba} vs {tkB.LastLba}");
                if (ctx.GrowToolkit && tkM.LastLba != p.LastUsableLba)
                    throw new Gpt.GptException($"读回 TOOLKIT 结束 LBA={tkM.LastLba} != lastUsable={p.LastUsableLba}");
                notes.Add($"主/备份数组一致，TOOLKIT 结束 LBA={tkM.LastLba}");
                return string.Join("; ", notes);
            });

            run.Step("partition.hash", () =>
            {
                if (ctx.SkipContentVerify) return "跳过（SkipContentVerify）";
                if (!ctx.VerifyHashes) return "跳过（VerifyPartitionHashes=false）";
                var sb = new StringBuilder();
                foreach ((string name, long offset, long length) in regions)
                {
                    (long fed, string? imgHex, bool complete) = imageHashes.TryGetValue(name, out var v) ? v : (0, null, false);
                    if (imgHex is null)
                        throw new InvalidOperationException($"缺少 {name} 的镜像侧哈希（预哈希趟 fed={fed}/{length}）");
                    if (!complete)
                        throw new InvalidOperationException($"镜像侧 {name} 区间喂进哈希的字节数不足: {fed}/{length}");
                    string diskHex;
                    using (var bounded = new BoundedStream(target.Io, offset, length))
                        diskHex = IoUtil.Sha256Hex(bounded);
                    if (imgHex != diskHex)
                        throw new InvalidOperationException($"{name} 内容校验不符: image={imgHex} disk={diskHex}");
                    partitions.Add(new PartitionResult(name, offset / Gpt.GptOffsets.Sector,
                        (offset + length) / Gpt.GptOffsets.Sector - 1, length, imgHex, diskHex, true));
                    sb.Append(name).Append('=').Append(imgHex, 0, 16).Append(' ');
                }
                return "全部一致: " + sb.ToString().TrimEnd();
            });

            if (isDisk)
            {
                run.Step("storage.refresh", () =>
                {
                    string detail = target.DiskHandle is not null && VolumeOps.UpdateProperties(target.DiskHandle, out string up)
                        ? up : "IOCTL_DISK_UPDATE_PROPERTIES 失败，交给 Update-HostStorageCache 补";
                    if (target.DiskHandle is not null && toolkitPartition > 0)
                    {
                        Gpt.GptEntry? tk = layout.FindByName(ToolkitName);
                        if (tk is not null)
                        {
                            bool seen = VolumeOps.WaitPartitionLength(target.DiskHandle, toolkitPartition,
                                tk.ByteLength(Gpt.GptOffsets.Sector), ctx.PartitionWaitSeconds * 1000, out string wait);
                            detail += "; " + wait;
                            if (!seen)
                                sink.Log("警告: Windows 暂未认到分区 " + toolkitPartition + " 的新长度；" +
                                        "Resize 步骤自带一次 Update-HostStorageCache 重试（PS:385 在这一步是直接失败）");
                        }
                    }
                    return detail;
                });

                run.Step("ntfs.extend", () =>
                {
                    if (!ctx.ExtendNtfs) return "跳过（ExtendNtfsFilesystem=false）";
                    if (target.DiskHandle is not null && toolkitPartition > 0)
                    {
                        Gpt.GptEntry? tk = layout.FindByName(ToolkitName);
                        if (tk is not null)
                        {
                            long spare = target.Length - (long)(tk.LastLba + 1UL) * Gpt.GptOffsets.Sector;
                            VolumeOps.GrowPartition(target.DiskHandle, toolkitPartition, Math.Max(spare, 0), out string gp);
                            sink.Log("  " + gp);
                        }
                    }
                    (bool ok, long volSize, string fs, char letter, string psLog) =
                        SystemTools.GrowPartitionAndVolume(ctx.DiskNumber, toolkitPartition, ctx.PartitionWaitSeconds);
                    sink.Log("  resize: " + psLog);
                    if (!ok)
                        throw new InvalidOperationException("NTFS 扩容失败（日志有 powershell 原样输出）。" +
                            "手工补救：磁盘管理里把 TOOLKIT 卷扩展到现场可用大小。");
                    double diskGiB = IoUtil.Gib(diskSize), volGiB = IoUtil.Gib(volSize);
                    if (volGiB < diskGiB - 1.2) // PS:419-420 的容量下限断言
                        throw new InvalidOperationException(
                            $"资料区容量偏小: {volGiB:F2} GiB (磁盘 {diskGiB:F2} GiB，要求 >= {diskGiB - 1.2:F2} GiB)");
                    return $"{fs} 卷已扩到 {volGiB:F2} GiB（磁盘 {diskGiB:F2} GiB）" +
                           (letter != '\0' ? " 盘符 " + letter + ":" : " 无盘符（GUID 路径仍可读）");
                });

                run.Step("content.spotcheck", () =>
                {
                    if (ctx.SkipContentVerify) return "跳过（SkipContentVerify）";
                    string[] expected = ["launcher.json", ".easyefi", "scripts", "docs", "entries", "payloads"];
                    return SpotCheckViaVolume(ctx, expected, sink, toolkitPartition);
                });
            }
            else
            {
                run.Skip("storage.refresh", "文件目标（自测）：Windows 存储栈不参与");
                run.Skip("ntfs.extend", "文件目标（自测）：跳过 Resize-Partition/Resize-Volume");
                run.Skip("content.spotcheck", "文件目标（自测）：无卷可抽查");
            }

            target.Flush();
            var done = new FlashStep("flash.done", StepStatus.Ok,
                $"{IoUtil.Human(written)} 已写入；备份 GPT 已迁至盘尾；分区校验 {partitions.Count} 项", TimeSpan.Zero);
            steps.Add(done);
            sink.Step(done);
            InstallerLog.Write("==== flash OK imageSha=" + imageSha + " ====");
            return new FlashReport(true, null, steps, imageSha, diskSize, partitions);
        }
        catch (OperationCanceledException)
        {
            string msg = $"已取消：写了 {IoUtil.Human(written)}/{IoUtil.Human(imageBytes)} 字节。" +
                         "盘处于半刷状态，按契约不做自动回滚 —— 请重插或再刷一次。";
            sink.Log("CANCELLED: " + msg);
            InstallerLog.Write("==== flash CANCELLED ====");
            return new FlashReport(false, msg, steps, imageSha, diskSize, partitions);
        }
        catch (StepRunner.Abort ab)
        {
            string msg = ab.Original.Message;
            if (written > 0 && written < imageBytes)
                msg += $"（已写 {IoUtil.Human(written)}/{IoUtil.Human(imageBytes)}，盘处于半刷状态，不做自动回滚）";
            sink.Log("FAILED(" + ab.StepName + "): " + msg);
            InstallerLog.Write("==== flash FAILED at " + ab.StepName + ": " + msg + " ====");
            return new FlashReport(false, msg, steps, imageSha, diskSize, partitions);
        }
        finally
        {
            opened?.Dispose();
        }
    }

    // ================= 辅助 =================

    private static Stream OpenSource(Ctx ctx)
    {
        if (ctx.Payload is not null)
        {
            Stream s = ctx.Payload.OpenDecompressed();
            // GZipStream 不可 seek，套一层 BufferedStream 也仍然不可 seek；
            // 需要回卷的地方一律重新 OpenDecompressed()，所以这里只做读缓冲。
            return s.CanSeek ? s : new BufferedStream(s, 1 << 20);
        }
        return new FileStream(ctx.ImagePath!, FileMode.Open, FileAccess.Read, FileShare.Read,
            IoUtil.HashBuf, FileOptions.SequentialScan);
    }

    private static byte[] Slice(byte[] src, int off, int len)
    {
        if (off < 0 || len < 0 || off + len > src.Length) throw new ArgumentException("切片越界");
        byte[] d = new byte[len];
        Array.Copy(src, off, d, 0, len);
        return d;
    }

    /// <summary>从前置缓存里按头里的 entryLba/numEntries/entrySize 现算分区数组位置并取出。</summary>
    private static byte[]? PeekEntries(byte[] peek)
    {
        if (peek.Length < Gpt.GptOffsets.Sector * 2) return null;
        ReadOnlySpan<byte> header = peek.AsSpan(Gpt.GptOffsets.Sector, Gpt.GptOffsets.Sector);
        // 只比前 8 字节：整扇区 GetString 会把后面的 NUL 也带进来，永远不等于 "EFI PART"
        if (Encoding.ASCII.GetString(header[..8]) != Gpt.GptOffsets.SignatureText) return null;
        ulong entryLba = BinaryPrimitives.ReadUInt64LittleEndian(header[Gpt.GptOffsets.PartitionEntryLba..]);
        uint num = BinaryPrimitives.ReadUInt32LittleEndian(header[Gpt.GptOffsets.NumberOfPartitionEntries..]);
        uint esz = BinaryPrimitives.ReadUInt32LittleEndian(header[Gpt.GptOffsets.SizeOfPartitionEntry..]);
        long start = (long)entryLba * Gpt.GptOffsets.Sector, need = (long)num * esz;
        if (start + need > peek.Length || need <= 0) return null;
        return Slice(peek, (int)start, (int)need);
    }

    private static void WriteAt(RawTarget target, long offset, byte[] data)
    {
        target.Io.Seek(offset, SeekOrigin.Begin);
        target.Io.Write(data, 0, data.Length);
    }

    /// <summary>独占打开 \\.\PhysicalDriveN（读写）。失败给出 win32 解释。</summary>
    private static bool TryOpenDisk(Ctx ctx, Sink sink, out RawTarget? target, out string how)
    {
        target = null;
        if (RawTarget.OpenDisk(ctx.DiskNumber, FileAccess.ReadWrite, out target, out int err))
        {
            how = "独占打开成功";
            return true;
        }
        sink.Log("  独占打开失败(" + Win32.DeviceIoctlErrorName(err) + ")，先刷一次存储缓存再试");
        SystemTools.Ps("try { Update-HostStorageCache -ErrorAction SilentlyContinue } catch {}", 60_000);
        if (RawTarget.OpenDisk(ctx.DiskNumber, FileAccess.ReadWrite, out target, out err))
        {
            how = "刷缓存后独占打开成功";
            return true;
        }
        how = Win32.DeviceIoctlErrorName(err);
        target = null;
        return false;
    }

    private static DiskInfo ResolveTarget(Ctx ctx, Sink sink)
    {
        // 从 Scan 里取，而不是让 Get 抛一个不带理由的异常 —— 被硬拒时 UI 要能显示"为什么"。
        foreach (DiskCandidate c in DiskScanner.Scan(ctx.Policy))
        {
            if (c.Disk.Number != ctx.DiskNumber) continue;
            sink.Log($"  target: #{c.Disk.Number} '{c.Disk.FriendlyName}' SN={c.Disk.SerialNumber ?? "-"} " +
                     $"bus={c.Disk.BusType} size={IoUtil.Human(c.Disk.Size)} style={c.Disk.Style} " +
                     $"boot={c.Disk.IsBoot} system={c.Disk.IsSystem} pagefile={c.Disk.HasPageFile} " +
                     $"readonly={c.Disk.IsReadOnly} offline={c.Disk.IsOffline}");
            foreach (VolumeBrief v in c.Disk.Volumes)
                sink.Log($"    volume {v.DriveLetter?.ToString(CultureInfo.InvariantCulture) ?? "-"} {v.FileSystem} {IoUtil.Human(v.Size)} {v.Name}");
            switch (c.Verdict.Level)
            {
                case AccessLevel.HardForbidden:
                    throw new InvalidOperationException("目标盘被永久拒绝：" + c.Verdict.Reason + "（没有任何绕过开关）");
                case AccessLevel.PolicyRejected:
                    throw new InvalidOperationException("目标盘不满足策略：" + c.Verdict.Reason);
            }
            return c.Disk;
        }
        throw new InvalidOperationException("枚举结果里没有 #" + ctx.DiskNumber.ToString(CultureInfo.InvariantCulture) +
            " 这块盘（已拔出？还是缺少管理员权限？）");
    }

    private static string SpotCheckViaVolume(Ctx ctx, string[] names, Sink sink, int partitionNumber)
    {
        VolumeInventory inv = VolumeInventory.Build();
        VolumeInventory.Entry? entry = null;
        foreach (VolumeInventory.Entry e in inv.ForDiskEntries(ctx.DiskNumber))
        {
            entry = e;
            if (e.FileSystem.Equals("NTFS", StringComparison.OrdinalIgnoreCase)) break;
        }
        if (entry is null)
            return "未能执行：找不到目标盘上的卷（分区号 " + partitionNumber.ToString(CultureInfo.InvariantCulture) + "）";

        string root = entry.GuidPath.EndsWith("\\", StringComparison.Ordinal) ? entry.GuidPath : entry.GuidPath + "\\";
        var notes = new List<string>();
        int found = 0;
        foreach (string n in names)
        {
            bool exists;
            try { exists = File.Exists(root + n) || Directory.Exists(root + n); }
            catch (Exception ex) { exists = false; notes.Add(n + " 检查异常 " + ex.GetType().Name); continue; }
            if (exists) found++;
            notes.Add((exists ? "OK " : "MISS ") + n);
        }
        string log = found + "/" + names.Length + " 命中: " + string.Join(", ", notes);
        sink.Log("  文件抽查(卷 GUID 路径): " + log);
        // 只告警不判失败：模板里该有哪些文件归 PAYLOAD 单元，硬失败会误伤。
        return log;
    }

    /// <summary>只暴露给定区间的只读流（分区级哈希用），不拥有底层句柄。</summary>
    private sealed class BoundedStream(Stream inner, long offset, long length) : Stream
    {
        private readonly Stream _inner = inner;
        private long _done;
        public override bool CanRead => true;
        public override bool CanSeek => false;
        public override bool CanWrite => false;
        public override long Length => length;
        public override long Position { get => offset + _done; set => throw new NotSupportedException(); }
        public override void Flush() { }

        public override int Read(byte[] buffer, int bufOff, int count)
        {
            if (_done >= length) return 0;
            _inner.Seek(offset + _done, SeekOrigin.Begin);
            int n = _inner.Read(buffer, bufOff, (int)Math.Min(count, length - _done));
            _done += n;
            return n;
        }

        public override long Seek(long o, SeekOrigin origin) => throw new NotSupportedException();
        public override void SetLength(long value) => throw new NotSupportedException();
        public override void Write(byte[] b, int o, int c) => throw new NotSupportedException();
    }
}

internal static class DiskInfoExt
{
    /// <summary>
    /// 扇区尺寸不在 DiskInfo 的契约字段里（签名不许擅自改），所以按盘号现取。
    /// 取不到时回 512 —— 之后 GPT 解析会拦住，不会因此误写。
    /// </summary>
    internal static int SectorSizeOf(this DiskInfo d)
    {
        string dev = @"\\.\PhysicalDrive" + d.Number.ToString(CultureInfo.InvariantCulture);
        SafeFileHandle? h = Win32.OpenPath(dev, Win32.GENERIC_READ, Win32.FILE_SHARE_READ | Win32.FILE_SHARE_WRITE, out _);
        if (h is null) return Gpt.GptOffsets.Sector;
        try
        {
            byte[] geo = new byte[64];
            if (Win32.Ioctl(h, Win32.IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, geo, out _) < 32) return Gpt.GptOffsets.Sector;
            int sector = (int)BinaryPrimitives.ReadUInt32LittleEndian(geo.AsSpan(20));
            return sector is > 0 and <= 65536 ? sector : Gpt.GptOffsets.Sector;
        }
        finally { h.Dispose(); }
    }
}

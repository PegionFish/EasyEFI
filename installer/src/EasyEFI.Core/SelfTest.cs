using System.Buffers.Binary;
using System.Globalization;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;

namespace EasyEFI.Core;

/// <summary>
/// 不需要真 U 盘的验收路径（CORE-API.md §SelfTest）。
/// 关键设计：写盘 / GPT 迁移 / 读回校验全部跑在"当盘用的临时文件"上，走的是 Flasher 的
/// 同一条 Execute 代码路径 —— 不是另写一份"能过测的简化版"。
/// 这里对物理盘只有只读枚举，绝不写任何盘。
/// </summary>
public static class SelfTest
{
    public static int Run(TextWriter log)
    {
        ArgumentNullException.ThrowIfNull(log);
        int pass = 0, fail = 0, skip = 0;
        string work = Path.Combine(Path.GetTempPath(), "easyefi-selftest-" + Guid.NewGuid().ToString("N")[..8]);
        Directory.CreateDirectory(work);
        var swTotal = System.Diagnostics.Stopwatch.StartNew();

        void Case(string name, Action body)
        {
            var sw = System.Diagnostics.Stopwatch.StartNew();
            try
            {
                body();
                sw.Stop();
                pass++;
                log.WriteLine("[ OK ] " + name + "  (" + sw.Elapsed.TotalSeconds.ToString("F2", CultureInfo.InvariantCulture) + "s)");
            }
            catch (SkipTest sk)
            {
                sw.Stop();
                skip++;
                log.WriteLine("[SKIP] " + name + "  — " + sk.Message);
            }
            catch (Exception ex)
            {
                sw.Stop();
                fail++;
                log.WriteLine("[FAIL] " + name + "  — " + ex.GetType().Name + ": " + ex.Message);
                if (ex.InnerException is not null) log.WriteLine("        inner: " + ex.InnerException.Message);
                string firstLine = (ex.StackTrace ?? "").Split('\n')[0].Trim();
                log.WriteLine("        at " + firstLine);
            }
        }

        log.WriteLine("EasyEFI.Core selftest @ " + DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture));
        log.WriteLine("工作目录: " + work + "（结束即删；全程不写任何物理盘）");

        // ---------- 1. CRC32 已知向量 + 与独立位算法对拍 ----------
        Case("gpt.crc32.vectors", () =>
        {
            Eq(Gpt.GptCrc32.Compute([]), 0x0000_0000u, "空串");
            Eq(Gpt.GptCrc32.Compute("a"u8), 0xE8B7_BE43u, "\"a\"");
            Eq(Gpt.GptCrc32.Compute("123456789"u8), 0xCBF4_3926u, "\"123456789\" 标准 check 值");
            Eq(Gpt.GptCrc32.Compute("The quick brown fox jumps over the lazy dog"u8), 0x414F_A339u, "经典整句");
            Eq(Gpt.GptCrc32.Compute([0x00]), 0xD202_EF8Du, "单个 0x00 字节");
            byte[] mixed = [0xAA, 0xBB, (byte)'1', (byte)'2', (byte)'3', (byte)'4',
                           (byte)'5', (byte)'6', (byte)'7', (byte)'8', (byte)'9', 0xCC];
            Eq(Gpt.GptCrc32.Compute(mixed, 2, 9), 0xCBF4_3926u, "带偏移的 123456789");
            Eq(Gpt.GptCrc32.Compute(mixed.AsSpan(2, 9)), 0xCBF4_3926u, "Span 重载同结果");

            // 查表实现 vs 逐位实现：GPT 的 CRC 一旦算错，固件会直接拒绝这份分区表，
            // 所以这里不靠记忆中的常量，而是用第二套实现交叉验证。
            var rnd = new Random(20261208);
            for (int len = 0; len < 40; len++)
            {
                byte[] buf = new byte[len];
                rnd.NextBytes(buf);
                Eq(Gpt.GptCrc32.Compute(buf), CrcBitwise(buf), "长度 " + len + " 的随机缓冲");
            }
            Eq(Gpt.GptCrc32.Compute(new byte[128]), CrcBitwise(new byte[128]), "128 个 0x00（GPT 空槽）");
            byte[] big = new byte[4096];
            rnd.NextBytes(big);
            Eq(Gpt.GptCrc32.Compute(big), CrcBitwise(big), "4 KiB 随机缓冲");
            Eq(Gpt.GptCrc32.Compute(big, 128, 2048), CrcBitwise(big.AsSpan(128, 2048)), "带偏移的 2 KiB 切片");
            True(Gpt.GptCrc32.Compute(new byte[128]) != 0, "全零的 CRC 不该是 0（否则空槽会被当有效数据）");
        });

        // ---------- 2. 一趟流式分区哈希 == 各区间独立哈希 ----------
        Case("hasher.region-split", () =>
        {
            byte[] blob = new byte[300_000];
            new Random(1234).NextBytes(blob);
            var spans = new List<(string, long, long)> { ("A", 512, 65_536), ("B", 70_000, 100_000), ("C", 200_000, 99_000) };
            using (var ms = new MemoryStream(blob))
            using (var h = new StreamHasher(spans))
            {
                byte[] chunk = new byte[8192];
                int n;
                while ((n = ms.Read(chunk, 0, chunk.Length)) > 0) h.Append(chunk, 0, n);
                Eq(h.FinishTotal(), Hex(SHA256.HashData(blob)), "总哈希");
                foreach ((string name, long off, long len) in spans)
                {
                    (long fed, string? hex, bool complete) = h.RegionResult(name);
                    True(complete, name + " 应喂满");
                    Eq(fed, len, name + " 喂入字节数");
                    Eq(hex!, Hex(SHA256.HashData(blob.AsSpan((int)off, (int)len))), name + " 区间哈希");
                }
            }
            // 区间起点不在缓冲区边界 / 只覆盖头几个字节
            using (var ms = new MemoryStream(blob))
            using (var h = new StreamHasher([("Edge", 0, 10), ("Tail", blob.Length - 33, 33)]))
            {
                byte[] big = new byte[4096];
                int n = ms.Read(big, 0, big.Length);
                h.Append(big, 0, n);
                h.FinishTotal();
                (long fedE, string? hexE, bool okE) = h.RegionResult("Edge");
                True(okE && fedE == 10 && hexE == Hex(SHA256.HashData(blob.AsSpan(0, 10))), "头部 10 字节区间算错");
                (long fedT, string? hexT, bool okT) = h.RegionResult("Tail");
                True(!okT, "只喂了 4096 字节却把尾部区间报成完整");
                Eq(fedT, 0, "尾部区间不应有喂入");
            }
        });

        // ---------- 3. 危险度分级真值表 ----------
        Case("access.decide", () =>
        {
            var usb = Make("USB", 32L << 30);
            True(DiskScanner.Decide(usb, new TargetPolicy()).Allowed, "普通 USB 应放行");
            True(DiskScanner.Decide(usb with { IsBoot = true }, new TargetPolicy()).Level == AccessLevel.HardForbidden, "IsBoot 应硬拒");
            True(DiskScanner.Decide(usb with { IsSystem = true }, new TargetPolicy()).Level == AccessLevel.HardForbidden, "IsSystem 应硬拒");
            True(DiskScanner.Decide(usb with { HasPageFile = true }, new TargetPolicy()).Level == AccessLevel.HardForbidden, "HasPageFile 应硬拒");
            True(DiskScanner.Decide(usb with { IsReadOnly = true }, new TargetPolicy()).Level == AccessLevel.HardForbidden, "只读应硬拒");
            True(DiskScanner.Decide(usb with { IsOffline = true }, new TargetPolicy()).Level == AccessLevel.HardForbidden, "离线应硬拒");
            True(DiskScanner.Decide(usb with { Size = 0 }, new TargetPolicy()).Level == AccessLevel.HardForbidden, "容量 0 应硬拒");

            // 放宽策略绝不能超过硬拒 —— "没有绕过开关"的实现层保证
            TargetPolicy loose = TargetPolicy.ForTesting(false, 1);
            foreach (var bad in new[] { usb with { IsBoot = true }, usb with { IsSystem = true }, usb with { HasPageFile = true } })
                True(DiskScanner.Decide(bad, loose).Level == AccessLevel.HardForbidden,
                    "放宽策略后仍须硬拒：" + (bad.IsBoot ? "IsBoot" : bad.IsSystem ? "IsSystem" : "HasPageFile"));

            var sata = Make("SATA", 256L << 30);
            Eq(DiskScanner.Decide(sata, new TargetPolicy()).Level, AccessLevel.PolicyRejected, "非 USB 默认策略应是 PolicyRejected（可放宽，非永久禁止）");
            True(DiskScanner.Decide(sata, loose).Allowed, "显式放宽后非 USB 可用（开发自测路径）");
            Eq(DiskScanner.Decide(Make("USB", 900L << 20), new TargetPolicy()).Level, AccessLevel.PolicyRejected, "低于容量下限应 PolicyRejected");
            True(DiskScanner.Decide(Make("SD", 16L << 30), new TargetPolicy()).Allowed, "SD（读卡器）按可移动介质放行");
            True(Make("USB", 1L << 30).Volumes.Count == 0, "样例盘不带卷");
        });

        // ---------- 3b. 页面文件归属分类（纯函数）----------
        Case("access.pagefile-classify", () =>
        {
            // 假的"盘符 → 物理盘"映射：C:=0 D:=1，其他查不到
            int Map(string letter) => letter.ToUpperInvariant() switch
            {
                "C:" => 0,
                "D:" => 1,
                _ => -1,
            };
            const int sys = 0;

            PageFiles.Classification c1 = PageFiles.Classify([@"C:\pagefile.sys 8192 16384"], [], Map, sys);
            True(!c1.Unknown, "盘符形式能映射时不该判不准: " + c1.Detail);
            True(c1.Disks.ContainsKey(0), "应把 0 号盘标为页面文件盘");
            Eq(c1.Disks.Count, 1, "命中盘数");

            PageFiles.Classification c2 = PageFiles.Classify([@"\??\D:\pagefile.sys 0 0"], [], Map, sys);
            True(!c2.Unknown && c2.Disks.ContainsKey(1), "\\??\\ 前缀应被剥掉并映射到 1 号盘: " + c2.Detail);

            // "?:\pagefile.sys" 与 \SystemRoot\ 都指系统卷
            PageFiles.Classification c3 = PageFiles.Classify([@"?:\pagefile.sys 0 8192"], [], Map, sys);
            True(!c3.Unknown && c3.Disks.ContainsKey(0), "?: 占位应落到系统盘: " + c3.Detail);
            PageFiles.Classification c4 = PageFiles.Classify([@"\SystemRoot\pagefile.sys 0 0"], [], Map, sys);
            True(!c4.Unknown && c4.Disks.ContainsKey(0), @"\SystemRoot 应落到系统盘: " + c4.Detail);

            // 盘符形式但那个盘符没挂 / 映射不到 → 判不准（宁可全拒）
            PageFiles.Classification c5 = PageFiles.Classify([@"Z:\pagefile.sys 0 0"], [], Map, sys);
            True(c5.Unknown, "映射不到的盘符形式必须判不准: " + c5.Detail);

            // 只有设备路径形式 → 判不准
            PageFiles.Classification c6 = PageFiles.Classify([], [@"\Device\HarddiskVolume3\pagefile.sys"], Map, sys);
            True(c6.Unknown, @"只有 \Device 形式时无法定位，必须判不准: " + c6.Detail);

            // 关键回归：盘符形式已映射成功时，ExistingPageFiles 的设备路径不该把整盘列表拖进"判不准"
            //（旧实现就是死在这里：正常配置的机器会拒绝一切盘，安装器直接不可用）
            PageFiles.Classification c7 = PageFiles.Classify(
                [@"C:\pagefile.sys 8192 16384"],
                [@"\Device\HarddiskVolume3\pagefile.sys"], Map, sys);
            True(!c7.Unknown, "设备路径补充项不该推翻已成功的盘符映射: " + c7.Detail);
            True(c7.Disks.ContainsKey(0), "c7 仍应标出 0 号盘");

            // 完全没配页面文件 → 不判不准，也不标任何盘
            PageFiles.Classification c8 = PageFiles.Classify([], [], Map, sys);
            True(!c8.Unknown && c8.Disks.Count == 0, "空配置应放行: " + c8.Detail);

            // 怪格式按最坏情况处理
            PageFiles.Classification c9 = PageFiles.Classify(["garbage"], [], Map, sys);
            True(c9.Unknown, "看不懂的条目必须按最坏情况: " + c9.Detail);
            PageFiles.Classification c10 = PageFiles.Classify(["   "], [], Map, sys);
            True(!c10.Unknown && c10.Disks.Count == 0, "空白条目应被忽略");
        });

        // ---------- 4. 合成 GPT 解析 ----------
        var spec = SynthImage.Build(Path.Combine(work, "synth.img"), 512, 2048);
        string imgPath = spec.Path;
        Case("gpt.synth.parse", () =>
        {
            using var fs = new FileStream(imgPath, FileMode.Open, FileAccess.Read, FileShare.Read);
            Gpt.GptLayout lay = Gpt.GptLayout.Read(fs, Gpt.GptOffsets.Sector, Gpt.GptOffsets.Sector);
            Eq(lay.SignatureText, "EFI PART", "签名");
            Eq((int)lay.Revision, unchecked((int)GptOffsetsLocal.RevisionValue), "修订号");
            Eq(lay.HeaderSizeField, 92, "HeaderSize 字段（@12；CORE-API.md 写的 @64 是 DiskGUID 内部）");
            Eq((int)lay.MyLba, 1, "MyLBA");
            Eq((int)lay.NumberOfPartitionEntries, (int)spec.NumEntries, "分区项数");
            Eq((int)lay.SizeOfPartitionEntry, (int)spec.EntrySize, "分区项大小");
            Eq((int)lay.FirstUsableLba, 8, "FirstUsableLBA");
            Eq(lay.LastUsableLba, spec.ImageLastUsable, "LastUsableLBA");
            Eq((int)lay.PartitionEntryLba, 2, "PartitionEntryLBA");
            True(lay.MasterHeaderCrcOk(), "主头 CRC");
            True(lay.EntriesCrcOk(), "分区数组 CRC");
            Eq(lay.Entries.Count, 3, "已使用分区数（末项是空槽）");
            Eq(lay.Entries[0].Name, "BOOTX64", "第 1 分区名");
            Eq(lay.Entries[1].Name, "BOOTAA64", "第 2 分区名");
            Eq(lay.Entries[2].Name, "TOOLKIT", "第 3 分区名");
            True(lay.Entries[0].IsEfiSystemPartition, "BOOTX64 应为 ESP 类型 GUID");
            Eq((int)lay.Entries[2].Index, 2, "TOOLKIT 表下标（→ Windows 分区号 3）");
            Eq(lay.Entries[2].LastLba, spec.ImageLastUsable, "TOOLKIT 原本止于镜像 lastUsable");
            True(lay.DiskGuid == spec.DiskGuid, "DiskGUID 回读不符");
            Eq((int)lay.Entries[1].FirstLba - (int)lay.Entries[0].LastLba, 1, "分区紧邻排布");
            Eq(lay.Entries[0].Attributes, 0x1000UL, "Attributes 字段位置对得上");

            // 模板自带的镜像内备份头也要能独立解析
            Gpt.GptLayout bak = Gpt.GptLayout.Read(fs, (long)spec.ImageBackupHeaderLba * Gpt.GptOffsets.Sector, Gpt.GptOffsets.Sector);
            True(bak.IsBackupHeader, "该位置应被识别为备份头");
            Eq(bak.MyLba, spec.ImageBackupHeaderLba, "镜像内备份 MyLBA");
            Eq(bak.AlternateLba, 1UL, "镜像内备份应指回主头");
            True(bak.MasterHeaderCrcOk() && bak.EntriesCrcOk(), "镜像内备份 CRC");
            Eq(bak.Entries.Count, 3, "主/备份已用分区数不符");
        });

        // ---------- 5. 损坏必须被发现 ----------
        Case("gpt.corruption.detected", () =>
        {
            byte[] image = File.ReadAllBytes(imgPath);
            // a) 改头 CRC 字段
            byte[] a = (byte[])image.Clone();
            a[Gpt.GptOffsets.Sector + Gpt.GptOffsets.HeaderCrc32] ^= 0xFF;
            ThrowsAny(() => Gpt.GptLayout.ReadFromBytes(Slice(a, Gpt.GptOffsets.Sector, Gpt.GptOffsets.Sector),
                Slice(a, 2 * Gpt.GptOffsets.Sector, (int)(spec.NumEntries * spec.EntrySize)), Gpt.GptOffsets.Sector),
                "主头 CRC 被改坏却没报错");

            // b) 改分区数组一个字节（头 CRC 仍合法，只有数组 CRC 不符）
            byte[] b2 = (byte[])image.Clone();
            b2[2 * Gpt.GptOffsets.Sector + 40] ^= 0x01;
            ThrowsAny(() => Gpt.GptLayout.ReadFromBytes(Slice(b2, Gpt.GptOffsets.Sector, Gpt.GptOffsets.Sector),
                Slice(b2, 2 * Gpt.GptOffsets.Sector, (int)(spec.NumEntries * spec.EntrySize)), Gpt.GptOffsets.Sector),
                "分区数组 CRC 不符却没报错");

            // c) 签名不符
            byte[] c = (byte[])image.Clone();
            c[Gpt.GptOffsets.Sector] = (byte)'X';
            ThrowsAny(() => Gpt.GptLayout.ReadFromBytes(Slice(c, Gpt.GptOffsets.Sector, Gpt.GptOffsets.Sector),
                Slice(c, 2 * Gpt.GptOffsets.Sector, (int)(spec.NumEntries * spec.EntrySize)), Gpt.GptOffsets.Sector),
                "签名错误却没报错");

            // d) 头 CRC 正确、数组 CRC 正确，但分区越过 lastUsable —— 结构自检必须拦住
            byte[] d = (byte[])image.Clone();
            int toolkitOff = 2 * Gpt.GptOffsets.Sector + 2 * (int)spec.EntrySize;
            BinaryPrimitives.WriteUInt64LittleEndian(d.AsSpan(toolkitOff + Gpt.GptOffsets.EntryLastLba), 400000UL);
            uint newCrc = Gpt.GptCrc32.Compute(d.AsSpan(2 * Gpt.GptOffsets.Sector, (int)(spec.NumEntries * spec.EntrySize)).ToArray());
            BinaryPrimitives.WriteUInt32LittleEndian(d.AsSpan(Gpt.GptOffsets.Sector + Gpt.GptOffsets.PartitionEntryArrayCrc32), newCrc);
            BinaryPrimitives.WriteUInt32LittleEndian(d.AsSpan(Gpt.GptOffsets.Sector + Gpt.GptOffsets.HeaderCrc32), 0);
            BinaryPrimitives.WriteUInt32LittleEndian(d.AsSpan(Gpt.GptOffsets.Sector + Gpt.GptOffsets.HeaderCrc32),
                Gpt.GptCrc32.Compute(d, Gpt.GptOffsets.Sector, 92));
            ThrowsAny(() => Gpt.GptLayout.ReadFromBytes(Slice(d, Gpt.GptOffsets.Sector, Gpt.GptOffsets.Sector),
                Slice(d, 2 * Gpt.GptOffsets.Sector, (int)(spec.NumEntries * spec.EntrySize)), Gpt.GptOffsets.Sector),
                "分区 LastLba 越过 lastUsable 却没报错");

            // e) 整份 GPT 全零（没刷过的新盘）必须被拒
            ThrowsAny(() => Gpt.GptLayout.ReadFromBytes(new byte[512], new byte[512], 512), "全零扇区被当成合法 GPT");

            // f) 分区区间倒挂（first > last）但 CRC 全对 —— 也要拦
            byte[] f = (byte[])image.Clone();
            BinaryPrimitives.WriteUInt64LittleEndian(f.AsSpan(toolkitOff + Gpt.GptOffsets.EntryFirstLba), 470UL);
            BinaryPrimitives.WriteUInt64LittleEndian(f.AsSpan(toolkitOff + Gpt.GptOffsets.EntryLastLba), 200UL);
            uint crcF = Gpt.GptCrc32.Compute(f.AsSpan(2 * Gpt.GptOffsets.Sector, (int)(spec.NumEntries * spec.EntrySize)).ToArray());
            BinaryPrimitives.WriteUInt32LittleEndian(f.AsSpan(Gpt.GptOffsets.Sector + Gpt.GptOffsets.PartitionEntryArrayCrc32), crcF);
            BinaryPrimitives.WriteUInt32LittleEndian(f.AsSpan(Gpt.GptOffsets.Sector + Gpt.GptOffsets.HeaderCrc32), 0);
            BinaryPrimitives.WriteUInt32LittleEndian(f.AsSpan(Gpt.GptOffsets.Sector + Gpt.GptOffsets.HeaderCrc32),
                Gpt.GptCrc32.Compute(f, Gpt.GptOffsets.Sector, 92));
            ThrowsAny(() => Gpt.GptLayout.ReadFromBytes(Slice(f, Gpt.GptOffsets.Sector, Gpt.GptOffsets.Sector),
                Slice(f, 2 * Gpt.GptOffsets.Sector, (int)(spec.NumEntries * spec.EntrySize)), Gpt.GptOffsets.Sector),
                "分区区间倒挂却没报错");
        });

        // ---------- 6. 改 TOOLKIT 结束 LBA + 迁备份 + 重算 CRC（纯字节层）----------
        Case("gpt.grow-and-relocate.inmemory", () =>
        {
            using var fs = new FileStream(imgPath, FileMode.Open, FileAccess.Read, FileShare.Read);
            Gpt.GptLayout lay = Gpt.GptLayout.Read(fs, 512, 512);
            ulong diskSectors = spec.DiskSectors;

            Gpt.GptLayout.GrowResult g = lay.GrowPartition("TOOLKIT", diskSectors - 34UL);
            True(g.Changed, "应发生扩容");
            Eq(g.OldLastLba, spec.ImageLastUsable, "旧结束 LBA");
            Eq(g.NewLastLba, diskSectors - 34UL, "新结束 LBA");
            Eq(g.GainedBytes, (long)(diskSectors - 34UL - spec.ImageLastUsable) * 512L, "净增字节");
            Eq(BinaryPrimitives.ReadUInt32LittleEndian(lay.HeaderSector.AsSpan(Gpt.GptOffsets.PartitionEntryArrayCrc32)),
                Gpt.GptCrc32.Compute(lay.EntryBlob), "扩容后头里的数组 CRC 必须已重算");
            // 幂等：再要求扩到同一位置应报"没变化"
            Gpt.GptLayout.GrowResult g2 = lay.GrowPartition("TOOLKIT", diskSectors - 34UL);
            True(!g2.Changed, "重复扩容应报无变化");

            Gpt.GptLayout.BackupPlan plan = lay.PrepareBackupAtDiskEnd(diskSectors);
            Eq(plan.BackupHeaderLba, diskSectors - 1, "备份头 LBA");
            Eq(plan.BackupEntryLba, diskSectors - 33, "备份数组 LBA");
            Eq(plan.LastUsableLba, diskSectors - 34, "lastUsable");
            Eq(plan.BackupHeaderOffset, (long)(diskSectors - 1) * 512L, "备份头字节偏移");
            // 备份头独立校验（含 CRC 与结构自检）
            Gpt.GptLayout bak = Gpt.GptLayout.ReadFromBytes(plan.BackupHeaderSector, lay.EntryBlob, 512);
            True(bak.MasterHeaderCrcOk(), "备份头 CRC 自检未过");
            True(bak.EntriesCrcOk(), "备份头声明的数组 CRC 与实际数组不符");
            Eq(bak.MyLba, plan.BackupHeaderLba, "备份头 MyLBA");
            Eq(bak.AlternateLba, 1UL, "备份头 AlternateLBA 应指回主头 1");
            Eq(bak.PartitionEntryLba, plan.BackupEntryLba, "备份头里的数组位置");
            Eq(bak.FindByName("TOOLKIT")!.LastLba, plan.LastUsableLba, "备份数组里的 TOOLKIT 结束 LBA");
            Eq(BinaryPrimitives.ReadUInt64LittleEndian(lay.HeaderSector.AsSpan(Gpt.GptOffsets.AlternateLba)),
                plan.BackupHeaderLba, "主头 AlternateLBA 未指向新备份位置");
            Eq(BinaryPrimitives.ReadUInt64LittleEndian(lay.HeaderSector.AsSpan(Gpt.GptOffsets.LastUsableLba)),
                plan.LastUsableLba, "主头 LastUsableLBA 未更新");
            True(lay.MasterHeaderCrcOk(), "改写后的主头 CRC 不自洽");
            Eq(lay.CloneReparsed().Entries.Count, 3, "改写后重解析分区数变了");

            // 拒绝越界扩容：不许吃掉别的分区
            using var fs2 = new FileStream(imgPath, FileMode.Open, FileAccess.Read, FileShare.Read);
            Gpt.GptLayout other = Gpt.GptLayout.Read(fs2, 512, 512);
            ThrowsAny(() => other.GrowPartition("BOOTX64", other.Entries[2].FirstLba + 5UL),
                "把 BOOTX64 扩进 TOOLKIT 却没被拒");
            // 不存在的分区名要报错而不是静默
            ThrowsAny(() => other.GrowPartition("NOPE", 100UL), "扩一个不存在的分区却没报错");
        });

        // ---------- 7. 整条写路径跑在"当盘用的文件"上 ----------
        string diskFile = Path.Combine(work, "fake-disk.bin");
        Case("flash.file-target.full-pipeline", () =>
        {
            var obs = new CollectObserver();
            FlashReport rep = Flasher.RunToFile(imgPath, diskFile, spec.DiskBytes, obs, CancellationToken.None);
            True(rep.Ok, "刷写失败: " + rep.Failure);
            Eq(rep.Failure, null, "Ok=true 时 Failure 必须是 null");
            Eq(rep.ImageSha256, spec.ImageSha256, "报告里的镜像 SHA 与源文件不符");
            Eq(rep.DiskSize, spec.DiskBytes, "报告容量");
            Eq(rep.Partitions.Count, 3, "分区校验项数");
            foreach (PartitionResult p in rep.Partitions)
            {
                True(p.Matched, p.Name + " 哈希不符: image=" + p.ImageHash + " disk=" + p.DiskHash);
                Eq(p.ImageHash!, p.DiskHash!, p.Name + " 镜像/目标两侧哈希");
                True(p.Bytes > 0, p.Name + " 字节数为 0");
                Eq(p.LastLba - p.FirstLba + 1, p.Bytes / 512, p.Name + " LBA 区间与字节数不符");
            }
            foreach (FlashStep s in rep.Steps)
                True(s.Status is not (StepStatus.Pending or StepStatus.Running), "步骤 " + s.Name + " 状态未收尾: " + s.Status);
            True(rep.Steps.Any(s => s.Name == "gpt.relocate" && s.Status == StepStatus.Ok), "没有成功的 gpt.relocate 步骤");
            True(rep.Steps.Any(s => s.Name == "partition.hash" && s.Status == StepStatus.Ok), "没有成功的 partition.hash 步骤");
            True(rep.Steps.All(s => s.Name != "ntfs.extend" || s.Status == StepStatus.Skipped), "文件目标不该执行 ntfs.extend");
            True(rep.Steps.Any(s => s.Name == "gpt.relocate" && (s.Detail ?? "").Contains("备份头@LBA", StringComparison.Ordinal)),
                "gpt.relocate 步骤详情里没有备份头落点");
            True(rep.Steps.Any(s => s.Name == "gpt.relocate" && (s.Detail ?? "").Contains("结束 LBA", StringComparison.Ordinal)),
                "gpt.relocate 步骤详情里没有 TOOLKIT 扩容量");
            True(obs.MaxBytes == spec.ImageBytes, "进度回调终值不等于镜像长度: " + obs.MaxBytes);

            byte[] disk = File.ReadAllBytes(diskFile);
            byte[] image = File.ReadAllBytes(imgPath);
            using (var df = new FileStream(diskFile, FileMode.Open, FileAccess.Read, FileShare.Read))
            {
                Gpt.GptLayout m = Gpt.GptLayout.Read(df, 512, 512);
                Gpt.GptLayout b = Gpt.GptLayout.Read(df, (long)spec.DiskBackupHeaderLba * 512L, 512);
                Eq(m.AlternateLba, spec.DiskBackupHeaderLba, "盘上主头 AlternateLBA");
                Eq(m.LastUsableLba, spec.DiskLastUsable, "盘上主头 LastUsableLBA");
                Eq(b.MyLba, spec.DiskBackupHeaderLba, "盘上备份 MyLBA");
                Eq(b.PartitionEntryLba, spec.DiskBackupEntryLba, "盘上备份数组 LBA");
                True(m.EntriesCrcOk() && b.EntriesCrcOk(), "盘上主/备份数组 CRC 不符");
                Eq(m.FindByName("TOOLKIT")!.LastLba, spec.DiskLastUsable, "TOOLKIT 没扩到盘尾");
                Eq(b.FindByName("TOOLKIT")!.LastLba, spec.DiskLastUsable, "备份数组里的 TOOLKIT 与主表不一致");
                True(m.DiskGuid == b.DiskGuid, "主/备份 DiskGUID 不一致");
                Eq(m.Entries.Count, 3, "盘上主表已用分区数");
                // 迁移后主头必须指向盘尾，而不是模板里那个镜像内备份
                True(m.AlternateLba > spec.ImageBackupHeaderLba, "主头 AlternateLBA 仍指向模板内的旧备份位置");
            }
            int entriesLen = (int)(spec.NumEntries * spec.EntrySize);
            // 不误伤断言：除故意重写的主头(LBA1)/主数组(LBA2)，镜像区间必须逐字节相同
            AssertRangeIdentical(disk, image, 0, Gpt.GptOffsets.Sector, "LBA0 保护性 MBR");
            AssertRangeIdentical(disk, image, 3 * Gpt.GptOffsets.Sector, spec.ImageBytes, "镜像内容区");
            // 镜像尾之外必须全零，只有新写的备份 GPT 两处例外
            AssertAllZero(disk, spec.ImageBytes, (long)spec.DiskBackupEntryLba * 512L, "备份数组之前的空闲区");
            AssertAllZero(disk, (long)spec.DiskBackupEntryLba * 512L + entriesLen, (long)spec.DiskBackupHeaderLba * 512L, "备份数组与备份头之间");
            AssertAllZero(disk, (long)spec.DiskBackupHeaderLba * 512L + 512L, disk.LongLength, "备份头之后");
        });

        // ---------- 8. 不迁备份 / 不扩分区时也要自洽 ----------
        Case("flash.file-target.no-relocate", () =>
        {
            string bare = Path.Combine(work, "fake-bare.bin");
            var obs = new CollectObserver();
            FlashReport rep = Flasher.RunToFile(imgPath, bare, spec.DiskBytes, obs, CancellationToken.None,
                growToolkit: false, writeBackup: false);
            True(rep.Ok, "不迁备份的刷法失败: " + rep.Failure);
            True(rep.Steps.Any(s => s.Name == "gpt.verify" && s.Status == StepStatus.Ok), "gpt.verify 没跑");
            using var df = new FileStream(bare, FileMode.Open, FileAccess.Read, FileShare.Read);
            Gpt.GptLayout m = Gpt.GptLayout.Read(df, 512, 512);
            Eq(m.FindByName("TOOLKIT")!.LastLba, spec.ImageLastUsable, "GrowToolkit=false 时 TOOLKIT 不该被改");
            Eq(m.AlternateLba, spec.ImageBackupHeaderLba, "WriteBackup=false 时主头不该被改");
            AssertAllZero(File.ReadAllBytes(bare), spec.ImageBytes, new FileInfo(bare).Length, "未迁备份时镜像尾之后应全零");
        });

        // ---------- 9. 写到一半被取消：如实报告，不裸异常，也不假装成功 ----------
        Case("flash.cancel.midway", () =>
        {
            // 需要镜像 > 8 MiB 写块，才能验到"块与块之间"的取消点
            var big = SynthImage.Build(Path.Combine(work, "big.img"), 8192 * 3, 8192 * 4);   // 12 MiB 镜像 / 16 MiB 盘
            string target = Path.Combine(work, "fake-cancel.bin");
            using var cts = new CancellationTokenSource();
            var payload = new CancellingPayload(Path.Combine(work, "big.img"), big.ImageBytes, big.ImageSha256, 5 << 20, cts);
            var obs = new CollectObserver();
            FlashReport rep = Flasher.RunPayloadToFile(payload, target, big.DiskBytes, obs, cts.Token);

            True(!rep.Ok, "取消后不该报成功");
            True(rep.Failure is not null, "失败却没写原因");
            True(rep.Failure!.Contains("取消", StringComparison.Ordinal), "失败原因没说是取消: " + rep.Failure);
            True(rep.Failure!.Contains("半刷", StringComparison.Ordinal), "失败原因没写清半刷状态: " + rep.Failure);
            True(rep.Steps.Any(s => s.Status == StepStatus.Failed && s.Name == "image.write"), "没有 Failed 的 image.write 步骤");
            True(obs.Logs.Exists(l => l.Contains("CANCELLED", StringComparison.Ordinal)), "日志里找不到取消痕迹");
            True(rep.DiskSize == big.DiskBytes, "报告容量不符");
            True(rep.Partitions.Count == 0, "取消后不该有分区校验结果");
            True(new FileInfo(target).Length == big.DiskBytes, "取消不该改变目标长度");
            FlashStep? w = rep.Steps.FirstOrDefault(s => s.Name == "image.write");
            True(w is not null && w.Elapsed >= TimeSpan.Zero, "image.write 步骤缺失");
            True(obs.MaxBytes > 0 && obs.MaxBytes < big.ImageBytes, "进度回调未体现半途: " + obs.MaxBytes + "/" + big.ImageBytes);
        });

        // ---------- 10. 拒绝发生在写盘之前 ----------
        Case("flash.refuses-before-writing", () =>
        {
            var obs = new CollectObserver();
            // 不存在的盘号：身份阶段就失败，绝不能进入 image.write
            FlashReport rep = Flasher.Run(new FlashRequest(0x7FFFFE, imgPath, null), obs, CancellationToken.None);
            True(!rep.Ok, "不存在的盘号却报成功");
            True(rep.Failure is not null && rep.Failure.Length > 0, "失败却没写原因");
            True(rep.Steps.Any(s => s.Status == StepStatus.Failed), "应当有 Failed 步骤");
            True(!rep.Steps.Any(s => s.Name == "image.write"), "身份校验未过却进入了写盘步骤");
            True(!rep.Steps.Any(s => s.Name == "disk.unlock"), "身份校验未过却进入了卸盘占用步骤");

            // ImagePath 与 Payload 都没给 / 都给了 —— 都必须拒
            FlashReport both = Flasher.Run(new FlashRequest(0x7FFFFE, imgPath, new FilePayload(imgPath)), obs, CancellationToken.None);
            True(!both.Ok, "同时给 ImagePath 和 Payload 却报成功");
            FlashReport none = Flasher.Run(new FlashRequest(0x7FFFFE, null, null), obs, CancellationToken.None);
            True(!none.Ok, "两个来源都给空却报成功");

            // 系统盘即使被点名也必须是 HardForbidden（本机真实盘，只读校验，绝不写）
            try
            {
                IReadOnlyList<DiskCandidate> all = DiskScanner.Scan(TargetPolicy.ForTesting(false, 1));
                foreach (DiskCandidate c in all)
                {
                    if (!(c.Disk.IsSystem || c.Disk.IsBoot || c.Disk.HasPageFile)) continue;
                    True(c.Verdict.Level == AccessLevel.HardForbidden,
                        "盘 #" + c.Disk.Number + " 带系统标记却未被永久拒绝");
                    FlashReport r2 = Flasher.Run(new FlashRequest(c.Disk.Number, imgPath, null), obs, CancellationToken.None);
                    True(!r2.Ok, "盘 #" + c.Disk.Number + " 带系统标记却能刷写！");
                    True(!r2.Steps.Any(s => s.Name == "image.write"), "系统盘竟然进入了写盘步骤");
                }
            }
            catch (Exception ex) when (ex is not AssertFail)
            {
                log.WriteLine("        （本机盘枚举不可用，跳过系统盘实盘断言: " + ex.Message + "）");
            }
        });

        // ---------- 11. gzip payload 往返 ----------
        Case("payload.gzip.roundtrip", () =>
        {
            string gz = Path.Combine(work, "payload.img.gz");
            byte[] image = File.ReadAllBytes(imgPath);
            using (var fo = File.Create(gz))
            using (var gzs = new GZipStream(fo, CompressionLevel.Fastest, leaveOpen: false))
            {
                gzs.Write(image, 0, image.Length);
            }
            True(new FileInfo(gz).Length < image.Length, "含大量零块的镜像 gzip 竟压不小，源数据可疑");

            var p = new FilePayload(gz);
            Eq(p.UncompressedLength, image.LongLength, "解压长度");
            Eq(p.UncompressedSha256, spec.ImageSha256, "解压 SHA-256");
            True(p.IsCompressed, "魔数识别 gzip 失败");
            Eq(Hex(SHA256.HashData(ToBytes(p.OpenDecompressed()))), spec.ImageSha256, "二次 OpenDecompressed 结果不稳定");
            Eq(p.DeclaredLength, 0, "无清单时不该有声明长度");
            True(p.DeclaredSha256 is null, "无清单时不该有声明 SHA");

            var raw = new FilePayload(imgPath);
            Eq(raw.UncompressedLength, image.LongLength, "裸镜像长度");
            Eq(raw.UncompressedSha256, spec.ImageSha256, "裸镜像 SHA");
            True(!raw.IsCompressed, "裸镜像不该被当 gzip");
            Eq(raw.InspectGpt().Entries.Count, 3, "FilePayload.InspectGpt 解析分区数不符");

            // 清单往返 + 严格校验
            var man = new PayloadManifest(image.LongLength, spec.ImageSha256, "gzip", "2026-12-08T00:00:00Z", "3cc1523");
            PayloadManifest back = PayloadManifest.FromJson(man.ToJson());
            Eq(back.ImageBytes, man.ImageBytes, "清单 imageBytes");
            Eq(back.Sha256, man.Sha256, "清单 sha256");
            Eq(back.Compressed, man.Compressed, "清单 compressed");
            Eq(back.Git, man.Git, "清单 git");
            Eq(back.BuiltAt, man.BuiltAt, "清单 builtAt");
            ThrowsAny(() => PayloadManifest.FromJson("""{"imageBytes":1,"sha256":"0000000000000000000000000000000000000000000000000000000000000000","compressed":"zstd","builtAt":"","git":""}"""),
                "非 gzip 的清单没被拒");
            ThrowsAny(() => PayloadManifest.FromJson("""{"sha256":"x","compressed":"gzip"}"""), "缺 imageBytes 的清单没被拒");
            ThrowsAny(() => PayloadManifest.FromJson("""{"imageBytes":100,"sha256":"short","compressed":"gzip"}"""), "sha256 长度不对的清单没被拒");
            ThrowsAny(() => PayloadManifest.FromJson("not json"), "非法 JSON 没被拒");

            // 用户只给 payload-manifest.json 也要能找到同目录镜像（APP 的"选已有镜像"入口）
            string manPath = Path.Combine(work, "payload-manifest.json");
            File.WriteAllText(manPath, man.ToJson());
            File.Copy(imgPath, Path.Combine(work, "easyefi-integrated.img"), overwrite: true);
            var viaManifest = new FilePayload(manPath);
            Eq(viaManifest.UncompressedSha256, spec.ImageSha256, "按清单选图后 SHA 不符");
            Eq(viaManifest.DeclaredSha256!, spec.ImageSha256, "按清单选图后声明 SHA 未生效");
            True(viaManifest.Name.EndsWith(".img", StringComparison.Ordinal), "按清单选到的不是镜像文件: " + viaManifest.Name);

            // 内嵌资源缺失时给可行动的错误信息，而不是 NullReferenceException
            bool probed = EmbeddedPayload.TryProbe(typeof(SelfTest).Assembly, out string probeDetail);
            if (!probed)
            {
                True(probeDetail.Contains("EasyEFI.payload", StringComparison.Ordinal),
                    "缺资源时的提示没告诉用户找哪个 LogicalName: " + probeDetail);
                ThrowsAny(() => EmbeddedPayload.FromAssembly(typeof(SelfTest).Assembly), "Core 里没有内嵌资源却成功了");
                log.WriteLine("        （本程序集无内嵌 payload，嵌入式来源只验了失败路径）");
            }
            True(EmbeddedPayload.ImageResource == "EasyEFI.payload.img.gz", "嵌入资源名与 APP 侧约定不符");
            True(EmbeddedPayload.ManifestResource == "EasyEFI.payload.manifest.json", "清单资源名与 APP 侧约定不符");
        });

        // ---------- 12b. 不依赖管理员的卷→物理盘映射链自检 ----------
        Case("scan.volume-inventory", () =>
        {
            VolumeInventory inv = VolumeInventory.Build();
            True(inv.Entries.Count > 0, "一个卷都没枚举到 —— FindFirstVolume 不需要管理员，失败说明卷枚举链路有问题");
            (bool admin, _) = Elevation.Check();
            string sys = Environment.GetEnvironmentVariable("SystemDrive") ?? "C:";
            int disk = inv.DiskOfDriveLetter(sys);
            if (disk < 0)
            {
                if (admin) throw new AssertFail($"{sys} 没能映射到物理盘 —— IsSystem 判定不可信，系统盘保护形同虚设");
                log.WriteLine("        （非管理员：卷→盘映射拿不到结果，提权后由 scan.readonly 项硬校验）");
            }
            else
            {
                log.WriteLine($"        {sys} → 物理盘 #{disk.ToString(CultureInfo.InvariantCulture)}；卷总数 {inv.Entries.Count}");
            }
            (Dictionary<int, string> pfDisks, bool pfUnknown, string pfDetail) = PageFiles.Resolve(inv);
            True(pfDisks.Count > 0 || pfUnknown || pfDetail.Contains("没有配置", StringComparison.Ordinal),
                "页面文件解析既没拿到盘、也没标 unknown、也不是「没有配置」: " + pfDetail);
            log.WriteLine("        页面文件: " + pfDetail + "（unknown=" + pfUnknown + "，命中盘 " + pfDisks.Count + " 块）");
            if (pfUnknown && !admin)
                log.WriteLine("        注意: unknown=true 时所有盘按 HasPageFile 硬拒 —— 提权运行可消除该保守分支");
            int ntfs = 0, fat = 0;
            foreach (VolumeInventory.Entry e in inv.Entries)
            {
                if (e.FileSystem.Equals("NTFS", StringComparison.OrdinalIgnoreCase)) ntfs++;
                else if (e.FileSystem.Contains("FAT", StringComparison.OrdinalIgnoreCase)) fat++;
            }
            log.WriteLine("        文件系统: NTFS " + ntfs + " 个，FAT* " + fat + " 个");
            True(ntfs > 0 || !admin, "一台 Windows 机器上找不到 NTFS 卷，卷信息查询多半不可用");
        });

        // ---------- 12. 真机只读枚举 + 系统盘必须拦住 ----------
        Case("scan.readonly.system-disk-forbidden", () =>
        {
            IReadOnlyList<DiskCandidate> all;
            try { all = DiskScanner.Scan(TargetPolicy.ForTesting(true, 1)); }
            catch (Exception ex) { throw new SkipTest("枚举抛异常（多半是没有管理员权限）: " + ex.Message); }
            if (all.Count == 0) throw new SkipTest("一块盘都打不开 —— 只有以管理员运行才谈得上判定，跳过");

            var sys = new List<DiskCandidate>();
            foreach (DiskCandidate c in all) if (c.Disk.IsSystem) sys.Add(c);
            if (sys.Count != 1) log.WriteLine("        注意: 检出 " + sys.Count + " 块 IsSystem 盘（多系统共盘属正常，不判失败）");

            TargetPolicy loosest = TargetPolicy.ForTesting(false, 1);
            foreach (DiskCandidate c in all)
            {
                True(c.Disk.Size > 0 || c.Verdict.Level == AccessLevel.HardForbidden,
                    "盘 #" + c.Disk.Number + " 容量为 0 却没被硬拒");
                True(!string.IsNullOrEmpty(c.Disk.BusType), "盘 #" + c.Disk.Number + " 总线类型为空");
                True(!string.IsNullOrEmpty(c.Disk.FriendlyName), "盘 #" + c.Disk.Number + " 型号为空");
                if (c.Disk.Style == PartitionStyle.Unknown)
                    log.WriteLine("        注意: 盘 #" + c.Disk.Number + " 布局报 Unknown（GET_DRIVE_LAYOUT_EX 未成功），仅提示不判失败");
                if (c.Disk.IsSystem || c.Disk.IsBoot || c.Disk.HasPageFile)
                    True(DiskScanner.Decide(c.Disk, loosest).Level == AccessLevel.HardForbidden,
                        "盘 #" + c.Disk.Number + " 带系统/引导/页面文件标记，放宽策略后竟然可写");
                log.WriteLine("        #" + c.Disk.Number.ToString(CultureInfo.InvariantCulture).PadRight(3) +
                    c.Disk.BusType.PadRight(12) + IoUtil.Human(c.Disk.Size).PadRight(11) + c.Disk.Style.ToString().PadRight(6) +
                    " boot=" + c.Disk.IsBoot + " sys=" + c.Disk.IsSystem + " page=" + c.Disk.HasPageFile +
                    " ro=" + c.Disk.IsReadOnly + " off=" + c.Disk.IsOffline + " vols=" + c.Disk.Volumes.Count +
                    " → " + c.Verdict.Level + ": " + c.Verdict.Reason);
            }
            True(sys.Count >= 1, "本机一块 IsSystem 盘都没认出来 —— 系统盘保护不可信，判失败");
            // Enumerate 必须是 Scan 的"可写子集"；拿不到的盘号要抛而不是给哑值
            IReadOnlyList<DiskInfo> eligible = DiskScanner.Enumerate(TargetPolicy.ForTesting(true, 1));
            foreach (DiskInfo d in eligible)
                True(DiskScanner.Decide(d, TargetPolicy.ForTesting(true, 1)).Allowed, "Enumerate 吐出了不该允许的盘 #" + d.Number);
            foreach (DiskCandidate c in all)
            {
                bool listed = eligible.Any(d => d.Number == c.Disk.Number);
                if (c.Verdict.Level == AccessLevel.HardForbidden)
                    True(!listed, "硬拒盘 #" + c.Disk.Number + " 竟然出现在候选列表里");
            }
            ThrowsAny(() => DiskScanner.Get(0x7FFFFD, TargetPolicy.ForTesting(true, 1)),
                "取一块不存在的盘竟然没抛");
        });

        // ---------- 13. 小件 ----------
        Case("misc.helpers", () =>
        {
            Eq(IoUtil.Human(0), "0 B", "Human(0)");
            Eq(IoUtil.Human(1023), "1023 B", "Human(1023)");
            Eq(IoUtil.Human(2L * 1024 * 1024), "2.0 MiB", "Human(2MiB)");
            Eq(IoUtil.Human(384L << 20), "384.0 MiB", "Human(384MiB)");
            Eq(IoUtil.Human(32L << 30), "32.00 GiB", "Human(32GiB)");
            True(IoUtil.Gib(32L << 30) is > 31.9 and < 32.1, "GiB 换算");
            Eq(IoUtil.TrimNulls("abc\0\0def"), "abc", "TrimNulls");
            Eq(IoUtil.OneLine("a\r\nb\nc"), "a | b | c", "OneLine");
            (bool admin, string elevDetail) = Elevation.Check();
            True(elevDetail.Length > 0, "管理员判定没给出说明");
            log.WriteLine("        管理员: " + admin + " — " + elevDetail);
            True(InstallerLog.Path.Contains("EasyEFI", StringComparison.Ordinal), "日志路径不在 EasyEFI 目录下: " + InstallerLog.Path);
            InstallerLog.Write("selftest 探活");
            True(File.Exists(InstallerLog.Path), "日志文件没落盘: " + InstallerLog.Path);
            // 分区名的 UTF-16LE 解码边界（含 NUL 截断与脏尾）
            byte[] nameBuf = new byte[72];
            for (int i = 0; i < "TOOLKIT".Length; i++)
                BinaryPrimitives.WriteUInt16LittleEndian(nameBuf.AsSpan(i * 2), "TOOLKIT"[i]);
            Eq(Gpt.GptLayout.ReadName(nameBuf, 0), "TOOLKIT", "普通名");
            BinaryPrimitives.WriteUInt16LittleEndian(nameBuf.AsSpan(20), 0xFFFD);   // NUL 之后的脏字符
            Eq(Gpt.GptLayout.ReadName(nameBuf, 0), "TOOLKIT", "NUL 后脏字符应被截掉");
            Eq(Gpt.GptLayout.ReadName(new byte[72], 0), "", "空名");
            byte[] cjk = new byte[72];
            const string CjkName = "资料区";
            for (int i = 0; i < CjkName.Length; i++)
                BinaryPrimitives.WriteUInt16LittleEndian(cjk.AsSpan(i * 2), CjkName[i]);
            Eq(Gpt.GptLayout.ReadName(cjk, 0), CjkName, "中文名按 UTF-16LE 解码");
            Eq(Gpt.GptLayout.ReadName(nameBuf, 80), "", "越界读名字应给空串而不是崩");
        });

        Cleanup(work, log);
        swTotal.Stop();
        log.WriteLine($"selftest: {pass} passed, {fail} failed, {skip} skipped  " +
                      "(" + swTotal.Elapsed.TotalSeconds.ToString("F1", CultureInfo.InvariantCulture) + "s)");
        log.Flush();
        return fail == 0 ? 0 : 1;
    }

    private static void Cleanup(string work, TextWriter log)
    {
        try { Directory.Delete(work, recursive: true); }
        catch (Exception ex) { log.WriteLine("（临时目录没删干净: " + ex.Message + " → " + work + "）"); }
    }

    // ================= 断言小件 =================

    private sealed class SkipTest(string message) : Exception(message);
    private sealed class AssertFail(string message) : Exception(message);

    private static void True(bool cond, string what)
    {
        if (!cond) throw new AssertFail("断言失败: " + what);
    }

    private static void Eq<T>(T actual, T expected, string what)
    {
        if (!EqualityComparer<T>.Default.Equals(actual, expected))
            throw new AssertFail(what + "：期望 <" + Show(expected) + ">，实得 <" + Show(actual) + ">");
    }

    private static string Show(object? v) => v switch
    {
        null => "null",
        string s => s.Length > 80 ? s[..80] + "…" : s,
        _ => v.ToString() ?? "?"
    };

    private static void ThrowsAny(Action body, string what)
    {
        try { body(); }
        catch { return; }
        throw new AssertFail("本该抛异常却没抛: " + what);
    }

    private static byte[] Slice(byte[] src, long off, int len)
    {
        if (off < 0 || off + len > src.Length) throw new ArgumentException("切片越界");
        byte[] d = new byte[len];
        Array.Copy(src, off, d, 0, len);
        return d;
    }

    private static void AssertRangeIdentical(byte[] disk, byte[] image, long from, long to, string what)
    {
        to = Math.Min(to, Math.Min(image.LongLength, disk.LongLength));
        for (long i = from; i < to; i++)
        {
            if (disk[i] != image[i])
                throw new AssertFail(what + "：偏移 0x" + i.ToString("X", CultureInfo.InvariantCulture) +
                    " 处目标=" + disk[i].ToString("X2", CultureInfo.InvariantCulture) +
                    " 镜像=" + image[i].ToString("X2", CultureInfo.InvariantCulture));
        }
    }

    private static void AssertAllZero(byte[] disk, long from, long to, string what)
    {
        from = Math.Max(0, from);
        to = Math.Min(to, disk.LongLength);
        for (long i = from; i < to; i++)
            if (disk[i] != 0)
                throw new AssertFail(what + "：偏移 0x" + i.ToString("X", CultureInfo.InvariantCulture) +
                    " 处本应为 0（不该被写过），实得 " + disk[i].ToString("X2", CultureInfo.InvariantCulture));
    }

    private static byte[] ToBytes(Stream s)
    {
        using (s)
        using (var ms = new MemoryStream())
        {
            s.CopyTo(ms);
            return ms.ToArray();
        }
    }

    private static string Hex(byte[] b)
    {
        var sb = new StringBuilder(b.Length * 2);
        foreach (byte x in b) sb.Append(x.ToString("x2", CultureInfo.InvariantCulture));
        return sb.ToString();
    }

    /// <summary>独立（不查表）的反射 CRC32，专门用来对拍 GptCrc32 的查表实现。</summary>
    private static uint CrcBitwise(ReadOnlySpan<byte> data)
    {
        uint crc = 0xFFFF_FFFFu;
        for (int i = 0; i < data.Length; i++)
        {
            crc ^= data[i];
            for (int k = 0; k < 8; k++)
                crc = (crc & 1u) != 0 ? (crc >> 1) ^ 0xEDB8_8320u : crc >> 1;
        }
        return crc ^ 0xFFFF_FFFFu;
    }

    private static DiskInfo Make(string bus, long size, string name = "Test Disk") =>
        new(99, name, "SN-TEST", bus, size, false, false, false, false, false, PartitionStyle.GPT, []);

    // ================= 观察者 / 合成镜像 =================

    private sealed class CollectObserver : IFlashObserver
    {
        public List<string> Logs { get; } = [];
        public List<FlashStep> Steps { get; } = [];
        public long MaxBytes { get; private set; }
        public void OnStep(FlashStep step) => Steps.Add(step);
        public void OnBytesWritten(long done, long total) { if (done > MaxBytes) MaxBytes = done; _ = total; }
        public void OnLog(string line) => Logs.Add(line);
    }

    /// <summary>
    /// 一个"读到第 N 字节就把 token 取消掉"的 payload 来源。
    /// 前两次 OpenDecompressed 是 payload.inspect / image.hash，第三次才是 image.write，
    /// 所以只在第三次之后才武装取消 —— 这样才能验到"写途中的取消"。
    /// </summary>
    private sealed class CancellingPayload : IPayloadSource
    {
        private readonly string _path;
        private readonly int _cancelAfter;
        private readonly CancellationTokenSource _cts;
        private int _opens;

        internal CancellingPayload(string path, long length, string sha, int cancelAfterBytes, CancellationTokenSource cts)
        {
            _path = path;
            UncompressedLength = length;
            UncompressedSha256 = sha;
            _cancelAfter = cancelAfterBytes;
            _cts = cts;
        }

        public long UncompressedLength { get; }
        public string UncompressedSha256 { get; }

        public Stream OpenDecompressed()
        {
            _opens++;
            var fs = new FileStream(_path, FileMode.Open, FileAccess.Read, FileShare.Read);
            return new CancellingStream(fs, _opens >= 3 ? _cancelAfter : int.MaxValue, _cts);
        }

        private sealed class CancellingStream(Stream inner, int after, CancellationTokenSource cts) : Stream
        {
            private readonly Stream _inner = inner;
            private readonly int _after = after;
            private readonly CancellationTokenSource _cts = cts;
            private int _seen;
            public override bool CanRead => true;
            public override bool CanSeek => _inner.CanSeek;
            public override bool CanWrite => false;
            public override long Length => _inner.Length;
            public override long Position { get => _inner.Position; set => _inner.Position = value; }
            public override void Flush() { }
            public override int Read(byte[] buffer, int offset, int count)
            {
                int n = _inner.Read(buffer, offset, count);
                _seen += n;
                if (_seen >= _after && !_cts.IsCancellationRequested) _cts.Cancel();
                return n;
            }
            public override long Seek(long o, SeekOrigin origin) => _inner.Seek(o, origin);
            public override void SetLength(long value) => throw new NotSupportedException();
            public override void Write(byte[] b, int o, int c) => throw new NotSupportedException();
            protected override void Dispose(bool disposing) { if (disposing) _inner.Dispose(); base.Dispose(disposing); }
        }
    }

    internal sealed record SynthSpec(
        string Path,
        long ImageBytes,
        ulong ImageLastUsable,
        ulong ImageBackupEntryLba,
        ulong ImageBackupHeaderLba,
        ulong DiskSectors,
        long DiskBytes,
        ulong DiskLastUsable,
        ulong DiskBackupEntryLba,
        ulong DiskBackupHeaderLba,
        uint NumEntries,
        uint EntrySize,
        Guid DiskGuid,
        string ImageSha256);

    /// <summary>
    /// 合成一个 512 字节扇区的迷你 EasyEFI 模板：保护性 MBR + 主头 + 分区数组
    /// （BOOTX64/BOOTAA64/TOOLKIT 已用 + 空槽）+ 各分区真实内容 + 镜像自带的备份 GPT。
    /// 结构与真模板同构，尺寸小三个数量级。
    /// </summary>
    internal static class SynthImage
    {
        private const int Sector = 512;
        private const ulong FirstUsable = 8;
        private const uint NumEntries = 4;
        private const uint EntrySize = 128;


        internal static SynthSpec Build(string path, int imageSectors, int diskSectors)
        {
            var guid = new Guid("2C76254F-6FC3-4E7A-9A1B-0A5C1F2E3D44");
            ulong lastUsable = (ulong)imageSectors - 34;
            ulong backupEntry = (ulong)imageSectors - 33;
            ulong backupHeader = (ulong)imageSectors - 1;

            byte[] img = new byte[(long)imageSectors * Sector];
            var parts = new (string Name, Guid Type, ulong First, ulong Last)[]
            {
                ("BOOTX64", Gpt.GptOffsets.EsptTypeGuid, FirstUsable, FirstUsable + 63),
                ("BOOTAA64", Gpt.GptOffsets.EsptTypeGuid, FirstUsable + 64, FirstUsable + 127),
                ("TOOLKIT", Gpt.GptOffsets.BasicDataGuid, FirstUsable + 128, lastUsable),
            };

            // 保护性 MBR：0x55AA + 整盘 0xEE 项
            img[510] = 0x55;
            img[511] = 0xAA;
            img[447] = 0xEE;
            BinaryPrimitives.WriteUInt32LittleEndian(img.AsSpan(456), 1);
            BinaryPrimitives.WriteUInt32LittleEndian(img.AsSpan(460), (uint)(imageSectors - 1));

            foreach ((string name, Guid _, ulong first, ulong last) in parts)
                FillRegion(img, first, last, name);

            byte[] entryBlob = new byte[NumEntries * EntrySize];
            for (int i = 0; i < parts.Length; i++)
            {
                int off = i * (int)EntrySize;
                parts[i].Type.TryWriteBytes(entryBlob.AsSpan(off + Gpt.GptOffsets.EntryTypeGuid, 16));
                new Guid("11111111-2222-3333-4444-" + (i + 1).ToString("D12", CultureInfo.InvariantCulture))
                    .TryWriteBytes(entryBlob.AsSpan(off + Gpt.GptOffsets.EntryUniqueGuid, 16));
                BinaryPrimitives.WriteUInt64LittleEndian(entryBlob.AsSpan(off + Gpt.GptOffsets.EntryFirstLba), parts[i].First);
                BinaryPrimitives.WriteUInt64LittleEndian(entryBlob.AsSpan(off + Gpt.GptOffsets.EntryLastLba), parts[i].Last);
                BinaryPrimitives.WriteUInt64LittleEndian(entryBlob.AsSpan(off + Gpt.GptOffsets.EntryAttributes), (ulong)(i + 1) * 0x1000);
                for (int c = 0; c < parts[i].Name.Length; c++)
                    BinaryPrimitives.WriteUInt16LittleEndian(entryBlob.AsSpan(off + Gpt.GptOffsets.EntryName + c * 2), parts[i].Name[c]);
            }
            Array.Copy(entryBlob, 0, img, 2L * Sector, entryBlob.Length);

            uint entriesCrc = Gpt.GptCrc32.Compute(entryBlob);
            WriteHeader(img, 1, backupHeader, FirstUsable, lastUsable, 2, NumEntries, EntrySize, entriesCrc, guid);
            // 模板自带的镜像内备份（真模板同样有，迁盘尾后它就成了残留垃圾）
            WriteHeader(img, backupHeader, 1, FirstUsable, lastUsable, backupEntry, NumEntries, EntrySize, entriesCrc, guid);
            Array.Copy(entryBlob, 0, img, (long)backupEntry * Sector, entryBlob.Length);

            File.WriteAllBytes(path, img);
            return new SynthSpec(path, img.LongLength, lastUsable, backupEntry, backupHeader,
                (ulong)diskSectors, (long)diskSectors * Sector,
                (ulong)diskSectors - 34, (ulong)diskSectors - 33, (ulong)diskSectors - 1,
                NumEntries, EntrySize, guid, HexLocal(SHA256.HashData(img)));
        }

        private static void WriteHeader(byte[] img, ulong myLba, ulong altLba, ulong firstUsable, ulong lastUsable,
            ulong entryLba, uint numEntries, uint entrySize, uint entriesCrc, Guid diskGuid)
        {
            int b = (int)myLba * Sector;
            byte[] h = new byte[Sector];
            Encoding.ASCII.GetBytes(Gpt.GptOffsets.SignatureText).CopyTo(h, Gpt.GptOffsets.Signature);
            BinaryPrimitives.WriteUInt32LittleEndian(h.AsSpan(Gpt.GptOffsets.Revision), GptOffsetsLocal.RevisionValue);
            BinaryPrimitives.WriteUInt32LittleEndian(h.AsSpan(Gpt.GptOffsets.HeaderSize), 92);
            BinaryPrimitives.WriteUInt64LittleEndian(h.AsSpan(Gpt.GptOffsets.MyLba), myLba);
            BinaryPrimitives.WriteUInt64LittleEndian(h.AsSpan(Gpt.GptOffsets.AlternateLba), altLba);
            BinaryPrimitives.WriteUInt64LittleEndian(h.AsSpan(Gpt.GptOffsets.FirstUsableLba), firstUsable);
            BinaryPrimitives.WriteUInt64LittleEndian(h.AsSpan(Gpt.GptOffsets.LastUsableLba), lastUsable);
            diskGuid.TryWriteBytes(h.AsSpan(Gpt.GptOffsets.DiskGuid, 16));
            BinaryPrimitives.WriteUInt64LittleEndian(h.AsSpan(Gpt.GptOffsets.PartitionEntryLba), entryLba);
            BinaryPrimitives.WriteUInt32LittleEndian(h.AsSpan(Gpt.GptOffsets.NumberOfPartitionEntries), numEntries);
            BinaryPrimitives.WriteUInt32LittleEndian(h.AsSpan(Gpt.GptOffsets.SizeOfPartitionEntry), entrySize);
            BinaryPrimitives.WriteUInt32LittleEndian(h.AsSpan(Gpt.GptOffsets.PartitionEntryArrayCrc32), entriesCrc);
            BinaryPrimitives.WriteUInt32LittleEndian(h.AsSpan(Gpt.GptOffsets.HeaderCrc32), Gpt.GptCrc32.Compute(h, 0, 92));
            Array.Copy(h, 0, img, b, Sector);
        }

        /// <summary>分区内容填可辨识的伪随机字节，开头塞 ASCII 标记便于人工核对。</summary>
        private static void FillRegion(byte[] img, ulong first, ulong last, string tag)
        {
            var rnd = new Lcg(tag);
            long at = (long)first * Sector;
            long len = (long)(last - first + 1) * Sector;
            for (long i = 0; i < len; i++) img[at + i] = rnd.Next();
            Encoding.ASCII.GetBytes("EASYEFI-" + tag + "-").CopyTo(img.AsSpan((int)at));
        }

        private sealed class Lcg(string seed)
        {
            private uint _s = (uint)(unchecked(seed.GetHashCode(StringComparison.Ordinal)) | 1u);
            public byte Next() { _s = _s * 1664525u + 1013904223u; return (byte)(_s >> 24); }
        }

        private static string HexLocal(byte[] b)
        {
            var sb = new StringBuilder(b.Length * 2);
            foreach (byte x in b) sb.Append(x.ToString("x2", CultureInfo.InvariantCulture));
            return sb.ToString();
        }
    }
}

/// <summary>SelfTest 里反复用到的几个 GPT 常量别名（避免把偏移抄成字面量）。</summary>
internal static class GptOffsetsLocal
{
    internal const uint RevisionValue = 0x0001_0000;
}

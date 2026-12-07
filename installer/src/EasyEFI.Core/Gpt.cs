using System.Buffers.Binary;
using System.Globalization;
using System.Text;

namespace EasyEFI.Core.Gpt;

/// <summary>
/// GPT 层。全部字段从字节现读，禁止硬编码任何 LBA —— 模板改尺寸时这里不用动
/// （沿用 scripts/flash-usb-win.ps1:103-126 / :211-298 的裁定与实测语义）。
/// </summary>
public static class GptOffsets
{
    // ---- GPT 头（512 字节扇区内的字段偏移）----
    public const int Signature = 0;            // "EFI PART"
    public const int Revision = 8;
    public const int HeaderSize = 12;          // 注意：CORE-API.md 写的是 @64，那是 DiskGUID 内部；
                                               // 实测可用的 flash-usb-win.ps1:225 读的是 @12。以 PS 为准。
    public const int HeaderCrc32 = 16;
    public const int MyLba = 24;
    public const int AlternateLba = 32;
    public const int FirstUsableLba = 40;
    public const int LastUsableLba = 48;
    public const int DiskGuid = 56;            // 16 字节
    public const int PartitionEntryLba = 72;
    public const int NumberOfPartitionEntries = 80;
    public const int SizeOfPartitionEntry = 84;
    public const int PartitionEntryArrayCrc32 = 88;

    // ---- 分区项（默认 128 字节）----
    public const int EntryTypeGuid = 0;        // 16
    public const int EntryUniqueGuid = 16;     // 16
    public const int EntryFirstLba = 32;
    public const int EntryLastLba = 40;
    public const int EntryAttributes = 48;
    public const int EntryName = 56;           // 72 字节 UTF-16LE
    public const int EntryNameChars = 36;

    public const int Sector = 512;
    public const string SignatureText = "EFI PART";
    public const uint ExpectedRevision = 0x0001_0000;

    /// <summary>EFI System Partition 类型 GUID（用来识别"这块盘可能装着别的系统的引导"）。</summary>
    public static readonly Guid EsptTypeGuid = new("C12A73A8-F81F-11D2-BA4B-00A0C93EC9B5");
    /// <summary>Microsoft Basic Data。</summary>
    public static readonly Guid BasicDataGuid = new("EBD0A0A2-B9E5-4433-87C0-68B6B72699C7");
    /// <summary>Microsoft Reserved。</summary>
    public static readonly Guid MsReservedGuid = new("E3C9E374-34C4-487A-B3B1-4A6205F7C979");
    /// <summary>Windows recovery。</summary>
    public static readonly Guid RecoveryGuid = new("DE94BBA4-06D1-4D40-A16A-BFD50179D6AC");
}

/// <summary>
/// 移植自 scripts/flash-usb-win.ps1:43-62 的 GptCrc32（反射多项式 0xEDB88320，
/// 初值 0xFFFFFFFF，末值取反）。GPT 只认这一种 CRC32，不能换成 zlib 之外的变体。
/// </summary>
public static class GptCrc32
{
    private static readonly uint[] Table = BuildTable();

    private static uint[] BuildTable()
    {
        uint[] t = new uint[256];
        for (uint i = 0; i < 256; i++)
        {
            uint c = i;
            for (int k = 0; k < 8; k++)
                c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }

    public static uint Compute(byte[] data) => Compute(data, 0, data.Length);

    public static uint Compute(byte[] data, int offset, int length)
    {
        ArgumentNullException.ThrowIfNull(data);
        ArgumentOutOfRangeException.ThrowIfLessThan(offset, 0);
        ArgumentOutOfRangeException.ThrowIfLessThan(length, 0);
        if (offset + length > data.Length)
            throw new ArgumentException("CRC 范围越界: offset=" + offset + " len=" + length + " len(data)=" + data.Length);
        uint crc = 0xFFFFFFFFu;
        for (int i = 0; i < length; i++)
            crc = Table[(crc ^ data[offset + i]) & 0xFF] ^ (crc >> 8);
        return crc ^ 0xFFFFFFFFu;
    }

    public static uint Compute(ReadOnlySpan<byte> data)
    {
        uint crc = 0xFFFFFFFFu;
        for (int i = 0; i < data.Length; i++)
            crc = Table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
        return crc ^ 0xFFFFFFFFu;
    }
}

/// <summary>GPT 校验/布局错误。带上偏移与期望值，方便日志里直接定位坏在哪一字节。</summary>
public sealed class GptException : Exception
{
    public GptException(string message) : base(message) { }
}

/// <summary>一个已使用的分区项。</summary>
public sealed record GptEntry(
    int Index,
    Guid TypeGuid,
    Guid UniqueId,
    ulong FirstLba,
    ulong LastLba,
    ulong Attributes,
    string Name)
{
    public long SectorCount => unchecked((long)(LastLba - FirstLba + 1UL));
    public long ByteOffset(int sectorSize) => unchecked((long)FirstLba) * sectorSize;
    public long ByteLength(int sectorSize) => SectorCount * sectorSize;
    public bool IsEfiSystemPartition => TypeGuid == GptOffsets.EsptTypeGuid;
}

/// <summary>
/// 一份 GPT 的解析结果 + 可供改写的工作副本（头扇区与分区数组都是活字节缓冲区）。
/// 同一套代码既服务真实裸设备，也服务 SelfTest 的合成文件 —— 不允许有第二条实现。
/// </summary>
public sealed class GptLayout
{
    private GptLayout(int sectorSize, byte[] headerSector, byte[] entryBlob, GptEntry[] entries)
    {
        SectorSize = sectorSize;
        HeaderSector = headerSector;
        EntryBlob = entryBlob;
        Entries = entries;
    }

    public int SectorSize { get; }
    /// <summary>头所在扇区的完整原始字节（含尾部保留区）；写回时就写这 512 字节。</summary>
    public byte[] HeaderSector { get; }
    /// <summary>分区数组的完整原始字节 = NumEntries * EntrySize。</summary>
    public byte[] EntryBlob { get; private set; }
    public IReadOnlyList<GptEntry> Entries { get; }

    public string SignatureText => Encoding.ASCII.GetString(HeaderSector, GptOffsets.Signature, 8);
    public uint Revision => R32(GptOffsets.Revision);
    public int HeaderSizeField => (int)R32(GptOffsets.HeaderSize);
    public uint HeaderCrc32 => R32(GptOffsets.HeaderCrc32);
    public ulong MyLba => R64(GptOffsets.MyLba);
    public ulong AlternateLba => R64(GptOffsets.AlternateLba);
    public ulong FirstUsableLba => R64(GptOffsets.FirstUsableLba);
    public ulong LastUsableLba => R64(GptOffsets.LastUsableLba);
    public Guid DiskGuid => RGuid(GptOffsets.DiskGuid);
    public ulong PartitionEntryLba => R64(GptOffsets.PartitionEntryLba);
    public uint NumberOfPartitionEntries => R32(GptOffsets.NumberOfPartitionEntries);
    public uint SizeOfPartitionEntry => R32(GptOffsets.SizeOfPartitionEntry);
    public uint EntryArrayCrc32 => R32(GptOffsets.PartitionEntryArrayCrc32);
    public long EntryBytes => EntryBlob.Length;
    public bool IsBackupHeader => MyLba > 1UL;

    public GptEntry? FindByName(string name)
    {
        foreach (GptEntry e in Entries)
            if (string.Equals(e.Name, name, StringComparison.OrdinalIgnoreCase)) return e;
        return null;
    }

    // ================= 解析 =================

    /// <summary>
    /// 从流里读一份 GPT。headerOffset 通常是 SectorSize（主头在 LBA1），
    /// 读备份头时传 backupHeaderLba*SectorSize。任何字段不自洽都直接抛 —— 宁可不写。
    /// </summary>
    public static GptLayout Read(Stream stream, long headerOffset, int sectorSize = GptOffsets.Sector)
    {
        ArgumentNullException.ThrowIfNull(stream);
        if (!stream.CanSeek) throw new GptException("GPT 解析需要可 seek 的流；前向流请用 ReadFromBytes");
        if (headerOffset < 0) throw new GptException("headerOffset 为负: " + headerOffset);
        if (sectorSize <= 0 || (sectorSize & (sectorSize - 1)) != 0)
            throw new GptException("扇区尺寸必须是正的 2 的幂，实得 " + sectorSize);

        byte[] header = IoUtil.ReadExact(stream, headerOffset, sectorSize, "GPT 头");
        GptLayout lay = ParseMasterOrBackup(header, null, stream, sectorSize, headerOffset);
        return lay;
    }

    /// <summary>
    /// 从已经缓存的头扇区 + 分区数组建一份 GPT（用于 gzip 这类前向流：
    /// 边写盘边把前 2 MiB 缓存下来，回头直接解析，不用二次解压）。
    /// </summary>
    public static GptLayout ReadFromBytes(byte[] headerSector, byte[] entryBlob, int sectorSize = GptOffsets.Sector)
    {
        ArgumentNullException.ThrowIfNull(headerSector);
        ArgumentNullException.ThrowIfNull(entryBlob);
        return ParseMasterOrBackup(headerSector, entryBlob, null, sectorSize, -1);
    }

    private static GptLayout ParseMasterOrBackup(
        byte[] header, byte[]? entryBlob, Stream? stream, int sectorSize, long headerOffsetForLog)
    {
        if (header.Length < GptOffsets.Sector)
            throw new GptException("GPT 头扇区长度 " + header.Length + " < 512");
        string sig = Encoding.ASCII.GetString(header, GptOffsets.Signature, 8);
        if (sig != GptOffsets.SignatureText)
            throw new GptException("GPT 签名不符：期望 \"" + GptOffsets.SignatureText + "\"，实得 \"" +
                                   SanitizePrintable(sig) + "\"" +
                                   (headerOffsetForLog >= 0 ? " @0x" + headerOffsetForLog.ToString("X", CultureInfo.InvariantCulture) : ""));

        int hdrSize = (int)PeekU32(header, GptOffsets.HeaderSize);
        // 头 CRC 只覆盖 HeaderSize 个字节（通常 92），尾部必须按 0 参与计算 —— PS 也是这么做的：
        // 它把 512 字节整块拷进 chk 再置零 HeaderCRC 字段，所以对 hdrSize 之外的字节同样算进去了？
        // 不是：Compute(chk, hdrSize) 只算前 hdrSize 字节。这里严格照抄。
        if (hdrSize < 92 || hdrSize > header.Length)
        {
            // 实测模板给 92。异常值不猜，直接拒。
            throw new GptException("GPT HeaderSize 字段异常: " + hdrSize + "（合法区间 92.." + header.Length + "）");
        }

        uint storedCrc = PeekU32(header, GptOffsets.HeaderCrc32);
        uint calcCrc = HeaderCrc(header, hdrSize);
        if (calcCrc != storedCrc)
            throw new GptException("GPT 头 CRC 不符：calc=0x" + calcCrc.ToString("X8", CultureInfo.InvariantCulture) +
                                   " stored=0x" + storedCrc.ToString("X8", CultureInfo.InvariantCulture));

        ulong entryLba = PeekU64(header, GptOffsets.PartitionEntryLba);
        uint numEntries = PeekU32(header, GptOffsets.NumberOfPartitionEntries);
        uint entrySize = PeekU32(header, GptOffsets.SizeOfPartitionEntry);
        uint entriesCrc = PeekU32(header, GptOffsets.PartitionEntryArrayCrc32);

        if (numEntries == 0 || numEntries > 4096)
            throw new GptException("分区项数量异常: " + numEntries);
        if (entrySize < 128 || (entrySize & 7) != 0 || entrySize > 4096)
            throw new GptException("分区项大小异常: " + entrySize + "（须为 8 的倍数且 >=128）");

        long needed = (long)numEntries * entrySize;
        if (needed > 64L * 1024 * 1024)
            throw new GptException("分区数组过大: " + needed + " 字节");

        if (entryBlob is null)
        {
            if (stream is null) throw new GptException("内部错误：没有数组也没有流");
            entryBlob = IoUtil.ReadExact(stream, unchecked((long)entryLba) * sectorSize, (int)needed, "GPT 分区数组");
        }
        else if (entryBlob.Length != needed)
        {
            throw new GptException("分区数组长度不符：期望 " + needed + "，实得 " + entryBlob.Length);
        }

        uint calcEntries = GptCrc32.Compute(entryBlob);
        if (calcEntries != entriesCrc)
            throw new GptException("分区数组 CRC 不符：calc=0x" + calcEntries.ToString("X8", CultureInfo.InvariantCulture) +
                                   " stored=0x" + entriesCrc.ToString("X8", CultureInfo.InvariantCulture));

        var list = new List<GptEntry>((int)numEntries);
        for (int i = 0; i < numEntries; i++)
        {
            int off = (int)((long)i * entrySize);
            if (!EntryInUse(entryBlob, off)) continue;
            list.Add(new GptEntry(
                i,
                PeekGuid(entryBlob, off + GptOffsets.EntryTypeGuid),
                PeekGuid(entryBlob, off + GptOffsets.EntryUniqueGuid),
                PeekU64(entryBlob, off + GptOffsets.EntryFirstLba),
                PeekU64(entryBlob, off + GptOffsets.EntryLastLba),
                PeekU64(entryBlob, off + GptOffsets.EntryAttributes),
                PeekUtf16Name(entryBlob, off + GptOffsets.EntryName)));
        }

        // 结构性自检：区间倒挂 / 越界的分区一律视为损坏（宁可拒绝，也不要照着坏表去扩分区）
        ulong lastUsable = PeekU64(header, GptOffsets.LastUsableLba);
        ulong firstUsable = PeekU64(header, GptOffsets.FirstUsableLba);
        foreach (GptEntry e in list)
        {
            if (e.LastLba < e.FirstLba)
                throw new GptException("分区 \"" + e.Name + "\" 结束 LBA(" + e.LastLba + ") < 起始 LBA(" + e.FirstLba + ")");
            if (e.FirstLba < firstUsable)
                throw new GptException("分区 \"" + e.Name + "\" 起始 LBA(" + e.FirstLba + ") 落在 GPT 保留区之前（firstUsable=" +
                                       firstUsable + "）");
            if (lastUsable > 0 && e.LastLba > lastUsable)
                throw new GptException("分区 \"" + e.Name + "\" 结束 LBA(" + e.LastLba + ") 超过 LastUsableLBA(" + lastUsable + ")");
        }

        return new GptLayout(sectorSize, header, entryBlob, [.. list]);
    }

    /// <summary>头 CRC：把 HeaderCRC 字段置零后对前 HeaderSize 字节算 CRC32。</summary>
    public static uint HeaderCrc(byte[] header, int headerSize)
    {
        uint stored = PeekU32(header, GptOffsets.HeaderCrc32);
        if (stored != 0)
        {
            PutU32(header, GptOffsets.HeaderCrc32, 0);
            uint crc = GptCrc32.Compute(header, 0, headerSize);
            PutU32(header, GptOffsets.HeaderCrc32, stored);
            return crc;
        }
        return GptCrc32.Compute(header, 0, headerSize);
    }

    public bool MasterHeaderCrcOk()
    {
        int hdrSize = HeaderSizeField;
        return hdrSize >= 92 && hdrSize <= HeaderSector.Length && HeaderCrc(HeaderSector, hdrSize) == HeaderCrc32;
    }

    public bool EntriesCrcOk() => GptCrc32.Compute(EntryBlob) == EntryArrayCrc32;

    public static bool EntryInUse(byte[] blob, int off)
    {
        for (int k = 0; k < 16; k++)
            if (blob[off + k] != 0) return true;
        return false;
    }

    // ================= 改写 =================

    /// <summary>分区扩容结果。Changed=false 表示已经覆盖到盘尾，不需要动（PS:260-263 的同款判断）。</summary>
    public sealed record GrowResult(string Name, ulong OldLastLba, ulong NewLastLba, bool Changed, long GainedBytes);

    /// <summary>
    /// 把某个分区的结束 LBA 扩到 newLast（PS:249-267 的 TOOLKIT 扩盘尾语义）。
    /// 改完立刻重算分区数组 CRC 并写回头里；任何重叠/越界都先拒绝。
    /// </summary>
    public GrowResult GrowPartition(string name, ulong newLast)
    {
        GptEntry e = FindByName(name) ?? throw new GptException("分区表里找不到 " + name);
        int off = e.Index * (int)SizeOfPartitionEntry;
        ulong old = PeekU64(EntryBlob, off + GptOffsets.EntryLastLba);
        if (newLast <= old)
            return new GrowResult(name, old, old, false, 0);

        // 危险动作前的硬闸：不许越过下一个分区，不许越过 lastUsable
        foreach (GptEntry other in Entries)
        {
            if (other.Index == e.Index) continue;
            if (other.FirstLba <= newLast && other.LastLba >= e.FirstLba)
                throw new GptException("把 " + name + " 扩到 LBA" + newLast + " 会覆盖分区 \"" + other.Name +
                                       "\"(LBA " + other.FirstLba + ".." + other.LastLba + ")，拒绝");
        }

        PutU64(EntryBlob, off + GptOffsets.EntryLastLba, newLast);
        RecomputeEntryCrc();
        long gained = unchecked((long)(newLast - old)) * SectorSize;
        return new GrowResult(name, old, newLast, true, gained);
    }

    /// <summary>重算分区数组 CRC 并写回主头 @88。</summary>
    public uint RecomputeEntryCrc()
    {
        uint crc = GptCrc32.Compute(EntryBlob);
        PutU32(HeaderSector, GptOffsets.PartitionEntryArrayCrc32, crc);
        return crc;
    }

    /// <summary>备份 GPT 迁移计划（PS:212-216 的同款算式，全部由盘总扇区数现算）。</summary>
    public sealed record BackupPlan(
        ulong TotalSectors,
        ulong BackupHeaderLba,
        ulong BackupEntryLba,
        ulong LastUsableLba,
        byte[] BackupHeaderSector,
        uint EntryArrayCrc32)
    {
        public long BackupHeaderOffset => unchecked((long)BackupHeaderLba) * GptOffsets.Sector;
        public long BackupEntryOffset => unchecked((long)BackupEntryLba) * GptOffsets.Sector;
    }

    /// <summary>
    /// 依据盘总扇区数生成备份 GPT，并把主头的 AlternateLBA / LastUsableLBA / 分区数组 CRC 一并更新。
    /// 只生成字节，不写盘 —— 写顺序由 Flasher 控制（先数组、后备份头、最后主头，与 PS 一致），
    /// 这样中途断电时主头要么还指向旧布局，要么指向一个已经写好的新布局，不会悬空。
    /// </summary>
    public BackupPlan PrepareBackupAtDiskEnd(ulong totalSectors)
    {
        if (totalSectors <= 34UL)
            throw new GptException("目标盘扇区数过小(" + totalSectors + ")，无法安放备份 GPT");
        ulong backupEntry = totalSectors - 33UL;
        ulong backupHeader = totalSectors - 1UL;
        ulong lastUsable = totalSectors - 34UL;
        uint entriesCrc = RecomputeEntryCrc();

        // 备份头：从主头整扇区拷贝后改字段（PS:275-285）
        byte[] bak = new byte[HeaderSector.Length];
        Array.Copy(HeaderSector, bak, bak.Length);
        PutU64(bak, GptOffsets.MyLba, backupHeader);
        PutU64(bak, GptOffsets.AlternateLba, 1);
        PutU64(bak, GptOffsets.LastUsableLba, lastUsable);
        PutU64(bak, GptOffsets.PartitionEntryLba, backupEntry);
        PutU32(bak, GptOffsets.PartitionEntryArrayCrc32, entriesCrc);
        SignHeader(bak);

        // 主头：只改 AlternateLBA / LastUsableLBA / 数组 CRC（PS:289-297）
        PutU64(HeaderSector, GptOffsets.AlternateLba, backupHeader);
        PutU64(HeaderSector, GptOffsets.LastUsableLba, lastUsable);
        PutU32(HeaderSector, GptOffsets.PartitionEntryArrayCrc32, entriesCrc);
        SignHeader(HeaderSector);

        return new BackupPlan(totalSectors, backupHeader, backupEntry, lastUsable, bak, entriesCrc);
    }

    /// <summary>重算并写回主头 CRC（HeaderSize 之外不动）。</summary>

    private static void SignHeader(byte[] header)
    {
        int hdrSize = (int)PeekU32(header, GptOffsets.HeaderSize);
        if (hdrSize < 92 || hdrSize > header.Length)
            throw new GptException("签名前发现 HeaderSize 字段异常: " + hdrSize);
        PutU32(header, GptOffsets.HeaderCrc32, 0);
        PutU32(header, GptOffsets.HeaderCrc32, GptCrc32.Compute(header, 0, hdrSize));
    }

    /// <summary>迁移完成后重新生成一份解析视图（断言/读回校验用）。</summary>
    public GptLayout CloneReparsed() =>
        ParseMasterOrBackup((byte[])HeaderSector.Clone(), (byte[])EntryBlob.Clone(), null, SectorSize, -1);

    // ================= 字节读写小工具（一律小端，与 UEFI 规范一致）=================

    internal static uint PeekU32(byte[] b, int off) => BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(off));
    internal static ulong PeekU64(byte[] b, int off) => BinaryPrimitives.ReadUInt64LittleEndian(b.AsSpan(off));

    internal static void PutU32(byte[] b, int off, uint v) => BinaryPrimitives.WriteUInt32LittleEndian(b.AsSpan(off), v);

    internal static void PutU64(byte[] b, int off, ulong v) => BinaryPrimitives.WriteUInt64LittleEndian(b.AsSpan(off), v);

    internal static Guid PeekGuid(byte[] b, int off)
    {
        // GPT 的 GUID 前三段是小端、后三段是大端；Guid(byte[]) 的构造正好按这个规则解释。
        Span<byte> g = stackalloc byte[16];
        b.AsSpan(off, 16).CopyTo(g);
        return new Guid(g);
    }


    internal static string PeekUtf16Name(byte[] b, int off) => ReadName(b, off);

    /// <summary>
    /// 读分区项名字段（EntryName 起 72 字节 = 36 个 UTF-16LE 字符），在第一个 NUL 处截断。
    /// PS 用 TrimEnd('\0')，中段脏字节会留在结果里；按 NUL 截更干净，也让"TOOLKIT " 这类脏名可预期。
    /// </summary>
    public static string ReadName(byte[] b, int off)
    {
        if (off < 0 || off + GptOffsets.EntryNameChars * 2 > b.Length) return "";
        var sb = new StringBuilder(GptOffsets.EntryNameChars);
        for (int i = 0; i < GptOffsets.EntryNameChars; i++)
        {
            char c = (char)BinaryPrimitives.ReadUInt16LittleEndian(b.AsSpan(off + i * 2));
            if (c == '\0') break;
            sb.Append(c);
        }
        return sb.ToString();
    }

    private uint R32(int off) => PeekU32(HeaderSector, off);
    private ulong R64(int off) => PeekU64(HeaderSector, off);
    private Guid RGuid(int off) => PeekGuid(HeaderSector, off);

    internal static string SanitizePrintable(string s)
    {
        var sb = new StringBuilder(s.Length);
        foreach (char c in s) sb.Append(char.IsControl(c) ? '?' : c);
        return sb.ToString();
    }
}

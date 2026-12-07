using System.Buffers.Binary;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

namespace EasyEFI.Core;

/// <summary>目标盘能不能写、为什么不能写。纯函数，SelfTest 直接测它。</summary>
public enum AccessLevel
{
    /// <summary>可以写（仍需用户在 UI 里手动键入 ERASE 确认）。</summary>
    Allowed,
    /// <summary>策略不满足（非 USB / 容量太小）：可由调用方放宽 TargetPolicy 后重来。</summary>
    PolicyRejected,
    /// <summary>系统盘 / 引导盘 / 页面文件盘 / 判不准 —— 永久拒绝，没有任何绕过开关。</summary>
    HardForbidden,
}

public sealed record AccessVerdict(AccessLevel Level, string Reason)
{
    public bool Allowed => Level == AccessLevel.Allowed;
}

/// <summary>一块盘的完整判定结果，供 UI 解释"为什么列表里没有我的盘"。</summary>
public sealed record DiskCandidate(DiskInfo Disk, AccessVerdict Verdict)
{
    public bool Eligible => Verdict.Allowed;
}

/// <summary>
/// Windows 物理盘枚举。全部走 P/Invoke，读操作，绝不改写任何盘。
/// 危险度分级沿用 flash-usb-win.ps1:140-153 的"盘身份硬校验"思路，但把
/// 钉死 SN/型号改成"展示 + 由 APP 让用户确认"（安装器面向任意 U 盘）。
/// </summary>
public static class DiskScanner
{
    private const int MaxDiskNumber = 256;

    /// <summary>
    /// 只读枚举。返回"允许写"的盘（已按 policy 过滤）。
    /// 枚举本身失败（没管理员 / 存储栈无响应）一律抛，不许返回空列表冒充"没插 U 盘"。
    /// </summary>
    public static IReadOnlyList<DiskInfo> Enumerate(TargetPolicy policy)
    {
        ArgumentNullException.ThrowIfNull(policy);
        List<DiskCandidate> all = ScanInternal(policy, out int opened, out int denied);
        if (opened == 0)
        {
            string why = denied > 0
                ? $"有 {denied} 块盘拒绝打开（ACCESS_DENIED）—— 需要以管理员身份运行"
                : "一块物理盘都打不开";
            throw new InvalidOperationException("磁盘枚举失败：" + why);
        }
        List<DiskInfo> ok = [];
        foreach (DiskCandidate c in all) if (c.Eligible) ok.Add(c.Disk);
        return ok;
    }

    public static DiskInfo Get(int number, TargetPolicy policy)
    {
        ArgumentNullException.ThrowIfNull(policy);
        List<DiskCandidate> all = ScanInternal(policy, out int opened, out int denied);
        foreach (DiskCandidate c in all)
            if (c.Disk.Number == number)
                return c.Disk;
        if (opened == 0)
            throw new InvalidOperationException($"物理盘 #{number.ToString(CultureInfo.InvariantCulture)} 打不开：" +
                (denied > 0 ? "需要管理员权限" : "设备不存在或已拔出"));
        throw new InvalidOperationException("找不到物理盘 #" + number.ToString(CultureInfo.InvariantCulture) +
            "（枚举成功但没有这块盘，或它被判定为禁止写入）");
    }

    /// <summary>额外入口（不改契约签名）：全量盘 + 每块盘的判定理由，给 UI 做"为什么看不见我的盘"。</summary>
    public static IReadOnlyList<DiskCandidate> Scan(TargetPolicy policy)
    {
        ArgumentNullException.ThrowIfNull(policy);
        return ScanInternal(policy, out _, out _);
    }

    // ================= 判定 =================

    /// <summary>
    /// 纯函数：给一块盘的信息 + 策略，出判定。顺序即优先级 ——
    /// 永久禁止项排在策略项之前，保证"放宽策略"永远绕不过系统盘保护。
    /// </summary>
    public static AccessVerdict Decide(DiskInfo d, TargetPolicy p)
    {
        ArgumentNullException.ThrowIfNull(d);
        ArgumentNullException.ThrowIfNull(p);

        if (d.IsSystem) return new AccessVerdict(AccessLevel.HardForbidden, "这是 Windows 所在盘（系统盘），永久禁止写入");
        if (d.IsBoot) return new AccessVerdict(AccessLevel.HardForbidden, "这块盘上能找到 Windows 引导结构（或引导结构无法确认），永久禁止写入");
        if (d.HasPageFile) return new AccessVerdict(AccessLevel.HardForbidden, "这块盘承载页面文件/卷，永久禁止写入");
        if (d.IsReadOnly) return new AccessVerdict(AccessLevel.HardForbidden, "盘处于只读状态（写保护开关？），无法写入");
        if (d.IsOffline) return new AccessVerdict(AccessLevel.HardForbidden, "盘处于离线状态，Windows 无法访问其分区，拒绝写入");
        if (d.Size <= 0) return new AccessVerdict(AccessLevel.HardForbidden, "盘容量读到 0，信息不可信，拒绝写入");

        if (p.MustBeUsb && !IsUsbBus(d.BusType))
            return new AccessVerdict(AccessLevel.PolicyRejected,
                "目标不是 USB 设备（BusType=" + d.BusType + "）。安装器面向 U 盘；确需写其他设备请用 TargetPolicy.ForTesting(false, …) 显式放宽");
        if (d.Size < p.MinSizeBytes)
            return new AccessVerdict(AccessLevel.PolicyRejected,
                "容量 " + IoUtil.Human(d.Size) + " 小于下限 " + IoUtil.Human(p.MinSizeBytes));

        return new AccessVerdict(AccessLevel.Allowed,
            p.MustBeUsb ? "USB 可移动盘，非系统/引导/页面文件盘" : "已放宽策略（MustBeUsb=false），非 USB 目标");
    }

    private static bool IsUsbBus(string bus) =>
        bus.Equals(Win32.BUS_TYPE_USB, StringComparison.OrdinalIgnoreCase) ||
        bus.Equals("SD", StringComparison.OrdinalIgnoreCase);

    // ================= 实现 =================

    private static List<DiskCandidate> ScanInternal(TargetPolicy policy, out int opened, out int denied)
    {
        opened = 0;
        denied = 0;

        VolumeInventory vols = VolumeInventory.Build();
        string sysDrive = SystemDriveLetter();
        int systemDisk = vols.DiskOfDriveLetter(sysDrive);
        (Dictionary<int, string> pageFileDisks, bool pageFileUnknown, string pageFileDetail) = PageFiles.Resolve(vols);
        InstallerLog.Write("系统盘符 " + (sysDrive.Length > 0 ? sysDrive : "(未知)") + " → 物理盘 #" +
            systemDisk.ToString(CultureInfo.InvariantCulture) + "；卷 " + vols.Entries.Count + " 个；页面文件: " + pageFileDetail);

        var results = new List<DiskCandidate>();
        for (int n = 0; n < MaxDiskNumber; n++)
        {
            DiskInfo? info = ProbeOne(n, policy, vols, systemDisk, pageFileDisks, pageFileUnknown, pageFileDetail, ref opened, ref denied);
            if (info is null) continue;
            AccessVerdict v = Decide(info, policy);
            results.Add(new DiskCandidate(info, v));
        }
        return results;
    }

    private static DiskInfo? ProbeOne(
        int number, TargetPolicy policy, VolumeInventory vols, int systemDisk,
        Dictionary<int, string> pageFileDisks, bool pageFileUnknown, string pageFileDetail,
        ref int opened, ref int denied)
    {
        string dev = @"\\.\PhysicalDrive" + number.ToString(CultureInfo.InvariantCulture);
        // 枚举手必须与已挂载的文件系统共享读写，否则打不开；写盘走另一条独占路（Flasher）。
        SafeFileHandle? h = Win32.OpenPath(dev, Win32.GENERIC_READ,
            Win32.FILE_SHARE_READ | Win32.FILE_SHARE_WRITE, out int err);
        if (h is null)
        {
            if (err is Win32.ERROR_FILE_NOT_FOUND or Win32.ERROR_NO_SUCH_DEVICE) return null;
            if (err == Win32.ERROR_ACCESS_DENIED) denied++;
            return null;
        }

        try
        {
            opened++;
            // 几何
            byte[] geo = new byte[64];
            if (Win32.Ioctl(h, Win32.IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, geo, out int geoErr) < 32)
            {
                // 打不开却报别的错：如实记，不冒充"没这块盘"
                InstallerLog.Write($"disk#{number}: GEOMETRY_EX 失败 {Win32.DeviceIoctlErrorName(geoErr)}");
                return null;
            }
            long size = unchecked((long)BinaryPrimitives.ReadUInt64LittleEndian(geo.AsSpan(24)));
            int sector = (int)BinaryPrimitives.ReadUInt32LittleEndian(geo.AsSpan(20));

            // 总线 + 型号/序列号
            (string bus, string model, string? serial) = Storage.Query(h);

            // 分区布局（Windows 视角）
            PartitionStyle style = Storage.QueryLayout(h);

            // 只读/离线：IOCTL_DISK_IS_WRITABLE 能同时盖住这两种状态，区别不了就都当不能写
            (bool readOnly, bool offline) = ProbeWritable(h, number);

            List<VolumeBrief> myVols = vols.ForDisk(number);

            bool isSystem = systemDisk == number;
            bool hasPageFile = pageFileUnknown || pageFileDisks.ContainsKey(number);
            bool marker = BootMarker.PresentOnDisk(number, myVols, vols, style, out string bootDetail);
            bool isBoot = isSystem || marker;

            string friendly = string.IsNullOrWhiteSpace(model) ? "Disk #" + number.ToString(CultureInfo.InvariantCulture) : model.Trim();

            var info = new DiskInfo(
                number, friendly, string.IsNullOrWhiteSpace(serial) ? null : serial.Trim(),
                string.IsNullOrWhiteSpace(bus) ? "Unknown" : bus, size,
                isBoot, isSystem, readOnly, offline, hasPageFile, style, myVols);

            if (pageFileUnknown)
                InstallerLog.Write($"disk#{number}: 页面文件归属判不准 → 按 HasPageFile 拒绝（{pageFileDetail}）");
            if (bootDetail.Length > 0)
                InstallerLog.Write($"disk#{number}: 引导判定 — {bootDetail}");
            if (sector is > 0 and not Gpt.GptOffsets.Sector)
                InstallerLog.Write($"disk#{number}: 扇区尺寸 = {sector}（非 512，raw 镜像布局不适用，Flasher 会拒绝）");

            return info;
        }
        finally { h.Dispose(); }
    }

    private static (bool ReadOnly, bool Offline) ProbeWritable(SafeFileHandle h, int number)
    {
        byte[] outBuf = new byte[4];
        if (Win32.Ioctl(h, Win32.IOCTL_DISK_IS_WRITABLE, outBuf, out int err) >= 4)
        {
            // 查询成功：返回 1 = 可写。返回 0 = 盘自己报告不可写（写保护开关 / 介质只读），这是硬信号。
            if (BinaryPrimitives.ReadUInt32LittleEndian(outBuf) != 0) return (false, false);
            InstallerLog.Write("disk#" + number.ToString(CultureInfo.InvariantCulture) +
                ": IS_WRITABLE=0（盘自报不可写）→ IsReadOnly=true");
            return (true, false);
        }
        // 查询失败不代表盘只读（离线/介质关闭/权限都可能），这里不下硬结论：
        // 真正能不能写由 Flasher 的独占打开 + 写第一块决定，那才是权威判据。
        InstallerLog.Write("disk#" + number.ToString(CultureInfo.InvariantCulture) +
            ": IS_WRITABLE 查询失败 " + Win32.DeviceIoctlErrorName(err) + " → 不据此判只读，交给独占打开验证");
        return (false, false);
    }

    /// <summary>
    /// 系统盘符。四个来源按可靠性依次尝试，任一拿到就用；全失败返回空串
    /// （上层据此走"判不准即拒"）。写死 SystemDrive 环境变量是不够的——
    /// 服务/计划任务上下文里它可能缺失，所以补上 Win32 与 shell 路径来源。
    /// </summary>
    private static string SystemDriveLetter()
    {
        foreach (string raw in SystemDriveCandidates())
        {
            if (raw.Length >= 2 && raw[1] == ':') return raw[..2];
        }
        InstallerLog.Write("拿不到系统盘符（四个来源全失败）→ 所有盘按判不准处理");
        return string.Empty;
    }

    private static IEnumerable<string> SystemDriveCandidates()
    {
        string? env = Environment.GetEnvironmentVariable("SystemDrive");
        if (!string.IsNullOrEmpty(env)) yield return env;

        var sb = new StringBuilder(320);
        uint n = Win32.GetSystemWindowsDirectory(sb, sb.Capacity);
        if (n > 0 && n < (uint)sb.Capacity) yield return sb.ToString(0, (int)n);

        string win = Environment.GetFolderPath(Environment.SpecialFolder.Windows);
        if (!string.IsNullOrEmpty(win)) yield return win;

        string sys = Environment.GetFolderPath(Environment.SpecialFolder.System);
        if (!string.IsNullOrEmpty(sys)) yield return sys;
    }
}

/// <summary>IOCTL_STORAGE_QUERY_PROPERTY 的两个描述符解析（偏移量是变长的，只能手工指）。</summary>
internal static class Storage
{
    private const int StorageDeviceProperty = 0;
    private const int StorageAdapterProperty = 1;

    internal static (string Bus, string Model, string? Serial) Query(SafeFileHandle h)
    {
        string bus = QueryAdapter(h);
        (string model, string? serial) = QueryDevice(h);
        return (bus, model, serial);
    }

    private static string QueryAdapter(SafeFileHandle h)
    {
        // STORAGE_PROPERTY_QUERY { PropertyId(4); QueryType(4); AdditionalParameters[1] }
        byte[] input = new byte[12];
        BinaryPrimitives.WriteInt32LittleEndian(input, StorageAdapterProperty);
        BinaryPrimitives.WriteInt32LittleEndian(input.AsSpan(4), 0); // PropertyStandardQuery
        byte[] output = new byte[512];
        if (!Win32.IoctlWithInput(h, Win32.IOCTL_STORAGE_QUERY_PROPERTY, input, output, out int err))
        {
            InstallerLog.Write("STORAGE_ADAPTER_DESCRIPTOR 查询失败 " + Win32.DeviceIoctlErrorName(err));
            return "Unknown";
        }
        // STORAGE_ADAPTER_DESCRIPTOR（winioctl.h 官方定义，已逐字节对照本机实测）：
        //   DWORD Version(0) Size(4) MaximumTransferLength(8) MaximumPhysicalPages(12) AlignmentMask(16)
        //   BOOLEAN AdapterUsesPio(20) AdapterScansDown(21) CommandQueueing(22) AcceleratedTransfer(23)
        //   BYTE BusType(24) WORD BusMajorVersion(26) WORD BusMinorVersion(28) BYTE SrbType(30) BYTE AddressType(31)
        // **BusType 是 1 个 BYTE，在偏移 24**，整个结构 32 字节（本机实测 Size=32 吻合）。
        // 这里栽过两次，都记下来免得再犯：按 4 字节读 24 → 0x00020011（把 BusType=0x11 和
        // BusMajorVersion=2 拼成一个数）；改成读 20 → 0x01010002（那其实是四个 BOOLEAN 标志）。
        // 偏移 24 从头到尾是对的，错的是宽度。
        uint structSize = BinaryPrimitives.ReadUInt32LittleEndian(output.AsSpan(4));
        if (structSize < 25)
        {
            LogAdapterAnomaly(output, structSize, "Size<25，装不下 BusType");
            return "Unknown";
        }
        uint busType = output[24];
        if (busType > Win32.BUS_CODE_MAX)
        {
            // 总线码超出已知枚举：不猜，按"认不出来"处理，让 Decide 走 PolicyRejected（fail closed），
            // 绝不能因为解析失败就当成 U 盘放行。
            LogAdapterAnomaly(output, structSize, $"BusType@24=0x{busType:X2} 超出枚举");
            return "Unknown";
        }
        return Win32.BusTypeName(busType);
    }

    /// <summary>
    /// 解析异常时把原始字节落日志。结构体布局这事本轮已经猜错两次，
    /// 没有原始字节就只能继续猜——让字节自己说话是唯一能收敛的办法。
    /// </summary>
    private static void LogAdapterAnomaly(byte[] output, uint structSize, string why)
    {
        InstallerLog.Write($"disk: STORAGE_ADAPTER_DESCRIPTOR 异常 Size={structSize} {why} " +
            $"raw={Convert.ToHexString(output.AsSpan(0, Math.Min(32, output.Length)))} → 按未知总线处理");
    }

    private static (string Model, string? Serial) QueryDevice(SafeFileHandle h)
    {
        byte[] input = new byte[12];
        BinaryPrimitives.WriteInt32LittleEndian(input, StorageDeviceProperty);
        byte[] output = new byte[1024];
        if (!Win32.IoctlWithInput(h, Win32.IOCTL_STORAGE_QUERY_PROPERTY, input, output, out int err))
        {
            InstallerLog.Write("STORAGE_DEVICE_DESCRIPTOR 查询失败 " + Win32.DeviceIoctlErrorName(err));
            return ("", null);
        }
        // STORAGE_DEVICE_DESCRIPTOR（winioctl.h 官方定义）：
        //   DWORD Version(0) Size(4)
        //   BYTE DeviceType(8) DeviceTypeModifier(9) BOOLEAN RemovableMedia(10) BOOLEAN CommandQueueing(11)
        //   DWORD VendorIdOffset(12) ProductIdOffset(16) ProductRevisionOffset(20) SerialNumberOffset(24)
        //   STORAGE_BUS_TYPE BusType(28)  DWORD RawPropertiesLength(32)  BYTE RawDeviceProperties(36)
        // 原先按 20/24/32 读三个字符串偏移，整体错位一档：读出来的是"固件版本 + 序列号"，
        // 于是界面上 SanDisk 显示成「1.00 4C530000060112120404」而不是「SanDisk Ultra USB 3.0」。
        uint size = BinaryPrimitives.ReadUInt32LittleEndian(output.AsSpan(4));
        int limit = size > 0 && size <= output.Length ? (int)size : output.Length;
        uint vendorOff = BinaryPrimitives.ReadUInt32LittleEndian(output.AsSpan(12));
        uint productOff = BinaryPrimitives.ReadUInt32LittleEndian(output.AsSpan(16));
        uint serialOff = BinaryPrimitives.ReadUInt32LittleEndian(output.AsSpan(24));

        string vendor = ReadAsciiZ(output, vendorOff, limit);
        string product = ReadAsciiZ(output, productOff, limit);
        string serial = ReadAsciiZ(output, serialOff, limit);

        string model = (vendor + " " + product).Trim();
        return (model, string.IsNullOrEmpty(serial) ? null : serial);
    }

    private static string ReadAsciiZ(byte[] buf, uint offset, int limit)
    {
        // 偏移 0 表示"该字段不存在"，不是空字符串
        if (offset == 0 || offset >= limit) return "";
        int end = (int)offset;
        while (end < limit && buf[end] != 0) end++;
        return Encoding.ASCII.GetString(buf, (int)offset, end - (int)offset).Trim();
    }

    internal static PartitionStyle QueryLayout(SafeFileHandle h)
    {
        // DRIVE_LAYOUT_INFORMATION_EX 的分区项数组很长（128×144B），给足缓冲区；
        // 只解析头 8 字节（PartitionStyle + PartitionCount），避免踩 union 对齐的坑。
        byte[] outBuf = new byte[64 * 1024];
        if (Win32.Ioctl(h, Win32.IOCTL_DISK_GET_DRIVE_LAYOUT_EX, outBuf, out int err) < 8)
        {
            if (err != Win32.ERROR_INSUFFICIENT_BUFFER)
                InstallerLog.Write("GET_DRIVE_LAYOUT_EX 失败 " + Win32.DeviceIoctlErrorName(err));
            return PartitionStyle.Unknown;
        }
        int styleRaw = BinaryPrimitives.ReadInt32LittleEndian(outBuf);
        return styleRaw switch
        {
            Win32.PARTITION_STYLE_GPT => PartitionStyle.GPT,
            Win32.PARTITION_STYLE_MBR => PartitionStyle.MBR,
            Win32.PARTITION_STYLE_RAW => PartitionStyle.Raw,
            _ => PartitionStyle.Unknown,
        };
    }
}

/// <summary>
/// 全盘卷清单：卷 GUID 路径、盘符、文件系统、容量、落在哪块物理盘。
/// 用来把"Windows 目录所在盘"和"页面文件所在盘"映射到物理盘号。
/// </summary>
internal sealed class VolumeInventory
{
    internal sealed record Entry(string GuidPath, string? DriveLetter, string FileSystem, long Size, int[] Disks, bool Inspectable);

    private readonly List<Entry> _entries = [];
    internal IReadOnlyList<Entry> Entries => _entries;

    internal static VolumeInventory Build()
    {
        var inv = new VolumeInventory();
        var sb = new StringBuilder(56); // \\?\Volume{guid}\ = 49 + NUL
        IntPtr find = Win32.FindFirstVolume(sb, sb.Capacity);
        if (find == IntPtr.Zero || find == new IntPtr(-1))
        {
            InstallerLog.Write("FindFirstVolume 失败 Win32=" + Marshal.GetLastWin32Error() + "（卷枚举不可用，系统盘/页面文件判定会走保守路线）");
            return inv;
        }
        try
        {
            do
            {
                string vp = IoUtil.TrimNulls(sb.ToString());
                if (vp.Length > 0) inv.AddVolume(vp);
            }
            while (Win32.FindNextVolume(find, sb, sb.Capacity));
        }
        finally { Win32.FindVolumeClose(find); }
        return inv;
    }

    private void AddVolume(string guidPath)
    {
        string? letter = null;
        var names = new StringBuilder(1024);
        if (Win32.GetVolumePathNamesForVolumeName(guidPath, names, names.Capacity, out _))
        {
            foreach (string mp in names.ToString().Split('\0', StringSplitOptions.RemoveEmptyEntries))
            {
                if (mp.Length == 3 && mp[1] == ':' && mp[2] == '\\') { letter = mp[..2]; break; }
            }
        }

        string fs = "";
        long size = 0;
        bool inspectable = false;
        int[] disks = [];

        // 打开卷根有两条路：FILE_READ_ATTRIBUTES 是查询类 IOCTL/卷信息的最小权限，
        // 被拒时再退到 GENERIC_READ。拿不到句柄就必须让 Inspectable=false —— 上层据此判"引导结构不可确认"。
        SafeFileHandle? vh = OpenVolume(guidPath, Win32.FILE_READ_ATTRIBUTES) ?? OpenVolume(guidPath, Win32.GENERIC_READ);
        if (vh is not null)
        {
            try
            {
                var label = new StringBuilder(261);
                var fsb = new StringBuilder(261);
                if (Win32.GetVolumeInformationByHandle(vh, label, label.Capacity, IntPtr.Zero, IntPtr.Zero,
                        out _, fsb, fsb.Capacity))
                {
                    fs = IoUtil.TrimNulls(fsb.ToString());
                    inspectable = true;
                }
                disks = QueryExtents(vh);
            }
            finally { vh.Dispose(); }
        }
        else
        {
            InstallerLog.Write("卷 " + guidPath + " 打不开（FILE_READ_ATTRIBUTES 与 GENERIC_READ 均失败）→ 视为不可确认");
        }

        if (Win32.GetDiskFreeSpaceEx(guidPath, out _, out long total, out _)) size = total;
        if (letter is not null && Win32.GetDiskFreeSpaceEx(letter + @"\", out _, out long t2, out _) && t2 > 0) size = t2;

        _entries.Add(new Entry(guidPath, letter, fs, size, disks, inspectable));
    }

    private static SafeFileHandle? OpenVolume(string guidPath, uint access) =>
        Win32.OpenPath(guidPath, access,
            Win32.FILE_SHARE_READ | Win32.FILE_SHARE_WRITE | Win32.FILE_SHARE_DELETE, out _);

    private static int[] QueryExtents(SafeFileHandle vh)
    {
        byte[] outBuf = new byte[4096];
        if (Win32.Ioctl(vh, Win32.IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, outBuf, out _) < 16) return [];
        int count = (int)BinaryPrimitives.ReadUInt32LittleEndian(outBuf);
        if (count is <= 0 or > 64) return [];
        var list = new List<int>(count);
        for (int i = 0; i < count; i++)
        {
            int off = 8 + i * 24; // DISK_EXTENT 含 LARGE_INTEGER，数组从偏移 8 开始，每项 24 字节
            if (off + 8 > outBuf.Length) break;
            list.Add((int)BinaryPrimitives.ReadUInt32LittleEndian(outBuf.AsSpan(off)));
        }
        return [.. list];
    }

    /// <summary>盘符（"C:"）所在物理盘号；找不到返回 -1。</summary>
    internal int DiskOfDriveLetter(string drive)
    {
        if (string.IsNullOrEmpty(drive)) return -1;
        string want = drive.Length >= 2 ? drive[..2] : drive;
        Entry? e = _entries.Find(x => string.Equals(x.DriveLetter, want, StringComparison.OrdinalIgnoreCase));
        if (e is null)
        {
            // 有盘符却查不到卷：可能卷枚举失败，也可能盘符属于影子副本。用 GUID 路径再试一次。
            var sb = new StringBuilder(64);
            if (Win32.GetVolumeNameForVolumeMountPoint(want + @"\", sb, sb.Capacity))
            {
                string gp = IoUtil.TrimNulls(sb.ToString());
                Entry? f = _entries.Find(x => string.Equals(x.GuidPath, gp, StringComparison.OrdinalIgnoreCase));
                if (f is not null && f.Disks.Length > 0) return f.Disks[0];
                // 卷清单里没有它 → 枚举不完整 → 交给调用方按"判不准"处理
            }
            return -1;
        }
        return e.Disks.Length > 0 ? e.Disks[0] : -1;
    }

    internal List<VolumeBrief> ForDisk(int diskNumber)
    {
        var list = new List<VolumeBrief>();
        foreach (Entry e in _entries)
        {
            if (Array.IndexOf(e.Disks, diskNumber) < 0) continue;
            char? letter = e.DriveLetter is { Length: 2 } dl ? dl[0] : null;
            string name = e.GuidPath;
            list.Add(new VolumeBrief(name, letter, e.FileSystem, e.Size));
        }
        return list;
    }

    /// <summary>该盘上有没有卷"完全无法查看内容"（用来判断引导结构是否可确认）。</summary>
    internal bool AnyVolumeUninspectable(int diskNumber)
    {
        foreach (Entry e in _entries)
        {
            if (Array.IndexOf(e.Disks, diskNumber) < 0) continue;
            if (!e.Inspectable) return true;
        }
        return false;
    }

    internal IEnumerable<Entry> ForDiskEntries(int diskNumber)
    {
        foreach (Entry e in _entries)
            if (Array.IndexOf(e.Disks, diskNumber) >= 0) yield return e;
    }
}

/// <summary>
/// 引导结构判定。原则：能证明"不是微软的引导"才放行，证明不了就拒。
/// EasyEFI 模板自身的 BOOTX64/BOOTAA64 分区是 ESP 但只装 EFI\BOOT\*.efi，
/// 不含 EFI\Microsoft 也不含 boot\BCD，所以不会被误判 —— 反过来，
/// 任何带微软引导文件、或带 ESP 却读不到内容的盘，一律硬拒。
/// </summary>
internal static class BootMarker
{
    private static readonly string[] Markers =
    [
        @"EFI\Microsoft\Boot\BCD",
        @"EFI\Microsoft\Boot",
        @"boot\BCD",
        @"NTLDR",
        @"boot.ini",
    ];

    internal static bool PresentOnDisk(int diskNumber, IReadOnlyList<VolumeBrief> vols, VolumeInventory inv, PartitionStyle style, out string detail)
    {
        detail = "";
        if (vols.Count == 0)
        {
            // 没有任何已识别的卷：要么盘是空的（安全），要么 Windows 根本没挂载/挂载信息拿不到（不安全）。
            // 分区表里有 GPT/MBR 结构却看不到卷 → 判不准 → 拒。
            if (style is PartitionStyle.GPT or PartitionStyle.MBR)
            {
                detail = "盘上有分区表但没有任何可访问卷，无法确认是否含引导结构";
                return true;
            }
            return false;
        }

        bool sawEapOrRaw = style is PartitionStyle.GPT or PartitionStyle.MBR;
        bool anyUninspectable = inv.AnyVolumeUninspectable(diskNumber);
        foreach (VolumeBrief vb in vols)
        {
            string root = vb.Name.EndsWith("\\", StringComparison.Ordinal) ? vb.Name : vb.Name + "\\";
            foreach (string m in Markers)
            {
                try
                {
                    if (File.Exists(root + m) || Directory.Exists(root + m))
                    {
                        detail = "卷 " + vb.Name + " 上发现 " + m;
                        return true;
                    }
                }
                catch (Exception ex)
                {
                    anyUninspectable = true;
                    detail = "卷 " + vb.Name + " 检查 " + m + " 时异常: " + ex.GetType().Name;
                }
            }
        }

        if (anyUninspectable && sawEapOrRaw)
        {
            detail = (detail.Length > 0 ? detail + "；" : "") + "盘上有分区表且部分卷无法读取内容，按引导盘处理";
            return true;
        }
        return false;
    }
}

/// <summary>
/// 页面文件归属。读 HKLM\...\Session Manager\Memory Management 的
/// PagingFiles / ExistingPageFiles（advapi32 直读，不引 Microsoft.Win32.Registry 包）。
///
/// 分级规则（Classify，纯函数可单测）：
///   1) 盘符形式（"C:\pagefile.sys …"、"\??\D:\…"、"?:\…"）是权威来源：映射不到 → unknown=true
///      （unknown=true 时所有盘按 HasPageFile 硬拒 —— 判不准就当系统盘）。
///   2) \Device\HarddiskVolumeN 形式的设备路径只做补充：映射成本高（要摸 OBJECT_MANAGER 命名空间），
///      只在"盘符形式一条都没映射上"时才把局面推向 unknown，否则不掺和。
///      少了这条规则，凡配了页面文件的正常机器都会因为 ExistingPageFiles 全是设备路径而拒绝一切盘。
/// </summary>
internal static class PageFiles
{
    private const string MmKey = @"SYSTEM\CurrentControlSet\Control\Session Manager\Memory Management";

    internal sealed record Classification(
        Dictionary<int, string> Disks,
        bool Unknown,
        int Mapped,
        int UnmappableLetter,
        int DeviceOnly,
        string Detail);

    /// <summary>
    /// letterToDisk: "C:" → 物理盘号（拿不到返回 -1）；systemDisk 用于解析 "?:\pagefile.sys" 占位。
    /// </summary>
    internal static Classification Classify(string[] configured, string[] existing, Func<string, int> letterToDisk, int systemDisk)
    {
        var map = new Dictionary<int, string>();
        int mapped = 0, unmappableLetter = 0, deviceOnly = 0;

        void Feed(string raw, string source)
        {
            string entry = raw.Trim();
            if (entry.Length == 0) return;
            // 形如 "\??\C:\pagefile.sys 8192 16384" / "?:\pagefile.sys" / "\SystemRoot\pagefile.sys"
            //      / "\Device\HarddiskVolume3\pagefile.sys"
            string path = entry.Split(' ')[0];
            if (path.StartsWith(@"\??\", StringComparison.Ordinal)) path = path[4..];

            if (path.StartsWith(@"\SystemRoot\", StringComparison.OrdinalIgnoreCase))
            {
                if (systemDisk < 0) { unmappableLetter++; return; }
                map[systemDisk] = @"\SystemRoot " + source;
                mapped++;
                return;
            }

            if (path.Length >= 2 && path[1] == ':')
            {
                string letter = path[..2];
                int disk = letter.Equals("?:", StringComparison.OrdinalIgnoreCase) ? systemDisk : letterToDisk(letter);
                if (disk < 0) { unmappableLetter++; return; }   // 盘符形式失配 → 判不准
                map[disk] = letter + " " + source;
                mapped++;
                return;
            }

            if (path.StartsWith(@"\Device\", StringComparison.Ordinal)) { deviceOnly++; return; }
            // 既不是盘符形式也不是设备形式：看不懂，按最坏情况算
            unmappableLetter++;
        }

        foreach (string s in configured) Feed(s, "PagingFiles");
        foreach (string s in existing) Feed(s, "ExistingPageFiles");

        bool unknown = unmappableLetter > 0 || (mapped == 0 && deviceOnly > 0 && (configured.Length + existing.Length) > 0);
        string detail = $"映射 {mapped} 条，盘符形式失配 {unmappableLetter} 条，设备路径 {deviceOnly} 条 → " +
                        (unknown ? "判不准，所有盘按 HasPageFile 硬拒" : map.Count + " 块盘承载页面文件");
        return new Classification(map, unknown, mapped, unmappableLetter, deviceOnly, detail);
    }

    internal static (Dictionary<int, string> Disks, bool Unknown, string Detail) Resolve(VolumeInventory inv)
    {
        if (!TryReadMultiSz("PagingFiles", out string[] configured, out string openErr))
            return (new Dictionary<int, string>(), true, "读不到 PagingFiles: " + openErr);
        TryReadMultiSz("ExistingPageFiles", out string[] existing, out _);

        if (configured.Length + existing.Length == 0)
            return (new Dictionary<int, string>(), false, "没有配置页面文件");

        int systemDisk = inv.DiskOfDriveLetter(Environment.GetEnvironmentVariable("SystemDrive") ?? "C:");
        Classification c = Classify(configured, existing, inv.DiskOfDriveLetter, systemDisk);
        return (c.Disks, c.Unknown, c.Detail);
    }

    private static bool TryReadMultiSz(string valueName, out string[] values, out string error)
    {
        values = [];
        error = "";
        if (Win32.RegOpenKeyEx(Win32.HKEY_LOCAL_MACHINE, MmKey, 0, Win32.KEY_READ | Win32.KEY_WOW64_64KEY, out IntPtr key) != 0)
        {
            error = "RegOpenKeyEx=" + Marshal.GetLastWin32Error();
            return false;
        }
        IntPtr data = IntPtr.Zero;
        try
        {
            int len = 0;
            int rc = Win32.RegQueryValueEx(key, valueName, IntPtr.Zero, out int type, IntPtr.Zero, ref len);
            if (rc != 0)
            {
                error = "RegQueryValueEx(" + valueName + ")=" + rc;
                return false;
            }
            if (type != Win32.REG_MULTI_SZ && type != Win32.REG_SZ)
            {
                error = valueName + " 类型不是 MULTI_SZ(" + type + ")";
                return false;
            }
            if (len <= 0) { values = []; return true; }
            data = Marshal.AllocHGlobal(len);
            rc = Win32.RegQueryValueEx(key, valueName, IntPtr.Zero, out _, data, ref len);
            if (rc != 0) { error = "二次读取失败 " + rc; return false; }
            values = ParseMultiSz(data, len);
            return true;
        }
        finally
        {
            if (data != IntPtr.Zero) Marshal.FreeHGlobal(data);
            Win32.RegCloseKey(key);
        }
    }

    private static string[] ParseMultiSz(IntPtr data, int len)
    {
        byte[] buf = new byte[len];
        Marshal.Copy(data, buf, 0, len);
        string text = Encoding.Unicode.GetString(buf);
        return text.Split('\0', StringSplitOptions.RemoveEmptyEntries);
    }
}

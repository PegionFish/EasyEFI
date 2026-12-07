using System.Buffers.Binary;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using Microsoft.Win32.SafeHandles;

namespace EasyEFI.Core;

/// <summary>
/// 读裸设备/镜像的公共小工具。语义照搬 flash-usb-win.ps1:69-101 的
/// Read-Raw / Get-RegionSha256（短读一律当错误，不许静默补零）。
/// </summary>
internal static class IoUtil
{
    internal const int HashBuf = 1 << 20;   // 1 MiB，哈希用
    internal const int WriteChunk = 8 << 20; // 8 MiB，写盘分块（PS:190 同款）

    internal static byte[] ReadExact(Stream s, long offset, int len, string what)
    {
        byte[] buf = new byte[len];
        if (offset != s.Position) s.Seek(offset, SeekOrigin.Begin);
        int read = 0;
        while (read < len)
        {
            int n = s.Read(buf, read, len - read);
            if (n <= 0)
                throw new IOException(what + " 短读：偏移 0x" + (offset + read).ToString("X", CultureInfo.InvariantCulture) +
                                      " 期望 " + len + " 字节，实得 " + read);
            read += n;
        }
        return buf;
    }

    internal static string Sha256Hex(Stream s)
    {
        using var sha = SHA256.Create();
        byte[] buf = new byte[HashBuf];
        int n;
        while ((n = s.Read(buf, 0, buf.Length)) > 0) sha.TransformBlock(buf, 0, n, null, 0);
        sha.TransformFinalBlock([], 0, 0);
        return ToHex(sha.Hash!);
    }

    internal static string ToHex(byte[] bytes)
    {
        var sb = new StringBuilder(bytes.Length * 2);
        foreach (byte b in bytes) sb.Append(b.ToString("x2", CultureInfo.InvariantCulture));
        return sb.ToString();
    }

    internal static string Human(long bytes)
    {
        const double kb = 1024.0;
        if (bytes < 1024) return bytes + " B";
        if (bytes < 1024 * 1024) return (bytes / kb).ToString("F1", CultureInfo.InvariantCulture) + " KiB";
        if (bytes < 1024L * 1024 * 1024) return (bytes / (kb * kb)).ToString("F1", CultureInfo.InvariantCulture) + " MiB";
        return (bytes / (kb * kb * 1024.0)).ToString("F2", CultureInfo.InvariantCulture) + " GiB";
    }


    internal static double Gib(long bytes) => bytes / (1024.0 * 1024.0 * 1024.0);

    /// <summary>把多行外部命令输出压成单行日志，避免撑爆 UI 面板。</summary>
    internal static string OneLine(string s) => s
        .Replace("\r\n", " | ", StringComparison.Ordinal)
        .Replace("\n", " | ", StringComparison.Ordinal)
        .Replace("\r", " | ", StringComparison.Ordinal);

    internal static string TrimNulls(string s)
    {
        int i = s.IndexOf('\0');
        return i < 0 ? s : s[..i];
    }
}

/// <summary>
/// 一趟前向流式写盘的同时算总 SHA-256 和每个分区区间的 SHA-256。
/// 为什么要合并：内嵌 payload 是 gzip 前向流，不可 seek；若照 PS 那样"先哈希镜像
/// 再重开镜像按分区哈希"，就要把 384 MiB 解压两到三遍。合并成一遍，
/// 既省时间又保证"哈希的对象 == 写下去的字节"。
/// </summary>
internal sealed class StreamHasher : IDisposable
{
    private readonly SHA256 _total = SHA256.Create();
    private readonly Region[] _regions;
    private long _pos;
    private bool _final;

    private sealed class Region(string name, long offset, long length)
    {
        public string Name { get; } = name;
        public long Offset { get; } = offset;
        public long End { get; } = offset + length;
        public SHA256 Sha { get; } = SHA256.Create();
        public long Fed { get; set; }
        public string? Hex { get; set; }
    }

    public StreamHasher(IEnumerable<(string Name, long Offset, long Length)> regions)
    {
        var list = new List<Region>();
        foreach ((string n, long o, long l) in regions)
        {
            if (o < 0 || l < 0) throw new ArgumentException("分区区间不能为负: " + n);
            list.Add(new Region(n, o, l));
        }
        _regions = [.. list];
    }

    public long BytesFed => _pos;

    public void Append(byte[] buf, int offset, int count)
    {
        if (_final) throw new ObjectDisposedException(nameof(StreamHasher));
        _total.TransformBlock(buf, offset, count, null, 0);
        long from = _pos, to = _pos + count;
        foreach (Region r in _regions)
        {
            long s = Math.Max(from, r.Offset), e = Math.Min(to, r.End);
            if (e <= s) continue;
            int so = offset + (int)(s - from);
            int len = (int)(e - s);
            r.Sha.TransformBlock(buf, so, len, null, 0);
            r.Fed += len;
        }
        _pos = to;
    }

    public string FinishTotal()
    {
        if (!_final)
        {
            _total.TransformFinalBlock([], 0, 0);
            _totalHex = ToHexLocal(_total.Hash!);
            foreach (Region r in _regions)
            {
                r.Sha.TransformFinalBlock([], 0, 0);
                r.Hex = ToHexLocal(r.Sha.Hash!);
            }
            _final = true;
        }
        return _totalHex!;
    }

    private string? _totalHex;

    /// <summary>某分区在本趟里实际喂进去的字节数与其哈希；没喂满会如实反映在 Fed 上。</summary>
    public (long Fed, string? Hex, bool Complete) RegionResult(string name)
    {
        Region? r = Array.Find(_regions, x => string.Equals(x.Name, name, StringComparison.OrdinalIgnoreCase));
        if (r is null) return (0, null, false);
        return (r.Fed, r.Hex, r.Fed == r.End - r.Offset);
    }

    public IReadOnlyList<(string Name, long Fed, long Length, string? Hex)> RegionSummary()
    {
        var outList = new List<(string, long, long, string?)>(_regions.Length);
        foreach (Region r in _regions) outList.Add((r.Name, r.Fed, r.End - r.Offset, r.Hex));
        return outList;
    }

    public void Dispose()
    {
        _total.Dispose();
        foreach (Region r in _regions) r.Sha.Dispose();
    }

    private static string ToHexLocal(byte[] bytes)
    {
        var sb = new StringBuilder(bytes.Length * 2);
        foreach (byte b in bytes) sb.Append(b.ToString("x2", CultureInfo.InvariantCulture));
        return sb.ToString();
    }
}

/// <summary>
/// 管理员判定：TokenElevation + Administrators 组成员双条件。
/// 不用 WindowsPrincipal（那个类型在纯 net*-windows 类库里不保证可用，且零依赖优先）。
/// </summary>
internal static class Elevation
{
    internal static (bool IsAdmin, string Detail) Check()
    {
        IntPtr token = IntPtr.Zero;
        IntPtr adminsSid = IntPtr.Zero;
        try
        {
            if (!Win32.OpenProcessToken(Win32.GetCurrentProcessHandle(), Win32.TOKEN_QUERY, out token))
                return (false, "OpenProcessToken 失败 Win32=" + Marshal.GetLastWin32Error());

            int elevSize = 4;
            int elevated = 0;
            IntPtr elev = Marshal.AllocHGlobal(elevSize);
            try
            {
                Marshal.WriteInt32(elev, 0);
                if (!Win32.GetTokenInformation(token, Win32.TokenElevation, elev, elevSize, out _))
                    return (false, "GetTokenInformation(TokenElevation) 失败 Win32=" + Marshal.GetLastWin32Error());
                elevated = Marshal.ReadInt32(elev);
                if (elevated == 0)
                    return (false, "进程未提升权限（UAC 未提权）");
            }
            finally { Marshal.FreeHGlobal(elev); }

            var authority = new Win32.SidIdentifierAuthority { Value = [0, 0, 0, 0, 0, (byte)Win32.SECURITY_NT_AUTHORITY] };
            // Administrators 的 SID 是 S-1-5-32-544：authority={0,0,0,0,0,5} + 两个子授权 (32, 544)。
            // 少写 SECURITY_BUILTIN_DOMAIN_RID 会造出 S-1-5-5-544 这种非法成员 SID，
            // CheckTokenMembership 直接回 ERROR_INVALID_MEMBER(1309) —— 实测踩过。
            if (!Win32.AllocateAndInitializeSid(ref authority, 2,
                    Win32.SECURITY_BUILTIN_DOMAIN_RID, Win32.DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, out adminsSid))
                return (elevated == 1, "AllocateAndInitializeSid 失败 Win32=" + Marshal.GetLastWin32Error() +
                    "，退化为只看 TokenIsElevated=" + elevated.ToString(CultureInfo.InvariantCulture));

            if (!Win32.CheckTokenMembership(token, adminsSid, out bool member))
                return (elevated == 1, "CheckTokenMembership 失败 Win32=" + Marshal.GetLastWin32Error() +
                    "，退化为只看 TokenIsElevated=" + elevated.ToString(CultureInfo.InvariantCulture));

            return (member && elevated == 1,
                member ? "属于 Administrators 且已提权（TokenIsElevated=" + elevated.ToString(CultureInfo.InvariantCulture) + "）"
                       : "已提权但不是 Administrators 成员");
        }
        finally
        {
            if (adminsSid != IntPtr.Zero) Win32.FreeSid(adminsSid);
            if (token != IntPtr.Zero) Win32.CloseHandle(token);
        }
    }
}

/// <summary>
/// CORE-API.md §7：日志落 %LOCALAPPDATA%\EasyEFI\installer.log。
/// 写日志失败绝不影响刷盘本身，所以一律吞异常（但吞掉这件事本身会进 observer）。
/// </summary>
internal static class InstallerLog
{
    private static readonly object Gate = new();
    private static string? _path;

    internal static string Path
    {
        get
        {
            if (_path is not null) return _path;
            string baseDir = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            if (string.IsNullOrEmpty(baseDir)) baseDir = System.IO.Path.GetTempPath();
            _path = System.IO.Path.Combine(baseDir, "EasyEFI", "installer.log");
            return _path;
        }
    }

    internal static void Write(string line)
    {
        try
        {
            lock (Gate)
            {
                string? dir = System.IO.Path.GetDirectoryName(Path);
                if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
                File.AppendAllText(Path,
                    "[" + DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture) + "] " + line + Environment.NewLine,
                    Encoding.UTF8);
            }
        }
        catch (Exception) { /* 日志不能成为失败原因 */ }
    }
}

/// <summary>把 observer 与文件日志粘在一起，保证两边看到同一份流水。</summary>
internal sealed class Sink(IFlashObserver obs)
{
    private readonly IFlashObserver _obs = obs;

    public void Log(string line)
    {
        InstallerLog.Write(line);
        try { _obs.OnLog(line); } catch { /* UI 回调不许打断刷盘 */ }
    }

    public void Step(FlashStep step)
    {
        string detail = step.Detail is null ? "" : " — " + step.Detail;
        InstallerLog.Write("STEP " + step.Name + " " + step.Status + detail +
                           " (" + step.Elapsed.TotalSeconds.ToString("F1", CultureInfo.InvariantCulture) + "s)");
        try { _obs.OnStep(step); } catch { }
    }

    public void Bytes(long done, long total)
    {
        try { _obs.OnBytesWritten(done, total); } catch { }
    }
}

/// <summary>
/// 统一的分步执行器：每步产出 FlashStep，异常不外泄（按契约全部塞进 FlashReport）。
/// </summary>
internal sealed class StepRunner(Sink sink, List<FlashStep> steps)
{
    private readonly Sink _sink = sink;
    private readonly List<FlashStep> _steps = steps;

    internal sealed class Abort(Exception ex, string stepName) : Exception("步骤 " + stepName + " 失败: " + ex.Message, ex)
    {
        public Exception Original { get; } = ex;
        public string StepName { get; } = stepName;
    }

    /// <summary>执行一步。失败登记 FlashStep 并抛 Abort，调用方立即收尾返回。</summary>
    internal void Step(string name, Func<string?> body)
    {
        var sw = System.Diagnostics.Stopwatch.StartNew();
        _sink.Log("→ " + name);
        try
        {
            string? detail = body();
            sw.Stop();
            var st = new FlashStep(name, StepStatus.Ok, detail, sw.Elapsed);
            _steps.Add(st);
            _sink.Step(st);
        }
        catch (OperationCanceledException)
        {
            sw.Stop();
            var st = new FlashStep(name, StepStatus.Failed, "已取消（盘处于半刷状态，按契约不做自动回滚）", sw.Elapsed);
            _steps.Add(st);
            _sink.Step(st);
            throw;
        }
        catch (Exception ex)
        {
            sw.Stop();
            var st = new FlashStep(name, StepStatus.Failed, ex.Message, sw.Elapsed);
            _steps.Add(st);
            _sink.Step(st);
            throw new Abort(ex, name);
        }
    }

    internal void Skip(string name, string why)
    {
        var st = new FlashStep(name, StepStatus.Skipped, why, TimeSpan.Zero);
        _steps.Add(st);
        _sink.Step(st);
    }
}

/// <summary>裸盘/文件目标统一抽象：写路径只有一条，SelfTest 用文件目标验的就是真代码。</summary>
internal sealed class RawTarget : IDisposable
{
    private readonly SafeFileHandle? _handle;

    private RawTarget(Stream io, long length, int sectorSize, bool isPhysical, string label, SafeFileHandle? handle)
    {
        Io = io;
        Length = length;
        SectorSize = sectorSize;
        IsPhysical = isPhysical;
        Label = label;
        _handle = handle;
    }

    public Stream Io { get; }
    public long Length { get; }
    public int SectorSize { get; }
    public bool IsPhysical { get; }
    public string Label { get; }
    /// <summary>裸盘句柄（IOCTL 用）；文件目标为 null。</summary>
    public SafeFileHandle? DiskHandle => IsPhysical ? _handle : null;

    public static RawTarget OpenFile(string path, bool writable)
    {
        var fs = new FileStream(path, writable ? FileMode.OpenOrCreate : FileMode.Open,
            writable ? FileAccess.ReadWrite : FileAccess.Read, FileShare.None);
        return new RawTarget(fs, fs.Length, Gpt.GptOffsets.Sector, false, path, null);
    }

    /// <summary>
    /// 打开 \\.\PhysicalDriveN。返回 false 时 target 为 null 且 error 是 win32 码 ——
    /// 这里刻意不用 null 当"成功但没数据"的哑值：误伤盘的代价远高于一行 if。
    /// </summary>
    public static bool OpenDisk(int number, FileAccess access, out RawTarget? target, out int error)
    {
        target = null;
        string devPath = @"\\.\PhysicalDrive" + number.ToString(CultureInfo.InvariantCulture);
        uint wa = 0;
        if ((access & FileAccess.Read) != 0) wa |= Win32.GENERIC_READ;
        if ((access & FileAccess.Write) != 0) wa |= Win32.GENERIC_WRITE;
        SafeFileHandle? h = Win32.OpenPath(devPath, wa, 0, out error);
        if (h is null) return false;
        try
        {
            long size = QueryDiskSize(h, out error);
            if (size <= 0) return false;
            int sector = QuerySectorSize(h, Gpt.GptOffsets.Sector);
            var fs = new FileStream(h, access, IoUtil.WriteChunk);
            // FileStream 接管句柄所有权，_handle 只用于 FlushFileBuffers / IOCTL，不再 Dispose。
            target = new RawTarget(fs, size, sector, true, devPath, h);
            return true;
        }
        catch
        {
            h.Dispose();
            throw;
        }
    }

    private static long QueryDiskSize(SafeFileHandle h, out int error)
    {
        byte[] buf = new byte[64];
        int got = Win32.Ioctl(h, Win32.IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, buf, out error);
        if (got < 32) return 0;
        // DISK_GEOMETRY_EX: Cylinders(8) MediaType(4) Tracks(4) Sect/Trk(4) Bytes/Sect(4) DiskSize(8)
        return unchecked((long)PeekU64(buf, 24));
    }

    private static int QuerySectorSize(SafeFileHandle h, int fallback)
    {
        byte[] buf = new byte[64];
        if (Win32.Ioctl(h, Win32.IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, buf, out _) < 32) return fallback;
        int sector = (int)PeekU32(buf, 20);
        return sector is > 0 and <= 65536 ? sector : fallback;
    }

    private static ulong PeekU64(byte[] b, int off) => BinaryPrimitives.ReadUInt64LittleEndian(b.AsSpan(off));

    private static uint PeekU32(byte[] b, int off) => BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(off));

    /// <summary>
    /// .NET（Core）里 Stream.Flush(bool) 已被移除，只剩 Flush()：FileStream.Flush() 本身
    /// 就会把内部缓冲推到设备，然后再 FlushViewOfFile + FlushFileBuffers 双保险落盘
    /// （对应 PS:204 的 $outFs.Flush($true)；见 Win32.FlushViewOfFile 的注释）。
    /// </summary>
    public void Flush()
    {
        Io.Flush();
        Win32.FlushViewOfFile(IntPtr.Zero, UIntPtr.Zero);
        if (_handle is { IsClosed: false, IsInvalid: false }) Win32.FlushFileBuffers(_handle);
    }

    public void Dispose()
    {
        Io.Dispose();
        _handle?.Dispose();
    }
}

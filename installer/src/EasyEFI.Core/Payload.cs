using System.Buffers.Binary;
using System.Globalization;
using System.Diagnostics;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using Microsoft.Win32.SafeHandles;

namespace EasyEFI.Core;

/// <summary>
/// payload 清单（installer/payload/payload-manifest.json 的镜像结构）。
/// 字段名与 CORE-API.md §payload 一致：imageBytes / sha256 / compressed / builtAt / git。
/// </summary>
public sealed record PayloadManifest(long ImageBytes, string Sha256, string Compressed, string BuiltAt, string Git)
{
    public static PayloadManifest FromJson(string json)
    {
        using JsonDocument doc = JsonDocument.Parse(json);
        JsonElement root = doc.RootElement;
        string Require(string name) =>
            root.TryGetProperty(name, out JsonElement e) && e.ValueKind == JsonValueKind.String
                ? e.GetString()!
                : throw new InvalidDataException("manifest 缺字段 " + name);
        long Bytes(string name) =>
            root.TryGetProperty(name, out JsonElement e) && e.ValueKind == JsonValueKind.Number
                ? e.GetInt64()
                : throw new InvalidDataException("manifest 缺字段 " + name);

        var m = new PayloadManifest(
            Bytes("imageBytes"),
            Require("sha256").Trim().ToLowerInvariant(),
            Require("compressed"),
            root.TryGetProperty("builtAt", out JsonElement b) && b.ValueKind == JsonValueKind.String ? b.GetString()! : "",
            root.TryGetProperty("git", out JsonElement g) && g.ValueKind == JsonValueKind.String ? g.GetString()! : "");
        if (m.Compressed is not null && !m.Compressed.Equals("gzip", StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("manifest 声明的压缩算法不是 gzip: " + m.Compressed);
        if (m.ImageBytes <= 0) throw new InvalidDataException("manifest imageBytes <= 0");
        if (m.Sha256.Length != 64) throw new InvalidDataException("manifest sha256 不是 64 个十六进制字符");
        return m;
    }

    public string ToJson()
    {
        var sb = new StringBuilder(256);
        sb.Append('{');
        sb.Append("\"imageBytes\":").Append(ImageBytes.ToString(CultureInfo.InvariantCulture)).Append(',');
        sb.Append("\"sha256\":\"").Append(Sha256).Append("\",");
        sb.Append("\"compressed\":\"").Append(Compressed).Append("\",");
        sb.Append("\"builtAt\":\"").Append(BuiltAt).Append("\",");
        sb.Append("\"git\":\"").Append(Git).Append('"');
        sb.Append('}');
        return sb.ToString();
    }
}

internal static class PayloadProbe
{
    /// <summary>gzip 魔数 1f 8b（RFC 1952）。裸 .img 首字节是保护性 MBR 的跳转指令 0xEB 或 0x00。</summary>
    internal static bool LooksGzip(byte[] head) => head.Length >= 2 && head[0] == 0x1F && head[1] == 0x8B;
}

/// <summary>
/// 磁盘上的 payload：接受 .gz（gzip 流式解压）或裸 .img（直读）。
/// 也接受 payload-manifest.json —— 此时按清单到同目录找镜像（APP 的"选已有镜像"入口允许这样）。
/// UncompressedLength/Sha256 是惰性的：没有清单时第一次取会整趟解压算哈希并缓存，
/// 所以 SelfTest / 开发路径要预留这一趟的时间；有清单则直接用清单值。
/// </summary>
public sealed class FilePayload : IPayloadSource
{
    private readonly string _path;
    private readonly bool _gzip;
    private readonly long _declaredLength;
    private readonly string? _declaredSha;
    private long _length;
    private string? _sha;

    public FilePayload(string path, PayloadManifest? manifest = null)
    {
        ArgumentNullException.ThrowIfNull(path);
        // APP 的文件对话框允许用户直接选 payload-manifest.json —— 那就按清单去邻目录找镜像。
        if (path.EndsWith(".json", StringComparison.OrdinalIgnoreCase))
        {
            if (manifest is not null)
                throw new ArgumentException("给了清单文件路径又给了清单对象，二选一", nameof(manifest));
            manifest = PayloadManifest.FromJson(File.ReadAllText(path));
            path = ResolveImageBesideManifest(path, manifest)
                ?? throw new FileNotFoundException("清单旁边找不到镜像文件（试了 " +
                   string.Join(", ", CandidateImageNames()) + "）", path);
        }

        _path = path;
        if (!File.Exists(path)) throw new FileNotFoundException("payload 文件不存在", path);
        byte[] head = new byte[4];
        using (var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 4))
        {
            int n = fs.Read(head, 0, head.Length);
            if (n < 2) throw new InvalidDataException("payload 文件过小: " + path);
        }
        _gzip = PayloadProbe.LooksGzip(head);
        _declaredLength = manifest is not null ? manifest.ImageBytes : 0;
        _declaredSha = manifest?.Sha256;
        if (!_gzip && manifest is not null && manifest.ImageBytes != new FileInfo(path).Length)
            throw new InvalidDataException("裸镜像尺寸与清单不符: " +
                new FileInfo(path).Length.ToString(CultureInfo.InvariantCulture) + " != " +
                manifest.ImageBytes.ToString(CultureInfo.InvariantCulture));
        if (_gzip && manifest is not null && new FileInfo(path).Length == 0)
            throw new InvalidDataException("gzip payload 文件为空: " + path);
    }

    private static string[] CandidateImageNames() =>
    [
        "easyefi-integrated.img.gz", "easyefi-integrated.img", "payload.img.gz", "payload.img",
    ];

    private static string? ResolveImageBesideManifest(string manifestPath, PayloadManifest manifest)
    {
        string? dir = System.IO.Path.GetDirectoryName(System.IO.Path.GetFullPath(manifestPath));
        if (dir is null) return null;
        foreach (string name in CandidateImageNames())
        {
            string candidate = System.IO.Path.Combine(dir, name);
            if (!File.Exists(candidate)) continue;
            var fi = new FileInfo(candidate);
            // 裸镜像能直接对尺寸；gzip 只能对"非空"这个最低要求，SHA 留给惰性核算
            if (!name.EndsWith(".gz", StringComparison.OrdinalIgnoreCase) && fi.Length != manifest.ImageBytes) continue;
            if (name.EndsWith(".gz", StringComparison.OrdinalIgnoreCase) && fi.Length == 0) continue;
            return candidate;
        }
        return null;
    }

    public string Path => _path;
    public bool IsCompressed => _gzip;
    public string Name => System.IO.Path.GetFileName(_path);
    /// <summary>清单里声明的 SHA（没有清单则 null）。读它不会触发惰性整趟解压。</summary>
    public string? DeclaredSha256 => _declaredSha;
    /// <summary>清单里声明的原始长度（没有清单则 0）。同上，不触发计算。</summary>
    public long DeclaredLength => _declaredLength;

    public long UncompressedLength
    {
        get
        {
            if (_length > 0) return _length;
            if (_declaredLength > 0) { _length = _declaredLength; return _length; }
            ComputeIfUnknown();
            return _length;
        }
    }

    public string UncompressedSha256
    {
        get
        {
            if (_sha is not null) return _sha;
            if (_declaredSha is { Length: 64 } s) { _sha = s; return s; }
            ComputeIfUnknown();
            return _sha!;
        }
    }

    private void ComputeIfUnknown()
    {
        long len = 0;
        string hex;
        using (Stream s = OpenDecompressed())
        using (var counting = new CountingStream(s))
        {
            hex = IoUtil.Sha256Hex(counting);
            len = counting.Bytes;
        }
        if (_length > 0 && _length != len)
            throw new InvalidDataException("解压长度与已知值不符: " + len + " != " + _length);
        _length = len;
        _sha = hex;
    }

    public Stream OpenDecompressed()
    {
        var fs = new FileStream(_path, FileMode.Open, FileAccess.Read, FileShare.Read, 1 << 20, FileOptions.SequentialScan);
        if (!_gzip) return fs;
        return new System.IO.Compression.GZipStream(fs, System.IO.Compression.CompressionMode.Decompress, leaveOpen: false);
    }

    /// <summary>
    /// 裸镜像落盘前的自检：GPT 必须在 LBA1、尺寸必须是 512 的整数倍。
    /// 返回解析出的布局，供调用方直接拿分区区间。
    /// </summary>
    public Gpt.GptLayout InspectGpt(int sectorSize = Gpt.GptOffsets.Sector)
    {
        using Stream s = OpenDecompressed();
        return Gpt.GptLayout.Read(s, sectorSize, sectorSize);
    }

    private sealed class CountingStream(Stream inner) : Stream
    {
        private readonly Stream _inner = inner;
        public long Bytes { get; private set; }
        public override bool CanRead => true;
        public override bool CanSeek => false;
        public override bool CanWrite => false;
        public override long Length => throw new NotSupportedException();
        public override long Position { get => Bytes; set => throw new NotSupportedException(); }
        public override void Flush() { }
        public override int Read(byte[] buffer, int offset, int count)
        {
            int n = _inner.Read(buffer, offset, count);
            Bytes += n;
            return n;
        }
        public override long Seek(long offset, SeekOrigin origin) => throw new NotSupportedException();
        public override void SetLength(long value) => throw new NotSupportedException();
        public override void Write(byte[] buffer, int offset, int count) => throw new NotSupportedException();
        protected override void Dispose(bool disposing)
        {
            if (disposing) _inner.Dispose();
            base.Dispose(disposing);
        }
    }
}

/// <summary>
/// 从当前可执行文件的嵌入资源读 payload。LogicalName 约定（APP 单元挂资源时用这两个）：
///   EasyEFI.payload.img.gz
///   EasyEFI.payload.manifest.json
/// TODO(CORE/APP): 若要改这两个名字，改本文件的常量 + APP 的 EmbeddedResource LogicalName，两处必须同步。
/// </summary>
public sealed class EmbeddedPayload : IPayloadSource
{
    public const string ImageResource = "EasyEFI.payload.img.gz";
    public const string ManifestResource = "EasyEFI.payload.manifest.json";

    private readonly Assembly _asm;
    private readonly PayloadManifest _manifest;
    private readonly string _imageResourceName;

    private EmbeddedPayload(Assembly asm, string imageResourceName, PayloadManifest manifest)
    {
        _asm = asm;
        _imageResourceName = imageResourceName;
        _manifest = manifest;
    }

    public PayloadManifest Manifest => _manifest;

    /// <summary>清单资源名允许带前后缀（如 EasyEFI.App.payload.manifest.json），按后缀匹配。</summary>
    public static EmbeddedPayload FromAssembly(Assembly asm)
    {
        ArgumentNullException.ThrowIfNull(asm);
        string[] names = asm.GetManifestResourceNames();
        string? manifestName = Find(names, ManifestResource);
        string? imageName = Find(names, ImageResource);
        if (manifestName is null)
            throw new InvalidOperationException("嵌入资源里找不到 " + ManifestResource +
                "（现有资源: " + (names.Length == 0 ? "无" : string.Join(", ", names)) + "）");
        if (imageName is null)
            throw new InvalidOperationException("嵌入资源里找不到 " + ImageResource +
                "（现有资源: " + (names.Length == 0 ? "无" : string.Join(", ", names)) + "）");

        using (Stream ms = asm.GetManifestResourceStream(manifestName)!)
        using (var sr = new StreamReader(ms, Encoding.UTF8))
        {
            PayloadManifest manifest = PayloadManifest.FromJson(sr.ReadToEnd());
            return new EmbeddedPayload(asm, imageName, manifest);
        }

        static string? Find(string[] hay, string suffix)
        {
            foreach (string s in hay)
                if (s.EndsWith(suffix, StringComparison.OrdinalIgnoreCase)) return s;
            return null;
        }
    }

    /// <summary>APP 侧先问一句"这个 exe 里到底有没有 payload"，避免直接抛异常。</summary>
    public static bool TryProbe(Assembly asm, out string detail)
    {
        try
        {
            EmbeddedPayload p = FromAssembly(asm);
            detail = $"内嵌 payload 就绪: {IoUtil.Human(p.Manifest.ImageBytes)} sha256={p.Manifest.Sha256[..12]}… " +
                     $"compressed={p.Manifest.Compressed} builtAt={p.Manifest.BuiltAt} git={p.Manifest.Git}";
            return true;
        }
        catch (Exception ex)
        {
            detail = ex.Message;
            return false;
        }
    }

    /// <summary>不带参数的便利重载：探当前可执行文件（APP 就是这么调的）。</summary>
    public static bool TryProbe(out string detail) =>
        TryProbe(Assembly.GetEntryAssembly() ?? Assembly.GetExecutingAssembly(), out detail);

    public static EmbeddedPayload FromEntryAssembly() => FromAssembly(Assembly.GetEntryAssembly() ?? Assembly.GetExecutingAssembly());

    public long UncompressedLength => _manifest.ImageBytes;
    public string UncompressedSha256 => _manifest.Sha256;

    public Stream OpenDecompressed()
    {
        Stream raw = _asm.GetManifestResourceStream(_imageResourceName)
            ?? throw new InvalidOperationException("嵌入资源在初始化之后消失了: " + _imageResourceName);
        return new System.IO.Compression.GZipStream(raw, System.IO.Compression.CompressionMode.Decompress, leaveOpen: false);
    }
}

/// <summary>
/// 卸卷 / 锁卷 / 刷新存储缓存。对应 PS 的 Clear-Disk 前置动作与 :377 的 Update-HostStorageCache。
/// </summary>
internal static class VolumeOps
{
    internal sealed record Result(int Locked, int Dismounted, List<string> Notes);

    /// <summary>
    /// 把目标盘上所有卷 FSCTL_LOCK_VOLUME + FSCTL_DISMOUNT_VOLUME。
    /// 任一步失败只记进 Notes，不抛 —— 后面还有 Clear-Disk / diskpart 两级回落兜着。
    /// </summary>
    internal static Result LockAndDismount(VolumeInventory inv, int diskNumber)
    {
        var notes = new List<string>();
        int locked = 0, dismounted = 0;
        foreach (VolumeInventory.Entry e in inv.ForDiskEntries(diskNumber))
        {
            SafeFileHandle? vh = Win32.OpenPath(e.GuidPath, Win32.GENERIC_READ | Win32.GENERIC_WRITE,
                Win32.FILE_SHARE_READ | Win32.FILE_SHARE_WRITE, out int err);
            if (vh is null)
            {
                notes.Add("卷 " + e.GuidPath + " 打不开: " + Win32.DeviceIoctlErrorName(err));
                continue;
            }
            try
            {
                // LOCK 要求独占：带共享位打开时锁卷会失败，所以先按 share=0 重开一次
                if (!Win32.IoctlNull(vh, Win32.FSCTL_LOCK_VOLUME, out int lockErr))
                {
                    using SafeFileHandle? ex = Win32.OpenPath(e.GuidPath, Win32.GENERIC_READ | Win32.GENERIC_WRITE, 0, out int err2);
                    if (ex is not null && Win32.IoctlNull(ex, Win32.FSCTL_LOCK_VOLUME, out lockErr))
                    {
                        locked++;
                    }
                    else
                    {
                        notes.Add("卷 " + e.GuidPath + " FSCTL_LOCK_VOLUME 失败: " + Win32.DeviceIoctlErrorName(lockErr));
                        continue;
                    }
                }
                else locked++;

                if (Win32.IoctlNull(vh, Win32.FSCTL_DISMOUNT_VOLUME, out int dmErr)) dismounted++;
                else notes.Add("卷 " + e.GuidPath + " FSCTL_DISMOUNT_VOLUME 失败: " + Win32.DeviceIoctlErrorName(dmErr));
            }
            finally { vh.Dispose(); }
        }
        return new Result(locked, dismounted, notes);
    }

    internal static bool UpdateProperties(SafeFileHandle disk, out string detail)
    {
        if (Win32.IoctlNull(disk, Win32.IOCTL_DISK_UPDATE_PROPERTIES, out int err))
        {
            detail = "IOCTL_DISK_UPDATE_PROPERTIES ok";
            return true;
        }
        detail = "IOCTL_DISK_UPDATE_PROPERTIES 失败: " + Win32.DeviceIoctlErrorName(err);
        return false;
    }

    internal static bool DeleteLayout(SafeFileHandle disk, out string detail)
    {
        if (Win32.IoctlNull(disk, Win32.IOCTL_DISK_DELETE_DRIVE_LAYOUT, out int err))
        {
            detail = "IOCTL_DISK_DELETE_DRIVE_LAYOUT ok（Clear-Disk 等价物）";
            return true;
        }
        detail = "IOCTL_DISK_DELETE_DRIVE_LAYOUT 失败: " + Win32.DeviceIoctlErrorName(err);
        return false;
    }

    /// <summary>
    /// Windows 是否已经重新认到某个分区的长度（用 GET_PARTITION_INFO_EX 轮询，
    /// 对应 PS:379-385 那个最多 30 秒的等待循环）。
    /// </summary>
    internal static bool WaitPartitionLength(SafeFileHandle disk, int partitionNumber, long expectedBytes, int timeoutMs, out string detail)
    {
        long start = Environment.TickCount64;
        long last = -1;
        while (Environment.TickCount64 - start < timeoutMs)
        {
            if (TryGetPartitionInfo(disk, partitionNumber, out long offset, out long length, out int err))
            {
                last = length;
                if (length >= expectedBytes)
                {
                    detail = $"分区 {partitionNumber} 已被 Windows 认出: offset={offset} length={length}";
                    return true;
                }
            }
            else if (err != Win32.ERROR_INVALID_PARAMETER && err != Win32.ERROR_FILE_NOT_FOUND)
            {
                detail = "GET_PARTITION_INFO_EX 异常: " + Win32.DeviceIoctlErrorName(err);
                return false;
            }
            Thread.Sleep(500);
        }
        detail = $"等待分区 {partitionNumber} 超时 {timeoutMs}ms（最后可见长度 {last}，期望 >= {expectedBytes}）";
        return false;
    }

    /// <summary>
    /// PARTITION_INFORMATION_EX: style(4) reserved(4) StartingOffset(8) PartitionLength(8) …
    /// 只读偏移 8/16 两个 8 字节字段，避开 union 对齐。
    /// </summary>
    internal static bool TryGetPartitionInfo(SafeFileHandle disk, int partitionNumber, out long offset, out long length, out int error)
    {
        offset = 0;
        length = 0;
        byte[] input = new byte[4];
        BinaryPrimitives.WriteInt32LittleEndian(input, partitionNumber);
        byte[] output = new byte[256];
        if (!Win32.IoctlWithInput(disk, Win32.IOCTL_DISK_GET_PARTITION_INFO_EX, input, output, out error))
            return false;
        if (output.Length < 24) { error = Win32.ERROR_INSUFFICIENT_BUFFER; return false; }
        offset = unchecked((long)BinaryPrimitives.ReadUInt64LittleEndian(output.AsSpan(8)));
        length = unchecked((long)BinaryPrimitives.ReadUInt64LittleEndian(output.AsSpan(16)));
        return true;
    }

    // CTL_CODE(IOCTL_DISK_BASE, 0x0012, METHOD_BUFFERED, FILE_ANY_ACCESS)
    private static readonly uint IOCTL_DISK_GET_PARTITION_INFO_EX = Win32.CtlCode(Win32.IOCTL_DISK_BASE, 0x0012, 0, 0);

    /// <summary>IOCTL_DISK_GROW_PARTITION（DISK_GROW_PARTITION{PartitionNumber;BytesToGrow}）。</summary>
    internal static bool GrowPartition(SafeFileHandle disk, int partitionNumber, long bytesToGrow, out string detail)
    {
        if (bytesToGrow <= 0) { detail = "增长字节数为 0，跳过"; return true; }
        byte[] input = new byte[16];
        BinaryPrimitives.WriteUInt64LittleEndian(input, (ulong)partitionNumber);
        BinaryPrimitives.WriteUInt64LittleEndian(input.AsSpan(8), (ulong)bytesToGrow);
        if (Win32.IoctlWithInput(disk, Win32.IOCTL_DISK_GROW_PARTITION, input, null, out int err))
        {
            detail = $"IOCTL_DISK_GROW_PARTITION 成功 (+{IoUtil.Human(bytesToGrow)})";
            return true;
        }
        detail = "IOCTL_DISK_GROW_PARTITION 失败: " + Win32.DeviceIoctlErrorName(err);
        return false;
    }
}

/// <summary>
/// 需要 Windows 存储栈高级功能时的系统自带工具调用路径。
/// 为什么保留：Clear-Disk 的失败回落（PS:167-178）与 Resize-Partition/Resize-Volume
/// 这两件事，微软没有公开可用的用户态 API；PS 那条路已在真 U 盘上跑通，
/// 照抄语义比自研未文档化 IOCTL 安全得多。命令与输出全部进日志。
/// </summary>
internal static class SystemTools
{
    internal static (int ExitCode, string Output) Run(string fileName, string arguments, int timeoutMs)
    {
        var psi = new ProcessStartInfo
        {
            FileName = fileName,
            Arguments = arguments,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            RedirectStandardInput = false,
            UseShellExecute = false,
            CreateNoWindow = true,
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8,
        };
        using var p = new Process { StartInfo = psi };
        var so = new StringBuilder();
        var se = new StringBuilder();
        p.OutputDataReceived += (_, e) => { if (e.Data is not null) so.AppendLine(e.Data); };
        p.ErrorDataReceived += (_, e) => { if (e.Data is not null) se.AppendLine(e.Data); };
        try
        {
            if (!p.Start()) return (-1, "进程启动失败");
        }
        catch (Exception ex)
        {
            return (-1, "进程启动异常: " + ex.Message);
        }
        p.BeginOutputReadLine();
        p.BeginErrorReadLine();
        if (!p.WaitForExit(timeoutMs))
        {
            try { p.Kill(entireProcessTree: true); } catch { }
            return (-1, "外部命令超时 " + timeoutMs + "ms");
        }
        p.WaitForExit();
        string all = so.ToString();
        if (se.Length > 0) all += "\n[stderr]\n" + se;
        return (p.ExitCode, all);
    }

    /// <summary>powershell.exe -NoProfile -NonInteractive -Command。Win10/11 自带，不算外部依赖。</summary>
    internal static (int ExitCode, string Output) Ps(string script, int timeoutMs = 180_000)
    {
        string full = "$ProgressPreference='SilentlyContinue';[Console]::OutputEncoding=[Text.Encoding]::UTF8;" + script;
        return Run("powershell.exe",
            "-NoProfile -NonInteractive -ExecutionPolicy Bypass -Command " + Quote(full), timeoutMs);
    }

    /// <summary>PS:170-178 的 Clear-Disk 失败回落。</summary>
    internal static bool DiskpartClean(int diskNumber, out string log)
    {
        string script = Path.Combine(Path.GetTempPath(), "easyefi-dp-" +
            DateTime.Now.ToString("HHmmss", CultureInfo.InvariantCulture) + ".txt");
        try
        {
            File.WriteAllText(script, "select disk " + diskNumber.ToString(CultureInfo.InvariantCulture) + "\nclean\n", Encoding.ASCII);
            (int code, string output) = Run("diskpart.exe", "/s " + Quote(script), 120_000);
            log = IoUtil.OneLine(output);
            if (code != 0) log += " | exit=" + code;
            return code == 0;
        }
        catch (Exception ex)
        {
            log = ex.Message;
            return false;
        }
        finally
        {
            try { File.Delete(script); } catch { }
        }
    }

    /// <summary>
    /// Update-HostStorageCache → Resize-Partition → Resize-Volume，输出机器可读的 K=V 行。
    /// 与 PS:375-420 同序；toolkitPartitionNumber 由 GPT 表里 TOOLKIT 项的下标推出，不硬编码 3。
    /// </summary>
    internal static (bool Ok, long VolumeSize, string FileSystem, char DriveLetter, string Log)
        GrowPartitionAndVolume(int diskNumber, int partitionNumber, int waitSeconds)
    {
        string script =
            "$ErrorActionPreference='Stop';" +
            "$n=" + diskNumber.ToString(CultureInfo.InvariantCulture) + ";$p=" + partitionNumber.ToString(CultureInfo.InvariantCulture) + ";" +
            "try { Update-HostStorageCache -ErrorAction SilentlyContinue } catch {};" +
            "$part=$null;" +
            "for($i=0;$i -lt " + waitSeconds.ToString(CultureInfo.InvariantCulture) + ";$i++){" +
            "$part=Get-Partition -DiskNumber $n -PartitionNumber $p -ErrorAction SilentlyContinue; if($part){break}; Start-Sleep -Seconds 1};" +
            "if(-not $part){'RESULT=NO_PART';exit 0};" +
            "'PRE=' + $part.Size;" +
            "$sup=Get-PartitionSupportedSize -DiskNumber $n -PartitionNumber $p -ErrorAction SilentlyContinue;" +
            "if($sup -and $part.Size -lt $sup.SizeMax){" +
            "try { Resize-Partition -DiskNumber $n -PartitionNumber $p -Size $sup.SizeMax -ErrorAction Stop; 'RESIZED_PART=' + $sup.SizeMax }" +
            "catch { 'RESIZE_PART_ERR=' + $_.Exception.Message };" +
            "} else { 'PART_ALREADY_MAX=1' };" +
            "try { Update-HostStorageCache -ErrorAction SilentlyContinue } catch {};" +
            "$part=Get-Partition -DiskNumber $n -PartitionNumber $p -ErrorAction SilentlyContinue;" +
            "$vol=Get-Volume -Partition $part -ErrorAction SilentlyContinue;" +
            "if(-not $vol){'RESULT=NO_VOL';exit 0};" +
            "'VOL_BEFORE=' + $vol.Size;" +
            "$sup=Get-PartitionSupportedSize -DiskNumber $n -PartitionNumber $p -ErrorAction SilentlyContinue;" +
            "if($sup -and $vol.Size -lt $sup.SizeMax){" +
            "try { Resize-Volume -Partition $part -Size $sup.SizeMax -ErrorAction Stop; 'RESIZED_VOL=' + $sup.SizeMax }" +
            "catch { 'RESIZE_VOL_ERR=' + $_.Exception.Message };" +
            "} else { 'VOL_ALREADY_MAX=1' };" +
            "$vol=Get-Volume -Partition (Get-Partition -DiskNumber $n -PartitionNumber $p) -ErrorAction SilentlyContinue;" +
            "if(-not $vol){'RESULT=NO_VOL2';exit 0};" +
            "'POST=' + $vol.Size;" +
            "'FS=' + $vol.FileSystem;" +
            "'LETTER=' + $vol.DriveLetter;" +
            "'RESULT=OK'";

        (int code, string output) = Ps(script, (waitSeconds + 180) * 1000);
        string log = IoUtil.OneLine(output);
        if (code != 0) log += " | exit=" + code;

        long pre = KvLong(output, "PRE"), volBefore = KvLong(output, "VOL_BEFORE"), post = KvLong(output, "POST");
        string fs = KvStr(output, "FS");
        char letter = KvStr(output, "LETTER").Length > 0 ? KvStr(output, "LETTER")[0] : '\0';
        bool ok = code == 0 && output.Contains("RESULT=OK", StringComparison.Ordinal);
        long finalSize = post > 0 ? post : volBefore;
        if (finalSize == 0)
        {
            // PS 没跑成或没解析到数值：让调用方自己按磁盘/分区几何判断，别让 0 冒充"扩容成功"
            ok = false;
        }
        return (ok, finalSize, fs, letter,
            "PRE=" + pre.ToString(CultureInfo.InvariantCulture) + " VOL_BEFORE=" + volBefore.ToString(CultureInfo.InvariantCulture) +
            " POST=" + finalSize.ToString(CultureInfo.InvariantCulture) + " | " + log);
    }

    private static long KvLong(string output, string key) => long.TryParse(KvStr(output, key), NumberStyles.Integer, CultureInfo.InvariantCulture, out long v) ? v : 0;

    private static string KvStr(string output, string key)
    {
        foreach (string raw in output.Split('\n'))
        {
            string line = raw.Trim();
            int eq = line.IndexOf('=');
            if (eq <= 0) continue;
            if (string.Equals(line[..eq].Trim(), key, StringComparison.OrdinalIgnoreCase)) return line[(eq + 1)..].Trim();
        }
        return "";
    }

    private static string Quote(string s) => "\"" + s.Replace("\"", "\"\"", StringComparison.Ordinal) + "\"";
}

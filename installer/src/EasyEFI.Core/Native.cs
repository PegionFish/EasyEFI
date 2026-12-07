using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

namespace EasyEFI.Core;

/// <summary>
/// 全部 Win32 声明集中在这里：零 NuGet，离线可构建。
/// IOCTL 一律用 CTL_CODE 公式现算，避免手抄十六进制出错（抄错 control code
/// 的后果是打偏到别的驱动上，比失败更糟）。
/// </summary>
internal static class Win32
{
    // ---- 错误码 ----
    internal const int ERROR_SUCCESS = 0;
    internal const int ERROR_FILE_NOT_FOUND = 2;
    internal const int ERROR_ACCESS_DENIED = 5;
    internal const int ERROR_INVALID_HANDLE = 6;
    internal const int ERROR_NOT_READY = 21;
    internal const int ERROR_BAD_COMMAND = 22;
    internal const int ERROR_NO_MORE_FILES = 18;
    internal const int ERROR_INVALID_PARAMETER = 87;
    internal const int ERROR_DISK_CHANGE = 111;
    internal const int ERROR_INSUFFICIENT_BUFFER = 122;
    internal const int ERROR_OPEN_FAILED = 112;
    internal const int ERROR_SHARING_VIOLATION = 32;
    internal const int ERROR_MEDIA_CLOSED = 716;
    internal const int ERROR_NO_SUCH_DEVICE = 433;
    internal const int ERROR_UNREACHABLE = 1052;
    internal const int ERROR_PRIVILEGE_NOT_HELD = 1314;

    // ---- CreateFile ----
    internal const uint GENERIC_READ = 0x8000_0000;
    internal const uint GENERIC_WRITE = 0x4000_0000;
    internal const uint FILE_SHARE_READ = 0x0000_0001;
    internal const uint FILE_SHARE_WRITE = 0x0000_0002;
    internal const uint FILE_SHARE_DELETE = 0x0000_0004;
    internal const uint OPEN_EXISTING = 3;
    internal const uint FILE_ATTRIBUTE_NORMAL = 0x0000_0080;
    internal const uint FILE_FLAG_SEQUENTIAL_SCAN = 0x0800_0000;

    // ---- CTL_CODE ----
    internal const uint FILE_READ_ACCESS = 0x0001;
    internal const uint FILE_WRITE_ACCESS = 0x0002;
    internal const uint METHOD_BUFFERED = 0;
    internal const uint METHOD_NEITHER = 3;
    internal const uint FILE_ANY_ACCESS = 0;

    internal const uint IOCTL_DISK_BASE = 0x0007;
    // 注意：storage 类 IOCTL 的 device type 是 0x2D（FILE_DEVICE_STORAGE_BASE），
    // 写成 0x1D（那是 SERENUM）会得到 ERROR_INVALID_FUNCTION —— 实测踩过。
    internal const uint IOCTL_STORAGE_BASE = 0x002D;
    internal const uint IOCTL_VOLUME_BASE = 0x0056;
    internal const uint FILE_DEVICE_FILE_SYSTEM = 0x0009;

    /// <summary>CTL_CODE(DeviceType, Function, Method, Access)，与 ntdddisk.h 同式。</summary>
    internal static uint CtlCode(uint deviceType, uint function, uint method, uint access)
        => (deviceType << 16) | (access << 14) | (function << 2) | method;

    // 盘几何 / 布局（括号里是 ntdddisk.h 公布的数值，用来核对公式没算偏）
    internal static readonly uint IOCTL_DISK_GET_DRIVE_GEOMETRY_EX =
        CtlCode(IOCTL_DISK_BASE, 0x0028, METHOD_BUFFERED, FILE_ANY_ACCESS);                  // 0x000700A0
    internal static readonly uint IOCTL_DISK_GET_DRIVE_LAYOUT_EX =
        CtlCode(IOCTL_DISK_BASE, 0x0014, METHOD_BUFFERED, FILE_READ_ACCESS);                  // 0x00074050
    internal static readonly uint IOCTL_DISK_IS_WRITABLE =
        CtlCode(IOCTL_DISK_BASE, 0x0009, METHOD_BUFFERED, FILE_ANY_ACCESS);                   // 0x00070024
    internal static readonly uint IOCTL_DISK_DELETE_DRIVE_LAYOUT =
        CtlCode(IOCTL_DISK_BASE, 0x0100, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS); // 0x0007C400
    internal static readonly uint IOCTL_DISK_GROW_PARTITION =
        CtlCode(IOCTL_DISK_BASE, 0x0130, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS);  // 0x0007C4C0
    internal static readonly uint IOCTL_DISK_GET_PARTITION_INFO_EX =
        CtlCode(IOCTL_DISK_BASE, 0x0012, METHOD_BUFFERED, FILE_ANY_ACCESS);                   // 0x00070048

    internal static readonly uint IOCTL_STORAGE_QUERY_PROPERTY =
        CtlCode(IOCTL_STORAGE_BASE, 0x0500, METHOD_BUFFERED, FILE_ANY_ACCESS);                // 0x002D1400
    internal static readonly uint IOCTL_STORAGE_GET_DEVICE_NUMBER =
        CtlCode(IOCTL_STORAGE_BASE, 0x0120, METHOD_BUFFERED, FILE_ANY_ACCESS);                // 0x002D0480
    // IOCTL_DISK_UPDATE_PROPERTIES 定义在 storage base 上（Update-HostStorageCache 的等价物）
    internal static readonly uint IOCTL_DISK_UPDATE_PROPERTIES =
        CtlCode(IOCTL_STORAGE_BASE, 0x0100, METHOD_BUFFERED, FILE_ANY_ACCESS);                // 0x002D0400

    internal static readonly uint IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS =
        CtlCode(IOCTL_VOLUME_BASE, 0x0000, METHOD_BUFFERED, FILE_ANY_ACCESS);                 // 0x00560000

    internal static readonly uint FSCTL_LOCK_VOLUME =
        CtlCode(FILE_DEVICE_FILE_SYSTEM, 0x0018, METHOD_BUFFERED, FILE_ANY_ACCESS);           // 0x00090060
    internal static readonly uint FSCTL_DISMOUNT_VOLUME =
        CtlCode(FILE_DEVICE_FILE_SYSTEM, 0x0020, METHOD_BUFFERED, FILE_ANY_ACCESS);           // 0x00090080
    internal static readonly uint FSCTL_ALLOW_EXTENDED_DASD_IO =
        CtlCode(FILE_DEVICE_FILE_SYSTEM, 0x0007, METHOD_NEITHER, FILE_ANY_ACCESS);            // 0x0009001F
    /// <summary>未公开 IOCTL，本仓默认不走这条路（见 SystemTools 的说明），仅留常量备查。</summary>
    internal static readonly uint FSCTL_EXTEND_VOLUME =
        CtlCode(FILE_DEVICE_FILE_SYSTEM, 0x0038, METHOD_NEITHER, FILE_WRITE_ACCESS);

    internal const uint FILE_READ_ATTRIBUTES = 0x0080;
    internal const uint FILE_WRITE_ATTRIBUTES = 0x0100;
    internal const uint FILE_FLAG_BACKUP_SEMANTICS = 0x0200_0000;

    // ---- PARTITION_STYLE（IOCTL_DISK_GET_DRIVE_LAYOUT_EX 输出前 4 字节）----
    internal const int PARTITION_STYLE_MBR = 0;
    internal const int PARTITION_STYLE_GPT = 1;
    internal const int PARTITION_STYLE_RAW = 2;

    // ---- STORAGE_BUS_TYPE（winioctl.h，已按 learn.microsoft.com 官方枚举顺序核对）----
    // 这张表原先是错的（USB 写成 0x05、0x07 写成 iSCSI、NVMe 写成 0x0E），而 IsUsbBus 又拿
    // "显示字符串"去比 "USB"，于是真 U 盘（code=0x07）被叫成 iSCSI、USB 筛选静默失配，
    // 界面显示"没有检测到可移动 U 盘"——实际是找到了又全拒了。
    // 顺序：0 Unknown,1 SCSI,2 ATAPI,3 ATA,4 1394,5 SSA,6 Fibre,7 USB,8 RAID,9 iSCSI,
    //       10 SAS,11 SATA,12 SD,13 MMC,14 Virtual,15 FileBackedVirtual,16 Spaces,
    //       17 NVMe,18 SCM,19 UFS,20 NVMeoF。注意 0x0A 是 SAS 不是 SD，SD 在 0x0C。
    internal const uint BUS_CODE_UNKNOWN = 0x00;
    internal const uint BUS_CODE_USB = 0x07;
    internal const uint BUS_CODE_SD = 0x0C;
    internal const uint BUS_CODE_MMC = 0x0D;
    internal const uint BUS_CODE_NVME = 0x11;
    internal const uint BUS_CODE_MAX = 0x14;   // NVMeoF；超过即驱动返回了我们不认识的枚举 → fail closed

    internal static string BusTypeName(uint code) => code switch
    {
        0x00 => "Unknown",
        0x01 => "SCSI",
        0x02 => "ATAPI",
        0x03 => "ATA",
        0x04 => "IEEE1394",
        0x05 => "SSA",
        0x06 => "Fibre",
        0x07 => "USB",
        0x08 => "RAID",
        0x09 => "iSCSI",
        0x0A => "SAS",
        0x0B => "SATA",
        0x0C => "SD",
        0x0D => "MMC",
        0x0E => "Virtual",
        0x0F => "FileBackedVirtual",
        0x10 => "StorageSpaces",
        0x11 => "NVMe",
        0x12 => "SCM",
        0x13 => "UFS",
        0x14 => "NVMeoF",
        _ => "BusType" + code.ToString("X2", System.Globalization.CultureInfo.InvariantCulture),
    };

    internal const string BUS_TYPE_USB = "USB";

    internal static string DeviceIoctlErrorName(int err) => err switch
    {
        ERROR_ACCESS_DENIED => "ACCESS_DENIED(5) — 需要管理员，且卷可能仍被文件系统占用",
        ERROR_SHARING_VIOLATION => "SHARING_VIOLATION(32) — 卷已挂载且独占，先卸卷",
        ERROR_NOT_READY => "NOT_READY(21) — 设备未就绪（读卡器无卡 / 盘已拔出）",
        ERROR_MEDIA_CLOSED => "MEDIA_CLOSED(716) — 介质关闭",
        ERROR_INVALID_PARAMETER => "INVALID_PARAMETER(87) — IOCTL 结构体尺寸或参数不对",
        ERROR_NO_SUCH_DEVICE => "NO_SUCH_DEVICE(433)",
        ERROR_UNREACHABLE => "UNREACHABLE(1052)",
        _ => "Win32Error(" + err.ToString() + ")",
    };

    // ================= P/Invoke =================

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true, EntryPoint = "CreateFileW")]
    internal static extern SafeFileHandle CreateFile(
        string fileName, uint desiredAccess, uint shareMode, IntPtr securityAttributes,
        uint creationDisposition, uint flagsAndAttributes, IntPtr templateFile);

    [DllImport("kernel32.dll", SetLastError = true)]
    internal static extern bool DeviceIoControl(
        SafeFileHandle handle, uint ioControlCode,
        IntPtr inBuffer, int inSize, IntPtr outBuffer, int outSize,
        out int bytesReturned, IntPtr overlapped);

    [DllImport("kernel32.dll", SetLastError = true)]
    internal static extern bool FlushFileBuffers(SafeFileHandle handle);

    /// <summary>
    /// 裸设备走的是 WriteFile，不用 Section Mapping；lpBaseAddress=NULL + size=0
    /// 的语义是"把本进程所有已映射视图刷下去"，没有映射时是安全的空操作。
    /// 保留这一步是为了和 flash-usb-win.ps1 的 Flush(true) 语义对齐并留痕。
    /// </summary>
    [DllImport("kernel32.dll", SetLastError = true)]
    internal static extern bool FlushViewOfFile(IntPtr baseAddress, UIntPtr numberOfBytesToFlush);

    [DllImport("kernel32.dll", SetLastError = true)]
    internal static extern bool CloseHandle(IntPtr handle);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    internal static extern uint GetSystemWindowsDirectory(StringBuilder buffer, int size);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    internal static extern uint GetSystemDirectory(StringBuilder buffer, int size);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    internal static extern bool GetVolumeNameForVolumeMountPoint(string mountPoint, StringBuilder volumeGuid, int size);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    internal static extern bool GetVolumePathNamesForVolumeName(
        string volumeName, StringBuilder buffer, int length, out int required);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    internal static extern bool GetVolumeInformationByHandle(
        SafeFileHandle volume, StringBuilder volumeName, int volumeNameSize,
        IntPtr serialNumber, IntPtr maximumComponentLength, out int fileSystemFlags,
        StringBuilder fileSystemName, int fileSystemNameSize);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    internal static extern bool GetDiskFreeSpaceEx(
        string path, out long freeBytesAvailable, out long totalBytes, out long totalFree);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    internal static extern IntPtr FindFirstVolume(StringBuilder volumeName, int length);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    internal static extern bool FindNextVolume(IntPtr find, StringBuilder volumeName, int length);

    [DllImport("kernel32.dll")]
    internal static extern bool FindVolumeClose(IntPtr find);

    // ---- advapi32：注册表（页面文件位置）+ token（管理员判定）----
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    internal static extern int RegOpenKeyEx(IntPtr key, string subKey, int options, int flags, out IntPtr handle);

    [DllImport("advapi32.dll", SetLastError = true)]
    internal static extern int RegQueryValueEx(
        IntPtr key, string name, IntPtr reserved, out int type, IntPtr data, ref int dataLen);

    [DllImport("advapi32.dll", SetLastError = true)]
    internal static extern int RegCloseKey(IntPtr key);

    internal static readonly IntPtr HKEY_LOCAL_MACHINE = new(unchecked((int)0x80000002));
    internal const int KEY_READ = 0x20019;
    internal const int KEY_WOW64_64KEY = 0x0100;
    internal const int REG_MULTI_SZ = 7;
    internal const int REG_SZ = 1;
    internal const int ERROR_MORE_DATA = 234;

    [DllImport("advapi32.dll", SetLastError = true)]
    internal static extern bool OpenProcessToken(IntPtr process, int access, out IntPtr token);

    internal static IntPtr GetCurrentProcessHandle() => new(-1);
    internal const int TOKEN_QUERY = 0x0008;
    internal const int TokenElevation = 20;

    [DllImport("advapi32.dll", SetLastError = true)]
    internal static extern bool GetTokenInformation(
        IntPtr token, int infoClass, IntPtr info, int infoLength, out int returnLength);

    [DllImport("advapi32.dll", SetLastError = true)]
    internal static extern bool CheckTokenMembership(IntPtr token, IntPtr sidToCheck, out bool isMember);

    [DllImport("advapi32.dll", SetLastError = true)]
    internal static extern bool AllocateAndInitializeSid(
        ref SidIdentifierAuthority authority, byte subAuthorityCount,
        uint a0, uint a1, uint a2, uint a3, uint a4, uint a5, uint a6, uint a7, out IntPtr sid);

    [DllImport("advapi32.dll")]
    internal static extern void FreeSid(IntPtr sid);

    [StructLayout(LayoutKind.Sequential)]
    internal struct SidIdentifierAuthority
    {
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 6)]
        public byte[] Value;
    }

    internal const uint SECURITY_NT_AUTHORITY = 0x0000_0005;
    internal const uint SECURITY_BUILTIN_DOMAIN_RID = 0x0000_0020;   // S-1-5-21... 里的 32
    internal const uint DOMAIN_ALIAS_RID_ADMINS = 0x0000_0220;       // 544 → Administrators = S-1-5-32-544

    // ================= 调用辅助 =================

    /// <summary>打开 \\.\PhysicalDriveN。失败返回 null 并给出 win32 错误码。</summary>
    internal static SafeFileHandle? OpenPath(string path, uint access, uint share, out int error)
    {
        SafeFileHandle h = CreateFile(path, access, share, IntPtr.Zero, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, IntPtr.Zero);
        if (h.IsInvalid)
        {
            error = Marshal.GetLastWin32Error();
            h.Dispose();
            return null;
        }
        error = ERROR_SUCCESS;
        return h;
    }

    /// <summary>
    /// 发一个 IOCTL，输出缓冲区由调用方给定长 byte[]，返回读回字节数；失败返回 -1。
    /// </summary>
    internal static int Ioctl(SafeFileHandle handle, uint code, byte[] outBuf, out int error)
    {
        IntPtr outPtr = Marshal.AllocHGlobal(outBuf.Length);
        try
        {
            for (int i = 0; i < outBuf.Length; i++) Marshal.WriteByte(outPtr, i, 0);
            if (!DeviceIoControl(handle, code, IntPtr.Zero, 0, outPtr, outBuf.Length, out int got, IntPtr.Zero))
            {
                error = Marshal.GetLastWin32Error();
                return -1;
            }
            error = ERROR_SUCCESS;
            unsafe
            {
                new Span<byte>(outPtr.ToPointer(), Math.Min(got, outBuf.Length)).CopyTo(outBuf);
            }
            return got;
        }
        finally { Marshal.FreeHGlobal(outPtr); }
    }

    /// <summary>带输入缓冲区的 IOCTL。</summary>
    internal static bool IoctlWithInput(SafeFileHandle handle, uint code, byte[] inBuf, byte[]? outBuf, out int error)
    {
        IntPtr inPtr = Marshal.AllocHGlobal(Math.Max(inBuf.Length, 1));
        IntPtr outPtr = IntPtr.Zero;
        int outSize = outBuf is null ? 0 : outBuf.Length;
        try
        {
            Marshal.Copy(inBuf, 0, inPtr, inBuf.Length);
            if (outSize > 0)
            {
                outPtr = Marshal.AllocHGlobal(outSize);
                for (int i = 0; i < outSize; i++) Marshal.WriteByte(outPtr, i, 0);
            }
            if (!DeviceIoControl(handle, code, inPtr, inBuf.Length, outPtr, outSize, out int got, IntPtr.Zero))
            {
                error = Marshal.GetLastWin32Error();
                return false;
            }
            error = ERROR_SUCCESS;
            if (outBuf is not null && got > 0)
            {
                unsafe { new Span<byte>(outPtr.ToPointer(), Math.Min(got, outBuf.Length)).CopyTo(outBuf); }
            }
            return true;
        }
        finally
        {
            Marshal.FreeHGlobal(inPtr);
            if (outPtr != IntPtr.Zero) Marshal.FreeHGlobal(outPtr);
        }
    }

    /// <summary>
    /// 发一个不需要任何缓冲区的 IOCTL（FSCTL_LOCK_VOLUME 这类）。
    /// METHOD_NEITHER 的码必须传真 NULL 而不是"某个 1 字节缓冲区的指针"，
    /// 所以单独走一条不经 byte[] 的路。
    /// </summary>
    internal static bool IoctlNull(SafeFileHandle handle, uint code, out int error)
    {
        if (!DeviceIoControl(handle, code, IntPtr.Zero, 0, IntPtr.Zero, 0, out _, IntPtr.Zero))
        {
            error = Marshal.GetLastWin32Error();
            return false;
        }
        error = ERROR_SUCCESS;
        return true;
    }
}

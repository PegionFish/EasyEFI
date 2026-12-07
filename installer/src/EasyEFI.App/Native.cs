using System.Runtime.InteropServices;
using System.Security.Principal;

namespace EasyEFI.App;

/// <summary>
/// 进程级的宿主/控制台互操作。
/// EasyEFI-Installer 是 WinExe（不分配控制台），但 --selftest 要能在已有终端里看到输出，
/// 所以显式附着父进程控制台——CORE-API.md「SelfTest 入口」明确点名了这一条。
/// </summary>
internal static class Native
{
    private const int AttachParentProcess = -1;

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool AttachConsole(int dwProcessType);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool FreeConsole();

    /// <summary>
    /// 附着调用方（cmd/PowerShell）的控制台。
    /// 从资源管理器双击启动、或 UAC 提权换进程时父控制台不存在，返回 false，
    /// 调用方必须退回到"只写文件日志"的路径，不能因此判定 selftest 失败。
    /// </summary>
    public static bool TryAttachToParentConsole()
    {
        try
        {
            return AttachConsole(AttachParentProcess);
        }
        catch (DllNotFoundException)
        {
            return false;
        }
        catch (EntryPointNotFoundException)
        {
            return false;
        }
    }

    /// <summary>脱离父控制台（自测跑完调用，免得宿主终端以为还挂在子进程上）。</summary>
    public static void DetachConsole()
    {
        try { FreeConsole(); } catch { /* 没有控制台可脱 */ }
    }

    /// <summary>当前进程是否以管理员身份运行（裸设备写盘的前提）。</summary>
    public static bool IsElevated()
    {
        try
        {
            using WindowsIdentity id = WindowsIdentity.GetCurrent();
            return new WindowsPrincipal(id).IsInRole(WindowsBuiltInRole.Administrator);
        }
        catch (Exception)
        {
            // 身份查询失败不该让 UI 崩；按"未提权"显示提示即可
            return false;
        }
    }
}

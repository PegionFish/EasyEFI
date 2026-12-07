using System.Runtime.InteropServices;

namespace EasyEFI.App;

/// <summary>
/// 入口。三种模式：
///   无参数            → 打开主窗（正常用户路径）
///   --selftest        → 附着父控制台，跑 Core.SelfTest.Run，退出码即其返回值
///   --target-file=…   → 无 UI 的流水线自测（把整条刷盘流程打到普通文件上）
/// 界面里不出现任何开发者开关，隐藏参数只能从命令行进来（见 Options）。
/// </summary>
internal static class Program
{
    [STAThread]
    private static int Main(string[] args)
    {
        Options opt = Options.Parse(args);

        if (opt.SelfTest) return RunSelfTest();
        if (opt.TargetFile is not null) return RunFileTarget(opt);

        ApplicationConfiguration.Initialize();
        using var form = new MainForm(opt);
        Application.Run(form);
        return 0;
    }

    /// <summary>
    /// Core.SelfTest.Run 的返回值就是退出码（0 = 全过）。
    /// WinExe 默认没有控制台，必须 AttachConsole(ATTACH_PARENT_PROCESS) 才能在本会话终端看到输出。
    /// </summary>
    private static int RunSelfTest()
    {
        bool attached = Native.TryAttachToParentConsole();
        try
        {
            if (attached)
            {
                Console.Out.WriteLine("EasyEFI-Installer --selftest");
                Console.Out.WriteLine("提权状态: " + (Native.IsElevated()
                    ? "已提权"
                    : "未提权 —— 系统盘保护断言 scan.readonly.system-disk-forbidden 会被跳过"));
                Console.Out.Flush();
                int attachedCode = SelfTest.Run(Console.Out);
                Console.Out.Flush();
                return attachedCode;
            }
            // 从资源管理器启动时没有父控制台：结果落文件日志，退出码仍然如实返回
            using var sw = new StringWriter();
            int detachedCode = SelfTest.Run(sw);
            AppLog.Write("selftest exit=" + detachedCode + Environment.NewLine + sw);
            return detachedCode;
        }
        catch (Exception ex)
        {
            try { Console.Error.WriteLine("selftest 异常: " + ex); } catch { }
            AppLog.Write("selftest EXCEPTION: " + ex);
            return 70;
        }
        finally
        {
            if (attached) Native.DetachConsole();
        }
    }

    /// <summary>
    /// 无 UI 的文件目标自测：给真机测试前的第一档验证用。
    /// 与主窗共用同一套 FlashController 逻辑，差别只在这里没有界面、退出码来自 FlashReport.Ok。
    /// </summary>
    private static int RunFileTarget(Options opt)
    {
        bool attached = Native.TryAttachToParentConsole();
        try
        {
            string target = Path.GetFullPath(opt.TargetFile!);
            if (File.Exists(target) && new FileInfo(target).Length > 0)
            {
                WriteLine("--target-file 指向一个已有内容的文件，拒绝覆盖：" + target);
                return 66;
            }

            WriteLine("EasyEFI-Installer --target-file=" + target + " size=" + Formatters.Bytes(opt.TargetFileSize));
            WriteLine("镜像来源: " + (opt.ImagePath is null ? "内嵌 payload（会先展开到同目录临时 .img，仅自测路径）" : opt.ImagePath));

            var console = new ConsoleObserver();
            var cts = new CancellationTokenSource();
            Console.CancelKeyPress += (_, e) => { e.Cancel = true; cts.Cancel(); };

            FlashReport report = CoreBridge.RunToFile(
                opt.ImagePath, target, opt.TargetFileSize, console, cts.Token);
            foreach (FlashStep s in report.Steps)
                WriteLine($"  step {s.Name,-18} {s.Status,-8} {s.Elapsed.TotalSeconds.ToString("F1", System.Globalization.CultureInfo.InvariantCulture)}s  {s.Detail}");
            foreach (PartitionResult p in report.Partitions)
                WriteLine($"  part {p.Name,-18} {(p.Matched ? "一致" : "不符")}  image={Formatters.Hash8(p.ImageHash)} disk={Formatters.Hash8(p.DiskHash)}");
            WriteLine(report.Ok ? $"FLASH_RESULT=OK sha256={report.ImageSha256} disk={Formatters.Bytes(report.DiskSize)}"
                                : "FLASH_RESULT=FAILED " + (report.Failure ?? "无原因"));
            return report.Ok ? 0 : 1;
        }
        catch (Exception ex)
        {
            WriteLine("文件目标自测异常: " + ex.Message);
            AppLog.Write("target-file EXCEPTION: " + ex);
            return 70;
        }
        finally
        {
            if (attached) Native.DetachConsole();
        }
    }

    private static void WriteLine(string s)
    {
        try { Console.Out.WriteLine(s); }
        catch (Exception) { AppLog.Write(s); }
    }

    private sealed class ConsoleObserver : IFlashObserver
    {
        public void OnStep(FlashStep step) { }
        public void OnBytesWritten(long done, long total)
        {
            if (total <= 0 || done % (32L << 20) >= done - total) return;
            try { Console.Out.Write($"\r  写入 {done / (1024.0 * 1024.0):F0}/{total / (1024.0 * 1024.0):F0} MiB"); } catch { }
        }
        public void OnLog(string line) => WriteLine("  " + line);
    }
}

using System.Globalization;

namespace EasyEFI.App;

/// <summary>
/// 日志双写：%LOCALAPPDATA%\EasyEFI\installer.log（与 Core 同一份文件，契约 §7）+ UI 面板。
/// UI 侧的行加 [ui] 前缀，方便在一份日志里区分界面事件与刷盘流水。
/// </summary>
internal static class AppLog
{
    private static readonly object Gate = new();
    private static string? _path;
    private static Action<string>? _sink;

    /// <summary>主窗把它自己的"追加一行到面板"回调注册进来（可为 null，例如 --selftest 阶段）。</summary>
    public static void AttachUi(Action<string>? sink) => _sink = sink;

    public static string FilePath
    {
        get
        {
            if (_path is not null) return _path;
            string dir = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            if (string.IsNullOrEmpty(dir)) dir = Path.GetTempPath();
            _path = Path.Combine(dir, "EasyEFI", "installer.log");
            return _path;
        }
    }

    public static void Ui(string line)
    {
        Write(line);
        try { _sink?.Invoke(line); } catch { /* 界面回调绝不许打断流程 */ }
    }

    public static void BadArgument(string line)
    {
        Write("ARG: " + line);
        try { Console.Error.WriteLine(line); } catch { /* 从资源管理器启动时没有控制台 */ }
    }

    /// <summary>写文件失败一律吞掉：日志不能成为失败原因。</summary>
    public static void Write(string line)
    {
        try
        {
            lock (Gate)
            {
                string? dir = Path.GetDirectoryName(FilePath);
                if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
                File.AppendAllText(FilePath,
                    "[" + DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture) +
                    "] [ui] " + line + Environment.NewLine,
                    System.Text.Encoding.UTF8);
            }
        }
        catch (Exception) { }
    }
}

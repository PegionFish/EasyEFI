using System.Globalization;

namespace EasyEFI.App;

/// <summary>
/// 命令行解析。产品用户不需要知道任何参数：无参数 = 打开界面。
/// 其余全是开发者开关，UI 里既不显示也不可达 —— CORE-API.md「关键不变量」第 3 条要求
/// 危险放宽只能来自显式命令行，界面上不许有"我就试一下"的旁路。
/// </summary>
internal sealed record Options(
    bool SelfTest,
    bool AllowNonUsb,
    string? TargetFile,
    string? ImagePath,
    long TargetFileSize,
    bool Help,
    string? DumpUi)
{
    public static Options Parse(string[] raw)
    {
        // 先归一：--k v → --k=v，这样后面只需处理"一个 token 一个值"
        var toks = new List<string>(raw.Length);
        for (int i = 0; i < raw.Length; i++)
        {
            string a = raw[i].Trim();
            if (a.Length == 0) continue;
            if (ValueKeys.Contains(a, StringComparer.OrdinalIgnoreCase) && i + 1 < raw.Length) toks.Add(a + "=" + raw[++i].Trim());
            else toks.Add(a);
        }

        bool selfTest = false, nonUsb = false, help = false;
        string? targetFile = null, image = null, dumpUi = null;
        long size = 0;

        foreach (string t in toks)
        {
            string key = t.Split('=')[0];
            string? val = t.Length > key.Length ? t[(key.Length + 1)..] : null;

            switch (key.ToLowerInvariant())
            {
                case "--selftest":
                    selfTest = true;
                    break;
                case "--allow-non-usb" or "--non-usb":
                    nonUsb = true;
                    break;
                case "--help" or "-h" or "/?":
                    help = true;
                    break;
                case "--target-file":
                    targetFile = NonEmpty(val);
                    break;
                case "--image":
                    image = NonEmpty(val);
                    break;
                case "--target-size":
                    if (long.TryParse(val, NumberStyles.Integer, CultureInfo.InvariantCulture, out long s) && s > 0) size = s;
                    else AppLog.BadArgument("--target-size 需要一个正整数字节数: " + val);
                    break;
                case "--dump-ui":
                    // 无头渲染：把窗体画进 PNG 并附一份控件几何清单。
                    // 提权程序没法从外部可靠截屏，UI 评审只能让程序自己出图。
                    dumpUi = NonEmpty(val);
                    break;
                default:
                    AppLog.BadArgument("忽略无法识别的参数: " + t);
                    break;
            }
        }

        if (targetFile is not null && size <= 0)
        {
            // 默认造一个"装得下镜像 + 留出扩容余量"的文件盘，几何比例接近真 U 盘
            long imageBytes = PayloadInfo.Probe().ImageBytes ?? 384L * 1024 * 1024;
            size = Math.Max(imageBytes, 64L * 1024 * 1024) + 96L * 1024 * 1024;
        }

        return new Options(selfTest, nonUsb, targetFile, image, size, help, dumpUi);
    }

    private static readonly string[] ValueKeys = ["--target-file", "--image", "--target-size", "--dump-ui"];

    private static string? NonEmpty(string? s) => string.IsNullOrWhiteSpace(s) ? null : s;

    /// <summary>有没有任何隐藏开关（有的话日志里要写明，别让"放宽"悄悄发生）。</summary>
    public bool AnyDevSwitch => AllowNonUsb || TargetFile is not null || ImagePath is not null
        || TargetFileSize > 0 || DumpUi is not null;

    /// <summary>UI 侧的盘筛选策略。放宽只发生在这里；Core 的系统盘/引导盘/页面文件硬拒与此无关。</summary>
    public TargetPolicy Policy => AllowNonUsb
        ? TargetPolicy.ForTesting(mustBeUsb: false, minSize: 1L * 1024 * 1024 * 1024)
        : new TargetPolicy(MustBeUsb: true, MinSizeBytes: 1L * 1024 * 1024 * 1024);
}
